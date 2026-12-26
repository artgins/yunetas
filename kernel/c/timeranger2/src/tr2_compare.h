/****************************************************************************
 *          tr2_compare.h
 *
 *          The check of a live replica: its bytes against the ones of its store,
 *          that is in another machine and goes on. The keeper asks for some paths
 *          (`replica-check`), and the node of the store answers what it has in each
 *          one (`replica-checked`). See DESIGN-live-replica.md §7.4.
 *
 *          What each side says of a path:
 *
 *              "topic/keys/k/2026-12-26.json"  the sha256 of its first `size` bytes
 *              "topic/keys/"                   a directory ("/": the root): how many
 *                                              files and directories it has
 *
 *          The two sides look at two instants, so a difference is only believed when
 *          nothing changed in any of them between two looks, and the replica had
 *          between them all what the store had in the first one.
 *
 *          Internal of timeranger2.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gtypes.h>

#include "tr2_ship.h"

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              The keeper
 ***************************************************************/
typedef struct tr2_comparing_s tr2_comparing_t;

/*
 *  `tree` is the directory of the files of the replica. A path that differs is
 *  looked at again after `again_ms`.
 */
PUBLIC tr2_comparing_t *tr2_open_comparing(hgobj gobj, const char *tree, json_int_t again_ms);  // NULL: logged
PUBLIC void tr2_close_comparing(tr2_comparing_t *comparing);

/*
 *  The round that the tree has. `all`: and its store has nothing more
 */
PUBLIC void tr2_comparing_tree_is_at(tr2_comparing_t *comparing, json_int_t epoch, json_int_t round, BOOL all);

/*
 *  BUSY, IDLE (it waits for an answer, for its link, or for a time), DONE, or
 *  FAILED (logged)
 */
PUBLIC tr2_ship_t tr2_comparing_step(tr2_comparing_t *comparing, int max_ms);
PUBLIC json_int_t tr2_comparing_wait_ms(tr2_comparing_t *comparing);     // -1: no time is waited for
PUBLIC json_t *tr2_comparing_frame(tr2_comparing_t *comparing);          // yours. NULL: nothing to ask for
PUBLIC int tr2_comparing_answer(tr2_comparing_t *comparing, json_t *kw); // kw not owned. 1: it was the one that it waited for, 0: it is of before, -1: it is not good (not logged)
PUBLIC void tr2_comparing_no_link(tr2_comparing_t *comparing);           // what was asked for is asked for again
PUBLIC json_t *tr2_comparing_report(tr2_comparing_t *comparing);         // yours, see tr2_replica_keeper_checked()
PUBLIC json_t *tr2_comparing_different(tr2_comparing_t *comparing);      // not yours: all the paths that differ

/***************************************************************
 *              What a store lost
 ***************************************************************/
/*
 *  The records that the .md2 `rel` of an old tree of a replica has, and `path_now`, the
 *  same one of the tree that takes its place, has not. The store can have other ones after
 *  the ones that both have. 0 too when the key is not there, or it is another one with its
 *  name. -1, with errno: it cannot be read
 */
PUBLIC json_int_t tr2_count_undone(int tree, const char *rel, const char *path_now, json_int_t *bytes);

/***************************************************************
 *              The node of the store
 ***************************************************************/
typedef struct tr2_answering_s tr2_answering_t;

/*
 *  `store` is its directory, open. It must be open until the close. NULL: the
 *  frame is not good (not logged), or no memory (logged)
 */
PUBLIC tr2_answering_t *tr2_open_answering(hgobj gobj, int store, json_t *kw);  // kw not owned
PUBLIC void tr2_close_answering(tr2_answering_t *answering);
PUBLIC tr2_ship_t tr2_answering_step(tr2_answering_t *answering, int max_ms);   // BUSY or DONE
PUBLIC json_t *tr2_answering_frame(tr2_answering_t *answering);                 // yours, when it is DONE

#ifdef __cplusplus
}
#endif
