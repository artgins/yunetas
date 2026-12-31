/****************************************************************************
 *          TR_TREEDB.C
 *
 *          Tree Database over TimeRanger
 *          Hierarchical tree of objects (nodes, records, messages)
 *          linked by child-parent relation.
 *
 *          Copyright (c) 2019 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include "timeranger2.h"

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DECLARE_EVENT(EV_TREEDB_UPDATE_NODE);
GOBJ_DECLARE_EVENT(EV_TREEDB_NODE_CREATED);
GOBJ_DECLARE_EVENT(EV_TREEDB_NODE_UPDATED);
GOBJ_DECLARE_EVENT(EV_TREEDB_NODE_DELETED);
GOBJ_DECLARE_EVENT(EV_TREEDB_NODE_LINKED);
GOBJ_DECLARE_EVENT(EV_TREEDB_NODE_UNLINKED);

/*------------------------*
 *      Callback flags
 *------------------------*/
typedef enum {
    TREEDB_CALLBACK_NO_FLAG      = 0,
    TREEDB_CALLBACK_LINK_EVENTS  = 0x0001,  // fire EV_TREEDB_NODE_LINKED/UNLINKED
} treedb_callback_flag_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/
/**rst**

    Rules:
        - In links only fkeys are saved in tranger (child node info).
        - Keys (id's) can't contain ` nor ^ characters.
        - A fkey field only can be fkey once, i.e, only can have one parent (???)

**rst**/

/**rst**
    Open tree db (Remember previously open tranger2_startup())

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
            then you must change the schema version and topic_version

    Option "impose" (with "persistent", master only)
        The schema passed wins over a NEWER one on disk too, and so does each
        of its topics: a stored schema_version or topic_version higher than
        the one passed is overwritten with it. An equal one is kept.
        Used to revert changes made to the schema outside the code
        (C_TREEDB's impose_c_schema).

    Return a dict inside of tranger with path "treedbs`{treedb_name}" DO NOT use it directly

    System topics:
        __snaps__
        __graphs__

**rst**/
PUBLIC json_t *treedb_open_db( // WARNING Return IS NOT YOURS!
    json_t *tranger,
    const char *treedb_name,
    json_t *jn_schema,  // owned
    const char *options // "persistent", "impose" (see above)
);
PUBLIC int treedb_close_db(
    json_t *tranger,
    const char *treedb_name
);

typedef int (*treedb_callback_t)(
    void *user_data,
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *operation,  // EV_TREEDB_NODE_CREATED,
                            // EV_TREEDB_NODE_UPDATED,
                            // EV_TREEDB_NODE_DELETED,
                            // EV_TREEDB_NODE_LINKED,
                            // EV_TREEDB_NODE_UNLINKED
    json_t *node            // owned
);

PUBLIC int treedb_set_callback(
    json_t *tranger,
    const char *treedb_name,
    treedb_callback_t treedb_callback,
    void *user_data,
    treedb_callback_flag_t flags
);

/***************************************************************************
    Return is NOT YOURS, pkey MUST be "id"
    WARNING This function don't load hook links.
    HACK IDEMPOTENT function

    Schema (jn_cols)
    ================

    Dictionary of
        $key: {
            "header":       string
            "fillspace":    integer
            "type":         enum
            "flag":         enum
            "default":      blob
            "placeholder":  string
        }

    "type" enum
    -----------

        // Real types

        "string"
        "integer"
        "object" or "dict"
        "array" or "list"
        "real"
        "boolean"
        "blob"

    "flag" enum
    -----------

        // Field attributes  (WARNING duplicated in lib_treedb.js)

        "persistent"    // stored on disk; implicit "readable", NOT "writable"
                        // (a treedb column is edited by a user only when it
                        // says "writable"; unlike SDF_PERSIST of a gobj attr,
                        // which implies SDF_WR). Without it: volatile.
        "required"
        "notnull"
        "wild"
        "inherit"
                        // For use in gobj attributes
        "readable"      // Field readable by user
        "writable"      // Field writable by user implicit "readable"
        "hidden"        // Field hidden to user
        "e2e"           // Field that only its end user reads: the CLIENT
                        // encrypts it ("e2e:1:<key id>:<nonce>:<ciphertext>",
                        // gobj-js e2e.js) and the treedb keeps that text. A
                        // plain value is refused. Only on a plain "string":
                        // not a hook, fkey, enum, file, time, now, rowid,
                        // template, inherit, not the id, no default, and
                        // not a pkey2 of its topic (the client writes
                        // another text at each update of the same value).
                        // The server cannot filter, sort nor check it.
        "stats"         // field with stats implicit "readable"
        "rstats"        // field with resettable stats implicit "stats"
        "pstats"        // field with persistent stats implicit "stats"

        // Field types

        "hook"          // special field types
        "fkey"
        "enum"

        // normal field types
        // (WARNING some of them not processed or checked by tranger2)
        // for example by js in frontend apps

        "template"
        "uuid"
        "rowid"
        "qualified"
        "password"
        "email"
        "url"
        "time"          // an integer epoch; a create with no value stamps it
        "now"           // stamped by the clock on EVERY write (integer)
        "date"
        "color"
        "image"        // a FILE: an url or a data uri, drawn with <img>
        "icon"         // the NAME of an icon of the app's set ("yi-bolt"),
                       // which is a different thing from a file
        "file"         // an fkey into __assets__: the bytes live on disk under
                       // the treedb, the index in memory. Goes WITH "fkey",
                       // on a "string" column (one file per column). See
                       // treedb_store_files() and DESIGN-treedb-files.md
        "tel"
        "table"
        "id"
        "currency"
        "hex"
        "binary"
        "percent"
        "base64"
        "coordinates"
        "gbuffer"
        "version"       // a version ("7.32.11-1", "2.24.9-7.34.19"): a frontend
                        // sorts it part by part, as version_cmp() compares,
                        // so 7.32.4 comes before 7.32.11

 ***************************************************************************/
