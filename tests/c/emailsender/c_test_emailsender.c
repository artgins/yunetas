/***********************************************************************
 *          c_test_emailsender.c
 *
 *          Drives emailsender (or its SMTP session) against the fake SMTP
 *          server (C_FAKE_SMTP), one scenario per test:
 *
 *          "send"      send one email through the `emailsender` service,
 *                      at the play, or with `send_on_connect` when the
 *                      fake server says a client connected (the SMTP
 *                      session is in its handshake then). The fake server
 *                      ends the yuno when it is delivered.
 *          "set_user"  the `emailsender` service starts with no credentials
 *                      and a url where nobody listens: set-email-user gives
 *                      it the credentials AND the url of the fake server,
 *                      then one email is sent. The fake server ends the
 *                      yuno when it is delivered.
 *          "set_url"   the `emailsender` service starts WITH credentials
 *                      and a url where nobody listens, so its SMTP session
 *                      runs: set-url-from gives it the url of the fake
 *                      server, the service is paused and played again (the
 *                      answer of the command says the url waits for that),
 *                      then one email is sent. The fake server ends the
 *                      yuno when it is delivered. The fake server is NOT
 *                      the service's __input_side__ here (a pause stops
 *                      that one): the driver starts it.
 *          "session"   a C_SMTP_SESSION of our own (no emailsender) sends
 *                      one message; the fake server refuses the login. The
 *                      EV_ON_CLOSE of the session must say so: auth_rejected
 *                      with the code (`expect_auth_code`), and the reply
 *                      text (starting with `expect_reply`).
 *          "pause"     one email is sent; when the fake server says the
 *                      session connected (at its `act_on_connect_n`th
 *                      connection; it is in its handshake, the email in
 *                      flight), the `emailsender` service is paused and,
 *                      in the next cycle of the loop, played again. The
 *                      email must be delivered once, with no retry spent.
 *          "shutdown"  one email is sent; when the fake server says the
 *                      session connected, the yuno is told to die. The
 *                      email stays queued, with nothing said about it.
 *          "set_url_stash"  the `emailsender` service starts WITH
 *                      credentials and a dead url: the email sent at the
 *                      play waits in the SMTP session. `action_delay` ms
 *                      later set-url-from gives it the fake server, and the
 *                      service is paused and played. The email must be
 *                      delivered once, at the new url.
 *          "no_recipients"  an EV_SEND_EMAIL with no `to`, one whose `to`
 *                      holds no address (",", no cc), then a good one: the
 *                      first two go to the failed queue once, the third is
 *                      delivered.
 *          "refill"    one email at the play, a second `action_delay` ms
 *                      later, while the session waits to reconnect.
 *          "late_server"  one email at the play, with the fake server down;
 *                      the driver starts it `action_delay` ms later and
 *                      measures how long the session takes to connect: at
 *                      least `min_wait` ms, or its reconnection is not
 *                      paced.
 *          "url_log"   set-url-from gives the running service a dead url,
 *                      then one email is sent: the session goes on with the
 *                      url it runs on, and the log must say THAT one.
 *          "two"       two emails at once, the second queued behind the
 *                      first.
 *          "foreign_from"  an email with a `from` of its own
 *                      (intruder@example.com), then one with the default.
 *          "skip"      one email; `action_delay` ms later skip-email moves
 *                      it to the failed queue (the answer must say so), the
 *                      queues are checked (none pending, one failed) and the
 *                      yuno ends.
 *          "skip_paused"  as "skip", with the `emailsender` service paused
 *                      before skip-email: it works paused too.
 *          "skip_in_flight"  two emails at once; `action_delay` ms later,
 *                      the first in its mail transaction (the fake server
 *                      holds its end of DATA), skip-email moves it to the
 *                      failed queue (the answer must say so). The second
 *                      must be delivered: the fake server ends the yuno.
 *          "unreadable"  two emails queued with no account, and the first
 *                      one damaged on disk. With the account, the second
 *                      one is delivered. `action_delay` ms later the queues
 *                      are checked (`expect_queued`, `expect_failed`): the
 *                      damaged one stays, and it is not in the failed queue.
 *                      Then a pause, the damaged one is made good, and a
 *                      play: it is delivered, and the other one is not
 *                      delivered again. No email is in the queues.
 *          "set_user_queued"  like "set_user", but the email is sent
 *                      BEFORE set-email-user, while the service has no
 *                      credentials, and none after: the queued one must be
 *                      delivered.
 *          "account_by_parts"  the `emailsender` service starts with
 *                      nothing of its account (no url, from, username nor
 *                      password). It plays, and the yuno is degraded with
 *                      the four names. An email is sent: it waits in the
 *                      queue. set-email-user gives the user and the
 *                      password: the answer names the two that are still
 *                      missing, and so does the health. set-url-from gives
 *                      them: the health is ok, and the queued email must be
 *                      delivered with no pause and no play.
 *          "account_in_pause"  the same start, and the service is paused:
 *                      the yuno is not degraded. set-email-user gives the
 *                      whole account: the answer says that it is used at
 *                      the next play. Then the play, and one email that
 *                      must be delivered.
 *          "own_from"  one email with the `from` `own_from`; `action_delay` ms
 *                      later the queues are checked as in "send_check".
 *          "send_check"  `email_count` emails at once; `action_delay` ms
 *                      later the queues must hold `expect_queued` pending
 *                      and `expect_failed` failed (list-queues), and the
 *                      yuno ends.
 *          "set_url_stash" with `max_wait`: the fake server (notifying us)
 *                      must see the session within `max_wait` ms of the
 *                      play.
 *          "bad_burst" one good email, and behind it, while it is in
 *                      flight, `bad_count` emails with no recipient: when
 *                      the good one is delivered the emailsender takes them
 *                      one after another, each refused by the session at
 *                      once. `action_delay` ms after the start the queues
 *                      must hold nothing pending and `bad_count` failed
 *                      (list-queues), and the yuno ends.
 *
 *          "store_locked"  an email that waits (no account), and a pause.
 *                      Another process takes the store (`locked_store`), the
 *                      account is set, and the service plays: the yuno is
 *                      degraded (queues_not_open) and sends nothing.
 *                      `action_delay` ms later that process ends, and the
 *                      service plays again: the email is delivered, and no
 *                      email is in the queues.
 *          "failed_closed"  the queue of the failed emails cannot be
 *                      opened: `blocked_topic`, a file, is in the place of
 *                      its directory. Two emails, and the server refuses
 *                      the first one. `action_delay` ms later it must be
 *                      pending in its queue, and the yuno degraded. Then a
 *                      pause, where skip-email must not lose it, the file is
 *                      deleted, and a play. `action_delay` ms later no
 *                      queue has an email, and the yuno is ok.
 *
 *          "attachments"  first send-email with each path of
 *                      `refused_attachments`: every answer must be a
 *                      refusal, and nothing is queued. Then one email per
 *                      path of `attachments`, through EV_SEND_EMAIL. The
 *                      expected logs say what became of each.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>

#include <c_smtp_session.h>
#include "c_fake_smtp.h"
#include "c_test_emailsender.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TEST_FROM   "sender@example.com"
#define TEST_TO     "reader@example.com"
#define TEST_CC     "copy@example.com"

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int send_one_email(hgobj gobj);
PRIVATE int send_email_to(hgobj gobj, const char *to, const char *cc);
PRIVATE int send_email_from(hgobj gobj, const char *from);
PRIVATE int send_attachments(hgobj gobj);
PRIVATE int start_scenario(hgobj gobj);
PRIVATE int set_email_user(hgobj gobj);
PRIVATE int set_url_from(hgobj gobj, const char *url, BOOL expect_wait);
PRIVATE int check_queues(hgobj gobj, int expect_queued, int expect_failed);
PRIVATE void write_first_email(hgobj gobj, char first_byte);
PRIVATE void check_health(hgobj gobj, const char *missing);
PRIVATE void check_why(hgobj gobj, const char *expected_health, const char *expected_why);
PRIVATE void set_account(hgobj gobj, const char *command, const char *expected);
PRIVATE BOOL ask(hgobj gobj, const char *command, int expected_result, const char *expected);
PRIVATE void check_saved(hgobj gobj, json_t *expected);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
GOBJ_DEFINE_EVENT(EV_START_SCENARIO);
GOBJ_DEFINE_EVENT(EV_PLAY_EMAILSENDER);

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_STRING,      "scenario",         SDF_RD,             "send",     "send, set_user, set_url or session"),
SDATA (DTP_STRING,      "smtp_url",         SDF_RD,             "",         "url of the fake server (set_user, set_url, session)"),
SDATA (DTP_BOOLEAN,     "send_on_connect",  SDF_RD,             "0",        "scenario send: send when the fake server has a client"),
SDATA (DTP_STRING,      "server_service",   SDF_RD,             "__input_side__", "service of the fake server, started here in set_url, set_url_stash, account_in_pause, late_server and session"),
SDATA (DTP_STRING,      "dead_url",         SDF_RD,             "",         "url where nobody listens (url_log)"),
SDATA (DTP_INTEGER,     "expect_auth_code", SDF_RD,             "535",      "scenario session: the code expected on EV_ON_CLOSE"),
SDATA (DTP_STRING,      "expect_close_key", SDF_RD,             "auth_rejected", "scenario session: the key of EV_ON_CLOSE that carries the code (auth_rejected, refused)"),
SDATA (DTP_STRING,      "expect_reply",     SDF_RD,             "535 5.7.8","scenario session: how the reply expected starts"),
SDATA (DTP_INTEGER,     "action_delay",     SDF_RD,             "0",        "ms to the second step of set_url_stash, refill and late_server"),
SDATA (DTP_INTEGER,     "min_wait",         SDF_RD,             "0",        "scenario late_server: ms the session must wait at least"),
SDATA (DTP_INTEGER,     "act_on_connect_n", SDF_RD,             "1",        "scenarios pause and shutdown: act at this connection of the fake server (1 = the first)"),
SDATA (DTP_STRING,      "email_from",       SDF_RD,             "",         "from of the emails sent (not foreign_from's first); empty: the default of the emailsender"),
SDATA (DTP_INTEGER,     "email_count",      SDF_RD,             "1",        "scenario send_check: emails sent at once"),
SDATA (DTP_INTEGER,     "expect_queued",    SDF_RD,             "0",        "scenario send_check: pending emails expected. -1: the queues are not checked"),
SDATA (DTP_STRING,      "locked_store",     SDF_RD,             "",         "scenario store_locked: the directory of the store of the queues"),
SDATA (DTP_STRING,      "blocked_topic",    SDF_RD,             "",         "scenario failed_closed: the file that is in the place of the directory of the failed queue"),
SDATA (DTP_INTEGER,     "expect_failed",    SDF_RD,             "0",        "scenario send_check: failed emails expected"),
SDATA (DTP_INTEGER,     "max_wait",         SDF_RD,             "0",        "scenario set_url_stash: ms the session may take to connect after the play. 0: no check"),
SDATA (DTP_INTEGER,     "bad_count",        SDF_RD,             "0",        "scenario bad_burst: emails with no recipient queued behind the good one"),
SDATA (DTP_STRING,      "own_from",         SDF_RD,             "",         "scenario own_from: the `from` of the email"),
SDATA (DTP_LIST,        "attachments",      SDF_RD,             "[]",       "scenario attachments: the attachment of each email sent"),
SDATA (DTP_LIST,        "refused_attachments", SDF_RD,          "[]",       "scenario attachments: paths that send-email must refuse"),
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
    BOOL sent_on_connect;
    BOOL acted_on_connect;  // scenarios "pause" and "shutdown": done once
    BOOL made_good;         // scenario "unreadable": the damaged email is good again
    int lock_fd;            // scenario "store_locked": the lock of the other process, -1: it ended
    int connects_seen;      // EV_FAKE_CLIENT_CONNECTED received
    hgobj smtp;             // scenario "session": the session under test
    hgobj input_side;       // the fake server, when the driver starts it
    hgobj timer;            // the second step of a scenario
    uint64_t server_started;// scenario "late_server": when (msectimer)
    uint64_t played_at;     // scenario "set_url_stash": when the service was played again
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

    if(strcmp(gobj_read_str_attr(gobj, "scenario"), "session") == 0) {
        json_t *kw_smtp = json_pack("{s:s, s:I, s:s, s:s, s:s}",
            "url", gobj_read_str_attr(gobj, "smtp_url"),
            "timeout_inactivity", (json_int_t)30000,
            "username", "user",
            "password", "wrong",
            "helo_name", "test"
        );
        priv->smtp = gobj_create_pure_child("smtp", C_SMTP_SESSION, kw_smtp, gobj);
    }

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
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
 *
 *  The scenario starts in the next cycle of the loop: the services of the
 *  yuno are played one after the other, and the emailsender opens its
 *  queues in its own play.
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    gobj_post_event(gobj, EV_START_SCENARIO, 0, gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    if(priv->smtp && gobj_is_running(priv->smtp)) {
        gobj_stop(priv->smtp);
    }
    if(priv->input_side && gobj_is_running(priv->input_side)) {
        gobj_stop_tree(priv->input_side);
    }

    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Run the scenario
 ***************************************************************************/
