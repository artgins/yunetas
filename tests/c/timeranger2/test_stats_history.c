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
 *         max_ms: the points until then, each one whole, and where to go on.
 *         With a clock that went back in the middle of a file, the query that
 *         goes on at next_t gives every point one time, whatever the cut.
 *      6. the metrics, the groups, the limits and the names. A topic that is
 *         not of statistics is not a metric. A replica reads the same.
 *      7. a metric that exists with other units is refused.
 *      8. three groups that begin to fail are the store: an ERROR for each
 *         one and ONE for the store, and nobody is tried for a minute. Then
 *         the good groups are written, also when the three fail again: each
 *         one waits for itself. An INFO says how many were lost.
 *      9. a group with too many variables keeps the first ones, ONE WARNING,
 *         and another one for a name that is too long. A sum of integers that
 *         does not fit is a real.
 *     10. a group with no more readings: wstats_save_ended() writes its unit.
 *     11. a store that cannot be written, with twelve groups: one write is
 *         tried in each minute, and all are written when one of them can.
 *         And with sixty groups that failed before it, more than are tried in
 *         the time to forget a group: each one says that it is written again.
 *     12. a time in a period that was purged is not a fault of the store: ONE
 *         WARNING for each group, and the hours of the same groups go on.
 *     13. a group that fails and has no more readings is forgotten after an
 *         hour and three units, and its lost records are said at the close.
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
PRIVATE BOOL wait_is_over = FALSE;  // of the groups that fail, not the time to forget them
PRIVATE int looks_in_time = 0;      // the time is over after so many looks
PRIVATE uint64_t clock_ms = 0;      // the time of the msectimers, 0: the one of the machine
PRIVATE int appends = 0;
PRIVATE int said_failed = 0;        // logs of the case 11
PRIVATE int said_written = 0;

/***************************************************************
 *              Wrap
 ***************************************************************/
BOOL __real_test_msectimer(uint64_t value);
BOOL __wrap_test_msectimer(uint64_t value);
uint64_t __real_start_msectimer(uint64_t milliseconds);
uint64_t __wrap_start_msectimer(uint64_t milliseconds);
BOOL __wrap_test_msectimer(uint64_t value)
{
    if(value && looks_in_time > 0) {
        looks_in_time--;
        return looks_in_time == 0? TRUE : FALSE;
    }
    if(clock_ms) {
        return (value && clock_ms >= value)? TRUE : FALSE;
    }
    if(wait_is_over) {
        return (value && value <= __real_start_msectimer(30*60*1000))? TRUE : FALSE;
    }
    return __real_test_msectimer(value);
}

uint64_t __wrap_start_msectimer(uint64_t milliseconds)
{
    return clock_ms? clock_ms + milliseconds : __real_start_msectimer(milliseconds);
}

int __real_tranger2_append_record(
    json_t *tranger, const char *topic_name, uint64_t t, uint16_t user_flag, md2_record_ex_t *md, json_t *jn_record
);
int __wrap_tranger2_append_record(
    json_t *tranger, const char *topic_name, uint64_t t, uint16_t user_flag, md2_record_ex_t *md, json_t *jn_record
);
int __wrap_tranger2_append_record(
    json_t *tranger, const char *topic_name, uint64_t t, uint16_t user_flag, md2_record_ex_t *md, json_t *jn_record
)
{
    appends++;
    return __real_tranger2_append_record(tranger, topic_name, t, user_flag, md, jn_record);
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int count_logs(void *h, int priority, const char *bf, size_t len)
{
    if(strstr(bf, "A group of the statistics cannot be written")) {
        said_failed++;
    } else if(strstr(bf, "A group of the statistics is written again")) {
        said_written++;
    }
    return -1;  // the other handlers go on
}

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
        json_array_append_new(jn_points, json_pack("{s:I}",
            "next", json_integer_value(json_object_get(jn_data, "next_t")) - T0
        ));
    }
    JSON_DECREF(jn_data)
    return jn_points;
}

/*
 *  Ask again at next_t until the answer is whole. Return what all the answers
 *  have, or a null if one of them does not go on
 */