PUBLIC json_t *treedb_create_topic( // WARNING Return is NOT YOURS
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_int_t topic_version,
    const char *topic_tkey,
    json_t *pkey2s, // owned, string or dict of string | [strings]
    json_t *jn_cols, // owned
    uint32_t snap_tag,
    BOOL system_topic, // TRUE: topic cannot be deleted (persisted in topic_var)
    BOOL create_schema
);

/*
 *  What treedb_create_topic() refuses of a NEW topic, asked BEFORE anything
 *  is created: a name of the topic rule (NAME_MAX at most); columns, a dict
 *  or a list of json objects, an `id` among them, each one of the column
 *  rule and what parse_schema_cols() accepts, a `file` column an `fkey` on a
 *  string, no column both `hook` and `fkey`; pkey2s of the column rule, not
 *  the pkey `id` nor the tkey, each one once, and each one naming a column.
 *  The names that go into a reference (`topic^id^hook`): no '^' in the
 *  topic name, nor in the id of a `hook` or a `file` column (a file column
 *  derives the hook `as_<topic>_<col>`), and a hook id shorter than
 *  NAME_MAX. Not the ids of the lists of
 *  its indexes, which hold the name of the tranger's gobj. And what only
 *  this asks, not treedb_create_topic(): a hook column of type dict or
 *  list, an fkey one of type dict, list or string (a store whose schema has
 *  another keeps its topic at the open). A fault is logged as
 *  treedb_create_topic() logs it: a WARNING inside the window of a peer's
 *  data (treedb_set_peer_data()), an ERROR outside. The columns are read
 *  from a copy. Return 0, or -1 with the cause in *why (static, may be NULL).
 */
PUBLIC int treedb_check_new_topic(
    hgobj gobj,             // the gobj that logs
    const char *treedb_name,
    const char *topic_name,
    const char *topic_tkey,
    json_t *pkey2s,         // NOT owned, string or dict of string | [strings]
    json_t *jn_cols,        // NOT owned, dict or list
    const char **why
);

/*
 *  The __assets__ hook every `file` column of `topics` derives,
 *  `as_<topic>_<col>`, asked BEFORE the topics are created: one that does
 *  not fit NAME_MAX (it was cut), or one that another `file` column derives
 *  too -- of `topics`, or already a hook of the __assets__ of `tranger`
 *  (NULL: none; a topic created into an open treedb is asked against the
 *  ones there). The name is ambiguous (topic `a` col `b_c` and topic `a_b`
 *  col `c` are both `as_a_b_c`), and the second column linked through the
 *  first one's hook, onto another topic's column. `topics` is a list of
 *  {"topic_name": name, "cols": dict or list}. A fault is logged as
 *  treedb_check_new_topic() logs it. Return 0, or -1 with the cause in
 *  *why (static, may be NULL).
 */
PUBLIC int treedb_check_file_hooks(
    hgobj gobj,             // the gobj that logs
    json_t *tranger,        // NOT owned, may be NULL
    const char *treedb_name,
    json_t *topics,         // NOT owned
    const char **why
);

PUBLIC int treedb_close_topic(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
);

PUBLIC int treedb_delete_topic(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
);

