/****************************************************************************
 *          test_stats_history.c
 *
 *  The history of the statistics: wstats_*() writes, rstats_*() reads.
 *
 *      1. six readings of a minute are one record, written when a reading
 *         of the next minute comes. A text, a null and a list are no value,
 *         a dict gives its names after its own, a boolean is 0 or 1.
 *      2. the reader computes average, min, max, sum and last of them.
 *      3. a store closed in the middle of a unit and opened again: two
 *         records of that unit, one point.
 *      4. the clock goes back: the points are in the order of the time.
 *      5. from_t, to_t, step, max_points, names with '*', a group that is
 *         not there, a metric that is not there, a compute that is none.
 *      6. the metrics, the groups, the limits and the names. A topic that is
 *         not of statistics is not a metric. A replica reads the same.
 *      7. a metric that exists with other units is refused.
 *      8. a write that fails is ONE ERROR, the next records are lost until it
 *         is tried again, and then an INFO says how many.
 *      9. a group with too many variables keeps the first ones, ONE WARNING.
 *         A sum of integers that does not fit is a real.
 *     10. a group with no more readings: wstats_save_ended() writes its unit.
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
#include <tr2_stats.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_stats_history"
#define DATABASE    "tr_stats_history"
#define T0          946684800   // 2000-01-01T00:00:00

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];
PRIVATE BOOL wait_is_over = FALSE;

/***************************************************************
 *              Wrap
 ***************************************************************/
BOOL __real_test_msectimer(uint64_t value);
BOOL __wrap_test_msectimer(uint64_t value);
BOOL __wrap_test_msectimer(uint64_t value)
{
    return (value && wait_is_over)? TRUE : __real_test_msectimer(value);
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE json_t *startup(BOOL master)
{
    return tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", 0
    ), 0);
}

PRIVATE json_t *metrics(void)
{
    return json_pack("[{s:s, s:s}, {s:s, s:s}]",
        "id", "minutes", "units", "MIN",
        "id", "hours", "units", "HOUR"
    );
}

/*  Compare with a json text. `jn_found` owned  */
PRIVATE int expect(const char *what, json_t *jn_found, const char *expected)
{
    json_t *jn_expected = json_loads(expected, JSON_DECODE_ANY, NULL);
    int ret = 0;
    if(!jn_expected || !json_equal(jn_found, jn_expected)) {
        char *found = json_dumps(jn_found, JSON_COMPACT|JSON_ENCODE_ANY);
        printf("%sERROR%s --> %s:\n    found    %s\n    expected %s\n",
            On_Red BWhite, Color_Off, what, found? found : "NULL", expected);
        GBMEM_FREE(found)
        ret = -1;
    }
    JSON_DECREF(jn_expected)
    JSON_DECREF(jn_found)
    return ret;
}

/*  The points of a query as {"<seconds after T0>": {values}, ...}. `jn_query` owned  */
PRIVATE json_t *points(json_t *tranger, const char *metric, const char *group, json_t *jn_query)
{
    json_t *jn_data = rstats_get_data(0, tranger, metric, group, jn_query);
    if(!jn_data) {
        return json_null();
    }
    json_t *jn_points = json_array();
    int idx; json_t *jn_point;
    json_array_foreach(json_object_get(jn_data, "points"), idx, jn_point) {
        json_array_append_new(jn_points, json_pack("[I, O]",
            json_integer_value(json_object_get(jn_point, "t")) - T0,
            json_object_get(jn_point, "values")
        ));
    }
    if(json_is_true(json_object_get(jn_data, "truncated"))) {
        json_array_append_new(jn_points, json_string("truncated"));
    }
    JSON_DECREF(jn_data)
    return jn_points;
}

/***************************************************************
 *              Tests
 ***************************************************************/
