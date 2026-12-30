/****************************************************************************
 *          test_c_tranger_copy.c
 *
 *  The copies of the store of C_TRANGER: the attributes copy_directory,
 *  copies_kept and copy_at, and the commands copy-store, list-copies and
 *  delete-copy. What a copy is, and that it is coherent, has its own test,
 *  tests/c/timeranger2/test_store_copy.c.
 *
 *      1. With nothing configured there is no timer, and copy-store is
 *         refused.
 *      2. copy-store answers at once, and the yuno works meanwhile. The copy
 *         ends in the loop, list-copies says it, and its restore has the
 *         records. A second one while it is on is refused. copies_kept.
 *      3. delete-copy: its files go too. One that is not there is refused.
 *      4. copy_at: the copy of a time that passed is made after the start,
 *         and not again after another start. A copy older than that time is
 *         one missed. A time that is not one is said.
 *      5. A copy that fails raises an alert, with the cause, once. The next
 *         good one ends it.
 *      6. A replica and a stopped service.
 *      7. A stop in the middle: no copy, and the next one removes what it
 *         left.
 *      8. A store given by its path alone, with no `database`, as the one of
 *         every treedb is: copy_at makes ONE copy, and the commands and the
 *         alert know its name. In 7.39.0 they looked for the copies in
 *         copy_directory itself, so there was never one, and the next copy
 *         began as the last ended.
 *      9. Two stores with a database of the same name in one copy_directory:
 *         the second one does not list the copy of the first, nor deletes it,
 *         nor takes it for its last one.
 *
 *  The C_TRANGER is a service of a C_YUNO, whose loop is run by hand. The
 *  waits of the timer over 100 ms are of 100 ms (__wrap_set_timeout0()). In 7
 *  the time of a slice is over at once, so the copy is still on at the stop.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <time.h>

#include <yunetas.h>
#include <testing.h>

#define APP         "test_c_tranger_copy"
#define DATABASE    "tr_c_tranger_copy"
#define STORE_NAME  "c_tranger_copy_db"
#define TOPIC_NAME  "tracks"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE char path_test[PATH_MAX];       // ~/tests_yuneta/c_tranger_copy
PRIVATE char path_copies[PATH_MAX];
PRIVATE int long_waits = 0;             // the timer set for more than 100 ms
PRIVATE BOOL short_slices = FALSE;
PRIVATE BOOL in_short_slice = FALSE;

/***************************************************************
 *              Prototypes
 ***************************************************************/
void __real_set_timeout0(hgobj gobj, json_int_t msec);
void __wrap_set_timeout0(hgobj gobj, json_int_t msec);
int __real_tranger2_copy_step(tranger2_copy_t *job, int max_ms);
int __wrap_tranger2_copy_step(tranger2_copy_t *job, int max_ms);
uint64_t __real_start_msectimer(uint64_t milliseconds);
uint64_t __wrap_start_msectimer(uint64_t milliseconds);

uint64_t __wrap_start_msectimer(uint64_t milliseconds)
{
    return in_short_slice? 1: __real_start_msectimer(milliseconds);     // 1: over since long ago
}

int __wrap_tranger2_copy_step(tranger2_copy_t *job, int max_ms)
{
    in_short_slice = short_slices;
    int more = __real_tranger2_copy_step(job, max_ms);
    in_short_slice = FALSE;
    return more;
}

void __wrap_set_timeout0(hgobj gobj, json_int_t msec)
{
    if(msec > 100) {
        long_waits++;
        msec = 100;
    }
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

PRIVATE int in_root(const char *command)
{
    char cmd[PATH_MAX + 1024];
    snprintf(cmd, sizeof(cmd), "cd '%s' && { %s; }", path_test, command);
    fflush(stdout);
    return system(cmd);
}

PRIVATE hgobj create_store_in(const char *path, const char *name, BOOL master, const char *copy_directory, int copies_kept, const char *copy_at, hgobj yuno)
{
    return gobj_create_service(name, C_TRANGER, json_pack("{s:s, s:s, s:b, s:i, s:s, s:i, s:s}",
        "path", path,
        "database", STORE_NAME,
        "master", master,
        "on_critical_error", 0,
        "copy_directory", copy_directory,
        "copies_kept", copies_kept,
        "copy_at", copy_at
    ), yuno);
}

PRIVATE hgobj create_store(const char *name, BOOL master, const char *copy_directory, int copies_kept, const char *copy_at, hgobj yuno)
{
    return create_store_in(path_test, name, master, copy_directory, copies_kept, copy_at, yuno);
}

PRIVATE hgobj create_store_by_path(const char *copy_at, hgobj yuno)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_test, STORE_NAME, NULL);
    return gobj_create_service("store", C_TRANGER, json_pack("{s:s, s:b, s:i, s:s, s:i, s:s}",
        "path", path,
        "master", 1,
        "on_critical_error", 0,
        "copy_directory", path_copies,
        "copies_kept", 2,
        "copy_at", copy_at
    ), yuno);
}

