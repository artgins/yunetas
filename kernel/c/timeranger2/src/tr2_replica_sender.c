/****************************************************************************
 *          tr2_replica_sender.c
 *
 *          The side of the node of a live replica. See tr2_replica.h, and
 *          DESIGN-live-replica.md §5 and §6.
 *
 *          It reads the rounds of the journal and joins them in memory, one
 *          entry for each file (changes_t). Then it reads their bytes from the
 *          files of the store, that goes on, and sends all as one stream:
 *          first the bytes, then the list that says of which file they are.
 *
 *          A file that is not where the journal says was renamed, replaced or
 *          removed after that round, and a later round says it. So the sender
 *          reads the next rounds until one of them does. A renamed file is
 *          read with its new name. One that is not there any more is left out of
 *          the round, and the round says until where the keeper has to go for
 *          its replica to be one instant again.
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
#include <sys/stat.h>

#include <gobj.h>
#include <helpers.h>
#include <kwid.h>

#include "tr2_copy.h"
#include "tr2_note.h"
#include "tr2_journal.h"
#include "tr2_ship_base.h"
#include "tr2_replica.h"
#include "tr2_compare.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define ANSWER_REST_MS  20          // of a check: the disk is of the store
#define MISSING_MS      (60*1000)   // a file that is not there, and no round says why
#define CATCH_UP_MS     1000        // while a base goes, the journal is read each time

/***************************************************************
 *              Structures
 ***************************************************************/
/*
 *  What happened to a file in the rounds that are joined
 */
typedef struct {
    BOOL whole;             // it is a new file, with this path
    json_int_t from;        // the size that it had. Of a new one: where its data begins
    json_int_t to;
    json_int_t mtime;
    json_int_t ino;
    json_int_t born;
    tr2_ranges_t *rewrites; // gbmem. NULL: none
    json_int_t data;        // where its bytes are in the stream. -1: they are not
} change_t;

/*
 *  The rounds from one position to another one, joined
 */
typedef struct {
    json_int_t from_epoch;
    json_int_t from_round;
    json_int_t epoch;
    json_int_t round;
    json_int_t t;
    json_t *names;          // [["removed", path], ["renamed", from, to]], in their order
    json_t *named;          // {path: [where it is in names, the first one first]}
    int renames;
    json_t *dirs;           // {path: true}
    json_t *files;          // {path: change_t *}
    json_t *parents;        // {path: {name: true}}: directories, and what of the others they hold or held
    json_int_t bytes;       // of the files
} changes_t;

typedef enum {
    ROUND_LOST = -1,        // the journal does not go on from the last round that was read
    ROUND_NONE = 0,
    ROUND_READ,
    ROUND_MORE,             // only of open_next_segment(), as the next one
    ROUND_DAMAGED
} read_round_t;

typedef enum {
    SEND_BEGIN = 0,
    SEND_WAIT_AT,           // the keeper has to say where the replica is
    SEND_LOCATE,
    SEND_SKIP,              // to the round that the keeper has
    SEND_BASE_WAIT,         // the journal has no base yet
    SEND_BASE_LIST,
    SEND_BASE,
    SEND_NEXT,
    SEND_DATA,
    SEND_LIST,
    SEND_WAIT_ACK,
    SEND_FAILED
} send_state_t;

struct tr2_replica_sender_s {
    hgobj gobj;
    char journal[PATH_MAX];
    char name[NAME_MAX + 1];
    json_int_t window;
    json_int_t round_bytes;

    send_state_t state;
    json_int_t try_number;
    json_t *jn_manifest;    // of the store, with the fields of the one of a copy
    int store;              // its directory, open. -1: not yet
    BOOL lost;              // the journal does not go on: begin again
    int journal_err;        // errno: a file of it is there, and it cannot be read
    json_int_t lost_epoch;  // the journal does not go on from it, 0: none
    json_int_t damaged_epoch;   // of the journal, 0: none. No round after its damage can be read

    /*
     *  Where the keeper is
     */
    json_int_t at_epoch;    // 0: it has nothing
    json_int_t at_round;
    json_int_t stored_epoch;    // its last instant
    json_int_t stored_round;
    json_int_t stored_t;
    json_int_t until_epoch; // the next round reaches this one, or later: the replica is not one instant until then
    json_int_t until_round;

    /*
     *  The journal, read until here
     */
    json_int_t epoch;
    json_int_t round;
    json_int_t t;
    json_int_t last_t;      // of the last round that was read, also after a begin
    int segment;
    FILE *file;
    json_t *known;          // the lines {"file", "ino", "born"} of the segment
    char *line;             // gbmem, JOURNAL_LINE_SIZE
    json_int_t skip_round;
    send_state_t after_skip;

    changes_t *next;        // what was read and not sent
    changes_t *going;       // what is being sent

    /*
     *  The base
     */
    tr2_outgoing_t *out;
    BOOL acks_base;         // the keeper says what it took of a base. Up to 7.44.5 it did not
    BOOL base_whole;        // the keeper has all its files
    BOOL base_first;        // the round that goes is the first one after a base
    uint64_t t_catch_up;

    /*
     *  The stream
     */
    json_int_t sent;
    json_int_t taken;       // by the keeper
    sha256_ctx_t hash;
    void *iter;             // of the files, or the directories
    size_t name_idx;
    int part;               // LIST: 0 the names, 1 the directories, 2 the files
    char *text;             // the line of the list that goes, gbmem. It ends in a new line, and not in a null
    size_t text_len;
    size_t text_pos;
    json_int_t list;        // where it begins
    int fd;                 // the file in hand, -1: none
    int range;              // DATA: which one goes. The last one is what grew
    json_int_t offset;      // in the file
    BOOL was_cut;           // the file in hand, while it was read
    uint64_t t_missing;
    BOOL even;              // the keeper has everything, and it was said
    uint64_t t_slice;       // msectimer: the call ends
    BOOL more;              // the slice ended, and not the work
    json_int_t files_left;

    tr2_answering_t *answering;     // what a check asks for
    uint64_t t_answering;           // msectimer

    BOOL is_promoted;
    char why[TR2_SHIP_WHY_SIZE];
};




                    /***************************
                     *      Tools
                     ***************************/




PRIVATE tr2_ship_t sender_failed(tr2_replica_sender_t *sender, const char *msg, const char *path, int err)
{
    sender->state = SEND_FAILED;
    tr2_say_why(sender->why, "%s: '%s'%s%s", msg, path, err? ": ": "", err? strerror(err): "");
    return TR2_SHIP_FAILED;
}

PRIVATE int compare_places(json_int_t epoch1, json_int_t round1, json_int_t epoch2, json_int_t round2)
{
    if(epoch1 != epoch2) {
        return epoch1 < epoch2? -1: 1;
    }
    return round1 < round2? -1: round1 > round2? 1: 0;
}




                    /***************************
                     *      The rounds joined
                     ***************************/




PRIVATE void free_change(change_t *change)
{
    if(change) {
        GBMEM_FREE(change->rewrites)
        GBMEM_FREE(change)
    }
}

PRIVATE change_t *change_of(json_t *jn_pointer)
{
    return (change_t *)(size_t)json_integer_value(jn_pointer);
}

PRIVATE void free_changes(changes_t *changes)
{
    if(!changes) {
        return;
    }
    const char *path; json_t *jn_pointer;
    json_object_foreach(changes->files, path, jn_pointer) {
        free_change(change_of(jn_pointer));
    }
    JSON_DECREF(changes->names)
    JSON_DECREF(changes->named)
    JSON_DECREF(changes->dirs)
    JSON_DECREF(changes->files)
    JSON_DECREF(changes->parents)
    GBMEM_FREE(changes)
}

PRIVATE changes_t *new_changes(json_int_t epoch, json_int_t round, json_int_t t)
{
    changes_t *changes = GBMEM_MALLOC(sizeof(changes_t));
    if(changes) {
        changes->from_epoch = changes->epoch = epoch;
        changes->from_round = changes->round = round;
        changes->t = t;
        changes->names = json_array();
        changes->named = json_object();
        changes->dirs = json_object();
        changes->files = json_object();
        changes->parents = json_object();
    }
    return changes;     // Error already logged
}

PRIVATE json_int_t bytes_of(const change_t *change)
{
    json_int_t bytes = change->to - change->from;
    for(int i = 0; change->rewrites && i < change->rewrites->n; i++) {
        bytes += change->rewrites->range[i].size;
    }
    return bytes;
}

