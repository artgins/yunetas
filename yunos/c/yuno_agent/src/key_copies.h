/****************************************************************************
 *          key_copies.h
 *
 *          The safe copies of the files of keys of the node (create-store-key),
 *          and the copies that this node keeps for other nodes. No key is ever
 *          in clear here.
 *
 *          A node that has keys sends a copy of each file to its HOLDERS
 *          (add-key-holder), wrapped for the public key of each one. The disk:
 *
 *              <keys_dir>/.copies/<name>.json
 *              <keys_dir>/.copies/<name>.groups/<group>.json
 *                  the record of each file of keys, no key in it:
 *                  name, group, fingerprint, stamp (of the file: it changed),
 *                  created_t, changed_t, deleted_t (0: it is there),
 *                  copies  {holder: {node_id, hostname, wrapped_for, fingerprint, t}}
 *                          wrapped_for: the fingerprint of the public key of the
 *                          holder, t: the last time that the holder confirmed it
 *                  by_hand {place: {fingerprint, t}}
 *
 *              <keys_dir>/.held/<node_id>/<name>.keys/<keys_fingerprint>.json
 *              <keys_dir>/.held/<node_id>/<name>.groups/<group>.keys/<fp>.json
 *                  the copies kept for other nodes, wrapped as they came:
 *                  node_id, hostname, name, group, keys_fingerprint, t, wrapped.
 *                  Each distinct file of keys has its own, so a node that loses
 *                  or changes its keys never replaces the copy of the old ones.
 *                  The mtime is the last time that the node asked for it.
 *
 *          A copy is SAFE when it has the keys that the file has now, in a
 *          holder of the node that confirmed it in the last three days (it is
 *          asked each day), or in a place that a person confirmed.
 *
 *          The tables of holders ({holder: {node_id, hostname, alg, public,
 *          fingerprint}}) are of the caller, and never owned here.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
#define MAX_WRAPPED_KEYS    (64*1024)   // bytes of the json of a copy: hundreds of versions of a key
#define MAX_HELD_OF_NODE    20000       // copies that a holder keeps for one node

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct key_copies_s key_copies_t;

/***************************************************************
 *              Prototypes: the copies of the keys of this node
 ***************************************************************/
/*
 *  The records of the disk. `retry_ms`: the first wait after a copy that was
 *  not made, doubled up to an hour. NULL (logged) on error.
 */
PUBLIC key_copies_t *key_copies_open(hgobj gobj, const char *keys_dir, uint64_t retry_ms);
PUBLIC void key_copies_close(key_copies_t *kc);

/*
 *  Look at the files of keys: their records are up to date, and the copies to
 *  make are known. With no directory of keys there are none. Return -1
 *  (logged, the first time) when a file or a directory cannot be read: what is
 *  known of its keys is of before, and no copy of them goes until a look reads
 *  it. The others go on. The caller looks again.
 */
PUBLIC int key_copies_look(key_copies_t *kc, json_t *holders);

/*
 *  A new session with the control center: nothing is on its way, and no
 *  holder waits.
 */
PUBLIC void key_copies_new_session(key_copies_t *kc);

/*
 *  The next copy to send, or NULL when there is none now, or one waits for its
 *  answer. It waits for its answer from then on, `answer_ms` at most. Yours:
 *      {holder_id, name, group, wrapped}
 */
PUBLIC json_t *key_copies_next(key_copies_t *kc, json_t *holders, uint64_t answer_ms);

/*
 *  The answer of a copy (EV_STORE_KEY_KEPT). Return -1 when no holder of the
 *  node gives it, or it is about other keys, or no copy that went to the
 *  holder can be the one: the caller says it.
 */
PUBLIC int key_copies_answer(key_copies_t *kc, json_t *holders, json_t *jn_answer);

/*
 *  The answer did not come in its time: the holder waits. Return TRUE if it
 *  was so.
 */
PUBLIC BOOL key_copies_no_answer(key_copies_t *kc);

/*
 *  When there is something to do again (monotonic milliseconds), 0: never.
 *  An answer that waits, a holder that waits, a copy to ask for again (each
 *  one is asked once a day: a copy that was lost is found).
 */