PUBLIC json_t *treedb_list_treedb( // Return a list with treedb names
    json_t *tranger,
    json_t *kw      // owned, a kw: released with KW_DECREF
);

PUBLIC json_t *treedb_topics( //Return a list with topic names of the treedb
    json_t *tranger,
    const char *treedb_name,
    json_t *jn_options // "dict" return list of dicts, otherwise return list of strings
);

PUBLIC size_t treedb_topic_size(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
);

/*------------------------------------*
 *      Utils
 *------------------------------------*/
PUBLIC json_t *treedb_create_system_schema(void); // Return the treedb meta-schema, owned
PUBLIC json_t *_treedb_create_topic_cols_desc(void);

PUBLIC int parse_schema(
    json_t *schema  // not owned
);
PUBLIC int parse_schema_cols( // Return 0 if ok or # of errors in negative
    json_t *cols_desc,  // NOT owned
    json_t *data        // owned
);
PUBLIC int parse_hooks(
    json_t *schema  // not owned
);
PUBLIC json_t *topic_desc_hook_names(
    json_t *topic_desc // owned
);
PUBLIC json_t *topic_desc_fkey_names(
    json_t *topic_desc // owned
);
PUBLIC json_t *get_hook_list(
    hgobj gobj,
    json_t *hook_data // NOT owned
);

PUBLIC int current_snap_tag(
    json_t *tranger,
    const char *treedb_name
);

/*
 *  The name rule of a COLUMN (an id of a column, a hook, an fkey): not empty
 *  and no path delimiter '`'. A column is a key, not a directory, so '/',
 *  "." and ".." are allowed; a treedb or topic name follows the stricter
 *  tranger2_name_is_identifier().
 */
PUBLIC BOOL treedb_col_name_is_identifier(const char *name);

PUBLIC BOOL treedb_is_treedbs_topic(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
);
/*
 *  Does the topic have in memory the node of every id with records on disk?
 *  FALSE: the topic did not open, or the newest record of an id was not read
 *  (damaged, or its key is not here), and the treedb goes on without that
 *  node. Its load said which ones ("treedb topic loaded WITHOUT the whole
 *  history of keys..."). For the caller that decides with what a node says,
 *  and to whom one that is absent and one that never was are not the same:
 *  C_AUTHZ, and what a role denies.
 */
PUBLIC BOOL treedb_topic_has_its_nodes(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
);
PUBLIC json_t *treedb_get_id_index( // WARNING Return is NOT YOURS
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
);
PUBLIC json_t *treedb_topic_pkey2s( // Return list with pkey2s
    json_t *tranger,
    const char *topic_name
);
PUBLIC json_t *treedb_topic_pkey2s_filter(
    json_t *tranger,
    const char *topic_name,
    json_t *node, // NO owned
    const char *id
);

PUBLIC int treedb_set_trace(BOOL set);

/*
 *  The data of the calls that follow comes from a PEER (C_NODE sets it around
 *  the calls of a command): a fault of the DATA -- a field required or of the
 *  wrong type, an fkey, a link that would close a cycle or an unlink of a
 *  child that does not hang there, a create of an id that exists -- is logged
 *  as a WARNING without a stack, not as an ERROR with one. So is a fault of
 *  the schema of a NEW topic, or of the schema a peer hands (the columns,
 *  the pkey2s, the hooks: treedb_check_new_topic(), parse_schema()); a store
 *  that does not open is an ERROR always. The subscribers the treedb publishes to, and the rt lists
 *  its appends feed, run OUTSIDE it: their own calls are a C caller's.
 *  And a create or an update leaves out what the data says of a column that
 *  is neither `persistent` nor `writable` (nor a link): it lives in memory
 *  and it is the yuno's to write (`yuno_running`, the pointer of a channel).
 *  Return the previous value: put it back after the calls.
 */
PUBLIC BOOL treedb_set_peer_data(BOOL peer_data);
PUBLIC BOOL treedb_peer_data(void);  // TRUE while the data in course is a peer's

PUBLIC BOOL decode_parent_ref( // parent_topic_name^parent_id^hook_name
    const char *pref,
    char *topic_name, int topic_name_size,
    char *id, int id_size,
    char *hook_name, int hook_name_size
);

PUBLIC BOOL decode_child_ref( // child_topic_name^child_id
    const char *pref,
    char *topic_name, int topic_name_size,
    char *id, int id_size
);


/*------------------------------------*
 *      Manage the tree's nodes
 *------------------------------------*/

