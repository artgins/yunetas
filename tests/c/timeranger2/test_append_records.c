/****************************************************************************
 *          test_append_records.c
 *
 *          tranger2_append_records(): several records in one call.
 *
 *          The rule of the call is that a store written with it is the same
 *          store as one written with tranger2_append_record() record by
 *          record. So each case writes the same records in two stores, "one"
 *          and "batch", and compares the bytes of their files, the cache of
 *          the topic, the metadata of each record and what a realtime list
 *          got.
 *
 *      1. A string key: runs of several keys, records of 5 to 3000 bytes,
 *         600 records of one key (more than one write takes).
 *      2. An integer key, and a topic keyed by rowid.
 *      3. A batch older than what the file has: the same marker of an
 *         out-of-order file.
 *      4. A record with no key in the middle: the ones before it are
 *         appended, that one and the rest are not.
 *      5. An encrypted store: each record is read back. (Its frames have a
 *         random nonce, so their bytes are not compared.)
 *      6. A disk that gets full (RLIMIT_FSIZE, in a child process): the batch
 *         is cut back, its records go one by one, and the count says how many
 *         are in the store, which is a good one.
 *      7. Bad parameters, and an empty list.
 *      8. A process with one descriptor left: the open of a file closes the
 *         others of the topic, also the content the batch just opened.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/resource.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_append_records"
#define TOPIC_NAME  "msgs"
#define DAY1        946684800   // 2000-01-01
#define FILE_ID     "2000-01-01"
#define MAX_RECORDS 1000
#define KEY_1       "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE json_t *jn_fed;     // what the realtime list of the store being written got

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int fail(const char *what, const char *why)
{
    printf("%sERROR%s --> %s: %s\n", On_Red BWhite, Color_Off, what, why);
    return -1;
}

PRIVATE int expect_int(const char *what, json_int_t got, json_int_t expected)
{
    if(got != expected) {
        printf("%sERROR%s --> %s: %" JSON_INTEGER_FORMAT ", expected %" JSON_INTEGER_FORMAT "\n",
            On_Red BWhite, Color_Off, what, got, expected);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A new store with its topic. `cipher`: with keys
 ***************************************************************************/
PRIVATE json_t *new_store(const char *database, system_flag2_t key_type, BOOL cipher)
{
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), path_root, database, NULL)) {
        return NULL;
    }
    rmrdir(path);
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", database,
        "master", 1,
        "on_critical_error", 0,
        "filename_mask", "%Y-%m-%d"
    ), 0);
    if(!tranger) {
        return NULL;
    }
    if(cipher) {
        tranger2_set_keys(tranger, json_pack("{s:{s:s}}", "keys", "1", KEY_1));
    }
    if(!tranger2_create_topic(
            tranger, TOPIC_NAME, key_type == sf_rowid_key? "": "id", "tm", NULL, key_type,
            json_pack("{s:s, s:I}", "id", "", "tm", (json_int_t)0), 0)) {
        tranger2_shutdown(tranger);
        return NULL;
    }
    return tranger;
}

PRIVATE int list_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record      // must be owned
)
{
    json_array_append_new(jn_fed, json_pack("{s:s, s:I, s:I, s:I}",
        "key", key,
        "rowid", rowid,
        "i_rowid", (json_int_t)md_record->rowid,
        "v", kw_get_int(0, record, "v", -1, 0)
    ));
    JSON_DECREF(record)
    return 0;
}

/***************************************************************************
 *  Write the records in a store, one by one or in one call.
 *  Return how many were appended
 ***************************************************************************/
PRIVATE int write_records(
    json_t *tranger,
    BOOL batch,
    uint64_t t,
    md2_record_ex_t *md,
    json_t *jn_records  // not owned
)
{
    json_t *copy = json_deep_copy(jn_records);  // an append changes the record
    if(batch) {
        return tranger2_append_records(tranger, TOPIC_NAME, t, 7, md, copy);
    }
    int idx; json_t *record; int done = 0;
    json_array_foreach(copy, idx, record) {
        if(tranger2_append_record(tranger, TOPIC_NAME, t, 7, &md[idx], json_incref(record)) < 0) {
            break;
        }
        done++;
    }
    JSON_DECREF(copy)
    return done;
}

/***************************************************************************
 *  The same bytes in the files of the two stores?
 ***************************************************************************/
