/****************************************************************************
 *          tr2_ship.h
 *
 *          The shipping of a copy of a store (tranger2_open_copy()) to
 *          another machine: what the node of the store does with the files of
 *          the copy, and what the keeper of the copies does with its own ones.
 *          See DESIGN-store-copy.md, section 7.
 *
 *          No frame, no link and no timer is here: C_COPY_SENDER and
 *          C_COPY_KEEPER have them. Each job works in slices of `max_ms`.
 *
 *          A copy is named "<database>/<copy_id>". The lines of its list
 *          (files.jsonl) are counted from 1, and line 0 is the list itself.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gtypes.h>
#include <helpers.h>
#include <yev_loop.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
#define TR2_SHIP_WHY_SIZE   (PATH_MAX + 256)
#define TR2_CLOCKS_APART_S  (60*60)     // between two machines, or a clock before and after it was set

typedef enum {
    TR2_SHIP_FAILED = -1,   // `why` says the cause
    TR2_SHIP_IDLE = 0,      // nothing to do, until the other side or the disk says something
    TR2_SHIP_BUSY,          // there is more to do: call again soon
    TR2_SHIP_CHUNK,         // origin: a part of a file was read
    TR2_SHIP_GONE,          // origin: the copy was removed (copies_kept, delete-copy)
    TR2_SHIP_CHANGED,       // origin: a file of a plain directory is not the one of its list
    TR2_SHIP_DONE           // the copy is whole in the keeper, or the check of a copy ended
} tr2_ship_t;

/***************************************************************
 *              The node of the store
 ***************************************************************/
typedef struct tr2_outgoing_s tr2_outgoing_t;
typedef void (*tr2_ship_wake_t)(void *user_data);

/*
 *  The manifest of the newest copy of `base` (<copy_directory>/<database>, or
 *  the directory of the lists of a plain one). Return is yours, NULL: none.
 */
PUBLIC json_t *tr2_newest_copy(const char *base);

/*
 *  The list of a plain directory is a copy with no files in it:
 *  <base>/<copy_id>, with files.jsonl and manifest.json. The files stay in
 *  `directory`, the `tree` of tr2_open_outgoing(). The new list takes the place
 *  of the one of before.
 */
typedef struct tr2_listing_s tr2_listing_t;

typedef struct {
    const char *directory;      // absolute
    const char *base;           // of its lists, it is made
    const char *name;           // of its copies, one plain name
    json_t *jn_exclude;         // patterns of names, fnmatch(). NULL: none
    const char *after;          // stays in the manifest, for the caller. NULL: nothing
    yev_loop_h yev_loop;        // NULL: what goes to the disk blocks (fsync())
    tr2_ship_wake_t wake;       // the disk has something: call tr2_listing_step()
    void *user_data;
} tr2_listing_cfg_t;

PUBLIC tr2_listing_t *tr2_open_listing(hgobj gobj, const tr2_listing_cfg_t *cfg);   // NULL: logged
PUBLIC tr2_ship_t tr2_listing_step(tr2_listing_t *listing, int max_ms);     // BUSY, IDLE, DONE or FAILED
PUBLIC const char *tr2_listing_why(tr2_listing_t *listing);
PUBLIC json_t *tr2_listing_report(tr2_listing_t *listing);  // yours: {"copy_id", "files", "bytes", "links", "others"}
PUBLIC void tr2_close_listing(tr2_listing_t *listing);

typedef struct {
    json_int_t line;
    json_int_t offset;
    size_t size;                        // the bytes in the buffer
    BOOL last;                          // the file ends here, with `sha256`
    BOOL gone;                          // only in the base of a replica: the file is not there any more
    char sha256[SHA256_HEX_LEN + 1];    // of the whole file
} tr2_chunk_t;

/*
 *  The copy of the directory `copy_path`. `name`: the one that the keeper gives
 *  to its copies. NULL: the database of its manifest. `tree`: where its files
 *  are, when they are not in the copy (a plain directory: its files can
 *  change). NULL: they are in the copy. Return NULL (logged) if it cannot be
 *  read.
 */
PUBLIC tr2_outgoing_t *tr2_open_outgoing(hgobj gobj, const char *copy_path, const char *name, const char *tree);
PUBLIC void tr2_close_outgoing(tr2_outgoing_t *out);

/*
 *  Read its list, to know its sha256. BUSY, IDLE (it is known), GONE or FAILED
 */
PUBLIC tr2_ship_t tr2_outgoing_step(tr2_outgoing_t *out, int max_ms);

/*
 *  What the keeper needs to know of the copy, once it is IDLE: {"copy",
 *  "manifest", "list_size", "list_sha256"}. Return is yours.
 */
PUBLIC json_t *tr2_outgoing_begin(tr2_outgoing_t *out);

/*
 *  What the keeper asks for, a json of a peer: "lines", or "line" with
 *  "have" and "have_sha256". Return 0, or -1 when it is not good (not logged).
 */
PUBLIC int tr2_outgoing_want(tr2_outgoing_t *out, json_t *kw);  // kw not owned

/*
 *  Read the next part of what was asked for. CHUNK, IDLE (nothing is
 *  asked for), BUSY, GONE, CHANGED or FAILED.
 */
