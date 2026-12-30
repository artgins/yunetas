/****************************************************************************
 *          test_rt_disk_written_before_feed.c
 *
 *  What the master writes, and deletes, between the moment when a follower
 *  reads the topic and the moment when the master feeds it.
 *
 *  A follower reads the keys of the topic when it opens it, then it loads
 *  the history, and then it makes disks/<rt_id>/. The master sees that
 *  directory in the next turn of its loop. Up to 7.44.5 what the master
 *  wrote in between was in no history and in no feed: the follower missed
 *  it until the key was written again. A key deleted in between stayed in
 *  the follower.
 *
 *  The two trangers are of this process and share one loop, so the moments
 *  are exact: nothing is heard while the loop does not run.
 *
 *      - do_test_written: a key with more records in the same file, one with
 *        records in more files (the master keeps the last one open and closed
 *        the others), a new key, and one with nothing new. Each new record is
 *        told once, with its rowid, and the feed goes on after it.
 *      - do_test_many_files: more files than the master keeps open.
 *      - do_test_too_many_files: a follower that read the topic long ago
 *        asks for more files than the master gives at once. It is said.
 *      - do_test_second_feed: a feed opened while another one lives. No
 *        record is told twice.
 *      - do_test_deleted: a key deleted, with a list that has its delete
 *        callback and with a feed that has none. A key deleted and written
 *        again is told deleted and then written.
 *      - do_test_closed_before_fed: a feed closed before the master sees it
 *        leaves nothing in disks/.
 *      - do_test_own_feed: a feed of the master itself is not told again
 *        what was written before it.
 *      - do_test_fed_before_watched: the master feeds the directory after
 *        the follower made it, and before the follower watches it.
 *      - do_test_closed_not_read: a feed closed with records that it did not
 *        read, two minutes after its last turn. The next feed tells them.
 *      - do_test_other_master: a master that is gone wrote after the read of
 *        the topic. The next master gives it, whether the feed is opened
 *        before or after it starts.
 *      - do_test_left_mark: the time of a read that a follower left, with no
 *        feed, is removed by the next master, and one of now is not.
 *
 *  Two functions of the libc are replaced here: inotify_init1(), to run the
 *  loop at that moment of an open, and time(), to be two minutes later.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <errno.h>
#include <unistd.h>
#include <dirent.h>
#include <fcntl.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/inotify.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP "test_rt_disk_written_before_feed"

#define DATABASE    "tr_rt_disk_written_before_feed"
#define TOPIC_NAME  "topic_written_before_feed"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000
#define ONE_DAY     86400
#define MANY_KEYS   300
#define LINKS_MAX   20000       // FEED_LINKS_MAX of timeranger2.c

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE int turns_before_watch = 0;     // of the loop, inside the next inotify_init1()
PRIVATE time_t time_shift = 0;

/***************************************************************
 *  The ones of the libc, replaced
 ***************************************************************/
PUBLIC int inotify_init1(int flags)
{
    int turns = turns_before_watch;
    turns_before_watch = 0;
    for(int i = 0; i < turns; i++) {
        yev_loop_run_once(yev_loop);
    }
    return (int)syscall(SYS_inotify_init1, flags);
}

PUBLIC time_t time(time_t *t)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    if(t) {
        *t = ts.tv_sec + time_shift;
    }
    return ts.tv_sec + time_shift;
}

/***************************************************************
 *  What a feed was told, in order: "<key>:<rowid>" for a record,
 *  "<key>:deleted" for a delete
 ***************************************************************/
PRIVATE int hear_record(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *jn_record  // owned
)
{
    json_t *heard = (json_t *)(uintptr_t)json_integer_value(json_object_get(list, "heard"));
    json_array_append_new(heard, json_sprintf("%s:%lld", key, (long long)rowid));
    JSON_DECREF(jn_record)
    return 0;
}

