/****************************************************************************
 *          test_c_tranger_journal.c
 *
 *  The journal of the store of C_TRANGER: the attributes journal_directory,
 *  journal_period and journal_max_bytes, and the command journal-info. What
 *  the journal says, and that a replica made with it is the store, has its
 *  own test, tests/c/timeranger2/test_store_journal.c.
 *
 *      1. With nothing configured there is no timer, and no journal.
 *      2. The list of the files is made in the loop, in slices. Then a store that
 *         nobody writes sets no timer. All that is written in a period is ONE
 *         round, also while the list is made.
 *      3. A journal that cannot begin raises an alert, with the cause, once. It
 *         is tried again, and then the alert is over.
 *      4. The same of one that fails when it works: the store goes on.
 *      5. A stop ends the last round. The next start has another epoch.
 *      6. An epoch with too many bytes: another one begins alone.
 *      7. A replica of the store writes no journal.
 *      8. A store given by its path alone, with no `database`, as the one of
 *         every treedb is.
 *
 *  The C_TRANGER is a service of a C_YUNO, whose loop is run by hand. The
 *  wait of the next try (minutes) ends when the test says it (try_now()).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>

#include <yunetas.h>
#include <tr2_journal.h>
#include <testing.h>

#define APP         "test_c_tranger_journal"
#define DATABASE    "tr_c_tranger_journal"
#define STORE_NAME  "c_tranger_journal_db"
#define TOPIC_NAME  "tracks"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000
#define BIG         (256*1024*1024)

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE char path_test[PATH_MAX];       // ~/tests_yuneta/c_tranger_journal
PRIVATE char path_journals[PATH_MAX];
PRIVATE int waits = 0;                  // the times that a timer was set
PRIVATE BOOL short_slices = FALSE;
PRIVATE int slices = 0;
PRIVATE hgobj retry_timer = 0;          // the one that was set for minutes
PRIVATE json_int_t max_bytes_asked = 0; // of the last journal
PRIVATE BOOL short_epochs = FALSE;

/***************************************************************
 *              Prototypes
 ***************************************************************/
void __real_set_timeout0(hgobj gobj, json_int_t msec);
void __wrap_set_timeout0(hgobj gobj, json_int_t msec);
int __real_tranger2_journal_step(tranger2_journal_t *journal, int max_ms);
int __wrap_tranger2_journal_step(tranger2_journal_t *journal, int max_ms);
tranger2_journal_t *__real_tranger2_open_journal(json_t *tranger, const char *journal_directory,
    json_int_t max_bytes, tranger2_journal_changed_t changed, void *user_data);
tranger2_journal_t *__wrap_tranger2_open_journal(json_t *tranger, const char *journal_directory,
    json_int_t max_bytes, tranger2_journal_changed_t changed, void *user_data);
uint64_t __real_start_msectimer(uint64_t milliseconds);
uint64_t __wrap_start_msectimer(uint64_t milliseconds);

PRIVATE BOOL in_short_slice = FALSE;

uint64_t __wrap_start_msectimer(uint64_t milliseconds)
{
    return in_short_slice? 1: __real_start_msectimer(milliseconds);     // 1: over since long ago
}

int __wrap_tranger2_journal_step(tranger2_journal_t *journal, int max_ms)
{
    slices++;
    in_short_slice = short_slices;
    int ret = __real_tranger2_journal_step(journal, max_ms);
    in_short_slice = FALSE;
    return ret;
}

tranger2_journal_t *__wrap_tranger2_open_journal(json_t *tranger, const char *journal_directory,
    json_int_t max_bytes, tranger2_journal_changed_t changed, void *user_data)
{
    max_bytes_asked = max_bytes;
    return __real_tranger2_open_journal(tranger, journal_directory, short_epochs? 2000: max_bytes, changed, user_data);
}

void __wrap_set_timeout0(hgobj gobj, json_int_t msec)
{
    waits++;
    retry_timer = msec > 60*1000? gobj: 0;
    __real_set_timeout0(gobj, msec);
}

/***************************************************************
 *              Helpers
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

PRIVATE void run_loop(int ms)
{
    uint64_t timeout = start_msectimer((uint64_t)ms);
    while(!test_msectimer(timeout)) {
        yev_loop_run_once(yuno_event_loop());
        usleep(500);
    }
}

/***************************************************************************
 *  The minutes of the next try are over
 ***************************************************************************/
PRIVATE void try_now(void)
{
    check_int("it waits for the next try", retry_timer != 0, TRUE);
    if(retry_timer) {
        __real_set_timeout0(retry_timer, 1);
    }
}

PRIVATE int in_root(const char *command)
{
    char cmd[PATH_MAX + 1024];
    snprintf(cmd, sizeof(cmd), "cd '%s' && { %s; }", path_test, command);
    fflush(stdout);
    return system(cmd);
}

