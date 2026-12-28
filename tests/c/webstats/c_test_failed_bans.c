/***********************************************************************
 *          c_test_failed_bans.c
 *
 *          A ban that fail2ban counted and did not apply.
 *
 *          fail2ban writes the `Ban` line before it runs the actions, so the
 *          line is there also when the command of the action is not
 *          installed. The ERROR "Failed to execute ban jail ..." says it. Up
 *          to 7.42.4 webstats dropped that line, and reported the client as
 *          banned.
 *
 *          1) The day has four bans of three clients, and three of them
 *             failed: two of `sshd` with `nftables`, and one of the web jail
 *             with an action that cuts the open connections. The record
 *             counts them by jail and action, the row of the client says it,
 *             and the mail has the line in "Needs attention". The errors of
 *             the command itself, an unban that failed, and a ban that
 *             failed the day before do not count.
 *          2) The next day has one ban, and it did not fail: the record has
 *             the counters at zero and the mail says nothing.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include <c_log_reader.h>
#include <c_webstats.h>
#include "c_test_failed_bans.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BASE            "/tmp/test_webstats_failed_bans"
#define DAY             "2026-09-01"
#define NEXT_DAY        "2026-09-02"

#define SCANNER         "203.0.113.10"  // three probes: a top offender, its ban failed
#define SSH_CLIENT_1    "203.0.113.20"
#define SSH_CLIENT_2    "2001:db8::20"

/*
 *  As fail2ban 1.1.0 writes it, but for the address
 */
#define INFO(ip) \
    "info 'ActionInfo({'ip': '" ip "', 'family': 'inet4', 'fid': <function " \
    "Actions.ActionInfo.<lambda> at 0x7efd9df70f40>, 'raw-ticket': <function " \
    "Actions.ActionInfo.<lambda> at 0x7efd9df716c0>})': Error starting action"
#define FAILED(stamp, what, jail, action, ip) \
    stamp " fail2ban.actions        [723]: ERROR   Failed to execute " what " jail '" jail "' " \
    "action '" action "' " INFO(ip) " Jail('" jail "')/" action ": 'Script error'\n"
#define BAN(stamp, jail, ip) \
    stamp " fail2ban.actions        [723]: NOTICE  [" jail "] Ban " ip "\n"

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int write_file(hgobj gobj, const char *name, const char *content);
PRIVATE int write_logs(hgobj gobj);
PRIVATE int ask_report_day(hgobj gobj, const char *day);
PRIVATE char *get_mail(hgobj gobj, const char *day);
PRIVATE void check_day_with_failures(hgobj gobj, json_t *kw);
PRIVATE void check_day_without_failures(hgobj gobj, json_t *kw);
PRIVATE void end_of_check(hgobj gobj, const char *msg, json_t *jn_wrong);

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
    write_logs(gobj);   // Error already logged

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
 *  The logs of the two days
 ***************************************************************************/
