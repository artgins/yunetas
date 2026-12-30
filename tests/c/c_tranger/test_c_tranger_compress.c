/****************************************************************************
 *          test_c_tranger_compress.c
 *
 *  `compress_after_days`, and the commands compress-key-files,
 *  expand-key-files and compress-info of C_TRANGER. What a compressed file is
 *  has its own test, tests/c/timeranger2/test_compress.c.
 *
 *      1. With no compress_after_days (the default) there is no timer, and
 *         nothing is compressed.
 *      2. With it, a pass compresses the old files of its topic, in slices:
 *         the yuno works between them. A topic that is not open waits, and
 *         it is said once when it goes on so. Days that are not a number are
 *         said.
 *      3. compress-info says what was done.
 *      4. expand-key-files and compress-key-files, with a key and a date. The
 *         answer comes at once, the work goes on in the loop, and the next
 *         pass comes at its time.
 *      5. What is refused: no topic, a key that is not there, a time in the
 *         future, a queue, a replica, a service that is stopped.
 *      6. A stop in the middle leaves the store as it was.
 *      7. A topic closed in the middle ends the work, and it is not opened
 *         again. The service is destroyed in the turn of its stop.
 *
 *  The C_TRANGER is a service of a C_YUNO, whose loop is run by hand. In 2 the
 *  time of a slice is over at once, so each one does the least that it can:
 *  a fast processor did all that work in the 5 milliseconds of one slice.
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

#define APP         "test_c_tranger_compress"
#define DATABASE    "tr_c_tranger_compress"
#define TOPIC_NAME  "tracks"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000
#define DAY         (24*60*60)

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE char path_root[PATH_MAX];
PRIVATE BOOL short_slices = FALSE;
PRIVATE BOOL in_short_slice = FALSE;
PRIVATE int slices = 0;             // that left work for another one
PRIVATE int slices_no_limit = 0;

/***************************************************************
 *              Prototypes
 ***************************************************************/
int __real_tranger2_compress_step(tranger2_compress_t *job, int max_ms);
int __wrap_tranger2_compress_step(tranger2_compress_t *job, int max_ms);
uint64_t __real_start_msectimer(uint64_t milliseconds);
uint64_t __wrap_start_msectimer(uint64_t milliseconds);

uint64_t __wrap_start_msectimer(uint64_t milliseconds)
{
    return in_short_slice? 1: __real_start_msectimer(milliseconds);     // 1: over since long ago
}

int __wrap_tranger2_compress_step(tranger2_compress_t *job, int max_ms)
{
    if(max_ms <= 0) {
        slices_no_limit++;
    }
    in_short_slice = short_slices;
    int more = __real_tranger2_compress_step(job, max_ms);
    in_short_slice = FALSE;
    if(more) {
        slices++;
    }
    return more;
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
 *              Test helpers
 ***************************************************************/
PRIVATE void run_loop(int ms)
{
    uint64_t timeout = start_msectimer(ms);
    while(!test_msectimer(timeout)) {
        yev_loop_run_once(yuno_event_loop());
        usleep(1000);
    }
}

PRIVATE hgobj create_store(const char *name, BOOL master, json_t *jn_days, hgobj yuno)
{
    json_t *kw = json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", 0
    );
    if(jn_days) {
        json_object_set_new(kw, "compress_after_days", jn_days);
    }
    return gobj_create_service(name, C_TRANGER, kw, yuno);
}

/*
 *  The files of the topic with a suffix
 */
PRIVATE int count_files(const char *suffix)
{
    char cmd[PATH_MAX + 200];
    snprintf(cmd, sizeof(cmd), "find '%s/%s' -name '*%s' | wc -l", path_root, DATABASE, suffix);
    int n = -1;
    FILE *f = popen(cmd, "r");
    if(!f || fscanf(f, "%d", &n) != 1) {
        n = -1;
    }
    if(f) {
        pclose(f);
    }
    return n;
}

PRIVATE void age_files(void)
{
    char cmd[PATH_MAX + 200];
    snprintf(cmd, sizeof(cmd),
        "find '%s/%s' -name '*.json' -exec touch -d '2001-01-01' {} +", path_root, DATABASE);
    check_int("the files are of long ago", system(cmd), 0);
}

PRIVATE void add_records(json_t *tranger, const char *topic_name, const char *key, int days, int n)
{
    for(int day = 0; day < days; day++) {
        for(int i = 0; i < n; i++) {
            md2_record_ex_t md = {0};
            if(tranger2_append_record(tranger, topic_name, (uint64_t)(BASE_T + day*DAY + i), 0, &md,
                    json_pack("{s:s, s:i, s:s}", "id", key, "v", i, "text", "one text as many others")) < 0) {
                check_int("an append", -1, 0);
            }
        }
    }
}