PRIVATE hgobj create_store(const char *name, BOOL master, const char *journal_directory, json_int_t max_bytes, hgobj yuno)
{
    hgobj store = gobj_create_service(name, C_TRANGER, json_pack("{s:s, s:s, s:b, s:i, s:s, s:i, s:I}",
        "path", path_test,
        "database", STORE_NAME,
        "master", master,
        "on_critical_error", 0,
        "journal_directory", journal_directory,
        "journal_period", 100,
        "journal_max_bytes", max_bytes
    ), yuno);
    if(master) {
        tranger2_create_topic(gobj_read_pointer_attr(store, "tranger"),
            TOPIC_NAME, "id", "", NULL, sf_string_key, NULL, NULL);
    }
    return store;
}

PRIVATE void add_records(hgobj store, const char *key, int n)
{
    json_t *tranger = gobj_read_pointer_attr(store, "tranger");
    for(int i = 0; i < n; i++) {
        md2_record_ex_t md = {0};
        if(tranger2_append_record(tranger, TOPIC_NAME, BASE_T, 0, &md,
                json_pack("{s:s, s:i}", "id", key, "v", i)) < 0) {
            check_int("an append", -1, 0);
        }
    }
}

/***************************************************************************
 *  A field of journal-info. -99: it is not there
 ***************************************************************************/
PRIVATE json_int_t info(hgobj store, const char *path)
{
    json_t *jn_resp = gobj_command(store, "journal-info", json_object(), store);
    json_t *jn_data = json_object_get(jn_resp, "data");
    json_int_t value = -99;
    json_t *jn_value = kw_get_dict_value(0, jn_data, path, 0, 0);
    if(json_is_integer(jn_value)) {
        value = json_integer_value(jn_value);
    }
    JSON_DECREF(jn_resp)
    return value;
}

PRIVATE BOOL last_failure_has(hgobj store, const char *text)
{
    json_t *jn_resp = gobj_command(store, "journal-info", json_object(), store);
    BOOL has = strstr(kw_get_str(0, jn_resp, "data`last_failure`comment", "", 0), text)? TRUE: FALSE;
    JSON_DECREF(jn_resp)
    return has;
}

PRIVATE BOOL has_journal(hgobj store)
{
    return info(store, "journal`epoch") > 0;
}

/***************************************************************************
 *  Run the loop until the list of the files is whole, five seconds at most
 ***************************************************************************/
PRIVATE void wait_base(hgobj store)
{
    uint64_t timeout = start_msectimer(5000);
    while(info(store, "journal`base_round") < 0 && !test_msectimer(timeout)) {
        run_loop(10);
    }
    check_int("the list is whole", info(store, "journal`base_round") >= 0, TRUE);
}

PRIVATE int alerts(hgobj yuno, const char *in_detail)
{
    int n = 0;
    int idx; json_t *jn_alert;
    json_array_foreach(gobj_read_json_attr(yuno, "alerts"), idx, jn_alert) {
        if(strcmp(kw_get_str(0, jn_alert, "why", "", 0), "journal_failed") == 0 &&
                strstr(kw_get_str(0, jn_alert, "detail", "", 0), in_detail)) {
            n++;
        }
    }
    return n;
}

/***************************************************************************
 *              Test
 ***************************************************************************/
