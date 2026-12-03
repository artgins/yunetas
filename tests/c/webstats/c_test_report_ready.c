/***********************************************************************
 *          c_test_report_ready.c
 *
 *          Drives C_WEBSTATS through two runs of the same day and checks
 *          the report each run publishes (EV_REPORT_READY).
 *
 *          1) The access log holds REQUESTS lines of DAY: report-day DAY
 *             stores the day and publishes it (REQUESTS requests). Two
 *             of the lines fetch a script, one from a browser and one
 *             from a headless browser. A headless browser is a program,
 *             so the day has VISITORS visitor. Up to 7.32.13 it had two.
 *             The error log holds the [notice] of a reload and three
 *             [error]: a reload is no fault, so the day has ERRORS errors.
 *             Up to 7.32.13 the notice was one more. Two of the errors are
 *             written by nginx without escaping, as a visitor asks for
 *             them:
 *               - a long path of characters of three bytes. Its signature
 *                 (511 bytes) and its sample (512 bytes) end inside a
 *                 character. Up to 7.32.13 jansson refused the signature
 *                 as a key and freed it, and the run then used it: the
 *                 day lost the signature, and the heap was written after
 *                 free. Its sample was refused too, and stayed empty.
 *               - a path of quotes and characters of three bytes, whose
 *                 signature, escaped for the mail, is cut inside a
 *                 character. Up to 7.32.13 the mail was no UTF-8: it was
 *                 not sent, and preview-report answered no body.
 *             Each signature must be in the day with its sample, and
 *             preview-report must answer the body.
 *          2) The access log is emptied (as when the day has rotated
 *             away) and report-day DAY runs again: it reads nothing, keeps
 *             the stored day, and must publish THAT one. Up to 7.25.20 it
 *             mailed the stored report and published the empty one.
 *             Between the two runs the day is stored again with a
 *             top-level "gbuffer" key (a foreign or tampered record): the
 *             second run drops it, says it with a WARNING, and publishes
 *             the day. Up to 7.30.17 the publish took the integer for a
 *             gbuffer: SIGSEGV.
 *
 *          The second run is posted to ourselves: EV_REPORT_READY is
 *          published from inside the run, before webstats is idle again.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <string.h>

#include <c_webstats.h>
#include "c_test_report_ready.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BASE        "/tmp/test_webstats_report_ready"
#define DAY         "2026-09-01"
#define REQUESTS    3
#define VISITORS    1
#define ERRORS      3

#define EURO        "\xe2\x82\xac"      // a character of three bytes
#define MAX_SIGNATURE   511             // bytes of a signature, webstats' cap
#define MAX_SAMPLE      512             // bytes of a sample, webstats' cap

#define BROWSER     "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 " \
                    "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
#define HEADLESS    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 " \
                    "(KHTML, like Gecko) HeadlessChrome/159.0.8154.6 Safari/537.36"

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int write_file(hgobj gobj, const char *name, const char *content);
PRIVATE int write_error_log(hgobj gobj);
PRIVATE int ask_report_day(hgobj gobj);
PRIVATE void check_first_report(hgobj gobj, json_t *kw);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
GOBJ_DEFINE_EVENT(EV_SECOND_RUN);

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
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
    hgobj webstats;
    int runs;
} PRIVATE_DATA;




                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *lines[REQUESTS] = {
        "203.0.113.1 - - [01/Sep/2026:10:00:00 +0200] \"GET / HTTP/1.1\" 200 123 \"-\" \"Mozilla/5.0\"\n",
        "203.0.113.2 - - [01/Sep/2026:10:00:01 +0200] \"GET /app.js HTTP/1.1\" 200 123 \"-\" \"" BROWSER "\"\n",
        "203.0.113.3 - - [01/Sep/2026:10:00:02 +0200] \"GET /app.js HTTP/1.1\" 200 123 \"-\" \"" HEADLESS "\"\n"
    };
    char content[4*512] = "";
    for(int i = 0; i < REQUESTS; i++) {
        strncat(content, lines[i], sizeof(content) - strlen(content) - 1);
    }
    write_file(gobj, "access.log", content);

    write_error_log(gobj);

    priv->webstats = gobj_find_service("webstats", TRUE);
    gobj_subscribe_event(priv->webstats, EV_REPORT_READY, 0, gobj);

    ask_report_day(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_unsubscribe_event(priv->webstats, EV_REPORT_READY, 0, gobj);

    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Write a log file of the test
 ***************************************************************************/