PRIVATE void add_records(hgobj store, const char *key, int n)
{
    json_t *tranger = gobj_read_pointer_attr(store, "tranger");
    if(!tranger2_topic(tranger, TOPIC_NAME)) {
        check_int("the topic", -1, 0);
    }
    for(int i = 0; i < n; i++) {
        md2_record_ex_t md = {0};
        if(tranger2_append_record(tranger, TOPIC_NAME, BASE_T, 0, &md,
                json_pack("{s:s, s:i}", "id", key, "v", i)) < 0) {
            check_int("an append", -1, 0);
        }
    }
}

PRIVATE int command(hgobj store, const char *cmd, json_t *kw)
{
    json_t *jn_resp = gobj_command(store, cmd, kw, store);
    int result = (int)kw_get_int(0, jn_resp, "result", -99, KW_REQUIRED);
    const char *comment = kw_get_str(0, jn_resp, "comment", "", 0);
    printf("     %s -> %d %s\n", cmd, result, comment);
    JSON_DECREF(jn_resp)
    return result;
}

PRIVATE json_t *list_copies(hgobj store)
{
    json_t *jn_resp = gobj_command(store, "list-copies", json_object(), store);
    json_t *jn_data = json_incref(json_object_get(jn_resp, "data"));
    JSON_DECREF(jn_resp)
    return jn_data;
}

PRIVATE int n_copies(hgobj store)
{
    json_t *jn_data = list_copies(store);
    int n = (int)json_array_size(json_object_get(jn_data, "copies"));
    JSON_DECREF(jn_data)
    return n;
}

/***************************************************************************
 *  Run the loop until the copy that is on ends, five seconds at most
 ***************************************************************************/
PRIVATE void wait_copy(hgobj store)
{
    uint64_t timeout = start_msectimer(5000);
    BOOL working = TRUE;
    while(working && !test_msectimer(timeout)) {
        run_loop(10);
        json_t *jn_data = list_copies(store);
        working = json_is_object(json_object_get(jn_data, "working"));
        JSON_DECREF(jn_data)
    }
    check_int("the copy ends", working, FALSE);
}

PRIVATE int alerts(hgobj yuno, const char *in_detail)
{
    int n = 0;
    int idx; json_t *jn_alert;
    json_array_foreach(gobj_read_json_attr(yuno, "alerts"), idx, jn_alert) {
        if(strcmp(kw_get_str(0, jn_alert, "why", "", 0), "store_copy_failed") == 0 &&
                strstr(kw_get_str(0, jn_alert, "detail", "", 0), in_detail)) {
            n++;
        }
    }
    return n;
}

/***************************************************************************
 *  The local time of `minutes` from now, "HH:MM"
 ***************************************************************************/
PRIVATE const char *at_minutes(int minutes)
{
    static char at[16];
    time_t t = time(NULL) + minutes*60;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(at, sizeof(at), "%H:%M", &tm);
    return at;
}

/***************************************************************************
 *              Test
 ***************************************************************************/
