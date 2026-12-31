/****************************************************************************
 *          test_store_replica.c
 *
 *  The live replica of a store (tr2_replica.h), its two sides with no network:
 *  the frames go from one to the other in memory. See DESIGN-live-replica.md.
 *
 *      1. With RANDOM writes (random_store.h), and random turns of the journal, of the
 *         sender, of the keeper and of the frames on their way. The link is cut, the
 *         keeper is killed and opened again, and the yuno of the store starts again, at
 *         any step. Each time that the replica says an instant, it is the
 *         store of that instant, byte by byte: the test keeps a picture of the store
 *         with each round of the journal. And in the end it is the store. Plain and
 *         encrypted, with epochs that end soon, with a loop and with none.
 *         In one of each four seeds the kill is a power cut: what no syncfs() took
 *         to the disk is there, or not, or in part. A round that the keeper said that
 *         it has is never lost.
 *      2. The controls: the same with one kind of what the store says dropped. The
 *         replica must NOT be the store, or must say that it is broken.
 *
 *      3. What goes wrong, and gets well alone: somebody writes in a file of the
 *         replica, its replica.json is damaged, its tree is not there, a round of the log is
 *         damaged, the disk is full, it cannot write, a file of the store is cut
 *         while it is read, the journal is damaged, or is not there.
 *         And the crash at each step of a log that goes to the tree: a copy of the
 *         directory of the keeper is made before each one, and each copy must get to the
 *         last round by itself, also when its disk lost bytes.
 *         And a store that a power cut left with no last records: the replica says
 *         how many it had more, also when the store wrote other ones since then, and
 *         when the keeper stops before it counts them.
 *         And a base that does not end, at each of its steps, before the journal goes on from
 *         the replica.
 *         And a replica that takes no more rounds, at any moment: it gets to its last
 *         instant with no sender (tr2_replica_keeper_finish()).
 *         And a keeper that reads slowly: of a base with a file larger than the window, no
 *         more than the window is on its way. Up to 7.44.5 the whole file was. A keeper of
 *         that SDK, that says nothing of what it took, gets its base too.
 *      4. What is refused, and frames with random changes: the keeper refuses them, or
 *         takes them, and writes nothing out of its directory. After them, a good node
 *         has its replica again.
 *      5. The sender, with a keeper that says what is not for its moment, and with a file
 *         of the store that is not there and no round says it, or a later one does, with
 *         the window full too. A journal that is there
 *         and cannot be read, one with an old epoch, and thousands of files that are gone.
 *      6. The check of its bytes (tr2_replica_keeper_check()): each damage of the two disks
 *         is found, only it, and it is repaired when it is asked for. A node that does
 *         not answer does not keep it on for ever. In the cases 1,
 *         with writes, cuts and kills, a check is always on, and it finds nothing.
 *
 *  One of each three steps is ONE unit of work: the test makes the timer of the
 *  slice always over (__wrap_test_msectimer()).
 *
 *  test_store_replica                  the cases 1 and 2, and the changed frames of the 4
 *  test_store_replica directed         the cases 3, 4 and 5 (it is another test of ctest)
 *  test_store_replica check            the case 6 (another one)
 *  test_store_replica <seed>...        only the case 1, with those seeds
 *  test_store_replica mutated <seed>   only the frames with changes, with that seed
 *  test_store_replica finish           only the one that takes no more rounds
 *  test_store_replica undone           only what a power cut took
 *  test_store_replica journal          only the journal that cannot be read, or has other epochs
 *  test_store_replica check <seed>...  only the one with writes, with those seeds
 *  test_store_replica window           only the keeper that reads slowly
 *  test_store_replica frames           only the frames of a check that are not good
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>

#include <gobj.h>
#include <kwid.h>
#include <yev_loop.h>
#include <timeranger2.h>
#include <tr2_journal.h>
#include <tr2_replica.h>
#include <tr_treedb.h>
#include <helpers.h>
#include <testing.h>

#include "random_store.h"

#define APP         "test_store_replica"
#define DATABASE    "tr_store_replica"
#define CHECK_DATABASE  "tr_store_replica_check"        // the three can run at once
#define DIRECTED_DATABASE "tr_store_replica_directed"
#define BIG         (256*1024*1024)
#define MAX_FRAMES  40      // on their way
#define SLICE_MS    1
#define IN_PLACE_ROWS   200
#define A_MINUTE    (1000*1000) // of the check, see minute_since
#define AN_ANSWER   (30*A_MINUTE)

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct {
    json_t *kw;
    char *data;             // gbmem
    size_t size;
} frame_t;

typedef struct {
    frame_t frames[MAX_FRAMES];
    int n;
} way_t;

/*
 *  The two machines
 */
typedef struct {
    const char *what;
    BOOL encrypted;
    int troubles;               // the more, the less of them
    BOOL is_slow;               // they wait
    BOOL small_rounds;          // the sender does not join them
    json_int_t base_bytes;      // of files that the keeper asked for
    BOOL is_old_keeper;         // of 7.44.5: it does not say what it takes of a base
    int big_files;              // the store has them before its journal, so they are in the base
    BOOL in_base;               // the frames of the sender are the ones of a base
    BOOL is_end;                // the rounds do not wait to go to the tree
    BOOL with_pictures;
    json_int_t last_try;            // of the next sender         // every write is one that a picture has as the replica does
    json_int_t max_bytes;       // of the journal
    json_t *tranger;
    tranger2_journal_t *journal;
    json_int_t picture_epoch;   // of the last picture
    json_int_t picture_round;
    tr2_replica_sender_t *sender;
    tr2_replica_keeper_t *keeper;
    way_t to_keeper;
    way_t to_sender;
    json_int_t seen_resume;     // a rename of the tree has begun, or ended
    json_int_t seen_epoch;      // the last instant of replica.json that was looked at
    json_int_t seen_round;
    BOOL power_cuts;            // `disk` has what a syncfs() took to it
    json_int_t stored_epoch;     // the last round that the keeper said that it has
    json_int_t stored_round;
    BOOL is_opening;            // the keeper has not looked at its logs yet: its report has none
    BOOL can_fail;              // a side that failed begins again, and it is counted
    int failures;
    BOOL kill_at_failure;       // the first one: the keeper has not saved what it saw
    BOOL to_mutate;             // some of the frames to the keeper have a random change
    BOOL broken;                // it did not go well, and `why`
    char why[PATH_MAX + 256];
    BOOL no_space;              // the report of the keeper that failed says it
    BOOL checks;                // one check after another, and no one finds anything
    uint64_t t_said;            // when the journal said all, 0: the keeper has it
    json_int_t said_epoch;
    json_int_t said_round;

    int checked;                // checks that ended
    int looked;                 // files that they looked at
    int changing;               // and the ones that somebody wrote in all their looks
    int instants;               // looked at
    int renames;                // the keeper was killed in the middle of one
    int bases;
    int rounds;
    int cuts;
    int kills;
    int starts;
} world_t;

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE char path_journals[PATH_MAX];
PRIVATE char path_node[PATH_MAX];
PRIVATE BOOL one_unit = FALSE;
PRIVATE BOOL show = TRUE;
PRIVATE BOOL keep_disk = FALSE;     // each syncfs() makes a copy of `node`
PRIVATE json_t *jn_on_disk = NULL;  // and says here the names of its files
PRIVATE BOOL all_timers_over = FALSE;
PRIVATE BOOL is_silent = FALSE;         // the time of a node to answer a check is over
PRIVATE uint64_t minute_since = 0;  // a minute went by for what was before it
PRIVATE int sync_to_fail = 0;       // 1: the next one, 2: the one after it... 0: none
PRIVATE BOOL is_full = FALSE;       // the disk

typedef enum {
    SAY_ALL = 0, DROP_CHANGED, DROP_REPLACED, DROP_RENAMED, DROP_OPENED
} drop_t;
PRIVATE drop_t drop = SAY_ALL;

/***************************************************************
 *              Prototypes
 ***************************************************************/
BOOL __real_test_msectimer(uint64_t value);
BOOL __wrap_test_msectimer(uint64_t value);
int __wrap_syncfs(int fd);
FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode);
int __real_statvfs(const char *path, struct statvfs *vfs);
int __wrap_statvfs(const char *path, struct statvfs *vfs);
void __real_tr2_journal_note_changed(const char *path);
void __wrap_tr2_journal_note_changed(const char *path);
void __real_tr2_journal_note_replaced(const char *path);
void __wrap_tr2_journal_note_replaced(const char *path);
void __real_tr2_journal_note_renamed(const char *from, const char *to);
void __wrap_tr2_journal_note_renamed(const char *from, const char *to);
void __real_tr2_journal_note_opened(const char *path, int fd);
void __wrap_tr2_journal_note_opened(const char *path, int fd);

/***************************************************************
 *  The timers of a slice, and the ones of a second, are always over. The others
 *  are of something that did not happen. The minute of a check is over when what was
 *  written before it got to the keeper: a minute is much longer than that. The time that a node
 *  has to answer is over only if a case says it
 ***************************************************************/
BOOL __wrap_test_msectimer(uint64_t value)
{
    uint64_t now = time_in_milliseconds_monotonic();
    if(value > now + AN_ANSWER/2) {
        return is_silent;
    }
    if(all_timers_over && value > 0) {
        return TRUE;
    }
    if(value > now + A_MINUTE/2 && value <= now + A_MINUTE && minute_since > 0) {
        return value - A_MINUTE < minute_since? TRUE: FALSE;
    }
    if(value > now + SLICE_MS && value <= now + 20) {
        return TRUE;        // the rests of a check
    }
    if(one_unit && value > 0 && value < now + 1500) {
        return TRUE;
    }
    return __real_test_msectimer(value);
}

PRIVATE const char *when_opened = NULL;     // a command before the next open of a second segment, one time

FILE *__wrap_fopen(const char *path, const char *mode)
{
    const char *command = when_opened;
    if(command && strstr(path, "/000002.rounds")) {
        when_opened = NULL;
        in_root(command);
    }
    return __real_fopen(path, mode);
}

int __wrap_statvfs(const char *path, struct statvfs *vfs)
{
    int ret = __real_statvfs(path, vfs);
    vfs->f_bavail = is_full? 0: vfs->f_bavail;
    return ret;
}

void __wrap_tr2_journal_note_changed(const char *path)
{
    if(drop != DROP_CHANGED) {
        __real_tr2_journal_note_changed(path);
    }
}

void __wrap_tr2_journal_note_replaced(const char *path)
{
    if(drop != DROP_REPLACED) {
        __real_tr2_journal_note_replaced(path);
    }
}

void __wrap_tr2_journal_note_renamed(const char *from, const char *to)
{
    if(drop != DROP_RENAMED) {
        __real_tr2_journal_note_renamed(from, to);
    }
}

