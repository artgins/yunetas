/****************************************************************************
 *          test_rt_disk_id_in_use.c
 *
 *  The id of an rt_disk feed names a directory of the store,
 *  `<topic>/disks/<id>/`, and the store is shared by every process that
 *  follows it. The open of a feed deletes that directory and makes it
 *  again. Up to 7.33.0 it did so whoever had it: a second follower that
 *  opened a feed with the id of a LIVE feed of another process took its
 *  directory (and its close removed it), and the first feed heard nothing
 *  more, with no log. The id may come from a peer (open-rt of a C_TRANGER
 *  that is a replica).
 *
 *  Now the owner of a feed holds a lock on its directory, and a directory
 *  is deleted only under its lock:
 *
 *      - two trangers of ONE process that follow the store: the second one
 *        that asks for the id of the first one's feed is refused with a
 *        WARNING, and the first feed goes on hearing the master;
 *      - ANOTHER process (a child forked before anything is started) asks
 *        for the same id: refused, the feed goes on;
 *      - the other way round: this process asks for the id of a feed the
 *        child holds. Refused while the child lives; once the child is dead
 *        (it ends without closing anything) its directory is taken, as the
 *        one a crashed process left was always taken;
 *      - a directory with no lock and something in it (what a dead process
 *        left, or a process older than the lock): deleted, made again,
 *        and the feed hears the master;
 *      - a feed closed gives its id back;
 *      - a directory left, and a master that goes on making the directory
 *        of a key in it at each append (a third process here): the feed
 *        opens each time. The directory left is renamed away and then
 *        removed. Up to 7.34.57 it was removed where it was: the removal
 *        failed with "Directory not empty", and the feed was not opened (a
 *        replica of a treedb stayed as it was until its next start).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP "test_rt_disk_id_in_use"

#define DATABASE    "tr_rt_disk_id_in_use"
#define TOPIC_NAME  "topic_rt_disk_id_in_use"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000

#define FEED_B      "feed_of_b"     // the feed that must go on hearing
#define FEED_CHILD  "feed_of_child" // the feed the other process holds
#define FEED_STALE  "feed_left"     // a directory nobody holds
#define FEED_BUSY   "feed_busy"     // a directory nobody holds, and a master writes in it
#define BUSY_KEYS   200
#define BUSY_OPENS  20

#define IN_USE_MSG  "rt disk id already in use by another follower of the store, refused"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE int records_b = 0;
PRIVATE int records_other = 0;

PRIVATE int record_callback_b(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    records_b++;
    JSON_DECREF(record)
    return 0;
}

PRIVATE int record_callback_other(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    records_other++;
    JSON_DECREF(record)
    return 0;
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE json_t *startup_tranger(BOOL master)
{
    char path_root[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);

    json_t *jn_tranger = json_pack("{s:s, s:s, s:b, s:i, s:s, s:i, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", master?1:0,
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

PRIVATE int check_int(const char *what, long long got, long long expected)
{
    if(got != expected) {
        printf("%sERROR%s --> %s: got %lld, expected %lld\n",
            On_Red BWhite, Color_Off, what, got, expected);
        return -1;
    }
    printf("ok   %s (%lld)\n", what, got);
    return 0;
}

/***************************************************************************
 *  The other process: a follower of the same store. It asks for the id of
 *  the parent's feed and says what it got; if it got it, it closes it, as
 *  a peer's close-rt would (the close removes the directory). Then it
 *  opens a feed of its own and says so, and waits to be told to end. It
 *  ends without closing anything, as a process that dies.
 *
 *  Its answers, one byte each: '0' refused, '1' opened.
 ***************************************************************************/