PRIVATE int start_scenario(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *scenario = gobj_read_str_attr(gobj, "scenario");

    if(strcmp(scenario, "set_url") == 0 || strcmp(scenario, "session") == 0 ||
            strcmp(scenario, "set_url_stash") == 0 || strcmp(scenario, "pause") == 0 ||
            strcmp(scenario, "shutdown") == 0 || strcmp(scenario, "account_in_pause") == 0) {
        priv->input_side = gobj_find_service(gobj_read_str_attr(gobj, "server_service"), TRUE);
        gobj_start_tree(priv->input_side);
    }

    if(strcmp(scenario, "foreign_from") == 0) {
        send_email_from(gobj, "intruder@example.com");
        return send_one_email(gobj);
    }

    if(strcmp(scenario, "skip") == 0 || strcmp(scenario, "skip_paused") == 0) {
        set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        return send_one_email(gobj);
    }

    if(strcmp(scenario, "skip_in_flight") == 0) {
        set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        send_one_email(gobj);
        return send_one_email(gobj);
    }

    if(strcmp(scenario, "set_user_queued") == 0) {
        send_one_email(gobj);
        return set_email_user(gobj);
    }

    if(strcmp(scenario, "unreadable") == 0) {
        send_one_email(gobj);
        send_one_email(gobj);
        write_first_email(gobj, 'X');
        set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        return set_email_user(gobj);
    }

    if(strcmp(scenario, "account_by_parts") == 0) {
        check_health(gobj, "url, from, username, password");
        send_one_email(gobj);
        check_queues(gobj, 1, 0);
        set_account(gobj, "set-email-user username=user password=secret",
            "The emails are NOT sent yet, the account has no url, from");
        check_health(gobj, "url, from");
        char command[PATH_MAX];
        snprintf(command, sizeof(command), "set-url-from url=%s from=%s",
            gobj_read_str_attr(gobj, "smtp_url"), TEST_FROM);
        set_account(gobj, command, NULL);
        check_health(gobj, NULL);
        return 0;
    }

    if(strcmp(scenario, "not_saved") == 0) {
        send_one_email(gobj);
        ask(gobj, "set-email-user username=user password=secret", -1,
            "It is in use, and it is NOT saved (see the log): the next start does not have it");
        check_saved(gobj, json_object());
        ask(gobj, "disable-alarm-emails", 0, NULL);
        check_saved(gobj, json_pack("{s:{s:b}}", "C_EMAILSENDER^emailsender", "disable_alarm_emails", 1));
        ask(gobj, "enable-alarm-emails", 0, NULL);
        check_saved(gobj, json_pack("{s:{s:b}}", "C_EMAILSENDER^emailsender", "disable_alarm_emails", 0));
        return 0;
    }

    if(strcmp(scenario, "account_in_pause") == 0) {
        check_health(gobj, "url, from, username, password");
        gobj_pause(gobj_find_service("emailsender", TRUE));
        check_health(gobj, NULL);
        char command[PATH_MAX];
        snprintf(command, sizeof(command),
            "set-email-user username=user password=secret url=%s from=%s",
            gobj_read_str_attr(gobj, "smtp_url"), TEST_FROM);
        set_account(gobj, command, "the account is used at its next play");
        return gobj_post_event(gobj, EV_PLAY_EMAILSENDER, 0, gobj);
    }

    if(strcmp(scenario, "own_from") == 0) {
        set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        return send_email_from(gobj, gobj_read_str_attr(gobj, "own_from"));
    }

    if(strcmp(scenario, "send_check") == 0) {
        set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        int count = (int)gobj_read_integer_attr(gobj, "email_count");
        for(int i = 0; i < count; i++) {
            send_one_email(gobj);
        }
        return 0;
    }

    if(strcmp(scenario, "store_locked") == 0) {
        send_one_email(gobj);
        hgobj emailsender = gobj_find_service("emailsender", TRUE);
        gobj_pause(emailsender);
        /*
         *  The lock is of an open file: of another one in this process too
         */
        char path[PATH_MAX];
        build_path(path, sizeof(path),
            gobj_read_str_attr(gobj, "locked_store"), "__timeranger2__.json", NULL);
        priv->lock_fd = open(path, O_RDONLY|O_CLOEXEC);
        if(priv->lock_fd < 0 || flock(priv->lock_fd, LOCK_EX|LOCK_NB) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot lock the store",
                "path",         "%s", path,
                "errno",        "%s", strerror(errno),
                NULL
            );
        }
        set_account(gobj, "set-email-user username=user password=secret",
            "the account is used at its next play");
        set_timeout(priv->timer, 500);  // the server is stopped
        return 0;
    }

    if(strcmp(scenario, "failed_closed") == 0) {
        check_why(gobj, "degraded", "failed_queue_not_open");
        set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        send_one_email(gobj);
        return send_one_email(gobj);
    }

    if(strcmp(scenario, "two") == 0) {
        send_one_email(gobj);
        return send_one_email(gobj);
    }

    if(strcmp(scenario, "bad_burst") == 0) {
        set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        send_one_email(gobj);
        int bad_count = (int)gobj_read_integer_attr(gobj, "bad_count");
        for(int i = 0; i < bad_count; i++) {
            send_email_to(gobj, ",", "");
        }
        return 0;
    }

    if(strcmp(scenario, "late_server") == 0 || strcmp(scenario, "refill") == 0 ||
            strcmp(scenario, "set_url_stash") == 0) {
        if(strcmp(scenario, "late_server") == 0) {
            priv->input_side = gobj_find_service(gobj_read_str_attr(gobj, "server_service"), TRUE);
        }
        set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        return send_one_email(gobj);
    }

    if(strcmp(scenario, "no_recipients") == 0) {
        send_email_to(gobj, NULL, "");
        send_email_to(gobj, ",", "");
        return send_one_email(gobj);
    }

    if(strcmp(scenario, "attachments") == 0) {
        return send_attachments(gobj);
    }

    if(strcmp(scenario, "url_log") == 0) {
        set_url_from(gobj, gobj_read_str_attr(gobj, "dead_url"), TRUE);
        return send_one_email(gobj);
    }

    if(strcmp(scenario, "session") == 0) {
        gobj_start(priv->smtp);

        json_t *kw_msg = json_pack("{s:s, s:s, s:s}",
            "from", TEST_FROM,
            "to", TEST_TO,
            "body", "Subject: test\r\n\r\nbody\r\n"
        );
        return gobj_send_event(priv->smtp, EV_SEND_MESSAGE, kw_msg, gobj);
    }

    if(strcmp(scenario, "set_url") == 0) {
        set_url_from(gobj, gobj_read_str_attr(gobj, "smtp_url"), TRUE);
        gobj_pause(gobj_find_service("emailsender", TRUE));
        return gobj_post_event(gobj, EV_PLAY_EMAILSENDER, 0, gobj);
    }

    if(strcmp(scenario, "set_user") == 0) {
        if(set_email_user(gobj) < 0) {
            // Error already logged
            return -1;
        }
    }

    if(gobj_read_bool_attr(gobj, "send_on_connect")) {
        return 0;
    }
    return send_one_email(gobj);
}

