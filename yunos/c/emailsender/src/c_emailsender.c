/***********************************************************************
 *          C_EMAILSENDER.C
 *          Emailsender GClass.
 *
 *          Email sender
 *
 *          Copyright (c) 2016 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <limits.h>

#include "c_smtp_session.h"
#include "mime_encoder.h"
#include "c_emailsender.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  Soft mark (in memory) of an email of the queue that could not be read, or
 *  not moved to the failed queue: it is not sent until the next play
 */
#define MARK_LEFT_ASIDE   0x01

#define ALARMS_NOT_SAVED    ". It is in use, and it is NOT saved (see the log): the next start does not have it"

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int open_queues(hgobj gobj);
PRIVATE void say_health(hgobj gobj, const char *why, const char *detail);
PRIVATE void say_health_of_queues(hgobj gobj);
PRIVATE const char *account_missing(hgobj gobj, char *bf, size_t bfsize);
PRIVATE void say_account_missing(hgobj gobj, const char *missing);
PRIVATE int start_smtp(hgobj gobj);
PRIVATE void use_account(hgobj gobj, BOOL url_waits, char *note, size_t notesize);
PRIVATE BOOL set_smtp_url(hgobj gobj, const char *url);
PRIVATE int close_queues(hgobj gobj);
PRIVATE int tira_dela_cola(hgobj gobj);
PRIVATE int send_head_of_queue(hgobj gobj);
PRIVATE int process_smtp_response(
    hgobj gobj,
    q_msg_t *msg,
    int result,
    BOOL permanent,
    const char *url,
    json_t *jn_delivery
);
PRIVATE char *join_addresses(json_t *jn_list);
PRIVATE int count_addresses(const char *addresses);
PRIVATE q_msg_t *first_readable_email(hgobj gobj, json_t **jn_email);
PRIVATE int move_to_failed_queue(hgobj gobj, q_msg_t *msg, json_t *jn_email, int result);
PRIVATE const char *attachment_refused(hgobj gobj, const char *attachment);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_email_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_set_url_and_from(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_send_email(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_enable_alarm_emails(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_disable_alarm_emails(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_queues(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_remove_emails_failed(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_skip_email(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_send_email[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "to",           0,              0,          "To field."),
SDATAPM (DTP_STRING,    "reply-to",     0,              0,          "Reply-To field."),
SDATAPM (DTP_STRING,    "subject",      0,              0,          "Subject field."),
SDATAPM (DTP_STRING,    "attachment",   0,              0,          "Attachment file."),
SDATAPM (DTP_STRING,    "inline_file_id",0,             0,          "Inline file ID (must be attachment too)."),
SDATAPM (DTP_BOOLEAN,   "is_html",      0,              0,          "Is html"),
SDATAPM (DTP_STRING,    "body",         0,              0,          "Email body."),
SDATA_END()
};

PRIVATE sdata_desc_t pm_set_email_user[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,      0,          "Username"),
SDATAPM (DTP_STRING,    "password",     SDF_SECRET, 0,      "Password"),
SDATAPM (DTP_STRING,    "url",          0,      0,          "SMTP url"),
SDATAPM (DTP_STRING,    "from",         0,      0,          "Default from"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_set_url_from[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATAPM (DTP_STRING,    "url",          0,      0,          "SMTP url"),
SDATAPM (DTP_STRING,    "from",         0,      0,          "Default from"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_queues[] = {
/*-PM----type-----------name------------flag----default-----description---------- */
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help, pm_help,        cmd_help,       "Command's help"),
SDATACM (DTP_SCHEMA,    "send-email",       0,      pm_send_email,  cmd_send_email, "Send email."),
SDATACM (DTP_SCHEMA,    "list-queues",      0,      pm_list_queues, cmd_list_queues, "List email queues"),

/*-CMD2---type------name------------flag------------ali-items---------------json_fn-------------description--*/
SDATACM2(DTP_SCHEMA,"set-email-user",SDF_AUTHZ_X,   0,  pm_set_email_user,  cmd_set_email_user, "Set email user, and url and/or from. The emails of the queue are sent when the account is complete"),
SDATACM2(DTP_SCHEMA,"set-url-from", SDF_AUTHZ_X,    0,  pm_set_url_from,    cmd_set_url_and_from, "Set url and/or from. The emails of the queue are sent when the account is complete"),
SDATACM2(DTP_SCHEMA,"disable-alarm-emails",SDF_AUTHZ_X,0, 0,                cmd_disable_alarm_emails, "Disable send alarm emails."),
SDATACM2(DTP_SCHEMA,"enable-alarm-emails",SDF_AUTHZ_X,0,  0,                cmd_enable_alarm_emails, "Enable send alarm emails."),
SDATACM2(DTP_SCHEMA,"remove-emails-failed",SDF_AUTHZ_X,0, 0,                cmd_remove_emails_failed, "Remove emails failed"),
SDATACM2(DTP_SCHEMA,"skip-email",   SDF_AUTHZ_X,    0,  0,                  cmd_skip_email, "Move the email at the head of the queue (the one being tried) to the failed queue"),

SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name--------------------flag--------------------default-----description---------- */
SDATA (DTP_STRING,      "username",             SDF_PERSIST,            "",     "email username. Empty: the emails are queued, NOT sent, until set-email-user"),
SDATA (DTP_STRING,      "password",             SDF_PERSIST|SDF_SECRET,            "",     "email password. Empty: the emails are queued, NOT sent, until set-email-user"),
SDATA (DTP_STRING,      "url",                  SDF_PERSIST,            "",     "smtp URL. Empty: the emails are queued, NOT sent, until set-url-from or set-email-user"),
SDATA (DTP_STRING,      "from",                 SDF_PERSIST,            "",     "default from. Empty: the emails are queued, NOT sent, until set-url-from or set-email-user"),
SDATA (DTP_STRING,      "from_beautiful",       SDF_PERSIST,            "",     "from with name"),
SDATA (DTP_INTEGER,     "max_retries",          SDF_PERSIST|SDF_WR,     "4",    "Maximum retries to send email"),
SDATA (DTP_INTEGER,     "timeout_inactivity",   SDF_PERSIST,            "30000", "Inactivity timeout in milliseconds to close the connection. Reconnect when new data arrived. With -1 never close."),
SDATA (DTP_INTEGER,     "timeout_retry",        SDF_RD,                 "2000", "ms before connecting again after a failed SMTP session or connection; doubles at each failure in a row up to timeout_retry_max, back to this after a session with no failure"),
SDATA (DTP_INTEGER,     "timeout_retry_max",    SDF_RD,                 "600000", "Cap of the doubling of timeout_retry (ms)"),
SDATA (DTP_INTEGER,     "timeout_failing_alarm",SDF_RD,                 "3600000", "ms the SMTP server may fail, with emails waiting, before it is an ERROR; said again at most once per this period. 0: never"),
SDATA (DTP_INTEGER,     "timeout_response",     SDF_RD,                 "30000", "ms the SMTP server has to answer each command"),
SDATA (DTP_BOOLEAN,     "only_test",            SDF_PERSIST|SDF_WR,     0,      "True when testing, send only to test_email"),
SDATA (DTP_BOOLEAN,     "add_test",             SDF_PERSIST|SDF_WR,     0,      "True when testing, add test_email to send"),
SDATA (DTP_STRING,      "test_email",           SDF_PERSIST|SDF_WR,     "",     "test email"),

SDATA (DTP_INTEGER,     "send",                 SDF_STATS,              0,      "Emails send"),
SDATA (DTP_INTEGER,     "sent",                 SDF_STATS,              0,      "Emails sent"),
SDATA (DTP_BOOLEAN,     "disable_alarm_emails", SDF_PERSIST|SDF_WR,     0,      "True to don't send alarm emails"),
SDATA (DTP_STRING,      "attachments_dir",      SDF_RD,                 "",     "Directory the attachment of an email must be in, or below it (symlinks resolved); any other path is refused and its email goes to the failed queue. Empty: any file the yuno can read, as up to 7.33.0"),
SDATA (DTP_BOOLEAN,     "auth_requires_tls",    SDF_RD,                 0,      "True: the credentials are sent only over TLS (smtps://); over another transport the session fails before AUTH, with an ERROR. False: sent over whatever transport the url gives, as up to 7.33.0, with a WARNING when the server is not this host"),

SDATA (DTP_STRING,      "tranger_path",         SDF_RD,                 "",     "tranger path"),
SDATA (DTP_STRING,      "tranger_database",     SDF_RD,                 "",     "tranger database"),
SDATA (DTP_STRING,      "topic_emails_queue",   SDF_RD,                 "",     "queue topic for emails"),
SDATA (DTP_STRING,      "topic_emails_failed",   SDF_RD,                "",     "queue topic for emails failing"),
SDATA (DTP_STRING,      "tkey",                 SDF_RD,                 "",     "trq_open tkey"),
SDATA (DTP_STRING,      "system_flag",          SDF_RD,                 "",     "trq_open system_flag"),
SDATA (DTP_INTEGER,     "on_critical_error",    SDF_RD,                 "0",    "What a critical error of the queues does (a store that does not open, or that another process has): 0, it is logged and the yuno goes on; with an exit option (2), the yuno ends"),
SDATA (DTP_STRING,      "keys_file",            SDF_RD,                 "",     "Encryption at rest of the queues (the emails that wait, and the failed ones): the keys_file of their C_TRANGER, the path of the file with the keys, never the keys. A store that is encrypted and has no keys does not open its queues: no email is taken nor sent, and the yuno says it is degraded. Empty: plain queues"),
SDATA (DTP_INTEGER,     "backup_queue_size",SDF_WR|SDF_PERSIST, "1000000",  "Do backup at this size"),

SDATA (DTP_POINTER,     "user_data",            0,                      0,      "user data"),
SDATA (DTP_POINTER,     "user_data2",           0,                      0,      "more user data"),
SDATA (DTP_POINTER,     "subscriber",           0,                      0,      "subscriber of output-events. If it's null then subscriber is the parent."),

SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};


/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj smtp;                 /* C_SMTP_SESSION pure_child (owns its C_TCP + reconnection) */
    hgobj gobj_input_side;
    json_int_t max_retries;
    q_msg_t *qmsg_cur_email;
    json_int_t cur_retries;     /* failed attempts for the current head message */
    BOOL smtp_ready;            /* TRUE between EV_ON_OPEN and EV_ON_CLOSE (child connected+authed) */
    BOOL smtp_started;          /* the SMTP child runs: only with a complete account */
    BOOL fault_said;            /* EV_YUNO_HEALTH degraded was said, and not over */

    json_int_t send;
    json_int_t sent;

    const char *username;
    const char *password;
    const char *url;
    const char *from;

    hgobj gobj_tranger_queues;
    json_t *tranger;
    tr_queue_t *trq_emails_queue;
    tr_queue_t *trq_emails_failed;
    int32_t alert_queue_size;
    q_msg_t *last_msg_sent;

    BOOL draining;              /* tira_dela_cola() is running its loop */
    BOOL drain_again;           /* asked again from inside that loop: one more turn */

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

    /*
     *  Build the SMTP session child. It auto-creates its own C_TCP bottom
     *  on mt_start using the url attr. EHLO domain defaults to the local
     *  hostname so the receiving server logs an identifiable peer.
     */
    char hostname[HOST_NAME_MAX + 1];
    if(gethostname(hostname, sizeof(hostname)) != 0) {
        snprintf(hostname, sizeof(hostname), "localhost");
    }
    hostname[sizeof(hostname) - 1] = '\0';

    json_t *kw_smtp = json_pack("{s:s, s:I, s:I, s:I, s:I, s:I, s:s, s:s, s:s, s:b}",
        "url", gobj_read_str_attr(gobj, "url"),
        "timeout_inactivity", gobj_read_integer_attr(gobj, "timeout_inactivity"),
        "timeout_retry", gobj_read_integer_attr(gobj, "timeout_retry"),
        "timeout_retry_max", gobj_read_integer_attr(gobj, "timeout_retry_max"),
        "timeout_failing_alarm", gobj_read_integer_attr(gobj, "timeout_failing_alarm"),
        "timeout_response", gobj_read_integer_attr(gobj, "timeout_response"),
        "username", gobj_read_str_attr(gobj, "username"),
        "password", gobj_read_str_attr(gobj, "password"),
        "helo_name", hostname,
        "auth_requires_tls", gobj_read_bool_attr(gobj, "auth_requires_tls")
    );
    priv->smtp = gobj_create_pure_child(
        gobj_name(gobj),
        C_SMTP_SESSION,
        kw_smtp,
        gobj
    );

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(username,              gobj_read_str_attr)
    SET_PRIV(password,              gobj_read_str_attr)
    SET_PRIV(url,                   gobj_read_str_attr)
    SET_PRIV(from,                  gobj_read_str_attr)
    SET_PRIV(max_retries,           gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(username,            gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(password,          gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(url,               gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(from,              gobj_read_str_attr)
    ELIF_EQ_SET_PRIV(max_retries,       gobj_read_integer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    // PRIVATE_DATA *priv = gobj_priv_data(gobj);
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
 *  Yuneta rule:
 *  If service has mt_play then start only the service gobj.
 *      (Let mt_play be responsible to start their tree)
 *  If service has not mt_play then start the tree with gobj_start_tree().
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*--------------------------------*
     *      Open queues
     *--------------------------------*/
    if(open_queues(gobj) < 0) {
        // Error already logged
        say_health_of_queues(gobj);
    }

    /*--------------------------------*
     *      Start smtp
     *--------------------------------*/
    start_smtp(gobj);

    /*
     *  Start services
     */

    priv->gobj_input_side = gobj_find_service("__input_side__", TRUE);
    // gobj_subscribe_event(priv->gobj_input_side, 0, 0, gobj);
    gobj_start_tree(priv->gobj_input_side);

    /*
     *  What a pause left in the queue is sent now. Up to 7.25.20 it waited
     *  for the next email queued: after a pause the session does not
     *  connect by itself, so no EV_ON_OPEN came to send it.
     */
    tira_dela_cola(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*--------------------------------*
     *      Stop smtp
     *  It drops the message it holds, and tells nothing of the session
     *  it closes: its answers would be about a message of a closed queue.
     *--------------------------------*/
    if(priv->smtp_started) {
        gobj_stop(priv->smtp);
        priv->smtp_started = FALSE;
    }
    priv->smtp_ready = FALSE;

    /*
     *  close_queues() frees every queued message, the one in flight too.
     *  It stays in the queue on disk, and the next play sends it again.
     *  Up to 7.25.20 qmsg_cur_email kept pointing at it: the EV_ON_CLOSE
     *  of the session still closing resolved freed memory, and a play
     *  found a message "in flight" that was gone.
     */
    priv->qmsg_cur_email = NULL;
    priv->cur_retries = 0;  // they were of this one, and the next play can start with another
    gobj_change_state(gobj, ST_IDLE);

    /*--------------------------------*
     *      Close queues
     *--------------------------------*/
    close_queues(gobj);

    say_health(gobj, NULL, NULL);   // paused by an order: no fault

    /*
     *  Stop services
     */
    EXEC_AND_RESET(gobj_stop_tree, priv->gobj_input_side);

    return 0;
}

/***************************************************************************
 *      Framework Method reading
 ***************************************************************************/
PRIVATE SData_Value_t mt_reading(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    SData_Value_t v = {0,{0}};
    if(strcmp(name, "send")==0) {
        v.found = 1;
        v.v.i = priv->send;
    } else if(strcmp(name, "sent")==0) {
        v.found = 1;
        v.v.i = priv->sent;
    }

    return v;
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_set_email_user(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char note[2*NAME_MAX];

    /*--------------------------*
     *      Get parameters
     *--------------------------*/
    const char *username = kw_get_str(gobj, kw, "username", "", 0);
    if(empty_string(username)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What username?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*-----------------------------*
     *      Password
     *-----------------------------*/
    const char *password = kw_get_str(gobj, kw, "password", "", 0);
    if(empty_string(password)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What password?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    /*-----------------------------*
     *      Optional url/from
     *  Written BEFORE the SMTP side is started below: up to 7.25.20 it
     *  started first, on the url it had.
     *-----------------------------*/
    BOOL url_waits = FALSE;
    const char *url = kw_get_str(gobj, kw, "url", "", 0);
    if(!empty_string(url)) {
        url_waits = set_smtp_url(gobj, url);
    }
    const char *from = kw_get_str(gobj, kw, "from", "", 0);
    if(!empty_string(from)) {
        gobj_write_str_attr(gobj, "from", from);
        gobj_save_persistent_attrs(gobj, json_string("from"));
    }

    gobj_write_str_attr(gobj, "username", username);
    gobj_write_str_attr(gobj, "password", password);
    BOOL saved = gobj_save_persistent_attrs(gobj, json_pack("[s,s]", "username", "password")) == 0;

    /*
     *  The SMTP child reads its credentials at each AUTH: a session that is
     *  already running takes them at its next login.
     */
    gobj_write_str_attr(priv->smtp, "username", username);
    gobj_write_str_attr(priv->smtp, "password", password);

    use_account(gobj, url_waits, note, sizeof(note));

    if(!saved) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: email username set: %s%s. It is in use, and it is NOT saved (see the log): the next start does not have it",
                gobj_yuno_role_plus_name(), username, note),
            0,
            0,
            kw  // owned
        );
    }
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: email username set: %s%s", gobj_yuno_role_plus_name(), username, note),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_set_url_and_from(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    char note[2*NAME_MAX];

    /*--------------------------*
     *      Get parameters
     *--------------------------*/
    const char *url = kw_get_str(gobj, kw, "url", "", 0);
    const char *from = kw_get_str(gobj, kw, "from", "", 0);

    if(empty_string(url) && empty_string(from)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: What url or from?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    BOOL url_waits = FALSE;
    if(!empty_string(url)) {
        url_waits = set_smtp_url(gobj, url);
    }
    if(!empty_string(from)) {
        gobj_write_str_attr(gobj, "from", from);
        gobj_save_persistent_attrs(gobj, json_string("from"));
    }

    use_account(gobj, url_waits, note, sizeof(note));

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: URL/from set: %s/%s%s", gobj_yuno_role_plus_name(), url, from, note),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_send_email(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *to = kw_get_str(gobj, kw, "to", 0, 0);
    const char *reply_to = kw_get_str(gobj, kw, "reply-to", 0, 0);
    const char *subject = kw_get_str(gobj, kw, "subject", "", 0);
    const char *attachment = kw_get_str(gobj, kw, "attachment", 0, 0);
    const char *inline_file_id = kw_get_str(gobj, kw, "inline_file_id", 0, 0);
    const char *body = kw_get_str(gobj, kw, "body", "", 0);

    /*
     *  is_html is DTP_BOOLEAN: the parser of SDK 7.27.0+ hands it on as a
     *  json boolean, whatever the caller sent. Up to 7.26.9 it came as sent
     *  -- an integer through the agent's command-yuno --, so KW_WILD_NUMBER
     *  stays while a node runs one.
     */
    BOOL is_html = kw_get_bool(gobj, kw, "is_html", 0, KW_WILD_NUMBER);

    if(empty_string(to)) {
        return msg_iev_build_response(
            gobj,
            -200,
            json_sprintf("%s: Field 'to' is empty.", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );

    }
    /*
     *  An attachment that is not there, or not where attachments may be,
     *  is answered: up to 7.33.0 the email went without it and the answer
     *  said nothing. Checked again when the email is sent (the queue is
     *  persistent, and EV_SEND_EMAIL does not come through here).
     */
    if(!empty_string(attachment)) {
        const char *refusal = access(attachment, R_OK)==0?
            attachment_refused(gobj, attachment) : "it cannot be read";
        if(refusal) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: Attachment refused, email NOT queued: %s.",
                    gobj_yuno_role_plus_name(), refusal
                ),
                0,
                0,
                kw  // owned
            );
        }
    }
    /*
     *  Body travels as a plain string so it is persisted with the queued
     *  message (and survives retries / yuno restarts). ac_enqueue_message
     *  also accepts a transient "gbuffer" pointer from other senders and
     *  normalises it to this same "body" string.
     */
    json_t *kw_send = json_pack("{s:s, s:s, s:s, s:s, s:b}",
        "to", to,
        "reply_to", reply_to?reply_to:"",
        "subject", subject,
        "body", body,
        "is_html", is_html
    );
    if(!empty_string(attachment)) {
        json_object_set_new(kw_send, "attachment", json_string(attachment));
        if(!empty_string(inline_file_id)) {
            json_object_set_new(kw_send, "inline_file_id", json_string(inline_file_id));
        }

    }
    if(gobj_send_event(gobj, EV_SEND_EMAIL, kw_send, gobj) < 0) {
        // Error already logged
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: Email NOT queued: %s.",
                gobj_yuno_role_plus_name(),
                gobj_is_playing(gobj)? "the queue does not take it" : "the yuno does not play, its queue is closed"
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: Email enqueue to '%s'.", gobj_yuno_role_plus_name(), to),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_disable_alarm_emails(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    gobj_write_bool_attr(gobj, "disable_alarm_emails", TRUE);
    BOOL saved = gobj_save_persistent_attrs(gobj, json_string("disable_alarm_emails")) == 0;

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        saved? 0 : -1,
        json_sprintf("%s: Alarm emails disabled%s", gobj_yuno_role_plus_name(), saved? "" : ALARMS_NOT_SAVED),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  An email for list-queues: one that cannot be read is in the list too
 ***************************************************************************/
PRIVATE json_t *email_to_list(q_msg_t *qmsg)
{
    json_t *jn_email = trq_msg_json(qmsg);
    if(!jn_email) {
        // Error already logged
        jn_email = json_pack("{s:s, s:I}",
            "error", "This email cannot be read",
            "rowid", (json_int_t)trq_msg_rowid(qmsg)
        );
    }
    return jn_email;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_queues(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int total_queues = 0;
    int total_fails = 0;

    json_t *jn_data = json_object();

    if(!gobj_is_playing(gobj)) {
        // In pause the queues are closed
        open_queues(gobj);
    }

    if(priv->trq_emails_queue) { // 0 if not running
        json_t *q = json_array();
        json_object_set_new(jn_data, "emails_queue", q);

        q_msg_t *qmsg;
        qmsg_foreach_forward(priv->trq_emails_queue, qmsg) {
            json_array_append_new(q, email_to_list(qmsg));
            total_queues++;
        }
    }

    if(priv->trq_emails_failed) { // 0 if not running
        json_t *q = json_array();
        json_object_set_new(jn_data, "emails_failed", q);

        q_msg_t *qmsg;
        qmsg_foreach_forward(priv->trq_emails_failed, qmsg) {
            json_array_append_new(q, email_to_list(qmsg));
            total_fails++;
        }
    }

    BOOL not_open = !priv->trq_emails_queue || !priv->trq_emails_failed;
    if(!gobj_is_playing(gobj)) {
        // In pause the queues are closed
        close_queues(gobj);
    }

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        not_open? -1: 0,
        json_sprintf("%s: Email Queues: in queue %d, failed %d%s",
            gobj_yuno_role_plus_name(), total_queues, total_fails,
            not_open? ". Not all: a queue is not open, see the log": ""
        ),
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_remove_emails_failed(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int total_fails = 0;

    if(!gobj_is_playing(gobj)) {
        // In pause the queues are closed
        open_queues(gobj);
    }

    if(priv->trq_emails_failed) { // 0 if not running
        q_msg_t *qmsg, *prev;
        qmsg_foreach_forward_safe(priv->trq_emails_failed, qmsg, prev) {
            trq_unload_msg(qmsg, 0);
            total_fails++;
        }
    }

    BOOL not_open = !priv->trq_emails_failed;
    if(!gobj_is_playing(gobj)) {
        // In pause the queues are closed
        close_queues(gobj);
    }

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        not_open? -1: 0,
        not_open?
            json_sprintf("%s: The queue of the failed emails is not open, see the log", gobj_yuno_role_plus_name()):
            json_sprintf("%s: Deleted Emails failed: %d", gobj_yuno_role_plus_name(), total_fails),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  Move the email at the head of the queue -- the one being tried, which
 *  every other waits behind -- to the failed queue, at once. For the
 *  operator who sees the queue stuck behind one email (its sender refused,
 *  its server refusing it) and will not wait for its max_retries paced
 *  attempts. If the SMTP session holds it, the session is stopped (it drops
 *  what it holds and says nothing of its close) and started again.
 ***************************************************************************/
PRIVATE json_t *cmd_skip_email(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL playing = gobj_is_playing(gobj);
    if(!playing) {
        open_queues(gobj);  // In pause the queues are closed
    }

    /*
     *  The one in flight is the one that the others wait for, also when it
     *  cannot be read any more
     */
    json_t *jn_email = NULL;
    q_msg_t *head = priv->qmsg_cur_email;
    if(head) {
        jn_email = trq_msg_json(head);  // NULL: Error already logged
    } else if(priv->trq_emails_queue) {
        head = first_readable_email(gobj, &jn_email);
    }
    if(!head) {
        BOOL not_open = !priv->trq_emails_queue;
        if(!playing) {
            close_queues(gobj);
        }
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf(
                not_open?
                    "%s: The queue of the emails is not open, see the log":
                    "%s: No email pending",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    BOOL smtp_was_started = priv->smtp_started;
    if(head == priv->qmsg_cur_email) {
        if(priv->smtp_started) {
            gobj_stop(priv->smtp);
            priv->smtp_started = FALSE;
        }
        priv->smtp_ready = FALSE;
        priv->qmsg_cur_email = NULL;
        gobj_change_state(gobj, ST_IDLE);
    }

    json_t *jn_data = json_pack("{s:s, s:s, s:s}",
        "to", kw_get_str(gobj, jn_email, "to", "", 0),
        "cc", kw_get_str(gobj, jn_email, "cc", "", 0),
        "subject", kw_get_str(gobj, jn_email, "subject", "", 0)
    );
    int moved = move_to_failed_queue(gobj, head, jn_email, -1);
    if(moved == 0) {
        gobj_log_warning(gobj, 0,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "email skipped by command: moved to failed queue",
            "to",           "%s", kw_get_str(gobj, jn_email, "to", "", 0),
            "cc",           "%s", kw_get_str(gobj, jn_email, "cc", "", 0),
            "bcc_count",    "%d", count_addresses(kw_get_str(gobj, jn_email, "bcc", "", 0)),
            "subject",      "%s", kw_get_str(gobj, jn_email, "subject", "", 0),
            NULL
        );
    }
    JSON_DECREF(jn_email)
    priv->cur_retries = 0;

    if(!playing) {
        close_queues(gobj);
    } else {
        if(smtp_was_started) {
            start_smtp(gobj);
        }
        tira_dela_cola(gobj);
    }

    return msg_iev_build_response(
        gobj,
        moved,
        json_sprintf(
            moved == 0?
                "%s: email skipped to the failed queue: to '%s', subject '%s'":
                "%s: email NOT copied to the failed queue, see the log. It waits in its queue until the next play: to '%s', subject '%s'",
            gobj_yuno_role_plus_name(),
            kw_get_str(gobj, jn_data, "to", "", 0),
            kw_get_str(gobj, jn_data, "subject", "", 0)
        ),
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_enable_alarm_emails(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    gobj_write_bool_attr(gobj, "disable_alarm_emails", FALSE);
    BOOL saved = gobj_save_persistent_attrs(gobj, json_string("disable_alarm_emails")) == 0;

    /*
     *  Inform
     */
    return msg_iev_build_response(
        gobj,
        saved? 0 : -1,
        json_sprintf("%s: Alarm emails enabled%s", gobj_yuno_role_plus_name(), saved? "" : ALARMS_NOT_SAVED),
        0,
        0,
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Tell the yuno a fault of this service (`why`), or that it is over (NULL:
 *  EV_YUNO_HEALTH). On the transitions only: nothing is sent while there was
 *  no fault.
 ***************************************************************************/
PRIVATE void say_health(hgobj gobj, const char *why, const char *detail)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(why) {
        priv->fault_said = TRUE;
        gobj_send_event(gobj_yuno(), EV_YUNO_HEALTH, json_pack("{s:s, s:s, s:s}",
            "health", "degraded",
            "why", why,
            "detail", detail
        ), gobj);
    } else if(priv->fault_said) {
        priv->fault_said = FALSE;
        gobj_send_event(gobj_yuno(), EV_YUNO_HEALTH, json_pack("{s:s}", "health", "ok"), gobj);
    }
}

/***************************************************************************
 *  What the queues let the yuno do. Without the one of the failed emails
 *  the others go, and an email that fails waits in its own queue (see
 *  move_to_failed_queue()).
 ***************************************************************************/
PRIVATE void say_health_of_queues(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->trq_emails_queue) {
        say_health(gobj, "queues_not_open", "no email is taken nor sent: the queues of the emails are not open, see the log");
    } else if(!priv->trq_emails_failed) {
        say_health(gobj, "failed_queue_not_open", "the queue of the failed emails is not open, see the log: an email that fails waits for the next play");
    } else {
        say_health(gobj, NULL, NULL);
    }
}

/***************************************************************************
 *  The attributes of the account of the SMTP server that are empty, by
 *  their names ("url, from"). "" when the account is complete.
 ***************************************************************************/
PRIVATE const char *account_missing(hgobj gobj, char *bf, size_t bfsize)
{
    const char *names[] = {"url", "from", "username", "password", 0};

    bf[0] = 0;
    for(int i = 0; names[i]; i++) {
        if(empty_string(gobj_read_str_attr(gobj, names[i]))) {
            size_t len = strlen(bf);
            snprintf(bf + len, bfsize - len, "%s%s", len? ", ":"", names[i]);
        }
    }
    return bf;
}

/***************************************************************************
 *  The yuno is degraded: it takes the emails and sends none
 ***************************************************************************/
PRIVATE void say_account_missing(hgobj gobj, const char *missing)
{
    char detail[2*NAME_MAX];
    snprintf(detail, sizeof(detail),
        "the emails are queued, NOT sent: the account of the SMTP server has no %s", missing);
    say_health(gobj, "account_not_complete", detail);
}

/***************************************************************************
 *  Start the SMTP child, but only with a complete account: a url, a from, a
 *  username and a password. A batch config is deployed with no password, or
 *  with nothing of the account: it is set later with set-email-user.
 *  Starting without credentials would skip the AUTH, and the server would
 *  refuse every message into the dead-letter queue.
 *
 *  Up to 7.42.3 `url` and `from` were SDF_REQUIRED: without them the service
 *  did not start, it opened no port and no queue, and the yuno looked well.
 ***************************************************************************/
PRIVATE int start_smtp(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->smtp_started) {
        return 0;
    }
    if(!priv->trq_emails_queue) {
        // Error already logged by open_queues(): there is no email to send
        return -1;
    }

    char missing[NAME_MAX];
    if(!empty_string(account_missing(gobj, missing, sizeof(missing)))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONFIGURATION,
            "msg",          "%s", "SMTP account not complete: emails are queued, NOT sent. Set it with the set-email-user command",
            "missing",      "%s", missing,
            NULL
        );
        say_account_missing(gobj, missing);
        return -1;
    }

    gobj_start(priv->smtp);
    priv->smtp_started = TRUE;
    say_health_of_queues(gobj);     // no fault of the account any more
    return 0;
}

/***************************************************************************
 *  The account was written by a command. An SMTP side that waited for it
 *  starts now, and is given the queue: it connects only for a message it
 *  holds, so no EV_ON_OPEN comes to send it. Up to 7.25.21 the queue waited
 *  for the next email queued.
 *
 *  In `note`, what the answer of the command has to say: the emails do not
 *  go yet, and why. "" when there is nothing to say.
 ***************************************************************************/
PRIVATE void use_account(hgobj gobj, BOOL url_waits, char *note, size_t notesize)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char missing[NAME_MAX];
    account_missing(gobj, missing, sizeof(missing));

    note[0] = 0;
    if(!empty_string(missing)) {
        snprintf(note, notesize, ". The emails are NOT sent yet, the account has no %s", missing);
        if(gobj_is_playing(gobj)) {
            say_account_missing(gobj, missing);
        }
        return;
    }
    if(!gobj_is_playing(gobj)) {
        snprintf(note, notesize, ". The yuno does not play: the account is used at its next play");
        return;
    }
    if(!priv->trq_emails_queue) {
        snprintf(note, notesize, ". No email is sent: the queues of the emails are not open, see the log");
        return;
    }
    if(url_waits) {
        snprintf(note, notesize,
            ". The new url is taken when the SMTP side starts again (pause and play the yuno)");
    }
    if(start_smtp(gobj) == 0 && gobj_in_this_state(gobj, ST_IDLE)) {
        tira_dela_cola(gobj);
    }
}

/***************************************************************************
 *  Set the url of the SMTP server, ours (persisted) and the SMTP child's.
 *
 *  The child takes its url when it starts (its C_TCP is built, or given the
 *  new url, in its mt_start): up to 7.25.20 only ours was written, and the
 *  child went on with the url of its creation until the yuno was restarted.
 *  Answers TRUE when the child is running already: the new url waits for
 *  its next start.
 ***************************************************************************/
PRIVATE BOOL set_smtp_url(hgobj gobj, const char *url)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_write_str_attr(gobj, "url", url);
    gobj_save_persistent_attrs(gobj, json_string("url"));
    gobj_write_str_attr(priv->smtp, "url", url);

    return priv->smtp_started;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int open_queues(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->tranger) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tranger NOT NULL",
            NULL
        );
        tranger2_shutdown(priv->tranger);
    }

    const char *path = gobj_read_str_attr(gobj, "tranger_path");
    if(empty_string(path)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tranger path EMPTY",
            NULL
        );
        return -1;
    }

    if(!is_directory(path)) {
        mkrdir(path, yuneta_xpermission());
    }

    const char *database = gobj_read_str_attr(gobj, "tranger_database");
    if(empty_string(database)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tranger database EMPTY",
            NULL
        );
        return -1;
    }

    const char *topic_emails_queue = gobj_read_str_attr(gobj, "topic_emails_queue");
    if(empty_string(topic_emails_queue)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tranger topic_emails_queue EMPTY",
            NULL
        );
        return -1;
    }

    const char *topic_emails_failed = gobj_read_str_attr(gobj, "topic_emails_failed");
    if(empty_string(topic_emails_failed)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tranger topic_emails_failed EMPTY",
            NULL
        );
        return -1;
    }

    /*---------------------------------*
     *      Open Timeranger queues
     *---------------------------------*/
    json_t *kw_tranger = json_pack("{s:s, s:s, s:b, s:I, s:i, s:s}",
        "path", path,
        "database", database,
        "master", 1,
        "subscriber", (json_int_t)(uintptr_t)gobj,
        "on_critical_error", (int)gobj_read_integer_attr(gobj, "on_critical_error"),
        "keys_file", gobj_read_str_attr(gobj, "keys_file")
    );
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "gobj_tranger_%s", gobj_name(gobj));
    priv->gobj_tranger_queues = gobj_create_service(
        name,
        C_TRANGER,
        kw_tranger,
        gobj
    );
    gobj_start(priv->gobj_tranger_queues);
    priv->tranger = gobj_read_pointer_attr(priv->gobj_tranger_queues, "tranger");
    if(!priv->tranger) {
        return -1;  // Error already logged
    }

    /*
     *  An encrypted store with no keys refuses each email, and reads none of
     *  the ones that wait: its queues stay closed
     */
    json_t *jn_keys_info = tranger2_keys_info(priv->tranger);
    BOOL without_keys = kw_get_bool(gobj, jn_keys_info, "required", 0, KW_REQUIRED) &&
        !kw_get_bool(gobj, jn_keys_info, "keys", 0, KW_REQUIRED);
    JSON_DECREF(jn_keys_info)
    if(without_keys) {
        return -1;  // Error already logged by C_TRANGER
    }

    /*
     *  Another process has the store: the emails that wait are its emails,
     *  and one sent from here stays pending in the disk
     */
    if(!gobj_read_bool_attr(priv->gobj_tranger_queues, "master")) {
        gobj_log_error(gobj, (log_opt_t)gobj_read_integer_attr(gobj, "on_critical_error"),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_QUEUE,
            "msg",          "%s", "Another process has the store of the emails open: the queues are not opened",
            "path",         "%s", path,
            "database",     "%s", database,
            NULL
        );
        return -1;
    }

    priv->trq_emails_queue = trq_open(
        priv->tranger,
        topic_emails_queue,
        gobj_read_str_attr(gobj, "tkey"),
        tranger2_str2system_flag(gobj_read_str_attr(gobj, "system_flag")),
        gobj_read_integer_attr(gobj, "backup_queue_size")
    );

    priv->trq_emails_failed = trq_open(
        priv->tranger,
        topic_emails_failed,
        gobj_read_str_attr(gobj, "tkey"),
        tranger2_str2system_flag(gobj_read_str_attr(gobj, "system_flag")),
        gobj_read_integer_attr(gobj, "backup_queue_size")
    );

    if(priv->trq_emails_queue && trq_load(priv->trq_emails_queue) < 0) {
        // Error already logged
        EXEC_AND_RESET(trq_close, priv->trq_emails_queue);
    }
    if(priv->trq_emails_failed && trq_load(priv->trq_emails_failed) < 0) {
        // Error already logged
        EXEC_AND_RESET(trq_close, priv->trq_emails_failed);
    }

    return (priv->trq_emails_queue && priv->trq_emails_failed)? 0: -1;  // Error already logged
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int close_queues(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    EXEC_AND_RESET(trq_close, priv->trq_emails_queue);
    EXEC_AND_RESET(trq_close, priv->trq_emails_failed);

    /*----------------------------------*
     *      Close Timeranger queues
     *----------------------------------*/
    gobj_stop(priv->gobj_tranger_queues);
    EXEC_AND_RESET(gobj_destroy, priv->gobj_tranger_queues);
    priv->tranger = 0;

    return 0;
}

/***************************************************************************
 *  The email to send: the first of the queue that can be read, with its
 *  json (yours) in `jn_email`. NULL with none.
 *
 *  One that cannot be read (its bytes are damaged, or the keys of the store
 *  lack the version it was written with) is left aside, said once in each
 *  play, and stays pending in the queue on disk: with its keys back, the
 *  next play sends it. Up to 7.45.0 it was sent to nobody, moved to the
 *  failed queue, which could not read it either, and lost.
 ***************************************************************************/
PRIVATE q_msg_t *first_readable_email(hgobj gobj, json_t **jn_email)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    *jn_email = NULL;
    q_msg_t *qmsg;
    qmsg_foreach_forward(priv->trq_emails_queue, qmsg) {
        if(trq_get_soft_mark(qmsg) & MARK_LEFT_ASIDE) {
            continue;
        }
        *jn_email = trq_msg_json(qmsg);
        if(*jn_email) {
            return qmsg;
        }
        // Error already logged
        trq_set_soft_mark(qmsg, MARK_LEFT_ASIDE, TRUE);
        priv->cur_retries = 0;  // they were of this one
    }
    return NULL;
}

/***************************************************************************
 *  Enqueue a new message
 ***************************************************************************/
PRIVATE q_msg_t *enqueue_message(
    hgobj gobj,
    json_t *kw  // not owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(!priv->trq_emails_queue) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_QUEUE,
            "msg",          "%s", "Email NOT queued: the queues are not open",
            NULL
        );
        return 0;
    }

    q_msg_t *msg = trq_append(
        priv->trq_emails_queue,
        kw_incref(kw)
    );

    if(!msg) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Message NOT SAVED in the emails queue",
            NULL
        );
        return 0;
    }

    return msg;
}

/***************************************************************************
 *  Move an email to the failed queue: it leaves its own queue only when its
 *  copy is in the other one.
 *
 *  Return -1 (logged) when the copy cannot be made: the failed queue is not
 *  open, the disk is full, or the email cannot be read any more. The email is
 *  left aside, as the ones of first_readable_email(): it stays pending in
 *  its queue on disk, and the next play sends it. Not before: the
 *  server refused it, and it would be tried again with no pause. Up to
 *  7.45.0 it left its queue in any case, and it was lost.
 ***************************************************************************/
PRIVATE int move_to_failed_queue(
    hgobj gobj,
    q_msg_t *msg,
    json_t *jn_email,   // not owned, the json of `msg`; NULL (logged): it cannot be read
    int result
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *cause = NULL;
    if(!jn_email) {
        cause = "the email cannot be read";
    } else if(!priv->trq_emails_failed) {
        cause = "the failed queue is not open";
    } else if(!trq_append(priv->trq_emails_failed, json_incref(jn_email))) {
        cause = "the failed queue did not take it";   // Error already logged
    }
    if(cause) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "email NOT moved to the failed queue: it waits in its queue until the next play",
            "cause",        "%s", cause,
            "rowid",        "%ld", (long)trq_msg_rowid(msg),
            NULL
        );
        trq_set_soft_mark(msg, MARK_LEFT_ASIDE, TRUE);
        return -1;
    }

    trq_unload_msg(msg, result);
    return 0;
}

/***************************************************************************
 *  TRUE if a single-line email header / envelope field contains a control
 *  char (CR, LF, NUL, ...). Such a char lets the caller inject extra SMTP
 *  commands (RCPT/DATA smuggling) or extra MIME headers/body — header /
 *  command injection. These fields (to/cc/bcc/from/reply_to/subject) must
 *  never contain one.
 ***************************************************************************/
PRIVATE BOOL email_field_has_ctrl(const char *s)
{
    if(!s) {
        return FALSE;
    }
    for(; *s; s++) {
        if((unsigned char)*s < 0x20) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  Send the queue: the message at its head, and the next one as long as
 *  each is resolved at once.
 *
 *  A message can be resolved inside its own send: bad content (here), or
 *  refused by the session as it takes it (no valid recipient: its
 *  EV_ON_MESSAGE comes inside the send). Its resolution asks for the next
 *  message by calling here again. That call, made from inside this loop,
 *  only asks for one more turn of it, so the stack stays where it is
 *  whatever the number of such messages in a row. Up to 7.25.20 each one was
 *  sent from inside the resolution of the one before -- a call deeper per
 *  message, about 1 KB of stack each: a queue of some 9000 of them (a batch
 *  persisted by a broken sender) overflowed an 8 MB stack.
 ***************************************************************************/
PRIVATE int tira_dela_cola(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->draining) {
        priv->drain_again = TRUE;
        return 0;
    }

    int ret;
    priv->draining = TRUE;
    do {
        priv->drain_again = FALSE;
        ret = send_head_of_queue(gobj);
    } while(priv->drain_again);
    priv->draining = FALSE;

    return ret;
}

/***************************************************************************
 *  Dequeue a message
 *  Build the MIME message and dispatch it to the SMTP child.
 *  Async: the response (success / failure) comes back via EV_ON_MESSAGE
 *  handled by ac_on_message.
 ***************************************************************************/
PRIVATE int send_head_of_queue(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->qmsg_cur_email) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "A pending current sending email",
            NULL
        );
    }

    /*
     *  Don't touch the queue unless we're playing. gobj_pause() clears the
     *  playing flag BEFORE mt_pause()/close_queues() run, so this also keeps a
     *  deferred EV_ON_CLOSE (delivered during shutdown) from re-driving a
     *  closed queue — the real cause of the earlier shutdown crash. This is a
     *  "are we operational" guard, not a defensive NULL check.
     */
    if(!gobj_is_playing(gobj)) {
        return 0;
    }

    if(!priv->smtp_started) {
        // Error already logged by start_smtp(): the account is not complete, the queue waits
        return 0;
    }

    /*
     *  Dispatch the head message to the SMTP child regardless of whether the
     *  link is currently up: connection handling is the CHILD's job. If its
     *  bottom C_TCP idle-closed (timeout_inactivity), c_smtp_session reconnects
     *  on demand when it receives this EV_SEND_MESSAGE (it must redo the SMTP
     *  handshake first) and sends once it reaches ST_IDLE. We never manage
     *  reconnections or timers up here.
     *
     *  Dequeue the message (head of queue; it stays there until unloaded,
     *  so a retry sees the same message again).
     */
    /*
     *  A json read from disk, not a kw: released with JSON_DECREF. A queue
     *  written before 7.4.4 kept the pointer of the body under "gbuffer",
     *  and KW_DECREF took that integer for a gbuffer (SIGSEGV).
     */
    json_t *msg;
    priv->qmsg_cur_email = first_readable_email(gobj, &msg);
    if(!priv->qmsg_cur_email) {
        if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
            gobj_trace_msg(gobj, "No more messages");
        }
        return 0;
    }

    q_msg_t *qmsg_for_fail = priv->qmsg_cur_email;

    const char *from = kw_get_str(gobj, msg, "from", 0, 0);
    if(empty_string(from)) {
        from = priv->from;
    }
    const char *from_beautiful = gobj_read_str_attr(gobj, "from_beautiful");
    const char *to = kw_get_str(gobj, msg, "to", "", 0);    // empty: C_SMTP_SESSION needs a cc or a bcc
    const char *cc = kw_get_str(gobj, msg, "cc", "", 0);
    const char *bcc = kw_get_str(gobj, msg, "bcc", "", 0);
    const char *reply_to = kw_get_str(gobj, msg, "reply_to", "", 0);
    const char *subject = kw_get_str(gobj, msg, "subject", "", 0);

    const char *attachment = kw_get_str(gobj, msg, "attachment", "", 0);
    if(empty_string(attachment)) {
        /* Legacy alias from c_curl era. */
        attachment = kw_get_str(gobj, msg, "attachments", "", 0);
    }
    const char *inline_file_id = kw_get_str(gobj, msg, "inline_file_id", 0, 0);

    /*
     *  Reject CR/LF/control chars in any single-line header / envelope field
     *  before they reach an SMTP command line (MAIL FROM/RCPT TO) or a MIME
     *  header. Without this a newline injects extra SMTP commands (RCPT, DATA
     *  smuggling) or extra MIME headers/body — SMTP command / email header
     *  injection. Treated as a permanent send failure.
     *
     *  attachment (its basename feeds Content-Type name="%s" /
     *  Content-Disposition filename="%s") and inline_file_id (feeds
     *  Content-ID: <%s>) are interpolated raw into MIME headers by
     *  append_attachment_part() in mime_encoder.c, so they must be checked
     *  here too — they are not display fields but reach the same header
     *  stream. EV_SEND_EMAIL is a public event, so these are attacker-reachable.
     */
    const char *single_line_fields[] = {
        from, from_beautiful, to, cc, bcc, reply_to, subject,
        attachment, inline_file_id
    };
    for(unsigned f = 0; f < sizeof(single_line_fields)/sizeof(single_line_fields[0]); f++) {
        if(email_field_has_ctrl(single_line_fields[f])) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "email field has CR/LF/control char (injection); rejected",
                NULL
            );
            priv->qmsg_cur_email = NULL;
            process_smtp_response(gobj, qmsg_for_fail, -1, TRUE, NULL, NULL);
            JSON_DECREF(msg)
            return -1;
        }
    }

    /*
     *  Checked here, when the file is about to be read, and not only when
     *  the email is queued: the queue is persistent.
     */
    const char *attachment_refusal = attachment_refused(gobj, attachment);
    if(attachment_refusal) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "attachment not in attachments_dir, refused",
            "attachment",   "%s", attachment,
            "refusal",      "%s", attachment_refusal,
            "attachments_dir", "%s", gobj_read_str_attr(gobj, "attachments_dir"),
            NULL
        );
        priv->qmsg_cur_email = NULL;
        process_smtp_response(gobj, qmsg_for_fail, -1, TRUE, NULL, NULL);
        JSON_DECREF(msg)
        return -1;
    }

    BOOL is_html = kw_get_bool(gobj, msg, "is_html", 0, 0);

    /*--------------------------------*
     *      MIME encode the message
     *--------------------------------*/
    /*
     *  Body is persisted either as a UTF-8 "body" string or, when it carried
     *  non-UTF-8 bytes at enqueue time, as base64 under "body_base64". Decode
     *  whichever is present into a transient gbuffer for the MIME encoder
     *  (which does not take ownership). Freed right after build.
     */
    gbuffer_t *gbuf_body = NULL;
    const char *body_base64 = kw_get_str(gobj, msg, "body_base64", "", 0);
    if(!empty_string(body_base64)) {
        gbuf_body = gbuffer_base64_to_binary(body_base64, strlen(body_base64));
    } else {
        const char *body = kw_get_str(gobj, msg, "body", "", 0);
        size_t body_src_len = strlen(body);
        if(body_src_len > 0) {
            gbuf_body = gbuffer_create(body_src_len, body_src_len);
            gbuffer_append(gbuf_body, (void *)body, body_src_len);
        }
    }
    mime_email_t m = {
        .from = from,
        .from_beautiful = from_beautiful,
        .to = to,
        .cc = cc,
        .reply_to = reply_to,
        .subject = subject,
        .is_html = is_html,
        .body = gbuf_body,
        .attachment = empty_string(attachment) ? NULL : attachment,
        .inline_file_id = empty_string(inline_file_id) ? NULL : inline_file_id,
    };
    gbuffer_t *mime_body = mime_build_message(gobj, &m);
    GBUFFER_DECREF(gbuf_body)
    if(!mime_body) {
        /* Error already logged */
        priv->qmsg_cur_email = NULL;
        process_smtp_response(gobj, qmsg_for_fail, -1, TRUE, NULL, NULL); // permanent: bad content
        JSON_DECREF(msg)
        return -1;
    }

    const char *body_str = (const char *)gbuffer_cur_rd_pointer(mime_body);

    /*
     *  `from_is_default`: a refusal of MAIL FROM can be the message's only
     *  when its sender is its own, and only when the reply names that
     *  address as bad (C_SMTP_SESSION). Addresses compare ignoring case.
     */
    json_t *kw_send = json_pack(
        "{s:s, s:s, s:s, s:s, s:s, s:b}",
        "from", from,
        "to", to,
        "cc", cc,
        "bcc", bcc,
        "body", body_str,
        "from_is_default", strcasecmp(from, priv->from? priv->from : "") == 0
    );
    if(!kw_send) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "json_pack() FAILED for kw_send",
            "to",           "%s", to,
            NULL
        );
        GBUFFER_DECREF(mime_body)
        priv->qmsg_cur_email = NULL;
        process_smtp_response(gobj, qmsg_for_fail, -1, TRUE, NULL, NULL); // permanent: cannot build request
        JSON_DECREF(msg)
        return -1;
    }
    GBUFFER_DECREF(mime_body)
    JSON_DECREF(msg)

    priv->send++;

    if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        gobj_trace_json(gobj, kw_send, "SEND EMAIL to %s", priv->url);
    }

    gobj_change_state(gobj, ST_WAIT_RESPONSE);

    /*
     *  Async: the smtp child will publish EV_ON_MESSAGE when the server
     *  acks/nacks the DATA stage. priv->qmsg_cur_email stays set until then.
     */
    int ret = gobj_send_event(priv->smtp, EV_SEND_MESSAGE, kw_send, gobj);
    if(ret < 0) {
        /*
         *  The session did NOT take the message (it holds another one, or
         *  it is in a state that takes none): nothing will answer for it.
         *  It stays at the head of the queue, no retry spent, and goes at
         *  the next EV_ON_OPEN, EV_ON_CLOSE or email queued. Not retried
         *  here: in the same instant it would be refused again.
         *
         *  A message the session takes and cannot send is answered by its
         *  EV_ON_MESSAGE, inside the send above, and resolved there, once.
         *  Up to 7.25.20 that answer came AND the send returned -1, and the
         *  message was resolved here a second time, freed by then.
         */
        // Error already logged
        if(qmsg_for_fail == priv->qmsg_cur_email) {
            priv->qmsg_cur_email = NULL;
            gobj_change_state(gobj, ST_IDLE);
        }
    }

    return 0;
}

