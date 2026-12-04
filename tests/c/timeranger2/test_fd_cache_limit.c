/****************************************************************************
 *          test_fd_cache_limit.c
 *
 *  The descriptors a master tranger keeps open have a ceiling.
 *
 *  A descriptor was kept from the first write or read of its file until
 *  its topic was closed, two a key: a topic of N keys written, or loaded
 *  with a keyless list, held 2*N of them. Past the limit of open files the
 *  tranger closed those of the topic and went on (an ERROR, "TOO MANY OPEN
 *  FILES"), but whatever else opened a file in the process had failed
 *  before: the topic_var.json of a rowid create, an accept().
 *
 *  Now the keys with descriptors kept, in all the topics of a tranger, are
 *  at most a quarter of the soft limit of open files (counted once every
 *  64 keys that enter): at the ceiling they are closed, and a closed file
 *  is opened again by its next write or read.
 *
 *  With a soft limit of 512 (128 keys):
 *      1. 400 keys are written: no EMFILE, and never more than half of the
 *         limit (plus the 64 keys between two counts) held.
 *      2. A keyless list loads the 400 keys: the same.
 *      3. Every key is written again, with an iterator open on one of
 *         them from before: its page has the two records, and a keyless
 *         list gets the two of every key, in their order (a file closed
 *         under a writer or a reader is the same file when opened again).
 *      4. The shutdown leaves no descriptor.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <sys/resource.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_fd_cache_limit"
#define DATABASE    "tr_fd_cache_limit"
#define TOPIC_NAME  "topic_fd_cache"
#define KEYS        400
#define SOFT_LIMIT  512
#define CEILING     (SOFT_LIMIT/2 + 2*64)   // descriptors: half of the limit, and 64 keys between two counts
#define DAY1        946684800   // 2000-01-01

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE int records_of_key[KEYS];
PRIVATE int records_out_of_order = 0;
PRIVATE int records_unknown = 0;

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int count_open_fds(void)    // -1: /proc/self/fd cannot be listed
{
    DIR *d = opendir("/proc/self/fd");
    if(!d) {
        return -1;
    }
    int n = 0;
    struct dirent *e;
    while((e = readdir(d))) {
        if(e->d_name[0] != '.') {
            n++;
        }
    }
    closedir(d);
    return n - 1;   // not the one of this listing
}

PRIVATE int append_one(json_t *tranger, int k, int seq)
{
    char key[32];
    char content[32];
    snprintf(key, sizeof(key), "key%04d", k);
    snprintf(content, sizeof(content), "%d", seq);
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, (uint64_t)(DAY1 + seq), 0, &md,
        json_pack("{s:s, s:I, s:s}", "id", key, "tm", (json_int_t)(DAY1 + seq), "content", content)
    );
}

/*
 *  The records of a key must come as 1, 2, ...
 */
PRIVATE int count_record(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record
)
{
    int k = -1;
    if(strlen(key) != 7 || strncmp(key, "key", 3) != 0) {
        records_unknown++;
    } else {
        k = atoi(key + 3);
        if(k < 0 || k >= KEYS) {
            records_unknown++;
            k = -1;
        }
    }
    if(k >= 0) {
        int seq = atoi(kw_get_str(0, jn_record, "content", "0", 0));
        if(seq != records_of_key[k] + 1) {
            records_out_of_order++;
        }
        records_of_key[k]++;
    }
    JSON_DECREF(jn_record)
    return 0;
}

/*
 *  A keyless list with no realtime: every key must give `per_key` records
 */
PRIVATE int load_all(json_t *tranger, const char *what, int per_key)
{
    int result = 0;
    memset(records_of_key, 0, sizeof(records_of_key));
    records_out_of_order = 0;
    records_unknown = 0;

    json_t *list = tranger2_open_list(
        tranger, TOPIC_NAME,
        json_pack("{s:I, s:I}",
            "to_rowid", (json_int_t)-1,     // no realtime
            "load_record_callback", (json_int_t)(uintptr_t)count_record
        ),
        json_object(), "", FALSE, ""
    );
    if(!list) {
        printf("%sERROR%s --> %s: the list did not open\n", On_Red BWhite, Color_Off, what);
        return -1;
    }
    if(json_object_get(list, "load_failed")) {
        printf("%sERROR%s --> %s: the list says load_failed\n", On_Red BWhite, Color_Off, what);
        result += -1;
    }
    tranger2_close_list(tranger, list);

    int wrong = 0;
    for(int k = 0; k < KEYS; k++) {
        if(records_of_key[k] != per_key) {
            wrong++;
        }
    }
    if(wrong || records_out_of_order || records_unknown) {
        printf("%sERROR%s --> %s: %d keys without their %d records, %d records out of order, %d of unknown keys\n",
            On_Red BWhite, Color_Off, what, wrong, per_key, records_out_of_order, records_unknown);
        result += -1;
    }
    return result;
}

