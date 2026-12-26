/****************************************************************************
 *          tr2_note.h
 *
 *          What a store does to its files, said by the store itself at the
 *          moment when it does it, for the ones that must know it: the copy
 *          of the store that is on (tr2_copy.c) and its journal
 *          (tr2_journal.c).
 *
 *          Internal of timeranger2. The paths are absolute, and begin as the
 *          "directory" of the tranger. With no copy and no journal on, a
 *          note does nothing.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <sys/types.h>

#include <gtypes.h>

#ifdef __cplusplus
extern "C"{
#endif

/*
 *  Ranges of a file that were written again in their place. The ones that touch are
 *  one. With more than TR2_MAX_RANGES, the one that holds them all.
 */
#define TR2_MAX_RANGES  64

typedef struct {
    json_int_t offset;
    json_int_t size;
} tr2_range_t;

typedef struct {
    int n;
    tr2_range_t range[TR2_MAX_RANGES];
} tr2_ranges_t;

PUBLIC int tr2_join_range(tr2_ranges_t **pranges, json_int_t offset, json_int_t size);  // *pranges NULL: made, gbmem

/*
 *  The file or directory `path` is new, or its content is another one
 */
PUBLIC void tr2_note_changed(const char *path);

/*
 *  The name `path` is of another file or tree of files, or of none: it was
 *  removed, or something was put in its place
 */
PUBLIC void tr2_note_replaced(const char *path);

/*
 *  The directory `from` is `to` now
 */
PUBLIC void tr2_note_renamed(const char *from, const char *to);

/*
 *  The file `path` is open to write in `fd`, and nothing was written yet: what
 *  it has stays, and it only grows. A write in what it has is said with
 *  tr2_note_rewritten().
 */
PUBLIC void tr2_note_opened(const char *path, int fd);

/*
 *  Does somebody need tr2_note_rewritten()? Then its path is worth building
 */
PUBLIC BOOL tr2_note_rewrites(void);
PUBLIC void tr2_note_rewritten(const char *path, off_t offset, size_t size);

/***************************************************************
 *              Implemented in tr2_journal.c
 ***************************************************************/
PUBLIC BOOL tr2_journal_is_on(void);
PUBLIC void tr2_journal_note_changed(const char *path);
PUBLIC void tr2_journal_note_replaced(const char *path);
PUBLIC void tr2_journal_note_renamed(const char *from, const char *to);
PUBLIC void tr2_journal_note_opened(const char *path, int fd);
PUBLIC void tr2_journal_note_rewritten(const char *path, off_t offset, size_t size);
PUBLIC void tr2_journal_store_closed(json_t *tranger);  // its journals fail

#ifdef __cplusplus
}
#endif
