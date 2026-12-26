/****************************************************************************
 *          tr2_journal.h
 *
 *          The journal of a store: which files changed, and from which size
 *          to which size, in rounds that end between two events of its yuno.
 *          It has no data. Who has the journal and the files of the store can
 *          make a second store that is the first one at the end of any round.
 *          See DESIGN-live-replica.md, section 4.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gtypes.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
#define JOURNAL_OWNER       "store.json"        // of which store is the directory
#define JOURNAL_EPOCH       "epoch.json"        // where an epoch comes from, and its base
#define JOURNAL_LIST        "files.jsonl"       // the base of an epoch: all the files
#define JOURNAL_SEGMENT_EXT ".rounds"           // 000001.rounds
#define JOURNAL_READY       ".ready"            // in a journal_directory: a mark for each database, made again with each round

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct tranger2_journal_s tranger2_journal_t;

/*
 *  The store wrote something after the last round: call
 *  tranger2_journal_round() some time from now. It is called from inside the
 *  write, so do nothing more than start a timer.
 */
typedef void (*tranger2_journal_changed_t)(void *user_data);

/***************************************************************
 *              Prototypes
 ***************************************************************/
/*
 *  MASTER: begin the journal of the store, with a new epoch, in
 *  `<journal_directory>/<database>/`. The epochs of before are removed.
 *
 *  `journal_directory`: an absolute path that exists, neither inside the
 *  store nor holding it. The directory of the database is of the first store
 *  that has its journal there: another one is refused.
 *  `max_bytes`: of the rounds of an epoch. With more, another epoch begins.
 *
 *      tranger2_journal_t *journal = tranger2_open_journal(
 *          tranger, "/yuneta/store/journals", 256*1024*1024, changed, gobj
 *      );
 *      while(tranger2_journal_step(journal, 5) > 0) {      // 5 milliseconds
 *          // let the yuno work: come back in the next turn of the loop
 *      }
 *      ...
 *      tranger2_journal_round(journal);        // some time after `changed`
 *      ...
 *      tranger2_close_journal(journal);        // before the shutdown of the tranger
 *
 *  Return NULL (logged) when it is refused.
 */
PUBLIC tranger2_journal_t *tranger2_open_journal(
    json_t *tranger,
    const char *journal_directory,
    json_int_t max_bytes,
    tranger2_journal_changed_t changed,     // can be NULL
    void *user_data
);

/*
 *  The list of all the files of the store, the base of the epoch, is made in
 *  slices. Return 1: there is more to do, 0: nothing to do, -1: the journal
 *  failed. A round can begin a new epoch, so call it after each round too.
 */
PUBLIC int tranger2_journal_step(tranger2_journal_t *journal, int max_ms);  // 0: to the end

/*
 *  Is there a list on its way? Then tranger2_journal_step() has work
 */
PUBLIC BOOL tranger2_journal_has_work(const tranger2_journal_t *journal);

/*
 *  End the round: what the store wrote since the last one, in one go. Return 1:
 *  a round was written, 0: there was nothing to write, -1: the journal
 *  failed (logged, once). A journal that failed is over: close it and open
 *  another one later.
 */
PUBLIC int tranger2_journal_round(tranger2_journal_t *journal);

/*
 *  {"epoch", "round", "t" (of the last round, milliseconds), "base_round" (-1:
 *  the base is not whole yet), "files", "bytes" (of the base), "rounds_bytes",
 *  "round_files" and "round_us" (of the last round), "failed", "comment"
 *  (why)}. Return is yours.
 */
PUBLIC json_t *tranger2_journal_report(tranger2_journal_t *journal);

/*
 *  Its last round, and close it. The files stay.
 */
PUBLIC void tranger2_close_journal(tranger2_journal_t *journal);

#ifdef __cplusplus
}
#endif