/**rst**
    Create a new node
    A node whose tkey holds a time an md2 row cannot keep (negative, or past
    TRANGER2_MAX_TIME, as tranger2_record_tkey_time() computes it) is
    refused before anything is appended: a WARNING in a peer's window, an
    ERROR for a C caller (return NULL).
    The kw is released with the json pair: the `gbuffer` of a kw with a file
    is taken when its files are stored, and a refusal before that leaves it.
    Give json_incref(kw), and release yours with KW_DECREF. The same for
    treedb_update_node().
**rst**/
PUBLIC json_t *treedb_create_node( // WARNING Return is NOT YOURS, pure node
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *kw // owned
);

/**rst**
    Direct saving to tranger.
    The record is written UNTAGGED (user_flag 0), snap active or not: only
    treedb_shoot_snap() tags a record, and once. (Before 7.23.0 a save
    inherited the tag the node carried in memory; in 7.23.x it took the tag
    of the ACTIVATED snap.)
**rst**/
PUBLIC int treedb_save_node(
    json_t *tranger,
    json_t *node    // NOT owned, pure node.
);

/**rst**
    Mark/unmark a node as immutable (cannot be deleted).
    The mark rides the md2 system_flag (sf_immutable_record), NOT a data
    column: it persists across reload and is surfaced in __md_treedb__`immutable.
    Rewrites the node's current primary record in place (no new record appended);
    treedb_save_node() re-applies it on every later update, like the snap tag.
**rst**/
PUBLIC int treedb_set_node_immutable(
    json_t *tranger,
    json_t *node,   // NOT owned, pure node.
    BOOL set
);

/**rst**
    Update the existing current node with fields of kw
    HACK fkeys and hook fields are not updated!
    A pkey2 value names an instance: a kw that changes it is refused
    (return 0, nothing touched). A new instance is a treedb_create_node().
    A saved update that writes a tkey time an md2 row cannot keep is refused
    the same way as in treedb_create_node() (return 0, nothing touched).
    A save that fails takes the update back in memory, and tells no event
    (return 0).
**rst**/
PUBLIC json_t *treedb_update_node( // WARNING Return is NOT YOURS, pure node
    json_t *tranger,
    json_t *node,   // NOT owned, pure node.
    json_t *kw,     // owned
    BOOL save
);

/**rst**
    Write the record `kw` over `node` as ONE write, and save it: its fields
    (as treedb_update_node(); not with `with_fields` FALSE, for a node just
    created from kw), and its links replaced by the ones its fkey columns
    name (as treedb_replace_links()). It is the update-node with
    `autolink` of C_NODE.

    A link that cannot be made is logged and skipped, `*links_refused` says
    so, and the record is saved all the same. A save that fails takes the
    whole write back in memory, fields and links, and tells none of its
    events. Return the node (NOT yours), or NULL when the update is refused
    or the save fails (every failure logged).
**rst**/
PUBLIC json_t *treedb_update_node_and_links( // WARNING Return is NOT YOURS, pure node
    json_t *tranger,
    json_t *node,       // NOT owned, pure node
    json_t *kw,         // owned
    BOOL with_fields,   // FALSE: the links alone
    BOOL *links_refused // optional
);

/**rst**
    Set volatil values (not fkey, not hook, not persistent)
    (using default if not available)
**rst**/
PUBLIC int set_volatil_values(
    json_t *tranger,
    const char *topic_name,
    json_t *record,  // NOT owned
    json_t *kw, // NOT owned
    BOOL broadcast // if true treedb_callback EV_TREEDB_NODE_UPDATED
);

/**rst**
    "force" unlinks the children: without it a node with links is refused.
    "ignore_snaps" deletes a node a snapshot holds a record of; without it
    that is refused ("cannot delete node, a snapshot still holds it").
    The two are separate on purpose: `force` used to mean both, and every
    caller that forces for the links bypassed the snapshots too.

    `node` is the pure node as the index holds it: borrowed, never the
    caller's own reference. On success the index's reference is released
    with the key; on a refusal the node is left as it was, still indexed.

    A forced delete that is refused changes nothing: when a child cannot be
    saved unlinked, the node cannot be unlinked from its parents, or the
    key cannot be deleted, the children already unlinked are put back and
    saved again, the node keeps its links, and no event of the delete is
    told. One case is different: a child that cannot be saved again when
    it is put back stays unlinked, in memory as on disk (logged), and the
    events of ITS unlink are told, because that unlink stays.

    A node of `__assets__` is refused while a snapshot links it, and also
    when what links it is not known: with a snap active, a topic with files
    that is not open, a tagged record that cannot be read (the causes of
    treedb_gc_files()): "cannot delete asset, a snap is active, ...".
**rst**/
PUBLIC int treedb_delete_node(
    json_t *tranger,
    json_t *node,       // NOT owned: borrowed from the index, whose reference goes on success
    json_t *jn_options  // bool "force" (unlink children), bool "ignore_snaps"
);