PRIVATE int write_file(hgobj gobj, const char *name, const char *content)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), BASE, "logs", name, NULL);

    FILE *file = fopen(path, "w");
    if(!file) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write a log file of the test",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }
    fputs(content, file);
    fclose(file);
    return 0;
}

/***************************************************************************
 *  The error log of the day: a reload, and the three errors.
 *
 *  nginx writes the error log as it is, with no escaping: the path of a
 *  request for "/x%E2%82%AC..." is written as text of three-byte
 *  characters, and one for "/%22%22..." as quotes.
 *
 *  - The long path: its signature, "[error] open() \"/srv/www/x" (26 bytes)
 *    and the characters, reaches the cap of 511 bytes two bytes into a
 *    character; its sample, the first 512 bytes of the line, too.
 *  - The quotes: each one is 6 bytes in the mail (&quot;). 330 of them
 *    and the start of the signature are 2010 bytes, and the escape of the
 *    mail stops at 2041: 31 bytes into the characters that follow, one
 *    byte into the eleventh one.
 ***************************************************************************/
PRIVATE int write_error_log(hgobj gobj)
{
    gbuffer_t *gbuf = gbuffer_create(4*1024, 64*1024);
    if(!gbuf) {
        // Error already logged
        return -1;
    }

    gbuffer_printf(gbuf, "%s",
        "2026/09/01 10:00:00 [notice] 1234#1234: signal process started\n"
        "2026/09/01 10:00:01 [error] 1234#1234: *5 open() \"/srv/www/missing.png\" failed "
        "(2: No such file or directory), client: 203.0.113.2, server: example.com, "
        "request: \"GET /missing.png HTTP/1.1\", host: \"example.com\"\n"
    );

    gbuffer_printf(gbuf, "%s", "2026/09/01 10:00:02 [error] 1234#1234: *6 open() \"/srv/www/x");
    for(int i = 0; i < 200; i++) {
        gbuffer_printf(gbuf, "%s", EURO);
    }
    gbuffer_printf(gbuf, "%s",
        "\" failed (2: No such file or directory), client: 203.0.113.2, server: example.com, "
        "request: \"GET /x HTTP/1.1\", host: \"example.com\"\n"
    );

    gbuffer_printf(gbuf, "%s", "2026/09/01 10:00:03 [error] 1234#1234: *7 open() \"/srv/www/");
    for(int i = 0; i < 330; i++) {
        gbuffer_printf(gbuf, "%s", "\"");
    }
    for(int i = 0; i < 40; i++) {
        gbuffer_printf(gbuf, "%s", EURO);
    }
    gbuffer_printf(gbuf, "%s",
        "\" failed (2: No such file or directory), client: 203.0.113.2, server: example.com, "
        "request: \"GET /q HTTP/1.1\", host: \"example.com\"\n"
    );

    gbuffer_append_char(gbuf, 0);
    int ret = write_file(gobj, "error.log", gbuffer_cur_rd_pointer(gbuf));
    GBUFFER_DECREF(gbuf)
    return ret;
}

/***************************************************************************
 *  The report of the first run: what it must say. Every difference is
 *  named in one error.
 ***************************************************************************/
