/****************************************************************************
 *          tr2_journal.c
 *
 *          The journal of a store: which files changed, in rounds. See
 *          tr2_journal.h, and DESIGN-live-replica.md, section 4.
 *
 *          The store says what it does to its files (tr2_note.h), and the
 *          journal remembers it until the end of the round:
 *
 *              noted   {path: noted_t}: what to look at when the round ends
 *              names   the names that were removed or renamed, in order
 *
 *          The end of a round closes the files that the store has open to
 *          write, so the next write of each one opens it again, and that is
 *          a note for the next round. So an append has no step of its own
 *          here.
 *
 *          A round is written with one line for each name and each file, and
 *          one more that ends it. Lines with no end are not read, so a round is
 *          whole or it is not there. Nothing is synced to the disk: after a
 *          crash there is a new epoch, that does not trust the old one.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <dirent.h>
#include <sys/stat.h>

#include <yuneta_version.h>
#include <gobj.h>
#include <helpers.h>
#include <kwid.h>

#include "tr2_copy.h"
#include "tr2_note.h"
#include "tr2_journal.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define JOURNAL_NEW_LIST        "files.new"
#define JOURNAL_NEW_EPOCH       "epoch.new"
#define SEGMENTS_OF_EPOCH       16      // max_bytes goes in so many files
#define ROUND_BF_SIZE           (64*1024)
#define ROUND_LINE_SIZE         160     // of a line with no path

/***************************************************************
 *              Structures
 ***************************************************************/
/*
 *  A path that the store said, until the end of the round
 */
typedef struct {
    BOOL whole;             // its content is another one: from the beginning
    BOOL replaced;          // it is another file, or another tree of files
    json_int_t from;        // the size that it had, if it is not whole
    uint64_t ino;           // and its inode
    json_int_t mtime;
    tr2_ranges_t *rewrites; // gbmem. NULL: none
} noted_t;

/*
 *  A file with a number in the segment
 */
typedef struct {
    json_int_t id;
    uint64_t ino;
    json_int_t born;
} known_t;

/*
 *  A file of the store, as it is now
 */
typedef struct {
    mode_t mode;
    json_int_t size;
    json_int_t mtime;
    uint64_t ino;
    json_int_t born;        // when its inode was made. 0: the filesystem does not say it
    BOOL has_holes;
} look_t;

struct tranger2_journal_s {
    struct tranger2_journal_s *next;
    hgobj gobj;
    json_t *tranger;            // not owned, NULL: it was closed
    json_int_t max_bytes;
    tranger2_journal_changed_t changed;
    void *user_data;

    char store[PATH_MAX];       // the directory of the store, as its tranger writes it
    size_t store_len;
    char base[PATH_MAX];        // <journal_directory>/<database>
    char work[PATH_MAX];        // <base>/<epoch>

    /*
     *  Since the last round
     */
    json_t *noted;              // {path from the store: noted_t *}
    json_t *names;              // [["removed", path], ["renamed", from, to]]
    BOOL said;                  // `changed` was called
    BOOL note_lost;             // a path could not be noted

    /*
     *  The epoch
     */
    json_int_t epoch;
    json_int_t after_epoch;     // 0: it goes after none
    json_int_t after_round;
    json_int_t round;           // the last one
    json_int_t t;               // milliseconds
    json_int_t rounds_bytes;
    json_int_t walk_round;      // the last one when the walk of the base began
    json_int_t base_round;      // the last one when it ended. -1: the base is not whole
    json_int_t files;
    json_int_t bytes;
    BOOL walking;
    int walks;                  // how many times it began
    tree_walk_t walk;
    FILE *list;

    /*
     *  The segment
     */
    int segment;
    int fd;
    json_int_t segment_bytes;
    json_t *known;              // {path from the store: known_t *}
    json_int_t last_id;
    char *bf;                   // gbmem, ROUND_BF_SIZE
    size_t bf_len;
    json_int_t lines;

    BOOL failed;
    BOOL said_encrypted;        // in epoch.json, with the next one
    char said_min_read[32];
    char comment[PATH_MAX + 256];
    json_int_t round_files;
    uint64_t round_us;
};

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE tranger2_journal_t *journals = NULL;




                    /***************************
                     *      Tools
                     ***************************/




/***************************************************************************
 *  A dict whose values are pointers to gbmem
 ***************************************************************************/
PRIVATE void *get_pointer(json_t *jn_pointers, const char *key)
{
    return (void *)(size_t)json_integer_value(json_object_get(jn_pointers, key));
}

PRIVATE int set_pointer(json_t *jn_pointers, const char *key, void *p)
{
    return json_object_set_new(jn_pointers, key, json_integer((json_int_t)(size_t)p));
}

PRIVATE void free_noted(noted_t *noted)
{
    if(noted) {
        GBMEM_FREE(noted->rewrites)
        GBMEM_FREE(noted)
    }
}

PRIVATE void free_every_noted(json_t *jn_noted) // owned
{
    const char *path; json_t *jn_pointer;
    json_object_foreach(jn_noted, path, jn_pointer) {
        free_noted((noted_t *)(size_t)json_integer_value(jn_pointer));
    }
    JSON_DECREF(jn_noted)
}

PRIVATE void forget_known(tranger2_journal_t *journal)
{
    const char *path; json_t *jn_pointer;
    json_object_foreach(journal->known, path, jn_pointer) {
        known_t *known = (known_t *)(size_t)json_integer_value(jn_pointer);
        GBMEM_FREE(known)
    }
    JSON_DECREF(journal->known)
    journal->last_id = 0;
}

/***************************************************************************
 *  The journal is over. The store goes on
 ***************************************************************************/
PRIVATE int journal_failed(tranger2_journal_t *journal, const char *msg, const char *path, int err)
{
    if(journal->failed) {
        return -1;      // said already
    }
    gobj_log_error(journal->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", err? MSGSET_SYSTEM: MSGSET_TRANGER,
        "msg",          "%s", msg,
        "store",        "%s", journal->store,
        "path",         "%s", path,
        "errno",        "%d", err,
        "serrno",       "%s", err? strerror(err): "",
        NULL
    );
    journal->failed = TRUE;
    snprintf(journal->comment, sizeof(journal->comment), "%s: '%s'%s%s",
        msg, path, err? ", ": "", err? strerror(err): ""
    );
    json_t *jn_comment = json_string(journal->comment);
    if(!jn_comment) {
        for(char *p = journal->comment; *p; p++) {      // a name that is not UTF-8: the report is json
            *p = (*p < 0x20 || *p > 0x7e)? '?': *p;
        }
    }
    JSON_DECREF(jn_comment)
    return -1;
}