/**rst**
    Durably delete ONE instance (one `pkey2` value) of a node: its slot in
    that secondary `pkey2` index goes, and EVERY md2 row of (id, pkey2
    value) is tombstoned on disk, so a reopen does not bring it back. The
    primary `id` index is not touched (route only a NON-primary instance
    here, as `c_node.c` does); `treedb_delete_node()` wipes a whole key.

    It does NOT look at links. It refuses an immutable record (nothing
    overrides that) and an instance a snapshot holds a record of
    (`ignore_snaps` overrides that; `force` does not). It refuses too, before
    anything is tombstoned or dropped, when it cannot read every row of the
    key: a row whose metadata or content cannot be read might be a row of
    this instance, and a partial tombstone brings it back at the next open.

    `node` is borrowed from the index; the index's reference goes only on
    success.
**rst**/
PUBLIC int treedb_delete_instance(
    json_t *tranger,
    json_t *node,           // pure node borrowed from the index; consumed only on success
    const char *pkey2_name,
    json_t *jn_options      // bool "ignore_snaps": skip the snapshot guard
);

PUBLIC int treedb_clean_node( // remove all links (fkeys)
    json_t *tranger,
    json_t *node,           // NOT owned, pure node
    BOOL save
);
PUBLIC int treedb_autolink( // use fkeys fields of kw to auto-link
    json_t *tranger,
    json_t *node,           // NOT owned, pure node
    json_t *kw, // owned
    BOOL save
);
/*
 *  Replace the node's links by the ones kw's fkey columns name, touching
 *  only what differs: what kw no longer names is unlinked, what it names
 *  new is linked, a link in both is left alone (no event, no write). A
 *  column kw does not carry is an empty one. A link that cannot be made or
 *  undone is logged and skipped, and the rest go on.
 *  Return 0, or -1 if some link failed or the save failed (every failure
 *  logged); a failed save takes every link of the call back in memory.
 */
PUBLIC int treedb_replace_links(
    json_t *tranger,
    json_t *node,           // NOT owned, pure node
    json_t *kw,             // owned
    BOOL save
);

PUBLIC int treedb_link_nodes(
    json_t *tranger,
    const char *hook,
    json_t *parent_node,    // NOT owned, pure node
    json_t *child_node      // NOT owned, pure node
);

PUBLIC int treedb_unlink_nodes(
    json_t *tranger,
    const char *hook,
    json_t *parent_node,    // NOT owned, pure node
    json_t *child_node      // NOT owned, pure node
);

/**rst**

    fkey,hook options

    Meaning of parent and child 'references' (fkeys, hooks)
    -------------------------------------------------------
    'fkey ref'
        The parent's references (link to up) have 3 ^ fields:

            "topic_name^id^hook_name"

    'hook ref'
        The child's references (link to down) have 2 ^ fields:

            "topic_name^id"

    fkey options
    ------------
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
        Return the kwid style:
            [{"size": size}]


    Other options
    -------------

    "with_metadata"
        Return with metadata

    "without_rowid"
        Don't "id" when is "rowid", by default it's returned

    "show_hidden"
        Show hidden fields, be careful with its use: only for options made
        by C code. A gclass never hands a peer's `show_hidden` here without
        asking a permission for it (C_NODE asks `update`)

    HACK id is converted in ids (using kwid_get_ids())
    HACK if __filter__ exists in jn_filter it will be used as filter

**rst**/

PUBLIC json_t *treedb_get_node( // WARNING Return is NOT YOURS, pure node
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *id  // using the primary key
);

PUBLIC json_t *treedb_get_instance( // WARNING Return is NOT YOURS, pure node
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *pkey2_name, // required
    const char *id,     // primary key
    const char *key2    // secondary key
);

PUBLIC json_t *node_collapsed_view( // Return MUST be decref
    json_t *tranger, // NOT owned
    json_t *node, // NOT owned
    json_t *jn_options // owned fkey,hook,show_hidden options, see Other options
);

