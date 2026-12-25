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

#include <gtypes.h>

#include "timeranger2.h"

#ifdef __cplusplus
extern "C"{
#endif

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
 *  that it came from: a master that opens it writes in that store.
 */
PUBLIC BOOL tr2_is_copy_tree(const char *directory);

/*
 *  Implemented in timeranger2.c: close the files open to write of every
 *  topic, so the next write of each one opens it, and that is noted
 */
PUBLIC void tr2_close_wr_files(json_t *tranger);

/*
 *  Implemented in timeranger2.c: can the store make this md2 file shorter? It
 *  ends in a part of a row, or its last row has a content that is not in the
 *  disk (a power cut). The open of its topic cuts it, or later a load of the
 *  key, so an open topic can have one too. No other file gets shorter.
 *  Return 1, 0, or -1 with errno (0: the file is shorter than `size`).
 */
PUBLIC int tr2_md2_can_be_cut(const char *md2_path, off_t size);

/*
 *  A tranger used again after tranger2_stop() takes its lock back, or it is
 *  not the master any more. Nothing, if it is not stopped.
 */
PUBLIC void tr2_revive_tranger(hgobj gobj, json_t *tranger);

#ifdef __cplusplus
}
#endif
