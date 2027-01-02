/***********************************************************************
 *          C_TEST_SUMMARY_EMAIL.C
 *
 *          GClass to test the summary email of C_LOGCENTER when the
 *          emailsender does not take it
 *
 *          Up to 7.42.4 logcenter did not look at the answer: a summary sent
 *          with the link of the emailsender down was lost, and send-summary
 *          said that it was sent.
 *
 *          The `emailsender` of the yuno is a real C_IEVENT_CLI. Its server
 *          is raw: a websocket gate with no C_IEVENT_SRV. A new log file, that
 *          sends a summary, is made with a log file over its maximum size.
 *
 *              1. The link is down. Two new log files, the second one begun by
 *                 a log of this yuno: their summaries wait. send-summary
 *                 answers -1
 *              2. The server refuses the first identity card: they go on
 *                 waiting
 *              3. The session opens: the two summaries arrive, in order
 *              4. In session: send-summary answers 0 and its email arrives,
 *                 and so does the one of a new log file
 *              5. The server drops the link. MAX_SUMMARIES_WAITING+1 new log
 *                 files: the oldest summary is lost, and it is said. logcenter
 *                 is paused with the others waiting: a WARNING says it
 *              6. The session opens again: no other email arrives
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include "c_test_summary_email.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define WAIT_MS     500     // for an email that must not arrive
#define MANY_FILES  11      // one more than MAX_SUMMARIES_WAITING of c_logcenter.c

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, BOOL ok);
PRIVATE void send_record(hgobj gobj, char priority, const char *body);
PRIVATE void new_log_file(hgobj gobj, int errors, BOOL own_log);
PRIVATE void check_send_summary(hgobj gobj, int result, const char *text);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_summary_email_failed = 0;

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
    hgobj gobj_input_side;  // the raw server
    hgobj gobj_logcenter;
    hgobj gobj_emailsender; // the C_IEVENT_CLI
    hgobj timer;
    int cards;              // identity cards of the client
    int open_errors;        // as the client publishes them
    int naks;               // cards refused, as the client publishes them
    int sessions;
    BOOL paused;            // logcenter
    int emails;             // that the server received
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

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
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

    gobj_stop(priv->timer);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->gobj_input_side = gobj_find_service("__input_side__", TRUE);
    gobj_subscribe_event(priv->gobj_input_side, NULL, 0, gobj);

    priv->gobj_logcenter = gobj_find_service("logcenter", TRUE);
    gobj_play(priv->gobj_logcenter);

    priv->gobj_emailsender = gobj_find_service("emailsender", TRUE);
    gobj_subscribe_event(priv->gobj_emailsender, NULL, 0, gobj);

    new_log_file(gobj, 1, FALSE);
    new_log_file(gobj, 2, TRUE);

    set_timeout0(priv->timer, 100);     // the summaries are sent from an event
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout0(priv->timer);
    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  A record of a yuno, in the format of the to_udp handler
 ***************************************************************************/
PRIVATE void send_record(hgobj gobj, char priority, const char *body)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = gbuffer_create(512, 512);
    gbuffer_printf(gbuf, "%c%08X%s", priority, 1, body);

    uint32_t crc = 0;
    const unsigned char *p = gbuffer_cur_rd_pointer(gbuf);
    for(size_t i=0; i<gbuffer_leftbytes(gbuf); i++) {
        crc += p[i];
    }
    gbuffer_printf(gbuf, "%08X", crc);

    gobj_send_event(
        priv->gobj_logcenter,
        EV_ON_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *  A day with so many errors, and the record that begins the next file: the
 *  file is made longer than max_rotatoryfile_size (1 MB). own_log: the record
 *  is a log of this yuno, and glogger drops the logs made while it writes it
 ***************************************************************************/
PRIVATE void new_log_file(hgobj gobj, int errors, BOOL own_log)
{
    for(int i=0; i<errors; i++) {
        send_record(gobj, '3', "{\"msgset\":\"Test\",\"msg\":\"an error\"}");
    }
    if(truncate(LOG_FILE, 1024*1024 + 1) < 0) {
        check(gobj, strerror(errno), FALSE);
    }
    if(own_log) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "a new file",
            NULL
        );
    } else {
        send_record(gobj, '6', "{\"msgset\":\"Test\",\"msg\":\"a new file\"}");
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check_send_summary(hgobj gobj, int result, const char *text)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_resp = gobj_command(priv->gobj_logcenter, "send-summary", json_object(), gobj);
    check(gobj, "the result of send-summary",
        kw_get_int(gobj, jn_resp, "result", 1, KW_REQUIRED) == result
    );
    const char *comment = kw_get_str(gobj, jn_resp, "comment", "", KW_REQUIRED);
    check(gobj, "the yuno in the answer of send-summary",
        strncmp(comment, gobj_yuno_role_plus_name(), strlen(gobj_yuno_role_plus_name())) == 0
    );
    check(gobj, "the answer of send-summary", strstr(comment, text) != NULL);
    JSON_DECREF(jn_resp)
}

/***************************************************************************
 *  The answer to an identity card: with result 0 the session opens
 ***************************************************************************/
