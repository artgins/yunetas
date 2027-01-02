/***********************************************************************
 *          c_test_attention.c
 *
 *          What needs attention in the daily report goes to the log, one
 *          ERROR for each thing, so that logcenter has it among the errors
 *          of the node. Up to 7.48.0 only the mail said it.
 *
 *          1) report-day of the day before yesterday, which has one error
 *             5xx: a rebuild tells nothing. Its error log has a signature
 *             that the next day has too.
 *          2) analyze-now: yesterday has two errors 5xx, the signature of
 *             the day before, and 25 new ones. That is 26 things: 19
 *             records, and one more for the other 7. The text of a record
 *             is the line of the mail with no markup: one signature has a
 *             tag, an ampersand, a quote and a letter of two bytes. The
 *             mail (preview-report) has the 26.
 *          3) The log of yesterday has no fault now, and analyze-now runs
 *             again: nothing is told.
 *          4) send-today, and today has an error 5xx: the day is not over,
 *             so nothing is told.
 *
 *          The days are the ones of the clock, because the run that tells
 *          is the one of yesterday. What is told is in the list of expected
 *          logs of main_attention.c.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include <c_log_reader.h>
#include <c_webstats.h>
#include "c_test_attention.h"
#include "test_days.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BASE            "/tmp/test_webstats_attention"
#define NEW_ERRORS      24      // signatures of yesterday seen once, besides the one seen 3 times

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int write_file(hgobj gobj, const char *name, const char *content);
PRIVATE int write_logs(hgobj gobj, BOOL faults);
PRIVATE void add_access_line(gbuffer_t *gbuf, int back, int status);
PRIVATE void add_error_line(gbuffer_t *gbuf, int back, const char *path);
PRIVATE int ask(hgobj gobj, const char *command, json_t *kw);
PRIVATE void check_mail(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
GOBJ_DEFINE_EVENT(EV_NEXT_DAY);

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

    priv->webstats = gobj_find_service("webstats", TRUE);
    gobj_subscribe_event(priv->webstats, EV_REPORT_READY, 0, gobj);
    write_logs(gobj, TRUE);     // Error already logged

    /*
     *  The default service plays before webstats: the first day is asked on
     *  the next cycle, when every service is playing
     */
    gobj_post_event(gobj, EV_NEXT_DAY, 0, gobj);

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
 *  A request of a day, with its status
 ***************************************************************************/
PRIVATE void add_access_line(gbuffer_t *gbuf, int back, int status)
{
    char day[64];
    gbuffer_printf(gbuf, "203.0.113.10 - - [%s] \"GET / HTTP/1.1\" %d 1 \"-\" \"curl/8\"\n",
        test_day(back, "%d/%b/%Y:00:00:00 %z", day, sizeof(day)),
        status
    );
}

/***************************************************************************
 *  An error of a day: a file that is not there
 ***************************************************************************/
PRIVATE void add_error_line(gbuffer_t *gbuf, int back, const char *path)
{
    char day[64];
    gbuffer_printf(gbuf,
        "%s [error] 723#723: *5 open() \"%s\" failed (2: No such file or directory), "
        "client: 203.0.113.10, server: a.example, request: \"GET / HTTP/1.1\"\n",
        test_day(back, "%Y/%m/%d 00:00:00", day, sizeof(day)),
        path
    );
}

/***************************************************************************
 *  The logs of the three days. Without faults, yesterday has one request
 *  that got its page.
 ***************************************************************************/
