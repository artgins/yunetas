/****************************************************************************
 *          test_rt_disk_feed_at_open.c
 *
 *  The directory of an rt_disk feed that comes, or goes, WHILE the master
 *  opens the topic.
 *
 *  A follower makes disks/<rt_id>/ and the master, that watches disks/,
 *  opens a feed for it. When it opens the topic, the master also lists the
 *  directories that are there already. Up to 7.44.5 it listed them first and
 *  set its watch after: the directory made between the two was in neither,
 *  and that follower heard nothing of the topic until it was started again,
 *  with no log in any of the two. It is what happens when a node starts all
 *  its yunos at once: the replicas of the users and roles of a node can start
 *  in the same millisecond as their master. The only trace was an ERROR at
 *  the NEXT start of the follower (*"tranger2_close_rt_mem(): mem NULL"*),
 *  when the master closed the feed it never had.
 *
 *  The moments are exact, with no race: a log handler of the test makes and
 *  removes the directories when it sees the log of that moment.
 *
 *      - do_test_made_while_listed: a feed left has a purge signal in it, and
 *        its removal is logged in the middle of the list. The directory made
 *        there is fed: the master has one feed for it, and the next record
 *        arrives to it.
 *      - do_test_between_watch_and_list: at the log of the watch of disks/ a
 *        directory is made (the list feeds it, and its event, heard later,
 *        does not open a second feed) and another is removed (its event finds
 *        no feed: that is said, and it is no error).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP "test_rt_disk_feed_at_open"

#define DATABASE    "tr_rt_disk_feed_at_open"
#define TOPIC_NAME  "topic_rt_disk_feed_at_open"
#define SEED_KEY    "0000000000000000000"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;

PRIVATE const char *moment = NULL;      // text of the log that tells the moment, NULL: none is waited
PRIVATE char dir_to_make[PATH_MAX];     // made at the moment, if not empty
PRIVATE char dir_to_remove[PATH_MAX];   // removed at the moment, if not empty
PRIVATE int moments = 0;                // moments seen

/***************************************************************
 *  A log handler: acts at the moment, once, and logs nothing
 ***************************************************************/
PRIVATE int act_at_the_moment(void *v, int priority, const char *bf, size_t len)
{
    if(!moment || !strstr(bf, moment)) {
        return 0;
    }
    moment = NULL;
    moments++;
    if(!empty_string(dir_to_make) && mkdir(dir_to_make, 02770) < 0) {
        printf("%sERROR%s --> mkdir(%s): %s\n", On_Red BWhite, Color_Off, dir_to_make, strerror(errno));
        moments = -1000;
    }
    if(!empty_string(dir_to_remove) && rmdir(dir_to_remove) < 0) {
        printf("%sERROR%s --> rmdir(%s): %s\n", On_Red BWhite, Color_Off, dir_to_remove, strerror(errno));
        moments = -1000;
    }
    return 0;
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE void path_of_disks(char *bf, size_t bfsize, const char *rt_id, const char *name)
{
    if(name) {
        build_path(bf, bfsize,
            getenv("HOME"), "tests_yuneta", DATABASE, TOPIC_NAME, "disks", rt_id, name, NULL);
    } else {
        build_path(bf, bfsize,
            getenv("HOME"), "tests_yuneta", DATABASE, TOPIC_NAME, "disks", rt_id, NULL);
    }
}

PRIVATE json_t *startup_master(void)
{
    char path_root[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);

    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i, s:s, s:i, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y",
        "xpermission" , 02770,
        "rpermission", 0600
    );
    return tranger2_startup(0, jn_tranger, yev_loop);
}