/***************************************************************************
 *  Why the attachment of an email is refused, NULL when it is not (or when
 *  there is none). `attachment` is a path of THIS host that comes with the
 *  message, and the file is read and sent to the recipients the same
 *  message names: with `attachments_dir` set, the file must be in that
 *  directory or below it, both resolved (a symlink or a ".." that leads
 *  outside is outside). With it empty any path goes, as up to 7.33.0.
 *  Nothing is logged here: each caller says it its own way.
 ***************************************************************************/
PRIVATE const char *attachment_refused(hgobj gobj, const char *attachment)
{
    const char *attachments_dir = gobj_read_str_attr(gobj, "attachments_dir");
    if(empty_string(attachment) || empty_string(attachments_dir)) {
        return NULL;
    }

    char real_dir[PATH_MAX];
    char real_file[PATH_MAX];
    if(!realpath(attachments_dir, real_dir)) {
        return "attachments_dir cannot be resolved";
    }
    if(!realpath(attachment, real_file)) {
        return "it cannot be resolved";
    }
    size_t len = strlen(real_dir);
    while(len > 0 && real_dir[len-1] == '/') {
        len--;      // "/" itself: everything is below it
    }
    if(strncmp(real_file, real_dir, len) != 0 || real_file[len] != '/') {
        return "it is not in attachments_dir";
    }
    return NULL;
}