PRIVATE json_t *points_in_pages(json_t *tranger, const char *group, int step, const char *limit, int value)
{
    json_t *jn_all = json_array();
    json_int_t from_t = 0;
    while(1) {
        json_t *jn_page = points(tranger, "minutes", group, json_pack("{s:I, s:i, s:s, s:i}",
            "from_t", from_t, "step", step, "compute", "sum", limit, value
        ));
        size_t n = json_array_size(jn_page);
        json_t *jn_next = json_object_get(json_array_get(jn_page, n? n-1 : 0), "next");
        if(!jn_next) {
            json_array_extend(jn_all, jn_page);
            JSON_DECREF(jn_page)
            return jn_all;
        }
        json_int_t next_t = json_integer_value(jn_next) + T0;
        json_array_remove(jn_page, n-1);
        json_array_extend(jn_all, jn_page);
        JSON_DECREF(jn_page)
        if(next_t <= from_t) {
            JSON_DECREF(jn_all)
            return json_null();
        }
        from_t = next_t;
    }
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
        discard_expected_results();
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
        "[[0, {\"cpu\": 10.0}], [60, {\"cpu\": 15.0}], {\"next\": 1800}]");
    result += expect("5. names that begin so", points(tranger, "minutes", "node",
        json_pack("{s:[s, s]}", "variables", "disks.*", "nothing")),
        "[[0, {\"disks.sda.busy\": 2.5}]]");
    result += expect("5. max_values: a point has 1, and it is enough", points(tranger, "minutes", "node",
        json_pack("{s:[s], s:i}", "variables", "cpu", "max_values", 1)),
        "[[0, {\"cpu\": 10.0}], {\"next\": 60}]");
    result += expect("5. no such group", points(tranger, "minutes", "nobody", json_object()), "[]");
    result += expect("5. no such metric", points(tranger, "years", "node", json_object()), "null");
    result += expect("5. no such compute", points(tranger, "minutes", "node",
        json_pack("{s:s}", "compute", "median")), "null");

    /*
     *  Three days, in each one the clock goes back in the middle: 12:00 to
     *  12:04 are written before 10:05 to 10:12
     */
    #define DAY 86400
    stats = wstats_open(0, tranger, metrics());
    for(int day=0; day<3; day++) {
        for(int i=0; i<13; i++) {
            int minute = i < 5? 720 + i : 600 + i;
            result += wstats_add_values(stats, "back", T0 + day*DAY + minute*60, json_pack("{s:i, s:i}",
                "v", 1, "w", minute));
        }
    }
    wstats_close(stats);
    static const int steps[] = {60, 3600, 7200, DAY, 2*DAY, 0};
    for(int i=0; steps[i]; i++) {
        json_t *jn_whole = points(tranger, "minutes", "back", json_pack("{s:i, s:s}", "step", steps[i], "compute", "sum"));
        char *whole = json_dumps(jn_whole, 0);
        for(int n=1; n<=30; n++) {
            char what[NAME_MAX];
            snprintf(what, sizeof(what), "5. step %d, max_points %d", steps[i], n);
            result += expect(what, points_in_pages(tranger, "back", steps[i], "max_points", n), whole);
            snprintf(what, sizeof(what), "5. step %d, max_values %d", steps[i], n);
            result += expect(what, points_in_pages(tranger, "back", steps[i], "max_values", n), whole);
        }
        GBMEM_FREE(whole)
        JSON_DECREF(jn_whole)
    }

    /*  The time is looked at between two days. The points of two days begin at T0 - DAY and T0 + DAY  */
    static const struct {int looks; int from; int step; const char *expected;} cuts[] = {
        {0, 0,   DAY,   "[[0, {\"v\": 13}], {\"next\": 86400}]"},
        {1, 0,   DAY,   "[[0, {\"v\": 13}], [86400, {\"v\": 13}], {\"next\": 172800}]"},
        {2, 0,   DAY,   "[[0, {\"v\": 13}], [86400, {\"v\": 13}], [172800, {\"v\": 13}]]"},
        {0, 0,   2*DAY, "[[-86400, {\"v\": 13}], {\"next\": 86400}]"},
        {1, 0,   2*DAY, "[[-86400, {\"v\": 13}], {\"next\": 86400}]"},
        {0, DAY, 2*DAY, "[{\"next\": 86400}]"},
        {1, DAY, 2*DAY, "[[86400, {\"v\": 26}]]"},
        {0, 0, 0, 0}
    };
    for(int i=0; cuts[i].expected; i++) {
        looks_in_time = cuts[i].looks + 1;
        result += expect("5. max_ms", points(tranger, "minutes", "back", json_pack("{s:[s], s:I, s:i, s:s, s:i}",
            "variables", "v", "from_t", (json_int_t)T0 + cuts[i].from, "step", cuts[i].step, "compute", "sum", "max_ms", 1000)), cuts[i].expected);
        looks_in_time = 0;
    }

    /*  6. What there is, for a replica too  */
    tranger2_create_topic(tranger, "other", "id", "", NULL, sf_string_key, json_object(), NULL);
    tranger2_shutdown(tranger);
    for(int master=1; master>=0; master--) {
        tranger = startup(master);
        result += expect("6. metrics", rstats_list_metrics(0, tranger),
            "[{\"id\": \"minutes\", \"units\": \"MIN\", \"seconds\": 60},"
            " {\"id\": \"hours\", \"units\": \"HOUR\", \"seconds\": 3600}]");
        result += expect("6. groups", rstats_list_groups(0, tranger, "minutes"), "[\"back\", \"node\"]");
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

PRIVATE void make_writable(const char **groups, int n, BOOL writable)
{
    for(int i=0; i<n; i++) {
        char path[PATH_MAX];
        build_path(path, sizeof(path), path_database, "minutes", "keys", groups[i], NULL);
        chmod(path, writable? 02770 : 0500);
    }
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

    /*  8. Three groups cannot make the file of the next day: their directories are not writable  */
    static const char *groups[] = {"g1", "g2", "g3", "g4", 0};
    #define NOT_WRITTEN(group) \
        "msg", "Cannot create json file", \
        "msg", "Cannot open file to write", \
        "msg", "A group of the statistics cannot be written: its next records are lost, until it can", "group", group
    set_expected_results("8. groups that fail", json_pack(
        "[{s:s}, {s:s}, {s:s, s:s}, {s:s}, {s:s}, {s:s, s:s}, {s:s}, {s:s}, {s:s, s:s}, {s:s}]",
        NOT_WRITTEN("g1"),
        NOT_WRITTEN("g2"),
        NOT_WRITTEN("g3"),
        "msg", "The history of statistics cannot be written: the next records are lost, until it can"
    ), NULL, NULL, 1);
    wstats_t *stats = wstats_open(0, tranger, json_pack("[{s:s, s:s}]", "id", "minutes", "units", "MIN"));
    for(int i=0; groups[i]; i++) {
        result += wstats_add_values(stats, groups[i], T0, json_pack("{s:i}", "v", 0));
    }
    result += wstats_save_ended(stats, T0 + 60);
    make_writable(groups, 3, FALSE);
    for(int minute=1; minute<=4; minute++) {
        if(minute == 2) {
            result += test_json(NULL);
            set_expected_results("8. they fail again, the others are written", json_pack(
                "[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s, s:i}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
                "msg", "Cannot create json file", "msg", "Cannot open file to write",
                "msg", "Cannot create json file", "msg", "Cannot open file to write",
                "msg", "Cannot create json file", "msg", "Cannot open file to write",
                "msg", "The history of statistics is written again", "lost", 1,
                "msg", "Cannot create json file", "msg", "Cannot open file to write",
                "msg", "Cannot create json file", "msg", "Cannot open file to write",
                "msg", "Cannot create json file", "msg", "Cannot open file to write"
            ), NULL, NULL, 1);
        }
        for(int i=0; groups[i]; i++) {
            result += wstats_add_values(stats, groups[i], T0 + 86400 + minute*60, json_pack("{s:i}", "v", minute));
        }
        wait_is_over = minute == 2;     // the store is well: in the third one they are tried, in the fourth not
        result += expect("8. lost", json_integer(wstats_save_ended(stats, T0 + 86460 + minute*60)), "-1");
        wait_is_over = FALSE;
    }
    result += test_json(NULL);
    #define WRITTEN(group) "msg", "A group of the statistics is written again", "group", group, "lost", 4
    set_expected_results("8. well again", json_pack("[{s:s, s:s, s:i}, {s:s, s:s, s:i}, {s:s, s:s, s:i}]",
        WRITTEN("g1"), WRITTEN("g2"), WRITTEN("g3")
    ), NULL, NULL, 1);
    make_writable(groups, 3, TRUE);
    for(int i=0; groups[i]; i++) {
        result += wstats_add_values(stats, groups[i], T0 + 86400 + 5*60, json_pack("{s:i}", "v", 5));
    }
    wait_is_over = TRUE;
    result += wstats_save_ended(stats, T0 + 86400 + 6*60);
    wait_is_over = FALSE;
    result += expect("8. g1", points(tranger, "minutes", "g1", json_object()),
        "[[0, {\"v\": 0.0}], [86700, {\"v\": 5.0}]]");
    result += expect("8. g4", points(tranger, "minutes", "g4", json_object()),
        "[[0, {\"v\": 0.0}], [86520, {\"v\": 2.0}], [86580, {\"v\": 3.0}], [86640, {\"v\": 4.0}],"
        " [86700, {\"v\": 5.0}]]");
    result += test_json(NULL);

    /*  9. Too many variables, one with a name too long, and a sum that does not fit  */
    #define TOO_LONG "A variable of statistics has a name too long: it is not kept"
    char long_name[NAME_MAX + 2];
    memset(long_name, 'n', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = 0;
    set_expected_results("9. too many", json_pack("[{s:s, s:s}, {s:s, s:s}]",
        "msg", "A group of statistics has too many variables: the rest are not kept", "group", "big",
        "msg", TOO_LONG, "group", "big"
    ), NULL, NULL, 1);
    for(int i=0; i<2; i++) {
        json_t *jn_values = json_object();
        for(int n=0; n<STATS_MAX_VARIABLES + 10; n++) {
            char name[32];
            snprintf(name, sizeof(name), "v%04d", n);
            json_object_set_new(jn_values, name, json_integer(n == 0? INT64_MAX : n));
        }
        json_object_set_new(jn_values, long_name, json_integer(1));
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
    result += test_json(NULL);

    /*  11. The directories of twelve groups are not writable. The log is not looked at: it has many ERRORs  */
    gobj_log_del_handler("test_capture");
    char names[12][8];
    const char *many[12 + 1] = {0};
    for(int i=0; i<12; i++) {
        snprintf(names[i], sizeof(names[i]), "m%02d", i);
        many[i] = names[i];
        result += wstats_add_values(stats, many[i], T0, json_pack("{s:i}", "v", 0));
    }
    result += wstats_save_ended(stats, T0 + 60);
    make_writable(many, 12, FALSE);
    clock_ms = 1000;
    int most = 0;
    for(int minute=0; minute<43; minute++) {
        if(minute == 40) {
            make_writable(many, 12, TRUE);
        }
        for(int i=0; many[i]; i++) {
            result += wstats_add_values(stats, many[i], T0 + 86400 + minute*60, json_pack("{s:i}", "v", minute));
        }
        appends = 0;
        wstats_save_ended(stats, T0 + 86460 + minute*60);
        if(minute == 0) {
            result += expect("11. tries until it is the store", json_integer(appends), "3");
        } else if(minute < 40) {
            most = MAX(most, appends);
        }
        clock_ms += 60*1000;
    }
    clock_ms = 0;
    result += expect("11. tries in each minute", json_integer(most), "1");
    for(int i=0; many[i]; i++) {
        result += expect("11. written again, all of them", points(tranger, "minutes", many[i],
            json_pack("{s:I}", "from_t", (json_int_t)T0 + 86400 + 41*60)),
            "[[88860, {\"v\": 41.0}], [88920, {\"v\": 42.0}]]");
    }
    gobj_log_del_handler("stdout");
    gobj_log_add_handler("count", "counter", LOG_OPT_UP_INFO, 0);
    char crowd[90][8];      // of each three, the first one is good until the store fails
    const char *crowded[90 + 1] = {0};
    for(int i=0; i<90; i++) {
        snprintf(crowd[i], sizeof(crowd[i]), "c%02d", i);
        crowded[i] = crowd[i];
        result += wstats_add_values(stats, crowded[i], T0, json_pack("{s:i}", "v", 0));
    }
    result += wstats_save_ended(stats, T0 + 60);
    clock_ms = 1000;
    for(int minute=-1; minute<103; minute++) {
        time_t t = T0 + (minute < 0? DAY: 2*DAY + minute*60);
        if(minute == -1) {
            for(int i=0; i<90; i+=3) {
                make_writable(&crowded[i + 1], 2, FALSE);
            }
        } else if(minute == 0) {
            result += expect("11. they failed, and the store is well", json_integer(said_failed), "60");
            make_writable(crowded, 90, FALSE);
        } else if(minute == 100) {
            result += expect("11. nobody is written", json_integer(said_written), "0");
            make_writable(crowded, 90, TRUE);
        }
        for(int i=0; crowded[i]; i++) {
            result += wstats_add_values(stats, crowded[i], t, json_pack("{s:i}", "v", minute));
        }
        wstats_save_ended(stats, t + 60);
        clock_ms += 60*1000;
    }
    clock_ms = 0;
    gobj_log_del_handler("count");
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    result += expect("11. each one that failed says it is written again",
        json_boolean(said_failed > 60 && said_written == said_failed), "true");
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);
    wstats_close(stats);

    /*  12. The clock goes back to a day that was purged  */
    set_expected_results("12. a purged period", json_pack(
        "[{s:s, s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s, s:i}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}]",
        #define IN_PURGED "The time of the statistics is in a period that was purged: the records are lost until a later one, look at the clock"
        #define OUT_OF_PURGED "The time of the statistics is out of the purged period"
        "msg", IN_PURGED, "group", "p1", "t", "2000-01-02T00:00:00.0+0000",
        "msg", IN_PURGED, "group", "p2",
        "msg", IN_PURGED, "group", "p3",
        "msg", IN_PURGED, "group", "p4",
        "msg", OUT_OF_PURGED, "group", "p1", "lost", 3,
        "msg", OUT_OF_PURGED, "group", "p2",
        "msg", OUT_OF_PURGED, "group", "p3",
        "msg", OUT_OF_PURGED, "group", "p4"
    ), NULL, NULL, 1);
    stats = wstats_open(0, tranger, metrics());
    static const char *purged[] = {"p1", "p2", "p3", "p4", 0};
    static const int times[] = {
        0, DAY, 2*DAY, 3*DAY,               // the first three days go
        DAY, DAY + 60, DAY + 120, 3*DAY + 60, 3*DAY + 3600, 0
    };
    for(int n=0; n == 0 || times[n]; n++) {
        if(n == 4) {
            wstats_save_ended(stats, T0 + 4*DAY);
            for(int i=0; purged[i]; i++) {
                result += expect("12. purged", json_integer(
                    tranger2_delete_key_files(tranger, "minutes", purged[i], T0 + 3*DAY)), "3");
            }
        }
        for(int i=0; purged[i]; i++) {
            wstats_add_values(stats, purged[i], T0 + times[n], json_pack("{s:i}", "v", n));
        }
    }
    wstats_save_ended(stats, T0 + 4*DAY);
    for(int i=0; purged[i]; i++) {
        result += expect("12. minutes", points(tranger, "minutes", purged[i], json_object()),
            "[[259200, {\"v\": 3.0}], [259260, {\"v\": 7.0}], [262800, {\"v\": 8.0}]]");
        result += expect("12. the hours go on", points(tranger, "hours", purged[i], json_pack("{s:s}", "compute", "sum")),
            "[[0, {\"v\": 0}], [86400, {\"v\": 16}], [172800, {\"v\": 2}], [259200, {\"v\": 10}], [262800, {\"v\": 8}]]");
    }
    wstats_close(stats);
    result += test_json(NULL);

    /*  13. Groups with no more readings: nothing is known of them after a time  */
    #define CANNOT_WRITE "msg", "Cannot create json file", "msg", "Cannot open file to write"
    set_expected_results("13. groups that are gone", json_pack(
        "[{s:s, s:s}, {s:s}, {s:s}, {s:s, s:s}, {s:s}, {s:s}, {s:s, s:s}, {s:s}, {s:s}, {s:s, s:s}, {s:s, s:i}]",
        "msg", TOO_LONG, "group", "f1",
        NOT_WRITTEN("f1"),
        CANNOT_WRITE,
        "msg", TOO_LONG, "group", "f1",
        NOT_WRITTEN("f1"),
        "msg", "The history of statistics is closed with records lost", "lost", 3
    ), NULL, NULL, 1);
    static const char *gone[] = {"f1", 0};
    clock_ms = 1000;
    stats = wstats_open(0, tranger, json_pack("[{s:s, s:s}]", "id", "minutes", "units", "MIN"));
    result += wstats_add_values(stats, "f1", T0, json_pack("{s:i}", "v", 0));
    result += wstats_save_ended(stats, T0 + 60);
    make_writable(gone, 1, FALSE);
    static const int waits[] = {0, 59, 64, 64};     // minutes. The WARNING of a name is forgotten in an hour
    for(size_t i=0; i<ARRAY_SIZE(waits); i++) {
        clock_ms += (uint64_t)waits[i]*60*1000;
        result += wstats_save_ended(stats, T0 + 86400 + (int)i*60);
        if(i < 3) {
            wstats_add_values(stats, "f1", T0 + 86400 + (int)i*60, json_pack("{s:i, s:i}", "v", i, long_name, 1));
            result += expect("13. lost", json_integer(wstats_save_ended(stats, T0 + 86460 + (int)i*60)), "-1");
        }
    }
    wstats_close(stats);
    make_writable(gone, 1, TRUE);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    clock_ms = 0;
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
    gobj_log_register_handler("counter", 0, count_logs, 0);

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