PRIVATE int hear_delete(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    void *user_data
)
{
    json_t *heard = (json_t *)(uintptr_t)json_integer_value(json_object_get(list, "heard"));
    json_array_append_new(heard, json_sprintf("%s:deleted", key));
    return 0;
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE json_t *startup(BOOL master)
{
    char path_root[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);

    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i, s:s, s:i, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y",
        "xpermission" , 02770,
        "rpermission", 0600
    );
    return tranger2_startup(0, jn_tranger, yev_loop);
}

PRIVATE int append(json_t *tranger, const char *key, int day, int second)
{
    uint64_t t = BASE_T + (uint64_t)day*ONE_DAY + (uint64_t)second;
    json_t *jn_record = json_pack("{s:s, s:I, s:s}",
        "id", key,
        "tm", (json_int_t)t,
        "content", "payload"
    );
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, t, 0, &md, jn_record);
}

PRIVATE void drain(int turns)
{
    for(int i = 0; i < turns; i++) {
        yev_loop_run_once(yev_loop);
    }
}

/*
 *  The watcher looks at what was there before it in slices, with a timer of
 *  1 ms between them: turns alone are over before it
 */
PRIVATE void drain_ms(int ms)
{
    for(int i = 0; i < ms; i++) {
        drain(4);
        usleep(1000);
    }
}

PRIVATE int check_int(const char *what, int got, int expected)
{
    if(got != expected) {
        printf("%sERROR%s --> %s: %d, expected %d\n", On_Red BWhite, Color_Off, what, got, expected);
        return -1;
    }
    return 0;
}

/*
 *  What was heard of `key`, in order, and forget it all of that key
 */
PRIVATE int check_heard(const char *what, json_t *heard, const char *key, const char *expected)
{
    char got[1024] = {0};
    size_t ln_key = strlen(key);
    for(size_t i = 0; i < json_array_size(heard); ) {
        const char *s = json_string_value(json_array_get(heard, i));
        if(strncmp(s, key, ln_key) == 0 && s[ln_key] == ':') {
            size_t ln = strlen(got);
            snprintf(got + ln, sizeof(got) - ln, "%s%s", ln? " " : "", s + ln_key + 1);
            json_array_remove(heard, i);
        } else {
            i++;
        }
    }
    if(strcmp(got, expected) != 0) {
        printf("%sERROR%s --> %s, %s: heard '%s', expected '%s'\n",
            On_Red BWhite, Color_Off, what, key, got, expected);
        return -1;
    }
    return 0;
}

PRIVATE int check_nothing_else(const char *what, json_t *heard)
{
    if(json_array_size(heard) == 0) {
        return 0;
    }
    char *s = json_dumps(heard, 0);
    printf("%sERROR%s --> %s: heard too %.300s\n", On_Red BWhite, Color_Off, what, s?s:"");
    gbmem_free(s);
    json_array_clear(heard);
    return -1;
}

/*
 *  The entries of disks/, those that start with '.' included
 */
PRIVATE int entries_of_disks(void)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), getenv("HOME"), "tests_yuneta", DATABASE, TOPIC_NAME, "disks", NULL);
    int n = 0;
    DIR *dir = opendir(path);
    if(!dir) {
        return -1;
    }
    struct dirent *entry;
    while((entry = readdir(dir)) != NULL) {
        if(strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
            n++;
        }
    }
    closedir(dir);
    return n;
}

PRIVATE json_t *open_feed(json_t *follower, const char *id, json_t *heard)
{
    return tranger2_open_rt_disk(
        follower, TOPIC_NAME, "", NULL, hear_record, id, "",
        json_pack("{s:I}", "heard", (json_int_t)(uintptr_t)heard)
    );
}

/***************************************************************************
 *  A master with a topic of the keys A, B, C, D, two records each, all of
 *  them heard by nobody
 ***************************************************************************/
