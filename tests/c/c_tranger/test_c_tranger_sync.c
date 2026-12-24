/****************************************************************************
 *          test_c_tranger_sync.c
 *
 *  `sync_ms`, and EV_TRANGER_SYNC / EV_TRANGER_SYNCED of C_TRANGER: what the
 *  store writes goes to its disk without blocking the yuno, and who waits
 *  for it hears it.
 *
 *      1. The start with sync_ms: one syncfs(), the only one that blocks.
 *      2. An append and EV_TRANGER_SYNC: files synced by the loop, no
 *         syncfs(), and one EV_TRANGER_SYNCED after the event, with the
 *         generation of the append.
 *      3. EV_TRANGER_SYNC with nothing written: answered too, in another
 *         turn of the loop.
 *      4. Asked twice with an append between them while the first sync is
 *         on: two answers, the last one with the generation of the append.
 *         Asked twice with nothing between them: one.
 *      5. The timer (EV_TIMEOUT_PERIODIC): the files are synced and nobody
 *         is told, because nobody asked.
 *      6. A sync that fails: the answer says -1. An append made while it
 *         was on, that asks too: it hears the -1 with its generation, before
 *         the answer of the sync that follows. Also when the sync that
 *         failed was the one of the timer, for which nobody asked.
 *      7. The stop with an append not synced: one syncfs(), no event.
 *      8. A replica: EV_TRANGER_SYNC is refused.
 *      9. With no sync_ms: no syncfs() at the start nor at the stop. With
 *         somebody who asks, EV_TRANGER_SYNC works all the same.
 *
 *  The C_TRANGER is a service of a C_YUNO, whose loop is run by hand, and
 *  the subscriber is a gobj of the test. Each step waits for the end of its
 *  sync, not for a time: a disk with load can take long for an fsync.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>

#include <yunetas.h>
#include <testing.h>

#define APP         "test_c_tranger_sync"
#define DATABASE    "tr_c_tranger_sync"
#define TOPIC_NAME  "topic_sync"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE int syncfs_calls = 0;
PRIVATE int fsyncs = 0;
PRIVATE BOOL fsync_fails = FALSE;
PRIVATE int not_a_file[2];

PRIVATE int syncs_on = 0;       // 1: the store waits for the end of a sync
PRIVATE tranger2_sync_callback_t store_callback;
PRIVATE void *store_user_data;

PRIVATE int answers = 0;
PRIVATE int last_result = 99;
PRIVATE json_int_t last_gen = 0;
PRIVATE int first_result = 99;
PRIVATE json_int_t first_gen = 0;

/***************************************************************
 *              Prototypes
 ***************************************************************/
int __real_syncfs(int fd);
int __wrap_syncfs(int fd);
int __real_yev_start_event(yev_event_h yev_event);
int __wrap_yev_start_event(yev_event_h yev_event);
int __real_tranger2_start_sync(json_t *tranger, tranger2_sync_callback_t callback, void *user_data);
int __wrap_tranger2_start_sync(json_t *tranger, tranger2_sync_callback_t callback, void *user_data);

int __wrap_syncfs(int fd)
{
    syncfs_calls++;
    return __real_syncfs(fd);
}

int __wrap_yev_start_event(yev_event_h yev_event)
{
    if(yev_get_type(yev_event) == YEV_FSYNC_TYPE) {
        fsyncs++;
        if(fsync_fails) {
            yev_set_fd(yev_event, not_a_file[0]);
        }
    }
    return __real_yev_start_event(yev_event);
}

PRIVATE void sync_ended(json_t *tranger, uint64_t gen, int result, void *user_data)
{
    syncs_on = 0;
    store_callback(tranger, gen, result, store_user_data);  // it can start another one
}

int __wrap_tranger2_start_sync(json_t *tranger, tranger2_sync_callback_t callback, void *user_data)
{
    store_callback = callback;
    store_user_data = user_data;
    int ret = __real_tranger2_start_sync(tranger, sync_ended, user_data);
    if(ret > 0) {
        syncs_on = 1;
    }
    return ret;
}

/***************************************************************
 *              Check helpers
 ***************************************************************/
PRIVATE void check_int(const char *name, json_int_t got, json_int_t expected)
{
    if(got != expected) {
        printf("FAIL %-60s got %lld expected %lld\n",
            name, (long long)got, (long long)expected);
        global_result += -1;
    } else {
        printf("ok   %-60s (%lld)\n", name, (long long)got);
    }
}

/***************************************************************
 *              The subscriber
 ***************************************************************/
GOBJ_DEFINE_GCLASS(C_LISTENER);

PRIVATE int ac_synced(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    answers++;
    last_result = (int)kw_get_int(gobj, kw, "result", 99, KW_REQUIRED);
    last_gen = kw_get_int(gobj, kw, "gen", 0, KW_REQUIRED);
    if(answers == 1) {
        first_result = last_result;
        first_gen = last_gen;
    }
    KW_DECREF(kw)
    return 0;
}

