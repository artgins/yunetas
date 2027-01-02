/***********************************************************************
 *          C_TEST_DETAILS.C
 *
 *          Driver of the logcenter test: the details of its summary, the
 *          filters of its log file, and EV_LOG_ERRORS.
 *
 *          The yuno has two services: `logcenter` (C_LOGCENTER, compiled
 *          into this test, on LOGCENTER_URL, with send_summary_disabled,
 *          log_errors_period 1000 and mem_alert_percent 101, which every
 *          memory is below) and this driver, the default one.
 *
 *          PHASE_DETAILS: five records of three yunos, from a plain socket,
 *              and a warning of this process. `display-summary details=1`
 *              has one row for each error or warning, the worst level
 *              first, with its yunos and its detail, and no example: only
 *              `display-summary-examples` has the first record. Without
 *              `details` it has no rows. `previous=1`
 *              answers -1: there is no previous log file.
 *          PHASE_TOLD: one EV_LOG_ERRORS has those rows, one for each yuno,
 *              and the alert mem_low of logcenter.
 *          PHASE_FILTERS: `search` and `tail` by level, yuno, msgset and
 *              time, and what they refuse.
 *          PHASE_ONLY_ERRORS: with log_errors_level "error" a warning is
 *              not told.
 *          PHASE_NEW_FILE: the log file is made longer than its maximum, so
 *              the next record begins another one. `previous=1` has the
 *              summary of the file of before, with its details, and the
 *              summary has only that record. Then `reset-counters
 *              keep_file=1` keeps the log file, and `reset-counters`
 *              empties it.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdio.h>
#include <inttypes.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "c_test_details.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define POLL_MSEC   50
#define MAX_POLLS   100     /* 5 s, below logcenter's first disk and memory check (10 s) */

#define PATH_MSG    "path NOT FOUND, default value returned"
#define OWN_PROCESS     "test_logcenter_details^"    /* of this yuno in a log: the role and the name, that it has not */

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef enum {
    PHASE_SEND = 0,
    PHASE_DETAILS,
    PHASE_TOLD,
    PHASE_ONLY_ERRORS,
    PHASE_NEW_FILE,
} phase_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void send_record(hgobj gobj, int priority_byte, uint32_t sequence, const char *body);
PRIVATE void check(hgobj gobj, BOOL ok, const char *what, json_t *jn_got);
PRIVATE json_t *ask(hgobj gobj, const char *command, json_t *kw);
PRIVATE json_int_t counter(hgobj gobj, const char *name);
PRIVATE json_t *detail_row(json_t *jn_rows, const char *msg, const char *yuno);
PRIVATE void check_details(hgobj gobj);
PRIVATE BOOL errors_are_told(hgobj gobj);
PRIVATE void check_filters(hgobj gobj);
PRIVATE void check_new_file(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,          "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
PRIVATE const trace_level_t s_user_trace_level[16] = {
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    int peer_fd;
    phase_t phase;
    int polls;
    json_t *told;           // the rows of every EV_LOG_ERRORS
    int events;             // how many came
    struct sockaddr_in server_addr;
} PRIVATE_DATA;




                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->peer_fd = -1;
    priv->told = json_array();
    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->peer_fd >= 0) {
        close(priv->peer_fd);
        priv->peer_fd = -1;
    }
    JSON_DECREF(priv->told)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_stop(priv->timer);

    return 0;
}

/***************************************************************************
 *      Framework Method play
 *  The default service plays BEFORE the autoplay services: logcenter does
 *  not listen yet, so nothing is sent here.
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_timeout(priv->timer, 200);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);

    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  One record in the sender's format, with its crc, and the NUL that ends
 *  a frame for C_GSS_UDP_S
 ***************************************************************************/
PRIVATE void send_record(hgobj gobj, int priority_byte, uint32_t sequence, const char *body)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char frame[512];
    char head[12];
    uint32_t crc = 0;

    snprintf(head, sizeof(head), "%c%08"PRIX32, priority_byte, sequence);
    for(size_t i=0; i<strlen(head); i++) {
        crc += (uint32_t)(unsigned char)head[i];
    }
    for(size_t i=0; i<strlen(body); i++) {
        crc += (uint32_t)(unsigned char)body[i];
    }
    snprintf(frame, sizeof(frame), "%s%s%08"PRIX32, head, body, crc);

    if(sendto(priv->peer_fd, frame, strlen(frame) + 1, 0,
            (struct sockaddr *)&priv->server_addr, sizeof(priv->server_addr)) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: sendto() FAILED",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
}

/***************************************************************************
 *  A failed check is an ERROR, which the list of logs of main.c has not
 ***************************************************************************/
