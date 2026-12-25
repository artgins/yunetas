/****************************************************************************
 *          tr2_stats.h
 *
 *          The history of the statistics, on timeranger2
 *
 *          V6 kept it with the same names (wstats_*, rstats_*) in files of
 *          its own. What is kept of it: a store of statistics has metrics,
 *          one for each unit of time (minutes, hours), the readings of a unit
 *          are reduced in memory, and one record is written when it ends.
 *
 *          What is different, and why:
 *            - The store is timeranger2: a metric is a topic. The retention,
 *              the compression, the encryption and the copies are the ones of
 *              the C_TRANGER that opens it (keep_days, compress_after_days).
 *            - A record has every variable of a group. V6 had a file open for
 *              each variable and metric: with the 300 variables of a node it
 *              is 300 keys, and two files open for each one.
 *            - A record keeps the count, min, max, sum and last of each
 *              variable. V6 kept the one that the configuration chose
 *              (metric_type), and its average was the one of the last value
 *              and the average before it. Now the reader chooses, and two
 *              records can be reduced again to a longer time.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <time.h>
#include <gtypes.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
#define STATS_MAX_VARIABLES     1000    /* of a group, in a record */

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct wstats_s wstats_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/

/*
    Open the history of statistics that `tranger` keeps, to write. The
    tranger is of the caller, a master, and must outlive the handle.

    `jn_metrics` (owned) are the units of time to keep, one topic for each one:

        [
            {"id": "minutes", "units": "MIN"},
            {"id": "hours", "units": "HOUR"}
        ]

    units: "SEC", "MIN", "HOUR" or "MDAY" (a day), in UTC. The files of the
    topic are of a day ("SEC", "MIN"), of a month ("HOUR") or of a year
    ("MDAY"): the retention takes whole files.

    A topic that exists is opened as it is. When its units are others, the
    call fails: the records of two units do not mix in a topic.

    Return: the handle, close it with wstats_close(). NULL (logged) when a
    metric is wrong or its topic cannot be opened.
*/
PUBLIC wstats_t *wstats_open(
    hgobj gobj,
    json_t *tranger,    // NOT owned
    json_t *jn_metrics  // owned
);

/*
    A reading of the variables of `group` at the time `t` (seconds, UTC).

    `jn_values` (owned) is a dict. A number is a value, and a boolean is 0 or
    1 (its average is the part of the time that it was true). A dict inside
    gives its names after its own and a dot: {"disks": {"sda": {"busy": 3}}}
    is the variable "disks.sda.busy". A text, a null and a list are no value:
    they are left out.

    Nothing is written while the unit of `t` goes on. The first reading of
    another unit writes the one before, also when the clock went back. A
    group with more than STATS_MAX_VARIABLES variables keeps the first ones,
    with one WARNING.

    Return 0, or -1 when a unit that ended could not be written: it is lost.
    The first loss of a group is an ERROR, that group is not tried again for
    some minutes, and when it works again an INFO says how many were lost.
    The other groups are written. When three groups begin to fail one after
    another it is the store (a full disk): another ERROR, and no group is
    tried for a minute. A group waits one minute more than the number of
    groups that fail, up to ten: with the store stopped the log has the
    errors of one try each minute, and with N groups that fail in a store
    that works the ones of about one, or of N/10 with more than ten. The
    first write that works ends the wait of all of them.

    A time in a period that was purged is not a failure of the store: a
    clock that is behind. The group has ONE WARNING, and an INFO with how
    many were lost when its time is out of that period.

    Example:
        wstats_add_values(stats, "node", time(NULL),
            json_pack("{s:f, s:{s:i}}", "cpu_percent", 38.5, "store", "free_gb", 67)
        );
*/
PUBLIC int wstats_add_values(
    wstats_t *stats,
    const char *group,
    time_t t,
    json_t *jn_values   // owned
);

/*
    Write the units that ended before `t`, of every group: a group with no
    more readings (a yuno that stopped) has nobody to write its last one.
    Call it at each period of the readings.
    Return 0, or -1 as wstats_add_values().
*/
PUBLIC int wstats_save_ended(wstats_t *stats, time_t t);