/***************************************************************************
 *  set-email-user with the credentials and the url of the fake server to
 *  the emailsender service. A refusal is an ERROR, and the yuno ends.
 ***************************************************************************/
PRIVATE int set_email_user(hgobj gobj)
{
    char command[PATH_MAX];
    snprintf(command, sizeof(command),
        "set-email-user username=user password=secret url=%s",
        gobj_read_str_attr(gobj, "smtp_url")
    );
    json_t *jn_resp = gobj_command(
        gobj_find_service("emailsender", TRUE), command, json_object(), gobj
    );
    int result = (int)kw_get_int(gobj, jn_resp, "result", -1, 0);
    JSON_DECREF(jn_resp)
    if(result < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "set-email-user refused",
            NULL
        );
        set_yuno_must_die();
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  set-url-from url=<url> to the emailsender service. With expect_wait
 *  the answer must say that the url waits for the next start.
 ***************************************************************************/
PRIVATE int set_url_from(hgobj gobj, const char *url, BOOL expect_wait)
{
    hgobj emailsender = gobj_find_service("emailsender", TRUE);
    char command[PATH_MAX];
    snprintf(command, sizeof(command), "set-url-from url=%s", url);
    json_t *jn_resp = gobj_command(emailsender, command, json_object(), gobj);
    const char *comment = kw_get_str(gobj, jn_resp, "comment", "", 0);
    BOOL waits = strstr(comment, "pause and play")? TRUE : FALSE;
    if(waits == expect_wait) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "set-url-from says the url waits for a play",
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "set-url-from does not say what is expected of the url",
            "comment",      "%s", comment,
            NULL
        );
    }
    JSON_DECREF(jn_resp)
    return waits? 0 : -1;
}

