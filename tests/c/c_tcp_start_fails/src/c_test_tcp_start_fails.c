/****************************************************************************
 *          C_TEST_TCP_START_FAILS.C
 *
 *          A read or an accept of a C_TCP that does not start.
 *
 *          yev_start_event() answers -1 when the event was not submitted
 *          (no memory to keep its submission, no buffer to read into), with
 *          its own ERROR. A read believed started that is not never
 *          completes: nothing more comes from the peer, not even the end of
 *          the connection. An accept believed started that is not never
 *          takes a connection. C_TCP checked the -1 of a write and of a
 *          connect only. Up to 7.33.0 the others were ignored: the
 *          connection stayed up and deaf, and the channel of the clisrv
 *          never accepted again.
 *
 *          The test makes the next start of one type of event of a C_TCP
 *          fail (yev_start_event() is wrapped at link time,
 *          -Wl,--wrap=yev_start_event; the wrap answers -1 and says
 *          nothing, so every ERROR of the run is C_TCP's or its server's).
 *
 *          A C_TCP_S of the new method on 127.0.0.1:24331 with ONE channel
 *          (C_CHANNEL -> C_PROT_TCP4H -> C_TCP, its clisrv), and raw
 *          sockets of the test as peers. Each step waits for what it
 *          checks, at most STEP_DEADLINE_MSEC:
 *
 *              1. The accept of the clisrv does not start at its start:
 *                 the server says it (ONE error, errno 12) and starts it
 *                 again 1 s later; the peer that waited in the backlog is
 *                 accepted (ONE info, EV_ON_OPEN)
 *              2. The read does not start at a connection: ONE error, the
 *                 peer reads the end of the connection, no EV_ON_OPEN was
 *                 published for it, and the clisrv accepts again
 *              3. The read does not start again after a read (the peer
 *                 sent 2 bytes): ONE error, EV_ON_CLOSE, the peer reads
 *                 the end of the connection
 *              4. The accept does not start at the end of a connection:
 *                 the server says it and starts it again, as in 1
 *              5. The read does not start when the host resumes the
 *                 reading it paused (`rx_paused`): as in 3
 *              6. A C_TCP client, a child of this gclass, connects to the
 *                 server and its read does not start: ONE error, no
 *                 EV_CONNECTED (the clisrv took the connection and sees it
 *                 end), and the client connects again at its time
 *                 (`timeout_between_connections`, 100 ms): EV_CONNECTED.
 *                 Stopped, it publishes EV_DISCONNECTED and EV_STOPPED
 *
 *          With LEGACY_METHOD (test_c_tcp_start_fails_legacy, port 24332)
 *          the server has a `child_tree_filter`: it accepts by itself and
 *          starts the C_TCP of a free channel at each connection, which
 *          connects in its mt_start and stops itself at the end of the
 *          connection. A clisrv has no accept there: the steps 1 and 4
 *          only connect the peer the next step needs, and a read that does
 *          not start at a connection (2) ends the clisrv inside its own
 *          start.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include "c_test_tcp_start_fails.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define PEERS               5
#define POLL_MSEC           20
#define STEP_DEADLINE_MSEC  5000

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
int __real_yev_start_event(yev_event_h yev_event);
int __wrap_yev_start_event(yev_event_h yev_event);

PRIVATE void fail_next_start(yev_type_t type, hgobj gobj);
PRIVATE void test_error(hgobj gobj, const char *msg, int got, int expected);
PRIVATE void connect_peer(hgobj gobj, int idx);
PRIVATE void close_peer(hgobj gobj, int idx);
PRIVATE void send_to_clisrv(hgobj gobj, int idx);
PRIVATE BOOL peer_was_closed(hgobj gobj, int idx);
PRIVATE int connxs(hgobj gobj);
PRIVATE void check_counts(hgobj gobj, const char *when, int failed, int opens, int closes);
PRIVATE void next_step(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int tcp_start_fails_reached_end = 0;

PRIVATE yev_type_t type_to_fail = 0;    // the next start of an event of this type, of a C_TCP, fails
PRIVATE hgobj gobj_to_fail = NULL;      // of this C_TCP only, when set
PRIVATE int failed_starts = 0;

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
    hgobj server_port;
    hgobj clisrv;
    int step;
    int substep;
    uint64_t deadline;
    int fd_peer[PEERS];
    int opens;      // EV_ON_OPEN of the gate
    int closes;     // EV_ON_CLOSE of the gate
    hgobj client;
    int client_connected;       // EV_CONNECTED of the client
    int client_disconnected;    // EV_DISCONNECTED of the client
    int client_stopped;         // EV_STOPPED of the client
    int not_failed;             // starts that the legacy method does not have, and
    int not_opened;             // the connections that came with them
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
    for(int i=0; i<PEERS; i++) {
        priv->fd_peer[i] = -1;
    }
    priv->client = gobj_create(
        "client",
        C_TCP,
        json_pack("{s:s, s:i}",
            "url", "tcp://127.0.0.1:" STR(SERVER_PORT),
            "timeout_between_connections", 100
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
    for(int i=0; i<PEERS; i++) {
        close_peer(gobj, i);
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

#ifdef LEGACY_METHOD
    gobj_start_tree(gate);
#else
    /*
     *  1. The accept of the clisrv does not start at its start
     */
    fail_next_start(YEV_ACCEPT_TYPE, NULL);
    gobj_start_tree(gate);
