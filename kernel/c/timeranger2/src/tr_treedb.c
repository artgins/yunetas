/***********************************************************************
 *          TR_TREEDB.C
 *
 *          Tree Database with TimeRanger
 *          Hierarchical tree of objects (nodes, records, messages)
 *          linked by child-parent relation.
 *
 *          Copyright (c) 2019 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <sys/stat.h>
#include <strings.h>
#include <stdio.h>
#include <limits.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <ctype.h>

#include <gobj.h>
#include "timeranger2.h"
#include "tr_treedb.h"
#include "tr2_cipher.h"
#include "tr2_note.h"
#include "tr2_sync.h"
#include "treedb_system_schema.h"

/***************************************************************
 *              Constants
 ***************************************************************/
/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_TREEDB_UPDATE_NODE);
GOBJ_DEFINE_EVENT(EV_TREEDB_NODE_CREATED);
GOBJ_DEFINE_EVENT(EV_TREEDB_NODE_UPDATED);
GOBJ_DEFINE_EVENT(EV_TREEDB_NODE_DELETED);
GOBJ_DEFINE_EVENT(EV_TREEDB_NODE_LINKED);
GOBJ_DEFINE_EVENT(EV_TREEDB_NODE_UNLINKED);

/***************************************************************
 *              Structures
 ***************************************************************/
/*
 *  The events of a treedb held back while a write is open (see
 *  publish_treedb_event()). The first hold of the treedb OWNS them: it
 *  tells or drops them all. A hold opened inside it remembers where its
 *  own events begin, to drop only those.
 */
typedef struct events_hold_s {
    json_t *treedb;     // NOT owned, NULL: nobody listens to the treedb
    BOOL owner;
    size_t mark;
} events_hold_t;

/*
 *  A reference "topic_name^id^hook_name" joins three names, each one of
 *  NAME_MAX at most: a buffer this size holds any of them (build_ref()).
 */
#define TREEDB_REF_MAX  (3*NAME_MAX)

/*
 *  The levels of nodes a `jtree` holds below its root. A tree is a json in
 *  a json: each level of nodes is two levels of json (the node, and the list
 *  of its hook), and jansson dumps, copies and compares no json deeper than
 *  JSON_PARSER_MAX_DEPTH (2048): a chain of 1023 nodes below the root is a
 *  tree that no answer can carry. The walk is recursive too, and the chain
 *  is data (a link of a peer with `update` makes it one node longer), so
 *  a chain of some 12000 nodes ended the yuno by stack overflow
 *  (add_jtree_children()). A node at this level stays a leaf.
 */
#define TREEDB_JTREE_MAX_LEVELS 1000

/*
 *  A WRITE of a node (see begin_node_write()): what it changes in memory
 *  before its save, kept to take it back if the save fails.
 */
typedef struct node_write_s {
    events_hold_t events;
    char fkey_col[NAME_MAX];    // the first fkey column it can move, "" if none
    json_t *fkey_before;        // owned or NULL: the value of that column before
    json_t *fkeys;      // owned or NULL: {col: value before} of the other ones
    json_t *fields;     // owned or NULL: {key: value before} of the fields it replaces
    json_t *absent;     // owned or NULL: [key] of the fields it adds
    char hook_ref[NAME_MAX];    // the first parent ref it unlinks, "" if none (or too long to be here)
    size_t hook_pos;            // the place of the node in that parent's hook before
    json_t *hook_holder;        // owned or NULL: the instance of that parent that held it
    json_t *hook_positions;     // owned or NULL: {ref: [place before, holder]} of the other ones
    json_t *other_holders;      // owned or NULL: [[ref, holder, place before]] of the OTHER
                                // instances of a parent an unlink took the node out of
} node_write_t;

/*
 *  The flags of a column a filter of nodes reads (get_col_view_flags())
 */
typedef struct {
    BOOL hook;
    BOOL fkey;
    BOOL rowid;
    BOOL required;
    BOOL hidden;
} col_view_flags_t;

/*
 *  The columns of a topic, read once from its `cols` (topic_cols_get()).
 *
 *  The paths that write and view a node asked each column, at every node,
 *  its flags (kw_has_word() on its `flag`, a walk of the list of flags per
 *  word asked) and its `type`: the same answers every time, since
 *  the description of a column is never changed in place. When the columns
 *  of a topic change, its `cols` is replaced by another json (at an open,
 *  at a create-topic, at a new topic_version), and parse_hooks() writes in
 *  place only their `fkey` marks, which are not read here. So a reading of
 *  `cols` holds while `cols` is the same json, and is made again when it is
 *  another one. The json stays the schema; this is a reading of it.
 *
 *  One place changes a `cols` in place: derive_file_hooks() adds and
 *  removes the hooks it derives on __assets__. It says so
 *  (topic_cols_forget()); and a reading whose number of columns is not
 *  that of its `cols` any more is made again.
 *
 *  A column flag, one bit per word: what kw_has_word(flag, word, 0) answers
 *  (a substring of an item of a list, the key of a dict that is true, a
 *  substring of a string), so the same answers.
 */
#define COLF_FKEY       0x00000001
#define COLF_HOOK       0x00000002
#define COLF_PERSISTENT 0x00000004
#define COLF_FILE       0x00000008
#define COLF_REQUIRED   0x00000010
#define COLF_NOW        0x00000020
#define COLF_ENUM       0x00000040
#define COLF_WILD       0x00000080
#define COLF_TIME       0x00000100
#define COLF_TEMPLATE   0x00000200
#define COLF_NOTNULL    0x00000400
#define COLF_ROWID      0x00000800
#define COLF_HIDDEN     0x00001000
#define COLF_E2E        0x00002000
#define COLF_WRITABLE   0x00004000

typedef struct {
    const char *name;   // its key in the cols
    json_t *col;        // its description, a dict (a treedb refuses any other)
    const char *type;   // col["type"] if a string, else NULL
    uint32_t flags;     // COLF_*
} topic_col_t;

typedef struct {
    json_t *key;        // the topic's `cols` when read, held: its pointer
                        // cannot be another json's while this is kept
    json_t *cols;       // the dict of the columns (the key, or the dict made
                        // from a list of an older schema), held
    size_t refs;        // its callers (topic_cols_get() / topic_cols_put())
    BOOL kept;          // FALSE: not in the registry, freed at its last put
    size_t n;
    topic_col_t col[];  // in the order of the cols
} topic_cols_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE BOOL topic_hooks_itself(
    hgobj gobj,
    json_t *schema_topic,   // not owned
    const char *topic_name
);
PRIVATE int load_id_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator or rt_mem/rt_disk, don't own
    json_int_t rowid,   // global rowid of key
    md2_record_ex_t *md_record,
    json_t *jn_record  // must be owned
);
PRIVATE int load_pkey2_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator or rt_mem/rt_disk, don't own
    json_int_t rowid,   // global rowid of key
    md2_record_ex_t *md_record,
    json_t *jn_record  // must be owned
);
PRIVATE void feed_only_md(json_t *list);
PRIVATE void feed_id_list(json_t *list, BOOL master);
PRIVATE int follow_record_of_master(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *key,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *jn_record   // NOT owned
);
PRIVATE void forget_pending_links(json_t *tranger, const char *treedb_name, const char *topic_name);
PRIVATE json_t *key_instances(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *id,
    json_t *first   // NOT owned, optional
);
PRIVATE size_t unhook_instance(
    hgobj gobj,
    json_t *tranger,
    json_t *instance,   // NOT owned
    json_t *taken       // NOT owned, optional
);
PRIVATE void publish_treedb_event(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *operation,
    json_t *kw  // owned
);

PRIVATE int load_all_links(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name
);

PRIVATE json_t *get_fkey_refs(
    json_t *field_data // NOT owned
);
PRIVATE int build_ref(
    hgobj gobj,
    char *bf,
    size_t bfsize,
    const char *topic_name,
    const char *id,
    const char *hook_name
);
PRIVATE const char *node_md_str(json_t *node, const char *key);
PRIVATE void trace_node(json_t *tranger, json_t *node, const char *msg);
PRIVATE json_t *topic_cols_dict(json_t *tranger, const char *topic_name);
PRIVATE BOOL topic_has_hooks(hgobj gobj, json_t *tranger, const char *topic_name);
PRIVATE BOOL child_data_names_parent(
    json_t *child_data,     // NOT owned
    const char *pref
);
PRIVATE const char *child_topic_not_loaded_whole(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
);
PRIVATE BOOL topic_is_on_disk(hgobj gobj, json_t *tranger, const char *topic_name);
PRIVATE BOOL dict_hook_takes_child(
    json_t *tranger,
    const char *treedb_name,
    json_t *parent_hook_data,
    const char *child_topic_name,
    const char *child_id,
    json_t *child_node
);
PRIVATE void drop_child_from_other_instances(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *parent_topic_name,
    const char *parent_id,
    const char *hook_name,
    json_t *parent_done,
    json_t *child_node,
    const char *child_id,
    node_write_t *write,
    const char *pref
);
PRIVATE void put_child_in_hook_place(
    json_t *parent_node,
    const char *hook_name,
    json_t *child_node,
    size_t pos
);
PRIVATE json_t *unlink_event(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *hook_name,
    json_t *parent_node,
    json_t *child_node,
    const char **operation
);
PRIVATE int _link_nodes(
    hgobj gobj,
    json_t *tranger,
    const char *hook_name,
    json_t *parent_node,    // NOT owned
    json_t *child_node,     // NOT owned
    BOOL *child_changed_,   // optional: did the CHILD's fkey move?
    node_write_t *write     // optional: keeps the fkey the link moves
);
PRIVATE int _unlink_nodes(
    hgobj gobj,
    json_t *tranger,
    const char *hook_name,
    json_t *parent_node,    // NOT owned
    json_t *child_node,     // NOT owned
    node_write_t *write     // optional: keeps the fkey the unlink moves
);
PRIVATE void begin_node_write(hgobj gobj, json_t *tranger, json_t *node, node_write_t *write);
PRIVATE void keep_node_fkeys(hgobj gobj, json_t *tranger, node_write_t *write, json_t *node, json_t *kw);
PRIVATE void keep_node_fkey(node_write_t *write, json_t *node, const char *col_name);
PRIVATE void restore_node(hgobj gobj, json_t *tranger, json_t *node, node_write_t *write);
PRIVATE void close_node_write(hgobj gobj, json_t *tranger, node_write_t *write, BOOL tell);
PRIVATE int end_node_write(
    hgobj gobj,
    json_t *tranger,
    json_t *node,
    node_write_t *write,
    BOOL ok,
    BOOL save
);
PRIVATE void hold_treedb_events(json_t *tranger, const char *treedb_name, events_hold_t *hold);
PRIVATE void release_treedb_events(json_t *tranger, events_hold_t *hold, BOOL tell);
PRIVATE int clean_node_in_memory(
    json_t *tranger,
    json_t *node,       // NOT owned, pure node
    BOOL *p_to_save,
    node_write_t *write // optional: keeps what the unlinks move
);
PRIVATE int unlink_child_from_parent_ref(
    hgobj gobj,
    json_t *tranger,
    json_t *node,       // NOT owned, pure node: the child
    const char *ref,
    node_write_t *write // optional: keeps the fkey and the place the unlink frees
);
PRIVATE int link_child_to_parent_ref(
    hgobj gobj,
    json_t *tranger,
    json_t *node,       // NOT owned, pure node: the child
    const char *col_name,
    const char *ref,
    node_write_t *write // optional
);
PRIVATE void clear_treedb_hooks(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name
);

PRIVATE json_t * treedb_get_activated_snap_tag(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    uint32_t *user_flag
);

PRIVATE json_t *apply_parent_ref_options(
    hgobj gobj,
    json_t *refs,  // NOT owned
    json_t *jn_options // NOT owned
);
PRIVATE json_t *apply_child_list_options(
    hgobj gobj,
    json_t *child_list,  // NOT owned
    json_t *jn_options // NOT owned
);
PRIVATE void get_col_view_flags(json_t *desc_flag, col_view_flags_t *flags);
PRIVATE topic_cols_t *topic_cols_get(json_t *tranger, const char *topic_name);
PRIVATE void topic_cols_put(topic_cols_t *tc);
PRIVATE const topic_col_t *topic_col_by_name(const topic_cols_t *tc, const char *col_name);
PRIVATE void topic_cols_sweep(BOOL all);
PRIVATE void topic_cols_forget(json_t *key);
PRIVATE uint32_t col_flags(json_t *desc_flag);
PRIVATE BOOL is_col_of_the_yuno(uint32_t flags);
#define TREEDB_FILES_DEFAULT_MAX_SIZE   (128LL*1024*1024)
/*
 *  The body of treedb_delete_node(). `snaps_walked` is "I have already
 *  walked the snapshots, do not walk them again": only treedb_gc_files()
 *  says so, because it walks them once for the whole run. A PARAMETER and
 *  not a key of jn_options on purpose -- the options of `delete-node`
 *  arrive from the wire as they are, and a bypass of the snapshot guard
 *  must not be something a client can spell.
 */
PRIVATE int delete_node(json_t *tranger, json_t *node, json_t *jn_options, BOOL snaps_walked);
PRIVATE void strip_fkey_marks_of_cols(json_t *cols);
PRIVATE void strip_fkey_marks(json_t *schema);
PRIVATE int append_node_record(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    json_t *node,   // NOT owned, pure node
    uint16_t tag
);
PRIVATE json_t *existing_snap_tags(hgobj gobj, json_t *tranger);
PRIVATE int node_held_by_a_snap(hgobj gobj, json_t *tranger, const char *treedb_name, json_t *node);
PRIVATE int instance_held_by_a_snap(
    hgobj gobj, json_t *tranger, const char *treedb_name, json_t *node, const char *pkey2_name
);
PRIVATE json_t *assets_held_if_links_known(
    hgobj gobj, json_t *tranger, const char *treedb_name, const char **cause
);
PRIVATE const char *asset_linked_by_other_treedb(hgobj gobj, json_t *tranger, const char *treedb_name, const char *id);
PRIVATE json_t *create_assets_topic(hgobj gobj, json_t *tranger, const char *treedb_name);
PRIVATE int create_icons_topic(hgobj gobj, json_t *tranger, const char *treedb_name);
PRIVATE int derive_file_hooks(hgobj gobj, json_t *tranger, const char *treedb_name);
PRIVATE int check_file_columns(hgobj gobj, const char *treedb_name, const char *topic_name, json_t *cols);
PRIVATE BOOL col_is_hook_and_fkey(hgobj gobj, const char *topic_name, const char *col_name, json_t *col);
PRIVATE BOOL col_has_binary_field_name(hgobj gobj, const char *col_name);
PRIVATE int check_file_column(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *col_name,
    json_t *col     // NOT owned
);
PRIVATE BOOL link_col_type_is_valid(hgobj gobj, const char *col_name, json_t *col);
PRIVATE int check_hook_fkey_columns(hgobj gobj, const char *topic_name, json_t *cols);
PRIVATE BOOL col_e2e_fault(hgobj gobj, const char *topic_name, const char *col_name, json_t *col);
PRIVATE int check_e2e_columns(hgobj gobj, const char *topic_name, json_t *cols);
PRIVATE BOOL e2e_value_ok(const char *value);
PRIVATE void warn_plain_e2e_values(hgobj gobj, json_t *tranger, const char *treedb_name, const char *topic_name);
PRIVATE int link_file_columns(hgobj gobj, json_t *tranger, json_t *node, json_t *kw, BOOL is_new, BOOL *moved, node_write_t *write);
PRIVATE int remove_blob(hgobj gobj, json_t *tranger, json_t *node);
PRIVATE gbuffer_t *read_whole_file(hgobj gobj, const char *path, size_t max_size);
PRIVATE json_t *filtra_fkeys(const char *topic_name, const char *col_name, const char *type, json_t *value, BOOL skip_wrong);
PRIVATE const char *files_default_types[];
PRIVATE json_t *_list_children(
    hgobj gobj,
    json_t *tranger,
    const char *hook,
    json_t *node       // NOT owned, pure node
);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE json_t *topic_cols_desc = 0; // HACK incref/decref by each treedb_open_db/treedb_close_db

/*
 *  The columns read of the topics of the open treedbs (topic_cols_get()).
 *  Swept of the ones whose `cols` no topic holds any more, and emptied when
 *  the last treedb is closed, as topic_cols_desc is.
 */
PRIVATE topic_cols_t **topic_cols_kept = 0;
PRIVATE size_t topic_cols_kept_n = 0;
PRIVATE size_t topic_cols_kept_size = 0;

/*
 *  The words of the column flags (topic_cols_t)
 */
PRIVATE const struct {
    const char *word;
    uint32_t bit;
} col_flag_words[] = {
    {"fkey",        COLF_FKEY},
    {"hook",        COLF_HOOK},
    {"persistent",  COLF_PERSISTENT},
    {"file",        COLF_FILE},
    {"required",    COLF_REQUIRED},
    {"now",         COLF_NOW},
    {"enum",        COLF_ENUM},
    {"wild",        COLF_WILD},
    {"time",        COLF_TIME},
    {"template",    COLF_TEMPLATE},
    {"notnull",     COLF_NOTNULL},
    {"rowid",       COLF_ROWID},
    {"hidden",      COLF_HIDDEN},
    {"e2e",         COLF_E2E},
    {"writable",    COLF_WRITABLE},
    {0, 0}
};
PRIVATE BOOL treedb_trace = 0;

/*
 *  The data of the calls in course comes from a PEER (treedb_set_peer_data(),
 *  set by C_NODE around the calls of a command): a fault of the DATA -- a
 *  field, an fkey, a link that cannot be made -- is then the peer's, a
 *  WARNING without a stack; for a C caller it is a broken contract, an
 *  ERROR with one.
 */
PRIVATE BOOL __peer_data__ = FALSE;

#define log_data_fault(gobj_, opt_, ...)                    \
    do {                                                    \
        if(__peer_data__) {                                 \
            gobj_log_warning((gobj_), 0, __VA_ARGS__);      \
        } else {                                            \
            gobj_log_error((gobj_), (opt_), __VA_ARGS__);   \
        }                                                   \
    } while(0)

/*
 *  The publication of a change: its subscribers run as a C caller, not
 *  inside the peer's window -- a subscriber that writes another treedb
 *  (db_history -> C_AUTHZ) kept the ERRORs of its own contract.
 */
static inline int run_treedb_callback(
    treedb_callback_t treedb_callback,
    void *user_data,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *operation,
    json_t *node    // owned
)
{
    BOOL peer_data = __peer_data__;
    __peer_data__ = FALSE;
    int ret = treedb_callback(user_data, tranger, treedb_name, topic_name, operation, node);
    __peer_data__ = peer_data;
    return ret;
}

/*
 *  The append of a node: tranger2_append_record() feeds the topic's rt
 *  lists in the same call, and their callbacks (C_TRANGER's open-rt, which
 *  publishes EV_TRANGER_RECORD_ADDED) are subscribers like those of the
 *  publication: they run as a C caller too.
 */
static inline int append_outside_peer_window(
    json_t *tranger,
    const char *topic_name,
    uint16_t user_flag,
    md2_record_ex_t *md_record,
    json_t *record  // owned
)
{
    BOOL peer_data = __peer_data__;
    __peer_data__ = FALSE;
    int ret = tranger2_append_record(
        tranger,
        topic_name,
        0,  // __t__: if 0 then the time will be set by TimeRanger with now time
        user_flag,
        md_record,
        record
    );
    __peer_data__ = peer_data;
    return ret;
}

/*
 *  The nodes whose delete tells its events: a save of them is refused
 *  (mark_node_deleting()). NOT owned: each delete removes its own.
 */
PRIVATE json_t *nodes_deleting[256];
PRIVATE size_t n_nodes_deleting = 0;
/*
 *  The treedb whose events are MUTED (publish_treedb_event() drops them):
 *  a forced delete unlinking its children, which tells their events itself
 *  (tell_child_unlink()). NULL: none.
 */
PRIVATE json_t *events_muted_treedb = NULL;

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int current_snap_tag(json_t *tranger, const char *treedb_name)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    char path[NAME_MAX];
    snprintf(path, sizeof(path), "treedbs_snaps`%s`activated_snap_tag", treedb_name);

    return (int)kw_get_int(gobj, tranger, path, 0, KW_REQUIRED);
}

/***************************************************************************
 *  The keys of a treedb topic whose records could not be loaded.
 *
 *  A topic is loaded with keyless, BACKWARD tranger2_open_list()s, which
 *  load every key they can and name the keys whose history failed half way
 *  in `load_failed_keys` -- after a restart too: a md2 file the cache build
 *  could not count fails its key the same way (load_key_cache_from_disk).
 *  The rows of a failed key read before the failure were handed over, and
 *  backward they are its NEWEST: the node is in memory when its newest row
 *  was readable, and absent when the damage is there. Either way memory is
 *  all treedb looks at: a create of an absent id would write a new record
 *  over one it never read, a guard that asks "is anything linking this?"
 *  would answer from half of the topic. So the keys are remembered here,
 *  per treedb and topic, until the topic is closed or the key is deleted
 *  (keys_not_loaded() forgets a deleted one), and asked by:
 *      - treedb_create_node(): refuses an id that is one of them.
 *      - treedb_shoot_snap(), treedb_activate_snap(): refuse when __snaps__
 *        has any (which snap is active, or exists, is unknown).
 *      - treedb_shoot_snap(): refuses when one of any topic has no node in
 *        memory, the snap would not have it.
 *      - assets_held_by_snaps(), treedb_gc_files(): fail closed.
 *
 *  A topic that did not open AT ALL (its description on disk refused, its
 *  list not opened) has no keys to name: nothing of it is known, so every
 *  question above is answered as if each of its keys had failed. It is
 *  remembered as `true` in the place of its keys (note_topic_not_loaded()).
 *  Up to 7.44.5 it was not remembered, and read as a topic with no records.
 *
 *  tranger["treedbs_load_failed"][treedb_name][topic_name] = {key: true} | true
 ***************************************************************************/
PRIVATE json_t *keys_not_loaded(json_t *tranger, const char *treedb_name, const char *topic_name)
{
    json_t *registry = json_object_get(tranger, "treedbs_load_failed");
    json_t *per_topic = json_object_get(json_object_get(registry, treedb_name), topic_name);
    if(json_is_true(per_topic)) {
        return per_topic;   // the topic did not open: every key of it
    }

    /*
     *  A key deleted since (tranger2_delete_key(), the documented recovery)
     *  has no records on disk any more: nothing is shadowed by a create of
     *  its id, and nothing it held is unknown. It is forgotten here, the
     *  first time anybody asks: a refusal must not say "has records on disk
     *  that could not be loaded" of a key that has none.
     */
    const char *key; json_t *jn_value; void *tmp;
    json_object_foreach_safe(per_topic, tmp, key, jn_value) {
        json_t *range = tranger2_topic_key_range(tranger, topic_name, key);
        if(!range) {
            hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "A key that did not load has been deleted since: it is not a key that did not load any more",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "key",          "%s", key,
                NULL
            );
            json_object_del(per_topic, key);
        }
        JSON_DECREF(range)
    }
    return per_topic;
}

PRIVATE BOOL topic_loaded_whole(json_t *tranger, const char *treedb_name, const char *topic_name)
{
    json_t *not_loaded = keys_not_loaded(tranger, treedb_name, topic_name);
    return (json_is_true(not_loaded) || json_object_size(not_loaded) > 0)? FALSE: TRUE;
}

/***************************************************************************
 *  An id of the topic with records on disk and no node in memory, or NULL.
 *  Not yours. A key that failed in an OLDER record has its node, with its
 *  newest one: it is not of these. Ask before if the topic opened.
 ***************************************************************************/
PRIVATE const char *id_without_node(json_t *tranger, const char *treedb_name, const char *topic_name)
{
    json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);
    json_t *not_loaded = keys_not_loaded(tranger, treedb_name, topic_name);
    const char *key; json_t *jn_value;
    json_object_foreach(not_loaded, key, jn_value) {
        if(!json_object_get(indexx, key)) {
            return key;
        }
    }
    return NULL;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC BOOL treedb_topic_has_its_nodes(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    json_t *not_loaded = keys_not_loaded(tranger, treedb_name, topic_name);
    if(json_is_true(not_loaded)) {
        return FALSE;
    }
    if(json_object_size(not_loaded) == 0) {
        return TRUE;
    }
    return id_without_node(tranger, treedb_name, topic_name)? FALSE: TRUE;
}

/***************************************************************************
 *  A topic of the treedb that did not open at all, or NULL. Not yours.
 ***************************************************************************/
PRIVATE const char *topic_not_opened(json_t *tranger, const char *treedb_name)
{
    json_t *per_treedb = json_object_get(json_object_get(tranger, "treedbs_load_failed"), treedb_name);
    const char *topic_name; json_t *not_loaded;
    json_object_foreach(per_treedb, topic_name, not_loaded) {
        if(json_is_true(not_loaded)) {
            return topic_name;
        }
    }
    return NULL;
}

PRIVATE void forget_keys_not_loaded(json_t *tranger, const char *treedb_name, const char *topic_name)
{
    json_t *registry = json_object_get(tranger, "treedbs_load_failed");
    if(empty_string(topic_name)) {
        json_object_del(registry, treedb_name);
        return;
    }
    json_object_del(json_object_get(registry, treedb_name), topic_name);
}

PRIVATE json_t *load_failed_of_treedb(json_t *tranger, const char *treedb_name)
{
    json_t *registry = json_object_get(tranger, "treedbs_load_failed");
    if(!registry) {
        registry = json_object();
        json_object_set_new(tranger, "treedbs_load_failed", registry);
    }
    json_t *per_treedb = json_object_get(registry, treedb_name);
    if(!per_treedb) {
        per_treedb = json_object();
        json_object_set_new(registry, treedb_name, per_treedb);
    }
    return per_treedb;
}

/***************************************************************************
 *  A topic that did not open at all. The caller logs it.
 ***************************************************************************/
PRIVATE void note_topic_not_loaded(json_t *tranger, const char *treedb_name, const char *topic_name)
{
    json_object_set_new(load_failed_of_treedb(tranger, treedb_name), topic_name, json_true());
}

/***************************************************************************
 *  A topic of the schema that the open leaves out. One that is on disk has
 *  records that nobody read; one that never was has none, and is not noted.
 ***************************************************************************/
PRIVATE void note_topic_left_out(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    if(topic_is_on_disk(gobj, tranger, topic_name)) {
        note_topic_not_loaded(tranger, treedb_name, topic_name);
    }
}

PRIVATE void note_keys_not_loaded(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *list    // NOT owned, what tranger2_open_list() returned
)
{
    if(!json_is_true(json_object_get(list, "load_failed"))) {
        return;
    }
    json_t *per_treedb = load_failed_of_treedb(tranger, treedb_name);
    json_t *per_topic = json_object_get(per_treedb, topic_name);
    if(!per_topic) {
        per_topic = json_object();
        json_object_set_new(per_treedb, topic_name, per_topic);
    }
    json_t *keys = json_object_get(list, "load_failed_keys");
    int idx; json_t *jn_key;
    json_array_foreach(keys, idx, jn_key) {
        const char *key = json_string_value(jn_key);
        if(key && json_is_object(per_topic)) {  // `true`: another list of the topic did not open
            json_object_set_new(per_topic, key, json_true());
        }
    }

    char *s = json2uglystr(keys);
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", "treedb topic loaded WITHOUT the whole history of keys that cannot be read: "
                              "their node is in memory only if its newest record was read, and a create of those ids is refused",
        "treedb_name",  "%s", treedb_name,
        "topic_name",   "%s", topic_name,
        "keys",         "%s", s? s: "",
        NULL
    );
    GBMEM_FREE(s)
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_topic_pkey2s( // Return list with pkey2s
    json_t *tranger,
    const char *topic_name
)
{
    /*
     *  What the two readers below answer, read directly when `tranger` and
     *  its topics are dicts: the topic's list of pkey2s, or NULL. Asked two
     *  or three times for every update of a node, they walked two paths.
     *  With no flag they log only of a `tranger` that is not a dict, which
     *  goes to them.
     */
    json_t *topics = json_object_get(tranger, "topics");
    if(json_is_object(topics)) {
        if(empty_string(topic_name)) {
            return NULL;
        }
        json_t *topic = json_object_get(topics, topic_name);
        if(!json_is_object(topic)) {
            return NULL;    // see below
        }
        json_t *pkey2s = json_object_get(topic, "pkey2s");
        return json_is_array(pkey2s)? json_incref(pkey2s) : NULL;
    }

    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *topic_desc = kw_get_subdict_value(gobj, tranger, "topics", topic_name, 0, 0);
    if(!json_is_object(topic_desc)) {
        /*  A topic that is not open has no instances: one a hook names and
         *  treedb_open_db() left out (logged there). Asked of NULL, the
         *  reader logged "kw must be list or dict" with no context, on every
         *  delete that walked the hook.  */
        return NULL;
    }
    json_t *list = kw_get_list(gobj, topic_desc, "pkey2s", 0, 0);
    return json_incref(list);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_topic_pkey2s_filter(
    json_t *tranger,
    const char *topic_name,
    json_t *node, // NO owned
    const char *id
)
{
    json_t *jn_filter = json_object();
    json_object_set_new(jn_filter, "id", json_string(id));

    json_t *iter_pkey2s = treedb_topic_pkey2s(tranger, topic_name);
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(iter_pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        json_t *jn_value = json_object_get(node, pkey2_name);  // a name of the schema: a key
        if(jn_value) {
            const char *value = json_string_value(jn_value);
            if(!empty_string(value)) {
                json_object_set(jn_filter, pkey2_name, jn_value);
            }
        }
    }
    json_decref(iter_pkey2s);

    return jn_filter;
}

/***************************************************************************
 *  Reject pkey/node ids that could escape the keys/<id>/ path sink.
 *  The id is forwarded verbatim to tranger2_append_record/tranger2_delete_key
 *  as the record pkey (mkrdir/newfile/rmrdir of keys/<id>/), so it must not
 *  contain a path separator nor be a relative path component.
 ***************************************************************************/
PRIVATE BOOL is_valid_key_name(const char *id)
{
    if(empty_string(id)) {
        return FALSE;
    }
    if(strchr(id, '/') != NULL) {
        return FALSE;          // no path separator
    }
    if(id[0] == '.') {
        return FALSE;          // no '.', '..', or dot-leading (hidden/relative)
    }
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE char *build_id_index_path(
    char *bf,
    int bfsize,
    const char *treedb_name,
    const char *topic_name
)
{
    snprintf(bf, bfsize, "treedbs`%s`%s`id", treedb_name, topic_name);
    return bf;
}

/***************************************************************************
 *  The index `index_name` of a topic (its "id" index, or the index of a
 *  pkey2, named after it), made when it is not there:
 *  tranger.treedbs.<treedb_name>.<topic_name>.<index_name>, walked by KEYS.
 *  A pkey2 name comes from the schema, and as a segment of a kw path a
 *  backtick in it made the index somewhere else than where it is read
 *  (treedb_get_pkey2_index(), by keys).
 *  Return the index, or NULL (logged) if a level is not a dict.
 ***************************************************************************/
PRIVATE json_t *create_topic_index(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *index_name
)
{
    const char *keys[] = {"treedbs", treedb_name, topic_name, index_name, NULL};
    json_t *level = tranger;
    for(int i = 0; keys[i]; i++) {
        json_t *next = json_object_get(level, keys[i]);
        if(!next) {
            next = json_object();
            json_object_set_new(level, keys[i], next);
        } else if(!json_is_object(next)) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "A level of the index of a topic is not a dict",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "index",        "%s", index_name,
                "level",        "%s", keys[i],
                NULL
            );
            return NULL;
        }
        level = next;
    }
    return level;
}

/***************************************************************************
 *  The yuno in the ids of the lists of a treedb: `<role>^<name>-`, or
 *  `<role>-` for a yuno with no name, or nothing out of a yuno (treedb_list
 *  runs without one). A replica names a directory of the store after the
 *  id of each list, `<topic>/disks/<id>/`, and the rest of the id is unique
 *  inside ONE process only: up to 7.27.10 every yuno of a realm that reads
 *  the realm's authz store as a replica had the same directory, the open of
 *  one wiped what the others had pending, and the close of one took the
 *  directory away from the rest. The yuno is the same at each start, so a
 *  restart takes its own directory back, as it did.
 *
 *  Its parts go straight into the snprintf() of the id (LIST_ID_YUNO_FMT),
 *  never through a buffer of their own: such a buffer cut a long yuno and
 *  logged an ERROR at every id built, while the length of the whole id --
 *  checked where it is used -- is what refuses it.
 ***************************************************************************/
typedef struct {
    const char *role;
    const char *caret;
    const char *name;
    const char *dash;
} list_id_yuno_t;

#define LIST_ID_YUNO_FMT        "%s%s%s%s"
#define LIST_ID_YUNO_ARGS(y)    (y).role, (y).caret, (y).name, (y).dash

PRIVATE list_id_yuno_t list_id_yuno(void)
{
    list_id_yuno_t y = {"", "", "", ""};
    const char *role = gobj_yuno_role();
    if(empty_string(role)) {
        return y;
    }
    y.role = role;
    y.dash = "-";
    const char *name = gobj_yuno_name();
    if(!empty_string(name)) {
        y.caret = "^";
        y.name = name;
    }
    return y;
}

/***************************************************************************
 *  The id of the list that loads an index of a topic (the "id" index is
 *  named by the topic's tkey, a pkey2 index by the pkey2), as
 *  snprintf() writes it: the length it needs, without its NUL, is
 *  returned. It goes in a char[NAME_MAX], and a replica names a directory
 *  after it: an id that does not fit is refused at the create of the
 *  topic (check_list_ids_of_new_topic()), it was cut, and two lists of
 *  the topic shared one id.
 ***************************************************************************/
PRIVATE int build_topic_list_id(
    char *bf,
    size_t bfsize,
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *index_key   // the tkey, or the pkey2
)
{
    list_id_yuno_t yuno = list_id_yuno();
    if(gobj) {
        return snprintf(bf, bfsize, "treedb-" LIST_ID_YUNO_FMT "%s-%s-%s-%s-%s",
            LIST_ID_YUNO_ARGS(yuno),
            gobj_gclass_name(gobj),
            gobj_name(gobj),
            treedb_name,
            topic_name,
            index_key
        );
    }
    return snprintf(bf, bfsize, "treedb-" LIST_ID_YUNO_FMT "%s-%s-%s",
        LIST_ID_YUNO_ARGS(yuno),
        treedb_name,
        topic_name,
        index_key
    );
}

/***************************************************************************
 *  The id of the list that loads a system topic of a treedb (__snaps__,
 *  __graphs__): build_topic_list_id() with no key, as snprintf() writes
 *  it: the length it needs, without its NUL, is returned. One longer than
 *  NAME_MAX is refused by tranger2_open_list(): treedb_open_db() refuses a
 *  treedb whose ids do not fit before it makes anything
 *  (system_list_ids_fit()).
 ***************************************************************************/
PRIVATE int build_system_list_id(
    char *bf,
    size_t bfsize,
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name
)
{
    list_id_yuno_t yuno = list_id_yuno();
    if(gobj) {
        return snprintf(bf, bfsize, "treedb-" LIST_ID_YUNO_FMT "%s-%s-%s-%s",
            LIST_ID_YUNO_ARGS(yuno),
            gobj_gclass_name(gobj),
            gobj_name(gobj),
            treedb_name,
            topic_name
        );
    }
    return snprintf(bf, bfsize, "treedb-" LIST_ID_YUNO_FMT "%s-%s",
        LIST_ID_YUNO_ARGS(yuno),
        treedb_name,
        topic_name
    );
}

/***************************************************************************
 *  The ids of the lists of the system topics of a treedb (__snaps__,
 *  __graphs__) are NAME_MAX at most: tranger2_open_list() refuses a longer
 *  one, and the treedb opened without them -- the active snap unknown, and
 *  each topic of it refused or opened with its ids cut. They hold the yuno
 *  (7.28.4) and the tranger's gobj, so in a yuno a name of about 100 bytes
 *  was enough. FALSE, logged, when one does not fit.
 ***************************************************************************/
PRIVATE BOOL system_list_ids_fit(hgobj gobj, const char *treedb_name)
{
    static const char *system_topics[] = {"__snaps__", "__graphs__"};
    for(size_t i = 0; i < sizeof(system_topics)/sizeof(system_topics[0]); i++) {
        char rt_id[2*NAME_MAX];
        int len = build_system_list_id(rt_id, sizeof(rt_id), gobj, treedb_name, system_topics[i]);
        if(len < 0 || len > NAME_MAX) {
            /*  One conversion: the logger writes the key once per conversion  */
            list_id_yuno_t yuno = list_id_yuno();
            json_t *jn_yuno = json_sprintf("%s%s%s", yuno.role, yuno.caret, yuno.name);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "treedb name too long for the ids of its lists",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", system_topics[i],
                "yuno",         "%s", jn_yuno? json_string_value(jn_yuno) : "?",
                "length",       "%d", len,
                "max",          "%d", NAME_MAX,
                NULL
            );
            JSON_DECREF(jn_yuno)
            gobj_log_set_last_message(
                "treedb name too long for the ids of its lists (%d bytes, %d at most)",
                len, NAME_MAX
            );
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The string a record holds in the field `field`, a name that comes from
 *  the schema (a pkey2): read as a KEY, never as a kw path -- a backtick in
 *  the name split it, and the value was read from somewhere else. As
 *  kw_get_str(): an absent or null field is the default, and a value that
 *  is not a string is said (the record's data: a WARNING inside the peer
 *  window).
 ***************************************************************************/
PRIVATE const char *field_str_by_key(
    hgobj gobj,
    json_t *record,
    const char *field,
    const char *default_value
)
{
    json_t *jn_value = json_object_get(record, field);
    if(json_is_string(jn_value)) {
        return json_string_value(jn_value);
    }
    if(!json_absent(jn_value)) {
        log_data_fault(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "A secondary key field must be a string",
            "field",        "%s", field,
            NULL
        );
    }
    return default_value;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL treedb_is_treedbs_topic(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    if(!treedb_get_id_index(tranger, treedb_name, topic_name)) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  TWO name rules:
 *  - a treedb or topic NAME is a directory and a key: THE name rule of
 *    timeranger2 (tranger2_name_is_identifier(): not empty, not "." or "..",
 *    no '/', no '`');
 *  - a COLUMN name (a column id, a hook, an fkey) is only a key, and a
 *    segment of the kw paths built from it: not empty, no '`'
 *    (treedb_col_name_is_identifier()). '/' never broke a column.
 *  Unchecked, `a`b` was created as a path (treedbs.a.b) and looked up as a
 *  key (never found), and a topic name `users`id` reached the id index of
 *  `users`.
 ***************************************************************************/
PRIVATE BOOL name_is_identifier(
    hgobj gobj,
    const char *name,
    const char *what,
    const char *caller
)
{
    if(!tranger2_name_is_identifier(name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", caller,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid name: empty, '.', '..', '/' or '`' not allowed",
            "what",         "%s", what,
            "name",         "%.64s", name?name:"",
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

PRIVATE BOOL col_name_is_identifier(
    hgobj gobj,
    const char *name,
    const char *what,
    const char *caller
)
{
    if(!treedb_col_name_is_identifier(name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", caller,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid column name: empty or '`' not allowed",
            "what",         "%s", what,
            "name",         "%.64s", name?name:"",
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The name rule of a column, a hook or an fkey
 ***************************************************************************/
PUBLIC BOOL treedb_col_name_is_identifier(const char *name)
{
    if(empty_string(name) || strchr(name, '`') != NULL) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 * PUBLIC to use in tests
 ***************************************************************************/
PUBLIC json_t *treedb_get_id_index( // WARNING Return is NOT YOURS
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    /*  By keys: the names come from the callers (a delete-topic, a
     *  lookup), and as a path a topic `users`id` reached another index.  */
    json_t *indexx = json_object_get(
        json_object_get(
            json_object_get(json_object_get(tranger, "treedbs"), treedb_name),
            topic_name
        ),
        "id"
    );
    return json_is_object(indexx)? indexx : NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *treedb_get_pkey2_index( // Return is NOT YOURS
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *pkey2_name
)
{
    // De momento sin claves combinadas, el nombre de la pkey es el nombre del field
    /*  By keys, as treedb_get_id_index().  */
    json_t *indexy = json_object_get(
        json_object_get(
            json_object_get(json_object_get(tranger, "treedbs"), treedb_name),
            topic_name
        ),
        pkey2_name
    );
    return json_is_object(indexy)? indexy : NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *get_key2_value(
    json_t *tranger,
    const char *topic_name,
    const char *pkey2_name,
    json_t *kw
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    // combined no, de momento solo claves simples
    return field_str_by_key(gobj, kw, pkey2_name, "");
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *exist_primary_node(
    json_t *indexx,
    const char *key
)
{
    // HACK tranger keys have a maximum length
    char key_[RECORD_KEY_VALUE_MAX];
    snprintf(key_, sizeof(key_), "%s", key);
    return json_object_get(indexx, key_);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int add_primary_node(
    json_t *indexx,
    const char *key,
    json_t *node // incref
)
{
    // HACK tranger keys have a maximum length
    char key_[RECORD_KEY_VALUE_MAX];
    snprintf(key_, sizeof(key_), "%s", key);
    return json_object_set(indexx, key_, node);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int delete_primary_node(
    json_t *indexx,
    const char *key
)
{
    // HACK tranger keys have a maximum length
    char key_[RECORD_KEY_VALUE_MAX];
    snprintf(key_, sizeof(key_), "%s", key);
    return json_object_del(indexx, key_);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *exist_secondary_node(
    json_t *indexy,
    const char *key,
    const char *key2
)
{
    // HACK tranger keys have a maximum length
    char key_[RECORD_KEY_VALUE_MAX];
    snprintf(key_, sizeof(key_), "%s", key);

    /*  Keys, not paths: an id or a pkey2 value may hold the path
     *  delimiter, and read as a path `k`b` looked inside the entry of `k`.  */
    json_t *instances = json_object_get(indexy, key_);
    if(!json_is_object(instances)) {
        return NULL;
    }
    return json_object_get(instances, key2);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int add_secondary_node(
    json_t *indexy,
    const char *key,
    const char *key2,
    json_t *node // incref
)
{
    // HACK tranger keys have a maximum length
    char key_[RECORD_KEY_VALUE_MAX];
    snprintf(key_, sizeof(key_), "%s", key);

    /*  Keys, not paths (see exist_secondary_node()): written as a path,
     *  the instances of `k`b` went INSIDE the index entry of `k`.  */
    json_t *instances = json_object_get(indexy, key_);
    if(!instances) {
        instances = json_object();
        if(json_object_set_new(indexy, key_, instances) < 0) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "cannot add the pkey2 index entry of a node",
                "id",           "%s", key_,
                NULL
            );
            return -1;
        }
    } else if(!json_is_object(instances)) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "the pkey2 index entry of a node is not a dict",
            "id",           "%s", key_,
            NULL
        );
        return -1;
    }
    if(json_object_set(instances, key2, node) < 0) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "cannot add an instance to the pkey2 index",
            "id",           "%s", key_,
            "key2",         "%s", key2,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int delete_secondary_node(
    json_t *indexy,
    const char *key,
    const char *key2
)
{
    // HACK tranger keys have a maximum length
    char key_[RECORD_KEY_VALUE_MAX];
    snprintf(key_, sizeof(key_), "%s", key);

    /*  Keys, not paths (see exist_secondary_node()).  */
    json_t *instances = json_object_get(indexy, key_);
    if(!json_is_object(instances) || !json_object_get(instances, key2)) {
        return -1;  // The caller logs (it knows what it was deleting)
    }
    json_object_del(instances, key2);
    return 0;
}

/***************************************************************************
 *  Return the treedb meta-schema, parsed.
 *
 *  `treedb_system_schema` (see kernel/c/timeranger2/src/treedb_system_schema.{c,h})
 *  is the single source of truth for how a schema is stored: the treedbs, the
 *  topics they hold and the columns those topics declare. This helper hands it
 *  over whole; `_treedb_create_topic_cols_desc()` below derives the user-column
 *  descriptor from it, and c_treedb (root-linux) materializes the __system__
 *  treedb with it.
 *
 *  Ownership: the returned json_t belongs to the caller. Parse-each-call on
 *  purpose — a cached static json_t would outlive gobj_end() and be reported
 *  as a leak under CONFIG_DEBUG_TRACK_MEMORY.
 ***************************************************************************/
PUBLIC json_t *treedb_create_system_schema(void)
{
    helper_quote2doublequote(treedb_system_schema);   // idempotent
    return legalstring2json(treedb_system_schema, TRUE); // Error already logged
}

/***************************************************************************
 *  Build the meta-schema for treedb column descriptors.
 *
 *  Single source of truth is the `cols` topic of `treedb_system_schema`
 *  (see kernel/c/timeranger2/src/treedb_system_schema.{c,h}). This helper
 *  parses that schema, extracts `topics[id=cols].cols` and returns it as
 *  the array-of-objects shape that callers expect (each entry carries its
 *  `id` as a regular field).
 *
 *  That topic is the STORAGE schema of the __system__ treedb, so it is not
 *  literally the descriptor of a user column: it keys columns by their
 *  qualified name (`id`) and holds the bare column name in `value`, because
 *  a column name is unique only inside its topic. The descriptor is
 *  therefore derived —
 *  `value` becomes `id`, and the fields that exist only to store a column
 *  in the __system__ treedb are skipped. Adding a storage-only field to
 *  the `cols` topic without listing it here leaks it into every user
 *  schema validation.
 *
 *  Ownership: the returned json_t belongs to the caller (matches the
 *  prior json_pack-based contract). Parse-each-call on purpose — keeps
 *  the function leak-free under CONFIG_DEBUG_TRACK_MEMORY; callers that
 *  hit it on hot paths already cache the result themselves (see
 *  topic_cols_desc in this file and in tr_msg2db.c).
 ***************************************************************************/
PUBLIC json_t *_treedb_create_topic_cols_desc(void)
{
    json_t *jn_schema = treedb_create_system_schema();
    if(!jn_schema) {
        return NULL;    // Error already logged
    }

    json_t *jn_cols_topic = NULL;
    size_t idx;
    json_t *jn_topic;
    json_array_foreach(json_object_get(jn_schema, "topics"), idx, jn_topic) {
        const char *id = json_string_value(json_object_get(jn_topic, "id"));
        if(id && strcmp(id, "cols") == 0) {
            jn_cols_topic = jn_topic;
            break;
        }
    }
    if(!jn_cols_topic) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "treedb_system_schema has no 'cols' topic",
            NULL
        );
        json_decref(jn_schema);
        return NULL;
    }

    /*
     *  Storage-only fields of the `cols` topic: the qualified pkey, the
     *  fkey back to `topics`, the place the column occupies among its
     *  siblings, and the editor geometry. They describe how a column is
     *  STORED in the __system__ treedb, never what a user column may
     *  declare -- `order` least of all: in a schema the order of a column
     *  IS its position in the dict, and a column carrying its own index
     *  would put the same fact in two places that can disagree.
     */
    static const char *storage_only[] = {"id", "topics", "order", "_geometry", NULL};

    json_t *topic_cols_desc_ = json_array(); // Avoid declaration shadows a variable in the global scope
    const char *col_id;
    json_t *jn_col;
    json_object_foreach(json_object_get(jn_cols_topic, "cols"), col_id, jn_col) {
        if(str_in_list(storage_only, col_id, TRUE)) {
            continue;
        }
        json_t *entry = json_deep_copy(jn_col);
        /*
         *  HACK The name of a column is its pkey2 `value`; as a descriptor
         *  it is the `id` every caller looks the column up by.
         */
        json_object_set_new(
            entry,
            "id",
            json_string(strcmp(col_id, "value")==0? "id":col_id)
        );
        json_array_append_new(topic_cols_desc_, entry);
    }
    json_decref(jn_schema);

    return topic_cols_desc_;
}

/***************************************************************************
    Open tree db (Remember previously open tranger_startup())

    Tree of nodes of data. Node's data contains attributes, in json.

    The nodes are linked with relation parent->child
    in pure-child or multi-parent mode.
    The tree in json too.

    HACK Conventions:
        1) the pkey of all topics must be "id".
        2) the "id" field (primary key) MUST be a string.

    Option "persistent"
        Try to load the schema from file
        File has precedence.
        Once saved,
            if you want to change the schema
            then you must change the schema_version and topic_version

    Return a dict inside of tranger with path "treedbs`{treedb_name}" DO NOT use it directly

 ***************************************************************************/
PUBLIC json_t *treedb_open_db( // WARNING Return IS NOT YOURS!
    json_t *tranger,
    const char *treedb_name_,
    json_t *jn_schema,  // owned
    const char *options // "persistent"
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    char treedb_name[NAME_MAX];
    int name_len = snprintf(treedb_name, sizeof(treedb_name), "%s", treedb_name_? treedb_name_ : "");
    if(name_len < 0 || (size_t)name_len >= sizeof(treedb_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "treedb_name longer than NAME_MAX",
            "length",       "%d", name_len,
            NULL
        );
        JSON_DECREF(jn_schema)
        return 0;
    }
    char *p = strstr(treedb_name, ".treedb_schema.json");
    if(p) {
        *p = 0;
    }

    BOOL master = kw_get_bool(gobj, tranger, "master", 0, KW_REQUIRED);

    if(empty_string(treedb_name)) {
        gobj_log_error(gobj,0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "treedb_name NULL",
            NULL
        );
        JSON_DECREF(jn_schema)
        return 0;
    }
    if(!name_is_identifier(gobj, treedb_name, "treedb_name", __FUNCTION__)) {
        JSON_DECREF(jn_schema)
        return 0;   // Error already logged
    }
    if(!system_list_ids_fit(gobj, treedb_name)) {
        JSON_DECREF(jn_schema)
        return 0;   // Error already logged
    }

    char schema_filename[NAME_MAX + sizeof(".treedb_schema.json")];
    snprintf(schema_filename, sizeof(schema_filename), "%s.treedb_schema.json",
        treedb_name
    );

    /*
     *  NAME_MAX*2 up to 7.29.3: a store directory of some 490 bytes cut
     *  the path, the schema file was not found, and the literal was taken
     *  as a first creation
     */
    char schema_full_path[PATH_MAX];
    if(!build_path(schema_full_path, sizeof(schema_full_path),
            kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
            schema_filename,
            NULL)) {
        JSON_DECREF(jn_schema)
        return 0;   // Error already logged
    }

    /*
     *  Versions are json_int_t end to end: cut to an int, 2147483648 read
     *  as a NEGATIVE version, older than any file, and the literal C_TREEDB
     *  had decided to install never was
     */
    json_int_t schema_new_version = jn_schema?
        kw_get_int(gobj, jn_schema, "schema_version", 0, KW_WILD_NUMBER) :
        0;
    json_int_t schema_version = schema_new_version;

    /*
     *  "impose": the schema passed wins over a NEWER one on disk too, and so
     *  does each of its topics -- the caller is reverting changes made to the
     *  schema outside the code.
     */
    BOOL imposing = (master && jn_schema && options && strstr(options, "impose"))?
        TRUE: FALSE;

    if(options && strstr(options,"persistent")) {
        do {
            BOOL recreating = FALSE;
            if(file_exists(schema_full_path, 0)) {
                /*
                 *  A master with a literal opens without the file, so a file
                 *  that cannot be read does not end the process, whatever
                 *  on_critical_error says
                 */
                json_t *old_jn_schema = load_json_from_file(
                    gobj,
                    schema_full_path,
                    "",
                    (master && jn_schema)? 0 :
                        kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED)
                );
                if(!old_jn_schema && !imposing) {
                    /*
                     *  Its version is unknown, and it can be a schema newer
                     *  than the literal (apply-schema): it is not written over
                     */
                    if(!master) {
                        JSON_DECREF(jn_schema)
                    }
                    if(jn_schema) {
                        gobj_log_error(gobj, 0,
                            "function",         "%s", __FUNCTION__,
                            "msgset",           "%s", MSGSET_TREEDB,
                            "msg",              "%s", "The schema file cannot be read: the treedb opens with the schema of the code, and the file is left as it is",
                            "treedb_name",      "%s", treedb_name,
                            "schema_version",   "%lld", (long long)schema_new_version,
                            "schema_file",      "%s", schema_full_path,
                            NULL
                        );
                    }
                    break;
                }
                json_int_t schema_old_version = old_jn_schema? kw_get_int(
                    gobj,
                    old_jn_schema,
                    "schema_version",
                    0,
                    KW_WILD_NUMBER
                ): -1;      // imposing, over a file that cannot be read
                if(!master || schema_new_version == schema_old_version ||
                    (schema_new_version < schema_old_version && !imposing)
                ) {
                    JSON_DECREF(jn_schema)
                    jn_schema = old_jn_schema;
                    schema_version = schema_old_version;
                    break; // Nothing to do
                } else {
                    if(schema_new_version < schema_old_version) {
                        gobj_log_info(gobj, 0,
                            "function",         "%s", __FUNCTION__,
                            "msgset",           "%s", MSGSET_INFO,
                            "msg",              "%s", "Imposing TreeDB schema from C over a newer one",
                            "treedb_name",      "%s", treedb_name,
                            "schema_version",   "%lld", (long long)schema_new_version,
                            "stored_version",   "%lld", (long long)schema_old_version,
                            NULL
                        );
                    }
                    recreating = TRUE;
                    schema_version = schema_new_version;
                    JSON_DECREF(old_jn_schema)
                }
            }
            gobj_log_info(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_INFO,
                "msg",              "%s", recreating?"Re-Creating TreeDB schema file":"Creating TreeDB schema file",
                "treedb_name",      "%s", treedb_name,
                "schema_version",   "%lld", (long long)schema_new_version,
                "schema_file",      "%s", schema_full_path,
                NULL
            );
            json_t *jn_schema_file = json_deep_copy(jn_schema);
            strip_fkey_marks(jn_schema_file);   /*  derived, never written  */
            tr2_replace_store_json(gobj, tranger, schema_filename, jn_schema_file);   // jn_schema_file owned. Error already logged

        } while(0);

        if(!jn_schema) {
            gobj_log_error(gobj,0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot load TreeDB schema from file",
                "treedb_name",  "%s", treedb_name,
                "schema_file",  "%s", schema_full_path,
                NULL
            );
            return 0;
        }
    } else if(!jn_schema) {
        gobj_log_error(gobj,0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "TreeDB without schema",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        return 0;
    }

    /*--------------------------------*
     *      Create desc of cols
     *--------------------------------*/
    // HACK incref/decref by each treedb_open_db/treedb_close_db
    if(!topic_cols_desc) {
        topic_cols_desc = _treedb_create_topic_cols_desc();
    } else {
        JSON_INCREF(topic_cols_desc)
    }

    /*
     *  At least 'topics' must be.
     */
    json_t *jn_schema_topics = kwid_new_list(gobj, jn_schema, 0, "topics");
    if(!jn_schema_topics) {
        gobj_log_error(gobj,0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "No topics found",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        // HACK undo the incref/create above (no close_db pairs a failed open)
        if(topic_cols_desc && topic_cols_desc->refcount > 1) {
            json_decref(topic_cols_desc);
        } else {
            JSON_DECREF(topic_cols_desc);
        }
        JSON_DECREF(jn_schema)
        return 0;
    }

    /*
     *  The tree is built in tranger, check if already exits
     */
    json_t *treedb = KWID_GET_BY_KEYS(gobj, tranger, 0, "treedbs", treedb_name);
    if(treedb) {
        gobj_log_error(gobj,0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "TreeDB ALREADY opened",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        // HACK undo the incref/create above (no close_db pairs a failed open)
        if(topic_cols_desc && topic_cols_desc->refcount > 1) {
            json_decref(topic_cols_desc);
        } else {
            JSON_DECREF(topic_cols_desc);
        }
        JSON_DECREF(jn_schema_topics)
        JSON_DECREF(jn_schema)
        return 0;
    }

    /*------------------------------*
     *  Create the root of treedb
     *------------------------------*/
    json_t *treedbs = kw_get_dict(gobj, tranger, "treedbs", json_object(), KW_CREATE);
    treedb = kw_get_dict(gobj, treedbs, treedb_name, json_object(), KW_CREATE);
    kw_get_int(gobj, treedb, "__schema_version__", schema_version, KW_CREATE|KW_WILD_NUMBER);

    /*-------------------------------*
     *  Create "system" topics:
     *      __snaps__
     *-------------------------------*/
    char *snaps_topic_name = "__snaps__";
    int snaps_topic_version = 3;
    json_t *jn_snaps_topic_var = json_object();
    json_object_set_new(jn_snaps_topic_var, "topic_version", json_integer(snaps_topic_version));
    json_object_set_new(jn_snaps_topic_var, "system_topic", json_true()); // cannot be deleted

    json_t *tag_snaps_schema = json_pack(
        "{s:{s:s, s:s, s:i, s:s, s:[s,s,s]},"       /* id */
            "s:{s:s, s:s, s:i, s:s, s:[s,s]},"      /* name */
            "s:{s:s, s:s, s:i, s:s, s:[s,s]},"      /* date (string!!!) */
            "s:{s:s, s:s, s:i, s:s, s:[s,s]},"      /* active */
            "s:{s:s, s:s, s:i, s:s, s:[s]}}",       /* description */
        "id",
            "id", "id",
            "header", "Id",
            "fillspace", 8,
            "type", "string",
            "flag",
                "persistent","required","rowid",

        "name",
            "id", "name",
            "header", "Name",
            "fillspace", 28,
            "type", "string",
            "flag",
                "persistent", "required",
        "date",
            "id", "date",
            "header", "Date",
            "fillspace", 28,
            "type", "string",
            "flag",
                "persistent", "required",
        "active",
            "id", "active",
            "header", "Active",
            "fillspace", 8,
            "type", "boolean",
            "flag",
                "persistent", "required",
        "description",
            "id", "description",
            "header", "Description",
            "fillspace", 40,
            "type", "string",
            "flag",
                "persistent"
    );
    if(!tag_snaps_schema) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Bad __snaps__ json schema",
            NULL
        );
    }

    json_t *snaps_topic = tranger2_create_topic( // System topic
        tranger,    // If topic exists then only needs (tranger,name) parameters
        snaps_topic_name,
        "id",
        "",
        NULL,
        sf_string_key,
        tag_snaps_schema,
        jn_snaps_topic_var
    );
    if(snaps_topic) {
        json_object_set_new(snaps_topic, "system_topic", json_true());
        json_object_set_new(snaps_topic, "schema_owner", json_string("treedb"));
    }

    if(parse_schema_cols(
        topic_cols_desc,
        kwid_new_list(gobj, snaps_topic, KW_VERBOSE, "cols")
    )<0) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "parse_schema_cols failed",
            "schema",       "%s", "__snaps__",
            NULL
        );
    }

    /*-------------------------------*
     *  Create "system" topics:
     *      __graphs__
     *-------------------------------*/
    char *graphs_topic_name = "__graphs__";
    int graphs_topic_version = 12;
    json_t *jn_graphs_topic_var = json_object();
    json_object_set_new(jn_graphs_topic_var, "topic_version", json_integer(graphs_topic_version));
    json_object_set_new(jn_graphs_topic_var, "system_topic", json_true()); // cannot be deleted

    json_t *tag_graphs_schema = json_pack(
        "{s:{s:s, s:s, s:i, s:s, s:[s,s,s]},"           /* id */
            "s:{s:s, s:s, s:i, s:s, s:[s,s,s]},"        /* topic */
            "s:{s:s, s:s, s:i, s:s, s:[s,s]},"          /* active */
            "s:{s:s, s:s, s:i, s:s, s:[s,s,s,s]},"      /* time */
            "s:{s:s, s:s, s:i, s:s, s:[s,s]}}",         /* properties */
        "id",
            "id", "id",
            "header", "RowId",
            "fillspace", 9,
            "type", "string",
            "flag",
                "persistent","required","rowid",

        "topic",
            "id", "topic",
            "header", "Topic",
            "fillspace", 28,
            "type", "string",
            "flag",
                "persistent", "required", "writable",
        "active",
            "id", "active",
            "header", "Active",
            "fillspace", 8,
            "type", "boolean",
            "flag",
                "persistent", "writable",
        "time",
            "id", "time",
            "header", "Time",
            "fillspace", 28,
            "type", "integer",
            "flag",
                "persistent", "time", "now", "writable",
        "properties",
            "id", "properties",
            "header", "Properties",
            "fillspace", 40,
            "type", "blob",
            "flag",
                "persistent", "writable"
    );
    if(!tag_graphs_schema) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Bad __graphs__ json schema",
            NULL
        );
    }

    json_t *graphs_topic = tranger2_create_topic( // System topic
        tranger,    // If topic exists then only needs (tranger,name) parameters
        graphs_topic_name,
        "id",
        "",
        NULL,
        sf_string_key,
        tag_graphs_schema,
        jn_graphs_topic_var
    );
    if(graphs_topic) {
        json_object_set_new(graphs_topic, "system_topic", json_true());
        json_object_set_new(graphs_topic, "schema_owner", json_string("treedb"));
    }

    if(parse_schema_cols(
        topic_cols_desc,
        kwid_new_list(gobj, graphs_topic, KW_VERBOSE, "cols")
    )<0) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "parse_schema_cols failed",
            "schema",       "%s", "__graphs__",
            NULL
        );
    }

    /*------------------------------*
     *  Open "system" lists:
     *      __snaps__
     *------------------------------*/
    char rt_id[2*NAME_MAX];
    if(1) {
        char path[NAME_MAX*2];
        build_id_index_path(path, sizeof(path), treedb_name, snaps_topic_name);
        kw_get_dict_value(gobj, tranger, path, json_object(), KW_CREATE);

        build_system_list_id(rt_id, sizeof(rt_id), gobj, treedb_name, snaps_topic_name);  // fits: system_list_ids_fit()

        json_t *match_cond = json_pack("{s:b, s:s, s:I}",
            "backward", 1,
            "rkey", "",
            "load_record_callback", (json_int_t)(uintptr_t)load_id_callback
        );
        json_t *jn_extra = json_pack("{s:s}",
            "treedb_name", treedb_name
        );
        forget_keys_not_loaded(tranger, treedb_name, snaps_topic_name);
        json_t *snaps_list = tranger2_open_list(
            tranger,
            snaps_topic_name,
            match_cond,     // owned
            jn_extra,       // owned
            rt_id,          // rt_id
            !master,        // rt_by_disk
            treedb_name     // creator
        );
        if(!snaps_list) {
            note_topic_not_loaded(tranger, treedb_name, snaps_topic_name);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "__snaps__ did not open: the active snap is unknown, "
                                      "shoot-snap, activate-snap, gc-files and the delete of a node refuse",
                "treedb_name",  "%s", treedb_name,
                NULL
            );
        } else if(json_is_true(json_object_get(snaps_list, "load_failed"))) {
            /*
             *  A snap that did not load may be the ACTIVE one: the treedb
             *  is then loaded from the live records, not from the photo.
             *  Nothing here can tell; shoot, activate and the gc of the
             *  assets refuse until __snaps__ loads whole.
             */
            note_keys_not_loaded(gobj, tranger, treedb_name, snaps_topic_name, snaps_list);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "__snaps__ loaded without some snaps: the active snap is unknown, "
                                      "shoot-snap, activate-snap and gc-files refuse",
                "treedb_name",  "%s", treedb_name,
                NULL
            );
        }
        if(snaps_list) {
            feed_id_list(snaps_list, master);
        }
    }

    /*------------------------------*
     *  Get snap tab
     *------------------------------*/
    json_t *treedb_snaps = kw_get_dict(gobj, tranger, "treedbs_snaps", json_object(), KW_CREATE);

    uint32_t snap_tag = 0;
    treedb_get_activated_snap_tag(
        gobj,
        tranger,
        treedb_name,
        &snap_tag
    );
    if(snap_tag) {
        char temp[80];
        snprintf(temp, sizeof(temp), "loading snap_tag %d", snap_tag);
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", temp,
            "snap_tag",     "%d", (int)snap_tag,
            NULL
        );
    }

    // Save current snap tag
    json_t *treedb_snap = kw_get_dict(gobj, treedb_snaps, treedb_name, json_object(), KW_CREATE);
    json_object_set_new(treedb_snap, "activated_snap_tag", json_integer(snap_tag));

    /*------------------------------*
     *  Open "system" lists:
     *      __graphs__
     *------------------------------*/
    if(1) {
        char path[NAME_MAX*2];
        build_id_index_path(path, sizeof(path), treedb_name, graphs_topic_name);
        kw_get_dict_value(gobj, tranger, path, json_object(), KW_CREATE);

        build_system_list_id(rt_id, sizeof(rt_id), gobj, treedb_name, graphs_topic_name); // fits: system_list_ids_fit()

        json_t *match_cond = json_pack("{s:b, s:s, s:I}",
            "backward", 1,
            "rkey", "",
            "load_record_callback", (json_int_t)(uintptr_t)load_id_callback
        );
        /*
         *  How the treedb was ARRANGED is part of the photo: an activated
         *  snap reads back the layout it froze, the same way it reads back
         *  the records (treedb_create_topic() below). A snap shot before
         *  anything was arranged holds no layout, and the graph comes back
         *  to the automatic one -- which is what that photo looked like.
         */
        if(snap_tag) {
            json_object_set_new(match_cond, "user_flag", json_integer(snap_tag));
        }
        json_t *jn_extra = json_pack("{s:i, s:s}",
            "snap_tag", (int)snap_tag,
            "treedb_name", treedb_name
        );
        forget_keys_not_loaded(tranger, treedb_name, graphs_topic_name);
        json_t *graphs_list = tranger2_open_list(
            tranger,
            graphs_topic_name,
            match_cond,     // owned
            jn_extra,       // owned
            rt_id,          // rt_id
            !master,        // rt_by_disk
            treedb_name     // creator
        );
        if(!graphs_list) {
            note_topic_not_loaded(tranger, treedb_name, graphs_topic_name);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "tranger2_open_list() failed",
                "treedb_name",  "%s", treedb_name,
                "topic_name",    "%s", "__graphs__",
                NULL
            );
        } else {
            note_keys_not_loaded(gobj, tranger, treedb_name, graphs_topic_name, graphs_list);
            feed_id_list(graphs_list, master);
        }
    }


    /*------------------------------*
     *  Create "user" topics
     *------------------------------*/
    int idx;
    json_t *schema_topic;
    const char *main_topic_marked = NULL;
    if(imposing) {
        json_object_set_new(tranger, "__schema_imposing__", json_true());
    }
    json_array_foreach(jn_schema_topics, idx, schema_topic) {
        const char *topic_name = kw_get_str(gobj, schema_topic, "topic_name", "", 0);
        if(empty_string(topic_name)) {
            topic_name = kw_get_str(gobj, schema_topic, "id", "", 0);
            if(empty_string(topic_name)) {
                gobj_log_error(gobj,0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Schema topic without id/topic_name",
                    "treedb_name",  "%s", treedb_name,
                    "schema_topic", "%j", schema_topic,
                    NULL
                );
                continue;
            }
        }
        const char *pkey = kw_get_str(gobj, schema_topic, "pkey", "", 0);
        if(strcmp(pkey, "id")!=0) {
            gobj_log_error(gobj,0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Schema topic without pkey=id",
                "treedb_name",  "%s", treedb_name,
                "schema_topic", "%j", schema_topic,
                NULL
            );
            note_topic_left_out(gobj, tranger, treedb_name, topic_name);
            continue;
        }
        const char *system_flag = kw_get_str(gobj, schema_topic, "system_flag", "", 0);
        if(strcmp(system_flag, "sf_string_key")!=0) {
            gobj_log_error(gobj,0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Schema topic without system_flag=sf_string_key",
                "treedb_name",  "%s", treedb_name,
                "schema_topic", "%j", schema_topic,
                NULL
            );
            note_topic_left_out(gobj, tranger, treedb_name, topic_name);
            continue;
        }
        json_int_t topic_version = kw_get_int(gobj, schema_topic, "topic_version", 0, KW_WILD_NUMBER);
        const char *topic_tkey = kw_get_str(gobj, schema_topic, "tkey", "", 0);
        json_t *pkey2s = kw_get_dict_value(gobj, schema_topic, "pkey2s", 0, 0);
        BOOL system_topic = kw_get_bool(gobj, schema_topic, "system_topic", 0, 0);

        /*  A copy without the fkey marks: they are derived (see
         *  strip_fkey_marks), and these cols are what topic_cols.json is
         *  written from.  */
        json_t *schema_cols = kwid_new_dict(gobj, schema_topic, KW_VERBOSE, "cols");

        /*
         *  A topic (or a column) of a schema written before the name rule
         *  reached treedb (SDK 7.26.9) can break it. It is left out with an
         *  error, not the CRITICAL below: that one is exit(0) of the yuno by
         *  default, and a name is not a broken store. Its data stays on disk,
         *  unreachable until the topic is renamed.
         */
        BOOL names_ok = tranger2_name_is_identifier(topic_name);
        const char *bad_col = NULL;
        const char *col_id_;
        json_t *col_v_;
        json_object_foreach(schema_cols, col_id_, col_v_) {
            if(!treedb_col_name_is_identifier(col_id_)) {
                names_ok = FALSE;
                bad_col = col_id_;
                break;
            }
        }
        if(!names_ok) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Topic of the schema left out: a name breaks the name rule (topic: empty, '.', '..', '/' or '`'; column: empty or '`')",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "column",       "%s", bad_col? bad_col : "",
                NULL
            );
            note_topic_left_out(gobj, tranger, treedb_name, topic_name);
            JSON_DECREF(schema_cols)
            continue;
        }

        json_t *topic_cols = json_deep_copy(schema_cols);
        JSON_DECREF(schema_cols)
        strip_fkey_marks_of_cols(topic_cols);
        json_t *topic = treedb_create_topic( // WARNING Return is NOT YOURS
            tranger,
            treedb_name,
            topic_name,
            topic_version,
            topic_tkey,
            json_incref(pkey2s),
            topic_cols, // owned
            snap_tag,
            system_topic,
            FALSE // create_schema
        );
        if(topic) {
            /*
             *  The topic the tree of this treedb hangs from, for a viewer
             *  (it travels in tranger2_topic_desc). The schema marks ONE,
             *  and only a topic hooked to itself can be it. It lives in the
             *  schema and not in the store, so it is stamped on every open
             *  and needs no topic_version -- and cleared first, so a mark
             *  taken out of the schema does not survive a re-open.
             */
            json_object_del(topic, "main_topic");
            if(kw_get_bool(gobj, schema_topic, "main_topic", 0, 0)) {
                if(main_topic_marked) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Schema marks more than one main_topic, the first one is kept",
                        "treedb_name",  "%s", treedb_name,
                        "topic_name",   "%s", topic_name,
                        "main_topic",   "%s", main_topic_marked,
                        NULL
                    );
                } else if(!topic_hooks_itself(gobj, schema_topic, topic_name)) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "main_topic marks a topic that is not hooked to itself, ignored",
                        "treedb_name",  "%s", treedb_name,
                        "topic_name",   "%s", topic_name,
                        NULL
                    );
                } else {
                    json_object_set_new(topic, "main_topic", json_true());
                    main_topic_marked = topic_name;
                }
            }

            /*
             *  A topic that is a history: its old files can be deleted
             *  (keep_periods of C_TRANGER). The mark is of the schema, as
             *  main_topic. The last record of a key is its node, but with
             *  pkey2s each instance is a node, in a file of any age.
             */
            json_object_del(topic, "history");
            if(kw_get_bool(gobj, schema_topic, "history", 0, 0)) {
                if(json_size(pkey2s) > 0) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "history marks a topic with pkey2s, ignored: its instances can be in old files",
                        "treedb_name",  "%s", treedb_name,
                        "topic_name",   "%s", topic_name,
                        NULL
                    );
                } else {
                    json_object_set_new(topic, "history", json_true());
                }
            }
        } else {
            /*
             *  A topic of the schema that could not be created is a treedb
             *  that is not the one the schema describes: said with the
             *  weight of the open, not left for the first write to find
             *  as "Topic name not found in treedbs".
             */
            gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot create topic of the schema",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                NULL
            );
            note_topic_left_out(gobj, tranger, treedb_name, topic_name);
        }
    }
    json_object_del(tranger, "__schema_imposing__");

    /*-------------------------------------------*
     *  Create "system" topic __assets__ and
     *  derive its hooks from the 'file' columns
     *-------------------------------------------*/
    {
        json_t *treedbs_files = kw_get_dict(gobj, tranger, "treedbs_files", json_object(), KW_CREATE);
        json_t *treedb_files = kw_get_dict(gobj, treedbs_files, treedb_name, json_object(), KW_CREATE);
        json_object_set_new(treedb_files, "max_size", json_integer(TREEDB_FILES_DEFAULT_MAX_SIZE));
        json_t *jn_default_types = json_array();
        for(int i = 0; files_default_types[i]; i++) {
            json_array_append_new(jn_default_types, json_string(files_default_types[i]));
        }
        json_object_set_new(treedb_files, "content_types", jn_default_types);
    }

    if(!create_assets_topic(gobj, tranger, treedb_name)) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot create __assets__ topic",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
    }
    /*-------------------------------------------*
     *  Create "system" topic __icons__
     *-------------------------------------------*/
    if(create_icons_topic(gobj, tranger, treedb_name) < 0) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot create __icons__ topic",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
    }

    if(derive_file_hooks(gobj, tranger, treedb_name) < 0) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Bad 'file' column: __assets__ hooks NOT derived",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
    }

    /*------------------------------*
     *  Parse hooks
     *------------------------------*/
    parse_hooks(tranger);

    /*------------------------------*
     *  Load links
     *------------------------------*/
    load_all_links(gobj, tranger, treedb_name);

    JSON_DECREF(jn_schema_topics)
    JSON_DECREF(jn_schema)

    return treedb;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int treedb_set_callback(
    json_t *tranger,
    const char *treedb_name,
    treedb_callback_t treedb_callback,
    void *user_data,
    treedb_callback_flag_t flags
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*------------------------------*
     *  Get treedb
     *------------------------------*/
    json_t *treedb = kw_get_subdict_value(gobj, tranger, "treedbs", treedb_name, 0, 0);
    if(!treedb) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "TreeDB not found",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        return -1;
    }
    json_object_set_new(
        treedb,
        "__treedb_callback__",
        json_integer((json_int_t)(uintptr_t)treedb_callback)
    );
    json_object_set_new(
        treedb,
        "__treedb_callback_user_data__",
        json_integer((json_int_t)(uintptr_t)user_data)
    );
    json_object_set_new(
        treedb,
        "__treedb_callback_flags__",
        json_integer((json_int_t)flags)
    );
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int treedb_close_db(
    json_t *tranger,
    const char *treedb_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    int ret = 0;

    clear_treedb_hooks(gobj, tranger, treedb_name);

    /*------------------------------*
     *  Close treedb topics
     *------------------------------*/
    json_t *topics = treedb_topics(tranger, treedb_name, 0);
    int idx; json_t *topic;
    json_array_foreach(topics, idx, topic) {
        const char *topic_name = json_string_value(topic);
        ret += treedb_close_topic(tranger, treedb_name, topic_name);
    }
    JSON_DECREF(topics)

    /*------------------------------*
     *  Delete treedb
     *------------------------------*/
    json_t *treedb = kw_get_subdict_value(gobj, tranger, "treedbs", treedb_name, 0, KW_EXTRACT);
    json_object_del(kw_get_dict(gobj, tranger, "treedbs_files", 0, 0), treedb_name);
    forget_keys_not_loaded(tranger, treedb_name, NULL);
    forget_pending_links(tranger, treedb_name, NULL);
    json_decref(treedb);  // Don't use JSON_DECREF

    // HACK incref/decref by each treedb_open_db/treedb_close_db
    if(topic_cols_desc && topic_cols_desc->refcount > 1) {
        json_decref(topic_cols_desc);
    } else {
        JSON_DECREF(topic_cols_desc);
    }

    /*
     *  The columns read of the topics just closed, or of all of them when
     *  this was the last treedb
     */
    topic_cols_sweep(topic_cols_desc? FALSE : TRUE);
    return ret;
}

/***************************************************************************
 *  Empty every hook of every node of the treedb, before it is freed.
 *
 *  A hook holds the child NODE, so a cycle of links -- a node that hangs,
 *  through any chain of hooks, from its own descendant -- is a cycle of
 *  json references, and no json_decref() takes it to zero: its nodes stayed
 *  allocated after every close. With the hooks emptied first, every node
 *  goes. Nodes live in the `id` index and in the pkey2 indexes, one level
 *  deeper: both are walked.
 ***************************************************************************/
PRIVATE void clear_node_hooks(json_t *node, json_t *hooks)
{
    int idx; json_t *jn_hook;
    json_array_foreach(hooks, idx, jn_hook) {
        json_t *hook_data = json_object_get(node, json_string_value(jn_hook));
        if(json_is_object(hook_data)) {
            json_object_clear(hook_data);
        } else if(json_is_array(hook_data)) {
            json_array_clear(hook_data);
        }
    }
}

PRIVATE void clear_treedb_hooks(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name
)
{
    json_t *topics = treedb_topics(tranger, treedb_name, 0);
    int idx; json_t *jn_topic;
    json_array_foreach(topics, idx, jn_topic) {
        const char *topic_name = json_string_value(jn_topic);

        /*  Only a topic OPEN here has nodes in memory. Asked through
         *  tranger2_topic(), a closed one is OPENED -- at close time, and
         *  a master's open starts a /disks watcher nobody frees.  */
        if(!json_object_get(json_object_get(tranger, "topics"), topic_name)) {
            continue;
        }

        json_t *hooks = json_array();
        json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
        const char *col_name; json_t *col;
        json_object_foreach(cols, col_name, col) {
            if(kw_has_word(gobj, kw_get_dict_value(gobj, col, "flag", 0, 0), "hook", 0)) {
                json_array_append_new(hooks, json_string(col_name));
            }
        }
        JSON_DECREF(cols)

        char path[NAME_MAX*2];
        snprintf(path, sizeof(path), "treedbs`%s`%s", treedb_name, topic_name);
        json_t *topic_data = json_array_size(hooks)?
            kw_get_dict(gobj, tranger, path, 0, 0) : NULL;

        const char *index_name; json_t *index;
        json_object_foreach(topic_data, index_name, index) {
            const char *id; json_t *entry;
            json_object_foreach(index, id, entry) {
                if(json_object_get(entry, "__md_treedb__")) {
                    clear_node_hooks(entry, hooks);
                    continue;
                }
                const char *pkey2_value; json_t *instance;
                json_object_foreach(entry, pkey2_value, instance) {
                    if(json_object_get(instance, "__md_treedb__")) {
                        clear_node_hooks(instance, hooks);
                    }
                }
            }
        }
        JSON_DECREF(hooks)
    }
    JSON_DECREF(topics)
}

/***************************************************************************
 *  The columns a NEW topic is created with: some, each one a json object,
 *  an `id` among them (the pkey is fixed to "id"), and every one what
 *  parse_schema_cols() accepts. A schema fault: an ERROR, a WARNING inside
 *  the window of a peer's data.
 ***************************************************************************/
PRIVATE int check_cols_of_new_topic(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    json_t *cols,   // NOT owned
    const char **p_why
)
{
    const char *why = NULL;
    if(json_size(cols) == 0 || !(json_is_object(cols) || json_is_array(cols))) {
        why = "no columns";
    } else {
        BOOL has_id = FALSE;
        /*  A column id is a key of every record and a segment of the kw
         *  paths built from it: the column name rule. And a column is a
         *  json object: the readers below take one.  */
        if(json_is_object(cols)) {
            const char *col_id; json_t *col_;
            json_object_foreach(cols, col_id, col_) {
                if(!json_is_object(col_)) {
                    why = "a column is not a json object";
                } else if(!treedb_col_name_is_identifier(col_id)) {
                    why = "a column id breaks the name rule (empty or '`')";
                }
            }
        } else if(json_is_array(cols)) {
            int idx_; json_t *col_;
            json_array_foreach(cols, idx_, col_) {
                if(!json_is_object(col_)) {
                    why = "a column is not a json object";
                    continue;
                }
                json_t *jn_col_id = json_object_get(col_, "id");
                if(jn_col_id && !json_is_string(jn_col_id)) {
                    why = "a column id is not a string";
                } else if(jn_col_id && !treedb_col_name_is_identifier(json_string_value(jn_col_id))) {
                    why = "a column id breaks the name rule (empty or '`')";
                }
            }
        }
        if(!why) {
            if(json_is_object(cols)) {
                has_id = json_object_get(cols, "id")? TRUE : FALSE;
            } else {
                int idx; json_t *col;
                json_array_foreach(cols, idx, col) {
                    const char *id = json_string_value(json_object_get(col, "id"));
                    if(id && strcmp(id, "id")==0) {
                        has_id = TRUE;
                        break;
                    }
                }
            }
        }
        if(why) {
            // a column was refused above
        } else if(!has_id) {
            why = "no 'id' column (the pkey is 'id')";
        } else {
            /*  kwid_new_list() writes the key of a dict of columns into each
             *  one as its `id`: the columns of treedb_create_topic() are
             *  written so to topic_cols.json  */
            json_t *wrapper = json_pack("{s:O}", "cols", cols);
            json_t *cols_desc = topic_cols_desc?
                json_incref(topic_cols_desc) : _treedb_create_topic_cols_desc();
            if(parse_schema_cols(
                cols_desc,
                kwid_new_list(gobj, wrapper, KW_VERBOSE, "cols")
            )<0) {
                why = "a column is not valid (see the log)";
            }
            JSON_DECREF(cols_desc)
            JSON_DECREF(wrapper)
        }
    }
    if(p_why) {
        *p_why = why;
    }
    if(why) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic refused: bad columns",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%.64s", topic_name,
            "why",          "%s", why,
            NULL
        );
        gobj_log_set_last_message("topic '%.64s' refused: %s", topic_name, why);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The secondary keys a NEW topic is created with (a name, a list of
 *  names or a dict of them, as kwid_get_ids() reads them; an empty name is
 *  no key). Each one names a field of the records and an index of the
 *  topic, and the list that loads that index is named after it:
 *  - a name of the column rule (not empty, no '`'): it was a kw path, the
 *    index made in one place and read in another ("TreeDb Topic indexy
 *    NOT FOUND" on every create);
 *  - not the pkey "id": its index IS the id index, and a node was stored
 *    inside itself;
 *  - not the tkey: the list of the id index is named by the tkey, and the
 *    two lists shared one id ("tranger2_open_list() failed");
 *  - once: the same, twice.
 *  A schema fault: an ERROR, a WARNING inside the window of a peer's data.
 ***************************************************************************/
PRIVATE const char *pkey2s_fault(
    const char *topic_tkey,
    json_t *pkey2s, // NOT owned
    char *bad_name, // the pkey2 at fault, written here
    size_t bad_name_size
)
{
    *bad_name = 0;
    if(json_absent(pkey2s)) {
        return NULL;
    }

    const char *why = NULL;
    json_t *names = NULL;
    if(!(json_is_string(pkey2s) || json_is_array(pkey2s) || json_is_object(pkey2s))) {
        why = "pkey2s must be a name, a list of names or a dict of them";
    } else {
        names = kwid_get_ids(pkey2s);
    }

    json_t *seen = json_object();
    int idx; json_t *jn_name;
    json_array_foreach(names, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        if(empty_string(name)) {
            continue;   // no key
        }
        if(!treedb_col_name_is_identifier(name)) {
            why = "a pkey2 name breaks the column name rule (empty or '`')";
        } else if(strcmp(name, "id")==0) {
            why = "a pkey2 cannot be the pkey 'id'";
        } else if(!empty_string(topic_tkey) && strcmp(name, topic_tkey)==0) {
            why = "a pkey2 cannot be the tkey: the lists of their indexes would share one id";
        } else if(json_object_get(seen, name)) {
            why = "a pkey2 named twice";
        }
        if(why) {
            snprintf(bad_name, bad_name_size, "%s", name);
            break;
        }
        json_object_set_new(seen, name, json_true());
    }
    JSON_DECREF(seen)
    JSON_DECREF(names)
    return why;
}

PRIVATE int check_pkey2s_of_new_topic(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *topic_tkey,
    json_t *pkey2s, // NOT owned
    const char **p_why
)
{
    char bad_name[NAME_MAX];
    const char *why = pkey2s_fault(topic_tkey, pkey2s, bad_name, sizeof(bad_name));
    if(why) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic refused: bad pkey2s",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "why",          "%s", why,
            "pkey2",        "%.64s", bad_name,
            NULL
        );
        gobj_log_set_last_message("topic '%s' refused: %s", topic_name, why);
    }
    if(p_why) {
        *p_why = why;
    }
    return why? -1 : 0;
}

/***************************************************************************
 *  The column `col_id` of `cols` -- a dict of columns, or a list of them
 *  each with its `id` --, NULL if the topic has none of that name
 ***************************************************************************/
PRIVATE json_t *col_of_cols(json_t *cols, const char *col_id)
{
    if(json_is_object(cols)) {
        return json_object_get(cols, col_id);
    }
    int idx; json_t *col;
    json_array_foreach(cols, idx, col) {
        const char *id = json_string_value(json_object_get(col, "id"));
        if(id && strcmp(id, col_id)==0) {
            return col;
        }
    }
    return NULL;
}

/***************************************************************************
 *  A column whose id cannot be in the last part of a reference: a hook's
 *  id is that part, and a `file` column's is in the hook it derives on
 *  __assets__, `as_<topic>_<col>` (derive_file_hooks(); its length is
 *  treedb_check_file_hooks()'s): with a '^' in it every link of a file
 *  failed
 ***************************************************************************/
PRIVATE BOOL col_id_breaks_refs(hgobj gobj, const char *col_id, json_t *col)
{
    json_t *flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
    if(kw_has_word(gobj, flag, "hook", 0)) {
        return (strchr(col_id, '^') || strlen(col_id) >= NAME_MAX)? TRUE : FALSE;
    }
    if(kw_has_word(gobj, flag, "file", 0)) {
        return strchr(col_id, '^')? TRUE : FALSE;
    }
    return FALSE;
}

/***************************************************************************
 *  The names of a NEW topic that go into the references of its children
 *  (`topic^id^hook`, the fkey of a child), and the columns its pkey2s
 *  index:
 *  - its name and the ids of its hook columns are parts of a ref: no '^',
 *    the separator of the parts (split in more than three parts, every ref
 *    to its nodes was undecodable), and a hook id shorter than NAME_MAX
 *    (decode_parent_ref() copies each part into a char[NAME_MAX]). The id
 *    of a node with hooks is refused for the same reasons already. The id
 *    of a `file` column is in the hook it derives: no '^' either;
 *  - each pkey2 names a column of the topic: the value of a pkey2 is the
 *    value of the column of its name (get_key2_value()), so one of no
 *    column indexed nothing -- and a qualified id, which takes the first
 *    pkey2, could not be built.
 *  NULL, or why, with the name at fault written in `bad`.
 ***************************************************************************/
PRIVATE const char *refs_and_keys_fault(
    hgobj gobj,
    const char *topic_name,
    json_t *pkey2s, // NOT owned
    json_t *cols,   // NOT owned, a dict or a list of json objects
    char *bad,
    size_t bad_size
)
{
    *bad = 0;
    if(strchr(topic_name, '^')) {
        snprintf(bad, bad_size, "%s", topic_name);
        return "the topic name holds a '^', the separator of the parts of a reference";
    }

    const char *why_hook = "a hook or file column id holds a '^', the separator of the parts of a reference, "
        "or is too long to be a part of one";
    if(json_is_object(cols)) {
        const char *col_id; json_t *col;
        json_object_foreach(cols, col_id, col) {
            if(col_id_breaks_refs(gobj, col_id, col)) {
                snprintf(bad, bad_size, "%s", col_id);
                return why_hook;
            }
        }
    } else {
        int idx; json_t *col;
        json_array_foreach(cols, idx, col) {
            const char *col_id = json_string_value(json_object_get(col, "id"));
            if(col_id && col_id_breaks_refs(gobj, col_id, col)) {
                snprintf(bad, bad_size, "%s", col_id);
                return why_hook;
            }
        }
    }

    if(!(json_is_string(pkey2s) || json_is_array(pkey2s) || json_is_object(pkey2s))) {
        return NULL;    // none, or a shape pkey2s_fault() says
    }
    const char *why = NULL;
    json_t *names = kwid_get_ids(pkey2s);
    int idx; json_t *jn_name;
    json_array_foreach(names, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        if(!empty_string(name) && !col_of_cols(cols, name)) {
            snprintf(bad, bad_size, "%s", name);
            why = "a pkey2 names no column of the topic: its index would hold nothing";
            break;
        }
    }
    JSON_DECREF(names)
    return why;
}

PRIVATE int check_refs_and_keys_of_new_topic(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    json_t *pkey2s, // NOT owned
    json_t *cols,   // NOT owned
    const char **p_why
)
{
    char bad[NAME_MAX];
    const char *why = refs_and_keys_fault(gobj, topic_name, pkey2s, cols, bad, sizeof(bad));
    if(why) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic refused: a name of its references or of its keys",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%.64s", topic_name,
            "why",          "%s", why,
            "name",         "%.*s", utf8_prefix_len(bad, 64), bad,
            NULL
        );
        gobj_log_set_last_message("topic '%.64s' refused: %s", topic_name, why);
    }
    if(p_why) {
        *p_why = why;
    }
    return why? -1 : 0;
}

/***************************************************************************
 *  The ids of the lists that load the indexes of a NEW topic, its "id"
 *  index (named by the tkey) and the index of each pkey2: each one must
 *  fit the char[NAME_MAX] it is written in (build_topic_list_id()). Cut,
 *  two lists of the topic shared one id. It holds the name of the
 *  tranger's gobj and the names of the treedb and of the topic, so it is
 *  asked of each create: a C caller's broken contract, an ERROR.
 ***************************************************************************/
PRIVATE int list_id_too_long(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *topic_tkey,
    json_t *pkey2s,     // NOT owned
    char *bad_key,      // the key of the list at fault, written here
    size_t bad_key_size
)
{
    *bad_key = 0;
    json_t *keys = (json_is_string(pkey2s) || json_is_array(pkey2s) || json_is_object(pkey2s))?
        kwid_get_ids(pkey2s) : json_array();
    json_array_insert_new(keys, 0, json_string(topic_tkey? topic_tkey : ""));

    int ret = 0;
    int idx; json_t *jn_key;
    json_array_foreach(keys, idx, jn_key) {
        const char *key = json_string_value(jn_key);
        if(idx > 0 && empty_string(key)) {
            continue;   // no pkey2
        }
        int len = build_topic_list_id(NULL, 0, gobj, treedb_name, topic_name, key? key : "");
        if(len < 0 || len >= NAME_MAX) {
            snprintf(bad_key, bad_key_size, "%s", key? key : "");
            ret = (len < 0)? NAME_MAX : len;
            break;
        }
    }
    JSON_DECREF(keys)
    return ret;
}

PRIVATE int check_list_ids_of_new_topic(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *topic_tkey,
    json_t *pkey2s  // NOT owned, already checked by check_pkey2s_of_new_topic()
)
{
    char key[NAME_MAX];
    int len = list_id_too_long(gobj, treedb_name, topic_name, topic_tkey, pkey2s, key, sizeof(key));
    if(len == 0) {
        return 0;
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", "Topic refused: the id of a list of its indexes is longer than NAME_MAX",
        "treedb_name",  "%s", treedb_name,
        "topic_name",   "%.64s", topic_name,
        "index_key",    "%.64s", key,
        "length",       "%d", len,
        "max",          "%d", NAME_MAX - 1,
        NULL
    );
    gobj_log_set_last_message(
        "topic '%.64s' refused: the names of the treedb, the topic and its keys are too long",
        topic_name
    );
    return -1;
}

/***************************************************************************
 *  The tkey or the pkey2 of a topic that is an 'e2e' column, said in
 *  `bad_name`, or NULL. The engine reads them both. A pkey2 names an
 *  instance, and the value of an 'e2e' column is another text at each
 *  write (its nonce is random), so every update would be a new instance,
 *  of a name that nobody can ask for. The tkey is the time of the record,
 *  and that text is not a time. `pkey2s` has the shape pkey2s_fault()
 *  takes.
 ***************************************************************************/
PRIVATE const char *e2e_key_fault(
    hgobj gobj,
    const char *tkey,
    json_t *pkey2s, // NOT owned
    json_t *cols,   // NOT owned
    char *bad_name,
    size_t bad_name_size
)
{
    *bad_name = 0;
    json_t *tkey_col = empty_string(tkey)? NULL : col_of_cols(cols, tkey);
    if(tkey_col && kw_has_word(gobj, kw_get_dict_value(gobj, tkey_col, "flag", 0, 0), "e2e", 0)) {
        snprintf(bad_name, bad_name_size, "%s", tkey);
        return "the tkey cannot be an 'e2e' column: the engine reads there the time of the record";
    }
    if(!(json_is_string(pkey2s) || json_is_array(pkey2s) || json_is_object(pkey2s))) {
        return NULL;    // none, or a shape pkey2s_fault() says
    }

    const char *why = NULL;
    json_t *names = kwid_get_ids(pkey2s);
    int idx; json_t *jn_name;
    json_array_foreach(names, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        json_t *col = empty_string(name)? NULL : col_of_cols(cols, name);
        if(col && kw_has_word(gobj, kw_get_dict_value(gobj, col, "flag", 0, 0), "e2e", 0)) {
            why = "a pkey2 cannot be an 'e2e' column: the engine reads a secondary key, and the client writes another text at each update";
            snprintf(bad_name, bad_name_size, "%s", name);
            break;
        }
    }
    JSON_DECREF(names)
    return why;
}

PRIVATE int check_e2e_keys_of_new_topic(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *topic_tkey,
    json_t *pkey2s, // NOT owned, already checked by check_pkey2s_of_new_topic()
    json_t *cols,   // NOT owned
    const char **p_why
)
{
    char bad_name[NAME_MAX];
    const char *why = e2e_key_fault(gobj, topic_tkey, pkey2s, cols, bad_name, sizeof(bad_name));
    if(why) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic refused: its tkey or a pkey2 is an 'e2e' column",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "why",          "%s", why,
            "col",          "%.64s", bad_name,
            NULL
        );
        gobj_log_set_last_message("topic '%.64s' refused: %s", topic_name, why);
    }
    if(p_why) {
        *p_why = why;
    }
    return why? -1 : 0;
}

/***************************************************************************
 *  A topic that is ON DISK already (its directory holds its
 *  topic_desc.json), created outside the window of a peer's data: a C
 *  caller's open of an existing store. Its pkey2s and the ids of the
 *  lists of its indexes are opened AS THEY ALWAYS WERE: refused, the topic
 *  was gone from the treedb at the next restart --
 *  the CRITICAL "Cannot create topic of the schema", an exit of a yuno
 *  whose on_critical_error exits (C_AUTHZ) -- for a fault its store has
 *  lived with:
 *  - a pkey2 "id": each instance it indexes is refused by the id index it
 *    is (an ERROR per node, "cannot add an instance to the pkey2 index"),
 *    and the topic works as a topic of no other pkey2;
 *  - a pkey2 that is the tkey, or named twice: the second list with one id
 *    fails to open ("tranger2_open_list() failed"), and its index holds
 *    only what is written after the open;
 *  - a list id past NAME_MAX: it is cut, as it always was, and only a cut
 *    that meets another list's id fails to open.
 *  Opening it without the faulty pkey2 was the other way: it changes what
 *  the topic's commands answer (an instance a create made, the name of a
 *  qualified id, which is its first pkey2), so a store that ran with it
 *  would run differently. Each fault is said, an ERROR naming it: the
 *  schema should be fixed, and a NEW topic with it is refused.
 ***************************************************************************/
PRIVATE void say_faults_of_topic_on_disk(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *topic_tkey,
    json_t *pkey2s, // NOT owned
    json_t *cols    // NOT owned
)
{
    char bad[NAME_MAX];
    const char *why = refs_and_keys_fault(gobj, topic_name, pkey2s, cols, bad, sizeof(bad));
    if(why) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic on disk opened as it was, with a name of its references or of its keys at fault: fix its schema, a new topic with it is refused",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%.64s", topic_name,
            "why",          "%s", why,
            "name",         "%.*s", utf8_prefix_len(bad, 64), bad,
            NULL
        );
    }
    why = pkey2s_fault(topic_tkey, pkey2s, bad, sizeof(bad));
    if(!why) {
        why = e2e_key_fault(gobj, topic_tkey, pkey2s, cols, bad, sizeof(bad));
    }
    if(why) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic on disk opened as it was, with bad pkey2s: fix its schema, a new topic with them is refused",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "why",          "%s", why,
            "pkey2",        "%.64s", bad,
            NULL
        );
    }
    int len = list_id_too_long(gobj, treedb_name, topic_name, topic_tkey, pkey2s, bad, sizeof(bad));
    if(len > 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic on disk opened as it was, the id of a list of its indexes cut to NAME_MAX: shorten its names, a new topic with them is refused",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%.64s", topic_name,
            "index_key",    "%.64s", bad,
            "length",       "%d", len,
            "max",          "%d", NAME_MAX - 1,
            NULL
        );
    }
}

/***************************************************************************
 *  What a NEW topic must be, in the order treedb_create_topic() has always
 *  asked it:
 *  - a name of the topic rule, NAME_MAX at most (its directory);
 *  - columns: a dict or a list of them, each one a json object (the readers
 *    below take one);
 *  - a `file` column flagged `fkey` too, on a string (check_file_columns());
 *  - no column both `hook` and `fkey` (check_hook_fkey_columns());
 *  - an `id` column among them, each one of the column rule and what
 *    parse_schema_cols() accepts (check_cols_of_new_topic());
 *  - its pkey2s (check_pkey2s_of_new_topic()).
 *  A schema fault: an ERROR, a WARNING inside the window of a peer's data
 *  (treedb_set_peer_data()). Return 0, or -1 with the cause in *p_why
 *  (static) and the last message set.
 ***************************************************************************/
PRIVATE int check_new_topic(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *topic_tkey,
    json_t *pkey2s, // NOT owned
    json_t *cols,   // NOT owned, MUTATED: a dict of columns gets each key as `id`
    const char **p_why
)
{
    const char *why = NULL;
    const char *msg = NULL;
    if(!tranger2_name_is_identifier(topic_name) || strlen(topic_name) > NAME_MAX) {
        why = "the topic name breaks the name rule (empty, '.', '..', '/', '`', or longer than NAME_MAX)";
        msg = "Topic refused: bad name";
    } else if(json_size(cols) == 0 || !(json_is_object(cols) || json_is_array(cols))) {
        why = "no columns";
        msg = "Topic refused: bad columns";
    } else {
        int idx; json_t *col;
        const char *col_id;
        if(json_is_object(cols)) {
            json_object_foreach(cols, col_id, col) {
                if(!json_is_object(col)) {
                    why = "a column is not a json object";
                }
            }
        } else {
            json_array_foreach(cols, idx, col) {
                if(!json_is_object(col)) {
                    why = "a column is not a json object";
                } else if(!json_is_string(json_object_get(col, "id"))) {
                    why = "a column without an id, or an id that is not a string";
                }
            }
        }
        if(why) {
            msg = "Topic refused: bad columns";
        }
    }
    if(why) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", msg,
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%.64s", topic_name? topic_name : "",
            "why",          "%s", why,
            NULL
        );
        gobj_log_set_last_message("topic '%.64s' refused: %s", topic_name? topic_name : "", why);
    } else if(check_file_columns(gobj, treedb_name, topic_name, cols)<0) {
        why = "a 'file' column must be ['fkey','file'] on a string";
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic refused: bad 'file' column",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        gobj_log_set_last_message("topic '%.64s' refused: %s", topic_name, why);
    } else if(check_hook_fkey_columns(gobj, topic_name, cols)<0) {
        why = "a column cannot be both 'hook' and 'fkey'";
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic refused: a column is both 'hook' and 'fkey'",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        gobj_log_set_last_message("topic '%.64s' refused: %s", topic_name, why);
    } else if(check_e2e_columns(gobj, topic_name, cols)<0) {
        why = "an 'e2e' column is a plain string: not a hook, an fkey, an enum, a time, the id, nor with a default";
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic refused: bad 'e2e' column",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        gobj_log_set_last_message("topic '%.64s' refused: %s", topic_name, why);
    } else if(check_cols_of_new_topic(gobj, treedb_name, topic_name, cols, &why)<0) {
        // Error already logged, and the last message set
    } else if(check_pkey2s_of_new_topic(gobj, treedb_name, topic_name, topic_tkey, pkey2s, &why)<0) {
        // Error already logged, and the last message set
    } else if(check_e2e_keys_of_new_topic(gobj, treedb_name, topic_name, topic_tkey, pkey2s, cols, &why)<0) {
        // Error already logged, and the last message set
    }

    if(p_why) {
        *p_why = why;
    }
    return why? -1 : 0;
}

/***************************************************************************
 *  The type of each hook and fkey column of a NEW topic: what
 *  normalize_node_field_value() can build its value in
 *  (link_col_type_is_valid(), which logs). Asked up front only
 *  (treedb_check_new_topic()): treedb_create_topic() takes such a column,
 *  as it always did -- a store whose schema has one keeps its topic at the
 *  open, and the projection into __system__ refuses the column. Return 0,
 *  or -1 with the cause in *p_why.
 ***************************************************************************/
PRIVATE int check_link_col_types_of_new_topic(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    json_t *cols,   // NOT owned, a dict or a list of json objects (check_new_topic())
    const char **p_why
)
{
    BOOL valid = TRUE;
    if(json_is_object(cols)) {
        const char *col_id; json_t *col;
        json_object_foreach(cols, col_id, col) {
            if(!link_col_type_is_valid(gobj, col_id, col)) {
                valid = FALSE;  // Error already logged
                break;
            }
        }
    } else {
        int idx; json_t *col;
        json_array_foreach(cols, idx, col) {
            const char *col_id = json_string_value(json_object_get(col, "id"));
            if(!link_col_type_is_valid(gobj, col_id? col_id : "", col)) {
                valid = FALSE;  // Error already logged
                break;
            }
        }
    }
    if(valid) {
        return 0;
    }
    if(p_why) {
        *p_why = "a hook column must be of type dict or list, an fkey one of type dict, list or string";
    }
    log_data_fault(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", "Topic refused: a link column of a wrong type",
        "treedb_name",  "%s", treedb_name,
        "topic_name",   "%.64s", topic_name,
        NULL
    );
    gobj_log_set_last_message("topic '%.64s' refused: a link column of a wrong type", topic_name);
    return -1;
}

/***************************************************************************
 *  What treedb_create_topic() refuses of a NEW topic (check_new_topic()),
 *  asked before anything is created: of a topic of a schema a peer hands,
 *  of a topic about to be created, of a schema about to be applied. And
 *  the type of its link columns (check_link_col_types_of_new_topic()),
 *  which only this asks. The columns are read from a copy.
 ***************************************************************************/
PUBLIC int treedb_check_new_topic(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *topic_tkey,
    json_t *pkey2s, // NOT owned
    json_t *cols,   // NOT owned
    const char **why
)
{
    json_t *cols_copy = json_deep_copy(cols);
    int ret = check_new_topic(
        gobj,
        treedb_name? treedb_name : "",
        topic_name,
        topic_tkey? topic_tkey : "",
        pkey2s,
        cols_copy,
        why
    );
    if(ret == 0) {
        ret = check_link_col_types_of_new_topic(
            gobj, treedb_name? treedb_name : "", topic_name, cols_copy, why
        );
    }
    if(ret == 0) {
        ret = check_refs_and_keys_of_new_topic(
            gobj, treedb_name? treedb_name : "", topic_name, pkey2s, cols_copy, why
        );
    }
    JSON_DECREF(cols_copy)
    return ret;
}

/***************************************************************************
 *  The __assets__ hook of a `file` column, `as_<topic>_<col>`
 *  (derive_file_hooks()), in bf: FALSE when it does not fit a char[NAME_MAX]
 *  (snprintf() cut it, and two columns shared what was left).
 ***************************************************************************/
PRIVATE BOOL file_hook_name(
    char *bf,
    size_t bfsize,
    const char *topic_name,
    const char *col_name
)
{
    int ln = snprintf(bf, bfsize, "as_%s_%s", topic_name, col_name);
    return (ln >= 0 && (size_t)ln < bfsize)? TRUE : FALSE;
}

/***************************************************************************
 *  The __assets__ hooks the `file` columns of `topics` derive (see
 *  treedb_check_file_hooks() in tr_treedb.h). Return 0 or -1.
 ***************************************************************************/
PUBLIC int treedb_check_file_hooks(
    hgobj gobj,
    json_t *tranger,        // NOT owned, may be NULL
    const char *treedb_name,
    json_t *topics,         // NOT owned, [{"topic_name": name, "cols": {} or []}]
    const char **why
)
{
    if(why) {
        *why = NULL;
    }
    /*  {hook: "topic`col"}: who derives each hook  */
    json_t *derived = json_object();

    /*
     *  The hooks __assets__ holds already, each one mapped {topic: col}
     */
    json_t *assets_cols = tranger?
        json_object_get(
            json_object_get(json_object_get(tranger, "topics"), TREEDB_ASSETS_TOPIC), "cols"
        ) : NULL;
    const char *hook_name; json_t *hook_col;
    json_object_foreach(assets_cols, hook_name, hook_col) {
        json_t *mapping = json_object_get(hook_col, "hook");
        if(strncmp(hook_name, "as_", 3)!=0 || !json_is_object(mapping) ||
                json_object_size(mapping) != 1) {
            continue;
        }
        const char *mapped_topic = json_object_iter_key(json_object_iter(mapping));
        const char *mapped_col = json_string_value(json_object_iter_value(json_object_iter(mapping)));
        if(mapped_col) {
            json_object_set_new(derived, hook_name,
                json_sprintf("%s`%s", mapped_topic, mapped_col));
        }
    }

    const char *fault = NULL;
    const char *bad_topic = "";
    const char *bad_col = "";
    char hook[NAME_MAX];
    int idx; json_t *jn_topic;
    json_array_foreach(topics, idx, jn_topic) {
        const char *topic_name = json_string_value(json_object_get(jn_topic, "topic_name"));
        json_t *cols = json_object_get(jn_topic, "cols");
        if(empty_string(topic_name)) {
            continue;   // a topic without a name is said by its own check
        }
        void *iter = json_is_object(cols)? json_object_iter(cols) : NULL;
        size_t n = json_is_array(cols)? json_array_size(cols) : 0;
        for(size_t i = 0; ; i++) {
            const char *col_name;
            json_t *col;
            if(json_is_object(cols)) {
                if(!iter) {
                    break;
                }
                col_name = json_object_iter_key(iter);
                col = json_object_iter_value(iter);
                iter = json_object_iter_next(cols, iter);
            } else {
                if(i >= n) {
                    break;
                }
                col = json_array_get(cols, i);
                col_name = json_string_value(json_object_get(col, "id"));
            }
            if(empty_string(col_name) ||
                    !kw_has_word(gobj, json_object_get(col, "flag"), "file", 0)) {
                continue;
            }
            bad_topic = topic_name;
            bad_col = col_name;
            if(!file_hook_name(hook, sizeof(hook), topic_name, col_name)) {
                fault = "the names of the topic and of its 'file' column are too long for the "
                    "name of their __assets__ hook";
                break;
            }
            json_t *who = json_sprintf("%s`%s", topic_name, col_name);
            json_t *other = json_object_get(derived, hook);
            if(other && strcmp(json_string_value(other), json_string_value(who))!=0) {
                JSON_DECREF(who)
                fault = "two 'file' columns derive the same __assets__ hook "
                    "(as_<topic>_<col>): rename one of them";
                break;
            }
            json_object_set_new(derived, hook, who);
        }
        if(fault) {
            break;
        }
    }
    JSON_DECREF(derived)

    if(!fault) {
        return 0;
    }
    if(why) {
        *why = fault;
    }
    log_data_fault(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", "Topic refused: its 'file' column has no __assets__ hook of its own",
        "why",          "%s", fault,
        "treedb_name",  "%s", treedb_name? treedb_name : "",
        "topic_name",   "%.64s", bad_topic,
        "col",          "%.64s", bad_col,
        NULL
    );
    gobj_log_set_last_message("topic '%.64s' refused: %s", bad_topic, fault);
    return -1;
}

/***************************************************************************
 *  Is the topic in the store? A name that breaks the rule is never a path.
 ***************************************************************************/
PRIVATE BOOL topic_is_on_disk(hgobj gobj, json_t *tranger, const char *topic_name)
{
    if(!tranger2_name_is_identifier(topic_name) || strlen(topic_name) > NAME_MAX) {
        return FALSE;
    }
    char topic_dir[PATH_MAX];
    if(!build_path(topic_dir, sizeof(topic_dir),
            kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED), topic_name, NULL)) {
        return FALSE;   // Error already logged
    }
    return file_exists(topic_dir, "topic_desc.json")? TRUE : FALSE;
}

/***************************************************************************
    Return is NOT YOURS, pkey MUST be "id"
    WARNING This function don't load hook links.
    HACK IDEMPOTENT function
 ***************************************************************************/
PUBLIC json_t *treedb_create_topic(  // WARNING Return is NOT YOURS
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_int_t topic_version,
    const char *topic_tkey,
    json_t *pkey2s, // owned, string or dict of string | [strings]
    json_t *cols, // owned
    uint32_t snap_tag,
    BOOL system_topic, // TRUE: topic cannot be deleted (persisted in topic_var)
    BOOL create_schema
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    BOOL master = kw_get_bool(gobj, tranger, "master", 0, KW_REQUIRED);

    if(empty_string(treedb_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "treedb_name empty",
            NULL
        );
        JSON_DECREF(pkey2s)
        JSON_DECREF(cols)
        return 0;
    }
    if(empty_string(topic_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "topic_name empty",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        JSON_DECREF(pkey2s)
        JSON_DECREF(cols)
        return 0;
    }
    if(!name_is_identifier(gobj, topic_name, "topic_name", __FUNCTION__)) {
        /*  Before the "already exists" lookup: `a`id` found the id index
         *  of `a` and answered it as the topic.  */
        JSON_DECREF(pkey2s)
        JSON_DECREF(cols)
        return 0;   // Error already logged
    }

    /*------------------------------*
     *  Get treedb
     *------------------------------*/
    json_t *treedb = kw_get_subdict_value(gobj, tranger, "treedbs", treedb_name, 0, 0);
    if(!treedb) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "TreeDB not found",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(pkey2s)
        JSON_DECREF(cols)
        return 0;
    }

    /*------------------------------*
     *  Check if already exists
     *------------------------------*/
    if(kw_get_dict(gobj, treedb, topic_name, 0, 0)) {
        JSON_DECREF(pkey2s)
        JSON_DECREF(cols)
        return tranger2_topic(tranger, topic_name);     // the dict of the treedb is its indexes
    }

    /*------------------------------*
     *  What a new topic must be, refused BEFORE the topic exists
     *  (check_new_topic()): `create-topic` is a live command, and the
     *  columns were validated AFTER tranger2_create_topic() and a failure
     *  only logged (up to 7.24.1). Then the ids of the lists of its
     *  indexes, which hold the name of the tranger's gobj.
     *  A topic already ON DISK opened by C (an existing store) keeps its
     *  pkey2s and list ids as they were, each fault said
     *  (say_faults_of_topic_on_disk()): refused, it was lost.
     *------------------------------*/
    BOOL on_disk = (!__peer_data__ && topic_is_on_disk(gobj, tranger, topic_name))? TRUE : FALSE;
    if(check_new_topic(gobj, treedb_name, topic_name, topic_tkey, on_disk? NULL : pkey2s, cols, NULL)<0 ||
            (!on_disk &&
                check_list_ids_of_new_topic(gobj, treedb_name, topic_name, topic_tkey, pkey2s)<0) ||
            (!on_disk &&
                check_refs_and_keys_of_new_topic(gobj, treedb_name, topic_name, pkey2s, cols, NULL)<0)) {
        // Error already logged, and the last message set
        JSON_DECREF(pkey2s)
        JSON_DECREF(cols)
        return 0;
    }
    if(on_disk) {
        say_faults_of_topic_on_disk(gobj, treedb_name, topic_name, topic_tkey, pkey2s, cols);
    }

    /*------------------------------*
     *  Open/Create "user" topic
     *------------------------------*/
    // Topic version
    json_t *jn_topic_var = json_object();
    json_object_set_new(jn_topic_var, "topic_version", json_integer(topic_version));

    // Non-deletable topic (metadata, persisted additively in topic_var.json)
    if(system_topic) {
        json_object_set_new(jn_topic_var, "system_topic", json_true());
    }

    // Topic pkey2s
    if(pkey2s) {
        /*--------------------------------*
         *  Save pkey2s in jn_topic_var
         *--------------------------------*/
        json_t *pkey2s_list = kwid_get_ids(pkey2s);
        json_object_set_new(
            jn_topic_var,
            "pkey2s",
            pkey2s_list
        );
        JSON_DECREF(pkey2s)
    }

    JSON_INCREF(cols)
    JSON_INCREF(jn_topic_var)
    json_t *topic = tranger2_create_topic( // User topic
        tranger,    // If topic exists then only needs (tranger,name) parameters
        topic_name,
        "id",       // HACK pkey fixed
        topic_tkey, // tkey
        NULL,       // jn_topic_ext
        tranger2_str2system_flag("sf_string_key"), // HACK system_flag fixed
        cols,           // owned below
        jn_topic_var    // owned below
    );

    if(!topic) {
        // Error already logged (tranger2_create_topic)
        gobj_log_set_last_message("topic '%s' refused by timeranger2 (see the log)", topic_name);
        JSON_DECREF(cols)
        JSON_DECREF(jn_topic_var)
        return 0;
    }

    /*
     *  Ensure the in-memory topic carries the flag even when the on-disk
     *  topic_var predates it (deployed stores): re-stamped on every open.
     */
    if(system_topic && topic) {
        json_object_set_new(topic, "system_topic", json_true());
    }
    // it stays when the treedb closes: a purge of a topic with no owner open asks for it
    json_object_set_new(topic, "schema_owner", json_string("treedb"));

    if(parse_schema_cols(
        topic_cols_desc,
        kwid_new_list(gobj, topic, KW_VERBOSE, "cols")
    )<0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "parse_schema_cols failed",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
    }

    if(create_schema) {
        json_t *jn_schema = json_object();
        kw_get_str(gobj, jn_schema, "topic_name", topic_name, KW_CREATE);
        kw_get_str(gobj, jn_schema, "pkey", "id", KW_CREATE);
        kw_get_str(gobj, jn_schema, "system_flag", "sf_string_key", KW_CREATE);
        kw_get_dict(gobj, jn_schema, "cols", cols, KW_CREATE); // cols owned
        json_object_update(jn_schema, jn_topic_var);

        char schema_filename[NAME_MAX];
        snprintf(schema_filename, sizeof(schema_filename), "%s-%s.treedb_schema.json",
            treedb_name,
            topic_name
        );

        tr2_replace_store_json(gobj, tranger, schema_filename, jn_schema);   // jn_schema owned. Error already logged
    } else {
        JSON_DECREF(cols)
    }

    /*------------------------------------*
     *      Open "user" lists
     *------------------------------------*/
    /*----------------------*
     *   Main index: "id"
     *----------------------*/
    create_topic_index(gobj, tranger, treedb_name, topic_name, "id");  // Error already logged

    char rt_id[NAME_MAX];   // fits: check_list_ids_of_new_topic(), or cut as it was (on disk)
    build_topic_list_id(rt_id, sizeof(rt_id), gobj, treedb_name, topic_name, topic_tkey);

    json_t *match_cond = json_pack("{s:s, s:b, s:s, s:I}",
        "id", rt_id,
        "backward", 1,
        "rkey", "",
        "load_record_callback", (json_int_t)(uintptr_t)load_id_callback
    );

    if(snap_tag) {
        // pon el current tag
        json_object_set_new(
            match_cond,
            "user_flag",
            json_integer(snap_tag)
        );
    }
    json_t *jn_extra = json_pack("{s:i, s:s}",
        "snap_tag", (int)snap_tag,
        "treedb_name", treedb_name
    );
    forget_keys_not_loaded(tranger, treedb_name, topic_name);
    json_t *rt = tranger2_open_list(
        tranger,
        topic_name,
        match_cond,     // owned
        jn_extra,       // owned
        rt_id,          // rt_id
        !master,        // rt_by_disk
        treedb_name    // creator
    );
    if(!rt) {
        note_topic_not_loaded(tranger, treedb_name, topic_name);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "tranger2_open_list() failed",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
    } else {
        note_keys_not_loaded(gobj, tranger, treedb_name, topic_name, rt);
        feed_id_list(rt, master);
        warn_plain_e2e_values(gobj, tranger, treedb_name, topic_name);
    }

    /*----------------------*
     *   Secondary indexes
     *----------------------*/
    json_t *iter_pkey2s = kw_get_list(gobj, jn_topic_var, "pkey2s", 0, 0);
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(iter_pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }

        /*------------------------------*
         *  Open pkey2 list
         *------------------------------*/
        create_topic_index(gobj, tranger, treedb_name, topic_name, pkey2_name);  // Error already logged
        build_topic_list_id(rt_id, sizeof(rt_id), gobj, treedb_name, topic_name, pkey2_name);

        json_t *match_cond2 = json_pack("{s:b, s:s, s:I}",
            "backward", 1,
            "rkey", "",
            "load_record_callback", (json_int_t)(uintptr_t)load_pkey2_callback
        );

//        if(snap_tag) { // TODO esto no está en timeranger1
//            // pon el current tag
//            json_object_set_new(
//                match_cond2,
//                "user_flag",
//                json_integer(snap_tag)
//            );
//        }

        json_t *jn_extra_ = json_pack("{s:i, s:s, s:s}",
            "snap_tag", (int)snap_tag,
            "treedb_name", treedb_name,
            "pkey2_name", pkey2_name
        );

        json_t *rt2 = tranger2_open_list(
            tranger,
            topic_name,
            match_cond2,    // owned
            jn_extra_,      // owned
            rt_id,          // rt_id
            !master,        // rt_by_disk
            treedb_name     // creator
        );
        if(!rt2) {
            note_topic_not_loaded(tranger, treedb_name, topic_name);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "tranger2_open_list() failed",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                NULL
            );
        } else {
            note_keys_not_loaded(gobj, tranger, treedb_name, topic_name, rt2);
            feed_only_md(rt2);
        }
    }
    JSON_DECREF(jn_topic_var)

    /*
     *  The schema just moved: a `file` column of this topic needs its hook
     *  in __assets__, and `create-topic` is a live command. During the open
     *  __assets__ does not exist yet and this does nothing -- treedb_open_db()
     *  runs the full pass once every topic is in.
     */
    if(topic) {
        derive_file_hooks(gobj, tranger, treedb_name);   // Errors already logged
    }

    return topic;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int treedb_close_topic(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*------------------------------*
     *  Close lists
     *------------------------------*/
    json_t *treedb = kw_get_subdict_value(gobj, tranger, "treedbs", treedb_name, 0, 0);
    if(!treedb) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "TreeDB not found",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        return -1;
    }

    tranger2_close_all_lists(
        tranger,
        topic_name,
        treedb_name,    // creator
        ""              // rt_id
    );
    forget_keys_not_loaded(tranger, treedb_name, topic_name);
    forget_pending_links(tranger, treedb_name, topic_name);

    /*----------------------*
     *  Remove topic data
     *----------------------*/
    /*  By key: the topic name is the caller's (delete-topic), and as a
     *  path `users`id` extracted the id index of `users`.  */
    json_t *data = json_object_get(treedb, topic_name);
    if(json_is_object(data)) {
        json_object_del(treedb, topic_name);
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "topic data not found",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int treedb_delete_topic(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*-----------------------------------*
     *  Only master, and BEFORE the topic
     *  is closed below: a replica would
     *  lose it from memory on the way to
     *  tranger2_delete_topic()'s refusal
     *-----------------------------------*/
    if(!json_boolean_value(json_object_get(tranger, "master"))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Only master can delete",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        return -1;
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(tranger, treedb_name, topic_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        return -1;
    }

    /*-----------------------------------*
     *  System topics cannot be deleted
     *-----------------------------------*/
    json_t *topic = tranger2_topic(tranger, topic_name);
    if(topic && json_boolean_value(json_object_get(topic, "system_topic"))) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot delete topic: system topic",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        return -1;
    }

    treedb_close_topic(tranger, treedb_name, topic_name);
    int ret = tranger2_delete_topic(tranger, topic_name);

    /*
     *  And the hooks this topic gave __assets__ go with it: left behind,
     *  they keep children that no longer exist, and the gc reads a hook
     *  that is not empty as "some node links this asset".
     */
    derive_file_hooks(gobj, tranger, treedb_name);   // Errors already logged

    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_list_treedb(
    json_t *tranger,
    json_t *kw      // owned, a kw: released with KW_DECREF
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *treedb_list = json_array();

    json_t *treedbs = kw_get_dict(gobj, tranger, "treedbs", 0, 0);
    if(!treedbs) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "NO TreeDB found",
            NULL
        );
        KW_DECREF(kw)
        return treedb_list;
    }
    const char *treedb_name; json_t *treedb;
    json_object_foreach(treedbs, treedb_name, treedb) {
        json_array_append_new(treedb_list, json_string(treedb_name));
    }

    KW_DECREF(kw)

    return treedb_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_topics(
    json_t *tranger,
    const char *treedb_name,
    json_t *jn_options // "dict" return list of dicts, otherwise return list of strings
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!jn_options) {
        jn_options = json_object();
    }
    json_t *treedb = kw_get_subdict_value(gobj, tranger, "treedbs", treedb_name, 0, 0);
    if(!treedb) {
        JSON_DECREF(jn_options)
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "TreeDB not found",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        return 0;
    }

    json_t *topic_list = json_array();

    char list_id[NAME_MAX*2];
    const char *topic_name; json_t *topic_records;
    json_object_foreach(treedb, topic_name, topic_records) {
        if(!json_is_object(topic_records)) {
            continue;
        }
        build_id_index_path(list_id, sizeof(list_id), treedb_name, topic_name);
        if(kw_get_bool(gobj, jn_options, "dict", 0, KW_WILD_NUMBER)) {
            json_t *dict = json_object();
            json_object_set_new(dict, "id", json_string(list_id));
            json_object_set_new(dict, "value", json_string(topic_name));
            json_array_append_new(topic_list, dict);
        } else {
            json_array_append_new(topic_list, json_string(topic_name));
        }
    }

    JSON_DECREF(jn_options)
    return topic_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC size_t treedb_topic_size(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    json_t *id_index = treedb_get_id_index( // Return is NOT YOURS
        tranger,
        treedb_name,
        topic_name
    );
    return json_object_size(id_index);
}




                    /*------------------------------------*
                     *      Testing
                     *------------------------------------*/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *my_json_type(json_t *field)
{
    if(json_is_string(field)) {
        if(strcasecmp(json_string_value(field), "blob")==0) {
            return "blob";
        } else {
            return "string";
        }
    } else if(json_is_integer(field)) {
        return "integer";
    } else if(json_is_object(field)) {
        return "object";
    } else if(json_is_array(field)) {
        return "array";
    } else if(json_is_boolean(field)) {
        return "boolean";
    } else if(json_is_real(field)) {
        return "real";
    } else if(json_is_null(field)) {
        return "null";
    } else {
        return "merde";
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int check_desc_field(json_t *desc, json_t *dato)
{
    int ret = 0;
    hgobj gobj = 0;
    /*
     *  Get description of field
     */
    const char *desc_id = kw_get_str(gobj, desc, "id", 0, 0);
    json_t *desc_type = kw_get_dict_value(gobj, desc, "type", 0, 0);
    json_t *desc_flag = kw_get_dict_value(gobj, desc, "flag", 0, 0);

    if(empty_string(desc_id)) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Field 'id' required",
            "desc",         "%j", desc,
            "dato",         "%j", dato,
            NULL
        );
        return -1;
    }
    if(strcmp(desc_id, "gbuffer")==0) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "key 'gbuffer' forbidden, is a reserved key",
            "desc",         "%j", desc,
            "dato",         "%j", dato,
            NULL
        );
        return -1;
    }
    if(!desc_type) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Field 'type' required",
            "desc",         "%j", desc,
            "dato",         "%j", dato,
            NULL
        );
        return -1;
    }

    /*
     *  Get value
     */
    json_t *value = kw_get_dict_value(gobj, dato, desc_id, 0, 0);

    /*
     *  Check required
     */
    if(kw_has_word(gobj, desc_flag, "required", 0)) {
        if(!value) {
            char temp[NAME_MAX];
            snprintf(temp, sizeof(temp), "Field required: '%s'", desc_id);
            log_data_fault(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", temp,
                "desc",         "%j", desc,
                "dato",         "%j", dato,
                "field",        "%s", desc_id,
                NULL
            );
            return -1;
        }
    }

    /*
     *  Check value type
     */
    const char *my_desc_type = my_json_type(desc_type);
    if(kw_has_word(gobj, desc_flag, "enum", 0)) {
        my_desc_type = "enum";
    }

    SWITCHS(my_desc_type) {
        /*----------------------------*
         *      Enum
         *----------------------------*/
        CASES("enum")
            if(!value) {
                break;  // absent and not required (checked above): nothing to check
            }
            json_t *desc_enum = kw_get_list(gobj, desc, "enum", 0, 0);
            switch(json_typeof(value)) { // json_typeof PROTECTED
            case JSON_ARRAY:
                {
                    int idx; json_t *v;
                    json_array_foreach(value, idx, v) {
                        switch(json_typeof(v)) {
                        case JSON_STRING:
                            if(!json_str_in_list(gobj, desc_enum, json_string_value(v), TRUE)) {
                                log_data_fault(gobj, 0,
                                    "function",     "%s", __FUNCTION__,
                                    "msgset",       "%s", MSGSET_TREEDB,
                                    "msg",          "%s", "Wrong enum type",
                                    "desc",         "%j", desc,
                                    "dato",         "%j", dato,
                                    "field",        "%s", desc_id,
                                    "value",        "%j", value,
                                    "v",            "%j", v,
                                    "value_to_be",  "%j", desc_enum,
                                    NULL
                                );
                                ret += -1;
                            }
                            break;
                        default:
                            log_data_fault(gobj, 0,
                                "function",     "%s", __FUNCTION__,
                                "msgset",       "%s", MSGSET_TREEDB,
                                "msg",          "%s", "Case not implemented",
                                "desc",         "%j", desc,
                                "dato",         "%j", dato,
                                "field",        "%s", desc_id,
                                "value",        "%j", value,
                                "v",            "%j", v,
                                "value_to_be",  "%j", desc_enum,
                                NULL
                            );
                            ret += -1;
                            break;
                        }

                    }
                }
                break;
            case JSON_STRING:
                if(!json_str_in_list(gobj, desc_enum, json_string_value(value), TRUE)) {
                    log_data_fault(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Wrong enum type",
                        "desc",         "%j", desc,
                        "dato",         "%j", dato,
                        "field",        "%s", desc_id,
                        "value",        "%j", value,
                        "value_to_be",  "%j", desc_enum,
                        NULL
                    );
                    ret += -1;
                }
                break;
            default:
                log_data_fault(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Enum value must be string or string's array",
                    "desc",         "%j", desc,
                    "dato",         "%j", dato,
                    "field",        "%s", desc_id,
                    "value",        "%j", value,
                    "value_to_be",  "%j", desc_enum,
                    NULL
                );
                ret += -1;
                break;
            }
            break;

        /*----------------------------*
         *      Enum
         *----------------------------*/
        CASES("blob")
            break;

        /*----------------------------*
         *      Json basic types
         *----------------------------*/
        DEFAULTS
            if(value) {
                const char *value_type = my_json_type(value);
                if(!kw_has_word(gobj, desc_type, value_type, 0)) {
                    log_data_fault(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Wrong basic type",
                        "desc",         "%j", desc,
                        "dato",         "%j", dato,
                        "field",        "%s", desc_id,
                        "value_type",   "%s", value_type,
                        "value_to_be",  "%j", desc_type,
                        NULL
                    );
                    ret += -1;
                }
            }
            break;
    } SWITCHS_END;

    return ret;
}

/***************************************************************************
 *  Return 0 if ok or # of errors in negative
 ***************************************************************************/
PUBLIC int parse_schema(
    json_t *schema  // not owned
)
{
    hgobj gobj = 0;
    if(!schema) {
        return -1;
    }

    int ret = 0;

    json_t *cols_desc = _treedb_create_topic_cols_desc();

    json_t *topics = kwid_new_dict(gobj,  schema, KW_VERBOSE, "topics");
    const char *topic_name; json_t *topic;
    json_object_foreach(topics, topic_name, topic) {
        ret += parse_schema_cols(
            cols_desc,
            kwid_new_list(gobj, topic, KW_VERBOSE, "cols")
        );
    }

    ret += parse_hooks(
        schema  // not owned
    );

    json_decref(topics);
    json_decref(cols_desc);

    return ret;
}

/***************************************************************************
 *  Return 0 if ok or # of errors in negative
 ***************************************************************************/
PUBLIC int parse_schema_cols(
    json_t *cols_desc,  // NOT owned
    json_t *dato  // owned
)
{
    hgobj gobj = 0;
    int ret = 0;

    if(!(json_is_object(dato) || json_is_array(dato))) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Data must be an {} or [{}]",
            "cols_desc",    "%j", cols_desc,
            NULL
        );
        JSON_DECREF(dato);
        return -1;
    }

    int idx; json_t *desc;

    if(json_is_object(dato)) {
        json_array_foreach(cols_desc, idx, desc) {
            ret += check_desc_field(desc, dato);
        }
        // A bad `id` is check_desc_field()'s to report: here it only names the column
        const char *col_name = json_string_value(json_object_get(dato, "id"));
        if(col_is_hook_and_fkey(gobj, "", col_name? col_name : "", dato)) {
            ret += -1;
        }
        if(col_e2e_fault(gobj, "", col_name? col_name : "", dato)) {
            ret += -1;
        }
        if(col_has_binary_field_name(gobj, col_name)) {
            ret += -1;
        }
    } else if(json_is_array(dato)) {
        int idx1; json_t *d;
        json_array_foreach(dato, idx1, d) {
            int idx2;
            json_array_foreach(cols_desc, idx2, desc) {
                ret += check_desc_field(desc, d);
            }
            const char *col_name = json_string_value(json_object_get(d, "id"));
            if(col_is_hook_and_fkey(gobj, "", col_name? col_name : "", d)) {
                ret += -1;
            }
            if(col_e2e_fault(gobj, "", col_name? col_name : "", d)) {
                ret += -1;
            }
            if(col_has_binary_field_name(gobj, col_name)) {
                ret += -1;
            }
        }
    }

    JSON_DECREF(dato);

    return ret;
}

/***************************************************************************
 *  The `fkey` mark of a column is DERIVED: parse_hooks() writes on a child's
 *  fkey column the one hook that fills it, `"fkey": {parent_topic: hook}`,
 *  and the loader keeps only the links it names. It is recomputed from the
 *  hooks at every open, so it must never reach a file: written into the
 *  child's topic_cols.json, it outlived a rename of the hook (only the
 *  PARENT's topic_version rises), and the child reloaded the old one --
 *  "Only can be one fkey" at every open, and the links of the new hook
 *  dropped at every restart (up to 7.24.1).
 ***************************************************************************/
PRIVATE void strip_fkey_marks_of_cols(json_t *cols) // not owned, MUTATED
{
    if(json_is_object(cols)) {
        const char *name; json_t *col;
        json_object_foreach(cols, name, col) {
            if(json_is_object(json_object_get(col, "fkey"))) {
                json_object_del(col, "fkey");
            }
        }
    } else if(json_is_array(cols)) {
        size_t idx; json_t *col;
        json_array_foreach(cols, idx, col) {
            if(json_is_object(json_object_get(col, "fkey"))) {
                json_object_del(col, "fkey");
            }
        }
    }
}

PRIVATE void strip_fkey_marks(json_t *schema) // not owned, MUTATED
{
    json_t *topics = json_object_get(schema, "topics");
    if(json_is_object(topics)) {
        const char *name; json_t *topic;
        json_object_foreach(topics, name, topic) {
            strip_fkey_marks_of_cols(json_object_get(topic, "cols"));
        }
    } else if(json_is_array(topics)) {
        size_t idx; json_t *topic;
        json_array_foreach(topics, idx, topic) {
            strip_fkey_marks_of_cols(json_object_get(topic, "cols"));
        }
    }
}

/***************************************************************************
 *  Return 0 if ok or # of errors in negative
 ***************************************************************************/
PUBLIC int parse_hooks(
    json_t *schema  // not owned
)
{
    hgobj gobj = 0;
    int ret = 0;

    json_t *topics = kwid_new_dict(gobj, schema, KW_VERBOSE, "topics");
    const char *topic_name; json_t *topic;

    /*
     *  The marks are recomputed from the hooks of THIS schema: the ones it
     *  carries (a stale one read from a file written by an older release,
     *  or those of an earlier pass) go first, or they read as second hooks.
     */
    json_object_foreach(topics, topic_name, topic) {
        strip_fkey_marks_of_cols(json_object_get(topic, "cols"));
    }

    json_object_foreach(topics, topic_name, topic) {
        json_t *cols = kwid_new_list(gobj, topic, KW_VERBOSE, "cols");
        if(!cols) {
            log_data_fault(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "topic without cols",
                "topic_name",   "%s", topic_name,
                NULL
            );
            ret += -1;
            continue;
        }
        int idx; json_t *col;
        json_array_foreach(cols, idx, col) {
            const char *id = kw_get_str(gobj, col, "id", 0, 0);
            json_t *flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
            /*-------------------------*
             *      Is a hook?
             *-------------------------*/
            if(kw_has_word(gobj, flag, "hook", 0)) {
                /*---------------------------------*
                 *  It's a hook, check the links
                 *---------------------------------*/
                json_t *hook = kw_get_dict(gobj, col, "hook", 0, 0);
                if(!hook) {
                    log_data_fault(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "column def with hook field not found",
                        "topic_name",   "%s", topic_name,
                        "id",           "%s", id,
                        NULL
                    );
                    gobj_trace_json(gobj, col, "column def with hook field not found");
                    ret += -1;
                    continue;
                }

                /*----------------------------*
                 *  Check edges
                 *----------------------------*/
                const char *link_topic_name; json_t *link_field;
                json_object_foreach(hook, link_topic_name, link_field) {
                    /*------------------------------*
                     *  Check link: who child node
                     *------------------------------*/
                    json_t *link_topic = KWID_GET_BY_KEYS(gobj, schema, 0, "topics", link_topic_name);
                    if(!link_topic) {
                        log_data_fault(gobj, 0,
                            "function",         "%s", __FUNCTION__,
                            "msgset",           "%s", MSGSET_TREEDB,
                            "msg",              "%s", "link topic not found",
                            "topic_name",       "%s", topic_name,
                            "id",               "%s", id,
                            "link_topic_name",  "%s", link_topic_name,
                            NULL
                        );
                        ret += -1;
                        continue;
                    }
                    const char *s_link_field = json_string_value(link_field);
                    json_t *field = KWID_GET_BY_KEYS(gobj, link_topic, 0, "cols", s_link_field);
                    if(!field) {
                        log_data_fault(gobj, 0,
                            "function",         "%s", __FUNCTION__,
                            "msgset",           "%s", MSGSET_TREEDB,
                            "msg",              "%s", "link field not found",
                            "topic_name",       "%s", topic_name,
                            "id",               "%s", id,
                            "link_topic_name",  "%s", link_topic_name,
                            "link_field",       "%s", s_link_field,
                            NULL
                        );
                        gobj_trace_json(gobj, link_topic, "link field not found");
                        ret += -1;
                    }

                    // CHEQUEA que tiene el flag fkey
                    json_t *jn_flag = kwid_get(gobj, field, 0, "flag");
                    if(!kw_has_word(gobj, jn_flag, "fkey", 0)) {
                        log_data_fault(gobj, 0,
                            "function",         "%s", __FUNCTION__,
                            "msgset",           "%s", MSGSET_TREEDB,
                            "msg",              "%s", "link field must be a fkey",
                            "topic_name",       "%s", topic_name,
                            "id",               "%s", id,
                            "link_topic_name",  "%s", link_topic_name,
                            "link_field",       "%s", s_link_field,
                            NULL
                        );
                        ret += -1;
                        continue;
                    }

                    /*
                     *  An fkey answers to ONE hook: `field.fkey` holds one
                     *  {topic: hook}, and the loader keeps only the links it
                     *  names, so a second hook on it dropped the first one's
                     *  links in silence. The check was `kw_has_word()` on the
                     *  dict -- true only for a `true` value -- and never fired.
                     *  The same hook met again is not a second one: a schema
                     *  is parsed at validation and again at open.
                     */
                    json_t *prev_fkey = json_object_get(field, "fkey");
                    if(prev_fkey) {
                        const char *prev_hook = json_string_value(
                            json_object_get(prev_fkey, topic_name)
                        );
                        if(json_object_size(prev_fkey) != 1 || !prev_hook ||
                                strcmp(prev_hook, id) != 0) {
                            log_data_fault(gobj, 0,
                                "function",         "%s", __FUNCTION__,
                                "msgset",           "%s", MSGSET_TREEDB,
                                "msg",              "%s", "Only can be one fkey",
                                "topic_name",       "%s", topic_name,
                                "id",               "%s", id,
                                "link_topic_name",  "%s", link_topic_name,
                                "link_field",       "%s", s_link_field,
                                "fkey",             "%j", prev_fkey,
                                NULL
                            );
                            ret += -1;
                            continue;
                        }
                    }

                    json_object_set_new(
                        field,
                        "fkey",
                        json_pack("{s:s}",
                            topic_name, id
                        )
                    );
                }

            } else {
                /*---------------------------------*
                 *  It's not a hook,
                 *  check it hasn't link/reverse
                 *---------------------------------*/
                if(kw_has_key(col, "link")) {
                    log_data_fault(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Not hook with a link",
                        "topic_name",   "%s", topic_name,
                        "id",           "%s", id,
                        NULL
                    );
                    ret += -1;
                }
                if(kw_has_key(col, "reverse")) {
                    log_data_fault(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Not hook with a reverse",
                        "topic_name",   "%s", topic_name,
                        "id",           "%s", id,
                        NULL
                    );
                    ret += -1;
                }
            }
        }
        JSON_DECREF(cols)
    }

    JSON_DECREF(topics)

    return ret;
}

/***************************************************************************
 * Return a list of hook field names of the topic.
 * Return MUST be decref
 ***************************************************************************/
PUBLIC json_t *topic_desc_hook_names(
    json_t *topic_desc // owned
)
{
    hgobj gobj = 0;
    json_t *jn_hook_field_names = json_array();

    int idx; json_t *col;
    json_array_foreach(topic_desc, idx, col) {
        json_t *flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        /*-------------------------*
         *      Is a hook?
         *-------------------------*/
        if(kw_has_word(gobj, flag, "hook", 0)) {
            json_array_append(jn_hook_field_names, json_object_get(col, "id"));
        }
    }
    JSON_DECREF(topic_desc)
    return jn_hook_field_names;
}

/***************************************************************************
 * Return a list of fkeys field names of the topic.
 * Return MUST be decref
 ***************************************************************************/
PUBLIC json_t *topic_desc_fkey_names(
    json_t *topic_desc // owned
)
{
    hgobj gobj = 0;
    json_t *jn_fkey_field_names = json_array();

    int idx; json_t *col;
    json_array_foreach(topic_desc, idx, col) {
        json_t *flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        /*-------------------------*
         *      Is a fkey?
         *-------------------------*/
        if(kw_has_word(gobj, flag, "fkey", 0)) {
            json_array_append(jn_fkey_field_names, json_object_get(col, "id"));
        }
    }
    JSON_DECREF(topic_desc)
    return jn_fkey_field_names;
}




                    /*------------------------------------*
                     *      Write/Read to/from tranger
                     *------------------------------------*/




/***************************************************************************
 *  The refs of an fkey value, as a list, a dict or a string (`type`:
 *  "list", "dict", "string").
 *
 *  `skip_wrong` FALSE (a value to write, from outside): a wrong ref
 *  refuses the whole value, NULL is returned (logged).
 *  `skip_wrong` TRUE (the save of a node, convert_node2tranger(), or a
 *  read of a record): a wrong ref is left out, logged, and the other refs
 *  are kept. A save that refused the whole value saved the record without
 *  the column, and the valid refs of it were lost at the next open.
 ***************************************************************************/
PRIVATE json_t *filtra_fkeys(
    const char *topic_name,
    const char *col_name,
    const char *type,
    json_t *value,  // not owned
    BOOL skip_wrong
)
{
    hgobj gobj = 0;
    json_t *jn_list = json_array();

    switch(json_typeof(value)) {
    case JSON_ARRAY:
        {
            int idx; json_t *v;
            json_array_foreach(value, idx, v) {
                if(json_typeof(v)==JSON_STRING) {
                    // String format
                    const char *id = json_string_value(v);
                    if(empty_string(id)) {
                        continue;
                    }
                    if(count_char(id, '^')==2) {
                        json_array_append_new(jn_list, json_string(id));
                    } else {
                        log_data_fault(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_PARAMETER,
                            "msg",          "%s", "Wrong fkey reference: must be \"topic_name^id^hook_name\"",
                            "topic_name",   "%s", topic_name,
                            "col_name",     "%s", col_name,
                            "ref",          "%s", id,
                            NULL
                        );
                        if(skip_wrong) {
                            continue;
                        }
                        json_decref(jn_list);
                        return NULL;
                    }
                } else if(json_typeof(v)==JSON_OBJECT) {
                    char temp[TREEDB_REF_MAX];
                    /*  A peer's ref: a field that is not a string is said
                     *  below, once, not by the reader with a stack  */
                    const char *id = json_string_value(json_object_get(v, "id"));
                    const char *topic_name_ = json_string_value(json_object_get(v, "topic_name"));
                    const char *hook_name = json_string_value(json_object_get(v, "hook_name"));
                    if(!id || !topic_name_ || !hook_name ||
                            strchr(id, '^') || strchr(topic_name_, '^') || strchr(hook_name, '^')) {
                        log_data_fault(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_PARAMETER,
                            "msg",          "%s", "Wrong fkey reference: must be {topic_name,id,hook_name}",
                            "topic_name",   "%s", topic_name_,
                            "col_name",     "%s", col_name,
                            "ref",          "%j", v,
                            NULL
                        );
                        if(skip_wrong) {
                            continue;
                        }
                        json_decref(jn_list);
                        return NULL;
                    }
                    if(build_ref(gobj, temp, sizeof(temp), topic_name_, id, hook_name)<0) {
                        // Error already logged
                        if(skip_wrong) {
                            continue;
                        }
                        json_decref(jn_list);
                        return NULL;
                    }
                    json_array_append_new(jn_list, json_string(temp));
                }
            }
        }
        break;
    case JSON_OBJECT:
        {
            const char *id; json_t *v;
            json_object_foreach(value, id, v) {
                if(count_char(id, '^')==2) {
                    json_array_append_new(jn_list, json_string(id));
                } else {
                    log_data_fault(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "Wrong fkey reference: must be \"topic_name^id^hook_name\"",
                        "topic_name",   "%s", topic_name,
                        "col_name",     "%s", col_name,
                        "ref",          "%s", id,
                        "v",            "%j", v,
                        NULL
                    );
                    if(skip_wrong) {
                        continue;
                    }
                    json_decref(jn_list);
                    return NULL;
                }
            }
        }
        break;
    case JSON_STRING:
        {
            const char *id = json_string_value(value);
            if(empty_string(id)) {
                break;
            }
            if(count_char(id, '^')==2) {
                json_array_append_new(jn_list, json_string(id));
            } else {
                log_data_fault(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "Wrong fkey reference: must be \"topic_name^id^hook_name\"",
                    "topic_name",   "%s", topic_name,
                    "col_name",     "%s", col_name,
                    "ref",          "%s", id,
                    NULL
                );
                if(!skip_wrong) {
                    json_decref(jn_list);
                    return NULL;
                }
            }
        }
        break;

    case JSON_NULL:
        json_decref(jn_list);
        return NULL;

    default:
        log_data_fault(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Wrong fkey reference: type unknown",
            "topic_name",   "%s", topic_name,
            "col_name",     "%s", col_name,
            "v",            "%j", value,
            NULL
        );
        json_decref(jn_list);
        return NULL;
    }

    json_t *mix_ids = 0;

    SWITCHS(type) {
        CASES("list")
            mix_ids = json_incref(jn_list);
            break;

        CASES("dict")
            mix_ids = json_object();
            int idx; json_t *v;
            json_array_foreach(jn_list, idx, v) {
                json_object_set_new(mix_ids, json_string_value(v), json_true());
            }
            break;

        CASES("string")
            if(json_array_size(jn_list) > 1) {
                log_data_fault(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "Wrong fkey reference: must be one string",
                    "topic_name",   "%s", topic_name,
                    "col_name",     "%s", col_name,
                    "list",         "%j", jn_list,
                    NULL
                );
                json_decref(jn_list);
                return 0;

            } else if(json_array_size(jn_list) == 1) {
                mix_ids = json_string(json_string_value(json_array_get(jn_list, 0)));

            } else {
                mix_ids = json_string("");
            }
            break;

        DEFAULTS
            break;
    } SWITCHS_END

    json_decref(jn_list);

    return mix_ids;
}

/***************************************************************************
 *  Check a value against the `enum` list its column declares.
 *
 *  The list is what the schema promises the column holds, and it was only
 *  ever checked when a SCHEMA was parsed (check_desc_field), never when a
 *  NODE was written — so the promise did not survive the first write.
 ***************************************************************************/
PRIVATE int check_enum_value(
    const char *topic_name, // used only for log
    const char *field,
    json_t *col,    // NOT owned
    json_t *value   // NOT owned, the value about to be stored
)
{
    hgobj gobj = 0;

    json_t *desc_enum = kw_get_list(gobj, col, "enum", 0, 0);
    if(!desc_enum) {
        return 0;
    }

    json_t *values = json_is_array(value)? value: NULL;
    int idx; json_t *v;
    int ret = 0;

    if(!values) {
        values = json_array();
        json_array_append(values, value);
    } else {
        json_incref(values);
    }

    json_array_foreach(values, idx, v) {
        if(!json_is_string(v)) {
            continue;
        }
        if(!json_str_in_list(gobj, desc_enum, json_string_value(v), TRUE)) {
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Value not in enum",
                "topic_name",   "%s", topic_name,
                "field",        "%s", field,
                "value",        "%j", v,
                "value_to_be",  "%j", desc_enum,
                NULL
            );
            ret = -1;
        }
    }

    JSON_DECREF(values)

    return ret;
}

/***************************************************************************
 *  The column flags (COLF_*) of a `flag`, as topic_cols_read() reads them
 ***************************************************************************/
PRIVATE uint32_t col_flags(json_t *desc_flag)
{
    uint32_t flags = 0;
    for(int i=0; col_flag_words[i].word; i++) {
        if(kw_has_word(0, desc_flag, col_flag_words[i].word, 0)) {
            flags |= col_flag_words[i].bit;
        }
    }
    return flags;
}

/***************************************************************************
 *  Normalize a new treedb node field.
 *  `type` and `flags` are the column's as read by topic_cols_get(), or NULL
 *  to read them from `col` here, in this order.
 ***************************************************************************/
PRIVATE int normalize_node_field_value(
    const char *topic_name, // used only for log
    const char *field,
    json_t *col,    // NOT owned
    const char *type,       // NULL: col["type"]
    const uint32_t *flags,  // NULL: of col["flag"]
    json_t *record, // NOT owned
    json_t *value   // NOT owned
)
{
    hgobj gobj = 0;

    if(!type) {
        type = kw_get_str(gobj, col, "type", 0, KW_REQUIRED);
    }
    if(!type) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Col desc without 'type'",
            "topic_name",   "%s", topic_name,
            "col",          "%j", col,
            "field",        "%s", field,
            NULL
        );
        return -1;
    }
    uint32_t f = flags? *flags : col_flags(kw_get_dict_value(gobj, col, "flag", 0, 0));

    /*
     *  Required. A `now` column is the clock's, not the caller's: nobody
     *  sends it, and `required` cannot be asking for it.
     */
    if((f & COLF_REQUIRED) && !(f & COLF_NOW)) {
        if(!value) {
            char temp[NAME_MAX];
            snprintf(temp, sizeof(temp), "Field required: '%s'", field);
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", temp,
                "topic_name",   "%s", topic_name,
                "field",        "%s", field,
                "value",        "%j", value,
                NULL
            );
            return -1;
        }
    }

    BOOL is_hook = (f & COLF_HOOK)?TRUE:FALSE;
    BOOL is_fkey = (f & COLF_FKEY)?TRUE:FALSE;
    // BOOL is_persistent = (f & COLF_PERSISTENT)?TRUE:FALSE;
    // if(!(is_persistent || is_hook || is_fkey)) {
    //     // Not save to tranger
    //     // Save to tranger only persistent or hooks or fkeys
    //     return 0;
    // }

    BOOL wild_conversion = (f & COLF_WILD)?TRUE:FALSE;
    BOOL is_enum = (f & COLF_ENUM)?TRUE:FALSE;
    BOOL is_now = (f & COLF_NOW)?TRUE:FALSE;
    BOOL is_time = (f & COLF_TIME)?TRUE:FALSE;
    BOOL is_template = (f & COLF_TEMPLATE)?TRUE:FALSE;

    /*
     *  Null
     */
    if(json_is_null(value)) {
        if(!(is_hook || is_fkey || is_enum)) {
            if(f & COLF_NOTNULL) {
                log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Field cannot be null",
                    "topic_name",   "%s", topic_name,
                    "field",        "%s", field,
                    "value",        "%j", value,
                    NULL
                );
                return -1;
            } else {
                json_object_set(record, field, value);
                return 0;
            }
        }
    }

    const char *real_type = type;
    if(is_hook) {
        type = "hook";
    } else if(is_fkey) {
        type = "fkey";
    } else if(is_enum) {
        type = "enum";
    } else if(is_template) {
        type = "template";
    }

    SWITCHS(type) {
        CASES("hook")
            SWITCHS(real_type) {
                CASES("dict")
                CASES("object")
                    json_object_set_new(record, field, json_object());
                    break;

                CASES("string")
                    json_object_set_new(record, field, json_string(""));
                    break;

                CASES("list")
                CASES("array")
                    json_object_set_new(record, field, json_array());
                    break;

                DEFAULTS
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Bad hook col type ",
                        "topic_name",   "%s", topic_name,
                        "col",          "%j", col,
                        "field",        "%s", field,
                        "type",         "%s", type,
                        NULL
                    );
                    return -1;
            } SWITCHS_END;
            break;

        CASES("fkey")
            SWITCHS(real_type) {
                CASES("list")
                CASES("array")
                    // Do not allow data to be entered during creation.
                    json_object_set_new(record, field, json_array());
                    break;

                CASES("dict")
                CASES("object")
                    // Do not allow data to be entered during creation.
                    json_object_set_new(record, field, json_object());
                    break;

                CASES("string")
                    // Do not allow data to be entered during creation.
                    json_object_set_new(record, field, json_string(""));
                    break;

                DEFAULTS
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Bad fkey col type ",
                        "topic_name",   "%s", topic_name,
                        "col",          "%j", col,
                        "field",        "%s", field,
                        "type",         "%s", type,
                        NULL
                    );
                    return -1;
            } SWITCHS_END;
            break;

        CASES("enum")
            SWITCHS(real_type) {
                CASES("string")
                    if(!value) {
                        json_object_set_new(record, field, json_string(""));
                    } else if(json_is_string(value)) {
                        json_object_set(record, field, value);
                    } else if(wild_conversion) {
                        char *v = jn2string(value);
                        json_object_set_new(record, field, json_string(v));
                        GBMEM_FREE(v)
                    } else {
                        log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_TREEDB,
                            "msg",          "%s", "Value must be string",
                            "topic_name",   "%s", topic_name,
                            "col",          "%j", col,
                            "field",        "%s", field,
                            "value",        "%j", value,
                            NULL
                        );
                        return -1;
                    }
                    break;

                CASES("list")
                CASES("array")
                    if(JSON_TYPEOF(value, JSON_ARRAY)) {
                        json_object_set(record, field, value);

                    } else if(JSON_TYPEOF(value, JSON_STRING)) {
                        json_t *v = legalstring2json(json_string_value(value), FALSE);
                        if(json_is_array(v)) {
                            json_object_set_new(record, field, v);
                        } else {
                            json_decref(v);
                            json_object_set_new(record, field, json_array());
                        }
                    } else {
                        json_object_set_new(record, field, json_array());
                    }
                    break;

                DEFAULTS
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Bad enum col type ",
                        "topic_name",   "%s", topic_name,
                        "col",          "%j", col,
                        "field",        "%s", field,
                        "type",         "%s", type,
                        NULL
                    );
                    return -1;
            } SWITCHS_END;

            /*
             *  Only what the caller supplied: an absent optional field is
             *  stored as "" or [], which no enum has to list.
             */
            if(value) {
                if(check_enum_value(
                    topic_name,
                    field,
                    col,
                    json_object_get(record, field)
                )<0) {
                    return -1;  // Error already logged
                }
            }
            break;

        CASES("list")
        CASES("array")
            if(JSON_TYPEOF(value, JSON_ARRAY)) {
                json_object_set(record, field, value);

            } else if(JSON_TYPEOF(value, JSON_STRING)) {
                json_t *v = legalstring2json(json_string_value(value), FALSE);
                if(json_is_array(v)) {
                    json_object_set_new(record, field, v);
                } else {
                    json_decref(v);
                    json_object_set_new(record, field, json_array());
                }
            } else {
                json_object_set_new(record, field, json_array());
            }
            break;

        CASES("template")
        CASES("dict")
        CASES("object")
            if(JSON_TYPEOF(value, JSON_OBJECT)) {
                json_object_set(record, field, value);

            } else if(JSON_TYPEOF(value, JSON_STRING)) {
                json_t *v = legalstring2json(json_string_value(value), FALSE);
                if(json_is_object(v)) {
                    json_object_set_new(record, field, v);
                } else {
                    json_decref(v);
                    json_object_set_new(record, field, json_object());
                }
            } else {
                json_object_set_new(record, field, json_object());
            }
            break;

        CASES("blob")
            /*
             *  HACK a blob holds whatever it is given, SCALARS INCLUDED. It
             *  used to keep only arrays and objects and replace anything else
             *  with {}, which is not a blob: a column's `default` is declared
             *  blob and `'default': 'es'` was stored as an empty dict, so the
             *  default was gone and nothing said so.
             */
            if(value) {
                json_object_set(record, field, value);
            } else {
                json_object_set_new(record, field, json_object());
            }
            break;

        CASES("string")
            if(value && (f & COLF_E2E)) {
                /*
                 *  An 'e2e' column holds what the client encrypted, or
                 *  nothing. A plain value is refused, never stored: the
                 *  client that sends one has a fault, and the store would
                 *  keep in clear what its owner wanted encrypted.
                 */
                const char *text = json_string_value(value);
                if(!text || (text[0] && !e2e_value_ok(text))) {
                    log_data_fault(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Value of an 'e2e' column is not encrypted by the client (e2e:1:<key id>:<nonce>:<ciphertext>): refused",
                        "topic_name",   "%s", topic_name,
                        "field",        "%s", field,
                        NULL
                    );
                    return -1;
                }
            }
            if(!value) {
                json_object_set_new(record, field, json_string(""));
            } else if(json_is_string(value)) {
                json_object_set(record, field, value);
            } else if(wild_conversion) {
                char *v = jn2string(value);
                json_object_set_new(record, field, json_string(v));
                GBMEM_FREE(v)
            } else {
                log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Value must be string",
                    "topic_name",   "%s", topic_name,
                    "col",          "%j", col,
                    "field",        "%s", field,
                    "value",        "%j", value,
                    NULL
                );
                return -1;
            }
            break;

        CASES("integer")
            if(is_now) {
                time_t t_now;
                time(&t_now);
                json_object_set_new(record, field, json_integer(t_now));
            } else if(!value) {
                if(is_time) {
                    time_t t_now;
                    time(&t_now);
                    json_object_set_new(record, field, json_integer(t_now));
                } else {
                    json_object_set_new(record, field, json_integer(0));
                }
            } else if(json_is_integer(value)) {
                json_object_set(record, field, value);
            } else if(wild_conversion) {
                json_int_t v = jn2integer(value);
                json_object_set_new(record, field, json_integer(v));
            } else {
                json_int_t v = jn2integer(value);
                json_object_set_new(record, field, json_integer(v));
                gobj_log_warning(gobj, __peer_data__? 0 : LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Value must be integer",
                    "topic_name",   "%s", topic_name,
                    "col",          "%j", col,
                    "field",        "%s", field,
                    "value",        "%j", value,
                    "v",            "%d", (int)v,
                    NULL
                );
            }
            break;

        CASES("real")
            if(!value) {
                json_object_set_new(record, field, json_real(0.0));
            } else if(json_is_real(value)) {
                json_object_set(record, field, value);
            } else if(wild_conversion) {
                double v = jn2real(value);
                json_object_set_new(record, field, json_real(v));
            } else {
                double v = jn2real(value);
                json_object_set_new(record, field, json_real(v));
                gobj_log_warning(gobj, __peer_data__? 0 : LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Value must be real",
                    "topic_name",   "%s", topic_name,
                    "col",          "%j", col,
                    "field",        "%s", field,
                    "value",        "%j", value,
                    "v",            "%f", v,
                    NULL
                );
            }
            break;

        CASES("boolean")
            BOOL v = jn2bool(value);
            json_object_set_new(record, field, v?json_true():json_false());
            break;

        DEFAULTS
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Col type unknown",
                "topic_name",   "%s", topic_name,
                "col",          "%j", col,
                "field",        "%s", field,
                "type",         "%s", type,
                NULL
            );
            return -1;
    } SWITCHS_END

    return 0;
}

/***************************************************************************
 *  Convert field values from disk to memory
 ***************************************************************************/
PRIVATE int set_mem_field_value(
    const char *topic_name, // used only for log
    const char *field,
    json_t *col,    // NOT owned
    json_t *record, // NOT owned
    json_t *value   // NOT owned
)
{
    hgobj gobj = 0;

    const char *type = kw_get_str(gobj, col, "type", 0, KW_REQUIRED);
    if(!type) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Col desc without 'type'",
            "topic_name",   "%s", topic_name,
            "col",          "%j", col,
            "field",        "%s", field,
            NULL
        );
        return -1;
    }

    SWITCHS(type) {
        CASES("list")
        CASES("array")
            if(JSON_TYPEOF(value, JSON_ARRAY)) {
                json_object_set(record, field, value);
            } else {
                json_object_set_new(record, field, json_array());
            }
            break;

        CASES("dict")
        CASES("object")
            if(JSON_TYPEOF(value, JSON_OBJECT)) {
                json_object_set(record, field, value);
            } else {
                json_object_set_new(record, field, json_object());
            }
            break;

        CASES("string")
            if(!value) {
                json_object_set_new(record, field, json_string(""));
            } else if(json_is_string(value)) {
                json_object_set(record, field, value);
            } else {
                char *v = jn2string(value);
                json_object_set_new(record, field, json_string(v));
                GBMEM_FREE(v);
            }
            break;

        CASES("integer")
            if(!value) {
                json_object_set_new(record, field, json_integer(0));
            } else if(json_is_integer(value)) {
                json_object_set(record, field, value);
            } else {
                json_int_t v = jn2integer(value);
                json_object_set_new(record, field, json_integer(v));
            }
            break;
        CASES("real")
            if(!value) {
                json_object_set_new(record, field, json_real(0.0));
            } else if(json_is_real(value)) {
                json_object_set(record, field, value);
            } else {
                double v = jn2real(value);
                json_object_set_new(record, field, json_real(v));
            }
            break;

        CASES("boolean")
            BOOL v = jn2bool(value);
            json_object_set_new(record, field, v?json_true():json_false());
            break;

        CASES("blob")
            /*  Reading back what the write kept: scalars included  */
            if(value) {
                json_object_set(record, field, value);
            } else {
                json_object_set_new(record, field, json_object());
            }
            break;

        DEFAULTS
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Col type unknown",
                "field",        "%s", field,
                "type",         "%s", type,
                NULL
            );
            return -1;
    } SWITCHS_END;

    return 0;
}

/***************************************************************************
 *  Convert from mem to mem
 ***************************************************************************/
PUBLIC int set_volatil_values(
    json_t *tranger,
    const char *topic_name,
    json_t *node,  // NOT owned
    json_t *kw, // NOT owned
    BOOL broadcast
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    if(!cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return 0;
    }

    const char *field; json_t *col;
    json_object_foreach(cols, field, col) {
        json_t *value = kw_get_dict_value(
            gobj,
            kw,
            field,
            0,
            0
        );
        if(!value) {
            value = kw_get_dict_value(gobj, col, "default", 0, 0);
        }

        const char *field_ = kw_get_str(gobj, col, "id", 0, KW_REQUIRED);
        if(!field_) {
            continue;
        }
        const char *type = kw_get_str(gobj, col, "type", 0, KW_REQUIRED);
        if(!type) {
            continue;
        }
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_persistent = kw_has_word(gobj, desc_flag, "persistent", 0)?TRUE:FALSE;
        BOOL is_hook = kw_has_word(gobj, desc_flag, "hook", 0)?TRUE:FALSE;
        BOOL is_fkey = kw_has_word(gobj, desc_flag, "fkey", 0)?TRUE:FALSE;
        if((is_persistent || is_hook || is_fkey)) {
            continue;
        }
        if(__peer_data__ && is_col_of_the_yuno(col_flags(desc_flag))) {
            continue;
        }

        set_mem_field_value(
            topic_name,
            field_,
            col,
            node,   // NOT owned
            value   // NOT owned
        );
    }

    if(broadcast) {
        /*-------------------------------*
         *      Get node info
         *-------------------------------*/
        const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", 0, 0);

        /*-------------------------------*
         *  Get callback
         *-------------------------------*/
        json_t *treedb = KWID_GET_BY_KEYS(gobj, tranger, 0, "treedbs", treedb_name);
        treedb_callback_t treedb_callback =
            (treedb_callback_t)(size_t)kw_get_int(gobj,
            treedb,
            "__treedb_callback__",
            0,
            0
        );
        void *user_data =
            (void *)(uintptr_t)kw_get_int(gobj,
            treedb,
            "__treedb_callback_user_data__",
            0,
            0
        );

        /*----------------------------------*
         *  Call Callback
         *----------------------------------*/
        if(treedb_callback) {
            /*
             *  Inform user in real time
             */
            JSON_INCREF(node)
            run_treedb_callback(treedb_callback,
                user_data,
                tranger,
                treedb_name,
                topic_name,
                EV_TREEDB_NODE_UPDATED,
                node
            );
            treedb_callback = 0; // Not inform more
        }
    }

    JSON_DECREF(cols)
    return 0;
}

/***************************************************************************
 *  The id inside an fkey reference: "topics^device_groups^cols" -> the
 *  middle segment. Returns "" when the reference is not one.
 ***************************************************************************/
PRIVATE const char *fkey_ref_id(json_t *fkeys, char *bf, int bfsize)
{
    hgobj gobj = 0;
    *bf = 0;

    const char *ref = NULL;
    if(json_is_array(fkeys)) {
        ref = json_string_value(json_array_get(fkeys, 0));
    } else if(json_is_string(fkeys)) {
        ref = json_string_value(fkeys);
    }
    if(empty_string(ref)) {
        return bf;
    }

    const char *p = strchr(ref, '^');
    if(!p) {
        return bf;
    }
    p++;
    const char *q = strchr(p, '^');
    int len = q? (int)(q - p): (int)strlen(p);
    if(len <= 0 || len >= bfsize) {
        return bf;
    }
    memcpy(bf, p, len);
    bf[len] = 0;

    (void)gobj;
    return bf;
}

/***************************************************************************
 *  The time of the tkey of a node about to be written must fit the md2 row
 *  of its record: `values` is the record a create appends, or the values
 *  an update writes (a tkey it does not write keeps the time the node
 *  had). The time is the one tranger2_append_record() computes
 *  (tranger2_record_tkey_time(): an integer, or a string read by
 *  tranger2_time_of_json_text() -- the text of a JSON integer as that integer,
 *  a date x1000 on an sf_tm_ms topic), and past TRANGER2_MAX_TIME the append
 *  keeps it CUT, the flags over its high bits. A topic made by a peer can
 *  have a string tkey, and "@99999999999999 +0000" in it was a node whose
 *  __tm__ was not its date, without a word; a text
 *  that is no date was NOW up to 7.29.3, and is refused too, as one
 *  written as a number that is not a JSON integer (" 5", "10.5"). Refused
 *  before anything is written: a WARNING in a peer's window, an ERROR for
 *  a C caller (log_data_fault()). -1 refused, 0 it fits.
 ***************************************************************************/
PRIVATE int refuse_tkey_time_past_max(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *id,
    json_t *values  // NOT owned
)
{
    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    BOOL fits = TRUE;
    uint64_t tm = tranger2_record_tkey_time(topic, values, &fits);
    if(fits) {
        return 0;
    }
    const char *tkey = json_string_value(json_object_get(topic, "tkey"));
    json_t *jn_value = tkey? json_object_get(values, tkey) : NULL;
    const char *svalue = json_is_string(jn_value)? json_string_value(jn_value) : "";
    system_flag2_t system_flag = (system_flag2_t)json_integer_value(json_object_get(topic, "system_flag"));
    json_int_t text_value;
    const char *why = NULL;
    if(json_is_string(jn_value) && tranger2_time_of_json_text(
            jn_value, (system_flag & sf_tm_ms)? TRUE : FALSE, FALSE, &text_value, &why) == -1) {
        log_data_fault(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Node refused: its tkey is a text that is no date",
            "why",          "%s", why,
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id? id : "",
            "tkey",         "%s", tkey? tkey : "",
            "value",        "%.*s", utf8_prefix_len(svalue, 64), svalue,
            NULL
        );
        gobj_log_set_last_message(
            "'%s': its tkey '%s' is a text that is no date: %s",
            topic_name, tkey? tkey : "", why
        );
        return -1;
    }
    log_data_fault(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", "Node refused: the time of its tkey does not fit a record (negative, or past 44 bits)",
        "treedb_name",  "%s", treedb_name,
        "topic_name",   "%s", topic_name,
        "id",           "%s", id? id : "",
        "tkey",         "%s", tkey? tkey : "",
        "value",        "%.*s", utf8_prefix_len(svalue, 64), svalue,
        "int_value",    "%" JSON_INTEGER_FORMAT, json_integer_value(jn_value),
        "tm",           "%" PRIu64, tm,
        NULL
    );
    gobj_log_set_last_message(
        "'%s': the time of its tkey '%s' does not fit a record (negative, or past 44 bits)",
        topic_name, tkey? tkey : ""
    );
    return -1;
}

/***************************************************************************
 *  A stored schema where an 'e2e' column is the tkey or a pkey2 of its
 *  topic: the open refuses the new topic. The two halves are in two nodes,
 *  so it is asked in the write of each one: `topics` with its pkey2s (the
 *  tkey of a topic does not change), and `cols` with its flag. Only a fault that the write makes: a node that had it already can
 *  be changed in the rest. TRUE, logged, when the write must be refused.
 ***************************************************************************/
PRIVATE BOOL stored_e2e_key_fault(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,     // "topics" or "cols" of the system schema
    json_t *node,               // NOT owned, the node as it would be stored
    json_t *previous            // NOT owned, NULL on create
)
{
    char bad[NAME_MAX];
    const char *why = NULL;
    const char *stored_topic = "";
    if(strcmp(topic_name, "topics")==0) {
        json_t *pkey2s = json_object_get(node, "pkey2s");
        if(!previous || json_equal(pkey2s, json_object_get(previous, "pkey2s"))) {
            return FALSE;   // a new topic has no columns yet
        }
        json_t *cols = json_object();   // the columns by their bare name
        const char *col_id; json_t *col;
        json_object_foreach(json_object_get(node, "cols"), col_id, col) {
            const char *name = json_string_value(json_object_get(col, "value"));
            if(!empty_string(name)) {
                json_object_set(cols, name, col);
            }
        }
        why = e2e_key_fault(gobj, NULL, pkey2s, cols, bad, sizeof(bad));
        JSON_DECREF(cols)
        stored_topic = kw_get_str(gobj, node, "value", "", 0);

    } else {
        const char *name = kw_get_str(gobj, node, "value", "", 0);
        if(empty_string(name) ||
                !kw_has_word(gobj, kw_get_dict_value(gobj, node, "flag", 0, 0), "e2e", 0) ||
                (previous && kw_has_word(
                    gobj, kw_get_dict_value(gobj, previous, "flag", 0, 0), "e2e", 0))) {
            return FALSE;
        }
        /*
         *  Its topic, by the id: `<id of the topic>.<name>`. The fkey of
         *  a node being created is empty: its link comes after
         */
        const char *id = kw_get_str(gobj, node, "id", "", 0);
        size_t id_len = strlen(id);
        size_t name_len = strlen(name);
        char topic_id[NAME_MAX];
        if(id_len <= name_len + 1 || id_len - name_len - 1 >= sizeof(topic_id) ||
                id[id_len - name_len - 1] != '.' || strcmp(id + id_len - name_len, name)!=0) {
            return FALSE;   // not a qualified id: it names no topic
        }
        snprintf(topic_id, sizeof(topic_id), "%.*s", (int)(id_len - name_len - 1), id);
        json_t *stored = treedb_get_node(tranger, treedb_name, "topics", topic_id);
        json_t *cols = json_object();
        json_object_set(cols, name, node);
        why = e2e_key_fault(
            gobj,
            json_string_value(json_object_get(stored, "tkey")),
            json_object_get(stored, "pkey2s"),
            cols,
            bad,
            sizeof(bad)
        );
        JSON_DECREF(cols)
        stored_topic = kw_get_str(gobj, stored, "value", "", 0);
    }
    if(!why) {
        return FALSE;
    }
    log_data_fault(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", "Schema refused: the tkey or a pkey2 is an 'e2e' column",
        "topic",        "%s", stored_topic,
        "why",          "%s", why,
        "col",          "%.64s", bad,
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  Guard a write that defines a schema.
 *
 *  The __system__ treedb stores treedb schemas as data (topics `treedbs` ->
 *  `topics` -> `cols`, see treedb_system_schema.c), so a write to its topics
 *  is a schema change and has to answer to the rules of a schema. These are
 *  checked here, when the write happens, because none of them is loud later:
 *
 *  - a column is validated against the descriptor a user column answers to,
 *    the same one parse_schema_cols() applies when a schema is opened. Stored
 *    unchecked, the column breaks the treedb at its NEXT open, far from
 *    whoever wrote it;
 *  - `pkey` and `system_flag` have fixed values, and treedb_open_db() drops a
 *    topic that disagrees — the topic just disappears from the treedb;
 *  - `pkey`, `tkey` and `system_flag` cannot change once the topic exists,
 *    because topic_desc.json is written at creation and never rewritten. The
 *    change would be stored here, shown by every reader, and ignored by the
 *    topic for good.
 *
 *  Return 0 if the write may proceed, -1 if it must be refused.
 ***************************************************************************/
PRIVATE int check_system_schema_write(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *node,       // NOT owned, the node as it would be stored
    json_t *previous    // NOT owned, the node before the update, NULL on create
)
{
    hgobj gobj = 0;

    if(strcmp(treedb_name, TREEDB_SYSTEM_SCHEMA_NAME)!=0) {
        return 0;
    }

    if(strcmp(topic_name, "topics")==0) {
        const char *pkey = kw_get_str(gobj, node, "pkey", "", 0);
        if(!empty_string(pkey) && strcmp(pkey, "id")!=0) {
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Schema topic pkey must be 'id'",
                "topic",        "%s", kw_get_str(gobj, node, "value", "", 0),
                "pkey",         "%s", pkey,
                NULL
            );
            return -1;
        }

        const char *system_flag = kw_get_str(gobj, node, "system_flag", "", 0);
        if(!empty_string(system_flag) && strcmp(system_flag, "sf_string_key")!=0) {
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Schema topic system_flag must be 'sf_string_key'",
                "topic",        "%s", kw_get_str(gobj, node, "value", "", 0),
                "system_flag",  "%s", system_flag,
                NULL
            );
            return -1;
        }

        if(previous) {
            static const char *frozen[] = {"pkey", "tkey", "system_flag", NULL};
            for(int i=0; frozen[i]; i++) {
                const char *was = kw_get_str(gobj, previous, frozen[i], "", 0);
                const char *now = kw_get_str(gobj, node, frozen[i], "", 0);
                if(strcmp(was, now)!=0) {
                    log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Cannot change this field of an existing topic",
                        "topic",        "%s", kw_get_str(gobj, node, "value", "", 0),
                        "field",        "%s", frozen[i],
                        "was",          "%s", was,
                        "now",          "%s", now,
                        NULL
                    );
                    return -1;
                }
            }
        }

        if(stored_e2e_key_fault(gobj, tranger, treedb_name, topic_name, node, previous)) {
            return -1;  // Error already logged
        }

        return 0;
    }

    if(strcmp(topic_name, "cols")==0) {
        /*
         *  The stored shape is not the descriptor's: a column is keyed by
         *  its qualified name here and carries the bare one in `value`.
         */
        json_t *user_col = json_deep_copy(node);
        json_object_del(user_col, "__md_treedb__");
        json_object_del(user_col, "topics");
        json_object_del(user_col, "_geometry");
        json_object_set(user_col, "id", json_object_get(user_col, "value"));
        json_object_del(user_col, "value");

        /*
         *  And the per-column rules an OPEN applies, that a stored column
         *  skipped (up to 7.24.1): a `file` column must be an
         *  fkey on a string, a column is a hook or an fkey but not both, and
         *  a hook/fkey has a type a link can live in. Stored anyway, the
         *  column lost the whole topic at the next open, or every record.
         */
        const char *col_name = kw_get_str(gobj, node, "value", "", 0);
        if(check_file_column(gobj, treedb_name, topic_name, col_name, user_col)<0 ||
                col_is_hook_and_fkey(gobj, topic_name, col_name, user_col) ||
                col_e2e_fault(gobj, topic_name, col_name, user_col) ||
                !link_col_type_is_valid(gobj, col_name, user_col) ||
                stored_e2e_key_fault(gobj, tranger, treedb_name, topic_name, node, previous)) {
            // Error already logged
            JSON_DECREF(user_col)
            log_data_fault(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Column definition refused",
                "col",          "%s", col_name,
                NULL
            );
            return -1;
        }

        if(parse_schema_cols(topic_cols_desc, user_col)<0) {   // user_col owned
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Column definition refused",
                "col",          "%s", kw_get_str(gobj, node, "value", "", 0),
                NULL
            );
            return -1;
        }

        return 0;
    }

    return 0;
}

/***************************************************************************
 *  A hook or an fkey column lives in a dict, a list or a string: what
 *  normalize_node_field_value() can build its value in. Any other type
 *  refused every record of the topic, one at a time ("Bad hook col type").
 ***************************************************************************/
PRIVATE BOOL link_col_type_is_valid(hgobj gobj, const char *col_name, json_t *col)
{
    json_t *flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
    if(!kw_has_word(gobj, flag, "hook", 0) && !kw_has_word(gobj, flag, "fkey", 0)) {
        return TRUE;
    }
    const char *type = kw_get_str(gobj, col, "type", "", 0);
    /*
     *  A hook holds its children as a dict or a list; a string hook was
     *  blessed here and refused by every link into it ("wrong parent hook
     *  type"), after the unlink of a replace. An fkey may be a string.
     */
    BOOL is_hook = kw_has_word(gobj, flag, "hook", 0);
    static const char *valid_hook[] = {"dict", "object", "list", "array", NULL};
    static const char *valid_fkey[] = {"dict", "object", "list", "array", "string", NULL};
    const char **valid = is_hook? valid_hook : valid_fkey;
    for(int i = 0; valid[i]; i++) {
        if(strcmp(type, valid[i])==0) {
            return TRUE;
        }
    }
    log_data_fault(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", is_hook?
            "A hook column must be of type dict or list" :
            "An fkey column must be of type dict, list or string",
        "col",          "%s", col_name,
        "type",         "%s", type,
        NULL
    );
    return FALSE;
}

/***************************************************************************
 *  Does a column live in memory only, for the yuno alone to write? One that
 *  is neither persistent nor writable (nor required: the caller gives that
 *  one), and no link: `yuno_running` of the yunos of an agent, `connected`
 *  of a device, and the pointers that a yuno keeps in a node
 *  (`_channel_gobj`), which it dereferences.
 ***************************************************************************/
PRIVATE BOOL is_col_of_the_yuno(uint32_t flags)
{
    return (flags & (
        COLF_PERSISTENT|COLF_WRITABLE|COLF_HOOK|COLF_FKEY|COLF_FILE|COLF_REQUIRED|COLF_ROWID
    ))? FALSE : TRUE;
}

/***************************************************************************
 *  A value of a kw that a write leaves out, as if the kw did not have it:
 *    - the null of a `hidden` column: a view answers each one with a null,
 *      so a record that was read and comes back whole (a row edited in a
 *      table, export-db and import-db) has it, and it says nothing of the
 *      value. An empty value of its type is what empties the column.
 *    - what a peer says of a column of the yuno (is_col_of_the_yuno()): it
 *      comes back in a record that was read too, old by then.
 ***************************************************************************/
PRIVATE BOOL is_value_left_out(uint32_t flags, json_t *value)
{
    if((flags & COLF_HIDDEN) && json_is_null(value)) {
        return TRUE;
    }
    return (__peer_data__ && is_col_of_the_yuno(flags))? TRUE : FALSE;
}

/***************************************************************************
 *  Create pure treedb record
 ***************************************************************************/
PRIVATE json_t *create_pure_record(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    json_t *kw  // NOT owned
)
{
    topic_cols_t *tc = topic_cols_get(tranger, topic_name);
    if(!tc) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return 0;
    }
    json_t *new_record = json_object();

    for(size_t i=0; i<tc->n; i++) {
        const topic_col_t *c = &tc->col[i];
        json_t *value = kw_get_dict_value(gobj, kw, c->name, 0, 0);
        if(value && is_value_left_out(c->flags, value)) {
            value = NULL;
        }
        if(!value) {
            value = kw_get_dict_value(gobj, c->col, "default", 0, 0);
        }
        if(normalize_node_field_value(
            topic_name,
            c->name,
            c->col,
            c->type,
            &c->flags,
            new_record,
            value
        )<0) {
            // Error already logged
            JSON_DECREF(new_record)
            topic_cols_put(tc);
            return NULL;
        }
    }

    topic_cols_put(tc);
    return new_record;
}

/***************************************************************************
 *  Convert from memory to disk
 ***************************************************************************/
PRIVATE json_t *convert_node2tranger(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    json_t *node  // NOT owned
)
{
    topic_cols_t *tc = topic_cols_get(tranger, topic_name);
    if(!tc) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return 0;
    }
    json_t *record = json_object();

    for(size_t i=0; i<tc->n; i++) {
        const topic_col_t *c = &tc->col[i];
        const char *field = c->name;
        json_t *col = c->col;
        BOOL is_persistent = (c->flags & COLF_PERSISTENT)?TRUE:FALSE;
        BOOL is_hook = (c->flags & COLF_HOOK)?TRUE:FALSE;
        BOOL is_fkey = (c->flags & COLF_FKEY)?TRUE:FALSE;
        if(!(is_persistent || is_hook || is_fkey)) {
            // Save to tranger only persistent or fkeys
            continue;
        }

        json_t *value = kw_get_dict_value(gobj, node, field, 0, 0);

        /*
         *  Required
         */
        if(c->flags & COLF_REQUIRED) {
            if(!value) {
                char temp[NAME_MAX];
                snprintf(temp, sizeof(temp), "Field required: '%s'", field);
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", temp,
                    "topic_name",   "%s", topic_name,
                    "field",        "%s", field,
                    "value",        "%j", value,
                    NULL
                );
                JSON_DECREF(record)
                topic_cols_put(tc);
                return NULL;
            }
        }

        const char *type = c->type? c->type : kw_get_str(gobj, col, "type", 0, KW_REQUIRED);

        const char *real_type = type;
        if(is_hook) {
            type = "hook";
        } else if(is_fkey) {
            type = "fkey";
        }


        SWITCHS(type) {
            CASES("hook")
                SWITCHS(real_type) {
                    CASES("dict")
                    CASES("object")
                        json_object_set_new(record, field, json_object());
                        break;

                    CASES("string")
                        json_object_set_new(record, field, json_string(""));
                        break;

                    CASES("list")
                    CASES("array")
                        json_object_set_new(record, field, json_array());
                        break;
                    DEFAULTS
                        break;
                } SWITCHS_END;
                break;

            CASES("fkey")
                SWITCHS(real_type) {
                    CASES("list")
                    CASES("array")
                        json_t *mix_ids = filtra_fkeys(
                            topic_name,
                            field,
                            "list",
                            value,
                            TRUE
                        );
                        if(!mix_ids) {
                            // Error already logged
                            break;
                        }
                        json_object_set_new(record, field, mix_ids);
                        break;

                    CASES("dict")
                    CASES("object")
                        json_t *mix_ids = filtra_fkeys(
                            topic_name,
                            field,
                            "dict",
                            value,
                            TRUE
                        );
                        if(!mix_ids) {
                            // Error already logged
                            break;
                        }
                        json_object_set_new(record, field, mix_ids);
                        break;

                    CASES("string")
                        json_t *mix_ids = filtra_fkeys(
                            topic_name,
                            field,
                            "string",
                            value,
                            TRUE
                        );
                        if(!mix_ids) {
                            // Error already logged
                            break;
                        }
                        json_object_set_new(record, field, mix_ids);
                        break;

                    DEFAULTS
                        break;

                } SWITCHS_END;
                break;

            DEFAULTS
                json_object_set(record, field, value);
                break;
        } SWITCHS_END
    }

    topic_cols_put(tc);
    return record;
}

/***************************************************************************
 *  Convert from disk to memory
 ***************************************************************************/
PRIVATE json_t *convert_tranger2record(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    json_t *kw  // NOT owned
)
{
    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    if(!cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return 0;
    }
    json_t *new_record = json_object();

    const char *field; json_t *col;
    json_object_foreach(cols, field, col) {
        const char *field_ = kw_get_str(gobj, col, "id", 0, KW_REQUIRED);
        if(!field_) {
            continue;
        }
        const char *type = kw_get_str(gobj, col, "type", 0, KW_REQUIRED);
        if(!type) {
            continue;
        }
        json_t *value = kw_get_dict_value(gobj, kw, field, 0, 0);
        if(!value) {
            value = kw_get_dict_value(gobj, col, "default", 0, 0);
        }

        // json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        // BOOL is_persistent = kw_has_word(gobj, desc_flag, "persistent", 0)?TRUE:FALSE;
        // if(!(is_persistent || is_hook || is_fkey)) {
        //     continue;
        // }

        set_mem_field_value(
            topic_name,
            field_,
            col,
            new_record, // NOT owned
            value   // NOT owned
        );
    }

    JSON_DECREF(cols)
    return new_record;
}

/***************************************************************************
 *  Return json object with record metadata and marked as pure_node
 ***************************************************************************/
PRIVATE json_t *md2json(
    const char *treedb_name,
    const char *topic_name,
    md2_record_ex_t *md_record,
    json_int_t g_rowid
)
{
    json_t *jn_md = json_object();
    json_object_set_new(
        jn_md,
        "treedb_name",
        json_string(treedb_name)
    );
    json_object_set_new(
        jn_md,
        "topic_name",
        json_string(topic_name)
    );
    json_object_set_new(jn_md, "g_rowid", json_integer(g_rowid));
    json_object_set_new(jn_md, "i_rowid", json_integer((json_int_t)md_record->rowid));
    json_object_set_new(jn_md, "t", json_integer((json_int_t)md_record->__t__));
    json_object_set_new(jn_md, "tm", json_integer((json_int_t)md_record->__tm__));
    json_object_set_new(jn_md, "tag", json_integer((json_int_t)md_record->user_flag));
    if(md_record->system_flag & sf_immutable_record) {
        /*  Emitted only when set, so normal nodes keep their exact md shape  */
        json_object_set_new(jn_md, "immutable", json_true());
    }
    json_object_set_new(jn_md, "pure_node", json_true());

    return jn_md;
}

/***************************************************************************
 *  When record is loaded from disk then create the node
 *  when it comes in real time, a replica applies it to its memory
 ***************************************************************************/
PRIVATE int load_id_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator or rt_mem/rt_disk, don't own
    json_int_t rowid,   // global rowid of key
    md2_record_ex_t *md_record,
    json_t *jn_record  // must be owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    const char *treedb_name = kw_get_str(
        gobj,
        list, "treedb_name", 0, KW_REQUIRED
    );
    const char *topic_name = kw_get_str(
        gobj,
        list, "topic_name", 0, KW_REQUIRED
    );

    /*----------------------------------*
     *  Get indexx: to load from disk
     *----------------------------------*/
    json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);
    if(!indexx) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "What topic name? TreeDb index not found",
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_record)
        return 0;  // Timeranger: does not load the record, it's mine.
    }

    system_flag2_t system_flag = md_record->system_flag;
    if(system_flag & (sf_loading_from_disk)) {
        /*---------------------------------*
         *  Loading treedb from disk
         *---------------------------------*/
        /*-------------------------------*
         *  Exists already the node?
         *-------------------------------*/
        if(exist_primary_node(indexx, key)) {
            // Ignore
            // The node with this key already exists
            // HACK using backward, the first record is the last record
        } else {
            /*-------------------------------*
             *  Append new node from disk
             *-------------------------------*/
            /*--------------------------------------------*
             *  Convert tranger record to memory record
             *  In previous version:
             *      jn_record2 = jn_record, so simple
             *      plus set_missing_values()
             *--------------------------------------------*/
            json_t *jn_record2 = convert_tranger2record(gobj, tranger, topic_name, jn_record);

            /*---------------------------------------------*
             *  Build metadata, loading node from disk
             *---------------------------------------------*/
            json_t *jn_record_md = md2json(
                treedb_name,
                topic_name,
                md_record,
                rowid
            );
            json_object_set_new(jn_record_md, "pending_links", json_true());
            json_object_set_new(jn_record2, "__md_treedb__", jn_record_md);

            /*-------------------------------*
             *  Write node in memory: id
             *-------------------------------*/
            add_primary_node(
                indexx,
                key,
                jn_record2 // incref
            );
            JSON_DECREF(jn_record2)
        }

        /*
         *  The load is backward: the first record of the key is its node,
         *  and the older ones, read only to be ignored, are not read (-1
         *  ends the load of THIS key). Up to 7.27.7 the whole history of
         *  every key was read and parsed at every open; an older record
         *  that cannot be read is no longer found here (its key loaded
         *  whole said load_failed).
         */
        JSON_DECREF(jn_record)
        return -1;
    }

    /*---------------------------------*
     *  Real time: the master wrote it
     *  itself, a replica follows it
     *---------------------------------*/
    if(jn_record && !json_is_true(json_object_get(tranger, "master"))) {
        follow_record_of_master(
            gobj, tranger, treedb_name, topic_name, key, rowid, md_record, jn_record
        );  // Error already logged
    }

    JSON_DECREF(jn_record)
    return 0;  // Timeranger: does not load the record, it's mine.
}

/***************************************************************************
 *  When record is loaded from disk then create the node
 *  A record appended after the load is not read here: load_id_callback()
 *  applies it to every index of its topic.
 ***************************************************************************/
PRIVATE int load_pkey2_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator or rt_mem/rt_disk, don't own
    json_int_t rowid,   // global rowid of key
    md2_record_ex_t *md_record,
    json_t *jn_record  // must be owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    const char *treedb_name = kw_get_str(
        gobj,
        list, "treedb_name", 0, KW_REQUIRED
    );
    const char *topic_name = kw_get_str(
        gobj,
        list, "topic_name", 0, KW_REQUIRED
    );
    const char *pkey2_name = kw_get_str(
        gobj,
        list, "pkey2_name", "", KW_REQUIRED
    );

    /*---------------------------------*
     *  Get indexy: to load from disk
     *---------------------------------*/
    json_t *indexy = treedb_get_pkey2_index(
        tranger,
        treedb_name,
        topic_name,
        pkey2_name
    );
    if(!indexy) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "TreeDb Topic indexy NOT FOUND",
            "topic_name",   "%s", topic_name,
            "pkey2_name",   "%s", pkey2_name,
            NULL
        );
        JSON_DECREF(jn_record)
        return 0;  // Timeranger: does not load the record, it's mine.
    }

    system_flag2_t system_flag = md_record->system_flag;
    if(system_flag & (sf_loading_from_disk)) {
        /*---------------------------------*
         *  Loading treedb from disk
         *---------------------------------*/
        /*-------------------------------*
         *  Exists already the node?
         *-------------------------------*/
        const char *pkey2_value = get_key2_value(
            tranger,
            topic_name,
            pkey2_name,
            jn_record
        );
        json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);
        json_t *primary = indexx? exist_primary_node(indexx, key) : NULL;
        if(exist_secondary_node(indexy, key, pkey2_value)) {
            // Ignore
            // The node with this key already exists
            // HACK using backward, the first record is the last record
        } else if(primary &&
                strcmp(get_key2_value(tranger, topic_name, pkey2_name, primary), pkey2_value)==0) {
            /*-------------------------------*
             *  The instance of the primary: its slot IS the primary node
             *
             *  The id index is loaded first, and holds the node of the
             *  newest record of the key, which is the newest record of its
             *  pkey2 value too (with a snap active, the record the snap
             *  tagged: memory is the snap's photo). A second object of it
             *  here was the instance every pkey2 lookup answered, with no
             *  links (they are loaded on the primary): an update through it
             *  changed a copy the primary never saw, and a later write of
             *  the primary put the old values back (up to 7.25.4). One
             *  instance, one node: a pkey2 lookup of the primary's value
             *  answers the primary, as it does after a create.
             *-------------------------------*/
            add_secondary_node(
                indexy,
                key,
                pkey2_value,
                primary  // incref
            );
        } else {
            /*-------------------------------*
             *  Append new node from disk
             *-------------------------------*/
            /*--------------------------------------------*
             *  Convert tranger record to memory record
             *  In previous version:
             *      jn_record2 = jn_record, so simple
             *      plus set_missing_values()
             *--------------------------------------------*/
            json_t *jn_record2 = convert_tranger2record(gobj, tranger, topic_name, jn_record);

            /*---------------------------------------------*
             *  Build metadata, loading node from disk
             *---------------------------------------------*/
            json_t *jn_record_md = md2json(
                treedb_name,
                topic_name,
                md_record,
                rowid
            );
            // json_object_set_new(jn_record_md, "pending_links", json_true()); // TODO ???
            json_object_set_new(jn_record2, "__md_treedb__", jn_record_md);

            /*-------------------------------*
             *  Write node in memory: pkey2
             *-------------------------------*/
            add_secondary_node(
                indexy,
                key,
                pkey2_value,
                jn_record2  // incref
            );
            JSON_DECREF(jn_record2)
        }
    }

    JSON_DECREF(jn_record)
    return 0;  // Timeranger: does not load the record, it's mine.
}

/***************************************************************************
 *  The feed of one of the treedb's own lists, once loaded, asks for the
 *  metadata of a record only: its callbacks (load_id_callback(),
 *  load_pkey2_callback()) read nothing of a record appended after the
 *  load, and an append builds the __md_tranger__ of its content only for
 *  a feed that wants the content. Set after the load, which reads it. Up
 *  to 7.27.7 every save of a node built it for them (~5 000 instructions).
 *  The list's match_cond says `only_md`, and its callback gets NULL.
 ***************************************************************************/
PRIVATE void feed_only_md(json_t *list)
{
    json_t *match_cond = json_object_get(list, "match_cond");
    if(json_is_object(match_cond)) {
        json_object_set_new(match_cond, "only_md", json_true());
    }
}

/***************************************************************************
 *  A REPLICA FOLLOWS ITS MASTER
 *
 *  A treedb opened over a tranger that is not the master (`master` false)
 *  loads the store and then hears, by the rt_disk feed of the `id` list of
 *  each topic, every record its master appends and every key it deletes.
 *  Each one is applied to memory here. Up to 7.34.56 the feeds were opened
 *  and what they brought was dropped: a replica answered, until it was
 *  opened again, the nodes and the links of the moment of its open (a role
 *  taken from a user went on granting in every yuno with a C_AUTHZ of
 *  "master": false).
 *
 *  Three rules:
 *
 *    - The record of a node says its fkeys, and nothing else does: a link
 *      of memory is the fkey of the last record heard of the CHILD. The
 *      hooks are filled from it, as a load does (a master writes only the
 *      child of a link).
 *
 *    - A node is changed IN PLACE: the hooks of its parents and the indexes
 *      hold its pointer. Only the columns a record carries change. The
 *      volatile ones (the live sessions of a user) are of this process.
 *
 *    - Each topic has its own feed, so there is no order BETWEEN topics: a
 *      child can arrive before its parent, and a parent can go before the
 *      record that unlinks its children. Inside a topic the order is the
 *      master's. A ref whose parent is not in memory stays in the fkey, as
 *      the record says it, and its link is PENDING: made when the parent
 *      arrives (tranger["treedbs_links_pending"]).
 *
 *  What does not arrive by an append or a delete of a key is not followed:
 *  an instance deleted (treedb_delete_instance()), the marks a snap or
 *  treedb_set_node_immutable() write in place, a new schema, and which
 *  photo of the store is the active one (a snap activated or deactivated,
 *  said with a warning). For them the replica is opened again.
 ***************************************************************************/

/***************************************************************************
 *  The links of `treedb_name` that wait for the node `id` of `topic_name`:
 *      tranger["treedbs_links_pending"][treedb_name][topic_name][id] =
 *          {"<hook>^<child topic>^<child id>": [child topic, child id, col, ref]}
 *  The names are KEYS, not a path. NOT YOURS; NULL when none waits, unless
 *  `create`.
 ***************************************************************************/
PRIVATE json_t *pending_links_of(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *id,
    BOOL create
)
{
    const char *names[] = {"treedbs_links_pending", treedb_name, topic_name, id};
    json_t *dict = tranger;
    for(size_t i = 0; i < ARRAY_SIZE(names); i++) {
        json_t *next = json_object_get(dict, names[i]);
        if(!next) {
            if(!create) {
                return NULL;
            }
            next = json_object();
            json_object_set_new(dict, names[i], next);
        }
        dict = next;
    }
    return dict;
}

/***************************************************************************
 *  Note, or forget, that the link `ref` of the column `col_name` of a child
 *  waits for its parent (see pending_links_of())
 ***************************************************************************/
PRIVATE void set_pending_link(
    json_t *tranger,
    const char *treedb_name,
    const char *ref,
    const char *child_topic_name,
    const char *child_id,
    const char *col_name,
    BOOL pending
)
{
    char parent_topic_name[NAME_MAX];
    char parent_id[NAME_MAX];
    char hook_name[NAME_MAX];
    if(!decode_parent_ref(
        ref,
        parent_topic_name, sizeof(parent_topic_name),
        parent_id, sizeof(parent_id),
        hook_name, sizeof(hook_name)
    )) {
        return;     // not a ref: it waits for nobody
    }
    json_t *links = pending_links_of(
        tranger, treedb_name, parent_topic_name, parent_id, pending
    );
    if(!links) {
        return;
    }

    json_t *jn_key = json_sprintf("%s^%s^%s", hook_name, child_topic_name, child_id);
    if(pending) {
        json_object_set_new(links, json_string_value(jn_key),
            json_pack("[s, s, s, s]", child_topic_name, child_id, col_name, ref)
        );
    } else {
        json_object_del(links, json_string_value(jn_key));
        if(json_object_size(links) == 0) {
            json_object_del(
                json_object_get(
                    json_object_get(json_object_get(tranger, "treedbs_links_pending"), treedb_name),
                    parent_topic_name
                ),
                parent_id
            );
        }
    }
    JSON_DECREF(jn_key)
}

/***************************************************************************
 *  Forget the links that wait for the nodes of a topic, or of the whole
 *  treedb without `topic_name`: it is closed
 ***************************************************************************/
PRIVATE void forget_pending_links(json_t *tranger, const char *treedb_name, const char *topic_name)
{
    json_t *registry = json_object_get(tranger, "treedbs_links_pending");
    if(empty_string(topic_name)) {
        json_object_del(registry, treedb_name);
        return;
    }
    json_object_del(json_object_get(registry, treedb_name), topic_name);
}

/***************************************************************************
 *  The hook that a ref of the column `col_name` of `topic_name` names, when
 *  it links this topic into this column, and its parent in memory (NULL
 *  when it is not there). FALSE: the ref links nothing, a load does not
 *  link it either (link_child_to_parent()).
 ***************************************************************************/
PRIVATE BOOL parent_of_followed_ref(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *col_name,
    const char *ref,
    char *hook_name, int hook_name_size,
    json_t **parent     // NOT YOURS
)
{
    *parent = NULL;

    char parent_topic_name[NAME_MAX];
    char parent_id[NAME_MAX];
    if(!decode_parent_ref(
        ref,
        parent_topic_name, sizeof(parent_topic_name),
        parent_id, sizeof(parent_id),
        hook_name, hook_name_size
    )) {
        return FALSE;
    }
    json_t *hook_desc = KWID_GET_BY_KEYS(
        gobj, tranger, 0, "topics", parent_topic_name, "cols", hook_name, "hook"
    );
    const char *child_field = json_string_value(json_object_get(hook_desc, topic_name));
    if(!child_field || strcmp(child_field, col_name) != 0) {
        return FALSE;
    }
    json_t *indexx = treedb_get_id_index(tranger, treedb_name, parent_topic_name);
    *parent = indexx? exist_primary_node(indexx, parent_id) : NULL;
    return TRUE;
}

/***************************************************************************
 *  A copy of the value of an fkey column without one of its refs
 ***************************************************************************/
PRIVATE json_t *fkey_value_without_ref( // Return is YOURS
    json_t *value,  // NOT owned
    const char *ref
)
{
    json_t *rest;
    switch(json_typeof(value)) { // json_typeof PROTECTED
    case JSON_ARRAY:
        {
            rest = json_array();
            int idx; json_t *item;
            json_array_foreach(value, idx, item) {
                const char *s = json_string_value(item);
                if(!s || strcmp(s, ref) != 0) {
                    json_array_append(rest, item);
                }
            }
        }
        break;
    case JSON_OBJECT:
        rest = json_copy(value);
        json_object_del(rest, ref);
        break;
    default:
        rest = json_string("");
        break;
    }
    return rest;
}

/***************************************************************************
 *  Make the link that `ref`, held by the column `col_name` of `node`,
 *  says: the child goes into the hook of its parent. Without its parent in
 *  memory the link is left pending.
 *
 *  _link_nodes() moves both halves of a link, and the fkey is here already
 *  as the record says it: it is given the column without the ref, and the
 *  column goes back as it was.
 ***************************************************************************/
PRIVATE void link_followed_ref(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *node,       // NOT owned, pure node: the child
    const char *col_name,
    const char *ref
)
{
    char hook_name[NAME_MAX];
    json_t *parent = NULL;
    if(!parent_of_followed_ref(
        gobj, tranger, treedb_name, topic_name, col_name, ref,
        hook_name, sizeof(hook_name), &parent
    )) {
        return;
    }
    if(!parent) {
        set_pending_link(
            tranger, treedb_name, ref,
            topic_name, kw_get_str(gobj, node, "id", "", 0), col_name, TRUE
        );
        return;
    }

    json_t *value = json_incref(json_object_get(node, col_name));
    json_object_set_new(node, col_name, fkey_value_without_ref(value, ref));
    _link_nodes(gobj, tranger, hook_name, parent, node, NULL, NULL);  // Error already logged
    json_object_set_new(node, col_name, value);
}

/***************************************************************************
 *  A parent arrived: make the links that waited for it, of the children
 *  that still name it
 ***************************************************************************/
PRIVATE void link_pending_children(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *id
)
{
    json_t *links = json_incref(pending_links_of(tranger, treedb_name, topic_name, id, FALSE));
    if(!links) {
        return;
    }
    json_object_del(
        json_object_get(
            json_object_get(json_object_get(tranger, "treedbs_links_pending"), treedb_name),
            topic_name
        ),
        id
    );

    const char *key; json_t *link;
    json_object_foreach(links, key, link) {
        const char *child_topic_name = json_string_value(json_array_get(link, 0));
        const char *child_id = json_string_value(json_array_get(link, 1));
        const char *col_name = json_string_value(json_array_get(link, 2));
        const char *ref = json_string_value(json_array_get(link, 3));

        json_t *indexx = treedb_get_id_index(tranger, treedb_name, child_topic_name);
        json_t *child = indexx? exist_primary_node(indexx, child_id) : NULL;
        json_t *value = child? json_object_get(child, col_name) : NULL;
        if(!value || !child_data_names_parent(value, ref)) {
            continue;   // the child went, or left that parent, before it arrived
        }
        link_followed_ref(gobj, tranger, treedb_name, child_topic_name, child, col_name, ref);
    }
    JSON_DECREF(links)
}

/***************************************************************************
 *  The fkey column `col_name` of a node gets the value of its new record:
 *  the links it lost are undone, the ones it gained are made. `value` NULL:
 *  the column has its value already (a node just created), and every ref
 *  of it is a link to make.
 ***************************************************************************/
PRIVATE void follow_fkey_column(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *node,       // NOT owned, pure node
    const char *col_name,
    json_t *value       // NOT owned, optional
)
{
    json_t *old_refs = json_object();
    json_t *new_refs = json_object();

    json_t *current = json_object_get(node, col_name);
    int idx; json_t *jn_ref;
    if(value) {
        if(json_equal(current, value)) {
            JSON_DECREF(old_refs)
            JSON_DECREF(new_refs)
            return;
        }
        json_t *refs = current? get_fkey_refs(current) : NULL;
        json_array_foreach(refs, idx, jn_ref) {
            json_object_set_new(old_refs, json_string_value(jn_ref), json_true());
        }
        JSON_DECREF(refs)
    }
    json_t *refs = (value || current)? get_fkey_refs(value? value : current) : NULL;
    json_array_foreach(refs, idx, jn_ref) {
        json_object_set_new(new_refs, json_string_value(jn_ref), json_true());
    }
    JSON_DECREF(refs)

    const char *id = kw_get_str(gobj, node, "id", "", 0);
    const char *ref; json_t *v;
    json_object_foreach(old_refs, ref, v) {
        if(json_object_get(new_refs, ref)) {
            continue;
        }
        char hook_name[NAME_MAX];
        json_t *parent = NULL;
        if(!parent_of_followed_ref(
            gobj, tranger, treedb_name, topic_name, col_name, ref,
            hook_name, sizeof(hook_name), &parent
        )) {
            continue;
        }
        if(parent) {
            unlink_child_from_parent_ref(gobj, tranger, node, ref, NULL);   // Error already logged
        } else {
            set_pending_link(tranger, treedb_name, ref, topic_name, id, col_name, FALSE);
        }
    }

    if(value) {
        json_object_set(node, col_name, value);
    }

    json_object_foreach(new_refs, ref, v) {
        if(!json_object_get(old_refs, ref)) {
            link_followed_ref(gobj, tranger, treedb_name, topic_name, node, col_name, ref);
        }
    }

    JSON_DECREF(old_refs)
    JSON_DECREF(new_refs)
}

/***************************************************************************
 *  The node of memory that a record of the key is a new version of: the
 *  instance with its pkey2 values, the primary in a topic without pkey2s.
 *  NOT YOURS. NULL: the record is a new node, or a new instance.
 ***************************************************************************/
PRIVATE json_t *instance_of_record(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *key,
    json_t *pkey2s, // NOT owned
    json_t *record  // NOT owned
)
{
    json_t *found = NULL;
    json_t *instances = key_instances(tranger, treedb_name, topic_name, key, NULL);
    int idx; json_t *instance;
    json_array_foreach(instances, idx, instance) {
        BOOL same = TRUE;
        int idx2; json_t *jn_pkey2_name;
        json_array_foreach(pkey2s, idx2, jn_pkey2_name) {
            const char *pkey2_name = json_string_value(jn_pkey2_name);
            if(empty_string(pkey2_name)) {
                continue;
            }
            const char *pkey2_value = get_key2_value(tranger, topic_name, pkey2_name, record);
            if(strcmp(get_key2_value(tranger, topic_name, pkey2_name, instance), pkey2_value) != 0) {
                same = FALSE;
                break;
            }
        }
        if(same) {
            found = instance;   // an index holds it too
            break;
        }
    }
    JSON_DECREF(instances)
    return found;
}

/***************************************************************************
 *  A snap was activated or deactivated by the master: which records are the
 *  nodes changes for the whole treedb, and the master reads its store
 *  again. A replica does not: said, once per change.
 ***************************************************************************/
PRIVATE void warn_snap_not_followed(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    json_t *snap    // NOT owned, a node of __snaps__
)
{
    json_int_t tag = kw_get_int(gobj, snap, "id", 0, KW_WILD_NUMBER);
    json_int_t loaded_tag = json_integer_value(
        json_object_get(
            json_object_get(json_object_get(tranger, "treedbs_snaps"), treedb_name),
            "activated_snap_tag"
        )
    );
    BOOL active = json_is_true(json_object_get(snap, "active"));
    if(active == ((tag == loaded_tag)? TRUE : FALSE)) {
        return;     // as it was at the open
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", active?
            "The master activated a snap: this replica keeps its nodes until it is opened again" :
            "The master deactivated the snap this replica was opened with: it keeps its nodes until it is opened again",
        "treedb_name",  "%s", treedb_name,
        "snap",         "%s", kw_get_str(gobj, snap, "name", "", 0),
        "snap_tag",     "%d", (int)tag,
        "loaded_tag",   "%d", (int)loaded_tag,
        NULL
    );
}

/***************************************************************************
 *  A replica heard a record its master appended: a node created, a new
 *  instance of one, or a node saved.
 ***************************************************************************/
PRIVATE int follow_record_of_master(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *key,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *jn_record   // NOT owned
)
{
    /*
     *  The record is of every list that hears it, and the containers of its
     *  fkeys and hooks change here
     */
    json_t *own_record = json_deep_copy(jn_record);
    json_t *record = convert_tranger2record(gobj, tranger, topic_name, own_record);
    JSON_DECREF(own_record)
    if(!record) {
        return -1;  // Error already logged
    }
    topic_cols_t *tc = topic_cols_get(tranger, topic_name);
    if(!tc) {
        JSON_DECREF(record)
        return -1;  // Error already logged
    }
    json_object_set_new(record, "__md_treedb__",
        md2json(treedb_name, topic_name, md_record, rowid)
    );

    json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);
    json_t *pkey2s = treedb_topic_pkey2s(tranger, topic_name);
    json_t *primary = exist_primary_node(indexx, key);
    json_t *node = json_incref(
        instance_of_record(tranger, treedb_name, topic_name, key, pkey2s, record)
    );
    if(node && json_integer_value(json_object_get(json_object_get(node, "__md_treedb__"), "g_rowid")) >= rowid) {
        /*
         *  Memory has it, or a later one: loaded at the open, before the
         *  feed told it
         */
        JSON_DECREF(node)
        JSON_DECREF(record)
        JSON_DECREF(pkey2s)
        topic_cols_put(tc);
        return 0;
    }

    events_hold_t hold;
    hold_treedb_events(tranger, treedb_name, &hold);

    if(node) {
        /*-------------------------------*
         *  A save of a node
         *-------------------------------*/
        for(size_t i = 0; i < tc->n; i++) {
            uint32_t flags = tc->col[i].flags;
            if((flags & (COLF_HOOK|COLF_FKEY)) || !(flags & COLF_PERSISTENT)) {
                continue;
            }
            json_t *value = json_object_get(record, tc->col[i].name);
            if(value) {
                json_object_set(node, tc->col[i].name, value);
            }
        }
        json_object_set(node, "__md_treedb__", json_object_get(record, "__md_treedb__"));
        publish_treedb_event(
            gobj, tranger, treedb_name, topic_name, EV_TREEDB_NODE_UPDATED, json_incref(node)
        );
        for(size_t i = 0; i < tc->n; i++) {
            if(!(tc->col[i].flags & COLF_FKEY)) {
                continue;
            }
            json_t *value = json_object_get(record, tc->col[i].name);
            if(!value) {
                continue;
            }
            if(node == primary) {
                follow_fkey_column(
                    gobj, tranger, treedb_name, topic_name, node, tc->col[i].name, value
                );
            } else {
                json_object_set(node, tc->col[i].name, value);  // no hook holds it (load_pkey2_callback())
            }
        }

    } else {
        /*-------------------------------*
         *  A new node, or a new instance:
         *  the primary does not move, as
         *  in the memory of the master
         *-------------------------------*/
        node = json_incref(record);
        if(!primary) {
            add_primary_node(indexx, key, node);
        }
        int idx; json_t *jn_pkey2_name;
        json_array_foreach(pkey2s, idx, jn_pkey2_name) {
            const char *pkey2_name = json_string_value(jn_pkey2_name);
            if(empty_string(pkey2_name)) {
                continue;
            }
            json_t *indexy = treedb_get_pkey2_index(tranger, treedb_name, topic_name, pkey2_name);
            if(!indexy) {
                continue;
            }
            const char *pkey2_value = get_key2_value(tranger, topic_name, pkey2_name, node);
            json_t *current = exist_secondary_node(indexy, key, pkey2_value);
            if(!current || current != primary) {
                add_secondary_node(indexy, key, pkey2_value, node);
            }
        }
        publish_treedb_event(
            gobj, tranger, treedb_name, topic_name, EV_TREEDB_NODE_CREATED, json_incref(node)
        );
        if(!primary) {
            for(size_t i = 0; i < tc->n; i++) {
                if(tc->col[i].flags & COLF_FKEY) {
                    follow_fkey_column(
                        gobj, tranger, treedb_name, topic_name, node, tc->col[i].name, NULL
                    );
                }
            }
            link_pending_children(gobj, tranger, treedb_name, topic_name, key);
        }
    }

    if(strcmp(topic_name, "__snaps__") == 0) {
        warn_snap_not_followed(gobj, tranger, treedb_name, node);
    }

    JSON_DECREF(node)
    JSON_DECREF(record)
    JSON_DECREF(pkey2s)
    topic_cols_put(tc);

    release_treedb_events(tranger, &hold, TRUE);    // a callback may close the treedb: nothing after it
    return 0;
}

/***************************************************************************
 *  A replica heard that its master deleted a key: the node goes, with every
 *  instance of its key, as in delete_node(), and the events of a delete are
 *  told in its order: the unlinks, then the delete.
 *
 *  The fkeys of its children are not touched: the master saved them
 *  unlinked, and that record says it, before this delete or after it. The
 *  ones that still name the node wait for it, as if it had not arrived: a
 *  key deleted and created again gets back the children that name it.
 ***************************************************************************/
PRIVATE int follow_key_deleted_by_master(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // the feed of the `id` list, NOT owned
    void *user_data
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    const char *treedb_name = kw_get_str(gobj, list, "treedb_name", "", KW_REQUIRED);
    const char *topic_name = kw_get_str(gobj, list, "topic_name", "", KW_REQUIRED);

    json_t *instances = key_instances(tranger, treedb_name, topic_name, key, NULL);
    if(json_array_size(instances) == 0) {
        JSON_DECREF(instances)
        return 0;   // created and deleted before this replica heard of it
    }
    topic_cols_t *tc = topic_cols_get(tranger, topic_name);
    if(!tc) {
        JSON_DECREF(instances)
        return -1;  // Error already logged
    }
    json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);
    json_t *primary = exist_primary_node(indexx, key);

    events_hold_t hold;
    hold_treedb_events(tranger, treedb_name, &hold);

    json_t *taken = json_array();
    int idx; json_t *instance;
    json_array_foreach(instances, idx, instance) {
        for(size_t i = 0; i < tc->n; i++) {
            const char *col_name = tc->col[i].name;
            json_t *value = json_object_get(instance, col_name);
            if(!value) {
                continue;
            }
            if(tc->col[i].flags & COLF_FKEY) {
                /*-------------------------------*
                 *  Its parents
                 *-------------------------------*/
                if(instance == primary) {
                    json_t *no_refs = json_is_array(value)?
                        json_array() : json_is_object(value)? json_object() : json_string("");
                    follow_fkey_column(
                        gobj, tranger, treedb_name, topic_name, instance, col_name, no_refs
                    );
                    JSON_DECREF(no_refs)
                }
            } else if(tc->col[i].flags & COLF_HOOK) {
                /*-------------------------------*
                 *  Its children
                 *-------------------------------*/
                json_t *children = json_array();
                if(json_is_array(value)) {
                    json_array_extend(children, value);
                } else {
                    const char *k; json_t *v;
                    json_object_foreach(value, k, v) {
                        json_array_append(children, v);
                    }
                }
                json_t *empty = json_is_array(value)? json_array() : json_object();
                json_object_set_new(instance, col_name, empty);

                json_t *hook_desc = json_object_get(tc->col[i].col, "hook");
                char ref[TREEDB_REF_MAX];
                BOOL ref_ok = build_ref(gobj, ref, sizeof(ref), topic_name, key, col_name) == 0;   // Error already logged
                int idx2; json_t *child;
                json_array_foreach(children, idx2, child) {
                    const char *child_topic_name = node_md_str(child, "topic_name");
                    const char *child_id = json_string_value(json_object_get(child, "id"));
                    const char *child_col = child_topic_name?
                        json_string_value(json_object_get(hook_desc, child_topic_name)) : NULL;
                    if(!child_col || !child_id) {
                        continue;
                    }
                    if(ref_ok) {
                        set_pending_link(
                            tranger, treedb_name, ref, child_topic_name, child_id, child_col, TRUE
                        );
                    }
                    const char *operation;
                    json_t *kw_event = unlink_event(
                        gobj, tranger, treedb_name, col_name, instance, child, &operation
                    );
                    publish_treedb_event(
                        gobj, tranger, treedb_name, topic_name, operation, kw_event
                    );
                }
                JSON_DECREF(children)
            }
        }
        if(instance != primary) {
            unhook_instance(gobj, tranger, instance, taken);
        }
    }
    JSON_DECREF(taken)

    /*-------------------------------*
     *  Out of the indexes
     *-------------------------------*/
    json_t *node = json_incref(primary? primary : json_array_get(instances, 0));
    if(primary) {
        delete_primary_node(indexx, key);
    }
    char key_[RECORD_KEY_VALUE_MAX];
    snprintf(key_, sizeof(key_), "%s", key);    // cut as add_secondary_node() keys it
    json_t *pkey2s = treedb_topic_pkey2s(tranger, topic_name);
    json_t *jn_pkey2_name;
    json_array_foreach(pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(!empty_string(pkey2_name)) {
            json_object_del(
                treedb_get_pkey2_index(tranger, treedb_name, topic_name, pkey2_name), key_
            );
        }
    }
    JSON_DECREF(pkey2s)

    publish_treedb_event(
        gobj, tranger, treedb_name, topic_name, EV_TREEDB_NODE_DELETED, node   // owned
    );
    JSON_DECREF(instances)
    topic_cols_put(tc);

    release_treedb_events(tranger, &hold, TRUE);    // a callback may close the treedb: nothing after it
    return 0;
}

/***************************************************************************
 *  The feed of the `id` list of a topic, once loaded. The master writes its
 *  memory itself and asks nothing of it (feed_only_md()). A replica is told
 *  every record, with its content, and every key deleted.
 ***************************************************************************/
PRIVATE void feed_id_list(json_t *list, BOOL master)
{
    if(master) {
        feed_only_md(list);
        return;
    }
    tranger2_set_rt_key_deleted_callback(list, follow_key_deleted_by_master, NULL);
}

/***************************************************************************
 *  Can `part` be a part of a reference? It is decoded into a buffer of
 *  NAME_MAX (copy_ref_part()), and '^' is the separator of the parts.
 ***************************************************************************/
PRIVATE BOOL is_ref_part(const char *part)
{
    return (part && strlen(part) < NAME_MAX && !strchr(part, '^'))? TRUE : FALSE;
}

/***************************************************************************
 *  Write the reference "topic_name^id^hook_name" into `bf`, or the child
 *  reference "topic_name^id" when `hook_name` is NULL. Return 0, or -1
 *  (logged) when a part cannot be decoded back (too long, or holding a
 *  '^'), or the reference does not fit: a reference cut short names
 *  another node, or none, and it used to be cut in silence; a reference
 *  that cannot be decoded is lost at the next open, or refused by the
 *  save. A parent loaded from a store of before can have such an id (a
 *  create refuses it now): a link to it is refused, nothing moves.
 ***************************************************************************/
PRIVATE int build_ref(
    hgobj gobj,
    char *bf,
    size_t bfsize,
    const char *topic_name,
    const char *id,
    const char *hook_name   // NULL: a child reference
)
{
    if(!is_ref_part(topic_name) || !is_ref_part(id) || (hook_name && !is_ref_part(hook_name))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot build the reference of a node: a part of it is too long, or holds a '^'",
            "topic_name",   "%s", topic_name? topic_name : "",
            "id",           "%s", id? id : "",
            "hook_name",    "%s", hook_name? hook_name : "",
            "max",          "%d", NAME_MAX - 1,
            NULL
        );
        *bf = 0;
        return -1;
    }
    int written = hook_name?
        snprintf(bf, bfsize, "%s^%s^%s", topic_name, id, hook_name) :
        snprintf(bf, bfsize, "%s^%s", topic_name, id);
    if(written < 0 || (size_t)written >= bfsize) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot build the reference of a node: it does not fit",
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            "hook_name",    "%s", hook_name? hook_name : "",
            "max",          "%d", (int)bfsize - 1,
            NULL
        );
        *bf = 0;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  Copy a part of a decoded reference: FALSE when it does not fit (logged)
 ***************************************************************************/
PRIVATE BOOL copy_ref_part(const char *ref, const char *part, char *bf, int bfsize)
{
    int written = snprintf(bf, bfsize, "%s", part);
    if(written < 0 || written >= bfsize) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Wrong reference: a part of it is too long",
            "ref",          "%.128s", ref,
            "part",         "%s", part,
            "max",          "%d", bfsize - 1,
            NULL
        );
        *bf = 0;
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Decode fkey
 ***************************************************************************/
PUBLIC BOOL decode_parent_ref(
    const char *pref,
    char *topic_name, int topic_name_size,
    char *id, int id_size,
    char *hook_name, int hook_name_size
)
{
    hgobj gobj = 0;

    if(topic_name) {
        *topic_name = 0;
    }
    if(id) {
        *id = 0;
    }
    if(hook_name) {
        *hook_name = 0;
    }

    if(!(pref && strchr(pref, '^'))) {
        return FALSE;
    }

    /*
     *  The parts as split2(pref, "^", ...) cuts them (strtok_r(): the runs
     *  of bytes without '^', the empty ones skipped), without copying them.
     *  When there are three and each one fits its buffer, they are copied
     *  and checked here; anything else goes the way it always went below,
     *  with its logs.
     */
    const char *part[3] = {0};
    size_t part_len[3] = {0};
    int parts = 0;
    const char *p = pref;
    while(*p) {
        while(*p == '^') {
            p++;
        }
        if(!*p) {
            break;
        }
        const char *begin = p;
        while(*p && *p != '^') {
            p++;
        }
        if(parts < 3) {
            part[parts] = begin;
            part_len[parts] = (size_t)(p - begin);
        }
        parts++;
    }
    if(parts == 3 && topic_name && id && hook_name &&
        topic_name_size > 0 && part_len[0] < (size_t)topic_name_size &&
        id_size > 0 && part_len[1] < (size_t)id_size &&
        hook_name_size > 0 && part_len[2] < (size_t)hook_name_size
    ) {
        memcpy(topic_name, part[0], part_len[0]);
        topic_name[part_len[0]] = 0;
        memcpy(id, part[1], part_len[1]);
        id[part_len[1]] = 0;
        memcpy(hook_name, part[2], part_len[2]);
        hook_name[part_len[2]] = 0;
        if(!tranger2_name_is_identifier(topic_name) || !treedb_col_name_is_identifier(hook_name)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Wrong fkey (parent) reference: a name breaks the name rule",
                "pref",         "%.128s", pref,
                NULL
            );
            return FALSE;
        }
        return TRUE;
    }

    int list_size;
    const char **ss = split2(pref, "^", &list_size);
    if(list_size!=3) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Wrong fkey (parent) reference: must be \"parent_topic_name^parent_id^hook_name\"",
            "pref",         "%.128s", pref,
            NULL
        );
        split_free2(ss);
        return FALSE;
    }

    BOOL fits = TRUE;
    if(topic_name && !copy_ref_part(pref, ss[0], topic_name, topic_name_size)) {
        fits = FALSE;
    }
    if(id && !copy_ref_part(pref, ss[1], id, id_size)) {
        fits = FALSE;
    }
    if(hook_name && !copy_ref_part(pref, ss[2], hook_name, hook_name_size)) {
        fits = FALSE;
    }
    if(fits && (!tranger2_name_is_identifier(ss[0]) || !treedb_col_name_is_identifier(ss[2]))) {
        /*  The topic and the hook of a ref are names, and they go into kw
         *  paths ("topics`<topic>`cols`<hook>`hook"): a ref is data, and one
         *  holding the delimiter addressed another column.  */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Wrong fkey (parent) reference: a name breaks the name rule",
            "pref",         "%.128s", pref,
            NULL
        );
        fits = FALSE;
    }

    split_free2(ss);
    return fits;

}

/***************************************************************************
 *  Decode child ref
 ***************************************************************************/
PUBLIC BOOL decode_child_ref(
    const char *pref,
    char *topic_name, int topic_name_size,
    char *id, int id_size
)
{
    hgobj gobj = 0;

    *topic_name = *id = 0;

    if(!(pref && strchr(pref, '^'))) {
        return FALSE;
    }
    int list_size;
    const char **ss = split2(pref, "^", &list_size);
    if(list_size!=2) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Wrong hook (child) reference: must be \"child_topic_name^child_id\"",
            "pref",         "%.128s", pref,
            NULL
        );
        split_free2(ss);
        return FALSE;
    }

    BOOL fits = copy_ref_part(pref, ss[0], topic_name, topic_name_size);
    if(!copy_ref_part(pref, ss[1], id, id_size)) {
        fits = FALSE;
    }

    split_free2(ss);
    return fits;

}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_fkey_registered(
    json_t *fkey_desc,
    const char *parent_topic_name_,
    const char *hook_name_
)
{
    const char *parent_topic_name; json_t *jn_parent_field_name;
    json_object_foreach(fkey_desc, parent_topic_name, jn_parent_field_name) {
        const char *hook_name = json_string_value(jn_parent_field_name);
        if(strcmp(parent_topic_name, parent_topic_name_)==0 && strcmp(hook_name, hook_name_)==0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Is `entry`, a node a hook holds, the node `child_id` of the topic
 *  `child_topic_name`? A hook can take the nodes of several topics, and an
 *  id names a node inside its topic only: two children of two topics with
 *  one id are two nodes.
 ***************************************************************************/
PRIVATE BOOL hook_entry_is(json_t *entry, const char *child_topic_name, const char *child_id)
{
    if(!json_is_object(entry)) {
        return FALSE;
    }
    const char *eid = json_string_value(json_object_get(entry, "id"));
    if(empty_string(eid) || strcmp(eid, child_id)!=0) {
        return FALSE;
    }
    const char *etopic = json_string_value(
        json_object_get(json_object_get(entry, "__md_treedb__"), "topic_name")
    );
    return (etopic && child_topic_name && strcmp(etopic, child_topic_name)==0)? TRUE : FALSE;
}

/***************************************************************************
 *  Does the list hold `item` itself, by pointer?
 ***************************************************************************/
PRIVATE BOOL json_array_holds(json_t *list, json_t *item)
{
    size_t size = json_array_size(list);
    for(size_t i = 0; i < size; i++) {
        if(json_array_get(list, i) == item) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Is `child` already present in a parent's hook ARRAY?
 *  Dedup key: node identity, or a matching topic and "id" (covers the
 *  primary-vs-version-instance case, where two node objects share an id).
 *  Mirrors the membership test _unlink_nodes() uses to remove, so a repeated
 *  link stays idempotent instead of duplicating the entry.
 ***************************************************************************/
PRIVATE BOOL child_in_hook_array(
    hgobj gobj,
    json_t *parent_hook_array,  // JSON_ARRAY, NOT owned
    json_t *child_node,         // NOT owned
    json_t *child_data,         // NOT owned, used when is_child_hook
    const char *child_id,
    BOOL is_child_hook
)
{
    const char *child_topic_name = node_md_str(child_node, "topic_name");
    int idx; json_t *data;
    json_array_foreach(parent_hook_array, idx, data) {
        if(is_child_hook) {
            if(data == child_data) {
                return TRUE;
            }
        } else {
            if(data == child_node) {
                return TRUE;
            }
            if(hook_entry_is(data, child_topic_name, child_id)) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Read-only: does this parent instance's hook hold the given child?
 *  Used to locate the parent-version instance a child is actually hooked
 *  on (the fkey ref carries only parent_id, not the pkey2/version), so
 *  clean unlinks the right instance instead of always the primary.
 *  No logging: absence is expected across sibling versions.
 ***************************************************************************/
PRIVATE BOOL parent_hook_holds_child(
    hgobj gobj,
    json_t *parent_node,    // NOT owned
    const char *hook_name,
    json_t *child_node,     // NOT owned
    const char *child_id
)
{
    json_t *hook_data = kw_get_dict_value(gobj, parent_node, hook_name, 0, 0);
    if(!hook_data) {
        return FALSE;
    }
    switch(json_typeof(hook_data)) { // json_typeof PROTECTED
    case JSON_ARRAY:
        {
            /*
             *  The node itself first, by pointer: it is what a hook
             *  holds, and a hook of thousands is scanned for every
             *  unlink. Then another object of its topic and id.
             */
            size_t size = json_array_size(hook_data);
            for(size_t i = 0; i < size; i++) {
                if(json_array_get(hook_data, i) == child_node) {
                    return TRUE;
                }
            }
            const char *child_topic_name = node_md_str(child_node, "topic_name");
            for(size_t i = 0; i < size; i++) {
                if(hook_entry_is(json_array_get(hook_data, i), child_topic_name, child_id)) {
                    return TRUE;
                }
            }
        }
        break;
    case JSON_OBJECT:
        {
            const char *key; json_t *v;
            json_object_foreach(hook_data, key, v) {
                if(v == child_node) {
                    return TRUE;
                }
            }
            if(hook_entry_is(
                    json_object_get(hook_data, child_id),
                    node_md_str(child_node, "topic_name"),
                    child_id)) {
                return TRUE;
            }
        }
        break;
    default:
        break;
    }
    return FALSE;
}

/***************************************************************************
 *  Locate the parent-version instance (pkey2) of `parent_id` whose hook
 *  actually holds `child_node`. Returns the instance node (NOT owned) or
 *  NULL when no instance's hook holds it (the child's reference names a
 *  parent that does not hold it back), where the caller falls back to the
 *  primary instance.
 ***************************************************************************/
PRIVATE json_t *find_parent_version_holding_child( // Return is NOT YOURS
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *parent_topic_name,
    const char *parent_id,
    const char *hook_name,
    json_t *child_node,     // NOT owned
    const char *child_id
)
{
    json_t *iter_pkey2s = treedb_topic_pkey2s(tranger, parent_topic_name);
    json_t *found = NULL;
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(iter_pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        json_t *indexy = treedb_get_pkey2_index(
            tranger, treedb_name, parent_topic_name, pkey2_name
        );
        if(!indexy) {
            continue;
        }
        json_t *instances = json_object_get(indexy, parent_id); // dict key2->node
        if(!instances) {
            continue;
        }
        const char *key2; json_t *instance;
        json_object_foreach(instances, key2, instance) {
            if(parent_hook_holds_child(gobj, instance, hook_name, child_node, child_id)) {
                found = instance;
                break;
            }
        }
        if(found) {
            break;
        }
    }
    json_decref(iter_pkey2s);
    return found;
}

/***************************************************************************
 *  A link found the parent's ref already in the child's fkey, and the
 *  parent's hook without the child. Is that a state of the treedb? The ref
 *  names the parent's KEY, shared by all its instances, so yes when
 *  ANOTHER instance of the parent key holds the child (a new release of a
 *  yuno takes the configuration the old one holds), or when this instance
 *  is one of several and its hook was empty (a new instance, whose hooks
 *  nothing filled yet). Otherwise the hook LOST a child its fkey names:
 *  a broken invariant, which the link repairs and the caller logs.
 ***************************************************************************/
PRIVATE BOOL fkey_ref_explained_by_instances(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *parent_topic_name,
    const char *parent_id,
    const char *hook_name,
    json_t *parent_node,    // NOT owned, the instance being linked
    json_t *child_node,     // NOT owned
    const char *child_id,
    BOOL hook_was_empty
)
{
    BOOL other_instance = FALSE;
    json_t *primary = treedb_get_node(tranger, treedb_name, parent_topic_name, parent_id);
    if(primary && primary != parent_node) {
        other_instance = TRUE;
        if(parent_hook_holds_child(gobj, primary, hook_name, child_node, child_id)) {
            return TRUE;
        }
    }

    BOOL explained = FALSE;
    json_t *iter_pkey2s = treedb_topic_pkey2s(tranger, parent_topic_name);
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(iter_pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        json_t *indexy = treedb_get_pkey2_index(
            tranger, treedb_name, parent_topic_name, pkey2_name
        );
        json_t *instances = indexy? json_object_get(indexy, parent_id) : NULL;
        const char *key2; json_t *instance;
        json_object_foreach(instances, key2, instance) {
            if(instance == parent_node) {
                continue;
            }
            other_instance = TRUE;
            if(parent_hook_holds_child(gobj, instance, hook_name, child_node, child_id)) {
                explained = TRUE;
                break;
            }
        }
        if(explained) {
            break;
        }
    }
    json_decref(iter_pkey2s);

    if(explained) {
        return TRUE;
    }
    return (other_instance && hook_was_empty)? TRUE : FALSE;
}

/***************************************************************************
 *  May a DICT hook take `child_node` under `child_id`? Yes when the slot
 *  is free or already its own, and when the newcomer is the child's
 *  PRIMARY instance; otherwise the entry it has stays, as an array hook
 *  keeps the one it has (child_in_hook_array). It took the newest: a
 *  second instance of the child replaced the entry, a delete_instance of
 *  it left it there, and a forced delete of the parent saved the deleted
 *  instance back to disk (until 7.24.1). Never when the
 *  slot holds the node of ANOTHER topic with this id: a dict hook is keyed
 *  by the id alone (dict_hook_slot_taken()).
 ***************************************************************************/
PRIVATE BOOL dict_hook_takes_child(
    json_t *tranger,
    const char *treedb_name,
    json_t *parent_hook_data,   // JSON_OBJECT, NOT owned
    const char *child_topic_name,
    const char *child_id,
    json_t *child_node          // NOT owned
)
{
    json_t *current = json_object_get(parent_hook_data, child_id);
    if(!current || current == child_node) {
        return TRUE;
    }
    if(!hook_entry_is(current, child_topic_name, child_id)) {
        return FALSE;   // the node of another topic with this id: dict_hook_slot_taken()
    }
    return treedb_get_node(tranger, treedb_name, child_topic_name, child_id) == child_node;
}

/***************************************************************************
 *  Is the slot `child_id` of the DICT hook held by the node of ANOTHER
 *  topic than `child_topic_name`? A dict hook is keyed by the id alone, so
 *  it cannot hold two nodes of two topics with one id: the second is
 *  refused, where it used to take the first one's place.
 ***************************************************************************/
PRIVATE BOOL dict_hook_slot_taken(
    json_t *parent_hook_data,   // JSON_OBJECT, NOT owned
    const char *child_topic_name,
    const char *child_id
)
{
    json_t *current = json_object_get(parent_hook_data, child_id);
    return (current && !hook_entry_is(current, child_topic_name, child_id))? TRUE : FALSE;
}

/***************************************************************************
 *  Take `child_node` out of the hook `hook_name` of `holder`, if it is
 *  there. `write` (optional) keeps the holder and the place, to put the
 *  child back if the write is taken back (put_child_back_in_other_instances()).
 ***************************************************************************/
PRIVATE void drop_child_from_holder(
    json_t *holder,         // NOT owned
    const char *hook_name,
    json_t *child_node,     // NOT owned
    const char *child_id,
    node_write_t *write,    // optional
    const char *pref
)
{
    json_t *hook_data = json_object_get(holder, hook_name);
    size_t pos = 0;
    BOOL found = FALSE;
    if(json_is_array(hook_data)) {
        size_t size = json_array_size(hook_data);
        for(size_t i = 0; i < size; i++) {
            if(json_array_get(hook_data, i) == child_node) {
                json_array_remove(hook_data, i);
                pos = i;
                found = TRUE;
                break;
            }
        }
    } else if(json_is_object(hook_data)) {
        if(json_object_get(hook_data, child_id) == child_node) {
            if(write) {
                const char *key; json_t *v;
                json_object_foreach(hook_data, key, v) {
                    if(strcmp(key, child_id)==0) {
                        break;
                    }
                    pos++;
                }
            }
            json_object_del(hook_data, child_id);
            found = TRUE;
        }
    }
    if(found && write) {
        if(!write->other_holders) {
            write->other_holders = json_array();
        }
        json_t *kept = json_array();
        json_array_append_new(kept, json_string(pref));
        json_array_append(kept, holder);
        json_array_append_new(kept, json_integer((json_int_t)pos));
        json_array_append_new(write->other_holders, kept);
    }
}

/***************************************************************************
 *  A child's fkey names the parent's ID, not one of its instances, so
 *  every instance of the parent may hook it (the agent's create-yuno of a
 *  new release). An unlink clears that ref: take the child out of the
 *  hook of every OTHER instance too, in memory. Left there, the child was
 *  hooked by a parent it no longer names, which could then be neither
 *  unlinked nor deleted, even with force, until a reload (up to
 *  7.24.1).
 *
 *  `write` (optional) keeps every instance the child is taken out of, and
 *  its place there: a take-back puts it back into all of them, not only
 *  into the instance it was unlinked from. Nothing is kept when no other
 *  instance held the child, which is the common case.
 ***************************************************************************/
PRIVATE void drop_child_from_other_instances(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *parent_topic_name,
    const char *parent_id,
    const char *hook_name,
    json_t *parent_done,    // NOT owned, the instance already unhooked
    json_t *child_node,     // NOT owned
    const char *child_id,
    node_write_t *write,    // optional: keeps the instances and places it frees
    const char *pref        // the parent ref of the unlink
)
{
    json_t *primary = treedb_get_node(tranger, treedb_name, parent_topic_name, parent_id);
    if(primary && primary != parent_done) {
        drop_child_from_holder(primary, hook_name, child_node, child_id, write, pref);
    }
    json_t *iter_pkey2s = treedb_topic_pkey2s(tranger, parent_topic_name);
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(iter_pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        json_t *indexy = treedb_get_pkey2_index(
            tranger, treedb_name, parent_topic_name, pkey2_name
        );
        json_t *instances = indexy? json_object_get(indexy, parent_id) : NULL;
        const char *key2; json_t *instance;
        json_object_foreach(instances, key2, instance) {
            if(instance != parent_done) {
                drop_child_from_holder(instance, hook_name, child_node, child_id, write, pref);
            }
        }
    }
    json_decref(iter_pkey2s);
}

/***************************************************************************
 *  Put `child_node` back into the OTHER instances of the parent `ref`
 *  that an unlink of the write took it out of (drop_child_from_holder()),
 *  each one in its place, the last one taken out first. Return how many
 *  could not be put back (each one logged).
 ***************************************************************************/
PRIVATE int put_child_back_in_other_instances(
    hgobj gobj,
    node_write_t *write,
    const char *ref,
    const char *hook_name,
    json_t *child_node      // NOT owned
)
{
    int failed = 0;
    const char *child_id = json_string_value(json_object_get(child_node, "id"));
    for(size_t i = json_array_size(write->other_holders); i-- > 0; ) {
        json_t *kept = json_array_get(write->other_holders, i);
        if(strcmp(json_string_value(json_array_get(kept, 0)), ref)!=0) {
            continue;
        }
        json_t *holder = json_array_get(kept, 1);
        size_t pos = (size_t)json_integer_value(json_array_get(kept, 2));
        json_t *hook_data = json_object_get(holder, hook_name);
        if(json_is_array(hook_data)) {
            size_t size = json_array_size(hook_data);
            BOOL present = FALSE;
            for(size_t k = 0; k < size; k++) {
                if(json_array_get(hook_data, k) == child_node) {
                    present = TRUE;
                    break;
                }
            }
            if(!present) {
                json_array_insert(hook_data, pos < size? pos : size, child_node);
            }
        } else if(json_is_object(hook_data) && child_id) {
            json_t *current = json_object_get(hook_data, child_id);
            if(!current) {
                json_object_set(hook_data, child_id, child_node);
                put_child_in_hook_place(holder, hook_name, child_node, pos);
            } else if(current != child_node) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Cannot put a child back into an instance of its parent: its slot in the dict hook holds another node",
                    "parent_ref",   "%s", ref,
                    "child_id",     "%s", child_id,
                    NULL
                );
                failed++;
            }
        }
    }
    return failed;
}

/***************************************************************************
 *  The hooks of a load (load_all_links()).
 *
 *  Every link of the store makes link_child_to_parent() ask whether the
 *  parent's hook array already holds the child: child_in_hook_array(), a
 *  scan of the whole array, C^2/2 comparisons for a parent of C children
 *  (4.5 million for 3 000, about half a second of every open). During the
 *  load each hook array asked about has an index instead, {"%p" of the
 *  array: {key: true}}: its entries are indexed the first time it is
 *  asked about, and every child appended to it is added. Two keys per
 *  entry, for the two answers of the scan: the entry itself ("p" and its
 *  address, a node or the data of a child hook), and the node of a topic
 *  and an id ("t", the length of the topic, the topic and the id: what
 *  hook_entry_is() compares). An entry whose key does not fit marks the
 *  array to be scanned, as before ("!").
 ***************************************************************************/
PRIVATE BOOL hook_index_ptr_key(char *bf, size_t bfsize, json_t *ptr)
{
    int written = snprintf(bf, bfsize, "p%p", (void *)ptr);
    return (written >= 0 && (size_t)written < bfsize)? TRUE : FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL hook_index_tid_key(char *bf, size_t bfsize, const char *topic_name, const char *id)
{
    int written = snprintf(bf, bfsize, "t%zu:%s%s", strlen(topic_name), topic_name, id);
    return (written >= 0 && (size_t)written < bfsize)? TRUE : FALSE;
}

/***************************************************************************
 *  Index an entry of a hook array
 ***************************************************************************/
PRIVATE void hook_index_add(json_t *index, json_t *entry)
{
    char key[TREEDB_REF_MAX + 64];
    if(!hook_index_ptr_key(key, sizeof(key), entry)) {
        json_object_set_new(index, "!", json_true());
        return;
    }
    json_object_set_new(index, key, json_true());

    if(!json_is_object(entry)) {
        return;
    }
    const char *eid = json_string_value(json_object_get(entry, "id"));
    const char *etopic = node_md_str(entry, "topic_name");
    if(empty_string(eid) || !etopic) {
        return;     // hook_entry_is() never matches it
    }
    if(!hook_index_tid_key(key, sizeof(key), etopic, eid)) {
        json_object_set_new(index, "!", json_true());
        return;
    }
    json_object_set_new(index, key, json_true());
}

/***************************************************************************
 *  The index of `hook_array` in `hook_indexes`, made the first time
 ***************************************************************************/
PRIVATE json_t *hook_index_of(json_t *hook_indexes, json_t *hook_array)
{
    char key[64];
    snprintf(key, sizeof(key), "%p", (void *)hook_array);
    json_t *index = json_object_get(hook_indexes, key);
    if(!index) {
        index = json_object();
        json_object_set_new(hook_indexes, key, index);
        size_t idx; json_t *entry;
        json_array_foreach(hook_array, idx, entry) {
            hook_index_add(index, entry);
        }
    }
    return index;
}

/***************************************************************************
 *  What child_in_hook_array() answers, from the index: 1 held, 0 not, -1
 *  when the index cannot answer (an array marked "!", a key that does not
 *  fit), and the array is scanned
 ***************************************************************************/
PRIVATE int hook_index_holds(
    json_t *index,
    json_t *child_node,
    json_t *child_data,
    const char *child_id,
    BOOL is_child_hook
)
{
    if(json_object_get(index, "!")) {
        return -1;
    }
    char key[TREEDB_REF_MAX + 64];
    if(is_child_hook) {
        if(!hook_index_ptr_key(key, sizeof(key), child_data)) {
            return -1;
        }
        return json_object_get(index, key)? 1 : 0;
    }
    if(!hook_index_ptr_key(key, sizeof(key), child_node)) {
        return -1;
    }
    if(json_object_get(index, key)) {
        return 1;
    }
    const char *child_topic_name = node_md_str(child_node, "topic_name");
    if(!child_topic_name || empty_string(child_id)) {
        return 0;   // hook_entry_is() never matches it
    }
    if(!hook_index_tid_key(key, sizeof(key), child_topic_name, child_id)) {
        return -1;
    }
    return json_object_get(index, key)? 1 : 0;
}

/***************************************************************************
 *  Does the hook hold `child_node` itself, by pointer? From the index when
 *  it can answer
 ***************************************************************************/
PRIVATE BOOL hook_index_holds_ptr(json_t *index, json_t *hook_array, json_t *child_node)
{
    char key[64];
    if(index && !json_object_get(index, "!") && hook_index_ptr_key(key, sizeof(key), child_node)) {
        return json_object_get(index, key)? TRUE : FALSE;
    }
    return json_array_holds(hook_array, child_node);
}

/***************************************************************************
 *  Loading hook links
 ***************************************************************************/
PRIVATE int link_child_to_parent(
    json_t *tranger,
    const char *treedb_name,
    const char *pref,
    json_t *child_node,
    const char *fkey_col_name,
    json_t *fkey_desc,
    BOOL is_child_hook,
    json_t *hook_indexes    // the hooks indexed during a load, or NULL
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    char parent_topic_name[NAME_MAX];
    char parent_id[NAME_MAX];
    char hook_name[NAME_MAX];
    if(!decode_parent_ref(
        pref,
        parent_topic_name, sizeof(parent_topic_name),
        parent_id, sizeof(parent_id),
        hook_name, sizeof(hook_name)
    )) {
        /*
         *  It's not a fkey.
         *  It's not an error, it happens when it's a hook and fkey field.
         */
        return 0;
    }

    /*
     *  Check if it's a registered desc fkey
     */
    if(!is_fkey_registered(fkey_desc, parent_topic_name, hook_name)) {
        // It's not for us
        return 0;
    }

    const char *child_topic_name = json_string_value(
        kwid_get(gobj, child_node, 0, "__md_treedb__`topic_name")
    );
    const char *child_id = kw_get_str(gobj, child_node, "id", "", KW_REQUIRED);

    /*
     *  Find the parent node
     */
    json_t *parent_node = treedb_get_node( // Return is NOT YOURS, pure node
        tranger,
        treedb_name,
        parent_topic_name,
        parent_id
    );
    if(!parent_node) {
        if(!json_is_true(json_object_get(tranger, "master"))) {
            /*
             *  The master can be writing while a replica loads: the parent
             *  created after its topic was loaded arrives by the feed
             */
            set_pending_link(
                tranger, treedb_name, pref, child_topic_name, child_id, fkey_col_name, TRUE
            );
        }
        gobj_log_error(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_PARAMETER,
            "msg",                  "%s", "Node not found",
            "treedb_name",          "%s", treedb_name,
            "child_topic_name",     "%s", child_topic_name,
            "child_id",             "%s", child_id,
            "parent_topic_name",    "%s", parent_topic_name,
            "parent_id",            "%s", parent_id,
            "fkey_col_name",        "%s", fkey_col_name,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *  In parent hook data: save child content
     *  WARNING repeated in
     *      _link_nodes() and link_child_to_parent()
     *--------------------------------------------------*/
    json_t *parent_hook_data = kw_get_dict_value(gobj, parent_node, hook_name, 0, 0);
    if(!parent_hook_data) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_TREEDB,
            "msg",              "%s", "hook field not found",
            "parent_topic",     "%s", node_md_str(parent_node, "topic_name"),
            "parent_id",        "%s", kw_get_str(gobj, parent_node, "id", "", 0),
            "hook_name",        "%s", hook_name,
            NULL
        );
        trace_node(tranger, parent_node, "hook field not found");
        return -1;
    }

    json_t *child_data = kw_get_dict_value(gobj, child_node, fkey_col_name, 0, 0);
    if(!child_data) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "fkey field not found in the node",
            "child_topic_name",     "%s", child_topic_name,
            "child_id",             "%s", child_id,
            "parent_topic_name",    "%s", parent_topic_name,
            "parent_id",            "%s", parent_id,
            "fkey_col_name",        "%s", fkey_col_name,
            NULL
        );
        trace_node(tranger, child_node, "fkey field not found in the node");
        return -1;
    }

    switch(json_typeof(parent_hook_data)) { // json_typeof PROTECTED
    case JSON_ARRAY:
        {
            json_t *hook_index = hook_indexes?
                hook_index_of(hook_indexes, parent_hook_data) : NULL;
            int in_hook = hook_index?
                hook_index_holds(hook_index, child_node, child_data, child_id, is_child_hook) : -1;
            if(in_hook < 0) {
                in_hook = child_in_hook_array(
                    gobj, parent_hook_data, child_node, child_data, child_id, is_child_hook
                )? 1 : 0;
            }
            if(!in_hook) {
                json_t *entry = is_child_hook? child_data : child_node;
                json_array_append(parent_hook_data, entry);
                if(hook_index) {
                    hook_index_add(hook_index, entry);
                }
            } else if(is_child_hook || hook_index_holds_ptr(hook_index, parent_hook_data, child_node)) {
                /*
                 *  Rebuilding hooks on load and the child is already there:
                 *  a duplicate fkey on disk being self-healed. Warn so the
                 *  stale data is visible, but keep the hook deduped.
                 *  Not when the hook holds ANOTHER instance of the child: a
                 *  new instance inherits the links of the primary at its
                 *  create (inherit_links()), and the hook keeps the one it
                 *  has, as a dict hook does -- it warned on the create of
                 *  every instance of a child hanging from a list hook
                 *  (up to 7.25.4).
                 */
                gobj_log_warning(gobj, 0,
                    "function",             "%s", __FUNCTION__,
                    "msgset",               "%s", MSGSET_TREEDB,
                    "msg",                  "%s", "Duplicate fkey on load, deduping parent hook",
                    "parent_topic_name",    "%s", parent_topic_name,
                    "parent_id",            "%s", parent_id,
                    "hook_name",            "%s", hook_name,
                    "child_topic_name",     "%s", child_topic_name,
                    "child_id",             "%s", child_id,
                    NULL
                );
            }
        }
        break;
    case JSON_OBJECT:
        {
            if(is_child_hook) {
                json_object_set(parent_hook_data, pref, child_data);
            } else if(dict_hook_slot_taken(parent_hook_data, child_topic_name, child_id)) {
                gobj_log_error(gobj, 0,
                    "function",             "%s", __FUNCTION__,
                    "msgset",               "%s", MSGSET_TREEDB,
                    "msg",                  "%s", "A dict hook holds a node of another topic with this id: this link is not loaded",
                    "treedb_name",          "%s", treedb_name,
                    "parent_topic_name",    "%s", parent_topic_name,
                    "parent_id",            "%s", parent_id,
                    "hook_name",            "%s", hook_name,
                    "child_topic_name",     "%s", child_topic_name,
                    "child_id",             "%s", child_id,
                    NULL
                );
                return -1;
            } else if(dict_hook_takes_child(
                    tranger, treedb_name, parent_hook_data,
                    child_topic_name, child_id, child_node)) {
                json_object_set(parent_hook_data, child_id, child_node);
            }
        }
        break;
    default:
        {
            gobj_log_error(gobj, 0,
                "function",             "%s", __FUNCTION__,
                "msgset",               "%s", MSGSET_TREEDB,
                "msg",                  "%s", "Review the scheme: wrong parent hook type",
                "parent_topic_name",    "%s", parent_topic_name,
                "link",                 "%s", hook_name,
                NULL
            );
        }
        return -1;
    }

    return 0;
}

/***************************************************************************
 *  Say that the fkey column `col_name` of `topic_name` is filled by no hook
 *  any more (a hook removed, or re-pointed to another column): the refs it
 *  holds, in `nodes_with_refs` nodes, link nothing. They are removed from
 *  a node when it is cleaned or force-deleted (search_and_remove_wrong_up_ref).
 ***************************************************************************/
PRIVATE void warn_fkey_col_without_hook(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *col_name,
    json_int_t nodes_with_refs
)
{
    gobj_log_warning(gobj, 0,
        "function",         "%s", __FUNCTION__,
        "msgset",           "%s", MSGSET_TREEDB,
        "msg",              "%s", "An fkey column is filled by no hook: its refs link nothing",
        "treedb_name",      "%s", treedb_name,
        "topic_name",       "%s", topic_name,
        "col_name",         "%s", col_name,
        "nodes_with_refs",  "%d", (int)nodes_with_refs,
        NULL
    );
}

/***************************************************************************
 *  Load links (child's fkeys to parent's hooks)
 *  Use from disk to memory only
 ***************************************************************************/
PRIVATE int load_links(
    hgobj gobj,
    json_t *tranger,
    json_t *child_node, // not owned
    json_t *orphan_cols, // not owned, optional: {"topic`col": nodes with refs} of the columns no hook fills
    json_t *hook_indexes // not owned, optional: the hooks indexed during a load
)
{
    int ret = 0;

    const char *treedb_name = kw_get_str(gobj, child_node, "__md_treedb__`treedb_name", 0, KW_REQUIRED);
    const char *topic_name = kw_get_str(gobj, child_node, "__md_treedb__`topic_name", 0, KW_REQUIRED);

    json_t *cols = tranger2_dict_topic_desc_cols(
        tranger,
        topic_name
    );

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_child_hook = kw_has_word(gobj, desc_flag, "hook", 0)?TRUE:FALSE;
        BOOL is_fkey = kw_has_word(gobj, desc_flag, "fkey", 0)?TRUE:FALSE;
        if(!is_fkey) {
            continue;
        }

        json_t *fkey_desc = kwid_get(gobj, col, 0, "fkey");
        if(!fkey_desc) {
            // No hook fills the column: said once per column by load_all_links()
            json_t *jn_refs = json_object_get(child_node, col_name);
            json_t *refs = jn_refs? get_fkey_refs(jn_refs) : NULL;
            BOOL has_refs = json_array_size(refs) > 0;
            JSON_DECREF(refs)
            if(!has_refs) {
                continue;   // an empty column links nothing, and loses nothing
            }
            char key[TREEDB_REF_MAX];
            int written = orphan_cols?
                snprintf(key, sizeof(key), "%s`%s", topic_name, col_name) : 0;
            if(written < 0 || (size_t)written >= sizeof(key)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Cannot count the nodes of an fkey column no hook fills: its topic and col names are too long, said for this node",
                    "treedb_name",  "%s", treedb_name,
                    "topic_name",   "%s", topic_name,
                    "col_name",     "%s", col_name,
                    NULL
                );
                warn_fkey_col_without_hook(gobj, treedb_name, topic_name, col_name, 1);
            } else if(orphan_cols) {
                json_t *jn_count = json_object_get(orphan_cols, key);
                json_object_set_new(orphan_cols, key,
                    json_integer(json_integer_value(jn_count) + 1)
                );
            } else {
                warn_fkey_col_without_hook(gobj, treedb_name, topic_name, col_name, 1);
            }
            continue;
        }

        /*
         *  Get fkeys from kw fkey field
         */
        // **FKEY**
        json_t *fkeys = kw_get_dict_value(gobj, child_node, col_name, 0, 0);
        if(!fkeys) {
            continue;
        }
        switch(json_typeof(fkeys)) {
        case JSON_ARRAY:
            {
                int idx; json_t *fkey;
                json_array_foreach(fkeys, idx, fkey) {
                    const char *pref = json_string_value(fkey);

                    ret += link_child_to_parent(
                        tranger,
                        treedb_name,
                        pref,
                        child_node,
                        col_name,
                        fkey_desc,
                        is_child_hook,
                        hook_indexes
                    );
                }
            }
            break;
        case JSON_OBJECT:
            {
                const char *pref; json_t *fkey;
                json_object_foreach(fkeys, pref, fkey) {
                    ret += link_child_to_parent(
                        tranger,
                        treedb_name,
                        pref,
                        child_node,
                        col_name,
                        fkey_desc,
                        is_child_hook,
                        hook_indexes
                    );
                }
            }
            break;
        case JSON_STRING:
            {
                const char *pref = json_string_value(fkeys);

                ret += link_child_to_parent(
                    tranger,
                    treedb_name,
                    pref,
                    child_node,
                    col_name,
                    fkey_desc,
                    is_child_hook,
                    hook_indexes
                );
            }
            break;
        default:
            continue;
        }
    }

    json_decref(cols);
    return ret;
}

/***************************************************************************
 *  Load links from children to parents  (child's fkeys to parent's hooks)
 ***************************************************************************/
PRIVATE int load_all_links(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name
)
{
    int ret = 0;
    json_t *orphan_cols = json_object();
    json_t *hook_indexes = json_object();   // see hook_index_of()

    /*
     *  Loop topics, as child nodes
     */
    json_t *topics = treedb_topics(tranger, treedb_name, 0);
    int idx; json_t *jn_topic;
    json_array_foreach(topics, idx, jn_topic) {
        const char *topic_name = json_string_value(jn_topic);

        /*
         *  Loop nodes searching links
         */
        /*----------------------------------*
         *  Get indexx: to load links
         *----------------------------------*/
        json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);
        if(!indexx) {
            // It's not a treedb topic
            continue;
        }

        const char *child_id; json_t *child_node;
        json_object_foreach(indexx, child_id, child_node) {
            json_t *__md_treedb__ = kw_get_dict(gobj, child_node, "__md_treedb__", 0, KW_REQUIRED);
            BOOL pending_links = kw_get_bool(
                gobj,
                __md_treedb__,
                "pending_links",
                0,
                KW_EXTRACT
            );
            if(!pending_links) {
                continue;
            }

            /*
             *  Loop desc cols searching fkey
             */
            ret += load_links(
                gobj,
                tranger,
                child_node,
                orphan_cols,
                hook_indexes
            );
        }
    }

    const char *key; json_t *jn_count;
    json_object_foreach(orphan_cols, key, jn_count) {
        char topic_col[TREEDB_REF_MAX];
        int written = snprintf(topic_col, sizeof(topic_col), "%s", key);
        char *col_name = (written >= 0 && (size_t)written < sizeof(topic_col))?
            strchr(topic_col, '`') : NULL;
        if(!col_name) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot say an fkey column no hook fills: its key is not \"topic`col\"",
                "treedb_name",  "%s", treedb_name,
                "key",          "%s", key,
                "nodes",        "%d", (int)json_integer_value(jn_count),
                NULL
            );
            continue;
        }
        *col_name++ = 0;
        warn_fkey_col_without_hook(
            gobj, treedb_name, topic_col, col_name, json_integer_value(jn_count)
        );
    }
    JSON_DECREF(hook_indexes)
    JSON_DECREF(orphan_cols)
    JSON_DECREF(topics)
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *get_fkey_refs(
    json_t *field_data // NOT owned
)
{
    json_t *refs = json_array();

    switch(json_typeof(field_data)) { // json_typeof PROTECTED
    case JSON_STRING:
        {
            if(count_char(json_string_value(field_data), '^')==2) {
                json_array_append(refs, field_data);
            }
        }
        break;
    case JSON_ARRAY:
        {
            int idx; json_t *ref;
            json_array_foreach(field_data, idx, ref) {
                if(json_typeof(ref)==JSON_STRING) {
                    if(count_char(json_string_value(ref), '^')==2) { // ==2 is 3 items!
                        json_array_append(refs, ref);
                    }
                }
            }
        }
        break;
    case JSON_OBJECT:
        {
            const char *ref; json_t *v;
            json_object_foreach(field_data, ref, v) {
                if(count_char(ref, '^')==2) {
                    json_array_append_new(refs, json_string(ref));
                }
            }
        }
        break;
    default:
        break;
    }

    return refs;
}

/***************************************************************************
 *  Used in delete_node(): how many children the hooks of the node hold.
 *  Every entry counts, whatever its id: a topic without hooks keeps any
 *  id (one holding '^', one of NAME_MAX bytes), and such a child hangs
 *  from its parent like any other. These are the children that
 *  _list_children() gives a forced delete to unlink, so the guard, the
 *  unlinks and the re-check see one set. A ref built for each child (a
 *  string nobody read, only counted) skipped the child whose id cannot
 *  be part of a ref, and 7.25.4 skipped the key of a dict hook holding
 *  two '^': the parent was deleted, and the child's fkey named a node
 *  that is gone.
 ***************************************************************************/
PRIVATE size_t count_node_children(
    hgobj gobj,
    json_t *tranger,
    json_t *node    // NOT owned
)
{
    size_t n = 0;

    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", 0, KW_REQUIRED);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, KW_REQUIRED);
    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_hook = kw_has_word(gobj, desc_flag, "hook", 0)?TRUE:FALSE;
        if(!is_hook) {
            continue;
        }

        json_t *field_data = kw_get_dict_value(gobj, node, col_name, 0, 0);
        if(!field_data) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "field not found in the node 1",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "field",        "%s", col_name,
                NULL
            );
            trace_node(tranger, node, "field not found in the node 1");
        }
        if(empty_json(field_data)) {
            continue;
        }

        switch(json_typeof(field_data)) {
        case JSON_ARRAY:
            n += json_array_size(field_data);
            break;
        case JSON_OBJECT:
            n += json_object_size(field_data);
            break;
        default:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "wrong child hook type",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "field",        "%s", col_name,
                "hook_data",    "%j", field_data,
                NULL
            );
            break;
        }
    }

    json_decref(cols);
    return n;
}

/***************************************************************************
 *  Used in delete_node to get all up refs
 ***************************************************************************/
PRIVATE json_t *get_node_up_refs(  // Return MUST be decref
    hgobj gobj,
    json_t *tranger,
    json_t *node    // NOT owned
)
{
    json_t *refs = json_array();

    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", 0, KW_REQUIRED);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, KW_REQUIRED);
    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_fkey = kw_has_word(gobj, desc_flag, "fkey", 0)?TRUE:FALSE;
        if(!is_fkey) {
            continue;
        }

        json_t *field_data = kw_get_dict_value(gobj, node, col_name, 0, 0);
        if(!field_data) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "field not found in the node 2",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "field",        "%s", col_name,
                NULL
            );
            trace_node(tranger, node, "field not found in the node 2");
        }

        if(empty_json(field_data)) {
            continue;
        }

        json_t *ref = get_fkey_refs(field_data);
        json_array_extend(refs, ref);
        JSON_DECREF(ref)
    }

    JSON_DECREF(cols)
    return refs;
}

/***************************************************************************

 ***************************************************************************/
PUBLIC int treedb_set_trace(BOOL set)
{
    BOOL old = treedb_trace;
    treedb_trace = set?1:0;
    return old;
}

/***************************************************************************
 *  The data of the calls that follow comes from a peer: its faults are
 *  WARNINGs. Return the previous value.
 ***************************************************************************/
PUBLIC BOOL treedb_set_peer_data(BOOL peer_data)
{
    BOOL old = __peer_data__;
    __peer_data__ = peer_data? TRUE : FALSE;
    return old;
}

/***************************************************************************
 *  TRUE while the data in course is a peer's
 ***************************************************************************/
PUBLIC BOOL treedb_peer_data(void)
{
    return __peer_data__;
}

/***************************************************************************
    If path is empty then use kw
 ***************************************************************************/
PUBLIC json_t *get_hook_list(
    hgobj gobj,
    json_t *hook_data // NOT owned
)
{
    json_t *new_list = 0;

    switch(json_typeof(hook_data)) {
    case JSON_ARRAY:
        {
            new_list = hook_data;
            json_incref(new_list);
        }
        break;
    case JSON_OBJECT:
        {
            new_list = json_array();
            const char *key; json_t *v;
            json_object_foreach(hook_data, key, v) {
                json_array_append(new_list, v);
            }
        }
        break;
    case JSON_STRING:
// TODO un hook type string no funciona, revisa
//         {
//             new_list = json_array();
//             json_array_append_new(new_list, json_string(json_string_value(hook_data)));
//         }
//         break;
    default:
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "wrong type for hook list",
            NULL
        );
        break;
    }

    return new_list;
}




                    /*------------------------------------*
                     *      Manage the tree's nodes
                     *------------------------------------*/




/***************************************************************************
 *  Copy inherit fields FROM primary_node TO secondary_node
 ***************************************************************************/
PRIVATE BOOL copy_inherit_fields(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    json_t *secondary_node, // NOT owned
    json_t *primary_node  // NOT owned
)
{
    BOOL ret = FALSE;

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    if(!cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return FALSE;
    }

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_inherit = kw_has_word(gobj, desc_flag, "inherit", 0)?TRUE:FALSE;
        if(!is_inherit) {
            continue;
        }

        /*
         *  Copy inherit field
         */
        json_t *cell = kw_get_dict_value(gobj, primary_node, col_name, 0, 0);
        if(cell) {
            json_object_set(secondary_node, col_name, cell);
            ret = TRUE;
        }
    }

    JSON_DECREF(cols)
    return ret;
}

/***************************************************************************
 *  Inherit links FROM primary_node TO secondary_node. In collapse mode.
 ***************************************************************************/
PRIVATE BOOL inherit_links(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    json_t *secondary_node, // NOT owned
    json_t *primary_node  // NOT owned
)
{
    BOOL ret = FALSE;

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    if(!cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return FALSE;
    }

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_fkey = kw_has_word(gobj, desc_flag, "fkey", 0)?TRUE:FALSE;
        if(!is_fkey) {
            continue;
        }

        /*
         *  Copy fkeys
         */
        json_t *fkeys = treedb_parent_refs(
            tranger,
            col_name,
            primary_node,
            json_pack("{s:b}", "refs", 1)
        );
        json_t *cell = kw_get_dict_value(gobj, secondary_node, col_name, 0, KW_REQUIRED);
        if(cell) {
            int idx; json_t *fkey;
            json_array_foreach(fkeys, idx, fkey) {
                // **FKEY**
                const char *ref = json_string_value(fkey);
                if(json_is_array(cell)) {
                    json_array_append_new(cell, json_string(ref));
                    ret = TRUE;
                } else if(json_is_string(cell)) {
                    json_object_set_new(secondary_node, col_name, json_string(ref));
                    ret = TRUE;
                } else if(json_is_object(cell)) {
                    json_object_set_new(cell, ref, json_true());
                    ret = TRUE;
                }
            }
        }

        json_decref(fkeys);
    }

    JSON_DECREF(cols)
    return ret;
}

/***************************************************************************
 *  The id a `rowid` topic hands out: one past every id it ever handed out.
 *
 *  Never reused: a snap's id rides the records it tagged as user_flag, and
 *  a deleted snap leaves them tagged, so a new snap with its id would
 *  inherit them. The count of records (tranger2_topic_size) cannot be the
 *  source: a delete lowers it onto an existing id, and in a topic with
 *  pkey2s an existing id with another secondary key is not refused, it
 *  becomes an instance of that node.
 *
 *  The counter lives in topic_var.json as `last_rowid_id`. The scan of the
 *  topic's keys raises it past any numeric id written explicitly, and seeds
 *  it in a store written before the counter existed. A topic_version change
 *  re-creates that file from the schema, and tranger2_create_topic() carries
 *  the counter across: seeded again from the ids alive, it would hand out
 *  the deleted highest one.
 *
 *  last_rowid_id() is the last id handed out, and writes nothing
 *  (treedb_shoot_snap() asks it before it reserves the id of a snap);
 *  get_next_rowid_id() hands out the next one.
 *
 *  The scan is not done at every create: it walked every key of the topic,
 *  so N creates cost N*N/2 key visits. get_next_rowid_id() leaves in the
 *  open topic, in memory only, the id it handed out and the count of keys
 *  the topic has once that node is written (`rowid_mark`): no key is past
 *  that id. While the count of keys is that one, the mark is the scan's
 *  answer. A key written with an id its caller chose can be past it:
 *  treedb_create_node() forgets the mark then (forget_rowid_mark()), and
 *  any other key that comes or goes moves the count, so the next ask
 *  scans. The mark is compared with the counter as the scan was: a
 *  topic_var written with a lower `last_rowid_id` hands out no id again.
 *
 *  Return the id, 0 on error.
 ***************************************************************************/
PRIVATE json_int_t last_rowid_id(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name
)
{
    json_t *topic = tranger2_topic(tranger, topic_name);
    json_int_t last = kw_get_int(gobj, topic, "last_rowid_id", 0, 0);

    /*
     *  The keys of the TOPIC, from tranger2's cache (every key on disk),
     *  never the treedb's id index: with a snap active that index holds
     *  only what the snap loaded, so a node created after the shot was
     *  missing from the seed and its id was handed out again -- and
     *  exist_primary_node() asks the same index (up to 7.24.1; the
     *  real case was __graphs__).
     */
    json_t *topic_cache = json_object_get(topic, "cache");

    json_t *jn_mark = json_object_get(topic, "rowid_mark");
    if(jn_mark && json_integer_value(json_object_get(jn_mark, "keys")) ==
            (json_int_t)json_object_size(topic_cache)) {
        json_int_t key_max = json_integer_value(json_object_get(jn_mark, "max"));
        return (key_max > last)? key_max : last;
    }

    const char *id; json_t *cell;
    json_object_foreach(topic_cache, id, cell) {
        char *end = NULL;
        long long n = strtoll(id, &end, 10);
        if(end && *end == 0 && n > last) {
            last = (json_int_t)n;
        }
    }

    return last;
}

/***************************************************************************
 *  See last_rowid_id()
 ***************************************************************************/
PRIVATE json_int_t get_next_rowid_id(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name
)
{
    json_int_t last = last_rowid_id(gobj, tranger, topic_name);

    last++;
    if(tranger2_write_topic_var(
        tranger,
        topic_name,
        json_pack("{s:I}", "last_rowid_id", last)
    )<0) {
        return 0;   // Error already logged
    }

    /*
     *  The node of this id is a new key: one more than the topic has now
     */
    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    json_object_set_new(
        topic,
        "rowid_mark",
        json_pack("{s:I, s:I}",
            "max", last,
            "keys", (json_int_t)json_object_size(json_object_get(topic, "cache")) + 1
        )
    );
    return last;
}

/***************************************************************************
 *  A node is written with an id its caller chose: the keys of the topic
 *  are scanned again by the next last_rowid_id()
 ***************************************************************************/
PRIVATE void forget_rowid_mark(
    json_t *tranger,
    const char *topic_name
)
{
    json_t *topic = json_object_get(json_object_get(tranger, "topics"), topic_name);
    if(json_object_get(topic, "rowid_mark")) {
        json_object_del(topic, "rowid_mark");
    }
}

/***************************************************************************
 *  Compose the id of a node whose pkey carries the `qualified` flag: the
 *  id of its parent, a dot, and its own name.
 *
 *      treedbs   treedb_myapp
 *      topics    treedb_myapp.yunos
 *      cols      treedb_myapp.yunos.yuno_role
 *
 *  A name is unique only inside its parent, so it is the parent's id that
 *  makes it whole, and the parent's id already carries its own. The parent
 *  comes from the fkey the caller sends in the kw, the name from the first
 *  secondary key of the topic.
 *
 *  The separator cannot be '^': that is the character an fkey reference is
 *  split on ("parent_topic^parent_id^hook"), so an id carrying one makes
 *  every reference to that node undecodable.
 *
 *  Return `bf`, empty when the kw does not carry what it takes.
 ***************************************************************************/
PRIVATE const char *build_qualified_id(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    json_t *kw,     // NOT owned
    char *bf,
    int bfsize
)
{
    *bf = 0;

    /*
     *  The name it is known by
     */
    json_t *pkey2s = treedb_topic_pkey2s(tranger, topic_name);
    const char *pkey2_name = json_string_value(json_array_get(pkey2s, 0));
    const char *name = empty_string(pkey2_name)? "": field_str_by_key(gobj, kw, pkey2_name, "");
    if(empty_string(name)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot compose a qualified 'id': no secondary key in kw",
            "topic_name",   "%s", topic_name,
            "pkey2",        "%s", pkey2_name?pkey2_name:"",
            NULL
        );
        JSON_DECREF(pkey2s)
        return bf;
    }
    JSON_DECREF(pkey2s)

    /*
     *  The parent it hangs from
     */
    char parent_id[RECORD_KEY_VALUE_MAX] = {0};
    json_t *fkey_names = topic_desc_fkey_names(
        tranger2_list_topic_desc_cols(tranger, topic_name)   // owned
    );
    int idx; json_t *jn_fkey_name;
    json_array_foreach(fkey_names, idx, jn_fkey_name) {
        json_t *fkeys = kw_get_dict_value(gobj, kw, json_string_value(jn_fkey_name), 0, 0);
        if(!fkeys) {
            continue;
        }
        char ref_id[RECORD_KEY_VALUE_MAX];
        if(!empty_string(fkey_ref_id(fkeys, ref_id, sizeof(ref_id)))) {
            snprintf(parent_id, sizeof(parent_id), "%s", ref_id);
            break;
        }
    }
    JSON_DECREF(fkey_names)

    if(empty_string(parent_id)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot compose a qualified 'id': no parent fkey in kw",
            "topic_name",   "%s", topic_name,
            "name",         "%s", name,
            NULL
        );
        return bf;
    }

    /*
     *  Refused, never trimmed: the id is the address of the node, so a
     *  truncated one silently addresses something else.
     */
    int written = snprintf(bf, bfsize, "%s.%s", parent_id, name);
    if(written < 0 || written >= bfsize) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Qualified 'id' does not fit in a record key",
            "topic_name",   "%s", topic_name,
            "parent_id",    "%s", parent_id,
            "name",         "%s", name,
            "max",          "%d", bfsize - 1,
            NULL
        );
        *bf = 0;
    }

    return bf;
}

/***************************************************************************
 *  A name of a node -- its id, or a value of a pkey2 -- with a NUL in it:
 *  a json decoded with JSON_ALLOW_NUL (a peer's frame) carries one, and C
 *  reads it up to the NUL, so the node was indexed under one name and saved
 *  with another -- a create of "dx\u0000evil" took the key "dx", and an
 *  update of "g1" with the id "g1\u0000x" saved that id under "g1", kept
 *  after a reload, with no log. Refused for every
 *  caller: a WARNING in a peer's window, an ERROR with a stack from C
 *  (log_data_fault()). Return 0, or -1 refused.
 ***************************************************************************/
PRIVATE int refuse_node_name_with_nul(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *kw      // NOT owned
)
{
    char field[NAME_MAX] = "";
    if(json_nul_fault(json_object_get(kw, "id"))) {
        snprintf(field, sizeof(field), "%s", "id");
    } else {
        json_t *pkey2s = treedb_topic_pkey2s(tranger, topic_name);
        int idx; json_t *jn_pkey2_name;
        json_array_foreach(pkey2s, idx, jn_pkey2_name) {
            const char *pkey2_name = json_string_value(jn_pkey2_name);
            if(!empty_string(pkey2_name) && json_nul_fault(json_object_get(kw, pkey2_name))) {
                snprintf(field, sizeof(field), "%s", pkey2_name);
                break;
            }
        }
        JSON_DECREF(pkey2s)
    }
    if(empty_string(field)) {
        return 0;
    }
    log_data_fault(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", "Invalid id or pkey2 value: it holds a NUL",
        "treedb_name",  "%s", treedb_name,
        "topic_name",   "%s", topic_name,
        "field",        "%s", field,
        NULL
    );
    gobj_log_set_last_message("node of '%s' refused: its '%s' holds a NUL", topic_name, field);
    return -1;
}

/***************************************************************************
 *  A reference of an fkey column of `kw` with a NUL in it: refused as the
 *  id and the pkey2 values are (refuse_node_name_with_nul()). C reads a
 *  ref up to its NUL, so "\u0000users^u1^users" was the empty ref, left
 *  out, and the create saved "" with no log; a ref with the NUL after its
 *  third part linked the node to the parent C read. A
 *  peer's record never gets here with one (C_NODE refuses a NUL in any of
 *  its texts): this is a C caller's, an ERROR with a stack. Asked by every
 *  write that reads an fkey ref of a kw: a create, an update (its `file`
 *  columns), an update with links, an autolink, a replace of links.
 *  Return 0, or -1 refused.
 ***************************************************************************/
PRIVATE int refuse_fkey_ref_with_nul(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *kw      // NOT owned
)
{
    if(!json_nul_fault(kw)) {
        return 0;   // the copy of the columns is paid only by a kw with a NUL
    }
    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    const char *col_name; json_t *col;
    const char *field = NULL;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        if(!kw_has_word(gobj, desc_flag, "fkey", 0)) {
            continue;
        }
        /*  The column is a name of the schema: a key of the record  */
        if(json_nul_fault(json_object_get(kw, col_name))) {
            field = col_name;
            break;
        }
    }
    if(!field) {
        JSON_DECREF(cols)
        return 0;
    }
    log_data_fault(gobj, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", "Invalid fkey reference: it holds a NUL",
        "treedb_name",  "%s", treedb_name,
        "topic_name",   "%s", topic_name,
        "field",        "%s", field,
        NULL
    );
    gobj_log_set_last_message("node of '%s' refused: a reference of its '%s' holds a NUL",
        topic_name, field
    );
    JSON_DECREF(cols)
    return -1;
}

/***************************************************************************
 *  The pkey2 values of a create are the ones its record will hold: a value
 *  of `kw` that is not a string, or that `kw` does not carry, is written
 *  back into `kw` as its column normalizes it (its default, a wild
 *  conversion), as create_pure_record() will. So the slot a create looks
 *  up and fills is the value on disk, the one a load and every save index
 *  the node by (treedb_save_node() refuses a node its slot does not hold).
 *  A string value, the case of every pkey2 in use, is left as it is.
 *
 *  Return 0, or -1 when a value cannot be normalized (logged).
 ***************************************************************************/
PRIVATE int set_create_key2_values(
    json_t *tranger,
    const char *topic_name,
    json_t *pkey2s, // NOT owned
    json_t *kw      // NOT owned, modified
)
{
    int ret = 0;
    json_t *cols = NULL;
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        json_t *value = json_object_get(kw, pkey2_name);
        if(json_is_string(value)) {
            continue;
        }
        if(!cols) {
            cols = topic_cols_dict(tranger, topic_name);
        }
        json_t *col = json_object_get(cols, pkey2_name);
        if(!col) {
            continue;   // not a column: the record does not hold it
        }
        if(!value) {
            value = json_object_get(col, "default");
        }
        json_t *normalized = json_object();
        if(normalize_node_field_value(topic_name, pkey2_name, col, NULL, NULL, normalized, value)<0) {
            // Error already logged
            JSON_DECREF(normalized)
            ret = -1;
            break;
        }
        json_t *v = json_object_get(normalized, pkey2_name);
        if(v) {
            json_object_set(kw, pkey2_name, v);
        }
        JSON_DECREF(normalized)
    }
    JSON_DECREF(cols)
    return ret;
}

/***************************************************************************
    Create a new node
 ***************************************************************************/
PUBLIC json_t *treedb_create_node( // WARNING Return is NOT YOURS, pure node
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *kw // owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*-----------------------------------*
     *  A create is a write: on a replica the append refuses it, but only
     *  after the bytes of a `file` column went into the master's store.
     *-----------------------------------*/
    if(!kw_get_bool(gobj, tranger, "master", 0, KW_REQUIRED)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot create node, NO master",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        gobj_log_set_last_message("Cannot create node in '%s', NO master", topic_name);
        JSON_DECREF(kw)
        return 0;
    }

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(tranger, treedb_name, topic_name)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }

    /*-------------------------------*
     *  Get the id to create node
     *  it's mandatory
     *
     *  A string, or none (a null is
     *  none): an integer was read by
     *  kw_get_str() with an ERROR, and
     *  the node got a uuid or a rowid
     *  in silence
     *-------------------------------*/
    json_t *jn_given_id = json_object_get(kw, "id");
    if(json_is_null(jn_given_id)) {
        json_object_del(kw, "id");
    } else if(jn_given_id && !json_is_string(jn_given_id)) {
        log_data_fault(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Field 'id' must be a string",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        gobj_log_set_last_message("node of '%s' refused: its 'id' must be a string", topic_name);
        JSON_DECREF(kw)
        return 0;
    }
    if(refuse_node_name_with_nul(gobj, tranger, treedb_name, topic_name, kw) < 0) {
        JSON_DECREF(kw)
        return 0;   // Error already logged
    }
    if(refuse_fkey_ref_with_nul(gobj, tranger, treedb_name, topic_name, kw) < 0) {
        JSON_DECREF(kw)
        return 0;   // Error already logged
    }
    const char *id = kw_get_str(gobj, kw, "id", 0, 0);
    if(empty_string(id)) {
        json_t *id_col_flag = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", topic_name, "cols", "id", "flag");
        if(kw_has_word(gobj, id_col_flag, "uuid", 0)) {
            char uuid[RECORD_KEY_VALUE_MAX];
            create_random_uuid(uuid, sizeof(uuid));
            json_object_set_new(kw, "id", json_string(uuid));
            id = kw_get_str(gobj, kw, "id", 0, 0);  // uuid[] ends with this block
        } else if(kw_has_word(gobj, id_col_flag, "rowid", 0)) {
            json_int_t rowid = get_next_rowid_id(gobj, tranger, topic_name);
            if(rowid <= 0) {
                JSON_DECREF(kw)
                return 0;   // Error already logged
            }
            json_object_set_new(kw, "id", json_sprintf("%"JSON_INTEGER_FORMAT, rowid));
            id = kw_get_str(gobj, kw, "id", 0, 0);
        } else if(kw_has_word(gobj, id_col_flag, "qualified", 0)) {
            char qualified_id[RECORD_KEY_VALUE_MAX];
            build_qualified_id(gobj, tranger, topic_name, kw, qualified_id, sizeof(qualified_id));
            if(empty_string(qualified_id)) {
                JSON_DECREF(kw)
                return 0;   // Error already logged
            }
            json_object_set_new(kw, "id", json_string(qualified_id));
            id = kw_get_str(gobj, kw, "id", 0, 0);
        } else {
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Field 'id' required",
                "topic_name",   "%s", topic_name,
                NULL
            );
            if(!__peer_data__) {
                tranger2_trace_record(tranger, topic_name, kw, "Field 'id' required");
            }
            JSON_DECREF(kw)
            return 0;
        }
    } else {
        forget_rowid_mark(tranger, topic_name);
    }

    /*-----------------------------------------------*
     *  The id becomes the record pkey -> keys/<id>/
     *  Reject path metacharacters at this trust
     *  boundary so a caller-supplied id cannot
     *  traverse out of the topic's keys/ directory.
     *-----------------------------------------------*/
    if(!is_valid_key_name(id)) {
        log_data_fault(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Invalid 'id': contains path metacharacters",
            "topic_name",   "%s", topic_name,
            "id",           "%.128s", id,
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }
    if(strlen(id) > NAME_MAX) {
        // before the bytes of a 'file' column are stored: the append refuses it too
        log_data_fault(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Invalid 'id': too long to be the name of a directory",
            "topic_name",   "%s", topic_name,
            "id",           "%.128s", id,
            "size",         "%d", (int)strlen(id),
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }

    /*-----------------------------------------------*
     *  The id of a node with hooks is part of every
     *  ref its children hold, "topic^id^hook": a '^'
     *  splits it in more parts than three, and a ref
     *  is decoded into parts of NAME_MAX. Such an id
     *  was accepted, and every ref to the node was
     *  undecodable or cut.
     *-----------------------------------------------*/
    if((strchr(id, '^') || strlen(id) >= NAME_MAX) && topic_has_hooks(gobj, tranger, topic_name)) {
        log_data_fault(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", strchr(id, '^')?
                "Invalid 'id': it holds a '^', the separator of a reference" :
                "Invalid 'id': too long to be part of a reference",
            "topic_name",   "%s", topic_name,
            "id",           "%.128s", id,
            "max",          "%d", NAME_MAX - 1,
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }

    /*-----------------------------------------------*
     *  An id whose records are on disk and did not
     *  load is not in memory: the create would go on
     *  as for a new node and its record would become
     *  the newest of the key, over records nobody read.
     *-----------------------------------------------*/
    json_t *not_loaded = keys_not_loaded(tranger, treedb_name, topic_name);
    if(json_is_true(not_loaded)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot create node: its topic did not open, its id can have records on disk that nobody read",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            NULL
        );
        gobj_log_set_last_message(
            "Cannot create node in '%s': the topic did not open, id '%s' can have records on disk",
            topic_name, id
        );
        JSON_DECREF(kw)
        return 0;
    }
    if(json_object_get(not_loaded, id)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot create node, its id has records on disk that could not be loaded",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            NULL
        );
        gobj_log_set_last_message(
            "Cannot create node in '%s': id '%s' has records on disk that could not be loaded",
            topic_name, id
        );
        JSON_DECREF(kw)
        return 0;
    }

    /*-------------------------------*
     *  Get indexx: to create node
     *-------------------------------*/
    json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);

    /*-----------------------------------*
     *  Single: exists already the id?
     *-----------------------------------*/
    BOOL save_pkey2 = FALSE;
    BOOL save_id = FALSE;
    json_t *pkey2_list = json_array(); // collect pkeys to save

    json_t *prev_node = exist_primary_node(indexx, id);
    if(!prev_node) {
        save_id = TRUE;
    } else {
        // TODO are there some cases where primary key exists and to create a node for a secondary key?
    }

    /*-----------------------------------*
     *  Look for a secondary key change
     *-----------------------------------*/
    json_t *iter_pkey2s = treedb_topic_pkey2s(tranger, topic_name);
    if(set_create_key2_values(tranger, topic_name, iter_pkey2s, kw)<0) {
        // Error already logged
        JSON_DECREF(iter_pkey2s)
        JSON_DECREF(pkey2_list)
        JSON_DECREF(kw)
        return 0;
    }
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(iter_pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        /*--------------------------------------------*
         *  Get indexy: check exists to create node
         *--------------------------------------------*/
        json_t *indexy = treedb_get_pkey2_index(
            tranger,
            treedb_name,
            topic_name,
            pkey2_name
        );
        const char *pkey2_value = get_key2_value(
            tranger,
            topic_name,
            pkey2_name,
            kw
        );
        /*
         *  A node that becomes the primary (`save_id`) takes the slots of
         *  its values even when they are there: the primary's slot is the
         *  primary. A key with instances and no primary is what a snap
         *  active shows of a key created after it: the id index is loaded
         *  from the records the snap tagged, the secondary indexes are not
         *  filtered (they are how a version installed in between stays
         *  addressable). The create of such an instance kept the other
         *  object in the slot: two objects of one instance, the primary
         *  and the slot's, and C_NODE's delete of it tombstoned the rows
         *  through the slot's object before the delete of the key was
         *  refused (up to 7.25.4).
         */
        if(save_id || !exist_secondary_node(indexy, id, pkey2_value)) {
            save_pkey2 = TRUE;
            json_array_append_new(pkey2_list, json_string(pkey2_name));
        }
    }
    JSON_DECREF(iter_pkey2s)

    if(!save_id && !save_pkey2) {
        gobj_log_warning(gobj, __peer_data__? 0 : LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Node already exists",
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            NULL
        );
        // gobj_log_warning does not populate last_message; do it
        // ourselves so callers (e.g. cmd_install_binary) can surface
        // the real cause in the response comment instead of falling
        // back to the generic "(see log)" placeholder.
        gobj_log_set_last_message(
            "Node already exists in '%s': id='%s'", topic_name, id
        );
        JSON_DECREF(pkey2_list)
        JSON_DECREF(kw)
        return 0;
    }

    /*-------------------------------*
     *  The bytes of the 'file' columns
     *
     *  Taken only now, once the create is known to go ahead: before the
     *  id was looked up, a create refused as "Node already exists" had
     *  already written the blob and the __assets__ row, and left both
     *  for the gc.
     *-------------------------------*/
    if(treedb_store_files(tranger, treedb_name, topic_name, kw)<0) {
        // Error already logged
        JSON_DECREF(pkey2_list)
        JSON_DECREF(kw)
        return 0;
    }

    /*----------------------------------------*
     *      Create a new treedb record
     *----------------------------------------*/
    json_t *node = create_pure_record(gobj, tranger, topic_name, kw);
    if(!node) {
        // Error already logged
        JSON_DECREF(pkey2_list)
        JSON_DECREF(kw)
        return 0;
    }

    if(check_system_schema_write(tranger, treedb_name, topic_name, node, NULL)<0) {
        // Error already logged
        JSON_DECREF(pkey2_list)
        JSON_DECREF(kw)
        JSON_DECREF(node)
        return 0;
    }

    BOOL links_inherited = FALSE;
    if(save_pkey2 && prev_node) {
        /*
         *  Si es un nodo secundario, copia los links del primario.
         */
        links_inherited = inherit_links(gobj, tranger, topic_name, node, prev_node);

        /*
         *  Si es un nodo secundario, copia los inherit fields
         */
        copy_inherit_fields(gobj, tranger, topic_name, node, prev_node);
    }

    /*---------------------------------------*
     *  Create the tranger record to save
     *---------------------------------------*/
    json_t *record = convert_node2tranger(gobj, tranger, topic_name, node);
    if(!record) {
        // Error already logged
        JSON_DECREF(pkey2_list)
        JSON_DECREF(kw)
        JSON_DECREF(node)
        return NULL;
    }
    if(refuse_tkey_time_past_max(gobj, tranger, treedb_name, topic_name, id, record)<0) {
        // Error already logged
        JSON_DECREF(record)
        JSON_DECREF(pkey2_list)
        JSON_DECREF(kw)
        JSON_DECREF(node)
        return NULL;
    }

    /*-------------------------------*
     *  Write to tranger (Creating)
     *  Untagged, snap active or not (see treedb_save_node)
     *-------------------------------*/
    md2_record_ex_t md_record;
    int ret = append_outside_peer_window(
        tranger,
        topic_name,
        0, // user_flag: only shoot-snap tags a record
        &md_record,
        record // owned
    );
    if(ret < 0) {
        // Error already logged
        JSON_DECREF(pkey2_list)
        JSON_DECREF(kw)
        JSON_DECREF(node)
        return NULL;
    }

    /*-------------------*
     *  Build metadata
     *-------------------*/
    json_t *jn_node_md = md2json(
        treedb_name,
        topic_name,
        &md_record,
        (json_int_t)md_record.g_rowid
    );
    json_object_set_new(node, "__md_treedb__", jn_node_md);

    /*---------------------------------------------------*
     *  Si tienes la marca grupo, pasas, eres el activo.
     *  Si no tienes la marca,
     *  pasas a la cola secundaria de instancias,
     *  pasas a existir por la clave secundaria,
     *  si eres la última instancia claro.
     *  En este mundo sólo hay un activo,
     *  o el que tiene la marca de grupo,
     *  o el último en llegar si no hay marca de grupo.
     *  El resto son instancias,
     *  que viven por su identificación secundaria.
     *  En repetición de claves secundarias,
     *  la última es que prevalece y existe.
     *
     *  "The last to arrive" is the rule of a LOAD: the newest record of
     *  the key, whatever its pkey2 value. At run time a create of a new
     *  instance does not move the primary (save_id is set only for a key
     *  that has none), and a save of an instance does not either, so the
     *  next reload can choose another one (test_tr_treedb_update_instance).
     *---------------------------------------------------*/

    /*-------------------------------*
     *  Build links to hooks
     *-------------------------------*/
    if(links_inherited) {
        load_links(gobj, tranger, node, NULL, NULL);
    }

    /*-------------------------------*
     *  Get callback
     *-------------------------------*/
    json_t *treedb = KWID_GET_BY_KEYS(gobj, tranger, 0, "treedbs", treedb_name);
    treedb_callback_t treedb_callback =
        (treedb_callback_t)(size_t)kw_get_int(gobj,
        treedb,
        "__treedb_callback__",
        0,
        0
    );
    void *user_data =
        (void *)(uintptr_t)kw_get_int(gobj,
        treedb,
        "__treedb_callback_user_data__",
        0,
        0
    );

    /*
     *  A create must land the node in at least one index; if none takes it
     *  (every listed pkey2 has no indexy — a schema/index inconsistency,
     *  logged below), free the node and return NULL, not a dangling pointer.
     */
    BOOL indexed = FALSE;

    /*-------------------------------*
     *  Create node in memory: id
     *-------------------------------*/
    if(save_id) {
        add_primary_node(
            indexx,
            id,
            node // incref
        );
        indexed = TRUE;
    }

    /*-------------------------------*
     *  Create node in memory: pkey2
     *-------------------------------*/
    if(save_pkey2) {
        int idx2; json_t *jn_pkey2;
        json_array_foreach(pkey2_list, idx2, jn_pkey2) {
            const char *pkey2_name = json_string_value(jn_pkey2);
            /*---------------------------------*
             *  Get indexy: to create node
             *---------------------------------*/
            json_t *indexy = treedb_get_pkey2_index(
                tranger,
                treedb_name,
                topic_name,
                pkey2_name
            );
            if(!indexy) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "TreeDb Topic indexy NOT FOUND",
                    "topic_name",   "%s", topic_name,
                    "pkey2_name",   "%s", pkey2_name,
                    NULL
                );
                continue;
            }
            const char *pkey2_value = get_key2_value(
                tranger,
                topic_name,
                pkey2_name,
                kw
            );

            /*-------------------------------*
             *  Write node in memory: pkey2
             *-------------------------------*/
            add_secondary_node(
                indexy,
                id,
                pkey2_value,
                node // incref
            );
            indexed = TRUE;
        }
    }

    /*----------------------------------*
     *  Call Callback, once and with the
     *  node in every index of its topic
     *----------------------------------*/
    if(indexed && treedb_callback) {
        run_treedb_callback(treedb_callback,
            user_data,
            tranger,
            treedb_name,
            topic_name,
            EV_TREEDB_NODE_CREATED,
            json_incref(node)
        );
    }

    /*-------------------------------*
     *  Trace
     *-------------------------------*/
    if(treedb_trace) {
        gobj_trace_json(gobj, node, "treedb_create_node: Ok (%s, %s)", treedb_name, topic_name);
    }

    /*
     *  Here: save_id or save_pkey2 are true, the node is in the tree, return only one copy
     */
    if(!indexed) {
        // Reached no index (inconsistency already logged); free the creation
        // ref instead of returning a pointer we are about to drop to zero.
        JSON_DECREF(pkey2_list)
        JSON_DECREF(kw)
        JSON_DECREF(node)
        return NULL;
    }
    json_decref(node);

    /*-------------------------------*
     *  The links of the 'file' columns
     *
     *  A create links no ordinary fkey (that is autolink's job), but a
     *  `file` column arrived WITH its bytes and the record now names an
     *  asset that exists: leaving it unlinked is a success that lies. The
     *  link saves the child, like every link -- one more instance, the
     *  same as the autolink a caller used to have to remember.
     *-------------------------------*/
    {
        BOOL moved = FALSE;
        /*
         *  A node created for a SECONDARY key inherited the primary's
         *  links a moment ago (inherit_links + load_links), so its `file`
         *  columns are linked already: asked as new, every one of them
         *  would be linked a second time -- a "Child already in parent
         *  hook" per column and an instance for nothing.
         */
        if(link_file_columns(gobj, tranger, node, kw, !links_inherited, &moved, NULL)<0) {
            /*
             *  Error already logged. A create that could not link the
             *  `file` column it was handed is the failure §16.8 closed
             *  for the write path, wearing a success: the record would
             *  come back with the column empty and the caller told "Node
             *  created!". So the create is UNDONE -- one message, and
             *  either it happened or it failed. If the rollback itself
             *  cannot run, the node IS returned: a failure that leaves a
             *  record behind is worse than the success it replaces.
             *
             *  Only when this create made the KEY (`save_id`): an instance
             *  created for a secondary key shares its key with the node
             *  that was already there, and a delete takes the key whole --
             *  undoing this write would take that one with it.
             */
            gobj_log_set_last_message(
                "'%s': cannot link a 'file' column, the create is undone", topic_name
            );
            if(save_id && delete_node(tranger, node, json_pack("{s:b}", "force", 1), FALSE)==0) {
                JSON_DECREF(pkey2_list)
                JSON_DECREF(kw)
                return NULL;    // node is gone, and so is what it linked
            }
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Node created with a 'file' column that could NOT be linked",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                NULL
            );
        } else if(moved) {
            treedb_save_node(tranger, node);
        }
    }

    JSON_DECREF(pkey2_list)
    JSON_DECREF(kw)
    return node;
}

/***************************************************************************
 *  Append the node as a new record tagged `tag`, and move its metadata to
 *  that record: after it the node in memory is what a reload would give.
 *  Shared by treedb_save_node() and the snapshot clone of
 *  treedb_shoot_snap(), which must NOT publish an update per node.
 ***************************************************************************/
PRIVATE int append_node_record(
    hgobj gobj,
    json_t *tranger,
    const char *topic_name,
    json_t *node,   // NOT owned, pure node
    uint16_t tag
)
{
    json_t *record = convert_node2tranger(gobj, tranger, topic_name, node);
    if(!record) {
        // Error already logged
        return -1;
    }

    md2_record_ex_t md_record;
    int ret = append_outside_peer_window(
        tranger,
        topic_name,
        tag, // user_flag
        &md_record,
        record // owned
    );
    if(ret < 0) {
        // Error already logged
        return -1;
    }

    /*--------------------------------------------*
     *  Build metadata
     *  HACK only numeric fields! strings cannot
     *--------------------------------------------*/
    json_int_t g_rowid = (json_int_t)md_record.g_rowid;

    json_t *__md_treedb__ = json_object_get(node, "__md_treedb__");
    json_object_set_new(__md_treedb__, "g_rowid", json_integer(g_rowid));
    json_object_set_new(__md_treedb__, "i_rowid", json_integer((json_int_t)md_record.rowid));
    json_object_set_new(__md_treedb__, "t", json_integer((json_int_t)md_record.__t__));
    json_object_set_new(__md_treedb__, "tm", json_integer((json_int_t)md_record.__tm__));
    json_object_set_new(__md_treedb__, "tag", json_integer((json_int_t)tag));

    /*------------------------------------------------------------------*
     *  Immutability is inherited across records: the new record was
     *  appended with the topic-default system_flag (no immutable bit),
     *  so re-stamp it in place when the node is marked immutable.
     *------------------------------------------------------------------*/
    if(kw_get_bool(gobj, node, "__md_treedb__`immutable", 0, 0)) {
        const char *imm_id = kw_get_str(gobj, node, "id", "", 0);
        if(tranger2_set_system_flag(
            tranger,
            topic_name,
            imm_id,
            (uint64_t)md_record.__t__,
            (uint64_t)md_record.rowid,
            sf_immutable_record,
            TRUE
        )<0) {
            // Error already logged; record is saved but left unprotected.
        }
    }

    return 0;
}

/***************************************************************************
 *  Is `node` a pure node? Its metadata (__md_treedb__) is read directly:
 *  the path readers parse a path on every call, and the write path asks
 *  this on every link, unlink and save.
 ***************************************************************************/
PRIVATE BOOL node_is_pure(json_t *node)
{
    return json_is_true(json_object_get(json_object_get(node, "__md_treedb__"), "pure_node"));
}

/***************************************************************************
 *  A string of the metadata of `node` (__md_treedb__), NOT yours, or NULL.
 *  Read directly, as node_is_pure().
 ***************************************************************************/
PRIVATE const char *node_md_str(json_t *node, const char *key)
{
    return json_string_value(json_object_get(json_object_get(node, "__md_treedb__"), key));
}

/***************************************************************************
 *  The node that caused an ERROR, in the trace: only its topic and its id
 *  when its store or its topic encrypts. A node that is not a pure one can
 *  come with no metadata, so with no topic (see tranger2_trace_record())
 ***************************************************************************/
PRIVATE void trace_node(
    json_t *tranger,    // NOT owned
    json_t *node,       // NOT owned
    const char *msg
)
{
    tranger2_trace_record(tranger, node_md_str(node, "topic_name"), node, msg);
}

/***************************************************************************
 *  The treedb `treedb_name` of the tranger, NOT yours, or NULL
 ***************************************************************************/
PRIVATE json_t *get_treedb(json_t *tranger, const char *treedb_name)
{
    if(!treedb_name) {
        return NULL;
    }
    return json_object_get(json_object_get(tranger, "treedbs"), treedb_name);
}

/***************************************************************************
 *  An operation, as the list of events held back keeps it. The ones a
 *  write holds back are the three a save and a link tell, and they are
 *  kept as the three json singletons: no allocation per event. Any other
 *  one is kept as its pointer.
 ***************************************************************************/
PRIVATE json_t *deferred_operation(const char *operation)
{
    if(operation == EV_TREEDB_NODE_UPDATED) {
        return json_null();
    } else if(operation == EV_TREEDB_NODE_LINKED) {
        return json_true();
    } else if(operation == EV_TREEDB_NODE_UNLINKED) {
        return json_false();
    }
    return json_integer((json_int_t)(uintptr_t)operation);
}

/***************************************************************************
 *  The operation a list of events held back keeps (deferred_operation())
 ***************************************************************************/
PRIVATE const char *deferred_operation_name(json_t *jn_operation)
{
    if(json_is_null(jn_operation)) {
        return EV_TREEDB_NODE_UPDATED;
    } else if(json_is_true(jn_operation)) {
        return EV_TREEDB_NODE_LINKED;
    } else if(json_is_false(jn_operation)) {
        return EV_TREEDB_NODE_UNLINKED;
    }
    return (const char *)(uintptr_t)json_integer_value(jn_operation);
}

/***************************************************************************
 *  Tell the user of the treedb (its callback) of a change. `operation`
 *  is one of the EV_TREEDB_NODE_* names: the callback compares the
 *  POINTER, so the pointer is what waits, never a copy of the name.
 *
 *  While a write of a node is open (begin_node_write), the events of its
 *  treedb wait in its `__deferred_events__` list, three items per event
 *  (topic_name, operation, kw): they are told when the write reaches the
 *  disk, and dropped with the changes they describe when it does not
 *  (end_node_write). A change that is taken back was never made, and
 *  nobody must hear of it.
 ***************************************************************************/
PRIVATE void publish_treedb_event(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *operation,
    json_t *kw  // owned
)
{
    json_t *treedb = get_treedb(tranger, treedb_name);
    if(treedb && treedb == events_muted_treedb) {
        JSON_DECREF(kw)     // told again by the one that muted them (delete_node())
        return;
    }
    treedb_callback_t treedb_callback = (treedb_callback_t)(uintptr_t)json_integer_value(
        json_object_get(treedb, "__treedb_callback__")
    );
    if(!treedb_callback) {
        JSON_DECREF(kw)
        return;
    }

    if(json_integer_value(json_object_get(treedb, "__events_held__"))) {
        json_t *deferred = json_object_get(treedb, "__deferred_events__");
        if(!deferred) {
            deferred = json_array();
            json_object_set_new(treedb, "__deferred_events__", deferred);
        }
        json_t *jn_topic_name = json_object_get(
            json_object_get(json_object_get(tranger, "topics"), topic_name),
            "topic_name"
        );
        if(json_is_string(jn_topic_name)) {
            json_array_append(deferred, jn_topic_name);     // the topic's own, no copy
        } else {
            json_array_append_new(deferred, json_string(topic_name));
        }
        json_array_append_new(deferred, deferred_operation(operation));
        json_array_append_new(deferred, kw);
        return;
    }

    void *user_data = (void *)(uintptr_t)json_integer_value(
        json_object_get(treedb, "__treedb_callback_user_data__")
    );
    run_treedb_callback(treedb_callback,
        user_data,
        tranger,
        treedb_name,
        topic_name,
        operation,
        kw
    );
}

/***************************************************************************
 *  Hold back the events of the treedb (see publish_treedb_event). A
 *  treedb nobody listens to has none, and holds nothing.
 *
 *  The list lives in the treedb for good, and every hold remembers where
 *  its own events begin (`mark`): a hold opened inside another one, and
 *  one opened by a callback while the events of an earlier write are
 *  being told -- those are still in the list, below its mark.
 ***************************************************************************/
PRIVATE void hold_treedb_events(json_t *tranger, const char *treedb_name, events_hold_t *hold)
{
    hold->treedb = NULL;
    hold->owner = FALSE;
    hold->mark = 0;

    json_t *treedb = get_treedb(tranger, treedb_name);
    if(!json_integer_value(json_object_get(treedb, "__treedb_callback__"))) {
        return;
    }
    hold->treedb = treedb;

    json_t *jn_held = json_object_get(treedb, "__events_held__");
    if(!jn_held) {
        jn_held = json_integer(0);
        json_object_set_new(treedb, "__events_held__", jn_held);
    }
    if(json_integer_value(jn_held) == 0) {
        json_integer_set(jn_held, 1);
        hold->owner = TRUE;
    }
    hold->mark = json_array_size(json_object_get(treedb, "__deferred_events__"));
}

/***************************************************************************
 *  Release the events held back (hold_treedb_events): the ones published
 *  since the hold was opened. `tell` FALSE drops them. `tell` TRUE tells
 *  them in their order when the hold owns them, and otherwise leaves them
 *  for the hold that does.
 ***************************************************************************/
PRIVATE void release_treedb_events(json_t *tranger, events_hold_t *hold, BOOL tell)
{
    json_t *treedb = hold->treedb;
    if(!treedb) {
        return;
    }
    hold->treedb = NULL;

    json_t *deferred = json_object_get(treedb, "__deferred_events__");
    if(!hold->owner) {
        if(!tell) {
            while(json_array_size(deferred) > hold->mark) {
                json_array_remove(deferred, json_array_size(deferred) - 1);
            }
        }
        return;
    }

    /*
     *  Released BEFORE telling: a callback that writes opens a hold of its
     *  own, which tells its events when its write ends, and takes them out
     *  of the list again (they are above these).
     */
    json_integer_set(json_object_get(treedb, "__events_held__"), 0);
    size_t size = json_array_size(deferred);
    if(size <= hold->mark) {
        return;
    }

    if(tell) {
        char treedb_name[NAME_MAX];
        treedb_name[0] = 0;
        const char *name; json_t *v;
        json_object_foreach(json_object_get(tranger, "treedbs"), name, v) {
            if(v == treedb) {
                snprintf(treedb_name, sizeof(treedb_name), "%s", name);
                break;
            }
        }
        treedb_callback_t treedb_callback = (treedb_callback_t)(uintptr_t)json_integer_value(
            json_object_get(treedb, "__treedb_callback__")
        );
        void *user_data = (void *)(uintptr_t)json_integer_value(
            json_object_get(treedb, "__treedb_callback_user_data__")
        );
        json_incref(deferred);
        for(size_t i = hold->mark; i + 2 < size && treedb_callback; i += 3) {
            run_treedb_callback(treedb_callback,
                user_data,
                tranger,
                treedb_name,
                json_string_value(json_array_get(deferred, i)),
                deferred_operation_name(json_array_get(deferred, i+1)),
                json_incref(json_array_get(deferred, i+2))
            );
            if(get_treedb(tranger, treedb_name) != treedb) {
                break;  // a callback closed the treedb: nobody left to tell
            }
        }
        while(json_array_size(deferred) > hold->mark) {
            json_array_remove(deferred, json_array_size(deferred) - 1);
        }
        JSON_DECREF(deferred)
        return;
    }

    while(json_array_size(deferred) > hold->mark) {
        json_array_remove(deferred, json_array_size(deferred) - 1);
    }
}

/***************************************************************************
 *  Take out of the list the events held back since `hold` was opened
 *  (hold_treedb_events), without telling them: a change that stays,
 *  although the write that made it is dropped, is told apart
 *  (tell_taken_events()). Return them, YOURS, or NULL when there are none.
 ***************************************************************************/
PRIVATE json_t *take_held_events(events_hold_t *hold)
{
    json_t *deferred = json_object_get(hold->treedb, "__deferred_events__");
    size_t size = json_array_size(deferred);
    if(size <= hold->mark) {
        return NULL;
    }
    json_t *events = json_array();
    for(size_t i = hold->mark; i < size; i++) {
        json_array_append(events, json_array_get(deferred, i));
    }
    while(json_array_size(deferred) > hold->mark) {
        json_array_remove(deferred, json_array_size(deferred) - 1);
    }
    return events;
}

/***************************************************************************
 *  Tell the events take_held_events() took out, in their order, as any
 *  event is told: now, or when the write open around this one lands.
 ***************************************************************************/
PRIVATE void tell_taken_events(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    json_t *events  // owned, may be NULL
)
{
    for(size_t i = 0; i + 2 < json_array_size(events); i += 3) {
        publish_treedb_event(
            gobj,
            tranger,
            treedb_name,
            json_string_value(json_array_get(events, i)),
            deferred_operation_name(json_array_get(events, i+1)),
            json_incref(json_array_get(events, i+2))
        );
    }
    JSON_DECREF(events)
}

/***************************************************************************
 *  Mark `node` as being deleted (`set`), or not any more. From the moment
 *  its key is deleted until its delete returns, the events of the delete
 *  are told, and a callback that saves the node would write a record into
 *  the key just deleted: the node would come back from the disk. The save
 *  refuses a node marked (node_is_being_deleted()).
 *
 *  The marks are a stack of pointers: a delete marks one node, and only a
 *  callback of a delete opens another one inside it. Return whether the
 *  node was marked.
 ***************************************************************************/
PRIVATE BOOL mark_node_deleting(json_t *node, BOOL set)
{
    if(set) {
        if(n_nodes_deleting >= ARRAY_SIZE(nodes_deleting)) {
            gobj_log_error(0, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Too many deletes open inside the callbacks of a delete: a save of this node is not refused while its delete is told",
                "id",           "%s", kw_get_str(0, node, "id", "", 0),
                "max",          "%d", (int)ARRAY_SIZE(nodes_deleting),
                NULL
            );
            return FALSE;
        }
        nodes_deleting[n_nodes_deleting++] = node;
        return TRUE;
    }
    for(size_t i = n_nodes_deleting; i-- > 0; ) {
        if(nodes_deleting[i] == node) {
            memmove(&nodes_deleting[i], &nodes_deleting[i+1],
                (n_nodes_deleting - i - 1) * sizeof(nodes_deleting[0]));
            n_nodes_deleting--;
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Is `node` being deleted (mark_node_deleting())?
 ***************************************************************************/
PRIVATE BOOL node_is_being_deleted(json_t *node)
{
    for(size_t i = n_nodes_deleting; i-- > 0; ) {
        if(nodes_deleting[i] == node) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Open a WRITE of `node`: a change of it in memory that a save puts on
 *  disk. What a write moves in memory before its save -- its fields, and
 *  the links its fkeys make (the hooks of the parents move with them) --
 *  must be taken back when the save fails, or memory says what the disk
 *  does not: the next read answers a value nobody stored, and a retry of
 *  the same write finds nothing to write. So the write keeps, as they
 *  are before it moves them, the fkey fields it can move (keep_node_fkeys(),
 *  or the link primitives themselves when they are handed the write) and
 *  the fields it replaces (keep_node_fields()), and it holds back the
 *  events of the treedb until end_node_write() knows whether the write
 *  happened.
 *
 *  Nothing is copied that the write does not touch: an update of plain
 *  fields keeps the values it replaces, and a link keeps the one column
 *  it moves.
 ***************************************************************************/
PRIVATE void init_node_write(node_write_t *write)
{
    write->fkey_col[0] = 0;
    write->fkey_before = NULL;
    write->fkeys = NULL;
    write->fields = NULL;
    write->absent = NULL;
    write->hook_ref[0] = 0;
    write->hook_pos = 0;
    write->hook_holder = NULL;
    write->hook_positions = NULL;
    write->other_holders = NULL;
}

PRIVATE void begin_node_write(hgobj gobj, json_t *tranger, json_t *node, node_write_t *write)
{
    init_node_write(write);
    hold_treedb_events(
        tranger,
        json_string_value(json_object_get(json_object_get(node, "__md_treedb__"), "treedb_name")),
        &write->events
    );
}

/***************************************************************************
 *  Open a write (begin_node_write) inside the hold `outer`, that OWNS the
 *  events of its treedb: what hold_treedb_events() would find, without
 *  looking it up again -- a forced delete opens one per child.
 ***************************************************************************/
PRIVATE void begin_node_write_in(node_write_t *write, events_hold_t *outer)
{
    init_node_write(write);
    write->events.treedb = outer->treedb;
    write->events.owner = FALSE;
    write->events.mark = outer->treedb?
        json_array_size(json_object_get(outer->treedb, "__deferred_events__")) : 0;
}

/***************************************************************************
 *  Keep the fkey field `col_name` of `node` as it is now, the first time
 *  the write names it. A string is replaced by a link, never changed in
 *  place, so its reference is enough; a list or a dict is changed in
 *  place, so its items are kept in a copy (the items themselves are
 *  replaced, never changed).
 ***************************************************************************/
PRIVATE void keep_node_fkey(node_write_t *write, json_t *node, const char *col_name)
{
    json_t *value = json_object_get(node, col_name);
    if(!value) {
        return;     // nothing to link through: a link of it fails, and moves nothing
    }
    json_t *before = (json_is_array(value) || json_is_object(value))?
        json_copy(value) : json_incref(value);

    /*
     *  Most writes move one column: it is kept without a dict
     */
    if(!write->fkey_before) {
        snprintf(write->fkey_col, sizeof(write->fkey_col), "%s", col_name);
        write->fkey_before = before;
        return;
    }
    if(strcmp(write->fkey_col, col_name)==0 || json_object_get(write->fkeys, col_name)) {
        JSON_DECREF(before)
        return;
    }
    if(!write->fkeys) {
        write->fkeys = json_object();
    }
    json_object_set_new(write->fkeys, col_name, before);
}

/***************************************************************************
 *  The cols of a topic, as a dict. Return a NEW reference, or NULL.
 ***************************************************************************/
PRIVATE json_t *topic_cols_dict(json_t *tranger, const char *topic_name)
{
    json_t *cols = json_object_get(
        json_object_get(json_object_get(tranger, "topics"), topic_name),
        "cols"
    );
    if(json_is_object(cols)) {
        return json_incref(cols);
    }
    return tranger2_dict_topic_desc_cols(tranger, topic_name);
}

/***************************************************************************
 *  Read the columns of a topic: `cols` (owned) is the dict of them, `key`
 *  the topic's `cols` it was made from (not owned).
 ***************************************************************************/
PRIVATE topic_cols_t *topic_cols_read(json_t *key, json_t *cols)
{
    size_t n = json_object_size(cols);
    topic_cols_t *tc = gbmem_malloc(sizeof(topic_cols_t) + n * sizeof(topic_col_t));
    if(!tc) {
        // Error already logged
        JSON_DECREF(cols)
        return 0;
    }
    tc->key = key;
    if(key != cols) {
        json_incref(key);
    }
    tc->cols = cols;
    tc->refs = 0;
    tc->kept = FALSE;
    tc->n = 0;

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        topic_col_t *c = &tc->col[tc->n++];
        c->name = col_name;
        c->col = col;
        c->type = json_string_value(json_object_get(col, "type"));
        c->flags = col_flags(json_object_get(col, "flag"));
    }
    return tc;
}

/***************************************************************************
 *  Free the reading of the columns of a topic
 ***************************************************************************/
PRIVATE void topic_cols_free(topic_cols_t *tc)
{
    if(tc->key != tc->cols) {
        JSON_DECREF(tc->key)
    }
    JSON_DECREF(tc->cols)
    gbmem_free(tc);
}

/***************************************************************************
 *  The columns of a topic, read (topic_cols_t): what
 *  tranger2_dict_topic_desc_cols() answers, read once while the topic's
 *  `cols` is the same json. Like it, a topic not open is opened, and NULL
 *  is answered, logged, when there are no columns to read. Give it back
 *  with topic_cols_put().
 ***************************************************************************/
PRIVATE topic_cols_t *topic_cols_get(json_t *tranger, const char *topic_name)
{
    json_t *key = json_object_get(
        json_object_get(json_object_get(tranger, "topics"), topic_name),
        "cols"
    );
    if(key) {
        for(size_t i=0; i<topic_cols_kept_n; i++) {
            topic_cols_t *tc = topic_cols_kept[i];
            if(tc->key == key) {
                if(tc->key == tc->cols && json_object_size(tc->cols) != tc->n) {
                    topic_cols_forget(key);     // changed in place: read again
                    break;
                }
                tc->refs++;
                return tc;
            }
        }
    }

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    if(!cols) {
        return 0;   // Error already logged
    }
    key = json_object_get(
        json_object_get(json_object_get(tranger, "topics"), topic_name),
        "cols"
    );
    if(!key) {
        key = cols;
    }

    topic_cols_t *tc = topic_cols_read(key, cols);
    if(!tc) {
        return 0;   // Error already logged
    }
    tc->refs = 1;

    /*
     *  Kept only while a treedb is open: its close is what sweeps them
     */
    if(topic_cols_desc) {
        topic_cols_sweep(FALSE);
        if(topic_cols_kept_n == topic_cols_kept_size) {
            size_t size = topic_cols_kept_size? 2*topic_cols_kept_size : 16;
            topic_cols_t **kept = gbmem_realloc(topic_cols_kept, size * sizeof(topic_cols_t *));
            if(!kept) {
                return tc;  // Error already logged; used, not kept
            }
            topic_cols_kept = kept;
            topic_cols_kept_size = size;
        }
        tc->kept = TRUE;
        topic_cols_kept[topic_cols_kept_n++] = tc;
    }
    return tc;
}

/***************************************************************************
 *  Give back the columns of a topic (topic_cols_get())
 ***************************************************************************/
PRIVATE void topic_cols_put(topic_cols_t *tc)
{
    if(!tc) {
        return;
    }
    if(tc->refs == 0) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "topic cols given back more times than taken",
            NULL
        );
        return;
    }
    tc->refs--;
    if(tc->refs == 0 && !tc->kept) {
        topic_cols_free(tc);
    }
}

/***************************************************************************
 *  The column of that name, or NULL
 ***************************************************************************/
PRIVATE const topic_col_t *topic_col_by_name(const topic_cols_t *tc, const char *col_name)
{
    json_t *col = json_object_get(tc->cols, col_name);
    if(!col) {
        return 0;
    }
    for(size_t i=0; i<tc->n; i++) {
        if(tc->col[i].col == col) {
            return &tc->col[i];
        }
    }
    return 0;
}

/***************************************************************************
 *  Forget the reading of a `cols` that is being changed in place: the next
 *  topic_cols_get() reads it again. A caller still using it keeps it until
 *  its topic_cols_put().
 ***************************************************************************/
PRIVATE void topic_cols_forget(json_t *key)
{
    size_t j = 0;
    for(size_t i=0; i<topic_cols_kept_n; i++) {
        topic_cols_t *tc = topic_cols_kept[i];
        if(tc->key == key) {
            tc->kept = FALSE;
            if(tc->refs == 0) {
                topic_cols_free(tc);
            }
        } else {
            topic_cols_kept[j++] = tc;
        }
    }
    topic_cols_kept_n = j;
}

/***************************************************************************
 *  Free the columns read that nobody is using and whose `cols` no topic
 *  holds any more (only the reading holds it), or all of them (`all`, at
 *  the close of the last treedb)
 ***************************************************************************/
PRIVATE void topic_cols_sweep(BOOL all)
{
    size_t j = 0;
    for(size_t i=0; i<topic_cols_kept_n; i++) {
        topic_cols_t *tc = topic_cols_kept[i];
        if(tc->refs == 0 && (all || tc->key->refcount == 1)) {
            topic_cols_free(tc);
        } else {
            topic_cols_kept[j++] = tc;
        }
    }
    topic_cols_kept_n = j;

    if(all) {
        if(topic_cols_kept_n > 0) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "topic cols still taken at the close of the last treedb",
                "taken",        "%d", (int)topic_cols_kept_n,
                NULL
            );
            for(size_t i=0; i<topic_cols_kept_n; i++) {
                topic_cols_kept[i]->kept = FALSE;
            }
            topic_cols_kept_n = 0;
        }
        GBMEM_FREE(topic_cols_kept)
        topic_cols_kept_size = 0;
    }
}

/***************************************************************************
 *  Has the topic a hook column? Its ids are then in the refs its
 *  children hold.
 ***************************************************************************/
PRIVATE BOOL topic_has_hooks(hgobj gobj, json_t *tranger, const char *topic_name)
{
    BOOL has_hooks = FALSE;
    json_t *cols = topic_cols_dict(tranger, topic_name);
    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        if(kw_has_word(gobj, json_object_get(col, "flag"), "hook", 0)) {
            has_hooks = TRUE;
            break;
        }
    }
    JSON_DECREF(cols)
    return has_hooks;
}

/***************************************************************************
 *  The first topic a hook of `topic_name` holds that did not load whole
 *  (keys_not_loaded()), or NULL. A child of it that did not load may hang
 *  from a node of `topic_name`, and memory does not know.
 *  The hooks of `__assets__` are derived from the topics that opened, so any
 *  topic that did not may link a file of it.
 ***************************************************************************/
PRIVATE const char *child_topic_not_loaded_whole(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    json_t *per_treedb = json_object_get(json_object_get(tranger, "treedbs_load_failed"), treedb_name);
    if(json_object_size(per_treedb) == 0) {
        return NULL;    // every topic of the treedb loaded whole: the common case, and no cols read
    }
    if(strcmp(topic_name, TREEDB_ASSETS_TOPIC)==0) {
        const char *not_opened = topic_not_opened(tranger, treedb_name);
        if(not_opened) {
            return not_opened;
        }
    }
    const char *partial = NULL;
    json_t *cols = topic_cols_dict(tranger, topic_name);
    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        if(!kw_has_word(gobj, json_object_get(col, "flag"), "hook", 0)) {
            continue;
        }
        const char *child_topic; json_t *v;
        json_object_foreach(json_object_get(col, "hook"), child_topic, v) {
            if(!topic_loaded_whole(tranger, treedb_name, child_topic)) {
                /*
                 *  The name of the registry: `child_topic` goes with the
                 *  cols, and a topic that did not open is in no other place
                 */
                partial = json_object_iter_key(json_object_iter_at(per_treedb, child_topic));
                break;
            }
        }
        if(partial) {
            break;
        }
    }
    JSON_DECREF(cols)
    return partial;
}

/***************************************************************************
 *  Keep the fkey fields of `node` the write can move: the ones `kw`
 *  carries, or every one when `kw` is NULL.
 ***************************************************************************/
PRIVATE void keep_node_fkeys(hgobj gobj, json_t *tranger, node_write_t *write, json_t *node, json_t *kw)
{
    const char *topic_name = json_string_value(
        json_object_get(json_object_get(node, "__md_treedb__"), "topic_name")
    );
    if(!topic_name) {
        return;     // not a pure node: refused by the write itself
    }
    topic_cols_t *tc = topic_cols_get(tranger, topic_name);
    if(!tc) {
        return;     // Error already logged
    }

    if(kw) {
        const char *col_name; json_t *v;
        json_object_foreach(kw, col_name, v) {
            const topic_col_t *c = topic_col_by_name(tc, col_name);
            if(!c || !(c->flags & COLF_FKEY)) {
                continue;
            }
            keep_node_fkey(write, node, col_name);
        }
    } else {
        for(size_t i=0; i<tc->n; i++) {
            if(!(tc->col[i].flags & COLF_FKEY)) {
                continue;
            }
            keep_node_fkey(write, node, tc->col[i].name);
        }
    }
    topic_cols_put(tc);
}

/***************************************************************************
 *  Keep in the write (begin_node_write) the fields of `node` that
 *  `updates` is about to replace, as they are now: the values themselves
 *  (an update replaces a value, it does not change it in place), and the
 *  names of the ones the node does not have.
 ***************************************************************************/
PRIVATE void keep_node_fields(node_write_t *write, json_t *node, json_t *updates)
{
    const char *key; json_t *v;
    json_object_foreach(updates, key, v) {
        json_t *old = json_object_get(node, key);
        if(old) {
            if(!write->fields) {
                write->fields = json_object();
            }
            json_object_set(write->fields, key, old);
        } else {
            if(!write->absent) {
                write->absent = json_array();
            }
            json_array_append_new(write->absent, json_string(key));
        }
    }
}

/***************************************************************************
 *  Keep in the write (begin_node_write) the place `pos` of the node in the
 *  hook of the parent that `ref` names, and the instance of that parent
 *  that held it (`holder`), the first time the write unlinks it from
 *  there: a take-back puts it back in that instance, in that place
 *  (put_child_in_hook_place()). A ref names the parent by its id alone,
 *  and the id of a topic with a pkey2 names several instances: the
 *  primary is not always the one that held the child. Most writes unlink
 *  from one parent: it is kept without a dict, and without an allocation
 *  when its ref fits NAME_MAX (a longer one goes to the dict).
 ***************************************************************************/
PRIVATE void keep_hook_position(node_write_t *write, const char *ref, size_t pos, json_t *holder)
{
    size_t len = strlen(ref);
    if(!write->hook_ref[0] && len < sizeof(write->hook_ref)) {
        memcpy(write->hook_ref, ref, len + 1);
        write->hook_pos = pos;
        write->hook_holder = json_incref(holder);
        return;
    }
    if(strcmp(write->hook_ref, ref)==0 || json_object_get(write->hook_positions, ref)) {
        return;
    }
    if(!write->hook_positions) {
        write->hook_positions = json_object();
    }
    json_t *kept = json_array();
    json_array_append_new(kept, json_integer((json_int_t)pos));
    json_array_append(kept, holder);
    json_object_set_new(write->hook_positions, ref, kept);
}

/***************************************************************************
 *  The place the write kept for the parent `ref` (keep_hook_position()),
 *  or -1 when the write did not unlink the node from it. `holder` gets
 *  the instance of the parent that held the node (NOT yours), or NULL.
 ***************************************************************************/
PRIVATE json_int_t kept_hook_position(node_write_t *write, const char *ref, json_t **holder)
{
    *holder = NULL;
    if(write->hook_ref[0] && strcmp(write->hook_ref, ref)==0) {
        *holder = write->hook_holder;
        return (json_int_t)write->hook_pos;
    }
    json_t *kept = json_object_get(write->hook_positions, ref);
    if(!kept) {
        return -1;
    }
    *holder = json_array_get(kept, 1);
    return json_integer_value(json_array_get(kept, 0));
}

/***************************************************************************
 *  Put `child_node` in the place `pos` of the hook `hook_name` of
 *  `parent_node`. A take-back links a child again at the END of the hook:
 *  moved to the place it had, the hook is the one it was before the write.
 *  A dict hook keeps its keys in the order they were set, so it is set
 *  again, in its order.
 ***************************************************************************/
PRIVATE void put_child_in_hook_place(
    json_t *parent_node,    // NOT owned
    const char *hook_name,
    json_t *child_node,     // NOT owned
    size_t pos
)
{
    json_t *hook = json_object_get(parent_node, hook_name);
    if(json_is_array(hook)) {
        size_t size = json_array_size(hook);
        size_t cur = size;
        for(size_t i = size; i-- > 0; ) {
            if(json_array_get(hook, i) == child_node) {
                cur = i;
                break;
            }
        }
        if(cur == size || cur == pos || pos >= size) {
            return;     // not in the hook, already in its place, or its place is gone
        }
        json_incref(child_node);
        json_array_remove(hook, cur);
        json_array_insert_new(hook, pos, child_node);
        return;
    }

    if(!json_is_object(hook)) {
        return;
    }
    const char *child_id = json_string_value(json_object_get(child_node, "id"));
    if(!child_id || json_object_get(hook, child_id) != child_node) {
        return;     // not in the hook: another instance of the parent holds it
    }
    json_t *items = json_array();
    size_t cur = 0;
    size_t idx = 0;
    const char *key; json_t *v;
    json_object_foreach(hook, key, v) {
        if(strcmp(key, child_id)==0) {
            cur = idx;
        } else {
            json_array_append_new(items, json_pack("[s,O]", key, v));
        }
        idx++;
    }
    if(cur != pos && pos < idx) {
        json_array_insert_new(items, pos, json_pack("[s,O]", child_id, child_node));
        json_object_clear(hook);
        int i; json_t *item;
        json_array_foreach(items, i, item) {
            json_object_set(
                hook,
                json_string_value(json_array_get(item, 0)),
                json_array_get(item, 1)
            );
        }
    }
    JSON_DECREF(items)
}

/***************************************************************************
 *  Take back the fkey field `col_name` of `node` to `before`, with the
 *  links it makes (see restore_node()): a link made again goes back to
 *  its place in the hook of the parent. Return how many links could not
 *  be taken back (each one logged).
 ***************************************************************************/
PRIVATE int restore_node_fkey(
    hgobj gobj,
    json_t *tranger,
    json_t *node,
    node_write_t *write,
    const char *treedb_name,
    const char *topic_name,
    const char *col_name,
    json_t *before  // NOT owned
)
{
    int failed = 0;
    json_t *now = json_object_get(node, col_name);
    json_t *old_refs = get_fkey_refs(before);
    json_t *new_refs = now? get_fkey_refs(now) : json_array();

    int idx; json_t *jn_ref;
    json_array_foreach(new_refs, idx, jn_ref) {
        if(json_list_str_index(old_refs, json_string_value(jn_ref), FALSE) >= 0) {
            continue;
        }
        if(unlink_child_from_parent_ref(gobj, tranger, node, json_string_value(jn_ref), NULL)<0) {
            failed++;   // Error already logged
        }
    }
    json_array_foreach(old_refs, idx, jn_ref) {
        const char *ref = json_string_value(jn_ref);
        if(json_list_str_index(new_refs, ref, FALSE) >= 0) {
            continue;
        }
        char parent_topic_name[NAME_MAX];
        char parent_id[NAME_MAX];
        char hook_name[NAME_MAX];
        if(!decode_parent_ref(
            ref,
            parent_topic_name, sizeof(parent_topic_name),
            parent_id, sizeof(parent_id),
            hook_name, sizeof(hook_name)
        )) {
            continue;   /*  get_fkey_refs() takes only refs of three parts  */
        }
        json_t *hook_links = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", parent_topic_name, "cols", hook_name, "hook");
        const char *child_field = json_string_value(json_object_get(hook_links, topic_name));
        if(!child_field || strcmp(child_field, col_name)!=0) {
            continue;   /*  a stale ref, not a link: the field below keeps it  */
        }
        json_t *holder;
        json_int_t pos = kept_hook_position(write, ref, &holder);
        json_t *parent_node = holder? holder : treedb_get_node(
            tranger, treedb_name, parent_topic_name, parent_id
        );
        if(!parent_node) {
            continue;   /*  a ref to nothing: the field below keeps it  */
        }
        if(_link_nodes(gobj, tranger, hook_name, parent_node, node, NULL, NULL)<0) {
            failed++;   // Error already logged
        } else if(pos >= 0) {
            put_child_in_hook_place(parent_node, hook_name, node, (size_t)pos);
        }
        if(write->other_holders) {
            failed += put_child_back_in_other_instances(gobj, write, ref, hook_name, node);
        }
    }
    JSON_DECREF(new_refs)
    JSON_DECREF(old_refs)

    if(!json_equal(json_object_get(node, col_name), before)) {
        json_object_set(node, col_name, before);
    }
    return failed;
}

/***************************************************************************
 *  Take back in memory what a write of `node` changed (begin_node_write):
 *  its kept fields, and its kept fkey fields with the links they make. A
 *  ref the write added is unlinked, a ref it removed is linked again, in
 *  the place the node had in the hook of that parent, then the field gets
 *  the very value it had. The primitives are the ones a link and an
 *  unlink use, so the hooks of the parents follow as they follow any link.
 *
 *  A removed ref is linked again only when it WAS a link: its parent is in
 *  memory, and its hook fills this very column. A stale ref -- one whose
 *  hook no longer exists, or fills another column since a schema
 *  re-pointed it -- hung from nothing, and a write removes it from the
 *  field alone (search_and_remove_wrong_up_ref()). It is not linked
 *  again, because that link never existed: it goes back into the field
 *  alone, as a load of the disk leaves it.
 ***************************************************************************/
PRIVATE void restore_node(hgobj gobj, json_t *tranger, json_t *node, node_write_t *write)
{
    json_t *md = json_object_get(node, "__md_treedb__");
    const char *treedb_name = json_string_value(json_object_get(md, "treedb_name"));
    const char *topic_name = json_string_value(json_object_get(md, "topic_name"));
    int failed = 0;

    if(write->fkey_before) {
        failed += restore_node_fkey(
            gobj, tranger, node, write, treedb_name, topic_name, write->fkey_col, write->fkey_before
        );
    }
    const char *col_name; json_t *before;
    json_object_foreach(write->fkeys, col_name, before) {
        failed += restore_node_fkey(
            gobj, tranger, node, write, treedb_name, topic_name, col_name, before
        );
    }

    const char *key; json_t *v;
    json_object_foreach(write->fields, key, v) {
        json_object_set(node, key, v);
    }
    int idx; json_t *jn_key;
    json_array_foreach(write->absent, idx, jn_key) {
        json_object_del(node, json_string_value(jn_key));
    }

    if(failed) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "A write that did not reach the disk could not be taken back whole in memory: the links in memory differ from the disk until the treedb is opened again",
            "treedb_name",  "%s", treedb_name? treedb_name: "",
            "topic_name",   "%s", topic_name? topic_name: "",
            "id",           "%s", kw_get_str(gobj, node, "id", "", 0),
            "failed",       "%d", failed,
            NULL
        );
    }
}

/***************************************************************************
 *  Close a write (begin_node_write) whose outcome is known: release its
 *  events (`tell` or drop them, see release_treedb_events) and what it
 *  kept.
 ***************************************************************************/
PRIVATE void close_node_write(hgobj gobj, json_t *tranger, node_write_t *write, BOOL tell)
{
    release_treedb_events(tranger, &write->events, tell);
    JSON_DECREF(write->fkey_before)
    JSON_DECREF(write->fkeys)
    JSON_DECREF(write->fields)
    JSON_DECREF(write->absent)
    JSON_DECREF(write->hook_holder)
    JSON_DECREF(write->hook_positions)
    JSON_DECREF(write->other_holders)
}

/***************************************************************************
 *  End a write of `node` (begin_node_write). `ok` says whether the write
 *  went well up to here, `save` whether the node is saved now. When it did
 *  not go well, or the save fails, the node goes back to what it was
 *  (restore_node) and the events held back are dropped: nothing happened.
 *  Otherwise they are told, in their order -- the save's own
 *  EV_TREEDB_NODE_UPDATED last.
 *
 *  Return 0, or -1 when the write was taken back (its cause logged).
 ***************************************************************************/
PRIVATE int end_node_write(
    hgobj gobj,
    json_t *tranger,
    json_t *node,   // NOT owned, pure node
    node_write_t *write,
    BOOL ok,
    BOOL save
)
{
    int ret = ok? 0 : -1;
    if(ret == 0 && save) {
        ret = treedb_save_node(tranger, node);  // Error already logged
    }
    if(ret < 0) {
        restore_node(gobj, tranger, node, write);
    }
    close_node_write(gobj, tranger, write, ret == 0);
    return ret;
}

/***************************************************************************
 *  Append `node` to the list `instances`, unless it is there already
 ***************************************************************************/
PRIVATE void append_instance(json_t *instances, json_t *node)
{
    if(!node) {
        return;
    }
    size_t size = json_array_size(instances);
    for(size_t i = 0; i < size; i++) {
        if(json_array_get(instances, i) == node) {
            return;
        }
    }
    json_array_append(instances, node);
}

/***************************************************************************
 *  Every node object memory holds for the key `id` of `topic_name`: the
 *  primary, and each instance of every secondary index, each one once,
 *  with `first` (optional) at the head.
 *
 *  A delete of the key takes them all (tranger2_delete_key() deletes every
 *  record of the key), and each one can hang from a parent or hold
 *  children: a link made at run time lands on the instance it is given.
 *
 *  Return YOURS: a list holding a reference of each one, which keeps them
 *  alive while it lives.
 ***************************************************************************/
PRIVATE json_t *key_instances(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *id,
    json_t *first   // NOT owned, optional
)
{
    json_t *instances = json_array();
    append_instance(instances, first);

    // HACK tranger keys have a maximum length (add_secondary_node())
    char key_[RECORD_KEY_VALUE_MAX];
    snprintf(key_, sizeof(key_), "%s", id);

    json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);
    if(indexx) {
        append_instance(instances, json_object_get(indexx, key_));
    }

    json_t *pkey2s = treedb_topic_pkey2s(tranger, topic_name);
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        json_t *indexy = treedb_get_pkey2_index(tranger, treedb_name, topic_name, pkey2_name);
        const char *key2; json_t *instance;
        json_object_foreach(json_object_get(indexy, key_), key2, instance) {
            append_instance(instances, instance);
        }
    }
    JSON_DECREF(pkey2s)
    return instances;
}

/***************************************************************************
 *  Does an index of its treedb hold `node`: the primary index, or one of
 *  the secondary ones? A node that no index holds was deleted, its key
 *  (treedb_delete_node()) or its instance (treedb_delete_instance()).
 *
 *  It is asked by every save, so the primary index is asked first, by
 *  pointer, reached with plain lookups (the ones treedb_get_id_index()
 *  makes, without formatting and walking a path): it holds the node of
 *  nearly every save. A node that is not the primary is looked for among
 *  the instances of its key.
 ***************************************************************************/
PRIVATE BOOL node_is_indexed(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *id,
    json_t *node    // NOT owned
)
{
    json_t *topic_indexes = json_object_get(
        json_object_get(json_object_get(tranger, "treedbs"), treedb_name),
        topic_name
    );

    // HACK tranger keys have a maximum length (add_primary_node())
    char key_[RECORD_KEY_VALUE_MAX];
    const char *key = id;
    if(strlen(id) >= sizeof(key_)) {
        memcpy(key_, id, sizeof(key_) - 1);     // cut as snprintf() cut it when it was indexed
        key_[sizeof(key_) - 1] = 0;
        key = key_;
    }

    if(json_object_get(json_object_get(topic_indexes, "id"), key) == node) {
        return TRUE;
    }

    BOOL found = FALSE;
    json_t *pkey2s = treedb_topic_pkey2s(tranger, topic_name);
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        const char *key2; json_t *instance;
        json_object_foreach(
                json_object_get(json_object_get(topic_indexes, pkey2_name), key),
                key2, instance) {
            if(instance == node) {
                found = TRUE;
                break;
            }
        }
        if(found) {
            break;
        }
    }
    JSON_DECREF(pkey2s)
    return found;
}

/***************************************************************************
 *  Is `node` in the slot of its own pkey2 values? A pkey2 value names an
 *  INSTANCE, and a save writes the record under the value the node holds
 *  now: changed in place (an update refuses it), the record is a new
 *  instance on disk while memory keeps the node in the slot of the old
 *  value. The value found in another slot of the key that holds the node
 *  (`slot_value`) is the one it had.
 *
 *  A node held in no slot of a pkey2 has moved nowhere: the save re-points
 *  the slot to it, as it always did (the other instances of a topic with
 *  more than one pkey2 share the slots of the values they have in common).
 *  An empty value is not asked, as the save does not index it.
 *
 *  Return TRUE, or FALSE with the pkey2 that moved (logged).
 ***************************************************************************/
PRIVATE BOOL node_in_its_pkey2_slots(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *id,
    json_t *node,   // NOT owned
    json_t *pkey2s  // NOT owned
)
{
    // HACK tranger keys have a maximum length (add_secondary_node())
    char key_[RECORD_KEY_VALUE_MAX];
    snprintf(key_, sizeof(key_), "%s", id);

    int idx; json_t *jn_pkey2_name;
    json_array_foreach(pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        const char *pkey2_value = get_key2_value(tranger, topic_name, pkey2_name, node);
        if(empty_string(pkey2_value)) {
            continue;
        }
        json_t *slots = json_object_get(
            treedb_get_pkey2_index(tranger, treedb_name, topic_name, pkey2_name),
            key_
        );
        if(json_object_get(slots, pkey2_value) == node) {
            continue;
        }
        const char *slot_value; json_t *instance;
        json_object_foreach(slots, slot_value, instance) {
            if(instance != node) {
                continue;
            }
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot save a node whose pkey2 value changed in place: its record would be another instance",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                "pkey2_name",   "%s", pkey2_name,
                "old_value",    "%s", slot_value,
                "new_value",    "%s", pkey2_value,
                NULL
            );
            gobj_log_set_last_message(
                "Cannot save '%s^%s': its %s changed in place from '%s' to '%s', create the instance",
                topic_name, id, pkey2_name, slot_value, pkey2_value
            );
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  How many children the hooks of the `instances` hold, all of them
 *  (count_node_children())
 ***************************************************************************/
PRIVATE size_t count_key_children(
    hgobj gobj,
    json_t *tranger,
    json_t *instances   // NOT owned
)
{
    size_t n = 0;
    int idx; json_t *instance;
    json_array_foreach(instances, idx, instance) {
        n += count_node_children(gobj, tranger, instance);
    }
    return n;
}

/***************************************************************************
 *  Find the hooks that hold `instance` BY POINTER: the hooks of every
 *  instance of every parent its fkeys name. Return how many hold it.
 *
 *  With `taken`, the instance is taken out of each one, and `taken` keeps
 *  [holder, hook, instance, place, ref] of each, to put it back
 *  (put_back_unhooked()). Without it, nothing moves. The fkeys of the
 *  instance do not move: it is going, its key or itself, and no record of
 *  it is written again.
 *
 *  By pointer, never by id: a hook holds ONE object of a child id, and
 *  the one it holds can be another instance of the child, one that stays.
 ***************************************************************************/
PRIVATE size_t unhook_instance(
    hgobj gobj,
    json_t *tranger,
    json_t *instance,   // NOT owned
    json_t *taken       // NOT owned, optional
)
{
    size_t n = 0;
    const char *treedb_name = node_md_str(instance, "treedb_name");
    const char *id = json_string_value(json_object_get(instance, "id"));
    if(!treedb_name || !id) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot look for the parents of a node without treedb_name or id",
            NULL
        );
        return 0;
    }

    json_t *refs = get_node_up_refs(gobj, tranger, instance);
    int idx; json_t *jn_ref;
    json_array_foreach(refs, idx, jn_ref) {
        const char *ref = json_string_value(jn_ref);
        char parent_topic_name[NAME_MAX];
        char parent_id[NAME_MAX];
        char hook_name[NAME_MAX];
        if(!decode_parent_ref(
            ref,
            parent_topic_name, sizeof(parent_topic_name),
            parent_id, sizeof(parent_id),
            hook_name, sizeof(hook_name)
        )) {
            continue;   /*  get_fkey_refs() takes only refs of three parts  */
        }

        json_t *holders = key_instances(tranger, treedb_name, parent_topic_name, parent_id, NULL);
        int idx2; json_t *holder;
        json_array_foreach(holders, idx2, holder) {
            json_t *hook_data = json_object_get(holder, hook_name);
            size_t pos = 0;
            BOOL found = FALSE;
            if(json_is_array(hook_data)) {
                size_t size = json_array_size(hook_data);
                for(size_t i = 0; i < size; i++) {
                    if(json_array_get(hook_data, i) == instance) {
                        pos = i;
                        found = TRUE;
                        break;
                    }
                }
            } else if(json_is_object(hook_data) && json_object_get(hook_data, id) == instance) {
                const char *key; json_t *v;
                json_object_foreach(hook_data, key, v) {
                    if(strcmp(key, id)==0) {
                        break;
                    }
                    pos++;
                }
                found = TRUE;
            }
            if(!found) {
                continue;
            }
            n++;
            if(!taken) {
                continue;
            }
            json_array_append_new(taken,
                json_pack("[O, s, O, I, s]",
                    holder, hook_name, instance, (json_int_t)pos, ref
                )
            );
            if(json_is_array(hook_data)) {
                json_array_remove(hook_data, pos);
            } else {
                json_object_del(hook_data, id);
            }
        }
        JSON_DECREF(holders)
    }
    JSON_DECREF(refs)
    return n;
}

/***************************************************************************
 *  Put back what unhook_instance() took out of the hooks (`taken`), each
 *  instance in its place, the last one taken out first. Return how many
 *  could not be put back (each one logged).
 ***************************************************************************/
PRIVATE int put_back_unhooked(
    hgobj gobj,
    json_t *taken   // NOT owned
)
{
    int failed = 0;
    for(size_t i = json_array_size(taken); i-- > 0; ) {
        json_t *kept = json_array_get(taken, i);
        json_t *holder = json_array_get(kept, 0);
        const char *hook_name = json_string_value(json_array_get(kept, 1));
        json_t *instance = json_array_get(kept, 2);
        size_t pos = (size_t)json_integer_value(json_array_get(kept, 3));
        const char *id = json_string_value(json_object_get(instance, "id"));

        json_t *hook_data = json_object_get(holder, hook_name);
        if(json_is_array(hook_data)) {
            size_t size = json_array_size(hook_data);
            json_array_insert(hook_data, pos < size? pos : size, instance);
        } else if(json_is_object(hook_data) && id && !json_object_get(hook_data, id)) {
            json_object_set(hook_data, id, instance);
            put_child_in_hook_place(holder, hook_name, instance, pos);
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot put an instance back into the hook of a parent: its slot holds another node",
                "parent_ref",   "%s", json_string_value(json_array_get(kept, 4)),
                "id",           "%s", id? id : "",
                NULL
            );
            failed++;
        }
    }
    return failed;
}

/***************************************************************************
 *  `primary` takes the places a deleted instance of its key left in the
 *  hooks of its parents (`taken`, see unhook_instance()), when its own
 *  fkey names that parent through that hook. A hook holds one object per
 *  child id, so the primary was kept out of a hook that held the instance;
 *  a reload hangs it there. A hook that holds the child already, by any
 *  object, is left as it is.
 ***************************************************************************/
PRIVATE void put_primary_in_places(
    hgobj gobj,
    json_t *tranger,
    json_t *primary,    // NOT owned
    json_t *taken       // NOT owned
)
{
    if(json_array_size(taken) == 0) {
        return;
    }
    const char *treedb_name = node_md_str(primary, "treedb_name");
    const char *topic_name = node_md_str(primary, "topic_name");
    const char *id = json_string_value(json_object_get(primary, "id"));
    json_t *refs = get_node_up_refs(gobj, tranger, primary);

    int idx; json_t *kept;
    json_array_foreach(taken, idx, kept) {
        const char *ref = json_string_value(json_array_get(kept, 4));
        if(json_list_str_index(refs, ref, FALSE) < 0) {
            continue;
        }
        json_t *holder = json_array_get(kept, 0);
        const char *hook_name = json_string_value(json_array_get(kept, 1));
        size_t pos = (size_t)json_integer_value(json_array_get(kept, 3));
        if(parent_hook_holds_child(gobj, holder, hook_name, primary, id)) {
            continue;
        }
        json_t *hook_data = json_object_get(holder, hook_name);
        if(json_is_array(hook_data)) {
            size_t size = json_array_size(hook_data);
            json_array_insert(hook_data, pos < size? pos : size, primary);
        } else if(json_is_object(hook_data) &&
                dict_hook_takes_child(tranger, treedb_name, hook_data, topic_name, id, primary)) {
            json_object_set(hook_data, id, primary);
            put_child_in_hook_place(holder, hook_name, primary, pos);
        }
    }
    JSON_DECREF(refs)
}

/***************************************************************************
 *  The children the hooks of `instance` hold go to the hooks of `primary`,
 *  the primary of its key, in memory. Their fkeys name the key, never one
 *  of its instances, so a reload hangs them from the primary. The instance
 *  is going (treedb_delete_instance()): left in its hooks, they hung from
 *  no visible parent until a reload, and a delete of the key did not see
 *  them (7.25.4). A child that the primary holds already, or whose fkey
 *  does not name the key through that hook, stays where it is: a reload
 *  would not hang it there either.
 ***************************************************************************/
PRIVATE void hand_children_to_primary(
    hgobj gobj,
    json_t *tranger,
    json_t *instance,   // NOT owned
    json_t *primary     // NOT owned
)
{
    const char *treedb_name = node_md_str(instance, "treedb_name");
    const char *topic_name = node_md_str(instance, "topic_name");
    const char *id = json_string_value(json_object_get(instance, "id"));
    if(!treedb_name || !topic_name || !id) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot hand the children of a node without treedb_name, topic_name or id",
            NULL
        );
        return;
    }

    json_t *hooks = treedb_get_topic_hooks(tranger, treedb_name, topic_name);
    int idx; json_t *jn_hook;
    json_array_foreach(hooks, idx, jn_hook) {
        const char *hook_name = json_string_value(jn_hook);
        json_t *children = get_hook_list(gobj, json_object_get(instance, hook_name));
        json_t *primary_hook = json_object_get(primary, hook_name);
        json_t *hook_links = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", topic_name, "cols", hook_name, "hook");
        char pref[TREEDB_REF_MAX];
        if(json_array_size(children) == 0 ||
                build_ref(gobj, pref, sizeof(pref), topic_name, id, hook_name)<0) {
            JSON_DECREF(children)
            continue;   // nothing to hand, or Error already logged
        }

        int idx2; json_t *child;
        json_array_foreach(children, idx2, child) {
            const char *child_topic_name = node_md_str(child, "topic_name");
            const char *child_id = json_string_value(json_object_get(child, "id"));
            const char *child_field = child_topic_name?
                json_string_value(json_object_get(hook_links, child_topic_name)) : NULL;
            if(!child_id || !child_field ||
                    !child_data_names_parent(json_object_get(child, child_field), pref)) {
                continue;
            }
            if(json_is_array(primary_hook)) {
                if(!child_in_hook_array(gobj, primary_hook, child, NULL, child_id, FALSE)) {
                    json_array_append(primary_hook, child);
                }
            } else if(json_is_object(primary_hook)) {
                if(dict_hook_slot_taken(primary_hook, child_topic_name, child_id)) {
                    gobj_log_error(gobj, 0,
                        "function",             "%s", __FUNCTION__,
                        "msgset",               "%s", MSGSET_TREEDB,
                        "msg",                  "%s", "A dict hook holds a node of another topic with this id: the child of a deleted instance is not handed to the primary",
                        "treedb_name",          "%s", treedb_name,
                        "parent_topic_name",    "%s", topic_name,
                        "parent_id",            "%s", id,
                        "hook_name",            "%s", hook_name,
                        "child_topic_name",     "%s", child_topic_name,
                        "child_id",             "%s", child_id,
                        NULL
                    );
                } else if(dict_hook_takes_child(
                        tranger, treedb_name, primary_hook,
                        child_topic_name, child_id, child)) {
                    json_object_set(primary_hook, child_id, child);
                }
            }
        }
        JSON_DECREF(children)
    }
    JSON_DECREF(hooks)
}

/***************************************************************************
 *  Direct saving to tranger.
 *
 *  The record is written UNTAGGED (0), whether a snap is activated or
 *  not. A record takes a snap's tag exactly once, from treedb_shoot_snap()
 *  (in place, or on a clone when an earlier snap already tagged it), and
 *  never from a save:
 *    - inheriting the tag the node carries in memory wrote the save INTO
 *      that snap, so the latest snap followed every later update and froze
 *      nothing until the next one was shot;
 *    - taking the tag of the ACTIVATED snap wrote it into the photo being
 *      looked at: a binary installed while a snap was active became part
 *      of that snap, which then held two records of the key.
 *  With a snap active, the primary index is loaded from the records the
 *  snap tagged, so a write made meanwhile shows in it again only after the
 *  snap is deactivated.
 ***************************************************************************/
PUBLIC int treedb_save_node(
    json_t *tranger,
    json_t *node    // NOT owned, WARNING be care, must be a pure node.
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!node_is_pure(node)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        return -1;
    }

    /*-------------------------------*
     *      Get node info
     *-------------------------------*/
    const char *treedb_name = node_md_str(node, "treedb_name");
    const char *topic_name = node_md_str(node, "topic_name");

    /*-------------------------------*
     *  Its key is gone: a record written now brings it back from the disk
     *-------------------------------*/
    if(node_is_being_deleted(node)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot save a node that is being deleted",
            "treedb_name",  "%s", treedb_name? treedb_name: "",
            "topic_name",   "%s", topic_name? topic_name: "",
            "id",           "%s", kw_get_str(gobj, node, "id", "", 0),
            NULL
        );
        return -1;
    }

    /*-------------------------------*
     *  No index holds it: it was deleted, its key or its instance, and a
     *  record written now brings it back from the disk. Whatever kept the
     *  pointer -- a hook, a caller -- this is the one place every write
     *  goes through.
     *-------------------------------*/
    const char *node_id = kw_get_str(gobj, node, "id", "", 0);
    if(!node_is_indexed(tranger, treedb_name, topic_name, node_id, node)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot save a node that no index holds: its record would bring back what was deleted",
            "treedb_name",  "%s", treedb_name? treedb_name: "",
            "topic_name",   "%s", topic_name? topic_name: "",
            "id",           "%s", node_id,
            NULL
        );
        gobj_log_set_last_message("%s", "Cannot save a node that no index holds");
        return -1;
    }

    /*-------------------------------*
     *  A pkey2 value changed in place: the record would be a new instance
     *  on disk, while memory keeps the node in the slot of the old one.
     *  Asked only of a topic with pkey2s.
     *-------------------------------*/
    json_t *pkey2s = treedb_topic_pkey2s(tranger, topic_name);
    if(json_array_size(pkey2s) > 0 &&
            !node_in_its_pkey2_slots(gobj, tranger, treedb_name, topic_name, node_id, node, pkey2s)) {
        // Error already logged
        JSON_DECREF(pkey2s)
        return -1;
    }

    /*-------------------------------------*
     *  Write to tranger (save, updating)
     *  Untagged, snap active or not (see above).
     *-------------------------------------*/
    if(append_node_record(gobj, tranger, topic_name, node, 0)<0) {
        // Error already logged
        JSON_DECREF(pkey2s)
        return -1;
    }

    /*------------------------------------------------------------------*
     *  Keep the pkey2 secondary indexes in sync with this node.
     *
     *  The load callbacks (load_pkey2_callback) only populate the secondary
     *  indexes while loading from disk (sf_loading_from_disk). At runtime a
     *  create/update mutates the primary node object in place, but the
     *  secondary index kept a SEPARATE stale object, so treedb_list_instances()
     *  returned the old content (e.g. agent list-binaries showing the previous
     *  binary after update-binary). Re-point every pkey2 slot of this node at
     *  the node itself, so the secondary index shares the primary object and
     *  reflects this save. No-op for topics without pkey2s.
     *------------------------------------------------------------------*/
    /*
     *  Never the slot the PRIMARY holds: with more than one pkey2, an
     *  instance shares with the primary the slots of the values they have
     *  in common, and a save of the instance moved one of them to it -- a
     *  lookup of the primary's own value answered another object, and a
     *  delete-instance through it tombstoned the rows of the primary (up to
     *  7.25.4). A reload puts the primary there too (load_pkey2_callback()).
     */
    json_t *primary = NULL;
    BOOL primary_known = FALSE;
    int idx_pkey2; json_t *jn_pkey2_name;
    json_array_foreach(pkey2s, idx_pkey2, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }
        const char *pkey2_value = get_key2_value(tranger, topic_name, pkey2_name, node);
        if(empty_string(pkey2_value)) {
            continue;
        }
        json_t *indexy = treedb_get_pkey2_index(tranger, treedb_name, topic_name, pkey2_name);
        if(indexy) {
            json_t *current = exist_secondary_node(indexy, node_id, pkey2_value);
            if(current && current != node) {
                if(!primary_known) {
                    primary = exist_primary_node(
                        treedb_get_id_index(tranger, treedb_name, topic_name), node_id
                    );
                    primary_known = TRUE;
                }
                if(current == primary) {
                    continue;
                }
            }
            add_secondary_node(indexy, node_id, pkey2_value, node); // re-point to node
        }
    }
    JSON_DECREF(pkey2s)

    /*----------------------------------*
     *  Inform user in real time (or when an open write lands, see
     *  publish_treedb_event)
     *----------------------------------*/
    publish_treedb_event(
        gobj,
        tranger,
        treedb_name,
        topic_name,
        EV_TREEDB_NODE_UPDATED,
        json_incref(node)
    );

    /*-------------------------------*
     *  Trace
     *-------------------------------*/
    if(treedb_trace) {
        gobj_trace_json(gobj, node, "treedb_save_node: Ok");
    }

    return 0;
}

/***************************************************************************
    Mark/unmark a node as immutable (cannot be deleted).
    Rides the md2 system_flag (sf_immutable_record), not a data column;
    rewrites the node's current primary record in place (no new record).
    Master-only path (tranger2_set_system_flag refuses on a non-master).
 ***************************************************************************/
PUBLIC int treedb_set_node_immutable(
    json_t *tranger,
    json_t *node,   // NOT owned, pure node
    BOOL set
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        return -1;
    }

    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);
    const char *id = kw_get_str(gobj, node, "id", "", 0);
    json_t *__md_treedb__ = json_object_get(node, "__md_treedb__");
    uint64_t __t__ = (uint64_t)kw_get_int(gobj, __md_treedb__, "t", 0, 0);
    uint64_t i_rowid = (uint64_t)kw_get_int(gobj, __md_treedb__, "i_rowid", 0, 0);

    if(tranger2_set_system_flag(
        tranger,
        topic_name,
        id,
        __t__,
        i_rowid,
        sf_immutable_record,
        set
    )<0) {
        // Error already logged
        return -1;
    }

    /*
     *  Keep the in-memory metadata coherent with the disk
     */
    json_object_set_new(__md_treedb__, "immutable", set? json_true(): json_false());

    return 0;
}

/***************************************************************************
 *  What an update of `node` with the fields of `kw` does before anything
 *  moves: the checks (a pure node, a master for a write that saves), the
 *  bytes of the 'file' columns stored, and every field normalized and
 *  checked against the schema.
 *
 *  Return the fields to set, YOURS, or NULL (error logged). With
 *  `with_fields` FALSE, no field is looked at and the dict is empty.
 ***************************************************************************/
PRIVATE json_t *prepare_node_update(
    hgobj gobj,
    json_t *tranger,
    json_t *node,   // NOT owned, pure node
    json_t *kw,     // NOT owned, modified (the 'file' columns)
    BOOL save,
    BOOL with_fields
)
{
    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        return NULL;
    }

    /*-------------------------------*
     *      Get node info
     *-------------------------------*/
    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);

    /*-------------------------------*
     *  A save on a replica is refused by the append, and the node in
     *  memory took the update all the same while the answer was the node:
     *  a write that "worked" until the next reload (up to 7.25.3).
     *  Refused BEFORE anything moves: below, the bytes
     *  of a `file` column go into the master's store and its links move in
     *  memory. A memory-only update (save FALSE) is a replica's business,
     *  and goes on.
     *-------------------------------*/
    if(save && !kw_get_bool(gobj, tranger, "master", 0, KW_REQUIRED)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot update node, NO master",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        gobj_log_set_last_message("Cannot update node in '%s', NO master", topic_name);
        return NULL;
    }

    /*-------------------------------*
     *  Its id and pkey2 values, as the
     *  create asks them: refused before
     *  anything is stored
     *-------------------------------*/
    if(with_fields && refuse_node_name_with_nul(gobj, tranger, treedb_name, topic_name, kw) < 0) {
        return NULL;    // Error already logged
    }

    /*-------------------------------*
     *  The bytes of the 'file' columns: stored BEFORE the write opens.
     *  Storing them may write an asset node, a write of its own: it is on
     *  disk, and told, whatever this write does after.
     *-------------------------------*/
    if(treedb_store_files(tranger, treedb_name, topic_name, kw)<0) {
        return NULL;    // Error already logged
    }

    if(!with_fields) {
        return json_object();
    }

    /*-------------------------------*
     *  Update fields
     *-------------------------------*/
    topic_cols_t *tc = topic_cols_get(tranger, topic_name);
    if(!tc) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return NULL;
    }

    /*
     *  HACK Normalize every incoming field BEFORE touching the node. An
     *  update used to store whatever it was handed — no type, no enum, no
     *  notnull — so a column could hold what its own schema forbids, and
     *  applying field by field would leave a half-updated node behind on
     *  the first refusal.
     */
    json_t *updates = json_object();
    int ret = 0;

    for(size_t i=0; i<tc->n; i++) {
        const topic_col_t *c = &tc->col[i];
        const char *col_name = c->name;
        json_t *col = c->col;
        BOOL is_fkey = (c->flags & COLF_FKEY)?TRUE:FALSE;
        BOOL is_hook = (c->flags & COLF_HOOK)?TRUE:FALSE;
        if(!(is_fkey || is_hook)) {
            json_t *new_value = kw_get_dict_value(gobj, kw, col_name, 0, 0);
            /*
             *  A replica (save FALSE) takes the record as the disk has it
             */
            if(save && new_value && is_value_left_out(c->flags, new_value)) {
                new_value = NULL;
            }
            /*
             *  A `now` column is stamped by the clock, not by the caller:
             *  normalize_node_field_value() ignores the value it is handed.
             *  So EVERY write stamps it, although no kw ever carries it --
             *  `writable` or not, persistent or volatile. 7.24.0 stamped only
             *  a `writable` one, and every "Update Time" of the projects,
             *  declared ['persistent','time','now'], stayed frozen at the
             *  create. The instant a thing was
             *  BORN is a `time` column without `now` (`__assets__.t`): a
             *  create with no value gives it the clock, and an update does
             *  not touch it. An epoch is an integer: a `now` of another type
             *  is not stamped (it would be written as "").
             */
            BOOL stamp_now = ((c->flags & COLF_NOW) &&
                strcmp(c->type? c->type : kw_get_str(gobj, col, "type", "", 0), "integer")==0)?TRUE:FALSE;
            if(new_value || stamp_now) {
                if(normalize_node_field_value(
                    topic_name,
                    col_name,
                    col,
                    c->type,
                    &c->flags,
                    updates,
                    new_value
                )<0) {
                    ret = -1;   // Error already logged
                }
            }
        }
    }

    topic_cols_put(tc);

    /*
     *  A pkey2 value names an INSTANCE, so an update cannot change it. On
     *  disk the new value is a new instance beside the old one, while in
     *  memory both slots went on holding this node: listed twice with the
     *  new content, and a delete of the OLD instance tombstoned the rows of
     *  the new one. A new instance is a create.
     */
    if(ret == 0) {
        json_t *pkey2s = treedb_topic_pkey2s(tranger, topic_name);
        int idx_pkey2; json_t *jn_pkey2_name;
        json_array_foreach(pkey2s, idx_pkey2, jn_pkey2_name) {
            const char *pkey2_name = json_string_value(jn_pkey2_name);
            if(empty_string(pkey2_name)) {
                continue;
            }
            json_t *new_value = json_object_get(updates, pkey2_name);
            if(new_value && !json_equal(new_value, json_object_get(node, pkey2_name))) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "An update cannot change a pkey2 value, create the instance",
                    "topic_name",   "%s", topic_name,
                    "id",           "%s", kw_get_str(gobj, node, "id", "", 0),
                    "pkey2_name",   "%s", pkey2_name,
                    "old_value",    "%j", json_object_get(node, pkey2_name),
                    "new_value",    "%j", new_value,
                    NULL
                );
                ret = -1;
                break;
            }
        }
        JSON_DECREF(pkey2s)
    }

    if(ret == 0 && save) {
        /*  What reaches an append; a memory-only update follows a write made  */
        ret = refuse_tkey_time_past_max(
            gobj, tranger, treedb_name, topic_name, kw_get_str(gobj, node, "id", "", 0), updates
        );  // Error already logged
    }

    /*
     *  Only the system schema has rules on what a write stores, and only
     *  it pays for the copy they are asked on: a deep copy of a node takes
     *  every child its hooks hold.
     */
    if(ret == 0 && strcmp(treedb_name, TREEDB_SYSTEM_SCHEMA_NAME)==0) {
        json_t *candidate = json_deep_copy(node);
        json_object_update(candidate, updates);
        ret = check_system_schema_write(tranger, treedb_name, topic_name, candidate, node);
        JSON_DECREF(candidate)
    }

    if(ret < 0) {
        // Error already logged
        JSON_DECREF(updates)
        return NULL;
    }

    return updates;
}

/***************************************************************************
    Update the existing current node with fields of kw
    HACK fkeys and hook fields are not updated!
    A pkey2 value names an instance: a kw that changes it is refused.
    So is a kw with an fkey ref holding a NUL: the 'file' columns are linked.
    A save that fails takes the update back in memory, the links of the
    'file' columns included, and tells no event (see begin_node_write).
 ***************************************************************************/
PUBLIC json_t *treedb_update_node( // WARNING Return is NOT YOURS, pure node
    json_t *tranger,
    json_t *node,   // NOT owned, WARNING be care, must be a pure node.
    json_t *kw,     // owned
    BOOL save
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(refuse_fkey_ref_with_nul(gobj, tranger,
            kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0),
            kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0),
            kw) < 0) {
        JSON_DECREF(kw)
        return 0;   // Error already logged
    }

    json_t *updates = prepare_node_update(gobj, tranger, node, kw, save, TRUE);
    if(!updates) {
        // Error already logged
        JSON_DECREF(kw)
        return 0;
    }

    /*-------------------------------*
     *  The links of the 'file' columns
     *
     *  The loop above skips every fkey, and that is right for a link a
     *  person edits by linking. A `file` column is edited by handing over
     *  a file, and the link is part of the hand-over: left to `autolink`,
     *  an update without it stored the bytes and the index node, answered
     *  success, and left the column as it was -- an orphan asset and a
     *  device with no photo. So the write path links them ITSELF here.
     *-------------------------------*/
    node_write_t write;
    begin_node_write(gobj, tranger, node, &write);
    keep_node_fkeys(gobj, tranger, &write, node, kw);
    BOOL moved = FALSE;
    if(link_file_columns(gobj, tranger, node, kw, FALSE, &moved, &write)<0) {
        // Error already logged
        end_node_write(gobj, tranger, node, &write, FALSE, FALSE);
        JSON_DECREF(updates)
        JSON_DECREF(kw)
        return 0;
    }

    keep_node_fields(&write, node, updates);
    json_object_update(node, updates);
    JSON_DECREF(updates)

    /*-------------------------------*
     *  Write to tranger. A refused append is a refused update: the
     *  answer used to be the node, whatever the save said. And the node
     *  in memory goes back to what it was, its links included: it took
     *  the update before the save, and kept it when the save failed --
     *  a value the disk never held, answered until the next load, and a
     *  retry of the same update that found nothing to write.
     *-------------------------------*/
    if(end_node_write(gobj, tranger, node, &write, TRUE, save)<0) {
        // Error already logged
        JSON_DECREF(kw)
        return 0;
    }

    JSON_DECREF(kw)
    return node;
}

/***************************************************************************
 *  A child a forced delete unlinks (delete_node()): the hook it hangs
 *  from, and the write of its unlink.
 ***************************************************************************/
typedef struct child_unlink_s {
    const char *hook;   // NOT owned: a name of the hook list the delete holds
    json_t *parent;     // NOT owned: the instance of the node whose hook holds the
                        // child (the list of instances the delete holds keeps it)
    json_t *child;      // owned: one reference, released with the array
    BOOL stays;         // a refused delete could not put it back: its unlink stays
    node_write_t write;
} child_unlink_t;

/***************************************************************************
 *  Tell the events of the unlink of `child` from `parent` through `hook`,
 *  and of the save of the child: the ones _unlink_nodes() and
 *  treedb_save_node() publish. A forced delete MUTES them while it unlinks
 *  its children, and tells them from here: holding two events per child
 *  until the delete lands kept hundreds of json alive, and that was most
 *  of what a forced delete cost over 7.25.4.
 *
 *  `now` TRUE calls the callback, as the release of a hold does (the
 *  caller has opened the hold it owns); FALSE publishes them (held when a
 *  write is open around). Return FALSE when a callback closed the treedb.
 ***************************************************************************/
PRIVATE BOOL tell_child_unlink(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    json_t *parent,     // NOT owned
    const char *hook,
    json_t *child,      // NOT owned
    BOOL now
)
{
    const char *parent_topic_name = node_md_str(parent, "topic_name");
    const char *child_topic_name = node_md_str(child, "topic_name");
    const char *operation;
    json_t *kw = unlink_event(gobj, tranger, treedb_name, hook, parent, child, &operation);
    if(!now) {
        publish_treedb_event(gobj, tranger, treedb_name, parent_topic_name, operation, kw);
        publish_treedb_event(
            gobj, tranger, treedb_name, child_topic_name, EV_TREEDB_NODE_UPDATED, json_incref(child)
        );
        return TRUE;
    }

    json_t *treedb = get_treedb(tranger, treedb_name);
    treedb_callback_t treedb_callback = (treedb_callback_t)(uintptr_t)json_integer_value(
        json_object_get(treedb, "__treedb_callback__")
    );
    if(!treedb_callback) {
        JSON_DECREF(kw)
        return TRUE;
    }
    void *user_data = (void *)(uintptr_t)json_integer_value(
        json_object_get(treedb, "__treedb_callback_user_data__")
    );
    run_treedb_callback(treedb_callback, user_data, tranger, treedb_name, parent_topic_name, operation, kw);
    if(get_treedb(tranger, treedb_name) != treedb) {
        return FALSE;   // a callback closed the treedb: nobody left to tell
    }
    run_treedb_callback(treedb_callback,
        user_data, tranger, treedb_name, child_topic_name, EV_TREEDB_NODE_UPDATED, json_incref(child)
    );
    return (get_treedb(tranger, treedb_name) == treedb)? TRUE : FALSE;
}

/***************************************************************************
 *  Put back what a refused delete of `node` changed in its children: each
 *  child it had unlinked and saved (`unlinked[i]`, its hook, the child and
 *  the write of its unlink) goes back in memory to what it was
 *  (restore_node), and is saved again -- in the reverse order, so every
 *  child goes back to its place in the hooks. A child that cannot be saved
 *  again stays unlinked, in memory as on disk, and is named in the log. Its
 *  unlink stays, so its events are told: they are returned (YOURS, or
 *  NULL), to be told once the events of the delete are dropped
 *  (tell_taken_events()).
 ***************************************************************************/
PRIVATE json_t *put_back_children(
    hgobj gobj,
    json_t *tranger,
    json_t *node,       // NOT owned, the parent
    child_unlink_t *unlinked,
    size_t n_unlinked
)
{
    json_t *stay = NULL;
    for(size_t i = n_unlinked; i-- > 0; ) {
        const char *hook = unlinked[i].hook;
        json_t *child = unlinked[i].child;
        node_write_t *write = &unlinked[i].write;

        node_write_t undo;
        begin_node_write(gobj, tranger, child, &undo);
        if(write->fkey_before) {
            keep_node_fkey(&undo, child, write->fkey_col);
        }
        restore_node(gobj, tranger, child, write);
        if(end_node_write(gobj, tranger, child, &undo, TRUE, TRUE)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "A refused delete cannot put back a child it had unlinked: the child stays unlinked, in memory as on disk",
                "topic_name",   "%s", kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0),
                "id",           "%s", kw_get_str(gobj, node, "id", "", 0),
                "hook",         "%s", hook,
                "child_topic",  "%s", kw_get_str(gobj, child, "__md_treedb__`topic_name", "", 0),
                "child_id",     "%s", kw_get_str(gobj, child, "id", "", 0),
                NULL
            );
            unlinked[i].stays = TRUE;
            json_t *events = take_held_events(&write->events);
            if(events) {
                if(!stay) {
                    stay = json_array();
                }
                for(size_t k = json_array_size(events); k-- > 0; ) {
                    json_array_insert(stay, 0, json_array_get(events, k));
                }
                JSON_DECREF(events)
            }
        }
        close_node_write(gobj, tranger, write, FALSE);
    }
    return stay;
}

/***************************************************************************
 *  Release the array of the children a forced delete unlinks, and the
 *  reference it holds of each one
 ***************************************************************************/
PRIVATE void free_child_unlinks(child_unlink_t *unlinked, size_t n_children)
{
    for(size_t i = 0; i < n_children; i++) {
        JSON_DECREF(unlinked[i].child)
    }
    GBMEM_FREE(unlinked)
}

/***************************************************************************
 *  The instance of the key of `node` that wrote the newest record of the
 *  key, of the ones memory holds: the highest g_rowid (the rowid of the
 *  KEY, every instance counts in it). A reload takes that record for the
 *  primary, and it is not always the primary in memory: a new instance of
 *  a key becomes its primary at the next reload, not at its create.
 *  Return NOT YOURS, or NULL when the topic has no pkey2s (one instance
 *  per key, nothing to choose).
 ***************************************************************************/
PRIVATE json_t *newest_instance_of_key(json_t *tranger, json_t *node)
{
    const char *treedb_name = node_md_str(node, "treedb_name");
    const char *topic_name = node_md_str(node, "topic_name");
    const char *id = json_string_value(json_object_get(node, "id"));
    if(!treedb_name || !topic_name || !id) {
        return NULL;    // not a pure node: its save refuses it, logged
    }
    json_t *topic_desc = json_object_get(json_object_get(tranger, "topics"), topic_name);
    if(json_array_size(json_object_get(topic_desc, "pkey2s")) == 0) {
        return NULL;
    }

    json_t *newest = NULL;
    json_int_t newest_rowid = -1;
    json_t *instances = key_instances(tranger, treedb_name, topic_name, id, node);
    int idx; json_t *instance;
    json_array_foreach(instances, idx, instance) {
        json_int_t g_rowid = json_integer_value(
            json_object_get(json_object_get(instance, "__md_treedb__"), "g_rowid")
        );
        if(g_rowid > newest_rowid) {
            newest_rowid = g_rowid;
            newest = instance;
        }
    }
    JSON_DECREF(instances)
    return newest;  // the indexes hold it
}

/***************************************************************************
 *  NEWEST: a write that saves instances of a key it was not asked to write
 *  -- the unrefs of an unlink or of a forced delete, the children a forced
 *  delete unlinks, the saves that take them back -- leaves the newest
 *  record of that key on the instance that wrote it before. A reload takes
 *  the newest record for the primary: an instance saved last by such a
 *  write would be the primary at the next open, and the primary would lose
 *  its links (7.25.4 saved the children of a forced delete in hook order,
 *  so a new instance lost to the child unlinked last).
 *
 *  remember_newest() notes, once per key and before the first save of
 *  the write, which instance that is; save_newest_again() writes its
 *  record again, last, when another instance of its key wrote a newer
 *  one since. `newest` is {topic_name: {id: instance}}.
 *
 *  With a snap active the newest record of a key may be one memory does
 *  not hold (written after the shot): the instance kept is then the
 *  newest of the ones loaded, as any write from inside a snap descends
 *  from the photo.
 ***************************************************************************/
PRIVATE void remember_newest(json_t *tranger, json_t *newest, json_t *instance)
{
    const char *topic_name = node_md_str(instance, "topic_name");
    const char *id = json_string_value(json_object_get(instance, "id"));
    if(!topic_name || !id) {
        return;     // not a pure node: its save refuses it, logged
    }
    json_t *ids = json_object_get(newest, topic_name);
    if(json_object_get(ids, id)) {
        return;     // noted by the first save of the key
    }
    json_t *n = newest_instance_of_key(tranger, instance);
    if(!n) {
        return;     // one instance per key: its save leaves it the newest
    }
    if(!ids) {
        ids = json_object();
        json_object_set_new(newest, topic_name, ids);
    }
    json_object_set(ids, id, n);
}

/***************************************************************************
 *  Write again the record of each instance remember_newest() noted, when
 *  another instance of its key wrote a newer one since. The record is the
 *  same, untagged, and no event is told: nothing of the node changes, only
 *  which record of its key is the newest. Return -1 when one of them
 *  cannot be written (logged), 0 otherwise.
 ***************************************************************************/
PRIVATE int save_newest_again(hgobj gobj, json_t *tranger, json_t *newest)
{
    int ret = 0;
    const char *topic_name; json_t *ids;
    json_object_foreach(newest, topic_name, ids) {
        const char *id; json_t *instance;
        json_object_foreach(ids, id, instance) {
            if(newest_instance_of_key(tranger, instance) == instance) {
                continue;
            }
            /*
             *  An instance no index holds went with its key, or on its own
             *  (a forced delete of a parent that its own key hangs from):
             *  there is no newest record of it to keep
             */
            if(node_is_being_deleted(instance) ||
                    !node_is_indexed(
                        tranger, node_md_str(instance, "treedb_name"), topic_name, id, instance
                    )) {
                continue;
            }
            if(append_node_record(gobj, tranger, topic_name, instance, 0)<0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Cannot write again the newest record of a key: at the next open another instance of it is the primary",
                    "topic_name",   "%s", topic_name,
                    "id",           "%s", id,
                    NULL
                );
                ret = -1;
            }
        }
    }
    return ret;
}

/***************************************************************************
 *  UNREF: an instance of a child whose fkey column stops naming a parent
 *  that no longer holds it -- its sibling was unlinked from that parent
 *  (treedb_unlink_nodes()), or the parent is deleted (delete_node()).
 *
 *  A child's fkey names the parent's KEY, and an instance inherits the
 *  fkeys of the primary at its create, while a hook takes one object of a
 *  child id: so the other instances of a child name the parent too, and
 *  no hook holds them. Left as they were, an unlink of the child undid
 *  nothing for them -- a reload hung the child from that parent again as
 *  soon as one of them was the newest record of its key -- and a delete
 *  of the parent left them naming a node that is gone, the next save of
 *  one of them writing the dangling ref (up to 7.25.4). The delete without
 *  `force` did not even see them.
 *
 *  Each unref is kept in `unrefs` as
 *      [instance, col_name, value before, holders, saved, ref, hook_name]
 *  `holders` are the hooks of the instances of the parent the instance
 *  was taken out of ([[ref, holder, place]], see drop_child_from_holder()),
 *  or null. save_unrefs() saves them; take_back_unrefs() puts them back.
 ***************************************************************************/
PRIVATE void unref_instance(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *parent_topic_name,
    const char *parent_id,
    const char *hook_name,
    const char *pref,
    json_t *instance,       // NOT owned
    const char *col_name,
    json_t *unrefs          // NOT owned, the unref is appended
)
{
    json_t *value = json_object_get(instance, col_name);
    const char *child_id = json_string_value(json_object_get(instance, "id"));
    if(!value || !child_id || !child_data_names_parent(value, pref)) {
        return;     // it does not name the parent: nothing to undo
    }
    json_t *before = (json_is_array(value) || json_is_object(value))?
        json_copy(value) : json_incref(value);

    node_write_t taken;
    init_node_write(&taken);
    drop_child_from_other_instances(
        gobj, tranger, treedb_name, parent_topic_name, parent_id, hook_name,
        NULL, instance, child_id, &taken, pref
    );

    switch(json_typeof(value)) { // json_typeof PROTECTED
    case JSON_STRING:
        json_object_set_new(instance, col_name, json_string(""));
        break;
    case JSON_ARRAY:
        {
            size_t size = json_array_size(value);
            for(size_t i = 0; i < size; i++) {
                json_t *r = json_array_get(value, i);
                if(json_is_string(r) && strcmp(json_string_value(r), pref)==0) {
                    json_array_remove(value, i);
                    break;
                }
            }
        }
        break;
    case JSON_OBJECT:
        json_object_del(value, pref);
        break;
    default:
        break;
    }

    json_t *unref = json_array();
    json_array_append(unref, instance);
    json_array_append_new(unref, json_string(col_name));
    json_array_append_new(unref, before);
    json_array_append_new(unref, taken.other_holders? taken.other_holders : json_null());
    json_array_append_new(unref, json_false());
    json_array_append_new(unref, json_string(pref));
    json_array_append_new(unref, json_string(hook_name));
    json_array_append_new(unrefs, unref);
}

/***************************************************************************
 *  Is the instance of `unrefs[i]` unref'd again by a later unref (another
 *  hook, or another column, of the same parent)? Its save is that one's.
 ***************************************************************************/
PRIVATE BOOL unref_instance_later(json_t *unrefs, size_t i)
{
    json_t *instance = json_array_get(json_array_get(unrefs, i), 0);
    size_t size = json_array_size(unrefs);
    for(size_t j = i + 1; j < size; j++) {
        if(json_array_get(json_array_get(unrefs, j), 0) == instance) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Put back in memory what unref_instance() changed, the last unref first,
 *  then save again the instances save_unrefs() had saved, in the order it
 *  saved them, each one once: saved in the reverse order, the first
 *  instance unref'd wrote the newest record of its key. The caller puts
 *  that record back on the instance that held it before the write
 *  (save_newest_again()).
 *  Return how many could not be put back (each one logged). `unrefs` is
 *  left empty.
 ***************************************************************************/
PRIVATE int take_back_unrefs(hgobj gobj, json_t *tranger, json_t *unrefs)
{
    int failed = 0;
    for(size_t i = json_array_size(unrefs); i-- > 0; ) {
        json_t *unref = json_array_get(unrefs, i);
        json_t *instance = json_array_get(unref, 0);
        const char *col_name = json_string_value(json_array_get(unref, 1));
        json_t *before = json_array_get(unref, 2);
        json_t *holders = json_array_get(unref, 3);
        const char *ref = json_string_value(json_array_get(unref, 5));
        const char *hook_name = json_string_value(json_array_get(unref, 6));

        json_object_set(instance, col_name, before);
        if(json_array_size(holders) > 0) {
            node_write_t kept;
            init_node_write(&kept);
            kept.other_holders = holders;   // borrowed, not released
            failed += put_child_back_in_other_instances(gobj, &kept, ref, hook_name, instance);
        }
    }

    size_t size = json_array_size(unrefs);
    for(size_t i = 0; i < size; i++) {
        json_t *unref = json_array_get(unrefs, i);
        json_t *instance = json_array_get(unref, 0);
        if(!json_is_true(json_array_get(unref, 4)) || unref_instance_later(unrefs, i)) {
            continue;
        }
        if(treedb_save_node(tranger, instance)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "A write taken back cannot save again an instance that stopped naming a parent: on disk it names it no more",
                "topic_name",   "%s", node_md_str(instance, "topic_name"),
                "id",           "%s", kw_get_str(gobj, instance, "id", "", 0),
                "ref",          "%s", json_string_value(json_array_get(unref, 5)),
                NULL
            );
            failed++;
        }
    }
    json_array_clear(unrefs);
    return failed;
}

/***************************************************************************
 *  Save every instance unref_instance() changed, in the order of the
 *  unrefs, each one once (at its last unref). When a save fails, all of
 *  them are put back (take_back_unrefs()), and -1 is returned (logged).
 ***************************************************************************/
PRIVATE int save_unrefs(hgobj gobj, json_t *tranger, json_t *unrefs)
{
    size_t size = json_array_size(unrefs);
    for(size_t i = 0; i < size; i++) {
        if(unref_instance_later(unrefs, i)) {
            continue;
        }
        json_t *instance = json_array_get(json_array_get(unrefs, i), 0);
        if(treedb_save_node(tranger, instance)<0) {
            // Error already logged
            take_back_unrefs(gobj, tranger, unrefs);    // Errors already logged
            return -1;
        }
        for(size_t j = 0; j <= i; j++) {
            json_t *unref = json_array_get(unrefs, j);
            if(json_array_get(unref, 0) == instance) {
                json_array_set_new(unref, 4, json_true());
            }
        }
    }
    return 0;
}

/***************************************************************************
 *  Unref (unref_instance()) the OTHER instances of `child_node`'s key that
 *  name the parent `pref` in `child_field`: an unlink undoes the link of
 *  the child's KEY. Not for the `file` columns: an asset is what an
 *  instance holds, its own, and every instance holds its own.
 *  Return YOURS the list of unrefs (maybe empty), or NULL when the child's
 *  topic has no pkey2s (it has no other instances).
 ***************************************************************************/
PRIVATE json_t *unref_other_child_instances(
    hgobj gobj,
    json_t *tranger,
    const char *hook_name,
    json_t *parent_node,    // NOT owned
    json_t *child_node      // NOT owned
)
{
    const char *treedb_name = node_md_str(child_node, "treedb_name");
    const char *child_topic_name = node_md_str(child_node, "topic_name");
    const char *parent_topic_name = node_md_str(parent_node, "topic_name");
    const char *child_id = json_string_value(json_object_get(child_node, "id"));
    const char *parent_id = json_string_value(json_object_get(parent_node, "id"));
    if(!treedb_name || !child_topic_name || !parent_topic_name || !child_id || !parent_id) {
        return NULL;    // _unlink_nodes() refused such nodes, logged
    }
    if(strcmp(parent_topic_name, TREEDB_ASSETS_TOPIC)==0) {
        return NULL;
    }

    json_t *pkey2s = treedb_topic_pkey2s(tranger, child_topic_name);
    size_t n_pkey2s = json_array_size(pkey2s);
    JSON_DECREF(pkey2s)
    if(n_pkey2s == 0) {
        return NULL;
    }

    json_t *hook_links = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", parent_topic_name, "cols", hook_name, "hook");
    const char *child_field = json_string_value(json_object_get(hook_links, child_topic_name));
    char pref[TREEDB_REF_MAX];
    if(!child_field ||
            build_ref(gobj, pref, sizeof(pref), parent_topic_name, parent_id, hook_name)<0) {
        return NULL;    // _unlink_nodes() refused it, logged
    }
    json_t *child_col_flag = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", child_topic_name, "cols", child_field, "flag");
    if(kw_has_word(gobj, child_col_flag, "hook", 0)) {
        return NULL;    // a hook of the child holds the parent: no fkey names it
    }

    /*
     *  The primary of the key last (a save makes its record the newest,
     *  the one a reload takes for the primary), and the child after all
     *  of them, saved by the caller
     */
    json_t *unrefs = json_array();
    json_t *instances = key_instances(tranger, treedb_name, child_topic_name, child_id, child_node);
    json_t *primary = treedb_get_node(tranger, treedb_name, child_topic_name, child_id);
    for(size_t i = 1; i < json_array_size(instances); i++) {
        json_t *instance = json_array_get(instances, i);
        if(instance != primary) {
            unref_instance(
                gobj, tranger, treedb_name, parent_topic_name, parent_id, hook_name, pref,
                instance, child_field, unrefs
            );
        }
    }
    if(primary && primary != child_node) {
        unref_instance(
            gobj, tranger, treedb_name, parent_topic_name, parent_id, hook_name, pref,
            primary, child_field, unrefs
        );
    }
    JSON_DECREF(instances)
    return unrefs;
}

/***************************************************************************
 *  Does a hook `hook_name` of one of the `instances` of a parent hold
 *  `child` itself, by pointer?
 ***************************************************************************/
PRIVATE BOOL instances_hold_child(json_t *instances, const char *hook_name, json_t *child)
{
    int idx; json_t *instance;
    json_array_foreach(instances, idx, instance) {
        json_t *hook_data = json_object_get(instance, hook_name);
        if(json_is_array(hook_data)) {
            size_t size = json_array_size(hook_data);
            for(size_t i = 0; i < size; i++) {
                if(json_array_get(hook_data, i) == child) {
                    return TRUE;
                }
            }
        } else if(json_is_object(hook_data)) {
            const char *child_id = json_string_value(json_object_get(child, "id"));
            if(child_id && json_object_get(hook_data, child_id) == child) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The instances of the children of the key `id` that NAME it and that no
 *  hook of its `instances` holds: the other instances of a child (see
 *  unref_instance()). They are looked for in the secondary indexes of the
 *  child topics -- a topic with no pkey2s has one node per key, which its
 *  parent holds when it names it -- so a delete of a parent whose children
 *  have no pkey2s walks nothing.
 *
 *  Return YOURS a list of [instance, hook_name, col_name, ref], maybe empty.
 ***************************************************************************/
PRIVATE json_t *key_named_by_unheld_instances(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *id,
    json_t *instances   // NOT owned, the instances of the key
)
{
    json_t *found = json_array();
    json_t *hooks = treedb_get_topic_hooks(tranger, treedb_name, topic_name);
    int idx; json_t *jn_hook;
    json_array_foreach(hooks, idx, jn_hook) {
        const char *hook_name = json_string_value(jn_hook);
        json_t *hook_links = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", topic_name, "cols", hook_name, "hook");
        char pref[TREEDB_REF_MAX];
        BOOL pref_built = FALSE;
        const char *child_topic_name; json_t *jn_child_field;
        json_object_foreach(hook_links, child_topic_name, jn_child_field) {
            const char *child_field = json_string_value(jn_child_field);
            if(!child_field) {
                continue;
            }
            json_t *pkey2s = treedb_topic_pkey2s(tranger, child_topic_name);
            if(json_array_size(pkey2s) == 0) {
                JSON_DECREF(pkey2s)
                continue;
            }
            json_t *child_col_flag = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", child_topic_name, "cols", child_field, "flag");
            if(kw_has_word(gobj, child_col_flag, "hook", 0)) {
                JSON_DECREF(pkey2s)
                continue;   // a hook of the child holds the parent: no fkey to name it
            }
            if(!pref_built) {
                if(build_ref(gobj, pref, sizeof(pref), topic_name, id, hook_name)<0) {
                    JSON_DECREF(pkey2s)
                    break;  // Error already logged
                }
                pref_built = TRUE;
            }
            BOOL self = strcmp(child_topic_name, topic_name)==0? TRUE : FALSE;
            json_t *seen = json_array();
            int idx2; json_t *jn_pkey2_name;
            json_array_foreach(pkey2s, idx2, jn_pkey2_name) {
                const char *pkey2_name = json_string_value(jn_pkey2_name);
                if(empty_string(pkey2_name)) {
                    continue;
                }
                json_t *indexy = treedb_get_pkey2_index(
                    tranger, treedb_name, child_topic_name, pkey2_name
                );
                const char *child_key; json_t *slots;
                json_object_foreach(indexy, child_key, slots) {
                    if(self && strcmp(child_key, id)==0) {
                        continue;   // the key itself goes
                    }
                    const char *key2; json_t *instance;
                    json_object_foreach(slots, key2, instance) {
                        if(!child_data_names_parent(json_object_get(instance, child_field), pref)) {
                            continue;
                        }
                        if(instances_hold_child(instances, hook_name, instance)) {
                            continue;   // a link the hooks show: counted with the children
                        }
                        size_t n_seen = json_array_size(seen);
                        BOOL repeated = FALSE;
                        for(size_t k = 0; k < n_seen; k++) {
                            if(json_array_get(seen, k) == instance) {
                                repeated = TRUE;
                                break;
                            }
                        }
                        if(repeated) {
                            continue;   // in the slots of two pkey2s
                        }
                        json_array_append(seen, instance);
                        json_array_append_new(found,
                            json_pack("[O, s, s, s]", instance, hook_name, child_field, pref)
                        );
                    }
                }
            }
            JSON_DECREF(seen)
            JSON_DECREF(pkey2s)
        }
    }
    JSON_DECREF(hooks)
    return found;
}

/***************************************************************************
    "force" delete links.
    If there are links and not force then delete_node will fail
    WARNING that kw can be node, the node to delete!!

    HACK: delete will be delete the record forever, for that reason,
          a node with snap tag cannot be delete!

 ***************************************************************************/
PUBLIC int treedb_delete_node(
    json_t *tranger,
    json_t *node,       // NOT owned: borrowed from the index, whose reference goes on success
    json_t *jn_options  // bool "force"
)
{
    return delete_node(tranger, node, jn_options, FALSE);
}

PRIVATE int delete_node(
    json_t *tranger,
    json_t *node,       // NOT owned: borrowed from the index, whose reference goes on success
    json_t *jn_options, // bool "force"
    BOOL snaps_walked   // TRUE only from treedb_gc_files(): the guard ran once for the whole run
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!jn_options) {
        jn_options = json_object();
    }

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        /*
         *  The node is left as it was, still indexed: it is the index's
         *  own reference, never the caller's, and this refusal used to
         *  release it. Same convention as the guards below.
         */
        JSON_DECREF(jn_options)
        return -1;
    }

    /*-------------------------------*
     *      Get node info
     *-------------------------------*/
    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", 0, 0);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);
    const char *id = kw_get_str(gobj, node, "id", "", 0);
    BOOL force = kw_get_bool(gobj, jn_options, "force", 0, KW_WILD_NUMBER);
    BOOL ignore_snaps = kw_get_bool(gobj, jn_options, "ignore_snaps", 0, KW_WILD_NUMBER);

    /*-------------------------------*
     *  Immutable guard (force does NOT override).
     *  On a guard refusal the node is left untouched (still indexed).
     *  The node is the index's own reference, never the caller's: on
     *  success delete_primary_node() releases it, and the INCREF below
     *  keeps it alive until the callback has seen it. Same convention
     *  as the snapshot-tag guard below.
     *
     *  The delete takes every instance of the key, so an immutable one that
     *  is not the node given refuses it too.
     *-------------------------------*/
    BOOL immutable = FALSE;
    json_t *of_key = key_instances(tranger, treedb_name, topic_name, id, node);
    int idx_of_key; json_t *instance_of_key;
    json_array_foreach(of_key, idx_of_key, instance_of_key) {
        if(kw_get_bool(gobj, instance_of_key, "__md_treedb__`immutable", 0, 0)) {
            immutable = TRUE;
            break;
        }
    }
    JSON_DECREF(of_key)
    if(immutable) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot delete node: immutable record",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }

    /*-------------------------------*
     *      Get record info
     *-------------------------------*/
    /*
     *  A delete erases the KEY on disk, every record of it, so a node a
     *  snapshot froze cannot go while that snapshot exists: the tag in
     *  memory is the primary's, and since a save is untagged the primary
     *  of a node updated after the shot carries none, so the records of
     *  the key are asked.
     *
     *  `ignore_snaps` overrides, and `force` does NOT: `force` unlinks the
     *  children. It did both, and the agent's delete-yuno and gobj-ui's
     *  table force EVERY delete to get the first, so no snapshot guard
     *  ever fired for them (up to 7.24.1).
     */
    int held = ignore_snaps? 0 : node_held_by_a_snap(gobj, tranger, treedb_name, node);
    if(held != 0) {
        /*  Held: the peer's to know (ignore_snaps); not known: our own fault  */
        if(held > 0) {
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "cannot delete node, a snapshot still holds it",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                NULL
            );
            /*
             *  Inside a peer's window the refusal is a WARNING, which does
             *  not write the last message: the caller answers this cause.
             */
            gobj_log_set_last_message(
                "Cannot delete '%s' of topic '%s': a snapshot still holds it", id, topic_name
            );
            JSON_DECREF(jn_options)
            return -1;
        }
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "cannot delete node, cannot tell whether a snapshot holds it (see the log)",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }

    /*-------------------------------------------------*
     *  An asset a SNAPSHOT still needs
     *
     *  The snapshot guard above is inert here: treedb_shoot_snap() skips
     *  every `__` topic, so a node of __assets__ never carries a tag. Deleting the
     *  row deletes the bytes, and activating a snap that remembers a node
     *  linking them would then find nothing -- so this is the tag guard in
     *  its place, and like it, `force` does NOT override: force means
     *  "unlink the children", never "ignore what a snapshot needs".
     *  And a link that is not in memory (a snap active, a topic not open)
     *  is seen by no guard below: refused as the gc is.
     *-------------------------------------------------*/
    if(strcmp(topic_name, TREEDB_ASSETS_TOPIC)==0 && !snaps_walked) {
        const char *cause = NULL;
        json_t *held = assets_held_if_links_known(gobj, tranger, treedb_name, &cause);
        if(!held || json_object_get(held, id)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "cannot delete asset, %s",
                held? "a snapshot still links it": cause
            );
            gobj_log_error(gobj, held? LOG_OPT_TRACE_STACK: 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", msg,
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                NULL
            );
            JSON_DECREF(held)
            JSON_DECREF(jn_options)
            return -1;
        }
        JSON_DECREF(held)
    }

    /*-------------------------------------------------*
     *  An asset ANOTHER treedb of this tranger links
     *
     *  __assets__ and the row are the tranger's, but each treedb holds its
     *  own copy of the node and its own links in it: the hook guard below
     *  reads this copy alone. `force` cannot help -- it unlinks the
     *  children of THIS copy, and the other treedb's would dangle.
     *-------------------------------------------------*/
    if(strcmp(topic_name, TREEDB_ASSETS_TOPIC)==0) {
        const char *other = asset_linked_by_other_treedb(gobj, tranger, treedb_name, id);
        if(other) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "cannot delete asset, another treedb of this tranger links it",
                "treedb_name",  "%s", treedb_name,
                "other_treedb", "%s", other,
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                NULL
            );
            JSON_DECREF(jn_options)
            return -1;
        }
    }

    /*-------------------------------*
     *  A child that did not load
     *
     *  The links of a node are known from its children, and a child whose
     *  key did not load is not in memory: it may hang from this node, and
     *  no guard below sees it. Deleted, the node would leave that child
     *  naming a parent that is gone. Refused, with or without `force`,
     *  until the key is repaired or deleted.
     *-------------------------------*/
    const char *partial = child_topic_not_loaded_whole(gobj, tranger, treedb_name, topic_name);
    if(partial) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot delete node: a topic its hooks hold did not load whole, a child that did not load may hang from it",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            "child_topic",  "%s", partial,
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }

    /*-------------------------------*
     *  Check hooks and fkeys
     *
     *  A forced delete unlinks the children, each one saved, and the node
     *  from its parents, in memory only (its record goes), then deletes
     *  the key. A delete that is refused changes nothing: when a child
     *  cannot be saved unlinked, the node cannot be unlinked, or the key
     *  cannot be deleted, the node is linked again in memory and every
     *  child already unlinked is put back and saved again
     *  (put_back_children), each one in its place in the hooks. 7.25.4
     *  left the node unlinked in memory and the children before the
     *  failing one unlinked on disk.
     *
     *  The events are held back for the whole delete. A delete that is
     *  refused drops them (but the ones of a child that could not be put
     *  back: its unlink stays, and is told). A delete that goes tells
     *  them once the node has left the indexes, before
     *  EV_TREEDB_NODE_DELETED: a subscriber that looks the node up finds
     *  nothing, and one that saves it is refused (mark_node_deleting()),
     *  because a record written into the key just deleted brings the node
     *  back from the disk.
     *
     *  The key is deleted whole, every instance of it (tranger2_delete_key()),
     *  and each instance is a node of its own in memory: a link made at run
     *  time lands on the instance it is given. So the children of EVERY
     *  instance are looked at, and the parents of every instance too. 7.25.4
     *  looked at the node it was given alone: a child of another instance
     *  was left naming a key that is gone, and another instance stayed in
     *  the hook of its parent, where a forced delete of that parent saved it
     *  back into the deleted key.
     *-------------------------------*/
    BOOL to_delete = TRUE;
    events_hold_t hold;
    hold_treedb_events(tranger, treedb_name, &hold);

    json_t *jn_hooks = NULL;            // the names the children's hooks point to
    child_unlink_t *unlinked = NULL;    // the children to unlink, and their writes
    size_t n_children = 0;
    size_t n_unlinked = 0;
    BOOL muted = FALSE;                 // the events of the children are told by the delete
    node_write_t node_write;
    BOOL node_write_open = FALSE;
    json_t *instances = key_instances(tranger, treedb_name, topic_name, id, node);
    json_t *unhooked = NULL;            // the other instances taken out of the hooks of their parents
    json_t *newest = json_object();     // the newest instance of each key the delete saves

    /*-------------------------------*
     *      Childs
     *
     *  The children the hooks hold, and the instances of a child that
     *  name the key and that no hook holds (key_named_by_unheld_instances(),
     *  only in child topics with pkey2s): both are down links. Forced,
     *  those instances stop naming it first, each one saved (unrefs),
     *  then the children are unlinked. None of those saves is a write the
     *  caller asked of the child: the newest record of each key they
     *  touch stays on the instance that wrote it before (see
     *  remember_newest()).
     *-------------------------------*/
    size_t n_down = count_key_children(gobj, tranger, instances);
    json_t *named = key_named_by_unheld_instances(
        gobj, tranger, treedb_name, topic_name, id, instances
    );
    json_t *unrefs = NULL;
    if(n_down > 0 || json_array_size(named) > 0) {
        if(force && json_array_size(named) > 0) {
            /*
             *  The instance that wrote the newest record of its key last: a
             *  reload takes that record for the primary, and saved last it
             *  stays the newest with no second write (save_newest_again()
             *  writes it again when it is not among them)
             */
            unrefs = json_array();
            for(int pass = 0; pass < 2; pass++) {
                int idx0; json_t *jn_named;
                json_array_foreach(named, idx0, jn_named) {
                    json_t *instance = json_array_get(jn_named, 0);
                    BOOL is_newest = newest_instance_of_key(tranger, instance) == instance;
                    if(is_newest != (pass == 1)) {
                        continue;
                    }
                    unref_instance(
                        gobj, tranger, treedb_name, topic_name, id,
                        json_string_value(json_array_get(jn_named, 1)),
                        json_string_value(json_array_get(jn_named, 3)),
                        instance,
                        json_string_value(json_array_get(jn_named, 2)),
                        unrefs
                    );
                }
            }
            int idx4; json_t *unref;
            json_array_foreach(unrefs, idx4, unref) {
                remember_newest(tranger, newest, json_array_get(unref, 0));
            }
            if(save_unrefs(gobj, tranger, unrefs)<0) {
                to_delete = FALSE;  // Error already logged, the unrefs taken back
            }
        }
        if(force && to_delete && n_down > 0) {
            jn_hooks = treedb_get_topic_hooks(
                tranger,
                treedb_name,
                topic_name
            );
            /*
             *  For an array hook, _list_children returns the parent's own
             *  hook array and _unlink_nodes removes the child from it in
             *  place; iterating that array directly shifts it under the
             *  loop and skips children. Snapshot the child refs first.
             *  `lists` holds [instance, hook index, children].
             */
            json_t *lists = json_array();
            int idx1; json_t *instance;
            json_array_foreach(instances, idx1, instance) {
                int idx2; json_t *jn_hook;
                json_array_foreach(jn_hooks, idx2, jn_hook) {
                    json_t *children = _list_children(
                        gobj,
                        tranger,
                        json_string_value(jn_hook),
                        instance
                    );
                    if(json_array_size(children) == 0) {
                        JSON_DECREF(children)
                        continue;
                    }
                    n_children += json_array_size(children);
                    json_array_append_new(lists,
                        json_pack("[O, i, o]", instance, idx2, children)
                    );
                }
            }
            if(n_children > 0) {
                unlinked = gbmem_malloc(n_children * sizeof(child_unlink_t));
                if(!unlinked) {
                    to_delete = FALSE;  // Error already logged
                    n_children = 0;
                }
            }
            /*
             *  A child that two instances hold through one hook is ONE link
             *  (its fkey names the key): unlinked once, from the first. Only
             *  a key with several instances can repeat one.
             */
            BOOL several = json_array_size(instances) > 1;
            size_t k = 0;
            json_t *list;
            json_array_foreach(lists, idx1, list) {
                json_t *parent = json_array_get(list, 0);
                const char *hook = json_string_value(
                    json_array_get(jn_hooks, (size_t)json_integer_value(json_array_get(list, 1)))
                );
                int idx3; json_t *child;
                json_array_foreach(json_array_get(list, 2), idx3, child) {
                    if(k >= n_children) {
                        break;
                    }
                    BOOL repeated = FALSE;
                    for(size_t j = 0; several && j < k; j++) {
                        if(unlinked[j].child == child && unlinked[j].hook == hook) {
                            repeated = TRUE;
                            break;
                        }
                    }
                    if(repeated) {
                        continue;
                    }
                    unlinked[k].hook = hook;
                    unlinked[k].parent = parent;
                    unlinked[k].child = json_incref(child);
                    unlinked[k].stays = FALSE;
                    k++;
                }
            }
            n_children = k;
            JSON_DECREF(lists)

            /*
             *  The events of the children are muted, and told by the
             *  delete itself (tell_child_unlink()), when it owns the hold:
             *  nothing else can be told meanwhile. Inside another write the
             *  events stay held as any other.
             */
            json_t *muted_before = events_muted_treedb;
            if(hold.owner && hold.treedb) {
                events_muted_treedb = hold.treedb;
                muted = TRUE;
            }
            for(size_t i = 0; i < n_children; i++) {
                remember_newest(tranger, newest, unlinked[i].child);
            }
            for(size_t i = 0; i < n_children; i++) {
                json_t *child = unlinked[i].child;
                node_write_t *write = &unlinked[i].write;
                begin_node_write_in(write, &hold);
                int r = _unlink_nodes(
                    gobj, tranger, unlinked[i].hook, unlinked[i].parent, child, write
                );
                if(r == 0) {
                    r = treedb_save_node(tranger, child);
                }
                if(r < 0) {
                    /*
                     *  Error already logged. The child hangs from this node
                     *  on disk: linked again in memory, and the re-check
                     *  below refuses the delete.
                     */
                    restore_node(gobj, tranger, child, write);
                    close_node_write(gobj, tranger, write, FALSE);
                    break;
                }
                n_unlinked++;
            }
            events_muted_treedb = muted_before;

            /*
             *  Re-checks down links
             */
            if(count_key_children(gobj, tranger, instances) > 0) {
                to_delete = FALSE;
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Cannot delete node: still has down links",
                    "topic_name",   "%s", topic_name,
                    "id",           "%s", id,
                    NULL
                );
            }

        } else if(!force) {
            to_delete = FALSE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot delete node: has down links",
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                "children",     "%d", (int)n_down,
                "unheld_instances", "%d", (int)json_array_size(named),
                NULL
            );
        }
    }
    JSON_DECREF(named)

    /*-------------------------------*
     *      Parents
     *
     *  The node is unlinked from its parents (clean_node_in_memory()). The
     *  other instances of its key are taken out of the hooks that hold
     *  them, by pointer, and nothing else of them moves: their key goes.
     *  An fkey of an instance that no hook holds links nothing in memory:
     *  it goes with the key, and does not refuse the delete.
     *-------------------------------*/
    json_t *up_refs = get_node_up_refs(gobj, tranger, node);
    size_t n_hooked = 0;
    for(size_t i = 1; i < json_array_size(instances); i++) {
        n_hooked += unhook_instance(gobj, tranger, json_array_get(instances, i), NULL);
    }
    if(json_array_size(up_refs)>0 || n_hooked > 0) {
        if(force) {
            if(to_delete && json_array_size(up_refs)>0) {
                begin_node_write(gobj, tranger, node, &node_write);
                node_write_open = TRUE;
                BOOL to_save = FALSE;   // clean_node_in_memory() keeps what it moves
                if(clean_node_in_memory(tranger, node, &to_save, &node_write)<0) {
                    to_delete = FALSE;  // Error already logged
                }
            }
            if(to_delete && n_hooked > 0) {
                unhooked = json_array();
                for(size_t i = 1; i < json_array_size(instances); i++) {
                    unhook_instance(gobj, tranger, json_array_get(instances, i), unhooked);
                }
            }
        } else {
            to_delete = FALSE;
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot delete node: has up links",
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                NULL
            );
        }
    }
    JSON_DECREF(up_refs)

    /*-------------------------------*
     *  The children saved, and the
     *  unrefs: the newest record of
     *  each of their keys where it was
     *-------------------------------*/
    if(to_delete && save_newest_again(gobj, tranger, newest)<0) {
        to_delete = FALSE;  // Error already logged
    }

    /*-------------------------------------------------*
     *  Delete the record
     *  HACK this action is no-reversible
     *  List of deleted id's in memory
     *-------------------------------------------------*/
    if(to_delete && tranger2_delete_key(tranger, topic_name, id)<0) {
        to_delete = FALSE;
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot delete node",
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            NULL
        );
    }

    if(!to_delete) {
        // Error already logged
        put_back_unhooked(gobj, unhooked);  // Error already logged
        JSON_DECREF(unhooked)
        if(node_write_open) {
            restore_node(gobj, tranger, node, &node_write);
            close_node_write(gobj, tranger, &node_write, FALSE);
        }
        json_t *stay = put_back_children(gobj, tranger, node, unlinked, n_unlinked);
        take_back_unrefs(gobj, tranger, unrefs);    // Errors already logged
        save_newest_again(gobj, tranger, newest);   // Errors already logged
        JSON_DECREF(unrefs)
        JSON_DECREF(newest)
        release_treedb_events(tranger, &hold, FALSE);
        tell_taken_events(gobj, tranger, treedb_name, stay);
        for(size_t i = 0; muted && i < n_unlinked; i++) {
            if(unlinked[i].stays) {
                tell_child_unlink(
                    gobj, tranger, treedb_name, unlinked[i].parent, unlinked[i].hook,
                    unlinked[i].child, FALSE
                );
            }
        }
        free_child_unlinks(unlinked, n_children);
        JSON_DECREF(jn_hooks)
        JSON_DECREF(instances)
        JSON_DECREF(jn_options)
        return -1;
    }
    JSON_DECREF(unhooked)
    JSON_DECREF(unrefs)
    JSON_DECREF(newest)

    /*-------------------------------*
     *  Deleted: the unlinks stay held, told below
     *-------------------------------*/
    if(node_write_open) {
        close_node_write(gobj, tranger, &node_write, TRUE);
    }
    for(size_t i = 0; i < n_unlinked; i++) {
        close_node_write(gobj, tranger, &unlinked[i].write, TRUE);
    }

    /*-------------------------------*
     *  Trace
     *-------------------------------*/
    if(treedb_trace) {
        gobj_trace_msg(gobj, "delete node, topic %s, id %s", topic_name, id);
    }

    /*-------------------------------*
     *  An asset: the bytes go with the row
     *-------------------------------*/
    if(strcmp(topic_name, TREEDB_ASSETS_TOPIC)==0) {
        remove_blob(gobj, tranger, node);
    }

    /*
     *  The memory of the master is cleaned here. A replica cleans its own
     *  when it hears of the key (follow_key_deleted_by_master())
     */

    /*-------------------------------*
     *  Maintain node live
     *-------------------------------*/
    JSON_INCREF(node)

    /*-------------------------------*
     *  Get indexx: to delete node
     *-------------------------------*/
    /*
     *  A key held by the secondary indexes alone has no primary to drop:
     *  its instances go below. It logged "delete_primary_node() FAILED",
     *  with a stack, on a delete that went (up to 7.25.4).
     */
    json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);
    if(exist_primary_node(indexx, id) && delete_primary_node(indexx, id)<0) { // node owned
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "delete_primary_node() FAILED",
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            NULL
        );
    }

    /*
     *  __assets__ is the tranger's: the key is gone for every treedb
     *  that holds a copy of it, so every copy goes -- or the other
     *  treedb keeps answering a row that is not on disk, and links
     *  it to bytes that are not either.
     */
    if(strcmp(topic_name, TREEDB_ASSETS_TOPIC)==0) {
        const char *other_name; json_t *other_treedb;
        json_object_foreach(json_object_get(tranger, "treedbs"), other_name, other_treedb) {
            if(strcmp(other_name, treedb_name)==0) {
                continue;
            }
            json_t *other_indexx = treedb_get_id_index(tranger, other_name, topic_name);
            if(other_indexx && exist_primary_node(other_indexx, id)) {
                /*  exist_ as delete_: both truncate the id the same way  */
                delete_primary_node(other_indexx, id);
            }
        }
    }

    /*-------------------------------*
     *      Borra indexy data
     *-------------------------------*/
    json_t *iter_pkey2s = treedb_topic_pkey2s(tranger, topic_name);
    int idx; json_t *jn_pkey2_name;
    json_array_foreach(iter_pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name)) {
            continue;
        }

        /*---------------------------------*
         *  Get indexy: to delete node
         *---------------------------------*/
        json_t *indexy = treedb_get_pkey2_index(
            tranger,
            treedb_name,
            topic_name,
            pkey2_name
        );
        if(!indexy) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "TreeDb Topic indexy NOT FOUND",
                "topic_name",   "%s", topic_name,
                "pkey2_name",   "%s", pkey2_name,
                NULL
            );
            continue;
        }

        /*
         *  Every instance goes: their links were undone above, the
         *  children and the parents of each one
         */
        /*
         *  By key, and truncated as add_secondary_node() keys it: read as a
         *  path, deleting `q`b` took the instance `b` out of `q` and left
         *  its own entry behind.
         */
        char key_[RECORD_KEY_VALUE_MAX];
        snprintf(key_, sizeof(key_), "%s", id);
        if(json_is_object(json_object_get(indexy, key_))) {
            json_object_del(indexy, key_);
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "delete pkey2 FAILED",
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                "pkey2_name",   "%s", pkey2_name,
                NULL
            );
        }
    }
    JSON_DECREF(iter_pkey2s)

    /*-------------------------------*
     *  The node is out of the indexes: the unlinks are told, then the
     *  delete. Until it returns, a save of the node is refused.
     *-------------------------------*/
    BOOL marked = mark_node_deleting(node, TRUE);
    if(muted) {
        /*
         *  The unlinks of the children first, told as the release below
         *  tells the rest: with the hold released, so that a callback that
         *  writes tells its own events when its write ends.
         */
        json_integer_set(json_object_get(hold.treedb, "__events_held__"), 0);
        for(size_t i = 0; i < n_unlinked; i++) {
            if(!tell_child_unlink(
                    gobj, tranger, treedb_name, unlinked[i].parent, unlinked[i].hook,
                    unlinked[i].child, TRUE)) {
                hold.treedb = NULL;     // closed by a callback: nothing left to release
                break;
            }
        }
    }
    release_treedb_events(tranger, &hold, TRUE);
    free_child_unlinks(unlinked, n_children);
    JSON_DECREF(jn_hooks)

    /*
     *  Call Callback (a callback of the unlinks may have closed the treedb)
     */
    json_t *treedb = get_treedb(tranger, treedb_name);

    treedb_callback_t treedb_callback = (treedb_callback_t)(uintptr_t)json_integer_value(
        json_object_get(treedb, "__treedb_callback__")
    );
    if(treedb_callback) {
        /*
         *  Inform user in real time
         */
        void *user_data = (void *)(uintptr_t)json_integer_value(
            json_object_get(treedb, "__treedb_callback_user_data__")
        );
        JSON_INCREF(node)
        run_treedb_callback(treedb_callback,
            user_data,
            tranger,
            treedb_name,
            topic_name,
            EV_TREEDB_NODE_DELETED,
            node
        );
    }
    if(marked) {
        mark_node_deleting(node, FALSE);
    }

    /*-------------------------------*
     *  Kill the node, and the other
     *  instances of its key
     *-------------------------------*/
    JSON_DECREF(node)
    JSON_DECREF(instances)

    JSON_DECREF(jn_options)
    return 0;
}

/***************************************************************************
 *  Loading callback used by treedb_delete_instance() to enumerate every
 *  md2 row of a key that belongs to a given pkey2 value. Collects each
 *  matching row's (__t__, i_rowid) into the `__del_hits__` array carried
 *  in the transient list's `extra`.
 *
 *  A row whose content is not an object cannot say whose instance it is:
 *  it is not "another instance". The walk stops and says so in
 *  `__del_state__`, and the delete refuses. (A content that cannot be read
 *  at all never gets here: it ends the load, and the iterator says
 *  `load_failed`, which refuses the delete the same way.)
 ***************************************************************************/
PRIVATE int collect_instance_md_cb(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // the one-shot iterator, carries our extra
    json_int_t rowid,   // global rowid of key (unused)
    md2_record_ex_t *md_record,
    json_t *jn_record   // must be owned
)
{
    const char *pkey2_name = kw_get_str(0, list, "__del_pkey2_name__", "", 0);
    const char *pkey2_value = kw_get_str(0, list, "__del_pkey2_value__", "", 0);
    json_t *hits = kw_get_dict_value(0, list, "__del_hits__", 0, 0);

    if(!json_is_object(jn_record)) {
        hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "A row of the key is not an object: whose instance it is is unknown",
            "topic_name",   "%s", tranger2_topic_name(topic),
            "key",          "%s", key,
            NULL
        );
        json_object_set_new(
            json_object_get(list, "__del_state__"), "unreadable", json_true()
        );
        JSON_DECREF(jn_record)
        return -1;  // the delete refuses
    }

    const char *v = field_str_by_key(
        (hgobj)json_integer_value(json_object_get(tranger, "gobj")), jn_record, pkey2_name, ""
    );
    if(strcmp(v, pkey2_value)==0) {     // "" too: the instance with no value, as the load makes it
        json_array_append_new(hits,
            json_pack("[I, I]",
                (json_int_t)md_record->__t__,
                (json_int_t)md_record->rowid
            )
        );
    }

    JSON_DECREF(jn_record)
    return 0;  // Timeranger: does not load the record, it's mine.
}

/***************************************************************************
    Durably delete ONE instance (one `pkey2` value) of a node.

    A node is normally registered in:
      - the primary `id` index (indexx);
      - one slot per `pkey2_value` in every secondary `pkey2` index
        declared on the topic (indexy_<pkey2_name>).

    This drops the named secondary slot in memory AND tombstones EVERY md2
    row that belongs to (id, pkey2_value) on disk — a treedb instance can
    span several rows (create + update + link re-saves all append a row with
    the same id/pkey2; the index keeps only the latest). Tombstoning only the
    latest would let the loader fall back to an earlier row on reopen, so we
    enumerate the key's rows with a one-shot iterator and tombstone each.

    The primary index is NOT touched: callers (`c_node.c::mt_delete_node`)
    only route a NON-primary instance here; on reopen the loader skips the
    tombstones and re-elects the highest surviving rowid as primary. Whole-key
    delete (all instances of an id) remains `treedb_delete_node()`.

    `ignore_snaps` relaxes the snapshot guard; `force` does not (it is
    about links, which this does not look at).

    In-tree caller: `c_node.c::mt_delete_node` iterates the topic's pkey2s
    and calls this per non-primary instance before falling back to
    `treedb_delete_node()` on the primary.
 ***************************************************************************/
PUBLIC int treedb_delete_instance(
    json_t *tranger,
    json_t *node,       // pure node borrowed from the index; consumed only on success
    const char *pkey2_name,
    json_t *jn_options  // bool "ignore_snaps": skip the snapshot guard
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!jn_options) {
        jn_options = json_object();
    }

    /*------------------------------*
     *  Check pure_node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        /*
         *  The node is left as it was, still indexed: it is the index's
         *  own reference, never the caller's, and this refusal used to
         *  release it. Same convention as the guards below.
         */
        JSON_DECREF(jn_options)
        return -1;
    }

    /*-------------------------------*
     *  Get node info
     *-------------------------------*/
    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", 0, 0);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);
    const char *id = kw_get_str(gobj, node, "id", "", 0);
    BOOL ignore_snaps = kw_get_bool(gobj, jn_options, "ignore_snaps", 0, KW_WILD_NUMBER);

    /*-------------------------------*
     *  Immutable guard (nothing overrides it). Same borrowed-ref
     *  convention as the snapshot-tag guard below: on refusal the node
     *  is left untouched, the ref is consumed only on success.
     *-------------------------------*/
    if(kw_get_bool(gobj, node, "__md_treedb__`immutable", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot delete instance: immutable record",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            "pkey2_name",   "%s", pkey2_name,
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }

    /*-------------------------------*
     *  Snapshot-tag guard
     *-------------------------------*/
    /*
     *  HACK on a guard refusal the node is left untouched (still indexed):
     *  callers pass the index's borrowed pointer (see mt_delete_node), so
     *  the node ref is only consumed on success, where delete_secondary_node
     *  extracts it from the index. Same convention as treedb_delete_node.
     */
    /*
     *  A delete-instance tombstones every md2 row of (id, pkey2 value), so
     *  an instance a snapshot froze cannot go while that snapshot exists.
     *  The tag the node carries in memory does NOT answer it: a save is
     *  untagged, so an instance updated after the shot carries 0 while the
     *  record the snap froze is still under it -- and this guard, reading
     *  that tag alone, let the frozen record be tombstoned. The records of
     *  the key are asked, keeping only those of this instance.
     *  `ignore_snaps` overrides; `force` is about links, which a
     *  delete-instance does not look at.
     */
    int held = ignore_snaps? 0 : instance_held_by_a_snap(gobj, tranger, treedb_name, node, pkey2_name);
    if(held != 0) {
        /*  Held: the peer's to know (ignore_snaps); not known: our own fault  */
        if(held > 0) {
            log_data_fault(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "cannot delete instance, a snapshot still holds it",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                "pkey2_name",   "%s", pkey2_name,
                NULL
            );
            /*
             *  Inside a peer's window the refusal is a WARNING, which does
             *  not write the last message: the caller answers this cause.
             */
            gobj_log_set_last_message(
                "Cannot delete '%s' %s '%s' of topic '%s': a snapshot still holds it",
                id, pkey2_name, get_key2_value(tranger, topic_name, pkey2_name, node), topic_name
            );
            JSON_DECREF(jn_options)
            return -1;
        }
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "cannot delete instance, cannot tell whether a snapshot holds it (see the log)",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            "pkey2_name",   "%s", pkey2_name,
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }

    if(treedb_trace) {
        gobj_trace_msg(gobj,
            "delete instance, topic %s, id %s, pkey2 %s",
            topic_name, id, pkey2_name
        );
    }

    /*-------------------------------*
     *  Maintain node live past
     *  delete_secondary_node()
     *-------------------------------*/
    JSON_INCREF(node)

    /*-------------------------------*
     *  Drop the secondary entry
     *-------------------------------*/
    json_t *indexy = treedb_get_pkey2_index(
        tranger,
        treedb_name,
        topic_name,
        pkey2_name
    );
    const char *pkey2_value = get_key2_value(
        tranger,
        topic_name,
        pkey2_name,
        node
    );

    /*-------------------------------*
     *  Durably tombstone EVERY md2
     *  row of (id, pkey2_value).
     *-------------------------------*/
    {
        /*
         *  A one-shot load of the key's history: an ITERATOR, closed right
         *  after. It used to be a list with an rt_disk feed named after the
         *  pkey2 VALUE -- a directory that value could not name (a '/' in it
         *  logged two errors per delete, and a long one was cut in silence)
         *  and a feed nobody wanted.
         */
        json_t *hits = json_array();
        json_t *state = json_object();
        json_t *jn_extra = json_pack("{s:s, s:s, s:O, s:O}",
            "__del_pkey2_name__", pkey2_name,
            "__del_pkey2_value__", pkey2_value,
            "__del_hits__", hits,
            "__del_state__", state
        );
        json_t *it = tranger2_open_iterator(
            tranger,
            topic_name,
            id,
            json_pack("{s:b}", "backward", 1),  // owned
            collect_instance_md_cb,
            "",         // iterator id: the key
            "treedb_delete_instance",
            NULL,       // data
            jn_extra    // owned
        );
        if(!it) {
            /*
             *  The cause is logged by the iterator. Nothing is tombstoned,
             *  so nothing is dropped either: a reload would bring back an
             *  instance this delete answered gone.
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot delete instance, cannot read its rows",
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                "key2",         "%s", pkey2_value,
                NULL
            );
            JSON_DECREF(hits)
            JSON_DECREF(state)
            JSON_DECREF(node)   // the maintain ref
            JSON_DECREF(jn_options)
            return -1;
        }

        /*
         *  A walk that stopped half way (a row that cannot be read) found
         *  SOME of the rows of the instance: tombstoning those and dropping
         *  the slot answered 0, and the instance came back at the next
         *  open from a row the walk never reached (7.25.4). Nothing is
         *  tombstoned, nothing dropped.
         */
        const char *unread = NULL;
        if(json_is_true(json_object_get(it, "load_failed"))) {
            unread = "Cannot delete instance, cannot read every row of its key";
        } else if(json_is_true(json_object_get(state, "unreadable"))) {
            unread = "Cannot delete instance, a row of its key cannot be read";
        }
        if(unread) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", unread,
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                "key2",         "%s", pkey2_value,
                NULL
            );
            gobj_log_set_last_message("%s", unread);
            tranger2_close_iterator(tranger, it);
            JSON_DECREF(hits)
            JSON_DECREF(state)
            JSON_DECREF(node)   // the maintain ref
            JSON_DECREF(jn_options)
            return -1;
        }

        /*
         *  Oldest first (the walk went backward), stopping at the first
         *  failure: a tombstone cannot be taken back, and what a failure
         *  leaves -- the newest rows alive -- is then what memory keeps.
         */
        size_t n_hits = json_array_size(hits);
        size_t n_done = 0;
        for(size_t i = n_hits; i-- > 0; ) {
            json_t *hit = json_array_get(hits, i);
            if(tranger2_delete_instance(
                tranger,
                topic_name,
                id,
                (uint64_t)json_integer_value(json_array_get(hit, 0)),
                (uint64_t)json_integer_value(json_array_get(hit, 1)),
                FALSE
            )<0) {
                break;  // Error already logged
            }
            n_done++;
        }
        tranger2_close_iterator(tranger, it);
        JSON_DECREF(hits)
        JSON_DECREF(state)

        if(n_done < n_hits) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot delete instance, a row of it cannot be tombstoned: the instance stays, its newest rows alive",
                "topic_name",   "%s", topic_name,
                "id",           "%s", id,
                "key2",         "%s", pkey2_value,
                "rows",         "%d", (int)n_hits,
                "tombstoned",   "%d", (int)n_done,
                NULL
            );
            gobj_log_set_last_message("%s", "Cannot delete instance, a row of it cannot be tombstoned");
            JSON_DECREF(node)   // the maintain ref
            JSON_DECREF(jn_options)
            return -1;
        }
    }

    if(delete_secondary_node(indexy, id, pkey2_value)<0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "delete_secondary_node() FAILED",
            "topic_name",   "%s", topic_name,
            "pkey2_name",   "%s", pkey2_name,
            "id",           "%s", id,
            "key2",         "%s", pkey2_value,
            NULL
        );
    }

    /*-------------------------------*
     *  Its links, in memory
     *
     *  The instance leaves the hooks of its parents, where the primary
     *  takes its place when it names that parent too; and the children
     *  it holds go to the primary. That is what a reload makes of the
     *  disk: it links the primary alone, and hangs every child from the
     *  primary of its parent (an fkey names the key, never an instance).
     *  7.25.4 left the instance in the hooks of its parents, where a
     *  forced delete of the parent saved it back (the newest row of its
     *  key, its primary after a reopen), and left its children under no
     *  visible parent until the reload.
     *
     *  Nothing is written, and the fkeys of the instance do not move: its
     *  rows are tombstoned, and a record with the fkey cleared would bring
     *  it back. An instance that is also the primary (the same object in
     *  the primary index) stays the node in memory, links and all.
     *-------------------------------*/
    json_t *primary = treedb_get_node(tranger, treedb_name, topic_name, id);
    if(primary != node) {
        json_t *taken = json_array();
        unhook_instance(gobj, tranger, node, taken);
        if(primary) {
            put_primary_in_places(gobj, tranger, primary, taken);
            hand_children_to_primary(gobj, tranger, node, primary);
        }
        JSON_DECREF(taken)
    }

    /*-------------------------------*
     *  Fire EV_TREEDB_NODE_DELETED
     *-------------------------------*/
    json_t *treedb = KWID_GET_BY_KEYS(gobj, tranger, 0, "treedbs", treedb_name);

    treedb_callback_t treedb_callback =
        (treedb_callback_t)(size_t)kw_get_int(gobj,
        treedb,
        "__treedb_callback__",
        0,
        0
    );
    if(treedb_callback) {
        void *user_data =
            (treedb_callback_t)(size_t)kw_get_int(gobj,
            treedb,
            "__treedb_callback_user_data__",
            0,
            0
        );
        JSON_INCREF(node)
        run_treedb_callback(treedb_callback,
            user_data,
            tranger,
            treedb_name,
            topic_name,
            EV_TREEDB_NODE_DELETED,
            node
        );
    }

    /*-------------------------------*
     *  Release the maintain ref
     *-------------------------------*/
    JSON_DECREF(node)

    JSON_DECREF(jn_options)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int remove_wrong_up_ref(
    hgobj gobj,
    json_t *tranger,
    json_t *node,
    const char *topic_name,
    const char *col_name,
    const char *ref
)
{
    json_t *field_data = kw_get_dict_value(gobj, node, col_name, 0, 0);
    if(!field_data) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "field not found in the node 4",
            "topic_name",   "%s", topic_name,
            "field",        "%s", col_name,
            NULL
        );
        trace_node(tranger, node, "field not found in the node 4");
    }

    if(empty_json(field_data)) {
        return -1;
    }

    int ret = -1;

    switch(json_typeof(field_data)) { // json_typeof PROTECTED
    case JSON_STRING:
        {
            const char *ref_ = json_string_value(field_data);
            if(ref_ && ref && strcmp(ref_, ref)==0) {
                /*
                 *  Replaced whole, as an unlink does: kw_set_dict_value()
                 *  did not write over a key that exists (up to 7.25.4), so
                 *  the stale ref stayed and the node could be neither
                 *  cleaned nor force-deleted.
                 */
                json_object_set_new(node, col_name, json_string(""));
                ret = 0;
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Removing wrong fkey ref",
                    "topic_name",   "%s", topic_name,
                    "field",        "%s", col_name,
                    "ref",          "%s", ref,
                    NULL
                );
            }
        }
        break;
    case JSON_ARRAY:
        {
            int idx; json_t *r;
            json_array_foreach(field_data, idx, r) {
                if(json_typeof(r)==JSON_STRING) {
                    const char *ref_ = json_string_value(r);
                    if(ref_ && ref && strcmp(ref_, ref)==0) {
                        json_array_remove(field_data, idx);
                        idx --;
                        ret = 0;
                        gobj_log_warning(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_TREEDB,
                            "msg",          "%s", "Removing wrong fkey ref",
                            "topic_name",   "%s", topic_name,
                            "field",        "%s", col_name,
                            "ref",          "%s", ref,
                            NULL
                        );
                    }
                }
            }
        }
        break;
    case JSON_OBJECT:
        {
            const char *ref_; json_t *v; void *n;
            json_object_foreach_safe(field_data, n, ref_, v) {
                if(ref_ && ref && strcmp(ref_, ref)==0) {
                    json_object_del(field_data, ref_);
                    ret = 0;
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Removing wrong fkey ref",
                        "topic_name",   "%s", topic_name,
                        "field",        "%s", col_name,
                        "ref",          "%s", ref,
                        NULL
                    );
                }
            }
        }
        break;
    default:
        break;
    }

    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int search_and_remove_wrong_up_ref(
    hgobj gobj,
    json_t *tranger,
    json_t *node,
    const char *topic_name,
    const char *ref
)
{
    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_fkey = kw_has_word(gobj, desc_flag, "fkey", 0)?TRUE:FALSE;
        if(!is_fkey) {
            continue;
        }
        remove_wrong_up_ref(
            gobj,
            tranger,
            node,
            topic_name,
            col_name,
            ref
        );
    }
    json_decref(cols);
    return 0;
}

/***************************************************************************
 *  Would hanging `child_node` from `parent_node` through `hook_name` close
 *  a cycle IN THAT HOOK -- is the child already above the parent?
 *
 *  Only a hook that links its own topic can close one, and then the chain
 *  above a node is the refs of `up_field`, the fkey the hook fills in a
 *  node of that topic. Walked with a set of visited ids, so a store that
 *  already holds a cycle cannot loop the walk.
 ***************************************************************************/
PRIVATE BOOL link_would_close_cycle(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *hook_name,
    json_t *hook_desc,      // NOT owned
    json_t *parent_node,    // NOT owned
    json_t *child_node      // NOT owned
)
{
    const char *parent_topic = kw_get_str(gobj, parent_node, "__md_treedb__`topic_name", "", 0);
    const char *child_topic = kw_get_str(gobj, child_node, "__md_treedb__`topic_name", "", 0);
    if(strcmp(parent_topic, child_topic) != 0) {
        return FALSE;
    }
    const char *up_field = json_string_value(json_object_get(hook_desc, parent_topic));
    if(empty_string(up_field)) {
        return FALSE;
    }
    const char *child_id = kw_get_str(gobj, child_node, "id", "", 0);

    BOOL closes = FALSE;
    json_t *visited = json_object();
    json_t *pending = json_array();
    json_array_append_new(pending, json_string(kw_get_str(gobj, parent_node, "id", "", 0)));

    while(json_array_size(pending) > 0) {
        char id[NAME_MAX];
        snprintf(id, sizeof(id), "%s", json_string_value(json_array_get(pending, 0)));
        json_array_remove(pending, 0);
        if(json_object_get(visited, id)) {
            continue;
        }
        json_object_set_new(visited, id, json_true());
        if(strcmp(id, child_id) == 0) {
            closes = TRUE;
            break;
        }

        json_t *node = treedb_get_node(tranger, treedb_name, parent_topic, id);
        json_t *field_data = node? kw_get_dict_value(gobj, node, up_field, 0, 0) : NULL;
        if(!field_data) {
            continue;
        }
        json_t *refs = get_fkey_refs(field_data);
        int idx; json_t *jn_ref;
        json_array_foreach(refs, idx, jn_ref) {
            char ptopic[NAME_MAX];
            char pid[NAME_MAX];
            char phook[NAME_MAX];
            if(!decode_parent_ref(
                json_string_value(jn_ref),
                ptopic, sizeof(ptopic),
                pid, sizeof(pid),
                phook, sizeof(phook)
            )) {
                continue;
            }
            if(strcmp(ptopic, parent_topic) == 0 && strcmp(phook, hook_name) == 0) {
                json_array_append_new(pending, json_string(pid));
            }
        }
        JSON_DECREF(refs)
    }

    JSON_DECREF(visited)
    JSON_DECREF(pending)
    return closes;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int _link_nodes(
    hgobj gobj,
    json_t *tranger,
    const char *hook_name,
    json_t *parent_node,    // NOT owned
    json_t *child_node,     // NOT owned
    BOOL *child_changed_,   // optional: did the CHILD's fkey move?
    node_write_t *write     // optional: keeps the fkey the link moves
)
{
    if(child_changed_) {
        *child_changed_ = FALSE;
    }
    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!node_is_pure(parent_node)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot link nodes, Not a pure node",
            NULL
        );
        trace_node(tranger, parent_node, "Not a pure node");
        return -1;
    }

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!node_is_pure(child_node)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot link nodes, Not a pure node",
            NULL
        );
        trace_node(tranger, child_node, "Not a pure node");
        return -1;
    }

    /*---------------------------------------*
     *  Check self link
     *---------------------------------------*/
    if(parent_node == child_node) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot link self node",
            "parent_topic", "%s", node_md_str(parent_node, "topic_name"),
            "parent_id",    "%s", kw_get_str(gobj, parent_node, "id", "", 0),
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *  Check treedb_name's
     *--------------------------------------------------*/
    const char *parent_node_treedb_name = node_md_str(parent_node, "treedb_name");
    const char *treedb_name = node_md_str(child_node, "treedb_name");
    if(strcmp(parent_node_treedb_name, treedb_name)!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot link node's of different treedb",
            "treedb_parent","%s", parent_node_treedb_name,
            "treedb_child", "%s", treedb_name,
            NULL
        );
        return -1;
    }

    /*---------------------------------------*
     *  Check parent has `hook_name` field
     *---------------------------------------*/
    json_t *parent_hook_data = kw_get_dict_value(gobj, parent_node, hook_name, 0, 0);
    if(!parent_hook_data) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "hook field not found",
            "parent_topic", "%s", node_md_str(parent_node, "topic_name"),
            "parent_id",    "%s", kw_get_str(gobj, parent_node, "id", "", 0),
            "hook_name",    "%s", hook_name,
            NULL
        );
        trace_node(tranger, parent_node, "hook field not found");
        return -1;
    }

    /*--------------------------------------------------*
     *  Get info of parent/child from their metadata
     *--------------------------------------------------*/
    const char *parent_topic_name = node_md_str(parent_node, "topic_name");
    json_t *hook_col_desc = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", parent_topic_name, "cols", hook_name);

    const char *child_topic_name = node_md_str(child_node, "topic_name");

    /*----------------------*
     *      Get hook desc
     *----------------------*/
    json_t *hook_desc = kw_get_dict(gobj, hook_col_desc, "hook", 0, 0);
    if(!hook_desc) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "hook field not define topic desc",
            "topic_name",   "%s", parent_topic_name,
            "hook",         "%s", hook_name,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *  Check that this child topic is in the hook desc
     *
     *  Child topic name must be defined in hook links
     *  with his child_field (fkey or hook)
     *--------------------------------------------------*/
    const char *child_field = json_string_value(json_object_get(hook_desc, child_topic_name));
    if(!child_field) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic child not defined in hook desc links",
            "topic_name",   "%s", parent_topic_name,
            "hook",         "%s", hook_name,
            "hook_desc",    "%j", hook_desc,
            "child_topic",  "%s", child_topic_name,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *      Get ids
     *--------------------------------------------------*/
    const char *parent_id = kw_get_str(gobj, parent_node, "id", 0, 0);
    if(!parent_id) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Parent 'id' not found",
            "parent_topic", "%s", parent_topic_name,
            NULL
        );
        trace_node(tranger, parent_node, "Parent 'id' not found");
        return -1;
    }
    const char *child_id = kw_get_str(gobj, child_node, "id", 0, 0);
    if(!child_id) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Child 'id' not found",
            "child_topic",  "%s", child_topic_name,
            NULL
        );
        trace_node(tranger, child_node, "Child 'id' not found");
        return -1;
    }

    /*--------------------------------------------------*
     *  Reverse - child container with info of parent
     *--------------------------------------------------*/
    json_t *child_col_flag = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", child_topic_name, "cols", child_field, "flag");
    if(!child_col_flag) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "field child not define topic desc",
            "topic_name",   "%s", child_topic_name,
            "field",        "%s", child_field,
            NULL
        );
    }

    BOOL is_child_hook = kw_has_word(gobj, child_col_flag, "hook", 0)?TRUE:FALSE;

    json_t *child_data = kw_get_dict_value(gobj, child_node, child_field, 0, 0);
    if(!child_data) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "field not found in the node 5",
            "topic_name",   "%s", child_topic_name,
            "field",        "%s", child_field,
            NULL
        );
        trace_node(tranger, child_node, "field not found in the node 5");
        return -1;
    }

    /*--------------------------------------------------*
     *      Checks
     *--------------------------------------------------*/
    switch(json_typeof(parent_hook_data)) { // json_typeof PROTECTED
    case JSON_ARRAY:
        break;
    case JSON_OBJECT:
        break;
    default:
        gobj_log_error(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "wrong parent hook type",
            "parent_topic_name",    "%s", parent_topic_name,
            "child_topic_name",     "%s", child_topic_name,
            "link",                 "%s", hook_name,
            NULL
        );
        return -1;
    }

    switch(json_typeof(child_data)) { // json_typeof PROTECTED
    case JSON_ARRAY:
        break;
    case JSON_OBJECT:
        break;
    case JSON_STRING:
        if(!is_child_hook) {
            break;
        }
        __attribute__((fallthrough));
    default:
        gobj_log_error(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "wrong child hook type",
            "parent_topic_name",    "%s", parent_topic_name,
            "child_topic_name",     "%s", child_topic_name,
            "child_field",          "%s", child_field,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *  A tree is a tree: a link that would hang a node
     *  from its own descendant through this same hook is
     *  refused. A hook holds the child NODE, so such a
     *  cycle sent every recursive walk of the hook
     *  (children recursive, jtree) into endless recursion.
     *  Checked before anything moves, the old parent too.
     *--------------------------------------------------*/
    if(link_would_close_cycle(
        gobj, tranger, treedb_name, hook_name, hook_desc, parent_node, child_node
    )) {
        log_data_fault(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "Cannot link, the link would close a cycle in the hook",
            "parent_topic_name",    "%s", parent_topic_name,
            "parent_id",            "%s", parent_id,
            "hook_name",            "%s", hook_name,
            "child_topic_name",     "%s", child_topic_name,
            "child_id",             "%s", child_id,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *  The reference the child gets: refused when it
     *  does not fit, before anything moves
     *--------------------------------------------------*/
    char pref[TREEDB_REF_MAX];
    if(build_ref(gobj, pref, sizeof(pref), parent_topic_name, parent_id, hook_name)<0) {
        return -1;  // Error already logged
    }

    /*--------------------------------------------------*
     *  A dict hook is keyed by the id alone: the node of
     *  another topic with this id in it is not replaced
     *--------------------------------------------------*/
    if(!is_child_hook && json_is_object(parent_hook_data) &&
            dict_hook_slot_taken(parent_hook_data, child_topic_name, child_id)) {
        gobj_log_error(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "Cannot link, the dict hook holds a node of another topic with this id",
            "parent_topic_name",    "%s", parent_topic_name,
            "parent_id",            "%s", parent_id,
            "hook_name",            "%s", hook_name,
            "child_topic_name",     "%s", child_topic_name,
            "child_id",             "%s", child_id,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *  The column this link moves, kept for the write
     *  that takes it back if its save fails
     *--------------------------------------------------*/
    if(write && !is_child_hook) {
        keep_node_fkey(write, child_node, child_field);
    }

    /*--------------------------------------------------*
     *  Did this link move anything, and WHERE?
     *
     *  The two sides are not worth the same. The parent's hook lives in
     *  MEMORY only; what reaches the disk is the child's fkey, and the
     *  child is the only node a link saves. So a link that only fills a
     *  hook must not append a record identical to the one under it --
     *  which is what every `create-yuno` of a new instance did: the
     *  instance inherits the fkey of the one before it (the ref names the
     *  parent's id, which both instances share) and its own hook is
     *  empty, so the link filled the hook and saved a child that had not
     *  changed.
     *
     *  `changed` (either side) decides whether anyone is told; the child
     *  side alone decides whether anything is written.
     *--------------------------------------------------*/
    BOOL changed = FALSE;
    BOOL child_changed = FALSE;
    BOOL hook_took_child = FALSE;   // this parent's hook did not hold the child
    BOOL ref_was_present = FALSE;   // the child's fkey already named this parent
    BOOL hook_was_empty = (json_is_array(parent_hook_data) && json_array_size(parent_hook_data)==0) ||
        (json_is_object(parent_hook_data) && json_object_size(parent_hook_data)==0);

    /*--------------------------------------------------*
     *  A single-valued fkey does not add, it REPLACES:
     *  the child leaves the parent it hangs from now,
     *  or that parent keeps it in its hook and a forced
     *  delete of it clears a ref that names another.
     *--------------------------------------------------*/
    if(json_is_string(child_data)) {
        const char *cur_ref = json_string_value(child_data);
        if(!empty_string(cur_ref) && strcmp(cur_ref, pref)!=0) {
            char old_ref[TREEDB_REF_MAX];
            int written = snprintf(old_ref, sizeof(old_ref), "%s", cur_ref);
            if(written < 0 || (size_t)written >= sizeof(old_ref)) {
                gobj_log_error(gobj, 0,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_TREEDB,
                    "msg",              "%s", "Cannot link, the reference the child has is too long",
                    "child_topic_name", "%s", child_topic_name,
                    "child_id",         "%s", child_id,
                    "child_field",      "%s", child_field,
                    "ref",              "%s", cur_ref,
                    NULL
                );
                return -1;
            }
            if(unlink_child_from_parent_ref(gobj, tranger, child_node, old_ref, write)<0) {
                return -1;  // Error already logged
            }
            changed = TRUE;
            child_changed = TRUE;
            // The unlink replaced the child's string: the old pointer is gone
            child_data = kw_get_dict_value(gobj, child_node, child_field, 0, 0);
            if(!child_data) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",         "%s", __FUNCTION__,
                    "msgset",           "%s", MSGSET_TREEDB,
                    "msg",              "%s", "fkey field lost unlinking the previous parent",
                    "child_topic_name", "%s", child_topic_name,
                    "child_id",         "%s", child_id,
                    "child_field",      "%s", child_field,
                    NULL
                );
                return -1;
            }
        }
    }

    /*--------------------------------------------------*
     *  In parent hook data: save child content
     *  WARNING repeated in
     *      _link_nodes() and link_child_to_parent()
     *--------------------------------------------------*/
    switch(json_typeof(parent_hook_data)) { // json_typeof PROTECTED
    case JSON_ARRAY:
        {
            if(!child_in_hook_array(
                gobj, parent_hook_data, child_node, child_data, child_id, is_child_hook
            )) {
                if(is_child_hook) {
                    json_array_append(parent_hook_data, child_data);
                } else {
                    json_array_append(parent_hook_data, child_node);
                }
                changed = TRUE;
                hook_took_child = TRUE;
            } else {
                /*
                 *  Already hooked: idempotent link. Suspicious (double link
                 *  or stale duplicate) but not fatal: warn, don't duplicate.
                 */
                gobj_log_warning(gobj, 0,
                    "function",             "%s", __FUNCTION__,
                    "msgset",               "%s", MSGSET_TREEDB,
                    "msg",                  "%s", "Child already in parent hook, skipping duplicate link",
                    "parent_topic_name",    "%s", parent_topic_name,
                    "parent_id",            "%s", parent_id,
                    "hook_name",            "%s", hook_name,
                    "child_topic_name",     "%s", child_topic_name,
                    "child_id",             "%s", child_id,
                    NULL
                );
            }
        }
        break;
    case JSON_OBJECT:
        {
            char child_key[TREEDB_REF_MAX];
            if(is_child_hook) {
                snprintf(child_key, sizeof(child_key), "%s~%s~%s",
                    child_topic_name,
                    child_id,
                    child_field
                );
                if(!json_object_get(parent_hook_data, child_key)) {
                    changed = TRUE;
                    hook_took_child = TRUE;
                }
                json_object_set(parent_hook_data, child_key, child_data);
            } else {
                if(!json_object_get(parent_hook_data, child_id)) {
                    changed = TRUE;
                    hook_took_child = TRUE;
                }
                if(dict_hook_takes_child(
                        tranger, treedb_name, parent_hook_data,
                        child_topic_name, child_id, child_node)) {
                    json_object_set(parent_hook_data, child_id, child_node);
                }
            }
        }
        break;
    default:
        break;
    }

    /*--------------------------------------------------*
     *  In child field: save parent ref
     *--------------------------------------------------*/
    switch(json_typeof(child_data)) { // json_typeof PROTECTED
    case JSON_STRING:
        {

            if(strcmp(kw_get_str(gobj, child_node, child_field, "", 0), pref)!=0) {
                changed = TRUE;
                child_changed = TRUE;
            } else {
                ref_was_present = TRUE;
            }
            json_object_set_new(
                child_node,
                child_field,
                json_string(pref)
            );
        }
        break;
    case JSON_ARRAY:
        {
            BOOL present = FALSE;
            int idx; json_t *data;
            json_array_foreach(child_data, idx, data) {
                if(json_typeof(data)==JSON_STRING &&
                        strcmp(pref, json_string_value(data))==0) {
                    present = TRUE;
                    break;
                }
            }
            if(!present) {
                json_array_append_new(
                    child_data,
                    json_string(pref)
                );
                changed = TRUE;
                child_changed = TRUE;
            } else if(hook_took_child) {
                ref_was_present = TRUE;
            } else {
                /*
                 *  fkey ref already present AND the hook already held the
                 *  child: the same pair linked twice. Warn, don't duplicate
                 *  the parent reference on the child.
                 *
                 *  When this link filled the hook, see below: the ref names
                 *  the parent's KEY, shared by all its instances.
                 */
                gobj_log_warning(gobj, 0,
                    "function",             "%s", __FUNCTION__,
                    "msgset",               "%s", MSGSET_TREEDB,
                    "msg",                  "%s", "Parent ref already in child fkey, skipping duplicate",
                    "child_topic_name",     "%s", child_topic_name,
                    "child_id",             "%s", child_id,
                    "child_field",          "%s", child_field,
                    "parent_ref",           "%s", pref,
                    NULL
                );
            }
        }
        break;
    case JSON_OBJECT:
        {

            if(!json_object_get(child_data, pref)) {
                changed = TRUE;
                child_changed = TRUE;
            } else {
                ref_was_present = TRUE;
            }
            json_object_set_new(
                child_data,
                pref,
                json_true()
            );
        }
        break;
    default:
        break;
    }

    /*--------------------------------------------------*
     *  The fkey already named the parent and its hook did not hold the
     *  child. Legitimate when another instance of the parent key explains
     *  it: a new instance of the parent takes a child an older one holds
     *  (the configuration a new release of a yuno keeps), or a new instance
     *  of the child inherited the ref (inherit_links()) -- the link only
     *  fills this instance's hook (it warned "Parent ref already in child
     *  fkey" on every `create-yuno` of a new release, up to 7.25.4).
     *  Otherwise the hook LOST a child its fkey names: repaired, and said.
     *--------------------------------------------------*/
    if(ref_was_present && hook_took_child && !is_child_hook) {
        if(!fkey_ref_explained_by_instances(
                gobj, tranger, treedb_name, parent_topic_name, parent_id, hook_name,
                parent_node, child_node, child_id, hook_was_empty)) {
            gobj_log_warning(gobj, 0,
                "function",             "%s", __FUNCTION__,
                "msgset",               "%s", MSGSET_TREEDB,
                "msg",                  "%s", "Parent hook had lost a child its fkey names: repaired",
                "parent_topic_name",    "%s", parent_topic_name,
                "parent_id",            "%s", parent_id,
                "hook_name",            "%s", hook_name,
                "child_topic_name",     "%s", child_topic_name,
                "child_id",             "%s", child_id,
                NULL
            );
        }
    }

    /*--------------------------------------------------*
     *  Nothing moved at all: the link was already there. Do not tell
     *  anyone of a change that did not happen.
     *--------------------------------------------------*/
    if(!changed) {
        return 0;
    }
    if(child_changed_) {
        *child_changed_ = child_changed;
    }

    /*--------------------------------------------------*
     *      Call Callback (see publish_treedb_event)
     *--------------------------------------------------*/
    treedb_callback_flag_t flags = (treedb_callback_flag_t)json_integer_value(
        json_object_get(get_treedb(tranger, treedb_name), "__treedb_callback_flags__")
    );
    if(flags & TREEDB_CALLBACK_LINK_EVENTS) {
        /*
         *  Inform with specific link event, with full relationship info
         */
        json_t *kw_link = json_pack("{s:s, s:s, s:s, s:s, s:s}",
            "hook_name", hook_name,
            "parent_topic_name", parent_topic_name,
            "child_topic_name", child_topic_name,
            "parent_id", kw_get_str(gobj, parent_node, "id", "", 0),
            "child_id", kw_get_str(gobj, child_node, "id", "", 0)
        );
        publish_treedb_event(
            gobj,
            tranger,
            treedb_name,
            parent_topic_name,
            EV_TREEDB_NODE_LINKED,
            kw_link
        );
    } else {
        /*
         *  Backward compatible: inform as generic update, ONLY PARENT
         */
        publish_treedb_event(
            gobj,
            tranger,
            treedb_name,
            parent_topic_name,
            EV_TREEDB_NODE_UPDATED,
            json_incref(parent_node)
        );
    }

    return 0;
}

/***************************************************************************
 *  An unlink did not find `child_node` itself in the hook of the parent:
 *  is that a state of the treedb, or a hook that lost its child? A hook
 *  holds ONE object of a child id, and a child's fkey names the parent's
 *  key, so the unlink of an instance of the child finds, in the hook of
 *  the parent's instance that holds the child:
 *    - ANOTHER instance of the child: it names the parent itself (a link
 *      made through it, or inherited at its create). A relink (the move
 *      of the instance given, unlink_child_from_parent_ref()) leaves it
 *      there; a direct unlink (treedb_unlink_nodes()) takes it out next,
 *      with every other instance of the key (unref_other_child_instances());
 *    - nothing of the child, when the instance unlinked is not the primary
 *      of its key: an instance inherits the fkeys of the primary at its
 *      create, and no hook takes it while the primary is there.
 *  Only a PRIMARY that names the parent and that no hook holds, by any
 *  object, is a hook that lost its child (logged by the caller). The
 *  unlink of a sibling instance said "Child data not found" for either,
 *  and went on (up to 7.25.4).
 ***************************************************************************/
PRIVATE BOOL child_absence_expected(
    json_t *tranger,
    const char *treedb_name,
    json_t *parent_hook_data,   // NOT owned, the hook of the holder
    json_t *child_node,         // NOT owned
    const char *child_topic_name,
    const char *child_id
)
{
    if(json_is_array(parent_hook_data)) {
        size_t size = json_array_size(parent_hook_data);
        for(size_t i = 0; i < size; i++) {
            if(hook_entry_is(json_array_get(parent_hook_data, i), child_topic_name, child_id)) {
                return TRUE;
            }
        }
    } else if(json_is_object(parent_hook_data)) {
        if(hook_entry_is(json_object_get(parent_hook_data, child_id), child_topic_name, child_id)) {
            return TRUE;
        }
    }
    return (treedb_get_node(tranger, treedb_name, child_topic_name, child_id) != child_node)?
        TRUE : FALSE;
}

/***************************************************************************
 *  Does the child's fkey data name the parent `pref` refers to?
 *  The shape _link_nodes() writes: the string itself, one of the strings
 *  of the array, or a key of the dict.
 ***************************************************************************/
PRIVATE BOOL child_data_names_parent(
    json_t *child_data,     // NOT owned
    const char *pref
)
{
    switch(json_typeof(child_data)) { // json_typeof PROTECTED
    case JSON_STRING:
        return strcmp(json_string_value(child_data), pref)==0;
    case JSON_ARRAY:
        {
            int idx; json_t *data;
            json_array_foreach(child_data, idx, data) {
                if(json_typeof(data)==JSON_STRING &&
                        strcmp(pref, json_string_value(data))==0) {
                    return TRUE;
                }
            }
            return FALSE;
        }
    case JSON_OBJECT:
        return kw_has_key(child_data, pref);
    default:
        return FALSE;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int _unlink_nodes(
    hgobj gobj,
    json_t *tranger,
    const char *hook_name,
    json_t *parent_node,    // NOT owned
    json_t *child_node,     // NOT owned
    node_write_t *write     // optional: keeps the fkey the unlink moves
)
{
    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!node_is_pure(parent_node)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot unlink nodes, Not a pure node",
            NULL
        );
        trace_node(tranger, parent_node, "Not a pure node");
        return -1;
    }

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!node_is_pure(child_node)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot unlink nodes, Not a pure node",
            NULL
        );
        trace_node(tranger, child_node, "Not a pure node");
        return -1;
    }

    /*---------------------------------------*
     *  Check self link
     *---------------------------------------*/
    if(parent_node == child_node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot unlink self node",
            "parent_topic", "%s", node_md_str(parent_node, "topic_name"),
            "parent_id",    "%s", kw_get_str(gobj, parent_node, "id", "", 0),
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *  Check treedb_name's
     *--------------------------------------------------*/
    const char *parent_node_treedb_name = node_md_str(parent_node, "treedb_name");
    const char *treedb_name = node_md_str(child_node, "treedb_name");
    if(strcmp(parent_node_treedb_name, treedb_name)!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot link node's of different treedb",
            "treedb_parent","%s", parent_node_treedb_name,
            "treedb_child", "%s", treedb_name,
            NULL
        );
        return -1;
    }

    /*---------------------------------------*
     *  Check parent has `hook_name` field
     *---------------------------------------*/
    json_t *parent_hook_data = kw_get_dict_value(gobj, parent_node, hook_name, 0, 0);
    if(!parent_hook_data) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "hook field not found",
            "parent_topic", "%s", node_md_str(parent_node, "topic_name"),
            "parent_id",    "%s", kw_get_str(gobj, parent_node, "id", "", 0),
            "hook_name",    "%s", hook_name,
            NULL
        );
        trace_node(tranger, parent_node, "hook field not found");
        return -1;
    }

    /*--------------------------------------------------*
     *  Get info of parent/child from their metadata
     *--------------------------------------------------*/
    const char *parent_topic_name = node_md_str(parent_node, "topic_name");
    json_t *hook_col_desc = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", parent_topic_name, "cols", hook_name);

    const char *child_topic_name = node_md_str(child_node, "topic_name");

    /*----------------------*
     *      Get hook desc
     *----------------------*/
    json_t *hook_desc = kw_get_dict(gobj, hook_col_desc, "hook", 0, 0);
    if(!hook_desc) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "hook field not define topic desc",
            "topic_name",   "%s", parent_topic_name,
            "hook",         "%s", hook_name,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *  Check that this child topic is in the hook desc
     *
     *  Child topic name must be defined in hook links
     *  with his child_field (fkey or hook)
     *--------------------------------------------------*/
    const char *child_field = json_string_value(json_object_get(hook_desc, child_topic_name));
    if(!child_field) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic child not defined in hook desc links",
            "topic_name",   "%s", parent_topic_name,
            "hook",         "%s", hook_name,
            "hook_desc",    "%j", hook_desc,
            "child_topic",  "%s", child_topic_name,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *      Get ids
     *--------------------------------------------------*/
    const char *parent_id = kw_get_str(gobj, parent_node, "id", 0, 0);
    if(!parent_id) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Parent 'id' not found",
            "parent_topic", "%s", parent_topic_name,
            NULL
        );
        trace_node(tranger, parent_node, "Parent 'id' not found");
        return -1;
    }
    const char *child_id = kw_get_str(gobj, child_node, "id", 0, 0);
    if(!child_id) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Child 'id' not found",
            "child_topic",  "%s", child_topic_name,
            NULL
        );
        trace_node(tranger, child_node, "Child 'id' not found");
        return -1;
    }

    /*--------------------------------------------------*
     *  Reverse - child container with info of parent
     *--------------------------------------------------*/
    json_t *child_col_flag = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", child_topic_name, "cols", child_field, "flag");
    if(!child_col_flag) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "field child not define topic desc",
            "topic_name",   "%s", child_topic_name,
            "field",        "%s", child_field,
            NULL
        );
    }

    BOOL is_child_hook = FALSE;
    if(kw_has_word(gobj, child_col_flag, "hook", 0)) {
        is_child_hook = TRUE;
    }

    json_t *child_data = kw_get_dict_value(gobj, child_node, child_field, 0, 0);
    if(!child_data) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "field not found in the node 6",
            "topic_name",   "%s", child_topic_name,
            "field",        "%s", child_field,
            NULL
        );
        trace_node(tranger, child_node, "field not found in the node 6");
        return -1;
    }

    /*--------------------------------------------------*
     *      Checks
     *--------------------------------------------------*/
    switch(json_typeof(parent_hook_data)) { // json_typeof PROTECTED
    case JSON_ARRAY:
        break;
    case JSON_OBJECT:
        break;
    default:
        gobj_log_error(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "wrong parent hook type",
            "parent_topic_name",    "%s", parent_topic_name,
            "child_topic_name",     "%s", child_topic_name,
            "link",                 "%s", hook_name,
            NULL
        );
        return -1;
    }

    switch(json_typeof(child_data)) { // json_typeof PROTECTED
    case JSON_ARRAY:
        break;
    case JSON_OBJECT:
        break;
    case JSON_STRING:
        if(!is_child_hook) {
            break;
        }
        __attribute__((fallthrough));
    default:
        gobj_log_error(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "wrong child hook type",
            "parent_topic_name",    "%s", parent_topic_name,
            "child_topic_name",     "%s", child_topic_name,
            "child_field",          "%s", child_field,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *  Is there a link to undo? The child's reference is the half that
     *  is persisted, so it decides: a child that does not name this
     *  parent is not unlinked from it. Nothing moves, no event, no save.
     *  Said before anything is touched, because the parent's hook is
     *  emptied below on the strength of it.
     *--------------------------------------------------*/
    char pref[TREEDB_REF_MAX];
    if(build_ref(gobj, pref, sizeof(pref), parent_topic_name, parent_id, hook_name)<0) {
        return -1;  // Error already logged
    }
    if(!child_data_names_parent(child_data, pref)) {
        log_data_fault(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "Cannot unlink, the child does not hang from that parent",
            "parent_topic_name",    "%s", parent_topic_name,
            "hook_name",            "%s", hook_name,
            "parent_id",            "%s", parent_id,
            "child_topic_name",     "%s", child_topic_name,
            "child_id",             "%s", child_id,
            "child_field",          "%s", child_field,
            "parent_ref",           "%s", pref,
            "child_data",           "%j", child_data,
            NULL
        );
        return -1;
    }

    /*--------------------------------------------------*
     *  The column this unlink moves, and the place of the
     *  child in the hook of the parent (below), kept for
     *  the write that takes it back if its save fails
     *--------------------------------------------------*/
    if(write && !is_child_hook) {
        keep_node_fkey(write, child_node, child_field);
    } else {
        write = NULL;
    }

    /*--------------------------------------------------*
     *  In parent hook data: save child content
     *--------------------------------------------------*/
    switch(json_typeof(parent_hook_data)) { // json_typeof PROTECTED
    case JSON_ARRAY:
        {
            if(is_child_hook) {
                // link: json_array_append(parent_hook_data, child_data);
                BOOL found = FALSE;
                int idx; json_t *data;
                json_array_foreach(parent_hook_data, idx, data) {
                    if(child_data == data) {
                        json_array_remove(parent_hook_data, idx);
                        found = TRUE;
                        break;
                    }
                }
                if(!found) {
                    gobj_log_error(gobj, 0,
                        "function",             "%s", __FUNCTION__,
                        "msgset",               "%s", MSGSET_TREEDB,
                        "msg",                  "%s", "Child data not found in list parent hook",
                        "parent_topic_name",    "%s", parent_topic_name,
                        "hook_name",            "%s", hook_name,
                        "parent_id",            "%s", parent_id,
                        "child_topic_name",     "%s", child_topic_name,
                        "child_id",             "%s", child_id,
                        "child_field",          "%s", child_field,
                        NULL
                    );
                }
            } else {
                // link: json_array_append(parent_hook_data, child_node);
                BOOL found = FALSE;
                int idx; json_t *data;
                json_array_foreach(parent_hook_data, idx, data) {
                    if(child_node == data) {
                        if(write) {
                            keep_hook_position(write, pref, (size_t)idx, parent_node);
                        }
                        json_array_remove(parent_hook_data, idx);
                        found = TRUE;
                        break;
                    }
                }
                if(!found && !child_absence_expected(
                        tranger, treedb_name, parent_hook_data, child_node, child_topic_name, child_id)) {
                    gobj_log_error(gobj, 0,
                        "function",             "%s", __FUNCTION__,
                        "msgset",               "%s", MSGSET_TREEDB,
                        "msg",                  "%s", "Child data not found in list parent hook",
                        "parent_topic_name",    "%s", parent_topic_name,
                        "hook_name",            "%s", hook_name,
                        "parent_id",            "%s", parent_id,
                        "child_topic_name",     "%s", child_topic_name,
                        "child_id",             "%s", child_id,
                        "child_field",          "%s", child_field,
                        NULL
                    );
                }
            }
        }
        break;
    case JSON_OBJECT:
        {
            if(is_child_hook) {
                char child_key[TREEDB_REF_MAX];
                snprintf(child_key, sizeof(child_key), "%s~%s~%s",
                    child_topic_name,
                    child_id,
                    child_field
                );
                json_object_del(parent_hook_data, child_key);
            } else if(dict_hook_slot_taken(parent_hook_data, child_topic_name, child_id)) {
                gobj_log_error(gobj, 0,
                    "function",             "%s", __FUNCTION__,
                    "msgset",               "%s", MSGSET_TREEDB,
                    "msg",                  "%s", "Child data not found in dict parent hook: its slot holds a node of another topic",
                    "parent_topic_name",    "%s", parent_topic_name,
                    "hook_name",            "%s", hook_name,
                    "parent_id",            "%s", parent_id,
                    "child_topic_name",     "%s", child_topic_name,
                    "child_id",             "%s", child_id,
                    "child_field",          "%s", child_field,
                    NULL
                );
            } else if(json_object_get(parent_hook_data, child_id) == child_node) {
                if(write) {
                    size_t pos = 0;
                    const char *key; json_t *v;
                    json_object_foreach(parent_hook_data, key, v) {
                        if(strcmp(key, child_id)==0) {
                            keep_hook_position(write, pref, pos, parent_node);
                            break;
                        }
                        pos++;
                    }
                }
                json_object_del(parent_hook_data, child_id);
            } else if(!child_absence_expected(
                    tranger, treedb_name, parent_hook_data, child_node, child_topic_name, child_id)) {
                /*
                 *  The slot is removed by pointer only: when it holds
                 *  ANOTHER instance of the child, that instance names
                 *  the parent itself and stays (it used to be removed
                 *  with it, still naming the parent).
                 */
                gobj_log_error(gobj, 0,
                    "function",             "%s", __FUNCTION__,
                    "msgset",               "%s", MSGSET_TREEDB,
                    "msg",                  "%s", "Child data not found in dict parent hook",
                    "parent_topic_name",    "%s", parent_topic_name,
                    "hook_name",            "%s", hook_name,
                    "parent_id",            "%s", parent_id,
                    "child_topic_name",     "%s", child_topic_name,
                    "child_id",             "%s", child_id,
                    "child_field",          "%s", child_field,
                    NULL
                );
            }
        }
        break;
    default:
        break;
    }
    if(!is_child_hook) {
        drop_child_from_other_instances(
            gobj, tranger, treedb_name, parent_topic_name, parent_id, hook_name,
            parent_node, child_node, child_id, write, pref
        );
    }

    /*--------------------------------------------------*
     *  In child field: remove the parent ref (it is there, see above)
     *--------------------------------------------------*/
    switch(json_typeof(child_data)) { // json_typeof PROTECTED
    case JSON_STRING:
        json_object_set_new(child_node, child_field, json_string(""));
        break;
    case JSON_ARRAY:
        {
            int idx; json_t *data;
            json_array_foreach(child_data, idx, data) {
                if(json_typeof(data)==JSON_STRING &&
                        strcmp(pref, json_string_value(data))==0) {
                    json_array_remove(child_data, idx);
                    break;
                }
            }
        }
        break;
    case JSON_OBJECT:
        json_object_del(child_data, pref);
        break;

    default:
        break;
    }

    /*--------------------------------------------------*
     *      Call Callback (see publish_treedb_event)
     *      Not even built when muted: told again by the delete
     *--------------------------------------------------*/
    if(events_muted_treedb && get_treedb(tranger, treedb_name) == events_muted_treedb) {
        return 0;
    }
    const char *operation;
    json_t *kw_event = unlink_event(
        gobj, tranger, treedb_name, hook_name, parent_node, child_node, &operation
    );
    publish_treedb_event(
        gobj,
        tranger,
        treedb_name,
        parent_topic_name,
        operation,
        kw_event
    );

    return 0;
}

/***************************************************************************
 *  The event of an unlink (_unlink_nodes()): EV_TREEDB_NODE_UNLINKED with
 *  the whole relationship, or, without TREEDB_CALLBACK_LINK_EVENTS, the
 *  backward compatible EV_TREEDB_NODE_UPDATED of the PARENT only. Return
 *  its kw (YOURS), and its operation in `operation`. It is told on the
 *  topic of the parent.
 ***************************************************************************/
PRIVATE json_t *unlink_event(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *hook_name,
    json_t *parent_node,    // NOT owned
    json_t *child_node,     // NOT owned
    const char **operation
)
{
    treedb_callback_flag_t flags = (treedb_callback_flag_t)json_integer_value(
        json_object_get(get_treedb(tranger, treedb_name), "__treedb_callback_flags__")
    );
    if(flags & TREEDB_CALLBACK_LINK_EVENTS) {
        *operation = EV_TREEDB_NODE_UNLINKED;
        return json_pack("{s:s, s:s, s:s, s:s, s:s}",
            "hook_name", hook_name,
            "parent_topic_name", node_md_str(parent_node, "topic_name"),
            "child_topic_name", node_md_str(child_node, "topic_name"),
            "parent_id", kw_get_str(gobj, parent_node, "id", "", 0),
            "child_id", kw_get_str(gobj, child_node, "id", "", 0)
        );
    }
    *operation = EV_TREEDB_NODE_UPDATED;
    return json_incref(parent_node);
}

/***************************************************************************
 *  Unlink the child from the parent that one of its fkey refs names.
 *  `write` (optional) keeps what the unlink moves, to take it back: the
 *  column of the link, or every fkey column when a stale ref goes (it may
 *  be in any of them).
 *
 *  A ref whose parent is nowhere is a stale ref: it is only removed from
 *  the child. Nothing is saved here. Return 0 or -1 (error logged).
 ***************************************************************************/
PRIVATE int unlink_child_from_parent_ref(
    hgobj gobj,
    json_t *tranger,
    json_t *node,       // NOT owned, pure node: the child
    const char *ref,
    node_write_t *write // optional: keeps the fkey and the place the unlink frees
)
{
    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", 0, 0);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);
    const char *child_id = kw_get_str(gobj, node, "id", "", 0);

    char parent_topic_name[NAME_MAX];
    char parent_id[NAME_MAX];
    char hook_name[NAME_MAX];
    if(!decode_parent_ref(
        ref,
        parent_topic_name, sizeof(parent_topic_name),
        parent_id, sizeof(parent_id),
        hook_name, sizeof(hook_name)
    )) {
        gobj_log_error(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "Wrong parent reference: must be \"parent_topic_name^parent_id^hook_name\"",
            "ref",                  "%s", ref,
            NULL
        );
        return -1;
    }

    /*
     *  A ref to a hook the parent's topic no longer has, or that no longer
     *  hooks this child's topic: what a renamed or removed hook leaves in
     *  every child. It hangs from nothing -- the loader ignores it -- and
     *  unlinking it failed on the missing hook, so the node could be neither
     *  relinked, cleaned nor force-deleted (up to 7.24.1;
     *  3fea635f3 made the unlink refuse where it used to go through). Such
     *  a ref is stale: it is removed from the child, with a warning.
     */
    json_t *hook_links = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", parent_topic_name, "cols", hook_name, "hook");
    if(!json_object_get(hook_links, topic_name)) {
        gobj_log_warning(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "Parent ref names a hook that no longer exists",
            "topic_name",           "%s", topic_name,
            "id",                   "%s", child_id,
            "parent_topic_name",    "%s", parent_topic_name,
            "hook_name",            "%s", hook_name,
            "ref",                  "%s", ref,
            NULL
        );
        if(write) {
            keep_node_fkeys(gobj, tranger, write, node, NULL);
        }
        search_and_remove_wrong_up_ref(
            gobj,
            tranger,
            node,
            topic_name,
            ref
        );
        return 0;
    }

    /*
     *  The hook exists and hooks this topic, but through ANOTHER column of
     *  the child: a schema re-pointed it.
     *  The ref left in the old column is just as stale -- the unlink reads
     *  the column the hook fills now, does not find it there and refuses,
     *  and a forced delete failed for ever.
     */
    const char *child_field = json_string_value(json_object_get(hook_links, topic_name));
    json_t *child_field_data = child_field? json_object_get(node, child_field): NULL;
    json_t *field_refs = child_field_data? get_fkey_refs(child_field_data): json_array();
    BOOL in_its_column = FALSE;
    int idx_ref; json_t *jn_ref;
    json_array_foreach(field_refs, idx_ref, jn_ref) {
        if(strcmp(json_string_value(jn_ref), ref)==0) {
            in_its_column = TRUE;
            break;
        }
    }
    JSON_DECREF(field_refs)
    if(!in_its_column) {
        gobj_log_warning(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "Parent ref names a hook that fills another column",
            "topic_name",           "%s", topic_name,
            "id",                   "%s", child_id,
            "parent_topic_name",    "%s", parent_topic_name,
            "hook_name",            "%s", hook_name,
            "hook_column",          "%s", child_field? child_field: "",
            "ref",                  "%s", ref,
            NULL
        );
        if(write) {
            keep_node_fkeys(gobj, tranger, write, node, NULL);
        }
        search_and_remove_wrong_up_ref(
            gobj,
            tranger,
            node,
            topic_name,
            ref
        );
        return 0;
    }

    /*
     *  The fkey ref carries only parent_id, not the pkey2/version,
     *  so a child hooked on a non-primary parent-version must be
     *  located across all instances; unlinking the primary alone
     *  would leave a stale hook entry on the real version-instance.
     */
    json_t *parent_node = treedb_get_node( // primary, NOT YOURS
        tranger,
        treedb_name,
        parent_topic_name,
        parent_id
    );
    json_t *holder = NULL;
    if(parent_node &&
            parent_hook_holds_child(gobj, parent_node, hook_name, node, child_id)) {
        holder = parent_node;
    }
    if(!holder) {
        holder = find_parent_version_holding_child(
            gobj,
            tranger,
            treedb_name,
            parent_topic_name,
            parent_id,
            hook_name,
            node,           // NOT owned
            child_id
        );
    }
    if(!holder) {
        /*
         *  No instance's hook holds the child: fall back to the primary,
         *  and let _unlink_nodes() say whether the reference names it.
         */
        holder = parent_node;
    }
    if(holder) {
        return _unlink_nodes(
            gobj,
            tranger,
            hook_name,
            holder,         // NOT owned
            node,           // NOT owned
            write
        );
    }

    if(write) {
        keep_node_fkeys(gobj, tranger, write, node, NULL);
    }
    search_and_remove_wrong_up_ref(
        gobj,
        tranger,
        node,
        topic_name,
        ref
    );
    return 0;
}

/***************************************************************************
 *  The unlinks treedb_clean_node() makes, in memory only: `*p_to_save`
 *  says whether the node has to be saved. `write` (optional) keeps what
 *  the unlinks move, as they move it: the fkey columns, and the places
 *  they free in the hooks of the parents. Nothing is copied up front.
 ***************************************************************************/
PRIVATE int clean_node_in_memory(
    json_t *tranger,
    json_t *node,       // NOT owned, pure node
    BOOL *p_to_save,
    node_write_t *write // optional: keeps what the unlinks move
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        return -1;
    }

    /*-------------------------------*
     *      Get node info
     *-------------------------------*/
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);

    int ret = 0;
    BOOL to_save = FALSE;
    json_t *up_refs = get_node_up_refs(gobj, tranger, node);
    if(json_array_size(up_refs)>0) {
        int idx; json_t *old_fkey;
        json_array_foreach(up_refs, idx, old_fkey) {
            ret += unlink_child_from_parent_ref(
                gobj,
                tranger,
                node,
                json_string_value(old_fkey),
                write
            );
        }

        /*
         *  Re-checks up links
         */
        json_t *up_refs_ = get_node_up_refs(gobj, tranger, node);
        if(json_array_size(up_refs_)>0) {
            ret += -1;
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot clean the links",
                "topic_name",   "%s", topic_name,
                NULL
            );
        } else {
            to_save = TRUE;
        }
        JSON_DECREF(up_refs_)
    }

    *p_to_save = to_save;

    JSON_DECREF(up_refs)
    return ret;
}

/***************************************************************************
 *  Remove every link of the node (its fkeys), and save it (`save`). The
 *  unlinks move in memory first: when one fails, or the save does, they
 *  are all taken back, and their events are never told (see
 *  begin_node_write).
 ***************************************************************************/
PUBLIC int treedb_clean_node(
    json_t *tranger,
    json_t *node,       // NOT owned, pure node
    BOOL save
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    node_write_t write;
    begin_node_write(gobj, tranger, node, &write);
    BOOL to_save = FALSE;
    int ret = clean_node_in_memory(tranger, node, &to_save, &write);
    return end_node_write(gobj, tranger, node, &write, ret==0, save && to_save);
}

/***************************************************************************
 *  The links treedb_autolink() makes, in memory only, on a pure node whose
 *  files are stored: `*p_to_save` says whether the node has to be saved.
 *  `write` keeps what the links move, to take it back.
 *
 *  A ref is linked through the hook it names, and that hook must fill the
 *  column the ref arrives in (link_child_to_parent_ref()), as
 *  treedb_replace_links() asks: a ref whose hook fills ANOTHER column is
 *  refused, and nothing moves for it.
 ***************************************************************************/
PRIVATE int autolink_in_memory(
    json_t *tranger,
    json_t *node,           // NOT owned, pure node
    json_t *kw,             // owned
    BOOL *p_to_save,
    node_write_t *write
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*-------------------------------*
     *      Get node info
     *-------------------------------*/
    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", 0, 0);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    if(!cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(kw)
        return -1;
    }

    BOOL to_save = FALSE;

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_fkey = kw_has_word(gobj, desc_flag, "fkey", 0)?TRUE:FALSE;
        if(!is_fkey) {
            continue; // Not a fkey, continue
        }

        /*
         *  HERE only fkeys
         *  link fkeys
         */
        json_t *fv = kw_get_dict_value(gobj, kw, col_name, 0, 0); // NOT yours
        if(!fv) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "fkey empty",
                "topic_name",   "%s", topic_name,
                "treedb_name",  "%s", treedb_name,
                "col",          "%s", col_name,
                "id",           "%s", kw_get_str(gobj, kw, "id", "", 0),
                NULL
            );
            continue;
        }
        json_t *jn_fkeys = filtra_fkeys(
            topic_name,
            col_name,
            "list",
            fv,
            FALSE
        );
        if(!jn_fkeys) {
            // Error already logged
            JSON_DECREF(cols)
            JSON_DECREF(kw)
            return -1;
        }

        /*-------------------------------*
         *      Add new links
         *-------------------------------*/
        int idx;
        json_t *new_fkey;
        json_array_foreach(jn_fkeys, idx, new_fkey) {
            // **FKEY**
            if(link_child_to_parent_ref(
                gobj,
                tranger,
                node,           // NOT owned
                col_name,
                json_string_value(new_fkey),
                write
            )<0) {
                // Error already logged
                json_decref(jn_fkeys);
                json_decref(cols);
                JSON_DECREF(kw)
                return -1;
            }
            to_save = TRUE;
        }
        json_decref(jn_fkeys);
    }

    *p_to_save = to_save;

    JSON_DECREF(cols)
    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Link the node to the parents its fkey fields in `kw` name, and save
 *  it (`save`). The links move in memory first: when one fails, or the
 *  save does, they are all taken back, and their events are never told
 *  (see begin_node_write). A ref whose hook fills another column than the
 *  one it arrives in is refused (see autolink_in_memory()).
 ***************************************************************************/
PUBLIC int treedb_autolink( // use fkeys fields of kw to auto-link
    json_t *tranger,
    json_t *node,           // NOT owned, pure node
    json_t *kw, // owned
    BOOL save
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        JSON_DECREF(kw)
        return -1;
    }

    if(refuse_fkey_ref_with_nul(gobj, tranger,
            kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0),
            kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0),
            kw) < 0) {
        JSON_DECREF(kw)
        return -1;  // Error already logged
    }

    /*
     *  A 'file' column may still hold a bare id here (idempotent
     *  otherwise). Stored BEFORE the write opens: storing may write an
     *  asset node, a write of its own, told when it lands, whatever the
     *  autolink does after.
     */
    if(treedb_store_files(
        tranger,
        kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0),
        kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0),
        kw
    )<0) {
        // Error already logged
        JSON_DECREF(kw)
        return -1;
    }

    node_write_t write;
    begin_node_write(gobj, tranger, node, &write);
    keep_node_fkeys(gobj, tranger, &write, node, kw);
    BOOL to_save = FALSE;
    int ret = autolink_in_memory(tranger, node, kw, &to_save, &write);
    return end_node_write(gobj, tranger, node, &write, ret==0, save && to_save);
}

/***************************************************************************
 *  Link the child to the parent that a ref of its fkey column names.
 *
 *  The link is made by the hook the REF names, not by the column the ref
 *  arrived in: a ref whose hook does not link this topic into this very
 *  column would land in another one, so it is refused.
 *
 *  Nothing is saved here. `write` (optional) keeps what the link moves,
 *  to take it back. Return 0 or -1 (error logged).
 ***************************************************************************/
PRIVATE int link_child_to_parent_ref(
    hgobj gobj,
    json_t *tranger,
    json_t *node,       // NOT owned, pure node: the child
    const char *col_name,
    const char *ref,
    node_write_t *write // optional
)
{
    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0);

    char parent_topic_name[NAME_MAX];
    char parent_id[NAME_MAX];
    char hook_name[NAME_MAX];
    if(!decode_parent_ref(
        ref,
        parent_topic_name, sizeof(parent_topic_name),
        parent_id, sizeof(parent_id),
        hook_name, sizeof(hook_name)
    )) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Wrong parent reference: must be \"parent_topic_name^parent_id^hook_name\"",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            "ref",          "%s", ref,
            NULL
        );
        return -1;
    }

    json_t *hook_desc = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", parent_topic_name, "cols", hook_name, "hook");
    const char *child_field = NULL;
    if(hook_desc) {
        child_field = json_string_value(json_object_get(hook_desc, topic_name));
    }
    if(!child_field || strcmp(child_field, col_name)!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "fkey reference: its hook does not link into this column",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            "ref",          "%s", ref,
            NULL
        );
        return -1;
    }

    json_t *parent_node = treedb_get_node( // Return is NOT YOURS, pure node
        tranger,
        treedb_name,
        parent_topic_name,
        parent_id
    );
    if(!parent_node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "fkey reference: parent node not found",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            "ref",          "%s", ref,
            NULL
        );
        return -1;
    }

    return _link_nodes(
        gobj,
        tranger,
        hook_name,
        parent_node,    // NOT owned
        node,           // NOT owned
        NULL,
        write
    );
}

/***************************************************************************
 *  Can the child `node` be linked through `col_name` to `ref`? The checks
 *  a link can FAIL on for what a record says -- a malformed ref, a hook
 *  that does not link into this column, a parent that does not exist, the
 *  node itself, a cycle -- asked before anything moves, with the same
 *  messages the link would log. Structural errors of the schema are left
 *  to the link itself.
 ***************************************************************************/
PRIVATE BOOL link_can_be_made(
    hgobj gobj,
    json_t *tranger,
    json_t *node,       // NOT owned, pure node: the child
    const char *col_name,
    const char *ref
)
{
    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0);

    char parent_topic_name[NAME_MAX];
    char parent_id[NAME_MAX];
    char hook_name[NAME_MAX];
    if(!decode_parent_ref(
        ref,
        parent_topic_name, sizeof(parent_topic_name),
        parent_id, sizeof(parent_id),
        hook_name, sizeof(hook_name)
    )) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Wrong parent reference: must be \"parent_topic_name^parent_id^hook_name\"",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            "ref",          "%s", ref,
            NULL
        );
        return FALSE;
    }

    json_t *hook_desc = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", parent_topic_name, "cols", hook_name, "hook");
    const char *child_field = hook_desc? json_string_value(json_object_get(hook_desc, topic_name)) : NULL;
    if(!child_field || strcmp(child_field, col_name)!=0) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "fkey reference: its hook does not link into this column",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            "ref",          "%s", ref,
            NULL
        );
        return FALSE;
    }

    json_t *parent_node = treedb_get_node( // Return is NOT YOURS, pure node
        tranger,
        treedb_name,
        parent_topic_name,
        parent_id
    );
    if(!parent_node) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "fkey reference: parent node not found",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            "ref",          "%s", ref,
            NULL
        );
        return FALSE;
    }
    if(parent_node == node) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot link self node",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            "ref",          "%s", ref,
            NULL
        );
        return FALSE;
    }
    if(link_would_close_cycle(
        gobj, tranger, treedb_name, hook_name, hook_desc, parent_node, node
    )) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot link, the link would close a cycle in the hook",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            "ref",          "%s", ref,
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Replace the node's links by the ones kw's fkey columns name, touching
 *  only what differs. treedb_clean_node() + treedb_autolink() got there by
 *  unlinking EVERY link and linking again: a link that did not change was
 *  published as broken and remade, and a ref that failed after the clean
 *  had already cost the node every link it had.
 *
 *  A column kw does not carry is an empty one, as it always was for an
 *  autolink. A column is replaced WHOLE or not at all: every new link is
 *  checked before any old one is undone, and a column with one link that
 *  cannot be made keeps the links it has. Unlinking first and failing
 *  after left the child orphaned on disk, UNLINKED published and no
 *  LINKED, for a refusal (up to 7.24.1). The caller saves
 *  the record anyway, because a link can be repaired later and a lost
 *  record cannot. A column whose value cannot be read as refs keeps the
 *  links it has too.
 *
 *  In memory only, on a pure node whose files are stored: `*p_changed`
 *  says whether the node has to be saved. `write` keeps what the links
 *  move, to take it back.
 *
 *  Return 0, or -1 if some link failed (every failure logged).
 ***************************************************************************/
PRIVATE int replace_links_in_memory(
    hgobj gobj,
    json_t *tranger,
    json_t *node,   // NOT owned, pure node
    json_t *kw,     // NOT owned
    BOOL *p_changed,
    node_write_t *write
)
{
    *p_changed = FALSE;

    /*-------------------------------*
     *      Get node info
     *-------------------------------*/
    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0);

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    if(!cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return -1;
    }

    int ret = 0;
    BOOL changed = FALSE;

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        if(!kw_has_word(gobj, desc_flag, "fkey", 0)) {
            continue;
        }

        json_t *cur_value = json_object_get(node, col_name);
        if(!cur_value) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "field not found in the node",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "col",          "%s", col_name,
                NULL
            );
            ret = -1;
            continue;
        }

        json_t *new_value = json_object_get(kw, col_name);
        json_t *new_refs;
        if(json_absent(new_value)) {
            /*
             *  A record with no value for the fkey has no parent there. Said
             *  only when that drops links the node has: a record of a node
             *  that never had any is a valid record.
             */
            json_t *had_refs = get_fkey_refs(cur_value);
            if(json_array_size(had_refs) > 0) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "fkey absent in the record: the links it had are dropped",
                    "topic_name",   "%s", topic_name,
                    "treedb_name",  "%s", treedb_name,
                    "col",          "%s", col_name,
                    "id",           "%s", kw_get_str(gobj, node, "id", "", 0),
                    "links",        "%j", had_refs,
                    NULL
                );
            }
            JSON_DECREF(had_refs)
            new_refs = json_array();
        } else {
            new_refs = filtra_fkeys(topic_name, col_name, "list", new_value, FALSE);
            if(!new_refs) {
                // Error already logged: the column keeps the links it has
                ret = -1;
                continue;
            }
        }

        json_t *cur_refs = get_fkey_refs(cur_value);

        /*
         *  Every NEW link must be possible before an old one is undone
         */
        BOOL column_ok = TRUE;
        int idx; json_t *jn_ref;
        json_array_foreach(new_refs, idx, jn_ref) {
            const char *ref = json_string_value(jn_ref);
            if(json_str_in_list(gobj, cur_refs, ref, FALSE)) {
                continue;
            }
            if(!link_can_be_made(gobj, tranger, node, col_name, ref)) {
                column_ok = FALSE;  // Error already logged
            }
        }
        if(!column_ok) {
            ret = -1;
            JSON_DECREF(cur_refs)
            JSON_DECREF(new_refs)
            continue;
        }

        /*
         *  Unlink first: a single-valued column has room for one parent,
         *  and a link writes over the old ref without unhooking it.
         */
        json_array_foreach(cur_refs, idx, jn_ref) {
            const char *ref = json_string_value(jn_ref);
            if(json_str_in_list(gobj, new_refs, ref, FALSE)) {
                continue;
            }
            if(unlink_child_from_parent_ref(gobj, tranger, node, ref, write)<0) {
                ret = -1;   // Error already logged
            } else {
                changed = TRUE;
            }
        }

        json_t *done = json_array();
        json_array_foreach(new_refs, idx, jn_ref) {
            const char *ref = json_string_value(jn_ref);
            if(json_str_in_list(gobj, cur_refs, ref, FALSE) ||
                    json_str_in_list(gobj, done, ref, FALSE)) {
                continue;
            }
            json_array_append(done, jn_ref);
            if(link_child_to_parent_ref(gobj, tranger, node, col_name, ref, write)<0) {
                ret = -1;   // Error already logged
            } else {
                changed = TRUE;
            }
        }

        JSON_DECREF(done)
        JSON_DECREF(cur_refs)
        JSON_DECREF(new_refs)
    }

    *p_changed = changed;
    JSON_DECREF(cols)
    return ret;
}

/***************************************************************************
 *  Replace the node's links by the ones kw's fkey columns name (see
 *  replace_links_in_memory()), and save it (`save`) when a link moved.
 *  A save that fails takes every link of the call back, and tells none of
 *  them (see begin_node_write).
 *
 *  Return 0, or -1 if some link failed or the save failed (every failure
 *  logged).
 ***************************************************************************/
PUBLIC int treedb_replace_links(
    json_t *tranger,
    json_t *node,   // NOT owned, pure node
    json_t *kw,     // owned
    BOOL save
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        JSON_DECREF(kw)
        return -1;
    }

    if(refuse_fkey_ref_with_nul(gobj, tranger,
            kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0),
            kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0),
            kw) < 0) {
        JSON_DECREF(kw)
        return -1;  // Error already logged
    }

    /*
     *  A 'file' column may still hold a bare id here (idempotent
     *  otherwise). Stored before the write opens (see prepare_node_update).
     */
    if(treedb_store_files(
        tranger,
        kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0),
        kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0),
        kw
    )<0) {
        // Error already logged
        JSON_DECREF(kw)
        return -1;
    }

    node_write_t write;
    begin_node_write(gobj, tranger, node, &write);
    keep_node_fkeys(gobj, tranger, &write, node, NULL);
    BOOL changed = FALSE;
    int ret = replace_links_in_memory(gobj, tranger, node, kw, &changed, &write);
    if(end_node_write(gobj, tranger, node, &write, TRUE, save && changed)<0) {
        ret = -1;   // Error already logged
    }

    JSON_DECREF(kw)
    return ret;
}

/***************************************************************************
 *  Write the record `kw` over `node` as ONE write: its fields (as
 *  treedb_update_node() does, unless `with_fields` is FALSE), its links
 *  replaced by the ones its fkey columns name (treedb_replace_links()),
 *  and a save, always. It is what an update-node with `autolink` does.
 *
 *  A failed save takes the whole write back, and none of its events is
 *  told. 7.25.4 (C_NODE) made three calls -- an update without save, the
 *  links without save, a save -- and a failed save took nothing back:
 *  memory kept the fields and the links, and the link events had been
 *  told.
 *
 *  A link that cannot be made does not cost the record its save: a link
 *  can be repaired later, a lost record cannot. `*links_refused` says so.
 *
 *  Return the node (NOT yours), or NULL when the update is refused or the
 *  save fails (error logged): then nothing moved.
 ***************************************************************************/
PUBLIC json_t *treedb_update_node_and_links( // WARNING Return is NOT YOURS, pure node
    json_t *tranger,
    json_t *node,       // NOT owned, pure node
    json_t *kw,         // owned
    BOOL with_fields,   // FALSE: the links alone (a node just created from kw)
    BOOL *links_refused // optional
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(links_refused) {
        *links_refused = FALSE;
    }

    /*
     *  The links are the ones its fkey columns name, with fields or not: a
     *  ref with a NUL is refused before anything moves
     */
    if(refuse_fkey_ref_with_nul(gobj, tranger,
            kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0),
            kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0),
            kw) < 0) {
        JSON_DECREF(kw)
        return 0;   // Error already logged
    }

    json_t *updates = prepare_node_update(gobj, tranger, node, kw, TRUE, with_fields);
    if(!updates) {
        // Error already logged
        JSON_DECREF(kw)
        return 0;
    }

    node_write_t write;
    begin_node_write(gobj, tranger, node, &write);
    keep_node_fkeys(gobj, tranger, &write, node, NULL);

    if(with_fields) {
        /*
         *  The links of the 'file' columns, see treedb_update_node()
         */
        BOOL moved = FALSE;
        if(link_file_columns(gobj, tranger, node, kw, FALSE, &moved, &write)<0) {
            // Error already logged
            end_node_write(gobj, tranger, node, &write, FALSE, FALSE);
            JSON_DECREF(updates)
            JSON_DECREF(kw)
            return 0;
        }
        keep_node_fields(&write, node, updates);
        json_object_update(node, updates);
    }
    JSON_DECREF(updates)

    BOOL changed = FALSE;
    if(replace_links_in_memory(gobj, tranger, node, kw, &changed, &write)<0) {
        // Error already logged
        if(links_refused) {
            *links_refused = TRUE;
        }
    }

    if(end_node_write(gobj, tranger, node, &write, TRUE, TRUE)<0) {
        // Error already logged
        JSON_DECREF(kw)
        return 0;
    }

    JSON_DECREF(kw)
    return node;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int treedb_link_nodes(
    json_t *tranger,
    const char *hook_name,
    json_t *parent_node,    // NOT owned, pure node
    json_t *child_node      // NOT owned, pure node
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    /*  The hook name is the caller's (a link-nodes command): a name, read
     *  as a path in the node, before the schema says whether it is one.  */
    if(!col_name_is_identifier(gobj, hook_name, "hook_name", __FUNCTION__)) {
        return -1;  // Error already logged
    }

    /*
     *  A column joins a topic here, and a topic joins a treedb, so this is
     *  where "two columns of a topic (two topics of a treedb) have the same
     *  name" becomes true. It is worth refusing: the name is the key a
     *  schema is rebuilt by, so a duplicate silently drops one of the two
     *  definitions on the next read -- and a save found the other one.
     *  The child itself is no clash: a link already made is made again.
     *  Nor is a child keyed by its qualified id under this parent
     *  (`<parent id>.<name>`): the name is its own there, and the id
     *  migration and the projection link it while a legacy or foreign
     *  twin is still hooked, and take the twin away after.
     */
    const char *child_topic = kw_get_str(gobj, child_node, "__md_treedb__`topic_name", "", 0);
    if(strcmp(kw_get_str(gobj, child_node, "__md_treedb__`treedb_name", "", 0),
            TREEDB_SYSTEM_SCHEMA_NAME)==0 &&
        ((strcmp(child_topic, "cols")==0 && strcmp(hook_name, "cols")==0) ||
         (strcmp(child_topic, "topics")==0 && strcmp(hook_name, "topics")==0))
    ) {
        BOOL is_col = strcmp(child_topic, "cols")==0? TRUE : FALSE;
        const char *child_id = kw_get_str(gobj, child_node, "id", "", 0);
        const char *name = kw_get_str(gobj, child_node, "value", "", 0);
        char owner_id[RECORD_KEY_VALUE_MAX];
        snprintf(owner_id, sizeof(owner_id), "%s.%s",
            kw_get_str(gobj, parent_node, "id", "", 0), name);
        BOOL is_owner = strcmp(owner_id, child_id)==0? TRUE : FALSE;
        json_t *siblings = is_owner? NULL : get_hook_list(
            gobj,
            kw_get_dict_value(gobj, parent_node, hook_name, 0, 0)
        );
        int idx; json_t *sibling;
        json_array_foreach(siblings, idx, sibling) {
            if(strcmp(kw_get_str(gobj, sibling, "id", "", 0), child_id)==0) {
                continue;
            }
            if(strcmp(kw_get_str(gobj, sibling, "value", "", 0), name)==0) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", is_col?
                        "Topic already has a column with this name" :
                        "Treedb already has a topic with this name",
                    is_col? "topic" : "treedb", "%s", is_col?
                        kw_get_str(gobj, parent_node, "value", "", 0) :
                        kw_get_str(gobj, parent_node, "id", "", 0),
                    is_col? "col" : "topic_name", "%s", name,
                    "id",           "%s", child_id,
                    "sibling_id",   "%s", kw_get_str(gobj, sibling, "id", "", 0),
                    NULL
                );
                JSON_DECREF(siblings)
                return -1;
            }
        }
        JSON_DECREF(siblings)
    }

    /*----------------------------*
     *  The link moves the child's fkey and the parents' hooks in memory
     *  first, then saves the child: a save that fails takes the link back
     *  in memory, and its events are never told (see begin_node_write).
     *----------------------------*/
    node_write_t write;
    begin_node_write(gobj, tranger, child_node, &write);
    BOOL child_changed = FALSE;
    int ret = _link_nodes(
        gobj,
        tranger,
        hook_name,
        parent_node,    // NOT owned
        child_node,     // NOT owned
        &child_changed,
        &write
    );

    /*----------------------------*
     *      Save persistent
     *  Only children are saved. A child whose fkey did not move is not:
     *  the link was already written, and saving would append a record
     *  identical to the one on disk.
     *----------------------------*/
    return end_node_write(gobj, tranger, child_node, &write, ret==0, child_changed);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int treedb_unlink_nodes(
    json_t *tranger,
    const char *hook_name,
    json_t *parent_node,    // NOT owned, pure node
    json_t *child_node      // NOT owned, pure node
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!col_name_is_identifier(gobj, hook_name, "hook_name", __FUNCTION__)) {
        return -1;  // Error already logged
    }

    /*----------------------------*
     *  As a link: a save that fails takes the unlink back in memory
     *  (see begin_node_write)
     *----------------------------*/
    node_write_t write;
    begin_node_write(gobj, tranger, child_node, &write);
    int ret = _unlink_nodes(
        gobj,
        tranger,
        hook_name,
        parent_node,    // NOT owned
        child_node,     // NOT owned
        &write
    );

    /*----------------------------*
     *  The link undone is the KEY's: the other instances of the child
     *  that name the parent stop naming it too, each one saved, before
     *  the child -- whose record stays the newest of its key. An unlink
     *  that does not go puts them back, and the newest record of the key
     *  where it was before (remember_newest()).
     *----------------------------*/
    json_t *unrefs = NULL;
    json_t *newest = NULL;
    if(ret == 0) {
        unrefs = unref_other_child_instances(gobj, tranger, hook_name, parent_node, child_node);
        if(json_array_size(unrefs) > 0) {
            newest = json_object();
            remember_newest(tranger, newest, child_node);
        }
        if(unrefs && save_unrefs(gobj, tranger, unrefs)<0) {
            ret = -1;   // Error already logged, the unrefs taken back
        }
    }

    /*----------------------------*
     *      Save persistent
     *  Only children are saved
     *  (end_node_write(), with the
     *  unrefs taken back before the
     *  events of the write are dropped)
     *----------------------------*/
    if(ret == 0) {
        ret = treedb_save_node(tranger, child_node);    // Error already logged
    }
    if(ret < 0) {
        restore_node(gobj, tranger, child_node, &write);
        take_back_unrefs(gobj, tranger, unrefs);    // Errors already logged
        if(newest) {
            save_newest_again(gobj, tranger, newest);   // Errors already logged
        }
    }
    close_node_write(gobj, tranger, &write, ret == 0);
    JSON_DECREF(unrefs)
    JSON_DECREF(newest)
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL id_in_fkeys(const char *id, json_t *jn_fkey_value)
{
    char parent_id[NAME_MAX];

    if(json_is_string(jn_fkey_value)) {
        /*---------------*
            *  fkey: s
            *---------------*/
        const char *ref = json_string_value(jn_fkey_value);
        decode_parent_ref(
            ref,
            0, 0,
            parent_id, sizeof(parent_id),
            0, 0
        );
        if(strcmp(id, parent_id)==0) {
            return TRUE;
        } else {
            return FALSE;
        }

    } else if(json_is_array(jn_fkey_value)) {
        /*---------------*
         *  fkey: list
         *---------------*/
        int idx; json_t *jn_ref;
        json_array_foreach(jn_fkey_value, idx, jn_ref) {
            const char *ref = json_string_value(jn_ref);
            decode_parent_ref(
                ref,
                0, 0,
                parent_id, sizeof(parent_id),
                0, 0
            );
            if(strcmp(id, parent_id)==0) {
                return TRUE;
            }
        }
        return FALSE;

    } else if(json_is_object(jn_fkey_value)) {
        /*---------------*
         *  fkey: dict
         *---------------*/
        const char *ref; json_t *jn_ref;
        json_object_foreach(jn_fkey_value, ref, jn_ref) {
            decode_parent_ref(
                ref,
                0, 0,
                parent_id, sizeof(parent_id),
                0, 0
            );
            if(strcmp(id, parent_id)==0) {
                return TRUE;
            }
        }
        return FALSE;

    } else {
        // What fuck?
        return FALSE;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL match_fkey(json_t *jn_filter_value, json_t *jn_fkey_value)
{
    if(json_is_string(jn_filter_value)) {
        /*---------------------------*
         *  Filter: string
         *  Operation ==
         *---------------------------*/
        const char *id = json_string_value(jn_filter_value);
        BOOL match = id_in_fkeys(id, jn_fkey_value);
        return match;

    } else if(json_is_array(jn_filter_value)) {
        /*---------------------------*
         *  Filter: list
         *  Operation OR
         *---------------------------*/
        if(json_array_size(jn_filter_value)==0) {
            // Empty pass all
            return TRUE;
        }
        BOOL match = FALSE;
        int x; json_t *jn_filter_v;
        json_array_foreach(jn_filter_value, x, jn_filter_v) {
            const char *id = json_string_value(jn_filter_v);    // NULL: of a peer, it is no id
            if(id && id_in_fkeys(id, jn_fkey_value)) {
                match = TRUE;
                break;
            }
        }
        return match;

    } else if(json_is_object(jn_filter_value)) {
        /*---------------------------*
         *  Filter: dict
         *  Operation AND
         *---------------------------*/
        if(json_object_size(jn_filter_value)==0) {
            // Empty pass all
            return TRUE;
        }
        BOOL match = TRUE;
        const char *id; json_t *jn_filter_v;
        json_object_foreach(jn_filter_value, id, jn_filter_v) {
            if(!id_in_fkeys(id, jn_fkey_value)) {
                match = FALSE;
                break;
            }
        }
        return match;

    } else {
        // What merde?
        return FALSE;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL match_hook(json_t *jn_filter_value, json_t *jn_hook_value)
{
    hgobj gobj = 0;

    if(json_is_string(jn_filter_value)) {
        /*---------------------------*
         *  Filter: string
         *  Operation ==
         *---------------------------*/
        const char *id = json_string_value(jn_filter_value);
        BOOL match = kwid_match_id(gobj, jn_hook_value, id);
        return match;

    } else if(json_is_array(jn_filter_value)) {
        /*---------------------------*
         *  Filter: list
         *  Operation OR
         *---------------------------*/
        if(json_array_size(jn_filter_value)==0) {
            // Empty pass all
            return TRUE;
        }
        BOOL match = FALSE;
        int x; json_t *jn_filter_v;
        json_array_foreach(jn_filter_value, x, jn_filter_v) {
            const char *id = json_string_value(jn_filter_v);    // NULL: of a peer, it is no id
            if(id && kwid_match_id(gobj, jn_hook_value, id)) {
                match = TRUE;
                break;
            }
        }
        return match;

    } else if(json_is_object(jn_filter_value)) {
        /*---------------------------*
         *  Filter: dict
         *  Operation AND
         *---------------------------*/
        if(json_object_size(jn_filter_value)==0) {
            // Empty pass all
            return TRUE;
        }
        BOOL match = TRUE;
        const char *id; json_t *jn_filter_v;
        json_object_foreach(jn_filter_value, id, jn_filter_v) {
            if(!kwid_match_id(gobj, jn_hook_value, id)) {
                match = FALSE;
                break;
            }
        }
        return match;

    } else {
        // What fuck?
        return FALSE;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL match_node_simple(
    json_t *cols,       // NOT owned
    json_t *node,       // NOT owned
    json_t *jn_filter   // NOT owned
)
{
    hgobj gobj = 0;

    if(json_object_size(jn_filter)==0) {
        // A empty object at first level evaluate as TRUE.
        return TRUE;
    }

    // Not Empty object evaluate as TRUE, until a NOT match condition occurs.
    BOOL matched = TRUE;

    const char *col_name;
    json_t *jn_filter_value;
    json_object_foreach(jn_filter, col_name, jn_filter_value) {
        /*  The filter's keys are the caller's (a peer's list-nodes): read
         *  as KEYS, a `hook`<child id>` reached into a child node.  */
        json_t *col = json_object_get(cols, col_name);
        if(!json_is_object(col)) {
            const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Topic col not found",
                "topic_name",   "%s", topic_name,
                "col_name",     "%s", col_name,
                NULL
            );
            continue; // Never must occur
        }
        json_t *jn_record_value = json_object_get(node, col_name);
        if(!jn_record_value) {
            const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Topic col without value",
                "topic_name",   "%s", topic_name,
                "col_name",     "%s", col_name,
                NULL
            );
            continue; // Never must occur
        }
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        col_view_flags_t col_flags;
        get_col_view_flags(desc_flag, &col_flags);
        BOOL is_fkey = col_flags.fkey;
        BOOL is_hook = col_flags.hook;
        if(is_fkey) {
            matched = match_fkey(jn_filter_value, jn_record_value);
            if(!matched) {
                break;
            }
        } else if(is_hook) {
            matched = match_hook(jn_filter_value, jn_record_value);
            if(!matched) {
                break;
            }
        } else {
            // Here hook fields and the others
            if(json_is_object(jn_record_value)) {
                if(!kw_match_simple(
                    jn_record_value, // NOT owned
                    json_incref(jn_filter_value) // owned
                )) {
                    matched = FALSE;
                    break;
                }
            } else {
                if(cmp_two_simple_json(jn_record_value, jn_filter_value)!=0) {
                    matched = FALSE;
                    break;
                }
            }
        }
    }

    return matched;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_get_node( // WARNING Return is NOT YOURS, pure node
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *id  // using the primary key
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(tranger, treedb_name, topic_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        return 0;
    }

    /*-------------------------------*
     *  Get indexx: to get node
     *-------------------------------*/
    json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);

    /*-------------------------------*
     *      Get
     *-------------------------------*/
    json_t *node = exist_primary_node(indexx, id);
    if(!node) {
        // Silence
        return 0;
    }
    return node;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_get_instance( // WARNING Return is NOT YOURS, pure node
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *pkey2_name, // required
    const char *id,     // primary key
    const char *key2    // secondary key
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(tranger, treedb_name, topic_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        return 0;
    }

    /*-------------------------------*
     *  Get indexy: to get node
     *-------------------------------*/
    json_t *indexy = treedb_get_pkey2_index(tranger, treedb_name, topic_name, pkey2_name);
    if(!indexy) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Secondary key not found in topic",
            "topic_name",   "%s", topic_name,
            "pkey2_name",   "%s", pkey2_name,
            NULL
        );
        return 0;
    }

    /*-------------------------------*
     *      Get
     *-------------------------------*/
    json_t *node = exist_secondary_node(indexy, id, key2);
    if(!node) {
        // Silence
        return 0;
    }
    return node;
}

/***************************************************************************
 *  The flags match_node_simple() reads of a column, in one walk of its
 *  flags: what kw_has_word(gobj, desc_flag, word, 0) answers for each
 *  word -- a dict says it with a true value, a list with a string holding
 *  the word (its other items are not looked into), a string by holding it,
 *  anything else (or none) says no, and nothing is logged. Up to 7.27.7 the
 *  flags were walked five times, for every column of every node viewed.
 *  node_collapsed_view() reads them of topic_cols_get() since: a filter is
 *  handed the topic's cols json (its match_fn is the caller's to choose).
 ***************************************************************************/
PRIVATE void get_col_view_flags(json_t *desc_flag, col_view_flags_t *flags)
{
    static const char *words[5] = {"hook", "fkey", "rowid", "required", "hidden"};
    BOOL *found[5] = {
        &flags->hook, &flags->fkey, &flags->rowid, &flags->required, &flags->hidden
    };

    memset(flags, 0, sizeof(*flags));
    if(!desc_flag) {
        return;
    }

    switch(json_typeof(desc_flag)) {
        case JSON_OBJECT:
            for(int i=0; i<5; i++) {
                *found[i] = json_is_true(json_object_get(desc_flag, words[i]))?TRUE:FALSE;
            }
            break;
        case JSON_ARRAY:
            {
                size_t idx; json_t *jn_value;
                json_array_foreach(desc_flag, idx, jn_value) {
                    if(!json_is_string(jn_value)) {
                        continue;
                    }
                    const char *s = json_string_value(jn_value);
                    for(int i=0; i<5; i++) {
                        if(!*found[i] && strstr(s, words[i])) {
                            *found[i] = TRUE;
                        }
                    }
                }
            }
            break;
        case JSON_STRING:
            {
                const char *s = json_string_value(desc_flag);
                for(int i=0; i<5; i++) {
                    *found[i] = strstr(s, words[i])?TRUE:FALSE;
                }
            }
            break;
        default:
            break;
    }
}

/***************************************************************************
    Return a view of node with hook fields being collapsed
    WARNING extra fields are ignored, only topic desc fields are used

    The view is a new dict, but not a deep copy: the value of each plain
    column (of a `__` column too, with with_metadata, and of a hidden one,
    with show_hidden) IS the node's own json, its refcount increased. Only
    the lists of the hooks and the fkeys are new, and __md_treedb__ (with
    with_metadata) is a copy, with pure_node false. So set or delete the
    KEYS of the view freely, and change a value inside it (a dict, a list)
    only to write it back with an update of the node, as C_AUTHZ does with
    __sessions and the MQTT broker with the subscriptions of a session. To
    change a value for yourself, copy it first (json_deep_copy()). Copying
    every value here would cost every read of a treedb.

    See 31_tr_treedb for options
 ***************************************************************************/
PUBLIC json_t *node_collapsed_view( // Return MUST be decref
    json_t *tranger, // NOT owned
    json_t *node, // NOT owned
    json_t *jn_options // owned fkey,hook,show_hidden options
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(jn_options ==  NULL) {
        jn_options = json_object();
    }

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        JSON_DECREF(jn_options)
        return 0;
    }

    /*-------------------------------*
     *      Get node info
     *-------------------------------*/
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);

    topic_cols_t *tc = topic_cols_get(tranger, topic_name);

    BOOL with_metadata = kw_get_bool(gobj, jn_options, "with_metadata", 0, KW_WILD_NUMBER);
    BOOL without_rowid =  kw_get_bool(gobj, jn_options, "without_rowid", 0, KW_WILD_NUMBER);
    BOOL show_hidden =  kw_get_bool(gobj, jn_options, "show_hidden", 0, KW_WILD_NUMBER);

    json_t *node_view = json_object();

    size_t n = tc? tc->n : 0;
    for(size_t i=0; i<n; i++) {
        const topic_col_t *c = &tc->col[i];
        const char *col_name = c->name;
        BOOL is_hook = (c->flags & COLF_HOOK)?TRUE:FALSE;
        BOOL is_fkey = (c->flags & COLF_FKEY)?TRUE:FALSE;
        BOOL is_rowid = (c->flags & COLF_ROWID)?TRUE:FALSE;
        BOOL is_required = (c->flags & COLF_REQUIRED)?TRUE:FALSE;
        BOOL is_hidden = (c->flags & COLF_HIDDEN)?TRUE:FALSE;
        json_t *field_data = kw_get_dict_value(gobj, node, col_name, 0, is_required?KW_REQUIRED:0);
        if(!field_data) {
            // Something wrong?
            continue;
        }
        if(strncmp(col_name, "__", 2)==0) {
            if(!with_metadata) {
                // Ignore metadata
                continue;
            }
        }
        if(is_rowid) {
            if(without_rowid) {
                // Ignore rowid
                continue;
            }
        }
        if(is_hook) {
            json_t *list = kw_get_dict_value(
                gobj,
                node_view,
                col_name,
                json_array(),
                KW_CREATE
            );
            json_t *child_list = get_hook_list(gobj, field_data);

            json_t *children = apply_child_list_options(gobj, child_list, jn_options);
            json_array_extend(list, children);
            json_decref(children);

            json_decref(child_list);

        } else if(is_fkey) {
            json_t *list = kw_get_dict_value(
                gobj,
                node_view,
                col_name,
                json_array(),
                KW_CREATE
            );
            json_t *refs = get_fkey_refs(field_data);
            json_t *parents = apply_parent_ref_options(gobj, refs, jn_options);
            json_array_extend(list, parents);
            json_decref(parents);
            json_decref(refs);

        } else if(is_hidden && !show_hidden) {
            json_object_set_new(
                node_view,
                col_name,
                json_null()
            );

        } else {
            json_object_set(
                node_view,
                col_name,
                field_data
            );
        }
    }

    if(with_metadata) {
        json_object_set_new(
            node_view,
            "__md_treedb__",
            json_deep_copy(json_object_get(node, "__md_treedb__"))
        );
        // A view is not the node: it must fail every `pure_node` guard (was the stale `__pure_node__`)
        json_object_set_new(
            json_object_get(node_view, "__md_treedb__"),
            "pure_node",
            json_false()
        );
    }

    topic_cols_put(tc);
    JSON_DECREF(jn_options)
    return node_view;
}

/***************************************************************************
 *  Is name[0..ln) a column flagged 'hidden' of the topic?
 ***************************************************************************/
PRIVATE BOOL is_hidden_col_name(const topic_cols_t *tc, const char *name, size_t ln)
{
    for(size_t i=0; i<tc->n; i++) {
        const topic_col_t *c = &tc->col[i];
        if((c->flags & COLF_HIDDEN) && strlen(c->name)==ln && strncmp(c->name, name, ln)==0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The key of the filter that reads a hidden column of the topic, or NULL.
 *  `paths`: the filter is one of kw_match_simple(), where every segment of
 *  a key and every key of a nested dict is a step of a path.
 ***************************************************************************/
PRIVATE const char *filter_hidden_col(
    const topic_cols_t *tc,
    json_t *jn_filter,
    BOOL paths,
    int depth
)
{
    if(depth > 32) {
        return "";  // too deep to judge: the caller refuses it
    }
    if(json_is_array(jn_filter)) {
        size_t idx; json_t *jn_item;
        json_array_foreach(jn_filter, idx, jn_item) {
            const char *key = filter_hidden_col(tc, jn_item, paths, depth + 1);
            if(key) {
                return key;
            }
        }
        return NULL;
    }
    if(!json_is_object(jn_filter)) {
        return NULL;
    }

    const char *key; json_t *jn_value;
    json_object_foreach(jn_filter, key, jn_value) {
        if(paths) {
            const char *segment = key;
            while(1) {
                size_t ln = strcspn(segment, "`");
                if(is_hidden_col_name(tc, segment, ln)) {
                    return key;
                }
                if(segment[ln] == 0) {
                    break;
                }
                segment += ln + 1;
            }
            const char *key2 = filter_hidden_col(tc, jn_value, paths, depth + 1);
            if(key2) {
                return key2;
            }
            continue;
        }
        if(strcmp(key, "__filter__")==0) {
            const char *key2 = filter_hidden_col(tc, jn_value, paths, depth + 1);
            if(key2) {
                return key2;
            }
            continue;
        }
        if(is_hidden_col_name(tc, key, strcspn(key, "`"))) {
            return key;
        }
    }
    return NULL;
}

PUBLIC const char *treedb_filter_hidden_col(
    json_t *tranger,
    const char *topic_name,
    json_t *jn_filter,  // NOT owned
    BOOL paths
)
{
    if(!jn_filter || empty_string(topic_name) ||
            !json_object_get(json_object_get(tranger, "topics"), topic_name)) {
        return NULL;
    }
    topic_cols_t *tc = topic_cols_get(tranger, topic_name);
    if(!tc) {
        return NULL;    // Error already logged
    }
    const char *key = filter_hidden_col(tc, jn_filter, paths, 0);
    topic_cols_put(tc);
    return key;
}

/***************************************************************************
 *  The columns, read, of a topic the tranger has open and that has
 *  columns: NULL for any other, with nothing logged (a plain topic of a
 *  tranger has none). Give it back with topic_cols_put().
 ***************************************************************************/
PRIVATE topic_cols_t *open_topic_cols(json_t *tranger, const char *topic_name)
{
    if(empty_string(topic_name)) {
        return NULL;
    }
    json_t *cols = json_object_get(
        json_object_get(json_object_get(tranger, "topics"), topic_name),
        "cols"
    );
    if(json_object_size(cols) == 0 && json_array_size(cols) == 0) {
        return NULL;
    }
    return topic_cols_get(tranger, topic_name);    // NULL: Error already logged
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_mask_hidden_cols(
    json_t *tranger,
    const char *topic_name,
    json_t *record      // owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!json_is_object(record)) {
        return record;
    }
    topic_cols_t *tc = open_topic_cols(tranger, topic_name);
    if(!tc) {
        return record;
    }

    json_t *shown = record;
    for(size_t i=0; i<tc->n; i++) {
        const topic_col_t *c = &tc->col[i];
        if(!(c->flags & COLF_HIDDEN)) {
            continue;
        }
        json_t *value = json_object_get(record, c->name);
        if(!value || json_is_null(value)) {
            continue;
        }
        if(shown == record) {
            shown = json_copy(record);
            if(!shown) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MEMORY,
                    "msg",          "%s", "No memory for the copy of a record with hidden columns",
                    "topic_name",   "%s", topic_name,
                    NULL
                );
                break;
            }
        }
        json_object_set_new(shown, c->name, json_null());
    }
    topic_cols_put(tc);

    if(shown != record) {
        JSON_DECREF(record)
    }
    return shown;
}

/***************************************************************************
 *  Is name[0..ln) a column flagged 'hidden' of a topic the tranger has
 *  open?
 ***************************************************************************/
PRIVATE BOOL is_hidden_col_of_topic(
    json_t *tranger,
    const char *topic_name,
    const char *name,
    size_t ln
)
{
    topic_cols_t *tc = open_topic_cols(tranger, topic_name);
    if(!tc) {
        return FALSE;
    }
    BOOL hidden = is_hidden_col_name(tc, name, ln);
    topic_cols_put(tc);
    return hidden;
}

/***************************************************************************
 *  The topic of a node as the tranger holds it (its __md_treedb__ names
 *  it), or NULL for a json that is no node.
 ***************************************************************************/
PRIVATE const char *topic_name_of_node(json_t *jn)
{
    return json_string_value(
        json_object_get(json_object_get(jn, "__md_treedb__"), "topic_name")
    );
}

/***************************************************************************
 *  `view` is what tranger2_view_json() answered for `value`, a part of the
 *  tranger: the same keys and items, a container collapsed or cut where the
 *  view stops. Walked together, because only `value` says which dict is a
 *  node (in the view its __md_treedb__ is collapsed): the hidden columns
 *  of each node the view shows are set to null.
 ***************************************************************************/
PRIVATE void mask_hidden_cols_of_view(
    json_t *tranger,
    json_t *value,      // NOT owned
    json_t *view        // NOT owned
)
{
    if(json_is_object(value) && json_is_object(view)) {
        topic_cols_t *tc = open_topic_cols(tranger, topic_name_of_node(value));
        if(tc) {
            for(size_t i=0; i<tc->n; i++) {
                const topic_col_t *c = &tc->col[i];
                if((c->flags & COLF_HIDDEN) && json_object_get(view, c->name)) {
                    json_object_set_new(view, c->name, json_null());
                }
            }
            topic_cols_put(tc);
        }
        const char *key; json_t *jn_view;
        json_object_foreach(view, key, jn_view) {
            mask_hidden_cols_of_view(tranger, json_object_get(value, key), jn_view);
        }

    } else if(json_is_array(value) && json_is_array(view)) {
        size_t idx; json_t *jn_view;
        json_array_foreach(view, idx, jn_view) {
            mask_hidden_cols_of_view(tranger, json_array_get(value, idx), jn_view);
        }
    }
}

/***************************************************************************
 *  What `path` names in the tranger, walked as kw_find_path() walks it (a
 *  segment is a key of a dict or an index of a list), or NULL when it is
 *  not there. A segment that names a hidden column of a node ends the
 *  walk: NULL, with *hidden_col TRUE when the path ends in that column (it
 *  reads as null) and FALSE when it goes on below it (under a null there
 *  is nothing). Nothing is logged. Return is NOT YOURS.
 ***************************************************************************/
PRIVATE json_t *find_tranger_path(
    json_t *tranger,
    const char *path,
    BOOL *hidden_col
)
{
    *hidden_col = FALSE;
    json_t *jn = tranger;
    if(empty_string(path)) {
        return jn;
    }

    const char *p = path;
    while(1) {
        size_t ln = strcspn(p, "`");

        json_t *child = NULL;
        if(json_is_object(jn)) {
            child = json_object_getn(jn, p, ln);
            if(child && is_hidden_col_of_topic(tranger, topic_name_of_node(jn), p, ln)) {
                *hidden_col = (p[ln] == 0)? TRUE : FALSE;
                return NULL;
            }
        } else {
            child = json_array_get(jn, (size_t)atoi(p));
        }
        if(p[ln] == 0) {
            return child;
        }
        if(!json_is_object(child) && !json_is_array(child)) {
            return NULL;
        }
        jn = child;
        p += ln + 1;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_view_tranger_json(
    json_t *tranger,
    const char *path,
    BOOL expanded,
    int lists_limit,
    int dicts_limit
)
{
    BOOL hidden_col = FALSE;
    json_t *value = find_tranger_path(tranger, path, &hidden_col);
    if(hidden_col) {
        return json_null();
    }
    if(!value) {
        return NULL;
    }
    json_t *shown = tranger2_view_json(tranger, path, expanded, lists_limit, dicts_limit);
    mask_hidden_cols_of_view(tranger, value, shown);
    return shown;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_list_nodes( // Return MUST be decref
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *jn_filter_,  // owned
    BOOL (*match_fn) (
        json_t *topic_desc, // NOT owned
        json_t *node,       // NOT owned
        json_t *jn_filter   // NOT owned
    )
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(tranger, treedb_name, topic_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "directory",    "%s", kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
            NULL
        );
        JSON_DECREF(jn_filter_)
        return 0;
    }

    /*-----------------------------------*
     *  Use duplicate, will be modified
     *-----------------------------------*/
    json_t *jn_filter = jn_filter_?json_deep_copy(jn_filter_):json_object();
    JSON_DECREF(jn_filter_)

    /*-------------------------------*
     *  Get indexx: to list nodes
     *-------------------------------*/
    json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);

    /*--------------------------------------------*
     *      Search
     *  Extract from jn_filter
     *      the ids and the fields of topic
     *--------------------------------------------*/
    if(!match_fn) {
        match_fn = match_node_simple;
    }

    /*
     *  Extrae ids
     */
    json_t *ids_list = 0;
    /*  No filter is a legitimate ask (all of them): read of NULL, it logged
     *  "kw must be list or dict"  */
    json_t *jn_id = jn_filter? kw_get_dict_value(gobj, jn_filter, "id", 0, KW_EXTRACT) : NULL;
    if(jn_id) {
        ids_list = kwid_get_ids(jn_id);
        JSON_DECREF(jn_id)
    }

    /*
     *  Usa __filter__ si existe
     */
    if(kw_has_key(jn_filter, "__filter__")) {
        json_t *jn_filter2_ = kw_get_dict_value(gobj, jn_filter, "__filter__", 0, KW_EXTRACT);
        JSON_DECREF(jn_filter)
        jn_filter = jn_filter2_;
    }

    /*
     *  Filtra de jn_filter solo las keys del topic
     */
    json_t *topic_desc = tranger2_dict_topic_desc_cols(tranger, topic_name);
    jn_filter = kw_clone_by_keys(
        gobj,
        jn_filter,     // owned
        json_incref(topic_desc), // owned
        FALSE
    );

    /*-------------------------------*
     *      Create list
     *-------------------------------*/
    json_t *list = json_array();

    /*-------------------------------*
     *      Get indexx's
     *-------------------------------*/
    if(json_is_array(indexx)) {
        size_t idx; json_t *node;
        json_array_foreach(indexx, idx, node) {
            if(!kwid_match_nid(
                gobj,
                ids_list,
                kw_get_str(gobj, node, "id", 0, 0),
                tranger2_max_key_size())
            ) {
                continue;
            }
            if(match_fn(topic_desc, node, jn_filter)) {
                json_array_append(
                    list,
                    node
                );
            }
        }
    } else if(json_is_object(indexx)) {
        const char *id; json_t *node;
        json_object_foreach(indexx, id, node) {
            if(!kwid_match_nid(gobj, ids_list, id, tranger2_max_key_size())) {
                continue;
            }
            if(match_fn(topic_desc, node, jn_filter)) {
                json_array_append(
                    list,
                    node
                );
            }
        }

    } else  {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "kw MUST BE a json array or object",
            NULL
        );
        JSON_DECREF(list)
    }

    JSON_DECREF(topic_desc)
    JSON_DECREF(jn_filter)
    JSON_DECREF(ids_list)

    return list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_list_instances( // Return MUST be decref
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *pkey2_name,
    json_t *jn_filter_,  // owned
    BOOL (*match_fn) (
        json_t *topic_desc, // NOT owned
        json_t *node,       // NOT owned
        json_t *jn_filter   // NOT owned
    )
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*-----------------------------------*
     *      Check appropriate topic
     *-----------------------------------*/
    if(!treedb_is_treedbs_topic(tranger, treedb_name, topic_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic name not found in treedbs",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_filter_);
        return 0;
    }

    /*-----------------------------------*
     *  Use duplicate, will be modified
     *-----------------------------------*/
    json_t *jn_filter = jn_filter_?json_deep_copy(jn_filter_):0;
    JSON_DECREF(jn_filter_)

    /*--------------------------------------------*
     *      Search
     *  Extract from jn_filter
     *      the ids and the fields of topic
     *--------------------------------------------*/
    if(!match_fn) {
        match_fn = match_node_simple;
    }

    /*
     *  Extrae ids
     */
    json_t *ids_list = 0;
    /*  No filter is a legitimate ask (all of them): read of NULL, it logged
     *  "kw must be list or dict"  */
    json_t *jn_id = jn_filter? kw_get_dict_value(gobj, jn_filter, "id", 0, KW_EXTRACT) : NULL;
    if(jn_id) {
        ids_list = kwid_get_ids(jn_id);
        JSON_DECREF(jn_id)
    }

    /*
     *  Usa __filter__ si existe
     */
    if(kw_has_key(jn_filter, "__filter__")) {
        json_t *jn_filter2_ = kw_get_dict_value(gobj, jn_filter, "__filter__", 0, KW_EXTRACT);
        JSON_DECREF(jn_filter)
        jn_filter = jn_filter2_;
    }

    /*
     *  Filtra de jn_filter solo las keys del topic
     */
    json_t *topic_desc = tranger2_dict_topic_desc_cols(tranger, topic_name);
    jn_filter = kw_clone_by_keys(
        gobj,
        jn_filter,     // owned
        json_incref(topic_desc), // owned
        FALSE
    );

    /*-------------------------------*
     *      Create list
     *-------------------------------*/
    json_t *list = json_array();

    /*-------------------------------*
     *      Get indexy's
     *-------------------------------*/
    json_t *iter_pkey2s = 0;
    if(empty_string(pkey2_name)) {
        iter_pkey2s = treedb_topic_pkey2s(tranger, topic_name);
    } else {
        /*
         *  Only a SECONDARY index of the topic: under its name the treedb
         *  also keeps the primary one ("id"), whose fields were walked as
         *  instances -- 9 errors per node, for every node of the topic
         *  when no id was given.
         */
        BOOL is_pkey2 = FALSE;
        json_t *topic_pkey2s = treedb_topic_pkey2s(tranger, topic_name);
        int i; json_t *jn_name;
        json_array_foreach(topic_pkey2s, i, jn_name) {
            const char *name = json_string_value(jn_name);
            if(name && strcmp(name, pkey2_name)==0) {
                is_pkey2 = TRUE;
                break;
            }
        }
        JSON_DECREF(topic_pkey2s)
        if(!is_pkey2) {
            log_data_fault(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "not a pkey2 of the topic",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "pkey2_name",   "%.64s", pkey2_name,
                NULL
            );
            JSON_DECREF(jn_filter)
            JSON_DECREF(ids_list)
            JSON_DECREF(list)
            JSON_DECREF(topic_desc)
            return 0;
        }
        iter_pkey2s = json_array();
        json_array_append_new(iter_pkey2s, json_string(pkey2_name));
    }

    int idx; json_t *jn_pkey2_name;
    json_array_foreach(iter_pkey2s, idx, jn_pkey2_name) {
        const char *pkey2_name2 = json_string_value(jn_pkey2_name);
        if(empty_string(pkey2_name2)) {
            continue;
        }
        /*---------------------------------*
         *  Get indexy: to list instances
         *---------------------------------*/
        json_t *indexy = treedb_get_pkey2_index(
            tranger,
            treedb_name,
            topic_name,
            pkey2_name2
        );

        if(!indexy) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "TreeDb Topic indexy NOT FOUND",
                "topic_name",   "%s", topic_name,
                "pkey2_name",   "%s", pkey2_name2,
                NULL
            );
            continue;
        }
        if(json_is_object(indexy)) {
            const char *id; json_t *pkey2_dict;
            json_object_foreach(indexy, id, pkey2_dict) {
                if(!kwid_match_nid(gobj, ids_list, id, tranger2_max_key_size())) {
                    continue;
                }
                const char *pkey2; json_t *node;
                json_object_foreach(pkey2_dict, pkey2, node) {
                    if(match_fn(topic_desc, node, jn_filter)) {
                        json_array_append(
                            list,
                            node
                        );
                    }
                }
            }
        } else  {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "kw MUST BE a json array or object",
                NULL
            );
        }
    }

    JSON_DECREF(iter_pkey2s)
    JSON_DECREF(topic_desc)
    JSON_DECREF(ids_list)
    JSON_DECREF(jn_filter)

    return list;
}

/***************************************************************************
 *  How the refs (fkey) or the children (hook) of a view are written, by
 *  the first of their options that is true
 ***************************************************************************/
typedef enum {
    VIEW_ONLY_ID,
    VIEW_LIST_DICT,
    VIEW_REFS,
    VIEW_DEFAULT
} view_style_t;

PRIVATE const char *fkey_view_options[] = {
    "only_id", "fkey_only_id", "list_dict", "fkey_list_dict", "refs", "fkey_refs", NULL
};
PRIVATE const char *hook_view_options[] = {
    "only_id", "hook_only_id", "list_dict", "hook_list_dict", "refs", "hook_refs", NULL
};

/***************************************************************************
 *  The style of an element of a view, read as kw_get_bool() reads it, in
 *  the order apply_parent_ref_options() and apply_child_list_options()
 *  always read it (options[] is one of the lists above).
 ***************************************************************************/
PRIVATE view_style_t view_style(hgobj gobj, json_t *jn_options, const char *options[])
{
    if(json_is_object(jn_options) && json_object_size(jn_options) == 0) {
        // No option: what each kw_get_bool() below answers, without asking
        return VIEW_DEFAULT;
    }
    if(kw_get_bool(gobj, jn_options, options[0], 0, KW_WILD_NUMBER) ||
        kw_get_bool(gobj, jn_options, options[1], 0, KW_WILD_NUMBER)
    ) {
        return VIEW_ONLY_ID;
    }
    if(kw_get_bool(gobj, jn_options, options[2], 0, KW_WILD_NUMBER) ||
        kw_get_bool(gobj, jn_options, options[3], 0, KW_WILD_NUMBER)
    ) {
        return VIEW_LIST_DICT;
    }
    if(kw_get_bool(gobj, jn_options, options[4], 0, KW_WILD_NUMBER) ||
        kw_get_bool(gobj, jn_options, options[5], 0, KW_WILD_NUMBER)
    ) {
        return VIEW_REFS;
    }
    return VIEW_DEFAULT;
}

/***************************************************************************
 *  TRUE when view_style() answers the same for every element of a view,
 *  and logs nothing: the options are a dict, and each of them is absent or
 *  a value kw_get_bool() reads with KW_WILD_NUMBER (a boolean, a number, a
 *  string, null). Then the style is read once for the whole view; otherwise
 *  (an option that is a dict or a list, options that are not a dict) it is
 *  read for every element, as it always was, with its logs.
 ***************************************************************************/
PRIVATE BOOL view_style_is_constant(json_t *jn_options, const char *options[])
{
    if(!json_is_object(jn_options)) {
        return FALSE;
    }
    if(json_object_size(jn_options) == 0) {
        return TRUE;
    }
    for(int i=0; options[i]; i++) {
        json_t *jn_option = json_object_get(jn_options, options[i]);
        if(json_is_object(jn_option) || json_is_array(jn_option)) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  What json_pack("{s:s, s:s, ...}", keys[0], values[0], ...) builds,
 *  without parsing a format: the keys in this order, and NULL (nothing
 *  built) when a value is NULL or not UTF-8.
 ***************************************************************************/
PRIVATE json_t *strings_dict(const char *keys[], const char *values[], int n)
{
    json_t *jn_dict = json_object();
    for(int i=0; i<n; i++) {
        json_t *jn_value = values[i]? json_string(values[i]) : NULL;
        if(!jn_value || json_object_set_new_nocheck(jn_dict, keys[i], jn_value) < 0) {
            JSON_DECREF(jn_dict)
            return NULL;
        }
    }
    return jn_dict;
}

/***************************************************************************
 *
    fkey options
    -------------
    "refs"
    "fkey_refs"
        Return 'fkey ref'
            ["topic_name^id^hook_name", ...]


    "only_id"
    "fkey_only_id"
        Return the 'fkey ref' with only the 'id' field
            ["$id",...]


    "list_dict" (default)
    "fkey_list_dict"
        Return the kwid style:
            [{"id": "$id", "topic_name":"$topic_name", "hook_name":"$hook_name"}, ...]

 ***************************************************************************/
PRIVATE json_t *apply_parent_ref_options(
    hgobj gobj,
    json_t *refs,  // NOT owned
    json_t *jn_options // NOT owned
)
{
    json_t *parents = json_array();
    char parent_topic_name[NAME_MAX];
    char parent_id[NAME_MAX];
    char hook_name[NAME_MAX];
    static const char *dict_keys[] = {"id", "topic_name", "hook_name"};

    BOOL constant_style = view_style_is_constant(jn_options, fkey_view_options);
    BOOL style_read = FALSE;
    view_style_t style = VIEW_DEFAULT;

    int idx; json_t *jn_fkey;
    json_array_foreach(refs, idx, jn_fkey) {
        /*
         *  Get parent info
         */
        const char *ref = json_string_value(jn_fkey);
        if(!decode_parent_ref(
            ref,
            parent_topic_name, sizeof(parent_topic_name),
            parent_id, sizeof(parent_id),
            hook_name, sizeof(hook_name)
        )) {
            // It's not a fkey
            gobj_log_error(gobj, 0,
                "function",             "%s", __FUNCTION__,
                "msgset",               "%s", MSGSET_TREEDB,
                "msg",                  "%s", "Wrong parent reference: must be \"parent_topic_name^parent_id^hook_name\"",
                "ref",                  "%s", ref,
                NULL
            );
            continue;
        }

        if(!style_read || !constant_style) {
            style = view_style(gobj, jn_options, fkey_view_options);
            style_read = TRUE;
        }

        switch(style) {
            case VIEW_ONLY_ID:
                /*
                    Return the 'fkey ref' with only the 'id' field
                        ["$id",...]
                 */
                json_array_append_new(parents, json_string(parent_id));
                break;

            case VIEW_REFS:
                /*
                    Return 'fkey ref'
                        ["topic_name^id^hook_name", ...]
                */
                json_array_append_new(parents, json_string(ref));
                break;

            case VIEW_LIST_DICT:
            case VIEW_DEFAULT:
            default:
                /*
                    Return the kwid style (list_dict, and the DEFAULT):
                        [{"id": "$id", "topic_name":"$topic_name", "hook_name":"$hook_name"}, ...]
                 */
                {
                    const char *values[] = {parent_id, parent_topic_name, hook_name};
                    json_array_append_new(parents, strings_dict(dict_keys, values, 3));
                }
                break;
        }
    }

    return parents;
}

/***************************************************************************
 *
    hook options
    ------------
    "refs"
    "hook_refs"
        Return 'hook ref'
            ["topic_name^id", ...]

    "only_id"
    "hook_only_id"
        Return the 'hook ref' with only the 'id' field
            ["$id",...]

    "list_dict" (default)
    "hook_list_dict"
        Return the kwid style:
            [{"id": "$id", "topic_name":"$topic_name"}, ...]

    "size"
    "hook_size"
        Return:
            [{"size": size}]

 ***************************************************************************/
PRIVATE json_t *apply_child_list_options(
    hgobj gobj,
    json_t *child_list,  // NOT owned
    json_t *jn_options // NOT owned
)
{
    json_t *children = json_array();

    if(kw_get_bool(gobj, jn_options, "size", 0, KW_WILD_NUMBER) ||
        kw_get_bool(gobj, jn_options, "hook_size", 0, KW_WILD_NUMBER)
    ) {
        /*
            Return:
                [{"size": size}]
         */
        json_array_append_new(
            children,
            json_pack("{s:I}",
                "size", json_size(child_list)
            )
        );
        return children;
    }

    static const char *dict_keys[] = {"id", "topic_name"};

    BOOL constant_style = view_style_is_constant(jn_options, hook_view_options);
    BOOL style_read = FALSE;
    view_style_t style = VIEW_DEFAULT;

    int idx; json_t *child;
    json_array_foreach(child_list, idx, child) {
        if(!style_read || !constant_style) {
            style = view_style(gobj, jn_options, hook_view_options);
            style_read = TRUE;
        }

        switch(style) {
            case VIEW_ONLY_ID:
                /*
                    Return the 'hook ref' with only the 'id' field
                        ["$id",...]
                 */
                {
                    const char *id = kw_get_str(gobj, child, "id", 0, KW_REQUIRED);
                    json_array_append_new(children, json_string(id));
                }
                break;

            case VIEW_REFS:
                /*
                        Return 'hook ref'
                            ["topic_name^id", ...]

                */
                {
                    const char *id = kw_get_str(gobj, child, "id", 0, KW_REQUIRED);
                    const char *topic_name = kw_get_str(gobj, child, "__md_treedb__`topic_name", 0, KW_REQUIRED);
                    if(!id || !topic_name) {
                        continue;   // Error already logged
                    }
                    /*
                     *  Not build_ref(): the treedb never stores a child ref nor
                     *  reads one back, this one is for the caller, and the child
                     *  hangs from the hook whatever its id holds (a topic without
                     *  hooks keeps an id with '^', or of NAME_MAX bytes).
                     *  decode_child_ref() refuses such a ref, and says so.
                     */
                    json_array_append_new(children, json_sprintf("%s^%s", topic_name, id));
                }
                break;

            case VIEW_LIST_DICT:
            case VIEW_DEFAULT:
            default:
                /*
                    Return the kwid style (list_dict, and the DEFAULT):
                        [{"id": "$id", "topic_name":"$topic_name"}, ...]
                 */
                {
                    const char *id = kw_get_str(gobj, child, "id", 0, KW_REQUIRED);
                    const char *topic_name = kw_get_str(gobj, child, "__md_treedb__`topic_name", 0, 0);
                    const char *values[] = {id, topic_name};
                    json_array_append_new(children, strings_dict(dict_keys, values, 2));
                }
                break;
        }
    }

    return children;
}

/***************************************************************************
 *  Return a list of parent **references** pointed by the link (fkey)
 ***************************************************************************/
PUBLIC json_t *treedb_parent_refs( // Return MUST be decref
    json_t *tranger,
    const char *fkey,
    json_t *node,       // NOT owned, pure node
    json_t *jn_options  // owned, fkey options
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!jn_options) {
        jn_options = json_object();
    }
    if(!col_name_is_identifier(gobj, fkey, "fkey", __FUNCTION__)) {
        JSON_DECREF(jn_options)
        return 0;   // Error already logged
    }

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        JSON_DECREF(jn_options)
        return 0;
    }

    /*-------------------------------*
     *      Get node info
     *-------------------------------*/
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    json_t *col = kw_get_dict_value(gobj, cols, fkey, 0, 0);
    if(!col) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "fkey not found in the desc",
            "topic_name",   "%s", topic_name,
            "fkey",         "%s", fkey,
            NULL
        );
        gobj_trace_json(gobj, cols, "fkey not found in the desc");
        JSON_DECREF(jn_options)
        json_decref(cols);
        return 0;
    }
    json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
    BOOL is_fkey = kw_has_word(gobj, desc_flag, "fkey", 0)?TRUE:FALSE;
    if(!is_fkey) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "not a fkey",
            "topic_name",   "%s", topic_name,
            "fkey",         "%s", fkey,
            NULL
        );
        gobj_trace_json(gobj, cols, "not a fkey");
        JSON_DECREF(jn_options)
        json_decref(cols);
        return 0;
    }

    json_t *field_data = kw_get_dict_value(gobj, node, fkey, 0, 0);
    if(!field_data) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "fkey data not found in the node",
            "topic_name",   "%s", topic_name,
            "fkey",         "%s", fkey,
            NULL
        );
        trace_node(tranger, node, "fkey data not found in the node");
        JSON_DECREF(jn_options)
        json_decref(cols);
        return 0;
    }

    json_t *refs = get_fkey_refs(field_data);
    json_t *parents = apply_parent_ref_options(gobj, refs, jn_options);
    json_decref(refs);

    JSON_DECREF(jn_options)
    json_decref(cols);
    return parents;
}

/***************************************************************************
 *  Return a list of parent nodes pointed by the link (fkey)
 ***************************************************************************/
PUBLIC json_t *treedb_list_parents( // Return MUST be decref
    json_t *tranger,
    const char *fkey, // must be a fkey field
    json_t *node, // not owned
    json_t *jn_options // owned, fkey,hook options
) {
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        JSON_DECREF(jn_options)
        return 0;
    }

    /*-------------------------------*
     *      Get node info
     *-------------------------------*/
    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", 0, KW_REQUIRED);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);

    json_t *refs = treedb_parent_refs( // Return MUST be decref
        tranger,
        fkey,
        node,       // NOT owned, pure node
        json_pack("{s:b, s:b}",
            "list_dict", 1,
            "with_metadata", 1
        )
    );
    if(!refs) {
        gobj_log_error(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_TREEDB,
            "msg",                  "%s", "treedb_parent_refs: no refs",
            "parent",               "%s", fkey,
            "topic_name",           "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_options)
        return NULL;
    }

    json_t *parents = json_array();

    int idx; json_t *parent_ref;
    json_array_foreach(refs, idx, parent_ref) {
        const char *parent_topic_name = kw_get_str(gobj, parent_ref, "topic_name", "", KW_REQUIRED);
        const char *parent_id = kw_get_str(gobj, parent_ref, "id", "", KW_REQUIRED);

        json_t *parent_node = treedb_get_node( // Return is NOT YOURS
            tranger,
            treedb_name,
            parent_topic_name,
            parent_id
        );
        if(!parent_node) {
            gobj_log_error(gobj, 0,
                "function",             "%s", __FUNCTION__,
                "msgset",               "%s", MSGSET_TREEDB,
                "msg",                  "%s", "get_parent_nodes: parent node not found",
                "parent_topic_name",    "%s", parent_topic_name,
                "parent_id",            "%s", parent_id,
                NULL
            );
            continue;
        }

        json_t *view_parent_node = node_collapsed_view( // Return MUST be decref
            tranger, // not owned
            parent_node, // not owned
            json_incref(jn_options) // owned
        );
        json_array_append_new(parents, view_parent_node);
    }

    JSON_DECREF(jn_options)
    JSON_DECREF(refs)
    return parents;
}

/***************************************************************************
 *  Return a list of children of the hook
 ***************************************************************************/
PRIVATE json_t *_list_children(
    hgobj gobj,
    json_t *tranger,
    const char *hook,
    json_t *node       // NOT owned, pure node
)
{
    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        return 0;
    }

    /*-------------------------------*
     *      Get node info
     *-------------------------------*/
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0);

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    json_t *col = kw_get_dict_value(gobj, cols, hook, 0, 0);
    if(!col) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "hook not found",
            "topic_name",   "%s", topic_name,
            "hook",         "%s", hook,
            NULL
        );
        gobj_trace_json(gobj, cols, "hook not found");
        json_decref(cols);
        return 0;
    }
    json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
    BOOL is_hook = kw_has_word(gobj, desc_flag, "hook", 0)?TRUE:FALSE;
    if(!is_hook) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "not a hook",
            "topic_name",   "%s", topic_name,
            "hook",         "%s", hook,
            NULL
        );
        gobj_trace_json(gobj, cols, "not a hook");
        json_decref(cols);
        return 0;
    }

    json_t *field_data = kw_get_dict_value(gobj, node, hook, 0, 0);
    if(!field_data) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "hook data not found in the node",
            "topic_name",   "%s", topic_name,
            "hook",         "%s", hook,
            NULL
        );
        trace_node(tranger, node, "hook data not found in the node");
        json_decref(cols);
        return 0;
    }

    json_t *child_list = get_hook_list(gobj, field_data);

    json_decref(cols);
    return child_list;
}

/***************************************************************************
 *  Return a list of children of the hook in the tree
 ***************************************************************************/
/*
 *  "topic^id": the key a node has in the path of a recursive walk.
 */
PRIVATE const char *node_walk_key(hgobj gobj, json_t *node, char *bf, size_t bflen)
{
    snprintf(bf, bflen, "%s^%s",
        kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0),
        kw_get_str(gobj, node, "id", "", 0)
    );
    return bf;
}

/*
 *  Is `child` already above, in the path of this walk? A node reached twice
 *  from DIFFERENT branches (an array fkey hangs a node from two parents) is
 *  not a cycle, which is why the path is kept and not a set of visited nodes.
 */
PRIVATE BOOL walk_meets_cycle(hgobj gobj, json_t *path, json_t *child, const char *hook)
{
    char key[NAME_MAX*2];
    node_walk_key(gobj, child, key, sizeof(key));
    if(json_object_get(path, key)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cycle in the hook, node not followed again",
            "hook",         "%s", hook,
            "node",         "%s", key,
            NULL
        );
        return TRUE;
    }
    return FALSE;
}

/*
 *  The children of `node` by `hook`, and with `recursive` theirs too, each
 *  one after its parent (depth first, as always). A LOOP over a stack of
 *  its own, a frame per level -- [the children of that level, the index of
 *  the next one, the key in `path` of the node they hang from] -- and not a
 *  recursion: the depth of a hook is data, a link makes a chain one node
 *  longer, and the recursion that was here took the stack of the yuno with
 *  it (some 15000 levels with a stack of 8 MB: a SIGSEGV at every
 *  `children recursive` of a peer with `read`, the chain being persistent).
 *  The list is flat, so its depth bounds nothing in the answer.
 */
PRIVATE json_t *add_tree_children(
    hgobj gobj,
    json_t *tranger,
    json_t *list,       // not owned
    const char *hook,
    json_t *node,       // not owned
    BOOL recursive,
    json_t *jn_filter,  // not owned
    json_t *path        // not owned: the nodes above this one
)
{
    json_t *child_list = _list_children(gobj, tranger, hook, node);
    if(!child_list) {
        // Error already logged
        return 0;
    }

    json_t *stack = json_array();
    json_t *frame_ = json_array();
    json_array_append_new(frame_, child_list);
    json_array_append_new(frame_, json_integer(0));
    json_array_append_new(frame_, json_string(""));
    json_array_append_new(stack, frame_);

    while(json_array_size(stack) > 0) {
        size_t top = json_array_size(stack) - 1;
        json_t *frame = json_array_get(stack, top);
        json_t *children = json_array_get(frame, 0);
        size_t idx = (size_t)json_integer_value(json_array_get(frame, 1));

        if(idx >= json_array_size(children)) {
            /*
             *  Level done: its node is no longer above anybody
             */
            const char *key = json_string_value(json_array_get(frame, 2));
            if(!empty_string(key)) {
                json_object_del(path, key);
            }
            json_array_remove(stack, top);
            continue;
        }
        json_integer_set(json_array_get(frame, 1), (json_int_t)idx + 1);

        json_t *child = json_array_get(children, idx);
        if(!kw_match_simple(
            child, // NOT owned
            json_incref(jn_filter) // owned
        )) {
            continue;
        }
        json_array_append(list, child);
        if(!recursive || walk_meets_cycle(gobj, path, child, hook)) {
            continue;
        }
        json_t *grandchildren = _list_children(gobj, tranger, hook, child);
        if(!grandchildren) {
            // Error already logged
            continue;
        }
        char key[NAME_MAX*2];
        node_walk_key(gobj, child, key, sizeof(key));
        json_object_set_new(path, key, json_true());
        frame_ = json_array();
        json_array_append_new(frame_, grandchildren);
        json_array_append_new(frame_, json_integer(0));
        json_array_append_new(frame_, json_string_nocheck(key));
        json_array_append_new(stack, frame_);
    }
    json_decref(stack);

    return list;
}

/***************************************************************************
 *  Return a list of children of the hook
 ***************************************************************************/
PUBLIC json_t *treedb_node_children(
    json_t *tranger,
    const char *hook,
    json_t *node,       // NOT owned, pure node
    json_t *jn_filter,  // filter to children
    json_t *jn_options  // fkey,hook options, "recursive"
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!jn_options) {
        jn_options = json_object();
    }
    if(!col_name_is_identifier(gobj, hook, "hook", __FUNCTION__)) {
        JSON_DECREF(jn_filter)
        JSON_DECREF(jn_options)
        return 0;   // Error already logged
    }

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        JSON_DECREF(jn_filter)
        JSON_DECREF(jn_options)
        return 0;
    }

    if(!kw_get_dict_value(gobj, node, hook, 0, 0)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "hook not found",
            "topic_name",   "%s", kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0),
            "hook",         "%s", hook,
            NULL
        );
        JSON_DECREF(jn_filter)
        JSON_DECREF(jn_options)
        return 0;
    }

    BOOL recursive = kw_get_bool(gobj, jn_options, "recursive", 0, KW_WILD_NUMBER);
    json_t *list = json_array();
    char key[NAME_MAX*2];
    json_t *path = json_object();
    json_object_set_new(path, node_walk_key(gobj, node, key, sizeof(key)), json_true());
    add_tree_children(gobj, tranger, list, hook, node, recursive, jn_filter, path);
    JSON_DECREF(path)

    JSON_DECREF(jn_filter)
    JSON_DECREF(jn_options)
    return list;
}

/***************************************************************************
 *  Add path to child
 ***************************************************************************/
PUBLIC int add_jtree_path(
    json_t *parent,  // not owned
    json_t *child  // not owned
)
{
    hgobj gobj = 0;

    const char *parent_path = parent?kw_get_str(gobj, parent, "__path__", "", 0):0;
    const char *child_id = kw_get_str(gobj, child, "id", "", 0);

    if(parent_path) {
        char *path = str_concat3(parent_path, "`", child_id);
        if(path) {
            json_object_set_new(child, "__path__", json_string(path));
            str_concat_free(path);
        }
    } else {
        json_object_set_new(child, "__path__", json_string(child_id));
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *create_jchild(
    hgobj gobj,
    json_t *tranger,
    const char *hook,   // hook to build the hierarchical tree
    const char *rename_hook, // change the hook name in the tree response
    json_t *node,       // NOT owned, pure node
    json_t *jn_options  // fkey,hook options
)
{
    json_t *jchild_ = node_collapsed_view(
        tranger,
        node,
        json_incref(jn_options)
    );
    json_t *jchild = json_deep_copy(jchild_);
    json_decref(jchild_);

    /*
     *  The tree is written in the hook (or in rename_hook, the hook gone):
     *  it starts EMPTY, and add_jtree_children() puts each child there,
     *  whole. Up to 7.25.22, without rename_hook, the hook kept the refs of
     *  the collapsed view and the children were appended after them: every
     *  child twice, once as a ref and once whole.
     */
    if(!empty_string(rename_hook)) {
        json_t *jn_hook = kw_get_dict_value(gobj, jchild, hook, 0, KW_REQUIRED|KW_EXTRACT);
        json_decref(jn_hook);
        json_object_set_new(jchild, rename_hook, json_array());
    } else {
        json_object_set_new(jchild, hook, json_array());
    }
    return jchild;
}

/***************************************************************************
 *  Return a list of hierarchical children of the hook in the tree
 ***************************************************************************/
PRIVATE json_t *add_jtree_children(
    hgobj gobj,
    json_t *tranger,
    json_t *tree,       // not owned
    const char *hook,
    const char *rename_hook, // change the hook name in the tree response
    json_t *node,     // not owned
    json_t *parent,     // not owned
    json_t *jn_filter,  // not owned
    json_t *jn_options, // not owned
    json_t *path,       // not owned: the nodes above this one
    BOOL *cut           // the tree was cut at TREEDB_JTREE_MAX_LEVELS, said once
)
{
    json_t *child_list = _list_children(gobj, tranger, hook, node);
    if(!child_list) {
        // Error already logged
        return 0;
    }

    int idx; json_t *child;
    json_array_foreach(child_list, idx, child) {
        if(!kw_match_simple(
            child, // NOT owned
            json_incref(jn_filter) // owned
        )){
            continue;
        }

        json_t *_child = create_jchild(gobj, tranger, hook, rename_hook, child, jn_options);
        add_jtree_path(parent, _child);

        json_t *list = kw_get_list(gobj, parent, rename_hook?rename_hook:hook, 0, KW_REQUIRED);
        json_array_append_new(list, _child);

        /*
         *  `path` holds the nodes above the child: its size is the level
         *  of the child. At the last level it stays a leaf, and when that
         *  leaves children of its own out it is said, ONCE for the whole
         *  tree (see TREEDB_JTREE_MAX_LEVELS)
         */
        if(json_object_size(path) >= TREEDB_JTREE_MAX_LEVELS) {
            json_t *held = json_object_get(child, hook);
            size_t below = json_is_object(held)? json_object_size(held) : json_array_size(held);
            if(below > 0 && !*cut) {
                *cut = TRUE;
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Tree too deep, cut: the nodes of its last level stay leaves",
                    "hook",         "%s", hook,
                    "topic_name",   "%s", kw_get_str(gobj, child, "__md_treedb__`topic_name", "", 0),
                    "node",         "%s", kw_get_str(gobj, child, "id", "", 0),
                    "max_levels",   "%d", TREEDB_JTREE_MAX_LEVELS,
                    NULL
                );
            }
            continue;
        }

        // recursive, unless the child is already above: then it stays a leaf
        if(!walk_meets_cycle(gobj, path, child, hook)) {
            char key[NAME_MAX*2];
            node_walk_key(gobj, child, key, sizeof(key));
            json_object_set_new(path, key, json_true());
            add_jtree_children(
                gobj,
                tranger,
                tree,
                hook,
                rename_hook,
                child,
                _child,
                jn_filter,
                jn_options,
                path,
                cut
            );
            json_object_del(path, key);
        }
    }
    json_decref(child_list);

    return tree;
}

/***************************************************************************
 *  Return a list of children of the hook
 ***************************************************************************/
PUBLIC json_t *treedb_node_jtree(
    json_t *tranger,
    const char *hook,   // hook to build the hierarchical tree
    const char *rename_hook, // change the hook name in the tree response
    json_t *node,       // NOT owned, pure node
    json_t *jn_filter,  // filter to children tree
    json_t *jn_options  // fkey,hook options
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    if(!col_name_is_identifier(gobj, hook, "hook", __FUNCTION__) ||
            (rename_hook && *rename_hook &&
             !col_name_is_identifier(gobj, rename_hook, "rename_hook", __FUNCTION__))) {
        JSON_DECREF(jn_filter)
        JSON_DECREF(jn_options)
        return 0;   // Error already logged
    }

    /*------------------------------*
     *      Check original node
     *------------------------------*/
    if(!kw_get_bool(gobj, node, "__md_treedb__`pure_node", 0, 0)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Not a pure node",
            NULL
        );
        trace_node(tranger, node, "Not a pure node");
        JSON_DECREF(jn_filter)
        JSON_DECREF(jn_options)
        return 0;
    }

    if(!kw_get_dict_value(gobj, node, hook, 0, 0)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "hook not found",
            "topic_name",   "%s", kw_get_str(gobj, node, "__md_treedb__`topic_name", 0, 0),
            "hook",         "%s", hook,
            NULL
        );
        JSON_DECREF(jn_filter)
        JSON_DECREF(jn_options)
        return 0;
    }

    if(empty_string(rename_hook)) {
        rename_hook = 0;
    }

    json_t *root = create_jchild(gobj, tranger, hook, rename_hook, node, jn_options);
    add_jtree_path(0, root);

    json_t *tree = root;

    // recursive
    char key[NAME_MAX*2];
    json_t *path = json_object();
    json_object_set_new(path, node_walk_key(gobj, node, key, sizeof(key)), json_true());
    BOOL cut = FALSE;
    add_jtree_children(gobj, tranger, tree, hook, rename_hook, node, root, jn_filter, jn_options, path, &cut);
    JSON_DECREF(path)

    JSON_DECREF(jn_filter)
    JSON_DECREF(jn_options)
    return tree;
}




                /*----------------------------*
                 *          Schema
                 *----------------------------*/




/***************************************************************************
 *  Return a list with the cols that are links (fkeys) of the topic
 ***************************************************************************/
PUBLIC json_t *treedb_get_topic_links(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *topics = treedb_topics(tranger, treedb_name, 0);
    if(!json_str_in_list(gobj, topics, topic_name, 0)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "topic not found",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(topics)
        return 0;
    }
    JSON_DECREF(topics)

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    json_t *jn_list = json_array();

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_fkey = kw_has_word(gobj, desc_flag, "fkey", 0)?TRUE:FALSE;
        if(is_fkey) {
            json_array_append_new(jn_list, json_string(col_name));
        }
    }
    JSON_DECREF(cols)
    return jn_list;
}

/***************************************************************************
 *  Return a list with the cols that are hooks of the topic
 ***************************************************************************/
PUBLIC json_t *treedb_get_topic_hooks(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *topics = treedb_topics(tranger, treedb_name, 0);
    if(!json_str_in_list(gobj, topics, topic_name, 0)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "topic not found",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(topics)
        return 0;
    }
    JSON_DECREF(topics)

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    json_t *jn_list = json_array();

    const char *col_name; json_t *col;
    json_object_foreach(cols, col_name, col) {
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_hook = kw_has_word(gobj, desc_flag, "hook", 0)?TRUE:FALSE;
        if(is_hook) {
            json_array_append_new(jn_list, json_string(col_name));
        }
    }
    JSON_DECREF(cols)
    return jn_list;
}




                        /*----------------------------*
                         *      Transactions
                         *----------------------------*/




/***************************************************************************
 *
 ***************************************************************************/
// PUBLIC int treedb_begin_transaction(
//     json_t *tranger,
//     const char *treedb_name,
//     const char *topic_name,
//     const char *options
// )
// {
//     // FUTURE?
//     return 0;
// }
//
// PUBLIC int treedb_end_transaction(
//     json_t *tranger,
//     const char *treedb_name,
//     const char *topic_name,
//     const char *options
// )
// {
//     // FUTURE?
//     return 0;
// }




                        /*----------------------------*
                         *          Files
                         *----------------------------*/




/***************************************************************************
 *  A `file` column, and `__assets__`.
 *
 *  A treedb is a memory database and timeranger2 rewrites the whole record
 *  on every update, so a photo cannot be a field of a node. A column
 *  flagged `file` holds an fkey into `__assets__`, the INDEX of the bytes,
 *  and the bytes live under `<treedb dir>/.blobs/ab/cd/<sha256>.<ext>`,
 *  or `<sha256>.<ext>.enc` when the store encrypts.
 *
 *  `__assets__` is a system topic created at open, and its hooks are
 *  DERIVED: for every column `C` of topic `T` flagged `file`, the hook
 *  `as_<T>_<C> -> {T: C}` is added to the IN-MEMORY desc and never written
 *  to topic_cols.json. So the host declares nothing but the column, and
 *  nothing about `__assets__` is ever versioned. The pass runs between the
 *  creation of the user topics and parse_hooks(), which is what turns a
 *  hook into a link the loader can rebuild.
 *
 *  The write path (treedb_store_files) takes the bytes BESIDE the record,
 *  in a `__files__` manifest keyed by column, hashes what arrives (the
 *  client's id is a claim, never an authority), checks the size and the
 *  type ON THE BYTES, writes the blob, creates or refreshes the index node
 *  and rewrites the column into the full fkey reference. See
 *  kernel/c/timeranger2/DESIGN-treedb-files.md.
 ***************************************************************************/
/*
 *  2: `t` lost `now` (it is when the BYTES arrived, and `now` is stamped by
 *  every write since 7.25.0).
 */
#define TREEDB_ASSETS_TOPIC_VERSION     2
#define TREEDB_ICONS_TOPIC_VERSION      1
#define TREEDB_BLOBS_DIR                ".blobs"
#define TREEDB_ENCRYPTED_EXT            ".enc"      // after the extension of the type

PRIVATE const char *files_default_types[] = {
    "image/jpeg", "image/png", "image/webp", "image/gif",
    "application/pdf",
    "video/mp4", "video/webm", "video/quicktime", "video/ogg", "video/x-matroska",
    "audio/mpeg", "audio/mp4", "audio/ogg", "audio/wav", "audio/webm", "audio/flac",
    0
};

/*
 *  Containers shared by more than one mime type: the bytes say the family,
 *  the declared type picks the member (and the extension a web server reads).
 */
PRIVATE const char *files_family_isobmff[] = {"video/mp4", "video/quicktime", "audio/mp4", 0};
PRIVATE const char *files_family_ebml[]    = {"video/webm", "video/x-matroska", "audio/webm", 0};
PRIVATE const char *files_family_ogg[]     = {"audio/ogg", "video/ogg", 0};
PRIVATE const char *files_family_gzip[]    = {"application/gzip", "application/x-gzip", 0};

typedef struct {
    hgobj gobj;
    json_t *tranger;
    const char *treedb_name;
    const char *root;           /* absolute import root, to cut the relative path */
    const char *uploaded_by;
    BOOL dry_run;
    json_t *stats;              /* imported / skipped / failed / bytes */
    json_t *files;              /* relative path -> asset id */
} files_import_ctx_t;

/***************************************************************************
 *  The extension is what a web server reads to set the Content-Type, so it
 *  is derived from the type stored, never from the name that was given.
 ***************************************************************************/
PUBLIC const char *treedb_file_ext(const char *content_type)
{
    static const char *pairs[][2] = {
        {"image/jpeg", "jpg"}, {"image/png", "png"}, {"image/webp", "webp"},
        {"image/gif", "gif"}, {"application/pdf", "pdf"},
        {"video/mp4", "mp4"}, {"video/webm", "webm"}, {"video/quicktime", "mov"},
        {"video/ogg", "ogv"}, {"video/x-matroska", "mkv"},
        {"audio/mpeg", "mp3"}, {"audio/mp4", "m4a"}, {"audio/ogg", "ogg"},
        {"audio/wav", "wav"}, {"audio/webm", "weba"}, {"audio/flac", "flac"},
        {"application/gzip", "gz"}, {"application/x-gzip", "gz"},
        {"application/x-xz", "xz"},
        {0, 0}
    };
    if(empty_string(content_type)) {
        return "bin";
    }
    for(int i = 0; pairs[i][0]; i++) {
        if(strcmp(pairs[i][0], content_type)==0) {
            return pairs[i][1];
        }
    }
    return "bin";
}

/***************************************************************************
 *  Mime type from a file name. The pairs that share a container are split
 *  by EXTENSION on purpose: '.webm' is video and '.weba' audio, '.mp4'
 *  video and '.m4a' audio, '.ogv' video and '.ogg' audio.
 ***************************************************************************/
PUBLIC const char *treedb_content_type_of_name(const char *name)
{
    static const char *pairs[][2] = {
        {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"png", "image/png"},
        {"webp", "image/webp"}, {"gif", "image/gif"}, {"pdf", "application/pdf"},
        {"mp4", "video/mp4"}, {"webm", "video/webm"}, {"mov", "video/quicktime"},
        {"ogv", "video/ogg"}, {"mkv", "video/x-matroska"},
        {"mp3", "audio/mpeg"}, {"m4a", "audio/mp4"}, {"ogg", "audio/ogg"},
        {"wav", "audio/wav"}, {"weba", "audio/webm"}, {"flac", "audio/flac"},
        {"gz", "application/gzip"}, {"tgz", "application/gzip"},
        {"xz", "application/x-xz"}, {"txz", "application/x-xz"},
        {0, 0}
    };
    if(empty_string(name)) {
        return "";
    }
    const char *dot = strrchr(name, '.');
    if(!dot || !dot[1]) {
        return "";
    }
    dot++;
    for(int i = 0; pairs[i][0]; i++) {
        if(strcasecmp(pairs[i][0], dot)==0) {
            return pairs[i][1];
        }
    }
    return "";
}

/***************************************************************************
 *  The type read from the BYTES. Return the mime type of what the first
 *  bytes say (one representative per shared container), or "" when the
 *  content is not recognised. An svg or any html/xml text is recognised on
 *  purpose, so that it can be REFUSED by name: called `image/png` by a
 *  client, it would otherwise walk past the allowlist. The gzip and xz
 *  archives (7.34.31) are recognised for a treedb that keeps programs and
 *  their files (program_runner's tools); they are not in the default list
 *  of types, so only a treedb that names them takes them.
 ***************************************************************************/
PUBLIC const char *treedb_sniff_content_type(const char *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    if(!p || len < 4) {
        return "";
    }
    if(p[0]==0xFF && p[1]==0xD8 && p[2]==0xFF) {
        return "image/jpeg";
    }
    if(len >= 8 && memcmp(p, "\x89PNG\r\n\x1a\n", 8)==0) {
        return "image/png";
    }
    if(len >= 12 && memcmp(p, "RIFF", 4)==0) {
        if(memcmp(p+8, "WEBP", 4)==0) {
            return "image/webp";
        }
        if(memcmp(p+8, "WAVE", 4)==0) {
            return "audio/wav";
        }
        return "";
    }
    if(len >= 6 && (memcmp(p, "GIF87a", 6)==0 || memcmp(p, "GIF89a", 6)==0)) {
        return "image/gif";
    }
    if(len >= 5 && memcmp(p, "%PDF-", 5)==0) {
        return "application/pdf";
    }
    if(len >= 12 && memcmp(p+4, "ftyp", 4)==0) {
        return "video/mp4";          /* the isobmff family */
    }
    if(p[0]==0x1A && p[1]==0x45 && p[2]==0xDF && p[3]==0xA3) {
        return "video/webm";         /* the ebml family */
    }
    if(memcmp(p, "OggS", 4)==0) {
        return "audio/ogg";          /* the ogg family */
    }
    if(memcmp(p, "fLaC", 4)==0) {
        return "audio/flac";
    }
    if(memcmp(p, "ID3", 3)==0) {
        return "audio/mpeg";
    }
    if(p[0]==0xFF && (p[1] & 0xE0)==0xE0 && (p[1] & 0x18)!=0x08 && (p[1] & 0x06)!=0) {
        return "audio/mpeg";         /* an MPEG audio frame sync */
    }
    if(p[0]==0x1F && p[1]==0x8B) {
        return "application/gzip";   /* a .gz, a .tar.gz */
    }
    if(len >= 6 && memcmp(p, "\xFD" "7zXZ\x00", 6)==0) {
        return "application/x-xz";   /* a .xz, a .tar.xz */
    }

    /*
     *  Text that a browser would RUN: named so the allowlist refuses it.
     */
    size_t i = 0;
    if(len >= 3 && p[0]==0xEF && p[1]==0xBB && p[2]==0xBF) {
        i = 3;
    }
    while(i < len && (p[i]==' ' || p[i]=='\t' || p[i]=='\r' || p[i]=='\n')) {
        i++;
    }
    if(i < len && p[i]=='<') {
        if(len - i >= 4 && strncasecmp((const char *)p+i, "<svg", 4)==0) {
            return "image/svg+xml";
        }
        if(len - i >= 5 && strncasecmp((const char *)p+i, "<?xml", 5)==0) {
            return "image/svg+xml";
        }
        return "text/html";
    }
    return "";
}

/***************************************************************************
 *  Does the declared type agree with what the bytes say?
 ***************************************************************************/
PRIVATE BOOL content_type_compatible(const char *declared, const char *sniffed)
{
    if(empty_string(declared) || empty_string(sniffed)) {
        return FALSE;
    }
    if(strcmp(declared, sniffed)==0) {
        return TRUE;
    }
    const char **families[] = {
        files_family_isobmff, files_family_ebml, files_family_ogg, files_family_gzip, 0
    };
    for(int f = 0; families[f]; f++) {
        BOOL d = str_in_list(families[f], declared, FALSE);
        BOOL s = str_in_list(families[f], sniffed, FALSE);
        if(d && s) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_sha256_hex(const char *id)
{
    if(!id || strlen(id) != SHA256_HEX_LEN) {
        return FALSE;
    }
    for(int i = 0; i < SHA256_HEX_LEN; i++) {
        if(!((id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f'))) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  Where the bytes of an asset live: <treedb dir>/.blobs/ab/cd/<id>.<ext>
 *
 *  Two levels of fanout because a flat directory of some ten thousand
 *  files is a directory nobody can look at. The directory starts with a
 *  dot so that no scan of the treedb directory ever takes it for a topic.
 ***************************************************************************/
PUBLIC int treedb_blob_path(
    json_t *tranger,
    const char *id,
    const char *content_type,
    char *bf,
    size_t bflen
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!is_sha256_hex(id)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Asset id is not a lowercase sha256",
            "id",           "%s", id?id:"",
            NULL
        );
        return -1;
    }
    const char *directory = kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED);
    char d1[3] = {id[0], id[1], 0};
    char d2[3] = {id[2], id[3], 0};
    char filename[NAME_MAX];
    snprintf(filename, sizeof(filename), "%s.%s", id, treedb_file_ext(content_type));

    if(!build_path(bf, bflen, directory, TREEDB_BLOBS_DIR, d1, d2, filename, NULL)) {
        return -1;  // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  The two names of the bytes of an asset: the one of a file in clear, and
 *  the one of an encrypted file.
 *
 *  Two names, and not one that is looked at inside: a web server in front
 *  of the directory answers "not found" for a file that it cannot serve,
 *  and not bytes that say nothing with the type of an image.
 ***************************************************************************/
PRIVATE int blob_paths(
    hgobj gobj,
    json_t *tranger,
    const char *id,
    const char *content_type,
    char *plain,        // PATH_MAX
    char *encrypted     // PATH_MAX
)
{
    if(treedb_blob_path(tranger, id, content_type, plain, PATH_MAX) < 0) {
        return -1;  // Error already logged
    }
    if(snprintf(encrypted, PATH_MAX, "%s" TREEDB_ENCRYPTED_EXT, plain) >= PATH_MAX) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "blob path too long",
            "path",         "%s", plain,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  See the header. The encrypted file wins: when the two are there, a
 *  crash came between the write of one and the delete of the other.
 ***************************************************************************/
PUBLIC treedb_blob_t treedb_find_blob(
    json_t *tranger,
    const char *id,
    const char *content_type,
    char *bf,
    size_t bflen
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    char plain[PATH_MAX];
    char encrypted[PATH_MAX];
    if(blob_paths(gobj, tranger, id, content_type, plain, encrypted) < 0) {
        return TREEDB_BLOB_ERROR;   // Error already logged
    }
    treedb_blob_t found =
        is_regular_file(encrypted)? TREEDB_BLOB_ENCRYPTED:
        is_regular_file(plain)? TREEDB_BLOB_PLAIN: TREEDB_BLOB_NONE;
    const char *path = found == TREEDB_BLOB_ENCRYPTED? encrypted: plain;
    if(bf && snprintf(bf, bflen, "%s", path) >= (int)bflen) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "blob path too long",
            "path",         "%s", path,
            NULL
        );
        return TREEDB_BLOB_ERROR;
    }
    return found;
}

/***************************************************************************
 *  The id of an asset is the sha256 of its bytes, so a file in clear says by
 *  itself if it is the one that was stored. An encrypted one has its tag.
 ***************************************************************************/
PRIVATE void say_not_its_bytes(hgobj gobj, const char *id, const char *path)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", "The bytes of the file are not the ones of its asset",
        "id",           "%s", id,
        "path",         "%s", path,
        NULL
    );
}

/***************************************************************************
 *  The size of the file of an asset; -1 (logged) when it cannot be asked:
 *  it is not an empty one
 ***************************************************************************/
PRIVATE off_t size_of_blob(hgobj gobj, const char *path)
{
    struct stat st;
    if(stat(path, &st) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot ask the size of the file of an asset",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    return st.st_size;
}

/***************************************************************************
 *  treedb_read_blob(). With NULL, `*pno_use` (optional) is TRUE when the
 *  store has no good bytes of the asset, and FALSE when nobody knows: the
 *  file was not read, or there is no memory.
 ***************************************************************************/
PRIVATE gbuffer_t *read_blob(
    hgobj gobj,
    json_t *tranger,
    const char *id,
    const char *content_type,
    BOOL *pno_use
)
{
    BOOL no_use;
    if(!pno_use) {
        pno_use = &no_use;
    }
    *pno_use = FALSE;

    char path[PATH_MAX];
    treedb_blob_t found = treedb_find_blob(tranger, id, content_type, path, sizeof(path));
    if(found == TREEDB_BLOB_ERROR) {
        return NULL;    // Error already logged
    }
    if(found == TREEDB_BLOB_NONE) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "The asset has no bytes on disk",
            "id",           "%s", id,
            "path",         "%s", path,
            NULL
        );
        *pno_use = TRUE;
        return NULL;
    }
    gbuffer_t *gbuf = read_whole_file(gobj, path, gbmem_get_maximum_block());
    if(!gbuf) {
        *pno_use = size_of_blob(gobj, path) == 0? TRUE: FALSE;  // empty: what a power cut leaves
        return NULL;    // Error already logged
    }
    if(found == TREEDB_BLOB_PLAIN) {
        char sha256[SHA256_HEX_LEN + 1];
        sha256_hex(gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf), sha256, sizeof(sha256));
        if(strcmp(sha256, id) != 0) {
            say_not_its_bytes(gobj, id, path);
            *pno_use = TRUE;
            GBUFFER_DECREF(gbuf)
        }
        return gbuf;
    }

    size_t frame_len = gbuffer_leftbytes(gbuf);
    gbuffer_t *gbuf_plain = gbuffer_create(frame_len, frame_len);
    if(!gbuf_plain) {
        GBUFFER_DECREF(gbuf)
        return NULL;    // Error already logged
    }
    int opened = tranger2_open_bytes(
        tranger, TREEDB_ASSETS_TOPIC, id,
        gbuffer_cur_rd_pointer(gbuf), frame_len, gbuffer_cur_wr_pointer(gbuf_plain)
    );
    if(opened < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot read the file, it is encrypted and it cannot be decrypted",
            "cause",        "%s", tr2_cipher_strerror(opened),
            "id",           "%s", id,
            "path",         "%s", path,
            "key_version",  "%d", tr2_cipher_frame_key_version(gbuffer_cur_rd_pointer(gbuf), frame_len),
            NULL
        );
        *pno_use = opened != TR2_CIPHER_FAILED? TRUE: FALSE;
        GBUFFER_DECREF(gbuf)
        GBUFFER_DECREF(gbuf_plain)
        return NULL;
    }
    GBUFFER_DECREF(gbuf)
    gbuffer_set_wr(gbuf_plain, (size_t)opened);
    return gbuf_plain;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC gbuffer_t *treedb_read_blob(
    json_t *tranger,
    const char *id,
    const char *content_type
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    return read_blob(gobj, tranger, id, content_type, NULL);
}

/***************************************************************************
 *  Has the store the bytes of an asset, `data`? 1 yes, 0 no, -1 nobody knows
 *  (logged): the file was not read, and it can be good. The size of the file
 *  is not enough: with its key deleted, or with changed bytes, it has
 *  nothing, and who brings the bytes again makes it good.
 ***************************************************************************/
PRIVATE int blob_is_there(
    hgobj gobj,
    json_t *tranger,
    const char *id,
    const char *content_type,
    const char *data,
    size_t size
)
{
    char path[PATH_MAX];
    treedb_blob_t found = treedb_find_blob(tranger, id, content_type, path, sizeof(path));
    if(found == TREEDB_BLOB_ERROR) {
        return -1;  // Error already logged
    }
    if(found == TREEDB_BLOB_NONE) {
        return 0;
    }
    if(found == TREEDB_BLOB_PLAIN) {
        off_t file_size = size_of_blob(gobj, path);
        if(file_size < 0) {
            return -1;  // Error already logged
        }
        if(file_size != (off_t)size) {
            say_not_its_bytes(gobj, id, path);
            return 0;
        }
    }
    BOOL no_use = FALSE;
    gbuffer_t *gbuf = found == TREEDB_BLOB_PLAIN?
        read_whole_file(gobj, path, gbmem_get_maximum_block()):
        read_blob(gobj, tranger, id, content_type, &no_use);
    if(!gbuf) {
        return no_use? 0: -1;   // Error already logged
    }
    BOOL there = gbuffer_leftbytes(gbuf) == size &&
        memcmp(gbuffer_cur_rd_pointer(gbuf), data, size) == 0;
    if(!there) {
        say_not_its_bytes(gobj, id, path);
    }
    GBUFFER_DECREF(gbuf)
    return there? 1: 0;
}

/***************************************************************************
 *  The ceiling of the treedb: what ONE write may cost this process, and
 *  the families the store will ever hold. A column may narrow it (see
 *  `properties.max_size` / `properties.content_types`), never raise it.
 ***************************************************************************/
PUBLIC int treedb_set_files_limits(
    json_t *tranger,
    const char *treedb_name,
    json_int_t max_size,        // 0: keep the current ceiling
    json_t *content_types       // owned; NULL: keep the current list
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *treedb = kw_get_subdict_value(gobj, tranger, "treedbs", treedb_name, 0, 0);
    if(!treedb) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "TreeDB not found",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        JSON_DECREF(content_types)
        return -1;
    }
    json_t *treedbs_files = kw_get_dict(gobj, tranger, "treedbs_files", json_object(), KW_CREATE);
    json_t *treedb_files = kw_get_dict(gobj, treedbs_files, treedb_name, json_object(), KW_CREATE);
    if(max_size > 0) {
        json_object_set_new(treedb_files, "max_size", json_integer(max_size));
    }
    if(content_types) {
        if(!json_is_array(content_types)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "files content_types must be a list",
                "treedb_name",  "%s", treedb_name,
                NULL
            );
            JSON_DECREF(content_types)
            return -1;
        }
        json_object_set_new(treedb_files, "content_types", content_types);
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_int_t files_ceiling_max_size(hgobj gobj, json_t *tranger, const char *treedb_name)
{
    json_t *treedb_files = kw_get_subdict_value(gobj, tranger, "treedbs_files", treedb_name, 0, 0);
    json_int_t max_size = kw_get_int(gobj, treedb_files, "max_size", 0, 0);
    return max_size > 0? max_size: TREEDB_FILES_DEFAULT_MAX_SIZE;
}

/***************************************************************************
 *  Return NOT YOURS
 ***************************************************************************/
PRIVATE json_t *files_ceiling_content_types(hgobj gobj, json_t *tranger, const char *treedb_name)
{
    json_t *treedb_files = kw_get_subdict_value(gobj, tranger, "treedbs_files", treedb_name, 0, 0);
    return json_object_get(treedb_files, "content_types");
}

/***************************************************************************
 *  The policy of ONE column: what THIS field is for. Read from the
 *  column's `properties` (`max_size`, `content_types`), the catch-all the
 *  __system__ projection carries verbatim. Return the effective limit
 *  (the ceiling narrowed by the column) and TRUE if `content_type` passes
 *  both lists.
 ***************************************************************************/
PRIVATE json_int_t files_effective_max_size(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    json_t *col     // NOT owned, may be NULL
)
{
    json_int_t ceiling = files_ceiling_max_size(gobj, tranger, treedb_name);
    json_int_t col_max = col? kw_get_int(gobj, col, "properties`max_size", 0, 0): 0;
    if(col_max > 0 && col_max < ceiling) {
        return col_max;
    }
    return ceiling;
}

PRIVATE BOOL files_type_allowed(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    json_t *col,    // NOT owned, may be NULL
    const char *content_type
)
{
    if(empty_string(content_type)) {
        return FALSE;
    }
    json_t *ceiling = files_ceiling_content_types(gobj, tranger, treedb_name);
    if(!json_str_in_list(gobj, ceiling, content_type, 0)) {
        return FALSE;
    }
    json_t *col_types = col? kw_get_list(gobj, col, "properties`content_types", 0, 0): 0;
    if(json_array_size(col_types) > 0) {
        if(!json_str_in_list(gobj, col_types, content_type, 0)) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  mkrdir() made some of .blobs/<d1>/<d2>, the directory `path` of a blob
 ***************************************************************************/
PRIVATE void touch_blob_dirs(json_t *tranger, const char *path)
{
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    size_t root_len = strlen(json_string_value(json_object_get(tranger, "directory")));
    char *p;
    do {
        if(is_directory(dir)) {
            tr2_touch_path(tranger, dir);
        }
        p = strrchr(dir, '/');
        if(p) {
            *p = 0;
        }
    } while(p && strlen(dir) >= root_len);
}

/***************************************************************************
 *  Write the blob: to a temporary name first, renamed when complete, so
 *  an interrupted write never leaves a half file under the final name.
 *  With `sync` it is in the disk at the return: another file with the same
 *  bytes goes after it.
 ***************************************************************************/
PRIVATE int write_blob(
    hgobj gobj,
    json_t *tranger,
    const char *path,
    const char *data,
    size_t size,
    BOOL sync
)
{
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *p = strrchr(dir, '/');
    if(p) {
        *p = 0;
        if(!is_directory(dir)) {
            int made = mkrdir(dir, (int)kw_get_int(gobj, tranger, "xpermission", 02770, 0));
            touch_blob_dirs(tranger, dir);  // the file can fail
            if(made < 0) {
                return -1;  // Error already logged
            }
        }
    }

    char tmp[PATH_MAX];
    if(snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "blob path too long",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }
    int fd = newfile(tmp, (int)kw_get_int(gobj, tranger, "rpermission", 0660, 0), TRUE);
    if(fd < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot create blob file",
            "path",         "%s", tmp,
            "errno",        "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    size_t written = 0;
    while(written < size) {
        ssize_t ln = write(fd, data + written, size - written);
        if(ln <= 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot write blob file",
                "path",         "%s", tmp,
                "errno",        "%s", strerror(errno),
                NULL
            );
            close(fd);
            unlink(tmp);
            return -1;
        }
        written += (size_t)ln;
    }
    if(sync && fsync(fd) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write blob file, fsync() FAILED",
            "path",         "%s", tmp,
            "errno",        "%s", strerror(errno),
            NULL
        );
        close(fd);
        unlink(tmp);
        return -1;
    }
    close(fd);

    if(rename(tmp, path) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot rename blob file",
            "path",         "%s", path,
            "errno",        "%s", strerror(errno),
            NULL
        );
        unlink(tmp);
        return -1;
    }
    tr2_touch_path(tranger, path);
    tr2_touch_path(tranger, dir);

    if(sync) {
        int dir_fd = open(dir, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        BOOL synced = dir_fd >= 0 && fsync(dir_fd) == 0;
        if(!synced) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot fsync() the directory of a blob file",
                "path",         "%s", dir,
                "errno",        "%s", strerror(errno),
                NULL
            );
        }
        if(dir_fd >= 0) {
            close(dir_fd);
        }
        return synced? 0: -1;
    }
    return 0;
}

/***************************************************************************
 *  Remove one of the two files that the bytes of an asset can have
 ***************************************************************************/
PRIVATE int unlink_blob(hgobj gobj, json_t *tranger, const char *path)
{
    if(is_regular_file(path) && unlink(path) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The blob of an asset could not be removed",
            "path",         "%s", path,
            "errno",        "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    tr2_note_replaced(path);
    tr2_touch_parent(tranger, path);
    return 0;
}

/***************************************************************************
 *  Write the bytes of an asset, encrypted when the records of the assets
 *  are. The other file, if there is one, had bytes of no use (see
 *  blob_is_there()): it goes when the new one is in its place.
 ***************************************************************************/
PRIVATE int store_blob(
    hgobj gobj,
    json_t *tranger,
    const char *id,
    const char *content_type,
    const char *data,
    size_t size
)
{
    char plain[PATH_MAX];
    char encrypted[PATH_MAX];
    if(blob_paths(gobj, tranger, id, content_type, plain, encrypted) < 0) {
        return -1;  // Error already logged
    }
    int encrypts = tranger2_topic_encrypts(tranger, TREEDB_ASSETS_TOPIC);
    if(encrypts < 0) {
        return -1;  // Error already logged
    }

    const char *other = encrypts? plain: encrypted;
    BOOL replaces = is_regular_file(other);
    int ret;
    if(encrypts) {
        size_t frame_len = 0;
        uint8_t *frame = tranger2_seal_bytes(tranger, TREEDB_ASSETS_TOPIC, id, data, size, &frame_len);
        if(!frame) {
            return -1;  // Error already logged
        }
        ret = write_blob(gobj, tranger, encrypted, (const char *)frame, frame_len, replaces);
        gbmem_free(frame);
    } else {
        ret = write_blob(gobj, tranger, plain, data, size, replaces);
    }
    if(ret == 0 && replaces) {
        ret = unlink_blob(gobj, tranger, other);
    }
    return ret;     // Error already logged
}

/***************************************************************************
 *  Remove the bytes of an asset node. The index row is gone or going;
 *  bytes without a row are unreachable garbage.
 ***************************************************************************/
PRIVATE int remove_blob(hgobj gobj, json_t *tranger, json_t *node)
{
    const char *id = kw_get_str(gobj, node, "id", "", 0);
    const char *content_type = kw_get_str(gobj, node, "content_type", "", 0);
    char plain[PATH_MAX];
    char encrypted[PATH_MAX];
    if(blob_paths(gobj, tranger, id, content_type, plain, encrypted) < 0) {
        return -1;  // Error already logged
    }
    int ret = unlink_blob(gobj, tranger, plain);
    if(is_regular_file(encrypted)) {
        ret += unlink_blob(gobj, tranger, encrypted);
    }
    return ret < 0? -1: 0;  // Error already logged
}

/***************************************************************************
 *  Store one file: the bytes on disk, one node in __assets__.
 *
 *  IDEMPOTENT on the bytes: the id is the sha256 of the content, so the
 *  same bytes are one asset and the blob is written once. The NODE is a
 *  node like any other: a second arrival is an update of it, appended as
 *  an instance, so the history says every name the file arrived under.
 *
 *  Refusals caused by what a client sent are WARNINGS with the reason in
 *  `reason` for the answer; a broken invariant of our own is an error.
 *
 *  Return the node (NOT YOURS) or NULL.
 ***************************************************************************/
PRIVATE json_t *store_file_bytes(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *data,
    size_t size,
    const char *declared_type,      // may be empty: taken from the name, else from the bytes
    const char *original_name,
    const char *uploaded_by,
    json_t *col,                    // NOT owned, may be NULL: the column's policy
    const char *expected_id,        // may be empty: the client's claim, checked
    char *reason,
    size_t reason_len
)
{
    reason[0] = 0;
    if(empty_string(original_name)) {
        original_name = "";
    }
    if(size == 0) {
        snprintf(reason, reason_len, "file is empty");
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "File REFUSED: empty",
            "original_name","%s", original_name,
            NULL
        );
        return NULL;
    }
    json_int_t max_size = files_effective_max_size(gobj, tranger, treedb_name, col);
    if((json_int_t)size > max_size) {
        snprintf(reason, reason_len,
            "file of %ld bytes is over max_size (%ld)", (long)size, (long)max_size
        );
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "File REFUSED: over max_size",
            "size",         "%ld", (long)size,
            "max_size",     "%ld", (long)max_size,
            "original_name","%s", original_name,
            NULL
        );
        return NULL;
    }

    /*--------------------------------------------*
     *  The type is read from the BYTES; the
     *  declared one is a claim to verify.
     *--------------------------------------------*/
    const char *sniffed = treedb_sniff_content_type(data, size);
    if(empty_string(declared_type)) {
        declared_type = treedb_content_type_of_name(original_name);
    }
    if(empty_string(declared_type)) {
        declared_type = sniffed;
    }
    if(empty_string(sniffed) || !content_type_compatible(declared_type, sniffed)) {
        snprintf(reason, reason_len,
            "content_type '%s' does not match the bytes (%s)",
            declared_type, empty_string(sniffed)? "not recognised": sniffed
        );
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "File REFUSED: content_type does not match the bytes",
            "content_type", "%s", declared_type,
            "sniffed",      "%s", empty_string(sniffed)? "": sniffed,
            "original_name","%s", original_name,
            NULL
        );
        return NULL;
    }
    if(!files_type_allowed(gobj, tranger, treedb_name, col, declared_type)) {
        snprintf(reason, reason_len, "content_type '%s' not allowed", declared_type);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "File REFUSED: content_type not allowed",
            "content_type", "%s", declared_type,
            "original_name","%s", original_name,
            NULL
        );
        return NULL;
    }

    /*--------------------------------------------*
     *      The id is the content
     *--------------------------------------------*/
    char id[SHA256_HEX_LEN + 1];
    if(sha256_hex(data, size, id, sizeof(id)) < 0) {
        snprintf(reason, reason_len, "cannot hash the file");
        return NULL;    // Error already logged
    }
    if(!empty_string(expected_id) && strcmp(expected_id, id)!=0) {
        snprintf(reason, reason_len, "the id does not match the bytes");
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "File REFUSED: the id does not match the bytes",
            "expected_id",  "%s", expected_id,
            "id",           "%s", id,
            "original_name","%s", original_name,
            NULL
        );
        return NULL;
    }

    /*--------------------------------------------*
     *  The FIRST arrival names the file, for ever
     *
     *  The extension is part of the path a web server serves, and the url
     *  of an asset is cached for ever because the name IS the hash -- so
     *  the name cannot change under it. And one container can be declared
     *  as more than one type: the same bytes sent as 'video/mp4' and as
     *  'audio/mp4' are compatible with each other and with what the bytes
     *  say, and would land on '<id>.mp4' and '<id>.m4a'. Two blobs for one
     *  asset, and the row names only one of them -- so the other could
     *  never be served, never be found by the gc, and never be removed by
     *  the delete. The stored content_type wins; the declared one was
     *  already checked against the bytes, and is only a claim about them.
     *
     *  A row that came without its bytes (import-db, a create-node of
     *  __assets__) named nothing: this is their first arrival, and what the
     *  row says of them is a claim too. Its content_type stays when it
     *  passes what a declared one passes; if not, the declared one is
     *  written over it. Up to 7.44.5 it won with no check, and the bytes
     *  were served as whatever the row said.
     *--------------------------------------------*/
    json_t *node = treedb_get_node(tranger, treedb_name, TREEDB_ASSETS_TOPIC, id);
    const char *stored_type = node? kw_get_str(gobj, node, "content_type", "", 0): "";
    int there = node? blob_is_there(gobj, tranger, id, stored_type, data, size): 0;
    if(there < 0) {
        snprintf(reason, reason_len, "cannot read the file that the asset has (see the log): if it is never read again, remove it by hand and give it once more");
        return NULL;    // Error already logged
    }
    BOOL row_without_bytes = node && !there;
    if(row_without_bytes && !empty_string(stored_type) &&
            (!content_type_compatible(stored_type, sniffed) ||
            !files_type_allowed(gobj, tranger, treedb_name, col, stored_type))) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "asset row without its bytes says a content_type that is not theirs, corrected",
            "id",           "%s", id,
            "stored",       "%s", stored_type,
            "declared",     "%s", declared_type,
            "original_name","%s", original_name,
            NULL
        );
        stored_type = "";
    }
    if(!empty_string(stored_type) && strcmp(stored_type, declared_type)!=0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "asset already stored under another content_type, keeping the stored one",
            "id",           "%s", id,
            "stored",       "%s", stored_type,
            "declared",     "%s", declared_type,
            "original_name","%s", original_name,
            NULL
        );
        declared_type = stored_type;
    }

    /*--------------------------------------------*
     *  The blob first, the node second: a node
     *  pointing at nothing repairs itself never,
     *  an orphan blob is what the gc is for.
     *--------------------------------------------*/
    BOOL looked_at = node && strcmp(kw_get_str(gobj, node, "content_type", "", 0), declared_type)==0;
    if(!looked_at) {
        there = blob_is_there(gobj, tranger, id, declared_type, data, size);
        if(there < 0) {
            snprintf(reason, reason_len, "cannot read the file that the asset has (see the log): if it is never read again, remove it by hand and give it once more");
            return NULL;    // Error already logged
        }
    }
    if(!there && store_blob(gobj, tranger, id, declared_type, data, size)<0) {
        snprintf(reason, reason_len, "cannot write the blob");
        return NULL;    // Error already logged
    }

    if(node) {
        /*
         *  original_name only: `uploaded_by` is who put the BYTES there,
         *  and the bytes did not change. The name is what the history of
         *  names is made of -- and a manifest that carries NO name says
         *  nothing about the file, so it leaves the stored one alone.
         *  Written through, it wiped the name the asset first arrived
         *  under and appended an instance saying the file arrived again,
         *  nameless. And the name ALREADY STORED says nothing new either:
         *  every update appends an instance, so a repeated import of the
         *  same directory appended one per asset that repeated the
         *  previous one. Only a NEW name is history.
         *
         *  To a row that came without them the bytes arrive now: what they
         *  are and who put them is written.
         */
        json_t *jn_news = json_object();
        if(!empty_string(original_name) &&
                strcmp(original_name, kw_get_str(gobj, node, "original_name", "", 0))!=0) {
            json_object_set_new(jn_news, "original_name", json_string(original_name));
        }
        if(row_without_bytes) {
            if(strcmp(declared_type, kw_get_str(gobj, node, "content_type", "", 0))!=0) {
                json_object_set_new(jn_news, "content_type", json_string(declared_type));
            }
            if(kw_get_int(gobj, node, "size", 0, 0) != (json_int_t)size) {
                json_object_set_new(jn_news, "size", json_integer((json_int_t)size));
            }
            if(!empty_string(uploaded_by) &&
                    strcmp(uploaded_by, kw_get_str(gobj, node, "uploaded_by", "", 0))!=0) {
                json_object_set_new(jn_news, "uploaded_by", json_string(uploaded_by));
            }
        }
        if(json_object_size(jn_news) > 0) {
            node = treedb_update_node(tranger, node, jn_news, TRUE);    // jn_news owned
        } else {
            JSON_DECREF(jn_news)
        }
    } else {
        node = treedb_create_node(
            tranger,
            treedb_name,
            TREEDB_ASSETS_TOPIC,
            json_pack("{s:s, s:s, s:I, s:s, s:s}",
                "id", id,
                "content_type", declared_type,
                "size", (json_int_t)size,
                "original_name", original_name,
                "uploaded_by", empty_string(uploaded_by)? "": uploaded_by
            )
        );
    }
    if(!node) {
        snprintf(reason, reason_len, "cannot write the asset node");
        return NULL;    // Error already logged
    }

    if(treedb_trace) {
        gobj_trace_msg(gobj, "file stored: %s (%ld bytes, %s)", id, (long)size, declared_type);
    }
    return node;
}

/***************************************************************************
 *  The id a client put in a `file` column: bare, or a full fkey reference.
 ***************************************************************************/
PRIVATE const char *file_col_id(const char *value, char *bf, size_t bflen)
{
    bf[0] = 0;
    if(empty_string(value)) {
        return bf;
    }
    if(strchr(value, '^')) {
        char topic[NAME_MAX];
        char hook[NAME_MAX];
        if(!decode_parent_ref(value, topic, sizeof(topic), bf, bflen, hook, sizeof(hook))) {
            /*
             *  Answer "no id": the caller refuses the write and names the
             *  column, which is more than filtra_fkeys() could say about
             *  it much later, when the record is written.
             */
            bf[0] = 0;  // Error already logged
        }
        return bf;
    }
    snprintf(bf, bflen, "%s", value);
    return bf;
}

/***************************************************************************
 *  One end of a `file` link: link the node to the asset `ref` names, or
 *  unlink it from it. The parent is a node of __assets__, which has no
 *  pkey2s, so the primary is the holder. Nothing is saved here. `write`
 *  (optional) keeps what the link moves, to take it back.
 ***************************************************************************/
PRIVATE int move_file_link(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    json_t *node,           // NOT owned, pure node
    const char *col_name,
    const char *ref,
    BOOL link,
    node_write_t *write     // optional
)
{
    char parent_topic_name[NAME_MAX];
    char parent_id[NAME_MAX];
    char hook_name[NAME_MAX];
    if(!decode_parent_ref(
        ref,
        parent_topic_name, sizeof(parent_topic_name),
        parent_id, sizeof(parent_id),
        hook_name, sizeof(hook_name)
    )) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Wrong parent reference: must be \"parent_topic_name^parent_id^hook_name\"",
            "treedb_name",  "%s", treedb_name,
            "col",          "%s", col_name,
            "ref",          "%s", ref,
            NULL
        );
        return -1;
    }

    json_t *parent_node = treedb_get_node( // Return is NOT YOURS, pure node
        tranger,
        treedb_name,
        parent_topic_name,
        parent_id
    );
    if(!parent_node) {
        if(link) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "file column: asset not found, cannot link",
                "treedb_name",  "%s", treedb_name,
                "col",          "%s", col_name,
                "ref",          "%s", ref,
                NULL
            );
            return -1;
        }
        /*
         *  The column names an asset that is gone: there is no hook to
         *  take the node out of, so the column is cleared here, as
         *  _unlink_nodes() would have. Said, because a reference to
         *  nothing is a state nothing else repairs.
         */
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "file column: linked asset not found, reference dropped",
            "treedb_name",  "%s", treedb_name,
            "col",          "%s", col_name,
            "ref",          "%s", ref,
            NULL
        );
        json_object_set_new(node, col_name, json_string(""));
        return 0;
    }

    if(link) {
        return _link_nodes(gobj, tranger, hook_name, parent_node, node, NULL, write);
    }
    return _unlink_nodes(gobj, tranger, hook_name, parent_node, node, write);
}

/***************************************************************************
 *  Link what the `file` columns of the kw name, and unlink what they stop
 *  naming. Called by the write path ITSELF -- treedb_create_node() and
 *  treedb_update_node() -- `autolink` or not: an ordinary fkey is edited
 *  by linking, a `file` column is edited by handing over a file, and the
 *  link is part of that hand-over.
 *
 *  Only the columns the kw CARRIES move; a column the kw does not name is
 *  left as it is (a partial update, not an autolink). The kw has been
 *  through treedb_store_files(), so a column holds "" or the full
 *  reference. On a NEW node (`is_new`) every non-empty reference is
 *  linked: the node's own field is what the create copied from the kw,
 *  and says nothing about the parent's hook.
 *
 *  Nothing is saved here: the caller saves the child once. `*moved` says
 *  whether a link changed. `write` (optional) keeps what the links move,
 *  to take it back. Return 0 or -1 (error logged).
 ***************************************************************************/
PRIVATE int link_file_columns(
    hgobj gobj,
    json_t *tranger,
    json_t *node,       // NOT owned, pure node
    json_t *kw,         // NOT owned
    BOOL is_new,
    BOOL *moved,
    node_write_t *write // optional
)
{
    const char *treedb_name = kw_get_str(gobj, node, "__md_treedb__`treedb_name", "", 0);
    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", "", 0);

    topic_cols_t *tc = topic_cols_get(tranger, topic_name);
    if(!tc) {
        // Error already logged
        return -1;
    }

    int ret = 0;
    for(size_t i=0; i<tc->n; i++) {
        const char *col_name = tc->col[i].name;
        if(!(tc->col[i].flags & COLF_FILE) || !(tc->col[i].flags & COLF_FKEY)) {
            continue;
        }
        json_t *jn_new = json_object_get(kw, col_name);
        if(!jn_new) {
            continue;   // Not carried: left as it is
        }
        if(!json_is_string(jn_new)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "file column must be a string (one file per column), ignored",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "col",          "%s", col_name,
                "value",        "%j", jn_new,
                NULL
            );
            continue;
        }
        const char *new_ref = json_string_value(jn_new);
        const char *cur_ref = is_new? "": kw_get_str(gobj, node, col_name, "", 0);
        if(strcmp(new_ref, cur_ref)==0) {
            continue;
        }
        if(!empty_string(cur_ref)) {
            if(move_file_link(gobj, tranger, treedb_name, node, col_name, cur_ref, FALSE, write)<0) {
                ret = -1;   // Error already logged
                break;
            }
        }
        if(!empty_string(new_ref)) {
            if(move_file_link(gobj, tranger, treedb_name, node, col_name, new_ref, TRUE, write)<0) {
                ret = -1;   // Error already logged
                break;
            }
        }
        *moved = TRUE;
    }
    topic_cols_put(tc);

    return ret;
}

/***************************************************************************
 *  The key of a manifest of `__files__` whose value has another type (the
 *  manifest is of a peer), or NULL: strings, but offset and size, numbers
 ***************************************************************************/
PRIVATE const char *wrong_key_of_manifest(json_t *manifest)
{
    static const char *strings[] = {"content64", "content_type", "original_name", NULL};
    static const char *numbers[] = {"offset", "size", NULL};

    for(int i=0; strings[i]; i++) {
        json_t *value = json_object_get(manifest, strings[i]);
        if(!json_absent(value) && !json_is_string(value)) {
            return strings[i];
        }
    }
    for(int i=0; numbers[i]; i++) {
        json_t *value = json_object_get(manifest, numbers[i]);
        if(!json_absent(value) && !json_is_number(value) && !json_is_string(value)) {
            return numbers[i];
        }
    }
    return NULL;
}

/***************************************************************************
 *  The write path of a record with `file` columns.
 *
 *  `kw` is the record as it arrived, and it is MODIFIED in place: every
 *  `file` column leaves holding the full fkey reference into __assets__,
 *  and the transport keys are dropped at the door:
 *
 *      "__files__": {"<col>": {"content64": "...",              (json door)
 *                              "original_name": "...", "content_type": "..."}}
 *      "__files__": {"<col>": {"offset": N, "size": N, ...}}   (gbuffer door)
 *      "gbuffer":  <the ONE binary field of the kw, holding every slice>
 *      "__username__": who uploads, kept in the asset node
 *
 *  A column that carries a bare id and no manifest names an asset that
 *  must already exist. Idempotent: a second pass over the same kw finds
 *  full references and no manifest, and does nothing.
 *
 *  Return 0, or -1 with the cause in gobj_log_last_message().
 ***************************************************************************/
PUBLIC int treedb_store_files(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *kw  // NOT owned, modified
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!json_is_object(kw)) {
        return 0;
    }

    /*
     *  The binary field is consumed here, used or not: from this point the
     *  record kw is decref'd with the json pair and would leak it.
     */
    gbuffer_t *gbuf = 0;
    json_t *jn_gbuf = json_object_get(kw, "gbuffer");
    if(jn_gbuf) {
        gbuf = (gbuffer_t *)(uintptr_t)json_integer_value(jn_gbuf);
        json_object_del(kw, "gbuffer");
    }
    json_t *manifests = json_object_get(kw, "__files__");
    const char *uploaded_by = kw_get_str(gobj, kw, "__username__", "", 0);

    topic_cols_t *tc = topic_cols_get(tranger, topic_name);
    if(!tc) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        json_object_del(kw, "__files__");
        json_object_del(kw, "__username__");
        GBUFFER_DECREF(gbuf)
        return -1;
    }

    int ret = 0;
    BOOL any_file_col = FALSE;
    for(size_t i=0; i<tc->n; i++) {
        const char *col_name = tc->col[i].name;
        json_t *col = tc->col[i].col;
        if(!(tc->col[i].flags & COLF_FILE)) {
            continue;
        }
        if(!(tc->col[i].flags & COLF_FKEY)) {
            /*
             *  Refused at open and at create-topic, so this is a persisted
             *  topic_cols.json that says otherwise. Storing anyway wrote
             *  an fkey-looking string into a column nothing links, and the
             *  gc then took the bytes it named.
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "a 'file' column must be flagged 'fkey' too, write refused",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "col",          "%s", col_name,
                NULL
            );
            gobj_log_set_last_message("'%s' is a 'file' column without 'fkey'", col_name);
            ret = -1;
            break;
        }
        any_file_col = TRUE;

        char hook_name[NAME_MAX];
        snprintf(hook_name, sizeof(hook_name), "as_%s_%s", topic_name, col_name);

        json_t *jn_value = json_object_get(kw, col_name);
        const char *value = json_is_string(jn_value)? json_string_value(jn_value): "";
        char claimed_id[SHA256_HEX_LEN + 1 + NAME_MAX];
        file_col_id(value, claimed_id, sizeof(claimed_id));

        json_t *manifest = json_is_object(manifests)? json_object_get(manifests, col_name): 0;
        if(json_is_object(manifest)) {
            /*--------------------------------------------*
             *  Bytes arrived for this column
             *--------------------------------------------*/
            if(!kw_get_bool(gobj, tranger, "master", 0, KW_REQUIRED)) {
                /*
                 *  The blob goes into the MASTER's store before the
                 *  __assets__ append refuses the row: a replica left bytes
                 *  nothing names, whatever its caller answered.
                 */
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Cannot store a file, NO master",
                    "treedb_name",  "%s", treedb_name,
                    "topic_name",   "%s", topic_name,
                    "col",          "%s", col_name,
                    NULL
                );
                gobj_log_set_last_message("Cannot store the file of '%s', NO master", col_name);
                ret = -1;
                break;
            }
            const char *wrong_key = wrong_key_of_manifest(manifest);
            if(wrong_key) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "File REFUSED: a key of its manifest has another type",
                    "key",          "%s", wrong_key,
                    "topic_name",   "%s", topic_name,
                    "col",          "%s", col_name,
                    NULL
                );
                gobj_log_set_last_message("'%s' of the file of '%s' has another type", wrong_key, col_name);
                ret = -1;
                break;
            }
            const char *content64 = kw_get_str(gobj, manifest, "content64", "", 0);
            const char *declared_type = kw_get_str(gobj, manifest, "content_type", "", 0);
            const char *original_name = kw_get_str(gobj, manifest, "original_name", "", 0);
            json_int_t max_size = files_effective_max_size(gobj, tranger, treedb_name, col);

            const char *data = 0;
            size_t size = 0;
            gbuffer_t *gbuf_decoded = 0;

            if(!empty_string(content64)) {
                /*
                 *  The size is checked on the base64, BEFORE decoding:
                 *  a check after the decode has spent what it defends.
                 */
                size_t b64len = strlen(content64);
                size_t padding = 0;
                if(b64len >= 2 && content64[b64len-1]=='=') {
                    padding = (content64[b64len-2]=='=')? 2: 1;
                }
                size_t decoded_len = (b64len / 4) * 3;
                decoded_len = (decoded_len > padding)? decoded_len - padding: 0;
                if((json_int_t)decoded_len > max_size) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "File REFUSED: over max_size",
                        "size",         "%ld", (long)decoded_len,
                        "max_size",     "%ld", (long)max_size,
                        "topic_name",   "%s", topic_name,
                        "col",          "%s", col_name,
                        NULL
                    );
                    gobj_log_set_last_message(
                        "file of %ld bytes in '%s' is over max_size (%ld)",
                        (long)decoded_len, col_name, (long)max_size
                    );
                    ret = -1;
                    break;
                }
                gbuf_decoded = gbuffer_base64_to_binary(content64, b64len);
                if(!gbuf_decoded) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "File REFUSED: bad base64",
                        "topic_name",   "%s", topic_name,
                        "col",          "%s", col_name,
                        NULL
                    );
                    gobj_log_set_last_message("bad base64 in '%s'", col_name);
                    ret = -1;
                    break;
                }
                data = gbuffer_cur_rd_pointer(gbuf_decoded);
                size = gbuffer_leftbytes(gbuf_decoded);

            } else if(gbuf) {
                json_int_t offset = kw_get_int(gobj, manifest, "offset", 0, KW_WILD_NUMBER);
                json_int_t slice = kw_get_int(gobj, manifest, "size", 0, KW_WILD_NUMBER);
                size_t total = gbuffer_leftbytes(gbuf);
                if(offset < 0 || slice <= 0 || (size_t)offset > total ||
                        (size_t)slice > total - (size_t)offset) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "File REFUSED: manifest slice out of the gbuffer",
                        "offset",       "%ld", (long)offset,
                        "size",         "%ld", (long)slice,
                        "total",        "%ld", (long)total,
                        "topic_name",   "%s", topic_name,
                        "col",          "%s", col_name,
                        NULL
                    );
                    gobj_log_set_last_message("manifest slice of '%s' out of the gbuffer", col_name);
                    ret = -1;
                    break;
                }
                data = gbuffer_cur_rd_pointer(gbuf) + offset;
                size = (size_t)slice;

            } else {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "File REFUSED: manifest without content64 and without gbuffer",
                    "topic_name",   "%s", topic_name,
                    "col",          "%s", col_name,
                    NULL
                );
                gobj_log_set_last_message("manifest of '%s' carries no bytes", col_name);
                ret = -1;
                break;
            }

            char reason[256];
            json_t *asset = store_file_bytes(
                gobj, tranger, treedb_name,
                data, size,
                declared_type, original_name, uploaded_by,
                col, claimed_id,
                reason, sizeof(reason)
            );
            GBUFFER_DECREF(gbuf_decoded)
            if(!asset) {
                gobj_log_set_last_message("cannot store file of '%s': %s", col_name, reason);
                ret = -1;
                break;
            }
            json_object_set_new(kw, col_name,
                json_sprintf("%s^%s^%s",
                    TREEDB_ASSETS_TOPIC, kw_get_str(gobj, asset, "id", "", 0), hook_name
                )
            );

        } else if(!empty_string(value)) {
            /*--------------------------------------------*
             *  No bytes: the column names an asset that
             *  must be there already. A bare id then takes
             *  the full reference treedb's links speak.
             *
             *  And a reference that arrives FULL is checked, never taken
             *  on trust: link_file_columns() links by the hook the value
             *  names, so a value naming ANOTHER column's hook wrote the
             *  file into that other column, left this one empty and
             *  answered success. It must be this treedb's __assets__ and
             *  THIS column's hook -- which is also what a malformed
             *  reference fails, named here instead of much later.
             *--------------------------------------------*/
            if(strchr(value, '^')) {
                char ref[NAME_MAX*3];
                snprintf(ref, sizeof(ref), "%s^%s^%s",
                    TREEDB_ASSETS_TOPIC, claimed_id, hook_name
                );
                if(empty_string(claimed_id) || strcmp(value, ref)!=0) {
                    gobj_log_warning(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "File REFUSED: a 'file' column must name its own asset hook",
                        "topic_name",   "%s", topic_name,
                        "col",          "%s", col_name,
                        "ref",          "%s", value,
                        "expected",     "%s", ref,
                        NULL
                    );
                    gobj_log_set_last_message(
                        "'%s' must hold an id of '%s' or '%s', not '%s'",
                        col_name, TREEDB_ASSETS_TOPIC, ref, value
                    );
                    ret = -1;
                    break;
                }
            }
            if(!treedb_get_node(tranger, treedb_name, TREEDB_ASSETS_TOPIC, claimed_id)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "File REFUSED: asset not found and no bytes sent",
                    "id",           "%s", claimed_id,
                    "topic_name",   "%s", topic_name,
                    "col",          "%s", col_name,
                    NULL
                );
                gobj_log_set_last_message("asset '%s' of '%s' not found", claimed_id, col_name);
                ret = -1;
                break;
            }
            json_object_set_new(kw, col_name,
                json_sprintf("%s^%s^%s", TREEDB_ASSETS_TOPIC, claimed_id, hook_name)
            );
        }
    }
    topic_cols_put(tc);

    if(!any_file_col && json_is_object(manifests) && json_object_size(manifests) > 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "__files__ received by a topic with no 'file' column, dropped",
            "topic_name",   "%s", topic_name,
            NULL
        );
    }

    json_object_del(kw, "__files__");
    json_object_del(kw, "__username__");
    GBUFFER_DECREF(gbuf)

    return ret;
}

/***************************************************************************
 *  Create the __assets__ system topic of a treedb: the index of the bytes.
 *  Its persisted schema is fixed; the hooks are derived at open and never
 *  written to disk (see derive_file_hooks).
 ***************************************************************************/
PRIVATE json_t *create_assets_topic(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name
)
{
    json_t *cols = json_pack(
        "{s:{s:s, s:s, s:i, s:s, s:[s,s]},"     /* id */
        " s:{s:s, s:s, s:i, s:s, s:[s]},"       /* content_type */
        " s:{s:s, s:s, s:i, s:s, s:[s]},"       /* size */
        " s:{s:s, s:s, s:i, s:s, s:[s,s]},"     /* t */
        " s:{s:s, s:s, s:i, s:s, s:[s,s]},"     /* original_name */
        " s:{s:s, s:s, s:i, s:s, s:[s]}}",      /* uploaded_by */
        "id",
            "id", "id",
            "header", "Id",
            "fillspace", 32,
            "type", "string",
            "flag", "persistent", "required",
        "content_type",
            "id", "content_type",
            "header", "Type",
            "fillspace", 12,
            "type", "string",
            "flag", "persistent",
        "size",
            "id", "size",
            "header", "Size",
            "fillspace", 8,
            "type", "integer",
            "flag", "persistent",
        "t",
            "id", "t",
            "header", "Time",
            "fillspace", 20,
            "type", "integer",
            "flag", "persistent", "time",
        "original_name",
            "id", "original_name",
            "header", "Name",
            "fillspace", 20,
            "type", "string",
            "flag", "writable", "persistent",
        "uploaded_by",
            "id", "uploaded_by",
            "header", "By",
            "fillspace", 20,
            "type", "string",
            "flag", "persistent"
    );
    if(!cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "json_pack() FAILED",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        return NULL;
    }

    return treedb_create_topic(
        tranger,
        treedb_name,
        TREEDB_ASSETS_TOPIC,
        TREEDB_ASSETS_TOPIC_VERSION,
        "",         // tkey
        0,          // pkey2s
        cols,       // owned
        0,          // snap_tag: __assets__ is never tagged (see assets_held_by_snaps)
        TRUE,       // system_topic
        FALSE       // create_schema
    );
}

/***************************************************************************
 *  Create the __icons__ system topic of a treedb: the icons a user adds to
 *  the GUI. The id is the icon's name, `svg` its drawing.
 *
 *  Never tagged, like __assets__: an activated snap keeps every icon, so a
 *  record frozen by the snap still finds the icon it names. An icon is how
 *  a record LOOKS, not part of what the store held.
 *
 *  A REPLICA cannot create a topic, and its master can be older than
 *  __icons__: a node upgraded follower first, or a follower that starts
 *  before its master. The replica then opens without the topic and says
 *  so, instead of failing its whole open -- it is the one system topic a
 *  store written by an older SDK lacks. It finds the icons on its next
 *  open, after the master has created the topic.
 *  Return 0, or -1 (error logged).
 ***************************************************************************/
PRIVATE int create_icons_topic(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name
)
{
    if(!kw_get_bool(gobj, tranger, "master", 0, KW_REQUIRED)) {
        char directory[PATH_MAX];
        if(!build_path(directory, sizeof(directory),
                kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
                TREEDB_ICONS_TOPIC,
                NULL)) {
            return 0;   // Error already logged: the replica opens without __icons__
        }
        if(!is_directory(directory)) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "__icons__ not created by the master yet, the replica opens without it",
                "treedb_name",  "%s", treedb_name,
                "directory",    "%s", directory,
                NULL
            );
            return 0;
        }
    }

    json_t *cols = json_pack(
        "{s:{s:s, s:s, s:i, s:s, s:[s,s]},"     /* id */
        " s:{s:s, s:s, s:i, s:s, s:[s,s,s]},"   /* svg */
        " s:{s:s, s:s, s:i, s:s, s:[s,s]}}",    /* description */
        "id",
            "id", "id",
            "header", "Name",
            "fillspace", 20,
            "type", "string",
            "flag", "persistent", "required",
        "svg",
            "id", "svg",
            "header", "Svg",
            "fillspace", 10,
            "type", "string",
            "flag", "writable", "persistent", "required",
        "description",
            "id", "description",
            "header", "Description",
            "fillspace", 30,
            "type", "string",
            "flag", "writable", "persistent"
    );
    if(!cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "json_pack() FAILED",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        return -1;
    }

    json_t *topic = treedb_create_topic(
        tranger,
        treedb_name,
        TREEDB_ICONS_TOPIC,
        TREEDB_ICONS_TOPIC_VERSION,
        "",         // tkey
        0,          // pkey2s
        cols,       // owned
        0,          // snap_tag: __icons__ is never tagged
        TRUE,       // system_topic
        FALSE       // create_schema
    );
    if(!topic) {
        // Error already logged
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  What a `file` column must be: flagged `fkey` too (every link behaviour
 *  of this file, and the GUI, keys on that word) and of type `string` (one
 *  file per column). A column that is not `file` passes.
 *
 *  Asked in two places, and both are needed: derive_file_hooks() at open,
 *  which is fatal, and treedb_create_topic() BEFORE the topic exists, so
 *  that a `create-topic` with the yuno running is refused rather than
 *  logged -- a topic that slipped through wrote an fkey-looking string
 *  into a column nothing links, and gc-assets then took the bytes it named.
 *  Return 0 or -1 (error logged).
 ***************************************************************************/
PRIVATE int check_file_column(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    const char *col_name,
    json_t *col     // NOT owned
)
{
    json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
    if(!kw_has_word(gobj, desc_flag, "file", 0)) {
        return 0;
    }
    if(!kw_has_word(gobj, desc_flag, "fkey", 0)) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "a 'file' column must be flagged 'fkey' too",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            NULL
        );
        return -1;
    }
    const char *type = json_string_value(json_object_get(col, "type"));   // a key
    if(!type) {
        type = "";
    }
    if(strcmp(type, "string")!=0) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "a 'file' column must be of type 'string': one file per column",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            "type",         "%s", type,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The same check over the cols of a topic about to be CREATED: a dict of
 *  cols or a list of them, as treedb_create_topic() takes either.
 *  Return 0 or the number of bad columns in negative (errors logged).
 ***************************************************************************/
PRIVATE int check_file_columns(
    hgobj gobj,
    const char *treedb_name,
    const char *topic_name,
    json_t *cols    // NOT owned, dict or list
)
{
    int ret = 0;
    if(json_is_object(cols)) {
        const char *col_name; json_t *col;
        json_object_foreach(cols, col_name, col) {
            if(check_file_column(gobj, treedb_name, topic_name, col_name, col)<0) {
                ret += -1;
            }
        }
    } else if(json_is_array(cols)) {
        int idx; json_t *col;
        json_array_foreach(cols, idx, col) {
            const char *col_name = json_string_value(json_object_get(col, "id"));  // a key
            if(check_file_column(gobj, treedb_name, topic_name, col_name? col_name : "", col)<0) {
                ret += -1;
            }
        }
    }
    return ret;
}

/***************************************************************************
 *  A column is the hook of a link or its fkey, never both: the treedb
 *  writes one half of a link. A column flagged both kept its fkey refs in
 *  memory only -- convert_node2tranger() writes it with the shape of a
 *  hook -- so a link through it was gone after a reload, and nothing said
 *  so. gobj-ui's schema editor refuses the pair for the same reason
 *  (EXCLUSIVE in schema_flags.js). A node that is a child and a parent
 *  carries two columns: the hook, and the fkey.
 ***************************************************************************/
PRIVATE BOOL col_is_hook_and_fkey(
    hgobj gobj,
    const char *topic_name,
    const char *col_name,
    json_t *col     // NOT owned
)
{
    json_t *flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
    if(kw_has_word(gobj, flag, "hook", 0) && kw_has_word(gobj, flag, "fkey", 0)) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "A column cannot be both 'hook' and 'fkey'",
            "topic_name",   "%s", topic_name,
            "col",          "%s", col_name,
            NULL
        );
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *  A column is not named "gbuffer": that is the name of the binary field of
 *  a kw (kw_add_binary_type()), and kw_incref(), kw_decref(), kw_twin()
 *  and kw_duplicate() take the integer under it, at the top level of a
 *  dict, for a pointer. A node is such a dict wherever it is handed on as
 *  a kw (get-node without metadata is kw_filter_metadata() of it): a value
 *  written in that column was dereferenced.
 ***************************************************************************/
PRIVATE BOOL col_has_binary_field_name(hgobj gobj, const char *col_name)
{
    if(col_name && strcmp(col_name, "gbuffer")==0) {
        log_data_fault(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "A column cannot be named 'gbuffer', the name of a kw's binary field",
            "col",          "%s", col_name,
            NULL
        );
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
 *  A value of an 'e2e' column, as the client writes it:
 *      e2e:1:<key id>:<nonce>:<ciphertext>
 *  <key id>: 1 to 64 of [A-Za-z0-9_-]; <nonce>: the base64 of 12 bytes;
 *  <ciphertext>: base64, with its tag of 16 bytes at least. The server
 *  checks the shape and nothing else: it has no key.
 ***************************************************************************/
PRIVATE BOOL e2e_value_ok(const char *value)
{
    if(!value || strncmp(value, "e2e:1:", 6) != 0) {
        return FALSE;
    }
    const char *p = value + 6;

    size_t n = 0;
    while(isalnum((unsigned char)*p) || *p == '_' || *p == '-') {
        p++;
        n++;
    }
    if(n < 1 || n > 64 || *p != ':') {
        return FALSE;
    }
    p++;

    for(int part = 0; part < 2; part++) {
        n = 0;
        while(isalnum((unsigned char)*p) || *p == '+' || *p == '/' || *p == '=') {
            p++;
            n++;
        }
        if(part == 0) {
            if(n != 16 || *p != ':') {
                return FALSE;
            }
            p++;
        } else if(n < 24 || n % 4 != 0 || *p != 0) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The nodes just loaded whose 'e2e' column holds a plain value: written
 *  before the column got the flag. The flag encrypts nothing (the server
 *  has no key), so the value stays in clear, in memory and in each new
 *  record of its node, until a client writes it encrypted. One WARNING for
 *  each column, with how many nodes: the owner of the schema believes that
 *  the column is encrypted. Never the value.
 ***************************************************************************/
PRIVATE void warn_plain_e2e_values(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
)
{
    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    if(!cols) {
        return; // Error already logged
    }
    json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);
    const char *field; json_t *col;
    json_object_foreach(cols, field, col) {
        if(!kw_has_word(gobj, kw_get_dict_value(gobj, col, "flag", 0, 0), "e2e", 0)) {
            continue;
        }
        json_int_t plain_nodes = 0;
        const char *id; json_t *node;
        json_object_foreach(indexx, id, node) {
            const char *text = json_string_value(json_object_get(node, field));
            if(!empty_string(text) && !e2e_value_ok(text)) {
                plain_nodes++;
            }
        }
        if(plain_nodes > 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "An 'e2e' column has values in clear, written before it got the flag: they stay in clear until the client writes them encrypted",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", topic_name,
                "col",          "%s", field,
                "nodes",        "%ld", (long)plain_nodes,
                NULL
            );
        }
    }
    JSON_DECREF(cols)
}

/***************************************************************************
 *  An 'e2e' column holds a value that only its end user can read: the
 *  client encrypts it, and the treedb keeps the text it is given. The
 *  engine never looks inside, so the column is a plain string and nothing
 *  that the engine reads: not a hook, an fkey, an enum, a file, a time, a
 *  now, a rowid nor a template, not the id, and with no default (a default
 *  is a plain value). TRUE, logged, when the column breaks it.
 ***************************************************************************/
PRIVATE BOOL col_e2e_fault(
    hgobj gobj,
    const char *topic_name,
    const char *col_name,
    json_t *col     // NOT owned
)
{
    static const char *not_with[] = {
        "hook", "fkey", "enum", "file", "time", "now", "rowid", "template", "inherit", NULL
    };
    json_t *flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
    if(!kw_has_word(gobj, flag, "e2e", 0)) {
        return FALSE;
    }
    const char *why = NULL;
    const char *type = json_string_value(json_object_get(col, "type"));
    json_t *jn_default = json_object_get(col, "default");
    if(!type || strcmp(type, "string") != 0) {
        why = "its type is not 'string'";
    } else if(col_name && strcmp(col_name, "id") == 0) {
        why = "it is the id";
    } else if(jn_default && !json_is_null(jn_default) &&
            !(json_is_string(jn_default) && json_string_length(jn_default) == 0) &&
            !(json_is_object(jn_default) && json_object_size(jn_default) == 0) &&
            !(json_is_array(jn_default) && json_array_size(jn_default) == 0)) {
        /*
         *  A column stored in the __system__ treedb with no default has a
         *  {} there: `default` is a blob
         */
        why = "it has a default, which is a plain value";
    } else {
        for(int i = 0; not_with[i]; i++) {
            if(kw_has_word(gobj, flag, not_with[i], 0)) {
                why = not_with[i];
                break;
            }
        }
    }
    if(!why) {
        return FALSE;
    }
    log_data_fault(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", "An 'e2e' column is a plain string that the engine never reads",
        "topic_name",   "%s", topic_name,
        "col",          "%s", col_name? col_name: "",
        "why",          "%s", why,
        NULL
    );
    return TRUE;
}

/***************************************************************************
 *  col_e2e_fault() for the columns of a topic
 ***************************************************************************/
PRIVATE int check_e2e_columns(
    hgobj gobj,
    const char *topic_name,
    json_t *cols    // NOT owned, dict or list
)
{
    int ret = 0;
    if(json_is_object(cols)) {
        const char *col_name; json_t *col;
        json_object_foreach(cols, col_name, col) {
            if(col_e2e_fault(gobj, topic_name, col_name, col)) {
                ret += -1;
            }
        }
    } else if(json_is_array(cols)) {
        int idx; json_t *col;
        json_array_foreach(cols, idx, col) {
            const char *col_name = json_string_value(json_object_get(col, "id"));
            if(col_e2e_fault(gobj, topic_name, col_name? col_name : "", col)) {
                ret += -1;
            }
        }
    }
    return ret;
}

/***************************************************************************
 *  Return 0, or the number of hook+fkey columns in negative (each logged)
 ***************************************************************************/
PRIVATE int check_hook_fkey_columns(
    hgobj gobj,
    const char *topic_name,
    json_t *cols    // NOT owned, dict or list
)
{
    int ret = 0;
    if(json_is_object(cols)) {
        const char *col_name; json_t *col;
        json_object_foreach(cols, col_name, col) {
            if(col_is_hook_and_fkey(gobj, topic_name, col_name, col)) {
                ret += -1;
            }
        }
    } else if(json_is_array(cols)) {
        int idx; json_t *col;
        json_array_foreach(cols, idx, col) {
            const char *col_name = json_string_value(json_object_get(col, "id"));
            if(col_is_hook_and_fkey(gobj, topic_name, col_name? col_name : "", col)) {
                ret += -1;
            }
        }
    }
    return ret;
}

/***************************************************************************
 *  Bring the hooks of __assets__ in line with the schema AS IT IS NOW: for
 *  every column `C` of topic `T` flagged `file` the reciprocal hook
 *  `as_<T>_<C> -> {T: C}`, and no other hook. IN MEMORY only -- a hook's
 *  CONTENT lives in memory already (link_nodes saves the child's fkey and
 *  never the parent), so its DECLARATION can live in the same place, and
 *  nothing about __assets__ is ever versioned.
 *
 *  The schema moves at RUN TIME, so this does too: `create-topic` and
 *  `delete-topic` are live commands of C_TREEDB. Derived only at open, a
 *  topic added while the yuno runs had a `file` column whose hook did not
 *  exist -- its writes named a hook nothing could link through -- and a
 *  topic DELETED at runtime left its hook behind, still holding children
 *  that are gone, which the gc reads as "some node links this asset" and
 *  so never collects those bytes again.
 *
 *  A `file` column must also be flagged `fkey`: every link behaviour of
 *  this file keys on that word, and so does the GUI. Refused otherwise,
 *  loudly. Return 0 or the number of errors in negative.
 ***************************************************************************/
PRIVATE int derive_file_hooks(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name
)
{
    int ret = 0;

    /*
     *  Not open yet: treedb_open_db() creates the user topics BEFORE
     *  __assets__ and runs the full pass right after, so a call from
     *  treedb_create_topic() during the open has nothing to do here. Asked
     *  through tranger2_topic() this would log an error of its own.
     */
    json_t *assets_topic = json_object_get(
        json_object_get(tranger, "topics"), TREEDB_ASSETS_TOPIC
    );
    if(!assets_topic) {
        return 0;
    }
    json_t *assets_cols = json_object_get(assets_topic, "cols");
    if(!json_is_object(assets_cols)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "__assets__ topic without cols",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        return -1;
    }

    json_t *wanted = json_object();     // the hooks the schema asks for now
    json_t *mine = json_object();       // the user topics of THIS treedb
    /*
     *  The desc of __assets__ is the TRANGER's, so every treedb that holds
     *  a copy of its nodes must carry every hook field in every copy --
     *  count_node_children() walks the desc and expects each field in the
     *  node. Seeded and removed in every treedb's index, not only ours.
     */
    json_t *treedbs = json_object_get(tranger, "treedbs");

    json_t *topics = treedb_topics(tranger, treedb_name, 0);
    int idx; json_t *jn_topic;
    json_array_foreach(topics, idx, jn_topic) {
        const char *topic_name = json_string_value(jn_topic);
        if(strncmp(topic_name, "__", 2)==0) {
            continue;
        }
        json_object_set_new(mine, topic_name, json_true());
        json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
        const char *col_name; json_t *col;
        json_object_foreach(cols, col_name, col) {
            json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
            if(!kw_has_word(gobj, desc_flag, "file", 0)) {
                continue;
            }
            if(check_file_column(gobj, treedb_name, topic_name, col_name, col)<0) {
                ret += -1;  // Error already logged
                continue;
            }

            char hook_name[NAME_MAX];
            snprintf(hook_name, sizeof(hook_name), "as_%s_%s", topic_name, col_name);
            json_object_set_new(wanted, hook_name, json_true());
            json_t *existing = json_object_get(assets_cols, hook_name);
            if(existing) {
                /*
                 *  The same column derived again (a reopen) is the normal
                 *  case. A DIFFERENT one under the same name is not:
                 *  'as_<T>_<C>' is ambiguous -- topic 'a_b' col 'c' and
                 *  topic 'a' col 'b_c' write the same name, and so does
                 *  anything snprintf truncates -- and the loser would link
                 *  through the winner's hook, onto another topic's column.
                 */
                json_t *mapped = json_object_get(json_object_get(existing, "hook"), topic_name);
                if(!json_is_string(mapped) || strcmp(json_string_value(mapped), col_name)!=0) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "two 'file' columns derive the same __assets__ hook",
                        "treedb_name",  "%s", treedb_name,
                        "topic_name",   "%s", topic_name,
                        "col",          "%s", col_name,
                        "hook",         "%s", hook_name,
                        NULL
                    );
                    ret += -1;
                }
                continue;
            }
            /*
             *  Said when the hook is CREATED and not on every pass: the
             *  reconciliation runs at every open and after every
             *  create/delete-topic, and a warning per pass is noise one
             *  learns to skip.
             *
             *  A `file` column nobody can write is drawn like a full one
             *  and cannot be used -- the form marks it readonly
             *  (`readonly || !is_writable`), so the button that picks a
             *  file is born hidden and the input disabled. It is legal (a
             *  column only a load fills is like that) and it is almost
             *  always an oversight, which until now said nothing.
             */
            if(!kw_has_word(gobj, desc_flag, "writable", 0)) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "a 'file' column without 'writable' cannot be filled by a person",
                    "treedb_name",  "%s", treedb_name,
                    "topic_name",   "%s", topic_name,
                    "col",          "%s", col_name,
                    NULL
                );
            }

            char header[NAME_MAX];
            snprintf(header, sizeof(header), "%s of", col_name);
            json_t *hook_col = json_pack("{s:s, s:s, s:i, s:s, s:[s], s:{s:s}}",
                "id", hook_name,
                "header", header,
                "fillspace", 10,
                "type", "object",
                "flag", "hook",
                "hook", topic_name, col_name
            );
            json_object_set_new(assets_cols, hook_name, hook_col);
            topic_cols_forget(assets_cols);

            /*
             *  And into the nodes that are already loaded. A hook is a
             *  field of the node, put there from the desc when the record
             *  was read; a hook added later exists in the desc and in no
             *  node, and _link_nodes() answers "hook field not found" --
             *  which is what a topic created while the yuno runs got.
             */
            const char *any_name; json_t *any_treedb;
            json_object_foreach(treedbs, any_name, any_treedb) {
                json_t *indexx = treedb_get_id_index(tranger, any_name, TREEDB_ASSETS_TOPIC);
                const char *id; json_t *node;
                json_object_foreach(indexx, id, node) {
                    if(!json_object_get(node, hook_name)) {
                        json_object_set_new(node, hook_name, json_object());
                    }
                }
            }
        }
        JSON_DECREF(cols)
    }
    JSON_DECREF(topics)

    /*-------------------------------------------------*
     *  And no OTHER hook: what the schema stopped
     *  saying, __assets__ stops carrying
     *
     *  The persisted schema of __assets__ has no hooks, so every hook here
     *  is a derived one. Left behind, the hook of a topic that is gone
     *  keeps holding children that are gone -- and the gc reads a hook
     *  that is not empty as "some node links this asset", so those bytes
     *  would never be collected again. The children go with it, or the
     *  nodes keep answering a hook nothing declares.
     *
     *  __assets__ is a topic of the TRANGER, not of the treedb, so a
     *  tranger holding two treedbs shares it. A hook of the OTHER treedb
     *  is none of our business: take only what maps to a topic of this one
     *  (its column stopped being a `file`) or to a topic no longer open at
     *  all (it was deleted).
     *-------------------------------------------------*/
    json_t *tranger_topics = json_object_get(tranger, "topics");
    void *n; const char *hook_name; json_t *hook_col;
    json_object_foreach_safe(assets_cols, n, hook_name, hook_col) {
        json_t *desc_flag = kw_get_dict_value(gobj, hook_col, "flag", 0, 0);
        if(!kw_has_word(gobj, desc_flag, "hook", 0)) {
            continue;
        }
        if(json_object_get(wanted, hook_name)) {
            continue;
        }
        json_t *hook = kw_get_dict(gobj, hook_col, "hook", 0, 0);
        const char *mapped_topic; json_t *jn_mapped_col;
        BOOL take = FALSE;
        json_object_foreach(hook, mapped_topic, jn_mapped_col) {
            if(json_object_get(mine, mapped_topic) ||
                    !json_object_get(tranger_topics, mapped_topic)) {
                take = TRUE;
            }
            break;
        }
        if(!take) {
            continue;
        }
        const char *any_name; json_t *any_treedb;
        json_object_foreach(treedbs, any_name, any_treedb) {
            json_t *indexx = treedb_get_id_index(tranger, any_name, TREEDB_ASSETS_TOPIC);
            const char *id; json_t *node;
            json_object_foreach(indexx, id, node) {
                json_object_del(node, hook_name);
            }
        }
        json_object_del(assets_cols, hook_name);
        topic_cols_forget(assets_cols);
    }
    JSON_DECREF(wanted)
    JSON_DECREF(mine)

    return ret;
}

/***************************************************************************
 *  One instance of a host topic, as the snapshots see it.
 *
 *  An activation loads, per key, the NEWEST instance carrying the snap's
 *  tag (load_id_callback: "using backward, the first record is the last
 *  record"), so that instance is the one whose assets a snapshot needs --
 *  an older instance with the same tag is not loaded by anything. The
 *  instances arrive here in rowid order, so the last one seen per
 *  (tag, topic, key, col) wins, and a tag that names no row of __snaps__
 *  any more holds nothing: deleting the snap is what frees the asset.
 *
 *  A tagged record of an existing snap whose content is not an object
 *  holds what nobody can tell: the walk stops and says so in `walk_state`,
 *  and the guard fails closed (see assets_held_by_snaps). A content that
 *  cannot be read at all never gets here: it ends the load, and the list
 *  says `load_failed`, which fails the guard closed the same way.
 ***************************************************************************/
PRIVATE int gc_scan_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *jn_record  // must be owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(md_record->user_flag == 0) {
        JSON_DECREF(jn_record)
        return 0;
    }
    json_t *walk_state = kw_get_dict(gobj, list, "walk_state", 0, KW_REQUIRED);
    json_t *snaps = (json_t *)(uintptr_t)kw_get_int(gobj, list, "snaps", 0, KW_REQUIRED);
    json_t *latest = (json_t *)(uintptr_t)kw_get_int(gobj, list, "latest", 0, KW_REQUIRED);
    const char *col = kw_get_str(gobj, list, "col", "", KW_REQUIRED);
    const char *topic_name = kw_get_str(gobj, list, "topic_name", "", KW_REQUIRED);
    if(!walk_state || !snaps || !latest) {
        json_object_set_new(walk_state, "failed", json_true());
        JSON_DECREF(jn_record)
        return -1;  // Error already logged
    }

    char tag[32];
    snprintf(tag, sizeof(tag), "%u", (unsigned)md_record->user_flag);
    if(!json_object_get(snaps, tag)) {
        JSON_DECREF(jn_record)
        return 0;   // A snap that is gone holds nothing
    }

    if(!json_is_object(jn_record)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "cannot read a tagged record: the assets a snapshot holds are unknown",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            "tag",          "%s", tag,
            "rowid",        "%ld", (long)rowid,
            NULL
        );
        json_object_set_new(walk_state, "failed", json_true());
        JSON_DECREF(jn_record)
        return -1;
    }

    /*
     *  A tagged instance older than the 'file' column does not carry it:
     *  it holds no asset. filtra_fkeys() reads json_typeof() with no NULL
     *  guard, so the field is asked for first. And it still WINS the slot
     *  of its key: an activation would load it, with no asset in this
     *  column, so whatever an older instance named is released.
     */
    json_t *ids = json_array();
    json_t *jn_value = json_object_get(jn_record, col);
    if(jn_value) {
        json_t *refs = filtra_fkeys("", col, "list", jn_value, TRUE);
        int idx; json_t *jn_ref;
        json_array_foreach(refs, idx, jn_ref) {
            char parent_topic[NAME_MAX];
            char parent_id[NAME_MAX];
            char hook_name[NAME_MAX];
            if(decode_parent_ref(
                json_string_value(jn_ref),
                parent_topic, sizeof(parent_topic),
                parent_id, sizeof(parent_id),
                hook_name, sizeof(hook_name)
            )) {
                if(strcmp(parent_topic, TREEDB_ASSETS_TOPIC)==0) {
                    json_array_append_new(ids, json_string(parent_id));
                }
            }
        }
        JSON_DECREF(refs)
    }

    char slot[NAME_MAX*3];
    snprintf(slot, sizeof(slot), "%s^%s^%s", topic_name, key, col);
    json_t *per_tag = kw_get_dict(gobj, latest, tag, json_object(), KW_CREATE);
    json_object_set_new(per_tag, slot, ids);    // the newest instance wins

    JSON_DECREF(jn_record)
    return 0;
}

/***************************************************************************
 *  What the SNAPSHOTS still point at: the ids of the assets that the
 *  instance an activation would LOAD, of some snap that still exists,
 *  links. Not every tagged instance: a node tagged by one snap is cloned
 *  by the next one that finds it, so a node lives through as many tagged
 *  instances as snaps have seen it, and holding all of them would hold
 *  for ever whatever a node ever named.
 *
 *  treedb_shoot_snap() tags no `__` topic but `__graphs__`, so a node of
 *  __assets__ never carries a tag and the "cannot delete node, it has a
 *  tag" guard never fires for an asset. This walk is the whole guard in its place,
 *  and it is a disk pass over every instance of every topic with a
 *  `file` column -- which is why whoever has already done it says so
 *  rather than making it run again (the `snaps_walked` of delete_node()),
 *  and why a treedb with no snapshot at all does not walk.
 *
 *  Return a dict used as a set, {id: true}. YOURS. NULL when the walk could
 *  not read everything it needs (logged): the caller must refuse to take
 *  any asset, since it cannot tell which a snapshot still needs. It used
 *  to skip what it could not read, and the gc took a blob a snapshot
 *  needed (7.25.4).
 ***************************************************************************/
PRIVATE json_t *assets_held_by_snaps(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name
)
{
    json_t *snaps = existing_snap_tags(gobj, tranger);
    if(!snaps) {
        return NULL;    // Error already logged
    }
    json_t *held = json_object();
    if(json_object_size(snaps)==0) {
        JSON_DECREF(snaps)
        return held;    // No snapshot: nothing to walk
    }

    json_t *latest = json_object();     // {tag: {topic^key^col: [asset ids]}}
    json_t *walk_state = json_object(); // {failed: true} when something could not be read
    json_t *assets_cols = tranger2_dict_topic_desc_cols(tranger, TREEDB_ASSETS_TOPIC);

    const char *hook_name; json_t *hook_col;
    json_object_foreach(assets_cols, hook_name, hook_col) {
        json_t *desc_flag = kw_get_dict_value(gobj, hook_col, "flag", 0, 0);
        if(!kw_has_word(gobj, desc_flag, "hook", 0)) {
            continue;
        }
        json_t *hook = kw_get_dict(gobj, hook_col, "hook", 0, 0);
        const char *child_topic; json_t *jn_child_col;
        json_object_foreach(hook, child_topic, jn_child_col) {
            const char *child_col = json_string_value(jn_child_col);
            json_t *match_cond = json_pack("{s:b, s:I, s:I}",
                "backward", 0,
                "to_rowid", (json_int_t)0x7fffffffffffLL,  // one-shot load, no realtime
                "load_record_callback", (json_int_t)(uintptr_t)gc_scan_callback
            );
            json_t *extra = json_pack("{s:s, s:s, s:I, s:I, s:O}",
                "col", child_col,
                "topic_name", child_topic,
                "snaps", (json_int_t)(uintptr_t)snaps,
                "latest", (json_int_t)(uintptr_t)latest,
                "walk_state", walk_state
            );
            json_t *list = tranger2_open_list(
                tranger,
                child_topic,
                match_cond,     // owned
                extra,          // owned
                "treedb-snaps-walk",
                FALSE,
                treedb_name
            );
            if(!list) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "cannot read the instances of a topic",
                    "treedb_name",  "%s", treedb_name,
                    "topic_name",   "%s", child_topic,
                    NULL
                );
                json_object_set_new(walk_state, "failed", json_true());
                continue;
            }
            /*
             *  A key of the topic whose instances could not be loaded may
             *  hold the tagged instance a snapshot needs: the list is handed
             *  over with the others loaded, and says so (see
             *  tranger2_open_list).
             */
            if(json_is_true(json_object_get(list, "load_failed"))) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "cannot read every instance of a topic: the assets a snapshot holds are unknown",
                    "treedb_name",  "%s", treedb_name,
                    "topic_name",   "%s", child_topic,
                    NULL
                );
                json_object_set_new(walk_state, "failed", json_true());
            }
            tranger2_close_list(tranger, list);
        }
    }
    JSON_DECREF(assets_cols)

    if(json_is_true(json_object_get(walk_state, "failed"))) {
        JSON_DECREF(walk_state)
        JSON_DECREF(latest)
        JSON_DECREF(snaps)
        JSON_DECREF(held)
        return NULL;    // Error already logged
    }
    JSON_DECREF(walk_state)

    /*
     *  What the winning instances name, flattened
     */
    const char *tag; json_t *per_tag;
    json_object_foreach(latest, tag, per_tag) {
        const char *slot; json_t *ids;
        json_object_foreach(per_tag, slot, ids) {
            int idx; json_t *jn_id;
            json_array_foreach(ids, idx, jn_id) {
                json_object_set_new(held, json_string_value(jn_id), json_true());
            }
        }
    }
    JSON_DECREF(latest)
    JSON_DECREF(snaps)

    return held;
}

/***************************************************************************
 *  The snaps that EXIST, of every treedb of the tranger, as a set of tags
 *  {tag: true}: __snaps__ is the tranger's and a tag is its row id, unique
 *  across all of them. YOURS. NULL (logged) when the __snaps__ of a treedb
 *  did not load whole: the callers cannot tell a snap that is gone from
 *  one that did not load, and fail closed.
 ***************************************************************************/
PRIVATE json_t *existing_snap_tags(hgobj gobj, json_t *tranger)
{
    json_t *snaps = json_object();
    const char *any_name; json_t *any_treedb;
    json_object_foreach(json_object_get(tranger, "treedbs"), any_name, any_treedb) {
        if(!topic_loaded_whole(tranger, any_name, "__snaps__")) {
            /*
             *  A snap that did not load holds records all the same: a tag
             *  it names would read as "a snap that is gone, holds nothing".
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "cannot tell which snaps exist: __snaps__ did not load whole",
                "treedb_name",  "%s", any_name,
                NULL
            );
            JSON_DECREF(snaps)
            return NULL;
        }
        json_t *snaps_indexx = treedb_get_id_index(tranger, any_name, "__snaps__");
        const char *snap_id; json_t *snap;
        json_object_foreach(snaps_indexx, snap_id, snap) {
            json_object_set_new(snaps, snap_id, json_true());
        }
    }
    return snaps;
}

/***************************************************************************
 *  One record of the key, metadata only: does its tag name a snap that
 *  exists? The walk stops at the first that does.
 ***************************************************************************/
PRIVATE int held_scan_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *jn_record  // must be owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    JSON_DECREF(jn_record)

    if(md_record->user_flag == 0) {
        return 0;
    }
    json_t *snaps = (json_t *)(uintptr_t)kw_get_int(gobj, list, "snaps", 0, KW_REQUIRED);
    if(!snaps) {
        return -1;  // Error already logged
    }
    BOOL *held = (BOOL *)(uintptr_t)kw_get_int(gobj, list, "held", 0, KW_REQUIRED);
    if(!held) {
        return -1;  // Error already logged
    }
    char tag[32];
    snprintf(tag, sizeof(tag), "%u", (unsigned)md_record->user_flag);
    if(json_object_get(snaps, tag)) {
        *held = TRUE;
        return -1;  // Found: no need to go on
    }
    return 0;
}

/***************************************************************************
 *  Does a snapshot that exists hold a record of this node's key?
 *
 *  The tag in memory answers when it is one (the primary was frozen and
 *  nothing was saved since). Otherwise the key's records are read from
 *  disk, metadata only: a node updated after a snap carries no tag on
 *  its primary while the record the snap froze is still there below.
 ***************************************************************************/
PRIVATE int node_held_by_a_snap(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    json_t *node        // NOT owned, pure node
)
{
    json_t *snaps = existing_snap_tags(gobj, tranger);
    if(!snaps) {
        return -1;  // Error already logged: a guard that cannot tell closes
    }
    if(json_object_size(snaps)==0) {
        JSON_DECREF(snaps)
        return FALSE;
    }

    char tag[32];
    snprintf(tag, sizeof(tag), "%u",
        (unsigned)kw_get_int(gobj, node, "__md_treedb__`tag", 0, KW_REQUIRED)
    );
    if(json_object_get(snaps, tag)) {
        JSON_DECREF(snaps)
        return TRUE;
    }

    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", "", KW_REQUIRED);
    const char *id = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
    json_t *match_cond = json_pack("{s:b, s:b, s:I}",
        "backward", 0,
        "only_md", 1,
        "to_rowid", (json_int_t)0x7fffffffffffLL  // one-shot load, no realtime
    );
    /*
     *  The answer travels as a pointer: the iterator copies `extra` and is
     *  closed before this returns. An iterator of its OWN id: under the
     *  key's name (what a list of one key opens) it met any iterator a
     *  client had open on the key, and the refusal was swallowed.
     */
    BOOL held = FALSE;
    json_t *extra = json_pack("{s:I, s:I}",
        "snaps", (json_int_t)(uintptr_t)snaps,
        "held", (json_int_t)(uintptr_t)&held
    );
    json_t *it = tranger2_open_iterator(
        tranger,
        topic_name,
        id,
        match_cond,     // owned
        held_scan_callback,
        "treedb-held-walk",
        treedb_name,
        NULL,           // data
        extra           // owned
    );
    BOOL read_all = (it && !json_is_true(json_object_get(it, "load_failed")))? TRUE: FALSE;
    if(it) {
        tranger2_close_iterator(tranger, it);
    }
    JSON_DECREF(snaps)
    if(!read_all && !held) {
        /*  A guard that cannot read closes: the delete is refused,
         *  `ignore_snaps` still overrides. It answered "not held" and the
         *  delete went on. -1 says the cause: not a snapshot, a read.  */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "cannot read the records of a key",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            NULL
        );
        return -1;
    }
    return held? 1 : 0;
}

/***************************************************************************
 *  One record of the key, metadata only: the time of the first one whose
 *  tag names a snap that exists.
 ***************************************************************************/
PRIVATE int history_scan_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *jn_record  // must be owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    JSON_DECREF(jn_record)

    if(md_record->user_flag == 0) {
        return 0;
    }
    json_t *snaps = (json_t *)(uintptr_t)kw_get_int(gobj, list, "snaps", 0, KW_REQUIRED);
    json_int_t *held_t = (json_int_t *)(uintptr_t)kw_get_int(gobj, list, "held_t", 0, KW_REQUIRED);
    if(!snaps || !held_t) {
        return -1;  // Error already logged
    }
    char tag[32];
    snprintf(tag, sizeof(tag), "%u", (unsigned)md_record->user_flag);
    if(json_object_get(snaps, tag)) {
        *held_t = (json_int_t)md_record->__t__;
        return -1;  // Found: the files go in order, so the ones after it stay too
    }
    return 0;
}

/***************************************************************************
 *  Where the old files of a key of a history can be cut (see tr_treedb.h)
 ***************************************************************************/
PUBLIC json_int_t treedb_history_cut(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    json_int_t cut
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*
     *  The record that is the node now. It is not in the last file when the
     *  clock of the machine went back for a while and the node was saved then.
     */
    const char *treedb_name; json_t *treedb;
    json_object_foreach(json_object_get(tranger, "treedbs"), treedb_name, treedb) {
        json_t *node = json_object_get(treedb_get_id_index(tranger, treedb_name, topic_name), key);
        json_int_t node_t = json_integer_value(json_object_get(json_object_get(node, "__md_treedb__"), "t"));
        if(node_t > 0) {
            cut = MIN(cut, node_t);
        }
    }

    json_t *snaps = existing_snap_tags(gobj, tranger);
    if(!snaps) {
        return -1;  // Error already logged: who cannot tell deletes nothing
    }
    if(json_object_size(snaps)==0) {
        JSON_DECREF(snaps)
        return cut;
    }

    json_int_t held_t = -1;
    json_t *match_cond = json_pack("{s:b, s:b, s:I, s:I}",
        "backward", 0,
        "only_md", 1,
        "to_t", cut,
        "to_rowid", (json_int_t)0x7fffffffffffLL  // one-shot load, no realtime
    );
    json_t *extra = json_pack("{s:I, s:I}",
        "snaps", (json_int_t)(uintptr_t)snaps,
        "held_t", (json_int_t)(uintptr_t)&held_t
    );
    json_t *it = tranger2_open_iterator(
        tranger,
        topic_name,
        key,
        match_cond,     // owned
        history_scan_callback,
        "treedb-history-walk",
        "",             // creator
        NULL,           // data
        extra           // owned
    );
    BOOL read_all = (it && !json_is_true(json_object_get(it, "load_failed")))? TRUE: FALSE;
    if(it) {
        tranger2_close_iterator(tranger, it);
    }
    JSON_DECREF(snaps)
    if(!read_all && held_t < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "cannot read the records of a key: its old files stay",
            "topic_name",   "%s", topic_name,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }
    return held_t < 0? cut: MIN(cut, held_t);
}

/***************************************************************************
 *  One record of the key, CONTENT included: is it a record of this
 *  instance (same pkey2 value), and does its tag name a snap that exists?
 *  The walk stops at the first that does.
 *
 *  Metadata alone cannot answer this one: which instance a record belongs
 *  to is a FIELD of the record.
 ***************************************************************************/
PRIVATE int held_instance_scan_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *jn_record  // must be owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(md_record->user_flag == 0) {
        JSON_DECREF(jn_record)
        return 0;
    }
    json_t *snaps = (json_t *)(uintptr_t)kw_get_int(gobj, list, "snaps", 0, KW_REQUIRED);
    BOOL *held = (BOOL *)(uintptr_t)kw_get_int(gobj, list, "held", 0, KW_REQUIRED);
    BOOL *unreadable = (BOOL *)(uintptr_t)kw_get_int(gobj, list, "unreadable", 0, KW_REQUIRED);
    const char *pkey2_name = kw_get_str(gobj, list, "pkey2_name", "", KW_REQUIRED);
    const char *pkey2_value = kw_get_str(gobj, list, "pkey2_value", "", KW_REQUIRED);
    if(!snaps || !held || !unreadable) {
        JSON_DECREF(jn_record)
        return -1;  // Error already logged
    }
    if(!jn_record) {
        /*
         *  A tagged record whose content cannot be read: it may be one of
         *  this instance, and nobody can say it is not.
         */
        *unreadable = TRUE;
        return -1;  // Error already logged by the read
    }

    if(strcmp(field_str_by_key(gobj, jn_record, pkey2_name, ""), pkey2_value)!=0) {
        JSON_DECREF(jn_record)
        return 0;   // Another instance of the key: not ours to keep
    }
    JSON_DECREF(jn_record)

    char tag[32];
    snprintf(tag, sizeof(tag), "%u", (unsigned)md_record->user_flag);
    if(json_object_get(snaps, tag)) {
        *held = TRUE;
        return -1;  // Found: no need to go on
    }
    return 0;
}

/***************************************************************************
 *  Does a snapshot that exists hold a record of THIS INSTANCE?
 *
 *  The twin of node_held_by_a_snap(), narrowed to one (id, pkey2 value):
 *  a delete-instance tombstones every md2 row of that instance, so the
 *  question is the same and the answer must not be the primary's tag in
 *  memory. A save is untagged, so an instance updated after a shot carries
 *  tag 0 while the record the snap froze is still under it.
 ***************************************************************************/
PRIVATE int instance_held_by_a_snap(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    json_t *node,           // NOT owned, pure node
    const char *pkey2_name
)
{
    json_t *snaps = existing_snap_tags(gobj, tranger);
    if(!snaps) {
        return -1;  // Error already logged: a guard that cannot tell closes
    }
    if(json_object_size(snaps)==0) {
        JSON_DECREF(snaps)
        return FALSE;
    }

    char tag[32];
    snprintf(tag, sizeof(tag), "%u",
        (unsigned)kw_get_int(gobj, node, "__md_treedb__`tag", 0, KW_REQUIRED)
    );
    if(json_object_get(snaps, tag)) {
        JSON_DECREF(snaps)
        return TRUE;
    }

    const char *topic_name = kw_get_str(gobj, node, "__md_treedb__`topic_name", "", KW_REQUIRED);
    const char *id = kw_get_str(gobj, node, "id", "", KW_REQUIRED);
    const char *pkey2_value = get_key2_value(tranger, topic_name, pkey2_name, node);   // "" is one more

    json_t *match_cond = json_pack("{s:b, s:I}",
        "backward", 0,
        "to_rowid", (json_int_t)0x7fffffffffffLL  // one-shot load, no realtime
    );
    /*
     *  The answer travels as a pointer: the iterator copies `extra` and is
     *  closed before this returns. An iterator of its OWN id, see
     *  node_held_by_a_snap().
     */
    BOOL held = FALSE;
    BOOL unreadable = FALSE;
    json_t *extra = json_pack("{s:I, s:I, s:I, s:s, s:s}",
        "snaps", (json_int_t)(uintptr_t)snaps,
        "held", (json_int_t)(uintptr_t)&held,
        "unreadable", (json_int_t)(uintptr_t)&unreadable,
        "pkey2_name", pkey2_name,
        "pkey2_value", pkey2_value
    );
    json_t *it = tranger2_open_iterator(
        tranger,
        topic_name,
        id,
        match_cond,     // owned
        held_instance_scan_callback,
        "treedb-held-instance-walk",
        treedb_name,
        NULL,           // data
        extra           // owned
    );
    BOOL read_all = (it && !unreadable && !json_is_true(json_object_get(it, "load_failed")))?
        TRUE: FALSE;
    if(it) {
        tranger2_close_iterator(tranger, it);
    }
    JSON_DECREF(snaps)
    if(!read_all && !held) {
        /*  A guard that cannot read closes: the delete is refused,
         *  `ignore_snaps` still overrides. It answered "not held" and the
         *  delete went on. -1 says the cause: not a snapshot, a read.  */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "cannot read the records of a key",
            "treedb_name",  "%s", treedb_name,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            NULL
        );
        return -1;
    }
    return held? 1 : 0;
}

/***************************************************************************
 *  Does a hook of this __assets__ node hold anything?
 ***************************************************************************/
PRIVATE BOOL asset_node_is_linked(json_t *node, json_t *hook_names)
{
    int idx; json_t *jn_hook;
    json_array_foreach(hook_names, idx, jn_hook) {
        json_t *v = json_object_get(node, json_string_value(jn_hook));
        if((json_is_object(v) && json_object_size(v) > 0) ||
                (json_is_array(v) && json_array_size(v) > 0) ||
                (json_is_string(v) && !empty_string(json_string_value(v)))) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The live links of an asset that live in ANOTHER treedb of the tranger.
 *
 *  __assets__ is a topic of the TRANGER, and a tranger holding two treedbs
 *  shares it -- but each treedb loads its own copy of every node, and a
 *  link made from a treedb lands in that treedb's copy. So "no live node
 *  links it", read from one copy, is true of one treedb and says nothing
 *  of the other, and the row and the bytes are the tranger's: taken from
 *  here, they are taken from there. Return the name of the first other
 *  treedb whose copy holds a link, or NULL.
 ***************************************************************************/
PRIVATE const char *asset_linked_by_other_treedb(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *id
)
{
    json_t *treedbs = json_object_get(tranger, "treedbs");
    if(json_object_size(treedbs) <= 1) {
        return NULL;    // Alone on the tranger: the ordinary case
    }

    json_t *assets_cols = tranger2_dict_topic_desc_cols(tranger, TREEDB_ASSETS_TOPIC);
    json_t *hook_names = json_array();
    const char *hook_name; json_t *hook_col;
    json_object_foreach(assets_cols, hook_name, hook_col) {
        json_t *desc_flag = kw_get_dict_value(gobj, hook_col, "flag", 0, 0);
        if(kw_has_word(gobj, desc_flag, "hook", 0)) {
            json_array_append_new(hook_names, json_string(hook_name));
        }
    }
    JSON_DECREF(assets_cols)

    const char *found = NULL;
    const char *other_name; json_t *other_treedb;
    json_object_foreach(treedbs, other_name, other_treedb) {
        if(strcmp(other_name, treedb_name)==0) {
            continue;
        }
        json_t *other_indexx = treedb_get_id_index(tranger, other_name, TREEDB_ASSETS_TOPIC);
        json_t *copy = other_indexx? json_object_get(other_indexx, id): 0;
        if(copy && asset_node_is_linked(copy, hook_names)) {
            found = other_name;
            break;
        }
    }
    JSON_DECREF(hook_names)
    return found;
}

/***************************************************************************
 *  Has a column flagged 'file'? The columns are a list or a dict.
 ***************************************************************************/
PRIVATE BOOL cols_have_files(hgobj gobj, json_t *cols)
{
    BOOL found = FALSE;
    json_t *list = kwid_new_list(gobj, cols, 0, "%s", "");
    int idx; json_t *col;
    json_array_foreach(list, idx, col) {
        if(kw_has_word(gobj, json_object_get(col, "flag"), "file", 0)) {
            found = TRUE;
            break;
        }
    }
    JSON_DECREF(list)
    return found;
}

/***************************************************************************
 *  A topic of the store of this tranger with a `file` column that NO treedb
 *  has open: of a closed treedb, of a topic the schema does not name any
 *  more, or made by `create-topic` and not opened after a restart. What its
 *  records link is not in memory, so nothing here can say that an asset is
 *  free. A topic that is gone for good is deleted from the store. The
 *  backup of a topic is not looked at. In `bf` its name.
 *  Return 1 if there is one, 0 if none, -1 if it cannot be told (logged).
 ***************************************************************************/
PRIVATE int topic_with_files_not_open(hgobj gobj, json_t *tranger, char *bf, size_t bfsize)
{
    const char *directory = kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED);
    json_t *treedbs = json_object_get(tranger, "treedbs");
    *bf = 0;

    dir_array_t da;
    if(get_ordered_filename_array(
            gobj, directory, NULL, WD_MATCH_DIRECTORY|WD_ONLY_NAMES, &da) < 0) {
        return -1;  // Error already logged
    }
    int ret = 0;
    for(json_int_t i = 0; i < da.count && ret == 0; i++) {
        const char *topic_name = da.items[i];
        if(tranger2_reserved_name_fault(topic_name) || !topic_is_on_disk(gobj, tranger, topic_name)) {
            continue;
        }
        BOOL open = FALSE;
        const char *any_name; json_t *any_treedb;
        json_object_foreach(treedbs, any_name, any_treedb) {
            if(json_object_get(any_treedb, topic_name)) {
                open = TRUE;
                break;
            }
        }
        if(open) {
            continue;
        }

        char topic_dir[PATH_MAX];
        if(!build_path(topic_dir, sizeof(topic_dir), directory, topic_name, NULL)) {
            ret = -1;   // Error already logged
        } else if(file_exists(topic_dir, "topic_cols.json")) {
            json_t *cols = load_json_from_file(gobj, topic_dir, "topic_cols.json", 0);
            if(!cols) {
                ret = -1;   // Error already logged
            } else {
                ret = cols_have_files(gobj, cols)? 1: 0;
            }
            JSON_DECREF(cols)
        }
        if(ret != 0) {
            snprintf(bf, bfsize, "%s", topic_name);
        }
    }
    dir_array_free(&da);
    return ret;
}

typedef struct {
    hgobj gobj;
    json_t *known;      /* {id: true}: every id any treedb of the tranger has */
    json_t *taken;      /* the ids collected, or that would be */
    BOOL dry_run;
} blob_sweep_ctx_t;

/***************************************************************************
 *  One file of the blob directory: bytes nothing names, or a leftover.
 ***************************************************************************/
PRIVATE BOOL blob_sweep_cb(
    hgobj gobj_,
    void *user_data,
    wd_found_type type,
    char *fullpath,
    const char *directory,
    char *name,
    int level,
    wd_option opt
)
{
    blob_sweep_ctx_t *ctx = user_data;
    hgobj gobj = ctx->gobj;

    if(type != WD_TYPE_REGULAR_FILE) {
        return TRUE;
    }

    /*
     *  '<id>.<ext>', '<id>.<ext>.enc' when it is encrypted, and either of
     *  them with '.tmp' for a write that never renamed
     */
    char id[SHA256_HEX_LEN + 1];
    const char *dot = strchr(name, '.');
    size_t len = dot? (size_t)(dot - name): strlen(name);
    if(len != SHA256_HEX_LEN) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "gc: a file of the blob directory is not a blob, left alone",
            "path",         "%s", fullpath,
            NULL
        );
        return TRUE;
    }
    snprintf(id, sizeof(id), "%.*s", (int)len, name);
    if(!is_sha256_hex(id)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "gc: a file of the blob directory is not a blob, left alone",
            "path",         "%s", fullpath,
            NULL
        );
        return TRUE;
    }

    BOOL is_tmp = FALSE;
    size_t name_len = strlen(name);
    if(name_len > 4 && strcmp(name + name_len - 4, ".tmp")==0) {
        is_tmp = TRUE;      /* never the served file: write_blob renames */
    }
    BOOL known = json_object_get(ctx->known, id)? TRUE: FALSE;
    if(known && !is_tmp) {
        return TRUE;
    }

    if(!ctx->dry_run) {
        if(unlink(fullpath) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "gc: cannot remove a blob nothing names",
                "path",         "%s", fullpath,
                "errno",        "%s", strerror(errno),
                NULL
            );
            return TRUE;
        }
        tr2_note_replaced(fullpath);
    }
    if(treedb_trace) {
        gobj_trace_msg(gobj, "gc: blob %s %s", ctx->dry_run? "would take": "taken", fullpath);
    }
    /*
     *  A leftover of an id that HAS a row took nothing away: the asset is
     *  still there and the answer must not say it was collected.
     */
    if(!known && !json_str_in_list(gobj, ctx->taken, id, 0)) {
        json_array_append_new(ctx->taken, json_string(id));
    }
    return TRUE;
}

/***************************************************************************
 *  Did every topic that links an asset load whole, in every treedb of the
 *  tranger? A node that did not load links its asset all the same: the
 *  asset would read as linked by nobody. `__assets__` itself counts too
 *  (its rows are what asset_linked_by_other_treedb() reads), and so does
 *  any topic that did not open: the hooks of `__assets__` do not name it.
 *  Logged when not.
 ***************************************************************************/
PRIVATE BOOL file_topics_loaded_whole(hgobj gobj, json_t *tranger)
{
    json_t *topics = json_array();
    json_array_append_new(topics, json_string(TREEDB_ASSETS_TOPIC));
    json_t *assets_cols = tranger2_dict_topic_desc_cols(tranger, TREEDB_ASSETS_TOPIC);
    const char *hook_name; json_t *hook_col;
    json_object_foreach(assets_cols, hook_name, hook_col) {
        json_t *desc_flag = kw_get_dict_value(gobj, hook_col, "flag", 0, 0);
        if(!kw_has_word(gobj, desc_flag, "hook", 0)) {
            continue;
        }
        json_t *hook = kw_get_dict(gobj, hook_col, "hook", 0, 0);
        const char *child_topic; json_t *jn_child_col;
        json_object_foreach(hook, child_topic, jn_child_col) {
            json_array_append_new(topics, json_string(child_topic));
        }
    }
    JSON_DECREF(assets_cols)

    BOOL whole = TRUE;
    const char *any_name; json_t *any_treedb;
    json_object_foreach(json_object_get(tranger, "treedbs"), any_name, any_treedb) {
        const char *not_opened = topic_not_opened(tranger, any_name);
        if(not_opened) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "a topic did not open: the assets that its records link are unknown",
                "treedb_name",  "%s", any_name,
                "topic_name",   "%s", not_opened,
                NULL
            );
            whole = FALSE;
            continue;
        }
        int idx; json_t *jn_topic;
        json_array_foreach(topics, idx, jn_topic) {
            const char *topic_name = json_string_value(jn_topic);
            if(!topic_loaded_whole(tranger, any_name, topic_name)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "a topic that links assets did not load whole",
                    "treedb_name",  "%s", any_name,
                    "topic_name",   "%s", topic_name,
                    NULL
                );
                whole = FALSE;
            }
        }
    }
    JSON_DECREF(topics)
    return whole;
}

/***************************************************************************
 *  The bytes with NO row, which the rows can never lead anybody to.
 *
 *  The blob is written before the index node on purpose (a node pointing
 *  at nothing repairs itself never), so a write that died in between
 *  leaves bytes nothing names -- and so does a `.tmp` of a write that
 *  never reached its rename. Everything else in the store is read through
 *  the rows, so nothing but this pass will ever see them again.
 *
 *  `.blobs` is the TRANGER's, shared by every treedb it holds, and so is
 *  the topic __assets__: what counts as named is every KEY of the topic.
 *  The index of a treedb is what it loaded at its open plus what it wrote
 *  itself. A row that ANOTHER treedb wrote after that open is in no index
 *  once the other is closed, and its bytes went with a gc that was refused
 *  (up to 7.44.5). Master only, like the whole gc.
 ***************************************************************************/
PRIVATE int sweep_orphan_blobs(
    hgobj gobj,
    json_t *tranger,
    json_t *taken,      // NOT owned, the ids the gc answers
    BOOL dry_run,
    const char **prefused   // optional: why nothing was swept
)
{
    const char *directory = kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED);
    char blobs[PATH_MAX];
    if(!build_path(blobs, sizeof(blobs), directory, TREEDB_BLOBS_DIR, NULL)) {
        return -1;  // Error already logged
    }
    if(!is_directory(blobs)) {
        return 0;   // No bytes were ever stored
    }

    const char *any_name; json_t *any_treedb;
    json_object_foreach(json_object_get(tranger, "treedbs"), any_name, any_treedb) {
        if(!topic_loaded_whole(tranger, any_name, TREEDB_ASSETS_TOPIC)) {
            /*
             *  A row that did not load names bytes all the same: they would
             *  read as bytes no row names.
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "gc: the blobs are not swept, __assets__ did not load whole",
                "treedb_name",  "%s", any_name,
                NULL
            );
            if(prefused) {
                *prefused = "gc: the blobs are not swept, __assets__ did not load whole";
            }
            return -1;
        }
    }

    json_t *known = json_object();
    json_object_foreach(json_object_get(tranger, "treedbs"), any_name, any_treedb) {
        json_t *indexx = treedb_get_id_index(tranger, any_name, TREEDB_ASSETS_TOPIC);
        const char *id; json_t *node;
        json_object_foreach(indexx, id, node) {
            json_object_set_new(known, id, json_true());
        }
    }
    json_t *keys = tranger2_list_keys(tranger, TREEDB_ASSETS_TOPIC);
    int idx; json_t *jn_key;
    json_array_foreach(keys, idx, jn_key) {
        json_object_set_new(known, json_string_value(jn_key), json_true());
    }
    JSON_DECREF(keys)

    blob_sweep_ctx_t ctx = {
        .gobj = gobj,
        .known = known,
        .taken = taken,
        .dry_run = dry_run
    };
    int ret = walk_dir_tree(
        gobj,
        blobs,
        0,
        WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
        blob_sweep_cb,
        &ctx
    );
    JSON_DECREF(known)
    if(ret < 0) {
        return -1;  // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  Is a snap active in any treedb of the tranger? Its nodes in memory are
 *  then the snap's photo: a node written after the snap is not there, and
 *  what it links reads as linked by nobody. `__assets__` itself is never
 *  tagged, so its rows are all loaded all the same.
 ***************************************************************************/
PRIVATE const char *treedb_with_a_snap_active(json_t *tranger)
{
    const char *any_name; json_t *any_treedb;
    json_object_foreach(json_object_get(tranger, "treedbs"), any_name, any_treedb) {
        if(current_snap_tag(tranger, any_name) != 0) {
            return any_name;
        }
    }
    return NULL;
}

/***************************************************************************
 *  What must be known before an asset goes, for the gc and for the delete
 *  of one asset: the live links are in memory (no snap active, every topic
 *  with files open and loaded whole), and what the snapshots hold.
 *  Return the assets that the snapshots hold, {id: true}, YOURS. NULL when
 *  it is not known: no asset can go, `*cause` says why (the detail logged).
 ***************************************************************************/
PRIVATE json_t *assets_held_if_links_known(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char **cause
)
{
    const char *snap_treedb = treedb_with_a_snap_active(tranger);
    if(snap_treedb) {
        *cause = "a snap is active, the nodes in memory are its photo and not the live links "
                 "(deactivate it first)";
        return NULL;    // The caller logs the cause
    }
    json_t *held = assets_held_by_snaps(gobj, tranger, treedb_name);
    if(!held) {
        *cause = "cannot tell which assets a snapshot links (see the log)";
        return NULL;    // Error already logged
    }
    if(!file_topics_loaded_whole(gobj, tranger)) {
        *cause = "a topic that links assets did not load whole, the live links are unknown (see the log)";
        JSON_DECREF(held)
        return NULL;    // Error already logged
    }
    char not_open[NAME_MAX + 1];
    int ret = topic_with_files_not_open(gobj, tranger, not_open, sizeof(not_open));
    if(ret != 0) {
        if(ret > 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "a topic with files is open in no treedb: the assets that its records link are unknown",
                "treedb_name",  "%s", treedb_name,
                "topic_name",   "%s", not_open,
                NULL
            );
        }
        *cause = "a topic of this store with files is not open, its links are unknown: "
                 "open its treedb, or delete the topic if it is gone (see the log)";
        JSON_DECREF(held)
        return NULL;
    }
    return held;
}

/***************************************************************************
 *  The assets the OTHER instances of a node name, in memory: every node
 *  the secondary indexes hold, of every treedb of the tranger, in each
 *  topic with a `file` column and pkey2s. An asset is what an instance
 *  holds, and after a reload only the primaries are linked, so the hooks
 *  of __assets__ do not show what the other instances name: the gc took
 *  the asset of an instance that is not the primary (up to 7.25.4), and
 *  if that instance became the primary the reload said "Node not found".
 *  Return a dict used as a set, {id: true}. YOURS.
 ***************************************************************************/
PRIVATE json_t *assets_named_by_instances(hgobj gobj, json_t *tranger)
{
    json_t *named = json_object();
    json_t *assets_cols = tranger2_dict_topic_desc_cols(tranger, TREEDB_ASSETS_TOPIC);

    const char *hook_name; json_t *hook_col;
    json_object_foreach(assets_cols, hook_name, hook_col) {
        json_t *desc_flag = kw_get_dict_value(gobj, hook_col, "flag", 0, 0);
        if(!kw_has_word(gobj, desc_flag, "hook", 0)) {
            continue;
        }
        json_t *hook = kw_get_dict(gobj, hook_col, "hook", 0, 0);
        const char *child_topic; json_t *jn_child_col;
        json_object_foreach(hook, child_topic, jn_child_col) {
            const char *child_col = json_string_value(jn_child_col);
            json_t *pkey2s = treedb_topic_pkey2s(tranger, child_topic);
            if(!child_col || json_array_size(pkey2s) == 0) {
                JSON_DECREF(pkey2s)
                continue;
            }
            const char *any_name; json_t *any_treedb;
            json_object_foreach(json_object_get(tranger, "treedbs"), any_name, any_treedb) {
                int idx; json_t *jn_pkey2_name;
                json_array_foreach(pkey2s, idx, jn_pkey2_name) {
                    const char *pkey2_name = json_string_value(jn_pkey2_name);
                    if(empty_string(pkey2_name)) {
                        continue;
                    }
                    json_t *indexy = treedb_get_pkey2_index(tranger, any_name, child_topic, pkey2_name);
                    const char *key; json_t *slots;
                    json_object_foreach(indexy, key, slots) {
                        const char *key2; json_t *instance;
                        json_object_foreach(slots, key2, instance) {
                            json_t *value = json_object_get(instance, child_col);
                            if(!value) {
                                continue;
                            }
                            json_t *refs = get_fkey_refs(value);
                            int idx2; json_t *jn_ref;
                            json_array_foreach(refs, idx2, jn_ref) {
                                char parent_topic[NAME_MAX];
                                char parent_id[NAME_MAX];
                                char parent_hook[NAME_MAX];
                                if(decode_parent_ref(
                                        json_string_value(jn_ref),
                                        parent_topic, sizeof(parent_topic),
                                        parent_id, sizeof(parent_id),
                                        parent_hook, sizeof(parent_hook)) &&
                                    strcmp(parent_topic, TREEDB_ASSETS_TOPIC)==0) {
                                    json_object_set_new(named, parent_id, json_true());
                                }
                            }
                            JSON_DECREF(refs)
                        }
                    }
                }
            }
            JSON_DECREF(pkey2s)
        }
    }
    JSON_DECREF(assets_cols)
    return named;
}

/***************************************************************************
 *  The asset ROWS no live node and no snapshot links: taken (row and
 *  bytes, see treedb_delete_node), or listed with `dry_run`. Return the
 *  ids, YOURS; NULL when the gc is refused (`refused` says why, logged)
 *  or on an error (logged, `refused` empty). A refusal takes nothing.
 ***************************************************************************/
PRIVATE json_t *gc_asset_rows(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    BOOL dry_run,
    char *refused,
    size_t refused_size
)
{
    *refused = 0;

    json_t *indexx = treedb_get_id_index(tranger, treedb_name, TREEDB_ASSETS_TOPIC);
    if(!indexx) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "__assets__ index not found",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        return NULL;
    }

    /*--------------------------------------------*
     *  What the snapshots still point at, and
     *  whether the live links are all in memory
     *--------------------------------------------*/
    const char *cause = NULL;
    json_t *held = assets_held_if_links_known(gobj, tranger, treedb_name, &cause);
    if(!held) {
        snprintf(refused, refused_size, "gc refused: %s", cause);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", refused,
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        gobj_log_set_last_message("%s", refused);
        return NULL;
    }

    /*--------------------------------------------*
     *  The hooks of __assets__: the live links
     *--------------------------------------------*/
    json_t *assets_cols = tranger2_dict_topic_desc_cols(tranger, TREEDB_ASSETS_TOPIC);
    json_t *hook_names = json_array();
    const char *hook_name; json_t *hook_col;
    json_object_foreach(assets_cols, hook_name, hook_col) {
        json_t *desc_flag = kw_get_dict_value(gobj, hook_col, "flag", 0, 0);
        if(kw_has_word(gobj, desc_flag, "hook", 0)) {
            json_array_append_new(hook_names, json_string(hook_name));
        }
    }
    JSON_DECREF(assets_cols)

    /*--------------------------------------------*
     *  What no live node links, nor names
     *  (the instances that are not the primary)
     *--------------------------------------------*/
    json_t *named = assets_named_by_instances(gobj, tranger);
    json_t *orphans = json_array();
    const char *id; json_t *node;
    json_object_foreach(indexx, id, node) {
        if(asset_node_is_linked(node, hook_names)) {
            continue;
        }
        if(json_object_get(held, id)) {
            continue;
        }
        if(json_object_get(named, id)) {
            continue;
        }
        if(asset_linked_by_other_treedb(gobj, tranger, treedb_name, id)) {
            continue;
        }
        json_array_append_new(orphans, json_string(id));
    }
    JSON_DECREF(named)
    JSON_DECREF(hook_names)
    JSON_DECREF(held)

    if(dry_run) {
        return orphans;
    }

    /*--------------------------------------------*
     *  Take them: row and bytes (see treedb_delete_node)
     *--------------------------------------------*/
    json_t *deleted = json_array();
    int idx; json_t *jn_id;
    json_array_foreach(orphans, idx, jn_id) {
        const char *orphan_id = json_string_value(jn_id);
        json_t *orphan = treedb_get_node(tranger, treedb_name, TREEDB_ASSETS_TOPIC, orphan_id);
        if(!orphan) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "gc: the orphan asset is gone between the two passes",
                "treedb_name",  "%s", treedb_name,
                "id",           "%s", orphan_id,
                NULL
            );
            continue;
        }
        if(delete_node(tranger, orphan, 0, TRUE)==0) {
            json_array_append(deleted, jn_id);
        } else {
            // Error already logged: the answer says it by not listing this id
            continue;
        }
    }
    JSON_DECREF(orphans)
    return deleted;
}

/***************************************************************************
 *  A replica deletes nothing: the sweep would unlink the files of its master
 ***************************************************************************/
PRIVATE BOOL only_master_collects(hgobj gobj, json_t *tranger, const char *treedb_name)
{
    if(!json_boolean_value(json_object_get(tranger, "master"))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Only master can collect the files",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The garbage collector of the bytes: an asset that no live node links
 *  AND no snapshotted version of a node links is garbage.
 *
 *  Never automatic: `treedb_delete_node` with `force` UNLINKS the children
 *  rather than deleting them, so an unlinked asset is a normal intermediate
 *  state of a bulk operation. Somebody asks for this.
 *
 *  It reads the snapshots for real: every tagged instance of every topic
 *  with a `file` column is walked on disk, which is what makes the answer
 *  conservative. And it refuses while a snap is active in any treedb of the
 *  tranger: the nodes in memory are the snap's photo, and it took the
 *  asset of every node written after the snap (there since 7.18.1).
 *
 *  And it takes the bytes with no row too (sweep_orphan_blobs): the write
 *  path puts the blob down before the index node, so an interrupted write
 *  leaves bytes that no row will ever lead anybody to. Return the list of
 *  the ids taken (or, dry_run, the ids it would take). Return is YOURS.
 *
 *  A refusal answers NULL and takes NOTHING, not even the bytes no row
 *  names: a caller that can only say "refused" cannot say what was swept.
 *  treedb_gc_files2() sweeps them on a refusal too, and says which.
 ***************************************************************************/
PUBLIC json_t *treedb_gc_files(
    json_t *tranger,
    const char *treedb_name,
    BOOL dry_run
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!only_master_collects(gobj, tranger, treedb_name)) {
        return NULL;    // Error already logged
    }

    char refused[256];
    json_t *taken = gc_asset_rows(gobj, tranger, treedb_name, dry_run, refused, sizeof(refused));
    if(!taken) {
        return NULL;    // Error already logged, nothing taken
    }

    /*--------------------------------------------*
     *  And the bytes that no row ever named
     *--------------------------------------------*/
    sweep_orphan_blobs(gobj, tranger, taken, dry_run, NULL);   // Errors already logged

    return taken;
}

/***************************************************************************
 *  See tr_treedb.h
 ***************************************************************************/
PUBLIC json_t *treedb_gc_files2(
    json_t *tranger,
    const char *treedb_name,
    BOOL dry_run
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(!only_master_collects(gobj, tranger, treedb_name)) {
        return NULL;    // Error already logged
    }

    char refused[256];
    json_t *assets = gc_asset_rows(gobj, tranger, treedb_name, dry_run, refused, sizeof(refused));
    if(!assets && empty_string(refused)) {
        return NULL;    // Error already logged, nothing taken
    }

    json_t *report = json_object();
    json_object_set_new(report, "dry_run", json_boolean(dry_run));
    if(!empty_string(refused)) {
        json_object_set_new(report, "refused", json_string(refused));
        assets = json_array();
    }
    json_object_set_new(report, "assets", assets);

    /*--------------------------------------------*
     *  The bytes no row names need neither
     *  answer: no link nor snapshot can lead
     *  to them. Swept on a refusal too.
     *--------------------------------------------*/
    json_t *blobs = json_array();
    const char *blobs_refused = NULL;
    sweep_orphan_blobs(gobj, tranger, blobs, dry_run, &blobs_refused);  // Errors already logged
    if(blobs_refused) {
        json_object_set_new(report, "blobs_refused", json_string(blobs_refused));
    }
    /*
     *  A leftover of an asset taken above is named once, in `assets`
     */
    json_t *blobs_only = json_array();
    int idx; json_t *jn_id;
    json_array_foreach(blobs, idx, jn_id) {
        if(!json_str_in_list(gobj, assets, json_string_value(jn_id), 0)) {
            json_array_append(blobs_only, jn_id);
        }
    }
    JSON_DECREF(blobs)
    json_object_set_new(report, "blobs", blobs_only);

    if(!empty_string(refused) && json_array_size(blobs_only) > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", dry_run?
                "gc: the asset rows were refused; blobs no row names would be taken" :
                "gc: the asset rows were refused; blobs no row names were taken",
            "treedb_name",  "%s", treedb_name,
            "ids",          "%j", blobs_only,
            NULL
        );
    }

    return report;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE gbuffer_t *read_whole_file(hgobj gobj, const char *path, size_t max_size)
{
    off_t size = filesize(path);
    if(size <= 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "File is empty or cannot be stat'ed",
            "path",         "%s", path,
            NULL
        );
        return 0;
    }
    if((size_t)size > max_size) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "File over max_size",
            "path",         "%s", path,
            "size",         "%ld", (long)size,
            "max_size",     "%ld", (long)max_size,
            NULL
        );
        return 0;
    }
    int fd = open(path, O_RDONLY);
    if(fd < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot open file",
            "path",         "%s", path,
            "errno",        "%s", strerror(errno),
            NULL
        );
        return 0;
    }
    gbuffer_t *gbuf = gbuffer_create((size_t)size, (size_t)size);
    if(!gbuf) {
        close(fd);
        return 0;   // Error already logged
    }
    char chunk[16*1024];
    off_t readed = 0;
    while(readed < size) {
        ssize_t ln = read(fd, chunk, sizeof(chunk));
        if(ln <= 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot read file",
                "path",         "%s", path,
                "errno",        "%s", strerror(errno),
                NULL
            );
            close(fd);
            GBUFFER_DECREF(gbuf)
            return 0;
        }
        gbuffer_append(gbuf, chunk, (size_t)ln);
        readed += ln;
    }
    close(fd);
    return gbuf;
}

/***************************************************************************
 *  One file of the import walk.
 ***************************************************************************/
PRIVATE BOOL files_import_cb(
    hgobj gobj_,
    void *user_data,
    wd_found_type type,
    char *fullpath,
    const char *directory,
    char *name,
    int level,
    wd_option opt
)
{
    files_import_ctx_t *ctx = user_data;
    hgobj gobj = ctx->gobj;

    if(type != WD_TYPE_REGULAR_FILE) {
        return TRUE;
    }

    const char *rel = fullpath;
    size_t root_len = strlen(ctx->root);
    if(strncmp(fullpath, ctx->root, root_len)==0) {
        rel = fullpath + root_len;
        while(*rel == '/') {
            rel++;
        }
    }

    const char *content_type = treedb_content_type_of_name(name);
    if(!files_type_allowed(gobj, ctx->tranger, ctx->treedb_name, 0, content_type)) {
        json_object_set_new(ctx->stats, "skipped",
            json_integer(kw_get_int(gobj, ctx->stats, "skipped", 0, 0) + 1)
        );
        return TRUE;
    }
    if(ctx->dry_run) {
        json_object_set_new(ctx->stats, "would_import",
            json_integer(kw_get_int(gobj, ctx->stats, "would_import", 0, 0) + 1)
        );
        return TRUE;
    }

    gbuffer_t *gbuf = read_whole_file(
        gobj, fullpath,
        (size_t)files_ceiling_max_size(gobj, ctx->tranger, ctx->treedb_name)
    );
    if(!gbuf) {
        json_object_set_new(ctx->stats, "failed",
            json_integer(kw_get_int(gobj, ctx->stats, "failed", 0, 0) + 1)
        );
        return TRUE;    // Error already logged; one bad file must not stop the import
    }
    size_t size = gbuffer_leftbytes(gbuf);

    char reason[256];
    json_t *node = store_file_bytes(
        gobj, ctx->tranger, ctx->treedb_name,
        gbuffer_cur_rd_pointer(gbuf), size,
        content_type, name, ctx->uploaded_by,
        0, "",
        reason, sizeof(reason)
    );
    GBUFFER_DECREF(gbuf)
    if(!node) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "cannot import file",
            "path",         "%s", fullpath,
            "cause",        "%s", reason,
            NULL
        );
        json_object_set_new(ctx->stats, "failed",
            json_integer(kw_get_int(gobj, ctx->stats, "failed", 0, 0) + 1)
        );
        return TRUE;
    }

    json_object_set_new(ctx->files, rel, json_string(kw_get_str(gobj, node, "id", "", 0)));
    json_object_set_new(ctx->stats, "imported",
        json_integer(kw_get_int(gobj, ctx->stats, "imported", 0, 0) + 1)
    );
    json_object_set_new(ctx->stats, "bytes",
        json_integer(kw_get_int(gobj, ctx->stats, "bytes", 0, 0) + (json_int_t)size)
    );
    return TRUE;
}

/***************************************************************************
 *  The second door: a directory already on the node becomes N assets in
 *  one call and no bytes on the wire. It creates index nodes, it does not
 *  link them, and it ANSWERS the map `path -> id`, told once and then
 *  thrown away: where a file came from is a fact of the load, not of the
 *  asset.
 *
 *  Confined to `import_root`, and an empty root means REFUSED: a call that
 *  reads a path is a call that reads anything on the node.
 *
 *  Return {"imported","would_import","skipped","failed","bytes","files"}
 *  (YOURS), or NULL with the cause in gobj_log_last_message().
 ***************************************************************************/
PUBLIC json_t *treedb_import_files(
    json_t *tranger,
    const char *treedb_name,
    const char *import_root,
    const char *source_dir,
    BOOL dry_run,
    const char *uploaded_by
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    if(empty_string(import_root)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "import refused: no import_root configured",
            "treedb_name",  "%s", treedb_name,
            NULL
        );
        gobj_log_set_last_message("import of files is disabled, 'import_root' is empty");
        return NULL;
    }
    if(!source_dir) {
        source_dir = "";
    }
    BOOL dotdot = FALSE;
    for(const char *p = source_dir; *p; ) {
        const char *q = strchr(p, '/');
        size_t n = q? (size_t)(q - p): strlen(p);
        if(n == 2 && p[0]=='.' && p[1]=='.') {
            dotdot = TRUE;
            break;
        }
        if(!q) {
            break;
        }
        p = q + 1;
    }
    if(dotdot) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "import refused: source_dir carries '..'",
            "source_dir",   "%s", source_dir,
            NULL
        );
        gobj_log_set_last_message("'source_dir' cannot contain '..'");
        return NULL;
    }
    char asked[PATH_MAX];
    if(!build_path(asked, sizeof(asked), import_root, source_dir, NULL)) {
        gobj_log_set_last_message("import path too long");
        return NULL;    // Error already logged
    }

    if(!is_directory(asked)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "import refused: not a directory",
            "path",         "%s", asked,
            NULL
        );
        gobj_log_set_last_message("'%s' is not a directory", asked);
        return NULL;
    }

    /*
     *  And RESOLVED, not only spelled: the walk never follows a symlink it
     *  finds inside the tree (it reads every entry with lstat), but the
     *  directory it STARTS at is opened -- so a link at the top of
     *  `source_dir` (`import_root/site/escape -> /etc`) was walked as if
     *  it were the root's own. The confinement is the whole security of
     *  this command, so it is checked on the path both ends really name.
     */
    char root[PATH_MAX];
    char real_import_root[PATH_MAX];
    if(!realpath(import_root, real_import_root) || !realpath(asked, root)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "import refused: cannot resolve the path",
            "path",         "%s", asked,
            "errno",        "%s", strerror(errno),
            NULL
        );
        gobj_log_set_last_message("cannot resolve '%s'", asked);
        return NULL;
    }
    size_t real_root_len = strlen(real_import_root);
    if(strncmp(root, real_import_root, real_root_len)!=0 ||
            (root[real_root_len] && root[real_root_len] != '/')) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "import refused: the path leaves 'import_root'",
            "import_root",  "%s", real_import_root,
            "path",         "%s", root,
            NULL
        );
        gobj_log_set_last_message("'%s' is out of 'import_root'", source_dir);
        return NULL;
    }

    json_t *stats = json_pack("{s:s, s:b, s:i, s:i, s:i, s:i, s:i, s:{}}",
        "source_dir",   root,
        "dry_run",      dry_run,
        "imported",     0,
        "would_import", 0,
        "skipped",      0,
        "failed",       0,
        "bytes",        0,
        "files"
    );
    files_import_ctx_t ctx = {
        .gobj = gobj,
        .tranger = tranger,
        .treedb_name = treedb_name,
        .root = real_import_root,   /* the resolved one: `rel` is cut from it */
        .uploaded_by = uploaded_by,
        .dry_run = dry_run,
        .stats = stats,
        .files = json_object_get(stats, "files")
    };

    if(walk_dir_tree(
        gobj,
        root,
        0,
        WD_RECURSIVE|WD_MATCH_REGULAR_FILE,
        files_import_cb,
        &ctx
    ) < 0) {
        JSON_DECREF(stats)
        gobj_log_set_last_message("cannot walk '%s'", root);
        return NULL;    // Error already logged
    }

    return stats;
}




                        /*----------------------------*
                         *          Snaps
                         *----------------------------*/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t * treedb_get_activated_snap_tag(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    uint32_t *user_flag
)
{
    *user_flag = 0;

    json_t *jn_tag = json_pack("{s:b}",
        "active", 1
    );
    json_t *snaps = treedb_list_nodes( // Return MUST be decref
        tranger,
        treedb_name,
        "__snaps__",
        jn_tag,  // filter, owned
        0   // match_fn
    );
    int size = (int)json_array_size(snaps);
    if(size == 0) {
        JSON_DECREF(snaps)
        return 0;

    } else if(size > 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Too much actives tags",
            NULL
        );
        gobj_trace_json(gobj, snaps, "Too much actives tags");

        /*
         *  The last one stays the active one; the others are deactivated,
         *  on disk. A save that fails leaves the flag as the disk has it:
         *  memory said inactive while the disk said active, and the next
         *  open found them all active again. A replica does not try (its
         *  saves are refused): it answers the last one, as the master
         *  does, and leaves the repair to the master.
         */
        BOOL master = kw_get_bool(gobj, tranger, "master", 0, KW_REQUIRED);
        int idx; json_t *snap;
        json_array_foreach(snaps, idx, snap) {
            if(idx == size -1 || !master) {
                break;
            }
            json_object_set_new(snap, "active", json_false());
            if(treedb_save_node(tranger, snap)<0) {
                json_object_set_new(snap, "active", json_true());   // as on disk
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Cannot deactivate a snap of too many active ones, it stays active on disk",
                    "treedb_name",  "%s", treedb_name,
                    "snap",         "%s", kw_get_str(gobj, snap, "name", "", 0),
                    NULL
                );
            }
        }

        snap = json_array_get(snaps, size-1);
        *user_flag = (uint32_t)kw_get_int(gobj, snap, "id", 0, KW_REQUIRED|KW_WILD_NUMBER);
        JSON_DECREF(snaps)
        return snap;

    } else {
        json_t *snap = json_array_get(snaps, 0);
        *user_flag = kw_get_int(gobj, snap, "id", 0, KW_REQUIRED|KW_WILD_NUMBER);
        JSON_DECREF(snaps)
        return snap;
    }
}

/***************************************************************************
 *  The meta-tables are not part of the photo -- with ONE exception.
 *  `__graphs__` holds how the treedb was ARRANGED, and that is as much what
 *  the store looked like as the records are, so a snap freezes it and an
 *  activation reads it back (treedb_open_db() opens it filtered by the
 *  tag). `__snaps__` cannot tag itself, and `__assets__` is held by a snap
 *  another way -- assets_held_by_snaps() walks the links of the records the
 *  snap froze -- because its blobs are shared by every treedb of the
 *  tranger.
 ***************************************************************************/
PRIVATE BOOL topic_is_in_the_snaps(const char *topic_name)
{
    return (strncmp(topic_name, "__", 2)!=0 || strcmp(topic_name, "__graphs__")==0)? TRUE : FALSE;
}

/***************************************************************************
 *  Is every node that a shot tags in memory? Logged when not.
 ***************************************************************************/
PRIVATE BOOL snap_would_be_whole(
    hgobj gobj,
    json_t *tranger,
    const char *treedb_name,
    const char *snap_name
)
{
    const char *topic_name = NULL;
    const char *missing = NULL;
    json_t *per_treedb = json_object_get(json_object_get(tranger, "treedbs_load_failed"), treedb_name);
    const char *any_topic; json_t *jn_any;
    json_object_foreach(per_treedb, any_topic, jn_any) {
        if(!topic_is_in_the_snaps(any_topic)) {
            continue;
        }
        if(json_is_true(jn_any)) {
            topic_name = any_topic;
            break;
        }
        missing = id_without_node(tranger, treedb_name, any_topic);
        if(missing) {
            topic_name = any_topic;
            break;
        }
    }
    if(!topic_name) {
        return TRUE;
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TREEDB,
        "msg",          "%s", missing?
            "Cannot shoot a snap: a node did not load, the snap would not have it" :
            "Cannot shoot a snap: a topic did not open, the snap would not have its records",
        "treedb_name",  "%s", treedb_name,
        "topic_name",   "%s", topic_name,
        "id",           "%s", missing? missing : "",
        "snap",         "%s", snap_name,
        NULL
    );
    if(missing) {
        gobj_log_set_last_message(
            "Cannot shoot a snap: node '%s' of '%s' did not load, the snap would not have it", missing, topic_name
        );
    } else {
        gobj_log_set_last_message(
            "Cannot shoot a snap: topic '%s' did not open, the snap would not have its records", topic_name
        );
    }
    return FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int treedb_shoot_snap( // tag the current tree db
    json_t *tranger,
    const char *treedb_name,
    const char *snap_name,
    const char *description
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*
     *  A shot writes __snaps__ and tags records: on a replica it ended in the
     *  critical "Cannot save record tag", an exit(0) with on_critical_error=2.
     */
    if(!json_boolean_value(json_object_get(tranger, "master"))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Only master can shoot a snap",
            "treedb_name",  "%s", treedb_name,
            "snap",         "%s", snap_name,
            NULL
        );
        return -1;
    }

    /*
     *  A snap that did not load may be the active one, or have this name:
     *  both checks below would answer from what DID load.
     */
    if(!topic_loaded_whole(tranger, treedb_name, "__snaps__")) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot shoot a snap: __snaps__ did not load whole, the active snap is unknown",
            "treedb_name",  "%s", treedb_name,
            "snap",         "%s", snap_name,
            NULL
        );
        gobj_log_set_last_message("Cannot shoot a snap: __snaps__ did not load whole, the active snap is unknown");
        return -1;
    }

    /*
     *  `__clear__` is what activate-snap takes for "no snap": a snap of
     *  that name can never be activated
     */
    if(empty_string(snap_name) || strcmp(snap_name, "__clear__")==0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot shoot a snap with this name",
            "treedb_name",  "%s", treedb_name,
            "snap",         "%s", snap_name? snap_name : "",
            NULL
        );
        gobj_log_set_last_message("Cannot shoot a snap with the name '%s'", snap_name? snap_name : "");
        return -1;
    }

    /*
     *  Records that are not in memory do not get the tag: the snap would be
     *  a treedb without them, and only its activation would say it
     */
    if(!snap_would_be_whole(gobj, tranger, treedb_name, snap_name)) {
        return -1;  // Error already logged
    }

    /*-----------------------------------*
     *  Check if the tag already exists
     *-----------------------------------*/
    json_t *jn_tag = json_pack("{s:s}",
        "name", snap_name
    );
    json_t *snaps = treedb_list_nodes( // Return MUST be decref
        tranger,
        treedb_name,
        "__snaps__",
        jn_tag,  // filter, owned
        0   // match_fn
    );
    if(json_array_size(snaps)>0) {
        char temp[80];
        snprintf(temp, sizeof(temp), "Snap already exists: '%s'", snap_name);
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", temp,
            "snap",         "%s", snap_name,
            NULL
        );
        // gobj_log_info does not populate last_message; do it ourselves so
        // callers (e.g. c_node's cmd_shoot_snap) can surface the cause.
        gobj_log_set_last_message("%s", temp);
        JSON_DECREF(snaps)
        return -1;
    }
    JSON_DECREF(snaps)

    /*-----------------------------------*
     *  Not while a snap is active, nor
     *  while the treedb is still loaded
     *  from one: the primary index holds
     *  the snap's records, every key would
     *  take the clone branch below, and
     *  the photo would become the newest
     *  record of every key -- a restore.
     *-----------------------------------*/
    uint32_t active_tag = 0;
    json_t *active_snap = treedb_get_activated_snap_tag(gobj, tranger, treedb_name, &active_tag);
    if(active_snap || current_snap_tag(tranger, treedb_name) != 0) {
        char temp[NAME_MAX];
        if(active_snap) {
            snprintf(temp, sizeof(temp),
                "Cannot shoot a snap while snap '%s' is active: deactivate it first",
                kw_get_str(gobj, active_snap, "name", "", 0)
            );
        } else {
            snprintf(temp, sizeof(temp),
                "Cannot shoot a snap while the treedb is loaded from a snap: reload it first"
            );
        }
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", temp,
            "snap",         "%s", snap_name,
            NULL
        );
        gobj_log_set_last_message("%s", temp);
        return -1;
    }

    /*
     *  The id of the new snap is its tag: the 16 bits of user_flag of each
     *  record, where 0 is "no snap" and 0xFFFF is refused below. An id is
     *  never reused, so a topic that handed out 0xFFFE cannot take one snap
     *  more, and it is asked BEFORE anything is written: the row was
     *  created, the counter raised, and the shot ended in the critical
     *  below (the end of the yuno with on_critical_error 2), at every
     *  shot.
     */
    if(last_rowid_id(gobj, tranger, "__snaps__") >= 0xFFFE) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot shoot a snap: the ids of __snaps__ are spent, "
                                  "a snap id is a tag of 16 bits and is never reused",
            "treedb_name",  "%s", treedb_name,
            "snap",         "%s", snap_name,
            "last_id",      "%lld", (long long)last_rowid_id(gobj, tranger, "__snaps__"),
            NULL
        );
        gobj_log_set_last_message("Cannot shoot a snap: the ids of __snaps__ are spent");
        return -1;
    }

    /*
     *  The tag is the id of the snap, reserved now; the row of __snaps__ is
     *  written when every record has the tag. A shot cut by a stop, or with
     *  a tag that cannot be written, leaves records with the tag of a snap
     *  that does not exist, as a deleted snap does: nothing honours it, and
     *  its id is never reused. Up to 7.44.5 the row was written first: that
     *  snap was listed with a part of the records, and its activation loaded
     *  a treedb without the others.
     */
    json_int_t snap_id = get_next_rowid_id(gobj, tranger, "__snaps__");
    // The tag rides the appended record's md2 user_flag field, which is
    // uint16_t — so cap at 0xFFFE (treedb_open_db treats snap_tag=0 as
    // "no snap active").
    if(snap_id <= 0 || snap_id >= 0xFFFF) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot get the tag of a snap",
            "snap",         "%s", snap_name,
            "snap_id",      "%lld", (long long)snap_id,
            NULL
        );
        return -1;
    }
    uint32_t user_flag = (uint32_t)snap_id;

    int ret = 0;
    json_t *topics = treedb_topics(tranger, treedb_name, 0);
    int idx; json_t *jn_topic;
    json_array_foreach(topics, idx, jn_topic) {
        const char *topic_name = json_string_value(jn_topic);
        if(!topic_is_in_the_snaps(topic_name)) {
            continue;
        }

        /*------------------------------------------------------*
         *  Stamp the snap's user_flag on every current primary.
         *
         *  Two paths, depending on whether the record already
         *  carries a previous snap's tag:
         *
         *  - Untagged record (tag == 0) or same-snap re-stamp:
         *    write user_flag IN PLACE with tranger2_write_user_flag.
         *    No extra storage, no aliasing.
         *
         *  - Record already tagged by another snap (tag != 0 &&
         *    tag != user_flag): append a CLONE via
         *    tranger2_append_record so the previous snap keeps its
         *    own record. Cloning is required because user_flag is
         *    a single uint16_t per md2 instance — without cloning,
         *    the new snap would overwrite the older snap's tag and
         *    activate-snap(older) would lose those records.
         *
         *  Either way the node's metadata ends on the record of
         *  the node a reload would pick: the clone is its newest
         *  record, and what memory says of g_rowid, i_rowid and
         *  the immutable bit must be it.
         *  The tag stamped here marks the record this snap froze;
         *  a later save does not inherit it (see treedb_save_node).
         *------------------------------------------------------*/
        json_t *indexx = treedb_get_id_index(tranger, treedb_name, topic_name);
        if(!indexx) {
            // Not a treedb topic
            continue;
        }

        const char *node_id; json_t *node;
        json_object_foreach(indexx, node_id, node) {
            json_t *__md_treedb__ = json_object_get(node, "__md_treedb__");
            if(!__md_treedb__) {
                continue;
            }
            const char *key = node_id;
            uint64_t __t__ = (uint64_t)kw_get_int(gobj, __md_treedb__, "t", 0, 0);
            uint64_t i_rowid = (uint64_t)kw_get_int(gobj, __md_treedb__, "i_rowid", 0, 0);
            uint16_t existing_tag = (uint16_t)kw_get_int(gobj, __md_treedb__, "tag", 0, 0);

            if(existing_tag != 0 && existing_tag != (uint16_t)user_flag) {
                /*------------------------------------------------------*
                 *  Already tagged by another snap → clone via append.
                 *  The cloned record carries the new snap's tag; the
                 *  original record keeps its previous snap tag.
                 *
                 *  When another instance of the key wrote a newer record
                 *  than the primary (a new instance: it becomes the
                 *  primary at the next reload), that record is written
                 *  again after the clone, untagged: a shot does not
                 *  choose the primary of the next reload. The clone was
                 *  the newest record, and the new instance lost to the
                 *  photo (up to 7.25.4).
                 *------------------------------------------------------*/
                json_t *newer = newest_instance_of_key(tranger, node);
                if(append_node_record(gobj, tranger, topic_name, node, (uint16_t)user_flag)<0) {
                    ret += -1;
                    gobj_log_critical(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Cannot append cloned record for snap",
                        "topic_name",   "%s", topic_name,
                        "key",          "%s", key,
                        "snap",         "%s", snap_name,
                        "existing_tag", "%d", (int)existing_tag,
                        NULL
                    );
                } else if(newer && newer != node &&
                        append_node_record(gobj, tranger, topic_name, newer, 0)<0) {
                    ret += -1;
                    gobj_log_critical(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_TREEDB,
                        "msg",          "%s", "Cannot write again the newest record of a key after its clone: at the next reload the photo is its primary",
                        "topic_name",   "%s", topic_name,
                        "key",          "%s", key,
                        "snap",         "%s", snap_name,
                        NULL
                    );
                }
            } else if(tranger2_write_user_flag(
                    tranger, topic_name, key, __t__, i_rowid, (uint16_t)user_flag) < 0) {
                ret += -1;
                gobj_log_critical(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Cannot write tag",
                    "topic_name",   "%s", topic_name,
                    "key",          "%s", key,
                    "snap",         "%s", snap_name,
                    NULL
                );
            } else {
                // Keep the in-memory metadata coherent with the disk
                json_object_set_new(
                    __md_treedb__, "tag", json_integer((json_int_t)user_flag)
                );
            }
        }
    }
    JSON_DECREF(topics)

    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Snap not made: some of its records could not take its tag",
            "treedb_name",  "%s", treedb_name,
            "snap",         "%s", snap_name,
            "records",      "%d", -ret,
            NULL
        );
        gobj_log_set_last_message("Snap '%s' not made: %d records could not take its tag", snap_name, -ret);
        return -1;
    }

    /*
     *  Every record is tagged: the snap exists
     */
    time_t t;
    time(&t);
    struct tm tm;

#ifdef WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif

    char date[80];
    strftime(date, sizeof(date), "%d %b %Y %T %z", &tm);
    json_t *jn_new_snap = json_pack("{s:o, s:s, s:s, s:s, s:b}",
        "id", json_sprintf("%"JSON_INTEGER_FORMAT, snap_id),
        "name", snap_name,
        "date", date,
        "description", description,
        "active", 0
    );
    json_t *snap = treedb_create_node( // Return is NOT YOURS, pure node
        tranger,
        treedb_name,
        "__snaps__",
        jn_new_snap // owned
    );
    if(!snap) {
        gobj_log_critical(gobj, kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot save record tag",
            "snap",         "%s", snap_name,
            NULL
        );
        return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int treedb_activate_snap( // Activate tag, return the snap tag
    json_t *tranger,
    const char *treedb_name,
    const char *snap_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*
     *  An activation is a write of __snaps__: on a replica it changed the
     *  snap in memory, the save failed, and deactivate answered success.
     */
    if(!json_boolean_value(json_object_get(tranger, "master"))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Only master can activate a snap",
            "treedb_name",  "%s", treedb_name,
            "snap",         "%s", snap_name,
            NULL
        );
        return -1;
    }

    /*
     *  The snap to deactivate first may be one that did not load: two
     *  would be active on disk.
     */
    if(!topic_loaded_whole(tranger, treedb_name, "__snaps__")) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot activate a snap: __snaps__ did not load whole, the active snap is unknown",
            "treedb_name",  "%s", treedb_name,
            "snap",         "%s", snap_name,
            NULL
        );
        gobj_log_set_last_message("Cannot activate a snap: __snaps__ did not load whole, the active snap is unknown");
        return -1;
    }

    if(strcmp(snap_name, "__clear__")==0) {
        /*-------------------------*
         *  Deactivate snap
         *-------------------------*/
        uint32_t user_flag = 0;
        json_t *old_snap = treedb_get_activated_snap_tag(
            gobj,
            tranger,
            treedb_name,
            &user_flag
        );
        if(old_snap) {
            // desactivate tag
            json_object_set_new(old_snap, "active", json_false());
            if(treedb_save_node(tranger, old_snap)<0) {
                /*
                 *  Not saved: the snap is still the active one on disk, and
                 *  it goes on being it in memory. It answered 0, success.
                 */
                json_object_set_new(old_snap, "active", json_true());
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TREEDB,
                    "msg",          "%s", "Cannot deactivate snap",
                    "snap",         "%s", kw_get_str(gobj, old_snap, "name", "", 0),
                    NULL
                );
                gobj_log_set_last_message("Cannot deactivate snap '%s'",
                    kw_get_str(gobj, old_snap, "name", "", 0)
                );
                return -1;
            }
        }
        return 0;
    }

    /*
     *  __snaps__ is the tranger's, and a row of it does not say of which
     *  treedb the photo is: every treedb of the tranger loads under the
     *  active snap, and one that the shot did not tag loads empty.
     */
    const char *other_name; json_t *other_treedb;
    json_object_foreach(json_object_get(tranger, "treedbs"), other_name, other_treedb) {
        if(strcmp(other_name, treedb_name)==0) {
            continue;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "Cannot activate a snap: another treedb is open on the tranger, it would load empty",
            "treedb_name",  "%s", treedb_name,
            "other_treedb", "%s", other_name,
            "snap",         "%s", snap_name,
            NULL
        );
        gobj_log_set_last_message(
            "Cannot activate a snap: the treedb '%s' is open on the same tranger, it would load empty",
            other_name
        );
        return -1;
    }

    /*--------------------------------*
     *  Recover new activated snap
     *--------------------------------*/
    json_t *jn_tag = json_pack("{s:s}",
        "name", snap_name
    );
    json_t *snaps = treedb_list_nodes( // Return MUST be decref
        tranger,
        treedb_name,
        "__snaps__",
        jn_tag,  // filter, owned
        0   // match_fn
    );
    json_t *snap = json_array_get(snaps, 0);
    JSON_DECREF(snaps)

    if(!snap) {
        char temp[80];
        snprintf(temp, sizeof(temp), "Snap not found: '%s'", snap_name);
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", temp,
            "snap",         "%s", snap_name,
            NULL
        );
        // gobj_log_info does not populate last_message; do it ourselves so
        // callers (e.g. c_node's cmd_activate_snap) can surface the cause.
        gobj_log_set_last_message("%s", temp);
        return -1;
    }

    /*-------------------------------------*
     *  Deactivate current activated snap
     *-------------------------------------*/
    uint32_t user_flag = 0;
    json_t *old_snap = treedb_get_activated_snap_tag(
        gobj,
        tranger,
        treedb_name,
        &user_flag
    );
    if(old_snap) {
        if(snap == old_snap) {
            // Already active
            char temp[80];
            snprintf(temp, sizeof(temp), "Snap already activated: '%s'", snap_name);
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", temp,
                "snap",         "%s", snap_name,
                NULL
            );
            return (int)user_flag;
        }
        // desactivate tag
        json_object_set_new(old_snap, "active", json_false());
        if(treedb_save_node(tranger, old_snap)<0) {
            /*
             *  Two snaps active on disk is what a reload would find if the
             *  new one went on: the activation stops here, nothing moved.
             */
            json_object_set_new(old_snap, "active", json_true());
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TREEDB,
                "msg",          "%s", "Cannot deactivate snap",
                "snap",         "%s", kw_get_str(gobj, old_snap, "name", "", KW_REQUIRED),
                NULL
            );
            gobj_log_set_last_message("Cannot deactivate snap '%s'",
                kw_get_str(gobj, old_snap, "name", "", 0)
            );
            return -1;
        }
    }

    // activate tag
    json_object_set_new(snap, "active", json_true());

    int ret = treedb_save_node(tranger, snap);
    if(ret < 0) {
        /*
         *  The old snap was already saved inactive: left so, the treedb had
         *  no active snap, and its next load went to the latest instances
         *  instead of the snap the operator had (7.25.4). It is made the
         *  active one again.
         */
        json_object_set_new(snap, "active", json_false());  // Error already logged
        BOOL restored = TRUE;
        if(old_snap) {
            json_object_set_new(old_snap, "active", json_true());
            if(treedb_save_node(tranger, old_snap)<0) {
                json_object_set_new(old_snap, "active", json_false());  // as on disk
                restored = FALSE;   // Error already logged
            }
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", !old_snap?
                "Cannot activate snap" :
                restored?
                    "Cannot activate snap, the one active before is active again" :
                    "Cannot activate snap, NOR re-activate the one active before: no snap is active on disk",
            "snap",         "%s", snap_name,
            "old_snap",     "%s", old_snap? kw_get_str(gobj, old_snap, "name", "", 0): "",
            NULL
        );
        gobj_log_set_last_message("Cannot activate snap '%s'", snap_name);
        return ret;
    }

    /*  The tag of the snap just activated. It answered `user_flag`, the tag
     *  of the one it replaced (0 when none was active).  */
    return (int)kw_get_int(gobj, snap, "id", 0, KW_REQUIRED|KW_WILD_NUMBER);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *treedb_list_snaps( // Return MUST be decref, list of snaps
    json_t *tranger,
    const char *treedb_name,
    json_t *filter
)
{
    json_t *snaps = treedb_list_nodes( // Return MUST be decref
        tranger,
        treedb_name,
        "__snaps__",
        filter,  // filter, owned
        0   // match_fn
    );

    return snaps;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *create_template_record(
    const char *template_name, // used only for log
    json_t *cols,       // NOT owned
    json_t *kw          // Owned
)
{
    hgobj gobj = 0;
    json_t *new_record = json_object();
    if(!template_name) {
        template_name = "";
    }
    if(!kw) {
        kw = json_object();
    }

    const char *field; json_t *col;
    json_object_foreach(cols, field, col) {
        json_t *value = kw_get_dict_value(gobj, kw, field, 0, 0);
        if(!value || strcmp(field, "template_version")==0) {
            value = kw_get_dict_value(gobj, col, "default", 0, 0);
        }
        normalize_node_field_value(
            template_name,
            field,
            col,
            NULL,
            NULL,
            new_record,
            value
        );
    }

    JSON_DECREF(kw)

    return new_record;
}

/***************************************************************************
 *  Whether a topic of a schema is hooked to ITSELF: some hook column maps
 *  the topic's own name (places inside places). Only such a topic can be
 *  the `main_topic` of a treedb -- the one its tree hangs from.
 ***************************************************************************/
PRIVATE BOOL topic_hooks_itself(
    hgobj gobj,
    json_t *schema_topic,   // not owned
    const char *topic_name
)
{
    BOOL hooked = FALSE;
    json_t *cols = kwid_new_list(gobj, schema_topic, KW_VERBOSE, "cols");

    int idx; json_t *col;
    json_array_foreach(cols, idx, col) {
        json_t *flag = json_object_get(col, "flag");
        if(!flag || !kw_has_word(gobj, flag, "hook", 0)) {
            continue;
        }
        json_t *hook = json_object_get(col, "hook");
        if(json_is_object(hook) && json_object_get(hook, topic_name)) {
            hooked = TRUE;
            break;
        }
    }
    JSON_DECREF(cols)

    return hooked;
}