PRIVATE int expect_held(const char *what, int base)
{
    int held = count_open_fds() - base;
    if(held < 0 || held > CEILING) {
        printf("%sERROR%s --> %s: %d descriptors held, the most is %d\n",
            On_Red BWhite, Color_Off, what, held, CEILING);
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
    char path_root[PATH_MAX];
    char path_database[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    struct rlimit rl_saved;
    if(getrlimit(RLIMIT_NOFILE, &rl_saved) < 0 || rl_saved.rlim_cur < SOFT_LIMIT) {
        printf("%sERROR%s --> the soft limit of open files is under %d, or cannot be read\n",
            On_Red BWhite, Color_Off, SOFT_LIMIT);
        return -1;
    }
    struct rlimit rl = rl_saved;
    rl.rlim_cur = SOFT_LIMIT;
    if(setrlimit(RLIMIT_NOFILE, &rl) < 0) {
        printf("%sERROR%s --> setrlimit(RLIMIT_NOFILE, soft %d) failed: %s\n",
            On_Red BWhite, Color_Off, SOFT_LIMIT, strerror(errno));
        return -1;
    }
    int base = count_open_fds();

    set_expected_results(
        "fd cache: 400 keys written under a limit of 512 files",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), 0);
    if(!tranger || !tranger2_create_topic(
        tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key,
        json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
        0
    )) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        setrlimit(RLIMIT_NOFILE, &rl_saved);
        return -1;
    }
    int base_open = count_open_fds();   // with what the tranger and its topic hold
    for(int k = 0; k < KEYS; k++) {
        if(append_one(tranger, k, 1) < 0) {
            printf("%sERROR%s --> the first record of key %d not appended\n",
                On_Red BWhite, Color_Off, k);
            result += -1;
            break;
        }
        if((k % 50) == 49) {
            result += expect_held("while the keys are written", base_open);
        }
    }
    result += expect_held("after the keys are written", base_open);
    result += test_json(NULL);

    set_expected_results("fd cache: a keyless list loads the 400 keys", NULL, NULL, NULL, 1);
    result += load_all(tranger, "first load", 1);
    result += expect_held("after the first load", base_open);
    result += test_json(NULL);

    set_expected_results("fd cache: files closed under a writer and a reader", NULL, NULL, NULL, 1);
    json_t *it = tranger2_open_iterator(
        tranger, TOPIC_NAME, "key0000", json_object(), NULL, "pager", "", NULL, NULL
    );
    json_t *page = tranger2_iterator_get_page(tranger, it, 1, 100, FALSE);
    if(kw_get_int(0, page, "total_rows", -1, 0) != 1) {
        printf("%sERROR%s --> the iterator of key0000 does not see its record\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(page)
    for(int k = 0; k < KEYS; k++) {
        if(append_one(tranger, k, 2) < 0) {
            printf("%sERROR%s --> the second record of key %d not appended\n",
                On_Red BWhite, Color_Off, k);
            result += -1;
            break;
        }
    }
    result += expect_held("after the keys are written again", base_open);
    page = tranger2_iterator_get_page(tranger, it, 1, 100, FALSE);
    json_t *data = json_object_get(page, "data");
    if(kw_get_int(0, page, "total_rows", -1, 0) != 2 || json_array_size(data) != 2 ||
            strcmp(kw_get_str(0, json_array_get(data, 0), "content", "", 0), "1") != 0 ||
            strcmp(kw_get_str(0, json_array_get(data, 1), "content", "", 0), "2") != 0) {
        printf("%sERROR%s --> the iterator of key0000 does not page its two records\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(page)
    tranger2_close_iterator(tranger, it);
    result += load_all(tranger, "second load", 2);
    result += expect_held("after the second load", base_open);
    result += test_json(NULL);

    set_expected_results("fd cache: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tranger);
    if(count_open_fds() != base) {
        printf("%sERROR%s --> %d descriptors left open by the shutdown\n",
            On_Red BWhite, Color_Off, count_open_fds() - base);
        result += -1;
    }
    result += test_json(NULL);

    setrlimit(RLIMIT_NOFILE, &rl_saved);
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