/***************************************************************************
 *  list-queues to the emailsender service: an INFO if the queues hold what
 *  is expected, an ERROR if not.
 ***************************************************************************/
PRIVATE int check_queues(hgobj gobj, int expect_queued, int expect_failed)
{
    if(expect_queued < 0) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The queues are not checked",
            NULL
        );
        return 0;
    }

    json_t *jn_resp = gobj_command(
        gobj_find_service("emailsender", TRUE), "list-queues", json_object(), gobj
    );
    json_t *jn_data = kw_get_dict(gobj, jn_resp, "data", 0, 0);
    int queued = (int)json_array_size(kw_get_list(gobj, jn_data, "emails_queue", 0, 0));
    int failed = (int)json_array_size(kw_get_list(gobj, jn_data, "emails_failed", 0, 0));
    JSON_DECREF(jn_resp)

    if(queued == expect_queued && failed == expect_failed) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The queues hold what is expected",
            NULL
        );
        return 0;
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "The queues do NOT hold what is expected",
        "queued",       "%d", queued,
        "failed",       "%d", failed,
        "expect_queued","%d", expect_queued,
        "expect_failed","%d", expect_failed,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  The yuno is degraded because the account has no `missing`, or it is ok
 *  (`missing` NULL): an INFO, an ERROR if not.
 ***************************************************************************/