/*
 *  Read each record of a key: how many are good
 */
PRIVATE int good_records(json_t *tranger, const char *key)
{
    int good = 0;
    json_t *iterator = tranger2_open_iterator(tranger, TOPIC_NAME, key, NULL, NULL, "read", "", NULL, NULL);
    json_int_t from_rowid = 1;
    size_t in_page;
    do {
        json_t *page = tranger2_iterator_get_page(tranger, iterator, from_rowid, 1000, FALSE);
        json_t *jn_data = json_object_get(page, "data");
        in_page = json_array_size(jn_data);
        int idx; json_t *jn_record;
        json_array_foreach(jn_data, idx, jn_record) {
            good += strcmp(kw_get_str(0, jn_record, "text", "", 0), "one text as many others") == 0? 1: 0;
        }
        from_rowid += (json_int_t)in_page;
        JSON_DECREF(page)
    } while(in_page > 0 && from_rowid <= (json_int_t)tranger2_topic_key_size(tranger, TOPIC_NAME, key));
    tranger2_close_iterator(tranger, iterator);
    return good;
}

PRIVATE int command(hgobj store, const char *cmd, json_t *kw)
{
    json_t *jn_resp = gobj_command(store, cmd, kw, store);
    int result = (int)kw_get_int(0, jn_resp, "result", -99, KW_REQUIRED);
    JSON_DECREF(jn_resp)
    return result;
}

PRIVATE json_t *compress_info(hgobj store)
{
    json_t *jn_resp = gobj_command(store, "compress-info", json_object(), store);
    json_t *jn_info = json_incref(json_object_get(jn_resp, "data"));
    JSON_DECREF(jn_resp)
    return jn_info;
}

/*
 *  Until there is no work left
 */
PRIVATE void run_until_done(hgobj store)
{
    uint64_t timeout = start_msectimer(20*1000);
    while(!test_msectimer(timeout)) {
        json_t *jn_info = compress_info(store);
        BOOL working = !json_is_null(json_object_get(jn_info, "working")) ||
            kw_get_int(0, jn_info, "waiting", 0, KW_REQUIRED) > 0;
        JSON_DECREF(jn_info)
        if(!working) {
            return;
        }
        run_loop(5);
    }
    check_int("the work ends", 0, 1);
}

/***************************************************************
 *              Test
 ***************************************************************/