void __wrap_tr2_journal_note_opened(const char *path, int fd)
{
    if(drop != DROP_OPENED) {
        __real_tr2_journal_note_opened(path, fd);
    }
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE void went_wrong(world_t *world, const char *msg, const char *why)
{
    if(!world->broken) {
        world->broken = TRUE;
        snprintf(world->why, sizeof(world->why), "%s: %s", msg, why);
        if(show) {
            fail(world->what, world->why);
        }
    }
}

PRIVATE void read_all(const char *path, char **text, size_t *size)
{
    struct stat st;
    int fd = open(path, O_RDONLY);
    if(fd < 0 || fstat(fd, &st) < 0) {
        return;
    }
    *text = GBMEM_MALLOC((size_t)st.st_size + 1);
    ssize_t got = read(fd, *text, (size_t)st.st_size);
    *size = got > 0? (size_t)got: 0;
    close(fd);
}

/***************************************************************************
 *  A line of text for each directory and file of a tree, with its size, its time and
 *  a number of its bytes. The time of a file that the test gave another time is not
 *  there
 ***************************************************************************/
PRIVATE int add_lines(json_t *jn_lines, const char *root, const char *rel)
{
    static char bytes[64*1024];
    char path[PATH_MAX];
    char line[PATH_MAX + 128];
    build_path(path, sizeof(path), root, rel, NULL);
    DIR *dir = opendir(path);
    struct dirent *entry;
    if(!dir) {
        return fail("a tree", path);
    }
    while((entry = readdir(dir)) != NULL) {
        const char *name = entry->d_name;
        const char *dot = strrchr(name, '.');
        struct stat st;
        if(strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || strcmp(name, "disks") == 0 ||
                strncmp(name, ".deleted_key.", 13) == 0) {
            continue;
        }
        char child[PATH_MAX];
        snprintf(child, sizeof(child), "%s%s%s", rel, rel[0]? "/": "", name);
        build_path(path, sizeof(path), root, child, NULL);
        if(lstat(path, &st) < 0) {
            continue;
        }
        if(S_ISDIR(st.st_mode)) {
            snprintf(line, sizeof(line), "%s/", child);
            json_array_append_new(jn_lines, json_string(line));
            add_lines(jn_lines, root, child);
            continue;
        }
        if(dot && (strcmp(dot, ".new") == 0 || strcmp(dot, ".tmp") == 0)) {
            continue;
        }
        BOOL is_aged = strncmp(child, "tracks/keys/K00", 15) == 0 && child[15] <= '4'? TRUE: FALSE;
        uint64_t number = 14695981039346656037ULL;
        ssize_t got;
        int fd = open(path, O_RDONLY);
        while((got = read(fd, bytes, sizeof(bytes))) > 0) {
            for(ssize_t n = 0; n < got; n++) {
                number = (number ^ (unsigned char)bytes[n])*1099511628211ULL;
            }
        }
        close(fd);
        snprintf(line, sizeof(line), "%s %lld %lld.%09ld %016llx", child, (long long)st.st_size,
            is_aged? 0: (long long)st.st_mtim.tv_sec, is_aged? 0: st.st_mtim.tv_nsec, (unsigned long long)number);
        json_array_append_new(jn_lines, json_string(line));
    }
    closedir(dir);
    return 0;
}

PRIVATE int compare_lines(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

PRIVATE void write_lines(const char *tree, const char *to)
{
    char root[PATH_MAX];
    char path[PATH_MAX];
    json_t *jn_lines = json_array();
    build_path(root, sizeof(root), path_test, tree, NULL);
    build_path(path, sizeof(path), path_test, to, NULL);
    add_lines(jn_lines, root, "");
    size_t n = json_array_size(jn_lines);
    const char **lines = GBMEM_MALLOC((n + 1)*sizeof(char *));
    for(size_t i = 0; i < n; i++) {
        lines[i] = json_string_value(json_array_get(jn_lines, i));
    }
    qsort(lines, n, sizeof(char *), compare_lines);
    FILE *file = fopen(path, "w");
    for(size_t i = 0; i < n; i++) {
        fprintf(file, "%s\n", lines[i]);
    }
    fclose(file);
    GBMEM_FREE(lines)
    JSON_DECREF(jn_lines)
}

/***************************************************************************
 *  Is the tree the one of the picture?
 ***************************************************************************/
PRIVATE BOOL is_same(const char *picture, const char *tree)
{
    char command[PATH_MAX];
    char path1[PATH_MAX];
    char path2[PATH_MAX];
    write_lines(tree, "lines");
    build_path(path1, sizeof(path1), path_test, picture, NULL);
    build_path(path2, sizeof(path2), path_test, "lines", NULL);
    size_t size1;
    size_t size2;
    char *text1 = NULL;
    char *text2 = NULL;
    read_all(path1, &text1, &size1);
    read_all(path2, &text2, &size2);
    BOOL same = (text1 && text2 && size1 == size2 && memcmp(text1, text2, size1) == 0)? TRUE: FALSE;
    GBMEM_FREE(text1)
    GBMEM_FREE(text2)
    if(!same && show) {
        snprintf(command, sizeof(command), "diff '%s' lines | head -20", picture);
        in_root(command);
    }
    return same;
}

PRIVATE void clear_way(way_t *way)
{
    for(int i = 0; i < way->n; i++) {
        JSON_DECREF(way->frames[i].kw)
        GBMEM_FREE(way->frames[i].data)
    }
    way->n = 0;
}

/***************************************************************************
 *  A frame is on its way as text, as in a link
 ***************************************************************************/
PRIVATE void send_frame(way_t *way, json_t *jn_frame, const char *data, size_t size) // jn_frame owned
{
    frame_t *frame = &way->frames[way->n++];
    char *text = json_dumps(jn_frame, JSON_COMPACT);
    frame->kw = text? json_loads(text, 0, NULL): NULL;
    frame->size = size;
    frame->data = NULL;
    if(size > 0) {
        frame->data = GBMEM_MALLOC(size);
        memcpy(frame->data, data, size);
    }
    GBMEM_FREE(text)
    JSON_DECREF(jn_frame)
}

PRIVATE frame_t take_frame(way_t *way)
{
    frame_t frame = way->frames[0];
    memmove(&way->frames[0], &way->frames[1], sizeof(frame_t)*(size_t)(--way->n));
    return frame;
}

/***************************************************************************
 *  The store as it is with the last round
 ***************************************************************************/
PRIVATE void take_picture(world_t *world)
{
    char picture[200];
    json_t *jn_report = tranger2_journal_report(world->journal);
    json_int_t epoch = kw_get_int(0, jn_report, "epoch", 0, KW_REQUIRED);
    json_int_t round = kw_get_int(0, jn_report, "round", 0, KW_REQUIRED);
    JSON_DECREF(jn_report)
    if(epoch == world->picture_epoch && round == world->picture_round) {
        return;
    }
    world->picture_epoch = epoch;
    world->picture_round = round;
    if(!world->with_pictures) {
        return;
    }
    snprintf(picture, sizeof(picture), "pictures/%lld-%lld", (long long)epoch, (long long)round);
    write_lines("store", picture);

    /*
     *  The round that begins another epoch is the last one of the epoch of before,
     *  and the journal does not say it any more
     */
    char path[PATH_MAX];
    char directory[NAME_MAX];
    snprintf(directory, sizeof(directory), "%lld", (long long)epoch);
    build_path(path, sizeof(path), path_journals, "store", directory, "epoch.json", NULL);
    json_t *jn_epoch = json_load_file(path, 0, NULL);
    json_t *jn_after = json_object_get(jn_epoch, "after");
    snprintf(picture, sizeof(picture), "pictures/%lld-%lld",
        (long long)json_integer_value(json_object_get(jn_after, "epoch")),
        (long long)json_integer_value(json_object_get(jn_after, "round")));
    JSON_DECREF(jn_epoch)
    build_path(path, sizeof(path), path_test, picture, NULL);
    if(access(path, F_OK) != 0) {
        write_lines("store", picture);
    }
}

PRIVATE void open_store_and_journal(world_t *world)
{
    world->journal = tranger2_open_journal(world->tranger, path_journals, world->max_bytes, NULL, NULL);
    if(!world->journal) {
        went_wrong(world, "the journal", "it cannot be opened");
        return;
    }
    take_picture(world);
}

PRIVATE void open_sender(world_t *world)
{
    char journal[PATH_MAX];
    build_path(journal, sizeof(journal), path_journals, "store", NULL);
    tr2_replica_sender_cfg_t cfg = {
        .journal = journal,
        .window = 64*1024,
        .round_bytes = (pick(2) || world->small_rounds)? 20*1024: BIG,
        .last_try = world->last_try
    };
    world->sender = tr2_open_replica_sender(0, &cfg);
}

PRIVATE void open_keeper(world_t *world)
{
    char why[TR2_SHIP_WHY_SIZE];
    tr2_replica_keeper_cfg_t cfg = {
        .yev_loop = yev_loop,
        .window = 100*1024,
        .checkpoint_ms = world->is_slow || (world->troubles > 0 && !world->is_end && pick(3) == 0)? 1000*1000: 1,
        .checkpoint_bytes = 30*1024,
        .check_again_ms = A_MINUTE,
        .check_answer_ms = AN_ANSWER
    };
    world->keeper = tr2_open_replica_keeper(0, path_node, "store", &cfg, why);
    world->is_opening = TRUE;
    if(!world->keeper) {
        went_wrong(world, "the keeper cannot be opened", why);
    }
}

PRIVATE void open_sender(world_t *world);
PRIVATE void kill_keeper(world_t *world);
PRIVATE BOOL has_log(world_t *world);

/***************************************************************************
 *  See __wrap_syncfs()
 ***************************************************************************/
PRIVATE void look_at_inodes(const char *rel, json_t *jn_names);

int __wrap_syncfs(int fd)
{
    if(sync_to_fail > 0 && --sync_to_fail == 0) {
        errno = EIO;
        return -1;
    }
    if(!keep_disk) {
        return 0;       // no test takes the power of its machine
    }
    json_object_clear(jn_on_disk);
    look_at_inodes("", NULL);
    return in_root("rm -rf disk; cp -a node disk");
}

/***************************************************************************
 *  jn_on_disk has the name in `disk` of each inode. With `jn_names`, find in it the ones of the
 *  files of `node`: a file that took another name after the last syncfs() has its bytes in
 *  the disk
 ***************************************************************************/
PRIVATE void look_at_inodes(const char *rel, json_t *jn_names)
{
    char path[PATH_MAX];
    char inode[100];
    struct statx stx;
    build_path(path, sizeof(path), path_test, "node", rel, NULL);
    DIR *dir = opendir(path);
    if(dir) {
        struct dirent *entry;
        while((entry = readdir(dir)) != NULL) {
            if(strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
                char child[PATH_MAX];
                snprintf(child, sizeof(child), "%s%s%s", rel, rel[0]? "/": "", entry->d_name);
                look_at_inodes(child, jn_names);
            }
        }
        closedir(dir);
        return;
    }
    if(statx(AT_FDCWD, path, AT_SYMLINK_NOFOLLOW, STATX_INO|STATX_BTIME, &stx) < 0) {
        return;
    }
    snprintf(inode, sizeof(inode), "%llu %lld.%u",
        (unsigned long long)stx.stx_ino, (long long)stx.stx_btime.tv_sec, stx.stx_btime.tv_nsec);
    if(!jn_names) {
        json_object_set_new(jn_on_disk, inode, json_string(rel));
    } else if(json_object_get(jn_on_disk, inode)) {
        json_object_set(jn_names, rel, json_object_get(jn_on_disk, inode));
    }
}

PRIVATE json_t *names_on_disk(void)
{
    json_t *jn_names = json_object();
    look_at_inodes("", jn_names);
    return jn_names;
}

/***************************************************************************
 *  After a power cut, a file that no syncfs() took to the disk since it was written
 *  has its old bytes, or a part of the new ones, or zeros
 ***************************************************************************/
PRIVATE void lose_bytes(const char *rel, json_t *jn_names)
{
    char path[PATH_MAX];
    char old_path[PATH_MAX];
    struct stat st;
    build_path(path, sizeof(path), path_test, "node", rel, NULL);
    const char *old_rel = json_string_value(json_object_get(jn_names, rel));
    build_path(old_path, sizeof(old_path), path_test, "disk", old_rel? old_rel: "is not there", NULL);
    DIR *dir = opendir(path);
    if(dir) {
        struct dirent *entry;
        while((entry = readdir(dir)) != NULL) {
            if(strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
                char child[PATH_MAX];
                snprintf(child, sizeof(child), "%s%s%s", rel, rel[0]? "/": "", entry->d_name);
                lose_bytes(child, jn_names);
            }
        }
        closedir(dir);
        return;
    }
    const char *dot = strrchr(rel, '.');
    if(dot && strstr(rel, "/replica.")) {
        return;     // its bytes go to the disk before its name
    }
    char *text = NULL;
    char *old_text = NULL;
    size_t size = 0;
    size_t old_size = 0;
    read_all(path, &text, &size);
    read_all(old_path, &old_text, &old_size);
    int dice = pick(4);
    if(text && dice > 0 && lstat(path, &st) == 0 &&
            (!old_text || size != old_size || memcmp(text, old_text, size) != 0)) {
        int fd = open(path, O_WRONLY);
        if(dice == 1) {
            if(ftruncate(fd, 0) < 0 || pwrite(fd, old_text? old_text: "", old_size, 0) < 0) {
                fail("a power cut", path);
            }
        } else if(size > old_size) {
            size_t middle = old_size + (size_t)pick((int)(size - old_size));
            if(ftruncate(fd, (off_t)middle) < 0 || (dice == 3 && ftruncate(fd, (off_t)size) < 0)) {
                fail("a power cut", path);
            }
        }
        close(fd);
    }
    GBMEM_FREE(text)
    GBMEM_FREE(old_text)
}

PRIVATE void cut_the_power(json_t *jn_names) // owned
{
    if(pick(3) == 0) {
        in_root("test ! -d disk || { rm -rf node; cp -a disk node; }");     // all of it is lost
    } else {
        lose_bytes("", jn_names);
    }
    JSON_DECREF(jn_names)
    __wrap_syncfs(-1);      // what is there after a start of the machine is in its disk
}

/***************************************************************************
 *  replica.json says another instant: the tree is that one now. With another log the same
 *  step can have begun to write it
 ***************************************************************************/
PRIVATE void look_at_replica(world_t *world)
{
    char path[PATH_MAX];
    char tree[PATH_MAX];
    char picture[200];
    build_path(path, sizeof(path), path_node, "store", "replica.json", NULL);
    if(access(path, F_OK) != 0) {
        return;
    }
    json_t *jn_replica = json_load_file(path, 0, NULL);
    if(!jn_replica) {
        return;
    }
    json_t *jn_at = kw_get_list(0, jn_replica, "at", 0, KW_REQUIRED);
    json_int_t epoch = json_integer_value(json_array_get(jn_at, 0));
    json_int_t round = json_integer_value(json_array_get(jn_at, 1));
    json_t *jn_resume = kw_get_list(0, jn_replica, "resume", 0, KW_REQUIRED);
    json_int_t resume = json_integer_value(json_array_get(jn_resume, 0))*1000 +
        json_integer_value(json_array_get(jn_resume, 1));
    BOOL kill_now = (resume != world->seen_resume && !world->is_end && pick(3) == 0)? TRUE: FALSE;
    world->seen_resume = resume;
    BOOL is_instant = empty_string(kw_get_str(0, jn_replica, "base_id", "", KW_REQUIRED));
    const char *broken = kw_get_str(0, jn_replica, "broken", "", KW_REQUIRED);
    if(broken[0]) {
        if(!world->can_fail) {
            went_wrong(world, "the replica is broken", broken);
        }
    } else if(is_instant && !world->is_opening && !has_log(world) &&
            (epoch != world->seen_epoch || round != world->seen_round)) {
        world->seen_epoch = epoch;
        world->seen_round = round;
        world->instants++;
        snprintf(picture, sizeof(picture), "pictures/%lld-%lld", (long long)epoch, (long long)round);
        snprintf(tree, sizeof(tree), "node/store/%s/store", kw_get_str(0, jn_replica, "tree", "", KW_REQUIRED));
        if(world->with_pictures && !is_same(picture, tree)) {
            went_wrong(world, "the replica is not the store of its instant", picture);
        }
    }
    JSON_DECREF(jn_replica)
    if(kill_now && !world->broken) {
        world->renames++;
        kill_keeper(world);
    }
}

/***************************************************************************
 *  The keeper is killed. What it wrote is there
 ***************************************************************************/
PRIVATE void kill_keeper(world_t *world)
{
    tr2_close_replica_keeper(world->keeper);
    clear_way(&world->to_keeper);
    clear_way(&world->to_sender);
    tr2_close_replica_sender(world->sender);
    if(world->power_cuts) {
        cut_the_power(names_on_disk());
    }
    world->kills++;
    open_sender(world);
    open_keeper(world);
}

PRIVATE void cut_link(world_t *world)
{
    clear_way(&world->to_keeper);
    clear_way(&world->to_sender);
    tr2_close_replica_sender(world->sender);
    tr2_replica_keeper_no_link(world->keeper);
    world->cuts++;
    open_sender(world);
}

PRIVATE const char *when_closed = NULL;     // a command, one time

PRIVATE void start_store_again(world_t *world)
{
    tranger2_journal_round(world->journal);     // its end writes one, and nobody could take its picture
    take_picture(world);
    tranger2_close_journal(world->journal);
    close_store(world->tranger);
    if(when_closed) {
        in_root(when_closed);
        when_closed = NULL;
    }
    world->tranger = open_store(path_test, "store", TRUE, world->encrypted);
    for(int topic = 0; topic < (int)N_TOPICS; topic++) {
        if(topic != VOLATILE || has_volatile) {
            tranger2_open_topic(world->tranger, topics[topic], TRUE);
        }
    }
    treedb_open_db(world->tranger, "treedb_files", legalstring2json(schema_files, TRUE), "persistent");
    world->starts++;
    open_store_and_journal(world);
}

/***************************************************************************
 *  A side failed. It begins again, as its gclass does later. A keeper that only refused
 *  a frame goes on with its tree
 ***************************************************************************/
PRIVATE void side_failed(world_t *world, BOOL keeper_too, const char *msg, const char *why)
{
    if(!world->can_fail) {
        went_wrong(world, msg, why);
        return;
    }
    world->failures++;
    snprintf(world->why, sizeof(world->why), "%s", why);
    if(keeper_too || (world->kill_at_failure && world->failures == 1)) {
        kill_keeper(world);
    } else {
        cut_link(world);
    }
}

/***************************************************************************
 *  A frame to the keeper with another value, or with no value, in one of its fields,
 *  or with other bytes
 ***************************************************************************/
PRIVATE void mutate_json(json_t *jn)
{
    static const char *texts[] = {
        "../../../out", "/tmp", "", "a/../b", "tracks/keys/K001", "x", "store/999999999", "removed", "file"
    };
    size_t n = json_is_object(jn)? json_object_size(jn): json_array_size(jn);
    if(n == 0) {
        return;
    }
    size_t which = (size_t)pick((int)n);
    json_t *jn_value = NULL;
    const char *key = NULL;
    if(json_is_object(jn)) {
        void *iter = json_object_iter(jn);
        for(size_t i = 0; i < which; i++) {
            iter = json_object_iter_next(jn, iter);
        }
        key = json_object_iter_key(iter);
        jn_value = json_object_iter_value(iter);
    } else {
        jn_value = json_array_get(jn, which);
    }
    if((json_is_object(jn_value) || json_is_array(jn_value)) && pick(3)) {
        mutate_json(jn_value);
        return;
    }
    json_int_t number = json_integer_value(jn_value);
    json_t *jn_new = NULL;
    switch(pick(9)) {
        case 0:
            jn_new = json_integer(number + 1);
            break;
        case 1:
            jn_new = json_integer(-1 - number);
            break;
        case 2:
            jn_new = json_integer(INT64_MAX - pick(3));
            break;
        case 3:
            jn_new = json_integer(0);
            break;
        case 4:
            jn_new = json_null();
            break;
        case 5:
            jn_new = json_object();
            break;
        case 6:
            jn_new = json_array();
            break;
        default:
            jn_new = json_string(texts[pick(ARRAY_SIZE(texts))]);
            break;
    }
    if(key) {
        json_object_set_new(jn, key, jn_new);
    } else {
        json_array_set_new(jn, which, jn_new);
    }
}

PRIVATE void mutate_frame(frame_t *frame)
{
    if(frame->size > 0 && pick(2)) {
        frame->data[pick((int)frame->size)] ^= (char)(1 << pick(8));
        return;
    }
    mutate_json(frame->kw);
}

/***************************************************************************
 *  The sender says which instant the keeper has. It is in the disk of the keeper: in
 *  the tree of replica.json, or in its log. After a kill, the keeper has it too
 ***************************************************************************/
PRIVATE void look_at_stored(world_t *world, BOOL is_at)
{
    char path[PATH_MAX];
    json_t *jn_report = tr2_replica_sender_report(world->sender);
    json_int_t epoch = kw_get_int(0, jn_report, "stored_epoch", 0, KW_REQUIRED);
    json_int_t round = kw_get_int(0, jn_report, "stored_round", 0, KW_REQUIRED);
    JSON_DECREF(jn_report)
    if(is_at && !world->can_fail && (epoch < world->stored_epoch ||
            (epoch == world->stored_epoch && round < world->stored_round))) {
        went_wrong(world, "the keeper", "it lost an instant that it had");
    }
    if(epoch == world->stored_epoch && round == world->stored_round) {
        return;
    }
    world->stored_epoch = epoch;
    world->stored_round = round;
    if(epoch == 0 || world->can_fail) {
        return;
    }
    build_path(path, sizeof(path), path_node, "store", "replica.json", NULL);
    json_t *jn_replica = json_load_file(path, 0, NULL);
    const char *tree = json_string_value(json_object_get(jn_replica, "tree"));
    char part[NAME_MAX];
    snprintf(part, sizeof(part), "/%s/", tree? tree: "none");
    jn_report = tr2_replica_keeper_report(world->keeper);
    if(!strstr(kw_get_str(0, jn_report, "tree", "", KW_REQUIRED), part)) {
        went_wrong(world, "the keeper", "it says that it has an instant of a tree that is not in its replica.json");
    }
    JSON_DECREF(jn_report)
    JSON_DECREF(jn_replica)
}

/***************************************************************************
 *  A log goes to the tree, or waits
 ***************************************************************************/
PRIVATE BOOL has_log(world_t *world)
{
    json_t *jn_report = tr2_replica_keeper_report(world->keeper);
    BOOL ret = (strcmp(kw_get_str(0, jn_report, "state", "", KW_REQUIRED), "following") == 0 &&
        kw_get_int(0, jn_report, "log_bytes", 0, KW_REQUIRED) > 0)? TRUE: FALSE;
    JSON_DECREF(jn_report)
    return ret;
}

PRIVATE void look_at_check(world_t *world)
{
    json_t *jn_checked = tr2_replica_keeper_checked(world->keeper);
    if(jn_checked) {
        world->checked++;
        world->looked += (int)kw_get_int(0, jn_checked, "files", 0, KW_REQUIRED);
        world->changing += (int)kw_get_int(0, jn_checked, "changing_files", 0, KW_REQUIRED);
        if(!world->to_mutate && (kw_get_int(0, jn_checked, "different_files", 0, KW_REQUIRED) > 0 ||
                kw_get_str(0, jn_checked, "cause", "", KW_REQUIRED)[0])) {
            went_wrong(world, "a check", "it finds what is not there");
            gobj_trace_json(0, jn_checked, "the check");
        }
        JSON_DECREF(jn_checked)
    }
    if(!world->is_end) {
        tr2_replica_keeper_check(world->keeper, FALSE);
    }
    json_t *jn_report = tr2_replica_keeper_report(world->keeper);
    json_int_t epoch = kw_get_int(0, jn_report, "epoch", 0, KW_REQUIRED);
    json_int_t round = kw_get_int(0, jn_report, "round", 0, KW_REQUIRED);
    if(world->t_said > 0 && (epoch > world->said_epoch || (epoch == world->said_epoch && round >= world->said_round))) {
        minute_since = world->t_said;
        world->t_said = 0;
    }
    JSON_DECREF(jn_report)
}

PRIVATE void one_turn(world_t *world, int what)
{
    one_unit = pick(3) == 0? TRUE: FALSE;
    static char bf[40*1024];
    json_t *jn_frame;
    size_t size;
    BOOL own_fault;
    BOOL no_space;
    tr2_ship_t state;
    frame_t frame;
    const char *cmd;
    switch(what) {
        case 0:
            tranger2_journal_step(world->journal, SLICE_MS);
            take_picture(world);
            break;
        case 1:
            tranger2_journal_round(world->journal);
            take_picture(world);
            if(world->t_said == 0) {
                world->t_said = time_in_milliseconds_monotonic();
                world->said_epoch = world->picture_epoch;
                world->said_round = world->picture_round;
            }
            break;
        case 2:
            if(world->to_keeper.n == MAX_FRAMES) {
                break;
            }
            jn_frame = tr2_replica_sender_frame(
                world->sender, bf, pick(4)? sizeof(bf): (size_t)(100 + pick(2000)), &size, SLICE_MS, &state);
            if(jn_frame) {
                cmd = json_string_value(json_object_get(jn_frame, "cmd"));
                world->bases += strcmp(cmd, "replica-base") == 0? 1: 0;
                world->rounds += strcmp(cmd, "replica-round") == 0? 1: 0;
                world->in_base = strcmp(cmd, "replica-base") == 0 || (world->in_base && strcmp(cmd, "replica-data") == 0);
                if(json_integer_value(json_object_get(jn_frame, "line")) > 0) {     // 0: the list
                    world->base_bytes += (json_int_t)size;
                }
                send_frame(&world->to_keeper, jn_frame, bf, size);
            } else if(state == TR2_SHIP_FAILED) {
                side_failed(world, FALSE, "the sender failed", tr2_replica_sender_why(world->sender, &own_fault));
            }
            break;
        case 3:
            if(world->to_keeper.n > 0) {
                frame = take_frame(&world->to_keeper);
                if(world->to_mutate && pick(60) == 0) {
                    mutate_frame(&frame);
                }
                int ret = tr2_replica_keeper_take(world->keeper, frame.kw, frame.data, frame.size);
                JSON_DECREF(frame.kw)
                GBMEM_FREE(frame.data)
                if(ret < 0) {
                    side_failed(world, FALSE, "the keeper refuses a frame",
                        tr2_replica_keeper_why(world->keeper, &own_fault, &no_space));
                }
            }
            break;
        case 4:
            state = tr2_replica_keeper_step(world->keeper, SLICE_MS);
            if(state == TR2_SHIP_FAILED) {
                json_t *jn_report = tr2_replica_keeper_report(world->keeper);
                world->no_space = kw_get_bool(0, jn_report, "no_space", 0, KW_REQUIRED);
                JSON_DECREF(jn_report)
                side_failed(world, TRUE, "the keeper failed", tr2_replica_keeper_why(world->keeper, &own_fault, &no_space));
            }
            if(state == TR2_SHIP_IDLE || has_log(world)) {
                world->is_opening = FALSE;
            }
            if(world->checks) {
                look_at_check(world);
            }
            look_at_replica(world);
            if(one_unit && world->troubles > 0 && !world->is_end && !world->broken && pick(12) == 0 && has_log(world)) {
                kill_keeper(world);
            }
            break;
        case 5:
            if(world->to_sender.n < MAX_FRAMES && (jn_frame = tr2_replica_keeper_frame(world->keeper))) {
                if(world->is_old_keeper) {
                    json_object_del(jn_frame, "acks_base");
                    if(world->in_base && json_object_get(jn_frame, "bytes") &&
                            strcmp(kw_get_str(0, jn_frame, "cmd", "", 0), "replica-ack") == 0) {
                        JSON_DECREF(jn_frame)
                        break;
                    }
                }
                send_frame(&world->to_sender, jn_frame, NULL, 0);
            }
            break;
        case 6:
            if(world->to_sender.n > 0) {
                frame = take_frame(&world->to_sender);
                int ret = tr2_replica_sender_take(world->sender, frame.kw);
                const char *cmd = json_string_value(json_object_get(frame.kw, "cmd"));
                look_at_stored(world, (cmd && strcmp(cmd, "replica-at") == 0)? TRUE: FALSE);
                JSON_DECREF(frame.kw)
                if(ret < 0) {
                    side_failed(world, FALSE, "the sender refuses a frame", tr2_replica_sender_why(world->sender, &own_fault));
                }
            }
            break;
        default:
            if(yev_loop) {
                yev_loop_run_once(yev_loop);
            }
            break;
    }
}

/***************************************************************************
 *  One of the things that random_store.h does, or: rows that are written again in
 *  their place, a big file, a topic that takes another name
 ***************************************************************************/
PRIVATE void write_something(world_t *world)
{
    static char text[60*1024];
    json_t *tranger = world->tranger;
    int dice = pick(20);
    if(dice == 0) {
        tranger2_backup_topic(tranger, "alarms", 0, 0, TRUE, 0);
        forget_keys(ALARMS);
        append_to(tranger, ALARMS, pick(N_KEYS), 0);
    } else if(dice == 1) {
        memset(text, 'a' + pick(20), sizeof(text) - 1);
        for(int i = pick(14); i >= 0; i--) {
            md2_record_ex_t md = {0};
            tranger2_append_record(tranger, "tracks", DAY1, 0, &md,
                json_pack("{s:s, s:I, s:s}", "id", "BIG", "tm", (json_int_t)DAY1, "text", text));
        }
    } else if(dice < 8 && !world->with_pictures) {
        for(int i = pick(6); i >= 0; i--) {
            tranger2_set_user_flag(tranger, "tracks", "IN_PLACE", DAY1,
                (uint64_t)(1 + pick(IN_PLACE_ROWS)), 1u << pick(16), pick(2)? TRUE: FALSE);
        }
        if(pick(3) == 0) {
            append(tranger, "tracks", "IN_PLACE", DAY1);
        }
    } else {
        random_write(tranger, world->with_pictures);
    }
}

/***************************************************************************
 *  Nobody writes: the replica gets to the last round, and it is the store
 ***************************************************************************/
PRIVATE void to_the_end(world_t *world, BOOL with_kill)
{
    char tree[PATH_MAX];
    tranger2_journal_round(world->journal);
    take_picture(world);
    world->is_end = TRUE;
    if(world->checks) {
        tr2_replica_keeper_end_check(world->keeper);
    }
    if(with_kill) {
        kill_keeper(world);
    }
    uint64_t t_end = start_msectimer(yev_loop? 60*1000: 1);     // with a loop it waits for the disk
    for(int turn = 0; (turn < 400000 || !test_msectimer(t_end)) && !world->broken; turn++) {
        one_turn(world, turn % 8 == 1? 0: turn % 8);
        if(turn % 64 != 0) {
            continue;
        }
        json_t *jn_report = tr2_replica_keeper_report(world->keeper);
        BOOL even = kw_get_bool(0, jn_report, "even", 0, KW_REQUIRED) &&
            world->to_keeper.n == 0 && !tranger2_journal_has_work(world->journal) &&
            kw_get_int(0, jn_report, "round", 0, KW_REQUIRED) == world->picture_round;
        BOOL in_the_tree = kw_get_int(0, jn_report, "log_bytes", 0, KW_REQUIRED) == 0? TRUE: FALSE;
        JSON_DECREF(jn_report)
        if(even && in_the_tree && tr2_replica_sender_wait_ms(world->sender) < 0) {  // it can answer a check that ended
            break;
        }
    }
    if(world->broken) {
        return;
    }
    json_t *jn_report = tr2_replica_keeper_report(world->keeper);
    if(!kw_get_bool(0, jn_report, "even", 0, KW_REQUIRED) || kw_get_int(0, jn_report, "log_bytes", 0, KW_REQUIRED) > 0) {
        went_wrong(world, "the replica does not get to the end", kw_get_str(0, jn_report, "state", "", 0));
        json_t *jn_sender = tr2_replica_sender_report(world->sender);
        gobj_trace_json(0, jn_report, "the keeper");
        gobj_trace_json(0, jn_sender, "the sender");
        JSON_DECREF(jn_sender)
    } else {
        json_t *jn_sender = tr2_replica_sender_report(world->sender);
        if(json_integer_value(json_object_get(jn_sender, "stored_epoch")) != json_integer_value(json_object_get(jn_report, "epoch")) ||
                json_integer_value(json_object_get(jn_sender, "stored_round")) != json_integer_value(json_object_get(jn_report, "round")) ||
                !kw_get_bool(0, jn_sender, "even", 0, KW_REQUIRED) ||
                kw_get_int(0, jn_sender, "files_left", -1, KW_REQUIRED) != 0 ||
                kw_get_int(0, jn_sender, "bytes_left", -1, KW_REQUIRED) != 0 ||
                strcmp(kw_get_str(0, jn_sender, "state", "", KW_REQUIRED), "following") != 0 ||
                strcmp(kw_get_str(0, jn_report, "state", "", KW_REQUIRED), "following") != 0) {
            went_wrong(world, "the reports in the end", "the sender and the keeper do not say the same");
            gobj_trace_json(0, jn_report, "the keeper");
            gobj_trace_json(0, jn_sender, "the sender");
        }
        JSON_DECREF(jn_sender)
        json_int_t sender_ms = tr2_replica_sender_wait_ms(world->sender);
        json_int_t keeper_ms = tr2_replica_keeper_wait_ms(world->keeper);
        if(sender_ms != -1 || keeper_ms != -1) {
            went_wrong(world, "the end", "a side waits for a time");
            printf("  the sender %lld ms, the keeper %lld ms\n", (long long)sender_ms, (long long)keeper_ms);
            gobj_trace_json(0, jn_report, "the keeper");
        }
        snprintf(tree, sizeof(tree), "%s", kw_get_str(0, jn_report, "tree", "", KW_REQUIRED) + strlen(path_test) + 1);
        one_unit = FALSE;
        for(int i = 0; i < 100000 && tr2_replica_keeper_step(world->keeper, SLICE_MS) != TR2_SHIP_IDLE; i++) {
        }
        if(in_root("test $(ls -A node/store | wc -l) = 4") != 0) {
            in_root("ls -A node/store");
            went_wrong(world, "the end", "its directory has something that is of nobody");
        }
        write_lines("store", "pictures/end");
        if(!is_same("pictures/end", tree)) {
            went_wrong(world, "the replica in the end", "it is not the store");
        }
    }
    JSON_DECREF(jn_report)
}

PRIVATE void add_big_file(world_t *world);

PRIVATE void open_world(world_t *world, BOOL compressed, BOOL with_loop)
{
    in_root("rm -rf journals node pictures disk; mkdir journals node pictures");
    minute_since = 1;
    keep_disk = world->power_cuts;
    if(keep_disk) {
        jn_on_disk = json_object();
    }
    if(with_loop) {
        yev_loop_create(0, 2024, 10, 0, &yev_loop);
    }
    world->tranger = fill_random_store(world->encrypted, compressed);
    for(int i = 0; i < IN_PLACE_ROWS; i++) {
        append(world->tranger, "tracks", "IN_PLACE", DAY1);
    }
    for(int i = 0; i < world->big_files; i++) {
        add_big_file(world);
    }
    open_store_and_journal(world);
    open_sender(world);
    open_keeper(world);
}

PRIVATE void close_world(world_t *world)
{
    one_unit = FALSE;
    if(world->power_cuts) {
        JSON_DECREF(jn_on_disk)
    }
    keep_disk = FALSE;
    tr2_close_replica_sender(world->sender);
    tr2_close_replica_keeper(world->keeper);
    clear_way(&world->to_keeper);
    clear_way(&world->to_sender);
    tranger2_close_journal(world->journal);
    close_store(world->tranger);
    if(yev_loop) {
        yev_loop_run_once(yev_loop);
        yev_loop_destroy(yev_loop);
        yev_loop = 0;
    }
}

PRIVATE BOOL replica_with_writes(
    const char *what,
    uint32_t with_seed,
    int turns,
    BOOL encrypted,
    json_int_t max_bytes,
    BOOL troubles
)
{
    uint64_t t0 = time_in_milliseconds_monotonic();
    seed = with_seed;
    world_t world = {
        .what = what,
        .encrypted = encrypted,
        .max_bytes = max_bytes,
        .troubles = !troubles? 0: with_seed % 3 == 0? 7: 30,
        .with_pictures = with_seed % 4 != 0? TRUE: FALSE,
        .checks = TRUE,
        .power_cuts = (with_seed % 4 == 2 && with_seed % 3 != 0)? TRUE: FALSE
    };
    open_world(&world, with_seed % 2? TRUE: FALSE, with_seed % 3 == 0? TRUE: FALSE);
    int writes = 1 + pick(6);       // of 200
    for(int turn = 0; turn < turns && !world.broken; turn++) {
        int dice = pick(200);
        if(dice < writes) {
            write_something(&world);
        } else if(dice < 12) {
            one_turn(&world, 1);
        } else if(world.troubles > 0 && dice == 199) {
            int trouble = pick(world.troubles);
            if(trouble < 3) {
                cut_link(&world);
            } else if(trouble < 6) {
                kill_keeper(&world);
            } else if(trouble == 6) {
                start_store_again(&world);
            }
        } else {
            int what = dice < 60? 0: dice < 90? 2: dice < 115? 3: dice < 160? 4: dice < 172? 5: dice < 185? 6: 7;
            for(int times = what == 0? 1: 1 + pick(12); times > 0 && !world.broken; times--) {
                one_turn(&world, what);
            }
        }
    }
    if(!world.broken) {
        to_the_end(&world, TRUE);
    }
    close_world(&world);
    if(show) {
        printf("  %d ms, seed %u%s: %d instants, %d rounds, %d bases, %d cuts, %d kills (%d in a rename), %d starts, "
            "%d checks of %d files (%d changed in all their looks)\n",
            (int)(time_in_milliseconds_monotonic() - t0), with_seed, encrypted? ", encrypted": "",
            world.instants, world.rounds, world.bases, world.cuts, world.kills, world.renames, world.starts,
            world.checked, world.looked, world.changing);
    }
    return world.broken? FALSE: TRUE;
}

/***************************************************************************
 *              Cases
 ***************************************************************************/
PRIVATE int test_random(int argc, char *argv[])
{
    int result = 0;
    set_expected_results("1. the replica is the store of its instant", NULL, NULL, NULL, 1);
    if(argc > 1) {
        for(int i = 1; i < argc; i++) {
            uint32_t with_seed = (uint32_t)atoi(argv[i]);
            result += expect_int("1. the replica", replica_with_writes("1", with_seed, 8000,
                with_seed % 5 == 0, with_seed % 2? BIG: (with_seed % 4? 400*1024: 60*1024), TRUE), TRUE);
        }
    } else {
        for(uint32_t with_seed = 1; with_seed <= 6; with_seed++) {
            result += expect_int("1. the replica", replica_with_writes("1", with_seed, 8000,
                with_seed % 5 == 0, with_seed % 2? BIG: (with_seed % 4? 400*1024: 60*1024), TRUE), TRUE);
        }
    }
    result += test_json(NULL);
    return result;
}

PRIVATE int test_controls(void)
{
    static const char *kinds[] = {"", "changed", "replaced", "renamed", "opened"};
    int result = 0;
    set_expected_results("2. the controls: one kind of what the store says is dropped", NULL, NULL, NULL, 1);
    show = FALSE;
    for(drop_t kind = DROP_CHANGED; kind <= DROP_OPENED; kind++) {
        drop = kind;
        BOOL good = replica_with_writes(kinds[kind], 1, 4000, FALSE, BIG, FALSE);
        drop = SAY_ALL;
        result += expect_int(kinds[kind], good, FALSE);
    }
    show = TRUE;
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Bring frames to the keeper until the one that goes has `cmd`, and bytes from
 *  `offset`. The file that is being read is cut then
 ***************************************************************************/
PRIVATE void cut_while_read(world_t *world, const char *wanted)
{
    char path[PATH_MAX];
    static char bf[4000];
    build_path(path, sizeof(path), path_store, "tracks", "keys", "CUT", "2000-01-01.json", NULL);
    for(int turn = 0; turn < 400000 && !world->broken; turn++) {
        size_t size;
        tr2_ship_t state;
        json_t *jn_frame = world->to_keeper.n < MAX_FRAMES?
            tr2_replica_sender_frame(world->sender, bf, sizeof(bf), &size, SLICE_MS, &state): NULL;
        if(jn_frame) {
            BOOL it_is = (strcmp(json_string_value(json_object_get(jn_frame, "cmd")), wanted) == 0 &&
                json_integer_value(json_object_get(jn_frame, "offset")) >= 100*1000)? TRUE: FALSE;
            send_frame(&world->to_keeper, jn_frame, bf, size);
            if(it_is) {
                if(truncate(path, 1000) < 0) {
                    went_wrong(world, "the file to cut", path);
                }
                tranger2_file_replaced(path);
                return;
            }
        }
        for(int what = 3; what < 7; what++) {
            one_turn(world, what);
        }
        one_turn(world, 0);
    }
    went_wrong(world, "the file to cut", "it is not read");
}

PRIVATE void add_big_file(world_t *world)
{
    static char text[60*1000];
    memset(text, 'x', sizeof(text) - 1);
    for(int i = 0; i < 4; i++) {
        md2_record_ex_t md = {0};
        tranger2_append_record(world->tranger, "tracks", DAY1, 0, &md,
            json_pack("{s:s, s:I, s:s}", "id", "CUT", "tm", (json_int_t)DAY1, "text", text));
    }
}

PRIVATE void some_turns(world_t *world, int turns)
{
    for(int turn = 0; turn < turns && !world->broken; turn++) {
        one_turn(world, turn % 8);
    }
}

PRIVATE int test_troubles(void)
{
    #define IN_TREE "cd node/store/tree-*/store/tracks/keys/K000 && "
    #define NEW_BASE "The replica of a store is not what the rounds of its journal say: it needs another base"
    #define BAD_JOURNAL "The journal of a store is damaged: its replica needs the base of a later one"
    static const struct {
        const char *what;
        const char *command;        // that spoils it
        BOOL with_kill;             // the keeper opens it again before it takes the next round
        BOOL journal;               // the yuno starts again after it
        int failures;
        int bases;                  // more than the first one
        const char *error;
        BOOL all_bytes;             // its files are not there
    } cases[] = {
        {"a file with more bytes", IN_TREE "echo >> 2000-01-01.md2", FALSE, FALSE, 1, 1, NEW_BASE, FALSE},
        {"a file with less bytes", IN_TREE "truncate -s -1 2000-01-01.md2", FALSE, FALSE, 1, 1, NEW_BASE, FALSE},
        {"a file with less bytes, after an open", IN_TREE "truncate -s -1 2000-01-01.md2", TRUE, FALSE, 1, 1, NEW_BASE, FALSE},
        {"a file that is not there", IN_TREE "rm 2000-01-01.md2", FALSE, FALSE, 1, 1, NEW_BASE, FALSE},
        {"a file that is not there, after an open", IN_TREE "rm 2000-01-01.md2", TRUE, FALSE, 1, 1, NEW_BASE, FALSE},
        {"a file that is a directory", IN_TREE "rm 2000-01-01.md2 && mkdir 2000-01-01.md2", FALSE, FALSE, 1, 1, NEW_BASE, FALSE},
        {"a file that is a link", IN_TREE "mv 2000-01-01.md2 a && ln -s a 2000-01-01.md2", FALSE, FALSE, 1, 1, NEW_BASE, FALSE},
        {"its replica.json is damaged", "echo '{' > node/store/replica.json", TRUE, FALSE, 0, 1, NULL, FALSE},
        {"its replica.json is not there", "rm node/store/replica.json", TRUE, FALSE, 0, 1, NULL, FALSE},
        {"only its tree is there", "mv node/store/tree-1 . && rm -r node/store && mkdir node/store && "
            "mv tree-1 node/store", TRUE, FALSE, 0, 1, NULL, FALSE},
        {"its tree is not there", "rm -r node/store/tree-*", TRUE, FALSE, 1, 1, NEW_BASE, TRUE},
        {"the journal is damaged", "sed -i '2,$ s/^/x/' journals/store/*/000001.rounds", FALSE, TRUE, 1, 1, BAD_JOURNAL, FALSE},
        {"the journal is not there", "rm -r journals/store", FALSE, TRUE, 0, 1, NULL, FALSE},
    };
    int result = 0;
    for(size_t n = 0; n < 2*ARRAY_SIZE(cases); n++) {
        size_t i = n/2;
        BOOL kill = n % 2? TRUE: FALSE;
        if(kill && (cases[i].failures == 0 || cases[i].journal)) {
            continue;
        }
        world_t world = {.what = cases[i].what, .max_bytes = BIG, .with_pictures = TRUE};
        uint64_t t0 = time_in_milliseconds_monotonic();
        char title[200];
        snprintf(title, sizeof(title), "3. %s%s", cases[i].what, kill? ", and a kill when it sees it": "");
        json_t *jn_errors = cases[i].error? json_pack("[{s:s}]", "msg", cases[i].error): NULL;
        if(kill) {      // it sees it again, or replica.json said it in time
            set_expected_results_unordered(title, jn_errors, NULL, NULL, 1);
        } else {
            set_expected_results(title, jn_errors, NULL, NULL, 1);
        }
        seed = 7;
        open_world(&world, FALSE, i % 3 == 0? TRUE: FALSE);
        to_the_end(&world, FALSE);
        result += expect_int("3. the replica", world.broken, FALSE);
        world.can_fail = TRUE;
        world.kill_at_failure = kill;
        int bases = world.bases;
        result += expect_int("3. its first base has all the files", world.base_bytes > 100*1000, TRUE);
        world.base_bytes = 0;
        append(world.tranger, "tracks", "K000", DAY1);
        if(cases[i].journal) {
            tranger2_journal_round(world.journal);
            take_picture(&world);
        }
        result += expect_int("3. it is spoiled", in_root(cases[i].command), 0);
        if(cases[i].journal) {
            cut_link(&world);
            for(int turn = 0; turn < 200 && world.failures == 0; turn++) {
                some_turns(&world, 8);
            }
            tranger2_close_journal(world.journal);
            time_t t = time(NULL);
            while(time(NULL) == t) {    // the number of an epoch is its second, and this journal knows no other
                usleep(10*1000);
            }
            open_store_and_journal(&world);
        }
        to_the_end(&world, cases[i].with_kill);
        result += expect_int("3. it is good again", world.broken, FALSE);
        if(!cases[i].all_bytes) {
            result += expect_int("3. only the files that are not good are sent", world.base_bytes < 20*1000, TRUE);
        }
        if(kill) {
            result += expect_int("3. it failed", world.failures > 0, TRUE);
        } else {
            result += expect_int("3. it failed", world.failures, cases[i].failures);
            result += expect_int("3. with another base", world.bases - bases, cases[i].bases);
        }
        close_world(&world);
        printf("  %d ms, %d bytes of files: %s\n", (int)(time_in_milliseconds_monotonic() - t0), (int)world.base_bytes, world.why);
        result += test_json(NULL);
    }
    return result;
}

/***************************************************************************
 *  Until the keeper has what was written now
 ***************************************************************************/
PRIVATE void round_arrives(world_t *world)
{
    tranger2_journal_round(world->journal);
    take_picture(world);
    for(int turn = 0; turn < 40000; turn++) {
        some_turns(world, 8);
        json_t *jn_report = tr2_replica_keeper_report(world->keeper);
        json_int_t round = kw_get_int(0, jn_report, "round", 0, KW_REQUIRED);
        JSON_DECREF(jn_report)
        if(round == world->picture_round) {
            break;
        }
    }
}

/***************************************************************************
 *  The disk of the keeper, its logs, and a file of the store that is cut
 ***************************************************************************/
PRIVATE int test_disks(void)
{
    int result = 0;
    set_expected_results("3. the disk is full, and it fails", json_pack("[{s:s}]", "msg", NEW_BASE), NULL, NULL, 1);
    world_t world = {.what = "the disk", .max_bytes = BIG, .with_pictures = TRUE, .can_fail = TRUE};
    seed = 11;
    open_world(&world, FALSE, FALSE);
    is_full = TRUE;
    for(int turn = 0; turn < 5000 && world.failures == 0; turn++) {
        some_turns(&world, 8);
    }
    result += expect_int("3. a base with no room fails", world.failures > 0, TRUE);
    result += expect_int("3. and it says it", strstr(world.why, "room")? 1: 0, 1);
    result += expect_int("3. in its report too", world.no_space, TRUE);
    is_full = FALSE;
    to_the_end(&world, FALSE);
    result += expect_int("3. with room, it is good", world.broken, FALSE);

    int failures = world.failures;
    is_full = TRUE;
    append(world.tranger, "tracks", "K000", DAY1);
    for(int turn = 0; turn < 5000 && world.failures == failures; turn++) {
        some_turns(&world, 8);
    }
    result += expect_int("3. a round with no room fails", world.failures > failures, TRUE);
    result += expect_int("3. and it says it", strstr(world.why, "no room")? 1: 0, 1);
    result += expect_int("3. in its report too", world.no_space, TRUE);
    is_full = FALSE;
    to_the_end(&world, FALSE);
    result += expect_int("3. with room, it is good", world.broken, FALSE);

    for(int which = 1; which <= 3; which++) {      // the log, the tree with replica.json, its name
        failures = world.failures;
        append(world.tranger, "tracks", "K000", DAY1);
        sync_to_fail = which;
        for(int turn = 0; turn < 4000 && world.failures == failures; turn++) {
            one_turn(&world, turn % 8);
        }
        sync_to_fail = 0;
        result += expect_int("3. a write that fails", world.failures > failures, TRUE);
        to_the_end(&world, FALSE);
        result += expect_int("3. later it is good", world.broken, FALSE);
    }
    int bases = world.bases;

    /*
     *  Three rounds that wait in the log, and one byte of the second one. The first of
     *  the four goes to the tree at once, as it is the first one after an open
     */
    world.is_end = FALSE;
    world.is_slow = TRUE;
    kill_keeper(&world);
    for(int i = 0; i < 4; i++) {
        append(world.tranger, "tracks", "K000", DAY1);
        round_arrives(&world);
    }
    json_t *jn_report = tr2_replica_keeper_report(world.keeper);
    json_int_t log_bytes = kw_get_int(0, jn_report, "log_bytes", 0, KW_REQUIRED);
    result += expect_int("3. the rounds wait", log_bytes > 3000, TRUE);
    result += expect_int("3. until its time", tr2_replica_keeper_wait_ms(world.keeper) > 900*1000, TRUE);
    result += expect_int("3. the last one is here",
        kw_get_int(0, jn_report, "round", 0, KW_REQUIRED), world.picture_round);
    JSON_DECREF(jn_report)
    char command[200];
    snprintf(command, sizeof(command),
        "printf '\\377' | dd of=$(ls node/store/log/*.log) bs=1 seek=%d conv=notrunc 2>/dev/null", (int)log_bytes/2);
    result += expect_int("3. a byte of the log", in_root(command), 0);
    world.is_slow = FALSE;
    world.is_end = TRUE;
    kill_keeper(&world);
    for(int turn = 0; turn < 20; turn++) {
        one_turn(&world, 4);
    }
    jn_report = tr2_replica_keeper_report(world.keeper);
    result += expect_int("3. a round that is damaged is not one",
        world.picture_round - kw_get_int(0, jn_report, "round", 0, KW_REQUIRED), 2);
    JSON_DECREF(jn_report)
    to_the_end(&world, FALSE);
    result += expect_int("3. it is good again", world.broken, FALSE);
    result += expect_int("3. with no other base", world.bases, bases);

    /*
     *  The number of a header that no sum looks at: its list does not begin there
     */
    world.is_end = FALSE;
    world.is_slow = TRUE;
    kill_keeper(&world);
    for(int i = 0; i < 2; i++) {
        append(world.tranger, "tracks", "K000", DAY1);
        round_arrives(&world);
    }
    result += expect_int("3. a header of the log",
        in_root("sed -i 's/\"list\":\\([0-9]*\\)[0-9]/\"list\":\\1 /' node/store/log/*.log"), 0);     // less: more can be no header
    world.is_slow = FALSE;
    kill_keeper(&world);
    to_the_end(&world, FALSE);
    result += expect_int("3. it is good again", world.broken, FALSE);
    result += expect_int("3. with another base", world.bases, bases + 1);

    /*
     *  A base is asked for while a round waits for a long time: it goes to the tree first.
     *  Later a log of before is there again, with the number of the next one
     */
    world.is_end = FALSE;
    world.is_slow = TRUE;
    kill_keeper(&world);
    for(int i = 0; i < 2; i++) {
        append(world.tranger, "tracks", "K000", DAY1);
        some_turns(&world, 800);
    }
    result += expect_int("3. a log waits", in_root("cp node/store/log/*.log stale"), 0);
    start_store_again(&world);
    for(int turn = 0; turn < 40000 && world.seen_epoch != world.picture_epoch; turn++) {
        one_turn(&world, turn % 8);
    }
    result += expect_int("3. it has the base", world.seen_epoch == world.picture_epoch, TRUE);
    world.is_slow = FALSE;
    kill_keeper(&world);
    to_the_end(&world, FALSE);
    bases = world.bases;
    result += expect_int("3. the log of before", in_root("mv stale node/store/log/"
        "$(printf %08d $(sed -n 's/.*\"log\": *\\([0-9]*\\).*/\\1/p' node/store/replica.json)).log"), 0);
    kill_keeper(&world);
    to_the_end(&world, FALSE);
    result += expect_int("3. it is not of this replica", world.broken, FALSE);
    result += expect_int("3. with no other base", world.bases, bases);

    /*
     *  The sender is behind: the file of a round is another one now, with more bytes, and
     *  a later round says it
     */
    world.small_rounds = TRUE;
    cut_link(&world);
    failures = world.failures;
    add_big_file(&world);
    append(world.tranger, "tracks", "K000", DAY1);
    tranger2_journal_round(world.journal);
    take_picture(&world);
    tranger2_delete_key(world.tranger, "tracks", "K000");
    for(int i = 0; i < 40; i++) {
        append(world.tranger, "tracks", "K000", DAY1);
    }
    tranger2_journal_round(world.journal);
    take_picture(&world);
    to_the_end(&world, FALSE);
    result += expect_int("3. a file that is another one now", world.broken, FALSE);
    result += expect_int("3. it is not a failure", world.failures, failures);

    /*
     *  A file of the store that is cut while it is read, in a round and in a base
     */
    failures = world.failures;
    add_big_file(&world);
    tranger2_journal_round(world.journal);
    take_picture(&world);
    cut_while_read(&world, "replica-bytes");
    to_the_end(&world, FALSE);
    result += expect_int("3. a file that was cut, in a round", world.broken, FALSE);
    result += expect_int("3. it is not a failure", world.failures, failures);
    close_world(&world);

    world_t world2 = {.what = "a file that is cut in a base", .max_bytes = BIG, .with_pictures = TRUE};
    seed = 11;
    open_world(&world2, FALSE, FALSE);
    add_big_file(&world2);
    cut_while_read(&world2, "replica-data");
    to_the_end(&world2, FALSE);
    result += expect_int("3. a file that was cut, in a base", world2.broken, FALSE);
    close_world(&world2);
    result += test_json(NULL);
    return result;
}

PRIVATE void log_to_tree(world_t *world)
{
    for(uint64_t t = start_msectimer(5000); has_log(world) && !test_msectimer(t);) {
        tr2_replica_keeper_step(world->keeper, SLICE_MS);
    }
}

/***************************************************************************
 *  One round in the log, and nothing in the tree
 ***************************************************************************/
PRIVATE void round_in_log(world_t *world)
{
    tranger2_journal_round(world->journal);
    take_picture(world);
    for(int turn = 0; turn < 20000 && !world->broken; turn++) {
        json_t *jn_report = tr2_replica_keeper_report(world->keeper);
        BOOL is_here = kw_get_int(0, jn_report, "round", 0, KW_REQUIRED) == world->picture_round? TRUE: FALSE;
        JSON_DECREF(jn_report)
        if(is_here) {
            return;
        }
        one_turn(world, 2 + turn % 6);
    }
    went_wrong(world, "a round", "it does not get to the log");
}

/***************************************************************************
 *  A keeper with no link gets to the last round that it said that it had, also when it
 *  is killed again meanwhile
 ***************************************************************************/
PRIVATE BOOL recovers(world_t *world, const char *picture)
{
    char why[TR2_SHIP_WHY_SIZE];
    tr2_replica_keeper_cfg_t cfg = {.window = 100*1024, .checkpoint_ms = 1, .checkpoint_bytes = 1024};
    int units_left = pick(3) == 0? 1 + pick(60): 0;
    tr2_replica_keeper_t *keeper = tr2_open_replica_keeper(0, path_node, "store", &cfg, why);
    tr2_ship_t ret = TR2_SHIP_BUSY;
    for(int i = 0; keeper && i < 100000 && ret == TR2_SHIP_BUSY; i++) {
        one_unit = TRUE;
        ret = tr2_replica_keeper_step(keeper, SLICE_MS);
        if(units_left > 0 && --units_left == 0) {
            tr2_close_replica_keeper(keeper);
            keeper = tr2_open_replica_keeper(0, path_node, "store", &cfg, why);
        }
    }
    one_unit = FALSE;
    if(!keeper || ret != TR2_SHIP_IDLE) {
        return FALSE;
    }
    char tree[PATH_MAX];
    json_t *jn_report = tr2_replica_keeper_report(keeper);
    BOOL good = (kw_get_int(0, jn_report, "round", 0, KW_REQUIRED) == world->picture_round &&
        kw_get_int(0, jn_report, "log_bytes", 1, KW_REQUIRED) == 0 &&
        tr2_replica_keeper_wait_ms(keeper) == -1 &&
        empty_string(kw_get_str(0, jn_report, "cause", "", KW_REQUIRED)))? TRUE: FALSE;
    snprintf(tree, sizeof(tree), "%s", kw_get_str(0, jn_report, "tree", "", KW_REQUIRED) + strlen(path_test) + 1);
    if(!good) {
        char *text = json_dumps(jn_report, JSON_COMPACT);
        printf("  %s\n", text);
        GBMEM_FREE(text)
    }
    JSON_DECREF(jn_report)
    tr2_close_replica_keeper(keeper);
    return (good && is_same(picture, tree))? TRUE: FALSE;
}

PRIVATE int test_every_crash(void)
{
    int result = 0;
    uint64_t t0 = time_in_milliseconds_monotonic();
    set_expected_results("3. a crash at each step", NULL, NULL, NULL, 1);
    world_t world = {.what = "each step", .max_bytes = BIG, .with_pictures = TRUE};
    seed = 19;
    open_world(&world, FALSE, FALSE);
    json_t *tranger = world.tranger;
    for(int i = 0; i < 3; i++) {
        append(tranger, "tracks", "REMOVED", DAY1);
        append(tranger, "tracks", "AGAIN", DAY1);
        append(tranger, "alarms", "MOVED", DAY1);
    }
    tranger2_backup_topic(tranger, "alarms", 0, 0, TRUE, 0);
    append(tranger, "alarms", "MOVED", DAY1);
    append(tranger, "volatile", "MOVED", DAY1);
    tranger2_backup_topic(tranger, "volatile", 0, 0, TRUE, 0);
    append(tranger, "volatile", "MOVED", DAY1);     // only the tree has it: it goes with its topic, where a backup was
    to_the_end(&world, FALSE);
    world.is_end = FALSE;
    world.is_slow = TRUE;
    kill_keeper(&world);
    append(tranger, "tracks", "K000", DAY1);
    round_in_log(&world);
    log_to_tree(&world);

    append(tranger, "tracks", "K000", DAY1);
    append(tranger, "tracks", "REMOVED", DAY1);
    append(tranger, "tracks", "AGAIN", DAY1);
    append(tranger, "alarms", "MOVED", DAY1);
    append(tranger, "volatile", "MOVED", DAY1);
    append(tranger, "volatile", "BEFORE", DAY1);
    round_in_log(&world);
    tranger2_backup_topic(tranger, "alarms", 0, 0, TRUE, 0);
    for(int i = 1; i < 6; i++) {
        tranger2_set_user_flag(tranger, "tracks", "IN_PLACE", DAY1, (uint64_t)(20*i), 1u << i, TRUE);
    }
    append(tranger, "alarms", "NEW", DAY1);
    append(tranger, "tracks", "REMOVED", DAY1);
    append(tranger, "tracks", "AGAIN", DAY1);
    round_in_log(&world);
    append(tranger, "alarms", "NEW", DAY1);
    append(tranger, "tracks", "K000", DAY1);
    tranger2_delete_key(tranger, "tracks", "REMOVED");
    tranger2_delete_key(tranger, "tracks", "AGAIN");
    append(tranger, "tracks", "AGAIN", DAY1);
    round_in_log(&world);
    tranger2_backup_topic(tranger, "alarms", 0, 0, TRUE, 0);
    tranger2_backup_topic(tranger, "volatile", 0, 0, TRUE, 0);
    append(tranger, "tracks", "AGAIN", DAY1);
    add_big_file(&world);       // with it the log goes to the tree
    keep_disk = TRUE;
    jn_on_disk = json_object();
    __wrap_syncfs(-1);
    in_root("rm -rf crash; mkdir crash");
    round_in_log(&world);

    int copies = 0;
    json_t *jn_disks = json_array();
    char command[300];
    while(has_log(&world) && copies < 2000) {
        snprintf(command, sizeof(command), "mkdir crash/%d && cp -a node disk crash/%d", copies, copies);
        in_root(command);
        json_array_append_new(jn_disks, names_on_disk());
        copies++;
        one_unit = TRUE;
        if(tr2_replica_keeper_step(world.keeper, SLICE_MS) == TR2_SHIP_FAILED) {
            break;
        }
    }
    result += expect_int("3. the log went to the tree", has_log(&world), FALSE);
    char picture[200];
    snprintf(picture, sizeof(picture), "pictures/%lld-%lld",
        (long long)world.picture_epoch, (long long)world.picture_round);
    close_world(&world);
    result += expect_int("3. all is good", world.broken, FALSE);

    int wrong = 0;
    for(int i = 0; i < 2*copies && wrong < 3; i++) {
        snprintf(command, sizeof(command), "rm -rf node disk; cp -a crash/%d/node crash/%d/disk .", i/2, i/2);
        in_root(command);
        if(i % 2) {
            cut_the_power(json_incref(json_array_get(jn_disks, (size_t)i/2)));
        }
        if(!recovers(&world, picture)) {
            printf("  the step %d%s\n", i/2, i % 2? ", and its disk lost bytes": "");
            wrong++;
        }
    }
    JSON_DECREF(jn_disks)
    JSON_DECREF(jn_on_disk)
    in_root("rm -rf crash");
    result += expect_int("3. after a crash it is not good", wrong, 0);
    result += expect_int("3. there are many steps", copies > 50, TRUE);
    printf("  %d ms: a crash at each one of %d steps\n", (int)(time_in_milliseconds_monotonic() - t0), copies);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  No round is said to be in the disk before it is there
 ***************************************************************************/
PRIVATE int test_ack(void)
{
    int result = 0;
    set_expected_results("3. the ack of a round", NULL, NULL, NULL, 1);
    world_t world = {.what = "the ack", .max_bytes = BIG, .with_pictures = TRUE};
    seed = 23;
    open_world(&world, FALSE, TRUE);
    to_the_end(&world, FALSE);
    json_int_t round = world.stored_round;
    append(world.tranger, "tracks", "K000", DAY1);
    tranger2_journal_round(world.journal);
    take_picture(&world);
    for(int turn = 0; turn < 3000; turn++) {
        one_turn(&world, turn % 7);     // the loop does not run
    }
    json_t *jn_report = tr2_replica_sender_report(world.sender);
    result += expect_int("3. the loop did not say it", world.stored_round, round);
    result += expect_int("3. the sender does not have it", kw_get_int(0, jn_report, "stored_round", 0, KW_REQUIRED), round);
    JSON_DECREF(jn_report)
    to_the_end(&world, FALSE);
    result += expect_int("3. it is good", world.broken, FALSE);
    close_world(&world);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Only the keeper writes in the tree of a replica, also when a crash left it with
 *  one of its two files. A follower can read it
 ***************************************************************************/
PRIVATE json_int_t size_of(const char *rel)
{
    char path[PATH_MAX];
    struct stat st;
    build_path(path, sizeof(path), path_test, rel, NULL);
    return stat(path, &st) < 0? 0: (json_int_t)st.st_size;
}

PRIVATE int test_undone(void)
{
    #define CUT "rm -rf store && mv before store && rm -rf journals/*"
    #define CONTENT "store/tracks/keys/UNDONE/2000-01-01.json"
    #define NEXT_CONTENT "store/tracks/keys/UNDONE/2000-01-02.json"
    static const struct {
        const char *what;
        const char *cut;            // NULL: a start with no power cut
        int records_before;         // of the key, that both have
        int records_after;          // that the store writes when it is back
        int files;
        int records;                // that the replica had more
        BOOL same_sizes;            // only the times are other ones
        BOOL next_day;              // the replica had them in another file
        BOOL last_day;              // and the store writes in one after it
    } cases[] = {
        {"the store has less", CUT, 3, 0, 1, 4, FALSE, FALSE, FALSE},
        {"the store wrote other ones", CUT, 2, 9, 1, 4, FALSE, FALSE, FALSE},
        {"the store wrote other ones, with the same sizes", CUT, 3, 5, 1, 4, TRUE, FALSE, FALSE},
        {"the store wrote the same number", CUT, 1, 4, 1, 4, FALSE, FALSE, FALSE},
        {"a file with no bytes", CUT " && truncate -s 0 store/tracks/keys/UNDONE/*", 1, 0, 1, 5, FALSE, FALSE, FALSE},
        {"a file that is not there", CUT, 3, 0, 1, 4, FALSE, TRUE, FALSE},
        {"a file that is not there, and the store writes in the one before", CUT, 3, 2, 1, 4, FALSE, TRUE, FALSE},
        {"a file that is not there, and the store writes in one after it", CUT, 3, 2, 1, 4, FALSE, TRUE, TRUE},
        {"a key that was made again with an older file", "rm -rf journals/* store/tracks/keys/UNDONE", 3, 2, 0, 0, TRUE, TRUE, FALSE},
        {"a key that the store does not have", CUT, 0, 0, 0, 0, FALSE, FALSE, FALSE},
        {"another key with its name", CUT, 0, 1, 0, 0, FALSE, FALSE, FALSE},
        {"a purge of the older one", "rm -rf journals/* store/tracks/keys/UNDONE/2000-01-01.*", 3, 2, 0, 0, FALSE, TRUE, TRUE},
        {"a purge of the two", "rm -rf journals/* store/tracks/keys/UNDONE/2000-01-0[12].*", 3, 2, 0, 0, FALSE, TRUE, TRUE},
        {"a start with no power cut", "rm -rf journals/*", 3, 2, 0, 0, FALSE, FALSE, FALSE},
    };
    int result = 0;
    for(size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        char title[200];
        const char *content = cases[i].next_day? NEXT_CONTENT: CONTENT;
        snprintf(title, sizeof(title), "3. a power cut: %s", cases[i].what);
        json_t *jn_logs = json_array();
        for(int nth = 0; nth < (cases[i].files? 2: 0); nth++) {
            json_array_append_new(jn_logs, json_pack("{s:s}",
                "msg", "The replica of a store had more than its store has now: it goes too"));
        }
        set_expected_results(title, jn_logs, NULL, NULL, 1);
        world_t world = {.what = cases[i].what, .max_bytes = BIG};
        seed = 41 + (uint32_t)i;
        open_world(&world, i % 2? TRUE: FALSE, i == 1? TRUE: FALSE);
        for(int n = 0; n < cases[i].records_before; n++) {
            append(world.tranger, "tracks", "UNDONE", DAY1);
        }
        for(int nth = 0; nth < (cases[i].files? 2: 1); nth++) {      // the second one says only what is of it
            in_root("rm -rf before && cp -a store before");
            json_int_t size = cases[i].cut && strstr(cases[i].cut, "truncate")? 0: size_of(content);
            uint32_t seed_before = seed;
            for(int n = 0; n < 4; n++) {
                append(world.tranger, "tracks", "UNDONE", cases[i].next_day? DAY1 + ONE_DAY: DAY1);
            }
            size = size_of(content) - size;
            tranger2_set_user_flag(world.tranger, "tracks", "IN_PLACE", DAY1, IN_PLACE_ROWS, 1, TRUE);  // it is no record
            to_the_end(&world, FALSE);
            world.is_end = FALSE;
            cut_link(&world);
            while((json_int_t)time_in_seconds() <= world.picture_epoch) {
                usleep(20*1000);        // an epoch is a second
            }
            when_closed = cases[i].cut;
            start_store_again(&world);
            if(cases[i].same_sizes) {
                seed = seed_before;
            }
            for(int n = 0; n < cases[i].records_after; n++) {
                append(world.tranger, "tracks", "UNDONE",
                    cases[i].last_day? DAY1 + 2*ONE_DAY: cases[i].same_sizes? DAY1 + 60: DAY1);
            }
            to_the_end(&world, FALSE);
            json_t *jn_report = tr2_replica_keeper_report(world.keeper);
            result += expect_int("3. the files", (int)kw_get_int(0, jn_report, "undone_files", -1, KW_REQUIRED), cases[i].files);
            result += expect_int("3. the records", (int)kw_get_int(0, jn_report, "undone_records", -1, KW_REQUIRED),
                nth == 0? cases[i].records: 4);
            result += expect_int("3. the bytes", (int)kw_get_int(0, jn_report, "undone_bytes", -1, KW_REQUIRED),
                cases[i].files? (int)size: 0);
            result += expect_int("3. the time", kw_get_int(0, jn_report, "undone_t", -1, KW_REQUIRED) > 0, cases[i].files > 0);
            JSON_DECREF(jn_report)
        }
        result += expect_int("3. it is good", world.broken, FALSE);
        close_world(&world);
        result += test_json(NULL);
    }
    return result;
}

PRIVATE int test_finish(void)
{
    int result = 0;
    int longer = 0;
    int empty = 0;
    int with_base = 0;
    int ends = 0;
    uint64_t t0 = time_in_milliseconds_monotonic();
    set_expected_results("3. a replica takes no more rounds", NULL, NULL, NULL, 1);
    for(uint32_t i = 1; i <= 3 && result == 0; i++) {
        world_t world = {.what = "it takes no more", .max_bytes = i == 2? 24*1024: BIG, .with_pictures = TRUE};
        char picture[200];
        char tree[PATH_MAX];
        seed = 1000 + i;
        open_world(&world, i % 2? TRUE: FALSE, i == 3? TRUE: FALSE);
        for(int nth = 0; nth < 16 && result == 0; nth++) {
            world.is_slow = nth % 4 != 0? TRUE: FALSE;
            cut_link(&world);
            kill_keeper(&world);
            if(nth == 3) {
                to_the_end(&world, FALSE);
            }
            world.is_end = FALSE;
            BOOL new_base = (i != 2 && nth > 3 && nth % 3 == 0)? TRUE: FALSE;
            if(new_base) {
                in_root("rm -rf journals/*");       // the store begins another epoch, with a base
                while((json_int_t)time(NULL) <= world.picture_epoch) {
                    usleep(20*1000);        // an epoch is a second
                }
                start_store_again(&world);
            }
            for(int turn = 200 + pick(new_base || nth < 3? 1000: 3000); turn > 0 && !world.broken; turn--) {
                int dice = pick(100);
                if(dice < 1) {
                    write_something(&world);
                } else if(dice < 5) {
                    one_turn(&world, 1);
                } else {
                    one_turn(&world, dice < 30? 0: 2 + pick(6));
                }
            }
            json_t *jn_before = tr2_replica_keeper_report(world.keeper);
            tr2_replica_keeper_finish(world.keeper);
            uint64_t t_end = start_msectimer(20*1000);      // with a loop it waits for the disk
            one_unit = FALSE;
            while(!tr2_replica_keeper_is_finished(world.keeper) && !test_msectimer(t_end)) {
                tr2_replica_keeper_step(world.keeper, SLICE_MS);
                if(yev_loop) {
                    yev_loop_run_once(yev_loop);
                }
            }
            json_t *jn_report = tr2_replica_keeper_report(world.keeper);
            json_int_t epoch = kw_get_int(0, jn_report, "epoch", 0, KW_REQUIRED);
            json_int_t round = kw_get_int(0, jn_report, "round", 0, KW_REQUIRED);
            json_int_t epoch_before = kw_get_int(0, jn_before, "epoch", 0, KW_REQUIRED);
            json_int_t round_before = kw_get_int(0, jn_before, "round", 0, KW_REQUIRED);
            const char *path = kw_get_str(0, jn_report, "tree", "", KW_REQUIRED);
            result += expect_int("3. it finished", tr2_replica_keeper_is_finished(world.keeper), TRUE);
            result += expect_int("3. nothing is left in its log", kw_get_int(0, jn_report, "log_bytes", 1, KW_REQUIRED), 0);
            result += expect_int("3. it does not lose an instant",
                epoch > epoch_before || (epoch == epoch_before && round >= round_before), TRUE);
            ends++;
            longer += kw_get_int(0, jn_before, "log_bytes", 0, KW_REQUIRED) > 0? 1: 0;
            with_base += (path[0] && strcmp(kw_get_str(0, jn_before, "state", "", KW_REQUIRED), "base") == 0)? 1: 0;
            if(!path[0]) {
                empty++;
            } else {
                snprintf(picture, sizeof(picture), "pictures/%lld-%lld", (long long)epoch, (long long)round);
                snprintf(tree, sizeof(tree), "%s", path + strlen(path_test) + 1);
                result += expect_int("3. it is the store of its instant", is_same(picture, tree), TRUE);
            }
            world.seen_epoch = epoch;
            world.seen_round = round;
            JSON_DECREF(jn_before)
            JSON_DECREF(jn_report)
            result += expect_int("3. it is good", world.broken, FALSE);
            if(result < 0) {
                printf("  the seed %u, the end %d\n", i, nth);
            }
        }
        world.is_slow = FALSE;
        cut_link(&world);       // it is not promoted: it goes on
        kill_keeper(&world);
        to_the_end(&world, FALSE);
        result += expect_int("3. it is good in the end", world.broken, FALSE);
        close_world(&world);
    }
    printf("  %d ms: %d ends, %d with a log, %d in a base, %d with no tree yet\n",
        (int)(time_in_milliseconds_monotonic() - t0), ends, longer, with_base, empty);
    result += expect_int("3. there are all of them", longer > 5 && with_base > 1 && empty > 0 && empty < ends/2, TRUE);
    result += test_json(NULL);
    return result;
}

PRIVATE int test_master_in_replica(void)
{
    static const char *commands[] = {
        "true", "mv node/store/replica.json .", "mv replica.json node/store/ && mv node/store/store.json ."
    };
    #define NO_MASTER "Cannot startup TimeRanger as master in the copy or in the replica of a store: restore the copy, or promote the replica"
    int result = 0;
    set_expected_results("3. a master in a replica",
        json_pack("[{s:s}, {s:s}, {s:s}]", "msg", NO_MASTER, "msg", NO_MASTER, "msg", NO_MASTER), NULL, NULL, 1);
    world_t world = {.what = "a master in a replica", .max_bytes = BIG, .with_pictures = TRUE};
    seed = 29;
    open_world(&world, FALSE, FALSE);
    to_the_end(&world, FALSE);
    json_t *jn_report = tr2_replica_keeper_report(world.keeper);
    char tree[PATH_MAX];
    snprintf(tree, sizeof(tree), "%s", kw_get_str(0, jn_report, "tree", "", KW_REQUIRED));
    JSON_DECREF(jn_report)
    char *name = strrchr(tree, '/');
    result += expect_int("3. the name of the tree", name && strcmp(name, "/store") == 0, TRUE);
    if(name) {
        *name = 0;
        for(size_t i = 0; i < ARRAY_SIZE(commands); i++) {
            result += expect_int("3. the files of the replica", in_root(commands[i]), 0);
            json_t *in_replica = open_store(tree, "store", TRUE, FALSE);
            result += expect_int("3. the tree of a replica, as master", in_replica? 1: 0, 0);
            if(in_replica) {
                tranger2_shutdown(in_replica);
            }
        }
        result += expect_int("3. its file is there again", in_root("mv store.json node/store/"), 0);
        json_t *in_replica = open_store(tree, "store", FALSE, FALSE);
        result += expect_int("3. the tree of a replica, as follower", in_replica? 1: 0, 1);
        if(in_replica) {
            tranger2_shutdown(in_replica);
        }
    }
    append(world.tranger, "tracks", "K000", DAY1);
    to_the_end(&world, FALSE);
    result += expect_int("3. it is good", world.broken, FALSE);
    close_world(&world);
    result += test_json(NULL);
    return result;
}

PRIVATE const char *say_bytes(tr2_replica_keeper_t *keeper, json_t *jn_frame, const char *data, size_t size);

/***************************************************************************
 *  A frame by hand. Return what the keeper answers: "" when nothing
 ***************************************************************************/
PRIVATE const char *say(tr2_replica_keeper_t *keeper, json_t *jn_frame)     // owned
{
    return say_bytes(keeper, jn_frame, NULL, 0);
}

PRIVATE const char *say_bytes(
    tr2_replica_keeper_t *keeper,
    json_t *jn_frame,   // owned
    const char *data,
    size_t size
)
{
    static char answer[TR2_SHIP_WHY_SIZE];
    answer[0] = 0;
    tr2_replica_keeper_take(keeper, jn_frame, data, size);
    JSON_DECREF(jn_frame)
    for(int i = 0; i < 100; i++) {
        tr2_replica_keeper_step(keeper, SLICE_MS);
        while((jn_frame = tr2_replica_keeper_frame(keeper))) {
            const char *msg = json_string_value(json_object_get(jn_frame, "msg"));
            snprintf(answer, sizeof(answer), "%s", msg? msg: json_string_value(json_object_get(jn_frame, "cmd")));
            JSON_DECREF(jn_frame)
        }
    }
    return answer;
}

PRIVATE json_t *begin_frame(const char *directory, const char *epoch)
{
    return json_pack("{s:s, s:i, s:{s:s, s:s, s:i, s:i, s:s}}",
        "cmd", "replica-begin", "try", 1, "manifest",
            "copy_id", epoch, "directory", directory, "files", 0, "bytes", 0,
            "database", strrchr(directory, '/') + 1);
}

PRIVATE int expect_answer(const char *what, const char *found, const char *expected)
{
    if(!strstr(found, expected) || (!expected[0] && found[0])) {
        printf("%sERROR%s --> %s: '%s', expected '%s'\n", On_Red BWhite, Color_Off, what, found, expected);
        return -1;
    }
    return 0;
}

PRIVATE int test_refused(void)
{
    static const char *names[] = {"", ".", "..", ".x", "a/b", "/tmp"};
    static const char *at = "replica-at";
    char why[TR2_SHIP_WHY_SIZE];
    int result = 0;
    set_expected_results("4. what is refused", json_pack("[{s:s}]", "msg",
        "Cannot send the replica of a store, its journal is not an absolute path, or its name is not good"), NULL, NULL, 1);
    in_root("rm -rf node; mkdir node");
    tr2_replica_keeper_cfg_t cfg = {.window = 100*1024, .checkpoint_ms = 1, .checkpoint_bytes = 1024, .max_sources = 1};
    for(size_t i = 0; i < ARRAY_SIZE(names); i++) {
        result += expect_int(names[i], tr2_open_replica_keeper(0, path_node, names[i], &cfg, why) == NULL, TRUE);
    }
    tr2_replica_keeper_t *keeper = tr2_open_replica_keeper(0, path_node, "one", &cfg, why);
    result += expect_answer("4. a frame with no begin", say(keeper, json_pack("{s:s}", "cmd", "replica-even")), "");
    result += expect_answer("4. its manifest", say(keeper, begin_frame("not/absolute", "100")), "its manifest");
    result += expect_answer("4. its epoch", say(keeper, begin_frame("/a/store", "../100")), "its manifest");
    result += expect_int("4. nothing is made", in_root("test ! -e node/one"), 0);
    result += expect_answer("4. a good one", say(keeper, begin_frame("/a/store", "100")), at);
    result += expect_answer("4. another directory", say(keeper, begin_frame("/b/store", "100")), "of another directory");
    result += expect_answer("4. after a refusal", say(keeper, json_pack("{s:s, s:i}", "cmd", "replica-even", "try", 1)), "");
    result += expect_answer("4. again", say(keeper, begin_frame("/a/store", "100")), at);
    result += expect_answer("4. of another try", say(keeper, json_pack("{s:s, s:i}", "cmd", "x", "try", 2)), "");
    result += expect_answer("4. what is it", say(keeper, json_pack("{s:s, s:i}", "cmd", "x", "try", 1)), "not for this moment");
    say(keeper, begin_frame("/a/store", "100"));
    result += expect_answer("4. a round with no base", say(keeper, json_pack("{s:s, s:i, s:i, s:i, s:i, s:i}",
        "cmd", "replica-round", "try", 1, "from_epoch", 0, "from_round", 0, "epoch", 100, "round", 1)), "not the next one");
    say(keeper, begin_frame("/a/store", "100"));
    result += expect_answer("4. the base of another one", say(keeper, json_pack("{s:s, s:i, s:s, s:i, s:i}",
        "cmd", "replica-base", "try", 1, "copy", "two/100", "epoch", 100, "round", 0)), "its base is not one");

    tr2_replica_keeper_t *keeper2 = tr2_open_replica_keeper(0, path_node, "two", &cfg, why);
    result += expect_answer("4. one too many", say(keeper2, begin_frame("/b/store", "100")), "no more are taken");
    result += expect_int("4. nothing is made", in_root("test ! -e node/two"), 0);
    tr2_close_replica_keeper(keeper2);
    tr2_close_replica_keeper(keeper);

    tr2_replica_sender_cfg_t sender_cfg = {.journal = "journals/store"};
    result += expect_int("4. the journal has no absolute path", tr2_open_replica_sender(0, &sender_cfg) == NULL, TRUE);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Rounds by hand, with a good sha256: the list of each one is of somebody who wants
 *  to write out of the replica, or is of no store
 ***************************************************************************/
PRIVATE const char *say_round(tr2_replica_keeper_t *keeper, json_int_t epoch, json_int_t round, const char *list)
{
    static const char *data = "0123456789";
    char stream[4000];
    char hex[SHA256_HEX_LEN + 1];
    snprintf(stream, sizeof(stream), "%s%s", data, list);
    sha256_hex(stream, strlen(stream), hex, sizeof(hex));
    const char *answer = say(keeper, json_pack("{s:s, s:i, s:I, s:I, s:I, s:I, s:i, s:i, s:i}",
        "cmd", "replica-round", "try", 1, "from_epoch", epoch, "from_round", round,
        "epoch", epoch, "round", round + 1, "t", 1, "files", 1, "bytes", 10));
    if(answer[0]) {
        return answer;
    }
    return say_bytes(keeper, json_pack("{s:s, s:i, s:i, s:{s:I, s:I, s:s, s:[i,i], s:b}}",
        "cmd", "replica-bytes", "try", 1, "offset", 0,
        "end", "size", (json_int_t)strlen(stream), "list", (json_int_t)strlen(data), "sha256", hex, "until", 0, 0, "even", 0),
        stream, strlen(stream));
}

PRIVATE int test_bad_lists(void)
{
    static const char *lists[] = {
        "[\"file\",\"../../../../out\",0,1,0,1,0,[]]",
        "[\"file\",\"/tmp/out\",0,1,0,1,0,[]]",
        "[\"file\",\"tracks/../../../../../out\",0,1,0,1,0,[]]",
        "[\"file\",\"\",0,1,0,1,0,[]]",
        "[\"file\",\"tracks/out\",0,11,0,1,0,[]]",
        "[\"file\",\"tracks/out\",0,2,0,1,9,[]]",
        "[\"file\",\"tracks/out\",0,1,0,1,-1,[]]",
        "[\"file\",\"tracks/out\",0,1,0,1,9223372036854775807,[]]",
        "[\"file\",\"tracks/out\",-5,1,0,1,0,[]]",
        "[\"file\",\"tracks/out\",2,1,0,1,0,[]]",
        "[\"file\",\"tracks/out\",0,9223372036854775807,0,1,0,[]]",
        "[\"file\",\"tracks/out\",0,1,0,1,0]",
        "[\"file\",\"tracks/out\",0,1,0,1,0,{}]",
        "[\"file\",\"tracks/out\",0,\"1\",0,1,0,[]]",
        "[\"file\",\"tracks/out\",5,6,0,0,0,[[-1,2]]]",
        "[\"file\",\"tracks/out\",5,6,0,0,0,[[4,2]]]",
        "[\"file\",\"tracks/out\",5,6,0,0,0,[[1,0]]]",
        "[\"file\",\"tracks/out\",50,51,0,0,0,[[1,10]]]",
        "[\"file\",\"tracks/out\",5,6,0,0,0,[5]]",
        "[\"removed\",\"..\"]",
        "[\"removed\",\"\"]",
        "[\"removed\"]",
        "[\"removed\",\".\"]",
        "[\"renamed\",\"tracks/keys/K000\",\"../../../../out\"]",
        "[\"renamed\",\"../../store.json\",\"tracks/out\"]",
        "[\"renamed\",\"tracks/keys/K000\"]",
        "[\"directory\",\"../../out\"]",
        "[\"directory\",\"tracks/out\"]\n[\"removed\",\"tracks/keys/K000\"]",
        "[\"what\",\"tracks/out\"]",
        "{\"file\":1}",
        "[]",
        "5",
        "this is no json",
    };
    int result = 0;
    set_expected_results("4. the lists of a round", json_pack("[{s:s}]", "msg", NEW_BASE), NULL, NULL, 1);
    world_t world = {.what = "the lists", .max_bytes = BIG, .with_pictures = TRUE, .can_fail = TRUE};
    seed = 13;
    open_world(&world, FALSE, FALSE);
    to_the_end(&world, FALSE);
    char epoch[32];
    snprintf(epoch, sizeof(epoch), "%lld", (long long)world.picture_epoch);
    tr2_replica_keeper_no_link(world.keeper);
    for(size_t i = 0; i < ARRAY_SIZE(lists); i++) {
        char list[1000];
        snprintf(list, sizeof(list), "%s\n", lists[i]);
        result += expect_answer(lists[i], say(world.keeper, begin_frame(path_store, epoch)), "replica-at");
        result += expect_answer(lists[i],
            say_round(world.keeper, world.picture_epoch, world.picture_round, list), "the list of a round is not good");
    }
    result += expect_int("4. nothing is out of its place",
        in_root("test ! -e out && test ! -e ../out && test ! -e ../../out && test ! -e /tmp/out && test -z \"$(find node -name out)\""), 0);

    say(world.keeper, begin_frame(path_store, epoch));
    result += expect_answer("4. a round that no disk has", say(world.keeper, json_pack("{s:s, s:i, s:I, s:I, s:I, s:I, s:i, s:i, s:I}",
        "cmd", "replica-round", "try", 1, "from_epoch", world.picture_epoch, "from_round", world.picture_round,
        "epoch", world.picture_epoch, "round", world.picture_round + 1, "t", 1, "files", 1, "bytes", (json_int_t)1 << 60)),
        "a round has more bytes, or more files, than the disk");
    say(world.keeper, begin_frame(path_store, epoch));
    result += expect_answer("4. a round with more files than any disk", say(world.keeper, json_pack("{s:s, s:i, s:I, s:I, s:I, s:I, s:i, s:I, s:i}",
        "cmd", "replica-round", "try", 1, "from_epoch", world.picture_epoch, "from_round", world.picture_round,
        "epoch", world.picture_epoch, "round", world.picture_round + 1, "t", 1, "files", (json_int_t)1 << 60, "bytes", 1)),
        "a round has more bytes, or more files, than the disk");

    /*
     *  A file whose size no disk has: its bytes are a hole, so the round is small
     */
    say(world.keeper, begin_frame(path_store, epoch));
    result += expect_answer("4. a file that no disk has", say_round(world.keeper, world.picture_epoch, world.picture_round,
        "[\"file\",\"tracks/big\",1152921504606846975,1152921504606846976,0,1,0,[]]\n"), "a file has more bytes than the disk");
    result += expect_int("4. it is not there", in_root("test -z \"$(find node -name big)\""), 0);

    /*
     *  A file with a hole and no bytes
     */
    say(world.keeper, begin_frame(path_store, epoch));
    result += expect_answer("4. a hole", say_round(world.keeper, world.picture_epoch, world.picture_round,
        "[\"file\",\"tracks/hole\",5,5,0,1,0,[]]\n"), "replica-ack");
    log_to_tree(&world);
    result += expect_int("4. it is there", in_root("test $(stat -c %s node/store/tree-1/store/tracks/hole) = 5"), 0);

    /*
     *  A file that the keeper cannot write: the replica says it, and it is good with another base.
     *  The limit is of the process, and the file is twice as large
     */
    struct rlimit no_limit;
    getrlimit(RLIMIT_FSIZE, &no_limit);
    struct rlimit limit = {.rlim_cur = BIG, .rlim_max = no_limit.rlim_max};
    signal(SIGXFSZ, SIG_IGN);
    result += expect_int("4. a limit", setrlimit(RLIMIT_FSIZE, &limit), 0);
    say(world.keeper, begin_frame(path_store, epoch));
    const char *answer = say_round(world.keeper, world.picture_epoch, world.picture_round + 1,
        "[\"file\",\"tracks/big\",536870911,536870912,0,1,0,[]]\n");
    if(!strstr(answer, "tracks/big")) {     // it can go to the tree before the answer
        result += expect_answer("4. a file that is too big", answer, "replica-");
    }
    log_to_tree(&world);
    json_t *jn_report = tr2_replica_keeper_report(world.keeper);
    result += expect_answer("4. it says it", kw_get_str(0, jn_report, "cause", "", KW_REQUIRED), "tracks/big");
    JSON_DECREF(jn_report)
    setrlimit(RLIMIT_FSIZE, &no_limit);
    cut_link(&world);
    to_the_end(&world, FALSE);
    result += expect_int("4. it is good again", world.broken, FALSE);
    close_world(&world);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  The sender with a keeper that says what the test wants
 ***************************************************************************/
PRIVATE const char *next_cmd(world_t *world)
{
    static char cmd[TR2_SHIP_WHY_SIZE + 20];
    static char bf[4000];
    size_t size;
    tr2_ship_t state = TR2_SHIP_BUSY;
    BOOL is_promoted;
    snprintf(cmd, sizeof(cmd), "nothing");
    for(int turn = 0; turn < 10000; turn++) {
        json_t *jn_frame = tr2_replica_sender_frame(world->sender, bf, sizeof(bf), &size, SLICE_MS, &state);
        if(jn_frame) {
            snprintf(cmd, sizeof(cmd), "%s", json_string_value(json_object_get(jn_frame, "cmd")));
            JSON_DECREF(jn_frame)
            break;
        }
        if(state == TR2_SHIP_FAILED) {
            snprintf(cmd, sizeof(cmd), "failed: %s", tr2_replica_sender_why(world->sender, &is_promoted));
            break;
        }
        if(state == TR2_SHIP_IDLE) {
            break;
        }
    }
    return cmd;
}

PRIVATE json_t *next_frame_with(world_t *world, const char *field)     // yours, NULL if there is none
{
    static char bf[4000];
    size_t size;
    tr2_ship_t state;
    for(int turn = 0; turn < 10000; turn++) {
        json_t *jn_frame = tr2_replica_sender_frame(world->sender, bf, sizeof(bf), &size, SLICE_MS, &state);
        if(json_object_get(jn_frame, field)) {
            return jn_frame;
        }
        JSON_DECREF(jn_frame)
    }
    return NULL;
}

PRIVATE const char *path_kept(void)     // out of the store
{
    static char path[PATH_MAX];
    build_path(path, sizeof(path), path_test, "kept", NULL);
    return path;
}

PRIVATE int answer_sender(world_t *world, json_t *jn_answer)    // owned
{
    int ret = tr2_replica_sender_take(world->sender, jn_answer);
    JSON_DECREF(jn_answer)
    return ret;
}

PRIVATE int expect_state(world_t *world, const char *what, const char *expected)
{
    json_t *jn_report = tr2_replica_sender_report(world->sender);
    int ret = expect_answer(what, kw_get_str(0, jn_report, "state", "", KW_REQUIRED), expected);
    JSON_DECREF(jn_report)
    return ret;
}

PRIVATE int expect_waits(world_t *world, const char *what, const char *expected)
{
    json_t *jn_report = tr2_replica_sender_report(world->sender);
    int ret = expect_answer(what, kw_get_str(0, jn_report, "waits", "", KW_REQUIRED), expected);
    JSON_DECREF(jn_report)
    return ret;
}

PRIVATE json_t *at_frame(json_int_t epoch, json_int_t round)
{
    return json_pack("{s:s, s:i, s:I, s:I, s:i, s:[i, i]}",
        "cmd", "replica-at", "try", 1, "epoch", epoch, "round", round, "t", 1, "until", 0, 0);
}

PRIVATE int test_sender(void)
{
    BOOL is_promoted = FALSE;
    int result = 0;
    set_expected_results("5. the sender", NULL, NULL, NULL, 1);
    world_t world = {.what = "the sender", .max_bytes = BIG, .with_pictures = TRUE};
    seed = 17;
    open_world(&world, FALSE, FALSE);
    while(tranger2_journal_has_work(world.journal)) {
        one_turn(&world, 0);
    }
    result += expect_state(&world, "5. at the beginning", "no-journal");
    result += expect_waits(&world, "5. for the journal", "journal");
    result += expect_answer("5. it begins", next_cmd(&world), "replica-begin");
    result += expect_state(&world, "5. it asks", "waiting");
    result += expect_waits(&world, "5. for its answer", "keeper");
    result += expect_int("5. of another try", answer_sender(&world, json_pack("{s:s, s:i}", "cmd", "x", "try", 2)), 0);
    result += expect_int("5. a round that the journal has not",
        answer_sender(&world, at_frame(world.picture_epoch, 1000*1000)), 0);
    result += expect_answer("5. a base", next_cmd(&world), "replica-base");
    result += expect_state(&world, "5. it is a base", "base");
    result += expect_int("5. an ack of nothing", answer_sender(&world, json_pack("{s:s, s:i, s:i, s:i}",
        "cmd", "replica-ack", "try", 1, "epoch", 1, "round", 1)), -1);
    result += expect_state(&world, "5. it failed", "failed");
    result += expect_answer("5. and why", tr2_replica_sender_why(world.sender, &is_promoted), "not for this moment");
    result += expect_int("5. it is not promoted", is_promoted, FALSE);

    cut_link(&world);
    next_cmd(&world);
    result += expect_int("5. it is refused", answer_sender(&world, json_pack("{s:s, s:i, s:s, s:b}",
        "cmd", "replica-refused", "try", 1, "msg", "it is another main one", "promoted", 1)), -1);
    result += expect_answer("5. and why", tr2_replica_sender_why(world.sender, &is_promoted), "it is another main one");
    result += expect_int("5. it is promoted", is_promoted, TRUE);

    /*
     *  The answers to another sender of the same link, that was here before
     */
    world.last_try = 41;
    cut_link(&world);
    next_cmd(&world);
    result += expect_int("5. to the one before", answer_sender(&world, json_pack("{s:s, s:i, s:s}",
        "cmd", "replica-refused", "try", 1, "msg", "no")), 0);
    result += expect_state(&world, "5. it goes on", "waiting");
    result += expect_int("5. to this one", answer_sender(&world, json_pack("{s:s, s:i, s:s}",
        "cmd", "replica-refused", "try", 42, "msg", "no")), -1);
    world.last_try = 0;

    /*
     *  Somebody removes a file of the store, and no round says it. The store says it later
     */
    cut_link(&world);
    to_the_end(&world, FALSE);
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_store, "tracks", "keys", "K000", "2000-01-01.json", NULL);
    append(world.tranger, "tracks", "K000", DAY1);
    tranger2_journal_round(world.journal);
    result += expect_int("5. a file is removed", unlink(path), 0);
    cut_link(&world);
    next_cmd(&world);
    answer_sender(&world, at_frame(world.picture_epoch, world.picture_round));
    for(int i = 0; i < 10 && strcmp(next_cmd(&world), "nothing") != 0; i++) {
    }
    json_int_t wait_ms = tr2_replica_sender_wait_ms(world.sender);
    result += expect_int("5. it waits for a round that says it", wait_ms > 1000 && wait_ms <= 60*1000, TRUE);
    result += expect_waits(&world, "5. for the store", "journal");
    all_timers_over = TRUE;
    result += expect_answer("5. no round says it", next_cmd(&world), "no later round says why");
    all_timers_over = FALSE;
    result += expect_int("5. it waits for nothing", tr2_replica_sender_wait_ms(world.sender) == -1, TRUE);
    tranger2_file_replaced(path);
    cut_link(&world);
    to_the_end(&world, FALSE);
    result += expect_int("5. the store said it", world.broken, FALSE);
    json_t *jn_report = tr2_replica_sender_report(world.sender);
    result += expect_int("5. the keeper has all", kw_get_bool(0, jn_report, "even", 0, KW_REQUIRED), TRUE);
    result += expect_int("5. it waits for nobody", empty_string(kw_get_str(0, jn_report, "waits", "x", 0)), TRUE);
    JSON_DECREF(jn_report)
    close_world(&world);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A file that is missing behind bytes that fill the window: no time runs until the keeper
 *  takes some. And the round that says why it is missing is read before the last frame,
 *  that does not say that the keeper has everything
 ***************************************************************************/
PRIVATE int test_missing_file(void)
{
    char path[PATH_MAX];
    int result = 0;
    set_expected_results("5. a file that is missing", NULL, NULL, NULL, 1);
    world_t world = {.what = "a file that is missing", .max_bytes = BIG, .with_pictures = TRUE};
    seed = 18;
    open_world(&world, FALSE, FALSE);
    to_the_end(&world, FALSE);
    cut_link(&world);
    json_int_t epoch = world.picture_epoch;
    json_int_t round = world.picture_round;

    result += expect_int("5. a file as large as the window", in_root("head -c 525000 /dev/zero > store/tracks/large"), 0);
    build_path(path, sizeof(path), path_store, "tracks", "large", NULL);
    tranger2_file_replaced(path);
    append(world.tranger, "tracks", "K000", DAY1);
    tranger2_journal_round(world.journal);
    take_picture(&world);
    build_path(path, sizeof(path), path_store, "tracks", "keys", "K000", "2000-01-01.json", NULL);
    result += expect_int("5. the other one is missing", rename(path, path_kept()), 0);
    result += expect_answer("5. it begins", next_cmd(&world), "replica-begin");
    result += expect_int("5. it goes on", answer_sender(&world, at_frame(epoch, round)), 0);
    result += expect_answer("5. the round", next_cmd(&world), "replica-round");
    int frames = 0;
    while(strcmp(next_cmd(&world), "replica-bytes") == 0) {
        frames++;
    }
    result += expect_int("5. all the large one went", frames, 525000/4000 + 1);
    result += expect_waits(&world, "5. for the room of the window", "keeper");
    result += expect_int("5. it has no time", tr2_replica_sender_wait_ms(world.sender) == -1, TRUE);
    all_timers_over = TRUE;
    result += expect_answer("5. nor does it end", next_cmd(&world), "nothing");
    all_timers_over = FALSE;
    result += expect_int("5. the keeper takes them", answer_sender(&world,
        json_pack("{s:s, s:i, s:i}", "cmd", "replica-ack", "try", 1, "bytes", 525000)), 0);
    result += expect_answer("5. the file is not there", next_cmd(&world), "nothing");
    result += expect_waits(&world, "5. for the round that says it", "journal");
    json_int_t wait_ms = tr2_replica_sender_wait_ms(world.sender);
    result += expect_int("5. with a time", wait_ms > 1000 && wait_ms <= 60*1000, TRUE);

    tranger2_file_replaced(path);
    tranger2_journal_round(world.journal);
    take_picture(&world);
    json_t *jn_last = next_frame_with(&world, "end");
    result += expect_int("5. the round ends", jn_last? TRUE: FALSE, TRUE);
    result += expect_int("5. there is another round", kw_get_bool(0, jn_last, "end`even", 1, KW_REQUIRED), FALSE);
    JSON_DECREF(jn_last)

    result += expect_int("5. the file is there again", rename(path_kept(), path), 0);
    tranger2_file_replaced(path);
    cut_link(&world);
    to_the_end(&world, FALSE);
    result += expect_int("5. the replica is the store", world.broken, FALSE);
    close_world(&world);
    result += test_json(NULL);

    /*
     *  A keeper that says that it took less than nothing: the window was full for
     *  ever, and nobody said it (up to 7.44.5)
     */
    set_expected_results("5. less than nothing", NULL, NULL, NULL, 1);
    world_t liar = {.what = "less than nothing", .max_bytes = BIG};
    open_world(&liar, FALSE, FALSE);
    result += expect_answer("5. it begins", next_cmd(&liar), "replica-begin");
    result += expect_int("5. less than nothing", answer_sender(&liar,
        json_pack("{s:s, s:i, s:i}", "cmd", "replica-ack", "try", 1, "bytes", -1)), -1);
    close_world(&liar);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A file of the journal that is there and cannot be read: the sender does not say that
 *  the keeper has all, and does not ask for a base. It goes on when it can be read
 ***************************************************************************/
PRIVATE int test_journal_not_read(void)
{
    static const struct {
        const char *what;
        const char *path;       // in the journals
        BOOL is_new;            // the test makes it
        BOOL after_begin;
        BOOL is_following;
    } cases[] = {
        {"its next segment", "store/*/000002.rounds", TRUE, FALSE, TRUE},
        {"its segment", "store/*/000001.rounds", FALSE, TRUE, FALSE},
        {"its epoch", "store/*/epoch.json", FALSE, FALSE, FALSE},
        {"its directory", "store", FALSE, FALSE, FALSE},
    };
    int result = 0;
    set_expected_results("5. the journal cannot be read", NULL, NULL, NULL, 1);
    world_t world = {.what = "the journal cannot be read", .max_bytes = BIG, .with_pictures = TRUE};
    seed = 19;
    open_world(&world, FALSE, FALSE);
    to_the_end(&world, FALSE);
    int bases = world.bases;
    for(size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        char command[200];
        world.is_end = FALSE;
        if(!cases[i].is_following) {
            cut_link(&world);
        }
        if(cases[i].after_begin) {
            result += expect_answer("5. it begins", next_cmd(&world), "replica-begin");
        }
        snprintf(command, sizeof(command), cases[i].is_new? "touch $(ls -d journals/store/*/)000002.rounds && chmod 0 journals/%s":
            "chmod 0 journals/%s", cases[i].path);
        result += expect_int(command, in_root(command), 0);
        if(cases[i].after_begin) {
            answer_sender(&world, at_frame(world.picture_epoch, world.picture_round));
        }
        result += expect_answer(cases[i].what, next_cmd(&world), "failed: the journal of the store cannot be read");
        snprintf(command, sizeof(command), cases[i].is_new? "rm -f journals/%s": "chmod 0770 journals/%s", cases[i].path);
        result += expect_int(command, in_root(command), 0);
        cut_link(&world);
        append(world.tranger, "tracks", "K000", DAY1);
        to_the_end(&world, FALSE);
        result += expect_int("5. it goes on", world.broken, FALSE);
    }
    result += expect_int("5. with no other base", world.bases, bases);
    close_world(&world);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A round, and the segment that goes after it, that are written between two reads
 ***************************************************************************/
PRIVATE int test_segment_while_read(void)
{
    char command[1000];
    int result = 0;
    set_expected_results("5. a round and a segment while it reads", NULL, NULL, NULL, 1);
    world_t world = {.what = "a segment while it reads", .max_bytes = BIG};
    seed = 19;
    open_world(&world, FALSE, FALSE);
    to_the_end(&world, FALSE);
    cut_link(&world);
    result += expect_answer("5. it begins", next_cmd(&world), "replica-begin");
    answer_sender(&world, at_frame(world.picture_epoch, world.picture_round));
    result += expect_answer("5. it has all", next_cmd(&world), "replica-even");
    snprintf(command, sizeof(command), "cd journals/store/1*/ && R=%lld && "
        "echo '{\"round\": '$((R+1))', \"t\": 1798000000000}' >> 000001.rounds && "
        "echo '{\"segment\": 2, \"round\": '$((R+1))'}' > 000002.rounds", (long long)world.picture_round);
    when_opened = command;
    result += expect_answer("5. the round is not lost", next_cmd(&world), "replica-round");
    result += expect_int("5. it was written while it read", when_opened == NULL, TRUE);
    result += expect_state(&world, "5. its state", "following");
    when_opened = NULL;
    close_world(&world);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  The sender is in the last but two epoch, and what goes after is not there, or cannot be read: the
 *  journal removes the epoch now, or its disk fails. The journal is not damaged
 ***************************************************************************/
PRIVATE int test_removed_epoch(void)
{
    static const struct {
        const char *what;
        const char *when_opened;    // before it opens the second segment of its epoch
        const char *answers[4];
        const char *state;
        BOOL needs_base;
    } cases[] = {
        {"nothing more happens", "true",
            {"replica-round", "replica-bytes", "nothing", NULL}, "following", FALSE},
        {"its epoch.json went, and the other files not yet", "rm journals/store/%lld/epoch.json",
            {"replica-round", "replica-bytes", "nothing", NULL}, "following", FALSE},
        {"half of it went", "cd journals/store/%lld && rm epoch.json 000002.rounds",
            {"replica-begin", NULL}, "waiting", TRUE},
        {"all of it went", "rm -r journals/store/%lld",
            {"replica-begin", NULL}, "waiting", TRUE},
        {"its next segment cannot be read", "chmod 0 journals/store/%lld/000002.rounds",
            {"failed: the journal of the store cannot be read", NULL}, "failed", FALSE},
    };
    int result = 0;
    for(size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        char title[200];
        char command[1000];
        snprintf(title, sizeof(title), "5. a removed epoch: %s", cases[i].what);
        set_expected_results(title, NULL, NULL, NULL, 1);
        world_t world = {.what = "a removed epoch", .max_bytes = BIG};
        seed = 19;
        open_world(&world, FALSE, FALSE);
        to_the_end(&world, FALSE);
        cut_link(&world);
        result += expect_answer("5. it begins", next_cmd(&world), "replica-begin");
        answer_sender(&world, at_frame(world.picture_epoch, world.picture_round));
        result += expect_answer("5. it has all", next_cmd(&world), "replica-even");
        snprintf(command, sizeof(command), "cd journals/store/1*/ && E=%lld && R=%lld && cp -r . ../$((E+1)) && "
            "sed -i \"s/\\\"epoch\\\": *$E/\\\"epoch\\\": $((E+1)), \\\"after\\\": {\\\"epoch\\\": $E, \\\"round\\\": $((R+2))}/\" "
                "../$((E+1))/epoch.json && grep -q '\"after\"' ../$((E+1))/epoch.json && "
            "echo '{\"round\": '$((R+1))', \"t\": 1798000000000}' >> 000001.rounds && "
            "echo '{\"segment\": 2, \"round\": '$((R+1))'}' > 000002.rounds && "
            "echo '{\"round\": '$((R+2))', \"t\": 1798000000000}' >> 000002.rounds",
            (long long)world.picture_epoch, (long long)world.picture_round);
        result += expect_int(command, in_root(command), 0);
        snprintf(command, sizeof(command), cases[i].when_opened, (long long)world.picture_epoch);
        when_opened = command;
        for(int n = 0; cases[i].answers[n]; n++) {
            result += expect_answer(title, next_cmd(&world), cases[i].answers[n]);
        }
        result += expect_int("5. it was while it read", when_opened == NULL, TRUE);
        result += expect_state(&world, "5. its state", cases[i].state);
        if(cases[i].needs_base) {       // what is left of its epoch is not tried again
            json_t *jn_at = at_frame(world.picture_epoch, world.picture_round);
            json_object_set_new(jn_at, "try", json_integer(2));
            answer_sender(&world, jn_at);
            result += expect_answer("5. the base of the later epoch", next_cmd(&world), "replica-base");
        }
        when_opened = NULL;
        close_world(&world);
        result += test_json(NULL);
    }
    return result;
}

/***************************************************************************
 *  What goes after the last round of a segment says that the round before it is another one, and
 *  that one is not there. The rounds are lost: the replica does not wait for them for ever
 ***************************************************************************/
PRIVATE int test_damaged_segment(void)
{
    #define NEXT_SEGMENT " > 000002.rounds"
    #define NEXT_EPOCH " > ../$((E+1))/epoch.json"
    static const struct {
        const char *what;
        const char *command;    // in the epoch E, whose last round is R. The sender follows it
        BOOL is_good;
    } cases[] = {
        {"a segment with nothing yet", "true" NEXT_SEGMENT, TRUE},
        {"a first line that is not whole", "printf '{\"segment\": 2, \"rou'" NEXT_SEGMENT, TRUE},
        {"a first line that is no json", "printf '{\"segmXXt\": 2, \"round\\n'" NEXT_SEGMENT, FALSE},
        {"a first line of another segment", "echo '{\"segment\": 3, \"round\": '$R'}'" NEXT_SEGMENT, FALSE},
        {"a first line with no round", "echo '{\"segment\": 2}'" NEXT_SEGMENT, FALSE},
        {"a round that is lost before it", "echo '{\"segment\": 2, \"round\": '$((R+1))'}'" NEXT_SEGMENT, FALSE},
        {"a round that it has already", "echo '{\"segment\": 2, \"round\": '$((R-1))'}'" NEXT_SEGMENT, FALSE},
        {"a round that is lost before the next epoch",
            "mkdir ../$((E+1)) && echo '{\"epoch\": '$((E+1))', \"after\": {\"epoch\": '$E', \"round\": '$((R+1))'}}'" NEXT_EPOCH, FALSE},
        {"a line that is not whole", "printf '{\"file\": \"tra' >> 000001.rounds", TRUE},
        {"a line longer than any", "head -c 60000 /dev/zero | tr '\\0' x >> 000001.rounds", FALSE},
    };
    int result = 0;
    for(size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        char title[200];
        char command[1000];
        snprintf(title, sizeof(title), "5. a damaged segment: %s", cases[i].what);
        set_expected_results(title, cases[i].is_good? NULL: json_pack("[{s:s}]", "msg", BAD_JOURNAL), NULL, NULL, 1);
        world_t world = {.what = "a damaged segment", .max_bytes = BIG, .with_pictures = TRUE};
        seed = 19;
        open_world(&world, FALSE, FALSE);
        to_the_end(&world, FALSE);
        world.is_end = FALSE;
        cut_link(&world);
        result += expect_answer("5. it begins", next_cmd(&world), "replica-begin");
        answer_sender(&world, at_frame(world.picture_epoch, world.picture_round));
        result += expect_answer("5. it has all", next_cmd(&world), "replica-even");
        snprintf(command, sizeof(command), "cd journals/store/1*/ && E=%lld && R=%lld && %s",
            (long long)world.picture_epoch, (long long)world.picture_round, cases[i].command);
        result += expect_int(command, in_root(command), 0);
        BOOL is_later = strstr(cases[i].command, NEXT_EPOCH)? TRUE: FALSE;
        result += expect_answer("5. what it does", next_cmd(&world), cases[i].is_good || is_later? "nothing":
            "failed: the journal of the store is damaged, and there is no later one");
        result += expect_state(&world, "5. its state", cases[i].is_good? "following": is_later? "waiting": "failed");
        if(!cases[i].is_good) {
            tranger2_close_journal(world.journal);
            while((json_int_t)time_in_seconds() <= world.picture_epoch + 1) {
                usleep(10*1000);        // an epoch is a second
            }
            in_root("rm -rf journals/store/$(( $(ls journals/store | grep '^1' | head -1) + 1 ))");
            open_store_and_journal(&world);
            cut_link(&world);
            append(world.tranger, "tracks", "K000", DAY1);
            to_the_end(&world, FALSE);
        }
        result += expect_int("5. it is good", world.broken, FALSE);
        close_world(&world);
        result += test_json(NULL);
    }
    return result;
}

/***************************************************************************
 *  The store begins to compress, and to encrypt, with the link open: the replica says
 *  which SDK reads it with the first round that needs it
 ***************************************************************************/
PRIVATE int expect_needs(world_t *world, const char *what, const char *min_read_version, BOOL encrypted)
{
    json_t *jn_report = tr2_replica_keeper_report(world->keeper);
    int ret = 0;
    ret += expect_answer(what, kw_get_str(0, jn_report, "min_read_version", "?", KW_REQUIRED), min_read_version);
    ret += expect_int(what, kw_get_bool(0, jn_report, "encrypted", !encrypted, KW_REQUIRED), encrypted);
    JSON_DECREF(jn_report)
    return ret;
}

PRIVATE int test_store_that_begins_to_compress(void)
{
    int result = 0;
    set_expected_results("5. a store that begins to compress", NULL, NULL, NULL, 1);
    world_t world = {.what = "a store that begins to compress", .max_bytes = BIG, .with_pictures = TRUE};
    seed = 7;
    open_world(&world, FALSE, FALSE);
    to_the_end(&world, FALSE);
    world.is_end = FALSE;
    result += expect_needs(&world, "5. any SDK reads it", "", FALSE);
    append(world.tranger, "tracks", "IN_PLACE", DAY1);  // the next round says its files, whose time changes
    age_key("IN_PLACE");
    json_t *jn_zip = tranger2_compress_key_files(world.tranger, "tracks", "IN_PLACE", DAY1 + N_DAYS*ONE_DAY);
    result += expect_int("5. files compressed", kw_get_int(0, jn_zip, "files", 0, 0) > 0, TRUE);
    JSON_DECREF(jn_zip)
    round_arrives(&world);
    result += expect_int("5. it is the same link", world.cuts, 0);
    result += expect_int("5. it is the same keeper", world.kills, 0);
    result += expect_needs(&world, "5. not any SDK reads it", "7.36.0", FALSE);
    kill_keeper(&world);
    for(int step = 0; step < 1000 && world.is_opening; step++) {   // with nothing of its node
        tr2_replica_keeper_step(world.keeper, SLICE_MS);
        json_t *jn_report = tr2_replica_keeper_report(world.keeper);
        world.is_opening = kw_get_int(0, jn_report, "round", 0, KW_REQUIRED) != world.picture_round? TRUE: FALSE;
        JSON_DECREF(jn_report)
    }
    result += expect_int("5. it read its logs", world.is_opening, FALSE);
    result += expect_needs(&world, "5. its log says it", "7.36.0", FALSE);
    to_the_end(&world, FALSE);
    result += expect_int("5. it is good", world.broken, FALSE);
    close_world(&world);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  An epoch of before that the journal still has, with rounds after the ones of the
 *  replica: no epoch goes on from them. It is asked one time, and a base comes
 ***************************************************************************/
PRIVATE int test_old_epoch(void)
{
    static char bf[40*1024];
    int result = 0;
    set_expected_results("5. an old epoch", NULL, NULL, NULL, 1);
    world_t world = {.what = "an old epoch", .max_bytes = BIG};
    seed = 7;
    open_world(&world, FALSE, FALSE);
    to_the_end(&world, FALSE);
    world.is_end = FALSE;
    cut_link(&world);
    while((json_int_t)time_in_seconds() <= world.picture_epoch) {
        usleep(20*1000);        // an epoch is a second
    }
    in_root("rm -rf old_epoch");
    when_closed = "cp -a journals/store old_epoch";
    start_store_again(&world);
    in_root("cp -a old_epoch/1* journals/store/");
    int begins = 0;
    for(int turn = 0; turn < 4000; turn++) {
        size_t size;
        tr2_ship_t state;
        json_t *jn_frame = world.to_keeper.n < MAX_FRAMES?
            tr2_replica_sender_frame(world.sender, bf, sizeof(bf), &size, SLICE_MS, &state): NULL;
        if(jn_frame) {
            begins += strcmp(json_string_value(json_object_get(jn_frame, "cmd")), "replica-begin") == 0? 1: 0;
            send_frame(&world.to_keeper, jn_frame, bf, size);
        }
        for(int what = 3; what < 7; what++) {
            one_turn(&world, what);
        }
        one_turn(&world, 0);
    }
    result += expect_int("5. it does not begin again and again", begins <= 2, TRUE);
    to_the_end(&world, FALSE);
    result += expect_int("5. it is good", world.broken, FALSE);
    close_world(&world);
    in_root("rm -rf old_epoch");
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A round whose files are not there any more has no bytes to send, and it is long
 *  work: each call ends in its time
 ***************************************************************************/
PRIVATE int test_purged_files(void)
{
    #define N_PURGED 400
    #define N_WAITING 100       // rounds, before the one that says that they are gone
    static char bf[256*1024];
    int result = 0;
    set_expected_results("5. a round of files that are gone", NULL, NULL, NULL, 1);
    world_t world = {.what = "files that are gone", .max_bytes = BIG};
    seed = 23;
    open_world(&world, FALSE, FALSE);
    char key[32];
    for(int nth = 0; nth < 2; nth++) {      // the second one is a round with all of them
        for(int i = 0; i < N_PURGED; i++) {
            snprintf(key, sizeof(key), "PURGED%d", i);
            append(world.tranger, "tracks", key, DAY1);
            append(world.tranger, "tracks", key, DAY1 + 2*ONE_DAY);
        }
        if(nth == 0) {
            to_the_end(&world, FALSE);
            world.is_end = FALSE;
        }
    }
    tranger2_journal_round(world.journal);
    while(tranger2_journal_has_work(world.journal)) {
        one_turn(&world, 0);
    }
    size_t size;
    tr2_ship_t state;
    json_t *jn_frame = NULL;
    for(int n = 0; n < 100000 && !jn_frame; n++) {
        jn_frame = tr2_replica_sender_frame(world.sender, bf, 1000, &size, SLICE_MS, &state);
    }
    result += expect_answer("5. the round", kw_get_str(0, jn_frame, "cmd", "", 0), "replica-round");
    send_frame(&world.to_keeper, jn_frame, bf, size);
    for(int i = 0; i < N_WAITING; i++) {
        append(world.tranger, "tracks", "K000", DAY1);
        tranger2_journal_round(world.journal);
        while(tranger2_journal_has_work(world.journal)) {
            one_turn(&world, 0);
        }
    }
    for(int i = 0; i < N_PURGED; i++) {
        snprintf(key, sizeof(key), "PURGED%d", i);
        tranger2_delete_key_files(world.tranger, "tracks", key, DAY1 + ONE_DAY);
    }
    tranger2_journal_round(world.journal);
    while(tranger2_journal_has_work(world.journal)) {
        one_turn(&world, 0);
    }
    int calls = 0;
    int calls_first = 0;    // until it read the round that says it, that has a file more of each key
    int n_idle = 0;
    BOOL is_end = FALSE;
    json_t *jn_report = tr2_replica_sender_report(world.sender);
    json_int_t files_left = kw_get_int(0, jn_report, "files_left", 0, KW_REQUIRED);
    JSON_DECREF(jn_report)
    all_timers_over = TRUE;
    while(calls < 100000 && !is_end && n_idle < 2) {
        jn_frame = world.to_keeper.n < MAX_FRAMES?
            tr2_replica_sender_frame(world.sender, bf, sizeof(bf), &size, SLICE_MS, &state): NULL;
        calls++;
        n_idle += (!jn_frame && state == TR2_SHIP_IDLE)? 1: 0;
        if(!calls_first) {
            jn_report = tr2_replica_sender_report(world.sender);
            calls_first = kw_get_int(0, jn_report, "files_left", 0, KW_REQUIRED) > files_left + N_PURGED/2? calls: 0;
            JSON_DECREF(jn_report)
        }
        if(jn_frame) {
            is_end = json_object_get(jn_frame, "end")? TRUE: FALSE;
            send_frame(&world.to_keeper, jn_frame, bf, size);
        }
        for(int what = 3; what < 7; what++) {
            one_turn(&world, what);
        }
    }
    all_timers_over = FALSE;
    result += expect_int("5. no call says that it waits, with work to do", n_idle, 0);
    result += expect_int("5. in many calls", calls > N_PURGED, TRUE);
    result += expect_int("5. in many calls, for one file", calls_first > N_WAITING, TRUE);
    to_the_end(&world, FALSE);
    result += expect_int("5. it is good", world.broken, FALSE);
    close_world(&world);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A base that does not end, at each of its steps, and then the journal goes on from the
 *  replica: the next rounds are of the replica, and nothing of the base stays
 ***************************************************************************/
PRIVATE int test_base_left(void)
{
    int result = 0;
    int left = 0;
    set_expected_results("3. a base that does not end", NULL, NULL, NULL, 1);
    world_t world = {.what = "a base that does not end", .max_bytes = BIG, .with_pictures = TRUE};
    seed = 29;
    open_world(&world, FALSE, FALSE);
    to_the_end(&world, FALSE);
    for(int frames = 0; frames < 16 && !world.broken; frames++) {
        world.is_end = FALSE;
        cut_link(&world);
        append(world.tranger, "tracks", "K000", DAY1);
        tranger2_journal_round(world.journal);
        take_picture(&world);
        int bases = world.bases;
        int taken = 0;
        BOOL is_asked = FALSE;
        for(int turn = 0; turn < 40000 && !world.broken && !(world.bases > bases && taken >= frames); turn++) {
            json_t *jn_frame = world.to_sender.n > 0? world.to_sender.frames[0].kw: NULL;
            if(!is_asked && jn_frame && strcmp(kw_get_str(0, jn_frame, "cmd", "", 0), "replica-at") == 0) {
                json_object_set_new(jn_frame, "epoch", json_integer(1));    // the journal has not that place
                is_asked = TRUE;
            }
            int waiting = world.to_keeper.n;
            one_turn(&world, turn % 8 == 1? 0: turn % 8);
            taken += (turn % 8 == 3 && world.bases > bases && world.to_keeper.n < waiting)? 1: 0;
        }
        json_t *jn_report = tr2_replica_keeper_report(world.keeper);
        BOOL is_base = strcmp(kw_get_str(0, jn_report, "state", "", KW_REQUIRED), "base") == 0? TRUE: FALSE;
        JSON_DECREF(jn_report)
        result += expect_int("3. a base began", world.bases > bases, TRUE);
        left += is_base? 1: 0;
        if(is_base) {
            result += expect_int("3. no check while a base comes", tr2_replica_keeper_check(world.keeper, FALSE), 0);
        }
        cut_link(&world);
        append(world.tranger, "tracks", "K001", DAY1);
        to_the_end(&world, FALSE);
        result += expect_int("3. the replica goes on", world.broken, FALSE);
    }
    printf("  %d bases that did not end\n", left);
    result += expect_int("3. there are all of them", left > 5, TRUE);
    close_world(&world);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  The cause of a replica that is not good has the name of a key, and it is cut
 ***************************************************************************/
PRIVATE int test_long_name(void)
{
    int result = 0;
    for(int prefix = 0; prefix < 2; prefix++) {     // one of them is cut inside a character
        set_expected_results("3. a cause with a long name", json_pack("[{s:s}]", "msg", NEW_BASE), NULL, NULL, 1);
        world_t world = {.what = "a long name", .max_bytes = BIG, .can_fail = TRUE};
        char key[240];
        char command[PATH_MAX];
        seed = 7;
        open_world(&world, FALSE, FALSE);
        snprintf(key, sizeof(key), "%s", prefix? "x": "");
        while(strlen(key) < 230) {
            snprintf(key + strlen(key), sizeof(key) - strlen(key), "%s", "\xc3\xb1");
        }
        append(world.tranger, "tracks", key, DAY1);
        to_the_end(&world, FALSE);
        snprintf(command, sizeof(command), "truncate -s -1 node/store/tree-*/store/tracks/keys/%s/2000-01-01.md2", key);
        result += expect_int("3. it is spoiled", in_root(command), 0);
        append(world.tranger, "tracks", key, DAY1);
        to_the_end(&world, FALSE);
        result += expect_int("3. it is good again", world.broken, FALSE);
        result += expect_int("3. it failed one time", world.failures, 1);
        close_world(&world);
        result += test_json(NULL);
    }
    return result;
}

/***************************************************************************
 *  A keeper that takes a frame only when the sender has no more to send. The window of the
 *  sender is 512 KB, and its largest frame has 40 KB
 ***************************************************************************/
PRIVATE json_int_t bytes_on_their_way(const way_t *way)
{
    json_int_t bytes = 0;
    for(int i = 0; i < way->n; i++) {
        bytes += (json_int_t)way->frames[i].size;
    }
    return bytes;
}

PRIVATE int test_slow_keeper(void)
{
    #define WINDOW (512*1024)
    int result = 0;
    for(int is_old = 0; is_old < 2; is_old++) {
        set_expected_results(is_old? "3. a slow keeper of 7.44.5": "3. a slow keeper", NULL, NULL, NULL, 1);
        world_t world = {.what = "a slow keeper", .max_bytes = BIG, .is_old_keeper = is_old? TRUE: FALSE, .big_files = 12};
        json_int_t most = 0;            // the big file has 2.8 MB
        seed = 23;
        open_world(&world, FALSE, FALSE);
        for(int turn = 0; turn < 100000 && world.rounds == 0 && !world.broken; turn++) {
            one_turn(&world, 0);
            int before = world.to_keeper.n;
            for(int times = 0; times < 4; times++) {
                one_turn(&world, 2);
            }
            most = MAX(most, bytes_on_their_way(&world.to_keeper));
            if(world.to_keeper.n == before) {
                one_turn(&world, 3);
            }
            one_turn(&world, 4);
            one_turn(&world, 5);
            one_turn(&world, 6);
        }
        result += expect_int("3. the base went", world.rounds > 0, TRUE);
        result += expect_int("3. it does not wait for each frame", most > WINDOW/2, TRUE);
        if(!is_old) {
            result += expect_int("3. no more than the window on its way", most < WINDOW + 40*1024, TRUE);
        }
        to_the_end(&world, FALSE);
        result += expect_int("3. the replica is the store", world.broken, FALSE);

        /*
         *  A round has the window too, and the sender says for whom it waits
         */
        for(int i = 0; i < 12; i++) {
            add_big_file(&world);
        }
        tranger2_journal_round(world.journal);
        take_picture(&world);
        for(int turn = 0; turn < 200; turn++) {
            one_turn(&world, 2);
        }
        result += expect_int("3. no more than the window of a round",
            bytes_on_their_way(&world.to_keeper) < WINDOW + 40*1024, TRUE);
        result += expect_waits(&world, "3. for the room of the window", "keeper");
        to_the_end(&world, FALSE);
        result += expect_int("3. the replica is the store, with the round", world.broken, FALSE);
        close_world(&world);
        result += test_json(NULL);
    }
    return result;
}

/***************************************************************************
 *  A stop of the keeper when a base took the place of the replica: before it counts what a
 *  power cut took, or after it
 ***************************************************************************/
PRIVATE int test_undone_with_stop(void)
{
    int result = 0;
    static const char *titles[] = {
        "3. a stop before the count of a power cut",
        "3. a stop after the count of a power cut",
        "3. a promotion before the count of a power cut",
    };
    for(int nth = 0; nth < 3; nth++) {
        BOOL after = nth == 1? TRUE: FALSE;
        BOOL to_promote = nth == 2? TRUE: FALSE;
        set_expected_results(titles[nth],
            json_pack("[{s:s}]", "msg", "The replica of a store had more than its store has now: it goes too"), NULL, NULL, 1);
        world_t world = {.what = "a stop, and a count", .max_bytes = BIG};
        seed = 41;
        open_world(&world, FALSE, FALSE);
        for(int n = 0; n < 3; n++) {
            append(world.tranger, "tracks", "UNDONE", DAY1);
        }
        in_root("rm -rf before && cp -a store before");
        for(int n = 0; n < 4; n++) {
            append(world.tranger, "tracks", "UNDONE", DAY1);
        }
        to_the_end(&world, FALSE);
        world.is_end = FALSE;
        cut_link(&world);
        while((json_int_t)time_in_seconds() <= world.picture_epoch) {
            usleep(20*1000);        // an epoch is a second
        }
        when_closed = CUT;
        start_store_again(&world);
        BOOL is_there = FALSE;
        for(int turn = 0; turn < 100000 && !is_there && !world.broken; turn++) {
            one_turn(&world, turn % 8 == 1? 0: turn % 8);
            is_there = in_root(after? "test -e node/store/tree-2 -a ! -e node/store/tree-1":
                "grep -q '\"tree\": \"tree-2\"' node/store/replica.json 2>/dev/null") == 0? TRUE: FALSE;
        }
        result += expect_int("3. the base took its place", is_there, TRUE);
        if(to_promote) {
            tr2_replica_keeper_finish(world.keeper);
            for(int turn = 0; turn < 100000 && !tr2_replica_keeper_is_finished(world.keeper); turn++) {
                one_unit = TRUE;
                tr2_replica_keeper_step(world.keeper, SLICE_MS);
            }
            one_unit = FALSE;
            result += expect_int("3. it finished", tr2_replica_keeper_is_finished(world.keeper), TRUE);
        } else {
            kill_keeper(&world);
            to_the_end(&world, FALSE);
        }
        json_t *jn_report = tr2_replica_keeper_report(world.keeper);
        result += expect_int("3. the records", (int)kw_get_int(0, jn_report, "undone_records", -1, KW_REQUIRED), after? 0: 4);
        JSON_DECREF(jn_report)
        result += expect_int("3. it is good", world.broken, FALSE);
        close_world(&world);
        result += test_json(NULL);
    }
    return result;
}

/***************************************************************************
 *  6. A check until its result. Each turn is of both sides
 ***************************************************************************/
PRIVATE json_t *check_now(world_t *world, BOOL repair)
{
    json_t *jn_checked = NULL;
    if(tr2_replica_keeper_check(world->keeper, repair) != 1) {
        return NULL;
    }
    all_timers_over = TRUE;     // with no rests
    for(int turn = 0; turn < 200000 && !jn_checked && !world->broken; turn++) {
        some_turns(world, 8);
        jn_checked = tr2_replica_keeper_checked(world->keeper);
    }
    all_timers_over = FALSE;
    return jn_checked;
}

/***************************************************************************
 *  `expected`: the paths that differ, in any order, with spaces between them
 ***************************************************************************/
PRIVATE int expect_check(const char *what, json_t *jn_checked, const char *expected)    // jn_checked owned
{
    char left[PATH_MAX];
    char title[2*PATH_MAX];
    int result = 0;
    int n = 0;
    snprintf(left, sizeof(left), " %s ", expected);
    json_t *jn_different = json_object_get(jn_checked, "different");
    size_t idx; json_t *jn_path;
    json_array_foreach(jn_different, idx, jn_path) {
        char path[PATH_MAX];
        snprintf(path, sizeof(path), " %s ", json_string_value(jn_path));
        char *found = strstr(left, path);
        snprintf(title, sizeof(title), "6. %s: it does not differ:%s", what, path);
        result += expect_int(title, found? TRUE: FALSE, TRUE);
        if(found) {
            memmove(found, found + strlen(path) - 1, strlen(found + strlen(path) - 1) + 1);
        }
        n++;
    }
    snprintf(title, sizeof(title), "6. %s: it ends", what);
    result += expect_int(title, jn_checked? TRUE: FALSE, TRUE);
    snprintf(title, sizeof(title), "6. %s: these are not found:%s", what, left);
    result += expect_int(title, strcmp(left, " ") == 0 || strcmp(left, "  ") == 0, TRUE);
    snprintf(title, sizeof(title), "6. %s: how many", what);
    result += expect_int(title, json_integer_value(json_object_get(jn_checked, "different_files")), n);
    JSON_DECREF(jn_checked)
    return result;
}

/***************************************************************************
 *  What a peer says of a check
 ***************************************************************************/
PRIVATE json_t *asked_of_check(world_t *world)     // the frame of the keeper, not of the caller
{
    tr2_replica_keeper_check(world->keeper, FALSE);
    all_timers_over = TRUE;
    for(int turn = 0; turn < 100000 && !world->broken; turn++) {
        one_turn(world, turn % 6);
        json_t *jn_asked = world->to_sender.n > 0? world->to_sender.frames[0].kw: NULL;
        if(jn_asked && strcmp(kw_get_str(0, jn_asked, "cmd", "", 0), "replica-check") == 0) {
            all_timers_over = FALSE;
            return jn_asked;
        }
        one_turn(world, 6);
    }
    all_timers_over = FALSE;
    return NULL;
}

/***************************************************************************
 *  The last frame that goes to a side is this one, and it has this path
 ***************************************************************************/
PRIVATE BOOL is_about(const way_t *way, const char *cmd, const char *path)
{
    json_t *kw = way->n > 0? way->frames[way->n - 1].kw: NULL;
    if(!kw || strcmp(kw_get_str(0, kw, "cmd", "", 0), cmd) != 0) {
        return FALSE;
    }
    size_t idx; json_t *jn_line;
    json_array_foreach(json_object_get(kw, "files"), idx, jn_line) {
        if(strcmp(json_string_value(json_array_get(jn_line, 0)), path) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

PRIVATE int test_check_frames(void)
{
    static const struct {
        const char *what;
        const char *field;
        const char *value;
        BOOL of_line;           // of its first line, and the field is its index
        BOOL is_good;
    } answers[] = {
        {"of another frame", "number", "0", FALSE, TRUE},
        {"with no epoch", "epoch", "null", FALSE, FALSE},
        {"with no round", "round", "\"1\"", FALSE, FALSE},
        {"with no files", "files", "{}", FALSE, FALSE},
        {"with other files", "files", "[]", FALSE, FALSE},
        {"with one file more", "more", "[\"tracks/x\", 0, \"\", 0]", FALSE, FALSE},
        {"a line that is not one", "files", "[1]", FALSE, FALSE},
        {"a size that is not one", "1", "\"1\"", TRUE, FALSE},
        {"a text that is not one", "2", "1", TRUE, FALSE},
        {"a time that is not one", "3", "\"1\"", TRUE, FALSE},
        {"a text that is too long", "2",
            "\"0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
            "0123456789012345678901234567890123456789\"", TRUE, FALSE},
    };
    static const struct {
        const char *what;
        const char *path;
        json_int_t size;
        BOOL is_good;
    } asked[] = {
        {"the root", "/", 0, TRUE},
        {"a directory", "tracks/", 0, TRUE},
        {"a file that is not there", "tracks/x", 10, TRUE},
        {"a file that is a directory", "tracks", 0, TRUE},
        {"a directory that is a file", "__timeranger2__.json/", 0, TRUE},
        {"no path", "", 0, FALSE},
        {"a path of another place", "../journals/store/store.json", 0, FALSE},
        {"another one", "tracks/../../journals/", 0, FALSE},
        {"an absolute path", "/etc/passwd", 0, FALSE},
        {"two bars", "//", 0, FALSE},
        {"a size that is not one", "tracks/x", -1, FALSE},
        {"a file larger than what a frame can ask for", "tracks/x", 1LL << 40, TRUE},
    };
    int result = 0;
    set_expected_results("6. the frames of a check", NULL, NULL, NULL, 1);
    world_t world = {.what = "the frames of a check", .max_bytes = BIG, .can_fail = TRUE};
    seed = 32;
    open_world(&world, FALSE, FALSE);
    to_the_end(&world, FALSE);
    world.is_end = FALSE;
    for(size_t i = 0; i < ARRAY_SIZE(answers); i++) {
        char title[200];
        snprintf(title, sizeof(title), "6. an answer %s", answers[i].what);
        json_t *jn_asked = asked_of_check(&world);
        result += expect_int("6. it asks", jn_asked? TRUE: FALSE, TRUE);
        json_t *jn_files = json_array();
        size_t idx; json_t *jn_line;
        json_array_foreach(json_object_get(jn_asked, "files"), idx, jn_line) {
            json_array_append_new(jn_files, json_pack("[O, i, s, i]", json_array_get(jn_line, 0), 0, "", 0));
        }
        json_t *jn_answer = json_pack("{s:s, s:O, s:O, s:i, s:i, s:o}", "cmd", "replica-checked",
            "try", json_object_get(jn_asked, "try"), "number", json_object_get(jn_asked, "number"),
            "epoch", 1, "round", 1, "files", jn_files);
        json_t *jn_value = json_loads(answers[i].value, JSON_DECODE_ANY, NULL);
        if(strcmp(answers[i].field, "more") == 0) {
            json_array_append_new(jn_files, jn_value);
        } else if(answers[i].of_line) {
            json_array_set_new(json_array_get(jn_files, 0), (size_t)atoi(answers[i].field), jn_value);
        } else {
            json_object_set_new(jn_answer, answers[i].field, jn_value);
        }
        result += expect_int(title, tr2_replica_keeper_take(world.keeper, jn_answer, NULL, 0), answers[i].is_good? 0: -1);
        json_t *jn_again = json_deep_copy(jn_answer);
        JSON_DECREF(jn_answer)
        json_t *jn_checked = tr2_replica_keeper_checked(world.keeper);
        if(answers[i].is_good) {
            result += expect_int("6. the check goes on", jn_checked == NULL, TRUE);
            json_object_set(jn_again, "number", json_object_get(jn_asked, "number"));
            json_object_del(jn_again, "epoch");
            result += expect_int("6. it still waits for its own", tr2_replica_keeper_take(world.keeper, jn_again, NULL, 0), -1);
        } else {
            result += expect_answer("6. why it ended", kw_get_str(0, jn_checked, "cause", "", 0), "is not one");
        }
        JSON_DECREF(jn_again)
        JSON_DECREF(jn_checked)
        cut_link(&world);
    }
    tr2_replica_keeper_end_check(world.keeper);

    /*
     *  A node that does not answer
     */
    result += expect_int("6. it asks", asked_of_check(&world) != NULL, TRUE);
    tr2_replica_keeper_step(world.keeper, SLICE_MS);
    json_int_t answer_ms = tr2_replica_keeper_wait_ms(world.keeper);
    result += expect_int("6. it waits for the answer", answer_ms > AN_ANSWER/2 && answer_ms <= AN_ANSWER, TRUE);
    is_silent = TRUE;
    tr2_replica_keeper_step(world.keeper, SLICE_MS);
    is_silent = FALSE;
    json_t *jn_silent = tr2_replica_keeper_checked(world.keeper);
    result += expect_answer("6. it waits no more", kw_get_str(0, jn_silent, "cause", "", 0), "does not answer");
    result += expect_int("6. nothing is waited for", tr2_replica_keeper_wait_ms(world.keeper) == -1, TRUE);
    JSON_DECREF(jn_silent)
    cut_link(&world);

    /*
     *  Nor a node that answers what nobody asked, or that leaves a round in the middle
     */
    result += expect_int("6. it asks", asked_of_check(&world) != NULL, TRUE);
    tr2_replica_keeper_step(world.keeper, SLICE_MS);
    json_t *jn_other = json_pack("{s:s, s:O, s:i, s:i, s:i, s:[]}", "cmd", "replica-checked",
        "try", json_object_get(world.to_sender.frames[0].kw, "try"), "number", 0, "epoch", 1, "round", 1, "files");
    result += expect_int("6. an answer of before", tr2_replica_keeper_take(world.keeper, jn_other, NULL, 0), 0);
    JSON_DECREF(jn_other)
    is_silent = TRUE;
    tr2_replica_keeper_step(world.keeper, SLICE_MS);
    is_silent = FALSE;
    jn_silent = tr2_replica_keeper_checked(world.keeper);
    result += expect_answer("6. it is no answer", kw_get_str(0, jn_silent, "cause", "", 0), "does not answer");
    JSON_DECREF(jn_silent)
    cut_link(&world);

    result += expect_int("6. it asks", asked_of_check(&world) != NULL, TRUE);
    clear_way(&world.to_sender);
    add_big_file(&world);
    tranger2_journal_round(world.journal);
    take_picture(&world);
    BOOL in_a_round = FALSE;
    for(int turn = 0; turn < 10000 && !in_a_round; turn++) {
        one_turn(&world, 2);
        json_t *kw_next = world.to_keeper.n > 0? world.to_keeper.frames[0].kw: NULL;
        in_a_round = (kw_next && strcmp(kw_get_str(0, kw_next, "cmd", "", 0), "replica-bytes") == 0)? TRUE: FALSE;
        if(!in_a_round) {
            one_turn(&world, 3);
        }
    }
    result += expect_int("6. a round is on", in_a_round, TRUE);
    one_unit = FALSE;
    tr2_replica_keeper_step(world.keeper, SLICE_MS);
    result += expect_int("6. the check goes on", tr2_replica_keeper_checked(world.keeper) == NULL, TRUE);
    answer_ms = tr2_replica_keeper_wait_ms(world.keeper);
    result += expect_int("6. it waits for the end of the round", answer_ms > AN_ANSWER/2 && answer_ms <= AN_ANSWER, TRUE);
    is_silent = TRUE;
    tr2_replica_keeper_step(world.keeper, SLICE_MS);
    is_silent = FALSE;
    jn_silent = tr2_replica_keeper_checked(world.keeper);
    result += expect_answer("6. the round does not end", kw_get_str(0, jn_silent, "cause", "", 0), "leave no time for it");
    JSON_DECREF(jn_silent)

    /*
     *  With no link it waits for the next one, with no end
     */
    result += expect_int("6. another check", tr2_replica_keeper_check(world.keeper, FALSE), 1);
    tr2_replica_keeper_step(world.keeper, SLICE_MS);
    result += expect_int("6. it has a time", tr2_replica_keeper_wait_ms(world.keeper) > 0, TRUE);
    cut_link(&world);
    is_silent = TRUE;
    for(int turn = 0; turn < 100; turn++) {
        tr2_replica_keeper_step(world.keeper, SLICE_MS);
    }
    is_silent = FALSE;
    result += expect_int("6. it does not end with no link", tr2_replica_keeper_checked(world.keeper) == NULL, TRUE);
    result += expect_int("6. it has no time with no link", tr2_replica_keeper_wait_ms(world.keeper) == -1, TRUE);
    tr2_replica_keeper_end_check(world.keeper);

    /*
     *  Nor when the link ends while a round goes to the disk
     */
    world_t slow = {.what = "a round goes to the disk", .max_bytes = BIG};
    close_world(&world);
    open_world(&slow, FALSE, TRUE);
    to_the_end(&slow, FALSE);
    append(slow.tranger, "tracks", "K000", DAY1);
    tranger2_journal_round(slow.journal);
    take_picture(&slow);
    result += expect_int("6. a check", tr2_replica_keeper_check(slow.keeper, FALSE), 1);
    for(int turn = 0; turn < 400; turn++) {     // the loop does not run: nothing gets to the disk
        one_turn(&slow, 2 + turn % 3);
    }
    cut_link(&slow);
    tr2_replica_keeper_step(slow.keeper, SLICE_MS);
    json_int_t wait_ms = tr2_replica_keeper_wait_ms(slow.keeper);
    result += expect_int("6. it has no time while it is written", wait_ms < AN_ANSWER/2, TRUE);
    tr2_replica_keeper_end_check(slow.keeper);
    to_the_end(&slow, FALSE);
    result += expect_int("6. it goes on", slow.broken, FALSE);
    close_world(&slow);
    open_world(&world, FALSE, FALSE);
    to_the_end(&world, FALSE);
    world.is_end = FALSE;

    for(size_t i = 0; i < ARRAY_SIZE(asked) + 2; i++) {
        BOOL is_path = i < ARRAY_SIZE(asked)? TRUE: FALSE;
        BOOL is_good = is_path? asked[i].is_good: FALSE;
        char title[200];
        snprintf(title, sizeof(title), "6. it asks for %s", is_path? asked[i].what: "what no check asks for");
        some_turns(&world, 400);
        result += expect_state(&world, "6. the sender is ready", "following");
        json_t *jn_files = json_array();
        for(int n = i == ARRAY_SIZE(asked)? 1001: 1; n > 0; n--) {
            json_array_append_new(jn_files, json_pack("[s, I]", is_path? asked[i].path: "x", is_path? asked[i].size: 0));
        }
        json_t *jn_frame = json_pack("{s:s, s:I, s:o}", "cmd", "replica-check", "try", world.last_try + 1, "files", jn_files);
        if(i != ARRAY_SIZE(asked) + 1) {
            json_object_set_new(jn_frame, "number", json_integer(1));
        }
        result += expect_int(title, answer_sender(&world, jn_frame), is_good? 0: -1);
        if(is_good) {
            const char *said = next_cmd(&world);
            for(int rest = 0; rest < 20 && strcmp(said, "nothing") == 0; rest++) {
                json_int_t wait_ms = tr2_replica_sender_wait_ms(world.sender);
                result += expect_int("6. when it goes on", wait_ms >= 0 && wait_ms < 1000, TRUE);
                said = next_cmd(&world);
            }
            result += expect_answer(title, said, "replica-checked");
        } else {
            cut_link(&world);
        }
    }

    /*
     *  Bytes that no sender would read in one answer, and what no replica has
     */
    some_turns(&world, 400);
    result += expect_int("6. too many bytes", answer_sender(&world, json_pack("{s:s, s:I, s:i, s:[[s, I], [s, i]]}",
        "cmd", "replica-check", "try", world.last_try + 1, "number", 1,
        "files", "tracks/x", (json_int_t)1 << 40, "tracks/y", 1)), -1);
    BOOL is_promoted = FALSE;
    result += expect_answer("6. and why", tr2_replica_sender_why(world.sender, &is_promoted), "a check that cannot be answered");
    cut_link(&world);
    some_turns(&world, 400);
    result += expect_int("6. what no replica has", in_root(
        "echo x | tee store/tracks/a.new store/tracks/a.tmp store/tracks/disks/a store/tracks/a >/dev/null"), 0);
    result += expect_int("6. it asks for it", answer_sender(&world, json_pack("{s:s, s:I, s:i, s:[[s, i], [s, i], [s, i], [s, i]]}",
        "cmd", "replica-check", "try", world.last_try + 1, "number", 1,
        "files", "tracks/a.new", 2, "tracks/a.tmp", 2, "tracks/disks/a", 2, "tracks/a", 2)), 0);
    json_t *jn_said = next_frame_with(&world, "files");
    for(int i = 0; i < 4; i++) {
        json_t *jn_line = json_array_get(json_object_get(jn_said, "files"), (size_t)i);
        const char *text = json_string_value(json_array_get(jn_line, 2));
        result += expect_int("6. it gets it", text && *text, i == 3);
    }
    JSON_DECREF(jn_said)
    in_root("rm store/tracks/a store/tracks/a.new store/tracks/a.tmp store/tracks/disks/a");

    result += expect_int("6. it is good", world.broken, FALSE);
    close_world(&world);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Somebody writes all the time. The keeper gets a write some rounds after a look,
 *  and what was not there yet is no difference
 ***************************************************************************/
PRIVATE int test_check_with_writes(uint32_t with_seed)
{
    int result = 0;
    set_expected_results("6. the check, with writes", NULL, NULL, NULL, 1);
    result += expect_int("6. with writes", replica_with_writes("6", with_seed, 20000,
        with_seed % 5 == 0, BIG, with_seed % 7 == 6), TRUE);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Somebody writes before each answer and after it, and the two sides say each time the
 *  same. It is no difference, but for a file that only grows: its first bytes are other ones
 ***************************************************************************/
PRIVATE int test_comes_and_goes(world_t *world)
{
    #define DIFFERS "The replica of a store has something that is not what its store has"
    static const struct {
        const char *what;
        const char *path;           // it is looked at
        const char *before;         // the check
        const char *at_ask;         // NULL: a record of a key
        const char *at_answer;      // NULL: its key is deleted, "": nothing
        const char *after;
        int changing;
        const char *different;
    } cases[] = {
        {"a key that comes and goes", "tracks/keys/", "true", NULL, NULL, "true", 1, ""},
        {"a directory of the store, that no round says", "tracks/keys/", "true",
            "mkdir store/tracks/keys/x", "rmdir store/tracks/keys/x", "true", 1, ""},
        {"a directory of the replica", "tracks/keys/x/",    // the one of the store: the two sides have the same number
            "mkdir store/tracks/keys/z && cd node/store/tree-*/store/tracks/keys && mkdir x", "true",
            "sleep 0.02 && cd node/store/tree-*/store/tracks/keys && rmdir x && mkdir x",
            "rmdir store/tracks/keys/z node/store/tree-*/store/tracks/keys/x", 1, ""},
        {"a file of the replica", "x", "touch store/z && cd node/store/tree-*/store && touch x", "true",
            "sleep 0.02 && cd node/store/tree-*/store && rm x && touch x", "rm store/z node/store/tree-*/store/x", 1, ""},
        {"a file that only grows", "x", "echo 1 > store/x && echo 2 > $(echo node/store/tree-*/store)/x", "true",
            "echo >> store/x && echo >> $(echo node/store/tree-*/store)/x", "rm store/x node/store/tree-*/store/x", 0, "x"},
    };
    int result = 0;
    for(size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        char title[200];
        snprintf(title, sizeof(title), "6. %s", cases[i].what);
        set_expected_results(title, cases[i].different[0]? json_pack("[{s:s}]", "msg", DIFFERS): NULL, NULL, NULL, 1);
        result += expect_int("6. before", in_root(cases[i].before), 0);
        result += expect_int("6. a check", tr2_replica_keeper_check(world->keeper, FALSE), 1);
        json_t *jn_checked = NULL;
        BOOL is_there = FALSE;
        all_timers_over = TRUE;
        for(int turn = 0; turn < 8*200000 && !jn_checked && !world->broken; turn++) {
            one_turn(world, turn % 8);
            if(!is_there && turn % 8 == 5 && is_about(&world->to_sender, "replica-check", cases[i].path)) {
                is_there = TRUE;
                if(cases[i].at_ask) {
                    in_root(cases[i].at_ask);
                } else {
                    append(world->tranger, "tracks", "COMES", DAY1);
                }
            } else if(is_there && turn % 8 == 2 && is_about(&world->to_keeper, "replica-checked", cases[i].path)) {
                is_there = FALSE;
                if(cases[i].at_answer) {
                    in_root(cases[i].at_answer);
                } else {
                    tranger2_delete_key(world->tranger, "tracks", "COMES");
                    all_timers_over = FALSE;    // the next look is after the delete
                    round_arrives(world);
                    some_turns(world, 8*100);
                    all_timers_over = TRUE;
                }
            }
            jn_checked = tr2_replica_keeper_checked(world->keeper);
        }
        all_timers_over = FALSE;
        result += expect_int("6. how many change",
            (int)json_integer_value(json_object_get(jn_checked, "changing_files")), cases[i].changing);
        result += expect_check(cases[i].what, jn_checked, cases[i].different);
        result += expect_int("6. after", in_root(cases[i].after), 0);
        result += test_json(NULL);
    }
    return result;
}

PRIVATE int test_check(void)
{
    #define DEEP_5 "d/d/d/d/d/"
    #define DEEP DEEP_5 DEEP_5 DEEP_5 DEEP_5 DEEP_5 DEEP_5 "d"
    #define DEEP_LEVELS 31          // one more than a path of a copy can have
    #define CANNOT_READ "Cannot read a file or a directory, to compare a store with its replica"
    #define KEYS "tracks/keys/K000/"
    #define IN_KEYS "cd node/store/tree-*/store/" KEYS " && "
    #define IN_STORE "cd store/" KEYS " && "
    #define CHANGE_BYTE(file) "touch -r " file " $OLDPWD/time && printf '#' | dd of=" file " bs=1 seek=5 conv=notrunc status=none && " \
        "touch -r $OLDPWD/time " file " && rm $OLDPWD/time"
    static const struct {
        const char *what;
        const char *command;
        const char *different;
        const char *back;           // the repair of the disk of the store
        int cannot_read;            // sides
    } cases[] = {
        {"another byte, with its size and its time", IN_KEYS CHANGE_BYTE("2000-01-01.json"), KEYS "2000-01-01.json", NULL, 0},
        {"another byte in the store", IN_STORE "cp -p 2000-01-01.md2 $OLDPWD/kept && " CHANGE_BYTE("2000-01-01.md2"),
            KEYS "2000-01-01.md2", IN_STORE "cat $OLDPWD/kept > 2000-01-01.md2 && touch -r $OLDPWD/kept 2000-01-01.md2 && rm $OLDPWD/kept", 0},
        {"less bytes", IN_KEYS "truncate -s -1 2000-01-01.md2", KEYS "2000-01-01.md2", NULL, 0},
        {"no bytes", IN_KEYS "truncate -s 0 2000-01-01.json", KEYS "2000-01-01.json", NULL, 0},
        {"more bytes", IN_KEYS "echo >> 2000-01-01.json", KEYS "2000-01-01.json", NULL, 0},
        {"a file that is not there", IN_KEYS "rm 2000-01-01.json", KEYS, NULL, 0},
        {"a directory that is not there", IN_KEYS "cd .. && rm -r K000", "tracks/keys/", NULL, 0},
        {"a file of nobody", IN_KEYS "touch x", KEYS " " KEYS "x", NULL, 0},
        {"a directory of nobody", IN_KEYS "cd ../../.. && mkdir -p x/y", "/ x/ x/y/", NULL, 0},
        {"a file that is a directory", IN_KEYS "rm 2000-01-01.json && mkdir 2000-01-01.json", KEYS "2000-01-01.json/", NULL, 0},
        {"a file with another name", IN_KEYS "mv 2000-01-01.json x", KEYS "x", NULL, 0},
        {"two of them", IN_KEYS "echo >> 2000-01-01.json && echo >> ../../topic_desc.json",
            KEYS "2000-01-01.json tracks/topic_desc.json", NULL, 0},
        {"a file that cannot be read", IN_KEYS "chmod 0 2000-01-01.json", KEYS "2000-01-01.json", NULL, 1},
        {"a file of the store that cannot be read", IN_STORE "chmod 0 2000-01-01.md2", KEYS "2000-01-01.md2",
            IN_STORE "chmod 0660 2000-01-01.md2", 1},
        {"a file that no side can read", "chmod 0 store/" KEYS "2000-01-01.md2 node/store/tree-*/store/" KEYS "2000-01-01.md2",
            KEYS "2000-01-01.md2",
            "chmod 0660 store/" KEYS "2000-01-01.md2 node/store/tree-*/store/" KEYS "2000-01-01.md2", 2},
        {"a file of the store that is a fifo", IN_STORE "mv 2000-01-01.md2 $OLDPWD/kept && mkfifo 2000-01-01.md2",
            KEYS " " KEYS "2000-01-01.md2", IN_STORE "rm 2000-01-01.md2 && mv $OLDPWD/kept 2000-01-01.md2", 0},
        {"what no replica has", IN_STORE "touch x.new x.tmp && ln -s x y && mkdir -p ../../disks/z", "",
            IN_STORE "rm -r x.new x.tmp y ../../disks/z", 0},
    };
    int result = 0;
    uint64_t t0 = time_in_milliseconds_monotonic();
    set_expected_results("6. the check, with nothing to find", NULL, NULL, NULL, 1);
    world_t world = {.what = "the check", .max_bytes = BIG};
    seed = 31;
    open_world(&world, TRUE, FALSE);
    result += expect_int("6. there is no replica yet", tr2_replica_keeper_check(world.keeper, FALSE), 0);
    to_the_end(&world, FALSE);
    world.is_end = FALSE;
    json_t *jn_checked = check_now(&world, FALSE);
    char count[200];
    snprintf(count, sizeof(count), "test $(find store -type f -not -name '*.new' -not -name '*.tmp' -not -path '*/disks/*' | wc -l) = %d",
        (int)json_integer_value(json_object_get(jn_checked, "files")));
    result += expect_int("6. it looks at all the files", in_root(count), 0);
    snprintf(count, sizeof(count), "test $(find store -type f -not -name '*.new' -not -name '*.tmp' -not -path '*/disks/*' "
        "-printf '%%s\\n' | awk '{n += $1} END {print n}') = %lld",
        (long long)json_integer_value(json_object_get(jn_checked, "bytes")));
    result += expect_int("6. and at all their bytes", in_root(count), 0);
    result += expect_int("6. nobody writes", (int)json_integer_value(json_object_get(jn_checked, "changing_files")), 0);
    result += expect_check("nothing", jn_checked, "");
    result += expect_int("6. its result is one", tr2_replica_keeper_checked(world.keeper) == NULL, TRUE);
    result += test_json(NULL);

    for(size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        char title[200];
        snprintf(title, sizeof(title), "6. %s", cases[i].what);
        json_t *jn_logs = json_array();
        for(int look = 0; look < 2*cases[i].cannot_read; look++) {
            json_array_append_new(jn_logs, json_pack("{s:s}", "msg", CANNOT_READ));
        }
        for(const char *p = cases[i].different; p && *p; p = strchr(p, ' ')? strchr(p, ' ') + 1: NULL) {
            json_array_append_new(jn_logs, json_pack("{s:s}", "msg", DIFFERS));
            json_array_append_new(jn_logs, json_pack("{s:s}", "msg", DIFFERS));
        }
        for(int look = 0; look < 2*cases[i].cannot_read; look++) {
            json_array_insert_new(jn_logs, 2*cases[i].cannot_read + 1, json_pack("{s:s}", "msg", CANNOT_READ));
        }
        set_expected_results(title, jn_logs, NULL, NULL, 1);
        result += expect_int("6. it is spoiled", in_root(cases[i].command), 0);

        /*
         *  It is found and not repaired, so it is found again, with a link that is cut
         *  in the middle
         */
        result += expect_check(cases[i].what, check_now(&world, FALSE), cases[i].different);
        int bases = world.bases;
        world.can_fail = TRUE;      // the keeper refuses its node, that begins again
        result += expect_int("6. the second one", tr2_replica_keeper_check(world.keeper, cases[i].back? FALSE: TRUE), 1);
        world.base_bytes = 0;
        some_turns(&world, 8*(1 + (int)i));
        cut_link(&world);
        result += expect_check(cases[i].what, check_now(&world, FALSE), cases[i].different);
        if(cases[i].back) {
            result += expect_int("6. the store is good again", in_root(cases[i].back), 0);
        }
        to_the_end(&world, FALSE);
        world.can_fail = FALSE;
        world.is_end = FALSE;
        result += expect_int("6. it is good", world.broken, FALSE);
        result += expect_int("6. it asked for a base", world.bases - bases, cases[i].back? 0: 1);
        result += expect_int("6. only the files that differ came", world.base_bytes < 60*1000, TRUE);
        result += test_json(NULL);
    }

    set_expected_results("6. the check, with nothing to find again", NULL, NULL, NULL, 1);
    int bases = world.bases;
    result += expect_check("nothing to repair", check_now(&world, TRUE), "");
    to_the_end(&world, FALSE);
    world.is_end = FALSE;
    result += expect_int("6. it asked for no base", world.bases - bases, 0);

    /*
     *  Somebody writes a file between the two looks of the two sides, each time
     */
    int flag = 0;
    json_t *jn_report;
    result += expect_int("6. a file that changes", tr2_replica_keeper_check(world.keeper, FALSE), 1);
    jn_checked = NULL;
    all_timers_over = TRUE;
    for(int turn = 0; turn < 8*200000 && !jn_checked; turn++) {
        one_turn(&world, turn % 8);
        json_t *jn_asked = world.to_sender.n > 0? world.to_sender.frames[0].kw: NULL;
        if(turn % 8 == 5 && jn_asked && strcmp(kw_get_str(0, jn_asked, "cmd", "", 0), "replica-check") == 0) {
            tranger2_set_user_flag(world.tranger, "tracks", "IN_PLACE", DAY1, 1, 1u << (flag % 16), (flag/16) % 2 == 0);
            flag++;
        }
        jn_checked = tr2_replica_keeper_checked(world.keeper);
    }
    all_timers_over = FALSE;
    result += expect_int("6. it is said", (int)json_integer_value(json_object_get(jn_checked, "changing_files")), 1);
    result += expect_check("a file that changes", jn_checked, "");
    result += test_json(NULL);
    result += test_comes_and_goes(&world);

    /*
     *  A keeper that was killed when a base was the replica, and had no name yet. It gets
     *  its name in the first steps, and no check looks for it before
     */
    set_expected_results("6. a base with no name yet", NULL, NULL, NULL, 1);
    kill_keeper(&world);
    result += expect_int("6. the base has no name", in_root("cd node/store && tree=$(echo tree-*) && "
        "sed -i 's/\"base_id\": *\"\"/\"base_id\": \"77\"/' replica.json && grep -q '\"77\"' replica.json && mv $tree 77"), 0);
    tr2_close_replica_keeper(world.keeper);
    open_keeper(&world);
    result += expect_int("6. no check yet", tr2_replica_keeper_check(world.keeper, FALSE), 0);
    to_the_end(&world, FALSE);
    world.is_end = FALSE;
    result += expect_int("6. it has its name", in_root("test ! -e node/store/77 && test -d node/store/tree-*/store"), 0);
    result += expect_int("6. a check now", tr2_replica_keeper_check(world.keeper, FALSE), 1);
    cut_link(&world);
    result += test_json(NULL);

    /*
     *  A path with more directories than a copy can have: no frame can ask for it
     */
    json_t *jn_deep = json_array();
    for(int i = 0; i < 20; i++) {
        json_array_append_new(jn_deep, json_pack("{s:s}", "msg", DIFFERS));
    }
    set_expected_results("6. a path too deep", jn_deep, NULL, NULL, 1);
    result += expect_int("6. a path too deep", in_root("cd node/store/tree-*/store && mkdir -p " DEEP " && touch " DEEP "/x"), 0);
    jn_checked = check_now(&world, FALSE);
    result += expect_answer("6. the check goes to its end", kw_get_str(0, jn_checked, "cause", "", 0), "");
    result += expect_int("6. all of them", (int)json_integer_value(json_object_get(jn_checked, "different_files")), DEEP_LEVELS + 2);
    JSON_DECREF(jn_checked)
    in_root("rm -r node/store/tree-*/store/d");
    result += test_json(NULL);

    /*
     *  More than what waits, and more than what is said
     */
    json_t *jn_logs = json_array();
    for(int i = 0; i < 20; i++) {
        json_array_append_new(jn_logs, json_pack("{s:s}", "msg", DIFFERS));
    }
    set_expected_results("6. many files", jn_logs, NULL, NULL, 1);
    result += expect_int("6. many files", in_root("cd node/store/tree-*/store && mkdir many && cd many && seq 1500 | xargs touch"), 0);
    jn_checked = check_now(&world, FALSE);
    result += expect_int("6. all of them", (int)json_integer_value(json_object_get(jn_checked, "different_files")), 1502);
    result += expect_int("6. the first ones", (int)json_array_size(json_object_get(jn_checked, "different")), 20);
    JSON_DECREF(jn_checked)
    result += test_json(NULL);

    /*
     *  The store begins again, with a base, while a check waits to look again at those files
     */
    set_expected_results("6. a base in the middle of a check", NULL, NULL, NULL, 1);
    result += expect_int("6. a check for a base", tr2_replica_keeper_check(world.keeper, FALSE), 1);
    all_timers_over = TRUE;
    for(int turn = 0; turn < 40; turn++) {
        some_turns(&world, 8);
    }
    all_timers_over = FALSE;
    jn_report = tr2_replica_keeper_report(world.keeper);
    result += expect_int("6. it is on", json_is_object(json_object_get(jn_report, "check")), TRUE);
    JSON_DECREF(jn_report)
    cut_link(&world);
    in_root("rm -rf journals/*");
    while((json_int_t)time(NULL) <= world.picture_epoch) {
        usleep(20*1000);        // an epoch is a second
    }
    start_store_again(&world);
    to_the_end(&world, FALSE);
    world.is_end = FALSE;
    jn_report = tr2_replica_keeper_report(world.keeper);
    result += expect_int("6. it ended with the tree that it looked at", json_is_object(json_object_get(jn_report, "check")), FALSE);
    JSON_DECREF(jn_report)
    result += expect_int("6. and with no result", tr2_replica_keeper_checked(world.keeper) == NULL, TRUE);
    result += expect_check("the new tree", check_now(&world, FALSE), "");
    result += test_json(NULL);
    close_world(&world);
    printf("  %d ms: the check\n", (int)(time_in_milliseconds_monotonic() - t0));

    result += test_check_frames();
    result += test_check_with_writes(1);
    result += test_check_with_writes(4);
    result += test_check_with_writes(5);
    return result;
}

PRIVATE int test_mutated(int first_seed, int n_seeds)
{
    int result = 0;
    int failures = 0;
    uint64_t t0 = time_in_milliseconds_monotonic();
    gobj_log_del_handler("test_capture");       // the replica can break or not
    gobj_log_del_handler("stdout");
    for(int with_seed = first_seed; with_seed < first_seed + n_seeds; with_seed++) {
        world_t world = {.what = "4. mutated", .max_bytes = BIG, .can_fail = TRUE, .to_mutate = TRUE, .checks = TRUE};
        seed = (uint32_t)with_seed;
        open_world(&world, FALSE, with_seed % 2? TRUE: FALSE);
        for(int turn = 0; turn < 600 && !world.broken; turn++) {
            some_turns(&world, 24);
            if(pick(8) == 0) {
                random_write(world.tranger, FALSE);
            }
        }
        result += expect_int("4. nothing is out of its place", in_root(
            "test -z \"$(ls -A node | grep -vx store)\" && test ! -e out && test ! -e node/out && test ! -e ../out && test ! -e ../../out"), 0);
        world.to_mutate = FALSE;
        kill_keeper(&world);
        start_store_again(&world);
        to_the_end(&world, FALSE);
        result += expect_int("4. after them, it is good", world.broken, FALSE);
        failures += world.failures;
        close_world(&world);
    }
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);
    result += expect_int("4. some of them are refused", failures > 5 || n_seeds == 1, TRUE);
    printf("  %d ms: %d seeds with frames that are not good, %d failures\n",
        (int)(time_in_milliseconds_monotonic() - t0), n_seeds, failures);
    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);

    /*
     *  The INFOs of the writes are not of this test
     */
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);

    BOOL only_check = (argc > 1 && strcmp(argv[1], "check") == 0)? TRUE: FALSE;
    BOOL only_directed = (argc > 1 && strcmp(argv[1], "directed") == 0)? TRUE: FALSE;
    build_path(path_test, sizeof(path_test), getenv("HOME"), "tests_yuneta",
        only_check? CHECK_DATABASE: only_directed? DIRECTED_DATABASE: DATABASE, NULL);
    build_path(path_store, sizeof(path_store), path_test, "store", NULL);
    build_path(path_journals, sizeof(path_journals), path_test, "journals", NULL);
    build_path(path_node, sizeof(path_node), path_test, "node", NULL);
    mkrdir(path_test, 02770);
    helper_quote2doublequote(schema_files);

    int result = 0;
    if(argc > 1 && strcmp(argv[1], "undone") == 0) {
        result += test_undone();
        result += test_undone_with_stop();
    } else if(argc > 1 && strcmp(argv[1], "journal") == 0) {
        result += test_journal_not_read();
        result += test_damaged_segment();
        result += test_store_that_begins_to_compress();
        result += test_segment_while_read();
        result += test_removed_epoch();
        result += test_old_epoch();
        result += test_purged_files();
        result += test_base_left();
        result += test_long_name();
    } else if(argc > 2 && strcmp(argv[1], "mutated") == 0) {
        result += test_mutated(atoi(argv[2]), 1);
    } else if(argc > 1 && strcmp(argv[1], "finish") == 0) {
        result += test_finish();
    } else if(only_check) {
        for(int i = 2; i < argc; i++) {
            result += test_check_with_writes((uint32_t)atoi(argv[i]));
        }
        result += argc == 2? test_check(): 0;
    } else if(argc > 1 && strcmp(argv[1], "window") == 0) {
        result += test_slow_keeper();
    } else if(argc > 1 && strcmp(argv[1], "sender") == 0) {
        result += test_sender();
        result += test_missing_file();
    } else if(argc > 1 && strcmp(argv[1], "frames") == 0) {
        result += test_check_frames();
    } else if(only_directed) {
        result += test_troubles();
        result += test_disks();
        result += test_every_crash();
        result += test_ack();
        result += test_undone();
        result += test_undone_with_stop();
        result += test_base_left();
        result += test_long_name();
        result += test_slow_keeper();
        result += test_finish();
        result += test_master_in_replica();
        result += test_refused();
        result += test_bad_lists();
        result += test_sender();
        result += test_missing_file();
        result += test_journal_not_read();
        result += test_damaged_segment();
        result += test_store_that_begins_to_compress();
        result += test_segment_while_read();
        result += test_removed_epoch();
        result += test_old_epoch();
        result += test_purged_files();
    } else {
        result += test_random(argc, argv);
    }
    if(argc == 1) {
        result += test_controls();
        result += test_mutated(1, 4);
    }
    if(result == 0) {
        rmrdir(path_test);
    }

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("<-- %sTEST OK%s: %s\n", On_Green BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}