PRIVATE void check_health(hgobj gobj, const char *missing)
{
    const char *health = gobj_read_str_attr(gobj_yuno(), "health");
    const char *why = gobj_read_str_attr(gobj_yuno(), "health_why");
    const char *detail = gobj_read_str_attr(gobj_yuno(), "health_detail");

    char expected[NAME_MAX];
    snprintf(expected, sizeof(expected), "the account of the SMTP server has no %s", missing? missing : "");
    const char *end = strstr(detail, expected);
    BOOL as_expected = missing?
        strcmp(health, "degraded") == 0 && strcmp(why, "account_not_complete") == 0 &&
            end && strlen(end) == strlen(expected) :
        strcmp(health, "ok") == 0 && empty_string(why) && empty_string(detail);

    if(as_expected) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The health of the yuno is what is expected",
            "health",       "%s", health,
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The health of the yuno is NOT what is expected",
            "missing",      "%s", missing? missing : "",
            "health",       "%s", health,
            "why",          "%s", why,
            "detail",       "%s", detail,
            NULL
        );
    }
}

/***************************************************************************
 *  The health of the yuno and its cause: an INFO, an ERROR if it is another
 ***************************************************************************/
PRIVATE void check_why(hgobj gobj, const char *expected_health, const char *expected_why)
{
    const char *health = gobj_read_str_attr(gobj_yuno(), "health");
    const char *why = gobj_read_str_attr(gobj_yuno(), "health_why");

    if(strcmp(health, expected_health) == 0 && strcmp(why, expected_why) == 0) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The health of the yuno is what is expected",
            "health",       "%s", health,
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The health of the yuno is NOT what is expected",
            "health",       "%s", health,
            "why",          "%s", why,
            NULL
        );
    }
}

/***************************************************************************
 *  skip-email with the queue of the failed emails closed: it answers -1,
 *  and says that the email waits in its queue
 ***************************************************************************/
PRIVATE void check_skip_refused(hgobj gobj)
{
    json_t *jn_resp = gobj_command(
        gobj_find_service("emailsender", TRUE), "skip-email", json_object(), gobj
    );
    int result = (int)kw_get_int(gobj, jn_resp, "result", 0, 0);
    const char *comment = kw_get_str(gobj, jn_resp, "comment", "", 0);
    if(result == -1 && strstr(comment, "email NOT copied to the failed queue")) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "skip-email refused",
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "skip-email did not answer as expected",
            "result",       "%d", result,
            "comment",      "%s", comment,
            NULL
        );
    }
    JSON_DECREF(jn_resp)
}

/***************************************************************************
 *  A command that sets the account of the emailsender service. Its answer
 *  must say `expected`, or nothing after the values (`expected` NULL).
 ***************************************************************************/
PRIVATE void set_account(hgobj gobj, const char *command, const char *expected)
{
    if(ask(gobj, command, 0, expected)) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The account is set, and the answer is what is expected",
            NULL
        );
    }
}

/***************************************************************************
 *  A command to the emailsender service: its result, and what it says
 ***************************************************************************/
PRIVATE BOOL ask(hgobj gobj, const char *command, int expected_result, const char *expected)
{
    json_t *jn_resp = gobj_command(
        gobj_find_service("emailsender", TRUE), command, json_object(), gobj
    );
    int result = (int)kw_get_int(gobj, jn_resp, "result", -99, 0);
    const char *comment = kw_get_str(gobj, jn_resp, "comment", "", 0);
    BOOL as_expected = expected?
        strstr(comment, expected)? TRUE : FALSE :
        strstr(comment, ". The ")? FALSE : TRUE;

    BOOL good = result == expected_result && as_expected;
    if(!good) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The command of the account did not answer what is expected",
            "result",       "%d", result,
            "comment",      "%s", comment,
            "expected",     "%s", expected? expected : "",
            NULL
        );
    }
    JSON_DECREF(jn_resp)
    return good;
}