PRIVATE int append_one(json_t *tranger, uint64_t t)
{
    json_t *jn_record = json_pack("{s:I, s:I, s:s}",
        "id", (json_int_t)0,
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

PRIVATE int feeds_of(json_t *tranger, const char *rt_id)
{
    int n = 0;
    int idx; json_t *list;
    json_array_foreach(json_object_get(tranger2_topic(tranger, TOPIC_NAME), "lists"), idx, list) {
        if(strcmp(json_string_value(json_object_get(list, "id")), rt_id) == 0) {
            n++;
        }
    }
    return n;
}

PRIVATE int check_int(const char *what, int got, int expected)
{
    if(got != expected) {
        printf("%sERROR%s --> %s: %d, expected %d\n", On_Red BWhite, Color_Off, what, got, expected);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A store with one record, and nobody in it
 ***************************************************************************/
PRIVATE int make_store(const char *test)
{
    int result = 0;
    char path_database[PATH_MAX];
    build_path(path_database, sizeof(path_database), getenv("HOME"), "tests_yuneta", DATABASE, NULL);
    rmrdir(path_database);

    set_expected_results(
        test,
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_master();
    if(!tm || !tranger2_create_topic(
        tm, TOPIC_NAME, "id", "tm",
        json_pack("{s:i, s:s, s:i, s:i}",
            "on_critical_error", 4,
            "filename_mask", "%Y-%m-%d",
            "xpermission" , 02700,
            "rpermission", 0600
        ),
        sf_int_key,
        json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
        0)) {
        tranger2_shutdown(tm);
        return -1;
    }
    if(append_one(tm, BASE_T)<0) {
        result += -1;
    }
    drain(10);
    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  The directory of the feed `rt_id` gets the next record of the master
 ***************************************************************************/
PRIVATE int check_fed(json_t *tm, const char *rt_id, uint64_t t)
{
    int result = check_int(rt_id, feeds_of(tm, rt_id), 1);
    char path_key[PATH_MAX];
    path_of_disks(path_key, sizeof(path_key), rt_id, SEED_KEY);
    result += check_int("the key in the feed before the record", is_directory(path_key), FALSE);
    if(append_one(tm, t)<0) {
        result += -1;
    }
    result += check_int("the key in the feed after the record", is_directory(path_key), TRUE);
    return result;
}

/***************************************************************************
 *  Made in the middle of the list of the directories that are there
 ***************************************************************************/
PRIVATE int do_test_made_while_listed(void)
{
    int result = make_store("made while listed: setup");

    char path[PATH_MAX];
    path_of_disks(path, sizeof(path), "rtOLD", NULL);
    result += check_int("mkdir of the feed left", mkdir(path, 02770), 0);
    path_of_disks(path, sizeof(path), "rtOLD", ".p." SEED_KEY);
    result += check_int("mkdir of its purge signal", mkdir(path, 02770), 0);

    set_expected_results(
        "made while listed: fed",
        json_pack("[{s:s}]",
            "msg", "A purge signal left by the master was removed: the feed hears it now"
        ),
        NULL, NULL, 1
    );
    path_of_disks(dir_to_make, sizeof(dir_to_make), "rtNEW", NULL);
    dir_to_remove[0] = 0;
    moments = 0;
    moment = "A purge signal left by the master was removed";

    json_t *tm = startup_master();
    if(!tm || !tranger2_open_topic(tm, TOPIC_NAME, TRUE)) {
        moment = NULL;
        tranger2_shutdown(tm);
        return -1;
    }
    result += check_int("moments", moments, 1);
    drain(20);

    result += check_int("rtOLD", feeds_of(tm, "rtOLD"), 1);
    result += check_fed(tm, "rtNEW", BASE_T + 1);

    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  One made and another removed, after the watch and before the list
 ***************************************************************************/
PRIVATE int do_test_between_watch_and_list(void)
{
    int result = make_store("between watch and list: setup");

    path_of_disks(dir_to_make, sizeof(dir_to_make), "rtNEW", NULL);
    path_of_disks(dir_to_remove, sizeof(dir_to_remove), "rtGONE", NULL);
    result += check_int("mkdir of the feed to remove", mkdir(dir_to_remove, 02770), 0);

    set_expected_results(
        "between watch and list: one feed, and none for the one that went",
        json_pack("[{s:s, s:s}]",
            "msg", "rt_disk directory gone, and it had no feed",
            "rt_id", "rtGONE"
        ),
        NULL, NULL, 1
    );
    moments = 0;
    moment = "\"add watch\"";
    gobj_set_global_trace("fs", TRUE);

    json_t *tm = startup_master();
    if(!tm || !tranger2_open_topic(tm, TOPIC_NAME, TRUE)) {
        moment = NULL;
        gobj_set_global_trace("fs", FALSE);
        tranger2_shutdown(tm);
        return -1;
    }
    gobj_set_global_trace("fs", FALSE);
    result += check_int("moments", moments, 1);
    drain(20);

    result += check_int("rtGONE", feeds_of(tm, "rtGONE"), 0);
    result += check_fed(tm, "rtNEW", BASE_T + 1);

    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);

    char path_database[PATH_MAX];
    build_path(path_database, sizeof(path_database), getenv("HOME"), "tests_yuneta", DATABASE, NULL);
    rmrdir(path_database);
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

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);
    gobj_log_register_handler("moment", 0, act_at_the_moment, 0);
    gobj_log_add_handler("moment", "moment", LOG_OPT_ALL, 0);

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    int result = do_test_made_while_listed();
    result += do_test_between_watch_and_list();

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