PUBLIC uint64_t key_copies_deadline(key_copies_t *kc);

/*
 *  When the first copy stops being safe if its holder does not confirm it
 *  (monotonic milliseconds), 0: none. It comes also with no session.
 */
PUBLIC uint64_t key_copies_trust_ends(key_copies_t *kc);

/*
 *  Is there a copy to make?
 */
PUBLIC BOOL key_copies_pending(key_copies_t *kc);

/*
 *  Does a copy wait for its answer?
 */
PUBLIC BOOL key_copies_on_its_way(key_copies_t *kc);

/*
 *  A person says that there is a copy in `place` with the keys that the file
 *  has now, or (`gone`) that the one in `place`, a holder or not, is no more.
 *  `all_groups`: of the keys of the store and of every group of it. Return how
 *  many files of keys it is about, 0: there is none, or no such copy.
 *  `not_noted`: the ones that it is about and are not noted, because nobody
 *  can say which keys they have now (the file does not load, or it changed and
 *  it cannot be read), or because it cannot be saved (logged).
 */
PUBLIC int key_copies_by_hand(
    key_copies_t *kc,
    const char *name,
    const char *group,
    BOOL all_groups,
    const char *place,
    BOOL gone,
    int *not_noted
);

/*
 *  The record of a file of keys, for a person:
 *      {name, group, fingerprint, created_t, changed_t, deleted_t, safe,
 *       copies: [{where, by_hand, holder, current, confirmed, node_id, hostname, t}]}
 *  NULL (no log) when there is none. Yours.
 */
PUBLIC json_t *key_copies_row(key_copies_t *kc, json_t *holders, const char *name, const char *group);

/*
 *  delete-store-key deleted this file of keys: it is not lost, and nobody
 *  wants its copies. Before the look that does not find it.
 */
PUBLIC void key_copies_deleted(key_copies_t *kc, const char *name, const char *group);

/*
 *  The names of the keys: {name: {files, not_safe, not_loaded, not_read,
 *  deleted, lost, not_safe_ids, deleted_ids, lost_ids}}, the store's and its
 *  groups' together.
 *  `not_safe`: files with no safe copy, and of them, `not_loaded`: files that
 *  do not load, and nobody can make a copy of; `not_read`: files that the last
 *  look could not read; `deleted`: files that delete-store-key deleted, and
 *  somebody has a copy of; `lost`: the same, and nobody deleted them. The ids are the first ones of each, in words. A directory that was
 *  never read counts as one that is not safe, and it adds nothing to `files`:
 *  the one of the groups with the name of its store, and the one of the keys
 *  with a name that no keys can have. Yours.
 */
PUBLIC json_t *key_copies_names(key_copies_t *kc, json_t *holders);

/*
 *  What the last look did not see, in words: a directory that cannot be read,
 *  a file with a name that no command takes. [] when it saw everything. Yours.
 */
PUBLIC json_t *key_copies_not_seen(key_copies_t *kc);

/*
 *  Could the last look not read this file of keys, or its directory? With
 *  `group` NULL, the directory of the groups of that store.
 */
PUBLIC BOOL key_copies_unread(key_copies_t *kc, const char *name, const char *group);

/*
 *  The rows of the files of keys of a store: its groups, or (`deleted`) what
 *  is no more and somebody has a copy of. With no name, of every store. Yours.
 */
PUBLIC json_t *key_copies_rows(key_copies_t *kc, json_t *holders, const char *name, BOOL deleted);

/*
 *  The directories of the groups that have a file of keys, a list of paths:
 *  what there is to watch besides the directory of the keys. The ones that the
 *  last look could not read are not in it: they are as before. Yours, NULL when
 *  it could not read the directory of the keys: all of them are.
 */
PUBLIC json_t *key_copies_groups_dirs(key_copies_t *kc);

