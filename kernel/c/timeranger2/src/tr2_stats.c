/****************************************************************************
 *          tr2_stats.c
 *
 *          The history of the statistics, on timeranger2. See tr2_stats.h
 *
 *          A record of a metric:
 *
 *              {
 *                  "id": "node",
 *                  "t": 1798204800,        the start of its unit
 *                  "values": {
 *                      "cpu_percent": [6, 1.5, 40.2, 60.6, 3.1],
 *                      "cpus": [6, 8]
 *                  }
 *              }
 *
 *          The array of a variable is [count, min, max, sum, last], or
 *          [count, value] when every reading of the unit had that value: most
 *          of them do. The __t__ of the record is the start of its unit too,
 *          so the files hold the time that their names say.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <float.h>
#include <limits.h>
#include <math.h>

#include <kwid.h>
#include <helpers.h>
#include "timeranger2.h"
#include "tr2_stats.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define UNITS_VAR           "stats_units"   /* in topic_var.json: the topic is a metric */
#define RETRY_MS            (60*1000)       /* after a write that failed, the next one */
#define RETRY_TURNS         10              /* the longest wait of a group that fails, in RETRY_MS */
#define FAILED_STOP         3               /* groups that begin to fail with no good write between: it is the store */
#define LAST_RECORDS        60              /* where the names of the variables are read */
#define FORGET_MS           (3600*1000)     /* and three units: what is known of a group with no more readings */

enum {
    R_MIN = 0,
    R_MAX,
    R_SUM,
    R_LAST,
    R_FIELDS
};

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct {
    const char *units;
    int seconds;
    const char *filename_mask;
} units_t;

/*
 *  The readings of a variable, reduced
 */
typedef struct {
    json_int_t n;
    BOOL real;                      // d[] has them, else i[]
    json_int_t i[R_FIELDS];
    double d[R_FIELDS];
} reduced_t;

struct wstats_s {
    hgobj gobj;
    json_t *tranger;
    /*
     *  [{id, seconds, groups: {<group>: {t, values: {<name>: [n,min,max,sum,last]}}}}]
     */
    json_t *metrics;
    /*
     *  {"many": {<group>: t_forget}, "long": {...}}: the groups whose WARNING is
     *  said. t_forget (msectimer): no reading was so since long ago
     */
    json_t *warned;
    /*
     *  {<metric>: {<group>: {t_retry, lost, t_forget}}}: the groups that cannot
     *  be written. t_retry (msectimer): that group is not tried before
     */
    json_t *failing;
    int n_failing;                  // groups in it, of all the metrics
    int failed_in_a_row;            // groups that began to fail since the last good write
    uint64_t t_retry;               // msectimer: the store is stopped, no group is tried before
    json_int_t lost;                // records not tried by it
    json_int_t lost_of_gone;        // of groups that are not known any more
    json_t *in_purged;              // {<metric>: {<group>: {lost, t_forget}}}: records of a purged period
};

typedef struct {
    hgobj gobj;
    json_t *variables;              // not owned
    const units_t *units;           // of the metric
    json_t *points;                 // [{t, values: {<name>: [n,min,max,sum,last]}}]
    json_int_t file_t;              // where the time of the file that is read begins, -1: none yet
    json_int_t step;
    json_int_t max_points;
    json_int_t max_values;
    json_int_t n_values;            // in `points`
    uint64_t t_end;                 // msectimer of max_ms, 0: no limit
    json_int_t next_t;              // truncated: the time of the first point that is not here
    BOOL truncated;
} query_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE const units_t units_table[] = {
    {"SEC",     1,      "%Y-%m-%d"},
    {"MIN",     60,     "%Y-%m-%d"},
    {"HOUR",    3600,   "%Y-%m"},
    {"MDAY",    86400,  "%Y"},
    {0, 0, 0}
};

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const units_t *find_units(const char *units)
{
    for(const units_t *u = units_table; u->units; u++) {
        if(units && strcasecmp(u->units, units)==0) {
            return u;
        }
    }
    return NULL;
}

/***************************************************************************
 *  The units of a topic of statistics, NULL when it is another topic
 ***************************************************************************/
