/****************************************************************************
 *          test_c_tranger_retention.c
 *
 *  `keep_days` and the command retention-info of C_TRANGER. What a purge of a
 *  key is has its own test, tests/c/timeranger2/test_delete_key_files.c.
 *
 *      1. With no keep_days (the default) there is no timer, and nothing is
 *         deleted.
 *      2. With it, a pass deletes the files older than the days, in slices.
 *         The last file of a key stays, however old it is, and so does the
 *         one before the first that stays, when more than the days are
 *         between them (a clock that was ahead, a file of it or several):
 *         the key goes on writing there. No g_rowid
 *         changes. A key with many old files goes in several purges. The
 *         topic of milliseconds is as the one of seconds.
 *      3. What keeps its files: 0 days, days that are not a number (said), a
 *         topic that is not open (said once, when it goes on so), a queue and
 *         a topic of a treedb (said once). retention-info shows them.
 *      4. With an archive_directory, the files go to its batches.
 *      5. An archive that cannot be: the work ends after some keys that
 *         fail, the next pass begins at the key that follows, and the alert
 *         is on until a pass is good, or the store stops.
 *      6. A topic closed in the middle ends the work, and it is not opened
 *         again. A stop in the middle, and the next start does the rest.
 *      7. A replica has no timer.
 *
 *  The C_TRANGER is a service of a C_YUNO, whose loop is run by hand. The long
 *  waits of the timer are noted and not armed (__wrap_set_timeout0()): the
 *  test makes each pass begin. A slice does one purge, or looks at one key.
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

#define APP         "test_c_tranger_retention"
#define DATABASE    "tr_c_tranger_retention"
#define ARCHIVE     "tr_c_tranger_retention_archive"
#define DAY         (24*60*60)
#define KEEP        5   // days

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_archive[PATH_MAX];
PRIVATE json_int_t now = 0;
PRIVATE BOOL short_slices = FALSE;
PRIVATE json_int_t long_wait = 0;   // the last one, in milliseconds
PRIVATE int slices = 0;
PRIVATE int purges = 0;

/***************************************************************
 *              Prototypes
 ***************************************************************/
void __real_set_timeout0(hgobj gobj, json_int_t msec);
void __wrap_set_timeout0(hgobj gobj, json_int_t msec);
uint64_t __real_start_msectimer(uint64_t milliseconds);
uint64_t __wrap_start_msectimer(uint64_t milliseconds);
json_int_t __real_tranger2_delete_key_files(json_t *tranger, const char *topic_name, const char *key, uint64_t before_t);
json_int_t __wrap_tranger2_delete_key_files(json_t *tranger, const char *topic_name, const char *key, uint64_t before_t);

void __wrap_set_timeout0(hgobj gobj, json_int_t msec)
{
    if(msec > 1000) {
        long_wait = msec;
        return;
    }
    slices++;
    __real_set_timeout0(gobj, msec);
}

uint64_t __wrap_start_msectimer(uint64_t milliseconds)
{
    return short_slices && milliseconds < 100? 1: __real_start_msectimer(milliseconds); // 1: over since long ago
}

json_int_t __wrap_tranger2_delete_key_files(json_t *tranger, const char *topic_name, const char *key, uint64_t before_t)
{
    purges++;
    return __real_tranger2_delete_key_files(tranger, topic_name, key, before_t);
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

PRIVATE void check_str(const char *name, const char *got, const char *expected)
{
    if(strcmp(got, expected) != 0) {
        printf("FAIL %-60s got '%s' expected '%s'\n", name, got, expected);
        global_result += -1;
    } else {
        printf("ok   %-60s (%s)\n", name, got);
    }
}

/***************************************************************
 *              Test helpers
 ***************************************************************/
PRIVATE void run_loop(int ms)
{
    uint64_t timeout = __real_start_msectimer(ms);
    while(!test_msectimer(timeout)) {
        yev_loop_run_once(yuno_event_loop());
        usleep(1000);
    }
}

PRIVATE hgobj create_store(const char *name, BOOL master, json_t *jn_days, const char *archive, hgobj yuno)
{
    json_t *kw = json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", 0,
        "archive_directory", archive
    );
    if(jn_days) {
        json_object_set_new(kw, "keep_days", jn_days);
    }
    return gobj_create_service(name, C_TRANGER, kw, yuno);
}