PRIVATE int answer_card(hgobj gobj, hgobj channel, int result)
{
    json_t *kw = json_pack("{s:i, s:s}", "result", result, "comment", result<0? "not today" : "");
    json_t *jn_routing = json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
        "dst_yuno", "",
        "dst_role", gobj_yuno_role(),
        "dst_service", "emailsender",
        "src_yuno", "",
        "src_role", "raw_server",
        "src_service", "raw",
        "user", "",
        "host", ""
    );
    msg_iev_push_stack(0, kw, IEVENT_STACK_ID, jn_routing);
    msg_iev_set_msg_type(0, kw, "__answer__");

    gbuffer_t *gbuf = iev_create_to_gbuffer(gobj, EV_IDENTITY_CARD_ACK, kw);
    if(!gbuf) {
        // Error already logged
        return -1;
    }
    return gobj_send_event(
        channel,
        EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *  An email arrived to the server: the summary it is
 ***************************************************************************/
PRIVATE void check_email(hgobj gobj, json_t *kw_email, int errors)
{
    check(gobj, "the subject",
        strstr(kw_get_str(gobj, kw_email, "subject", "", KW_REQUIRED), "Log Center Summary") != NULL
    );
    check(gobj, "the destination",
        strcmp(kw_get_str(gobj, kw_email, "to", "", KW_REQUIRED), "ops@example.com") == 0
    );

    char text[NAME_MAX];
    snprintf(text, sizeof(text), "\"Error\": %d,", errors);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw_email, "gbuffer", 0, KW_REQUIRED);
    char body[4*1024] = {0};
    if(gbuf) {
        size_t ln = gbuffer_leftbytes(gbuf);
        memcpy(body, gbuffer_cur_rd_pointer(gbuf), ln < sizeof(body)? ln : sizeof(body)-1);
    }
    check(gobj, "the beginning of the body", strncmp(body, "From ", 5) == 0);
    check(gobj, "the errors of the summary", strstr(body, text) != NULL);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, BOOL ok)
{
    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "what",         "%s", what,
            NULL
        );
        test_summary_email_failed++;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The second session: an email sent twice would arrive now
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_emailsender) {
        if(++priv->sessions == 2) {
            set_timeout0(priv->timer, WAIT_MS);
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A connection with no session: the card refused
 ***************************************************************************/
PRIVATE int ac_on_open_error(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->open_errors++;
    check(gobj, "the cause of the refusal",
        strcmp(kw_get_str(gobj, kw, "comment", "", 0), "not today") == 0
    );
    check(gobj, "no email with a link that did not open", priv->emails == 0);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The first identity card, refused
 ***************************************************************************/
PRIVATE int ac_on_id_nak(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->naks++;
    check(gobj, "no email before the session", priv->emails == 0);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The server dropped the first session: too many new log files
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_emailsender && priv->sessions == 1) {
        for(int i=0; i<MANY_FILES; i++) {
            new_log_file(gobj, 0, FALSE);
        }
        set_timeout0(priv->timer, 100);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The steps that wait for the summaries to be sent, and the end
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->cards == 0) {
        check_send_summary(gobj, -1, "NOT sent");
        gobj_start_tree(priv->gobj_input_side);
        gobj_start_tree(priv->gobj_emailsender);

    } else if(!priv->paused) {
        priv->paused = TRUE;
        gobj_pause(priv->gobj_logcenter);

    } else {
        check(gobj, "a connection with no session, refused",
            priv->open_errors == 1 && priv->naks == 1
        );
        check(gobj, "four emails, no one twice", priv->emails == 4);
        set_yuno_must_die();
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A frame of the client to the raw server
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    hgobj channel = (hgobj)(uintptr_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    gobj_event_t iev_event = 0;
    json_t *iev_kw = 0;
    if(gbuf) {
        gbuffer_incref(gbuf);
        iev_kw = iev_create_from_gbuffer(gobj, &iev_event, gbuf, 0);
    }
    if(iev_event == EV_IDENTITY_CARD && channel) {
        switch(++priv->cards) {
            case 1:
                answer_card(gobj, channel, -1);
                break;
            default:
                answer_card(gobj, channel, 0);
                break;
        }

    } else if(iev_event == EV_SEND_EMAIL) {
        gobj_send_event(gobj, EV_SEND_EMAIL, iev_kw, channel);
        iev_kw = NULL;

    } else {
        check(gobj, "a frame that is not a card nor an email", FALSE);
    }

    KW_DECREF(iev_kw)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  An email arrived to the server, from its channel
 ***************************************************************************/
PRIVATE int ac_send_email(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    switch(++priv->emails) {
        case 1:
            check_email(gobj, kw, 1);
            break;
        case 2:
            check_email(gobj, kw, 2);
            send_record(gobj, '3', "{\"msgset\":\"Test\",\"msg\":\"an error\"}");
            check_send_summary(gobj, 0, "given to the emailsender, to ops@example.com");
            break;
        case 3:
            check_email(gobj, kw, 1);
            new_log_file(gobj, 3, FALSE);   // four, with the one before: send-summary resets nothing
            break;
        case 4:
            check_email(gobj, kw, 4);
            gobj_send_event(src, EV_DROP, 0, gobj);
            break;
        default:
            check(gobj, "an email too many", FALSE);
            break;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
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
GOBJ_DEFINE_GCLASS(C_TEST_SUMMARY_EMAIL);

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
        {EV_ON_OPEN,                ac_on_open,                 0},
        {EV_ON_CLOSE,               ac_on_close,                0},
        {EV_ON_OPEN_ERROR,          ac_on_open_error,           0},
        {EV_ON_ID_NAK,              ac_on_id_nak,               0},
        {EV_ON_MESSAGE,             ac_on_message,              0},
        {EV_SEND_EMAIL,             ac_send_email,              0},
        {EV_TIMEOUT,                ac_timeout,                 0},
        {EV_STOPPED,                ac_stopped,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_ON_OPEN_ERROR,          0},
        {EV_ON_ID_NAK,              0},
        {EV_ON_MESSAGE,             0},
        {EV_SEND_EMAIL,             EVF_PUBLIC_EVENT},
        {EV_TIMEOUT,                0},
        {EV_STOPPED,                0},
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
PUBLIC int register_c_test_summary_email(void)
{
    return create_gclass(C_TEST_SUMMARY_EMAIL);
}