PRIVATE int write_logs(hgobj gobj)
{
    int ret = 0;

    ret += write_file(gobj, "access.log",
        SCANNER " - - [01/Sep/2026:10:00:00 +0200] \"GET /wp-login.php HTTP/1.1\" 404 0 \"-\" \"curl/8\"\n"
        SCANNER " - - [01/Sep/2026:10:00:01 +0200] \"GET /.env HTTP/1.1\" 404 0 \"-\" \"curl/8\"\n"
        SCANNER " - - [01/Sep/2026:10:00:02 +0200] \"GET /x.php HTTP/1.1\" 404 0 \"-\" \"curl/8\"\n"
        SCANNER " - - [02/Sep/2026:10:00:00 +0200] \"GET / HTTP/1.1\" 200 1 \"-\" \"curl/8\"\n"
    );

    ret += write_file(gobj, "fail2ban.log",
        /*
         *  The day before: not of this report
         */
        BAN("2026-08-31 23:59:58,100", "sshd", SSH_CLIENT_1)
        FAILED("2026-08-31 23:59:58,300", "ban", "sshd", "nftables", SSH_CLIENT_1)

        /*
         *  Two bans of sshd that failed, with the errors of the command
         */
        BAN(DAY " 03:51:54,509", "sshd", SSH_CLIENT_1)
        DAY " 03:51:54,615 fail2ban.utils          [723]: ERROR   7efd9f4f2bf0 -- exec: nft add table inet f2b-table\n"
        DAY " 03:51:54,616 fail2ban.utils          [723]: ERROR   7efd9f4f2bf0 -- stderr: '/bin/sh: 1: nft: not found'\n"
        DAY " 03:51:54,617 fail2ban.utils          [723]: ERROR   7efd9f4f2bf0 -- returned 127\n"
        FAILED(DAY " 03:51:54,618", "ban", "sshd", "nftables", SSH_CLIENT_1)
        BAN(DAY " 04:00:00,100", "sshd", SSH_CLIENT_2)
        FAILED(DAY " 04:00:00,200", "ban", "sshd", "nftables", SSH_CLIENT_2)

        /*
         *  The scanner, in two jails: one of its bans failed
         */
        BAN(DAY " 10:00:03,000", "yuneta-nginx-probe", SCANNER)
        FAILED(DAY " 10:00:03,100", "ban", "yuneta-nginx-probe", "yuneta-cut-open-connections", SCANNER)
        BAN(DAY " 10:00:04,000", "nginx-botsearch", SCANNER)

        /*
         *  An unban that failed, and an error of the server: no ban
         */
        FAILED(DAY " 11:00:00,000", "unban", "sshd", "nftables", SSH_CLIENT_1)
        DAY " 11:00:01,000 fail2ban.transmitter    [723]: ERROR   Command ['status', 'x'] has failed. Received UnknownJailException('x')\n"

        /*
         *  The next day: a ban that did not fail
         */
        BAN(NEXT_DAY " 10:00:03,000", "sshd", SSH_CLIENT_1)
    );

    return ret;
}

/***************************************************************************
 *  report-day, not mailed
 ***************************************************************************/
PRIVATE int ask_report_day(hgobj gobj, const char *day)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_resp = gobj_command(priv->webstats,
        "report-day",
        json_pack("{s:s, s:b}", "report_date", day, "send", 0),
        gobj
    );
    int result = (int)kw_get_int(gobj, jn_resp, "result", -1, 0);
    JSON_DECREF(jn_resp)
    if(result < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "report-day refused",
            "day",          "%s", day,
            NULL
        );
        set_yuno_must_die();
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The mail of a day, as it would be sent. Free it with GBMEM_FREE.
 ***************************************************************************/
PRIVATE char *get_mail(hgobj gobj, const char *day)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_resp = gobj_command(priv->webstats,
        "preview-report",
        json_pack("{s:s}", "report_date", day),
        gobj
    );
    const char *html = json_string_value(kw_get_dict_value(gobj, jn_resp, "data", 0, 0));
    char *mail = gbmem_strdup(html? html : "");
    JSON_DECREF(jn_resp)
    return mail;
}

/***************************************************************************
 *  Three bans of the day failed
 ***************************************************************************/
