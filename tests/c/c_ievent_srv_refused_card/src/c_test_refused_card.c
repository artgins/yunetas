/***********************************************************************
 *          C_TEST_REFUSED_CARD.C
 *
 *          GClass to test that a connection of C_IEVENT_SRV takes one
 *          identity card: after a refused one it takes no other
 *
 *          A raw websocket client (C_IOGATE -> C_CHANNEL -> C_WEBSOCKET ->
 *          C_TCP, no C_IEVENT_CLI) writes its frames by hand, as a peer
 *          that tries passwords does. The authentication of the test
 *          (main.c) counts the cards it is asked for. One connection after
 *          another:
 *
 *              0. a card the authentication refuses and, when its negative
 *                 EV_IDENTITY_CARD_ACK arrives, a GOOD card on the same
 *                 connection: the second one is not authenticated and gets
 *                 no ACK, the gate closes the channel at once (well before
 *                 timeout_idgot), ONE warning. Up to 7.33.0 the second
 *                 card was authenticated, and it opened the session: a
 *                 connection tried cards without end, each a PBKDF2 of
 *                 the loop when it carried a password
 *              1. twenty refused cards written at once: the authentication
 *                 is asked for ONE, the channel is closed, ONE warning
 *              2. a refused card and nothing else: the negative ACK, and
 *                 the channel closed at timeout_idgot, as before (a client
 *                 closes it itself when it reads the ACK)
 *              3. a good card: the session opens. One refused card does
 *                 not mark the channel, which serves the next connection
 *
 *          And, before them, a gate built by hand over a transport of the
 *          test (an instance of this gclass, `is_transport`), for the card
 *          refused WITHOUT asking the authentication: the upgrade came with
 *          the session cookie and an Origin that is not allowed. Its card
 *          with no jwt is refused (a negative ACK, the authentication not
 *          asked); a second card, with a good jwt of its own, is not
 *          authenticated either: the channel is dropped. Up to 7.33.0 it
 *          opened the session.
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include "c_test_refused_card.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define CONN_SECOND_CARD    0   // a refused card, then a good one on the same connection
#define CONN_BURST          1   // BURST_CARDS refused cards written at once
#define CONN_ONE_CARD       2   // a refused card and nothing else
#define CONN_GOOD_CARD      3   // a good card: the session
#define BURST_CARDS         20

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE json_t *card_kw(hgobj gobj, const char *jwt);
PRIVATE int send_card(hgobj gobj, const char *jwt);
PRIVATE int send_frame_to_gate(hgobj gate, hgobj transport, json_t *kw);
PRIVATE void check_cookie_gate(hgobj gobj);
PRIVATE void check(hgobj gobj, const char *what, BOOL ok);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_refused_card_failed = 0;

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_BOOLEAN,     "is_transport",     SDF_RD,             "0",        "The transport of the gate built by hand, not the driver"),
SDATA (DTP_STRING,      "peername",         SDF_RD,             "",         "Peername of the transport"),
SDATA (DTP_STRING,      "sockname",         SDF_RD,             "",         "Sockname of the transport"),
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
    hgobj gobj_input_side;
    hgobj cli_gate;
    int conn;           // the connection of the client: CONN_*
    int client_opens;
    int client_closes;
    int server_opens;   // sessions: only the good card opens one
    int acks;           // EV_IDENTITY_CARD_ACK of the current connection
    uint64_t t_ack;     // when the ACK of the current connection arrived (monotonic, ms)

    int sent;           // as a transport: frames the gate sent
    int drops;          // as a transport: EV_DROP of the gate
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

    priv->gobj_input_side = gobj_find_service("__input_side__", TRUE);
    gobj_subscribe_event(priv->gobj_input_side, NULL, 0, gobj);
    gobj_start_tree(priv->gobj_input_side);

    priv->cli_gate = gobj_find_service("cli_raw", TRUE);
    gobj_subscribe_event(priv->cli_gate, NULL, 0, gobj);
    gobj_start_tree(priv->cli_gate);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  A card with the routing a C_IEVENT_CLI puts on its own, and this jwt
 *  (NULL: none). The authentication of the test refuses `tester-refused`.
 ***************************************************************************/