/*
 *  The key of `jn_filter` that reads a column flagged 'hidden' of
 *  `topic_name`, or NULL when it reads none. A filter matches by equality,
 *  so the filter of a caller who may not see a hidden column tells them
 *  what it holds, a guess a time: a gclass refuses such a filter of a peer
 *  before it lists (C_NODE, C_AUTHZ). Nothing is logged.
 *
 *  `paths` says who will match the filter:
 *
 *      FALSE   treedb_list_nodes() / treedb_list_instances(): a key is a
 *              column. The key, or what it has before a "`", is looked
 *              up; a list of filters and the `__filter__` of a filter are
 *              walked too.
 *      TRUE    kw_match_simple() on the node as the treedb holds it
 *              (treedb_node_children(), treedb_node_jtree()): a key is a
 *              PATH and a nested dict or list goes on with it, and a hook
 *              of that node holds its child nodes, so a path reaches the
 *              columns of other nodes ("hook`<id>`col"). EVERY segment of
 *              every key, at every depth, is looked up; call it for each
 *              topic the path can reach (every topic of the treedb). The
 *              price: a segment that only happens to be spelled as a
 *              hidden column (a node id) is named too.
 *
 *  Return is NOT YOURS: a key of jn_filter, or "" for a filter nested too
 *  deep to judge (refuse it).
 */
PUBLIC const char *treedb_filter_hidden_col(
    json_t *tranger,
    const char *topic_name,
    json_t *jn_filter,  // NOT owned
    BOOL paths
);

/*
 *  `record`, a record of `topic_name` as the store keeps it, as a reader
 *  who may not see the columns flagged 'hidden' is answered: `record`
 *  itself when it holds none of them, or a COPY of it with each of them
 *  null, what a view answers for them. `record` is never changed: it can
 *  be shared (an append feeds every realtime list of the topic, the
 *  treedb's too, with ONE json). The columns are those of the topic of
 *  the tranger, whether a treedb is open on it or not: a topic that is not
 *  open, or that has no columns, hides none. For who reads records without
 *  the treedb (C_TRANGER). Nothing is logged for the record.
 *
 *  Return is YOURS. NULL without memory for the copy, logged: the record
 *  is not to be answered.
 */
PUBLIC json_t *treedb_mask_hidden_cols(
    json_t *tranger,
    const char *topic_name,
    json_t *record      // owned
);

/*
 *  tranger2_view_json() of a tranger that holds treedbs, what
 *  print-tranger answers (C_TRANGER and C_NODE): the tranger holds the
 *  NODES of its treedbs, and the columns flagged 'hidden' of each node the
 *  view shows are answered null, as a view of the node answers them.
 *  A path that ends in a hidden column of a node answers a json null, and
 *  a path below one answers NULL (under a null there is nothing).
 *
 *  Return is YOURS. NULL when the path names nothing (silent: a peer's
 *  path).
 */
PUBLIC json_t *treedb_view_tranger_json(
    json_t *tranger,
    const char *path,
    BOOL expanded,
    int lists_limit,
    int dicts_limit
);

PUBLIC json_t *treedb_list_nodes( // Return MUST be decref
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *jn_filter,  // owned
    BOOL (*match_fn) (
        json_t *topic_desc, // NOT owned
        json_t *node,       // NOT owned
        json_t *jn_filter   // NOT owned
    )
);
PUBLIC json_t *treedb_list_instances( // Return MUST be decref
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *pkey2_name,
    json_t *jn_filter,  // owned
    BOOL (*match_fn) (
        json_t *topic_desc, // NOT owned
        json_t *node,       // NOT owned
        json_t *jn_filter   // NOT owned
    )
);

/*
 *  Return a list of parent **references** pointed by the link (fkey)
 */
PUBLIC json_t *treedb_parent_refs( // Return MUST be decref
    json_t *tranger,
    const char *fkey,
    json_t *node,       // NOT owned, pure node
    json_t *jn_options  // owned, fkey options
);

/*
 *  Return a list of parent collapsed view nodes pointed by the link (fkey)
 */
PUBLIC json_t *treedb_list_parents( // Return MUST be decref
    json_t *tranger,
    const char *fkey,   // must be a fkey field
    json_t *node,       // NOT owned, pure node
    json_t *jn_options // owned, fkey,hook options
);

/*
 *  Return a list of children through the hook
 */
PUBLIC json_t *treedb_node_children(
    json_t *tranger,
    const char *hook,
    json_t *node,       // NOT owned, pure node
    json_t *jn_filter,  // filter to children tree
    json_t *jn_options  // fkey,hook options, "recursive"
);

PUBLIC int add_jtree_path( // Add path to child
    json_t *parent,  // not owned
    json_t *child  // not owned
);

/*
 *  Return a tree of children through the hook
 */
PUBLIC json_t *treedb_node_jtree(
    json_t *tranger,
    const char *hook,   // hook to build the hierarchical tree
    const char *rename_hook, // change the hook name in the tree response
    json_t *node,       // NOT owned, pure node
    json_t *jn_filter,  // filter to children tree
    json_t *jn_options  // fkey,hook options
);

