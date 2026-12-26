/****************************************************************************
 *          tr2_note.c
 *
 *          What a store does to its files, for its copy and for its journal.
 *          See tr2_note.h
 *
 *          The copy looks at the file again at the end, so a file that grew
 *          and a file that is new are the same for it, and it shares the
 *          bytes that are written again. The journal needs to know them all.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <gobj.h>
#include <helpers.h>
#include <kwid.h>

#include "tr2_copy.h"
#include "tr2_note.h"

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_note_changed(const char *path)
{
    tr2_copy_note(path);
    tr2_journal_note_changed(path);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_note_replaced(const char *path)
{
    tr2_copy_note_replaced(path);
    tr2_journal_note_replaced(path);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_note_renamed(const char *from, const char *to)
{
    tr2_copy_note_replaced(from);
    tr2_copy_note_replaced(to);
    tr2_journal_note_renamed(from, to);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_note_opened(const char *path, int fd)
{
    tr2_copy_note(path);
    tr2_journal_note_opened(path, fd);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL tr2_note_rewrites(void)
{
    return tr2_journal_is_on();
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_note_rewritten(const char *path, off_t offset, size_t size)
{
    tr2_journal_note_rewritten(path, offset, size);
}