/*
    Write what is reduced of the units that go on, and free the handle.
    When the store is opened again in the same unit, that unit has two
    records: the reader reduces them to one point. What a crash loses is
    the units that went on, one of each metric.
*/
PUBLIC void wstats_close(wstats_t *stats);

/*
    The metrics of a store of statistics, the shorter unit first:

        [{"id": "minutes", "units": "MIN", "seconds": 60}, ...]

    A topic that is not of statistics is not in the list. Return is yours,
    never NULL. The tranger of the readers can be a master or not.
*/
PUBLIC json_t *rstats_list_metrics(hgobj gobj, json_t *tranger);

/*
    The groups of a metric, sorted. Return is yours, never NULL.
*/
PUBLIC json_t *rstats_list_groups(hgobj gobj, json_t *tranger, const char *metric);

/*
    The first and the last time that a group has in a metric:

        {"from_t": 1798156800, "to_t": 1798204800, "rows": 801}

    Return is yours. NULL, silent, when the metric has no such group.
*/
PUBLIC json_t *rstats_list_limits(
    hgobj gobj,
    json_t *tranger,
    const char *metric,
    const char *group
);

/*
    The names of the variables of a group, sorted: the ones of its last 60
    records. Return is yours, never NULL.
*/
PUBLIC json_t *rstats_list_variables(
    hgobj gobj,
    json_t *tranger,
    const char *metric,
    const char *group
);

/*
    The values of a group. `jn_query` (owned):

        variables   list of names. One that ends in '*' is every name that
                    begins so ("proc.*"). Empty or absent: all of them.
        from_t      first time, seconds. 0 or absent: from the first record.
        to_t        last time, seconds, included. 0 or absent: to the last one.
        compute     "average" (the default), "min", "max", "sum" or "last".
        step        seconds of each point, reduced from the records: 86400
                    gives a point for each day, UTC. Less than the unit of
                    the metric, or absent: a point for each unit.
        max_points  0 or absent: no limit.
        max_values  no more values than these in all the points, but one
                    point at least: 0 or absent, no limit. It is the bound of
                    the memory: a point has a value for each variable.
        max_ms      milliseconds of reading, 0 or absent: no limit. The call
                    reads and reduces every record between from_t and to_t
                    before it returns, whatever the step: with many
                    variables, a month of minutes is seconds of work. A yuno
                    gives it, for its loop does not turn meanwhile. It is
                    looked at between two files (a day of seconds or of
                    minutes, a month of hours, a year of days), so the call
                    can last one file more.

    Return is yours, NULL (logged) when `compute` is none of those or the
    history cannot be opened. The points are in the order of the time:

        {
            "metric": "minutes", "units": "MIN", "group": "node",
            "compute": "average", "step": 60,
            "points": [
                {"t": 1798204800, "t2": "2026-12-25T13:20:00.0+0000",
                 "values": {"cpu_percent": 3.2}}
            ],
            "truncated": false,     true: max_points, max_values or max_ms cut it. The
                                    first ones in time are here, each one whole, also
                                    when the clock went back while they were written
            "next_t": 0,            truncated: from_t of the query that goes on. With no
                                    points and a next_t after from_t, there are none
                                    until then; not after it, max_ms was not enough for
                                    one point of that step
            "load_failed": false    true: a file could not be read, points are missing
        }

    A point has only the variables that had a value in it.

    Example, the highest CPU of each hour of the last day:
        json_t *jn_data = rstats_get_data(gobj, tranger, "minutes", "node",
            json_pack("{s:[s], s:I, s:s, s:i}",
                "variables", "cpu_percent",
                "from_t", (json_int_t)time(NULL) - 86400,
                "compute", "max",
                "step", 3600
            )
        );
*/
PUBLIC json_t *rstats_get_data(
    hgobj gobj,
    json_t *tranger,
    const char *metric,
    const char *group,
    json_t *jn_query    // owned
);

#ifdef __cplusplus
}
#endif