/***************************************************************************
 *  How many addresses a to/cc/bcc field holds: its items split by ',' or
 *  ';' (as C_SMTP_SESSION splits them) that are not blank.
 ***************************************************************************/
PRIVATE int count_addresses(const char *addresses)
{
    int count = 0;
    BOOL in_item = FALSE;
    for(const char *p = addresses; p && *p; p++) {
        if(*p == ',' || *p == ';') {
            in_item = FALSE;
        } else if(*p != ' ' && *p != '\t' && !in_item) {
            in_item = TRUE;
            count++;
        }
    }
    return count;
}

/***************************************************************************
 *  The addresses of a json list joined by ", ", in a string of gbmem
 *  (GBMEM_FREE it). NULL when the list is empty or there is no memory.
 ***************************************************************************/
PRIVATE char *join_addresses(json_t *jn_list)
{
    size_t len = 0;
    size_t idx; json_t *jn_address;
    json_array_foreach(jn_list, idx, jn_address) {
        const char *address = json_string_value(jn_address);
        len += (address? strlen(address) : 0) + 2;
    }
    if(len == 0) {
        return NULL;
    }
    char *s = gbmem_malloc(len + 1);
    if(!s) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "gbmem_malloc() FAILED",
            NULL
        );
        return NULL;
    }
    s[0] = 0;
    json_array_foreach(jn_list, idx, jn_address) {
        const char *address = json_string_value(jn_address);
        if(idx > 0) {
            strcat(s, ", ");
        }
        strcat(s, address? address : "");
    }
    return s;
}