PRIVATE int compare_stores(const char *what, BOOL with_contents)
{
    char cmd[2*PATH_MAX + 200];
    snprintf(cmd, sizeof(cmd), "cd '%s' && diff -r %s one/%s/keys batch/%s/keys",
        path_root, with_contents? "": "-x '*.json' -x '*.md2'", TOPIC_NAME, TOPIC_NAME);
    if(system(cmd) != 0) {
        return fail(what, "the files of the two stores differ");
    }
    return 0;
}

/***************************************************************************
 *  The same records in the two stores, and everything the same after them.
 *  `late`: written after another record, of an hour later
 ***************************************************************************/
PRIVATE int same_store(
    const char *what,
    system_flag2_t key_type,
    BOOL cipher,
    BOOL late,
    int expected,
    json_t *jn_errors,      // owned: what each of the two stores logs
    json_t *jn_records      // owned
)
{
    static md2_record_ex_t md[2][MAX_RECORDS];
    json_t *fed[2] = {0, 0};
    json_t *cache[2] = {0, 0};
    int result = 0;
    int n = (int)json_array_size(jn_records);
    memset(md, 0, sizeof(md));

    for(int batch = 0; batch < 2; batch++) {
        set_expected_results("setup", NULL, NULL, NULL, 0);
        json_t *tranger = new_store(batch? "batch": "one", key_type, cipher);
        if(!tranger) {
            JSON_DECREF(jn_records)
            JSON_DECREF(jn_errors)
            return fail(what, "cannot create the store");
        }
        jn_fed = json_array();
        json_t *list = tranger2_open_list(tranger, TOPIC_NAME,
            json_pack("{s:I}", "load_record_callback", (json_int_t)(uintptr_t)list_callback),
            NULL, "live", FALSE, "");
        if(late) {
            json_t *jn_first = json_pack("[O]", json_array_get(jn_records, 0));
            write_records(tranger, FALSE, DAY1 + 3600, md[batch], jn_first);
            JSON_DECREF(jn_first)
        }
        discard_expected_results();

        set_expected_results(what, json_deep_copy(jn_errors), NULL, NULL, 1);
        result += expect_int(what, write_records(tranger, batch, DAY1, md[batch], jn_records), expected);
        result += test_json(NULL);

        set_expected_results("close", NULL, NULL, NULL, 0);
        cache[batch] = json_deep_copy(json_object_get(tranger2_topic(tranger, TOPIC_NAME), "cache"));
        tranger2_close_list(tranger, list);

        if(cipher) {
            /*  Every record is read back, in a new open of the store  */
            tranger2_shutdown(tranger);
            tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
                "path", path_root, "database", batch? "batch": "one", "master", 1, "on_critical_error", 0), 0);
            tranger2_set_keys(tranger, json_pack("{s:{s:s}}", "keys", "1", KEY_1));
            tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
            json_t *seen = jn_fed;
            jn_fed = json_array();
            list = tranger2_open_list(tranger, TOPIC_NAME,
                json_pack("{s:I}", "load_record_callback", (json_int_t)(uintptr_t)list_callback),
                NULL, "read", FALSE, "");
            result += expect_int("records read back", (json_int_t)json_array_size(jn_fed), expected);
            tranger2_close_list(tranger, list);
            JSON_DECREF(jn_fed)
            jn_fed = seen;
        }
        fed[batch] = jn_fed;
        jn_fed = NULL;
        tranger2_shutdown(tranger);
        discard_expected_results();
    }

    result += compare_stores(what, !cipher);
    if(memcmp(md[0], md[1], sizeof(md2_record_ex_t) * n) != 0) {
        result += fail(what, "the metadata of the records differ");
    }
    if(!json_equal(fed[0], fed[1])) {
        result += fail(what, "the realtime lists did not get the same");
    }
    result += expect_int(what, (json_int_t)json_array_size(fed[1]), expected + (late? 1: 0));
    if(!json_equal(cache[0], cache[1])) {
        result += fail(what, "the caches differ");
    }

    JSON_DECREF(fed[0])
    JSON_DECREF(fed[1])
    JSON_DECREF(cache[0])
    JSON_DECREF(cache[1])
    JSON_DECREF(jn_records)
    JSON_DECREF(jn_errors)
    return result;
}

/***************************************************************************
 *  `n` records in runs of the same key; the size of the text changes
 ***************************************************************************/