PRIVATE void check(hgobj gobj, BOOL ok, const char *what, json_t *jn_got)
{
    if(ok) {
        return;
    }
    char *s_got = json2uglystr(jn_got);
    printf("TEST: %s: %s\n", what, s_got? s_got : "");
    GBMEM_FREE(s_got)
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "TEST: check FAILED",
        "what",         "%s", what,
        NULL
    );
}

/***************************************************************************
 *  A command of logcenter. Its answer is yours
 ***************************************************************************/
PRIVATE json_t *ask(hgobj gobj, const char *command, json_t *kw)
{
    return gobj_command(gobj_find_service("logcenter", TRUE), command, kw, gobj);
}

/***************************************************************************
 *  A counter of the stats
 ***************************************************************************/
PRIVATE json_int_t counter(hgobj gobj, const char *name)
{
    json_t *jn_stats = gobj_stats(gobj_find_service("logcenter", TRUE), "", json_object(), gobj);
    json_int_t n = json_integer_value(json_object_get(json_object_get(jn_stats, "data"), name));
    JSON_DECREF(jn_stats)
    return n;
}

/***************************************************************************
 *  The row of a msg, of `yuno` if it is not NULL (a row of EV_LOG_ERRORS)
 ***************************************************************************/
PRIVATE json_t *detail_row(json_t *jn_rows, const char *msg, const char *yuno)
{
    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        const char *msg_ = json_string_value(json_object_get(jn_row, "msg"));
        const char *yuno_ = json_string_value(json_object_get(jn_row, "yuno"));
        if(msg_ && strcmp(msg_, msg)==0 && (!yuno || (yuno_ && strcmp(yuno_, yuno)==0))) {
            return jn_row;
        }
    }
    return NULL;
}

/***************************************************************************
 *  What a row has: its level, its detail and how many
 ***************************************************************************/
PRIVATE BOOL row_is(json_t *jn_row, const char *level, const char *detail, int count)
{
    return jn_row &&
        strcmp(json_string_value(json_object_get(jn_row, "level")), level)==0 &&
        strcmp(json_string_value(json_object_get(jn_row, "detail")), detail)==0 &&
        json_integer_value(json_object_get(jn_row, "count"))==count;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL has_examples(json_t *jn_rows)
{
    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        if(json_object_get(jn_row, "example")) {
            return TRUE;
        }
    }
    return FALSE;
}

PRIVATE void check_example(hgobj gobj, BOOL previous)
{
    json_t *jn_resp = ask(gobj, "display-summary-examples", json_pack("{s:b}", "previous", previous));
    json_t *jn_rows = json_object_get(json_object_get(jn_resp, "data"), "Details");
    json_t *jn_example = json_object_get(detail_row(jn_rows, PATH_MSG, NULL), "example");
    const char *timestamp = json_string_value(json_object_get(jn_example, "timestamp"));
    check(gobj, timestamp && strncmp(timestamp, "2020-01-02T10:00:00", 19)==0,
        previous? "the example of the previous file is the first record": "the example is the first record", jn_resp
    );
    JSON_DECREF(jn_resp)
}

PRIVATE void check_details(hgobj gobj)
{
    json_t *jn_resp = ask(gobj, "display-summary", json_pack("{s:b}", "details", 1));
    json_t *jn_data = json_object_get(jn_resp, "data");
    json_t *jn_rows = json_object_get(jn_data, "Details");

    check(gobj, json_array_size(jn_rows)==3, "a row for each error or warning", jn_rows);
    json_t *jn_first = json_array_get(jn_rows, 0);
    check(gobj, row_is(jn_first, "ERROR", "", 1), "the worst level is the first row", jn_rows);

    json_t *jn_row = detail_row(jn_rows, PATH_MSG, NULL);
    check(gobj, row_is(jn_row, "WARNING", "a`b", 3), "the row of the path: its detail and its count", jn_row);
    json_t *jn_yunos = json_pack("{s:i, s:i}", "gate^one", 2, "gate^two", 1);
    check(gobj, json_equal(json_object_get(jn_row, "yunos"), jn_yunos), "the yunos of the path", jn_row);
    JSON_DECREF(jn_yunos)
    check(gobj, !has_examples(jn_rows), "the summary gives no example", jn_rows);
    check(gobj, json_is_string(json_object_get(jn_row, "first")) && json_is_string(json_object_get(jn_row, "last")),
        "the first and the last time", jn_row
    );

    jn_row = detail_row(jn_rows, "a warning of logcenter itself", NULL);
    jn_yunos = json_pack("{s:i}", OWN_PROCESS, 1);
    check(gobj, row_is(jn_row, "WARNING", "", 1) && json_equal(json_object_get(jn_row, "yunos"), jn_yunos),
        "an own warning is counted, with this yuno", jn_rows
    );
    JSON_DECREF(jn_yunos)
    check(gobj, counter(gobj, "Warning")==4 && counter(gobj, "Error")==1 && counter(gobj, "Info")==1,
        "the counters, with the own warning", jn_data
    );
    JSON_DECREF(jn_resp)

    jn_resp = ask(gobj, "display-summary", json_object());
    jn_data = json_object_get(jn_resp, "data");
    check(gobj, !json_object_get(jn_data, "Details") && json_is_string(json_object_get(jn_data, "Since")),
        "without details: no rows, and since when it counts", jn_data
    );
    JSON_DECREF(jn_resp)

    jn_resp = ask(gobj, "display-summary", json_pack("{s:b}", "previous", 1));
    check(gobj, kw_get_int(gobj, jn_resp, "result", 0, 0)==-1, "no previous summary yet", jn_resp);
    JSON_DECREF(jn_resp)

    check_example(gobj, FALSE);
    jn_resp = ask(gobj, "display-summary-examples", json_pack("{s:b}", "previous", 1));
    check(gobj, kw_get_int(gobj, jn_resp, "result", 0, 0)==-1, "no previous examples yet", jn_resp);
    JSON_DECREF(jn_resp)
}

