/****************************************************************************
 *          tr2_copy.h
 *
 *          A coherent copy of a store that works, with hard links, and its
 *          restore. See DESIGN-store-copy.md.
 *
 *          Internal of timeranger2: the public calls are
 *          tranger2_open_copy() and the ones beside it.
 *
 *          While a copy is made, the store notes here each file and
 *          directory that it opens to write, makes, renames or removes. The
 *          job looks at them again, until it does the last ones in one go.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <stdio.h>
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>

#include <gtypes.h>

#include "timeranger2.h"

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
#define COPY_WALK_DEPTH     32      // directories one in another
#define COPY_PATH_DEPTH     (COPY_WALK_DEPTH - 2)   // of a path of a list: over it are its copy and COPY_TREE
#define COPY_IO_SIZE        (256*1024)
#define COPY_LINE_SIZE      (PATH_MAX*6 + 128)  // a path with every byte written \uXXXX
#define JOURNAL_LINE_SIZE   (2*COPY_LINE_SIZE + 48*TR2_MAX_RANGES)  // a rename has two paths

#define COPY_TREE           "store"
#define COPY_LIST           "files.jsonl"
#define COPY_MANIFEST       "manifest.json"
#define COPY_OWNER          "store.json"        // of which store are the copies of a directory
#define COPY_READY          ".ready"            // in a copy_directory: a mark for each database, made again with each copy
#define MIN_SDK_MARKER      "__timeranger2__.min_sdk"   // of a store: the oldest SDK that can open it
#define NEW_PREFIX          ".new-"
#define OLD_PREFIX          ".old-"
#define TREE_PREFIX         "tree-"             // in the directory of a replica

/***************************************************************
 *              Structures
 ***************************************************************/
/*
 *  A walk of a tree that can stop between two entries
 */
typedef struct {
    char root[PATH_MAX];
    char rel[PATH_MAX];             // the entry in hand, from the root. "": the root
    DIR *dirs[COPY_WALK_DEPTH];     // the directories open, one in another
    size_t lens[COPY_WALK_DEPTH];   // the length of each one in `rel`
    int depth;
    char failed[NAME_MAX + 1];      // of a removal: the last entry that stays
} tree_walk_t;

typedef enum {
    WALK_ERROR = -1,
    WALK_END = 0,
    WALK_ENTRY,         // rel: an entry of a directory
    WALK_LEFT           // rel: a directory whose entries are over
} walk_result_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/
/*
 *  The file or directory `path` is new, or it is open to write from now on.
 *  With no copy on, nothing is done.
 */
PUBLIC void tr2_copy_note(const char *path);

/*
 *  The name `path` is of another file or tree of files, or of none: it was
 *  removed, or something was renamed from it or to it.
 */
PUBLIC void tr2_copy_note_replaced(const char *path);

/*
 *  The store is closed: a copy of it that is on fails
 */
PUBLIC void tr2_copy_store_closed(json_t *tranger);

/*
 *  Is `directory` the tree of a copy? Its files are the ones of the store
 *  that it came from: a master that opens it writes in that store. The tree of
 *  a live replica is one too, with the list and the manifest of its base.
 */
PUBLIC BOOL tr2_is_copy_tree(const char *directory);

/*
 *  Of a path from the store. Neither a copy nor a journal has it: the signals
 *  to the followers (disks/) and a topic or a key that is being deleted, or a
 *  file that is not whole yet (it is renamed when it is)
 */
PUBLIC BOOL tr2_is_never_copied(const char *rel);

/*
 *  A delete moves the directory of a key, or of a topic, to a name of its own
 *  before it removes it: `<prefix><pid>.<start>.<n>`, a key in the directory of
 *  its topic, a topic in the store. The master sweeps the ones left, at its next
 *  open of the topic and at its next start of the store. A topic can begin with
 *  '.' (the queues of an MQTT client id: ".deleted_topic.1-IN"), so the whole
 *  name is looked at: digits and dots after the prefix, to its end or to a '/'.
 */
#define DELETED_KEY_PREFIX      ".deleted_key."
#define DELETED_TOPIC_PREFIX    ".deleted_topic."
PUBLIC BOOL tr2_is_moved_aside(const char *name, const char *prefix);