PRIVATE void remove_store(hgobj store)
{
    gobj_stop(store);
    run_loop(20);
    gobj_destroy(store);
}

/*
 *  The files of the records of a key, or the batches of the archive
 */
PRIVATE int count_files(const char *path, const char *name)
{
    char cmd[2*PATH_MAX];
    snprintf(cmd, sizeof(cmd), "find '%s' -name '%s' 2>/dev/null | wc -l", path, name);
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

PRIVATE int files_of(const char *topic_name, const char *key)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_root, DATABASE, topic_name, "keys", key, NULL);
    return count_files(path, "*.md2");
}

/*
 *  `n` records in each day, from `first` days ago to `last` days ago
 */
PRIVATE void add_records(json_t *tranger, const char *topic_name, const char *key, int first, int last, int n)
{
    json_t *topic = tranger2_topic(tranger, topic_name);
    int unit = (system_flag2_t)json_integer_value(json_object_get(topic, "system_flag")) & sf_t_ms? 1000: 1;
    for(int day = first; day >= last; day--) {
        for(int i = 0; i < n; i++) {
            md2_record_ex_t md = {0};
            if(tranger2_append_record(tranger, topic_name, (uint64_t)((now - day*DAY)*unit), 0, &md,
                    json_pack("{s:s, s:i}", "id", key, "day", day)) < 0) {
                check_int("an append", -1, 0);
            }
        }
    }
}

PRIVATE void create_topic(json_t *tranger, const char *topic_name, system_flag2_t system_flag, const char *mask)
{
    tranger2_create_topic(tranger, topic_name, "id", "",
        mask? json_pack("{s:s}", "filename_mask", mask): NULL, sf_string_key|system_flag, NULL, NULL);
}

PRIVATE json_int_t range_int(json_t *tranger, const char *topic_name, const char *key, const char *field)
{
    json_t *jn_range = tranger2_topic_key_range(tranger, topic_name, key);
    json_int_t v = json_integer_value(json_object_get(jn_range, field));
    JSON_DECREF(jn_range)
    return v;
}

PRIVATE json_t *retention_info(hgobj store)
{
    json_t *jn_resp = gobj_command(store, "retention-info", json_object(), store);
    json_t *jn_info = json_incref(json_object_get(jn_resp, "data"));
    JSON_DECREF(jn_resp)
    return jn_info;
}

PRIVATE json_int_t last_int(hgobj store, const char *topic_name, const char *field)
{
    json_t *jn_info = retention_info(store);
    json_int_t v = json_integer_value(json_object_get(
        json_object_get(json_object_get(jn_info, "last"), topic_name), field));
    JSON_DECREF(jn_info)
    return v;
}

PRIVATE void check_stopped(const char *name, hgobj store, const char *topic_name, const char *expected)
{
    json_t *jn_info = retention_info(store);
    const char *stopped = json_string_value(json_object_get(
        json_object_get(json_object_get(jn_info, "last"), topic_name), "stopped"));
    check_str(name, stopped? stopped: "no report", expected);
    JSON_DECREF(jn_info)
}

PRIVATE int alerts(hgobj yuno)
{
    int n = 0;
    int idx; json_t *jn_alert;
    json_array_foreach(gobj_read_json_attr(yuno, "alerts"), idx, jn_alert) {
        if(strcmp(kw_get_str(0, jn_alert, "why", "", 0), "store_retention_failed") == 0) {
            n++;
        }
    }
    return n;
}

/*
 *  The timer of the retention says that it is the time
 */
PRIVATE void tick(hgobj store)
{
    gobj_send_event(store, EV_TIMEOUT, json_object(), gobj_first_child(store));
}

/*
 *  A pass, until the timer waits for the next one
 */