/***************************************************************************
 *  Did the rows of the first records come, and the alert of the memory?
 ***************************************************************************/
PRIVATE BOOL errors_are_told(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return row_is(detail_row(priv->told, PATH_MSG, "gate^one"), "WARNING", "a`b", 2) &&
        row_is(detail_row(priv->told, PATH_MSG, "gate^two"), "WARNING", "a`b", 1) &&
        row_is(detail_row(priv->told, "it failed", "db^x"), "ERROR", "", 1) &&
        row_is(detail_row(priv->told, "a warning of logcenter itself", OWN_PROCESS),
            "WARNING", "", 1) &&
        detail_row(priv->told, "Alert: somebody has to look at it", OWN_PROCESS) &&
        !detail_row(priv->told, "it works", NULL);
}

/***************************************************************************
 *  How many records a search or a tail answers, -1 if it is refused
 ***************************************************************************/
PRIVATE int records_of(hgobj gobj, const char *command, json_t *kw, const char **pcomment, char *bf, size_t bfsize)
{
    json_t *jn_resp = ask(gobj, command, kw);
    int n = kw_get_int(gobj, jn_resp, "result", -1, 0) < 0? -1 :
        (int)json_array_size(json_object_get(jn_resp, "data"));
    const char *comment = json_string_value(json_object_get(jn_resp, "comment"));
    snprintf(bf, bfsize, "%s", comment? comment : "");
    if(pcomment) {
        *pcomment = bf;
    }
    JSON_DECREF(jn_resp)
    return n;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check_filters(hgobj gobj)
{
    struct {
        const char *command;
        const char *filter;     // json, with single quotes
        int records;            // -1: refused
        const char *comment;    // what its comment has, NULL: anything
    } cases[] = {
        {"search",  "{'log_level': 'error'}",                               1,  NULL},
        {"search",  "{'log_yuno': 'gate'}",                                 4,  NULL},
        {"search",  "{'log_yuno': 'gate^one'}",                             3,  NULL},
        {"search",  "{'log_yuno': 'gat'}",                                  0,  NULL},
        {"search",  "{'log_msgset': 'Other'}",                              1,  NULL},
        {"search",  "{'since': '2020-01-02T10:00:01', 'until': '2020-01-02T10:00:03'}", 3, NULL},
        {"search",  "{'text': 'works', 'log_yuno': 'gate'}",                1,  NULL},
        {"search",  "{'text': 'works', 'log_yuno': 'db'}",                  0,  NULL},
        {"search",  "{'log_yuno': 'gate', 'maxcount': '2'}",                2,  "the first 2 records"},
        {"search",  "{}",                                                   -1, "What text?"},
        {"search",  "{'log_level': 'bad'}",                                 -1, "What log_level?"},
        {"search",  "{'log_level': 'audit'}",                               -1, "What log_level?"},     // it has no level in the file
        {"search",  "{'since': 'a bad'}",                                   -1, "What since?"},
        {"tail",    "{'log_yuno': 'gate', 'lines': '1'}",                   1,  NULL},
        {"tail",    "{'log_yuno': 'gate', 'log_level': 'WARNING'}",         3,  NULL},
        {"tail",    "{'log_level': 'bad'}",                                 -1, "What log_level?"},
    };
    for(size_t i=0; i<ARRAY_SIZE(cases); i++) {
        char filter[256];
        char bf[512];
        const char *comment;
        snprintf(filter, sizeof(filter), "%s", cases[i].filter);
        helper_quote2doublequote(filter);
        int n = records_of(gobj, cases[i].command, string2json(filter, TRUE), &comment, bf, sizeof(bf));
        if(n != cases[i].records || (cases[i].comment && !strstr(comment, cases[i].comment))) {
            printf("TEST: %s %s: %d records, expected %d. %s\n",
                cases[i].command, filter, n, cases[i].records, comment
            );
            check(gobj, FALSE, cases[i].filter, NULL);
        }
    }
}

/***************************************************************************
 *  The log file began again: the summary of before, and this one
 ***************************************************************************/
PRIVATE void check_new_file(hgobj gobj)
{
    json_t *jn_resp = ask(gobj, "display-summary", json_pack("{s:b, s:b}", "previous", 1, "details", 1));
    json_t *jn_data = json_object_get(jn_resp, "data");
    json_t *jn_counters = json_object_get(jn_data, "Global Counters");
    json_t *jn_rows = json_object_get(jn_data, "Details");
    check(gobj, json_integer_value(json_object_get(jn_counters, "Error"))==2 &&
        json_integer_value(json_object_get(jn_counters, "Warning"))==6 &&
        json_integer_value(json_object_get(jn_counters, "Info"))==1,
        "the counters of the previous file", jn_data
    );
    check(gobj, json_array_size(jn_rows)==6 && row_is(detail_row(jn_rows, PATH_MSG, NULL), "WARNING", "a`b", 3),
        "the details of the previous file", jn_rows
    );
    check(gobj, !has_examples(jn_rows), "the previous summary gives no example", jn_rows);
    check_example(gobj, TRUE);
    check(gobj, json_is_string(json_object_get(jn_data, "Since")) && json_is_string(json_object_get(jn_data, "Until")) &&
        json_object_get(jn_data, "Global Errors"),
        "the times and the errors of the previous file", jn_data
    );
    JSON_DECREF(jn_resp)

    jn_resp = ask(gobj, "display-summary", json_pack("{s:b}", "previous", 1));
    check(gobj, kw_get_int(gobj, jn_resp, "result", -1, 0)==0 &&
        !json_object_get(json_object_get(jn_resp, "data"), "Details"),
        "the previous summary with no details", jn_resp
    );
    JSON_DECREF(jn_resp)

    jn_resp = ask(gobj, "display-summary", json_pack("{s:b}", "details", 1));
    jn_data = json_object_get(jn_resp, "data");
    check(gobj, json_array_size(json_object_get(jn_data, "Details"))==0 && !json_object_get(jn_data, "Global Errors") &&
        counter(gobj, "Error")==0 && counter(gobj, "Warning")==0,
        "the summary is of the new file", jn_data
    );
    JSON_DECREF(jn_resp)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check_reset(hgobj gobj)
{
    struct stat st = {0};
    rotatory_flush(0);
    json_t *jn_resp = ask(gobj, "reset-counters", json_pack("{s:b}", "keep_file", 1));
    check(gobj, counter(gobj, "Info")==0 && stat(LOG_FILE, &st)==0 && st.st_size > 0,
        "reset-counters keep_file=1 keeps the log file", jn_resp
    );
    JSON_DECREF(jn_resp)

    jn_resp = ask(gobj, "reset-counters", json_object());
    check(gobj, stat(LOG_FILE, &st)==0 && st.st_size == 0, "reset-counters empties the log file", jn_resp);
    JSON_DECREF(jn_resp)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL open_peer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    memset(&priv->server_addr, 0, sizeof(priv->server_addr));
    priv->server_addr.sin_family = AF_INET;
    priv->server_addr.sin_port = htons(LOGCENTER_PORT);
    priv->server_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    priv->peer_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if(priv->peer_fd < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: socket() FAILED",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void phase_done(hgobj gobj, const char *msg, phase_t next)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", msg,
        NULL
    );
    priv->phase = next;
    priv->polls = 0;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The phases, see the header. What a phase waits for is asked each
 *  POLL_MSEC.
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    hgobj logcenter = gobj_find_service("logcenter", TRUE);
    BOOL waiting = FALSE;

    switch(priv->phase) {
        case PHASE_SEND:
            if(!open_peer(gobj)) {
                // Error already logged
                set_yuno_must_die();
                KW_DECREF(kw)
                return -1;
            }
            gobj_subscribe_event(logcenter, EV_LOG_ERRORS, NULL, gobj);

            #define PATH_RECORD(second, yuno) \
                "{\"timestamp\": \"2020-01-02T10:00:0" second ".000000000+0100\", \"process\": \"" yuno "\", " \
                "\"msgset\": \"Test\", \"msg\": \"" PATH_MSG "\", \"path\": \"a`b\"}"
            send_record(gobj, '4', 1, PATH_RECORD("0", "gate^one"));
            send_record(gobj, '4', 2, PATH_RECORD("1", "gate^one"));
            send_record(gobj, '4', 3, PATH_RECORD("2", "gate^two"));
            send_record(gobj, '3', 4,       // its timestamp is not its first field
                "{\"process\": \"db^x\", \"timestamp\": \"2020-01-02T10:00:03.000000000+0100\", "
                "\"msgset\": \"Other\", \"msg\": \"it failed\"}");
            send_record(gobj, '6', 5,
                "{\"timestamp\": \"2020-01-02T10:00:04.000000000+0100\", \"process\": \"gate^one\", "
                "\"msgset\": \"Test\", \"msg\": \"it works\"}");
            priv->phase = PHASE_DETAILS;
            waiting = TRUE;
            break;

        case PHASE_DETAILS:
            if(counter(gobj, "Info") < 1) {
                waiting = TRUE;
                break;
            }
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "a warning of logcenter itself",
                NULL
            );
            check_details(gobj);
            phase_done(gobj, "TEST: the details are the ones expected", PHASE_TOLD);
            break;

        case PHASE_TOLD:
            if(!errors_are_told(gobj)) {
                waiting = TRUE;
                break;
            }
            check(gobj, priv->events==1, "the errors of a tick are told together", priv->told);
            phase_done(gobj, "TEST: the errors are told", PHASE_ONLY_ERRORS);

            check_filters(gobj);
            phase_done(gobj, "TEST: the filters answer the records expected", PHASE_ONLY_ERRORS);

            gobj_write_str_attr(logcenter, "log_errors_level", "error");
            send_record(gobj, '4', 6, "{\"msgset\": \"Test\", \"msg\": \"a warning that is not told\"}");
            send_record(gobj, '3', 7, "{\"msgset\": \"Test\", \"msg\": \"an error that is told\"}");
            break;

        case PHASE_ONLY_ERRORS:
            if(!detail_row(priv->told, "an error that is told", NULL)) {
                waiting = TRUE;
                break;
            }
            check(gobj, !detail_row(priv->told, "a warning that is not told", NULL),
                "with log_errors_level error a warning is not told", priv->told
            );
            phase_done(gobj, "TEST: only the errors are told", PHASE_NEW_FILE);

            if(truncate(LOG_FILE, 1024*1024 + 1) < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "TEST: truncate() FAILED",
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
            }
            send_record(gobj, '6', 8, "{\"msgset\": \"Test\", \"msg\": \"a new file\"}");
            break;

        case PHASE_NEW_FILE:
            if(counter(gobj, "Error") > 0 || counter(gobj, "Info") != 1) {
                waiting = TRUE;
                break;
            }
            check_new_file(gobj);
            phase_done(gobj, "TEST: the previous summary is kept", PHASE_NEW_FILE);
            check_reset(gobj);
            phase_done(gobj, "TEST: the counters are reset, with the log file and without it", PHASE_NEW_FILE);
            set_yuno_must_die();
            KW_DECREF(kw)
            return 0;
    }

    if(waiting && ++priv->polls >= MAX_POLLS) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: what the phase waits for did not come",
            "phase",        "%d", (int)priv->phase,
            NULL
        );
        print_json("told", priv->told);
        set_yuno_must_die();
        KW_DECREF(kw)
        return 0;
    }
    set_timeout(priv->timer, POLL_MSEC);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The errors that logcenter tells
 ***************************************************************************/
PRIVATE int ac_log_errors(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->events++;
    json_array_extend(priv->told, json_object_get(kw, "errors"));

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_DETAILS);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "GClass ALREADY created",
            "gclass",       "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*----------------------------------------*
     *          Define States
     *----------------------------------------*/
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,            ac_timeout,         0},
        {EV_LOG_ERRORS,         ac_log_errors,      0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_LOG_ERRORS,         0},
        {0, 0}
    };

    /*----------------------------------------*
     *          Create the gclass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,  // lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // authz_table,
        0,  // command_table,
        s_user_trace_level,
        0   // gcflag_t
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int register_c_test_details(void)
{
    return create_gclass(C_TEST_DETAILS);
}