/***************************************************************************
 *  The directories over a path: with one of them there, the ones over it are too
 ***************************************************************************/
PRIVATE void add_parents(changes_t *changes, const char *path)
{
    char dir[PATH_MAX];
    char *slash;
    snprintf(dir, sizeof(dir), "%s", path);
    while((slash = strrchr(dir, '/'))) {
        *slash = 0;
        json_t *jn_names = json_object_get(changes->parents, dir);
        BOOL is_there = jn_names? TRUE: FALSE;
        if(!is_there) {
            jn_names = json_object();
            json_object_set_new(changes->parents, dir, jn_names);
        }
        json_object_set_new(jn_names, slash + 1, json_true());
        if(is_there) {
            return;
        }
    }
}

/***************************************************************************
 *  `path` (PATH_MAX) is with /`name` at its end until it is cut there again. FALSE: it has no room
 ***************************************************************************/
PRIVATE BOOL go_down(char *path, size_t len, const char *name)
{
    if(snprintf(path + len, PATH_MAX - len, "/%s", name) >= (int)(PATH_MAX - len)) {
        path[len] = 0;
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  A path went away, with all that it had. `path` has room for PATH_MAX, and is the same
 *  at the end
 ***************************************************************************/
PRIVATE void drop_path(changes_t *changes, char *path)
{
    change_t *change = change_of(json_object_get(changes->files, path));
    if(change) {
        changes->bytes -= bytes_of(change);
        free_change(change);
        json_object_del(changes->files, path);
    }
    json_object_del(changes->dirs, path);

    json_t *jn_names = json_incref(json_object_get(changes->parents, path));
    if(!jn_names) {
        return;
    }
    json_object_del(changes->parents, path);
    size_t len = strlen(path);
    const char *name; json_t *jn_value;
    json_object_foreach(jn_names, name, jn_value) {
        if(go_down(path, len, name)) {
            drop_path(changes, path);
            path[len] = 0;
        }
    }
    JSON_DECREF(jn_names)
}

/***************************************************************************
 *  What was under a name is under another one. The two paths as in drop_path(). Return 0,
 *  or -1: no memory, or a path that is too long
 ***************************************************************************/
PRIVATE int move_path(changes_t *changes, char *from, char *to)
{
    json_t *jn_dicts[] = {changes->files, changes->dirs};
    int ret = 0;
    for(size_t i = 0; i < ARRAY_SIZE(jn_dicts); i++) {
        json_t *jn_value = json_object_get(jn_dicts[i], from);
        if(jn_value) {
            if(json_object_set(jn_dicts[i], to, jn_value) < 0) {
                ret = -1;
            } else {
                json_object_del(jn_dicts[i], from);
                add_parents(changes, to);
            }
        }
    }

    json_t *jn_names = json_incref(json_object_get(changes->parents, from));
    if(!jn_names) {
        return ret;
    }
    json_object_del(changes->parents, from);
    size_t from_len = strlen(from);
    size_t to_len = strlen(to);
    const char *name; json_t *jn_value;
    json_object_foreach(jn_names, name, jn_value) {
        if(!go_down(from, from_len, name) || !go_down(to, to_len, name) || move_path(changes, from, to) < 0) {
            ret = -1;
        }
        from[from_len] = 0;
        to[to_len] = 0;
    }
    JSON_DECREF(jn_names)
    return ret;
}

/***************************************************************************
 *  ["removed", path] or ["renamed", from, to]
 ***************************************************************************/
PRIVATE int add_name(changes_t *changes, const char *path, json_t *jn_name)     // jn_name owned
{
    json_t *jn_places = json_object_get(changes->named, path);
    if(!jn_places) {
        jn_places = json_array();
        json_object_set_new(changes->named, path, jn_places);
    }
    return (json_array_append_new(jn_places, json_integer((json_int_t)json_array_size(changes->names))) < 0 ||
        json_array_append_new(changes->names, jn_name) < 0)? -1: 0;
}

/***************************************************************************
 *  [file, from, to, mtime], or with a 1 more: it is a new file
 ***************************************************************************/
PRIVATE int join_file(changes_t *changes, json_t *jn_file, json_t *jn_line)
{
    const char *path = json_string_value(json_object_get(jn_file, "file"));
    json_int_t from = json_integer_value(json_array_get(jn_line, 1));
    json_int_t to = json_integer_value(json_array_get(jn_line, 2));
    BOOL whole = json_integer_value(json_array_get(jn_line, 4))? TRUE: FALSE;
    if(!path || strlen(path) >= PATH_MAX || from < 0 || to < from) {
        return -1;
    }
    change_t *change = change_of(json_object_get(changes->files, path));
    if(change) {
        changes->bytes -= bytes_of(change);
        if(!whole && from != change->to) {
            return -1;
        }
        if(whole) {
            GBMEM_FREE(change->rewrites)
        }
    } else {
        change = GBMEM_MALLOC(sizeof(change_t));
        if(!change || json_object_set_new(changes->files, path, json_integer((json_int_t)(size_t)change)) < 0) {
            GBMEM_FREE(change)
            return -1;
        }
        add_parents(changes, path);
        change->from = from;
    }
    if(whole) {
        change->whole = TRUE;
        change->from = from;
    }
    change->to = to;
    change->mtime = json_integer_value(json_array_get(jn_line, 3));
    change->ino = json_integer_value(json_object_get(jn_file, "ino"));
    change->born = json_integer_value(json_object_get(jn_file, "born"));
    changes->bytes += bytes_of(change);
    return 0;
}

/***************************************************************************
 *  {"write", "offset", "size"}: what is over the size that the file had goes with
 *  what grew
 ***************************************************************************/
PRIVATE int join_rewrite(changes_t *changes, json_t *jn_file, json_t *jn_line)
{
    change_t *change = change_of(json_object_get(changes->files,
        json_string_value(json_object_get(jn_file, "file"))));
    json_int_t offset = json_integer_value(json_object_get(jn_line, "offset"));
    json_int_t end = offset + json_integer_value(json_object_get(jn_line, "size"));
    if(!change || offset < 0 || end < offset) {
        return -1;
    }
    if(change->whole) {
        return 0;
    }
    end = MIN(end, change->from);
    if(offset >= end) {
        return 0;
    }
    changes->bytes -= bytes_of(change);
    int ret = tr2_join_range(&change->rewrites, offset, end - offset);
    changes->bytes += bytes_of(change);
    return ret;
}

/***************************************************************************
 *  A line of a round. `changes` NULL: only the numbers of the files are learnt.
 *  Return 0, or -1: the journal is damaged
 ***************************************************************************/
PRIVATE int join_line(json_t *known, changes_t *changes, json_t *jn_line)
{
    if(json_is_array(jn_line)) {
        json_t *jn_file = json_array_get(known, (size_t)json_integer_value(json_array_get(jn_line, 0)) - 1);
        return !jn_file? -1: changes? join_file(changes, jn_file, jn_line): 0;
    }
    if(json_object_get(jn_line, "file")) {
        return json_array_append(known, jn_line);
    }
    if(!changes || json_object_get(jn_line, "round")) {
        return 0;
    }
    json_t *jn_write = json_object_get(jn_line, "write");
    if(jn_write) {
        json_t *jn_file = json_array_get(known, (size_t)json_integer_value(jn_write) - 1);
        return jn_file? join_rewrite(changes, jn_file, jn_line): -1;
    }
    const char *path = json_string_value(json_object_get(jn_line, "directory"));
    if(path) {
        add_parents(changes, path);
        return json_object_set_new(changes->dirs, path, json_true());
    }
    char from[PATH_MAX];
    char to[PATH_MAX];
    path = json_string_value(json_object_get(jn_line, "removed"));
    if(path && snprintf(from, sizeof(from), "%s", path) < (int)sizeof(from)) {
        drop_path(changes, from);
        return add_name(changes, from, json_pack("[s, s]", "removed", from));
    }
    path = json_string_value(json_object_get(jn_line, "renamed"));
    const char *new_path = json_string_value(json_object_get(jn_line, "to"));
    if(path && new_path && snprintf(from, sizeof(from), "%s", path) < (int)sizeof(from) &&
            snprintf(to, sizeof(to), "%s", new_path) < (int)sizeof(to)) {
        drop_path(changes, to);     // it has nothing of its own: what was there was removed before, and that was said
        if(move_path(changes, from, to) == 0) {
            changes->renames++;
            return add_name(changes, from, json_pack("[s, s, s]", "renamed", from, to));
        }
    }
    return -1;
}




                    /***************************
                     *      The journal
                     ***************************/




PRIVATE int epoch_path(const tr2_replica_sender_t *sender, json_int_t epoch, const char *file, char *path, size_t size)
{
    char rel[NAME_MAX];
    snprintf(rel, sizeof(rel), "%lld%s%s", (long long)epoch, file[0]? "/": "", file);
    return tr2_join_path(path, size, sender->journal, rel);
}

/***************************************************************************
 *  What is not there is one thing, and what cannot be read is another one: with that,
 *  nobody can say that the journal ended. It is looked at behind each unit of work
 ***************************************************************************/
PRIVATE void look_at_errno(tr2_replica_sender_t *sender, int err)
{
    if(err != 0 && err != ENOENT && err != ENOTDIR && !sender->journal_err) {
        sender->journal_err = err;
    }
}

/***************************************************************************
 *  The journal removes this file of an old epoch before the other ones
 ***************************************************************************/
PRIVATE BOOL is_epoch_there(tr2_replica_sender_t *sender, json_int_t epoch)
{
    char path[PATH_MAX];
    if(epoch_path(sender, epoch, JOURNAL_EPOCH, path, sizeof(path)) == 0 && access(path, F_OK) == 0) {
        return TRUE;
    }
    look_at_errno(sender, errno);
    return FALSE;
}

/***************************************************************************
 *  What an epoch says of itself, yours. NULL: nothing
 ***************************************************************************/
PRIVATE json_t *read_epoch(tr2_replica_sender_t *sender, json_int_t epoch)
{
    char path[PATH_MAX];
    if(epoch_path(sender, epoch, JOURNAL_EPOCH, path, sizeof(path)) < 0) {
        return NULL;
    }
    json_t *jn_epoch = tr2_read_json_file(path);
    look_at_errno(sender, jn_epoch? 0: errno);
    if(json_integer_value(json_object_get(jn_epoch, "epoch")) != epoch) {
        JSON_DECREF(jn_epoch)
    }
    return jn_epoch;
}

/***************************************************************************
 *  The newest epoch that says where it comes from, yours. NULL: none
 ***************************************************************************/
PRIVATE json_t *read_newest_epoch(tr2_replica_sender_t *sender)
{
    json_t *jn_epoch = NULL;
    json_t *jn_names = tr2_list_copy_names(sender->journal);
    look_at_errno(sender, errno);
    for(size_t i = json_array_size(jn_names); i > 0 && !jn_epoch; i--) {
        jn_epoch = read_epoch(sender, (json_int_t)atoll(json_string_value(json_array_get(jn_names, i - 1))));
    }
    JSON_DECREF(jn_names)
    return jn_epoch;
}

/***************************************************************************
 *  Open a segment, and read its first line: the last round before it. NULL: it is
 *  not there, or its first line is not written yet. NULL with `round` -1: its first line is
 *  whole, and it is not one
 ***************************************************************************/
PRIVATE FILE *open_segment(tr2_replica_sender_t *sender, json_int_t epoch, int segment, json_int_t *round)
{
    char path[PATH_MAX];
    char name[32];
    *round = 0;
    snprintf(name, sizeof(name), "%06d" JOURNAL_SEGMENT_EXT, segment);
    FILE *file = epoch_path(sender, epoch, name, path, sizeof(path)) < 0? NULL: fopen(path, "re");
    if(!file) {
        look_at_errno(sender, errno);
        return NULL;
    }
    json_t *jn_first = NULL;
    BOOL whole = FALSE;
    if(fgets(sender->line, JOURNAL_LINE_SIZE, file) && strchr(sender->line, '\n')) {
        whole = TRUE;
        jn_first = json_loads(sender->line, 0, NULL);
    } else if(ferror(file)) {
        look_at_errno(sender, EIO);
    }
    json_t *jn_round = json_object_get(jn_first, "round");
    BOOL good = (json_integer_value(json_object_get(jn_first, "segment")) == segment &&
        json_is_integer(jn_round))? TRUE: FALSE;
    *round = json_integer_value(jn_round);
    JSON_DECREF(jn_first)
    if(!good) {
        *round = whole? -1: 0;
        fclose(file);
        return NULL;
    }
    return file;
}

PRIVATE void close_journal(tr2_replica_sender_t *sender)
{
    if(sender->file) {
        fclose(sender->file);
        sender->file = NULL;
    }
    JSON_DECREF(sender->known)
    sender->segment = 0;
}

PRIVATE void read_from(tr2_replica_sender_t *sender, FILE *file, json_int_t epoch, int segment, json_int_t round)
{
    close_journal(sender);
    sender->file = file;
    sender->known = json_array();
    sender->epoch = epoch;
    sender->segment = segment;
    sender->round = round;
}

/***************************************************************************
 *  Open the segment that has the round after (epoch, round). The rounds before it
 *  are read to know the numbers of the files. FALSE: the journal does not have it
 ***************************************************************************/
PRIVATE BOOL open_at(tr2_replica_sender_t *sender, json_int_t epoch, json_int_t round, send_state_t after)
{
    json_int_t first = 0;
    int segment = 0;
    FILE *file = NULL;
    for(;;) {
        json_int_t next_first;
        FILE *next = open_segment(sender, epoch, segment + 1, &next_first);
        if(!next || next_first > round) {
            if(next) {
                fclose(next);
            }
            break;
        }
        if(file) {
            fclose(file);
        }
        file = next;
        first = next_first;
        segment++;
    }
    if(!file) {
        return FALSE;
    }
    read_from(sender, file, epoch, segment, first);
    sender->skip_round = round;
    sender->after_skip = after;
    sender->state = SEND_SKIP;
    return TRUE;
}

/***************************************************************************
 *  The segment ended: the next one, or the epoch that goes after this one. A round
 *  can be written while this is looked at, so the end is where the next one says.
 *  Return ROUND_READ (it is open), ROUND_MORE (read this one again: it has more rounds), ROUND_NONE,
 *  ROUND_LOST, or ROUND_DAMAGED
 ***************************************************************************/
PRIVATE read_round_t open_next_segment(tr2_replica_sender_t *sender)
{
    json_int_t first;
    FILE *file = open_segment(sender, sender->epoch, sender->segment + 1, &first);
    if(file) {
        if(first == sender->round) {
            read_from(sender, file, sender->epoch, sender->segment + 1, first);
            return ROUND_READ;
        }
        fclose(file);
        return first > sender->round? ROUND_MORE: ROUND_DAMAGED;
    }
    if(first < 0) {
        return ROUND_DAMAGED;
    }

    json_t *jn_epoch = read_newest_epoch(sender);
    json_int_t epoch = json_integer_value(json_object_get(jn_epoch, "epoch"));
    json_t *jn_after = json_object_get(jn_epoch, "after");
    json_int_t after_epoch = json_integer_value(json_object_get(jn_after, "epoch"));
    json_int_t after_round = json_integer_value(json_object_get(jn_after, "round"));
    JSON_DECREF(jn_epoch)
    if(epoch == sender->epoch || epoch == 0) {
        return ROUND_NONE;
    }
    if(after_epoch != sender->epoch || after_round < sender->round) {
        sender->lost_epoch = sender->epoch;
        return ROUND_LOST;
    }
    if(after_round > sender->round) {
        return ROUND_MORE;
    }
    file = open_segment(sender, epoch, 1, &first);
    if(!file) {
        sender->lost_epoch = sender->epoch;
        return ROUND_LOST;      // it was made before its epoch.json
    }
    read_from(sender, file, epoch, 1, 0);
    return ROUND_READ;
}

/***************************************************************************
 *  Read a round, whole or not at all, and join it to `changes` (NULL: only pass
 *  it)
 ***************************************************************************/
PRIVATE read_round_t read_round(tr2_replica_sender_t *sender, changes_t *changes)
{
    read_round_t next = ROUND_NONE;
    while(1) {      // the segment, its last rounds, the next one, the next epoch
        long begin = ftell(sender->file);
        json_t *jn_lines = json_array();
        json_t *jn_end = NULL;
        BOOL damaged = FALSE;
        while(!jn_end && !damaged && fgets(sender->line, JOURNAL_LINE_SIZE, sender->file)) {
            if(!strchr(sender->line, '\n')) {
                damaged = strlen(sender->line) == JOURNAL_LINE_SIZE - 1? TRUE: FALSE;   // no line is so long
                break;      // if not, it is being written
            }
            json_t *jn_line = json_loads(sender->line, 0, NULL);
            damaged = (!jn_line || json_array_append_new(jn_lines, jn_line) < 0)? TRUE: FALSE;
            jn_end = json_object_get(jn_line, "round");
        }
        if(jn_end && !damaged) {
            json_int_t round = json_integer_value(jn_end);
            json_int_t t = json_integer_value(json_object_get(
                json_array_get(jn_lines, json_array_size(jn_lines) - 1), "t"));
            int idx; json_t *jn_line;
            damaged = round != sender->round + 1? TRUE: FALSE;
            json_array_foreach(jn_lines, idx, jn_line) {
                if(damaged || join_line(sender->known, changes, jn_line) < 0) {
                    damaged = TRUE;
                    break;
                }
            }
            if(!damaged) {
                sender->round = round;
                sender->t = sender->last_t = t;
                if(changes) {
                    changes->epoch = sender->epoch;
                    changes->round = round;
                    changes->t = t;
                }
                JSON_DECREF(jn_lines)
                return ROUND_READ;
            }
        }
        JSON_DECREF(jn_lines)
        BOOL cannot_read = (!damaged && ferror(sender->file))? TRUE: FALSE;
        if(!damaged && !cannot_read) {
            clearerr(sender->file);
            fseek(sender->file, begin, SEEK_SET);
            read_round_t before = next;
            next = open_next_segment(sender);
            // the rounds that go before the next one are not here, the second time too
            damaged = (next == ROUND_DAMAGED || (next == ROUND_MORE && before == ROUND_MORE))? TRUE: FALSE;
            if(damaged && !is_epoch_there(sender, sender->epoch)) {
                sender->lost_epoch = sender->epoch;     // the journal removed it, it is not damaged
                next = ROUND_LOST;
                damaged = FALSE;
            }
            if(sender->journal_err) {
                return ROUND_NONE;      // what cannot be read can be the next one
            }
        }
        if(damaged) {
            gobj_log_error(sender->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_TRANGER,
                "msg",          "%s", "The journal of a store is damaged: its replica needs the base of a later one",
                "journal",      "%s", sender->journal,
                "epoch",        "%lld", (long long)sender->epoch,
                "round",        "%lld", (long long)sender->round + 1,
                NULL
            );
            sender->damaged_epoch = sender->epoch;
            return ROUND_LOST;
        }
        if(cannot_read) {
            look_at_errno(sender, EIO);
            return ROUND_NONE;
        }
        if(next == ROUND_NONE || next == ROUND_LOST) {
            return next;
        }
        if(changes && changes->epoch != sender->epoch) {
            changes->epoch = sender->epoch;
            changes->round = sender->round;
        }
    }
}




                    /***************************
                     *      The files of the store
                     ***************************/




/***************************************************************************
 *  The first one of `names`, from `first`, that is of a path or of a directory over it. The
 *  size of `names`: none
 ***************************************************************************/
PRIVATE size_t next_name(const changes_t *changes, const char *path, size_t first)
{
    char dir[PATH_MAX];
    size_t found = json_array_size(changes->names);
    snprintf(dir, sizeof(dir), "%s", path);
    while(1) {
        json_t *jn_places = json_object_get(changes->named, dir);
        size_t low = 0;
        size_t high = json_array_size(jn_places);
        while(low < high) {
            size_t middle = low + (high - low)/2;
            if((size_t)json_integer_value(json_array_get(jn_places, middle)) < first) {
                low = middle + 1;
            } else {
                high = middle;
            }
        }
        json_t *jn_place = json_array_get(jn_places, low);
        if(jn_place) {
            found = MIN(found, (size_t)json_integer_value(jn_place));
        }
        char *slash = strrchr(dir, '/');
        if(!slash) {
            return found;
        }
        *slash = 0;
    }
}

/***************************************************************************
 *  Where is now the file that was `rel` in the last round sent? FALSE: it is not
 *  there any more
 ***************************************************************************/
PRIVATE BOOL find_now(const changes_t *changes, const char *rel, char *path, size_t size)
{
    snprintf(path, size, "%s", rel);
    size_t idx = 0;
    json_t *jn_name;
    while((jn_name = json_array_get(changes->names, idx = next_name(changes, path, idx)))) {
        const char *name = json_string_value(json_array_get(jn_name, 1));
        const char *to = json_string_value(json_array_get(jn_name, 2));
        char new_path[PATH_MAX];
        if(!to || snprintf(new_path, sizeof(new_path), "%s%s", to, path + strlen(name)) >= (int)sizeof(new_path)) {
            return FALSE;
        }
        snprintf(path, size, "%s", new_path);
        idx++;
    }
    const change_t *change = change_of(json_object_get(changes->files, path));
    return (change && change->whole)? FALSE: TRUE;
}

/***************************************************************************
 *  See tr2_ship_base.h
 ***************************************************************************/
PRIVATE tr2_file_t open_store_file(
    void *user_data,
    const char *rel,
    json_int_t ino,
    json_int_t born,
    json_int_t size,
    int *pfd
)
{
    tr2_replica_sender_t *sender = user_data;
    char path[PATH_MAX];
    char tried[PATH_MAX] = "";
    if(!find_now(sender->next, rel, path, sizeof(path))) {
        path[0] = 0;
    }
    for(;;) {
        struct stat st;
        struct statx stx;
        if(!path[0]) {
            sender->t_missing = 0;
            sender->until_epoch = sender->next->epoch;
            sender->until_round = sender->next->round;
            return TR2_FILE_GONE;
        }
        if(strcmp(path, tried) != 0) {
            int fd = tr2_open_inside(sender->store, path, &st);
            if(fd < 0 && errno != ENOENT && errno != ENOTDIR && errno != ELOOP) {
                sender_failed(sender, "a file of the store cannot be opened", path, errno);
                return TR2_FILE_FAILED;
            }
            if(fd >= 0 && statx(fd, "", AT_EMPTY_PATH, STATX_BASIC_STATS|STATX_BTIME, &stx) == 0 &&
                    S_ISREG(stx.stx_mode) && (json_int_t)stx.stx_ino == ino && (json_int_t)stx.stx_size >= size &&
                    born == ((stx.stx_mask & STATX_BTIME)?
                        (json_int_t)stx.stx_btime.tv_sec*1000000000 + (json_int_t)stx.stx_btime.tv_nsec: 0)) {
                sender->t_missing = 0;
                *pfd = fd;
                return TR2_FILE_OPEN;
            }
            if(fd >= 0) {
                close(fd);
            }
            snprintf(tried, sizeof(tried), "%s", path);
        }
        read_round_t ret = read_round(sender, sender->next);
        if(ret == ROUND_LOST) {
            sender->lost = TRUE;
            return TR2_FILE_WAIT;
        }
        if(ret == ROUND_NONE) {
            if(!sender->t_missing) {
                sender->t_missing = start_msectimer(MISSING_MS);
            } else if(test_msectimer(sender->t_missing)) {
                sender_failed(sender, "a file of the store is not the one of its journal, and no later round says why", rel, 0);
                return TR2_FILE_FAILED;
            }
            return TR2_FILE_WAIT;
        }
        if(!find_now(sender->next, rel, path, sizeof(path))) {
            path[0] = 0;
        } else if(test_msectimer(sender->t_slice)) {
            sender->more = TRUE;
            return TR2_FILE_WAIT;
        }
    }
}




                    /***************************
                     *      The states
                     ***************************/




PRIVATE void forget_link(tr2_replica_sender_t *sender)
{
    if(sender->fd >= 0) {
        close(sender->fd);
        sender->fd = -1;
    }
    tr2_close_outgoing(sender->out);
    sender->out = NULL;
    tr2_close_answering(sender->answering);
    sender->answering = NULL;
    free_changes(sender->next);
    sender->next = NULL;
    free_changes(sender->going);
    sender->going = NULL;
    GBMEM_FREE(sender->text)
    sender->iter = NULL;
    sender->base_whole = FALSE;
    sender->base_first = FALSE;
    sender->was_cut = FALSE;
    sender->t_missing = 0;
    sender->even = FALSE;
    sender->files_left = 0;
    sender->lost = FALSE;
}

/***************************************************************************
 *  No more bytes go until the keeper says that it took some. One of an SDK up
 *  to 7.44.5 does not say it of a base
 ***************************************************************************/
PRIVATE BOOL is_window_full(const tr2_replica_sender_t *sender)
{
    if(sender->state == SEND_BASE && !sender->acks_base) {
        return FALSE;
    }
    return sender->sent - sender->taken >= sender->window? TRUE: FALSE;
}

/***************************************************************************
 *  The journal does not go on from where it was read: its store began another one
 ***************************************************************************/
PRIVATE tr2_ship_t begin_again(tr2_replica_sender_t *sender)
{
    if(sender->damaged_epoch > 0) {
        json_t *jn_epoch = read_newest_epoch(sender);
        BOOL is_newest = json_integer_value(json_object_get(jn_epoch, "epoch")) == sender->damaged_epoch? TRUE: FALSE;
        JSON_DECREF(jn_epoch)
        if(is_newest) {
            return sender_failed(sender, "the journal of the store is damaged, and there is no later one", sender->journal, 0);
        }
    }
    forget_link(sender);
    close_journal(sender);
    sender->state = SEND_BEGIN;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  The first frame: which store is it?
 ***************************************************************************/
PRIVATE tr2_ship_t send_begin(tr2_replica_sender_t *sender, json_t **pjn_frame)
{
    json_t *jn_epoch = read_newest_epoch(sender);
    const char *store = json_string_value(json_object_get(jn_epoch, "directory"));
    const char *database = json_string_value(json_object_get(jn_epoch, "database"));
    if(!store) {
        JSON_DECREF(jn_epoch)
        return TR2_SHIP_IDLE;       // no journal yet
    }
    if(sender->store >= 0) {
        close(sender->store);
    }
    sender->store = open(store, O_PATH|O_DIRECTORY|O_CLOEXEC);
    if(sender->store < 0) {
        tr2_ship_t ret = sender_failed(sender, "the store of the journal cannot be opened", store, errno);
        JSON_DECREF(jn_epoch)
        return ret;
    }
    char epoch_id[32];
    snprintf(epoch_id, sizeof(epoch_id), "%lld", (long long)json_integer_value(json_object_get(jn_epoch, "epoch")));
    if(empty_string(database)) {
        const char *slash = strrchr(store, '/');
        database = slash? slash + 1: store;     // a store given by its path alone
    }
    if(!sender->name[0]) {
        snprintf(sender->name, sizeof(sender->name), "%s", database);
    }
    JSON_DECREF(sender->jn_manifest)
    sender->jn_manifest = json_pack("{s:s, s:s, s:s, s:I, s:s, s:O, s:O, s:O, s:I, s:I}",
        "kind", "store",
        "database", database,
        "copy_id", epoch_id,
        "t", json_integer_value(json_object_get(jn_epoch, "epoch")),
        "directory", store,
        "encrypted", json_object_get(jn_epoch, "encrypted"),
        "min_read_version", json_object_get(jn_epoch, "min_read_version"),
        "sdk", json_object_get(jn_epoch, "sdk"),
        "files", json_integer_value(json_object_get(jn_epoch, "files")),
        "bytes", json_integer_value(json_object_get(jn_epoch, "bytes"))
    );
    JSON_DECREF(jn_epoch)
    if(!sender->jn_manifest) {
        return sender_failed(sender, "its epoch.json is not good", sender->journal, 0);
    }
    sender->try_number++;
    *pjn_frame = json_pack("{s:s, s:O}", "cmd", "replica-begin", "manifest", sender->jn_manifest);
    sender->state = SEND_WAIT_AT;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  Does the journal go on from the round that the keeper has? The epoch before the
 *  newest one stays in the journal, so a keeper that is even with it goes on
 ***************************************************************************/
PRIVATE tr2_ship_t locate(tr2_replica_sender_t *sender)
{
    json_t *jn_epoch = read_newest_epoch(sender);
    json_t *jn_after = json_object_get(jn_epoch, "after");
    // with no end of its own, the store can have now other bytes than the ones of its last rounds
    BOOL goes_on = (json_integer_value(json_object_get(jn_epoch, "epoch")) == sender->at_epoch || (
        json_integer_value(json_object_get(jn_after, "epoch")) == sender->at_epoch &&
        json_integer_value(json_object_get(jn_after, "round")) >= sender->at_round))? TRUE: FALSE;
    JSON_DECREF(jn_epoch)
    if(goes_on && sender->at_epoch > MAX(sender->damaged_epoch, sender->lost_epoch) &&
            open_at(sender, sender->at_epoch, sender->at_round, SEND_NEXT)) {
        return TR2_SHIP_BUSY;
    }
    sender->state = SEND_BASE_WAIT;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  Pass the rounds that the keeper has
 ***************************************************************************/
PRIVATE tr2_ship_t skip_round(tr2_replica_sender_t *sender)
{
    BOOL is_base = sender->after_skip == SEND_BASE_LIST? TRUE: FALSE;
    json_int_t epoch = sender->epoch;
    if(sender->round < sender->skip_round) {
        read_round_t ret = read_round(sender, NULL);
        if(ret == ROUND_READ && sender->epoch == epoch) {
            return TR2_SHIP_BUSY;
        }
        if(is_base && ret == ROUND_NONE) {
            return sender_failed(sender, "the journal has not the round of its base", sender->journal, 0);
        }
        if(is_base || sender->damaged_epoch >= epoch) {
            return begin_again(sender);
        }
        sender->state = SEND_BASE_WAIT;     // the keeper has a round that this journal has not
        return TR2_SHIP_BUSY;
    }
    free_changes(sender->next);
    sender->next = new_changes(epoch, sender->round, sender->t);
    if(!sender->next) {
        return sender_failed(sender, "no memory", sender->journal, 0);
    }
    if(!is_base) {
        sender->next->from_epoch = sender->at_epoch;    // the one before this epoch, or the same
        sender->next->from_round = sender->at_round;
    }
    sender->state = sender->after_skip;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  The base of the newest epoch, when it is whole
 ***************************************************************************/
PRIVATE tr2_ship_t open_base(tr2_replica_sender_t *sender)
{
    char path[PATH_MAX];
    json_t *jn_epoch = read_newest_epoch(sender);
    json_t *jn_walk_round = json_object_get(jn_epoch, "walk_round");
    json_int_t epoch = json_integer_value(json_object_get(jn_epoch, "epoch"));
    json_int_t walk_round = json_integer_value(jn_walk_round);
    if(!json_is_integer(jn_walk_round)) {
        JSON_DECREF(jn_epoch)
        return TR2_SHIP_IDLE;       // its walk goes on
    }
    char epoch_id[32];
    snprintf(epoch_id, sizeof(epoch_id), "%lld", (long long)epoch);
    json_t *jn_manifest = json_copy(sender->jn_manifest);
    json_object_set_new(jn_manifest, "copy_id", json_string(epoch_id));
    json_object_set_new(jn_manifest, "t", json_integer(epoch));
    json_object_set(jn_manifest, "files", json_object_get(jn_epoch, "files"));
    json_object_set(jn_manifest, "bytes", json_object_get(jn_epoch, "bytes"));
    JSON_DECREF(jn_epoch)

    tr2_close_outgoing(sender->out);
    sender->out = epoch_path(sender, epoch, "", path, sizeof(path)) < 0? NULL:
        tr2_open_outgoing_base(sender->gobj, path, sender->name, json_incref(jn_manifest), open_store_file, sender);
    JSON_DECREF(jn_manifest)
    sender->t = epoch*1000;
    if(!sender->out || !open_at(sender, epoch, walk_round, SEND_BASE_LIST)) {
        return sender_failed(sender, "the base of the journal cannot be read", sender->journal, 0);
    }
    sender->base_whole = FALSE;
    sender->t_catch_up = 0;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  The files that the keeper asks for. It asks for a whole file, of any size: what is on
 *  its way does not pass the window. The journal is read meanwhile: it does not
 *  keep more than two epochs
 ***************************************************************************/
PRIVATE tr2_ship_t send_base(
    tr2_replica_sender_t *sender,
    char *bf,
    size_t bfsize,
    size_t *size,
    int max_ms,
    json_t **pjn_frame
)
{
    if(sender->base_whole) {
        tr2_close_outgoing(sender->out);
        sender->out = NULL;
        sender->base_first = TRUE;
        sender->state = SEND_NEXT;
        return TR2_SHIP_BUSY;
    }
    if(!sender->t_catch_up || test_msectimer(sender->t_catch_up)) {
        read_round_t ret = read_round(sender, sender->next);
        if(ret == ROUND_LOST) {
            return begin_again(sender);
        }
        sender->t_catch_up = ret == ROUND_READ? 0: start_msectimer(CATCH_UP_MS);
    }
    tr2_chunk_t chunk;
    tr2_ship_t ret = TR2_SHIP_IDLE;
    if(!is_window_full(sender)) {
        ret = tr2_outgoing_read(sender->out, bf, bfsize, max_ms, &chunk);
    }
    if(sender->lost) {
        return begin_again(sender);
    }
    if(ret == TR2_SHIP_CHUNK) {
        *pjn_frame = json_pack("{s:s, s:I, s:I}",
            "cmd", "replica-data",
            "line", chunk.line,
            "offset", chunk.offset
        );
        if(chunk.gone) {
            json_object_set_new(*pjn_frame, "gone", json_true());
        } else if(chunk.last) {
            json_object_set_new(*pjn_frame, "sha256", json_string(chunk.sha256));
        }
        *size = chunk.size;
        sender->sent += (json_int_t)chunk.size;
        return TR2_SHIP_BUSY;
    }
    if(ret == TR2_SHIP_FAILED && sender->state != SEND_FAILED) {
        return sender_failed(sender, "the base cannot be sent", tr2_outgoing_why(sender->out), 0);
    }
    return ret == TR2_SHIP_IDLE && (!sender->t_catch_up || sender->more)? TR2_SHIP_BUSY: ret;
}

/***************************************************************************
 *  Join the rounds that wait, and begin to send them
 ***************************************************************************/
PRIVATE tr2_ship_t send_next(tr2_replica_sender_t *sender, json_t **pjn_frame)
{
    changes_t *next = sender->next;
    BOOL has_to = (sender->base_first ||
        compare_places(next->epoch, next->round, sender->until_epoch, sender->until_round) < 0)? TRUE: FALSE;
    if(has_to || next->bytes < sender->round_bytes) {
        read_round_t ret = read_round(sender, next);
        if(ret == ROUND_LOST) {
            return begin_again(sender);
        }
        if(ret == ROUND_READ) {
            return TR2_SHIP_BUSY;
        }
        if(has_to && !sender->base_first) {
            return TR2_SHIP_IDLE;
        }
    }
    if(!sender->base_first && compare_places(next->epoch, next->round, next->from_epoch, next->from_round) == 0) {
        if(sender->even) {
            return TR2_SHIP_IDLE;
        }
        sender->even = TRUE;
        *pjn_frame = json_pack("{s:s}", "cmd", "replica-even");
        return TR2_SHIP_BUSY;
    }

    free_changes(sender->going);
    sender->going = next;
    sender->next = new_changes(next->epoch, next->round, next->t);
    if(!sender->next) {
        return sender_failed(sender, "no memory", sender->journal, 0);
    }
    sender->until_epoch = 0;
    sender->until_round = 0;
    sender->sent = 0;
    sender->taken = 0;
    sha256_init(&sender->hash);
    sender->files_left = (json_int_t)json_object_size(next->files);
    sender->iter = json_object_iter(next->files);
    sender->even = FALSE;
    sender->state = SEND_DATA;
    *pjn_frame = json_pack("{s:s, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:i, s:b}",
        "cmd", "replica-round",
        "from_epoch", next->from_epoch,
        "from_round", next->from_round,
        "epoch", next->epoch,
        "round", next->round,
        "t", next->t,
        "files", sender->files_left,
        "bytes", next->bytes,
        "renames", next->renames,
        "base", sender->base_first
    );
    /*
     *  The store can begin to encrypt or to compress with the link open
     */
    json_t *jn_epoch = read_epoch(sender, next->epoch);
    json_t *jn_encrypted = json_object_get(jn_epoch, "encrypted");
    json_t *jn_min_read_version = json_object_get(jn_epoch, "min_read_version");
    if(jn_encrypted && jn_min_read_version) {
        json_object_set(*pjn_frame, "encrypted", jn_encrypted);
        json_object_set(*pjn_frame, "min_read_version", jn_min_read_version);
    }
    JSON_DECREF(jn_epoch)
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  Read bytes of the file in hand: first its ranges, and then what grew. Return the
 *  bytes, 0: the file ended here, or -1 with errno. `over`: all of it was read
 ***************************************************************************/
PRIVATE ssize_t read_change(tr2_replica_sender_t *sender, const change_t *change, char *bf, size_t bfsize, BOOL *over)
{
    int n_ranges = change->rewrites? change->rewrites->n: 0;
    json_int_t end = 0;
    *over = FALSE;
    while(1) {
        end = sender->range < n_ranges?
            change->rewrites->range[sender->range].offset + change->rewrites->range[sender->range].size: change->to;
        if(sender->offset < end) {
            break;
        }
        if(sender->range >= n_ranges) {
            *over = TRUE;
            return 0;
        }
        sender->range++;
        sender->offset = sender->range < n_ranges? change->rewrites->range[sender->range].offset: change->from;
    }
    ssize_t got;
    do {
        got = pread(sender->fd, bf, (size_t)MIN((json_int_t)bfsize, end - sender->offset), (off_t)sender->offset);
    } while(got < 0 && errno == EINTR);
    if(got > 0) {
        sender->offset += got;
    }
    return got;
}

PRIVATE json_t *bytes_frame(tr2_replica_sender_t *sender, const char *bf, size_t size)
{
    json_t *jn_frame = json_pack("{s:s, s:I}", "cmd", "replica-bytes", "offset", sender->sent);
    sha256_update(&sender->hash, bf, size);
    sender->sent += (json_int_t)size;
    return jn_frame;
}

/***************************************************************************
 *  A frame with bytes of the files, one after another
 ***************************************************************************/
PRIVATE tr2_ship_t send_data(tr2_replica_sender_t *sender, char *bf, size_t bfsize, size_t *size, json_t **pjn_frame)
{
    size_t used = 0;
    BOOL wait = FALSE;
    if(is_window_full(sender)) {
        return TR2_SHIP_IDLE;
    }
    while(used < bfsize && sender->iter && !wait) {
        const char *path = json_object_iter_key(sender->iter);
        change_t *change = change_of(json_object_iter_value(sender->iter));
        BOOL over = bytes_of(change) == 0? TRUE: FALSE;     // only its time, or an empty file
        if(sender->fd < 0) {
            change->data = sender->sent + (json_int_t)used;
            tr2_file_t ret = over? TR2_FILE_OPEN:
                open_store_file(sender, path, change->ino, change->born,
                    sender->was_cut? LLONG_MAX: change->to, &sender->fd);
            if(ret == TR2_FILE_FAILED) {
                return TR2_SHIP_FAILED;
            }
            if(ret == TR2_FILE_WAIT) {
                wait = TRUE;
                continue;
            }
            if(ret == TR2_FILE_GONE) {
                change->data = -1;
                sender->was_cut = FALSE;
                over = TRUE;
            }
            sender->range = 0;
            sender->offset = change->rewrites? change->rewrites->range[0].offset: change->from;
        }
        if(!over) {
            ssize_t got = read_change(sender, change, bf + used, bfsize - used, &over);
            if(got < 0) {
                return sender_failed(sender, "a file of the store cannot be read", path, errno);
            }
            if(got == 0 && !over) {
                close(sender->fd);      // it was cut now. What went of it is of no file
                sender->fd = -1;
                sender->was_cut = TRUE;
                continue;
            }
            used += (size_t)got;
        }
        if(over) {
            if(sender->fd >= 0) {
                close(sender->fd);
                sender->fd = -1;
            }
            sender->files_left--;
            sender->iter = json_object_iter_next(sender->going->files, sender->iter);
        }
        if(test_msectimer(sender->t_slice)) {
            break;      // thousands of files can be gone, with not one byte to send
        }
    }
    if(sender->lost) {
        return begin_again(sender);
    }
    if(!sender->iter && sender->state == SEND_DATA) {
        sender->state = SEND_LIST;
        sender->list = sender->sent + (json_int_t)used;
        sender->name_idx = 0;
        sender->part = 0;
    }
    if(used > 0) {
        *size = used;
        *pjn_frame = bytes_frame(sender, bf, used);
        return TR2_SHIP_BUSY;
    }
    return wait && !sender->more? TR2_SHIP_IDLE: TR2_SHIP_BUSY;
}

/***************************************************************************
 *  The next line of the list, yours. NULL: it ended
 ***************************************************************************/
PRIVATE json_t *next_list_line(tr2_replica_sender_t *sender)
{
    changes_t *going = sender->going;
    if(sender->part == 0) {
        json_t *jn_name = json_array_get(going->names, sender->name_idx);
        if(jn_name) {
            sender->name_idx++;
            return json_incref(jn_name);
        }
        sender->part = 1;
        sender->iter = json_object_iter(going->dirs);
    }
    if(sender->part == 1) {
        if(sender->iter) {
            json_t *jn_line = json_pack("[s, s]", "directory", json_object_iter_key(sender->iter));
            sender->iter = json_object_iter_next(going->dirs, sender->iter);
            return jn_line;
        }
        sender->part = 2;
        sender->iter = json_object_iter(going->files);
    }
    while(sender->iter) {
        const char *path = json_object_iter_key(sender->iter);
        const change_t *change = change_of(json_object_iter_value(sender->iter));
        sender->iter = json_object_iter_next(going->files, sender->iter);
        if(change->data < 0) {
            continue;
        }
        json_t *jn_ranges = json_array();
        for(int i = 0; change->rewrites && i < change->rewrites->n; i++) {
            json_array_append_new(jn_ranges, json_pack("[I, I]",
                change->rewrites->range[i].offset, change->rewrites->range[i].size));
        }
        return json_pack("[s, s, I, I, I, i, I, o]", "file", path, change->from, change->to, change->mtime,
            change->whole? 1: 0, change->data, jn_ranges
        );
    }
    return NULL;
}

/***************************************************************************
 *  The list goes behind the bytes, and the last frame says that the round is whole
 ***************************************************************************/
PRIVATE tr2_ship_t send_list(tr2_replica_sender_t *sender, char *bf, size_t bfsize, size_t *size, json_t **pjn_frame)
{
    size_t used = 0;
    if(is_window_full(sender)) {
        return TR2_SHIP_IDLE;
    }
    while(used < bfsize) {
        if(!sender->text) {
            json_t *jn_line = next_list_line(sender);
            if(!jn_line) {
                break;
            }
            sender->text = json_dumps(jn_line, JSON_COMPACT);
            sender->text_pos = 0;
            JSON_DECREF(jn_line)
            if(!sender->text) {
                return sender_failed(sender, "no memory for the list of a round", sender->journal, 0);
            }
            sender->text_len = strlen(sender->text) + 1;
            sender->text[sender->text_len - 1] = '\n';
        }
        size_t len = MIN(sender->text_len - sender->text_pos, bfsize - used);
        memcpy(bf + used, sender->text + sender->text_pos, len);
        used += len;
        sender->text_pos += len;
        if(sender->text_pos == sender->text_len) {
            GBMEM_FREE(sender->text)
        }
    }
    *size = used;
    *pjn_frame = bytes_frame(sender, bf, used);
    if(used == bfsize) {
        return TR2_SHIP_BUSY;
    }

    char hex[SHA256_HEX_LEN + 1];
    sha256_final_hex(&sender->hash, hex, sizeof(hex));
    read_round_t ret = read_round(sender, sender->next);
    sender->even = (ret == ROUND_NONE &&        // nor one read before, when a file was not there
        compare_places(sender->next->epoch, sender->next->round, sender->going->epoch, sender->going->round) == 0)? TRUE: FALSE;
    sender->lost = ret == ROUND_LOST? TRUE: FALSE;
    json_object_set_new(*pjn_frame, "end", json_pack("{s:I, s:I, s:s, s:[I, I], s:b}",
        "size", sender->sent,
        "list", sender->list,
        "sha256", hex,
        "until", sender->until_epoch, sender->until_round,
        "even", sender->even
    ));
    sender->state = SEND_WAIT_ACK;
    return TR2_SHIP_BUSY;
}

PRIVATE tr2_ship_t sender_unit(
    tr2_replica_sender_t *sender,
    char *bf,
    size_t bfsize,
    size_t *size,
    int max_ms,
    json_t **pjn_frame
)
{
    tr2_ship_t ret;
    switch(sender->state) {
        case SEND_BEGIN:
            return send_begin(sender, pjn_frame);
        case SEND_WAIT_AT:
        case SEND_WAIT_ACK:
            return TR2_SHIP_IDLE;
        case SEND_LOCATE:
            return locate(sender);
        case SEND_SKIP:
            return skip_round(sender);
        case SEND_BASE_WAIT:
            return open_base(sender);
        case SEND_BASE_LIST:
            ret = tr2_outgoing_step(sender->out, max_ms);
            if(ret == TR2_SHIP_IDLE) {
                *pjn_frame = tr2_outgoing_begin(sender->out);
                json_object_set_new(*pjn_frame, "cmd", json_string("replica-base"));
                json_object_set_new(*pjn_frame, "epoch", json_integer(sender->epoch));
                json_object_set_new(*pjn_frame, "round", json_integer(sender->round));
                sender->sent = 0;
                sender->taken = 0;
                sender->state = SEND_BASE;
                return TR2_SHIP_BUSY;
            }
            return ret == TR2_SHIP_BUSY? ret:
                sender_failed(sender, "the base cannot be sent", tr2_outgoing_why(sender->out), 0);
        case SEND_BASE:
            return send_base(sender, bf, bfsize, size, max_ms, pjn_frame);
        case SEND_NEXT:
            return sender->lost? begin_again(sender): send_next(sender, pjn_frame);
        case SEND_DATA:
            return send_data(sender, bf, bfsize, size, pjn_frame);
        case SEND_LIST:
            return send_list(sender, bf, bfsize, size, pjn_frame);
        case SEND_FAILED:
            break;
    }
    return TR2_SHIP_FAILED;
}




                    /***************************
                     *      Public calls
                     ***************************/




/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_replica_sender_t *tr2_open_replica_sender(hgobj gobj, const tr2_replica_sender_cfg_t *cfg)
{
    if(empty_string(cfg->journal) || cfg->journal[0] != '/' || strlen(cfg->journal) >= PATH_MAX ||
            (!empty_string(cfg->name) && !tr2_is_plain_name(cfg->name))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot send the replica of a store, its journal is not an absolute path, or its name is not good",
            "journal",      "%s", cfg->journal? cfg->journal: "",
            "name",         "%s", cfg->name? cfg->name: "",
            NULL
        );
        return NULL;
    }
    tr2_replica_sender_t *sender = GBMEM_MALLOC(sizeof(tr2_replica_sender_t));
    if(!sender) {
        return NULL;    // Error already logged
    }
    sender->gobj = gobj;
    sender->store = -1;
    sender->fd = -1;
    snprintf(sender->journal, sizeof(sender->journal), "%s", cfg->journal);
    snprintf(sender->name, sizeof(sender->name), "%s", cfg->name? cfg->name: "");
    sender->window = MAX(cfg->window, 2*REPLICA_ACK_BYTES);
    sender->round_bytes = cfg->round_bytes > 0? cfg->round_bytes: 1;
    sender->try_number = cfg->last_try;
    sender->line = GBMEM_MALLOC(JOURNAL_LINE_SIZE);
    if(!sender->line) {
        GBMEM_FREE(sender)
        return NULL;    // Error already logged
    }
    return sender;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tr2_close_replica_sender(tr2_replica_sender_t *sender)
{
    if(!sender) {
        return;
    }
    forget_link(sender);
    close_journal(sender);
    if(sender->store >= 0) {
        close(sender->store);
    }
    JSON_DECREF(sender->jn_manifest)
    GBMEM_FREE(sender->line)
    GBMEM_FREE(sender)
}

/***************************************************************************
 *  What a check of the keeper asks for, when there is nothing else to do. The
 *  answer has the last round of the journal, so all of them were read
 ***************************************************************************/
PRIVATE json_t *answer_check(tr2_replica_sender_t *sender, int max_ms)
{
    if(!sender->answering || sender->state != SEND_NEXT || (sender->t_answering && !test_msectimer(sender->t_answering))) {
        return NULL;
    }
    if(tr2_answering_step(sender->answering, max_ms) == TR2_SHIP_BUSY) {
        sender->t_answering = start_msectimer(ANSWER_REST_MS);
        return NULL;
    }
    json_t *jn_frame = tr2_answering_frame(sender->answering);
    json_object_set_new(jn_frame, "epoch", json_integer(sender->epoch));
    json_object_set_new(jn_frame, "round", json_integer(sender->round));
    json_object_set_new(jn_frame, "replica", json_string(sender->name));
    json_object_set_new(jn_frame, "try", json_integer(sender->try_number));
    tr2_close_answering(sender->answering);
    sender->answering = NULL;
    return jn_frame;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_replica_sender_frame(
    tr2_replica_sender_t *sender,
    char *bf,
    size_t bfsize,
    size_t *size,
    int max_ms,
    tr2_ship_t *state
)
{
    sender->t_slice = start_msectimer((uint64_t)max_ms);
    while(1) {
        json_t *jn_frame = NULL;
        *size = 0;
        *state = TR2_SHIP_IDLE;
        sender->more = FALSE;
        tr2_ship_t ret = sender_unit(sender, bf, bfsize, size, max_ms, &jn_frame);
        if(sender->journal_err && sender->state != SEND_FAILED) {
            JSON_DECREF(jn_frame)   // it can say that the keeper has everything
            *size = 0;
            ret = sender_failed(sender, "the journal of the store cannot be read", sender->journal, sender->journal_err);
        }
        if(jn_frame) {
            json_object_set_new(jn_frame, "replica", json_string(sender->name));
            json_object_set_new(jn_frame, "try", json_integer(sender->try_number));
            *state = TR2_SHIP_CHUNK;
            return jn_frame;
        }
        if(ret == TR2_SHIP_IDLE) {
            jn_frame = answer_check(sender, max_ms);
            *state = jn_frame? TR2_SHIP_CHUNK: TR2_SHIP_IDLE;
            return jn_frame;
        }
        if(ret != TR2_SHIP_BUSY || test_msectimer(sender->t_slice)) {
            *state = ret;
            return NULL;
        }
    }
}

/***************************************************************************
 *  See the header. With the window full the time of a file that is missing
 *  does not count: nothing looks for it until the keeper takes something
 ***************************************************************************/
PUBLIC json_int_t tr2_replica_sender_wait_ms(tr2_replica_sender_t *sender)
{
    if(sender->state == SEND_FAILED) {
        return -1;
    }
    json_int_t now = (json_int_t)time_in_milliseconds_monotonic();
    json_int_t missing = (sender->t_missing && !is_window_full(sender))? MAX((json_int_t)sender->t_missing - now, 0): -1;
    json_int_t check = (sender->answering && sender->state == SEND_NEXT)? MAX((json_int_t)sender->t_answering - now, 0): -1;
    return (missing >= 0 && check >= 0)? MIN(missing, check): MAX(missing, check);
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_replica_sender_take(tr2_replica_sender_t *sender, json_t *kw)
{
    const char *cmd = json_string_value(json_object_get(kw, "cmd"));
    json_t *jn_epoch = json_object_get(kw, "epoch");
    json_t *jn_round = json_object_get(kw, "round");
    if(sender->state == SEND_FAILED || sender->state == SEND_BEGIN || !cmd ||
            json_integer_value(json_object_get(kw, "try")) != sender->try_number) {
        return 0;       // of a time that ended
    }

    if(strcmp(cmd, "replica-refused") == 0) {
        const char *msg = json_string_value(json_object_get(kw, "msg"));
        sender->is_promoted = json_is_true(json_object_get(kw, "promoted"))? TRUE: FALSE;
        sender_failed(sender, "its keeper refuses it", msg? msg: "", 0);
        return -1;
    }
    if(strcmp(cmd, "replica-at") == 0 && json_is_integer(jn_epoch) && json_is_integer(jn_round)) {
        json_t *jn_until = json_object_get(kw, "until");
        json_t *jn_stored = json_object_get(kw, "stored");
        forget_link(sender);
        sender->at_epoch = json_integer_value(jn_epoch);
        sender->at_round = json_integer_value(jn_round);
        sender->stored_epoch = json_integer_value(json_array_get(jn_stored, 0));
        sender->stored_round = json_integer_value(json_array_get(jn_stored, 1));
        sender->stored_t = json_integer_value(json_array_get(jn_stored, 2));
        sender->until_epoch = json_integer_value(json_array_get(jn_until, 0));
        sender->until_round = json_integer_value(json_array_get(jn_until, 1));
        sender->acks_base = json_is_true(json_object_get(kw, "acks_base"))? TRUE: FALSE;
        sender->state = SEND_LOCATE;
        return 0;
    }
    if(strcmp(cmd, "replica-want") == 0 && sender->state == SEND_BASE && tr2_outgoing_want(sender->out, kw) == 0) {
        return 0;
    }
    if(strcmp(cmd, "replica-check") == 0) {
        tr2_close_answering(sender->answering);
        sender->answering = tr2_open_answering(sender->gobj, sender->store, kw);
        sender->t_answering = 0;
        if(sender->answering) {
            return 0;
        }
        sender_failed(sender, "its keeper asks for a check that cannot be answered", cmd, 0);
        return -1;
    }
    if(strcmp(cmd, "replica-whole") == 0 && sender->state == SEND_BASE) {
        sender->base_whole = TRUE;
        return 0;
    }
    if(strcmp(cmd, "replica-ack") == 0) {
        json_t *jn_bytes = json_object_get(kw, "bytes");
        if(json_is_integer(jn_bytes)) {
            if(json_integer_value(jn_bytes) >= sender->taken) {
                sender->taken = MIN(json_integer_value(jn_bytes), sender->sent);
                return 0;
            }
            // less than it had: the window does not open again
        } else if(sender->state == SEND_WAIT_ACK && json_integer_value(jn_epoch) == sender->going->epoch &&
                json_integer_value(jn_round) == sender->going->round) {
            sender->at_epoch = sender->going->epoch;
            sender->at_round = sender->going->round;
            if(compare_places(sender->at_epoch, sender->at_round, sender->until_epoch, sender->until_round) >= 0) {
                sender->stored_epoch = sender->at_epoch;
                sender->stored_round = sender->at_round;
                sender->stored_t = sender->going->t;
            }
            free_changes(sender->going);
            sender->going = NULL;
            sender->base_first = FALSE;
            sender->state = SEND_NEXT;
            return 0;
        }
    }
    sender_failed(sender, "its keeper says something that is not for this moment", cmd, 0);
    return -1;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC const char *tr2_replica_sender_why(tr2_replica_sender_t *sender, BOOL *is_promoted)
{
    *is_promoted = sender->is_promoted;
    return sender->why;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_replica_sender_report(tr2_replica_sender_t *sender)
{
    const char *state = "following";
    if(sender->state == SEND_FAILED) {
        state = "failed";
    } else if(!sender->jn_manifest) {
        state = "no-journal";
    } else if(sender->state <= SEND_WAIT_AT) {
        state = "waiting";
    } else if(sender->base_first || (sender->state >= SEND_BASE_WAIT && sender->state <= SEND_BASE)) {
        state = "base";
    }
    const char *waits = "";
    if(sender->state == SEND_BEGIN || sender->state == SEND_BASE_WAIT || (sender->t_missing && !is_window_full(sender)) ||
            (sender->state == SEND_NEXT && !sender->even)) {
        waits = "journal";
    } else if(sender->state == SEND_WAIT_AT || sender->state == SEND_BASE || sender->state == SEND_DATA ||
            sender->state == SEND_LIST || sender->state == SEND_WAIT_ACK) {
        waits = "keeper";       // with bytes to send, for the room of its window
    }
    json_int_t bytes_left = sender->next? sender->next->bytes: 0;
    json_int_t files_left = sender->files_left + (sender->next? (json_int_t)json_object_size(sender->next->files): 0);
    if(sender->going) {
        bytes_left += MAX(sender->going->bytes - sender->taken, 0);
    }
    const char *origin = json_string_value(json_object_get(sender->jn_manifest, "directory"));
    return json_pack("{s:s, s:s, s:s, s:s, s:I, s:I, s:I, s:I, s:I, s:I, s:b, s:I, s:I}",
        "name", sender->name,
        "waits", waits,
        "state", state,
        "origin", origin? origin: "",
        "epoch", sender->epoch,
        "round", sender->round,
        "t", sender->last_t,
        "stored_epoch", sender->stored_epoch,
        "stored_round", sender->stored_round,
        "stored_t", sender->stored_t,
        "even", (sender->even && sender->state == SEND_NEXT)? 1: 0,
        "files_left", files_left,
        "bytes_left", bytes_left
    );
}