/***************************************************************************
 *  What the emailsender service has in the file of its persistent attributes
 ***************************************************************************/
PRIVATE void check_saved(
    hgobj gobj,
    json_t *expected    // owned
)
{
    json_t *jn_saved = gobj_list_persistent_attrs(gobj_find_service("emailsender", TRUE), NULL);
    if(json_equal(jn_saved, expected)) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "The attributes saved are what is expected",
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The attributes saved are NOT what is expected",
            "saved",        "%j", jn_saved,
            "expected",     "%j", expected,
            NULL
        );
    }
    JSON_DECREF(jn_saved)
    JSON_DECREF(expected)
}

/***************************************************************************
 *  One email to the emailsender service
 ***************************************************************************/
PRIVATE int send_one_email(hgobj gobj)
{
    return send_email_to(gobj, TEST_TO, TEST_CC);
}

/***************************************************************************
 *  One email with a sender of its own, through the public EV_SEND_EMAIL
 ***************************************************************************/
PRIVATE int send_email_from(hgobj gobj, const char *from)
{
    json_t *kw_email = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:b}",
        "from", from,
        "to", TEST_TO,
        "cc", TEST_CC,
        "reply_to", "",
        "subject", "test",
        "body", TEST_BODY,
        "is_html", 0
    );
    return gobj_send_event(
        gobj_find_service("emailsender", TRUE), EV_SEND_EMAIL, kw_email, gobj
    );
}

/***************************************************************************
 *  Scenario attachments: send-email must refuse each path of
 *  `refused_attachments` (an INFO per refusal, an ERROR for one taken),
 *  then one email goes with each path of `attachments`.
 ***************************************************************************/
PRIVATE int send_attachments(hgobj gobj)
{
    hgobj emailsender = gobj_find_service("emailsender", TRUE);
    int idx; json_t *jn_path;

    json_array_foreach(gobj_read_json_attr(gobj, "refused_attachments"), idx, jn_path) {
        json_t *kw_cmd = json_pack("{s:s, s:s, s:s, s:s}",
            "to", TEST_TO,
            "subject", "test",
            "body", TEST_BODY,
            "attachment", json_string_value(jn_path)
        );
        json_t *jn_resp = gobj_command(emailsender, "send-email", kw_cmd, gobj);
        int result = (int)kw_get_int(gobj, jn_resp, "result", 0, 0);
        const char *comment = kw_get_str(gobj, jn_resp, "comment", "", 0);
        if(result < 0 && strstr(comment, "Attachment refused, email NOT queued")) {
            gobj_log_info(gobj, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "send-email refused the attachment",
                "attachment",   "%s", json_string_value(jn_path),
                NULL
            );
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "send-email did not refuse the attachment",
                "attachment",   "%s", json_string_value(jn_path),
                "result",       "%d", result,
                "comment",      "%s", comment,
                NULL
            );
        }
        JSON_DECREF(jn_resp)
    }

    json_array_foreach(gobj_read_json_attr(gobj, "attachments"), idx, jn_path) {
        json_t *kw_email = json_pack("{s:s, s:s, s:s, s:s, s:s, s:b, s:s}",
            "to", TEST_TO,
            "cc", TEST_CC,
            "reply_to", "",
            "subject", "test",
            "body", TEST_BODY,
            "is_html", 0,
            "attachment", json_string_value(jn_path)
        );
        gobj_send_event(emailsender, EV_SEND_EMAIL, kw_email, gobj);
    }
    return 0;
}

/***************************************************************************
 *  Scenario "unreadable": the first byte of the first email of the queue, on
 *  disk: with an 'X' the email is not json any more, with a '{' it is again
 ***************************************************************************/
typedef struct {
    char first_byte;
    int written;
} first_email_t;

PRIVATE BOOL write_first_byte(
    hgobj gobj,
    void *user_data,
    wd_found_type type,
    char *fullpath,
    const char *directory,
    char *name,
    int level,
    wd_option opt
)
{
    first_email_t *first_email = user_data;
    int fd = open(fullpath, O_WRONLY|O_CLOEXEC);
    if(fd < 0 || pwrite(fd, &first_email->first_byte, 1, 0) != 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "the email of the test is not written",
            "path",         "%s", fullpath,
            NULL
        );
    } else {
        first_email->written++;
    }
    if(fd >= 0) {
        close(fd);
    }
    return FALSE;   // the first file is enough
}

PRIVATE void write_first_email(hgobj gobj, char first_byte)
{
    hgobj emailsender = gobj_find_service("emailsender", TRUE);
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path),
            gobj_read_str_attr(emailsender, "tranger_path"),
            gobj_read_str_attr(emailsender, "tranger_database"),
            gobj_read_str_attr(emailsender, "topic_emails_queue"),
            "keys",
            NULL)) {
        return; // Error already logged
    }
    first_email_t first_email = {.first_byte = first_byte};
    walk_dir_tree(gobj, path, ".*\\.json", WD_RECURSIVE|WD_MATCH_REGULAR_FILE, write_first_byte, &first_email);
    if(first_email.written != 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "no file of the queue to write",
            "path",         "%s", path,
            NULL
        );
    }
}