/***************************************************************************
 *  A symbolic link, for example: the store works with it, and a replica
 *  would not have what is behind
 ***************************************************************************/
PRIVATE int cannot_be_said(tranger2_journal_t *journal, const char *rel)
{
    return journal_failed(journal, "The journal of the store cannot be written, the store has something that is neither a file nor a directory", rel, 0);
}

/***************************************************************************
 *  Look at a file of the store: 0, or -1 with errno
 ***************************************************************************/
PRIVATE int look_at(const tranger2_journal_t *journal, const char *rel, look_t *look)
{
    char path[PATH_MAX];
    struct statx stx;
    if(tr2_join_path(path, sizeof(path), journal->store, rel) < 0 ||
            statx(AT_FDCWD, path, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS|STATX_BTIME, &stx) < 0) {
        return -1;
    }
    look->mode = stx.stx_mode;
    look->size = (json_int_t)stx.stx_size;
    look->mtime = (json_int_t)stx.stx_mtime.tv_sec*1000000000 + (json_int_t)stx.stx_mtime.tv_nsec;
    look->ino = stx.stx_ino;
    look->born = (stx.stx_mask & STATX_BTIME)?
        (json_int_t)stx.stx_btime.tv_sec*1000000000 + (json_int_t)stx.stx_btime.tv_nsec: 0;
    look->has_holes = (json_int_t)stx.stx_blocks*512 < look->size? TRUE: FALSE;
    return 0;
}

/***************************************************************************
 *  Where the data of a file begins: the content after a compressed one has a
 *  hole of its size (open_tail_of_compressed()). -1 with errno
 ***************************************************************************/
PRIVATE json_int_t begin_of_data(const tranger2_journal_t *journal, const char *rel, json_int_t size)
{
    char path[PATH_MAX];
    if(tr2_join_path(path, sizeof(path), journal->store, rel) < 0) {
        return -1;
    }
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0) {
        return -1;
    }
    off_t offset = lseek(fd, 0, SEEK_DATA);
    int err = errno;
    close(fd);
    if(offset < 0) {
        if(err == ENXIO) {
            return size;    // all of it is a hole
        }
        if(err == EINVAL) {
            return 0;       // the filesystem does not know of holes
        }
        errno = err;
        return -1;
    }
    return (json_int_t)offset;
}




                    /***************************
                     *      What the store says
                     ***************************/




/***************************************************************************
 *  The path from the store of a path that is for the journal, or NULL
 ***************************************************************************/
PRIVATE const char *path_for(const tranger2_journal_t *journal, const char *path)
{
    if(journal->failed || !journal->noted || strncmp(path, journal->store, journal->store_len) != 0 ||
            path[journal->store_len] != '/') {
        return NULL;
    }
    const char *rel = path + journal->store_len + 1;
    if(!rel[0] || tr2_is_never_copied(rel)) {
        return NULL;    // "x.tmp" stays: it can be a key. add_noted() knows if it is a file
    }
    return rel;
}

/***************************************************************************
 *  The first thing after a round
 ***************************************************************************/
PRIVATE void say_changed(tranger2_journal_t *journal)
{
    if(!journal->said) {
        journal->said = TRUE;
        if(journal->changed) {
            journal->changed(journal->user_data);
        }
    }
}

/***************************************************************************
 *  What is noted of `rel`, made if it is not there. NULL: no memory, and the
 *  next round says it
 ***************************************************************************/