/*----------------------------*
 *          Schema
 *----------------------------*/
/*
 *  Return a list with the cols that are links (fkeys) of the topic
 */
PUBLIC json_t *treedb_get_topic_links(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
);

/*
 *  Return a list with the cols that are hooks of the topic
 */
PUBLIC json_t *treedb_get_topic_hooks(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name
);

/*----------------------------*
 *          Files
 *----------------------------*/
/*
 *  A column flagged ['fkey','file'] holds an fkey into the system topic
 *  __assets__ (created at open, its hooks derived from the 'file' columns
 *  and never persisted). The bytes live under <treedb dir>/.blobs/,
 *  addressed by their sha256, which is the asset id. In a store that
 *  encrypts they are encrypted too, see treedb_find_blob().
 */
#define TREEDB_ASSETS_TOPIC     "__assets__"

/*----------------------------*
 *          Icons
 *----------------------------*/
/*
 *  The icons a user adds to the GUI, as DATA: one node per icon, its id
 *  the icon's name and `svg` its drawing. A system topic created at open
 *  in every treedb, like __assets__. The treedb stores the svg and nothing
 *  else: a GUI draws it as a CSS mask under the class `yi-u-<id>`, and
 *  that reader -- not this store -- is where the svg is sanitized, because
 *  any writer with the right to write a node can write one.
 */
#define TREEDB_ICONS_TOPIC      "__icons__"

/*
 *  The write path: consume the `__files__` manifest (and the kw's `gbuffer`)
 *  of a record, store the bytes, create/refresh the __assets__ node and
 *  rewrite every 'file' column into its full fkey reference. Called by
 *  treedb_create_node(), treedb_update_node() and treedb_autolink(); a
 *  direct caller needs it only for a kw that never goes through them.
 *  Return 0, or -1 with the cause in gobj_log_last_message().
 */
PUBLIC int treedb_store_files(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *kw  // NOT owned, modified in place
);

/*
 *  The ceiling of the treedb: the largest file one write may cost, and the
 *  mime types the store will ever hold. A column narrows it through its
 *  `properties.max_size` / `properties.content_types`, never raises it.
 */
PUBLIC int treedb_set_files_limits(
    json_t *tranger,
    const char *treedb_name,
    json_int_t max_size,        // 0: keep
    json_t *content_types       // owned, list of mime types; NULL: keep
);

/*
 *  Where the bytes of an asset live: <treedb dir>/.blobs/ab/cd/<id>.<ext>
 *  It is the name of a file in clear. In a store that encrypts, a new file
 *  has that name with `.enc` at its end: treedb_find_blob() says which one
 *  is there.
 */
PUBLIC int treedb_blob_path(
    json_t *tranger,
    const char *id,
    const char *content_type,
    char *bf,
    size_t bflen
);

/*
 *  The file that has the bytes of an asset. `bf` (optional) gets its path;
 *  with TREEDB_BLOB_NONE, the path of a file in clear.
 *  An encrypted file is of use only through treedb_read_blob(): who gives
 *  its path to another program (a web server, tar) gives it bytes that say
 *  nothing.
 */
typedef enum {
    TREEDB_BLOB_ERROR       = -1,   // the id is not one of an asset (logged)
    TREEDB_BLOB_NONE        = 0,    // no bytes on disk
    TREEDB_BLOB_PLAIN       = 1,    // in clear: stored with no keys, or before them
    TREEDB_BLOB_ENCRYPTED   = 2,    // `<id>.<ext>.enc`, a frame of the cipher of the store
} treedb_blob_t;

PUBLIC treedb_blob_t treedb_find_blob(
    json_t *tranger,
    const char *id,
    const char *content_type,
    char *bf,
    size_t bflen
);

/*
 *  The bytes of an asset, in clear, whatever the store has on disk.
 *  Return is YOURS, or NULL (logged): there are no bytes, they are encrypted
 *  and this tranger has not their key, or they are not the bytes that were
 *  stored (the id of an asset is their sha256).
 */
PUBLIC gbuffer_t *treedb_read_blob(
    json_t *tranger,
    const char *id,
    const char *content_type
);
PUBLIC const char *treedb_file_ext(const char *content_type);
PUBLIC const char *treedb_content_type_of_name(const char *name);
PUBLIC const char *treedb_sniff_content_type(const char *data, size_t len); // "" if unknown

/*
 *  Import a directory already on the node: N assets, no bytes on the wire.
 *  Confined to import_root (empty: refused). Creates index nodes, links
 *  nothing, answers the map path -> id. Return is YOURS, or NULL.
 */