/***************************************************************************
 *  One email to `to` (NULL: the event has none) and `cc`, through the
 *  public EV_SEND_EMAIL
 ***************************************************************************/
PRIVATE int send_email_to(hgobj gobj, const char *to, const char *cc)
{
    json_t *kw_email = json_pack("{s:s*, s:s, s:s, s:s, s:s, s:b}",
        "to", to,
        "cc", cc,
        "reply_to", "",
        "subject", "test",
        "body", TEST_BODY,
        "is_html", 0
    );
    const char *from = gobj_read_str_attr(gobj, "email_from");
    if(!empty_string(from)) {
        json_object_set_new(kw_email, "from", json_string(from));
    }
    return gobj_send_event(
        gobj_find_service("emailsender", TRUE), EV_SEND_EMAIL, kw_email, gobj
    );
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Every service plays: go
 ***************************************************************************/
PRIVATE int ac_start_scenario(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    start_scenario(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Scenario "send" with send_on_connect: the fake server has a client,
 *  send now (the first time only)
 ***************************************************************************/
PRIVATE int ac_fake_client_connected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *scenario = gobj_read_str_attr(gobj, "scenario");
    priv->connects_seen++;
    BOOL its_turn = priv->connects_seen >= (int)gobj_read_integer_attr(gobj, "act_on_connect_n");

    if(gobj_read_bool_attr(gobj, "send_on_connect") && !priv->sent_on_connect) {
        priv->sent_on_connect = TRUE;
        send_one_email(gobj);
    }

    if(strcmp(scenario, "pause") == 0 && !priv->acted_on_connect && its_turn) {
        /*
         *  The session is in its handshake, the email in flight: pause, and
         *  play in the next cycle, while its C_TCP is still closing.
         */
        priv->acted_on_connect = TRUE;
        gobj_pause(gobj_find_service("emailsender", TRUE));
        gobj_post_event(gobj, EV_PLAY_EMAILSENDER, 0, gobj);
    }

    if(strcmp(scenario, "shutdown") == 0 && !priv->acted_on_connect && its_turn) {
        priv->acted_on_connect = TRUE;
        set_yuno_must_die();
    }

    json_int_t max_wait = gobj_read_integer_attr(gobj, "max_wait");
    if(strcmp(scenario, "set_url_stash") == 0 && max_wait > 0 && priv->played_at) {
        uint64_t waited = time_in_milliseconds_monotonic() - priv->played_at;
        if((json_int_t)waited <= max_wait) {
            gobj_log_info(gobj, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "The session connected in time after the play",
                "waited",       "%ld", (long)waited,
                NULL
            );
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "The session connected too late after the play",
                "waited",       "%ld", (long)waited,
                "max_wait",     "%ld", (long)max_wait,
                NULL
            );
        }
    }

    if(strcmp(scenario, "late_server") == 0 && !priv->acted_on_connect) {
        priv->acted_on_connect = TRUE;
        uint64_t waited = time_in_milliseconds_monotonic() - priv->server_started;
        json_int_t min_wait = gobj_read_integer_attr(gobj, "min_wait");
        if((json_int_t)waited >= min_wait) {
            gobj_log_info(gobj, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "The session waited its paced time to connect",
                NULL
            );
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "The session connected before its paced time",
                "waited",       "%ld", (long)waited,
                "min_wait",     "%ld", (long)min_wait,
                NULL
            );
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The second step of a scenario
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *scenario = gobj_read_str_attr(gobj, "scenario");

    if(strcmp(scenario, "refill") == 0) {
        send_one_email(gobj);

    } else if(strcmp(scenario, "skip") == 0 || strcmp(scenario, "skip_in_flight") == 0 ||
            strcmp(scenario, "skip_paused") == 0) {
        hgobj emailsender = gobj_find_service("emailsender", TRUE);
        if(strcmp(scenario, "skip_paused") == 0) {
            gobj_pause(emailsender);
            if(gobj_is_playing(emailsender)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "the emailsender is still playing",
                    NULL
                );
            }
        }
        json_t *jn_resp = gobj_command(emailsender, "skip-email", json_object(), gobj);
        int result = (int)kw_get_int(gobj, jn_resp, "result", -1, 0);
        const char *comment = kw_get_str(gobj, jn_resp, "comment", "", 0);
        if(result == 0 && strstr(comment, "email skipped to the failed queue: to 'reader@example.com'")) {
            gobj_log_info(gobj, 0,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "skip-email answered",
                NULL
            );
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "skip-email did not answer as expected",
                "result",       "%d", result,
                "comment",      "%s", comment,
                NULL
            );
        }
        JSON_DECREF(jn_resp)
        if(strcmp(scenario, "skip") == 0 || strcmp(scenario, "skip_paused") == 0) {
            check_queues(gobj, 0, 1);
            set_yuno_must_die();
        }

    } else if(strcmp(scenario, "unreadable") == 0) {
        hgobj emailsender = gobj_find_service("emailsender", TRUE);
        if(priv->made_good) {
            check_queues(gobj, 0, 0);
            set_yuno_must_die();
        } else if(gobj_is_playing(emailsender)) {
            check_queues(gobj,
                (int)gobj_read_integer_attr(gobj, "expect_queued"),
                (int)gobj_read_integer_attr(gobj, "expect_failed")
            );
            gobj_pause(emailsender);
            write_first_email(gobj, '{');
            set_timeout(priv->timer, 500);  // the server ends its side of the session
        } else {
            priv->made_good = TRUE;
            gobj_play(emailsender);
            set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        }

    } else if(strcmp(scenario, "send_check") == 0 || strcmp(scenario, "own_from") == 0) {
        check_queues(gobj,
            (int)gobj_read_integer_attr(gobj, "expect_queued"),
            (int)gobj_read_integer_attr(gobj, "expect_failed")
        );
        set_yuno_must_die();

    } else if(strcmp(scenario, "store_locked") == 0) {
        hgobj emailsender = gobj_find_service("emailsender", TRUE);
        if(!gobj_is_playing(emailsender)) {
            gobj_play(emailsender);
            if(priv->lock_fd >= 0) {
                check_why(gobj, "degraded", "queues_not_open");
            } else {
                check_why(gobj, "ok", "");
            }
            set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        } else if(priv->lock_fd >= 0) {
            close(priv->lock_fd);
            priv->lock_fd = -1;
            gobj_pause(emailsender);
            set_timeout(priv->timer, 500);  // the server is stopped
        } else {
            check_queues(gobj, 0, 0);
            set_yuno_must_die();
        }

    } else if(strcmp(scenario, "failed_closed") == 0) {
        hgobj emailsender = gobj_find_service("emailsender", TRUE);
        const char *blocked_topic = gobj_read_str_attr(gobj, "blocked_topic");
        if(is_regular_file(blocked_topic)) {
            check_queues(gobj, 1, 0);
            gobj_pause(emailsender);
            check_skip_refused(gobj);
            unlink(blocked_topic);
            set_timeout(priv->timer, 500);  // the server ends its side of the session
        } else if(!gobj_is_playing(emailsender)) {
            gobj_play(emailsender);
            set_timeout(priv->timer, gobj_read_integer_attr(gobj, "action_delay"));
        } else {
            check_queues(gobj, 0, 0);
            check_why(gobj, "ok", "");
            set_yuno_must_die();
        }

    } else if(strcmp(scenario, "bad_burst") == 0) {
        check_queues(gobj, 0, (int)gobj_read_integer_attr(gobj, "bad_count"));
        set_yuno_must_die();

    } else if(strcmp(scenario, "late_server") == 0) {
        priv->server_started = time_in_milliseconds_monotonic();
        gobj_start_tree(priv->input_side);

    } else if(strcmp(scenario, "set_url_stash") == 0) {
        set_url_from(gobj, gobj_read_str_attr(gobj, "smtp_url"), TRUE);
        gobj_pause(gobj_find_service("emailsender", TRUE));
        gobj_post_event(gobj, EV_PLAY_EMAILSENDER, 0, gobj);

    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "EV_TIMEOUT in a scenario without a second step",
            "scenario",     "%s", scenario,
            NULL
        );
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The service was paused, play it (and send, in the scenarios "set_url"
 *  and "account_in_pause")
 ***************************************************************************/
PRIVATE int ac_play_emailsender(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->played_at = time_in_milliseconds_monotonic();
    gobj_play(gobj_find_service("emailsender", TRUE));
    const char *scenario = gobj_read_str_attr(gobj, "scenario");
    if(strcmp(scenario, "account_in_pause") == 0) {
        check_health(gobj, NULL);
        send_one_email(gobj);
    } else if(strcmp(scenario, "set_url") == 0) {
        send_one_email(gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Scenario "session": the session is up (it must not be: bad password)
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "The session opened with a refused login",
        NULL
    );

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Scenario "session": the session is down, and says why
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    int auth_rejected = (int)kw_get_int(gobj, kw, gobj_read_str_attr(gobj, "expect_close_key"), 0, 0);
    const char *reply = kw_get_str(gobj, kw, "reply", "", 0);
    int expect_code = (int)gobj_read_integer_attr(gobj, "expect_auth_code");
    const char *expect_reply = gobj_read_str_attr(gobj, "expect_reply");

    if(auth_rejected == expect_code &&
            strncmp(reply, expect_reply, strlen(expect_reply)) == 0) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Refused login reported with its reply",
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Refused login NOT reported with its reply",
            "auth_rejected","%d", auth_rejected,
            "reply",        "%s", reply,
            NULL
        );
    }
    set_yuno_must_die();

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Scenario "session": a message went out (it must not: bad password)
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "A message was sent with a refused login",
        NULL
    );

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
GOBJ_DEFINE_GCLASS(C_TEST_EMAILSENDER);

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
        {EV_START_SCENARIO,         ac_start_scenario,          0},
        {EV_PLAY_EMAILSENDER,       ac_play_emailsender,        0},
        {EV_FAKE_CLIENT_CONNECTED,  ac_fake_client_connected,   0},
        {EV_ON_OPEN,                ac_on_open,                 0},
        {EV_ON_CLOSE,               ac_on_close,                0},
        {EV_ON_MESSAGE,             ac_on_message,              0},
        {EV_TIMEOUT,                ac_timeout,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_START_SCENARIO, 0},
        {EV_PLAY_EMAILSENDER, 0},
        {EV_FAKE_CLIENT_CONNECTED, 0},
        {EV_ON_OPEN,        0},
        {EV_ON_CLOSE,       0},
        {EV_ON_MESSAGE,     0},
        {EV_TIMEOUT,        0},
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
PUBLIC int register_c_test_emailsender(void)
{
    return create_gclass(C_TEST_EMAILSENDER);
}