#endif

    priv->server_port = gobj_find_child(gate, json_pack("{s:s}", "__gclass_name__", C_TCP_S));
    hgobj channel = gobj_find_child(gate, json_pack("{s:s}", "__gclass_name__", C_CHANNEL));
    priv->clisrv = channel? gobj_last_bottom_gobj(channel) : NULL;
    if(!priv->server_port || !priv->clisrv || gobj_gclass_name(priv->clisrv) != C_TCP) {
        test_error(gobj, "TEST: no server or no clisrv", 0, 1);
        tcp_start_fails_reached_end = 1;
        set_yuno_must_die();
        return 0;
    }

#ifdef LEGACY_METHOD
    /*
     *  No accept of a clisrv: at 2, with what 1 would have counted
     */
    priv->not_failed = 1;
    priv->not_opened = 1;
    priv->step = 2;
    fail_next_start(YEV_READ_TYPE, priv->clisrv);
    connect_peer(gobj, 1);
#else
    connect_peer(gobj, 0);
    priv->step = 1;
#endif
    priv->deadline = start_msectimer(STEP_DEADLINE_MSEC);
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
 *  yev_start_event(), with the next start of an event of the asked type
 *  of a C_TCP answering -1: not submitted, and nothing said
 ***************************************************************************/
int __wrap_yev_start_event(yev_event_h yev_event)
{
    if(type_to_fail && yev_event && yev_get_type(yev_event) == type_to_fail) {
        hgobj gobj = yev_get_gobj(yev_event);
        if(gobj && gobj_gclass_name(gobj) == C_TCP && (!gobj_to_fail || gobj == gobj_to_fail)) {
            type_to_fail = 0;
            gobj_to_fail = NULL;
            failed_starts++;
            return -1;
        }
    }
    return __real_yev_start_event(yev_event);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void fail_next_start(yev_type_t type, hgobj gobj)
{
    type_to_fail = type;
    gobj_to_fail = gobj;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_error(hgobj gobj, const char *msg, int got, int expected)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", msg,
        "step",         "%d", priv->step,
        "substep",      "%d", priv->substep,
        "got",          "%d", got,
        "expected",     "%d", expected,
        NULL
    );
}

/***************************************************************************
 *  A raw socket connected to the server. The kernel ends the handshake by
 *  itself: with no accept it waits in the backlog.
 ***************************************************************************/