/*
 *  Who names the files of keys of a node. key_users_new() gives a list with
 *  nobody in it (yours), and the others add a user to it:
 *      names    {name: [user]}: the files of the directory of keys, whatever the
 *               attribute that has the path
 *      needs    {name: [user]}: the ones of a keys_file, that its store needs,
 *               and of a persistent_attrs_keys_file, that the secrets that a
 *               yuno saves need
 *      outside  {path: [user]}: one of them, or a groups_keys_dir, that is not
 *               in the directory, and that nobody makes a copy of
 *  Two paths of one file (a link, a `..`, a `//`) are the same.
 *  key_users_of_config(): every text of a configuration. key_users_of_store():
 *  what a yuno said of one of its stores, {keys_file, groups_keys_dir, open}:
 *  one that it does not open any more needs no keys. key_users_of_secrets():
 *  the persistent_attrs_keys_file that a yuno said ("": it has none).
 */
PUBLIC json_t *key_users_new(const char *keys_dir);
PUBLIC void key_users_of_config(json_t *jn_users, json_t *jn_config, const char *user);
PUBLIC void key_users_of_store(json_t *jn_users, json_t *jn_store, const char *user);
PUBLIC void key_users_of_secrets(json_t *jn_users, const char *keys_file, const char *user);

/*
 *  Why the copies of a holder are not made, "" when nothing is wrong
 */
PUBLIC const char *key_copies_why(key_copies_t *kc, const char *holder);

/***************************************************************
 *              Prototypes: the copies kept for other nodes
 ***************************************************************/
/*
 *  Keep a copy, `held` (not owned): {node_id, hostname, name, group, wrapped}.
 *  It is opened first with the private key of this node (in memory): a copy
 *  that does not open is not kept, and one that is here already is opened too.
 *  Return the fingerprint of its keys in `fingerprint` (33 bytes) and 0, or
 *  -1 with the cause in `why` (logged).
 */
PUBLIC int held_key_keep(
    key_copies_t *kc,
    const char *private_path,
    json_t *held,
    char *fingerprint,
    size_t fingerprint_size,
    char *why,
    size_t why_size
);

/*
 *  The copies kept. With no node_id, a row for each node: {node_id, hostname,
 *  keys, groups, copies, last_t}. With one, a row for each copy of the keys of
 *  its stores: {node_id, hostname, name, group, keys_fingerprint, t, last_t,
 *  last, groups}; with a name too, those of the groups of that store. `groups`:
 *  how many groups of that store have copies, and a store with no more than
 *  them has a row with no keys_fingerprint. `t` is when it came, `last_t` the last time that the node asked for it, and `last` says
 *  that no other copy of that file was asked for later. Yours, NULL (logged)
 *  when a directory cannot be read.
 */
PUBLIC json_t *held_keys_list(key_copies_t *kc, const char *node_id, const char *name);

/*
 *  A copy, the one of `keys_fingerprint`, or with "" the last one that the
 *  node asked for. NULL (no log) when there is none. Yours.
 */
PUBLIC json_t *held_key_load(
    key_copies_t *kc,
    const char *node_id,
    const char *name,
    const char *group,
    const char *keys_fingerprint
);

/*
 *  Delete the copies of a file of keys, all of them or the one of
 *  `keys_fingerprint`. Return how many were deleted, and add to `failed` the
 *  ones that could not be, and the directories that could not be read (logged).
 *  held_keys_delete(): of the keys of a store and of all its groups, or with
 *  no name of every store of the node.
 */
PUBLIC int held_key_delete(
    key_copies_t *kc,
    const char *node_id,
    const char *name,
    const char *group,
    const char *keys_fingerprint,
    int *failed
);
PUBLIC int held_keys_delete(key_copies_t *kc, const char *node_id, const char *name, int *failed);

/*
 *  A name of [A-Za-z0-9._-], not starting with '.', 100 bytes at most: of the
 *  keys of a store, of a holder, of a node, of a place.
 */
PUBLIC BOOL key_plain_name_ok(const char *name);

/*
 *  The names of a file of keys, `group` "" when it is of no group: what every
 *  command of the keys takes, in their node and in its holder.
 */
PUBLIC BOOL keys_names_ok(const char *name, const char *group);

#ifdef __cplusplus
}
#endif