/***************************************************************************
 *  Resolve the in-flight message after an SMTP send attempt.
 *      result >= 0 -> sent OK: unload from the queue.
 *      result <  0 -> failed:
 *          - transient (permanent==FALSE) with retries left -> keep the
 *            message at the head of the queue (NOT unloaded) so the next
 *            dequeue retries it. max_retries bounds total attempts.
 *          - permanent (bad content), or retries exhausted -> move to the
 *            failed (dead-letter) queue; left aside in this one when it
 *            cannot be copied there.
 *  The message is never lost: it stays persisted in emails_queue until it is
 *  either sent or copied into emails_failed.
 ***************************************************************************/
PRIVATE int process_smtp_response(
    hgobj gobj,
    q_msg_t *msg,
    int result,
    BOOL permanent,
    const char *url,    // the server the message was tried at, "" when none
    json_t *jn_delivery // not owned: who got it, when some recipients were refused; NULL: all did
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Paused, the queues are closed and their messages freed: whatever
     *  this answer is about, there is nothing left to resolve, and the
     *  message is sent again at the next play. A semantic guard, like the
     *  one of tira_dela_cola().
     */
    if(!gobj_is_playing(gobj)) {
        return 0;
    }

    if(!msg) {
        /*
         *  Spurious ack with nothing in flight (e.g. ac_on_close arriving
         *  twice). Just clear state and re-arm.
         */
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "NO pending current email",
            NULL
        );
        gobj_change_state(gobj, ST_IDLE);
        return tira_dela_cola(gobj);
    }

    /*
     *  The recipients are read back from the queued message, which stays in
     *  its queue until it is unloaded below. Up to 7.25.20 the callers passed
     *  them: a pointer into a json already released (tira_dela_cola), or ""
     *  (a reply of the session).
     */
    json_t *jn_email = trq_msg_json(msg);   // Error already logged if NULL
    const char *to = kw_get_str(gobj, jn_email, "to", "", 0);
    const char *cc = kw_get_str(gobj, jn_email, "cc", "", 0);
    /*
     *  A bcc is hidden by definition: the logs (and the logcenter they
     *  reach) say how many, never who.
     */
    int bcc_count = count_addresses(kw_get_str(gobj, jn_email, "bcc", "", 0));
    if(!url) {
        url = "";
    }

    if(result >= 0 && jn_delivery) {
        /*
         *  Some recipients were refused (a 5xx to their RCPT TO): the line
         *  says who got it and who did not, the bcc as counts. Before, it
         *  listed every recipient as if all had got it.
         */
        char *delivered_to = join_addresses(kw_get_list(gobj, jn_delivery, "delivered_to", 0, 0));
        char *delivered_cc = join_addresses(kw_get_list(gobj, jn_delivery, "delivered_cc", 0, 0));
        json_t *jn_refused = json_array();
        json_array_extend(jn_refused, kw_get_list(gobj, jn_delivery, "refused_to", 0, 0));
        json_array_extend(jn_refused, kw_get_list(gobj, jn_delivery, "refused_cc", 0, 0));
        char *refused = join_addresses(jn_refused);
        JSON_DECREF(jn_refused)
        gobj_log_info(gobj, 0,
            "msgset",   "%s", MSGSET_INFO,
            "msg",      "%s", "email sent",
            "to",       "%s", delivered_to? delivered_to : "",
            "cc",       "%s", delivered_cc? delivered_cc : "",
            "bcc_count","%d", (int)kw_get_int(gobj, jn_delivery, "delivered_bcc_count", 0, 0),
            "refused",  "%s", refused? refused : "",
            "refused_bcc_count", "%d", (int)kw_get_int(gobj, jn_delivery, "refused_bcc_count", 0, 0),
            "url",      "%s", url,
            NULL
        );
        GBMEM_FREE(delivered_to)
        GBMEM_FREE(delivered_cc)
        GBMEM_FREE(refused)
    } else if(result >= 0) {
        gobj_log_info(gobj, 0,
            "msgset",   "%s", MSGSET_INFO,
            "msg",      "%s", "email sent",
            "to",       "%s", to,
            "cc",       "%s", cc,
            "bcc_count","%d", bcc_count,
            "url",      "%s", url,
            NULL
        );
    }
    if(result >= 0) {
        priv->sent++;
        priv->cur_retries = 0;
        trq_unload_msg(msg, result);
    } else {
        priv->cur_retries++;
        if(!permanent && priv->cur_retries < priv->max_retries) {
            /*
             *  Transient failure with retries left. The underlying SMTP /
             *  transport error is already logged downstream. Keep the message
             *  at the head of the queue (do NOT unload): the next dequeue
             *  (or the next EV_ON_OPEN, if the link dropped) retries it.
             */
            gobj_log_warning(gobj, 0,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", "email NOT sent, will retry",
                "to",           "%s", to,
                "cc",           "%s", cc,
                "bcc_count",    "%d", bcc_count,
                "url",          "%s", url,
                "attempt",      "%ld", (long)priv->cur_retries,
                "max_retries",  "%ld", (long)priv->max_retries,
                NULL
            );
        } else {
            /*
             *  Permanent failure, or retries exhausted: move to the failed
             *  (dead-letter) queue.
             */
            BOOL moved = move_to_failed_queue(gobj, msg, jn_email, result) == 0;
            gobj_log_error(gobj, 0,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", moved?
                    "email NOT sent, moved to failed queue":
                    "email NOT sent, left in its queue until the next play",
                "to",           "%s", to,
                "cc",           "%s", cc,
                "bcc_count",    "%d", bcc_count,
                "url",          "%s", url,
                "attempt",      "%ld", (long)priv->cur_retries,
                "max_retries",  "%ld", (long)priv->max_retries,
                "permanent",    "%d", permanent?1:0,
                NULL
            );
            priv->cur_retries = 0;
        }
    }

    JSON_DECREF(jn_email)

    gobj_change_state(gobj, ST_IDLE);
    tira_dela_cola(gobj);

    return 0;
}




                    /***************************
                     *      Actions
                     ***************************/