PRIVATE const units_t *units_of_topic(json_t *topic)
{
    return find_units(json_string_value(json_object_get(topic, UNITS_VAR)));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void reduced_to_real(reduced_t *r)
{
    if(!r->real) {
        for(int k=0; k<R_FIELDS; k++) {
            r->d[k] = (double)r->i[k];
        }
        r->real = TRUE;
    }
}

/***************************************************************************
 *  From a value, or from the array of a record. FALSE: it is no value
 ***************************************************************************/
PRIVATE BOOL reduced_from_json(json_t *jn, reduced_t *r)
{
    memset(r, 0, sizeof(*r));

    if(json_is_array(jn)) {
        size_t size = json_array_size(jn);
        if(size == 2) {
            json_int_t n = json_integer_value(json_array_get(jn, 0));
            json_t *jn_value = json_array_get(jn, 1);
            if(n <= 0 || json_is_array(jn_value) || !reduced_from_json(jn_value, r)) {
                return FALSE;
            }
            r->n = n;
            json_int_t sum = 0;
            if(!r->real && !__builtin_mul_overflow(r->i[R_LAST], n, &sum)) {
                r->i[R_SUM] = sum;
            } else {
                reduced_to_real(r);
                r->d[R_SUM] = r->d[R_LAST] * (double)n;
            }
            return TRUE;
        }
        if(size != 1 + R_FIELDS) {
            return FALSE;
        }
        r->n = json_integer_value(json_array_get(jn, 0));
        if(r->n <= 0) {
            return FALSE;
        }
        for(int k=0; k<R_FIELDS; k++) {
            json_t *jn_field = json_array_get(jn, (size_t)k + 1);
            if(!json_is_number(jn_field)) {
                return FALSE;
            }
            if(json_is_real(jn_field)) {
                r->real = TRUE;
            }
            r->i[k] = json_integer_value(jn_field);
            r->d[k] = json_number_value(jn_field);
        }
        return TRUE;
    }

    if(json_is_real(jn)) {
        r->real = TRUE;
    } else if(!json_is_integer(jn) && !json_is_boolean(jn)) {
        return FALSE;
    }
    r->n = 1;
    for(int k=0; k<R_FIELDS; k++) {
        r->i[k] = json_is_boolean(jn)? (json_is_true(jn)? 1 : 0) : json_integer_value(jn);
        r->d[k] = json_real_value(jn);
    }
    return TRUE;
}

/***************************************************************************
 *  `b` comes after `a`
 ***************************************************************************/
PRIVATE void reduced_merge(reduced_t *a, reduced_t b)
{
    json_int_t sum = 0;
    if(a->real || b.real || __builtin_add_overflow(a->i[R_SUM], b.i[R_SUM], &sum)) {
        reduced_to_real(a);
        reduced_to_real(&b);
        a->d[R_MIN] = MIN(a->d[R_MIN], b.d[R_MIN]);
        a->d[R_MAX] = MAX(a->d[R_MAX], b.d[R_MAX]);
        a->d[R_SUM] += b.d[R_SUM];
        a->d[R_LAST] = b.d[R_LAST];
    } else {
        a->i[R_MIN] = MIN(a->i[R_MIN], b.i[R_MIN]);
        a->i[R_MAX] = MAX(a->i[R_MAX], b.i[R_MAX]);
        a->i[R_SUM] = sum;
        a->i[R_LAST] = b.i[R_LAST];
    }
    a->n += b.n;
}

/***************************************************************************
 *  A json has no infinite: a sum of reals that passes the largest is it
 ***************************************************************************/
PRIVATE json_t *real_to_json(double d)
{
    if(isnan(d)) {
        d = 0;
    } else if(isinf(d)) {
        d = d > 0? DBL_MAX : -DBL_MAX;
    }
    return json_real(d);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *field_to_json(const reduced_t *r, int k)
{
    return r->real? real_to_json(r->d[k]) : json_integer(r->i[k]);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *reduced_to_json(const reduced_t *r, BOOL compact)
{
    json_t *jn = json_array();
    json_array_append_new(jn, json_integer(r->n));
    BOOL one_value = r->real? r->d[R_MIN] == r->d[R_MAX] : r->i[R_MIN] == r->i[R_MAX];
    if(compact && one_value) {
        json_array_append_new(jn, field_to_json(r, R_LAST));
        return jn;
    }
    for(int k=0; k<R_FIELDS; k++) {
        json_array_append_new(jn, field_to_json(r, k));
    }
    return jn;
}

/***************************************************************************
 *  Reduce `jn_value` in the variable `name` of `jn_values`
 *  FALSE: it is no value
 ***************************************************************************/
PRIVATE BOOL merge_in(json_t *jn_values, const char *name, json_t *jn_value)
{
    reduced_t b;
    if(!reduced_from_json(jn_value, &b)) {
        return FALSE;
    }
    reduced_t a;
    json_t *jn_before = json_object_get(jn_values, name);
    if(jn_before && reduced_from_json(jn_before, &a)) {
        reduced_merge(&a, b);
    } else {
        a = b;
    }
    json_object_set_new(jn_values, name, reduced_to_json(&a, FALSE));
    return TRUE;
}




            /***************************
             *      Writer
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PUBLIC wstats_t *wstats_open(
    hgobj gobj,
    json_t *tranger,    // NOT owned
    json_t *jn_metrics  // owned
)
{
    if(!tranger || !json_is_array(jn_metrics) || json_array_size(jn_metrics) == 0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "A history of statistics needs a tranger and a list of metrics",
            NULL
        );
        JSON_DECREF(jn_metrics)
        return NULL;
    }

    json_t *metrics = json_array();
    int idx; json_t *jn_metric;
    json_array_foreach(jn_metrics, idx, jn_metric) {
        const char *id = json_string_value(json_object_get(jn_metric, "id"));
        const char *units_name = json_string_value(json_object_get(jn_metric, "units"));
        const units_t *units = find_units(units_name);
        if(empty_string(id) || !units) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "A metric of statistics needs an id, and the units SEC, MIN, HOUR or MDAY",
                "id",           "%s", id?id:"",
                "units",        "%s", units_name?units_name:"",
                NULL
            );
            JSON_DECREF(metrics)
            JSON_DECREF(jn_metrics)
            return NULL;
        }

        json_t *topic = tranger2_create_topic(
            tranger,
            id,
            "id",
            "",
            json_pack("{s:s}", "filename_mask", units->filename_mask),
            sf_string_key,
            json_object(),
            json_pack("{s:s}", UNITS_VAR, units->units)
        );
        if(!topic) {
            // Error already logged
            JSON_DECREF(metrics)
            JSON_DECREF(jn_metrics)
            return NULL;
        }
        if(units_of_topic(topic) != units) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "The topic of a metric of statistics has other units",
                "id",           "%s", id,
                "units",        "%s", units->units,
                "topic_units",  "%s", kw_get_str(gobj, topic, UNITS_VAR, "", 0),
                NULL
            );
            JSON_DECREF(metrics)
            JSON_DECREF(jn_metrics)
            return NULL;
        }
        json_array_append_new(metrics, json_pack("{s:s, s:i, s:{}}",
            "id", id,
            "seconds", units->seconds,
            "groups"
        ));
    }
    JSON_DECREF(jn_metrics)

    wstats_t *stats = gbmem_malloc(sizeof(wstats_t));
    if(!stats) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory for a history of statistics",
            NULL
        );
        JSON_DECREF(metrics)
        return NULL;
    }
    stats->gobj = gobj;
    stats->tranger = tranger;
    stats->metrics = metrics;
    stats->warned = json_object();
    stats->failing = json_object();
    stats->in_purged = json_object();
    return stats;
}

/***************************************************************************
 *  The dict of a metric in `jn_metrics`, made if it is not there
 ***************************************************************************/
PRIVATE json_t *groups_of_metric(json_t *jn_metrics, const char *metric_id)
{
    json_t *jn_groups = json_object_get(jn_metrics, metric_id);
    if(!jn_groups) {
        jn_groups = json_object();
        json_object_set_new(jn_metrics, metric_id, jn_groups);
    }
    return jn_groups;
}

/***************************************************************************
 *  Until when something is known of a group with no more readings (a yuno that
 *  was deleted). `metric_id` NULL: it is of no metric
 ***************************************************************************/
PRIVATE json_t *time_to_forget(wstats_t *stats, const char *metric_id)
{
    json_int_t seconds = 0;
    int idx; json_t *jn_metric;
    json_array_foreach(stats->metrics, idx, jn_metric) {
        if(metric_id && strcmp(json_string_value(json_object_get(jn_metric, "id")), metric_id) == 0) {
            seconds = json_integer_value(json_object_get(jn_metric, "seconds"));
        }
    }
    return json_integer((json_int_t)start_msectimer((uint64_t)(FORGET_MS + 3*seconds*1000)));
}

/***************************************************************************
 *  A record of the group is lost. With `failed`, it was tried
 ***************************************************************************/
PRIVATE void record_lost(wstats_t *stats, const char *metric_id, const char *group, BOOL failed)
{
    hgobj gobj = stats->gobj;

    json_t *jn_groups = groups_of_metric(stats->failing, metric_id);
    json_t *jn_failing = json_object_get(jn_groups, group);
    BOOL first = jn_failing? FALSE : TRUE;
    if(first) {
        jn_failing = json_object();
        json_object_set_new(jn_groups, group, jn_failing);
        stats->n_failing++;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "A group of the statistics cannot be written: its next records are lost, until it can",
            "metric",       "%s", metric_id,
            "group",        "%s", group,
            NULL
        );
    }
    json_object_set_new(jn_failing, "lost",
        json_integer(json_integer_value(json_object_get(jn_failing, "lost")) + 1)
    );
    json_object_set_new(jn_failing, "t_forget", time_to_forget(stats, metric_id));
    if(!failed) {
        return;
    }

    /*
     *  Each try is an ERROR in the log: the groups that fail take turns, about
     *  one in each RETRY_MS, however many they are. With the store stopped, the
     *  next try is so of another group, that can be a good one
     */
    json_object_set_new(jn_failing, "t_retry", json_integer((json_int_t)start_msectimer(
        (uint64_t)MIN(stats->n_failing + 1, RETRY_TURNS) * RETRY_MS
    )));

    /*
     *  A group that fails again says nothing of the others: with damaged
     *  files in some groups, the rest are written
     */
    if(first) {
        stats->failed_in_a_row++;
    }
    if(stats->t_retry) {
        stats->t_retry = start_msectimer(RETRY_MS);     // stopped, and this was the look at it
    } else if(first && stats->failed_in_a_row >= FAILED_STOP) {
        stats->t_retry = start_msectimer(RETRY_MS);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The history of statistics cannot be written: the next records are lost, until it can",
            "retry_ms",     "%d", (int)RETRY_MS,
            NULL
        );
    }
}

/***************************************************************************
 *  The time of a record is in a period that the retention purged: the clock
 *  is, or was, not well. It says nothing of the store
 ***************************************************************************/
PRIVATE void record_in_purged(wstats_t *stats, const char *metric_id, const char *group, json_int_t t)
{
    hgobj gobj = stats->gobj;

    json_t *jn_groups = groups_of_metric(stats->in_purged, metric_id);
    json_int_t lost = json_integer_value(json_object_get(json_object_get(jn_groups, group), "lost"));
    if(lost == 0) {
        char t2[90];
        t2timestamp(t2, sizeof(t2), (time_t)t, FALSE);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The time of the statistics is in a period that was purged: the records are lost until a later one, look at the clock",
            "metric",       "%s", metric_id,
            "group",        "%s", group,
            "t",            "%s", t2,
            NULL
        );
    }
    json_object_set_new(jn_groups, group, json_pack("{s:I, s:o}",
        "lost", lost + 1, "t_forget", time_to_forget(stats, metric_id)
    ));
}