PRIVATE int register_c_listener(void)
{
    static sdata_desc_t attrs_table[] = {
        SDATA_END()
    };
    static const GMETHODS gmt = {0};
    ev_action_t st_idle[] = {
        {EV_TRANGER_SYNCED,     ac_synced,      0},
        {0,0,0}
    };
    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_TRANGER_SYNCED,     0},
        {0, 0}
    };
    return gclass_create(
        C_LISTENER, event_types, states, &gmt, 0, attrs_table, 0, 0, 0, 0, 0
    )? 0 : -1;
}

/***************************************************************
 *              Test helpers
 ***************************************************************/
PRIVATE void append(json_t *tranger, const char *key)
{
    md2_record_ex_t md = {0};
    if(tranger2_append_record(tranger, TOPIC_NAME, BASE_T, 0, &md,
            json_pack("{s:s, s:i}", "id", key, "v", 1)) < 0) {
        check_int("an append", -1, 0);
    }
}

PRIVATE void reset_counters(void)
{
    syncfs_calls = 0;
    fsyncs = 0;
    answers = 0;
    last_result = 99;
    last_gen = 0;
}

PRIVATE void run_loop(int ms)
{
    uint64_t timeout = start_msectimer(ms);
    while(!test_msectimer(timeout)) {
        yev_loop_run_once(yuno_event_loop());
        usleep(1000);
    }
}

/*
 *  Until the store waits for no sync and `n` answers came, ten seconds at
 *  most. And a bit more: no other answer comes
 */
PRIVATE void wait_answers(int n)
{
    uint64_t timeout = start_msectimer(10*1000);
    while((syncs_on || answers < n) && !test_msectimer(timeout)) {
        yev_loop_run_once(yuno_event_loop());
        usleep(1000);
    }
    check_int("   the sync ended", syncs_on, 0);
    run_loop(20);
}

PRIVATE hgobj create_store(
    const char *name,
    const char *path,
    BOOL master,
    json_int_t sync_ms,
    hgobj yuno,
    hgobj subscriber
)
{
    return gobj_create_service(name, C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:I, s:i, s:I}",
            "path", path,
            "database", DATABASE,
            "master", master,
            "sync_ms", sync_ms,
            "on_critical_error", 0,
            "subscriber", (json_int_t)(uintptr_t)subscriber
        ),
        yuno
    );
}

/***************************************************************
 *              Test
 ***************************************************************/
