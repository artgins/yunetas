/****************************************************************************
 *          test_fields_of_disk.c
 *
 *  What a file of a store can give to the tranger that opens it. The files
 *  can be of a peer: a copy or a replica that another node sent.
 *
 *      - topic_desc.json gives the fields that the tranger writes in it. Any
 *        other one is ignored, with a WARNING: `directory`, `lists`, `disks`,
 *        `iterators`, the open files and `cipher_by_store` are of the process
 *        that opens the topic. They were made "if it is not there", so the
 *        ones of the file stayed: the topic read, and removed, in another
 *        directory, and the numbers of `lists` are pointers to functions.
 *      - topic_var.json does not give them either.
 *      - A field of another type is as one that is not there. With no
 *        `topic_name`, `pkey`, `tkey` or `system_flag` the topic does not
 *        open; with no permissions it takes the ones of the store.
 *      - The `topic_name` of topic_desc.json is a directory of the archives.
 *        One that leaves its directory: the topic does not open.
 *      - A `filename_mask` that gives a '/' gives no file: the append fails.
 *      - __timeranger2__.json gives the mask and the permissions, and not
 *        `gobj` (a pointer), `master`, `path` nor `database`.
 *      - A topic_desc.json that is not an object: the topic does not open.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <errno.h>
#include <unistd.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP             "test_fields_of_disk"
#define DATABASE        "tr_fields_of_disk"
#define TOPIC_NAME      "readings"
#define IGNORED_MSG     "Fields that are not of this file, or are of another type: ignored"
#define MISSING_MSG     "A field that must be in this file is not there, or is of another type"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int check(BOOL ok, const char *what)
{
    if(!ok) {
        printf("%sERROR%s --> %s\n", On_Red BWhite, Color_Off, what);
        return -1;
    }
    return 0;
}

PRIVATE json_t *startup_tranger(const char *path_root)
{
    return tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s, s:i, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y",
        "xpermission" , 02770,
        "rpermission", 0600
    ), 0);
}

PRIVATE int append(json_t *tranger, const char *id)
{
    md2_record_ex_t md_record;
    return tranger2_append_record(
        tranger, TOPIC_NAME, 0, 0, &md_record, json_pack("{s:s, s:I}", "id", id, "tm", (json_int_t)1)
    );
}

/*
 *  Write some fields in a file of the store, as somebody that has the disk
 */
PRIVATE void write_file(const char *directory, const char *filename, json_t *jn)    // owned
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), directory, filename, NULL);
    unlink(path);
    json_dump_file(jn, path, JSON_INDENT(4));
    JSON_DECREF(jn)
}

PRIVATE json_t *read_file(const char *directory, const char *filename)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), directory, filename, NULL);
    return json_load_file(path, 0, 0);
}

