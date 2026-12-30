/****************************************************************************
 *          node_alerts.c
 *
 *          What somebody has to look at in the node, and the email that says
 *          it (see node_alerts.h)
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <time.h>

#include "node_alerts.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define MAX_LINES   100     // of each section of the email
#define MAX_YUNOS   10      // named in a line

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *text_of(json_t *row, const char *key)
{
    const char *text = json_string_value(json_object_get(row, key));
    return text? text : "";
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void node_alert_on(json_t *alerts, const char *key, json_t *row)
{
    json_int_t since = json_integer_value(json_object_get(row, "since"));
    if(since <= 0) {
        since = (json_int_t)time(NULL);
    }

    json_t *before = json_object_get(alerts, key);
    BOOL lasts = before && json_integer_value(json_object_get(before, "until"))==0;
    json_int_t times = json_integer_value(json_object_get(before, "times"));
    if(lasts) {
        since = json_integer_value(json_object_get(before, "since"));
    } else {
        times++;
    }

    json_object_set_new(row, "since", json_integer(since));
    json_object_set_new(row, "until", json_integer(0));
    json_object_set_new(row, "times", json_integer(times));
    json_object_set_new(row, "mailed", json_boolean(json_is_true(json_object_get(before, "mailed"))));
    json_object_set_new(alerts, key, row);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void node_alert_off(json_t *alerts, const char *key)
{
    json_t *row = json_object_get(alerts, key);
    if(row && json_integer_value(json_object_get(row, "until"))==0) {
        json_object_set_new(row, "until", json_integer((json_int_t)time(NULL)));
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL node_alerts_to_mail(json_t *alerts)
{
    const char *key; json_t *row;
    json_object_foreach(alerts, key, row) {
        if(!json_is_true(json_object_get(row, "mailed")) ||
                json_integer_value(json_object_get(row, "until")) > 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void format_time(char *bf, size_t bfsize, json_int_t epoch)
{
    time_t t = (time_t)epoch;
    struct tm tm;
    bf[0] = 0;
    if(localtime_r(&t, &tm)) {
        strftime(bf, bfsize, "%Y-%m-%d %H:%M:%S %z", &tm);
    }
}

/***************************************************************************
 *  A section of the email: the alerts of `rows` ({key: row}), a line for each
 *  why and detail, with the yunos that have it. The ones of other nodes
 *  (node_alert, in the node of a control center) after the others: they are
 *  the ones that do not fit, and the next email says them. Return how many
 *  alerts it says; they are added to `said`.
 ***************************************************************************/