PUBLIC BOOL tr2_is_unfinished_file(const char *rel);

/*
 *  Implemented in timeranger2.c: close the files open to write of every
 *  topic, so the next write of each one opens it, and that is noted
 */
PUBLIC void tr2_close_wr_files(json_t *tranger);

/*
 *  Implemented in timeranger2.c: can the store make this md2 file shorter? It
 *  ends in a part of a row, or its last row is zeros or has a content that is
 *  not in the disk (a power cut). The open of its topic cuts it, or later a load of the
 *  key, so an open topic can have one too. No other file gets shorter.
 *  Return 1, 0, or -1 with errno (0: the file is shorter than `size`).
 */
PUBLIC int tr2_md2_can_be_cut(const char *md2_path, off_t size);

/*
 *  A tranger used again after tranger2_stop() takes its lock back, or it is
 *  not the master any more. Nothing, if it is not stopped.
 */
PUBLIC void tr2_revive_tranger(hgobj gobj, json_t *tranger);

/***************************************************************
 *              Tools of a copy, for tr2_ship.c too
 ***************************************************************/
/*
 *  `<root>/<rel>`: 0, or -1 with errno
 */
PUBLIC int tr2_join_path(char *bf, size_t bfsize, const char *root, const char *rel);
PUBLIC json_int_t tr2_mtime_of(const struct stat *st);     // nanoseconds
PUBLIC struct timespec tr2_timespec_of(json_int_t mtime);  // of nanoseconds, good for a time before 1970 too
PUBLIC BOOL tr2_path_is_inside(const char *rel);            // a path of a list stays inside its tree
PUBLIC BOOL tr2_path_is_deep(const char *rel);              // it has more than COPY_PATH_DEPTH directories: nobody could remove it

/*
 *  Open `rel` to read, from the directory `dir`, with its stat. No part of it
 *  can be a symbolic link. Return the descriptor, or -1 with errno
 */
PUBLIC int tr2_open_inside(int dir, const char *rel, struct stat *st);

PUBLIC int tr2_walk_enter(tree_walk_t *walk);               // the root, or the entry in hand: 0, or -1 with errno
PUBLIC int tr2_walk_stat(tree_walk_t *walk, struct stat *st);   // of the entry in hand: 0, or -1 with errno
PUBLIC walk_result_t tr2_walk_next(tree_walk_t *walk);      // WALK_ERROR: with errno
PUBLIC void tr2_walk_close(tree_walk_t *walk);

/*
 *  A line of a list, [path, size, mtime]. The read: 1, 0 at the end, -1 when it
 *  is damaged. `line` has COPY_LINE_SIZE, `pjn_line` is yours, `ppath` is of it.
 */
PUBLIC int tr2_write_list_line(FILE *file, const char *path, json_int_t size, json_int_t mtime);
PUBLIC int tr2_read_list_line(
    FILE *file,
    char *line,
    json_t **pjn_line,
    const char **ppath,
    json_int_t *psize,
    json_int_t *pmtime
);

PUBLIC int tr2_write_json_file(const char *path, json_t *jn, mode_t mode, BOOL sync);  // jn not owned
PUBLIC json_t *tr2_read_json_file(const char *path);        // NULL: with errno. ENOENT: it is not there, EBADMSG: it is damaged

PUBLIC BOOL tr2_is_copy_id(const char *name);
PUBLIC BOOL tr2_is_copy(const char *base, const char *name);
PUBLIC json_t *tr2_list_copy_names(const char *base);       // the oldest first, with names that are no copy. errno is 0, or why it cannot be read
PUBLIC int tr2_retire_copy(hgobj gobj, const char *base, const char *copy_id);

/*
 *  A unit of the removal of every entry of `base` that begins with one of
 *  `prefixes` (it ends with NULL). `walk` has depth 0 the first time.
 *  Return 1: there is more, 0: nothing is left, -1: what is left cannot be
 *  removed (each one logged): the others are
 */
PUBLIC int tr2_remove_unit(hgobj gobj, tree_walk_t *walk, const char *base, const char **prefixes);

#ifdef __cplusplus
}
#endif