/***************************************************************************
 *  A record of the group is written
 ***************************************************************************/
PRIVATE void record_written(wstats_t *stats, const char *metric_id, const char *group)
{
    hgobj gobj = stats->gobj;

    stats->failed_in_a_row = 0;

    json_t *jn_groups = json_object_get(stats->failing, metric_id);
    json_t *jn_failing = json_object_get(jn_groups, group);
    if(jn_failing) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "A group of the statistics is written again",
            "metric",       "%s", metric_id,
            "group",        "%s", group,
            "lost",         "%lld", (long long)json_integer_value(json_object_get(jn_failing, "lost")),
            NULL
        );
        json_object_del(jn_groups, group);
        stats->n_failing--;
    }

    if(stats->t_retry) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The history of statistics is written again",
            "lost",         "%lld", (long long)stats->lost,
            NULL
        );
        stats->t_retry = 0;
        stats->lost = 0;

        /*
         *  The groups that failed meanwhile are tried now, not in their turn
         */
        const char *id;
        json_object_foreach(stats->failing, id, jn_groups) {
            const char *name;
            json_object_foreach(jn_groups, name, jn_failing) {
                json_object_set_new(jn_failing, "t_retry", json_integer(0));
            }
        }
    }

    jn_groups = json_object_get(stats->in_purged, metric_id);
    json_int_t lost = json_integer_value(json_object_get(json_object_get(jn_groups, group), "lost"));
    if(lost > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The time of the statistics is out of the purged period",
            "metric",       "%s", metric_id,
            "group",        "%s", group,
            "lost",         "%lld", (long long)lost,
            NULL
        );
        json_object_del(jn_groups, group);
    }
}