PRIVATE void do_test(hgobj yuno)
{
    char path_database[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    /*----------------------------------*/
    hgobj store = create_store("store", TRUE, NULL, yuno);
    json_t *tranger = gobj_read_pointer_attr(store, "tranger");
    tranger2_create_topic(tranger, TOPIC_NAME, "id", "", NULL, sf_string_key, NULL, NULL);
    tranger2_create_topic(tranger, "queue", "id", "",
        json_pack("{s:s}", "filename_mask", "queue"), sf_string_key, NULL, NULL);
    add_records(tranger, TOPIC_NAME, "A", 3, 5000);
    add_records(tranger, TOPIC_NAME, "B", 2, 1000);
    age_files();
    gobj_start(store);
    check_int("1. no timer", gobj_child_size(store), 0);
    run_loop(50);
    check_int("1. nothing is compressed", count_files(".zjson"), 0);
    gobj_stop(store);
    run_loop(20);
    gobj_destroy(store);

    /*----------------------------------*/
    store = create_store("store2", TRUE,
        json_pack("{s:i, s:i, s:s}", TOPIC_NAME, 0, "not_open", 7, "queue", "seven"), yuno);
    tranger = gobj_read_pointer_attr(store, "tranger");
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    tranger2_open_topic(tranger, "queue", FALSE);
    check_int("5. a service that is stopped",
        command(store, "compress-key-files", json_pack("{s:s}", "topic_name", TOPIC_NAME)), -1);
    check_int("5. a service that is stopped has no timer", gobj_child_size(store), 0);
    gobj_start(store);
    check_int("2. a timer", gobj_child_size(store), 1);
    short_slices = TRUE;
    gobj_send_event(store, EV_TIMEOUT, json_object(), store);   // not 10 seconds
    run_until_done(store);
    short_slices = FALSE;
    check_int("2. in slices", slices > 5, TRUE);    // more than its files
    printf("     slices: %d\n", slices);
    check_int("2. each one with a limit", slices_no_limit, 0);
    check_int("2. compressed", count_files(".zjson"), 5);
    check_int("2. the records of A", good_records(tranger, "A"), 15000);
    check_int("2. the records of B", good_records(tranger, "B"), 2000);

    /*----------------------------------*/
    json_t *jn_info = compress_info(store);
    check_int("3. a topic that is not open", kw_get_int(0, jn_info, "not_open`not_open", -1, 0), 1);
    json_t *jn_last = kw_get_dict(0, jn_info, "last`" TOPIC_NAME, 0, KW_REQUIRED);
    check_int("3. files", kw_get_int(0, jn_last, "files", -1, 0), 5);
    check_int("3. rows", kw_get_int(0, jn_last, "rows", -1, 0), 17000);
    check_int("3. smaller", kw_get_int(0, jn_last, "bytes_after", 0, 0) * 5 <
        kw_get_int(0, jn_last, "bytes_before", 0, 0), TRUE);
    JSON_DECREF(jn_info)
    for(int i = 0; i < 6; i++) {
        gobj_send_event(store, EV_TIMEOUT, json_object(), store);   // the passes that come
        run_until_done(store);
    }
    jn_info = compress_info(store);
    check_int("3. it is looked for in each pass", kw_get_int(0, jn_info, "not_open`not_open", -1, 0), 7);
    JSON_DECREF(jn_info)
    tranger2_create_topic(tranger, "not_open", "id", "", NULL, sf_string_key, NULL, NULL);
    gobj_send_event(store, EV_TIMEOUT, json_object(), store);
    run_until_done(store);
    jn_info = compress_info(store);
    check_int("3. it is open now", (json_int_t)json_object_size(json_object_get(jn_info, "not_open")), 0);
    JSON_DECREF(jn_info)

    /*----------------------------------*/
    check_int("4. expand",
        command(store, "expand-key-files", json_pack("{s:s, s:s}", "topic_name", TOPIC_NAME, "key", "A")), 0);
    check_int("4. it works in the loop", count_files(".zjson"), 5);
    run_until_done(store);
    check_int("4. A is expanded", count_files(".zjson"), 2);
    check_int("4. the records of A", good_records(tranger, "A"), 15000);
    age_files();
    check_int("4. compress",
        command(store, "compress-key-files", json_pack("{s:s, s:s, s:s}",
            "topic_name", TOPIC_NAME, "key", "A", "before", "2000-01-03T00:00:00+0000")), 0);
    run_until_done(store);
    check_int("4. the first two days of A", count_files(".zjson"), 4);
    check_int("4. the records of A", good_records(tranger, "A"), 15000);

    /*
     *  In a new start the first pass comes in 10 seconds, also when works
     *  are asked by command until then
     */
    gobj_stop(store);
    run_loop(20);
    gobj_start(store);
    uint64_t start = time_in_milliseconds_monotonic();
    uint64_t timeout = start_msectimer(20*1000);
    while(count_files(".zjson") < 5 && !test_msectimer(timeout)) {
        command(store, "compress-key-files", json_pack("{s:s, s:s}", "topic_name", TOPIC_NAME, "key", "B"));
        run_loop(500);
    }
    uint64_t waited = time_in_milliseconds_monotonic() - start;
    check_int("4. the commands do not put the pass off", waited >= 9000 && waited < 14000, TRUE);

    /*----------------------------------*/
    check_int("5. no topic", command(store, "compress-key-files", json_object()), -1);
    check_int("5. no key",
        command(store, "compress-key-files", json_pack("{s:s, s:s}", "topic_name", TOPIC_NAME, "key", "Z")), -1);
    check_int("5. a time in the future",
        command(store, "compress-key-files", json_pack("{s:s, s:s}", "topic_name", TOPIC_NAME, "before", "2099-01-01")), -1);
    check_int("5. a time that is a real",
        command(store, "compress-key-files", json_pack("{s:s, s:f}", "topic_name", TOPIC_NAME, "before", 1.5)), -1);
    check_int("5. a time that is a boolean",
        command(store, "compress-key-files", json_pack("{s:s, s:b}", "topic_name", TOPIC_NAME, "before", 0)), -1);
    tranger2_create_topic(tranger, "short", "id", "tm", 0, sf_string_key, json_pack("{s:s}", "id", ""), 0);
    add_records(tranger, "short", "A", 1, 10);
    add_records(tranger, "short", "B", 1, 10);
    age_files();
    check_int("5. a key that waits", command(store, "compress-key-files", json_pack("{s:s, s:s}", "topic_name", "short", "key", "A")), 0);
    check_int("5. a topic that waits", command(store, "compress-key-files", json_pack("{s:s}", "topic_name", "short")), 0);
    check_int("5. the key is deleted", command(store, "delete-key",
        json_pack("{s:s, s:s, s:b}", "topic_name", "short", "key", "A", "force", 1)), 0);
    jn_info = compress_info(store);
    check_int("5. its work too", kw_get_int(0, jn_info, "waiting", 0, KW_REQUIRED), 1);
    JSON_DECREF(jn_info)
    check_int("5. the topic is deleted", command(store, "delete-topic",
        json_pack("{s:s, s:b}", "topic_name", "short", "force", 1)), 0);
    jn_info = compress_info(store);
    check_int("5. and its work", kw_get_int(0, jn_info, "waiting", 0, KW_REQUIRED), 0);
    JSON_DECREF(jn_info)
    run_until_done(store);
    check_int("5. a queue", command(store, "compress-key-files", json_pack("{s:s}", "topic_name", "queue")), -1);
    hgobj replica = create_store("replica", FALSE, json_pack("{s:i}", TOPIC_NAME, 0), yuno);
    gobj_start(replica);
    check_int("5. a replica has no timer", gobj_child_size(replica), 0);
    check_int("5. a replica",
        command(replica, "compress-key-files", json_pack("{s:s}", "topic_name", TOPIC_NAME)), -1);
    gobj_stop(replica);
    gobj_destroy(replica);

    /*----------------------------------*/
    command(store, "expand-key-files", json_pack("{s:s}", "topic_name", TOPIC_NAME));
    run_until_done(store);
    add_records(tranger, TOPIC_NAME, "C", 1, 160000);   // more than a slice
    age_files();
    command(store, "compress-key-files", json_pack("{s:s, s:s}", "topic_name", TOPIC_NAME, "key", "C"));
    gobj_send_event(store, EV_TIMEOUT, json_object(), store);
    check_int("6. in the middle", count_files(".new"), 1);
    gobj_stop(store);
    check_int("6. a stop leaves no file with no end", count_files(".new"), 0);
    run_loop(50);
    check_int("6. and it does no more", count_files(".new"), 0);
    check_int("6. nor by command",
        command(store, "compress-key-files", json_pack("{s:s, s:s}", "topic_name", TOPIC_NAME, "key", "C")), -1);
    gobj_start(store);
    check_int("6. the records of C", good_records(tranger, "C"), 160000);

    /*----------------------------------*/
    command(store, "compress-key-files", json_pack("{s:s, s:s}", "topic_name", TOPIC_NAME, "key", "C"));
    gobj_send_event(store, EV_TIMEOUT, json_object(), store);
    tranger2_close_topic(tranger, TOPIC_NAME);
    gobj_send_event(store, EV_TIMEOUT, json_object(), store);
    check_int("7. it is not opened again",
        json_object_get(json_object_get(tranger, "topics"), TOPIC_NAME) != NULL, FALSE);
    check_int("7. no file with no end", count_files(".new"), 0);
    jn_info = compress_info(store);
    check_int("7. the report says it",
        kw_get_bool(0, jn_info, "last`" TOPIC_NAME "`failed", 0, KW_REQUIRED), TRUE);
    JSON_DECREF(jn_info)

    /*
     *  Destroyed with the cancel of its timer on, as C_TREEDB does when it
     *  closes a treedb
     */
    gobj_stop(store);
    gobj_destroy(store);
    run_loop(20);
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
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "compress_after_days: the days of a topic are a number, 0 or more: it is not compressed",
            "msg", "compress_after_days names a topic that is not open: its old files are not compressed",
            "msg", "compress_after_days: the days of a topic are a number, 0 or more: it is not compressed",
            "msg", "before that is no time in the past, refused",
            "msg", "before that is no time in the past, refused",
            "msg", "before that is no time in the past, refused",
            "msg", "topic whose files do not sort as time, refused",
            "msg", "compress_after_days: the days of a topic are a number, 0 or more: it is not compressed",
            "msg", "The compression of the old files of a topic stops"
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
    gobj_start_up(
        argc,
        argv,
        NULL,               // jn_global_settings
        NULL,               // persistent_attrs
        command_parser,     // global_command_parser (C_TRANGER has no mt_command_parser)
        NULL,               // global_statistics_parser
        NULL,               // global_authz_checker
        NULL                // global_authenticate_parser
    );
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);

    yunetas_register_c_core();

    int result = run();
    yev_loop_h yev_loop = yuno_event_loop();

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