PRIVATE int test_write_and_read(void)
{
    int result = 0;

    set_expected_results("1-6. write and read", json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", "Creating __timeranger2__.json",
        "msg", "Creating topic",
        "msg", "Creating topic",
        "msg", "No such metric of statistics",
        "msg", "compute of statistics is none of average, min, max, sum, last",
        "msg", "Creating topic"
    ), NULL, NULL, 1);
    json_t *tranger = startup(TRUE);
    wstats_t *stats = wstats_open(0, tranger, metrics());
    if(!stats) {
        tranger2_shutdown(tranger);
        test_json(NULL);
        return -1;
    }

    static const double cpu[] = {1.5, 40.0, 2.5, 8.0, 4.0, 4.0};
    for(int i=0; i<6; i++) {
        result += wstats_add_values(stats, "node", T0 + i*10, json_pack(
            "{s:f, s:i, s:b, s:{s:{s:i, s:n}}, s:s, s:[i]}",
            "cpu", cpu[i],
            "cpus", 8,
            "running", i < 3,
            "disks", "sda", "busy", i, "rate",
            "text", "x",
            "list", 1
        ));
    }
    result += expect("1. nothing is written while the minute goes on",
        json_integer((json_int_t)tranger2_topic_size(tranger, "minutes")), "0");
    result += wstats_add_values(stats, "node", T0 + 60, json_pack("{s:f}", "cpu", 10.0));
    json_t *jn_records = json_array();
    json_t *list = tranger2_open_iterator(tranger, "minutes", "node", NULL, NULL, "raw", "", jn_records, NULL);
    tranger2_close_iterator(tranger, list);
    json_t *jn_values = json_incref(json_object_get(json_array_get(jn_records, 0), "values"));
    JSON_DECREF(jn_records)
    result += expect("1. the record", jn_values,
        "{\"cpu\": [6, 1.5, 40.0, 60.0, 4.0], \"cpus\": [6, 8],"
        " \"running\": [6, 0, 1, 3, 0], \"disks.sda.busy\": [6, 0, 5, 15, 5]}");

    /*  2. The first minute, computed  */
    static const struct {const char *compute; const char *expected;} computes[] = {
        {"",     "[[0, {\"cpu\": 10.0, \"cpus\": 8.0, \"running\": 0.5, \"disks.sda.busy\": 2.5}]]"},
        {"min",  "[[0, {\"cpu\": 1.5, \"cpus\": 8, \"running\": 0, \"disks.sda.busy\": 0}]]"},
        {"max",  "[[0, {\"cpu\": 40.0, \"cpus\": 8, \"running\": 1, \"disks.sda.busy\": 5}]]"},
        {"sum",  "[[0, {\"cpu\": 60.0, \"cpus\": 48, \"running\": 3, \"disks.sda.busy\": 15}]]"},
        {"last", "[[0, {\"cpu\": 4.0, \"cpus\": 8, \"running\": 0, \"disks.sda.busy\": 5}]]"},
        {0, 0}
    };
    for(int i=0; computes[i].compute; i++) {
        result += expect(computes[i].compute,
            points(tranger, "minutes", "node", json_pack("{s:s}", "compute", computes[i].compute)),
            computes[i].expected);
    }

    /*  3. Closed in the minute 1 and in the hour 0, and opened again  */
    wstats_close(stats);
    stats = wstats_open(0, tranger, metrics());
    result += wstats_add_values(stats, "node", T0 + 90, json_pack("{s:f}", "cpu", 20.0));
    result += wstats_add_values(stats, "node", T0 + 3600, json_pack("{s:f}", "cpu", 1.0));
    result += expect("3. three records, two points",
        json_integer((json_int_t)tranger2_topic_key_size(tranger, "minutes", "node")), "3");
    result += expect("3. minutes", points(tranger, "minutes", "node", json_pack("{s:[s]}", "variables", "cpu")),
        "[[0, {\"cpu\": 10.0}], [60, {\"cpu\": 15.0}]]");
    result += expect("3. hours", points(tranger, "hours", "node", json_pack("{s:[s], s:s}",
        "variables", "cpu", "compute", "sum")), "[[0, {\"cpu\": 90.0}]]");

    /*  4. The clock goes back  */
    result += wstats_add_values(stats, "node", T0 + 1800, json_pack("{s:f}", "cpu", 5.0));
    result += wstats_add_values(stats, "node", T0 + 3660, json_pack("{s:f}", "cpu", 7.0));
    wstats_close(stats);
    result += expect("4. the points in order",
        points(tranger, "minutes", "node", json_pack("{s:[s]}", "variables", "cpu")),
        "[[0, {\"cpu\": 10.0}], [60, {\"cpu\": 15.0}], [1800, {\"cpu\": 5.0}],"
        " [3600, {\"cpu\": 1.0}], [3660, {\"cpu\": 7.0}]]");

    /*  5. What is asked  */
    result += expect("5. from_t and to_t are in", points(tranger, "minutes", "node",
        json_pack("{s:[s], s:I, s:I}", "variables", "cpu",
            "from_t", (json_int_t)T0 + 60, "to_t", (json_int_t)T0 + 3600)),
        "[[60, {\"cpu\": 15.0}], [1800, {\"cpu\": 5.0}], [3600, {\"cpu\": 1.0}]]");
    result += expect("5. step", points(tranger, "minutes", "node",
        json_pack("{s:[s], s:i, s:s}", "variables", "cpu", "step", 3600, "compute", "max")),
        "[[0, {\"cpu\": 40.0}], [3600, {\"cpu\": 7.0}]]");
    result += expect("5. max_points", points(tranger, "minutes", "node",
        json_pack("{s:[s], s:i}", "variables", "cpu", "max_points", 2)),
        "[[0, {\"cpu\": 10.0}], [60, {\"cpu\": 15.0}], \"truncated\"]");
    result += expect("5. names that begin so", points(tranger, "minutes", "node",
        json_pack("{s:[s, s]}", "variables", "disks.*", "nothing")),
        "[[0, {\"disks.sda.busy\": 2.5}]]");
    result += expect("5. no such group", points(tranger, "minutes", "nobody", json_object()), "[]");
    result += expect("5. no such metric", points(tranger, "years", "node", json_object()), "null");
    result += expect("5. no such compute", points(tranger, "minutes", "node",
        json_pack("{s:s}", "compute", "median")), "null");

    /*  6. What there is, for a replica too  */
    tranger2_create_topic(tranger, "other", "id", "", NULL, sf_string_key, json_object(), NULL);
    tranger2_shutdown(tranger);
    for(int master=1; master>=0; master--) {
        tranger = startup(master);
        result += expect("6. metrics", rstats_list_metrics(0, tranger),
            "[{\"id\": \"minutes\", \"units\": \"MIN\", \"seconds\": 60},"
            " {\"id\": \"hours\", \"units\": \"HOUR\", \"seconds\": 3600}]");
        result += expect("6. groups", rstats_list_groups(0, tranger, "minutes"), "[\"node\"]");
        result += expect("6. names", rstats_list_variables(0, tranger, "minutes", "node"),
            "[\"cpu\", \"cpus\", \"disks.sda.busy\", \"running\"]");
        char expected[NAME_MAX];
        snprintf(expected, sizeof(expected), "{\"from_t\": %d, \"to_t\": %d, \"rows\": 6}", T0, T0 + 3660);
        result += expect("6. limits", rstats_list_limits(0, tranger, "minutes", "node"), expected);
        result += expect("6. no limits", rstats_list_limits(0, tranger, "minutes", "nobody")? json_true() : json_null(),
            "null");
        result += expect("6. the hours", points(tranger, "hours", "node", json_pack("{s:[s], s:s}",
            "variables", "cpu", "compute", "last")), "[[0, {\"cpu\": 5.0}], [3600, {\"cpu\": 7.0}]]");
        tranger2_shutdown(tranger);
    }
    result += test_json(NULL);
    return result;
}