PRIVATE json_t *make_master(void)
{
    char path_database[PATH_MAX];
    build_path(path_database, sizeof(path_database), getenv("HOME"), "tests_yuneta", DATABASE, NULL);
    rmrdir(path_database);

    json_t *master = startup(TRUE);
    if(!master || !tranger2_create_topic(
        master, TOPIC_NAME, "id", "tm",
        json_pack("{s:i, s:s, s:i, s:i}",
            "on_critical_error", 4,
            "filename_mask", "%Y-%m-%d",
            "xpermission" , 02700,
            "rpermission", 0600
        ),
        sf_string_key,
        json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
        0)) {
        return master;
    }
    const char *keys[] = {"A", "B", "C", "D", NULL};
    for(int i = 0; keys[i]; i++) {
        append(master, keys[i], 0, 0);
        append(master, keys[i], 0, 1);
    }
    drain(10);
    return master;
}

PRIVATE void expect_make_master(const char *test, json_t *more)    // more: owned
{
    json_t *logs = json_pack("[{s:s},{s:s}]",
        "msg", "Creating __timeranger2__.json",
        "msg", "Creating topic"
    );
    if(more) {
        json_array_extend(logs, more);
        JSON_DECREF(more)
    }
    set_expected_results(test, logs, NULL, NULL, 1);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test_written(void)
{
    int result = 0;
    expect_make_master("written before the feed", NULL);
    json_t *heard = json_array();
    json_t *master = make_master();
    json_t *follower = startup(FALSE);
    if(!tranger2_open_topic(follower, TOPIC_NAME, TRUE)) {
        result += -1;
    }

    /*
     *  After the read of the topic, before the directory of the feed
     */
    result += append(master, "A", 0, 2);
    result += append(master, "A", 0, 3);
    result += append(master, "B", 1, 0);    // its file of the day 0 is closed for this one
    result += append(master, "B", 2, 0);
    result += append(master, "B", 3, 0);
    result += append(master, "NEW", 0, 0);

    json_t *feed = open_feed(follower, "rtONE", heard);

    /*
     *  With the directory made, before the master sees it
     */
    result += append(master, "A", 0, 4);
    result += append(master, "D", 1, 0);
    drain(40);

    result += check_heard("before the feed", heard, "A", "3 4 5");
    result += check_heard("before the feed", heard, "B", "3 4 5");
    result += check_heard("before the feed", heard, "NEW", "1");
    result += check_heard("before the feed", heard, "D", "3");
    result += check_nothing_else("before the feed", heard);

    result += append(master, "A", 0, 5);
    result += append(master, "B", 3, 1);
    result += append(master, "C", 0, 2);
    drain(40);
    result += check_heard("after the feed", heard, "A", "6");
    result += check_heard("after the feed", heard, "B", "6");
    result += check_heard("after the feed", heard, "C", "3");
    result += check_nothing_else("after the feed", heard);

    result += check_int("rows of the topic in the follower",
        (int)tranger2_topic_size(follower, TOPIC_NAME), (int)tranger2_topic_size(master, TOPIC_NAME));
    result += check_int("entries of disks/", entries_of_disks(), 1);

    tranger2_close_rt_disk(follower, feed);
    tranger2_shutdown(follower);
    drain(10);
    tranger2_shutdown(master);
    drain(10);
    JSON_DECREF(heard)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  With a limit of open files so low that the master closes files to write
 ***************************************************************************/
PRIVATE int do_test_many_files(void)
{
    int result = 0;
    expect_make_master("more files than the master keeps open", NULL);
    struct rlimit rl;
    getrlimit(RLIMIT_NOFILE, &rl);
    struct rlimit low = rl;
    low.rlim_cur = 256;     // the master keeps 128
    setrlimit(RLIMIT_NOFILE, &low);
    json_t *heard = json_array();
    json_t *master = make_master();
    json_t *follower = startup(FALSE);
    if(!tranger2_open_topic(follower, TOPIC_NAME, TRUE)) {
        result += -1;
    }

    for(int i = 0; i < MANY_KEYS; i++) {
        char key[32];
        snprintf(key, sizeof(key), "K%03d", i);
        result += append(master, key, 0, 0);
    }
    setrlimit(RLIMIT_NOFILE, &rl);
    json_t *wr_fd_files = json_object_get(tranger2_topic(master, TOPIC_NAME), "wr_fd_files");
    if(json_object_size(wr_fd_files) >= MANY_KEYS) {
        printf("%sERROR%s --> the master closed no file: the test tests nothing\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    json_t *feed = open_feed(follower, "rtMANY", heard);
    drain(1000);
    int missed = 0;
    for(int i = 0; i < MANY_KEYS; i++) {
        char key[32];
        snprintf(key, sizeof(key), "K%03d", i);
        if(tranger2_topic_key_size(follower, TOPIC_NAME, key) != 1) {
            missed++;
        }
    }
    result += check_int("keys missed", missed, 0);
    result += check_int("records heard", (int)json_array_size(heard), MANY_KEYS);

    tranger2_close_rt_disk(follower, feed);
    tranger2_shutdown(follower);
    drain(10);
    tranger2_shutdown(master);
    drain(10);
    JSON_DECREF(heard)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  The directories of a follower, made by hand: it read the topic in 1970
 ***************************************************************************/
PRIVATE int do_test_too_many_files(void)
{
    int result = 0;
    expect_make_master("more files than the master gives at once",
        json_pack("[{s:s, s:i, s:i}]",
            "msg", "A follower opened its feed long after it read the topic: it can miss a key written meanwhile, until the key is written again",
            "files_given", LINKS_MAX,
            "files_left_out", 4
        )
    );
    json_t *master = make_master();     // 4 keys
    for(int i = 0; i < LINKS_MAX; i++) {
        char key[32];
        snprintf(key, sizeof(key), "K%05d", i);
        result += append(master, key, 0, 0);
    }
    char path[PATH_MAX];
    struct timespec times[2] = {{.tv_sec = 1000}, {.tv_sec = 1000}};
    const char *names[] = {".since.rtOLD", "rtOLD", NULL};
    for(int i = 0; names[i]; i++) {
        build_path(path, sizeof(path), getenv("HOME"), "tests_yuneta", DATABASE, TOPIC_NAME, "disks", names[i], NULL);
        result += mkdir(path, 02770);
        if(i == 0) {
            result += utimensat(AT_FDCWD, path, times, 0);
        }
    }
    drain(4);
    struct stat st;
    result += check_int("keys in the feed", stat(path, &st) == 0? (int)st.st_nlink - 2 : -1, LINKS_MAX);
    result += check_int("entries of disks/", entries_of_disks(), 1);
    tranger2_shutdown(master);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test_second_feed(void)
{
    int result = 0;
    expect_make_master("a second feed", NULL);
    json_t *heard1 = json_array();
    json_t *heard2 = json_array();
    json_t *master = make_master();
    json_t *follower = startup(FALSE);
    json_t *feed1 = open_feed(follower, "rtFIRST", heard1);
    drain(40);
    result += append(master, "A", 0, 2);
    result += append(master, "NEW", 0, 0);
    drain(40);
    result += check_heard("the first feed", heard1, "A", "3");
    result += check_heard("the first feed", heard1, "NEW", "1");
    result += check_nothing_else("the first feed", heard1);

    json_t *feed2 = open_feed(follower, "rtSECOND", heard2);
    result += append(master, "B", 0, 2);
    drain(40);
    result += check_heard("the first feed, with two", heard1, "B", "3");
    result += check_nothing_else("the first feed, with two", heard1);
    result += check_heard("the second feed", heard2, "B", "3");
    result += check_nothing_else("the second feed", heard2);

    tranger2_close_rt_disk(follower, feed1);
    tranger2_close_rt_disk(follower, feed2);
    tranger2_shutdown(follower);
    drain(10);
    tranger2_shutdown(master);
    drain(10);
    JSON_DECREF(heard1)
    JSON_DECREF(heard2)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test_deleted(BOOL with_callback)
{
    int result = 0;
    expect_make_master(
        with_callback? "deleted before the feed, with its callback" : "deleted before the feed, no callback",
        json_pack("[{s:s, s:i}]",
            "msg", "keys deleted before the feed was opened",
            "keys_deleted", 2
        )
    );
    json_t *heard = json_array();
    json_t *master = make_master();
    json_t *follower = startup(FALSE);
    if(!tranger2_open_topic(follower, TOPIC_NAME, TRUE)) {
        result += -1;
    }
    usleep(20*1000);    // the birth of a directory is told to a tick of the clock
    result += tranger2_delete_key(master, TOPIC_NAME, "A");
    result += tranger2_delete_key(master, TOPIC_NAME, "B");
    result += append(master, "B", 0, 7);

    json_t *feed = open_feed(follower, "rtDELETED", heard);
    if(with_callback) {
        result += check_nothing_else("before the callback is set", heard);
        tranger2_set_rt_key_deleted_callback(feed, hear_delete, NULL);
    }
    drain(40);
    result += check_heard("deleted", heard, "A", with_callback? "deleted" : "");
    result += check_heard("deleted and written again", heard, "B", with_callback? "deleted 1" : "1");
    result += check_nothing_else("deleted", heard);
    result += check_int("rows of A", (int)tranger2_topic_key_size(follower, TOPIC_NAME, "A"), 0);
    result += check_int("rows of B", (int)tranger2_topic_key_size(follower, TOPIC_NAME, "B"), 1);

    /*
     *  The feed hears the next deletes, once each
     */
    result += tranger2_delete_key(master, TOPIC_NAME, "C");
    result += tranger2_delete_key(master, TOPIC_NAME, "B");
    drain(40);
    result += check_heard("deleted after", heard, "C", with_callback? "deleted" : "");
    result += check_heard("deleted after", heard, "B", with_callback? "deleted" : "");
    result += check_nothing_else("deleted after", heard);
    result += check_int("rows of the topic in the follower",
        (int)tranger2_topic_size(follower, TOPIC_NAME), (int)tranger2_topic_size(master, TOPIC_NAME));

    tranger2_close_rt_disk(follower, feed);
    tranger2_shutdown(follower);
    drain(10);
    tranger2_shutdown(master);
    drain(10);
    JSON_DECREF(heard)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test_closed_before_fed(void)
{
    int result = 0;
    expect_make_master("closed before the master sees it", NULL);
    json_t *heard = json_array();
    json_t *master = make_master();
    json_t *follower = startup(FALSE);
    json_t *feed = open_feed(follower, "rtSHORT", heard);
    tranger2_close_rt_disk(follower, feed);
    result += check_int("entries of disks/", entries_of_disks(), 0);
    drain(40);
    result += check_int("entries of disks/, later", entries_of_disks(), 0);
    result += check_nothing_else("closed", heard);

    tranger2_shutdown(follower);
    drain(10);
    tranger2_shutdown(master);
    drain(10);
    JSON_DECREF(heard)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test_own_feed(void)
{
    int result = 0;
    expect_make_master("a feed of the master itself", NULL);
    json_t *heard = json_array();
    json_t *master = make_master();
    json_t *feed = open_feed(master, "rtOWN", heard);
    drain(40);
    result += check_nothing_else("before a new record", heard);
    result += append(master, "A", 0, 2);
    drain(40);
    result += check_heard("after a new record", heard, "A", "3");
    result += check_nothing_else("after a new record", heard);

    tranger2_close_rt_disk(master, feed);
    tranger2_shutdown(master);
    drain(10);
    JSON_DECREF(heard)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test_fed_before_watched(void)
{
    int result = 0;
    expect_make_master("fed before it is watched", NULL);
    json_t *heard = json_array();
    json_t *master = make_master();
    json_t *follower = startup(FALSE);
    if(!tranger2_open_topic(follower, TOPIC_NAME, TRUE)) {
        result += -1;
    }
    result += append(master, "A", 0, 2);
    result += append(master, "B", 1, 0);
    result += append(master, "NEW", 0, 0);

    turns_before_watch = 10;
    json_t *feed = open_feed(follower, "rtRACE", heard);
    result += check_int("turns not run", turns_before_watch, 0);
    result += check_nothing_else("before the feed is given to its owner", heard);
    result += append(master, "A", 0, 3);
    drain_ms(100);
    result += check_heard("fed before watched", heard, "A", "3 4");
    result += check_heard("fed before watched", heard, "B", "3");
    result += check_heard("fed before watched", heard, "NEW", "1");
    result += check_nothing_else("fed before watched", heard);

    result += append(master, "A", 0, 4);
    result += append(master, "NEW", 0, 1);
    drain(40);
    result += check_heard("after", heard, "A", "5");
    result += check_heard("after", heard, "NEW", "2");
    result += check_nothing_else("after", heard);

    /*
     *  And closed at once, with the reading of what was there to come
     */
    result += append(master, "C", 0, 2);
    turns_before_watch = 10;
    json_t *feed2 = open_feed(follower, "rtRACE2", heard);
    tranger2_close_rt_disk(follower, feed2);
    drain_ms(100);
    result += check_heard("closed at once", heard, "C", "3");
    result += check_nothing_else("closed at once", heard);

    tranger2_close_rt_disk(follower, feed);
    tranger2_shutdown(follower);
    drain(10);
    tranger2_shutdown(master);
    drain(10);
    JSON_DECREF(heard)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  The files of a key take the time of now (time_shift)
 ***************************************************************************/
PRIVATE int touch_key(const char *key, const char *day)
{
    char path[PATH_MAX];
    char name[64];
    snprintf(name, sizeof(name), "%s.md2", day);
    build_path(path, sizeof(path), getenv("HOME"), "tests_yuneta", DATABASE, TOPIC_NAME, "keys", key, name, NULL);
    struct timespec times[2] = {{.tv_sec = time(NULL)}, {.tv_sec = time(NULL)}};
    return utimensat(AT_FDCWD, path, times, 0);
}

PRIVATE int do_test_closed_not_read(void)
{
    int result = 0;
    expect_make_master("closed with records not read", NULL);
    json_t *heard = json_array();
    json_t *master = make_master();
    json_t *follower = startup(FALSE);
    json_t *feed = open_feed(follower, "rtSTALLED", heard);
    time_t t0 = time(NULL);
    drain(40);
    result += append(master, "D", 0, 2);
    drain(40);
    time_shift = 10;
    for(int i = 3; i < 5; i++) {        // the feed is given all, and it reads it
        result += append(master, "D", 0, i);
        result += touch_key("D", "2000-01-01");
        drain(40);
    }
    result += check_heard("fed", heard, "D", "3 4 5");

    /*
     *  Nothing runs in the follower for two minutes
     */
    result += append(master, "A", 0, 2);
    result += touch_key("A", "2000-01-01");
    time_shift = 130;
    tranger2_close_rt_disk(follower, feed);
    json_int_t read_at = json_integer_value(
        json_object_get(tranger2_topic(follower, TOPIC_NAME), "cache_read_at")
    );
    if(read_at < (json_int_t)t0 + 8 || read_at > (json_int_t)t0 + 12) {
        printf("%sERROR%s --> read up to %lld seconds after the open, expected 9 or 10\n",
            On_Red BWhite, Color_Off, (long long)(read_at - (json_int_t)t0));
        result += -1;
    }

    feed = open_feed(follower, "rtSTALLED", heard);
    drain(40);
    result += check_heard("the next feed", heard, "A", "3");
    result += check_nothing_else("the next feed", heard);

    /*
     *  With all read, the next feed asks for the last minute
     */
    tranger2_close_rt_disk(follower, feed);
    read_at = json_integer_value(
        json_object_get(tranger2_topic(follower, TOPIC_NAME), "cache_read_at")
    );
    if(read_at < (json_int_t)t0 + 70) {
        printf("%sERROR%s --> all read, up to %lld seconds after the open, expected 70 or more\n",
            On_Red BWhite, Color_Off, (long long)(read_at - (json_int_t)t0));
        result += -1;
    }
    time_shift = 0;

    tranger2_shutdown(follower);
    drain(10);
    tranger2_shutdown(master);
    drain(10);
    JSON_DECREF(heard)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test_other_master(BOOL feed_first)
{
    int result = 0;
    expect_make_master(
        feed_first? "another master wrote, the feed first" : "another master wrote, the new master first",
        NULL
    );
    json_t *heard = json_array();
    json_t *master = make_master();
    json_t *follower = startup(FALSE);
    if(!tranger2_open_topic(follower, TOPIC_NAME, TRUE)) {
        result += -1;
    }
    result += append(master, "A", 0, 2);
    result += append(master, "B", 1, 0);
    result += append(master, "B", 2, 0);
    result += append(master, "NEW", 0, 0);
    tranger2_shutdown(master);
    drain(10);

    json_t *feed = NULL;
    if(feed_first) {
        feed = open_feed(follower, "rtOTHER", heard);
        drain(10);
    }
    master = startup(TRUE);
    if(!tranger2_open_topic(master, TOPIC_NAME, TRUE)) {
        result += -1;
    }
    result += append(master, "A", 0, 3);
    if(!feed_first) {
        feed = open_feed(follower, "rtOTHER", heard);
    }
    drain(40);
    result += check_heard("another master wrote", heard, "A", "3 4");
    result += check_heard("another master wrote", heard, "B", "3 4");
    result += check_heard("another master wrote", heard, "NEW", "1");
    result += check_nothing_else("another master wrote", heard);
    result += check_int("rows of the topic in the follower",
        (int)tranger2_topic_size(follower, TOPIC_NAME), (int)tranger2_topic_size(master, TOPIC_NAME));

    tranger2_close_rt_disk(follower, feed);
    tranger2_shutdown(follower);
    drain(10);
    tranger2_shutdown(master);
    drain(10);
    JSON_DECREF(heard)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test_left_mark(void)
{
    int result = 0;
    expect_make_master("the mark of a follower that died", NULL);
    json_t *master = make_master();
    tranger2_shutdown(master);
    drain(10);

    char path[PATH_MAX];
    build_path(path, sizeof(path), getenv("HOME"), "tests_yuneta", DATABASE, TOPIC_NAME, "disks", ".since.rtDEAD", NULL);
    result += mkdir(path, 02770);
    for(int i = 0; i < 2; i++) {
        time_shift = i * 100;
        master = startup(TRUE);
        if(!tranger2_open_topic(master, TOPIC_NAME, TRUE)) {
            result += -1;
        }
        result += check_int(i? "marks, later" : "marks, of now", entries_of_disks(), i? 0 : 1);
        tranger2_shutdown(master);
        drain(10);
    }
    time_shift = 0;
    result += test_json(NULL);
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

    gbmem_setup(16*1024*1024, 512*1024*1024);   // do_test_too_many_files() keeps the cache of its keys

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    int result = do_test_written();
    result += do_test_many_files();
    result += do_test_too_many_files();
    result += do_test_second_feed();
    result += do_test_deleted(TRUE);
    result += do_test_deleted(FALSE);
    result += do_test_closed_before_fed();
    result += do_test_own_feed();
    result += do_test_fed_before_watched();
    result += do_test_closed_not_read();
    result += do_test_other_master(FALSE);
    result += do_test_other_master(TRUE);
    result += do_test_left_mark();

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);

    char path_database[PATH_MAX];
    build_path(path_database, sizeof(path_database), getenv("HOME"), "tests_yuneta", DATABASE, NULL);
    rmrdir(path_database);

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