PRIVATE json_t *make_records(int n, int run, BOOL int_key)
{
    static char text[3001];
    memset(text, 'x', sizeof(text) - 1);
    json_t *jn_records = json_array();
    for(int i = 0; i < n; i++) {
        int k = (i / run) % 3;
        json_t *record = json_pack("{s:I, s:I, s:s#}",
            "tm", (json_int_t)DAY1 + (i * 7) % 50,      // the tm goes back and forth
            "v", (json_int_t)i,
            "text", text, (i * 37) % 3000
        );
        if(int_key) {
            json_object_set_new(record, "id", json_integer(k + 1));
        } else {
            json_object_set_new(record, "id", json_sprintf("key%d", k));
        }
        json_array_append_new(jn_records, record);
    }
    return jn_records;
}

/***************************************************************************
 *  6. In a child: the files of this process stop at `limit` bytes
 ***************************************************************************/
PRIVATE int test_full_disk(void)
{
    fflush(stdout);
    pid_t pid = fork();
    if(pid == 0) {
        signal(SIGXFSZ, SIG_IGN);
        int result = 0;
        static md2_record_ex_t md[MAX_RECORDS];
        set_expected_results("6. setup", NULL, NULL, NULL, 0);
        json_t *tranger = new_store("batch", sf_string_key, FALSE);
        json_t *jn_records = json_array();
        for(int i = 0; i < 200; i++) {
            json_array_append_new(jn_records, json_pack("{s:s, s:I, s:I}",
                "id", "a", "tm", (json_int_t)DAY1, "v", (json_int_t)(100 + i)));
        }
        discard_expected_results();
        size_t size = strlen("{\"id\":\"a\",\"tm\":946684800,\"v\":100}") + 1;
        struct rlimit rl = {(rlim_t)(size*150 + 5), (rlim_t)(size*150 + 5)};
        if(setrlimit(RLIMIT_FSIZE, &rl) < 0) {
            result += fail("6", "setrlimit() failed");
        }

        set_expected_results("6. the disk gets full in a batch", json_pack("[{s:s}, {s:s}]",
            "msg", "Batch of records not written: it was cut back, and its records are appended one by one",
            "msg", "Cannot append record, short write of its content: the file size limit or the disk is full"
        ), NULL, NULL, 1);
        result += expect_int("6. appended",
            tranger2_append_records(tranger, TOPIC_NAME, DAY1, 0, md, jn_records), 150);
        result += test_json(NULL);
        tranger2_shutdown(tranger);

        set_expected_results("6. the store is a good one", NULL, NULL, NULL, 1);
        tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root, "database", "batch", "master", 1, "on_critical_error", 0), 0);
        jn_fed = json_array();
        tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
        json_t *list = tranger2_open_list(tranger, TOPIC_NAME,
            json_pack("{s:I}", "load_record_callback", (json_int_t)(uintptr_t)list_callback),
            NULL, "read", FALSE, "");
        result += expect_int("6. records in the store", (json_int_t)json_array_size(jn_fed), 150);
        result += expect_int("6. the last one",
            kw_get_int(0, json_array_get(jn_fed, 149), "v", -1, 0), 249);
        tranger2_close_list(tranger, list);
        JSON_DECREF(jn_fed)
        tranger2_shutdown(tranger);
        result += test_json(NULL);
        fflush(stdout);
        _exit(test_exit_code(result));
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return expect_int("6. the child", WIFEXITED(status)? WEXITSTATUS(status): -1, 0);
}

/***************************************************************************
 *  8. In a child: one descriptor is left, so the open of a file closes the
 *  other files of the topic. The records are whole all the same
 ***************************************************************************/