PRIVATE int add_section(gbuffer_t *gbuf, const char *title, json_t *rows, BOOL ended, json_t *said)
{
    if(json_object_size(rows)==0) {
        return 0;
    }
    gbuffer_printf(gbuf, "\n%s\n", title);

    json_t *lines = json_object();  // {"kind`why`detail": {key: row}}
    const char *key; json_t *row;
    for(int of_other_nodes = 0; of_other_nodes < 2; of_other_nodes++) {
        json_object_foreach(rows, key, row) {
            if((strcmp(text_of(row, "why"), "node_alert")==0) != of_other_nodes) {
                continue;
            }
            json_t *jn_line = json_sprintf("%s`%s`%s",
                text_of(row, "kind"), text_of(row, "why"), text_of(row, "detail")
            );
            json_t *same = json_object_get(lines, json_string_value(jn_line));
            if(!same) {
                same = json_object();
                json_object_set_new(lines, json_string_value(jn_line), same);
            }
            json_object_set(same, key, row);
            JSON_DECREF(jn_line)
        }
    }

    int n = 0;
    int alerts_said = 0;
    const char *line; json_t *same;
    json_object_foreach(lines, line, same) {
        if(++n > MAX_LINES) {
            gbuffer_printf(gbuf, "- ... and %d more, in the next email\n", (int)json_object_size(lines) - MAX_LINES);
            break;
        }
        json_t *first = NULL;
        int yunos = 0;
        gbuffer_printf(gbuf, "- ");
        json_object_foreach(same, key, row) {
            if(!first) {
                first = row;
            }
            if(yunos < MAX_YUNOS) {
                gbuffer_printf(gbuf, "%s%s", yunos? ", ":"", text_of(row, "yuno"));
            }
            yunos++;
            json_object_set_new(said, key, json_deep_copy(row));
        }
        if(yunos > MAX_YUNOS) {
            gbuffer_printf(gbuf, " and %d more", yunos - MAX_YUNOS);
        }
        alerts_said += yunos;
        gbuffer_printf(gbuf, ": %s (%s): %s\n", text_of(first, "kind"), text_of(first, "why"), text_of(first, "detail"));

        char since[64];
        char until[64];
        format_time(since, sizeof(since), json_integer_value(json_object_get(first, "since")));
        format_time(until, sizeof(until), json_integer_value(json_object_get(first, "until")));
        int times = (int)json_integer_value(json_object_get(first, "times"));
        gbuffer_printf(gbuf, "  since %s", since);
        if(ended) {
            gbuffer_printf(gbuf, ", over %s", until);
        }
        if(times > 1) {
            gbuffer_printf(gbuf, ", %d times", times);
        }
        gbuffer_printf(gbuf, "\n");
    }
    JSON_DECREF(lines)
    return alerts_said;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *node_alerts_email(json_t *alerts, const char *node)
{
    json_t *started = json_object();
    json_t *passed = json_object(); // started and ended, with no email between
    json_t *ended = json_object();
    int lasting = 0;

    const char *key; json_t *row;
    json_object_foreach(alerts, key, row) {
        BOOL mailed = json_is_true(json_object_get(row, "mailed"));
        BOOL over = json_integer_value(json_object_get(row, "until")) > 0;
        if(!over) {
            lasting++;
        }
        if(!mailed) {
            json_object_set(over? passed : started, key, row);
        } else if(over) {
            json_object_set(ended, key, row);
        }
    }

    gbuffer_t *gbuf = gbuffer_create(4*1024, 256*1024);
    if(!gbuf) {
        // Error already logged
        JSON_DECREF(started)
        JSON_DECREF(passed)
        JSON_DECREF(ended)
        return NULL;
    }
    json_t *jn_said = json_object();
    gbuffer_printf(gbuf, "Node %s\n", node);
    int n_started = add_section(gbuf, "Started:", started, FALSE, jn_said);
    int n_passed = add_section(gbuf, "Started, and over now:", passed, TRUE, jn_said);
    int n_ended = add_section(gbuf, "Over:", ended, TRUE, jn_said);
    gbuffer_printf(gbuf, "\nAlerts now: %d. To see them: ycommand -c 'list-alerts'\n", lasting);

    json_t *jn_email = json_pack("{s:o, s:s, s:o}",
        "subject", json_sprintf("%s: %d alerts started, %d over",
            node, n_started + n_passed, n_ended + n_passed
        ),
        "body", (char *)gbuffer_cur_rd_pointer(gbuf),
        "said", jn_said     // owned
    );
    GBUFFER_DECREF(gbuf)
    JSON_DECREF(started)
    JSON_DECREF(passed)
    JSON_DECREF(ended)
    return jn_email;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void node_alerts_mailed(json_t *alerts, json_t *said)
{
    const char *key; json_t *jn_row_said;
    json_object_foreach(said, key, jn_row_said) {
        json_t *row = json_object_get(alerts, key);
        if(json_integer_value(json_object_get(row, "until")) > 0) {
            json_object_del(alerts, key);
        } else if(row) {
            json_object_set_new(row, "mailed", json_true());
            json_object_set_new(row, "times", json_integer(0));
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void node_alerts_not_mailed(json_t *alerts, json_t *said)
{
    const char *key; json_t *jn_row_said;
    json_object_foreach(said, key, jn_row_said) {
        json_t *row = json_object_get(alerts, key);
        if(!row) {
            if(json_integer_value(json_object_get(jn_row_said, "until")) > 0) {
                json_object_set_new(alerts, key, json_deep_copy(jn_row_said));  // its end is not said
            }
            continue;   // one that lasted then, and is not there: over, with nobody to mail
        }
        json_object_set(row, "mailed", json_object_get(jn_row_said, "mailed"));
        json_object_set_new(row, "times", json_integer(
            json_integer_value(json_object_get(row, "times")) +
            json_integer_value(json_object_get(jn_row_said, "times"))
        ));
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void node_alerts_drop_ended(json_t *alerts)
{
    const char *key; json_t *row; void *n;
    json_object_foreach_safe(alerts, n, key, row) {
        if(json_integer_value(json_object_get(row, "until")) > 0) {
            json_object_del(alerts, key);
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int node_alerts_limit_ended(json_t *alerts, int max)
{
    int dropped = 0;
    while(TRUE) {
        int ended = 0;
        const char *first = NULL;       // the one that ended first
        json_int_t first_until = 0;
        const char *key; json_t *row;
        json_object_foreach(alerts, key, row) {
            json_int_t until = json_integer_value(json_object_get(row, "until"));
            if(until > 0) {
                ended++;
                if(!first || until < first_until) {
                    first = key;
                    first_until = until;
                }
            }
        }
        if(ended <= max || !first) {
            return dropped;
        }
        json_object_del(alerts, first);
        dropped++;
    }
}