PRIVATE void check_day_with_failures(hgobj gobj, json_t *kw)
{
    json_t *jn_wrong = json_array();

    json_t *jn_expected = json_pack("{s:b, s:b, s:i, s:i, s:{s:i, s:i, s:i}, s:i, s:{s:{s:i}, s:{s:i}}}",
        "enabled", 1,
        "read", 1,
        "bans", 4,
        "banned_clients", 3,
        "by_jail",
            "sshd", 2,
            "yuneta-nginx-probe", 1,
            "nginx-botsearch", 1,
        "failed", 3,
        "failed_by_jail",
            "sshd",
                "nftables", 2,
            "yuneta-nginx-probe",
                "yuneta-cut-open-connections", 1
    );
    json_t *jn_block = kw_get_dict(gobj, kw, "fail2ban", 0, KW_REQUIRED);
    if(!json_equal(jn_block, jn_expected)) {
        json_array_append_new(jn_wrong, json_sprintf("the block of fail2ban is not the expected one"));
        json_array_append(jn_wrong, jn_block);
    }
    JSON_DECREF(jn_expected)

    json_t *jn_row = json_array_get(kw_get_list(gobj, kw, "probes`top_clients", 0, KW_REQUIRED), 0);
    if(strcmp(kw_get_str(gobj, jn_row, "key", "", 0), SCANNER) != 0 ||
            kw_get_int(gobj, jn_row, "banned`bans", 0, 0) != 2 ||
            kw_get_int(gobj, jn_row, "banned`failed", 0, 0) != 1) {
        json_array_append_new(jn_wrong, json_string("the row of the scanner does not say its failed ban"));
        json_array_append(jn_wrong, jn_row);
    }

    char *mail = get_mail(gobj, DAY);
    const char *texts[] = {
        "<b>fail2ban counted bans that it did not apply</b>: an action failed 3 times (",
        "jail <code>sshd</code>, action <code>nftables</code>: 2",
        "jail <code>yuneta-nginx-probe</code>, action <code>yuneta-cut-open-connections</code>: 1",
        "banned 10:00, <b>not applied</b>",
        "fail2ban: 4 bans of 3 clients (",
        "), an action failed 3 times</div>",
        0
    };
    for(int i = 0; texts[i]; i++) {
        if(!strstr(mail, texts[i])) {
            json_array_append_new(jn_wrong, json_sprintf("the mail does not say: %s", texts[i]));
        }
    }
    GBMEM_FREE(mail)

    end_of_check(gobj, "The bans that failed are in the record and in the mail", jn_wrong);
}

/***************************************************************************
 *  No ban of the day failed
 ***************************************************************************/
PRIVATE void check_day_without_failures(hgobj gobj, json_t *kw)
{
    json_t *jn_wrong = json_array();

    if(kw_get_int(gobj, kw, "fail2ban`bans", -1, KW_REQUIRED) != 1 ||
            kw_get_int(gobj, kw, "fail2ban`failed", -1, KW_REQUIRED) != 0 ||
            json_object_size(kw_get_dict(gobj, kw, "fail2ban`failed_by_jail", 0, KW_REQUIRED)) != 0) {
        json_array_append_new(jn_wrong, json_string("the counters of fail2ban are not the ones of the day"));
        json_array_append(jn_wrong, kw_get_dict(gobj, kw, "fail2ban", 0, KW_REQUIRED));
    }

    char *mail = get_mail(gobj, NEXT_DAY);
    if(!strstr(mail, "fail2ban: 1 bans of 1 clients (sshd 1)</div>")) {
        json_array_append_new(jn_wrong, json_string("the mail does not count the ban"));
    }
    if(strstr(mail, "counted bans that it did not apply") || strstr(mail, "not applied")) {
        json_array_append_new(jn_wrong, json_string("the mail says a failed ban that is not there"));
    }
    GBMEM_FREE(mail)

    end_of_check(gobj, "With no ban that failed, the mail says nothing of them", jn_wrong);
}

/***************************************************************************
 *  Say the check that passed, or what is wrong. jn_wrong is owned.
 ***************************************************************************/
PRIVATE void end_of_check(hgobj gobj, const char *msg, json_t *jn_wrong)
{
    if(json_array_size(jn_wrong) == 0) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", msg,
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "A check of the failed bans is wrong",
            "check",        "%s", msg,
            "wrong",        "%j", jn_wrong,
            NULL
        );
    }
    JSON_DECREF(jn_wrong)
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Ask the report of the next day of the test
 ***************************************************************************/
PRIVATE int ac_next_day(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    ask_report_day(gobj, priv->runs == 0? DAY : NEXT_DAY);  // Error already logged

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A report is ready
 ***************************************************************************/
PRIVATE int ac_report_ready(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->runs++;
    if(priv->runs == 1) {
        check_day_with_failures(gobj, kw);
        gobj_post_event(gobj, EV_NEXT_DAY, 0, gobj);
    } else {
        check_day_without_failures(gobj, kw);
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
GOBJ_DEFINE_GCLASS(C_TEST_FAILED_BANS);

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
PUBLIC int register_c_test_failed_bans(void)
{
    return create_gclass(C_TEST_FAILED_BANS);
}