PRIVATE void do_test(hgobj yuno)
{
    char path_root[PATH_MAX];
    char path_database[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    hgobj listener = gobj_create("listener", C_LISTENER, 0, yuno);
    gobj_start(listener);

    /*----------------------------------*/
    hgobj store = create_store("store", path_root, TRUE, 1000, yuno, listener);
    json_t *tranger = gobj_read_pointer_attr(store, "tranger");
    tranger2_create_topic(tranger, TOPIC_NAME, "id", "", NULL, sf_string_key, NULL, NULL);
    append(tranger, "A");
    reset_counters();
    gobj_start(store);
    check_int("1. the start: one syncfs()", syncfs_calls, 1);
    run_loop(20);
    check_int("1. and nobody is told", answers, 0);

    /*----------------------------------*/
    reset_counters();
    append(tranger, "A");
    json_int_t gen = (json_int_t)tranger2_write_gen();
    check_int("2. asked", gobj_send_event(store, EV_TRANGER_SYNC, json_object(), listener), 0);
    check_int("2. no answer inside the event", answers, 0);
    wait_answers(1);
    check_int("2. one answer", answers, 1);
    check_int("2. it is in the disk", last_result, 0);
    check_int("2. up to the append", last_gen, gen);
    check_int("2. the content and the row", fsyncs, 2);
    check_int("2. no syncfs()", syncfs_calls, 0);

    /*----------------------------------*/
    reset_counters();
    check_int("3. asked with nothing written",
        gobj_send_event(store, EV_TRANGER_SYNC, json_object(), listener), 0);
    check_int("3. no answer inside the event", answers, 0);
    wait_answers(1);
    check_int("3. one answer", answers, 1);
    check_int("3. it is in the disk", last_result, 0);
    check_int("3. no fsync", fsyncs + syncfs_calls, 0);

    /*----------------------------------*/
    reset_counters();
    append(tranger, "A");
    gobj_send_event(store, EV_TRANGER_SYNC, json_object(), listener);
    gobj_send_event(store, EV_TRANGER_SYNC, json_object(), listener);
    append(tranger, "A");
    gen = (json_int_t)tranger2_write_gen();
    gobj_send_event(store, EV_TRANGER_SYNC, json_object(), listener);
    gobj_send_event(store, EV_TRANGER_SYNC, json_object(), listener);
    wait_answers(2);
    check_int("4. two answers for four", answers, 2);
    check_int("4. the last one, up to the last append", last_gen, gen);
    check_int("4. two syncs of two files", fsyncs, 4);

    /*----------------------------------*/
    reset_counters();
    append(tranger, "A");
    gobj_send_event(store, EV_TIMEOUT_PERIODIC, json_object(), store);
    wait_answers(0);
    check_int("5. the timer syncs", fsyncs, 2);
    check_int("5. nobody asked: nobody is told", answers, 0);

    /*----------------------------------*/
    reset_counters();
    append(tranger, "A");
    fsync_fails = TRUE;
    gobj_send_event(store, EV_TRANGER_SYNC, json_object(), listener);
    wait_answers(1);
    fsync_fails = FALSE;
    check_int("6. one answer", answers, 1);
    check_int("6. it is not in the disk", last_result, -1);

    for(int by_timer = 0; by_timer < 2; by_timer++) {
        const char *event = by_timer? EV_TIMEOUT_PERIODIC : EV_TRANGER_SYNC;
        reset_counters();
        append(tranger, "A");
        fsync_fails = TRUE;
        gobj_send_event(store, event, json_object(), by_timer? store : listener);
        fsync_fails = FALSE;
        append(tranger, "A");   // the fsync that fails can have it
        gen = (json_int_t)tranger2_write_gen();
        gobj_send_event(store, EV_TRANGER_SYNC, json_object(), listener);
        wait_answers(2);
        check_int("6. written meanwhile: the failure and the next", answers, 2);
        check_int("6. the failure came first", first_result, -1);
        check_int("6. and it has the append", first_gen, gen);
        check_int("6. the next one is good", last_result, 0);
    }

    /*----------------------------------*/
    reset_counters();
    append(tranger, "A");
    gobj_send_event(store, EV_TRANGER_SYNC, json_object(), listener);
    gobj_stop(store);
    syncs_on = 0;       // the stop ends it, with no callback
    run_loop(50);
    check_int("7. the stop: one syncfs()", syncfs_calls, 1);
    check_int("7. no answer", answers, 0);

    /*----------------------------------*/
    hgobj replica = create_store("replica", path_root, FALSE, 1000, yuno, listener);
    gobj_start(replica);
    check_int("8. a replica",
        gobj_send_event(replica, EV_TRANGER_SYNC, json_object(), listener), -1);
    gobj_stop(replica);
    gobj_destroy(replica);
    gobj_destroy(store);

    /*----------------------------------*/
    reset_counters();
    store = create_store("store0", path_root, TRUE, 0, yuno, listener);
    tranger = gobj_read_pointer_attr(store, "tranger");
    tranger2_topic(tranger, TOPIC_NAME);
    gobj_start(store);
    append(tranger, "A");
    gobj_stop(store);
    check_int("9. no sync_ms: no sync", syncfs_calls + fsyncs, 0);
    gobj_start(store);
    tranger2_topic(tranger, TOPIC_NAME);
    append(tranger, "A");
    gobj_send_event(store, EV_TRANGER_SYNC, json_object(), listener);
    wait_answers(1);
    check_int("9. asked: one answer", answers, 1);
    check_int("9. it is in the disk", last_result, 0);
    gobj_stop(store);
    run_loop(20);       // the watcher of the store ends
    gobj_destroy(store);

    gobj_stop(listener);
    gobj_destroy(listener);
    rmrdir(path_database);
}

/***************************************************************
 *              The yuno of the test
 ***************************************************************/
PRIVATE int run(void)
{
    hgobj yuno = gobj_create_yuno("test", C_YUNO, json_pack("{s:s, s:s}",
        "yuno_role", APP, "yuno_name", ""
    ));
    if(!yuno) {
        return -1;
    }

    set_expected_results(APP,
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Cannot sync a file of the store to its disk",
            "msg", "The store is not whole in its disk: files not synced",
            "msg", "Cannot sync a file of the store to its disk",
            "msg", "The store is not whole in its disk: files not synced",
            "msg", "Cannot sync a file of the store to its disk",
            "msg", "The store is not whole in its disk: files not synced",
            "msg", "Only a running master syncs its store"
        ),
        NULL, NULL, 1
    );
    do_test(yuno);
    global_result += test_json(NULL);

    return global_result;   // gobj_end() destroys the yuno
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

    unsigned long memory_check_list[] = {0}; // WARNING: list ended with 0
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);
    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_ERROR, 0);

    yunetas_register_c_core();
    register_c_listener();
    if(pipe(not_a_file) < 0) {
        printf("%s: FAIL (no pipe)\n", APP);
        return -1;
    }

    int result = run();
    yev_loop_h yev_loop = yuno_event_loop();

    close(not_a_file[0]);
    close(not_a_file[1]);
    yev_loop_stop(yev_loop);
    gobj_end();
    yev_loop_destroy(yev_loop);     // as the entry point of a yuno

    size_t leaked = get_cur_system_memory();
    if(leaked != 0) {
        printf("%s: FAIL system memory not free: %zu\n", APP, leaked);
        print_track_mem();
        result += -1;
    }

    printf("\n%s: %s\n", APP, result==0? "PASS" : "FAIL");
    return test_exit_code(result);
}