PRIVATE int write_logs(hgobj gobj, BOOL faults)
{
    int ret = 0;
    gbuffer_t *access = gbuffer_create(4*1024, 64*1024);
    gbuffer_t *error = gbuffer_create(4*1024, 64*1024);

    add_access_line(access, 2, 500);
    add_error_line(error, 2, "/srv/known");

    if(faults) {
        add_access_line(access, 1, 500);
        add_access_line(access, 1, 502);
        for(int i = 0; i < 4; i++) {
            add_error_line(error, 1, "/srv/known");
        }
        for(int i = 0; i < 3; i++) {
            add_error_line(error, 1, "/srv/<b>&'\xC3\xB1" "a");
        }
        for(int i = 0; i < NEW_ERRORS; i++) {
            char path[32];
            snprintf(path, sizeof(path), "/srv/new_%c", 'a' + i);
            add_error_line(error, 1, path);
        }
    } else {
        add_access_line(access, 1, 200);
    }

    add_access_line(access, 0, 500);

    ret += write_file(gobj, "access.log", gbuffer_cur_rd_pointer(access));
    ret += write_file(gobj, "error.log", gbuffer_cur_rd_pointer(error));
    GBUFFER_DECREF(access)
    GBUFFER_DECREF(error)

    return ret;
}

/***************************************************************************
 *  A command of webstats that starts a run. kw owned
 ***************************************************************************/
PRIVATE int ask(hgobj gobj, const char *command, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_resp = gobj_command(priv->webstats, command, kw, gobj);
    int result = (int)kw_get_int(gobj, jn_resp, "result", -1, 0);
    JSON_DECREF(jn_resp)
    if(result < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The run was refused",
            "command",      "%s", command,
            NULL
        );
        set_yuno_must_die();
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The mail of yesterday has what the log tells and what it does not
 ***************************************************************************/
PRIVATE void check_mail(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char yesterday[32];
    json_t *jn_resp = gobj_command(priv->webstats,
        "preview-report",
        json_pack("{s:s}", "report_date", test_day(1, "%Y-%m-%d", yesterday, sizeof(yesterday))),
        gobj
    );
    const char *mail = json_string_value(kw_get_dict_value(gobj, jn_resp, "data", 0, 0));
    if(!mail) {
        mail = "";
    }

    const char *wrong = NULL;
    if(!strstr(mail, "<b>2 server errors (5xx)</b>, listed in the report.")) {
        wrong = "the mail does not say the errors 5xx";
    }
    if(!strstr(mail, "New error, not among yesterday's: <code>[error] open() "
            "&quot;/srv/&lt;b&gt;&amp;&#39;\xC3\xB1" "a&quot; failed "
            "(N: No such file or directory)</code> (&times;3)")) {
        wrong = "the mail does not say the new error with markup";
    }
    int new_errors = 0;
    for(const char *p = mail; (p = strstr(p, "New error, not among yesterday's")); p++) {
        new_errors++;
    }
    if(new_errors != NEW_ERRORS + 1) {
        wrong = "the mail does not have all the new errors";
    }

    if(wrong) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", wrong,
            "new_errors",   "%d", new_errors,
            NULL
        );
    } else {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The mail has all of it",
            NULL
        );
    }
    JSON_DECREF(jn_resp)
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The next run of the test
 ***************************************************************************/
PRIVATE int ac_next_day(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char day[32];
    switch(priv->runs) {
        case 0:
            ask(gobj, "report-day", json_pack("{s:s, s:b}",     // Error already logged
                "report_date", test_day(2, "%Y-%m-%d", day, sizeof(day)),
                "send", 0
            ));
            break;
        case 1:
            ask(gobj, "analyze-now", json_object());            // Error already logged
            break;
        case 2:
            write_logs(gobj, FALSE);                            // Error already logged
            ask(gobj, "analyze-now", json_object());            // Error already logged
            break;
        default:
            ask(gobj, "send-today", json_object());             // Error already logged
            break;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A report is ready: what it had to tell is told already
 ***************************************************************************/
PRIVATE int ac_report_ready(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->runs++;
    if(priv->runs == 2) {
        check_mail(gobj);
    } else {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The day is published",
            NULL
        );
    }

    if(priv->runs < 4) {
        gobj_post_event(gobj, EV_NEXT_DAY, 0, gobj);
    } else {
        set_yuno_must_die();
    }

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
GOBJ_DEFINE_GCLASS(C_TEST_ATTENTION);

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
        {EV_NEXT_DAY,               ac_next_day,                0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_REPORT_READY,   0},
        {EV_NEXT_DAY,       0},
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
PUBLIC int register_c_test_attention(void)
{
    return create_gclass(C_TEST_ATTENTION);
}