PRIVATE void connect_peer(hgobj gobj, int idx)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->fd_peer[idx] = socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC, 0);
    if(priv->fd_peer[idx] < 0) {
        test_error(gobj, "TEST: cannot make the socket of a peer", errno, 0);
        return;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)SERVER_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if(connect(priv->fd_peer[idx], (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        test_error(gobj, "TEST: cannot connect to the server", errno, 0);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void close_peer(hgobj gobj, int idx)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->fd_peer[idx] >= 0) {
        close(priv->fd_peer[idx]);
        priv->fd_peer[idx] = -1;
    }
}

/***************************************************************************
 *  Two bytes: not a whole header of C_PROT_TCP4H, which waits for more
 ***************************************************************************/
PRIVATE void send_to_clisrv(hgobj gobj, int idx)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(send(priv->fd_peer[idx], "\0\0", 2, MSG_NOSIGNAL) != 2) {
        test_error(gobj, "TEST: cannot send to the clisrv", errno, 0);
    }
}

/***************************************************************************
 *  The peer reads the end of its connection
 ***************************************************************************/
PRIVATE BOOL peer_was_closed(hgobj gobj, int idx)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char bf[16];

    ssize_t n = recv(priv->fd_peer[idx], bf, sizeof(bf), MSG_DONTWAIT);
    if(n == 0) {
        return TRUE;
    }
    if(n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        return TRUE;    // a reset is an end too
    }
    return FALSE;
}

/***************************************************************************
 *  The connections the server holds
 ***************************************************************************/
PRIVATE int connxs(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return (int)gobj_read_integer_attr(priv->server_port, "connxs");
}

/***************************************************************************
 *  The starts the test made fail, and what the gate published
 ***************************************************************************/
