/****************************************************************************
 *          test_sync.c
 *
 *  tranger2_sync(): a master asks the kernel to write to the disk what the
 *  store wrote.
 *
 *      1. a master with nothing appended since its last sync does nothing
 *         (0). After an append it syncs (1), and then it has nothing to
 *         sync again (0).
 *      2. a replica never syncs (0): it writes nothing.
 *      3. a stopped master does not sync (0).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_sync"
#define DATABASE    "tr_sync"
#define TOPIC_NAME  "topic_sync"
#define DAY1        946684800   // 2000-01-01

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE json_t *startup(BOOL master)
{
    return tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), 0);
}

PRIVATE int append(json_t *tranger, int v)
{
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, (uint64_t)(DAY1 + v), 0, &md,
        json_pack("{s:s, s:I, s:i}", "id", "A", "tm", (json_int_t)(DAY1 + v), "v", v)
    );
}

PRIVATE int expect_int(const char *what, long found, long expected)
{
    if(found != expected) {
        printf("%sERROR%s --> %s: %ld, expected %ld\n",
            On_Red BWhite, Color_Off, what, found, expected);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    set_expected_results("setup", NULL, NULL, NULL, 0);
    json_t *tranger = startup(TRUE);
    if(!tranger || !tranger2_create_topic(
            tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key,
            json_pack("{s:s, s:I, s:I}", "id", "", "tm", (json_int_t)0, "v", (json_int_t)0),
            0)) {
        printf("%sERROR%s --> cannot create the store\n", On_Red BWhite, Color_Off);
        return -1;
    }
    discard_expected_results();

    set_expected_results("1. a master syncs what it appended, once", NULL, NULL, NULL, 1);
    tranger2_sync(tranger);     // whatever this process wrote before
    result += expect_int("1. nothing appended", tranger2_sync(tranger), 0);
    result += expect_int("1. the append", append(tranger, 1), 0);
    result += expect_int("1. after an append", tranger2_sync(tranger), 1);
    result += expect_int("1. synced already", tranger2_sync(tranger), 0);
    result += test_json(NULL);

    set_expected_results("2. a replica does not sync", NULL, NULL, NULL, 1);
    json_t *replica = startup(FALSE);
    result += expect_int("2. the append", append(tranger, 2), 0);
    result += expect_int("2. the replica", tranger2_sync(replica), 0);
    tranger2_shutdown(replica);
    result += test_json(NULL);

    set_expected_results("3. a stopped master does not sync", NULL, NULL, NULL, 1);
    tranger2_stop(tranger);
    result += expect_int("3. the stopped master", tranger2_sync(tranger), 0);
    tranger2_shutdown(tranger);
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

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    int result = do_test();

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
    } else {
        printf("<-- %sTEST OK%s: %s\n", On_Green BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}
