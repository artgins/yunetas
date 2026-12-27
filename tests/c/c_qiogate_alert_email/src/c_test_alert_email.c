/***********************************************************************
 *          C_TEST_ALERT_EMAIL.C
 *
 *          GClass to test the email of the queue alert of C_QIOGATE when the
 *          emailsender does not take it
 *
 *          Up to 7.42.4 the gate did not look at the answer: an email sent
 *          with the link of the emailsender down was lost, and the gate sent
 *          no other one in a minute.
 *
 *          The `emailsender` of the yuno is a real C_IEVENT_CLI. Its server
 *          is raw: a websocket gate with no C_IEVENT_SRV. Four C_QIOGATE,
 *          with alert_queue_size 10, whose bottom side never opens.
 *
 *              1. The link is down. q1 and q2 alert at 10, and q1 at 20: the
 *                 two emails wait, the one of q1 is of the last alert
 *              2. The server drops the connection at the first identity
 *                 card, and refuses the second one: the emails go on waiting,
 *                 and the gates take the events of the link
 *                 (EV_ON_OPEN_ERROR, EV_ON_ID_NAK)
 *              3. The session opens: the two emails arrive, once each
 *              4. q3 alerts in session: its email goes at once
 *              5. The server drops the link and q4 alerts. Its gate stops
 *                 with the email waiting: a WARNING says it
 *              6. The session opens again: no other email arrives
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include "c_test_alert_email.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define STEP        10      // alert_queue_size of the gates
#define WAIT_MS     500     // for an email that must not arrive

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, BOOL ok);
PRIVATE void fill_queue(hgobj gobj, const char *gate, int n);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_alert_email_failed = 0;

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
    hgobj gobj_output_side; // the gates with a queue
    hgobj gobj_emailsender; // the C_IEVENT_CLI
    hgobj timer;
    int cards;              // identity cards of the client
    int open_errors;        // as the client publishes them
    int naks;               // cards refused, as the client publishes them
    int sessions;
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

    priv->gobj_output_side = gobj_find_service("__output_side__", TRUE);
    gobj_start_tree(priv->gobj_output_side);

    priv->gobj_emailsender = gobj_find_service("emailsender", TRUE);
    gobj_subscribe_event(priv->gobj_emailsender, NULL, 0, gobj);

    fill_queue(gobj, "q1", STEP);
    fill_queue(gobj, "q2", STEP);
    fill_queue(gobj, "q1", STEP);

    gobj_start_tree(priv->gobj_input_side);
    gobj_start_tree(priv->gobj_emailsender);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout0(priv->timer);
    gobj_stop_tree(priv->gobj_output_side);
    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Messages for a gate whose bottom side is not open: they stay in its queue
 ***************************************************************************/
PRIVATE void fill_queue(hgobj gobj, const char *gate, int n)
{
    for(int i = 0; i < n; i++) {
        gobj_send_event(
            gobj_find_service(gate, TRUE),
            EV_SEND_MESSAGE,
            json_pack("{s:s, s:i}", "id", "1", "n", i),
            gobj
        );
    }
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
 *  An email arrived to the server: the alert it is of
 ***************************************************************************/
PRIVATE void check_email(hgobj gobj, json_t *kw_email, const char *size, const char *queue)
{
    char queue_text[NAME_MAX];
    snprintf(queue_text, sizeof(queue_text), "queue %s,", queue);

    const char *subject = kw_get_str(gobj, kw_email, "subject", "", KW_REQUIRED);
    check(gobj, "the queue in the subject", strstr(subject, queue_text) != NULL);
    check(gobj, "the size in the subject", strstr(subject, size) != NULL);
    check(gobj, "the destination",
        strcmp(kw_get_str(gobj, kw_email, "to", "", KW_REQUIRED), "ops@example.com") == 0
    );

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw_email, "gbuffer", 0, KW_REQUIRED);
    char body[1024] = {0};
    if(gbuf) {
        size_t ln = gbuffer_leftbytes(gbuf);
        memcpy(body, gbuffer_cur_rd_pointer(gbuf), ln < sizeof(body)? ln : sizeof(body)-1);
    }
    check(gobj, "the size in the body", strstr(body, size) != NULL);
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
        test_alert_email_failed++;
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
 *  A connection with no session: the card dropped, and the one refused
 ***************************************************************************/
PRIVATE int ac_on_open_error(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->open_errors++;
    check(gobj, "no email with a link that did not open", priv->emails == 0);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The second identity card, refused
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
 *  The server dropped the first session: an alert, and its gate stops
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_emailsender && priv->sessions == 1) {
        fill_queue(gobj, "q4", STEP);
        gobj_stop_tree(gobj_find_service("q4", TRUE));
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The end of the test
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    check(gobj, "two connections with no session, one refused",
        priv->open_errors == 2 && priv->naks == 1
    );
    check(gobj, "three emails, no one twice", priv->emails == 3);
    set_yuno_must_die();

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
                gobj_send_event(channel, EV_DROP, 0, gobj);
                break;
            case 2:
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
            check_email(gobj, kw, "20 msgs", "q1");
            break;
        case 2:
            check_email(gobj, kw, "10 msgs", "q2");
            fill_queue(gobj, "q3", STEP);
            break;
        case 3:
            check_email(gobj, kw, "10 msgs", "q3");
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
GOBJ_DEFINE_GCLASS(C_TEST_ALERT_EMAIL);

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
PUBLIC int register_c_test_alert_email(void)
{
    return create_gclass(C_TEST_ALERT_EMAIL);
}
