/****************************************************************************
 *          test_delete_key_propagation.c
 *
 *  Regression coverage for tranger2_delete_key() → subscriber propagation:
 *      - do_test_rt_mem_specific_key: rt_mem listening for a specific key
 *        receives a key_deleted callback when that key is deleted.
 *      - do_test_rt_mem_all_keys:     rt_mem listening for "" (any) is
 *        notified on every delete with the right deleted key.
 *      - do_test_rt_mem_filter_skip:  rt_mem listening for key A is NOT
 *        notified when key B is deleted.
 *      - do_test_rt_disk_in_process:  rt_disk on the master's own tranger
 *        receives the callback through the inotify FS_SUBDIR_DELETED branch.
 *      - do_test_follower:            a real follower: each feed hears a
 *        delete exactly once, with and without records since it opened, its
 *        cache loses the key, and a feed may close itself from the callback.
 *      - do_test_cache_cleared:       topic.cache rollup loses the entry.
 *      - do_test_signal_dir_seen:     the master signals a delete by making
 *        a directory `.d<seq>.<key>` and removing it; a follower that reads
 *        the IN_CREATE in between finds the directory there (the test holds
 *        the rmdir() of the master's signal). The feed is told nothing
 *        until the signal goes, then once. Nor when the master writes the
 *        key AGAIN while the signal is held: the live key stays in the
 *        follower's cache, and nothing of the delete is kept after every
 *        feed heard it.
 *      - do_test_reborn_before_read: the master deletes a key and writes it
 *        again before the follower reads the signal (one feed, two feeds,
 *        one new record or five): the feed hears the delete, then every
 *        record of the key born again, R1..Rn, and its cache keeps the
 *        key. Up to 7.25.20 the scan at the signal's IN_CREATE read the new
 *        key's file against the OLD key's cell: one new record was never
 *        handed, five were handed as R4 R5 (the next append handed R1..R6),
 *        and the delete heard after took the live key out of the cache.
 *      - do_test_reborn_window: the same with any key and any number of
 *        rebirths in the part of the stream not read yet: a key the
 *        follower never saw (written, deleted, written again: it is told
 *        `deleted`, then R1), and a key deleted and written again two and
 *        three times (`deleted`, then the last key's records). No record is
 *        handed before a delete still ahead of it. Up to the fix a key new
 *        to the follower was read at once: [R1 DEL] and the live key out of
 *        the cache; [DEL R1 DEL] for two rebirths.
 *      - do_test_race_in_batch: the master in another process deletes a new
 *        key and writes it again between the batch's question (where the
 *        queue ends) and the read of its directory (from the record
 *        callback of the key before it): `deleted`, then the new records
 *        (up to the fix [R1 DEL], the key out of the cache).
 *      - do_test_inflight_open: a feed opened while a delete is in flight,
 *        signalled after it was watched: the delete is not new to it, and
 *        the first feed is not told it again at its next overflow (up to
 *        the fix [DEL DEL]).
 *      - do_test_opened_after_heard: a feed opened AFTER another feed heard
 *        a delete, and signalled then: its signal is that delete, known by
 *        its sequence (up to the fix it was taken for a new one, and the
 *        first feed was told it again at its next overflow: [DEL DEL]).
 *      - do_test_odd_keys: a key starting with '#', a key too long for the
 *        signal's name (signalled by its sha256) and the key `#<that hash>`:
 *        each delete forgets its own key, and only it, and EACH of two
 *        feeds is told the three (the long key was told to the first feed
 *        only: its name was looked up in the cache the first feed had
 *        just made forget it).
 *      - do_test_delete_seq_record: the record of the master's delete
 *        sequence (`<topic>/delete_seq.json`): made at the open, the
 *        sequence taken before the key leaves keys/ (read at the rename()
 *        that moves it out; a delete that fails has taken it, and keeps it:
 *        never given back), a signal the
 *        master could not remove heard at its next open (an older one, followed by other deletes, removed
 *        unheard), an unreadable record refusing the delete and left as
 *        it is, a follower with no record saying that it hears no delete.
 *      - do_test_second_delete_in_doubt: a feed opened in flight that never
 *        hears the first delete hears a SECOND delete of the key first: a
 *        new one, by its sequence (up to the fix it was taken for the first
 *        one, and told again at the feed's next overflow: [DEL DEL]).
 *      - do_test_known_reborn_fd: a key the follower read, deleted and
 *        written again in the same day file: its new records are read from
 *        the new file (up to the fix through the old file's descriptor:
 *        short reads, records lost).
 *      - do_test_second_file_first: a second file of a new key linked
 *        while its directory waits to be read: read with it, in order (up
 *        to the fix [R1 R1], R2 lost).
 *      - do_test_close_races_master: the master writes a new key in the
 *        middle of the close of a follower's feed (from __wrap_rmdir(), in
 *        the removal of its directory). The directory goes, nothing is left
 *        in disks/, and the master closes its side of the feed: the reader
 *        renames the directory away before removing it, where the master
 *        cannot link into it, and the master hears the move. Up to 7.25.21
 *        the master made the key's directory in the one being removed, the
 *        removal failed ("Directory not empty"), and the master went on
 *        linking into it for ever. A leading dot is no rt id, and a
 *        `.closing.*` a dead reader left is removed at the master's next
 *        open (one of a live process is not). The name carries the start
 *        time of the process: one whose pid lives but started at another
 *        time is a pid reused, and its leftover is removed. Up to 7.25.21
 *        the name had the pid alone, and it stayed.
 *      - do_test_master_rt_disk_reborn: a master's own rt_disk feed hears
 *        the delete after the master wrote the key again: the live key
 *        stays in the master's cache.
 *      - do_test_rkey_filter:         a feed opened with an `rkey` (a
 *        regular expression over the keys) is told the deletes of the keys
 *        it matches and of no other: an rt_mem feed of the master and an
 *        rt_disk feed of a follower. Up to 7.25.20 the delete looked at
 *        the exact `key` only, and an rkey feed heard every key deleted.
 *      - do_test_rmrdir_fails:        a key that cannot be moved out of
 *        keys/ is NOT deleted, nor announced: the notices go out after it
 *        left. A key moved out whose directory cannot be emptied is deleted
 *        all the same, announced once, and the directory left is swept at
 *        the master's next open. Up to 7.27.5 a key without a base was
 *        removed in place, and a removal that failed half way renumbered
 *        it.
 *      - do_test_rmrdir_fails_filtered: a delete that fails with no file
 *        removed leaves a FILTERED paging iterator of the key its rows.
 *        Up to 7.25.4 the failure emptied its index (a filtered index
 *        is built only at the open): total_rows 0 for a key still on disk.
 *      - do_test_key_dir_unstatable: a key whose directory cannot be
 *        stat'ed (EIO, EACCES on keys/) is not "not found": the delete
 *        answers -1, announces nothing, and the key keeps its records.
 *        Up to 7.25.4 it was taken as not found: 0, the key dropped from
 *        the cache, the delete announced, and the files left on disk.
 *      - do_test_keys_list_fails:    a follower opens a feed and the list of
 *        keys/ ends half way (its readdir() fails): an ERROR, and no key is
 *        told as deleted. Up to 7.44.5 each key that the list did not name
 *        was told as deleted, and left the cache.
 *      - do_test_mirror_fails:       the delete cannot list disks/ (its
 *        opendir() or its readdir() fails): the feeds of the replicas are
 *        not told, and that is logged. Up to 7.25.4 it was silent.
 *
 *  The failures of stat(), opendir() and readdir() are made by the
 *  __wrap_*() below (the test links with --wrap=stat,opendir,readdir), for
 *  the one path each is told to fail; __wrap_rmdir() holds the master's
 *  delete signals for do_test_signal_dir_seen, and __wrap_rename() reads the
 *  delete sequence when a key leaves keys/.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <signal.h>
#include <limits.h>
#include <errno.h>
#include <unistd.h>
#include <dirent.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <fs_watcher.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP "test_delete_key_propagation"

#define DATABASE    "tr_delete_key_propagation"
#define TOPIC_NAME  "topic_delete_key_propagation"
#define KEY_A       "0000000000000000001"
#define KEY_B       "0000000000000000002"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000

/***************************************************************
 *              A stat(), opendir(), readdir() that fail
 ***************************************************************/
int __real_stat(const char *path, struct stat *st);
int __wrap_stat(const char *path, struct stat *st);
DIR *__real_opendir(const char *name);
DIR *__wrap_opendir(const char *name);
struct dirent *__real_readdir(DIR *dirp);
struct dirent *__wrap_readdir(DIR *dirp);

PRIVATE char failing_stat[PATH_MAX] = "";      // the path whose stat() fails (EIO)
PRIVATE char failing_opendir[PATH_MAX] = "";   // the directory whose opendir() fails (EMFILE)
PRIVATE char failing_readdir[PATH_MAX] = "";   // the directory whose readdir() fails (EIO)
PRIVATE DIR *failing_dirp = NULL;
PRIVATE int wrapped_failures = 0;

int __real_rmdir(const char *path);
int __wrap_rmdir(const char *path);

PRIVATE yev_loop_h yev_loop;
PRIVATE char held_signals[PATH_MAX] = "";      // the disks/ whose delete signals of KEY_A are held
PRIVATE int held_rmdirs = 0;
PRIVATE int count_x = 0, count_y = 0;           // key_deleted of the feeds rtX and rtY
PRIVATE json_t *feed_x = NULL, *feed_y = NULL;
PRIVATE int told_while_held = -1;               // the second feed, its signal only made: told?
PRIVATE json_t *held_master = NULL;             // set: the key is written again in the hold
PRIVATE int append_to(json_t *tranger, json_int_t id, int n);
PRIVATE int (*rmdir_hook)(const char *path, int *ret) = NULL;   // TRUE: it did the rmdir()

int __wrap_rmdir(const char *path)
{
    if(rmdir_hook) {
        int ret = 0;
        if(rmdir_hook(path, &ret)) {
            return ret;
        }
    }
    size_t lp = strlen(held_signals);
    size_t lk = strlen(KEY_A);
    size_t l = strlen(path);
    if(lp && strncmp(path, held_signals, lp)==0 && path[lp]=='/' &&
            l > lk && strcmp(path + l - lk, KEY_A)==0) {
        held_rmdirs++;
        if(held_rmdirs == 1) {
            /*
             *  The first feed signalled: it hears the delete, the other
             *  one now owes it
             */
            int ret = __real_rmdir(path);
            for(int i = 0; i < 200 && count_x + count_y == 0; i++) {
                yev_loop_run_once(yev_loop);
            }
            return ret;
        }
        if(held_rmdirs == 2) {
            /*
             *  The second: its directory made and not removed yet, as when
             *  the master is preempted between the two. Or removed, and the
             *  key written again (its new directory and link) before the
             *  follower reads the signal.
             */
            int ret = 0;
            if(held_master) {
                ret = __real_rmdir(path);
                if(append_to(held_master, 1, 1) < 0) {
                    printf("%sERROR%s --> cannot write the key again\n", On_Red BWhite, Color_Off);
                }
            }
            for(int i = 0; i < 20; i++) {
                yev_loop_run_once(yev_loop);
            }
            told_while_held = strstr(path, "/rtX/")? count_x : count_y;
            if(held_master) {
                return ret;
            }
        }
    }
    return __real_rmdir(path);
}

int __wrap_stat(const char *path, struct stat *st)
{
    if(failing_stat[0] && strcmp(path, failing_stat) == 0) {
        wrapped_failures++;
        errno = EIO;
        return -1;
    }
    return __real_stat(path, st);
}

DIR *__wrap_opendir(const char *name)
{
    if(failing_opendir[0] && strcmp(name, failing_opendir) == 0) {
        wrapped_failures++;
        errno = EMFILE;
        return NULL;
    }
    DIR *dirp = __real_opendir(name);
    if(dirp && failing_readdir[0] && strcmp(name, failing_readdir) == 0) {
        failing_dirp = dirp;
    }
    return dirp;
}

struct dirent *__wrap_readdir(DIR *dirp)
{
    if(dirp && dirp == failing_dirp) {
        failing_dirp = NULL;
        wrapped_failures++;
        errno = EIO;
        return NULL;
    }
    return __real_readdir(dirp);
}

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE size_t deleted_callback_count = 0;
PRIVATE char deleted_callback_last_key[64];
PRIVATE void *deleted_callback_last_user_data = NULL;

PRIVATE int record_loaded_count = 0;

PRIVATE int my_key_deleted_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    void *user_data
)
{
    deleted_callback_count++;
    snprintf(deleted_callback_last_key,
        sizeof(deleted_callback_last_key), "%s", key? key : "");
    deleted_callback_last_user_data = user_data;
    return 0;
}

PRIVATE int my_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    record_loaded_count++;
    JSON_DECREF(record)
    return 0;
}

PRIVATE void reset_callback_state(void)
{
    deleted_callback_count = 0;
    deleted_callback_last_key[0] = '\0';
    deleted_callback_last_user_data = NULL;
    record_loaded_count = 0;
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE void build_paths(
    char *path_root, size_t root_sz,
    char *path_database, size_t db_sz,
    char *path_topic, size_t topic_sz
)
{
    const char *home = getenv("HOME");
    build_path(path_root, root_sz, home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, db_sz, path_root, DATABASE, NULL);
    build_path(path_topic, topic_sz, path_database, TOPIC_NAME, NULL);
}

/*
 *  The loop is the PARAMETER of tranger2_startup(): a "yev_loop" key in the
 *  config is overwritten by it. This test used to put it in the config, so
 *  the rt_disk case never armed inotify and passed through the rt_mem path.
 */
PRIVATE json_t *startup_tranger(const char *path_root, BOOL master, BOOL with_loop)
{
    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i, s:s, s:i, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", master?1:0,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y",
        "xpermission" , 02770,
        "rpermission", 0600
    );
    return tranger2_startup(0, jn_tranger, with_loop? yev_loop: 0);
}

PRIVATE json_t *startup_master(const char *path_root, BOOL with_loop)
{
    return startup_tranger(path_root, TRUE, with_loop);
}

/*
 *  The watcher stops queued by a shutdown complete asynchronously (their
 *  io_uring CQEs free each fs_event): give the loop the turns to run them.
 */
PRIVATE void drain(int turns)
{
    for(int i = 0; i < turns; i++) {
        yev_loop_run_once(yev_loop);
    }
}

PRIVATE int create_topic(json_t *tranger)
{
    json_t *topic = tranger2_create_topic(
        tranger,
        TOPIC_NAME,
        "id",
        "tm",
        json_pack("{s:i, s:s, s:i, s:i}",
            "on_critical_error", 4,
            "filename_mask", "%Y-%m-%d",
            "xpermission" , 02700,
            "rpermission", 0600
        ),
        sf_int_key,
        json_pack("{s:s, s:I, s:s}",
            "id", "",
            "tm", (json_int_t)0,
            "content", ""
        ),
        0
    );
    return topic? 0 : -1;
}

PRIVATE int append_to(json_t *tranger, json_int_t id, int n)
{
    for(int j = 0; j < n; j++) {
        json_t *jn_record = json_pack("{s:I, s:I, s:s}",
            "id", id,
            "tm", (json_int_t)(BASE_T + j),
            "content", "payload"
        );
        md2_record_ex_t md = {0};
        if(tranger2_append_record(tranger, TOPIC_NAME,
                BASE_T + j, 0, &md, jn_record) < 0) {
            return -1;
        }
    }
    return 0;
}

/*
 *  Once every feed heard every delete signal, the follower keeps nothing
 *  of them: `deletes_applied` is pruned below what every feed heard
 */
PRIVATE int expect_applied_pruned(const char *label, json_t *tf)
{
    json_t *applied = json_object_get(tranger2_topic(tf, TOPIC_NAME), "deletes_applied");
    if(json_object_size(applied) == 0) {
        return 0;
    }
    char *s_ = json_dumps(applied, JSON_COMPACT);
    printf("%sERROR%s --> %s: deletes kept after every feed heard them: %s\n",
        On_Red BWhite, Color_Off, label, s_? s_ : "");
    gbmem_free(s_);
    return -1;
}

