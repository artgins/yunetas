/****************************************************************************
 *          tr2_replica.h
 *
 *          The live replica of a store in another machine: what the node of
 *          the store does with the journal of the store (tr2_journal.h), and
 *          what the keeper does with what arrives. See DESIGN-live-replica.md.
 *
 *          No link and no timer is here: C_REPLICA_SENDER and
 *          C_REPLICA_KEEPER have them. Each side gives the frames that the
 *          other one takes: a json with "cmd", and bytes in some of them.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gtypes.h>
#include <yev_loop.h>

#include "tr2_ship.h"

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              The node of the store
 ***************************************************************/
typedef struct tr2_replica_sender_s tr2_replica_sender_t;

typedef struct {
    const char *journal;        // <journal_directory>/<database>
    const char *name;           // of the replica in its keeper, one plain name. NULL: the database
    json_int_t window;          // bytes sent that the keeper did not take yet, 512 KB or more
    json_int_t round_bytes;     // the rounds that wait are joined up to these bytes
    json_int_t last_try;        // the numbers of its tries are above it. The answers to the ones of
                                // another sender, with the same link, can still come
} tr2_replica_sender_cfg_t;

/*
 *  One for each link and store. NULL (logged) when it cannot be
 */
PUBLIC tr2_replica_sender_t *tr2_open_replica_sender(hgobj gobj, const tr2_replica_sender_cfg_t *cfg);
PUBLIC void tr2_close_replica_sender(tr2_replica_sender_t *sender);

/*
 *  The next frame to send, yours, with `*size` bytes in `bf`. NULL: there is none
 *  now, and `*state` is BUSY (call again soon), IDLE (after a frame of the
 *  keeper, or a new round of the journal) or FAILED.
 */
PUBLIC json_t *tr2_replica_sender_frame(
    tr2_replica_sender_t *sender,
    char *bf,
    size_t bfsize,
    size_t *size,
    int max_ms,
    tr2_ship_t *state
);

/*
 *  The milliseconds until it has work by the time alone. -1: none
 */
PUBLIC json_int_t tr2_replica_sender_wait_ms(tr2_replica_sender_t *sender);

/*
 *  A frame of the keeper. Return 0, or -1: it is not good, or it refuses the
 *  replica, and the sender failed
 */
PUBLIC int tr2_replica_sender_take(tr2_replica_sender_t *sender, json_t *kw);   // kw not owned

/*
 *  `is_promoted`: the keeper refuses it because the replica has the place of the
 *  store now
 */
PUBLIC const char *tr2_replica_sender_why(tr2_replica_sender_t *sender, BOOL *is_promoted);

/*
 *  {"name", "state" ("no-journal", "waiting", "base", "following", "failed"),
 *  "waits" (when it is IDLE: "keeper", "journal", or "" when the keeper has all),
 *  "origin", "epoch", "round", "t" (the last round that was read, milliseconds),
 *  "stored_epoch", "stored_round", "stored_t" (the last instant that the keeper has), "even",
 *  "files_left", "bytes_left"}. Return is yours.
 */
PUBLIC json_t *tr2_replica_sender_report(tr2_replica_sender_t *sender);

/***************************************************************
 *              The keeper of the replica
 ***************************************************************/
typedef struct tr2_replica_keeper_s tr2_replica_keeper_t;

typedef struct {
    yev_loop_h yev_loop;            // NULL: what goes to the disk blocks (syncfs())
    int min_free_percent;           // of the disk, and of its inodes
    int max_sources;                // different names that one node can bring. 0: no limit
    json_int_t window;              // of the files of a base: bytes asked for and not received
    json_int_t checkpoint_ms;       // the rounds of this time wait in the log, and then go to the tree
    json_int_t checkpoint_bytes;    // or when they are these bytes
    tr2_ship_wake_t wake;           // the disk has something: call tr2_replica_keeper_step()
    void *user_data;
} tr2_replica_keeper_cfg_t;

/*
 *  The replica `name` of a node, `<replicas_directory>/<node>/<name>`, new or as it
 *  was left. It is one object while the keeper runs: a link comes and goes. NULL:
 *  `why` (TR2_SHIP_WHY_SIZE) has the cause (not logged).
 */
PUBLIC tr2_replica_keeper_t *tr2_open_replica_keeper(
    hgobj gobj,
    const char *node_directory,
    const char *name,
    const tr2_replica_keeper_cfg_t *cfg,
    char *why
);
PUBLIC void tr2_close_replica_keeper(tr2_replica_keeper_t *keeper);

/*
 *  A frame of the node, the words of a peer. Return 0, or -1: it is refused, and
 *  tr2_replica_keeper_frame() has the frame that says it
 */
PUBLIC int tr2_replica_keeper_take(
    tr2_replica_keeper_t *keeper,
    json_t *kw,                     // not owned
    const char *data,
    size_t size
);

/*
 *  The link ended. What arrived whole stays
 */
PUBLIC void tr2_replica_keeper_no_link(tr2_replica_keeper_t *keeper);

/*
 *  BUSY, IDLE or FAILED (tr2_replica_keeper_why(): close it, and open it later). After
 *  each call, tr2_replica_keeper_frame() has what to send, until it returns NULL.
 */
PUBLIC tr2_ship_t tr2_replica_keeper_step(tr2_replica_keeper_t *keeper, int max_ms);
PUBLIC json_t *tr2_replica_keeper_frame(tr2_replica_keeper_t *keeper);  // yours

/*
 *  The milliseconds until it has work by the time alone. -1: none
 */
PUBLIC json_int_t tr2_replica_keeper_wait_ms(tr2_replica_keeper_t *keeper);
PUBLIC const char *tr2_replica_keeper_why(tr2_replica_keeper_t *keeper, BOOL *own_fault, BOOL *no_space);

/*
 *  {"name", "state" ("empty", "base", "following", "broken", "failed"), "origin", "epoch",
 *  "round", "t" (of the last instant that is whole and in the disk, milliseconds),
 *  "even" (the node had nothing more), "tree" (its directory), "log_bytes" (that wait to
 *  go to the tree), "cause", "encrypted", "min_read_version", "base" (the report of the
 *  base that arrives, or null)}. Return is yours.
 */
PUBLIC json_t *tr2_replica_keeper_report(tr2_replica_keeper_t *keeper);

#ifdef __cplusplus
}
#endif
