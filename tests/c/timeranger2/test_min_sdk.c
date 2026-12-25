/****************************************************************************
 *          test_min_sdk.c
 *
 *  A store says which SDK can open it: `__timeranger2__.min_sdk`, with
 *  `min_read_version` and `min_write_version`.
 *
 *      1. a plain store has no such file: any SDK opens it.
 *      2. a master with keys writes it (7.36.0), also with keys that only
 *         read. The next open knows it, a replica too.
 *      3. the first compressed file writes it, before the file is there. With
 *         the file of the versions impossible to write, no file is
 *         compressed.
 *      4. a store compressed by an SDK that did not write it (7.36, 7.37)
 *         gets it when a master reads a compressed file, and not from a
 *         replica.
 *         Who opened the store is told each time the versions go up
 *         (tranger2_set_min_sdk_callback()), in 2, 3 and 4: a replica, never.
 *      5. a store that a newer SDK must write: a master is refused, with
 *         nothing written and the lock free, and a replica reads.
 *      6. a store that a newer SDK must read: a replica is refused too.
 *      7. the versions only go up.
 *      8. a damaged file is an ERROR, the store opens, and the next use of a
 *         format writes it again.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_min_sdk"
#define DATABASE    "tr_min_sdk"
#define TOPIC_NAME  "topic_min_sdk"
#define DAY1        946684800   // 2000-01-01
#define RECORDS     200
#define MARKER      "__timeranger2__.min_sdk"
#define KEY_1       "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"

#define MSG_TOO_OLD     "This SDK is too old for this store: not opened"
#define MSG_NOW_NEEDS   "An SDK older than this cannot open the store from now on"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];
PRIVATE char path_marker[PATH_MAX];

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE json_t *startup(BOOL master)
{
    return tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", 0,
        "filename_mask", "%Y-%m-%d"
    ), 0);
}

PRIVATE int set_keys(json_t *tranger, BOOL encrypt)
{
    return tranger2_set_keys(tranger, json_pack("{s:b, s:{s:s}}",
        "encrypt", encrypt,
        "keys", "1", KEY_1
    ));
}

/*  A new store with a day of records, not open. Said by nobody.  */
PRIVATE int new_store(void)
{
    set_expected_results("setup", NULL, NULL, NULL, 0);
    rmrdir(path_database);
    json_t *tranger = startup(TRUE);
    int ret = 0;
    if(!tranger || !tranger2_create_topic(
            tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key,
            json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "text", ""),
            0)) {
        printf("%sERROR%s --> cannot create the store\n", On_Red BWhite, Color_Off);
        ret = -1;
    }
    for(int i = 0; i < RECORDS && ret == 0; i++) {
        md2_record_ex_t md = {0};
        ret = tranger2_append_record(tranger, TOPIC_NAME, (uint64_t)(DAY1 + i), 0, &md,
            json_pack("{s:s, s:I, s:s}", "id", "A", "tm", (json_int_t)(DAY1 + i),
                "text", "the same text in each record, to be compressed"));
    }
    if(tranger) {
        tranger2_shutdown(tranger);
    }
    discard_expected_results();

    char command[2*PATH_MAX];       // a file written now is not an old one
    snprintf(command, sizeof(command),
        "find '%s/%s/keys' -type f -exec touch -d '2001-01-01' {} +", path_database, TOPIC_NAME);
    ret += system(command) == 0? 0: -1;
    return ret;
}

PRIVATE int expect(const char *what, const char *found, const char *expected)
{
    if(strcmp(found, expected) != 0) {
        printf("%sERROR%s --> %s: [%s], expected [%s]\n",
            On_Red BWhite, Color_Off, what, found, expected);
        return -1;
    }
    return 0;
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

/*  "<min_read_version> <min_write_version>" of the file, "" with no file  */
PRIVATE int expect_marker(const char *what, const char *expected)
{
    char found[NAME_MAX] = "";
    json_error_t error;
    json_t *jn_marker = json_load_file(path_marker, 0, &error);
    if(jn_marker) {
        snprintf(found, sizeof(found), "%s %s",
            kw_get_str(0, jn_marker, "min_read_version", "?", 0),
            kw_get_str(0, jn_marker, "min_write_version", "?", 0));
        JSON_DECREF(jn_marker)
    } else if(access(path_marker, F_OK) == 0) {
        snprintf(found, sizeof(found), "damaged");
    }
    return expect(what, found, expected);
}

PRIVATE int write_marker(const char *content)
{
    int fd = open(path_marker, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0660);
    size_t len = strlen(content);
    int ret = (fd >= 0 && write(fd, content, len) == (ssize_t)len)? 0: -1;
    if(fd >= 0) {
        close(fd);
    }
    return ret;
}

PRIVATE BOOL file_is_there(const char *name)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_database, TOPIC_NAME, "keys", "A", name, NULL);
    return access(path, F_OK) == 0? TRUE: FALSE;
}