PRIVATE noted_t *note_of(tranger2_journal_t *journal, const char *rel, BOOL *is_new)
{
    noted_t *noted = get_pointer(journal->noted, rel);
    *is_new = noted? FALSE: TRUE;
    if(!noted) {
        noted = GBMEM_MALLOC(sizeof(noted_t));
        if(!noted || set_pointer(journal->noted, rel, noted) < 0) {
            GBMEM_FREE(noted)
            journal->note_lost = TRUE;
            noted = NULL;
        }
    }
    say_changed(journal);
    return noted;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL tr2_journal_is_on(void)
{
    return journals? TRUE: FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_journal_note_changed(const char *path)
{
    for(tranger2_journal_t *journal = journals; journal; journal = journal->next) {
        const char *rel = path_for(journal, path);
        if(rel) {
            BOOL is_new;
            noted_t *noted = note_of(journal, rel, &is_new);
            if(noted) {
                noted->whole = TRUE;
            }
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_journal_note_replaced(const char *path)
{
    for(tranger2_journal_t *journal = journals; journal; journal = journal->next) {
        const char *rel = path_for(journal, path);
        if(!rel) {
            continue;
        }
        BOOL is_new;
        noted_t *noted = note_of(journal, rel, &is_new);
        if(noted) {
            noted->whole = TRUE;
            noted->replaced = TRUE;
        }
        if(json_array_append_new(journal->names, json_pack("[s, s]", "removed", rel)) < 0) {
            journal->note_lost = TRUE;
        }
    }
}

/***************************************************************************
 *  What was noted under the old name is under the new one now. The new name
 *  has nothing of its own: if something was there, it was removed before, and
 *  that was said.
 ***************************************************************************/
PRIVATE void move_noted(tranger2_journal_t *journal, const char *from, const char *to)
{
    size_t from_len = strlen(from);
    json_t *jn_moved = json_object();
    const char *path; json_t *jn_pointer; void *tmp;

    free_noted(get_pointer(journal->noted, to));
    json_object_del(journal->noted, to);
    json_object_foreach_safe(journal->noted, tmp, path, jn_pointer) {
        if(strncmp(path, from, from_len) != 0 || (path[from_len] != '/' && path[from_len] != 0)) {
            continue;
        }
        char new_path[PATH_MAX];
        int len = snprintf(new_path, sizeof(new_path), "%s%s", to, path + from_len);
        if(len < 0 || (size_t)len >= sizeof(new_path) ||
                json_object_set(jn_moved, new_path, jn_pointer) < 0) {
            journal->note_lost = TRUE;
            free_noted((noted_t *)(size_t)json_integer_value(jn_pointer));
        }
        json_object_del(journal->noted, path);
    }
    json_object_foreach(jn_moved, path, jn_pointer) {
        free_noted(get_pointer(journal->noted, path));
        if(json_object_set(journal->noted, path, jn_pointer) < 0) {
            journal->note_lost = TRUE;
            free_noted((noted_t *)(size_t)json_integer_value(jn_pointer));
        }
    }
    JSON_DECREF(jn_moved)
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_journal_note_renamed(const char *from, const char *to)
{
    for(tranger2_journal_t *journal = journals; journal; journal = journal->next) {
        const char *rel_from = path_for(journal, from);
        const char *rel_to = path_for(journal, to);
        if(!rel_from || !rel_to) {
            if(rel_from) {
                tr2_journal_note_replaced(from);    // it went out of the store
            }
            if(rel_to) {
                tr2_journal_note_replaced(to);      // it came from out of it
            }
            continue;
        }
        move_noted(journal, rel_from, rel_to);
        if(json_array_append_new(journal->names, json_pack("[s, s, s]", "renamed", rel_from, rel_to)) < 0) {
            journal->note_lost = TRUE;
        }
        say_changed(journal);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_journal_note_opened(const char *path, int fd)
{
    for(tranger2_journal_t *journal = journals; journal; journal = journal->next) {
        const char *rel = path_for(journal, path);
        if(!rel) {
            continue;
        }
        BOOL is_new;
        struct stat st;
        noted_t *noted = note_of(journal, rel, &is_new);
        if(!noted) {
            continue;
        }
        if(fstat(fd, &st) < 0 || st.st_size == 0) {
            noted->whole = TRUE;    // made now, or as if it were
        } else if(is_new) {
            noted->from = (json_int_t)st.st_size;
            noted->ino = st.st_ino;
            noted->mtime = tr2_mtime_of(&st);
        } else if(noted->ino != st.st_ino) {
            noted->whole = TRUE;    // it is not the one of before
        }
    }
}

/***************************************************************************
 *  See tr2_note.h
 ***************************************************************************/
PUBLIC int tr2_join_range(tr2_ranges_t **pranges, json_int_t offset, json_int_t size)
{
    tr2_ranges_t *ranges = *pranges;
    if(!ranges) {
        ranges = *pranges = GBMEM_MALLOC(sizeof(tr2_ranges_t));
        if(!ranges) {
            return -1;  // Error already logged
        }
    }
    for(int i = ranges->n - 1; i >= 0; i--) {   // the last one: a queue goes in order
        tr2_range_t *range = &ranges->range[i];
        if(offset <= range->offset + range->size && range->offset <= offset + size) {
            json_int_t end = MAX(offset + size, range->offset + range->size);
            range->offset = MIN(offset, range->offset);
            range->size = end - range->offset;
            return 0;
        }
    }
    if(ranges->n < TR2_MAX_RANGES) {
        ranges->range[ranges->n].offset = offset;
        ranges->range[ranges->n].size = size;
        ranges->n++;
        return 0;
    }
    json_int_t begin = offset;
    json_int_t end = offset + size;
    for(int i = 0; i < TR2_MAX_RANGES; i++) {
        begin = MIN(begin, ranges->range[i].offset);
        end = MAX(end, ranges->range[i].offset + ranges->range[i].size);
    }
    ranges->range[0].offset = begin;
    ranges->range[0].size = end - begin;
    ranges->n = 1;
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_journal_note_rewritten(const char *path, off_t offset, size_t size)
{
    for(tranger2_journal_t *journal = journals; journal; journal = journal->next) {
        const char *rel = path_for(journal, path);
        if(!rel) {
            continue;
        }
        BOOL is_new;
        noted_t *noted = note_of(journal, rel, &is_new);
        if(!noted || noted->whole) {
            continue;
        }
        if(is_new) {
            noted->whole = TRUE;    // nobody said that it was open to write
            continue;
        }
        json_int_t end = MIN((json_int_t)offset + (json_int_t)size, noted->from);
        if((json_int_t)offset < end) {      // the rest goes with what grew
            if(tr2_join_range(&noted->rewrites, (json_int_t)offset, end - (json_int_t)offset) < 0) {
                journal->note_lost = TRUE;
            }
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_journal_store_closed(json_t *tranger)
{
    for(tranger2_journal_t *journal = journals; journal; journal = journal->next) {
        if(journal->tranger == tranger) {
            journal->tranger = NULL;
        }
    }
}




                    /***************************
                     *      The segment
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int flush_lines(tranger2_journal_t *journal)
{
    size_t done = 0;
    while(done < journal->bf_len) {
        ssize_t ln = write(journal->fd, journal->bf + done, journal->bf_len - done);
        if(ln <= 0) {
            if(ln < 0 && errno == EINTR) {
                continue;
            }
            return journal_failed(journal, "The journal of the store cannot be written", journal->work,
                ln < 0? errno: ENOSPC
            );
        }
        done += (size_t)ln;
    }
    journal->segment_bytes += (json_int_t)journal->bf_len;
    journal->rounds_bytes += (json_int_t)journal->bf_len;
    journal->bf_len = 0;
    return 0;
}

/***************************************************************************
 *  A line, with its end of line
 ***************************************************************************/
PRIVATE int add_line(tranger2_journal_t *journal, const char *line, size_t len)
{
    if(journal->bf_len + len > ROUND_BF_SIZE && flush_lines(journal) < 0) {
        return -1;  // Error already logged
    }
    if(len > ROUND_BF_SIZE) {
        return journal_failed(journal, "The journal of the store cannot be written, a line is too long", journal->work, 0);
    }
    memcpy(journal->bf + journal->bf_len, line, len);
    journal->bf_len += len;
    journal->lines++;
    return 0;
}

PRIVATE int add_json_line(tranger2_journal_t *journal, json_t *jn_line) // owned
{
    char *line = jn_line? json_dumps(jn_line, JSON_COMPACT): NULL;
    JSON_DECREF(jn_line)
    if(!line) {
        return journal_failed(journal,
            "The journal of the store cannot be written, a name of a file is not UTF-8", journal->work, 0
        );
    }
    size_t len = strlen(line);
    line[len] = '\n';   // in the place of its final null
    int ret = add_line(journal, line, len + 1);
    GBMEM_FREE(line)
    return ret;
}

/***************************************************************************
 *  The rounds from now on go to another file, and the numbers of the files
 *  begin again
 ***************************************************************************/
PRIVATE int open_segment(tranger2_journal_t *journal)
{
    char name[32];
    char path[PATH_MAX];
    if(journal->fd >= 0) {
        close(journal->fd);
        journal->fd = -1;
    }
    forget_known(journal);
    journal->known = json_object();
    journal->segment_bytes = 0;
    journal->segment++;

    snprintf(name, sizeof(name), "%06d" JOURNAL_SEGMENT_EXT, journal->segment);
    if(tr2_join_path(path, sizeof(path), journal->work, name) == 0) {
        journal->fd = open(path, O_WRONLY|O_CREAT|O_EXCL|O_APPEND|O_NOFOLLOW|O_CLOEXEC, 0660);
    }
    if(journal->fd < 0) {
        return journal_failed(journal, "The journal of the store cannot be written, a segment cannot be made", name, errno);
    }
    if(add_json_line(journal, json_pack("{s:i, s:I}", "segment", journal->segment, "round", journal->round)) < 0) {
        return -1;  // Error already logged
    }
    return flush_lines(journal);
}

/***************************************************************************
 *  Can the name go in a json as it is?
 ***************************************************************************/
PRIVATE BOOL is_plain_text(const char *text)
{
    for(const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if(*p < 0x20 || *p > 0x7E || *p == '"' || *p == '\\') {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The line that gives a number to a file. The first round of a segment has
 *  one for each file, and json_dumps() is most of its time
 ***************************************************************************/
PRIVATE int add_file_name(tranger2_journal_t *journal, const char *rel, const look_t *look)
{
    char line[PATH_MAX + ROUND_LINE_SIZE];
    if(!is_plain_text(rel)) {
        return add_json_line(journal, json_pack("{s:s, s:I, s:I}",
            "file", rel, "ino", (json_int_t)look->ino, "born", look->born
        ));
    }
    int len = snprintf(line, sizeof(line), "{\"file\":\"%s\",\"ino\":%lld,\"born\":%lld}\n",
        rel, (long long)look->ino, (long long)look->born
    );
    return add_line(journal, line, (size_t)len);
}

/***************************************************************************
 *  The number of a file in the segment. 0: failed
 ***************************************************************************/
PRIVATE json_int_t number_of(tranger2_journal_t *journal, const char *rel, const look_t *look)
{
    known_t *known = get_pointer(journal->known, rel);
    if(known && known->ino == look->ino && known->born == look->born) {
        return known->id;
    }
    if(!known) {
        known = GBMEM_MALLOC(sizeof(known_t));
        if(!known || set_pointer(journal->known, rel, known) < 0) {
            GBMEM_FREE(known)
            journal_failed(journal, "The journal of the store cannot be written, no memory", rel, 0);
            return 0;
        }
    }
    known->id = ++journal->last_id;
    known->ino = look->ino;
    known->born = look->born;
    if(add_file_name(journal, rel, look) < 0) {
        return 0;   // Error already logged
    }
    return known->id;
}

/***************************************************************************
 *  The lines of a file that changed. `noted` NULL: all of it
 ***************************************************************************/
PRIVATE int add_file(tranger2_journal_t *journal, const char *rel, const look_t *look, const noted_t *noted)
{
    char line[ROUND_LINE_SIZE];
    int len;
    BOOL whole = (!noted || noted->whole || noted->ino != look->ino || look->size < noted->from)? TRUE: FALSE;
    if(!whole && look->size == noted->from && !noted->rewrites && look->mtime == noted->mtime) {
        return 0;   // it was open, and nobody wrote
    }
    json_int_t id = number_of(journal, rel, look);
    if(id == 0) {
        return -1;  // Error already logged
    }
    journal->round_files++;
    if(whole) {
        json_int_t from = look->has_holes? begin_of_data(journal, rel, look->size): 0;
        if(from < 0) {
            return journal_failed(journal, "The journal of the store cannot be written, a file cannot be read", rel, errno);
        }
        len = snprintf(line, sizeof(line), "[%lld,%lld,%lld,%lld,1]\n",
            (long long)id, (long long)from, (long long)look->size, (long long)look->mtime
        );
        return add_line(journal, line, (size_t)len);
    }
    len = snprintf(line, sizeof(line), "[%lld,%lld,%lld,%lld]\n",
        (long long)id, (long long)noted->from, (long long)look->size, (long long)look->mtime
    );
    if(add_line(journal, line, (size_t)len) < 0) {
        return -1;  // Error already logged
    }
    for(int i = 0; noted->rewrites && i < noted->rewrites->n; i++) {
        len = snprintf(line, sizeof(line), "{\"write\":%lld,\"offset\":%lld,\"size\":%lld}\n",
            (long long)id, (long long)noted->rewrites->range[i].offset, (long long)noted->rewrites->range[i].size
        );
        if(add_line(journal, line, (size_t)len) < 0) {
            return -1;  // Error already logged
        }
    }
    return 0;
}

PRIVATE int add_directory(tranger2_journal_t *journal, const char *rel)
{
    return add_json_line(journal, json_pack("{s:s}", "directory", rel));
}

/***************************************************************************
 *  A directory that took the place of another one: everything in it is new
 ***************************************************************************/
PRIVATE int add_tree(tranger2_journal_t *journal, const char *rel)
{
    int ret = 0;
    tree_walk_t *walk = GBMEM_MALLOC(sizeof(tree_walk_t));
    if(!walk) {
        return journal_failed(journal, "The journal of the store cannot be written, no memory", rel, 0);
    }
    snprintf(walk->root, sizeof(walk->root), "%s", journal->store);
    snprintf(walk->rel, sizeof(walk->rel), "%s", rel);
    if(tr2_walk_enter(walk) < 0) {
        ret = journal_failed(journal, "The journal of the store cannot be written, a directory cannot be opened", rel, errno);
    }
    while(ret == 0) {
        walk_result_t result = tr2_walk_next(walk);
        look_t look;
        if(result == WALK_END) {
            break;
        }
        if(result == WALK_ERROR) {
            ret = journal_failed(journal, "The journal of the store cannot be written, a directory cannot be read", walk->rel, errno);
            break;
        }
        if(result == WALK_LEFT || tr2_is_never_copied(walk->rel)) {
            continue;
        }
        if(look_at(journal, walk->rel, &look) < 0) {
            if(errno == ENOENT) {
                continue;
            }
            ret = journal_failed(journal, "The journal of the store cannot be written, a file cannot be read", walk->rel, errno);
            break;
        }
        if(S_ISDIR(look.mode)) {
            ret = add_directory(journal, walk->rel);
            if(ret == 0 && tr2_walk_enter(walk) < 0) {
                ret = journal_failed(journal, "The journal of the store cannot be written, a directory cannot be opened", walk->rel, errno);
            }
        } else if(!S_ISREG(look.mode)) {
            ret = cannot_be_said(journal, walk->rel);
        } else if(!tr2_is_unfinished_file(walk->rel)) {
            ret = add_file(journal, walk->rel, &look, NULL);
        }
    }
    tr2_walk_close(walk);
    GBMEM_FREE(walk)
    return ret;
}

/***************************************************************************
 *  The names of the round, in their order
 ***************************************************************************/
PRIVATE int add_names(tranger2_journal_t *journal, json_t *jn_names)
{
    int idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *what = json_string_value(json_array_get(jn_name, 0));
        const char *to = json_string_value(json_array_get(jn_name, 2));
        json_t *jn_line = json_pack("{s:s}", what, json_string_value(json_array_get(jn_name, 1)));
        if(to) {
            json_object_set_new(jn_line, "to", json_string(to));
        }
        if(add_json_line(journal, jn_line) < 0) {
            return -1;  // Error already logged
        }
    }
    return 0;
}

/***************************************************************************
 *  A new mark <journal_directory>/.ready/<database> tells that there is a
 *  round, to who watches that directory
 ***************************************************************************/
PRIVATE void say_round_ready(tranger2_journal_t *journal)
{
    char path[PATH_MAX];
    char mark[PATH_MAX];
    snprintf(path, sizeof(path), "%s", journal->base);
    char *slash = strrchr(path, '/');
    const char *database = strrchr(journal->base, '/') + 1;
    int fd = -1;
    *slash = 0;
    if(tr2_join_path(mark, sizeof(mark), path, JOURNAL_READY) == 0 &&
            (size_t)snprintf(path, sizeof(path), "%s", mark) < sizeof(path) &&
            tr2_join_path(mark, sizeof(mark), path, database) == 0) {
        if(unlink(mark) < 0 && errno == ENOENT && mkdir(path, 02770) < 0 && errno != EEXIST) {
            journal_failed(journal, "The journal of the store cannot be written, its mark cannot be made", path, errno);
            return;
        }
        fd = open(mark, O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC, 0660);
    }
    if(fd < 0) {
        journal_failed(journal, "The journal of the store cannot be written, its mark cannot be made", mark, errno);
        return;
    }
    close(fd);
}




                    /***************************
                     *      The epoch
                     ***************************/




/***************************************************************************
 *  What epoch.json says of the store, and can change with the store open
 ***************************************************************************/
PRIVATE BOOL is_encrypted(const tranger2_journal_t *journal)
{
    return json_is_true(json_object_get(journal->tranger, "cipher_required"))? TRUE: FALSE;
}

PRIVATE const char *min_read_version(const tranger2_journal_t *journal)
{
    const char *min_read = json_string_value(json_object_get(journal->tranger, "min_read_version"));
    return min_read? min_read: "";
}

/***************************************************************************
 *  epoch.json, whole or as it was
 ***************************************************************************/
PRIVATE int write_epoch(tranger2_journal_t *journal)
{
    char path[PATH_MAX];
    char new_path[PATH_MAX];
    journal->said_encrypted = is_encrypted(journal);
    snprintf(journal->said_min_read, sizeof(journal->said_min_read), "%s", min_read_version(journal));
    json_t *jn_epoch = json_pack("{s:I, s:s, s:s, s:b, s:s, s:s}",
        "epoch", journal->epoch,
        "database", json_string_value(json_object_get(journal->tranger, "database")),
        "directory", journal->store,
        "encrypted", journal->said_encrypted,
        "min_read_version", journal->said_min_read,
        "sdk", YUNETA_VERSION
    );
    if(journal->after_epoch) {
        json_object_set_new(jn_epoch, "after", json_pack("{s:I, s:I}",
            "epoch", journal->after_epoch, "round", journal->after_round
        ));
    }
    if(journal->base_round >= 0) {
        json_object_update_new(jn_epoch, json_pack("{s:I, s:I, s:I, s:I}",
            "walk_round", journal->walk_round, "base_round", journal->base_round,
            "files", journal->files, "bytes", journal->bytes
        ));
    }
    int ret = 0;
    if(tr2_join_path(path, sizeof(path), journal->work, JOURNAL_EPOCH) < 0 ||
            tr2_join_path(new_path, sizeof(new_path), journal->work, JOURNAL_NEW_EPOCH) < 0 ||
            (unlink(new_path) < 0 && errno != ENOENT) ||
            tr2_write_json_file(new_path, jn_epoch, 0660, FALSE) < 0 ||
            rename(new_path, path) < 0) {
        ret = journal_failed(journal, "The journal of the store cannot be written, its epoch cannot be said", JOURNAL_EPOCH, errno);
    }
    JSON_DECREF(jn_epoch)
    return ret;
}

/***************************************************************************
 *  Take out the epochs of before `keep`, their epoch.json first: without it, who reads the
 *  other files knows that they go. What cannot be removed is tried again by the next one
 ***************************************************************************/
PRIVATE json_int_t remove_epochs(tranger2_journal_t *journal, json_int_t keep)
{
    json_int_t newest = 0;
    json_t *jn_names = tr2_list_copy_names(journal->base);
    int idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        char path[PATH_MAX];
        char epoch_file[PATH_MAX];
        json_int_t epoch = (json_int_t)atoll(json_string_value(jn_name));
        newest = MAX(newest, epoch);
        if(epoch < keep && tr2_join_path(path, sizeof(path), journal->base, json_string_value(jn_name)) == 0 &&
                tr2_join_path(epoch_file, sizeof(epoch_file), path, JOURNAL_EPOCH) == 0) {
            unlink(epoch_file);     // a failure is logged by the next one
            rmrdir(path);           // a failure is logged by it
        }
    }
    JSON_DECREF(jn_names)
    return newest;
}

/***************************************************************************
 *  The list of the base begins, or begins again
 ***************************************************************************/
PRIVATE int begin_walk(tranger2_journal_t *journal)
{
    char path[PATH_MAX];
    tr2_walk_close(&journal->walk);
    if(journal->list) {
        fclose(journal->list);
        journal->list = NULL;
    }
    journal->files = 0;
    journal->bytes = 0;
    journal->walk_round = journal->round;
    journal->walks++;
    if(tr2_join_path(path, sizeof(path), journal->work, JOURNAL_NEW_LIST) < 0 ||
            !(journal->list = open_file_to_write(path, 0660))) {
        return journal_failed(journal, "The journal of the store cannot be written, the list of its files cannot be made", JOURNAL_NEW_LIST, errno);
    }
    snprintf(journal->walk.root, sizeof(journal->walk.root), "%s", journal->store);
    journal->walk.rel[0] = 0;
    if(tr2_walk_enter(&journal->walk) < 0) {
        return journal_failed(journal, "The journal of the store cannot be written, the directory of the store cannot be opened", journal->store, errno);
    }
    journal->walking = TRUE;
    return 0;
}

/***************************************************************************
 *  A new epoch, that goes after the last round of the one that there is, or
 *  after none
 ***************************************************************************/
PRIVATE int begin_epoch(tranger2_journal_t *journal)
{
    char name[32];
    int xpermission = (int)kw_get_int(journal->gobj, journal->tranger, "xpermission", 02770, KW_REQUIRED);

    /*
     *  The one of before stays: who reads it can be one round behind
     */
    json_int_t newest = remove_epochs(journal, journal->epoch? journal->epoch: LLONG_MAX);
    journal->after_epoch = journal->epoch;
    journal->after_round = journal->round;
    journal->epoch = MAX((json_int_t)time_in_seconds(), newest + 1);
    journal->round = 0;
    journal->rounds_bytes = 0;
    journal->base_round = -1;
    journal->segment = 0;

    snprintf(name, sizeof(name), "%lld", (long long)journal->epoch);
    if(tr2_join_path(journal->work, sizeof(journal->work), journal->base, name) < 0 ||
            mkdir(journal->work, (mode_t)xpermission) < 0) {
        return journal_failed(journal, "The journal of the store cannot be written, its directory cannot be made", journal->work, errno);
    }
    if(open_segment(journal) < 0 || write_epoch(journal) < 0) {
        return -1;  // Error already logged
    }
    return begin_walk(journal);
}

/***************************************************************************
 *  An entry of the store, for the base: [path, size, mtime, ino, born]
 ***************************************************************************/
PRIVATE void list_walked_entry(tranger2_journal_t *journal)
{
    const char *rel = journal->walk.rel;
    char name[PATH_MAX + 1];
    look_t look;
    if(tr2_is_never_copied(rel)) {
        return;
    }
    if(look_at(journal, rel, &look) < 0) {
        if(errno != ENOENT) {
            journal_failed(journal, "The journal of the store cannot be written, a file cannot be read", rel, errno);
        }
        return;     // it went away after the directory was read, and that was noted
    }
    BOOL is_dir = S_ISDIR(look.mode)? TRUE: FALSE;
    if(!is_dir && !S_ISREG(look.mode)) {
        cannot_be_said(journal, rel);
        return;     // Error already logged
    }
    if(!is_dir && tr2_is_unfinished_file(rel)) {
        return;
    }
    snprintf(name, sizeof(name), "%s%s", rel, is_dir? "/": "");
    json_t *jn_line = json_pack("[s, I, I, I, I]", name,
        is_dir? (json_int_t)0: look.size, look.mtime, (json_int_t)look.ino, look.born
    );
    char *line = jn_line? json_dumps(jn_line, JSON_COMPACT): NULL;
    JSON_DECREF(jn_line)
    if(!line || fputs(line, journal->list) < 0 || fputc('\n', journal->list) == EOF) {
        journal_failed(journal, "The journal of the store cannot be written, a file cannot be listed", rel, line? errno: 0);
    }
    GBMEM_FREE(line)
    if(!is_dir) {
        journal->files++;
        journal->bytes += look.size;
    } else if(tr2_walk_enter(&journal->walk) < 0 && errno != ENOENT) {
        journal_failed(journal, "The journal of the store cannot be written, a directory cannot be opened", rel, errno);
    }
}

/***************************************************************************
 *  Every file is listed, or was noted. With the round that ends now, who
 *  has the list and the rounds has the store
 ***************************************************************************/
PRIVATE void end_walk(tranger2_journal_t *journal)
{
    char path[PATH_MAX];
    char new_path[PATH_MAX];
    int walks = journal->walks;
    if(tranger2_journal_round(journal) < 0 || journal->walks != walks) {
        return;     // Error already logged, or the walk began again
    }
    FILE *list = journal->list;
    journal->list = NULL;
    journal->walking = FALSE;
    if(fclose(list) != 0 ||
            tr2_join_path(new_path, sizeof(new_path), journal->work, JOURNAL_NEW_LIST) < 0 ||
            tr2_join_path(path, sizeof(path), journal->work, JOURNAL_LIST) < 0 ||
            rename(new_path, path) < 0) {
        journal_failed(journal, "The journal of the store cannot be written, the list of its files cannot be made", JOURNAL_LIST, errno);
        return;
    }
    journal->base_round = journal->round;
    if(write_epoch(journal) == 0) {
        say_round_ready(journal);   // Error already logged
    }
}




                    /***************************
                     *      Public calls
                     ***************************/




/***************************************************************************
 *  Can the journal of the store go to `journal_directory`?
 ***************************************************************************/
PRIVATE int check_journal_directory(hgobj gobj, const char *store, const char *journal_directory)
{
    const char *refusal = NULL;
    char real_journal[PATH_MAX];
    char real_store[PATH_MAX];
    int err = 0;

    if(journal_directory[0] != '/') {
        refusal = "The store has no journal, journal_directory is not an absolute path";
    } else if(!realpath(journal_directory, real_journal)) {
        refusal = "The store has no journal, journal_directory cannot be resolved: it must exist";
        err = errno;
    } else if(!is_directory(real_journal)) {
        refusal = "The store has no journal, journal_directory is not a directory";
    } else if(!realpath(store, real_store)) {
        refusal = "The store has no journal, its directory cannot be resolved";
        err = errno;
    } else {
        size_t lj = strlen(real_journal);
        size_t ls = strlen(real_store);
        if((strncmp(real_journal, real_store, ls) == 0 && (real_journal[ls] == '/' || real_journal[ls] == 0)) ||
                (strncmp(real_store, real_journal, lj) == 0 && (real_store[lj] == '/' || lj == 1))) {
            refusal = "The store has no journal, journal_directory is inside its directory, or holds it";
        }
    }
    if(refusal) {
        gobj_log_error(gobj, 0,
            "function",             "%s", __FUNCTION__,
            "msgset",               "%s", MSGSET_PARAMETER,
            "msg",                  "%s", refusal,
            "store",                "%s", store,
            "journal_directory",    "%s", journal_directory,
            "errno",                "%d", err,
            "serrno",               "%s", err? strerror(err): "",
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  `<journal_directory>/<database>` is of ONE store, and says which one: many
 *  stores have a database of the same name
 ***************************************************************************/
PRIVATE int own_journal_directory(hgobj gobj, json_t *tranger, const char *base, const char *store)
{
    char path[PATH_MAX];
    int xpermission = (int)kw_get_int(gobj, tranger, "xpermission", 02770, KW_REQUIRED);
    if((!is_directory(base) && mkrdir(base, xpermission) < 0) ||
            !build_path(path, sizeof(path), base, JOURNAL_OWNER, NULL)) {
        return -1;  // Error already logged
    }
    json_t *jn_owner = tr2_read_json_file(path);
    const char *owner = json_string_value(json_object_get(jn_owner, "directory"));
    int ret = 0;
    if(!owner) {
        json_t *jn_new = json_pack("{s:s}", "directory", store);
        unlink(path);   // damaged, or not there
        ret = tr2_write_json_file(path, jn_new, 0660, TRUE);
        if(ret < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "The store has no journal, its directory cannot be written",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
        JSON_DECREF(jn_new)
    } else if(strcmp(owner, store) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The store has no journal, the directory has the one of another store: give each store its journal_directory",
            "path",         "%s", path,
            "store",        "%s", store,
            "owner",        "%s", owner,
            NULL
        );
        ret = -1;
    }
    JSON_DECREF(jn_owner)
    return ret;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tranger2_journal_t *tranger2_open_journal(
    json_t *tranger,
    const char *journal_directory,
    json_int_t max_bytes,
    tranger2_journal_changed_t changed,
    void *user_data
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    const char *store = json_string_value(json_object_get(tranger, "directory"));
    const char *database = json_string_value(json_object_get(tranger, "database"));

    if(tranger) {
        tr2_revive_tranger(gobj, tranger);  // a journal is a use of the store as any other
    }
    const char *refusal = NULL;
    if(!store || !json_is_true(json_object_get(tranger, "master"))) {
        refusal = "The store has no journal, only its master can write one";
    }
    for(tranger2_journal_t *other = journals; other && !refusal; other = other->next) {
        if(strcmp(other->store, store) == 0) {
            refusal = "The store has a journal already";
        }
    }
    if(refusal) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", refusal,
            "store",        "%s", store? store: "",
            NULL
        );
        return NULL;
    }
    if(check_journal_directory(gobj, store, journal_directory? journal_directory: "") < 0) {
        return NULL;    // Error already logged
    }

    tranger2_journal_t *journal = GBMEM_MALLOC(sizeof(tranger2_journal_t));
    char *bf = GBMEM_MALLOC(ROUND_BF_SIZE);
    if(!journal || !bf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "The store has no journal, no memory",
            "store",        "%s", store,
            NULL
        );
        GBMEM_FREE(journal)
        GBMEM_FREE(bf)
        return NULL;
    }
    journal->gobj = gobj;
    journal->tranger = tranger;
    journal->max_bytes = max_bytes;
    journal->changed = changed;
    journal->user_data = user_data;
    journal->bf = bf;
    journal->fd = -1;
    snprintf(journal->store, sizeof(journal->store), "%s", store);
    journal->store_len = strlen(journal->store);
    if(!build_path(journal->base, sizeof(journal->base), journal_directory, database, NULL) ||
            own_journal_directory(gobj, tranger, journal->base, store) < 0) {
        GBMEM_FREE(journal->bf)
        GBMEM_FREE(journal)
        return NULL;    // Error already logged
    }

    journal->noted = json_object();
    journal->names = json_array();
    journal->next = journals;
    journals = journal;
    tr2_close_wr_files(tranger);
    if(begin_epoch(journal) < 0) {
        tranger2_close_journal(journal);
        return NULL;    // Error already logged
    }
    return journal;
}

/***************************************************************************
 *  Is the store still the one of its master, and is everything noted?
 ***************************************************************************/
PRIVATE int look_at_store(tranger2_journal_t *journal)
{
    if(journal->failed) {
        return -1;  // Error already logged
    }
    if(!journal->tranger || !json_is_true(json_object_get(journal->tranger, "master")) ||
            json_is_true(json_object_get(journal->tranger, "__closed__"))) {
        return journal_failed(journal, "The journal of the store ends, the store is closed, or its master is another one", journal->store, 0);
    }
    if(journal->note_lost) {
        return journal_failed(journal, "The journal of the store ends, a file that was written cannot be noted", journal->store, 0);
    }
    return 0;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tranger2_journal_step(tranger2_journal_t *journal, int max_ms)
{
    if(journal->failed || (journal->walking && look_at_store(journal) < 0)) {
        return -1;  // Error already logged
    }
    uint64_t t_slice = max_ms > 0? start_msectimer((uint64_t)max_ms): 0;
    while(journal->walking && !journal->failed) {
        walk_result_t result = tr2_walk_next(&journal->walk);
        if(result == WALK_ERROR) {
            journal_failed(journal, "The journal of the store cannot be written, a directory cannot be read", journal->walk.rel, errno);
        } else if(result == WALK_ENTRY) {
            list_walked_entry(journal);     // Error already logged
        } else if(result == WALK_END) {
            end_walk(journal);              // Error already logged
        }
        if(max_ms > 0 && test_msectimer(t_slice)) {
            break;
        }
    }
    return journal->failed? -1: journal->walking? 1: 0;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC BOOL tranger2_journal_has_work(const tranger2_journal_t *journal)
{
    return journal->walking && !journal->failed? TRUE: FALSE;
}

/***************************************************************************
 *  Is it inside something that was replaced? Then it went away with it, or
 *  goes with all the tree that is there now
 ***************************************************************************/
PRIVATE BOOL is_in_replaced(json_t *jn_noted, const char *rel)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s", rel);
    char *slash;
    while((slash = strrchr(path, '/'))) {
        *slash = 0;
        const noted_t *noted = get_pointer(jn_noted, path);
        if(noted && noted->replaced) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A path that the store said
 ***************************************************************************/
PRIVATE int add_noted(tranger2_journal_t *journal, const char *rel, const noted_t *noted)
{
    look_t look;
    if(look_at(journal, rel, &look) < 0) {
        if(errno == ENOENT || errno == ENOTDIR) {
            return 0;   // it went away, and its name, or the one of its directory, says it
        }
        return journal_failed(journal, "The journal of the store cannot be written, a file cannot be read", rel, errno);
    }
    if(S_ISREG(look.mode)) {
        return tr2_is_unfinished_file(rel)? 0: add_file(journal, rel, &look, noted);
    }
    if(!S_ISDIR(look.mode)) {
        return cannot_be_said(journal, rel);    // Error already logged
    }
    if(add_directory(journal, rel) < 0) {
        return -1;  // Error already logged
    }
    return noted->replaced? add_tree(journal, rel): 0;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tranger2_journal_round(tranger2_journal_t *journal)
{
    if(look_at_store(journal) < 0) {
        return -1;  // Error already logged
    }
    if(!journal->said) {
        return 0;
    }
    uint64_t t0 = time_in_microseconds_monotonic();
    tr2_close_wr_files(journal->tranger);
    json_t *jn_noted = journal->noted;
    json_t *jn_names = journal->names;
    journal->noted = json_object();
    journal->names = json_array();
    journal->said = FALSE;
    journal->lines = 0;
    journal->round_files = 0;

    /*
     *  With a directory that has another name, the walk can miss what is in
     *  it, or list it two times
     */
    BOOL renamed = FALSE;
    int idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        if(json_array_size(jn_name) == 3) {
            renamed = TRUE;
        }
    }

    int ret = 0;
    if(journal->segment_bytes > journal->max_bytes/SEGMENTS_OF_EPOCH) {
        ret = open_segment(journal);
        journal->lines = 0;
    }
    if(ret == 0) {
        ret = add_names(journal, jn_names);
    }
    const char *path; json_t *jn_pointer;
    BOOL replaced = json_array_size(jn_names) > 0? TRUE: FALSE;
    json_object_foreach(jn_noted, path, jn_pointer) {
        if(ret == 0 && !(replaced && is_in_replaced(jn_noted, path))) {
            ret = add_noted(journal, path, (noted_t *)(size_t)json_integer_value(jn_pointer));
        }
    }
    free_every_noted(jn_noted);
    JSON_DECREF(jn_names)
    if(ret < 0) {
        return -1;  // Error already logged
    }
    if(journal->lines == 0) {
        return 0;   // files that were only opened
    }

    if(journal->said_encrypted != is_encrypted(journal) ||
            strncmp(journal->said_min_read, min_read_version(journal), sizeof(journal->said_min_read) - 1) != 0) {
        /*
         *  The store began to encrypt, or to compress: whoever reads this round finds
         *  it said
         */
        if(write_epoch(journal) < 0) {
            return -1;  // Error already logged
        }
    }
    journal->round++;
    journal->t = (json_int_t)time_in_milliseconds();
    if(add_json_line(journal, json_pack("{s:I, s:I, s:I}",
            "round", journal->round, "t", journal->t, "lines", journal->lines)) < 0 ||
            flush_lines(journal) < 0) {
        return -1;  // Error already logged
    }
    say_round_ready(journal);
    if(!journal->failed && renamed && journal->walking) {
        begin_walk(journal);
    } else if(!journal->failed && !journal->walking && journal->rounds_bytes > journal->max_bytes) {
        begin_epoch(journal);
    }
    journal->round_us = time_in_microseconds_monotonic() - t0;
    return journal->failed? -1: 1;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tranger2_journal_report(tranger2_journal_t *journal)
{
    return json_pack("{s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:b, s:s}",
        "epoch", journal->epoch,
        "round", journal->round,
        "t", journal->t,
        "base_round", journal->base_round,
        "files", journal->files,
        "bytes", journal->bytes,
        "rounds_bytes", journal->rounds_bytes,
        "round_files", journal->round_files,
        "round_us", (json_int_t)journal->round_us,
        "failed", journal->failed? 1: 0,
        "comment", journal->comment
    );
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tranger2_close_journal(tranger2_journal_t *journal)
{
    if(!journal) {
        return;
    }
    journal->max_bytes = LLONG_MAX;     // no other epoch, nobody will write it
    if(!journal->failed && journal->tranger && journal->said) {
        tranger2_journal_round(journal);    // Error already logged
    }
    for(tranger2_journal_t **pjournal = &journals; *pjournal; pjournal = &(*pjournal)->next) {
        if(*pjournal == journal) {
            *pjournal = journal->next;
            break;
        }
    }
    tr2_walk_close(&journal->walk);
    if(journal->list) {
        fclose(journal->list);
    }
    if(journal->fd >= 0) {
        close(journal->fd);
    }
    free_every_noted(journal->noted);
    JSON_DECREF(journal->names)
    forget_known(journal);
    GBMEM_FREE(journal->bf)
    GBMEM_FREE(journal)
}