PRIVATE void run_other_process(int fd_go, int fd_answer)
{
    char go;
    if(read(fd_go, &go, 1) != 1) {
        _exit(2);
    }

    gobj_start_up(0, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    json_t *tf = startup_tranger(FALSE);
    if(!tf || !tranger2_open_topic(tf, TOPIC_NAME, TRUE)) {
        _exit(3);
    }

    json_t *rt = tranger2_open_rt_disk(
        tf, TOPIC_NAME, "", NULL, record_callback_other, FEED_B, "other", NULL
    );
    char answer = rt? '1' : '0';
    if(rt) {
        drain(10);
        tranger2_close_rt_disk(tf, rt);
        drain(10);
    }
    if(write(fd_answer, &answer, 1) != 1) {
        _exit(4);
    }

    rt = tranger2_open_rt_disk(
        tf, TOPIC_NAME, "", NULL, record_callback_other, FEED_CHILD, "other", NULL
    );
    answer = rt? '1' : '0';
    if(write(fd_answer, &answer, 1) != 1) {
        _exit(4);
    }

    if(read(fd_go, &go, 1) != 1) {
        _exit(2);
    }
    _exit(0);
}

/***************************************************************************
 *  The directories renamed away that are still in disks/
 ***************************************************************************/
PRIVATE int count_closing(const char *path_disks)
{
    int count = 0;
    DIR *dir = opendir(path_disks);
    if(!dir) {
        return -1;
    }
    struct dirent *entry;
    while((entry = readdir(dir)) != NULL) {
        if(strncmp(entry->d_name, ".closing.", 9) == 0) {
            count++;
        }
    }
    closedir(dir);
    return count;
}

/***************************************************************************
 *  A busy master, as the feed sees it: the directory of a key, made again
 *  at each append. It works from its first byte until it is killed.
 ***************************************************************************/
PRIVATE void run_busy_master(int fd_go)
{
    char go;
    if(read(fd_go, &go, 1) != 1) {
        _exit(0);
    }
    char path_busy[PATH_MAX];
    snprintf(path_busy, sizeof(path_busy), "%s/tests_yuneta/%s/%s/disks/%s",
        getenv("HOME"), DATABASE, TOPIC_NAME, FEED_BUSY
    );
    for(int i = 0; ; i = (i + 1) % BUSY_KEYS) {
        char path_key[PATH_MAX + 32];
        snprintf(path_key, sizeof(path_key), "%s/k%03d", path_busy, i);
        mkdir(path_key, 02770);     // it fails while the feed has no directory
    }
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(int fd_go, int fd_answer, pid_t other_pid, int fd_busy, pid_t busy_pid)
{
    int result = 0;
    char path_database[PATH_MAX];
    build_path(path_database, sizeof(path_database), getenv("HOME"), "tests_yuneta", DATABASE, NULL);
    rmrdir(path_database);

    /*-------------------------------------------------*
     *      The master, and follower B with its feed
     *-------------------------------------------------*/
    set_expected_results(
        "id in use: setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tm = startup_tranger(TRUE);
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
    result += append_one(tm, BASE_T);

    json_t *tb = startup_tranger(FALSE);
    json_t *ta = startup_tranger(FALSE);
    if(!tb || !ta || !tranger2_open_topic(tb, TOPIC_NAME, TRUE) ||
            !tranger2_open_topic(ta, TOPIC_NAME, TRUE)) {
        tranger2_shutdown(ta);
        tranger2_shutdown(tb);
        tranger2_shutdown(tm);
        return -1;
    }
    json_t *rt_b = tranger2_open_rt_disk(
        tb, TOPIC_NAME, "", NULL, record_callback_b, FEED_B, "B", NULL
    );
    if(!rt_b) {
        tranger2_shutdown(ta);
        tranger2_shutdown(tb);
        tranger2_shutdown(tm);
        return -1;
    }
    drain(10);
    result += append_one(tm, BASE_T + 1);
    drain(30);
    result += check_int("the feed of B hears the master", records_b, 1);
    result += test_json(NULL);

    /*-------------------------------------------------*
     *      Another tranger of this process asks for B's id
     *-------------------------------------------------*/
    set_expected_results(
        "id in use: another tranger of the process is refused",
        json_pack("[{s:s}]",
            "msg", IN_USE_MSG
        ),
        NULL, NULL, 1
    );
    json_t *rt_a = tranger2_open_rt_disk(
        ta, TOPIC_NAME, "", NULL, record_callback_other, FEED_B, "A", NULL
    );
    result += check_int("the id of a live feed of another tranger is refused", rt_a? 1 : 0, 0);
    if(rt_a) {
        /*  What a peer's close-rt does next: the directory goes  */
        drain(10);
        tranger2_close_rt_disk(ta, rt_a);
    }
    drain(10);
    result += append_one(tm, BASE_T + 2);
    drain(30);
    result += check_int("the feed of B still hears the master", records_b, 2);
    result += test_json(NULL);

    /*-------------------------------------------------*
     *      Another PROCESS asks for B's id
     *-------------------------------------------------*/
    set_expected_results("id in use: another process is refused", NULL, NULL, NULL, 1);
    char answer = '?';
    if(write(fd_go, "g", 1) != 1 || read(fd_answer, &answer, 1) != 1) {
        printf("%sERROR%s --> the other process does not answer\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += check_int("the id of a live feed of another process is refused", answer, '0');
    drain(10);
    result += append_one(tm, BASE_T + 3);
    drain(30);
    result += check_int("the feed of B hears the master after the other process", records_b, 3);
    result += test_json(NULL);

    /*-------------------------------------------------*
     *      The feed the other process holds
     *-------------------------------------------------*/
    set_expected_results(
        "id in use: the feed of a live process is not taken",
        json_pack("[{s:s}]",
            "msg", IN_USE_MSG
        ),
        NULL, NULL, 1
    );
    answer = '?';
    if(read(fd_answer, &answer, 1) != 1) {
        printf("%sERROR%s --> the other process does not answer\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += check_int("the other process opens a feed of its own", answer, '1');
    rt_a = tranger2_open_rt_disk(
        ta, TOPIC_NAME, "", NULL, record_callback_other, FEED_CHILD, "A", NULL
    );
    result += check_int("the id of the feed of a live process is refused", rt_a? 1 : 0, 0);
    if(rt_a) {
        tranger2_close_rt_disk(ta, rt_a);
    }
    drain(10);
    result += test_json(NULL);

    set_expected_results("id in use: the feed of a dead process is taken", NULL, NULL, NULL, 1);
    int status = 0;
    if(write(fd_go, "g", 1) != 1 || waitpid(other_pid, &status, 0) != other_pid) {
        printf("%sERROR%s --> the other process does not end\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += check_int("the other process ended as told",
        WIFEXITED(status)? WEXITSTATUS(status) : -1, 0);
    rt_a = tranger2_open_rt_disk(
        ta, TOPIC_NAME, "", NULL, record_callback_other, FEED_CHILD, "A", NULL
    );
    result += check_int("the directory a dead process left is taken", rt_a? 1 : 0, 1);
    drain(10);
    /*
     *  Tranger A had no feed until now: its first one brings the key level
     *  with the master when it opens, the 3 records appended since A opened
     *  the topic. Up to 7.44.5 they came with the next record of the key
     */
    result += check_int("its new feed brings what it had missed", records_other, 3);
    records_other = 0;
    result += append_one(tm, BASE_T + 4);
    drain(30);
    result += check_int("its new feed hears the master", records_other, 1);
    result += check_int("the feed of B hears it too", records_b, 4);
    if(rt_a) {
        tranger2_close_rt_disk(ta, rt_a);
    }
    drain(10);
    result += test_json(NULL);

    /*-------------------------------------------------*
     *      A directory nobody holds, with something in it
     *-------------------------------------------------*/
    set_expected_results("id in use: a directory with no lock is made again", NULL, NULL, NULL, 1);
    char path_left[PATH_MAX];
    char path_left_key[PATH_MAX];
    build_path(path_left, sizeof(path_left), path_database, TOPIC_NAME, "disks", FEED_STALE, NULL);
    build_path(path_left_key, sizeof(path_left_key), path_left, "left_key", NULL);
    if(mkdir(path_left, 02770) < 0 || mkdir(path_left_key, 02770) < 0) {
        printf("%sERROR%s --> cannot make the directory left: %s\n",
            On_Red BWhite, Color_Off, strerror(errno));
        result += -1;
    }
    drain(10);
    rt_a = tranger2_open_rt_disk(
        ta, TOPIC_NAME, "", NULL, record_callback_other, FEED_STALE, "A", NULL
    );
    result += check_int("a directory with no lock is taken", rt_a? 1 : 0, 1);
    result += check_int("what was left in it is gone", is_directory(path_left_key)? 1 : 0, 0);
    result += check_int("the directory is there again", is_directory(path_left)? 1 : 0, 1);
    drain(10);
    records_other = 0;
    result += append_one(tm, BASE_T + 5);
    drain(30);
    result += check_int("its feed hears the master", records_other, 1);
    if(rt_a) {
        tranger2_close_rt_disk(ta, rt_a);
    }
    drain(10);
    result += check_int("its close removes its directory", is_directory(path_left)? 1 : 0, 0);
    result += test_json(NULL);

    /*-------------------------------------------------*
     *      A feed closed gives its id back
     *-------------------------------------------------*/
    set_expected_results("id in use: a closed feed gives its id back", NULL, NULL, NULL, 1);
    tranger2_close_rt_disk(tb, rt_b);
    drain(10);
    rt_a = tranger2_open_rt_disk(
        ta, TOPIC_NAME, "", NULL, record_callback_other, FEED_B, "A", NULL
    );
    result += check_int("the id of a closed feed is free", rt_a? 1 : 0, 1);
    drain(10);
    records_other = 0;
    result += append_one(tm, BASE_T + 6);
    drain(30);
    result += check_int("the new feed hears the master", records_other, 1);
    if(rt_a) {
        tranger2_close_rt_disk(ta, rt_a);
    }
    drain(10);
    result += test_json(NULL);

    set_expected_results("id in use: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tb);
    tranger2_shutdown(tm);
    drain(10);
    result += test_json(NULL);

    /*-------------------------------------------------*
     *      A directory left that a master writes in
     *-------------------------------------------------*/
    set_expected_results("id in use: a directory left with a busy master", NULL, NULL, NULL, 1);
    char path_busy[PATH_MAX];
    build_path(path_busy, sizeof(path_busy), path_database, TOPIC_NAME, "disks", FEED_BUSY, NULL);
    if(write(fd_busy, "g", 1) != 1) {
        printf("%sERROR%s --> the busy master does not start\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    int opened = 0;
    for(int i = 0; i < BUSY_OPENS; i++) {
        mkdir(path_busy, 02770);    // what a dead follower left
        usleep(5000);               // the master fills it
        rt_a = tranger2_open_rt_disk(
            ta, TOPIC_NAME, "", NULL, record_callback_other, FEED_BUSY, "A", NULL
        );
        if(rt_a) {
            opened++;
            tranger2_close_rt_disk(ta, rt_a);
        }
        drain(10);
    }
    kill(busy_pid, SIGKILL);
    waitpid(busy_pid, &status, 0);
    result += check_int("the feed opens each time", opened, BUSY_OPENS);
    char path_disks[PATH_MAX];
    build_path(path_disks, sizeof(path_disks), path_database, TOPIC_NAME, "disks", NULL);
    result += check_int("nothing renamed away stays", count_closing(path_disks), 0);
    tranger2_shutdown(ta);
    drain(10);
    result += test_json(NULL);

    rmrdir(path_database);
    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    /*
     *  The other process, before anything is started here: it starts its
     *  own gobj, loop and tranger when it is told to go
     */
    int go[2];
    int answer[2];
    int busy[2];
    if(pipe(go) < 0 || pipe(answer) < 0 || pipe(busy) < 0) {
        printf("%s: FAIL pipe(): %s\n", APP, strerror(errno));
        return -1;
    }
    pid_t other_pid = fork();
    if(other_pid < 0) {
        printf("%s: FAIL fork(): %s\n", APP, strerror(errno));
        return -1;
    }
    if(other_pid == 0) {
        close(go[1]);
        close(answer[0]);
        run_other_process(go[0], answer[1]);
        _exit(0);
    }
    pid_t busy_pid = fork();
    if(busy_pid < 0) {
        printf("%s: FAIL fork(): %s\n", APP, strerror(errno));
        return -1;
    }
    if(busy_pid == 0) {
        close(busy[1]);
        close(go[1]);
        close(answer[0]);
        close(answer[1]);
        run_busy_master(busy[0]);
        _exit(0);
    }
    close(go[0]);
    close(answer[1]);
    close(busy[0]);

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

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    int result = do_test(go[1], answer[0], other_pid, busy[1], busy_pid);

    close(go[1]);       // a process still waiting ends: its read answers 0
    close(answer[0]);
    close(busy[1]);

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