/***************************************************************************
 *  Write the unit of a group
 ***************************************************************************/
PRIVATE int write_unit(wstats_t *stats, const char *metric_id, const char *group, json_t *jn_unit)
{
    json_t *jn_values = json_object_get(jn_unit, "values");
    if(json_object_size(jn_values) == 0) {
        return 0;
    }
    json_t *jn_failing = json_object_get(json_object_get(stats->failing, metric_id), group);
    if(stats->t_retry && !test_msectimer(stats->t_retry)) {
        stats->lost++;
        if(jn_failing) {
            json_object_set_new(jn_failing, "t_forget", time_to_forget(stats, metric_id));  // it has readings
        }
        return -1;  // Error already logged, by the writes that failed
    }
    uint64_t t_retry = (uint64_t)json_integer_value(json_object_get(jn_failing, "t_retry"));
    if(t_retry && !test_msectimer(t_retry)) {
        record_lost(stats, metric_id, group, FALSE);
        return -1;  // Error already logged, by the write that failed
    }

    json_t *jn_compact = json_object();
    const char *name; json_t *jn_value;
    json_object_foreach(jn_values, name, jn_value) {
        reduced_t r;
        if(reduced_from_json(jn_value, &r)) {
            json_object_set_new(jn_compact, name, reduced_to_json(&r, TRUE));
        }
    }

    json_int_t t = json_integer_value(json_object_get(jn_unit, "t"));
    json_t *jn_record = json_pack("{s:s, s:I, s:o}", "id", group, "t", t, "values", jn_compact);
    if(tranger2_record_in_purged_period(stats->tranger, metric_id, (uint64_t)t, jn_record)) {
        record_in_purged(stats, metric_id, group, t);
        JSON_DECREF(jn_record)
        return -1;  // Warning already logged
    }
    md2_record_ex_t md_record;
    int ret = tranger2_append_record(
        stats->tranger,
        metric_id,
        (uint64_t)t,
        0,
        &md_record,
        jn_record   // owned
    );
    if(ret < 0) {
        // Error already logged
        record_lost(stats, metric_id, group, TRUE);
        return -1;
    }
    record_written(stats, metric_id, group);
    return 0;
}

/***************************************************************************
 *  Reduce the values of a reading in the ones of a unit
 ***************************************************************************/