PRIVATE void check_first_report(hgobj gobj, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_wrong = json_array();

    json_int_t requests = kw_get_int(gobj, kw, "totals`requests", -1, 0);
    if(requests != REQUESTS) {
        json_array_append_new(jn_wrong, json_sprintf("requests %ld, not %d", (long)requests, REQUESTS));
    }
    json_int_t visitors = kw_get_int(gobj, kw, "visitors`count", -1, 0);
    if(visitors != VISITORS) {
        json_array_append_new(jn_wrong, json_sprintf("visitors %ld, not %d", (long)visitors, VISITORS));
    }
    json_int_t errors = kw_get_int(gobj, kw, "errors`total", -1, 0);
    if(errors != ERRORS) {
        json_array_append_new(jn_wrong, json_sprintf("errors %ld, not %d", (long)errors, ERRORS));
    }

    /*
     *  Every error has its signature, and every signature its sample.
     */
    json_int_t distinct = kw_get_int(gobj, kw, "errors`distinct", -1, 0);
    if(distinct != ERRORS) {
        json_array_append_new(jn_wrong, json_sprintf("signatures %ld, not %d", (long)distinct, ERRORS));
    }
    json_t *jn_by_signature = kw_get_list(gobj, kw, "errors`by_signature", 0, 0);
    if((json_int_t)json_array_size(jn_by_signature) != ERRORS) {
        json_array_append_new(jn_wrong, json_sprintf("rows of signatures %d, not %d",
            (int)json_array_size(jn_by_signature), ERRORS
        ));
    }
    size_t idx;
    json_t *jn_row;
    json_array_foreach(jn_by_signature, idx, jn_row) {
        const char *signature = kw_get_str(gobj, jn_row, "signature", "", 0);
        const char *sample = kw_get_str(gobj, jn_row, "sample", "", 0);
        if(strlen(signature) > MAX_SIGNATURE) {
            json_array_append_new(jn_wrong, json_sprintf("a signature of %d bytes",
                (int)strlen(signature)
            ));
        }
        if(empty_string(sample) || strlen(sample) > MAX_SAMPLE) {
            json_array_append_new(jn_wrong, json_sprintf("a sample of %d bytes, signature '%.40s'",
                (int)strlen(sample), signature
            ));
        }
    }

    /*
     *  The mail of the day, as it would be sent.
     */
    json_t *jn_resp = gobj_command(priv->webstats, "preview-report report_date=" DAY, 0, gobj);
    int result = (int)kw_get_int(gobj, jn_resp, "result", -1, 0);
    json_t *jn_html = kw_get_dict_value(gobj, jn_resp, "data", 0, 0);
    if(result < 0 || !json_is_string(jn_html) || json_string_length(jn_html) == 0) {
        json_array_append_new(jn_wrong, json_sprintf("preview-report gave no body (result %d): %s",
            result, kw_get_str(gobj, jn_resp, "comment", "", 0)
        ));
    }
    JSON_DECREF(jn_resp)

    if(json_array_size(jn_wrong) == 0) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "First run published the day",
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "First run published a wrong report",
            "wrong",        "%j", jn_wrong,
            NULL
        );
    }
    JSON_DECREF(jn_wrong)
}

/***************************************************************************
 *  report-day DAY, not mailed
 ***************************************************************************/
PRIVATE int ask_report_day(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_resp = gobj_command(priv->webstats, "report-day report_date=" DAY " send=0", 0, gobj);
    int result = (int)kw_get_int(gobj, jn_resp, "result", -1, 0);
    JSON_DECREF(jn_resp)
    if(result < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "report-day refused",
            NULL
        );
        set_yuno_must_die();
        return -1;
    }
    return 0;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A run ended: the report it publishes
 ***************************************************************************/
PRIVATE int ac_report_ready(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t requests = kw_get_int(gobj, kw, "totals`requests", -1, 0);
    priv->runs++;

    if(priv->runs == 1) {
        check_first_report(gobj, kw);

        /*
         *  The day stored again with a top-level "gbuffer" key, as a
         *  foreign or tampered record would have it: the second run keeps
         *  it and publishes it. Up to 7.30.17 the publish increfed it as a
         *  kw, gbuffer_incref() of the integer: SIGSEGV.
         */
        hgobj gobj_tranger = gobj_find_service("tranger_webstats", TRUE);
        json_t *tranger = gobj_tranger? gobj_read_pointer_attr(gobj_tranger, "tranger") : NULL;
        json_t *poisoned = json_deep_copy(kw);
        json_object_set_new(poisoned, "gbuffer", json_integer(4096));
        md2_record_ex_t md = {0};
        if(!tranger || tranger2_append_record(tranger, "daily_stats", 0, 0, &md, poisoned) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "The day with a gbuffer key was not stored",
                NULL
            );
        }

        write_file(gobj, "access.log", "");
        write_file(gobj, "error.log", "");
        gobj_post_event(gobj, EV_SECOND_RUN, 0, gobj);

    } else {
        if(requests == REQUESTS) {
            gobj_log_info(gobj, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Second run published the stored day",
                NULL
            );
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Second run published the empty report, not the stored one",
                "requests",     "%ld", (long)requests,
                NULL
            );
        }
        set_yuno_must_die();
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The first run is over: the same day again, with nothing to read
 ***************************************************************************/
PRIVATE int ac_second_run(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    ask_report_day(gobj);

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
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_REPORT_READY);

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
        {EV_REPORT_READY,           ac_report_ready,            0},
        {EV_SECOND_RUN,             ac_second_run,              0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_REPORT_READY,   0},
        {EV_SECOND_RUN,     0},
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
PUBLIC int register_c_test_report_ready(void)
{
    return create_gclass(C_TEST_REPORT_READY);
}