PRIVATE void do_test(hgobj yuno)
{
    char path[PATH_MAX];
    build_path(path_test, sizeof(path_test), getenv("HOME"), "tests_yuneta", DATABASE, NULL);
    build_path(path_copies, sizeof(path_copies), path_test, "copies", NULL);
    rmrdir(path_test);
    mkrdir(path_copies, 02770);

    /*----------------------------------*/
    hgobj store = create_store("store", TRUE, "", 1, "", yuno);
    json_t *tranger = gobj_read_pointer_attr(store, "tranger");
    tranger2_create_topic(tranger, TOPIC_NAME, "id", "", NULL, sf_string_key, NULL, NULL);
    gobj_start(store);
    for(int i = 0; i < 300; i++) {
        char key[32];
        snprintf(key, sizeof(key), "K%d", i);
        add_records(store, key, 2);
    }
    check_int("1. no timer", gobj_child_size(store), 0);
    check_int("1. copy-store with no copy_directory", command(store, "copy-store", json_object()), -1);
    check_int("1. delete-copy with no copy_directory",
        command(store, "delete-copy", json_pack("{s:s}", "copy_id", "1")), -1);
    check_int("1. no copies", n_copies(store), 0);
    check_int("1. nor a timer now", gobj_child_size(store), 0);
    gobj_stop(store);
    gobj_destroy(store);

    /*----------------------------------*/
    store = create_store("store", TRUE, path_copies, 2, "", yuno);
    gobj_start(store);
    check_int("2. no timer until a copy is asked", gobj_child_size(store), 0);
    check_int("2. copy-store", command(store, "copy-store", json_object()), 0);
    json_t *jn_data = list_copies(store);
    check_int("2. it is on", json_is_object(json_object_get(jn_data, "working")), TRUE);
    check_int("2. there is none yet", json_array_size(json_object_get(jn_data, "copies")), 0);
    JSON_DECREF(jn_data)
    check_int("2. another one", command(store, "copy-store", json_object()), -1);
    add_records(store, "MEANWHILE", 1);
    wait_copy(store);
    add_records(store, "LATER", 1);

    jn_data = list_copies(store);
    json_t *jn_copy = json_array_get(json_object_get(jn_data, "copies"), 0);
    check_int("2. the copy", json_array_size(json_object_get(jn_data, "copies")), 1);
    check_int("2. it did not fail", kw_get_bool(0, jn_data, "last`failed", 1, KW_REQUIRED), FALSE);
    check_int("2. the last one is it", strcmp(kw_get_str(0, jn_data, "last`copy_id", "", KW_REQUIRED),
        kw_get_str(0, jn_copy, "copy_id", "x", KW_REQUIRED)), 0);
    build_path(path, sizeof(path), path_test, "restored", NULL);
    json_t *jn_manifest = tranger2_restore_copy(0, kw_get_str(0, jn_copy, "path", "", KW_REQUIRED), path);
    check_int("2. the restore", jn_manifest? 0: -1, 0);
    JSON_DECREF(jn_manifest)
    JSON_DECREF(jn_data)
    check_int("2. its keys", in_root("test $(ls restored/tracks/keys | wc -l) = 301"), 0);
    check_int("2. the one of meanwhile", in_root("test -d restored/tracks/keys/MEANWHILE"), 0);

    for(int i = 0; i < 2; i++) {
        check_int("2. more copies", command(store, "copy-store", json_object()), 0);
        wait_copy(store);
    }
    check_int("2. copies_kept", n_copies(store), 2);

    /*----------------------------------*/
    jn_data = list_copies(store);
    const char *copy_id = kw_get_str(0,
        json_array_get(json_object_get(jn_data, "copies"), 0), "copy_id", "", KW_REQUIRED);
    check_int("3. delete-copy", command(store, "delete-copy", json_pack("{s:s}", "copy_id", copy_id)), 0);
    check_int("3. it is not there", n_copies(store), 1);
    check_int("3. again", command(store, "delete-copy", json_pack("{s:s}", "copy_id", copy_id)), -1);
    check_int("3. with no id", command(store, "delete-copy", json_object()), -1);
    check_int("3. a copy while its files go", command(store, "copy-store", json_object()), 0);
    JSON_DECREF(jn_data)
    run_loop(300);
    wait_copy(store);
    check_int("3. the two copies", n_copies(store), 2);
    check_int("3. and no file of the one deleted", in_root("test $(ls -A copies/" STORE_NAME " | wc -l) = 3"), 0);
    gobj_stop(store);
    gobj_destroy(store);

    /*----------------------------------*/
    in_root("rm -rf copies/" STORE_NAME "");
    store = create_store("store", TRUE, path_copies, 1, at_minutes(-2), yuno);
    gobj_start(store);
    check_int("4. not in the start", n_copies(store), 0);
    run_loop(300);
    wait_copy(store);
    check_int("4. the one that was missed", n_copies(store), 1);
    jn_data = list_copies(store);
    json_int_t next_t = kw_get_int(0, jn_data, "next_t", 0, KW_REQUIRED);
    check_int("4. the next one is tomorrow",
        next_t > time(NULL) + 22*60*60 && next_t < time(NULL) + 26*60*60, TRUE);
    char first_id[32];
    snprintf(first_id, sizeof(first_id), "%s", kw_get_str(0, jn_data, "last`copy_id", "", KW_REQUIRED));
    JSON_DECREF(jn_data)
    long_waits = 0;
    run_loop(400);
    check_int("4. it waits", long_waits > 0, TRUE);
    gobj_stop(store);
    gobj_start(store);
    run_loop(400);
    jn_data = list_copies(store);
    check_int("4. no other one after another start", strcmp(first_id, kw_get_str(0,
        json_array_get(json_object_get(jn_data, "copies"), 0), "copy_id", "", KW_REQUIRED)), 0);
    JSON_DECREF(jn_data)
    gobj_stop(store);
    gobj_destroy(store);

    in_root("sed -i 's/\"t\": [0-9]*/\"t\": 1000000000/' copies/" STORE_NAME "/*/manifest.json");
    store = create_store("store", TRUE, path_copies, 1, at_minutes(3), yuno);
    gobj_start(store);
    run_loop(300);
    wait_copy(store);
    jn_data = list_copies(store);
    check_int("4. a copy too old", strcmp(first_id, kw_get_str(0,
        json_array_get(json_object_get(jn_data, "copies"), 0), "copy_id", "", KW_REQUIRED)) != 0, TRUE);
    next_t = kw_get_int(0, jn_data, "next_t", 0, KW_REQUIRED);
    check_int("4. the next one is today", next_t > time(NULL) && next_t <= time(NULL) + 3*60, TRUE);
    JSON_DECREF(jn_data)
    gobj_stop(store);
    gobj_destroy(store);

    const char *bad[] = {"25:00", "7:30", "aa:bb"};
    for(size_t i = 0; i < ARRAY_SIZE(bad); i++) {
        store = create_store("store", TRUE, path_copies, 1, bad[i], yuno);
        gobj_start(store);
        check_int("4. a time that is not one", gobj_child_size(store), 0);
        gobj_stop(store);
        gobj_destroy(store);
    }

    /*----------------------------------*/
    in_root("mv copies away");
    store = create_store("store", TRUE, path_copies, 1, at_minutes(-2), yuno);
    gobj_start(store);
    check_int("5. no alert", alerts(yuno, ""), 0);
    run_loop(500);
    check_int("5. the alert", alerts(yuno, "copy_directory cannot be resolved"), 1);
    check_int("5. by command", command(store, "copy-store", json_object()), -1);
    in_root("mkdir copies");
    check_int("5. there it is", command(store, "copy-store", json_object()), 0);
    wait_copy(store);
    check_int("5. a copy", n_copies(store), 1);
    check_int("5. the alert is over", alerts(yuno, ""), 0);

    /*----------------------------------*/
    hgobj replica = create_store("replica", FALSE, path_copies, 1, at_minutes(-2), yuno);
    gobj_start(replica);
    check_int("6. a replica has no timer", gobj_child_size(replica), 0);
    check_int("6. nor makes a copy", command(replica, "copy-store", json_object()), -1);
    check_int("6. it lists them", n_copies(replica), 1);
    gobj_stop(replica);
    gobj_destroy(replica);

    /*----------------------------------*/
    short_slices = TRUE;
    check_int("7. a copy", command(store, "copy-store", json_object()), 0);
    run_loop(200);
    check_int("7. it is on", in_root("ls -d copies/" STORE_NAME "/.new-* >/dev/null"), 0);
    gobj_stop(store);
    short_slices = FALSE;
    check_int("7. stopped: refused", command(store, "copy-store", json_object()), -1);
    check_int("7. what is left", in_root("ls -d copies/" STORE_NAME "/.new-* >/dev/null"), 0);
    check_int("7. it is not a copy", n_copies(store), 1);
    gobj_start(store);
    check_int("7. another one", command(store, "copy-store", json_object()), 0);
    wait_copy(store);
    check_int("7. nothing is left", in_root("test $(ls -A copies/" STORE_NAME " | wc -l) = 2"), 0);
    gobj_stop(store);
    gobj_destroy(store);

    /*----------------------------------*/
    in_root("rm -rf copies/" STORE_NAME "");
    store = create_store_by_path(at_minutes(-2), yuno);
    gobj_start(store);
    run_loop(300);
    wait_copy(store);
    check_int("8. the copy of a store with no database", n_copies(store), 1);
    jn_data = list_copies(store);
    snprintf(first_id, sizeof(first_id), "%s", kw_get_str(0, jn_data, "last`copy_id", "", KW_REQUIRED));
    JSON_DECREF(jn_data)
    run_loop(1000);
    jn_data = list_copies(store);
    check_int("8. and no other one", strcmp(first_id, kw_get_str(0, jn_data, "last`copy_id", "", KW_REQUIRED)), 0);
    check_int("8. nor one on", json_is_object(json_object_get(jn_data, "working")), FALSE);
    JSON_DECREF(jn_data)
    check_int("8. delete-copy", command(store, "delete-copy", json_pack("{s:s}", "copy_id", first_id)), 0);
    check_int("8. it is not there", n_copies(store), 0);
    gobj_stop(store);
    in_root("mv copies away2");
    gobj_start(store);
    run_loop(500);
    check_int("8. an alert", alerts(yuno, "copy_directory cannot be resolved"), 1);
    json_t *jn_alert = json_array_get(gobj_read_json_attr(yuno, "alerts"), 0);
    check_int("8. it names the store", strcmp(kw_get_str(0, jn_alert, "id", "", 0), STORE_NAME), 0);
    gobj_stop(store);
    check_int("8. it ends with the store", alerts(yuno, ""), 0);
    gobj_destroy(store);

    /*----------------------------------*/
    in_root("mv away2 copies; rm -rf copies/" STORE_NAME "; mkdir -p other");
    store = create_store("store", TRUE, path_copies, 1, "", yuno);
    gobj_start(store);
    check_int("9. the copy of the first store", command(store, "copy-store", json_object()), 0);
    wait_copy(store);
    jn_data = list_copies(store);
    snprintf(first_id, sizeof(first_id), "%s", kw_get_str(0, jn_data, "last`copy_id", "", KW_REQUIRED));
    JSON_DECREF(jn_data)
    gobj_stop(store);
    gobj_destroy(store);

    build_path(path, sizeof(path), path_test, "other", NULL);
    store = create_store_in(path, "store", TRUE, path_copies, 1, at_minutes(-2), yuno);
    gobj_start(store);
    check_int("9. the second one lists none", n_copies(store), 0);
    check_int("9. nor deletes it", command(store, "delete-copy", json_pack("{s:s}", "copy_id", first_id)), -1);
    run_loop(300);
    check_int("9. its copy is refused, and it has an alert", alerts(yuno, "are of another store"), 1);
    check_int("9. the first one has its copy",
        in_root("test $(ls copies/" STORE_NAME "/*/manifest.json | wc -l) = 1"), 0);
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
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "copy_at is a time of the day, \"HH:MM\": the store has no copy each day",
            "msg", "copy_at is a time of the day, \"HH:MM\": the store has no copy each day",
            "msg", "copy_at is a time of the day, \"HH:MM\": the store has no copy each day",
            "msg", "Cannot copy the store, copy_directory cannot be resolved: it must exist",
            "msg", "Alert: somebody has to look at it",
            "msg", "Cannot copy the store, copy_directory cannot be resolved: it must exist",
            "msg", "Cannot copy the store, copy_directory cannot be resolved: it must exist",
            "msg", "Alert: somebody has to look at it",
            "msg", "Cannot copy the store, the copies of this directory are of another store: give each store its copy_directory",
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