PRIVATE void merge_reading(
    wstats_t *stats,
    const char *group,
    json_t *jn_unit_values,
    const char *prefix,
    json_t *jn_values
)
{
    hgobj gobj = stats->gobj;

    const char *key; json_t *jn_value;
    json_object_foreach(jn_values, key, jn_value) {
        char name[NAME_MAX];
        int len = snprintf(name, sizeof(name), "%s%s%s", prefix, *prefix? "." : "", key);
        BOOL fits = len >= 0 && len < (int)sizeof(name);
        if(fits && json_is_object(jn_value)) {
            merge_reading(stats, group, jn_unit_values, name, jn_value);
            continue;
        }
        if(!json_is_number(jn_value) && !json_is_boolean(jn_value) && !json_is_object(jn_value)) {
            continue;   // no value: a text, a null, a list
        }
        if(!fits || (!json_object_get(jn_unit_values, name) &&
                json_object_size(jn_unit_values) >= STATS_MAX_VARIABLES)) {
            json_t *jn_warned = groups_of_metric(stats->warned, fits? "many" : "long");
            BOOL said = json_object_get(jn_warned, group)? TRUE : FALSE;
            json_object_set_new(jn_warned, group, time_to_forget(stats, NULL));
            if(!said) {
                gobj_log_warning(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", fits?
                        "A group of statistics has too many variables: the rest are not kept" :
                        "A variable of statistics has a name too long: it is not kept",
                    "group",        "%s", group,
                    "variable",     "%s", name,
                    "max",          "%d", fits? STATS_MAX_VARIABLES : (int)sizeof(name) - 1,
                    NULL
                );
            }
            continue;
        }
        merge_in(jn_unit_values, name, jn_value);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int wstats_add_values(
    wstats_t *stats,
    const char *group,
    time_t t,
    json_t *jn_values   // owned
)
{
    if(!stats || empty_string(group) || t <= 0 || !json_is_object(jn_values)) {
        gobj_log_error(stats? stats->gobj : 0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "A reading of statistics needs its group, its time and a dict of values",
            "group",        "%s", group?group:"",
            NULL
        );
        JSON_DECREF(jn_values)
        return -1;
    }

    int ret = 0;
    int idx; json_t *jn_metric;
    json_array_foreach(stats->metrics, idx, jn_metric) {
        json_int_t seconds = json_integer_value(json_object_get(jn_metric, "seconds"));
        json_int_t unit_t = (json_int_t)t - (json_int_t)t % seconds;
        json_t *jn_groups = json_object_get(jn_metric, "groups");
        json_t *jn_unit = json_object_get(jn_groups, group);
        if(jn_unit && json_integer_value(json_object_get(jn_unit, "t")) != unit_t) {
            if(write_unit(stats, json_string_value(json_object_get(jn_metric, "id")), group, jn_unit) < 0) {
                ret = -1;   // Error already logged
            }
            jn_unit = NULL;
        }
        if(!jn_unit) {
            jn_unit = json_pack("{s:I, s:{}}", "t", unit_t, "values");
            json_object_set_new(jn_groups, group, jn_unit);
        }
        merge_reading(stats, group, json_object_get(jn_unit, "values"), "", jn_values);
    }

    JSON_DECREF(jn_values)
    return ret;
}

/***************************************************************************
 *  Write the units of every group, the ones that go on at `t` too with `all`
 ***************************************************************************/
PRIVATE int write_units(wstats_t *stats, time_t t, BOOL all)
{
    int ret = 0;
    int idx; json_t *jn_metric;
    json_array_foreach(stats->metrics, idx, jn_metric) {
        const char *metric_id = json_string_value(json_object_get(jn_metric, "id"));
        json_int_t seconds = json_integer_value(json_object_get(jn_metric, "seconds"));
        json_t *jn_groups = json_object_get(jn_metric, "groups");
        void *n; const char *group; json_t *jn_unit;
        json_object_foreach_safe(jn_groups, n, group, jn_unit) {
            json_int_t unit_t = json_integer_value(json_object_get(jn_unit, "t"));
            if(!all && unit_t + seconds > (json_int_t)t) {
                continue;
            }
            if(write_unit(stats, metric_id, group, jn_unit) < 0) {
                ret = -1;   // Error already logged
            }
            json_object_del(jn_groups, group);
        }
    }
    return ret;
}

/***************************************************************************
 *  The groups with no more readings: the ones that fail make the others wait
 ***************************************************************************/
PRIVATE void forget_gone_groups(wstats_t *stats)
{
    json_t *lists[] = {stats->warned, stats->failing, stats->in_purged};
    for(size_t i = 0; i < ARRAY_SIZE(lists); i++) {
        const char *id; json_t *jn_groups;
        json_object_foreach(lists[i], id, jn_groups) {
            void *n; const char *group; json_t *jn_group;
            json_object_foreach_safe(jn_groups, n, group, jn_group) {
                json_t *jn_time = json_is_object(jn_group)? json_object_get(jn_group, "t_forget") : jn_group;
                if(!test_msectimer((uint64_t)json_integer_value(jn_time))) {
                    continue;
                }
                stats->lost_of_gone += json_integer_value(json_object_get(jn_group, "lost"));
                if(lists[i] == stats->failing) {
                    stats->n_failing--;
                }
                json_object_del(jn_groups, group);
            }
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int wstats_save_ended(wstats_t *stats, time_t t)
{
    if(!stats) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "stats NULL",
            NULL
        );
        return -1;
    }
    int ret = write_units(stats, t, FALSE);
    forget_gone_groups(stats);
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void wstats_close(wstats_t *stats)
{
    if(!stats) {
        return;
    }
    write_units(stats, 0, TRUE);
    json_int_t lost = stats->lost + stats->lost_of_gone;
    const char *metric_id; json_t *jn_groups;
    json_object_foreach(stats->failing, metric_id, jn_groups) {
        const char *group; json_t *jn_failing;
        json_object_foreach(jn_groups, group, jn_failing) {
            lost += json_integer_value(json_object_get(jn_failing, "lost"));
        }
    }
    json_object_foreach(stats->in_purged, metric_id, jn_groups) {
        const char *group; json_t *jn_lost;
        json_object_foreach(jn_groups, group, jn_lost) {
            lost += json_integer_value(json_object_get(jn_lost, "lost"));
        }
    }
    if(lost > 0) {
        gobj_log_warning(stats->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The history of statistics is closed with records lost",
            "lost",         "%lld", (long long)lost,
            NULL
        );
    }
    JSON_DECREF(stats->metrics)
    JSON_DECREF(stats->warned)
    JSON_DECREF(stats->failing)
    JSON_DECREF(stats->in_purged)
    GBMEM_FREE(stats)
}




            /***************************
             *      Reader
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int compare_names(const void *a, const void *b)
{
    return strcmp(*(const char * const *)a, *(const char * const *)b);
}

/***************************************************************************
 *  A list of texts, sorted. `jn_names` owned
 ***************************************************************************/
PRIVATE json_t *sort_names(hgobj gobj, json_t *jn_names)
{
    size_t size = json_array_size(jn_names);
    if(size < 2) {
        return jn_names;
    }
    const char **names = gbmem_malloc(size * sizeof(char *));
    if(!names) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory to sort the names of the statistics: they go as they are",
            NULL
        );
        return jn_names;
    }
    for(size_t i=0; i<size; i++) {
        names[i] = json_string_value(json_array_get(jn_names, i));
    }
    qsort(names, size, sizeof(char *), compare_names);
    json_t *jn_sorted = json_array();
    for(size_t i=0; i<size; i++) {
        json_array_append_new(jn_sorted, json_string(names[i]));
    }
    GBMEM_FREE(names)
    JSON_DECREF(jn_names)
    return jn_sorted;
}

/***************************************************************************
 *  The topic of a metric, NULL (logged) when there is no such metric
 ***************************************************************************/
PRIVATE json_t *topic_of_metric(hgobj gobj, json_t *tranger, const char *metric)
{
    json_t *topic = empty_string(metric)? NULL : tranger2_open_topic(tranger, metric, FALSE);
    if(!topic || !units_of_topic(topic)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "No such metric of statistics",
            "metric",       "%s", metric?metric:"",
            NULL
        );
        return NULL;
    }
    return topic;
}

/***************************************************************************
 *  The units of a topic by its topic_var.json, NULL: not of statistics. The
 *  topic is not opened: an open reads the index files of its keys, and a
 *  store can have big topics that are not of statistics.
 ***************************************************************************/
PRIVATE const units_t *units_on_disk(hgobj gobj, json_t *tranger, const char *topic_name)
{
    char directory[PATH_MAX];
    if(!build_path(directory, sizeof(directory),
            kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED), topic_name, NULL)) {
        return NULL;    // Error already logged
    }
    if(!file_exists(directory, "topic_var.json")) {
        return NULL;    // a topic with no variables
    }
    json_t *jn_topic_var = load_json_from_file(gobj, directory, "topic_var.json", 0);
    const units_t *units = find_units(json_string_value(json_object_get(jn_topic_var, UNITS_VAR)));
    JSON_DECREF(jn_topic_var)   // NULL: Error already logged
    return units;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *rstats_list_metrics(hgobj gobj, json_t *tranger)
{
    json_t *jn_metrics = json_array();
    json_t *jn_topics = sort_names(gobj, tranger2_list_topic_names(tranger));
    json_t *jn_units = json_array();    // of each topic: its row in units_table, -1 when it has none
    int idx; json_t *jn_topic_name;
    json_array_foreach(jn_topics, idx, jn_topic_name) {
        const units_t *units = units_on_disk(gobj, tranger, json_string_value(jn_topic_name));
        json_array_append_new(jn_units, json_integer(units? units - units_table: -1));
    }
    for(const units_t *u = units_table; u->units; u++) {
        json_array_foreach(jn_topics, idx, jn_topic_name) {
            if(json_integer_value(json_array_get(jn_units, idx)) == u - units_table) {
                json_array_append_new(jn_metrics, json_pack("{s:O, s:s, s:i}",
                    "id", jn_topic_name,
                    "units", u->units,
                    "seconds", u->seconds
                ));
            }
        }
    }
    JSON_DECREF(jn_units)
    JSON_DECREF(jn_topics)
    return jn_metrics;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *rstats_list_groups(hgobj gobj, json_t *tranger, const char *metric)
{
    if(!topic_of_metric(gobj, tranger, metric)) {
        return json_array();    // Error already logged
    }
    return sort_names(gobj, tranger2_list_keys(tranger, metric));
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *rstats_list_limits(
    hgobj gobj,
    json_t *tranger,
    const char *metric,
    const char *group
)
{
    if(!topic_of_metric(gobj, tranger, metric)) {
        return NULL;    // Error already logged
    }
    json_t *jn_range = tranger2_topic_key_range(tranger, metric, group);
    if(!jn_range) {
        return NULL;
    }
    json_t *jn_limits = json_pack("{s:O, s:O, s:O}",
        "from_t", json_object_get(jn_range, "fr_t"),
        "to_t", json_object_get(jn_range, "to_t"),
        "rows", json_object_get(jn_range, "rows")
    );
    JSON_DECREF(jn_range)
    return jn_limits;
}

/***************************************************************************
 *  Is the variable asked? None asked: all of them
 ***************************************************************************/
PRIVATE BOOL variable_asked(json_t *jn_variables, const char *name)
{
    if(json_array_size(jn_variables) == 0) {
        return TRUE;
    }
    int idx; json_t *jn_asked;
    json_array_foreach(jn_variables, idx, jn_asked) {
        const char *asked = json_string_value(jn_asked);
        size_t len = asked? strlen(asked) : 0;
        if(len > 0 && asked[len-1] == '*') {
            if(strncmp(asked, name, len-1)==0) {
                return TRUE;
            }
        } else if(asked && strcmp(asked, name)==0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Where the time of the file of `t` begins (units_table, filename_mask)
 ***************************************************************************/
PRIVATE json_int_t begin_of_file(const units_t *units, json_int_t t)
{
    if(units->seconds < 3600) {
        return t - t % 86400;
    }
    time_t secs = (time_t)t;
    struct tm tm;
    if(!gmtime_r(&secs, &tm)) {
        return t;   // out of any calendar: a file of its own
    }
    tm.tm_sec = tm.tm_min = tm.tm_hour = 0;
    tm.tm_mday = 1;
    if(units->seconds >= 86400) {
        tm.tm_mon = 0;
    }
    return (json_int_t)timegm(&tm);
}

/***************************************************************************
 *  The point of the time `t`, made in its place. The records come almost
 *  always in the order of the time: it is looked for from the end.
 *  NULL: it is after the cut
 ***************************************************************************/
PRIVATE json_t *point_of_time(query_t *query, json_int_t t)
{
    if(query->truncated && t >= query->next_t) {
        return NULL;
    }
    size_t i = json_array_size(query->points);
    while(i > 0) {
        json_t *jn_point = json_array_get(query->points, i-1);
        json_int_t point_t = json_integer_value(json_object_get(jn_point, "t"));
        if(point_t == t) {
            return jn_point;
        }
        if(point_t < t) {
            break;
        }
        i--;
    }
    json_t *jn_point = json_pack("{s:I, s:{}}", "t", t, "values");
    json_array_insert_new(query->points, i, jn_point);
    return jn_point;
}

/***************************************************************************
 *  The points from `t` are not of the answer: the query goes on there
 ***************************************************************************/
PRIVATE void cut_points(query_t *query, json_int_t t)
{
    query->truncated = TRUE;
    query->next_t = t;
    size_t last;
    while((last = json_array_size(query->points)) > 0) {
        json_t *jn_point = json_array_get(query->points, last - 1);
        if(json_integer_value(json_object_get(jn_point, "t")) < t) {
            break;
        }
        query->n_values -= (json_int_t)json_object_size(json_object_get(jn_point, "values"));
        json_array_remove(query->points, last - 1);
    }
}

/***************************************************************************
 *  Over max_points or max_values: the last points go, never the only one
 ***************************************************************************/
PRIVATE void keep_first_points(query_t *query)
{
    size_t n;
    while((n = json_array_size(query->points)) > 1 && (
        (query->max_points > 0 && (json_int_t)n > query->max_points) ||
        (query->max_values > 0 && query->n_values > query->max_values)
    )) {
        cut_points(query, json_integer_value(
            json_object_get(json_array_get(query->points, n - 1), "t")
        ));
    }
}

/***************************************************************************
 *  A record of a group, reduced in its point.
 *
 *  The files of a key are in the order of the time, but not the records of a
 *  file: a clock that went back writes 12:00 and then 10:05. So the load ends
 *  only between two files, when no earlier time can come, and the points
 *  that go are the last ones, not the ones that came last.
 ***************************************************************************/
PRIVATE int load_record_cb(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator, don't own
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record   // must be owned
)
{
    query_t *query = (query_t *)(uintptr_t)json_integer_value(json_object_get(list, "stats_query"));

    json_int_t t = json_integer_value(json_object_get(jn_record, "t"));

    json_int_t file_t = begin_of_file(query->units, t);
    if(file_t != query->file_t) {
        if(query->file_t >= 0 && !query->truncated && query->t_end && test_msectimer(query->t_end)) {
            cut_points(query, query->step > 0? file_t - file_t % query->step : file_t);
        }
        if(query->truncated) {
            JSON_DECREF(jn_record)
            return -1;  // break the load: enough
        }
        query->file_t = file_t;
    }

    json_t *jn_point = NULL;
    const char *name; json_t *jn_value;
    json_object_foreach(json_object_get(jn_record, "values"), name, jn_value) {
        if(!variable_asked(query->variables, name)) {
            continue;
        }
        if(!jn_point) {
            jn_point = point_of_time(query, query->step > 0? t - t % query->step : t);
            if(!jn_point) {
                break;
            }
        }
        json_t *jn_values = json_object_get(jn_point, "values");
        size_t before = json_object_size(jn_values);
        merge_in(jn_values, name, jn_value);
        query->n_values += (json_int_t)(json_object_size(jn_values) - before);
    }
    keep_first_points(query);
    JSON_DECREF(jn_record)
    return 0;
}

/***************************************************************************
 *  Load the records of a group in query->points
 *  Return -1 (logged) when it cannot be opened, 1 when it is not complete
 ***************************************************************************/
PRIVATE int load_points(
    query_t *query,
    json_t *tranger,
    const char *metric,
    const char *group,
    json_t *match_cond  // owned
)
{
    json_t *topic = topic_of_metric(query->gobj, tranger, metric);
    if(!topic) {
        JSON_DECREF(match_cond)
        return -1;  // Error already logged
    }
    query->units = units_of_topic(topic);
    query->file_t = -1;

    char iterator_id[NAME_MAX];
    snprintf(iterator_id, sizeof(iterator_id), "stats-%p", (void *)query);
    json_t *iterator = tranger2_open_iterator(
        tranger,
        metric,
        group,
        match_cond,
        load_record_cb,
        iterator_id,
        "rstats",
        NULL,
        json_pack("{s:I}", "stats_query", (json_int_t)(uintptr_t)query)
    );
    if(!iterator) {
        return -1;  // Error already logged
    }
    int ret = json_is_true(json_object_get(iterator, "load_failed"))? 1 : 0;
    tranger2_close_iterator(tranger, iterator);
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *rstats_list_variables(
    hgobj gobj,
    json_t *tranger,
    const char *metric,
    const char *group
)
{
    json_t *jn_names = json_array();
    json_t *jn_range = rstats_list_limits(gobj, tranger, metric, group);
    json_int_t rows = json_integer_value(json_object_get(jn_range, "rows"));
    JSON_DECREF(jn_range)
    if(rows <= 0) {
        return jn_names;
    }

    query_t query = {
        .gobj = gobj,
        .points = json_array(),
        .step = INT_MAX         // one point, with every name
    };
    load_points(&query, tranger, metric, group, json_pack("{s:i, s:I}",
        "from_rowid", rows > LAST_RECORDS? -LAST_RECORDS : 0,
        "to_t", (json_int_t)TRANGER2_MAX_TIME
    ));
    int idx; json_t *jn_point;
    json_array_foreach(query.points, idx, jn_point) {
        const char *name; json_t *jn_value;
        json_object_foreach(json_object_get(jn_point, "values"), name, jn_value) {
            if(!json_str_in_list(gobj, jn_names, name, FALSE)) {
                json_array_append_new(jn_names, json_string(name));
            }
        }
    }
    JSON_DECREF(query.points)
    return sort_names(gobj, jn_names);
}

/***************************************************************************
 *  The value of a variable in a point
 ***************************************************************************/
PRIVATE json_t *compute_value(json_t *jn_reduced, const char *compute)
{
    reduced_t r;
    if(!reduced_from_json(jn_reduced, &r)) {
        return json_null();
    }
    if(strcasecmp(compute, "min")==0) {
        return field_to_json(&r, R_MIN);
    } else if(strcasecmp(compute, "max")==0) {
        return field_to_json(&r, R_MAX);
    } else if(strcasecmp(compute, "sum")==0) {
        return field_to_json(&r, R_SUM);
    } else if(strcasecmp(compute, "last")==0) {
        return field_to_json(&r, R_LAST);
    }
    reduced_to_real(&r);
    return real_to_json(r.d[R_SUM] / (double)r.n);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *rstats_get_data(
    hgobj gobj,
    json_t *tranger,
    const char *metric,
    const char *group,
    json_t *jn_query    // owned
)
{
    const char *compute = kw_get_str(gobj, jn_query, "compute", "", 0);
    if(empty_string(compute)) {
        compute = "average";
    }
    static const char *computes[] = {"average", "min", "max", "sum", "last", 0};
    BOOL known = FALSE;
    for(int i=0; computes[i]; i++) {
        if(strcasecmp(compute, computes[i])==0) {
            compute = computes[i];
            known = TRUE;
            break;
        }
    }
    if(!known) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "compute of statistics is none of average, min, max, sum, last",
            "compute",      "%s", compute,
            NULL
        );
        JSON_DECREF(jn_query)
        return NULL;
    }

    json_t *topic = topic_of_metric(gobj, tranger, metric);
    if(!topic) {
        // Error already logged
        JSON_DECREF(jn_query)
        return NULL;
    }
    const units_t *units = units_of_topic(topic);

    json_int_t from_t = kw_get_int(gobj, jn_query, "from_t", 0, 0);
    json_int_t to_t = kw_get_int(gobj, jn_query, "to_t", 0, 0);
    json_int_t step = kw_get_int(gobj, jn_query, "step", 0, 0);
    if(step < units->seconds) {
        step = units->seconds;
    }

    query_t query = {
        .gobj = gobj,
        .variables = json_object_get(jn_query, "variables"),
        .points = json_array(),
        .step = step,
        .max_points = kw_get_int(gobj, jn_query, "max_points", 0, 0),
        .max_values = kw_get_int(gobj, jn_query, "max_values", 0, 0)
    };
    json_int_t max_ms = kw_get_int(gobj, jn_query, "max_ms", 0, 0);
    if(max_ms > 0) {
        query.t_end = start_msectimer(max_ms);
    }
    json_t *match_cond = json_pack("{s:I}",
        "to_t", to_t > 0? to_t : (json_int_t)TRANGER2_MAX_TIME
    );
    if(from_t > 0) {
        json_object_set_new(match_cond, "from_t", json_integer(from_t));
    }
    int ret = 0;
    json_t *jn_range = tranger2_topic_key_range(tranger, metric, group);
    if(jn_range) {
        ret = load_points(&query, tranger, metric, group, match_cond);
        JSON_DECREF(jn_range)
    } else {
        JSON_DECREF(match_cond)     // no such group: no points
    }
    if(ret < 0) {
        // Error already logged
        JSON_DECREF(query.points)
        JSON_DECREF(jn_query)
        return NULL;
    }

    int idx; json_t *jn_point;
    json_array_foreach(query.points, idx, jn_point) {
        char t2[90];
        t2timestamp(t2, sizeof(t2), (time_t)json_integer_value(json_object_get(jn_point, "t")), FALSE);
        json_t *jn_values = json_object();
        const char *name; json_t *jn_reduced;
        json_object_foreach(json_object_get(jn_point, "values"), name, jn_reduced) {
            json_object_set_new(jn_values, name, compute_value(jn_reduced, compute));
        }
        json_object_set_new(jn_point, "t2", json_string(t2));
        json_object_set_new(jn_point, "values", jn_values);
    }

    json_t *jn_data = json_pack("{s:s, s:s, s:s, s:s, s:I, s:o, s:b, s:I, s:b}",
        "metric", metric,
        "units", units->units,
        "group", group,
        "compute", compute,
        "step", step,
        "points", query.points,     // owned
        "truncated", query.truncated,
        "next_t", query.next_t,
        "load_failed", ret > 0
    );
    JSON_DECREF(jn_query)
    return jn_data;
}