PRIVATE void check_counts(hgobj gobj, const char *when, int failed, int opens, int closes)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    failed -= priv->not_failed;
    opens -= priv->not_opened;
    closes -= priv->not_opened;

    if(failed_starts != failed || priv->opens != opens || priv->closes != closes) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: wrong counts",
            "when",         "%s", when,
            "failed_starts","%d", failed_starts,
            "expected_failed", "%d", failed,
            "opens",        "%d", priv->opens,
            "expected_opens", "%d", opens,
            "closes",       "%d", priv->closes,
            "expected_closes", "%d", closes,
            NULL
        );
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void next_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step++;
    priv->substep = 0;
    priv->deadline = start_msectimer(STEP_DEADLINE_MSEC);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The steps: each one waits for what it checks
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(test_msectimer(priv->deadline)) {
        test_error(gobj, "TEST: a step did not end in its time", connxs(gobj), -1);
        check_counts(gobj, "at the deadline", -1, -1, -1);
        tcp_start_fails_reached_end = 1;
        set_yuno_must_die();
        KW_DECREF(kw)
        return 0;
    }

    switch(priv->step) {
        case 1:
            /*
             *  The accept that did not start at the start is started
             *  again by the server, and takes the peer
             */
            if(priv->substep == 0 && connxs(gobj) == 1) {
                check_counts(gobj, "1. accepted at the retry", 1, 1, 0);
                close_peer(gobj, 0);
                priv->substep = 1;
            } else if(priv->substep == 1 && connxs(gobj) == 0) {
                check_counts(gobj, "1. the peer left", 1, 1, 1);
                next_step(gobj);
                /*
                 *  2. The read does not start at a connection
                 */
                fail_next_start(YEV_READ_TYPE, priv->clisrv);
                connect_peer(gobj, 1);
            }
            break;

        case 2:
            if(peer_was_closed(gobj, 1)) {
                check_counts(gobj, "2. dropped at its connection", 2, 1, 1);
                if(connxs(gobj) != 0) {
                    test_error(gobj, "TEST: 2. wrong connxs", connxs(gobj), 0);
                }
                close_peer(gobj, 1);
                next_step(gobj);
                /*
                 *  3. The read does not start again after a read
                 */
                connect_peer(gobj, 2);
            }
            break;

        case 3:
            if(priv->substep == 0 && connxs(gobj) == 1) {
                check_counts(gobj, "3. accepted", 2, 2, 1);
                fail_next_start(YEV_READ_TYPE, priv->clisrv);
                send_to_clisrv(gobj, 2);
                priv->substep = 1;
            } else if(priv->substep == 1 && peer_was_closed(gobj, 2)) {
                check_counts(gobj, "3. dropped after a read", 3, 2, 2);
                if(strcmp(gobj_read_str_attr(priv->clisrv, "disconnect_cause"),
                        "Cannot start the read") != 0) {
                    test_error(gobj, "TEST: 3. wrong disconnect_cause", 0, 1);
                }
                close_peer(gobj, 2);
                next_step(gobj);
                /*
                 *  4. The accept does not start at the end of a connection
                 */
                connect_peer(gobj, 3);
            }
            break;

        case 4:
#ifdef LEGACY_METHOD
            /*
             *  No accept of a clisrv: the peer of 5 connects, with what 4
             *  would have counted
             */
            if(priv->substep == 0 && connxs(gobj) == 1) {
                check_counts(gobj, "4. accepted", 3, 3, 2);
                priv->not_failed++;
                priv->not_opened++;
                priv->fd_peer[4] = priv->fd_peer[3];
                priv->fd_peer[3] = -1;
                next_step(gobj);
                gobj_write_bool_attr(priv->clisrv, "rx_paused", TRUE);
                send_to_clisrv(gobj, 4);
            }
            break;
#endif
            if(priv->substep == 0 && connxs(gobj) == 1) {
                check_counts(gobj, "4. accepted", 3, 3, 2);
                fail_next_start(YEV_ACCEPT_TYPE, priv->clisrv);
                close_peer(gobj, 3);
                priv->substep = 1;
            } else if(priv->substep == 1 && connxs(gobj) == 0 && failed_starts == 4) {
                check_counts(gobj, "4. the peer left", 4, 3, 3);
                if(gobj_read_bool_attr(priv->server_port, "listening")) {
                    test_error(gobj, "TEST: 4. the server says it is listening", 1, 0);
                }
                connect_peer(gobj, 4);
                priv->substep = 2;
            } else if(priv->substep == 2 && connxs(gobj) == 1) {
                check_counts(gobj, "4. accepted at the retry", 4, 4, 3);
                next_step(gobj);
                /*
                 *  5. The read does not start when the host resumes it
                 */
                gobj_write_bool_attr(priv->clisrv, "rx_paused", TRUE);
                send_to_clisrv(gobj, 4);
            }
            break;

        case 5:
            if(priv->substep == 0 && gobj_read_integer_attr(priv->clisrv, "rxBytes") == 2) {
                check_counts(gobj, "5. read, and held", 4, 4, 3);
                fail_next_start(YEV_READ_TYPE, priv->clisrv);
                gobj_write_bool_attr(priv->clisrv, "rx_paused", FALSE);
                priv->substep = 1;
            } else if(priv->substep == 1 && peer_was_closed(gobj, 4)) {
                check_counts(gobj, "5. dropped at the resume", 5, 4, 4);
                if(connxs(gobj) != 0) {
                    test_error(gobj, "TEST: 5. wrong connxs", connxs(gobj), 0);
                }
                close_peer(gobj, 4);
                next_step(gobj);
                /*
                 *  6. The read of a client does not start at its connection
                 */
                fail_next_start(YEV_READ_TYPE, priv->client);
                gobj_start(priv->client);
            }
            break;

        case 6:
            if(priv->substep == 0 && priv->client_connected == 1 && connxs(gobj) == 1) {
                /*
                 *  Connected at its second try: the clisrv took the first
                 *  one too, and saw it end
                 */
                check_counts(gobj, "6. the client connected again", 6, 6, 5);
                if(priv->client_disconnected != 0) {
                    test_error(gobj, "TEST: 6. EV_DISCONNECTED of a connection nobody was told of",
                        priv->client_disconnected, 0);
                }
                gobj_stop(priv->client);
                priv->substep = 1;
            } else if(priv->substep == 1 && priv->client_stopped == 1 && connxs(gobj) == 0) {
                check_counts(gobj, "6. the client stopped", 6, 6, 6);
                if(priv->client_connected != 1 || priv->client_disconnected != 1) {
                    test_error(gobj, "TEST: 6. wrong events of the client",
                        priv->client_connected*10 + priv->client_disconnected, 11);
                }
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
            break;

        default:
            break;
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
        priv->client_connected++;
    } else if(event == EV_DISCONNECTED) {
        priv->client_disconnected++;
    } else if(event == EV_STOPPED) {
        priv->client_stopped++;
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