/********************************************************************
 *  Guarda el mensaje para enviarlo cuando se pueda
 ********************************************************************/
PRIVATE int ac_enqueue_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    /*
     *  Normalise the body to a persisted string. Senders may pass it as a
     *  transient "gbuffer" pointer (logcenter, legacy callers); the queue
     *  must store the bytes, not a pointer, or the body is lost on the first
     *  retry (the dequeued kw's auto-decref frees the gbuffer) and on restart.
     *  Extract the pointer (KW_EXTRACT removes the key, so the auto-decref
     *  won't double-free) and drain it into "body".
     */
    gbuffer_t *gbuf_body = (gbuffer_t *)(uintptr_t)kw_get_int(
        gobj, kw, "gbuffer", 0, KW_EXTRACT
    );
    if(gbuf_body) {
        char *p = gbuffer_cur_rd_pointer(gbuf_body);
        size_t l = gbuffer_leftbytes(gbuf_body);
        json_t *jn_body = json_stringn(p, l);
        if(jn_body) {
            json_object_set_new(kw, "body", jn_body);
        } else {
            /*
             *  Body is not valid UTF-8 (binary content): json_stringn refuses
             *  it and would otherwise drop the body silently. Persist it
             *  base64-encoded under "body_base64" so no byte is lost across
             *  retries / restarts; tira_dela_cola decodes it back to raw bytes.
             */
            gbuffer_t *b64 = gbuffer_binary_to_base64(p, l);
            if(b64) {
                json_object_set_new(kw, "body_base64",
                    json_stringn(gbuffer_cur_rd_pointer(b64), gbuffer_leftbytes(b64))
                );
                GBUFFER_DECREF(b64)
            } else {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MEMORY,
                    "msg",          "%s", "base64 encode of binary body FAILED",
                    NULL
                );
            }
        }
        GBUFFER_DECREF(gbuf_body)
    }

    if(gobj_read_bool_attr(gobj, "disable_alarm_emails")) {
        const char *subject = kw_get_str(gobj, kw, "subject", "", 0);
        if(strstr(subject, "ALERTA Encolamiento") || strstr(subject, "ALERT Queuing")
        ) { // WARNING repeated in c_qiogate.c
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "Ignore 'ALERT Queuing' email",
                NULL
            );
            KW_DECREF(kw);
            return 0;
        }
    }

    /*
     *  Enqueue the message
     */
    if(!enqueue_message(
        gobj,
        kw  // not owned
    )) {
        // Error already logged
        KW_DECREF(kw);
        return -1;
    }

    if(gobj_in_this_state(gobj, ST_IDLE)) {
        tira_dela_cola(gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  EV_ON_OPEN fired by the SMTP child after a successful banner+EHLO[+AUTH].
 *  Kick the dequeue loop immediately
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->smtp) {
        priv->smtp_ready = TRUE;
        tira_dela_cola(gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  EV_ON_OPEN arriving while we already have a message in flight
 *  (ST_WAIT_RESPONSE). This is the reconnect-on-demand path: when the SMTP
 *  child's bottom C_TCP had idle-closed, tira_dela_cola dispatches the head
 *  message anyway and the child reconnects + redoes the handshake to deliver
 *  it. On reaching ST_IDLE the child publishes EV_ON_OPEN BEFORE it begins the
 *  stashed message — so it lands here, not in ST_IDLE. Just mark the link
 *  ready; the child drives the in-flight message and EV_ON_MESSAGE resolves
 *  it. Do NOT dequeue here: a message is already in flight.
 ***************************************************************************/
PRIVATE int ac_on_open_waiting(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->smtp) {
        priv->smtp_ready = TRUE;
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  EV_ON_CLOSE from the SMTP child. If a message was in flight, fail it
 *  so it lands in the failed queue / triggers a retry on the next dequeue.
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->smtp) {
        priv->smtp_ready = FALSE;

        int auth_rejected = (int)kw_get_int(gobj, kw, "auth_rejected", 0, 0);
        if(auth_rejected) {
            /*
             *  The server refused our credentials. Every retry repeats the
             *  refusal, and a provider bans the address that keeps failing its
             *  AUTH (OVH did, for its whole mail cluster). Exit with 0: neither
             *  the watcher nor the agent relaunches a yuno that exits with 0.
             *  The in-flight message stays at the head of its queue, without
             *  spending a retry, for when the credentials are fixed.
             */
            gobj_log_error(gobj, LOG_OPT_EXIT_ZERO,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", auth_rejected == 334?
                    "SMTP server does not take AUTH PLAIN: exiting, NOT relaunched. Check the server and the url, and run the yuno again" :
                    "SMTP credentials rejected: exiting, NOT relaunched. Fix the credentials and run the yuno again",
                "code",         "%d", auth_rejected,
                "reply",        "%s", kw_get_str(gobj, kw, "reply", "", 0),
                "url",          "%s", gobj_read_str_attr(gobj, "url"),
                "username",     "%s", gobj_read_str_attr(gobj, "username"),
                NULL
            );
            KW_DECREF(kw);
            return 0;
        }

        int refused = (int)kw_get_int(gobj, kw, "refused", 0, 0);
        if(refused) {
            /*
             *  A 5xx to the greeting or to EHLO: the server does not take
             *  this client at all (a provider that blocked the address, a
             *  blocklist). Every attempt meets the same answer and is seen
             *  by the provider, so the yuno stops like on refused
             *  credentials, and the queue waits for whoever fixes it.
             *  Before, the message was retried, paced, for ever (7.25.20:
             *  four attempts, then the failed queue, message by message).
             */
            gobj_log_error(gobj, LOG_OPT_EXIT_ZERO,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_AUTH,
                "msg",          "%s", "SMTP server refuses this client: exiting, NOT relaunched. Check the server's answer, and run the yuno again",
                "code",         "%d", refused,
                "reply",        "%s", kw_get_str(gobj, kw, "reply", "", 0),
                "url",          "%s", gobj_read_str_attr(gobj, "url"),
                NULL
            );
            KW_DECREF(kw);
            return 0;
        }

        if(priv->qmsg_cur_email && !kw_get_bool(gobj, kw, "transaction", 0, 0)) {
            /*
             *  The session failed in its handshake (banner, EHLO, a 4xx to
             *  AUTH, a close, a timeout), at MAIL FROM (the sender, the same
             *  for every message), or could not connect: the server never
             *  saw the message. It stays at the head of the queue, no
             *  retry spent, and is sent again at once -- the session holds it
             *  until its paced reconnection. Up to 7.25.20 each such failure
             *  spent a retry, 2 s apart: a server failing its handshake sent
             *  the head of the queue to the failed queue in about 8 s, then
             *  the next one, unlike a refused login, which spends none.
             */
            priv->qmsg_cur_email = NULL;
            gobj_change_state(gobj, ST_IDLE);
            tira_dela_cola(gobj);

        } else if(priv->qmsg_cur_email) {
            /*
             *  Session dropped with a message in its transaction. A 5xx code
             *  means the server rejected THIS message (MAIL FROM / RCPT TO /
             *  DATA) → permanent, dead-letter it. A 4xx / plain drop /
             *  timeout → transient, keep it queued for a retry (until
             *  max_retries). The SMTP child owns reconnection; we only
             *  resolve the in-flight message here.
             */
            int code = (int)kw_get_int(gobj, kw, "code", 0, 0);
            BOOL permanent = (code >= 500 && code < 600);
            q_msg_t *qmsg = priv->qmsg_cur_email;
            priv->qmsg_cur_email = NULL;
            process_smtp_response(gobj, qmsg, -1, permanent, kw_get_str(gobj, kw, "url", "", 0), NULL);

        } else if(gobj_in_this_state(gobj, ST_IDLE)) {
            /*
             *  Nothing in flight: a message the session did not take (see
             *  tira_dela_cola) may be waiting at the head of the queue.
             */
            tira_dela_cola(gobj);
        }
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  EV_ON_MESSAGE callback from the SMTP child. kw carries {ok: bool,
 *  code: int, permanent: bool}. ok=true → email sent; ok=false → a 5xx or
 *  `permanent` (the message cannot be sent at all: no recipient) goes to
 *  the failed queue, anything else is retried.
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src != priv->smtp) {
        /* Unexpected source — ignore but log. */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "EV_ON_MESSAGE from unexpected source",
            NULL
        );
        KW_DECREF(kw);
        return 0;
    }

    BOOL ok = kw_get_bool(gobj, kw, "ok", 0, 0);
    int code = (int)kw_get_int(gobj, kw, "code", 0, 0);
    BOOL permanent = !ok && (
        (code >= 500 && code < 600) ||
        kw_get_bool(gobj, kw, "permanent", 0, 0)    // it cannot be sent at all
    );

    q_msg_t *qmsg = priv->qmsg_cur_email;
    priv->qmsg_cur_email = NULL;
    process_smtp_response(gobj, qmsg, ok ? 0 : -1, permanent,
        kw_get_str(gobj, kw, "url", "", 0),
        kw_get_dict(gobj, kw, "delivery", 0, 0)
    );

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create      = mt_create,
    .mt_destroy     = mt_destroy,
    .mt_start       = mt_start,
    .mt_stop        = mt_stop,
    .mt_writing     = mt_writing,
    .mt_reading     = mt_reading,
    .mt_play        = mt_play,
    .mt_pause       = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_EMAILSENDER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_SEND_EMAIL,     ac_enqueue_message,     0},
        {EV_SEND_MESSAGE,   ac_enqueue_message,     0},
        {EV_ON_OPEN,        ac_on_open,             0},
        {EV_ON_CLOSE,       ac_on_close,            0},
        {0,0,0}
    };

    ev_action_t st_wait_response[] = {
        {EV_SEND_EMAIL,     ac_enqueue_message,     0},
        {EV_SEND_MESSAGE,   ac_enqueue_message,     0},
        {EV_ON_OPEN,        ac_on_open_waiting,     0},
        {EV_ON_MESSAGE,     ac_on_message,          0},
        {EV_ON_CLOSE,       ac_on_close,            0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,           st_idle},
        {ST_WAIT_RESPONSE,  st_wait_response},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_SEND_MESSAGE,       EVF_PUBLIC_EVENT},
        {EV_SEND_EMAIL,         EVF_PUBLIC_EVENT},
        {EV_ON_OPEN,            0},
        {EV_ON_CLOSE,           0},
        {EV_ON_MESSAGE,         0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0, // lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,                          // acl
        command_table,
        s_user_trace_level,
        gcflag_required_start_to_play
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_emailsender(void)
{
    return create_gclass(C_EMAILSENDER);
}