PRIVATE int test_faults(void)
{
    int result = 0;

    set_expected_results("7. other units", json_pack("[{s:s, s:s, s:s}, {s:s}]",
        "msg", "The topic of a metric of statistics has other units", "units", "HOUR", "topic_units", "MIN",
        "msg", "A metric of statistics needs an id, and the units SEC, MIN, HOUR or MDAY"
    ), NULL, NULL, 1);
    json_t *tranger = startup(TRUE);
    result += expect("7. refused", wstats_open(0, tranger,
        json_pack("[{s:s, s:s}]", "id", "minutes", "units", "HOUR"))? json_true() : json_null(), "null");
    result += expect("7. no such units", wstats_open(0, tranger,
        json_pack("[{s:s, s:s}]", "id", "weeks", "units", "WEEK"))? json_true() : json_null(), "null");
    result += test_json(NULL);

    /*  8. A new group cannot be made: its directory is not writable  */
    char path_keys[PATH_MAX];
    build_path(path_keys, sizeof(path_keys), path_database, "minutes", "keys", NULL);
    set_expected_results("8. a write that fails", json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s, s:s}, {s:s, s:i}]",
        "msg", "newdir() FAILED",
        "msg", "Cannot create subdir. mkrdir() FAILED",
        "msg", "Cannot create json file",
        "msg", "Cannot open file to write",
        "msg", "The history of statistics cannot be written: the next records are lost, until it can", "group", "g1",
        "msg", "The history of statistics is written again", "lost", 2
    ), NULL, NULL, 1);
    wstats_t *stats = wstats_open(0, tranger, json_pack("[{s:s, s:s}]", "id", "minutes", "units", "MIN"));
    chmod(path_keys, 0500);
    result += wstats_add_values(stats, "g1", T0, json_pack("{s:i}", "v", 1));
    result += wstats_add_values(stats, "g2", T0, json_pack("{s:i}", "v", 1));
    result += expect("8. lost", json_integer(wstats_add_values(stats, "g1", T0 + 60, json_pack("{s:i}", "v", 2))), "-1");
    result += expect("8. lost, not tried", json_integer(wstats_save_ended(stats, T0 + 60)), "-1");
    chmod(path_keys, 02770);
    wait_is_over = TRUE;
    result += wstats_save_ended(stats, T0 + 120);
    wait_is_over = FALSE;
    result += expect("8. g1", points(tranger, "minutes", "g1", json_object()), "[[60, {\"v\": 2.0}]]");
    result += expect("8. g2", points(tranger, "minutes", "g2", json_object()), "[]");
    result += test_json(NULL);

    /*  9. Too many variables, and a sum that does not fit  */
    set_expected_results("9. too many", json_pack("[{s:s, s:s}]",
        "msg", "A group of statistics has too many variables: the rest are not kept", "group", "big"
    ), NULL, NULL, 1);
    for(int i=0; i<2; i++) {
        json_t *jn_values = json_object();
        for(int n=0; n<STATS_MAX_VARIABLES + 10; n++) {
            char name[32];
            snprintf(name, sizeof(name), "v%04d", n);
            json_object_set_new(jn_values, name, json_integer(n == 0? INT64_MAX : n));
        }
        result += wstats_add_values(stats, "big", T0 + i, jn_values);
    }
    result += wstats_save_ended(stats, T0 + 60);
    json_t *jn_names = rstats_list_variables(0, tranger, "minutes", "big");
    result += expect("9. the first ones", json_integer((json_int_t)json_array_size(jn_names)), "1000");
    JSON_DECREF(jn_names)
    result += expect("9. a real", points(tranger, "minutes", "big",
        json_pack("{s:[s, s], s:s}", "variables", "v0000", "v0999", "compute", "sum")),
        "[[0, {\"v0000\": 1.8446744073709552e19, \"v0999\": 1998}]]");
    result += test_json(NULL);

    /*  10. A group with no more readings  */
    set_expected_results("10. a group that ended", NULL, NULL, NULL, 1);
    result += wstats_add_values(stats, "gone", T0, json_pack("{s:i}", "v", 3));
    result += wstats_save_ended(stats, T0 + 59);
    result += expect("10. it goes on", points(tranger, "minutes", "gone", json_object()), "[]");
    result += wstats_save_ended(stats, T0 + 60);
    result += expect("10. written", points(tranger, "minutes", "gone", json_object()), "[[0, {\"v\": 3.0}]]");
    wstats_close(stats);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

PRIVATE int do_test(void)
{
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    int result = test_write_and_read();
    result += test_faults();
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