PUBLIC tr2_ship_t tr2_outgoing_read(
    tr2_outgoing_t *out,
    char *bf,
    size_t bfsize,
    int max_ms,
    tr2_chunk_t *chunk
);
PUBLIC const char *tr2_outgoing_why(tr2_outgoing_t *out);

/***************************************************************
 *              The keeper of the copies
 ***************************************************************/
typedef struct tr2_arriving_s tr2_arriving_t;

typedef struct {
    yev_loop_h yev_loop;        // NULL: what goes to the disk blocks (syncfs())
    int copies_kept;            // 0: all of them
    int min_kept_days;          // since it arrived: until then a copy does not count for copies_kept
    int min_free_percent;       // of the disk, and of its inodes, after the copy
    int max_sources;            // different names that one node can bring. 0: no limit
    json_int_t window;          // bytes asked for and not received
    BOOL is_replica;            // the base of a replica, and not a copy: no copy is refused or removed for it
    const char *old_tree;       // of a replica: the tree that has its files, whose only mark is their mtime
    tr2_ship_wake_t wake;       // the disk has something: call tr2_arriving_step()
    void *user_data;
} tr2_arriving_cfg_t;

/*
 *  The copy that `jn_begin` says, with the bytes of a peer, arrives to
 *  `node_directory` (<copies_directory>/<node>). Return NULL when it is
 *  refused, and `why` has the cause (not logged).
 */
PUBLIC tr2_arriving_t *tr2_open_arriving(
    hgobj gobj,
    const char *node_directory,
    json_t *jn_begin,           // not owned
    const tr2_arriving_cfg_t *cfg,
    char *why,                  // TR2_SHIP_WHY_SIZE
    BOOL *own_fault,            // the cause is of this machine, not of the peer
    BOOL *no_space              // and it is that its disk is full
);

/*
 *  What arrived stays in the disk, for the next time
 */
PUBLIC void tr2_close_arriving(tr2_arriving_t *arriving);

/*
 *  BUSY, IDLE, DONE or FAILED. After each call, tr2_arriving_want() has what
 *  to ask the node for, until it returns NULL. Return of it is yours.
 */
PUBLIC tr2_ship_t tr2_arriving_step(tr2_arriving_t *arriving, int max_ms);
PUBLIC json_t *tr2_arriving_want(tr2_arriving_t *arriving);

/*
 *  A part of a file: "line", "offset", and "sha256" in the last one. Return
 *  0, or -1: tr2_arriving_why()
 */
PUBLIC int tr2_arriving_data(
    tr2_arriving_t *arriving,
    json_t *kw,                 // not owned
    const char *data,
    size_t size
);
PUBLIC const char *tr2_arriving_why(tr2_arriving_t *arriving, BOOL *own_fault, BOOL *no_space);

/*
 *  {"copy", "state", "files", "bytes", "files_here", "bytes_here",
 *  "bytes_new", "syncing" (it waits for its disk, not for the node)}. Return is yours.
 */
PUBLIC json_t *tr2_arriving_report(tr2_arriving_t *arriving);

/*
 *  The copies of a node: a list (yours) with a row for each copy, whole or
 *  arriving, with the fields of its manifest that a list needs. `name`: only
 *  the ones with that name. NULL: all. Return NULL if a directory of them
 *  cannot be read (logged): it is not that there are no copies
 */
PUBLIC json_t *tr2_list_kept_copies(hgobj gobj, const char *node_directory, const char *name);

/*
 *  Take a copy out, also one that is arriving and nobody receives now. Its
 *  files go with tr2_open_removal(). Return 0, or -1 (logged).
 */
PUBLIC int tr2_delete_kept_copy(
    hgobj gobj,
    const char *node_directory,
    const char *name,
    const char *copy_id
);

/*
 *  Remove the files of the deleted copies of `name`. BUSY, DONE, or FAILED
 *  (logged: the next copy that arrives tries it again)
 */
typedef struct tr2_removal_s tr2_removal_t;
PUBLIC tr2_removal_t *tr2_open_removal(hgobj gobj, const char *node_directory, const char *name); // NULL: logged
PUBLIC tr2_ship_t tr2_removal_step(tr2_removal_t *removal, int max_ms);
PUBLIC void tr2_close_removal(tr2_removal_t *removal);

/***************************************************************
 *              The check of a copy in the keeper
 ***************************************************************/
typedef struct tr2_check_s tr2_check_t;

/*
 *  Read the list and each file again and compare them with the sha256 that they
 *  had when they arrived. A damaged one loses it, so no copy links that file
 *  again. With a damaged list nothing more is read. The result stays in
 *  check.json of the copy.
 */
PUBLIC tr2_check_t *tr2_open_check(hgobj gobj, const char *copy_path);  // NULL: logged
PUBLIC tr2_ship_t tr2_check_step(tr2_check_t *check, int max_ms);       // BUSY, DONE, or FAILED (logged)
PUBLIC json_t *tr2_check_report(tr2_check_t *check);    // yours: {"checked_t", "check", "damaged_files", "damaged"}
PUBLIC void tr2_close_check(tr2_check_t *check);

#ifdef __cplusplus
}
#endif