PRIVATE json_t *ignored(int count, const char *fields, const char *then)
{
    json_t *list = json_pack("[{s:s, s:i, s:s}]", "msg", IGNORED_MSG, "count", count, "fields", fields);
    if(then) {
        json_array_append_new(list, json_pack("{s:s}", "msg", then));
    }
    return list;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    char path_root[PATH_MAX], store[PATH_MAX], topic_dir[PATH_MAX];

    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(store, sizeof(store), path_root, DATABASE, NULL);
    build_path(topic_dir, sizeof(topic_dir), store, TOPIC_NAME, NULL);
    rmrdir(store);

    /*-------------------------------------*
     *  Setup: a topic with a record
     *-------------------------------------*/
    set_expected_results(
        "setup",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = startup_tranger(path_root);
    if(!tranger) {
        return -1;
    }
    result += check(tranger2_create_topic(
        tranger, TOPIC_NAME, "id", "tm",
        json_pack("{s:s, s:i, s:i}", "filename_mask", "%Y-%m-%d", "xpermission", 02700, "rpermission", 0600),
        sf_string_key, json_object(), 0
    ) != NULL, "the topic is made");
    result += check(append(tranger, "a") == 0, "a record");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    json_t *good = read_file(topic_dir, "topic_desc.json");
    result += check(good != NULL, "topic_desc.json is read");

    /*-------------------------------------*
     *  The fields of the process
     *-------------------------------------*/
    set_expected_results(
        "topic_desc.json and topic_var.json give no field of the process",
        ignored(7, "directory, lists, disks, wr_fd_files, cache, cipher_by_store, iterators_by_id", NULL), NULL, NULL, 1
    );
    json_t *bad = json_deep_copy(good);
    json_object_update_new(bad, json_pack(
        "{s:s, s:[{s:s, s:s, s:i}], s:[{s:s, s:s, s:i}], s:{s:{s:i}}, s:{s:{}}, s:b, s:{}}",
        "directory", "/nonexistent",
        "lists",
            "id", "x",
            "key", "",
            "load_record_callback", 4096,
        "disks",
            "id", "y",
            "key", "",
            "fs_event_client", 4096,
        "wr_fd_files",
            "a",
                "2026-12-30.json", 1,
        "cache",
            "nobody",
        "cipher_by_store", 1,
        "iterators_by_id"
    ));
    write_file(topic_dir, "topic_desc.json", bad);
    write_file(topic_dir, "topic_var.json", json_pack("{s:s, s:b, s:s}",
        "directory", "/nonexistent",
        "cipher_by_store", 1,
        "topic_units", "x"
    ));
    tranger = startup_tranger(path_root);
    json_t *topic = tranger2_open_topic(tranger, TOPIC_NAME, TRUE);
    result += check(topic != NULL, "the topic opens");
    result += check(strcmp(kw_get_str(0, topic, "directory", "", 0), topic_dir) == 0, "in its own directory");
    result += check(json_array_size(json_object_get(topic, "lists")) == 0, "with no list of the file");
    result += check(json_array_size(json_object_get(topic, "disks")) == 0, "with no feed of the file");
    result += check(json_object_size(json_object_get(topic, "wr_fd_files")) == 0, "with no open file of the file");
    result += check(!json_object_get(topic, "cipher_by_store"), "it is not marked by the store");
    result += check(strcmp(kw_get_str(0, topic, "topic_units", "", 0), "x") == 0, "topic_var.json gives the others");
    json_t *jn_keys = tranger2_list_keys(tranger, TOPIC_NAME);
    result += check(json_array_size(jn_keys) == 1 &&
        strcmp(json_string_value(json_array_get(jn_keys, 0)), "a") == 0, "its keys are the ones of its disk");
    JSON_DECREF(jn_keys)
    result += check(append(tranger, "b") == 0, "it takes a record");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*-------------------------------------*
     *  A field of another type, or none
     *-------------------------------------*/
    const char *required[] = {"topic_name", "pkey", "tkey", "system_flag", NULL};
    for(int i = 0; required[i]; i++) {
        for(int wrong_type = 0; wrong_type < 2; wrong_type++) {
            set_expected_results(
                "a field that must be there",
                wrong_type? ignored(1, required[i], MISSING_MSG): json_pack("[{s:s}]", "msg", MISSING_MSG),
                NULL, NULL, 1
            );
            bad = json_deep_copy(good);
            json_object_del(bad, required[i]);
            if(wrong_type) {
                json_object_set_new(bad, required[i], json_pack("[i]", 5));
            }
            write_file(topic_dir, "topic_desc.json", bad);
            tranger = startup_tranger(path_root);
            result += check(!tranger2_open_topic(tranger, TOPIC_NAME, TRUE), "the topic does not open");
            tranger2_shutdown(tranger);
            result += test_json(NULL);
        }
    }

    set_expected_results(
        "permissions that are no numbers", ignored(2, "xpermission, rpermission", NULL), NULL, NULL, 1
    );
    bad = json_deep_copy(good);
    json_object_set_new(bad, "xpermission", json_string("0777"));
    json_object_set_new(bad, "rpermission", json_string("0777"));
    write_file(topic_dir, "topic_desc.json", bad);
    tranger = startup_tranger(path_root);
    result += check(tranger2_open_topic(tranger, TOPIC_NAME, TRUE) != NULL, "the topic opens");
    result += check(append(tranger, "new_key") == 0, "it takes a record of a new key");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*-------------------------------------*
     *  A name that leaves its directory
     *-------------------------------------*/
    const char *names[] = {"../x", "", "a/b", NULL};
    for(int i = 0; names[i]; i++) {
        set_expected_results(
            "a topic_name that leaves its directory",
            json_pack("[{s:s}]", "msg", "Invalid topic name (path metacharacters not allowed)"),
            NULL, NULL, 1
        );
        bad = json_deep_copy(good);
        json_object_set_new(bad, "topic_name", json_string(names[i]));
        write_file(topic_dir, "topic_desc.json", bad);
        tranger = startup_tranger(path_root);
        result += check(!tranger2_open_topic(tranger, TOPIC_NAME, TRUE), "the topic does not open");
        tranger2_shutdown(tranger);
        result += test_json(NULL);
    }

    /*-------------------------------------*
     *  A mask that leaves its directory
     *-------------------------------------*/
    set_expected_results(
        "a filename_mask with a '/'",
        json_pack("[{s:s}]", "msg", "filename_mask gives no file id"),
        NULL, NULL, 1
    );
    bad = json_deep_copy(good);
    json_object_set_new(bad, "filename_mask", json_string("../../../planted-%Y"));
    write_file(topic_dir, "topic_desc.json", bad);
    tranger = startup_tranger(path_root);
    result += check(tranger2_open_topic(tranger, TOPIC_NAME, TRUE) != NULL, "the topic opens, to be read");
    result += check(append(tranger, "c") < 0, "it takes no record");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*-------------------------------------*
     *  Not an object
     *-------------------------------------*/
    set_expected_results(
        "a topic_desc.json that is a list",
        json_pack("[{s:s}]", "msg", "Cannot open topic: topic_desc.json does not load"),
        NULL, NULL, 1
    );
    write_file(topic_dir, "topic_desc.json", json_pack("[s]", "readings"));
    tranger = startup_tranger(path_root);
    result += check(!tranger2_open_topic(tranger, TOPIC_NAME, TRUE), "the topic does not open");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*-------------------------------------*
     *  The file of the store
     *-------------------------------------*/
    set_expected_results(
        "__timeranger2__.json gives no field of the process",
        ignored(4, "gobj, master, path, database", NULL), NULL, NULL, 1
    );
    write_file(topic_dir, "topic_desc.json", json_incref(good));
    write_file(store, "__timeranger2__.json", json_pack("{s:s, s:i, s:i, s:i, s:b, s:s, s:s}",
        "filename_mask", "%Y",
        "xpermission", 02770,
        "rpermission", 0600,
        "gobj", 4096,
        "master", 0,
        "path", "/nonexistent",
        "database", "other"
    ));
    tranger = startup_tranger(path_root);
    result += check(kw_get_int(0, tranger, "gobj", -1, 0) == 0, "the gobj is the one of the process");
    result += check(json_is_true(json_object_get(tranger, "master")), "it is the master");
    result += check(strcmp(kw_get_str(0, tranger, "database", "", 0), DATABASE) == 0, "its name is its own");
    result += check(append(tranger, "d") == 0, "it takes a record");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    JSON_DECREF(good)
    rmrdir(store);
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