PRIVATE json_t *card_kw(hgobj gobj, const char *jwt)
{
    const char *role = gobj_yuno_role();
    json_t *kw = json_object();
    if(jwt) {
        json_object_set_new(kw, "jwt", json_string(jwt));
    }
    msg_iev_push_stack(gobj, kw, IEVENT_STACK_ID,
        json_pack("{s:s, s:s, s:s, s:s, s:s, s:s, s:s, s:s}",
            "dst_yuno", "",
            "dst_role", role,
            "dst_service", "tester",
            "src_yuno", gobj_yuno_name(),
            "src_role", role,
            "src_service", "cli",
            "user", "",
            "host", ""
        )
    );
    msg_iev_set_msg_type(gobj, kw, "__identity__");
    return kw;
}

/***************************************************************************
 *  The client writes a card
 ***************************************************************************/
PRIVATE int send_card(hgobj gobj, const char *jwt)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = iev_create_to_gbuffer(gobj, EV_IDENTITY_CARD, card_kw(gobj, jwt));
    if(!gbuf) {
        // Error already logged
        return -1;
    }
    return gobj_send_event(
        priv->cli_gate,
        EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *  A frame the transport of the gate built by hand received
 ***************************************************************************/
PRIVATE int send_frame_to_gate(hgobj gate, hgobj transport, json_t *kw)
{
    gbuffer_t *gbuf = iev_create_to_gbuffer(transport, EV_IDENTITY_CARD, kw);
    if(!gbuf) {
        // Error already logged
        return -1;
    }
    return gobj_send_event(
        gate,
        EV_ON_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        transport
    );
}

/***************************************************************************
 *  The card refused without asking the authentication: the cookie of an
 *  Origin that is not allowed. A second card is not authenticated.
 ***************************************************************************/
PRIVATE void check_cookie_gate(hgobj gobj)
{
    hgobj gate = gobj_create(
        "cookie-gate",
        C_IEVENT_SRV,
        json_pack("{s:i}", "timeout_idgot", TEST_TIMEOUT_IDGOT),
        gobj
    );
    hgobj transport = gobj_create(
        "cookie-gate",
        C_TEST_REFUSED_CARD,
        json_pack("{s:b, s:s, s:s}",
            "is_transport", 1,
            "peername", "203.0.113.7:20001",
            "sockname", "203.0.113.1:443"
        ),
        gate
    );
    PRIVATE_DATA *transport_priv = gobj_priv_data(transport);
    gobj_set_bottom_gobj(gate, transport);
    gobj_start_tree(gate);

    gobj_send_event(
        gate,
        EV_ON_OPEN,
        json_pack("{s:s, s:s, s:s}",
            "http_cookie", "access_token=tester-jwt-credential",
            "http_origin", "https://evil.example.com",
            "http_host", "node.example.com"
        ),
        transport
    );

    int authentications = test_authentications;
    int ret = send_frame_to_gate(gate, transport, card_kw(gobj, NULL));
    check(gobj, "cookie: the card with no jwt is answered, the channel kept", ret == 0);
    check(gobj, "cookie: its negative ACK was sent", transport_priv->sent == 1);
    check(gobj, "cookie: the authentication was not asked",
        test_authentications == authentications);

    ret = send_frame_to_gate(gate, transport, card_kw(gobj, "tester-jwt-credential"));
    check(gobj, "cookie: a second card, with a good jwt, is refused", ret < 0);
    check(gobj, "cookie: the second card was not authenticated",
        test_authentications == authentications);
    check(gobj, "cookie: the second card opened no session",
        !gobj_read_bool_attr(gate, "authenticated"));
    check(gobj, "cookie: the second card got no ACK", transport_priv->sent == 1);
    check(gobj, "cookie: the channel was dropped", transport_priv->drops == 1);

    gobj_send_event(gate, EV_ON_CLOSE, json_object(), transport);
    gobj_stop_tree(gate);
    gobj_destroy(gate);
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
        test_refused_card_failed++;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The client connected: the cards of its connection. The gate: a session
 *  opened.
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->cli_gate) {
        if(priv->conn >= CONN_GOOD_CARD) {
            // the test is over: the client connects again while the yuno dies
            KW_DECREF(kw)
            return 0;
        }
        priv->conn = priv->client_opens++;
        priv->acks = 0;
        priv->t_ack = 0;

        switch(priv->conn) {
            case CONN_SECOND_CARD:
                check_cookie_gate(gobj);
                send_card(gobj, "tester-refused");
                break;
            case CONN_BURST:
                for(int i=0; i<BURST_CARDS; i++) {
                    send_card(gobj, "tester-refused");
                }
                break;
            case CONN_ONE_CARD:
                send_card(gobj, "tester-refused");
                break;
            default:
                send_card(gobj, "tester-jwt-credential");
                break;
        }
    } else {
        priv->server_opens++;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The gate closed the client
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->cli_gate) {
        priv->client_closes++;
        uint64_t elapsed = priv->t_ack? time_in_milliseconds_monotonic() - priv->t_ack : 0;

        switch(priv->conn) {
            case CONN_SECOND_CARD:
                check(gobj, "second card: ONE ACK, the first card's", priv->acks == 1);
                check(gobj, "second card: the authentication was asked for the first card only",
                    test_authentications == 1);
                check(gobj, "second card: the channel was closed at once, not at timeout_idgot",
                    elapsed < TEST_TIMEOUT_IDGOT/2);
                check(gobj, "second card: no session", priv->server_opens == 0);
                break;
            case CONN_BURST:
                check(gobj, "burst: one ACK at most", priv->acks <= 1);
                check(gobj, "burst: the authentication was asked for ONE card",
                    test_authentications == 2);
                check(gobj, "burst: no session", priv->server_opens == 0);
                break;
            case CONN_ONE_CARD:
                check(gobj, "one card: its ACK", priv->acks == 1);
                check(gobj, "one card: the authentication was asked for it",
                    test_authentications == 3);
                check(gobj, "one card: the channel was closed at timeout_idgot",
                    elapsed >= TEST_TIMEOUT_IDGOT - 100);
                break;
            default:
                break;
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  An answer of the gate to the client: an EV_IDENTITY_CARD_ACK
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    gobj_event_t iev_event = 0;
    json_t *iev_kw = 0;
    if(gbuf) {
        gbuffer_incref(gbuf);
        iev_kw = iev_create_from_gbuffer(gobj, &iev_event, gbuf, 0);
    }
    check(gobj, "the answer is EV_IDENTITY_CARD_ACK", iev_event == EV_IDENTITY_CARD_ACK);
    priv->acks++;
    json_int_t result = kw_get_int(gobj, iev_kw, "result", 0, 0);

    switch(priv->conn) {
        case CONN_SECOND_CARD:
            if(priv->acks == 1) {
                check(gobj, "second card: the ACK of the refused card is negative", result < 0);
                priv->t_ack = time_in_milliseconds_monotonic();
                send_card(gobj, "tester-jwt-credential");
            } else {
                /*
                 *  The gate took a second card: nothing closes this
                 *  channel now, the test ends here
                 */
                check(gobj, "second card: the card after the refused one is not answered", FALSE);
                check(gobj, "second card: the card after the refused one opens no session",
                    result < 0);
                set_yuno_must_die();
            }
            break;
        case CONN_BURST:
            check(gobj, "burst: the ACK is negative", result < 0);
            break;
        case CONN_ONE_CARD:
            check(gobj, "one card: the ACK is negative", result < 0);
            priv->t_ack = time_in_milliseconds_monotonic();
            break;
        default:
            check(gobj, "good card: the ACK is positive", result == 0);
            check(gobj, "good card: the authentication was asked for it",
                test_authentications == 4);
            check(gobj, "good card: each connection before was closed",
                priv->client_closes == CONN_GOOD_CARD);
            check(gobj, "good card: the only session", priv->server_opens == 1);
            set_yuno_must_die();
            break;
    }

    KW_DECREF(iev_kw)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  As a transport: a frame of the gate built by hand
 ***************************************************************************/
PRIVATE int ac_send_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->sent++;

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  As a transport: the gate built by hand drops its channel
 ***************************************************************************/
PRIVATE int ac_drop(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->drops++;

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
GOBJ_DEFINE_GCLASS(C_TEST_REFUSED_CARD);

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
        {EV_ON_MESSAGE,             ac_on_message,              0},
        {EV_SEND_MESSAGE,           ac_send_message,            0},
        {EV_DROP,                   ac_drop,                    0},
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
        {EV_ON_MESSAGE,             0},
        {EV_SEND_MESSAGE,           0},
        {EV_DROP,                   0},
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
PUBLIC int register_c_test_refused_card(void)
{
    return create_gclass(C_TEST_REFUSED_CARD);
}