/*  The files compressed, -1: the job was refused or failed  */
PRIVATE int compress(json_t *tranger)
{
    json_t *jn_report = tranger2_compress_key_files(tranger, TOPIC_NAME, "", DAY1 + 10*24*60*60);
    int files = (!jn_report || kw_get_bool(0, jn_report, "failed", 0, 0))?
        -1: (int)kw_get_int(0, jn_report, "files", -1, KW_REQUIRED);
    JSON_DECREF(jn_report)
    return files;
}

/*  The callback of tranger2_set_min_sdk_callback()  */
PRIVATE void on_min_sdk(json_t *tranger, void *user_data)
{
    if(strcmp(tranger2_min_sdk_version(tranger, TRUE), "7.36.0") == 0) {    // the new one already
        (*(int *)user_data)++;
    }
}

PRIVATE int records_read;
PRIVATE int on_record(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    records_read += json_object_size(record) > 1? 1: 0;
    JSON_DECREF(record)
    return 0;
}

PRIVATE int read_all(json_t *tranger)
{
    records_read = 0;
    json_t *list = tranger2_open_list(
        tranger,
        TOPIC_NAME,
        json_pack("{s:I, s:I}",
            "to_rowid", (json_int_t)-1,     // not realtime
            "load_record_callback", (json_int_t)(size_t)on_record
        ),
        json_object(), "", FALSE, ""
    );
    if(list) {
        tranger2_close_list(tranger, list);
    }
    return records_read;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int test_formats(void)
{
    int result = 0;
    int told = 0;
    json_t *tranger;

    set_expected_results("1. a plain store", NULL, NULL, NULL, 1);
    tranger = startup(TRUE);
    tranger2_set_min_sdk_callback(tranger, on_min_sdk, &told);
    result += expect("1. to read", tranger2_min_sdk_version(tranger, FALSE), "");
    result += expect("1. to write", tranger2_min_sdk_version(tranger, TRUE), "");
    result += expect_int("1. the records", read_all(tranger), RECORDS);
    result += expect_marker("1. the file", "");
    result += expect_int("1. nobody told", told, 0);
    result += test_json(NULL);

    set_expected_results("2. a store with keys",
        json_pack("[{s:s}]", "msg", MSG_NOW_NEEDS), NULL, NULL, 1);
    result += expect_int("2. the keys", set_keys(tranger, TRUE), 0);
    result += expect_marker("2. the file", "7.36.0 7.36.0");
    result += expect("2. to read", tranger2_min_sdk_version(tranger, FALSE), "7.36.0");
    result += expect("2. to write", tranger2_min_sdk_version(tranger, TRUE), "7.36.0");
    result += expect_int("2. told", told, 1);
    result += expect_int("2. the keys again", set_keys(tranger, TRUE), 0);
    result += expect_int("2. not told again", told, 1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("2. a replica knows it", NULL, NULL, NULL, 1);
    tranger = startup(FALSE);
    result += expect("2. a replica", tranger2_min_sdk_version(tranger, FALSE), "7.36.0");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    result += new_store();
    set_expected_results("2. keys that only read",
        json_pack("[{s:s}]", "msg", MSG_NOW_NEEDS), NULL, NULL, 1);
    tranger = startup(TRUE);
    result += expect_int("2. the keys that only read", set_keys(tranger, FALSE), 0);
    result += expect_marker("2. the file, with keys that only read", "7.36.0 7.36.0");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  A directory with the name of the file of the versions: the rename()
     *  of the new one fails, for root too
     */
    result += new_store();
    mkdir(path_marker, 0770);
    set_expected_results("3. the versions cannot be written", json_pack("[{s:s}, {s:s}, {s:s}]",
        "msg", "Cannot read which SDK can open this store: opened with this one",
        "msg", "Cannot write which SDK can open this store: an older one would open it and damage it",
        "msg", "Compression of the files of a topic stopped, a file cannot be written: the content is where it was"
    ), NULL, NULL, 1);
    tranger = startup(TRUE);
    result += expect_int("3. no file compressed", compress(tranger), -1);
    result += expect_int("3. the content is where it was", file_is_there("2000-01-01.json"), TRUE);
    result += expect_int("3. no compressed file", file_is_there("2000-01-01.zjson"), FALSE);
    result += expect_int("3. the records", read_all(tranger), RECORDS);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    rmdir(path_marker);

    set_expected_results("3. a compressed file",
        json_pack("[{s:s}]", "msg", MSG_NOW_NEEDS), NULL, NULL, 1);
    tranger = startup(TRUE);
    tranger2_set_min_sdk_callback(tranger, on_min_sdk, &told);
    result += expect_int("3. compressed", compress(tranger), 1);
    result += expect_int("3. told", told, 2);
    result += expect_marker("3. the file", "7.36.0 7.36.0");
    result += expect_int("3. the records compressed", read_all(tranger), RECORDS);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    unlink(path_marker);
    set_expected_results("4. compressed by an SDK that did not say it, a replica", NULL, NULL, NULL, 1);
    tranger = startup(FALSE);
    tranger2_set_min_sdk_callback(tranger, on_min_sdk, &told);
    result += expect_int("4. the records in a replica", read_all(tranger), RECORDS);
    result += expect_int("4. a replica is not told", told, 2);
    result += expect_marker("4. a replica writes nothing", "");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("4. the same, a master",
        json_pack("[{s:s}]", "msg", MSG_NOW_NEEDS), NULL, NULL, 1);
    tranger = startup(TRUE);
    tranger2_set_min_sdk_callback(tranger, on_min_sdk, &told);
    result += expect_int("4. the records in a master", read_all(tranger), RECORDS);
    result += expect_marker("4. a master says it", "7.36.0 7.36.0");
    result += expect_int("4. told", told, 3);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    unlink(path_marker);
    set_expected_results("4. with its callback taken away",
        json_pack("[{s:s}]", "msg", MSG_NOW_NEEDS), NULL, NULL, 1);
    tranger = startup(TRUE);
    tranger2_set_min_sdk_callback(tranger, on_min_sdk, &told);
    tranger2_set_min_sdk_callback(tranger, NULL, NULL);
    result += expect_int("4. the records again", read_all(tranger), RECORDS);
    result += expect_int("4. nobody told", told, 3);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

PRIVATE int test_versions(void)
{
    int result = 0;
    json_t *tranger;

    result += new_store();
    write_marker("{\"min_read_version\": \"7.36.0\", \"min_write_version\": \"99.0.0\"}");
    set_expected_results("5. a newer SDK must write it, a master",
        json_pack("[{s:s, s:s, s:s, s:b}]", "msg", MSG_TOO_OLD,
            "min_read_version", "7.36.0", "min_write_version", "99.0.0", "master", 1), NULL, NULL, 1);
    result += expect_int("5. a master is refused", startup(TRUE) == NULL, TRUE);
    result += expect_marker("5. the file is as it was", "7.36.0 99.0.0");
    result += test_json(NULL);

    set_expected_results("5. the same, a replica", NULL, NULL, NULL, 1);
    tranger = startup(FALSE);
    result += expect_int("5. a replica reads", read_all(tranger), RECORDS);
    result += expect("5. to read", tranger2_min_sdk_version(tranger, FALSE), "7.36.0");
    result += expect("5. to write", tranger2_min_sdk_version(tranger, TRUE), "99.0.0");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    write_marker("{\"min_read_version\": \"99.0.0\", \"min_write_version\": \"7.36.0\"}");
    set_expected_results("6. a newer SDK must read it", json_pack("[{s:s, s:b}, {s:s, s:b}]",
        "msg", MSG_TOO_OLD, "master", 0,
        "msg", MSG_TOO_OLD, "master", 1), NULL, NULL, 1);
    result += expect_int("6. a replica is refused", startup(FALSE) == NULL, TRUE);
    result += expect_int("6. a master is refused", startup(TRUE) == NULL, TRUE);
    result += test_json(NULL);

    write_marker("{\"min_read_version\": \"7.35.9\", \"min_write_version\": \"7.37.1\"}");
    set_expected_results("7. the versions only go up",
        json_pack("[{s:s, s:s, s:s}]", "msg", MSG_NOW_NEEDS,
            "min_read_version", "7.36.0", "min_write_version", "7.37.1"), NULL, NULL, 1);
    tranger = startup(TRUE);    // the lock is free: the refused master let it go
    result += expect_int("7. it is the master", json_is_true(json_object_get(tranger, "master")), TRUE);
    result += expect_int("7. the keys", set_keys(tranger, TRUE), 0);
    result += expect_marker("7. the file", "7.36.0 7.37.1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    result += new_store();
    write_marker("");
    set_expected_results("8. a damaged file", json_pack("[{s:s}, {s:s}]",
        "msg", "Cannot read which SDK can open this store: opened with this one",
        "msg", MSG_NOW_NEEDS), NULL, NULL, 1);
    tranger = startup(TRUE);
    result += expect_int("8. the store opens", read_all(tranger), RECORDS);
    result += expect_int("8. the keys", set_keys(tranger, TRUE), 0);
    result += expect_marker("8. written again", "7.36.0 7.36.0");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

PRIVATE int do_test(void)
{
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    build_path(path_marker, sizeof(path_marker), path_database, MARKER, NULL);

    int result = new_store();
    if(result == 0) {
        result += test_formats();
        result += test_versions();
    }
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