/***************************************************************************
 *  do_test_rmrdir_fails
 *  A key that cannot be moved out of keys/ (its directory is read-only):
 *  the delete fails, nobody hears it as done, and the key keeps every
 *  record. A key moved out whose directory cannot be emptied (it holds a
 *  directory that cannot be): the key is deleted all the same, heard once,
 *  and the directory left is swept at the master's next open. Up to 7.27.5
 *  a key without a base was removed in place: the second case removed some
 *  of its files and failed, and the key, read again from what was left,
 *  numbered its rows anew. Skipped as root, who removes the files anyway.
 ***************************************************************************/
PRIVATE int find_deleted_key_left(const char *path_topic, char *bf, size_t bfsize)
{
    bf[0] = 0;
    DIR *dir = opendir(path_topic);
    if(!dir) {
        return -1;
    }
    struct dirent *entry;
    while((entry = readdir(dir)) != NULL) {
        if(strncmp(entry->d_name, ".deleted_key.", 13) == 0) {
            build_path(bf, bfsize, path_topic, entry->d_name, NULL);
            break;
        }
    }
    closedir(dir);
    return bf[0]? 0 : -1;
}

PRIVATE int do_test_rmrdir_fails(void)
{
    int result = 0;
    if(geteuid() == 0) {
        printf("  rmrdir_fails: skipped as root\n");
        return 0;
    }
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "rmrdir_fails: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = startup_master(path_root, FALSE);
    if(!tranger || create_topic(tranger) < 0 || append_to(tranger, 1, 3) < 0) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    json_t *rt = tranger2_open_rt_mem(
        tranger, TOPIC_NAME, KEY_A, NULL, my_record_callback, "rmrdir", "", NULL
    );
    tranger2_set_rt_key_deleted_callback(rt, my_key_deleted_callback, NULL);
    result += test_json(NULL);

    set_expected_results(
        "rmrdir_fails: a key that cannot leave keys/ is not deleted, nor announced",
        json_pack("[{s:s},{s:s}]",
            "msg", "Cannot delete key, rename() of its directory out of keys/ FAILED: the key stays as it was",
            "msg", "Cannot delete subdir key: its directory cannot be moved out of keys/, the key stays as it was"
        ),
        NULL, NULL, 1
    );
    char key_dir[PATH_MAX];
    build_path(key_dir, sizeof(key_dir), path_topic, "keys", KEY_A, NULL);
    chmod(key_dir, 0500);   // a directory without write permission cannot move to another parent
    if(tranger2_delete_key(tranger, TOPIC_NAME, KEY_A) == 0) {
        printf("%sERROR%s --> rmrdir_fails: the delete answered done\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    chmod(key_dir, 02700);
    if(deleted_callback_count != 0) {
        printf("%sERROR%s --> rmrdir_fails: a failed delete was announced %zu time(s)\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    json_t *range = tranger2_topic_key_range(tranger, TOPIC_NAME, KEY_A);
    if(kw_get_int(0, range, "rows", -1, 0) != 3) {
        printf("%sERROR%s --> rmrdir_fails: the key after the failed delete: %d rows, expected 3\n",
            On_Red BWhite, Color_Off, (int)kw_get_int(0, range, "rows", -1, 0));
        result += -1;
    }
    JSON_DECREF(range)
    result += test_json(NULL);

    set_expected_results(
        "rmrdir_fails: a key moved out that cannot be emptied is deleted all the same",
        json_pack("[{s:s},{s:s}]",
            "msg", "remove() FAILED",
            "msg", "Key deleted, but its directory moved aside cannot be removed: it is swept at the next open of the topic"
        ),
        NULL, NULL, 1
    );
    char blocker[PATH_MAX];
    char blocked[PATH_MAX];
    build_path(blocker, sizeof(blocker), key_dir, "blocker", NULL);
    build_path(blocked, sizeof(blocked), blocker, "file", NULL);
    mkdir(blocker, 0700);
    FILE *f = fopen(blocked, "w");
    if(f) {
        fclose(f);
    }
    chmod(blocker, 0500);
    if(tranger2_delete_key(tranger, TOPIC_NAME, KEY_A) < 0) {
        printf("%sERROR%s --> rmrdir_fails: the delete of a key moved out failed\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(deleted_callback_count != 1) {
        printf("%sERROR%s --> rmrdir_fails: expected 1 fire, got %zu\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    if(access(key_dir, F_OK) == 0) {
        printf("%sERROR%s --> rmrdir_fails: the key is still in keys/\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    char left[PATH_MAX];
    if(find_deleted_key_left(path_topic, left, sizeof(left)) < 0) {
        printf("%sERROR%s --> rmrdir_fails: no directory of the deleted key is left\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    tranger2_close_rt_mem(tranger, rt);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results(
        "rmrdir_fails: the directory left is swept at the next open",
        json_pack("[{s:s}]",
            "msg", "A directory of a deleted key, left by a delete, was removed"
        ),
        NULL, NULL, 1
    );
    char left_blocker[PATH_MAX];
    build_path(left_blocker, sizeof(left_blocker), left, "blocker", NULL);
    chmod(left_blocker, 0700);
    tranger = startup_master(path_root, FALSE);
    if(!tranger || !tranger2_open_topic(tranger, TOPIC_NAME, TRUE)) {
        result += -1;
    }
    if(access(left, F_OK) == 0) {
        printf("%sERROR%s --> rmrdir_fails: the directory left is not swept\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_rmrdir_fails_filtered
 *  The key directory is read-only: rmrdir() cannot remove any file, and the
 *  delete fails. A FILTERED paging iterator opened before it keeps its
 *  rows: its index is built again from the key's cache, read again from
 *  the disk. Skipped as root, who removes the files anyway.
 ***************************************************************************/
PRIVATE int do_test_rmrdir_fails_filtered(void)
{
    int result = 0;
    if(geteuid() == 0) {
        printf("  rmrdir_fails_filtered: skipped as root\n");
        return 0;
    }
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "rmrdir_fails_filtered: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = startup_master(path_root, FALSE);
    if(!tranger || create_topic(tranger) < 0 || append_to(tranger, 1, 3) < 0) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    json_t *iterator = tranger2_open_iterator(
        tranger, TOPIC_NAME, KEY_A,
        json_pack("{s:I}", "from_t", (json_int_t)BASE_T),   // filtered: it builds an index
        NULL, "filtered", "rmrdir", NULL, NULL
    );
    json_t *page = tranger2_iterator_get_page(tranger, iterator, 1, 10, FALSE);
    if(kw_get_int(0, page, "total_rows", -1, 0) != 3) {
        printf("%sERROR%s --> rmrdir_fails_filtered: %d rows before the delete, expected 3\n",
            On_Red BWhite, Color_Off, (int)kw_get_int(0, page, "total_rows", -1, 0));
        result += -1;
    }
    JSON_DECREF(page)
    result += test_json(NULL);

    set_expected_results(
        "rmrdir_fails_filtered: a delete that removes nothing fails",
        json_pack("[{s:s},{s:s}]",
            "msg", "Cannot delete key, rename() of its directory out of keys/ FAILED: the key stays as it was",
            "msg", "Cannot delete subdir key: its directory cannot be moved out of keys/, the key stays as it was"
        ),
        NULL, NULL, 1
    );
    char key_dir[PATH_MAX];
    build_path(key_dir, sizeof(key_dir), path_topic, "keys", KEY_A, NULL);
    chmod(key_dir, 0550);   // it cannot be moved out of keys/
    if(tranger2_delete_key(tranger, TOPIC_NAME, KEY_A) == 0) {
        printf("%sERROR%s --> rmrdir_fails_filtered: the delete answered done\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    chmod(key_dir, 02700);
    result += test_json(NULL);

    set_expected_results("rmrdir_fails_filtered: the filtered iterator keeps its rows", NULL, NULL, NULL, 1);
    page = tranger2_iterator_get_page(tranger, iterator, 1, 10, FALSE);
    json_int_t total_rows = kw_get_int(0, page, "total_rows", -1, 0);
    size_t data = json_array_size(kw_get_list(0, page, "data", 0, 0));
    if(total_rows != 3 || data != 3) {
        printf("%sERROR%s --> rmrdir_fails_filtered: the filtered iterator after the failed delete: "
            "total_rows %d, %d rows, expected 3 and 3\n",
            On_Red BWhite, Color_Off, (int)total_rows, (int)data);
        result += -1;
    }
    JSON_DECREF(page)
    tranger2_close_iterator(tranger, iterator);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_rt_mem_specific_key
 *  rt_mem listens for KEY_A; delete_key(KEY_A) fires the callback once.
 ***************************************************************************/
PRIVATE int do_test_rt_mem_specific_key(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "rt_mem_specific: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );

    json_t *tranger = startup_master(path_root, FALSE);
    if(!tranger || create_topic(tranger) < 0) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    if(append_to(tranger, 1, 3) < 0) {
        tranger2_shutdown(tranger);
        return -1;
    }
    result += test_json(NULL);

    /*-------------------------------------*
     *  Subscribe with key=KEY_A
     *-------------------------------------*/
    set_expected_results(
        "rt_mem_specific: open + delete fires once",
        NULL, NULL, NULL, 1
    );

    int sentinel = 0;
    json_t *rt = tranger2_open_rt_mem(
        tranger, TOPIC_NAME, KEY_A,
        NULL,
        my_record_callback,
        "specific",
        "", NULL
    );
    if(!rt) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(rt, my_key_deleted_callback, &sentinel);

    if(tranger2_delete_key(tranger, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }

    if(deleted_callback_count != 1) {
        printf("%sERROR%s --> specific: expected 1 fire, got %zu\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    if(strcmp(deleted_callback_last_key, KEY_A) != 0) {
        printf("%sERROR%s --> specific: expected key=%s, got %s\n",
            On_Red BWhite, Color_Off, KEY_A, deleted_callback_last_key);
        result += -1;
    }
    if(deleted_callback_last_user_data != &sentinel) {
        printf("%sERROR%s --> specific: user_data not echoed back\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    tranger2_close_rt_mem(tranger, rt);
    result += test_json(NULL);

    set_expected_results("rt_mem_specific: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_rt_mem_all_keys
 *  rt_mem listens with key=""; delete_key(KEY_B) fires once with KEY_B.
 ***************************************************************************/
PRIVATE int do_test_rt_mem_all_keys(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "rt_mem_all: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );

    json_t *tranger = startup_master(path_root, FALSE);
    if(!tranger || create_topic(tranger) < 0) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    if(append_to(tranger, 2, 2) < 0) {
        tranger2_shutdown(tranger);
        return -1;
    }
    result += test_json(NULL);

    set_expected_results(
        "rt_mem_all: any-key listener sees delete",
        NULL, NULL, NULL, 1
    );

    json_t *rt = tranger2_open_rt_mem(
        tranger, TOPIC_NAME, "",
        NULL,
        my_record_callback,
        "any",
        "", NULL
    );
    if(!rt) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(rt, my_key_deleted_callback, NULL);

    if(tranger2_delete_key(tranger, TOPIC_NAME, KEY_B) < 0) {
        result += -1;
    }

    if(deleted_callback_count != 1) {
        printf("%sERROR%s --> all: expected 1 fire, got %zu\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    if(strcmp(deleted_callback_last_key, KEY_B) != 0) {
        printf("%sERROR%s --> all: expected key=%s, got %s\n",
            On_Red BWhite, Color_Off, KEY_B, deleted_callback_last_key);
        result += -1;
    }

    tranger2_close_rt_mem(tranger, rt);
    result += test_json(NULL);

    set_expected_results("rt_mem_all: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_rt_mem_filter_skip
 *  rt_mem listens for KEY_A; delete_key(KEY_B) does NOT fire.
 ***************************************************************************/
PRIVATE int do_test_rt_mem_filter_skip(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "rt_mem_filter: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );

    json_t *tranger = startup_master(path_root, FALSE);
    if(!tranger || create_topic(tranger) < 0) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    if(append_to(tranger, 1, 2) < 0 || append_to(tranger, 2, 2) < 0) {
        tranger2_shutdown(tranger);
        return -1;
    }
    result += test_json(NULL);

    set_expected_results(
        "rt_mem_filter: KEY_A listener ignores delete of KEY_B",
        NULL, NULL, NULL, 1
    );

    json_t *rt = tranger2_open_rt_mem(
        tranger, TOPIC_NAME, KEY_A,
        NULL,
        my_record_callback,
        "filter",
        "", NULL
    );
    if(!rt) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(rt, my_key_deleted_callback, NULL);

    if(tranger2_delete_key(tranger, TOPIC_NAME, KEY_B) < 0) {
        result += -1;
    }

    if(deleted_callback_count != 0) {
        printf("%sERROR%s --> filter: expected 0 fires, got %zu\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }

    tranger2_close_rt_mem(tranger, rt);
    result += test_json(NULL);

    set_expected_results("rt_mem_filter: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_rt_disk_in_process
 *  Master + its own rt_disk subscriber. Inotify carries the
 *  FS_SUBDIR_DELETED_TYPE on the master's own writes; the follower
 *  branch fires the key_deleted callback exactly once.
 ***************************************************************************/
PRIVATE int do_test_rt_disk_in_process(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "rt_disk: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );

    /*
     *  Pass yev_loop so the rt_disk watcher actually starts.
     */
    json_t *tranger = startup_master(path_root, TRUE);
    if(!tranger || create_topic(tranger) < 0) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    result += test_json(NULL);

    set_expected_results(
        "rt_disk: open + append + drain + delete",
        NULL, NULL, NULL, 1
    );

    json_t *rt = tranger2_open_rt_disk(
        tranger, TOPIC_NAME, KEY_A,
        NULL,
        my_record_callback,
        "disk-sub",
        "", NULL
    );
    if(!rt) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(rt, my_key_deleted_callback, NULL);

    if(append_to(tranger, 1, 3) < 0) {
        result += -1;
    }

    /*
     *  Drain inotify. The number of records drained doesn't matter
     *  for this test — the key_deleted assertion below is what we
     *  care about. mirror_key_delete_to_disks rmrdirs the subdir
     *  whether empty or with pending hardlinks; inotify reports
     *  SUBDIR_DELETED either way.
     */
    for(int i = 0; i < 8; i++) {
        yev_loop_run_once(yev_loop);
    }

    if(tranger2_delete_key(tranger, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }

    /*
     *  Drain the SUBDIR_DELETED event.
     */
    for(int i = 0; i < 12 && deleted_callback_count == 0; i++) {
        yev_loop_run_once(yev_loop);
    }

    if(deleted_callback_count != 1) {
        printf("%sERROR%s --> rt_disk: expected 1 fire, got %zu\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    if(strcmp(deleted_callback_last_key, KEY_A) != 0) {
        printf("%sERROR%s --> rt_disk: expected key=%s, got %s\n",
            On_Red BWhite, Color_Off, KEY_A, deleted_callback_last_key);
        result += -1;
    }

    /*  and exactly once: the tail of the batch must not fire it again  */
    drain(10);
    if(deleted_callback_count != 1) {
        printf("%sERROR%s --> rt_disk: %zu fires after draining, expected 1\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }

    tranger2_close_rt_disk(tranger, rt);
    drain(10);
    result += test_json(NULL);

    set_expected_results("rt_disk: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tranger);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_follower
 *  A REAL follower (a non-master tranger, inotify armed) with three feeds:
 *  keyed on A, keyed on B, keyless. Each feed must hear a delete of a key
 *  it wants EXACTLY once, and its topic cache must lose the key:
 *
 *    - A had records after the feeds opened. It used to fire 6 times per
 *      feed: the master mirrors the key directory of EVERY feed, each
 *      removal arrived twice (IN_DELETE_SELF + the parent's IN_DELETE),
 *      and each arrival fired every feed of the topic.
 *    - B had none, so no feed had its directory: it fired 0 times, and the
 *      follower's cache kept the dead key.
 *
 *  Then a keyless feed whose key_deleted callback closes the feed ITSELF,
 *  with two deletes in the same inotify batch: the watcher is stopped from
 *  inside its own callback, and the rest of the batch must not run on it.
 ***************************************************************************/
PRIVATE int count_a = 0, count_b = 0, count_all = 0, count_close = 0, count_rkey = 0;
PRIVATE json_t *closing_tranger = NULL;

/*
 *  When this process started, in clock ticks since boot (/proc/self/stat,
 *  field 22): what a `.closing.<pid>-<start>.<seq>` of ours carries
 */
PRIVATE unsigned long long own_start_time(void)
{
    char bf[1024] = {0};
    FILE *file = fopen("/proc/self/stat", "r");
    if(!file) {
        return 0;
    }
    size_t n = fread(bf, 1, sizeof(bf) - 1, file);
    fclose(file);
    bf[n] = 0;
    const char *p = strrchr(bf, ')');
    unsigned long long start = 0;
    if(!p || sscanf(p + 1,
            " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu",
            &start) != 1) {
        return 0;
    }
    return start;
}

PRIVATE int follower_key_deleted_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    void *user_data
)
{
    const char *id = json_string_value(json_object_get(list, "id"));
    if(id && strcmp(id, "rtA")==0) {
        count_a++;
    } else if(id && strcmp(id, "rtB")==0) {
        count_b++;
    } else if(id && strcmp(id, "rtALL")==0) {
        count_all++;
    } else if(id && strcmp(id, "rtRKEY")==0) {
        count_rkey++;
    } else if(id && strcmp(id, "rtX")==0) {
        count_x++;
    } else if(id && strcmp(id, "rtY")==0) {
        count_y++;
    } else if(id && strcmp(id, "rtCLOSE")==0) {
        count_close++;
        tranger2_close_rt_disk(closing_tranger, list);  // the feed closes itself
    }
    return 0;
}

PRIVATE int check_counts(const char *what, int a, int b, int all)
{
    int result = 0;
    if(count_a != a || count_b != b || count_all != all) {
        printf("%sERROR%s --> follower, %s: rtA=%d rtB=%d rtALL=%d, expected %d/%d/%d\n",
            On_Red BWhite, Color_Off, what, count_a, count_b, count_all, a, b, all);
        result = -1;
    }
    count_a = count_b = count_all = 0;
    return result;
}

PRIVATE int do_test_follower(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);

    set_expected_results(
        "follower: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_master(path_root, TRUE);
    if(!tm || create_topic(tm) < 0) {
        if(tm) {
            tranger2_shutdown(tm);
        }
        return -1;
    }
    if(append_to(tm, 2, 1) < 0) {   /*  KEY_B exists before the feeds  */
        result += -1;
    }
    drain(5);
    result += test_json(NULL);

    set_expected_results("follower: deletes reach each feed once", NULL, NULL, NULL, 1);

    json_t *tf = startup_tranger(path_root, FALSE, TRUE);
    if(!tf || !tranger2_open_topic(tf, TOPIC_NAME, TRUE)) {
        printf("%sERROR%s --> follower: cannot open the follower\n", On_Red BWhite, Color_Off);
        if(tf) {
            tranger2_shutdown(tf);
        }
        tranger2_shutdown(tm);
        return -1;
    }
    json_t *rt_a = tranger2_open_rt_disk(tf, TOPIC_NAME, KEY_A, NULL, my_record_callback, "rtA", "", NULL);
    json_t *rt_b = tranger2_open_rt_disk(tf, TOPIC_NAME, KEY_B, NULL, my_record_callback, "rtB", "", NULL);
    json_t *rt_all = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, "rtALL", "", NULL);
    if(!rt_a || !rt_b || !rt_all) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(rt_a, follower_key_deleted_callback, NULL);
    tranger2_set_rt_key_deleted_callback(rt_b, follower_key_deleted_callback, NULL);
    tranger2_set_rt_key_deleted_callback(rt_all, follower_key_deleted_callback, NULL);
    drain(10);

    json_t *cache = json_object_get(tranger2_topic(tf, TOPIC_NAME), "cache");

    /*  A: records after the feeds opened  */
    if(append_to(tm, 1, 2) < 0) {
        result += -1;
    }
    drain(20);
    if(tranger2_delete_key(tm, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    drain(30);
    result += check_counts("delete of a key with records", 1, 0, 1);
    if(json_object_get(cache, KEY_A)) {
        printf("%sERROR%s --> follower: KEY_A still in the cache\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  B: no record since the feeds opened  */
    if(!json_object_get(cache, KEY_B)) {
        printf("%sERROR%s --> follower: KEY_B not in the cache before its delete\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(tranger2_delete_key(tm, TOPIC_NAME, KEY_B) < 0) {
        result += -1;
    }
    drain(30);
    result += check_counts("delete of a key with no records since the feeds opened", 0, 1, 1);
    if(json_object_get(cache, KEY_B)) {
        printf("%sERROR%s --> follower: KEY_B still in the cache\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  Closing the feeds fires nothing  */
    tranger2_close_rt_disk(tf, rt_a);
    tranger2_close_rt_disk(tf, rt_b);
    tranger2_close_rt_disk(tf, rt_all);
    drain(20);
    result += check_counts("closing the feeds", 0, 0, 0);
    result += test_json(NULL);

    /*
     *  A feed that closes itself from its key_deleted callback, with two
     *  deletes queued in the same batch of its watcher.
     */
    set_expected_results("follower: a feed closed from its own callback", NULL, NULL, NULL, 1);
    if(append_to(tm, 1, 1) < 0 || append_to(tm, 2, 1) < 0) {
        result += -1;
    }
    drain(10);
    closing_tranger = tf;
    count_close = 0;
    json_t *rt_close = tranger2_open_rt_disk(
        tf, TOPIC_NAME, "", NULL, my_record_callback, "rtCLOSE", "", NULL
    );
    tranger2_set_rt_key_deleted_callback(rt_close, follower_key_deleted_callback, NULL);
    drain(10);
    if(tranger2_delete_key(tm, TOPIC_NAME, KEY_A) < 0 ||
       tranger2_delete_key(tm, TOPIC_NAME, KEY_B) < 0) {
        result += -1;
    }
    drain(30);
    if(count_close != 1) {
        printf("%sERROR%s --> follower: the self-closing feed fired %d times, expected 1\n",
            On_Red BWhite, Color_Off, count_close);
        result += -1;
    }
    if(tranger2_get_rt_disk_by_id(tf, TOPIC_NAME, "rtCLOSE", "")) {
        printf("%sERROR%s --> follower: the self-closing feed is still open\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("follower: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tf);
    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_close_races_master
 ***************************************************************************/
PRIVATE json_t *racing_master = NULL;   // set: writes a new key at the first rmdir in disks/
PRIVATE int racing_appends = 0;

PRIVATE int append_while_the_feed_closes(const char *path, int *ret)
{
    if(racing_master && racing_appends == 0 && strstr(path, "/disks/")) {
        racing_appends++;
        if(append_to(racing_master, 2, 1) < 0) {   // KEY_B: a key directory the master makes
            printf("%sERROR%s --> close races: the master cannot append\n", On_Red BWhite, Color_Off);
        }
    }
    return FALSE;   // the rmdir() itself is done as usual
}

PRIVATE int count_entries(const char *path)
{
    DIR *d = opendir(path);
    if(!d) {
        return -1;
    }
    int n = 0;
    struct dirent *de;
    while((de = readdir(d)) != NULL) {
        if(strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0) {
            n++;
        }
    }
    closedir(d);
    return n;
}

PRIVATE int do_test_close_races_master(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);

    set_expected_results(
        "close races master: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_master(path_root, TRUE);
    if(!tm || create_topic(tm) < 0) {
        if(tm) {
            tranger2_shutdown(tm);
        }
        return -1;
    }
    result += test_json(NULL);

    set_expected_results("close races master: the feed closes whole", NULL, NULL, NULL, 1);
    json_t *tf = startup_tranger(path_root, FALSE, TRUE);
    if(!tf || !tranger2_open_topic(tf, TOPIC_NAME, TRUE)) {
        printf("%sERROR%s --> close races: cannot open the follower\n", On_Red BWhite, Color_Off);
        if(tf) {
            tranger2_shutdown(tf);
        }
        tranger2_shutdown(tm);
        return -1;
    }
    json_t *rt = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, "rtC", "", NULL);
    drain(10);
    if(append_to(tm, 1, 2) < 0) {   // KEY_A: disks/rtC/KEY_A/ with its link
        result += -1;
    }
    drain(20);
    if(!rt || !tranger2_get_rt_mem_by_id(tm, TOPIC_NAME, "rtC", "")) {
        printf("%sERROR%s --> close races: the master does not feed rtC\n", On_Red BWhite, Color_Off);
        result += -1;
    }

    racing_master = tm;
    racing_appends = 0;
    rmdir_hook = append_while_the_feed_closes;
    tranger2_close_rt_disk(tf, rt);
    rmdir_hook = NULL;
    racing_master = NULL;
    drain(30);
    if(append_to(tm, 1, 1) < 0) {   // and the master goes on writing
        result += -1;
    }
    drain(10);

    char disks[PATH_MAX], feed_dir[PATH_MAX];
    build_path(disks, sizeof(disks), path_topic, "disks", NULL);
    build_path(feed_dir, sizeof(feed_dir), disks, "rtC", NULL);
    if(racing_appends != 1) {
        printf("%sERROR%s --> close races: the master did not write during the close\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(is_directory(feed_dir)) {
        printf("%sERROR%s --> close races: disks/rtC/ is left behind\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(count_entries(disks) != 0) {
        printf("%sERROR%s --> close races: disks/ is not empty (%d entries)\n",
            On_Red BWhite, Color_Off, count_entries(disks));
        result += -1;
    }
    if(tranger2_get_rt_mem_by_id(tm, TOPIC_NAME, "rtC", "")) {
        printf("%sERROR%s --> close races: the master still feeds rtC\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    /*
     *  A leading dot is no rt id: that is where a feed goes while it is
     *  removed
     */
    set_expected_results(
        "close races master: an rt id with a leading dot",
        json_pack("[{s:s}]",
            "msg", "Invalid rt id (a leading dot is reserved)"
        ),
        NULL, NULL, 1
    );
    if(tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, ".closing.1.1", "", NULL)) {
        printf("%sERROR%s --> close races: an rt id with a leading dot was accepted\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("close races master: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tf);
    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);

    /*
     *  What a reader that died while removing its feed left: the master
     *  removes it at its next open, unless its process lives
     */
    set_expected_results("close races master: leftovers of a dead reader", NULL, NULL, NULL, 1);
    pid_t dead_pid = 0;
    for(pid_t p = 4000000; p > 3000000; p--) {
        if(kill(p, 0) < 0 && errno == ESRCH) {
            dead_pid = p;
            break;
        }
    }
    char dead_name[NAME_MAX], live_name[NAME_MAX];
    char reused_name[NAME_MAX], started_name[NAME_MAX];
    char dead_dir[PATH_MAX], live_dir[PATH_MAX], dead_key[PATH_MAX];
    char reused_dir[PATH_MAX], started_dir[PATH_MAX];
    snprintf(dead_name, sizeof(dead_name), ".closing.%d.1", (int)dead_pid);
    snprintf(live_name, sizeof(live_name), ".closing.%d.1", (int)getpid());
    snprintf(reused_name, sizeof(reused_name), ".closing.%d-1.1", (int)getpid());  // started at tick 1: not us
    snprintf(started_name, sizeof(started_name), ".closing.%d-%llu.1",
        (int)getpid(), own_start_time()
    );
    build_path(dead_dir, sizeof(dead_dir), disks, dead_name, NULL);
    build_path(live_dir, sizeof(live_dir), disks, live_name, NULL);
    build_path(reused_dir, sizeof(reused_dir), disks, reused_name, NULL);
    build_path(started_dir, sizeof(started_dir), disks, started_name, NULL);
    build_path(dead_key, sizeof(dead_key), dead_dir, KEY_A, NULL);
    mkrdir(dead_key, 02770);
    mkrdir(live_dir, 02770);
    mkrdir(reused_dir, 02770);
    mkrdir(started_dir, 02770);
    tm = startup_master(path_root, TRUE);
    if(!tm || !tranger2_open_topic(tm, TOPIC_NAME, TRUE)) {
        printf("%sERROR%s --> close races: cannot open the master again\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!dead_pid || is_directory(dead_dir)) {
        printf("%sERROR%s --> close races: the leftover of a dead reader is not removed\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!is_directory(live_dir) || !is_directory(started_dir)) {
        printf("%sERROR%s --> close races: the directory of a live reader was removed\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(is_directory(reused_dir)) {
        printf("%sERROR%s --> close races: the leftover of a pid reused is not removed\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(tranger2_get_rt_mem_by_id(tm, TOPIC_NAME, live_name, "")) {
        printf("%sERROR%s --> close races: a feed being removed is fed\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    rmrdir(live_dir);
    rmrdir(started_dir);
    if(tm) {
        tranger2_shutdown(tm);
    }
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_signal_dir_seen
 ***************************************************************************/
PRIVATE int do_test_signal_dir_seen(BOOL key_back)
{
    int result = 0;
    const char *label = key_back? "signal dir seen, key back" : "signal dir seen";
    char title[128];
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    count_x = count_y = 0;
    held_rmdirs = 0;
    told_while_held = -1;

    snprintf(title, sizeof(title), "%s: setup", label);
    set_expected_results(
        title,
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_master(path_root, TRUE);
    if(!tm || create_topic(tm) < 0) {
        if(tm) {
            tranger2_shutdown(tm);
        }
        return -1;
    }
    if(append_to(tm, 1, 1) < 0) {  // KEY_A, before the feeds: neither has its directory
        result += -1;
    }
    drain(5);
    sleep(1);   // older than the open of the follower: the master gives its feeds no link of it
    json_t *tf = startup_tranger(path_root, FALSE, TRUE);
    if(!tf || !tranger2_open_topic(tf, TOPIC_NAME, TRUE)) {
        if(tf) {
            tranger2_shutdown(tf);
        }
        tranger2_shutdown(tm);
        return -1;
    }
    feed_x = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, "rtX", "", NULL);
    feed_y = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, "rtY", "", NULL);
    if(!feed_x || !feed_y) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(feed_x, follower_key_deleted_callback, NULL);
    tranger2_set_rt_key_deleted_callback(feed_y, follower_key_deleted_callback, NULL);
    drain(10);
    result += test_json(NULL);

    snprintf(title, sizeof(title), "%s: told once, when the signal goes", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    build_path(held_signals, sizeof(held_signals), path_topic, "disks", NULL);
    held_master = key_back? tm : NULL;
    if(tranger2_delete_key(tm, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    held_signals[0] = 0;
    held_master = NULL;
    drain(30);
    if(key_back && !json_object_get(json_object_get(tranger2_topic(tf, TOPIC_NAME), "cache"), KEY_A)) {
        printf("%sERROR%s --> %s: the key written again is not in the follower's cache\n",
            On_Red BWhite, Color_Off, label);
        result += -1;
    }

    if(held_rmdirs != 2) {
        printf("%sERROR%s --> %s: %d signals held, expected 2: the test did not test\n",
            On_Red BWhite, Color_Off, label, held_rmdirs);
        result += -1;
    }
    if(!key_back && told_while_held != 0) {     // with the key back the signal is removed first
        printf("%sERROR%s --> %s: the feed was told the delete while its signal was only made\n",
            On_Red BWhite, Color_Off, label);
        result += -1;
    }
    if(count_x != 1 || count_y != 1) {
        printf("%sERROR%s --> %s: rtX heard %d, rtY %d, expected 1/1\n",
            On_Red BWhite, Color_Off, label, count_x, count_y);
        result += -1;
    }
    result += expect_applied_pruned(label, tf);
    tranger2_close_rt_disk(tf, feed_x);
    tranger2_close_rt_disk(tf, feed_y);
    feed_x = feed_y = NULL;
    drain(20);
    result += test_json(NULL);

    snprintf(title, sizeof(title), "%s: shutdown", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    tranger2_shutdown(tf);
    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_reborn_before_read
 ***************************************************************************/
PRIVATE char seq_x[1024];   // what rtX was told, in order
PRIVATE int seq_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    char b[32];
    snprintf(b, sizeof(b), "R%lld ", (long long)rowid);
    strncat(seq_x, b, sizeof(seq_x) - strlen(seq_x) - 1);
    JSON_DECREF(record)
    return 0;
}

PRIVATE int seq_key_deleted_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    void *user_data
)
{
    strncat(seq_x, "DEL ", sizeof(seq_x) - strlen(seq_x) - 1);
    return 0;
}

PRIVATE int append_one_at(json_t *tranger, json_int_t id, uint64_t t)
{
    json_t *jn_record = json_pack("{s:I, s:I, s:s}",
        "id", id,
        "tm", (json_int_t)t,
        "content", "payload"
    );
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, t, 0, &md, jn_record);
}

PRIVATE int do_test_reborn_before_read(int new_rows, BOOL two_feeds)
{
    int result = 0;
    char label[64];
    snprintf(label, sizeof(label), "reborn before read, %d new, %s",
        new_rows, two_feeds? "two feeds" : "one feed");
    char title[128];
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    seq_x[0] = 0;
    count_x = count_y = 0;

    snprintf(title, sizeof(title), "%s: setup", label);
    set_expected_results(
        title,
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_master(path_root, TRUE);
    if(!tm || create_topic(tm) < 0) {
        if(tm) {
            tranger2_shutdown(tm);
        }
        return -1;
    }
    if(append_to(tm, 1, 3) < 0) {
        result += -1;
    }
    drain(5);
    json_t *tf = startup_tranger(path_root, FALSE, TRUE);
    if(!tf || !tranger2_open_topic(tf, TOPIC_NAME, TRUE)) {
        if(tf) {
            tranger2_shutdown(tf);
        }
        tranger2_shutdown(tm);
        return -1;
    }
    json_t *fx = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, seq_record_callback, "rtX", "", NULL);
    json_t *fy = NULL;
    if(two_feeds) {
        fy = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, "rtY", "", NULL);
        tranger2_set_rt_key_deleted_callback(fy, follower_key_deleted_callback, NULL);
    }
    if(!fx || (two_feeds && !fy)) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(fx, seq_key_deleted_callback, NULL);
    drain(10);
    result += test_json(NULL);

    /*
     *  With the loop stopped: the key deleted, then written again
     */
    snprintf(title, sizeof(title), "%s: the delete, then the new key", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    if(tranger2_delete_key(tm, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    for(int i = 0; i < new_rows; i++) {
        if(append_one_at(tm, 1, BASE_T + 10 + i) < 0) {
            result += -1;
        }
    }
    drain(30);
    char expected[256] = "DEL ";
    for(int i = 1; i <= new_rows; i++) {
        char b[16];
        snprintf(b, sizeof(b), "R%d ", i);
        strncat(expected, b, sizeof(expected) - strlen(expected) - 1);
    }
    if(strcmp(seq_x, expected) != 0) {
        printf("%sERROR%s --> %s: rtX was told [%s], expected [%s]\n",
            On_Red BWhite, Color_Off, label, seq_x, expected);
        result += -1;
    }
    json_t *cache = json_object_get(tranger2_topic(tf, TOPIC_NAME), "cache");
    if(!json_object_get(cache, KEY_A)) {
        printf("%sERROR%s --> %s: the key written again is not in the follower's cache\n",
            On_Red BWhite, Color_Off, label);
        result += -1;
    }
    result += expect_applied_pruned(label, tf);

    /*
     *  The next record of the key: once, with the next rowid
     */
    seq_x[0] = 0;
    if(append_one_at(tm, 1, BASE_T + 100) < 0) {
        result += -1;
    }
    drain(30);
    snprintf(expected, sizeof(expected), "R%d ", new_rows + 1);
    if(strcmp(seq_x, expected) != 0) {
        printf("%sERROR%s --> %s: the next record: rtX was told [%s], expected [%s]\n",
            On_Red BWhite, Color_Off, label, seq_x, expected);
        result += -1;
    }
    tranger2_close_rt_disk(tf, fx);
    if(fy) {
        tranger2_close_rt_disk(tf, fy);
    }
    drain(10);
    result += test_json(NULL);

    snprintf(title, sizeof(title), "%s: shutdown", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    tranger2_shutdown(tf);
    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);
    count_x = count_y = 0;
    return result;
}

/***************************************************************************
 *  do_test_reborn_window
 *  `key_id` 2: a key the follower never saw (written twice, deleted, then
 *  `rows_last` records). `key_id` 1: a key with three records, deleted and
 *  written again `reborns` times, the last time with `rows_last` records.
 *  What rtX is told must be one or more DEL, then R1..R<rows_last>.
 ***************************************************************************/
PRIVATE int do_test_reborn_window(json_int_t key_id, int reborns, int rows_last, BOOL two_feeds)
{
    int result = 0;
    const char *key = key_id == 1? KEY_A : KEY_B;
    char label[96];
    snprintf(label, sizeof(label), "reborn window, %s key, %d rebirth(s), %d last, %s",
        key_id == 1? "a known" : "a new", reborns, rows_last, two_feeds? "two feeds" : "one feed");
    char title[160];
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    seq_x[0] = 0;
    count_x = count_y = 0;

    snprintf(title, sizeof(title), "%s: setup", label);
    set_expected_results(
        title,
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_master(path_root, TRUE);
    if(!tm || create_topic(tm) < 0) {
        if(tm) {
            tranger2_shutdown(tm);
        }
        return -1;
    }
    if(append_to(tm, 1, 3) < 0) {
        result += -1;
    }
    drain(5);
    json_t *tf = startup_tranger(path_root, FALSE, TRUE);
    if(!tf || !tranger2_open_topic(tf, TOPIC_NAME, TRUE)) {
        if(tf) {
            tranger2_shutdown(tf);
        }
        tranger2_shutdown(tm);
        return -1;
    }
    json_t *fx = tranger2_open_rt_disk(tf, TOPIC_NAME, key, NULL, seq_record_callback, "rtX", "", NULL);
    json_t *fy = NULL;
    if(two_feeds) {
        fy = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, "rtY", "", NULL);
        tranger2_set_rt_key_deleted_callback(fy, follower_key_deleted_callback, NULL);
    }
    if(!fx || (two_feeds && !fy)) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(fx, seq_key_deleted_callback, NULL);
    drain(10);
    result += test_json(NULL);

    /*
     *  With the loop stopped
     */
    snprintf(title, sizeof(title), "%s: no record before a delete ahead of it", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    if(key_id == 2) {
        if(append_one_at(tm, 2, BASE_T + 1) < 0 || append_one_at(tm, 2, BASE_T + 2) < 0) {
            result += -1;
        }
    }
    for(int r = 0; r < reborns; r++) {
        if(tranger2_delete_key(tm, TOPIC_NAME, key) < 0) {
            result += -1;
        }
        int n = (r == reborns - 1)? rows_last : 1;
        for(int i = 0; i < n; i++) {
            if(append_one_at(tm, key_id, BASE_T + 10 + i) < 0) {
                result += -1;
            }
        }
    }
    drain(30);
    char records[256] = "";
    for(int i = 1; i <= rows_last; i++) {
        char b[16];
        snprintf(b, sizeof(b), "R%d ", i);
        strncat(records, b, sizeof(records) - strlen(records) - 1);
    }
    const char *tail = strstr(seq_x, records);
    BOOL dels_only_before = TRUE;
    for(const char *p = seq_x; tail && p < tail; p += 4) {
        if(strncmp(p, "DEL ", 4) != 0) {
            dels_only_before = FALSE;
            break;
        }
    }
    if(!tail || tail == seq_x || !dels_only_before || strcmp(tail, records) != 0) {
        printf("%sERROR%s --> %s: rtX was told [%s], expected one or more DEL, then [%s]\n",
            On_Red BWhite, Color_Off, label, seq_x, records);
        result += -1;
    }
    json_t *cache = json_object_get(tranger2_topic(tf, TOPIC_NAME), "cache");
    if(!json_object_get(cache, key)) {
        printf("%sERROR%s --> %s: the key written again is not in the follower's cache\n",
            On_Red BWhite, Color_Off, label);
        result += -1;
    }
    result += expect_applied_pruned(label, tf);

    seq_x[0] = 0;
    if(append_one_at(tm, key_id, BASE_T + 100) < 0) {
        result += -1;
    }
    drain(30);
    char expected[32];
    snprintf(expected, sizeof(expected), "R%d ", rows_last + 1);
    if(strcmp(seq_x, expected) != 0) {
        printf("%sERROR%s --> %s: the next record: rtX was told [%s], expected [%s]\n",
            On_Red BWhite, Color_Off, label, seq_x, expected);
        result += -1;
    }
    tranger2_close_rt_disk(tf, fx);
    if(fy) {
        tranger2_close_rt_disk(tf, fy);
    }
    drain(10);
    result += test_json(NULL);

    snprintf(title, sizeof(title), "%s: shutdown", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    tranger2_shutdown(tf);
    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);
    count_x = count_y = 0;
    return result;
}

/***************************************************************************
 *  do_test_master_rt_disk_reborn
 *  A master's own rt_disk feed hears a delete after the master wrote the
 *  key again: the live key stays in the master's cache.
 ***************************************************************************/
PRIVATE int do_test_master_rt_disk_reborn(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "master rt_disk reborn: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = startup_master(path_root, TRUE);
    if(!tranger || create_topic(tranger) < 0) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    result += test_json(NULL);

    set_expected_results("master rt_disk reborn: the live key stays", NULL, NULL, NULL, 1);
    json_t *rt = tranger2_open_rt_disk(
        tranger, TOPIC_NAME, "", NULL, my_record_callback, "disk-own", "", NULL
    );
    if(!rt) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(rt, my_key_deleted_callback, NULL);
    drain(10);      // the master hears its feed
    if(append_to(tranger, 1, 3) < 0) {
        result += -1;
    }
    drain(10);

    /*
     *  With the loop stopped: the key deleted and written again, then the
     *  feed's watcher hears the delete
     */
    if(tranger2_delete_key(tranger, TOPIC_NAME, KEY_A) < 0 || append_to(tranger, 1, 1) < 0) {
        result += -1;
    }
    drain(20);
    json_t *cache = json_object_get(tranger2_topic(tranger, TOPIC_NAME), "cache");
    if(!json_object_get(cache, KEY_A)) {
        printf("%sERROR%s --> master rt_disk reborn: the key written again is not in the master's cache\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(record_loaded_count != 4) {
        printf("%sERROR%s --> master rt_disk reborn: %d records handed, expected 4\n",
            On_Red BWhite, Color_Off, (int)record_loaded_count);
        result += -1;
    }
    if(deleted_callback_count != 1) {
        printf("%sERROR%s --> master rt_disk reborn: %zu fires, expected 1\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    tranger2_close_rt_disk(tranger, rt);
    drain(10);
    result += test_json(NULL);

    set_expected_results("master rt_disk reborn: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tranger);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_rkey_filter
 *  Feeds whose rkey matches KEY_A only: KEY_B deleted, they hear nothing;
 *  KEY_A deleted, each hears it once.
 ***************************************************************************/
PRIVATE int do_test_rkey_filter(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();
    count_a = count_b = count_all = count_rkey = 0;

    set_expected_results(
        "rkey: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_master(path_root, TRUE);
    if(!tm || create_topic(tm) < 0) {
        if(tm) {
            tranger2_shutdown(tm);
        }
        return -1;
    }
    if(append_to(tm, 1, 1) < 0 || append_to(tm, 2, 1) < 0) {
        result += -1;
    }
    drain(5);
    result += test_json(NULL);

    set_expected_results("rkey: a feed hears the deletes of the keys it matches", NULL, NULL, NULL, 1);

    json_t *rt_mem = tranger2_open_rt_mem(
        tm, TOPIC_NAME, "",
        json_pack("{s:s}", "rkey", "1$"),
        my_record_callback,
        "rkey_mem",
        "", NULL
    );
    tranger2_set_rt_key_deleted_callback(rt_mem, my_key_deleted_callback, NULL);

    json_t *tf = startup_tranger(path_root, FALSE, TRUE);
    if(!rt_mem || !tf || !tranger2_open_topic(tf, TOPIC_NAME, TRUE)) {
        printf("%sERROR%s --> rkey: cannot open the feeds\n", On_Red BWhite, Color_Off);
        if(tf) {
            tranger2_shutdown(tf);
        }
        tranger2_shutdown(tm);
        return -1;
    }
    json_t *rt_rkey = tranger2_open_rt_disk(
        tf, TOPIC_NAME, "", json_pack("{s:s}", "rkey", "1$"), my_record_callback, "rtRKEY", "", NULL
    );
    json_t *rt_all = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, "rtALL", "", NULL);
    if(!rt_rkey || !rt_all) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(rt_rkey, follower_key_deleted_callback, NULL);
    tranger2_set_rt_key_deleted_callback(rt_all, follower_key_deleted_callback, NULL);
    drain(10);

    if(tranger2_delete_key(tm, TOPIC_NAME, KEY_B) < 0) {
        result += -1;
    }
    drain(30);
    if(deleted_callback_count != 0 || count_rkey != 0 || count_all != 1) {
        printf("%sERROR%s --> rkey, delete of KEY_B: rt_mem %zu, rt_disk rkey %d, rt_disk all %d, expected 0/0/1\n",
            On_Red BWhite, Color_Off, deleted_callback_count, count_rkey, count_all);
        result += -1;
    }
    reset_callback_state();
    count_rkey = count_all = 0;

    if(tranger2_delete_key(tm, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    drain(30);
    if(deleted_callback_count != 1 || count_rkey != 1 || count_all != 1) {
        printf("%sERROR%s --> rkey, delete of KEY_A: rt_mem %zu, rt_disk rkey %d, rt_disk all %d, expected 1/1/1\n",
            On_Red BWhite, Color_Off, deleted_callback_count, count_rkey, count_all);
        result += -1;
    }
    result += expect_applied_pruned("rkey", tf);
    count_a = count_b = count_all = count_rkey = 0;

    tranger2_close_rt_mem(tm, rt_mem);
    tranger2_close_rt_disk(tf, rt_rkey);
    tranger2_close_rt_disk(tf, rt_all);
    drain(20);
    result += test_json(NULL);

    set_expected_results("rkey: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tf);
    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_cache_cleared
 *  After delete_key, topic.cache no longer has the deleted entry.
 *  (Already verified inside delete_key but worth a direct introspect.)
 ***************************************************************************/
PRIVATE int do_test_cache_cleared(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "cache: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );

    json_t *tranger = startup_master(path_root, FALSE);
    if(!tranger || create_topic(tranger) < 0) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    if(append_to(tranger, 1, 2) < 0 || append_to(tranger, 2, 2) < 0) {
        tranger2_shutdown(tranger);
        return -1;
    }
    result += test_json(NULL);

    set_expected_results(
        "cache: delete_key removes the entry from rollup cache",
        NULL, NULL, NULL, 1
    );

    json_t *topic = tranger2_topic(tranger, TOPIC_NAME);
    json_t *cache = json_object_get(topic, "cache");
    if(!json_object_get(cache, KEY_A) || !json_object_get(cache, KEY_B)) {
        printf("%sERROR%s --> cache: KEY_A/KEY_B missing before delete\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    if(tranger2_delete_key(tranger, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }

    if(json_object_get(cache, KEY_A)) {
        printf("%sERROR%s --> cache: KEY_A still present after delete\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(!json_object_get(cache, KEY_B)) {
        printf("%sERROR%s --> cache: KEY_B vanished but should still be there\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    result += test_json(NULL);

    set_expected_results("cache: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_key_dir_unstatable
 *  The stat() of keys/<key> fails with EIO: the delete does not know if
 *  the key is there, so it deletes nothing and announces nothing.
 ***************************************************************************/
PRIVATE int do_test_key_dir_unstatable(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "unstatable: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = startup_master(path_root, FALSE);
    if(!tranger || create_topic(tranger) < 0 || append_to(tranger, 1, 3) < 0) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    json_t *rt = tranger2_open_rt_mem(
        tranger, TOPIC_NAME, "", NULL, my_record_callback, "unstatable", "", NULL
    );
    tranger2_set_rt_key_deleted_callback(rt, my_key_deleted_callback, NULL);
    result += test_json(NULL);

    set_expected_results(
        "unstatable: a key whose directory cannot be stat'ed is not deleted",
        json_pack("[{s:s}]",
            "msg", "Cannot delete key, stat() of its directory FAILED"
        ),
        NULL, NULL, 1
    );
    char key_dir[PATH_MAX];
    build_path(key_dir, sizeof(key_dir), path_topic, "keys", KEY_A, NULL);
    snprintf(failing_stat, sizeof(failing_stat), "%s", key_dir);
    wrapped_failures = 0;
    int ret = tranger2_delete_key(tranger, TOPIC_NAME, KEY_A);
    failing_stat[0] = 0;
    if(wrapped_failures == 0) {
        printf("%sERROR%s --> unstatable: no stat() failed, the test proves nothing\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(ret != -1) {
        printf("%sERROR%s --> unstatable: the delete answered %d, expected -1\n",
            On_Red BWhite, Color_Off, ret);
        result += -1;
    }
    if(deleted_callback_count != 0) {
        printf("%sERROR%s --> unstatable: a delete that did not happen was announced %zu time(s)\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    if(tranger2_topic_key_size(tranger, TOPIC_NAME, KEY_A) != 3) {
        printf("%sERROR%s --> unstatable: the key lost its records in memory: %d\n",
            On_Red BWhite, Color_Off, (int)tranger2_topic_key_size(tranger, TOPIC_NAME, KEY_A));
        result += -1;
    }
    if(!is_directory(key_dir)) {
        printf("%sERROR%s --> unstatable: the key directory is gone\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("unstatable: the delete once it can be done", NULL, NULL, NULL, 1);
    if(tranger2_delete_key(tranger, TOPIC_NAME, KEY_A) < 0) {
        printf("%sERROR%s --> unstatable: the second delete failed\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(deleted_callback_count != 1) {
        printf("%sERROR%s --> unstatable: expected 1 fire, got %zu\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    tranger2_close_rt_mem(tranger, rt);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_keys_list_fails
 *  Half a list of keys/ is not a list of the keys that were not deleted
 ***************************************************************************/
PRIVATE int do_test_keys_list_fails(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);

    set_expected_results(
        "keys_list_fails: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_master(path_root, TRUE);
    if(!tm || create_topic(tm) < 0 || append_to(tm, 2, 1) < 0) {
        if(tm) {
            tranger2_shutdown(tm);
        }
        return -1;
    }
    drain(5);
    json_t *tf = startup_tranger(path_root, FALSE, TRUE);
    if(!tf || !tranger2_open_topic(tf, TOPIC_NAME, TRUE)) {
        if(tf) {
            tranger2_shutdown(tf);
        }
        tranger2_shutdown(tm);
        return -1;
    }
    result += append_to(tm, 1, 1);      // keys/ changes after the follower read it
    result += test_json(NULL);

    char keys_dir[PATH_MAX];
    build_path(keys_dir, sizeof(keys_dir), path_topic, "keys", NULL);

    set_expected_results(
        "keys_list_fails: a feed opens",
        json_pack("[{s:s}]",
            "msg", "Cannot list the keys: a key deleted before the feed was opened is not heard"
        ),
        NULL, NULL, 1
    );
    count_a = count_b = count_all = 0;
    snprintf(failing_readdir, sizeof(failing_readdir), "%s", keys_dir);
    wrapped_failures = 0;
    json_t *rt_all = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, "rtALL", "", NULL);
    failing_readdir[0] = 0;
    failing_dirp = NULL;
    tranger2_set_rt_key_deleted_callback(rt_all, follower_key_deleted_callback, NULL);
    drain(20);
    if(wrapped_failures != 1) {
        printf("%sERROR%s --> keys_list_fails: %d readdir() failed, expected 1\n",
            On_Red BWhite, Color_Off, wrapped_failures);
        result += -1;
    }
    result += check_counts("a list of keys/ that ends half way", 0, 0, 0);
    if(!json_object_get(json_object_get(tranger2_topic(tf, TOPIC_NAME), "cache"), KEY_B)) {
        printf("%sERROR%s --> keys_list_fails: KEY_B left the cache\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("keys_list_fails: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tf);
    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_mirror_fails
 *  The delete is done, and disks/ cannot be listed to tell the feeds of
 *  the replicas: first its opendir() fails, then its readdir(). Each is
 *  logged; the in-process subscribers are told anyway.
 ***************************************************************************/
PRIVATE int do_test_mirror_fails(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "mirror_fails: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = startup_master(path_root, FALSE);
    if(!tranger || create_topic(tranger) < 0 ||
            append_to(tranger, 1, 2) < 0 || append_to(tranger, 2, 2) < 0) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    json_t *rt = tranger2_open_rt_mem(
        tranger, TOPIC_NAME, "", NULL, my_record_callback, "mirror", "", NULL
    );
    tranger2_set_rt_key_deleted_callback(rt, my_key_deleted_callback, NULL);
    result += test_json(NULL);

    char disks_dir[PATH_MAX];
    build_path(disks_dir, sizeof(disks_dir), path_topic, "disks", NULL);

    set_expected_results(
        "mirror_fails: disks/ cannot be opened",
        json_pack("[{s:s}]",
            "msg", "Cannot tell the rt_disk feeds that a key was deleted, opendir() of disks/ FAILED"
        ),
        NULL, NULL, 1
    );
    snprintf(failing_opendir, sizeof(failing_opendir), "%s", disks_dir);
    wrapped_failures = 0;
    int ret = tranger2_delete_key(tranger, TOPIC_NAME, KEY_A);
    failing_opendir[0] = 0;
    if(wrapped_failures != 2) {     // the sequence's look at disks/ (reserve_delete_seq()), then the mirror's
        printf("%sERROR%s --> mirror_fails: no opendir() failed, the test proves nothing\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(ret != 0 || deleted_callback_count != 1) {
        printf("%sERROR%s --> mirror_fails: the delete is done: ret %d, fired %zu\n",
            On_Red BWhite, Color_Off, ret, deleted_callback_count);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(
        "mirror_fails: disks/ cannot be read",
        json_pack("[{s:s}]",
            "msg", "Cannot tell every rt_disk feed that a key was deleted, readdir() of disks/ FAILED"
        ),
        NULL, NULL, 1
    );
    snprintf(failing_readdir, sizeof(failing_readdir), "%s", disks_dir);
    wrapped_failures = 0;
    ret = tranger2_delete_key(tranger, TOPIC_NAME, KEY_B);
    failing_readdir[0] = 0;
    failing_dirp = NULL;
    if(wrapped_failures != 2) {     // the sequence's look at disks/ (reserve_delete_seq()), then the mirror's
        printf("%sERROR%s --> mirror_fails: no readdir() failed, the test proves nothing\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    if(ret != 0 || deleted_callback_count != 2) {
        printf("%sERROR%s --> mirror_fails: the delete is done: ret %d, fired %zu\n",
            On_Red BWhite, Color_Off, ret, deleted_callback_count);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("mirror_fails: shutdown", NULL, NULL, NULL, 1);
    tranger2_close_rt_mem(tranger, rt);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  The master is another process: it acts between two steps of the
 *  follower. Here it acts from inside the follower: from the record
 *  callback of `trig_key` (once), or from a hook of its rmdir(). What each
 *  feed was told, per key: pseq[feed][key].
 ***************************************************************************/
#define P_FEEDS 2
#define P_KEYS  4
PRIVATE char pseq[P_FEEDS][P_KEYS][256];
PRIVATE int pdels[P_FEEDS][P_KEYS];
PRIVATE json_t *pfeed[P_FEEDS];
PRIVATE json_t *p_master = NULL;
PRIVATE json_t *p_follower = NULL;
PRIVATE json_int_t trig_key = 0;        // its first record runs the master
PRIVATE json_int_t trig_target = 0;     // the key the master works on
PRIVATE int trig_rows = 1;              // deleted, then written again with this many records
PRIVATE BOOL trig_append_only = FALSE;  // or only one record more, in another day file
PRIVATE BOOL trig_fired = FALSE;

PRIVATE int p_feed_index(json_t *list)
{
    for(int f = 0; f < P_FEEDS; f++) {
        if(pfeed[f] && pfeed[f] == list) {
            return f;
        }
    }
    return -1;
}

PRIVATE int p_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    int f = p_feed_index(list);
    int k = atoi(key);
    if(f >= 0 && k > 0 && k < P_KEYS) {
        char b[32];
        snprintf(b, sizeof(b), "R%lld ", (long long)rowid);
        strncat(pseq[f][k], b, sizeof(pseq[f][k]) - strlen(pseq[f][k]) - 1);
    }
    JSON_DECREF(record)

    if(trig_key && k == trig_key && !trig_fired) {
        trig_fired = TRUE;
        if(trig_append_only) {
            if(append_one_at(p_master, trig_target, BASE_T + 3*86400) < 0) {
                printf("%sERROR%s --> the master could not append\n", On_Red BWhite, Color_Off);
            }
            return 0;
        }
        char kn[32];
        snprintf(kn, sizeof(kn), "%019d", (int)trig_target);
        if(tranger2_delete_key(p_master, TOPIC_NAME, kn) < 0) {
            printf("%sERROR%s --> the master could not delete\n", On_Red BWhite, Color_Off);
        }
        for(int i = 0; i < trig_rows; i++) {
            if(append_one_at(p_master, trig_target, BASE_T + 50 + i) < 0) {
                printf("%sERROR%s --> the master could not append\n", On_Red BWhite, Color_Off);
            }
        }
    }
    return 0;
}

PRIVATE int p_key_deleted_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    void *user_data
)
{
    int f = p_feed_index(list);
    int k = atoi(key);
    if(f >= 0 && k > 0 && k < P_KEYS) {
        strncat(pseq[f][k], "DEL ", sizeof(pseq[f][k]) - strlen(pseq[f][k]) - 1);
        pdels[f][k]++;
    }
    return 0;
}

PRIVATE int p_setup(const char *label, char *path_topic, size_t topic_sz)
{
    memset(pseq, 0, sizeof(pseq));
    memset(pdels, 0, sizeof(pdels));
    memset(pfeed, 0, sizeof(pfeed));
    trig_key = trig_target = 0;
    trig_rows = 1;
    trig_append_only = FALSE;
    trig_fired = FALSE;

    char title[160];
    snprintf(title, sizeof(title), "%s: setup", label);
    set_expected_results(
        title,
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    char path_root[PATH_MAX], path_database[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, topic_sz);
    rmrdir(path_database);
    p_master = startup_master(path_root, TRUE);
    if(!p_master || create_topic(p_master) < 0) {
        return -1;
    }
    p_follower = startup_tranger(path_root, FALSE, TRUE);
    if(!p_follower || !tranger2_open_topic(p_follower, TOPIC_NAME, TRUE)) {
        return -1;
    }
    return test_json(NULL);
}

PRIVATE json_t *p_open_feed(int f, const char *id)
{
    pfeed[f] = tranger2_open_rt_disk(
        p_follower, TOPIC_NAME, "", NULL, p_record_callback, id, "", NULL
    );
    if(pfeed[f]) {
        tranger2_set_rt_key_deleted_callback(pfeed[f], p_key_deleted_callback, NULL);
    } else {
        printf("%sERROR%s --> cannot open the feed %s\n", On_Red BWhite, Color_Off, id);
    }
    return pfeed[f];
}

PRIVATE int p_shutdown(const char *label)
{
    char title[160];
    snprintf(title, sizeof(title), "%s: shutdown", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    if(p_follower) {
        tranger2_shutdown(p_follower);
    }
    if(p_master) {
        tranger2_shutdown(p_master);
    }
    p_follower = p_master = NULL;
    memset(pfeed, 0, sizeof(pfeed));
    drain(20);
    return test_json(NULL);
}

PRIVATE int p_expect(const char *label, int f, int k, const char *exp1, const char *exp2)
{
    if(strcmp(pseq[f][k], exp1) == 0 || (exp2 && strcmp(pseq[f][k], exp2) == 0)) {
        return 0;
    }
    printf("%sERROR%s --> %s: feed %d, key %d was told [%s], expected [%s]%s%s%s\n",
        On_Red BWhite, Color_Off, label, f, k, pseq[f][k], exp1,
        exp2? " or [" : "", exp2? exp2 : "", exp2? "]" : "");
    return -1;
}

PRIVATE int p_expect_cache(const char *label, json_int_t k, BOOL in)
{
    char kn[32];
    snprintf(kn, sizeof(kn), "%019d", (int)k);
    BOOL found = json_object_get(
        json_object_get(tranger2_topic(p_follower, TOPIC_NAME), "cache"), kn
    )? TRUE : FALSE;
    if(found == in) {
        return 0;
    }
    printf("%sERROR%s --> %s: key %d %s the follower's cache\n",
        On_Red BWhite, Color_Off, label, (int)k, in? "is not in" : "is still in");
    return -1;
}

PRIVATE int p_expect_applied_pruned(const char *label)
{
    return expect_applied_pruned(label, p_follower);
}

/*
 *  A read of the watcher that holds only what is made here: the next read
 *  takes all that follows, in one batch
 */
PRIVATE void p_complete_the_armed_read(const char *path_topic, const char *feed_id)
{
    char junk[PATH_MAX];
    build_path(junk, sizeof(junk), path_topic, "disks", feed_id, "junk", NULL);
    mkdir(junk, 0770);
    drain(10);
    char d[PATH_MAX];
    build_path(d, sizeof(d), junk, "d0", NULL);
    mkdir(d, 0770);
    __real_rmdir(d);
}

/***************************************************************************
 *  do_test_race_in_batch: two new keys in one batch, nothing after it.
 *  Where the queued events end is asked once for the batch, and its key
 *  directories are read one after the other. While the record callback of
 *  the first key runs, the master deletes the second key and writes it
 *  again: the second directory read is the new one, while its delete is
 *  queued after the question. Up to the fix: [R1 DEL], the key out of the
 *  cache, and the next append [R1 R2].
 ***************************************************************************/
PRIVATE int do_test_race_in_batch(int rows)
{
    int result = 0;
    char label[96];
    snprintf(label, sizeof(label), "race in the batch, %d row(s)", rows);
    char path_topic[PATH_MAX];
    if(p_setup(label, path_topic, sizeof(path_topic)) < 0) {
        p_shutdown(label);
        return -1;
    }
    char title[160];
    snprintf(title, sizeof(title), "%s: no record before a delete after the question", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    p_open_feed(0, "rtX");
    drain(10);
    p_complete_the_armed_read(path_topic, "rtX");
    if(append_one_at(p_master, 1, BASE_T + 1) < 0 || append_one_at(p_master, 2, BASE_T + 1) < 0) {
        result += -1;
    }
    trig_key = 1;
    trig_target = 2;
    trig_rows = rows;
    drain(40);
    if(!trig_fired) {
        printf("%sERROR%s --> %s: the test did not test: the master never acted\n",
            On_Red BWhite, Color_Off, label);
        result += -1;
    }
    char exp1[128] = "DEL ", exp2[128] = "R1 DEL ";
    for(int i = 1; i <= rows; i++) {
        char b[16];
        snprintf(b, sizeof(b), "R%d ", i);
        strncat(exp1, b, sizeof(exp1) - strlen(exp1) - 1);
        strncat(exp2, b, sizeof(exp2) - strlen(exp2) - 1);
    }
    result += p_expect(label, 0, 1, "R1 ", NULL);
    result += p_expect(label, 0, 2, exp1, exp2);
    result += p_expect_cache(label, 2, TRUE);
    result += p_expect_applied_pruned(label);

    memset(pseq, 0, sizeof(pseq));
    if(append_one_at(p_master, 2, BASE_T + 100) < 0) {
        result += -1;
    }
    drain(40);
    char e[16];
    snprintf(e, sizeof(e), "R%d ", rows + 1);
    result += p_expect(label, 0, 2, e, NULL);
    result += test_json(NULL);
    result += p_shutdown(label);
    return result;
}

/*
 *  Is `path` a delete signal of KEY_A in disks/<id>/, `.d<seq>.<key>`? A
 *  directory named the key itself is no signal: it is the feed's directory
 *  of the key, removed before the signal.
 */
PRIVATE BOOL is_signal_of(const char *path, const char *id)
{
    char dir[64];
    snprintf(dir, sizeof(dir), "/disks/%s/", id);
    const char *p = strstr(path, dir);
    if(!p) {
        return FALSE;
    }
    const char *base = p + strlen(dir);
    size_t lb = strlen(base), lk = strlen(KEY_A);
    return base[0] == '.' && !strchr(base, '/') &&
        lb > lk && strcmp(base + lb - lk, KEY_A) == 0;
}

/***************************************************************************
 *  do_test_inflight_open: a feed opened while a delete is in flight. The
 *  master signals the feeds one after another: the first one (opened
 *  before) is signalled before the second one is watched, the second one
 *  after. The second is told the delete when it opens (the key is in the
 *  cache and not in keys/), and its own signal, that comes after, is not
 *  told again. Up to a fix the second took it for a new delete and
 *  made the first owe it again: a debt never paid, told again at the first
 *  feed's next overflow ([DEL DEL]).
 *
 *  `same_tick`: the delete leaves in keys/ the time of the change before
 *  it. Up to 7.45.0 the second feed took it for no change, and was never
 *  told the delete.
 *
 *  Here and in the two cases that follow, the three records were written
 *  after the follower read the topic and before its first feed: that feed
 *  is told them when it opens (up to 7.44.5, never).
 ***************************************************************************/
PRIVATE const char *inflight_first_id = "";
PRIVATE const char *inflight_second_id = "";
PRIVATE int inflight_reached = -1;  // -1 not yet, 1 the first feed signalled first, 0 the other
PRIVATE char inflight_keys_dir[PATH_MAX] = "";  // same tick: the delete leaves keys/ with the time it had
PRIVATE struct timespec inflight_keys_time;

/*
 *  The clock of the times of the files moves by ticks (Linux up to 6.12):
 *  the delete can leave in keys/ the time of the change before it. A time
 *  ahead of the clock is as recent as one of its last tick, whatever this
 *  machine takes from here to the delete.
 */
PRIVATE int set_time_of_keys_dir(void)
{
    struct timespec times[2] = {inflight_keys_time, inflight_keys_time};
    if(utimensat(AT_FDCWD, inflight_keys_dir, times, 0) < 0) {
        printf("%sERROR%s --> cannot set the time of keys/: %s\n", On_Red BWhite, Color_Off, strerror(errno));
        return -1;
    }
    return 0;
}
PRIVATE int inflight_hook(const char *path, int *ret)
{
    if(inflight_reached >= 0) {
        return 0;
    }
    BOOL first = is_signal_of(path, inflight_first_id);
    if(!first && !is_signal_of(path, inflight_second_id)) {
        return 0;
    }
    *ret = __real_rmdir(path);
    if(first) {
        inflight_reached = 1;
        if(!empty_string(inflight_keys_dir)) {
            set_time_of_keys_dir();
        }
        p_open_feed(1, inflight_second_id);
    } else {
        inflight_reached = 0;   // the master lists the second one first: try them the other way
    }
    return 1;
}

PRIVATE int max_queued_events_of_inotify(void)
{
    int n = 16384;  // the kernel's default
    FILE *f = fopen("/proc/sys/fs/inotify/max_queued_events", "r");
    if(f) {
        if(fscanf(f, "%d", &n) != 1) {
            n = 16384;
        }
        fclose(f);
    }
    return n;
}

PRIVATE int inflight_attempt(
    BOOL overflow_after,
    BOOL same_tick,
    const char *first_id,
    const char *second_id
)
{
    int result = 0;
    char label[96];
    snprintf(label, sizeof(label), "opened in flight%s%s (%s, %s)",
        same_tick? " of a delete in the tick of the last change" : "",
        overflow_after? ", then the first overflows" : "", first_id, second_id);
    char path_topic[PATH_MAX];
    if(p_setup(label, path_topic, sizeof(path_topic)) < 0) {
        p_shutdown(label);
        return -1;
    }
    char title[160];
    snprintf(title, sizeof(title), "%s: each feed told once, nobody owes", label);
    set_expected_results(
        title,
        json_pack("[{s:s}]",
            "msg", "keys deleted before the feed was opened"
        ),
        NULL, NULL, 1
    );
    if(append_to(p_master, 1, 3) < 0) {
        result += -1;
    }
    inflight_keys_dir[0] = 0;
    if(same_tick) {
        build_path(inflight_keys_dir, sizeof(inflight_keys_dir), path_topic, "keys", NULL);
        clock_gettime(CLOCK_REALTIME, &inflight_keys_time);
        inflight_keys_time.tv_sec += 60;
        result += set_time_of_keys_dir();
    }
    p_open_feed(0, first_id);
    drain(10);
    char second_dir[PATH_MAX];
    build_path(second_dir, sizeof(second_dir), path_topic, "disks", second_id, NULL);
    mkdir(second_dir, 0770);    // listed by the master's delete: signalled

    inflight_first_id = first_id;
    inflight_second_id = second_id;
    inflight_reached = -1;
    rmdir_hook = inflight_hook;
    if(tranger2_delete_key(p_master, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    rmdir_hook = NULL;
    if(inflight_reached != 1) {
        p_shutdown(label);
        return inflight_reached == 0? 1 : -1;  // 1: not reached in this order
    }
    drain(40);
    result += p_expect(label, 0, 1, "R1 R2 R3 DEL ", NULL);
    result += p_expect(label, 1, 1, "DEL ", NULL);
    result += p_expect_applied_pruned(label);
    result += test_json(NULL);

    if(overflow_after) {
        snprintf(title, sizeof(title), "%s: the first feed, overflowed, is not told again", label);
        set_expected_results_unordered(
            title,
            json_pack("[{s:s},{s:s}]",
                "msg", "inotify IN_Q_OVERFLOW: events lost, rescanning the watched tree",
                "msg", "watched tree rescanned after lost inotify events"
            ),
            NULL, NULL, 1
        );
        char junk[PATH_MAX];
        build_path(junk, sizeof(junk), path_topic, "disks", first_id, "junk", NULL);
        mkdir(junk, 0770);
        drain(10);
        int pairs = max_queued_events_of_inotify()/2 + 1024;
        for(int i = 0; i < pairs; i++) {
            char d[PATH_MAX], nm[32];
            snprintf(nm, sizeof(nm), "d%d", i);
            build_path(d, sizeof(d), junk, nm, NULL);
            mkdir(d, 0770);
            __real_rmdir(d);
        }
        /*
         *  Until the pass after the overflow is over (bounded by time: the
         *  pass runs a slice per turn on a timer)
         */
        fs_event_t *fs_first = (fs_event_t *)(uintptr_t)json_integer_value(
            json_object_get(pfeed[0], "fs_event_client")
        );
        uint64_t t0 = time_in_milliseconds_monotonic();
        BOOL overflowed = FALSE;
        while(time_in_milliseconds_monotonic() - t0 < 30*1000) {
            yev_loop_run_once(yev_loop);
            if(fs_first && fs_first->rescan_dirs) {
                overflowed = TRUE;
            } else if(overflowed) {
                break;
            }
        }
        drain(20);
        if(!overflowed) {
            printf("%sERROR%s --> %s: the test did not test: no overflow\n",
                On_Red BWhite, Color_Off, label);
            result += -1;
        }
        result += p_expect(label, 0, 1, "R1 R2 R3 DEL ", NULL);
        result += test_json(NULL);
    }
    result += p_shutdown(label);
    return result;
}

PRIVATE int do_test_inflight_open(BOOL overflow_after, BOOL same_tick)
{
    int r = inflight_attempt(overflow_after, same_tick, "rtA", "rtB");
    if(r == 1) {
        r = inflight_attempt(overflow_after, same_tick, "rtB", "rtA");
    }
    if(r == 1) {
        printf("%sERROR%s --> opened in flight: the test did not test\n", On_Red BWhite, Color_Off);
        r = -1;
    }
    return r;
}

/***************************************************************************
 *  Lose the events of feed `f`: fill its inotify queue past the kernel's
 *  limit, and wait until the pass that follows the overflow is over.
 ***************************************************************************/
PRIVATE int p_overflow_feed(const char *label, const char *path_topic, int f, const char *id)
{
    char junk[PATH_MAX];
    build_path(junk, sizeof(junk), path_topic, "disks", id, "junk", NULL);
    mkdir(junk, 0770);
    drain(10);
    int pairs = max_queued_events_of_inotify()/2 + 1024;
    for(int i = 0; i < pairs; i++) {
        char d[PATH_MAX], nm[32];
        snprintf(nm, sizeof(nm), "d%d", i);
        build_path(d, sizeof(d), junk, nm, NULL);
        mkdir(d, 0770);
        __real_rmdir(d);
    }
    fs_event_t *fs = (fs_event_t *)(uintptr_t)json_integer_value(
        json_object_get(pfeed[f], "fs_event_client")
    );
    uint64_t t0 = time_in_milliseconds_monotonic();
    BOOL overflowed = FALSE;
    while(time_in_milliseconds_monotonic() - t0 < 30*1000) {
        yev_loop_run_once(yev_loop);
        if(fs && fs->rescan_dirs) {
            overflowed = TRUE;
        } else if(overflowed) {
            break;
        }
    }
    drain(20);
    if(!overflowed) {
        printf("%sERROR%s --> %s: the test did not test: no overflow\n",
            On_Red BWhite, Color_Off, label);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  do_test_opened_after_heard: a feed opened AFTER another feed heard a
 *  delete, and signalled after it was watched. It hears the signal of a
 *  delete the follower knows: not a new one. Up to the fix the feed opened
 *  late owed nothing and was in no doubt (the first feed's walk of the
 *  disks did not see it): it took the signal for a new delete, cleared the
 *  cache again (a key written again meanwhile went with it), and made the
 *  first feed owe it -- a debt never paid, told again at that feed's next
 *  overflow ([DEL DEL]).
 ***************************************************************************/
PRIVATE const char *oah_first_id = "";
PRIVATE const char *oah_second_id = "";
PRIVATE int oah_reached = -1;   // -1 not yet, 1 the first feed signalled first, 0 the other
PRIVATE BOOL oah_first_signalled = FALSE;
PRIVATE int oah_hook(const char *path, int *ret)
{
    if(oah_reached >= 0) {
        if(is_signal_of(path, oah_second_id)) {
            oah_first_signalled = TRUE;     // the second feed, watched, is signalled
        }
        return 0;
    }
    if(is_signal_of(path, oah_second_id)) {
        oah_reached = 0;    // the master lists the second one first: try them the other way
        return 0;
    }
    if(!is_signal_of(path, oah_first_id)) {
        return 0;
    }
    oah_reached = 1;
    *ret = __real_rmdir(path);
    for(int i = 0; i < 200 && pdels[0][1] == 0; i++) {
        yev_loop_run_once(yev_loop);    // the first feed hears the delete
    }
    p_open_feed(1, oah_second_id);      // then the second one is watched, and signalled
    return 1;
}

PRIVATE int opened_after_heard_attempt(const char *first_id, const char *second_id)
{
    int result = 0;
    char label[96];
    snprintf(label, sizeof(label), "opened after the delete was heard (%s, %s)", first_id, second_id);
    char path_topic[PATH_MAX];
    if(p_setup(label, path_topic, sizeof(path_topic)) < 0) {
        p_shutdown(label);
        return -1;
    }
    char title[160];
    snprintf(title, sizeof(title), "%s: each feed told once", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    if(append_to(p_master, 1, 3) < 0) {
        result += -1;
    }
    p_open_feed(0, first_id);
    drain(10);
    char second_dir[PATH_MAX];
    build_path(second_dir, sizeof(second_dir), path_topic, "disks", second_id, NULL);
    mkdir(second_dir, 0770);    // listed by the master's delete: signalled

    oah_first_id = first_id;
    oah_second_id = second_id;
    oah_reached = -1;
    oah_first_signalled = FALSE;
    rmdir_hook = oah_hook;
    if(tranger2_delete_key(p_master, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    rmdir_hook = NULL;
    if(oah_reached != 1) {
        p_shutdown(label);
        return oah_reached == 0? 1 : -1;  // 1: not reached in this order
    }
    if(!oah_first_signalled) {
        printf("%sERROR%s --> %s: the second feed was not signalled after it was watched\n",
            On_Red BWhite, Color_Off, label);
        result += -1;
    }
    drain(40);
    result += p_expect(label, 0, 1, "R1 R2 R3 DEL ", NULL);
    result += p_expect(label, 1, 1, "DEL ", NULL);
    result += p_expect_cache(label, 1, FALSE);
    result += test_json(NULL);

    snprintf(title, sizeof(title), "%s: the first feed, overflowed, is not told again", label);
    set_expected_results_unordered(
        title,
        json_pack("[{s:s},{s:s}]",
            "msg", "inotify IN_Q_OVERFLOW: events lost, rescanning the watched tree",
            "msg", "watched tree rescanned after lost inotify events"
        ),
        NULL, NULL, 1
    );
    result += p_overflow_feed(label, path_topic, 0, first_id);
    result += p_expect(label, 0, 1, "R1 R2 R3 DEL ", NULL);
    result += test_json(NULL);
    result += p_shutdown(label);
    return result;
}

PRIVATE int do_test_opened_after_heard(void)
{
    int r = opened_after_heard_attempt("rtA", "rtB");
    if(r == 1) {
        r = opened_after_heard_attempt("rtB", "rtA");
    }
    if(r == 1) {
        printf("%sERROR%s --> opened after heard: the test did not test\n", On_Red BWhite, Color_Off);
        r = -1;
    }
    return r;
}

/***************************************************************************
 *  do_test_second_delete_in_doubt: a feed opened while a delete is in
 *  flight and signalled BEFORE it was watched never hears its signal: it
 *  is told the delete when it opens (up to 7.44.5 it was not). Before the
 *  first feed reads that delete, the master writes the key again and
 *  deletes it a second time, and the feed opened late hears the SECOND
 *  delete -- a new one -- before the first feed does. So the late feed is
 *  told two deletes, and no more after an overflow.
 *
 *  Up to the fix the delete was left in doubt for the late feed at where
 *  its stream ended when the first feed READ the delete, past the second
 *  signal: the second delete was taken for the first (not new, so the
 *  cache was not cleared), and when the first feed heard it, it made the
 *  late feed owe it -- a debt never paid, told again at its next overflow
 *  ([DEL DEL]).
 ***************************************************************************/
PRIVATE const char *sdd_first_id = "";
PRIVATE const char *sdd_second_id = "";
PRIVATE int sdd_phase = 0;          // 1: the first delete, 2: the second
PRIVATE int sdd_reached = -1;
PRIVATE BOOL sdd_first_signalled = FALSE;
PRIVATE char sdd_held[PATH_MAX] = "";   // the first feed's signal of the second delete, held
PRIVATE int sdd_hook(const char *path, int *ret)
{
    if(sdd_phase == 1) {
        if(is_signal_of(path, sdd_first_id)) {
            sdd_first_signalled = TRUE;
            return 0;
        }
        if(sdd_reached >= 0 || !is_signal_of(path, sdd_second_id)) {
            return 0;
        }
        if(!sdd_first_signalled) {
            sdd_reached = 0;    // the second listed first: try them the other way
            return 0;
        }
        sdd_reached = 1;
        *ret = __real_rmdir(path);  // signalled before it is watched: never heard
        p_open_feed(1, sdd_second_id);
        return 1;
    }
    if(sdd_phase == 2 && !sdd_held[0] && is_signal_of(path, sdd_first_id)) {
        snprintf(sdd_held, sizeof(sdd_held), "%s", path);
        *ret = 0;   // done later: the late feed hears this delete first
        return 1;
    }
    return 0;
}

PRIVATE int second_delete_in_doubt_attempt(const char *first_id, const char *second_id)
{
    int result = 0;
    char label[96];
    snprintf(label, sizeof(label), "second delete in doubt (%s, %s)", first_id, second_id);
    char path_topic[PATH_MAX];
    if(p_setup(label, path_topic, sizeof(path_topic)) < 0) {
        p_shutdown(label);
        return -1;
    }
    char title[160];
    snprintf(title, sizeof(title), "%s: two deletes, each one new once", label);
    set_expected_results(
        title,
        json_pack("[{s:s}]",
            "msg", "keys deleted before the feed was opened"
        ),
        NULL, NULL, 1
    );
    if(append_to(p_master, 1, 3) < 0) {
        result += -1;
    }
    p_open_feed(0, first_id);
    drain(10);
    char second_dir[PATH_MAX];
    build_path(second_dir, sizeof(second_dir), path_topic, "disks", second_id, NULL);
    mkdir(second_dir, 0770);

    sdd_first_id = first_id;
    sdd_second_id = second_id;
    sdd_reached = -1;
    sdd_first_signalled = FALSE;
    sdd_held[0] = 0;
    rmdir_hook = sdd_hook;

    sdd_phase = 1;
    if(tranger2_delete_key(p_master, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    if(sdd_reached != 1) {
        rmdir_hook = NULL;
        p_shutdown(label);
        return sdd_reached == 0? 1 : -1;
    }
    sdd_phase = 2;
    if(append_one_at(p_master, 1, BASE_T + 50) < 0 ||
            tranger2_delete_key(p_master, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    rmdir_hook = NULL;
    if(!sdd_held[0]) {
        printf("%sERROR%s --> %s: the first feed's second signal was not held\n",
            On_Red BWhite, Color_Off, label);
        result += -1;
    }

    /*
     *  The first feed reads the first delete, the late feed the second
     */
    drain(40);
    result += p_expect_cache(label, 1, FALSE);
    if(sdd_held[0]) {
        __real_rmdir(sdd_held);
    }
    drain(40);
    result += p_expect(label, 1, 1, "DEL DEL ", "DEL R1 DEL ");
    result += p_expect_cache(label, 1, FALSE);
    result += test_json(NULL);

    snprintf(title, sizeof(title), "%s: the late feed, overflowed, is not told again", label);
    set_expected_results_unordered(
        title,
        json_pack("[{s:s},{s:s}]",
            "msg", "inotify IN_Q_OVERFLOW: events lost, rescanning the watched tree",
            "msg", "watched tree rescanned after lost inotify events"
        ),
        NULL, NULL, 1
    );
    result += p_overflow_feed(label, path_topic, 1, second_id);
    result += p_expect(label, 1, 1, "DEL DEL ", "DEL R1 DEL ");
    result += test_json(NULL);
    result += p_shutdown(label);
    return result;
}

PRIVATE int do_test_second_delete_in_doubt(void)
{
    int r = second_delete_in_doubt_attempt("rtA", "rtB");
    if(r == 1) {
        r = second_delete_in_doubt_attempt("rtB", "rtA");
    }
    if(r == 1) {
        printf("%sERROR%s --> second delete in doubt: the test did not test\n", On_Red BWhite, Color_Off);
        r = -1;
    }
    return r;
}

/***************************************************************************
 *  do_test_delete_seq_record: the master's record of its delete sequence
 *  (`<topic>/delete_seq.json`) and what the followers make of it.
 *
 *      - the master makes it at the open of the topic, with 0;
 *      - the sequence is taken BEFORE the key leaves keys/: a delete whose
 *        rmrdir() fails has taken it (a follower that lists keys/ at an
 *        overflow and reads the sequence after bounds every missing key
 *        at or above its delete), and never gives it back (the next
 *        delete would reuse a number a follower may hold);
 *      - a record that cannot be written refuses the delete;
 *      - a signal the master made and could not remove is removed at its
 *        next open: the feed hears it if it was the last delete, and an
 *        older one is moved away unheard (deletes followed it);
 *      - a record that cannot be read refuses the delete and is left as
 *        it is (it counted from 0 and wrote 1 over the real record);
 *      - a follower that opens a feed on a topic with no record says that
 *        it hears no delete (its master is older, or has not opened it).
 ***************************************************************************/
PRIVATE int seq_hold_signals = 0;
PRIVATE int hold_delete_signal(const char *path, int *ret)
{
    const char *name = strrchr(path, '/');
    if(!seq_hold_signals || !name || strncmp(name, "/.d", 3) != 0 ||
            name[3] < '0' || name[3] > '9') {
        return FALSE;   // a delete signal is `.d<seq>.<key>`; `.deleted_key.*` is no signal
    }
    errno = EIO;
    *ret = -1;
    return TRUE;
}

PRIVATE json_int_t read_seq_record(const char *path_topic);
PRIVATE char seq_watch_key_dir[PATH_MAX] = "";  // the key directory whose rmdir() reads the record
PRIVATE char seq_watch_topic[PATH_MAX] = "";
PRIVATE json_int_t seq_seen_at_remove = -100;
int __real_rename(const char *oldpath, const char *newpath);
int __wrap_rename(const char *oldpath, const char *newpath);
int __wrap_rename(const char *oldpath, const char *newpath)
{
    if(seq_watch_key_dir[0] && strcmp(oldpath, seq_watch_key_dir) == 0) {
        seq_seen_at_remove = read_seq_record(seq_watch_topic);
    }
    return __real_rename(oldpath, newpath);
}

PRIVATE json_int_t read_seq_record(const char *path_topic)
{
    json_t *jn = load_json_from_file(0, path_topic, "delete_seq.json", 0);
    if(!jn) {
        return -1;
    }
    json_t *v = json_object_get(jn, "delete_seq");
    json_int_t seq = json_is_integer(v)? json_integer_value(v) : -2;
    JSON_DECREF(jn)
    return seq;
}

PRIVATE int expect_seq_record(const char *what, const char *path_topic, json_int_t expected)
{
    json_int_t seq = read_seq_record(path_topic);
    if(seq == expected) {
        return 0;
    }
    printf("%sERROR%s --> delete_seq record, %s: %lld, expected %lld\n",
        On_Red BWhite, Color_Off, what, (long long)seq, (long long)expected);
    return -1;
}

PRIVATE int do_test_delete_seq_record(void)
{
    int result = 0;
    if(geteuid() == 0) {
        printf("  delete_seq_record: skipped as root (its refusals are made by modes root ignores)\n");
        return 0;
    }
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    reset_callback_state();

    set_expected_results(
        "delete_seq: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_master(path_root, TRUE);
    if(!tm || create_topic(tm) < 0) {
        tranger2_shutdown(tm);
        return -1;
    }
    result += expect_seq_record("made at the open", path_topic, 0);
    json_t *tf = startup_tranger(path_root, FALSE, TRUE);
    if(!tf || !tranger2_open_topic(tf, TOPIC_NAME, TRUE)) {
        tranger2_shutdown(tf);
        tranger2_shutdown(tm);
        return -1;
    }
    json_t *feed = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, "rtSEQ", "", NULL);
    if(!feed) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(feed, my_key_deleted_callback, NULL);
    drain(10);
    if(append_to(tm, 1, 2) < 0 || append_to(tm, 2, 1) < 0 || append_to(tm, 3, 1) < 0 ||
            append_to(tm, 4, 1) < 0 || append_to(tm, 5, 1) < 0 || append_to(tm, 6, 1) < 0) {
        result += -1;
    }
    drain(30);
    result += test_json(NULL);

    /*
     *  A delete that cannot remove its key keeps its sequence taken (a
     *  gap): given back, the next delete would reuse a number a follower
     *  may have read at an overflow meanwhile
     */
    set_expected_results(
        "delete_seq: a delete that fails keeps its sequence taken",
        json_pack("[{s:s},{s:s}]",
            "msg", "Cannot delete key, rename() of its directory out of keys/ FAILED: the key stays as it was",
            "msg", "Cannot delete subdir key: its directory cannot be moved out of keys/, the key stays as it was"
        ),
        NULL, NULL, 1
    );
    char key_dir[PATH_MAX];
    build_path(key_dir, sizeof(key_dir), path_topic, "keys", KEY_A, NULL);
    chmod(key_dir, 0500);   // it cannot be moved out of keys/
    if(tranger2_delete_key(tm, TOPIC_NAME, KEY_A) == 0) {
        printf("%sERROR%s --> delete_seq: the delete answered done\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    drain(30);
    result += expect_seq_record("kept taken by a failed delete", path_topic, 1);
    if(deleted_callback_count != 0) {
        printf("%sERROR%s --> delete_seq: a failed delete was told\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    /*
     *  The sequence is recorded BEFORE the key leaves keys/: read from the
     *  rename() that moves the key's directory out
     */
    chmod(key_dir, 02700);
    snprintf(seq_watch_key_dir, sizeof(seq_watch_key_dir), "%s", key_dir);
    snprintf(seq_watch_topic, sizeof(seq_watch_topic), "%s", path_topic);
    if(tranger2_delete_key(tm, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    seq_watch_key_dir[0] = 0;
    drain(30);
    if(seq_seen_at_remove != 2) {
        printf("%sERROR%s --> delete_seq: the record read when the key left keys/: %lld, expected 2 (1 is taken)\n",
            On_Red BWhite, Color_Off, (long long)seq_seen_at_remove);
        result += -1;
    }
    result += expect_seq_record("the delete done, a number never reused", path_topic, 2);
    if(deleted_callback_count != 1) {
        printf("%sERROR%s --> delete_seq: the delete told %zu times, expected 1\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    result += test_json(NULL);

    /*
     *  A signal left by the master: heard at its next open
     */
    set_expected_results(
        "delete_seq: a signal left by the master",
        json_pack("[{s:s}]",
            "msg", "cannot signal the key delete in disks/<rt_id>/"
        ),
        NULL, NULL, 1
    );
    rmdir_hook = hold_delete_signal;
    seq_hold_signals = 1;
    if(tranger2_delete_key(tm, TOPIC_NAME, KEY_B) < 0) {
        result += -1;
    }
    seq_hold_signals = 0;
    rmdir_hook = NULL;
    drain(30);
    if(deleted_callback_count != 1) {
        printf("%sERROR%s --> delete_seq: a signal not removed was heard\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(
        "delete_seq: removed at the master's next open",
        json_pack("[{s:s}]",
            "msg", "A delete signal left by the master was removed: the feed hears it now"
        ),
        NULL, NULL, 1
    );
    tranger2_shutdown(tm);
    drain(10);
    tm = startup_master(path_root, TRUE);
    if(!tm || !tranger2_open_topic(tm, TOPIC_NAME, TRUE)) {
        result += -1;
    }
    drain(30);
    if(deleted_callback_count != 2 ||
            json_object_get(json_object_get(tranger2_topic(tf, TOPIC_NAME), "cache"), KEY_B)) {
        printf("%sERROR%s --> delete_seq: the left signal was not heard (told %zu)\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    result += test_json(NULL);

    /*
     *  An OLD signal left by the master (deletes followed it): removed
     *  unheard -- told after the later ones, it could take a key written
     *  again out of the cache
     */
    set_expected_results(
        "delete_seq: an old signal left by the master",
        json_pack("[{s:s}]",
            "msg", "cannot signal the key delete in disks/<rt_id>/"
        ),
        NULL, NULL, 1
    );
    char key4[32], key5[32];
    snprintf(key4, sizeof(key4), "%019d", 4);
    snprintf(key5, sizeof(key5), "%019d", 5);
    rmdir_hook = hold_delete_signal;
    seq_hold_signals = 1;
    if(tranger2_delete_key(tm, TOPIC_NAME, key4) < 0) {
        result += -1;
    }
    seq_hold_signals = 0;
    rmdir_hook = NULL;
    if(tranger2_delete_key(tm, TOPIC_NAME, key5) < 0) {
        result += -1;
    }
    drain(30);
    if(deleted_callback_count != 3) {
        printf("%sERROR%s --> delete_seq: told %zu, expected 3 (key 5 only)\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results(
        "delete_seq: the old signal removed unheard at the master's next open",
        json_pack("[{s:s}]",
            "msg", "An old delete signal left by the master was removed unheard: the feed missed that delete"
        ),
        NULL, NULL, 1
    );
    tranger2_shutdown(tm);
    drain(10);
    tm = startup_master(path_root, TRUE);
    if(!tm || !tranger2_open_topic(tm, TOPIC_NAME, TRUE)) {
        result += -1;
    }
    drain(30);
    if(deleted_callback_count != 3) {
        printf("%sERROR%s --> delete_seq: the old left signal was heard (told %zu)\n",
            On_Red BWhite, Color_Off, deleted_callback_count);
        result += -1;
    }
    char feed_dir[PATH_MAX];
    build_path(feed_dir, sizeof(feed_dir), path_topic, "disks", NULL);
    int stale = 0;
    DIR *d = opendir(feed_dir);
    if(d) {
        struct dirent *de;
        while((de = readdir(d)) != NULL) {
            if(strncmp(de->d_name, ".stale_signal.", 14) == 0) {
                stale++;
            }
        }
        closedir(d);
    }
    build_path(feed_dir, sizeof(feed_dir), path_topic, "disks", "rtSEQ", NULL);
    d = opendir(feed_dir);
    if(d) {
        struct dirent *de;
        while((de = readdir(d)) != NULL) {
            if(de->d_name[0] == '.' && (de->d_name[1] == 'd' || de->d_name[1] == 'h')) {
                stale++;
            }
        }
        closedir(d);
    }
    if(stale != 0) {
        printf("%sERROR%s --> delete_seq: %d signal directories left\n", On_Red BWhite, Color_Off, stale);
        result += -1;
    }
    result += test_json(NULL);

    /*
     *  A record that cannot be WRITTEN refuses the delete too: a follower
     *  reads the record, and one that listed keys/ meanwhile would bound
     *  the key by the old number
     */
    set_expected_results_unordered(
        "delete_seq: a record that cannot be written",
        json_pack("[{s:s},{s:s},{s:s}]",
            "msg", "Cannot replace delete_seq.json, cannot create the temporary file",
            "msg", "Cannot record the delete sequence",
            "msg", "Cannot delete key: the delete sequence of the topic cannot be read or recorded, and its rt_disk feeds could not be told"
        ),
        NULL, NULL, 1
    );
    {
        char key6[32];
        snprintf(key6, sizeof(key6), "%019d", 6);
        struct stat st_topic;
        stat(path_topic, &st_topic);
        json_int_t before = read_seq_record(path_topic);
        chmod(path_topic, 0500);
        if(tranger2_delete_key(tm, TOPIC_NAME, key6) == 0) {
            printf("%sERROR%s --> delete_seq: a delete whose sequence was not recorded was done\n",
                On_Red BWhite, Color_Off);
            result += -1;
        }
        chmod(path_topic, st_topic.st_mode & 07777);
        result += expect_seq_record("not written", path_topic, before);
        if(!json_object_get(json_object_get(tranger2_topic(tm, TOPIC_NAME), "cache"), key6)) {
            printf("%sERROR%s --> delete_seq: the refused delete forgot the key\n", On_Red BWhite, Color_Off);
            result += -1;
        }
        if(tranger2_delete_key(tm, TOPIC_NAME, key6) < 0 ||
                read_seq_record(path_topic) != before + 1) {
            printf("%sERROR%s --> delete_seq: the delete once the record can be written\n",
                On_Red BWhite, Color_Off);
            result += -1;
        }
        drain(30);
    }
    result += test_json(NULL);

    /*
     *  A record that cannot be read refuses the delete, and stays
     */
    set_expected_results(
        "delete_seq: a record that cannot be read",
        json_pack("[{s:s},{s:s},{s:s},{s:s}]",
            "msg", "delete_seq.json holds no delete sequence",     // the open
            "msg", "delete_seq.json holds no delete sequence",     // the sweep of the feed's left signals
            "msg", "delete_seq.json holds no delete sequence",     // the delete
            "msg", "Cannot delete key: the delete sequence of the topic cannot be read or recorded, and its rt_disk feeds could not be told"
        ),
        NULL, NULL, 1
    );
    tranger2_shutdown(tm);
    drain(10);
    char record[PATH_MAX];
    build_path(record, sizeof(record), path_topic, "delete_seq.json", NULL);
    chmod(record, 0600);
    FILE *f = fopen(record, "w");
    if(f) {
        fputs("{\"not_a_sequence\": 7}", f);
        fclose(f);
    }
    tm = startup_master(path_root, TRUE);
    if(!tm || !tranger2_open_topic(tm, TOPIC_NAME, TRUE)) {
        result += -1;
    }
    char key3[32];
    snprintf(key3, sizeof(key3), "%019d", 3);
    if(tranger2_delete_key(tm, TOPIC_NAME, key3) == 0) {
        printf("%sERROR%s --> delete_seq: a delete with no sequence was done\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_seq_record("left as it is", path_topic, -2);
    if(!json_object_get(json_object_get(tranger2_topic(tm, TOPIC_NAME), "cache"), key3)) {
        printf("%sERROR%s --> delete_seq: the refused delete forgot the key\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    drain(30);
    result += test_json(NULL);

    /*
     *  A record left EMPTY (its creation, not durable, lost to a power
     *  cut): made again with 0 at the next open, not taken for a damaged
     *  record that refuses every delete. Only a creation can leave it
     *  empty (every number above 0 is written durably); emptied here
     *  AFTER deletes, the follower says that the sequence went back
     */
    set_expected_results_unordered(
        "delete_seq: an empty record is made again",
        json_pack("[{s:s},{s:s}]",
            "msg", "delete_seq.json is empty (its creation lost to a power cut): made again with 0",
            "msg", "Delete signal below the last one this feed heard: the master's delete sequence went back, this follower may take deletes for ones it applied"
        ),
        NULL, NULL, 1
    );
    tranger2_shutdown(tm);
    drain(10);
    f = fopen(record, "w");
    if(f) {
        fclose(f);
    }
    tm = startup_master(path_root, TRUE);
    if(!tm || !tranger2_open_topic(tm, TOPIC_NAME, TRUE)) {
        result += -1;
    }
    result += expect_seq_record("made again", path_topic, 0);
    if(tranger2_delete_key(tm, TOPIC_NAME, key3) < 0) {
        printf("%sERROR%s --> delete_seq: a delete after the record was made again\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_seq_record("after a delete", path_topic, 1);
    drain(30);
    result += test_json(NULL);

    /*
     *  A follower whose master keeps no record. The feed that opens finds
     *  that key 4 is gone: its old signal was removed unheard (above)
     */
    set_expected_results_unordered(
        "delete_seq: a feed on a topic with no record",
        json_pack("[{s:s,s:i},{s:s}]",
            "msg", "keys deleted before the feed was opened",
            "keys_deleted", 1,
            "msg", "The master of the topic does not signal key deletes as this follower hears them: it is older than 7.26.0, or has not opened the topic since its upgrade. This feed hears no key delete until it does"
        ),
        NULL, NULL, 1
    );
    tranger2_shutdown(tm);
    drain(10);
    unlink(record);
    json_t *feed2 = tranger2_open_rt_disk(tf, TOPIC_NAME, "", NULL, my_record_callback, "rtSEQ2", "", NULL);
    drain(10);
    result += test_json(NULL);

    set_expected_results("delete_seq: shutdown", NULL, NULL, NULL, 1);
    if(feed2) {
        tranger2_close_rt_disk(tf, feed2);
    }
    tranger2_close_rt_disk(tf, feed);
    drain(10);
    tranger2_shutdown(tf);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_odd_keys: the name of a delete signal for keys of any shape.
 *  A key starting with '#', a key too long for `.d<seq>.<key>` (signalled
 *  by its sha256, `.h<seq>.<hash>`), and the short key `#<that hash>`:
 *  each delete forgets its own key, and only it. A ref chosen by its first
 *  character instead of the key's length signalled `#short` as a hash
 *  (never forgotten), and `#<hash>` stood for the long key.
 ***************************************************************************/
#define ODD_TOPIC   "topic_odd_keys"
PRIVATE int odd_told = 0;
PRIVATE int odd_told2 = 0;
PRIVATE int odd_key_deleted_callback(
    json_t *tranger, json_t *topic, const char *key, json_t *list, void *user_data)
{
    if(user_data) {
        odd_told2++;
    } else {
        odd_told++;
    }
    return 0;
}
PRIVATE int odd_record_callback(
    json_t *tranger, json_t *topic, const char *key, json_t *list,
    json_int_t rowid, md2_record_ex_t *md_record, json_t *record)
{
    JSON_DECREF(record)
    return 0;
}
PRIVATE int odd_append(json_t *tm, const char *key)
{
    json_t *jn_record = json_pack("{s:s, s:I, s:s}", "id", key, "tm", (json_int_t)BASE_T, "content", "x");
    md2_record_ex_t md = {0};
    return tranger2_append_record(tm, ODD_TOPIC, BASE_T, 0, &md, jn_record);
}
PRIVATE int odd_expect_cache(json_t *tf, const char *key, BOOL in, const char *what)
{
    BOOL found = json_object_get(json_object_get(tranger2_topic(tf, ODD_TOPIC), "cache"), key)? TRUE : FALSE;
    if(found == in) {
        return 0;
    }
    printf("%sERROR%s --> odd keys, %s: %.20s... %s the follower's cache\n",
        On_Red BWhite, Color_Off, what, key, in? "is not in" : "is still in");
    return -1;
}

PRIVATE int do_test_odd_keys(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX], path_topic[PATH_MAX];
    build_paths(path_root, sizeof(path_root),
                path_database, sizeof(path_database),
                path_topic, sizeof(path_topic));
    rmrdir(path_database);
    odd_told = 0;
    odd_told2 = 0;

    char long_key[241];
    memset(long_key, 'k', 240);
    long_key[240] = 0;
    char hex[65];
    sha256_hex(long_key, strlen(long_key), hex, sizeof(hex));
    char hash_key[80];
    snprintf(hash_key, sizeof(hash_key), "#%s", hex);
    const char *short_key = "#short";

    set_expected_results(
        "odd keys: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_master(path_root, TRUE);
    json_t *topic = tm? tranger2_create_topic(
        tm, ODD_TOPIC, "id", "tm",
        json_pack("{s:i, s:s, s:i, s:i}",
            "on_critical_error", 4, "filename_mask", "%Y-%m-%d", "xpermission", 02700, "rpermission", 0600),
        sf_string_key,
        json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
        0
    ) : NULL;
    json_t *tf = topic? startup_tranger(path_root, FALSE, TRUE) : NULL;
    if(!tf || !tranger2_open_topic(tf, ODD_TOPIC, TRUE)) {
        tranger2_shutdown(tf);
        tranger2_shutdown(tm);
        return -1;
    }
    json_t *feed = tranger2_open_rt_disk(tf, ODD_TOPIC, "", NULL, odd_record_callback, "rtODD", "", NULL);
    json_t *feed2 = tranger2_open_rt_disk(tf, ODD_TOPIC, "", NULL, odd_record_callback, "rtODD2", "", NULL);
    if(!feed || !feed2) {
        result += -1;
    }
    tranger2_set_rt_key_deleted_callback(feed, odd_key_deleted_callback, NULL);
    tranger2_set_rt_key_deleted_callback(feed2, odd_key_deleted_callback, (void *)1);
    drain(10);
    if(odd_append(tm, short_key) < 0 || odd_append(tm, long_key) < 0 || odd_append(tm, hash_key) < 0) {
        result += -1;
    }
    drain(30);
    result += odd_expect_cache(tf, short_key, TRUE, "before");
    result += odd_expect_cache(tf, long_key, TRUE, "before");
    result += odd_expect_cache(tf, hash_key, TRUE, "before");
    result += test_json(NULL);

    set_expected_results("odd keys: each delete forgets its own key", NULL, NULL, NULL, 1);
    if(tranger2_delete_key(tm, ODD_TOPIC, hash_key) < 0) {
        result += -1;
    }
    drain(30);
    result += odd_expect_cache(tf, hash_key, FALSE, "#<hash> deleted");
    result += odd_expect_cache(tf, long_key, TRUE, "#<hash> deleted");
    if(tranger2_delete_key(tm, ODD_TOPIC, short_key) < 0) {
        result += -1;
    }
    drain(30);
    result += odd_expect_cache(tf, short_key, FALSE, "#short deleted");
    if(tranger2_delete_key(tm, ODD_TOPIC, long_key) < 0) {
        result += -1;
    }
    drain(30);
    result += odd_expect_cache(tf, long_key, FALSE, "the long key deleted");
    if(odd_told != 3 || odd_told2 != 3) {
        printf("%sERROR%s --> odd keys: the feeds were told %d and %d deletes, expected 3 each\n",
            On_Red BWhite, Color_Off, odd_told, odd_told2);
        result += -1;
    }
    if(json_object_size(json_object_get(tranger2_topic(tf, ODD_TOPIC), "delete_ref_keys")) != 0) {
        printf("%sERROR%s --> odd keys: names of deletes kept after every feed heard them\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *applied = json_object_get(tranger2_topic(tf, ODD_TOPIC), "deletes_applied");
    if(json_object_size(applied) != 0) {
        printf("%sERROR%s --> odd keys: deletes kept after the feed heard them\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    tranger2_close_rt_disk(tf, feed);
    tranger2_close_rt_disk(tf, feed2);
    drain(10);
    result += test_json(NULL);

    set_expected_results("odd keys: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tf);
    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test_known_reborn_fd: a key the follower READ (its files open for
 *  reading), deleted and written again with three records, in the same
 *  day file (the usual case: one file a day) or in another one. Up to the
 *  fix the follower kept the descriptors of the deleted files: R1 was read
 *  from the OLD file, R2 and R3 failed ("Cannot read record metadata,
 *  short read") and were lost, and the next append too.
 ***************************************************************************/
PRIVATE int do_test_known_reborn_fd(BOOL other_day)
{
    int result = 0;
    char label[96];
    snprintf(label, sizeof(label), "a key read, born again in %s day file",
        other_day? "another" : "the same");
    char path_topic[PATH_MAX];
    if(p_setup(label, path_topic, sizeof(path_topic)) < 0) {
        p_shutdown(label);
        return -1;
    }
    char title[160];
    snprintf(title, sizeof(title), "%s: the new files are read", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    p_open_feed(0, "rtX");
    drain(10);
    if(append_one_at(p_master, 1, BASE_T) < 0) {
        result += -1;
    }
    drain(20);
    if(!json_object_get(json_object_get(tranger2_topic(p_follower, TOPIC_NAME), "rd_fd_files"), KEY_A)) {
        printf("%sERROR%s --> %s: the test did not test: no file of the key open for reading\n",
            On_Red BWhite, Color_Off, label);
        result += -1;
    }
    memset(pseq, 0, sizeof(pseq));
    if(tranger2_delete_key(p_master, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    uint64_t t = other_day? BASE_T + 3*86400 : BASE_T + 10;
    for(int i = 0; i < 3; i++) {
        if(append_one_at(p_master, 1, t + (uint64_t)i) < 0) {
            result += -1;
        }
    }
    drain(40);
    result += p_expect(label, 0, 1, "DEL R1 R2 R3 ", NULL);
    memset(pseq, 0, sizeof(pseq));
    if(append_one_at(p_master, 1, t + 100) < 0) {
        result += -1;
    }
    drain(40);
    result += p_expect(label, 0, 1, "R4 ", NULL);
    result += test_json(NULL);
    result += p_shutdown(label);
    return result;
}

/***************************************************************************
 *  do_test_stale_link: a key the follower read, then, before the follower
 *  reads the next IN_CREATE of a link in the key's (known) directory, the
 *  master appends one row, deletes the key and writes it again with three
 *  rows -- in the same day file or in another one. The link heard belongs
 *  to a directory that is gone: nothing of it is read, the delete is heard,
 *  then the three rows of the new life. Up to 7.25.21 the link was consumed
 *  and read BY PATH: the new life's link was taken from the new directory,
 *  and its file read against the old life's cache ([R2 DEL], the key out of
 *  the cache, and the next append handed R1..R4).
 ***************************************************************************/
PRIVATE int do_test_stale_link(BOOL other_day)
{
    int result = 0;
    char label[96];
    snprintf(label, sizeof(label), "a stale link, the key born again in %s day file",
        other_day? "another" : "the same");
    char path_topic[PATH_MAX];
    if(p_setup(label, path_topic, sizeof(path_topic)) < 0) {
        p_shutdown(label);
        return -1;
    }
    char title[160];
    snprintf(title, sizeof(title), "%s: the delete, then the new life", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    p_open_feed(0, "rtX");
    drain(10);
    if(append_one_at(p_master, 1, BASE_T) < 0) {   // read: its directory is known
        result += -1;
    }
    drain(20);
    memset(pseq, 0, sizeof(pseq));
    if(append_one_at(p_master, 1, BASE_T + 1) < 0) {  // a link in the known directory
        result += -1;
    }
    if(tranger2_delete_key(p_master, TOPIC_NAME, KEY_A) < 0) {
        result += -1;
    }
    uint64_t t = other_day? BASE_T + 3*86400 : BASE_T + 10;
    for(int i = 0; i < 3; i++) {
        if(append_one_at(p_master, 1, t + (uint64_t)i) < 0) {
            result += -1;
        }
    }
    drain(40);
    result += p_expect(label, 0, 1, "DEL R1 R2 R3 ", NULL);
    if(!json_object_get(json_object_get(tranger2_topic(p_follower, TOPIC_NAME), "cache"), KEY_A)) {
        printf("%sERROR%s --> %s: the key is not in the follower's cache\n",
            On_Red BWhite, Color_Off, label);
        result += -1;
    }
    memset(pseq, 0, sizeof(pseq));
    if(append_one_at(p_master, 1, t + 100) < 0) {
        result += -1;
    }
    drain(40);
    result += p_expect(label, 0, 1, "R4 ", NULL);
    result += test_json(NULL);
    result += p_shutdown(label);
    return result;
}

/***************************************************************************
 *  do_test_second_file_first: a new key whose directory waits to be read,
 *  and a second file of the key (another day) linked meanwhile: its own
 *  IN_CREATE comes before the read of the directory. Up to the fix the
 *  link was read first ([R1 R1], R2 never handed).
 ***************************************************************************/
PRIVATE int do_test_second_file_first(void)
{
    int result = 0;
    const char *label = "a second file before the directory is read";
    char path_topic[PATH_MAX];
    if(p_setup(label, path_topic, sizeof(path_topic)) < 0) {
        p_shutdown(label);
        return -1;
    }
    char title[160];
    snprintf(title, sizeof(title), "%s: every record once, in order", label);
    set_expected_results(title, NULL, NULL, NULL, 1);
    p_open_feed(0, "rtX");
    drain(10);
    if(append_one_at(p_master, 1, BASE_T) < 0) {   // a key whose directory is watched
        result += -1;
    }
    drain(20);
    memset(pseq, 0, sizeof(pseq));
    p_complete_the_armed_read(path_topic, "rtX");
    if(append_one_at(p_master, 2, BASE_T) < 0 ||       // the new key
            append_one_at(p_master, 1, BASE_T + 1) < 0) {  // a link in the watched one
        result += -1;
    }
    trig_key = 1;
    trig_target = 2;
    trig_append_only = TRUE;
    drain(40);
    if(!trig_fired) {
        printf("%sERROR%s --> %s: the test did not test: the master never acted\n",
            On_Red BWhite, Color_Off, label);
        result += -1;
    }
    result += p_expect(label, 0, 2, "R1 R2 ", NULL);
    memset(pseq, 0, sizeof(pseq));
    if(append_one_at(p_master, 2, BASE_T + 3*86400 + 5) < 0) {
        result += -1;
    }
    drain(40);
    result += p_expect(label, 0, 2, "R3 ", NULL);
    result += test_json(NULL);
    result += p_shutdown(label);
    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
PRIVATE void quit_sighandler(int sig)
{
    static int xtimes_once = 0;
    xtimes_once++;
    yev_loop_reset_running(yev_loop);
    if(xtimes_once > 1) {
        exit(-1);
    }
}

PRIVATE void yuno_catch_signals(void)
{
    struct sigaction sigIntHandler;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    memset(&sigIntHandler, 0, sizeof(sigIntHandler));
    sigIntHandler.sa_handler = quit_sighandler;
    sigemptyset(&sigIntHandler.sa_mask);
    sigIntHandler.sa_flags = SA_NODEFER|SA_RESTART;
    sigaction(SIGALRM, &sigIntHandler, NULL);
    sigaction(SIGQUIT, &sigIntHandler, NULL);
    sigaction(SIGINT, &sigIntHandler, NULL);
}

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
    yuno_catch_signals();

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    int result = 0;
    result += do_test_rt_mem_specific_key();
    result += do_test_rt_mem_all_keys();
    result += do_test_rt_mem_filter_skip();
    result += do_test_rt_disk_in_process();
    result += do_test_follower();
    result += do_test_close_races_master();
    result += do_test_cache_cleared();
    result += do_test_rkey_filter();
    result += do_test_signal_dir_seen(FALSE);
    result += do_test_signal_dir_seen(TRUE);
    result += do_test_master_rt_disk_reborn();
    result += do_test_reborn_before_read(1, FALSE);
    result += do_test_reborn_before_read(5, FALSE);
    result += do_test_reborn_before_read(1, TRUE);
    result += do_test_reborn_window(2, 1, 1, FALSE);   // a new key: C0 D0 C1
    result += do_test_reborn_window(2, 1, 1, TRUE);
    result += do_test_reborn_window(1, 2, 1, FALSE);   // twice in the window
    result += do_test_reborn_window(1, 2, 3, FALSE);
    result += do_test_reborn_window(1, 3, 1, FALSE);   // three times
    result += do_test_reborn_window(1, 2, 1, TRUE);
    result += do_test_race_in_batch(1);
    result += do_test_race_in_batch(3);
    result += do_test_inflight_open(FALSE, FALSE);
    result += do_test_inflight_open(FALSE, TRUE);
    result += do_test_inflight_open(TRUE, FALSE);
    result += do_test_opened_after_heard();
    result += do_test_second_delete_in_doubt();
    result += do_test_odd_keys();
    result += do_test_delete_seq_record();
    result += do_test_known_reborn_fd(FALSE);
    result += do_test_known_reborn_fd(TRUE);
    result += do_test_stale_link(FALSE);
    result += do_test_stale_link(TRUE);
    result += do_test_second_file_first();
    result += do_test_rmrdir_fails();
    result += do_test_rmrdir_fails_filtered();
    result += do_test_key_dir_unstatable();
    result += do_test_keys_list_fails();
    result += do_test_mirror_fails();

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}