PRIVATE int test_out_of_descriptors(void)
{
    fflush(stdout);
    pid_t pid = fork();
    if(pid == 0) {
        int result = 0;
        static md2_record_ex_t md[MAX_RECORDS];
        json_t *jn_records = make_records(20, 1000, FALSE);
        set_expected_results("8. setup", NULL, NULL, NULL, 0);
        json_t *tranger = new_store("batch", sf_string_key, FALSE);
        result += expect_int("8. first", write_records(tranger, TRUE, DAY1, md, jn_records), 20);
        tranger2_shutdown(tranger);
        tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root, "database", "batch", "master", 1, "on_critical_error", 0), 0);
        tranger2_open_topic(tranger, TOPIC_NAME, FALSE);

        struct rlimit rl;
        getrlimit(RLIMIT_NOFILE, &rl);
        rlim_t soft = rl.rlim_cur;
        int last = dup(0);
        close(last);
        rl.rlim_cur = (rlim_t)last + 1;
        setrlimit(RLIMIT_NOFILE, &rl);
        result += expect_int("8. the batch", write_records(tranger, TRUE, DAY1, md, jn_records), 20);
        rl.rlim_cur = soft;
        setrlimit(RLIMIT_NOFILE, &rl);
        tranger2_shutdown(tranger);
        discard_expected_results();     // it says that it is out of descriptors

        set_expected_results("8. read back", NULL, NULL, NULL, 1);
        tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root, "database", "batch", "master", 1, "on_critical_error", 0), 0);
        tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
        jn_fed = json_array();
        json_t *list = tranger2_open_list(tranger, TOPIC_NAME,
            json_pack("{s:I}", "load_record_callback", (json_int_t)(uintptr_t)list_callback),
            NULL, "read", FALSE, "");
        result += expect_int("8. records", (json_int_t)json_array_size(jn_fed), 40);
        int idx; json_t *jn_record;
        json_array_foreach(jn_fed, idx, jn_record) {
            result += expect_int("8. value", kw_get_int(0, jn_record, "v", -1, 0), idx % 20);
        }
        tranger2_close_list(tranger, list);
        tranger2_shutdown(tranger);
        JSON_DECREF(jn_fed)
        JSON_DECREF(jn_records)
        result += test_json(NULL);
        fflush(stdout);
        _exit(test_exit_code(result));
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return expect_int("8. the child", WIFEXITED(status)? WEXITSTATUS(status): -1, 0);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    const char *home = getenv("HOME");
    if(!build_path(path_root, sizeof(path_root), home? home: "/tmp", "tests_yuneta", "tr_append_records", NULL)) {
        return -1;
    }
    mkrdir(path_root, 02770);

    result += same_store("1. string key, runs of 7", sf_string_key, FALSE, FALSE, 500, NULL,
        make_records(500, 7, FALSE));
    result += same_store("1. string key, no two together", sf_string_key, FALSE, FALSE, 100, NULL,
        make_records(100, 1, FALSE));
    result += same_store("1. one key, more than one write", sf_string_key, FALSE, FALSE, 900, NULL,
        make_records(900, 1000, FALSE));
    result += same_store("2. integer key", sf_int_key, FALSE, FALSE, 200, NULL,
        make_records(200, 20, TRUE));
    result += same_store("2. keyed by rowid", sf_rowid_key, FALSE, FALSE, 200, NULL,
        make_records(200, 20, FALSE));
    result += same_store("3. a batch older than the file", sf_string_key, FALSE, TRUE, 100, NULL,
        make_records(100, 1000, FALSE));

    json_t *jn_records = make_records(30, 1000, FALSE);
    json_object_del(json_array_get(jn_records, 12), "id");
    set_expected_results("4. the message of a record with no key", NULL, NULL, NULL, 0);
    discard_expected_results();
    result += same_store("4. a record with no key", sf_string_key, FALSE, FALSE, 12,
        json_pack("[{s:s}]", "msg", "Cannot append record, no pkey"), jn_records);

    result += same_store("5. encrypted", sf_string_key, TRUE, FALSE, 300, NULL,
        make_records(300, 20, FALSE));
    result += test_full_disk();
    result += test_out_of_descriptors();

    set_expected_results("7. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store("batch", sf_string_key, FALSE);
    discard_expected_results();
    md2_record_ex_t md[1];
    set_expected_results("7. bad parameters", json_pack("[{s:s}, {s:s}]",
        "msg", "Cannot append records, they are not a list or there is no place for their metadata",
        "msg", "Cannot append records, they are not a list or there is no place for their metadata"
    ), NULL, NULL, 1);
    result += expect_int("7. not a list",
        tranger2_append_records(tranger, TOPIC_NAME, 0, 0, md, json_object()), -1);
    result += expect_int("7. no metadata",
        tranger2_append_records(tranger, TOPIC_NAME, 0, 0, NULL, json_array()), -1);
    result += expect_int("7. an empty list",
        tranger2_append_records(tranger, TOPIC_NAME, 0, 0, md, json_array()), 0);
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