PUBLIC json_t *treedb_import_files(
    json_t *tranger,
    const char *treedb_name,
    const char *import_root,
    const char *source_dir,
    BOOL dry_run,
    const char *uploaded_by
);

/*
 *  Garbage collector of the bytes: take every asset that no live node and
 *  no snapshotted version of a node links, and every blob of the store
 *  that no row names (what an interrupted write leaves: the blob goes
 *  down before the index node). On demand, never automatic.
 *  Return the list of ids taken (dry_run: that would be taken). YOURS.
 *  NULL (logged, NOTHING taken, not even the blobs no row names) when:
 *      - __assets__ is not open, or the tranger is not master;
 *      - a snap is active in any treedb of the tranger: the nodes in memory
 *        are its photo, not the live links ("gc refused: a snap is active,
 *        ...  (deactivate it first)");
 *      - what the snapshots hold cannot be read whole: a tagged record that
 *        cannot be read may name any blob;
 *      - a topic that links assets did not load whole;
 *      - a topic of the store with a `file` column is open in no treedb
 *        (its treedb is closed, the schema does not name it any more): what
 *        its records link is not in memory. Open it, or delete it.
 */
PUBLIC json_t *treedb_gc_files(
    json_t *tranger,
    const char *treedb_name,
    BOOL dry_run
);

/*
 *  The same gc, answered as a REPORT, YOURS, which says what a refusal
 *  still did: the blobs no row names are swept (or listed, dry_run) when
 *  the asset rows are refused, since no link nor snapshot can lead to them.
 *      {
 *          "dry_run": false,
 *          "refused": "gc refused: a snap is active, ...",   // only when refused
 *          "assets": ["<id>", ...],        // asset rows taken ([] when refused)
 *          "blobs": ["<id>", ...],         // blobs no row names, taken
 *          "blobs_refused": "gc: the blobs are not swept, __assets__ did not load whole"
 *                                          // only when the sweep refused too
 *      }
 *  NULL only on an error (logged), e.g. __assets__ not open.
 *  E.g. a command that must say everything it did:
 *      json_t *r = treedb_gc_files2(tranger, "treedb_items", FALSE);
 *      const char *refused = kw_get_str(gobj, r, "refused", 0, 0);
 *      // refused: answer -1 with `refused`, AND the blobs of r["blobs"] taken
 */
PUBLIC json_t *treedb_gc_files2(
    json_t *tranger,
    const char *treedb_name,
    BOOL dry_run
);

/*----------------------------*
 *          Snaps
 *----------------------------*/
PUBLIC int treedb_shoot_snap( // tag the current tree db
    json_t *tranger,
    const char *treedb_name,
    const char *snap_name,
    const char *description
);
/*
 *  Activate a snap (or "__clear__" to deactivate the active one). MASTER-ONLY.
 *  Return the tag of the snap activated (0 for "__clear__"), -1 on error.
 *  The active snap is saved inactive first, then the new one active: when the
 *  second save fails, the old one is saved active again (and the error says
 *  whether that worked), so a failed activation leaves the snap it found.
 */
PUBLIC int treedb_activate_snap( // Activate tag, return the snap tag
    json_t *tranger,
    const char *treedb_name,
    const char *snap_name
);
PUBLIC json_t *treedb_list_snaps( // Return MUST be decref, list of snaps
    json_t *tranger,
    const char *treedb_name,
    json_t *filter
);

/*
 *  Where the old files of a key of a history can be cut. A topic with
 *  'history': true in its schema lets its old files go
 *  (tranger2_delete_key_files(), keep_periods of C_TRANGER), but not the
 *  ones with a record that a snapshot holds, nor the one with the record of
 *  the node: a clock that went back for a while leaves it in an old file.
 *  The files go from the oldest one, in order, so the ones after a file that
 *  stays wait with it.
 *  `cut`, in the unit of t of the topic, is where the caller wants to cut.
 *  Return the same one, or the time of the first of those records before it,
 *  or -1 (logged) when that cannot be told: delete nothing.
 *      json_int_t cut = treedb_history_cut(tranger, "users_accesses", "ana@x.es", before);
 *      if(cut > 0) {
 *          tranger2_delete_key_files(tranger, "users_accesses", "ana@x.es", (uint64_t)cut);
 *      }
 */
PUBLIC json_int_t treedb_history_cut(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    json_int_t cut
);

/*----------------------------*
 *          Template
 *----------------------------*/
PUBLIC json_t *create_template_record(
    const char *template_name, // used only for log
    json_t *cols,       // NOT owned
    json_t *kw          // Owned
);


#ifdef __cplusplus
}
#endif
