/****************************************************************************
 *          tr2_sync.h
 *
 *          The files of a store to write to the disk, and the run that
 *          writes them without blocking the yuno.
 *
 *          Internal of timeranger2: the public calls are
 *          tranger2_start_sync() and tranger2_sync().
 *
 *          The store remembers the path of each file and directory that it
 *          touched since its last run. A run opens each one, asks its
 *          fsync() through io_uring (yev_create_fsync_event()), and closes
 *          it at the completion, TR2_SYNC_SLOTS at a time.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gtypes.h>
#include <yev_loop.h>

#include "timeranger2.h"

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
#define TR2_SYNC_SLOTS  32      // files that a run has in the kernel at once

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct tr2_sync_s tr2_sync_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PUBLIC tr2_sync_t *tr2_sync_new(
    hgobj gobj,
    json_t *tranger,    // not owned, for the callback of the runs
    yev_loop_h yev_loop
);

/*
 *  A run on is dropped: its end is not told
 */
PUBLIC void tr2_sync_free(tr2_sync_t *sync);

/*
 *  The file or directory `path` has something to write to the disk. A new
 *  name, or one taken away, is something of its directory.
 */
PUBLIC void tr2_sync_touch(tr2_sync_t *sync, const char *path);

/*
 *  The directory `from` is `to` now: what was touched under it is there
 */
PUBLIC void tr2_sync_renamed(tr2_sync_t *sync, const char *from, const char *to);

/*
 *  Everything is on the disk by another way: nothing is left to write, and
 *  a run on is dropped (its end is not told)
 */
PUBLIC void tr2_sync_all_done(tr2_sync_t *sync);

PUBLIC BOOL tr2_sync_is_pending(tr2_sync_t *sync);  // something touched, or a run on
PUBLIC BOOL tr2_sync_is_running(tr2_sync_t *sync);

/*
 *  Start a run with all that is touched. `gen` is given back at its end.
 *  Return 1: started, `callback` will be called once, from the loop. The run
 *            is over then: the callback can start another one, or free `sync`.
 *         0: nothing to write, `callback` is not called.
 *        -1: nothing could be started (logged), `callback` is not called.
 */
PUBLIC int tr2_sync_start(
    tr2_sync_t *sync,
    uint64_t gen,
    tranger2_sync_callback_t callback,
    void *user_data
);

/*
 *  What the kernel writes to the disk by itself, with no fsync(): the seconds
 *  after which a write is there, or -1 when it does not write by itself
 *  (vm.dirty_writeback_centisecs is 0).
 */
PUBLIC int tr2_sync_seconds_of_kernel(void);

/*
 *  Does the filesystem of `path` write the names (new, moved, removed) in the
 *  order they were made? Then, when the last one is in the disk, all are. TRUE
 *  for ext4 and XFS, FALSE for any other, or when it cannot be known.
 */
PUBLIC BOOL tr2_sync_keeps_order_of_names(const char *path);

/*
 *  Implemented in timeranger2.c, for the files of a tranger that this module
 *  and others write (the blobs and the schema of a treedb): the path, its
 *  directory, or both. Nothing is remembered until the first
 *  tranger2_start_sync().
 */
PUBLIC void tr2_touch_path(json_t *tranger, const char *path);
PUBLIC void tr2_touch_parent(json_t *tranger, const char *path);
PUBLIC void tr2_touch_file(json_t *tranger, const char *directory, const char *filename);

/*
 *  Implemented in timeranger2.c: write the json file `filename` of the
 *  directory of the store, touched already. The new one takes the place of the
 *  old one with a rename(): the copies of the store and its archives share the
 *  old one, so it is never written again. It is durable: a power cut leaves
 *  the old one or the new one, never one half written. A failure is a
 *  CRITICAL, with the on_critical_error of the store. Return 0, or -1
 *  (logged).
 */
PUBLIC int tr2_replace_store_json(hgobj gobj, json_t *tranger, const char *filename, json_t *jn);   // jn owned

#ifdef __cplusplus
}
#endif
