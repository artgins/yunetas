/****************************************************************************
 *          test_rt_mem_callback_changes_lists.c
 *
 *  The realtime lists of a topic (tranger2_open_rt_mem) are changed by the
 *  callback of one of them, in the middle of an append: of one record, and
 *  of three in one call, at the first (written alone) and at the second
 *  (written with the third, before any list is fed):
 *
 *      - a list closes itself: the lists after it get the record. Up to
 *        7.44.5 the next one missed it (the array moved under the loop);
 *      - a list closes the next one: that one gets nothing, the others do;
 *      - a list opens another one: the new one gets no record that was
 *        written before the open (it is history for it), and gets the next
 *        append whole;
 *      - a list closes the topic: the lists after it get nothing, and the
 *        append ends with no access to what was freed.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_rt_mem_callback_changes_lists"
#define DATABASE    "tr_rt_mem_callback_changes_lists"
#define TOPIC_NAME  "topic_changes_lists"
#define KEY         "key1"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000
#define N_LISTS     4           // the last one is opened by a callback
#define N_BATCH     3

/***************************************************************
 *              Data
 ***************************************************************/
typedef enum {
    DO_NOTHING = 0,
    CLOSE_ITSELF,
    CLOSE_THE_NEXT,
    OPEN_ANOTHER,
    CLOSE_THE_TOPIC
} what_t;

PRIVATE yev_loop_h yev_loop;
PRIVATE json_t *lists[N_LISTS];
PRIVATE int got[N_LISTS];           // records that each list got
PRIVATE what_t what_first_does;     // the list 0, once
PRIVATE int first_does_it_at;       // at this record of the append, from 1
PRIVATE json_int_t next_t = BASE_T;

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int list_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *record  // owned
);

PRIVATE void open_list(json_t *tranger, int i)
{
    char id[16];
    snprintf(id, sizeof(id), "list%d", i);
    lists[i] = tranger2_open_rt_mem(
        tranger, TOPIC_NAME, KEY, NULL, list_callback, id, "", json_pack("{s:i}", "number", i)
    );
}

PRIVATE void close_list(json_t *tranger, int i)
{
    if(lists[i]) {
        json_t *list = lists[i];
        lists[i] = NULL;
        tranger2_close_rt_mem(tranger, list);
    }
}

PRIVATE int list_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *record  // owned
)
{
    int number = (int)json_integer_value(json_object_get(list, "number"));
    got[number]++;
    JSON_DECREF(record)

    if(number == 0 && got[0] == first_does_it_at) {
        what_t what = what_first_does;
        what_first_does = DO_NOTHING;
        switch(what) {
            case CLOSE_ITSELF:
                close_list(tranger, 0);
                break;
            case CLOSE_THE_NEXT:
                close_list(tranger, 1);
                break;
            case OPEN_ANOTHER:
                open_list(tranger, 3);
                break;
            case CLOSE_THE_TOPIC:
                memset(lists, 0, sizeof(lists));    // it closes them
                tranger2_close_topic(tranger, TOPIC_NAME);
                break;
            default:
                break;
        }
    }
    return 0;
}

PRIVATE json_t *new_record(void)
{
    return json_pack("{s:s, s:I, s:s}",
        "id", KEY,
        "tm", next_t++,
        "content", "payload"
    );
}

/*
 *  Append one record, or N_BATCH in one call
 */
PRIVATE void append(json_t *tranger, BOOL batch)
{
    memset(got, 0, sizeof(got));
    md2_record_ex_t md[N_BATCH] = {0};
    if(batch) {
        json_t *jn_records = json_array();
        for(int i = 0; i < N_BATCH; i++) {
            json_array_append_new(jn_records, new_record());
        }
        tranger2_append_records(tranger, TOPIC_NAME, BASE_T, 0, md, jn_records);
    } else {
        tranger2_append_record(tranger, TOPIC_NAME, BASE_T, 0, &md[0], new_record());
    }
}

PRIVATE int check(const char *what, BOOL batch, int list0, int list1, int list2, int list3)
{
    if(got[0] == list0 && got[1] == list1 && got[2] == list2 && got[3] == list3) {
        return 0;
    }
    printf("%sERROR%s --> %s at the record %d, %s: the lists got %d %d %d %d records, expected %d %d %d %d\n",
        On_Red BWhite, Color_Off, what, first_does_it_at, batch? "an append of several":"an append of one",
        got[0], got[1], got[2], got[3], list0, list1, list2, list3);
    return -1;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    char path_root[PATH_MAX], path_database[PATH_MAX];

    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    set_expected_results(
        "setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s, s:i, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d",
        "xpermission" , 02770,
        "rpermission", 0600
    ), 0);
    if(!tranger || !tranger2_create_topic(
        tranger,
        TOPIC_NAME,
        "id",
        "tm",
        0,
        sf_string_key,
        json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
        0
    )) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return -1;
    }
    result += test_json(NULL);

    set_expected_results("a callback changes the lists", NULL, NULL, NULL, 1);
    for(int round = 0; round < 3; round++) {
        BOOL batch = round? TRUE : FALSE;
        int all = batch? N_BATCH : 1;
        int at = first_does_it_at = (round == 2)? 2 : 1;

        open_list(tranger, 0);
        open_list(tranger, 1);
        open_list(tranger, 2);

        what_first_does = CLOSE_ITSELF;
        append(tranger, batch);
        result += check("a list closed itself", batch, at, all, all, 0);
        close_list(tranger, 1);
        close_list(tranger, 2);

        open_list(tranger, 0);
        open_list(tranger, 1);
        open_list(tranger, 2);
        what_first_does = CLOSE_THE_NEXT;
        append(tranger, batch);
        result += check("a list closed the next one", batch, all, at - 1, all, 0);
        close_list(tranger, 2);

        /*
         *  Alone: its callback opens the second list of the topic
         */
        what_first_does = OPEN_ANOTHER;
        append(tranger, batch);
        result += check("the only list opened another", batch, all, 0, 0, (round == 1)? N_BATCH - 1 : 0);
        append(tranger, batch);
        result += check("the append after it", batch, all, 0, 0, all);
        close_list(tranger, 3);

        /*
         *  Alone, and it closes itself
         */
        what_first_does = CLOSE_ITSELF;
        append(tranger, batch);
        result += check("the only list closed itself", batch, at, 0, 0, 0);

        open_list(tranger, 0);
        open_list(tranger, 1);
        open_list(tranger, 2);
        what_first_does = CLOSE_THE_TOPIC;
        append(tranger, batch);
        result += check("a list closed the topic", batch, at, at - 1, at - 1, 0);
        if(!tranger2_topic(tranger, TOPIC_NAME)) {  // opened again
            result += -1;
        }
    }
    result += test_json(NULL);

    set_expected_results("shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    rmrdir(path_database);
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