PRIVATE void do_test(hgobj yuno)
{
    build_path(path_test, sizeof(path_test), getenv("HOME"), "tests_yuneta", DATABASE, NULL);
    build_path(path_journals, sizeof(path_journals), path_test, "journals", NULL);
    rmrdir(path_test);
    mkrdir(path_journals, 02770);

    /*----------------------------------*/
    hgobj store = create_store("store", TRUE, "", BIG, yuno);
    gobj_start(store);
    for(int i = 0; i < 50; i++) {
        char key[32];
        snprintf(key, sizeof(key), "K%d", i);
        add_records(store, key, 2);
    }
    check_int("1. no timer", gobj_child_size(store), 0);
    check_int("1. no journal", has_journal(store), FALSE);
    check_int("1. nor its files", in_root("test -z \"$(ls -A journals)\""), 0);
    gobj_stop(store);
    gobj_destroy(store);

    /*----------------------------------*/
    store = create_store("store", TRUE, path_journals, BIG, yuno);
    short_slices = TRUE;
    slices = 0;
    gobj_start(store);
    check_int("2. it began", has_journal(store), TRUE);
    check_int("2. the list is not made in the start", info(store, "journal`base_round"), -1);
    run_loop(30);
    add_records(store, "MEANWHILE", 3);
    run_loop(250);
    check_int("2. the rounds go on while the list is made", info(store, "journal`round"), 1);
    check_int("2. and it is not whole", info(store, "journal`base_round"), -1);
    check_int("2. in slices", slices > 10, TRUE);
    short_slices = FALSE;
    wait_base(store);
    check_int("2. its files", info(store, "journal`files") > 100, TRUE);
    run_loop(150);
    waits = 0;
    json_int_t round = info(store, "journal`round");
    run_loop(400);
    check_int("2. nobody writes: no timer", waits, 0);
    check_int("2. nor a round", info(store, "journal`round"), round);
    add_records(store, "K1", 5);
    add_records(store, "K2", 5);
    check_int("2. the timer of the round", waits, 1);
    check_int("2. it did not end yet", info(store, "journal`round"), round);
    run_loop(250);
    check_int("2. one round", info(store, "journal`round"), round + 1);
    check_int("2. its files", info(store, "journal`round_files"), 4);
    check_int("2. no alert", alerts(yuno, ""), 0);

    /*----------------------------------*/
    json_int_t epoch = info(store, "journal`epoch");
    add_records(store, "K3", 1);
    gobj_stop(store);
    check_int("5. a stop ends the round", in_root(
        "grep -q '\"round\":3,' journals/" STORE_NAME "/*/000001.rounds"), 0);
    check_int("5. stopped, no journal", has_journal(store), FALSE);
    gobj_start(store);
    wait_base(store);
    check_int("5. another epoch", info(store, "journal`epoch") > epoch, TRUE);
    check_int("5. only that one", in_root("test $(ls journals/" STORE_NAME " | wc -l) = 2"), 0);
    gobj_stop(store);
    gobj_destroy(store);

    /*----------------------------------*/
    in_root("mv journals away");
    store = create_store("store", TRUE, path_journals, BIG, yuno);
    gobj_start(store);
    check_int("3. it has none", has_journal(store), FALSE);
    check_int("3. the alert", alerts(yuno, "journal_directory cannot be resolved"), 1);
    check_int("3. journal-info says why", last_failure_has(store, "journal_directory cannot be resolved"), TRUE);
    add_records(store, "K4", 1);
    run_loop(150);
    check_int("3. one alert", alerts(yuno, ""), 1);
    in_root("mv away journals");
    try_now();
    run_loop(50);
    check_int("3. it began", has_journal(store), TRUE);
    wait_base(store);
    run_loop(50);
    check_int("3. the alert is over", alerts(yuno, ""), 0);

    /*----------------------------------*/
    in_root("mv journals away");
    add_records(store, "K5", 1);
    run_loop(150);
    check_int("4. it ended", has_journal(store), FALSE);
    check_int("4. the alert", alerts(yuno, "The journal of the store cannot be written"), 1);
    check_int("4. the failure", info(store, "last_failure`epoch") > 0, TRUE);
    check_int("4. and why", last_failure_has(store, "The journal of the store cannot be written"), TRUE);
    add_records(store, "K6", 1);    // the store goes on: it looks at each append
    in_root("mv away journals");
    try_now();
    wait_base(store);
    run_loop(50);
    check_int("4. it works again", alerts(yuno, ""), 0);
    gobj_stop(store);
    gobj_destroy(store);

    /*----------------------------------*/
    store = create_store("store", TRUE, path_journals, 0, yuno);
    short_epochs = TRUE;
    gobj_start(store);
    check_int("6. never an epoch for each round", max_bytes_asked, 1024*1024);
    wait_base(store);
    epoch = info(store, "journal`epoch");
    for(int i = 0; i < 30; i++) {
        char key[32];
        snprintf(key, sizeof(key), "K%d", i);
        add_records(store, key, 1);
    }
    run_loop(250);
    check_int("6. another epoch", info(store, "journal`epoch") > epoch, TRUE);
    wait_base(store);
    check_int("6. the two", in_root("test $(ls journals/" STORE_NAME " | wc -l) = 3"), 0);
    short_epochs = FALSE;

    /*----------------------------------*/
    hgobj replica = create_store("replica", FALSE, path_journals, BIG, yuno);
    gobj_start(replica);
    check_int("7. a replica has no timer", gobj_child_size(replica), 0);
    check_int("7. nor a journal", has_journal(replica), FALSE);
    check_int("7. no alert", alerts(yuno, ""), 0);
    gobj_stop(replica);
    gobj_destroy(replica);
    gobj_stop(store);
    gobj_destroy(store);

    /*----------------------------------*/
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_test, STORE_NAME, NULL);
    in_root("rm -rf journals/" STORE_NAME);
    store = gobj_create_service("store", C_TRANGER, json_pack("{s:s, s:b, s:i, s:s}",
        "path", path,
        "master", 1,
        "on_critical_error", 0,
        "journal_directory", path_journals
    ), yuno);
    gobj_start(store);
    wait_base(store);
    check_int("8. a store with no database", in_root("test -f journals/" STORE_NAME "/store.json"), 0);
    gobj_stop(store);
    gobj_destroy(store);

    if(global_result == 0) {
        rmrdir(path_test);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int run(void)
{
    hgobj yuno = gobj_create_yuno("test", C_YUNO, json_pack("{s:s, s:s}",
        "yuno_role", APP, "yuno_name", ""
    ));
    if(!yuno) {
        return -1;
    }

    set_expected_results(APP,
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "The store has no journal, journal_directory cannot be resolved: it must exist",
            "msg", "Alert: somebody has to look at it",
            "msg", "The journal of the store cannot be written, its mark cannot be made",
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
