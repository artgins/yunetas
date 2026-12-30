/****************************************************************************
 *          C_TEST_TCPS_START_FAILS.C
 *
 *          A read of a C_TCP that does not start, over TLS.
 *
 *          The twin of c_test_tcp_start_fails.c (see it for what a start
 *          that fails is, and how the test makes it fail). With TLS a
 *          connection has more reads: the one of its start comes before the
 *          handshake, and the handshake starts it again after each of its
 *          flights. Only when the handshake ends is the host told of the
 *          connection.
 *
 *          A TLS C_TCP_S of the new method on 127.0.0.1:24333 with ONE
 *          channel (C_CHANNEL -> C_PROT_TCP4H -> C_TCP, its clisrv), and a
 *          TLS C_TCP client, a child of this gclass, that connects again
 *          100 ms after its connection ends. The cases, one after another:
 *
 *              1. The read of the clisrv does not start at a connection
 *              2. The read of the clisrv does not start again inside the
 *                 handshake (after the ClientHello)
 *              3. and 4. The same two of the client
 *              5. In session, the read of the clisrv does not start again
 *                 after a message
 *              6. In session, the read of the clisrv does not start when
 *                 its host resumes the reading it paused (`rx_paused`)
 *
 *          In each one: ONE error ("Cannot start the read: the connection
 *          is dropped"), the connection ends for the two sides, and the
 *          client connects again: a session with its handshake done. No
 *          EV_ON_OPEN nor EV_CONNECTED without its EV_ON_CLOSE or its
 *          EV_DISCONNECTED. Whether an end that had its handshake done
 *          knew of the connection (2 to 4) depends on the TLS version and
 *          on what was written before the drop: it is not checked. In 1 the
 *          client gets nothing of the handshake: no EV_CONNECTED.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>

#include "c_test_tcp_start_fails.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define POLL_MSEC           20
#define STEP_DEADLINE_MSEC  5000

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef enum {
    AT_A_CONNECTION,    // the client starts, and connects
    IN_SESSION,         // the client sends a message
    AT_A_RESUME,        // the same with the reading paused, and resumed
} when_t;

typedef struct {
    const char *name;
    when_t when;
    BOOL client;        // the read that fails is of the client, or of the clisrv
    int nth;            // which start of a read, counted from the moment it is armed
} case_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
int __real_yev_start_event(yev_event_h yev_event);
int __wrap_yev_start_event(yev_event_h yev_event);

PRIVATE void start_case(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int tcp_start_fails_reached_end = 0;

PRIVATE hgobj gobj_to_fail = NULL;      // a start of a read of this C_TCP fails
PRIVATE int starts_to_fail = 0;         // when it gets to 0
PRIVATE int failed_starts = 0;

PRIVATE const case_t cases[] = {
    {"1. clisrv, at its connection",    AT_A_CONNECTION,    FALSE,  1},
    {"2. clisrv, in its handshake",     AT_A_CONNECTION,    FALSE,  2},
    {"3. client, at its connection",    AT_A_CONNECTION,    TRUE,   1},
    {"4. client, in its handshake",     AT_A_CONNECTION,    TRUE,   2},
    {"5. clisrv, after a message",      IN_SESSION,         FALSE,  1},
    {"6. clisrv, at the resume",        AT_A_RESUME,        FALSE,  1},
};

PRIVATE const sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag------------default---------description---------- */
SDATA (DTP_POINTER,     "user_data",        0,              0,              "user data"),
SDATA (DTP_POINTER,     "subscriber",       0,              0,              "subscriber of output-events"),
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
    hgobj clisrv;
    hgobj client;
    int idx;        // the case
    int step;       // of the case
    uint64_t deadline;
    int opens;      // EV_ON_OPEN and EV_ON_CLOSE of the gate
    int closes;
    int connected;  // EV_CONNECTED, EV_DISCONNECTED and EV_STOPPED of the client
    int disconnected;
    int stopped;
    int connected_before;       // at the start of the case
    json_int_t rx_msgs_before;
} PRIVATE_DATA;

PRIVATE hgclass __gclass__ = 0;





                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    priv->client = gobj_create(
        "client",
        C_TCP,
        json_pack("{s:s, s:i, s:{s:s, s:s, s:s}}",
            "url", "tcps://127.0.0.1:" STR(SERVER_PORT),
            "timeout_between_connections", 100,
            "crypto",
                "library", TEST_TLS_LIBRARY,
                "ssl_trusted_certificate", "/yuneta/agent/certs/localhost.crt",
                "ssl_server_name", "localhost"
        ),
        gobj
    );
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
    if(gobj_is_running(priv->client)) {
        gobj_stop(priv->client);    // only when a step did not end in its time
    }
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj gate = gobj_find_service("__side__", TRUE);
    gobj_subscribe_event(gate, NULL, 0, gobj);
    gobj_start_tree(gate);

    hgobj channel = gobj_find_child(gate, json_pack("{s:s}", "__gclass_name__", C_CHANNEL));
    priv->clisrv = channel? gobj_last_bottom_gobj(channel) : NULL;
    if(!priv->clisrv || gobj_gclass_name(priv->clisrv) != C_TCP) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: no clisrv",
            NULL
        );
        tcp_start_fails_reached_end = 1;
        set_yuno_must_die();
        return 0;
    }

    start_case(gobj);
    set_timeout(priv->timer, POLL_MSEC);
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
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  yev_start_event(), with a start of a read of the asked C_TCP answering
 *  -1: not submitted, and nothing said
 ***************************************************************************/