PRIVATE void run_pass(hgobj store)
{
    uint64_t timeout = __real_start_msectimer(20*1000);
    long_wait = 0;
    slices = 0;
    tick(store);
    while(long_wait == 0) {
        if(test_msectimer(timeout)) {
            check_int("the pass ends", 0, 1);
            return;
        }
        run_loop(1);
    }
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
    build_path(path_archive, sizeof(path_archive), path_root, ARCHIVE, NULL);
    rmrdir(path_database);
    rmrdir(path_archive);
    now = (json_int_t)time_in_seconds();

    /*----------------------------------*/
    hgobj store = create_store("store", TRUE, NULL, "", yuno);
    json_t *tranger = gobj_read_pointer_attr(store, "tranger");
    create_topic(tranger, "tracks", 0, NULL);
    create_topic(tranger, "tracks_ms", sf_t_ms, NULL);
    create_topic(tranger, "all", 0, NULL);
    create_topic(tranger, "bad", 0, NULL);
    create_topic(tranger, "queue", 0, "queue");
    create_topic(tranger, "nodes", 0, NULL);
    add_records(tranger, "tracks", "live", 10, 0, 3);
    add_records(tranger, "tracks", "silent", 30, 28, 1);
    add_records(tranger, "tracks", "one", 50, 50, 1);
    add_records(tranger, "tracks", "new", 0, 0, 1);
    add_records(tranger, "tracks", "many", 1250, 51, 1);
    add_records(tranger, "tracks", "ahead", 60, 50, 1);
    add_records(tranger, "tracks", "ahead", 0, 0, 1);
    add_records(tranger, "tracks", "ahead2", 60, 50, 1);
    add_records(tranger, "tracks", "ahead2", 1, 0, 1);
    add_records(tranger, "tracks_ms", "live", 10, 0, 3);
    const char *others[] = {"all", "bad", "queue", "nodes", NULL};
    for(int i = 0; others[i]; i++) {
        add_records(tranger, others[i], "live", 10, 0, 1);
    }
    gobj_start(store);
    check_int("1. no timer", gobj_child_size(store), 0);
    run_loop(50);
    check_int("1. nothing is deleted", files_of("tracks", "live"), 11);
    remove_store(store);

    /*----------------------------------*/
    store = create_store("store2", TRUE, json_pack("{s:i, s:i, s:i, s:s, s:i, s:i, s:i}",
        "tracks", KEEP, "tracks_ms", KEEP, "all", 0, "bad", "seven", "queue", KEEP, "nodes", KEEP,
        "not_open", KEEP), "", yuno);
    tranger = gobj_read_pointer_attr(store, "tranger");
    const char *topics[] = {"tracks", "tracks_ms", "all", "bad", "queue", "nodes", NULL};
    for(int i = 0; topics[i]; i++) {
        tranger2_open_topic(tranger, topics[i], FALSE);
    }
    // what treedb_open_db() leaves in the tranger
    json_object_set_new(tranger, "treedbs", json_pack("{s:{s:{}}}", "treedb_test", "nodes"));
    gobj_start(store);
    check_int("2. a timer", gobj_child_size(store), 1);
    check_int("2. the first pass is not at once", long_wait, 60*1000);
    short_slices = TRUE;
    purges = 0;
    run_pass(store);
    short_slices = FALSE;
    check_int("2. in slices", slices > 10, TRUE);
    check_int("2. a file for each of the last days", files_of("tracks", "live"), KEEP + 1);
    check_int("2. its rows", range_int(tranger, "tracks", "live", "rows"), 3*(KEEP + 1));
    check_int("2. the rows purged", range_int(tranger, "tracks", "live", "purged"), 3*5);
    check_int("2. of milliseconds", files_of("tracks_ms", "live"), KEEP + 1);
    check_int("2. the last file of a silent key", files_of("tracks", "silent"), 1);
    check_int("2. it says when it was seen", range_int(tranger, "tracks", "silent", "to_t"), now - 28*DAY);
    check_int("2. the only file of a key", files_of("tracks", "one"), 1);
    check_int("2. a new key", files_of("tracks", "new"), 1);
    check_int("2. of a key with many files", files_of("tracks", "many"), 1);
    check_int("2. of a clock that was ahead, the one before too", files_of("tracks", "ahead"), 2);
    check_int("2. the same with two files ahead", files_of("tracks", "ahead2"), 3);
    // live 1 and the look that finds no more, tracks_ms the same, silent 1, many 3, ahead 1, ahead2 1
    check_int("2. in purges of 500 files", purges >= 8 && purges <= 11, TRUE);
    check_int("2. the report, keys", last_int(store, "tracks", "keys"), 7);
    check_int("2. the report, purged keys", last_int(store, "tracks", "keys_purged"), 5);
    check_int("2. the report, rows", last_int(store, "tracks", "rows"), 15 + 2 + 1199 + 10 + 10);
    check_int("2. the report, days", last_int(store, "tracks", "days"), KEEP);
    check_stopped("2. the report, not stopped", store, "tracks", "");
    purges = 0;
    run_pass(store);
    check_int("2. the next pass deletes nothing", last_int(store, "tracks", "rows"), 0);
    check_int("2. the files are the same", files_of("tracks", "live"), KEEP + 1);
    add_records(tranger, "tracks", "ahead", 50, 50, 1);
    check_int("2. the clock is well again: it is written", range_int(tranger, "tracks", "ahead", "rows"), 3);
    add_records(tranger, "tracks", "ahead2", 50, 50, 1);
    check_int("2. there too", range_int(tranger, "tracks", "ahead2", "rows"), 4);
    add_records(tranger, "tracks", "live", 0, 0, 1);
    check_int("2. the numbering goes on", range_int(tranger, "tracks", "live", "purged") +
        range_int(tranger, "tracks", "live", "rows"), 34);

    /*----------------------------------*/
    check_int("3. it looks soon for the one that is not open", long_wait, 60*1000);
    check_int("3. 0: keep everything", files_of("all", "live"), 11);
    check_int("3. bad days", files_of("bad", "live"), 11);
    check_int("3. a queue", files_of("queue", "live"), 1);
    check_int("3. a topic of a treedb", files_of("nodes", "live"), 11);
    for(int i = 0; i < 4; i++) {
        run_pass(store);
    }
    check_int("3. it looks for it at each pass", long_wait, 60*60*1000);
    json_t *jn_info = retention_info(store);
    check_int("3. not open", json_integer_value(json_object_get(json_object_get(jn_info, "not_open"), "not_open")), 6);
    check_int("3. refused", (json_int_t)json_object_size(json_object_get(jn_info, "refused")), 2);
    check_int("3. no work is on", json_is_null(json_object_get(jn_info, "working")), TRUE);
    check_int("3. nor waits", json_integer_value(json_object_get(jn_info, "waiting")), 0);
    JSON_DECREF(jn_info)
    check_int("3. no alert", alerts(yuno), 0);
    json_object_del(tranger, "treedbs");
    remove_store(store);

    /*----------------------------------*/
    mkrdir(path_archive, 02770);
    store = create_store("store3", TRUE, json_pack("{s:i, s:i}", "all", KEEP, "keys", KEEP), path_archive, yuno);
    tranger = gobj_read_pointer_attr(store, "tranger");
    tranger2_open_topic(tranger, "all", FALSE);
    create_topic(tranger, "keys", 0, NULL);
    gobj_start(store);
    purges = 0;
    run_pass(store);
    check_int("4. nothing is deleted", purges, 0);
    check_int("4. the files of the last days", files_of("all", "live"), KEEP + 1);
    check_int("4. a batch", count_files(path_archive, "manifest.json"), 1);
    check_int("4. its files", count_files(path_archive, "*.md2"), 5);

    /*----------------------------------*/
    rmrdir(path_archive);
    char key[] = "k1";
    for(int i = 0; i < 7; i++) {
        key[1] = (char)('1' + i);
        add_records(tranger, "keys", key, 10, 0, 1);
    }
    run_pass(store);    // "all" too: its archive is looked at before its files
    check_int("5. a topic with no old files says it too", last_int(store, "all", "keys_failed"), 1);
    check_int("5. keys that fail", last_int(store, "keys", "keys_failed"), 3);
    check_stopped("5. it stops", store, "keys", "its keys fail one after another");
    check_int("5. the alert", alerts(yuno), 1);
    mkrdir(path_archive, 02770);
    tick(store);        // the topic "all"
    short_slices = TRUE;
    long_wait = 0;
    tick(store);        // the first key of "keys"
    check_int("5. it goes on at the key that follows", files_of("keys", "k4"), KEEP + 1);
    check_int("5. and not at the first one", files_of("keys", "k1"), 11);
    while(long_wait == 0) {
        run_loop(1);
    }
    short_slices = FALSE;
    check_int("5. all the keys", last_int(store, "keys", "keys_purged"), 7);
    check_int("5. the first one too", files_of("keys", "k1"), KEEP + 1);
    check_int("5. the alert is over", alerts(yuno), 0);
    rmrdir(path_archive);
    run_pass(store);
    check_int("5. the alert again", alerts(yuno), 1);
    remove_store(store);
    check_int("5. it ends with the store", alerts(yuno), 0);

    /*----------------------------------*/
    store = create_store("store4", TRUE, json_pack("{s:i}", "bad", KEEP), "", yuno);
    tranger = gobj_read_pointer_attr(store, "tranger");
    tranger2_open_topic(tranger, "bad", FALSE);
    for(int i = 0; i < 7; i++) {
        key[1] = (char)('1' + i);
        add_records(tranger, "bad", key, 10, 0, 1);
    }
    gobj_start(store);
    short_slices = TRUE;
    tick(store);
    tranger2_close_topic(tranger, "bad");
    tick(store);
    check_int("6. it is not opened again",
        json_object_get(json_object_get(tranger, "topics"), "bad") != NULL, FALSE);
    check_stopped("6. the report says it", store, "bad", "the topic was closed");
    check_int("6. no alert", alerts(yuno), 0);
    tranger2_open_topic(tranger, "bad", FALSE);
    tick(store);
    tick(store);
    jn_info = retention_info(store);
    check_int("6. in the middle", json_is_object(json_object_get(jn_info, "working")), TRUE);
    JSON_DECREF(jn_info)
    gobj_stop(store);
    run_loop(50);
    jn_info = retention_info(store);
    check_int("6. a stop ends it", json_is_null(json_object_get(jn_info, "working")), TRUE);
    JSON_DECREF(jn_info)
    check_int("6. and it does no more", files_of("bad", "k7"), 11);
    short_slices = FALSE;
    gobj_start(store);
    tranger2_open_topic(tranger, "bad", FALSE);     // the stop closed it
    run_pass(store);
    check_int("6. the next start does the rest", files_of("bad", "k7"), KEEP + 1);

    /*----------------------------------*/
    hgobj replica = create_store("replica", FALSE, json_pack("{s:i}", "bad", KEEP), "", yuno);
    gobj_start(replica);
    check_int("7. a replica has no timer", gobj_child_size(replica), 0);
    gobj_stop(replica);
    gobj_destroy(replica);

    /*
     *  Destroyed in the turn of its stop
     */
    gobj_stop(store);
    gobj_destroy(store);
    run_loop(20);
    rmrdir(path_database);
    rmrdir(path_archive);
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
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s},"
            " {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "keep_days: the days of a topic are a number, 0 or more: its old files stay",
            "msg", "keep_days names a topic whose old files cannot be taken: they stay",
            "msg", "keep_days names a topic whose old files cannot be taken: they stay",
            "msg", "keep_days names a topic that is not open: its old files stay",
            "msg", "Cannot archive the old files of a key, archive_directory cannot be resolved: it must exist",
            "msg", "The retention of a topic failed: keys with old files that stay",
            "msg", "Cannot archive the old files of a key, archive_directory cannot be resolved: it must exist",
            "msg", "Cannot archive the old files of a key, archive_directory cannot be resolved: it must exist",
            "msg", "Cannot archive the old files of a key, archive_directory cannot be resolved: it must exist",
            "msg", "The retention of a topic failed: keys with old files that stay",
            "msg", "Alert: somebody has to look at it",
            "msg", "Cannot archive the old files of a key, archive_directory cannot be resolved: it must exist",
            "msg", "The retention of a topic failed: keys with old files that stay",
            "msg", "Cannot archive the old files of a key, archive_directory cannot be resolved: it must exist",
            "msg", "Cannot archive the old files of a key, archive_directory cannot be resolved: it must exist",
            "msg", "Cannot archive the old files of a key, archive_directory cannot be resolved: it must exist",
            "msg", "The retention of a topic failed: keys with old files that stay",
            "msg", "Alert: somebody has to look at it"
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