int __wrap_yev_start_event(yev_event_h yev_event)
{
    if(starts_to_fail > 0 && yev_event &&
            yev_get_type(yev_event) == YEV_READ_TYPE && yev_get_gobj(yev_event) == gobj_to_fail) {
        starts_to_fail--;
        if(starts_to_fail == 0) {
            failed_starts++;
            return -1;
        }
    }
    return __real_yev_start_event(yev_event);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_error(hgobj gobj, const char *msg)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", msg,
        "case",         "%s", priv->idx < ARRAY_SIZE(cases)? cases[priv->idx].name : "",
        "step",         "%d", priv->step,
        "failed_starts","%d", failed_starts,
        "opens",        "%d", priv->opens,
        "closes",       "%d", priv->closes,
        "connected",    "%d", priv->connected,
        "disconnected", "%d", priv->disconnected,
        "stopped",      "%d", priv->stopped,
        NULL
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void fail_the_read(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_to_fail = cases[priv->idx].client? priv->client : priv->clisrv;
    starts_to_fail = cases[priv->idx].nth;
}

/***************************************************************************
 *  A session: the two ends know of the connection
 ***************************************************************************/
PRIVATE BOOL in_session(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return priv->opens == priv->closes + 1 && priv->connected == priv->disconnected + 1;
}

/***************************************************************************
 *  Two bytes: not a whole header of C_PROT_TCP4H, which waits for more
 ***************************************************************************/
PRIVATE void send_to_clisrv(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = gbuffer_create(2, 2);
    gbuffer_append(gbuf, "\0\0", 2);
    gobj_send_event(
        priv->client,
        EV_TX_DATA,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void start_case(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step = 0;
    priv->deadline = start_msectimer(STEP_DEADLINE_MSEC);
    priv->connected_before = priv->connected;
    if(cases[priv->idx].when == AT_A_CONNECTION) {
        fail_the_read(gobj);
    }
    gobj_start(priv->client);
}

/***************************************************************************
 *  The steps of a case, each one when what it waits for is there
 ***************************************************************************/
PRIVATE void next_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const case_t *c = &cases[priv->idx];

    switch(priv->step) {
        case 0:     // in session, to make its read fail there
            if(c->when == AT_A_CONNECTION) {
                priv->step = 2;
            } else if(in_session(gobj)) {
                priv->rx_msgs_before = gobj_read_integer_attr(priv->clisrv, "rxMsgs");
                if(c->when == AT_A_RESUME) {
                    gobj_write_bool_attr(priv->clisrv, "rx_paused", TRUE);
                } else {
                    fail_the_read(gobj);
                }
                send_to_clisrv(gobj);
                priv->step = c->when == AT_A_RESUME? 1 : 2;
            }
            break;

        case 1:     // read, and held
            if(gobj_read_integer_attr(priv->clisrv, "rxMsgs") > priv->rx_msgs_before) {
                fail_the_read(gobj);
                gobj_write_bool_attr(priv->clisrv, "rx_paused", FALSE);
                priv->step = 2;
            }
            break;

        case 2:     // it failed, and the client is in session again
            if(failed_starts == priv->idx + 1 && in_session(gobj) &&
                    (c->when == AT_A_CONNECTION || priv->connected == priv->connected_before + 2)) {
                if(priv->idx == 0 && priv->connected != 1) {
                    test_error(gobj, "TEST: EV_CONNECTED of a connection with no handshake");
                }
                gobj_stop(priv->client);
                priv->step = 3;
            }
            break;

        case 3:     // the end of the session
            if(priv->stopped == priv->idx + 1 && priv->opens == priv->closes) {
                if(priv->connected != priv->disconnected) {
                    test_error(gobj, "TEST: EV_CONNECTED without its EV_DISCONNECTED");
                }
                priv->idx++;
                if(priv->idx < ARRAY_SIZE(cases)) {
                    start_case(gobj);
                }
            }
            break;

        default:
            break;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(test_msectimer(priv->deadline)) {
        test_error(gobj, "TEST: a step did not end in its time");
        tcp_start_fails_reached_end = 1;
        set_yuno_must_die();
        KW_DECREF(kw)
        return 0;
    }

    next_step(gobj);

    if(priv->idx >= ARRAY_SIZE(cases)) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: every start that failed was taken care of",
            NULL
        );
        tcp_start_fails_reached_end = 1;
        set_yuno_must_die();
        KW_DECREF(kw)
        return 0;
    }

    set_timeout(priv->timer, POLL_MSEC);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What the gate publishes
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->opens++;

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->closes++;

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What the client publishes
 ***************************************************************************/
PRIVATE int ac_client(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(event == EV_CONNECTED) {
        priv->connected++;
    } else if(event == EV_DISCONNECTED) {
        priv->disconnected++;
    } else if(event == EV_STOPPED) {
        priv->stopped++;
    }

    KW_DECREF(kw)
    return 0;
}




                    /***************************
                     *          FSM
                     ***************************/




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
GOBJ_DEFINE_GCLASS(C_TEST_TCP_START_FAILS);

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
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

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,                ac_timeout,                 0},
        {EV_ON_OPEN,                ac_on_open,                 0},
        {EV_ON_CLOSE,               ac_on_close,                0},
        {EV_CONNECTED,              ac_client,                  0},
        {EV_DISCONNECTED,           ac_client,                  0},
        {EV_STOPPED,                ac_client,                  0},
        {EV_RX_DATA,                ac_client,                  0},
        {EV_TX_READY,               ac_client,                  0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_CONNECTED,              0},
        {EV_DISCONNECTED,           0},
        {EV_STOPPED,                0},
        {EV_RX_DATA,                0},
        {EV_TX_READY,               0},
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
PUBLIC int register_c_test_tcp_start_fails(void)
{
    return create_gclass(C_TEST_TCP_START_FAILS);
}
