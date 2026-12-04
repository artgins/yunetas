/***********************************************************************
 *          C_TEST_CLISRV_ACCEPT_FAILS.C
 *
 *          Driver of test_c_tcp_clisrv_accept_fails.
 *
 *          A C_TCP_S of the new method (no child_tree_filter): each
 *          channel's C_TCP, its clisrv, holds an accept of its own on the
 *          socket of the server. An accept that fails with EMFILE is
 *          told to the server, which goes on as it does with its own
 *          (test_c_tcp_s_accept_fails): ONE error whatever the number of
 *          clisrvs that failed, the accepts started again from 1 s, the
 *          wait doubling, and ONE info at the first connection a clisrv
 *          takes after a retry. Up to
 *          7.33.0 the clisrv was left in ST_DISCONNECTED with its accept
 *          stopped, nothing said and nothing tried: the channel never
 *          accepted again, and each connection that came while no file
 *          was free took one more channel from the server.
 *
 *          Four channels, and three failures:
 *          1. Two peers connect with no file free: the accepts of two
 *             clisrvs fail, one for each connection (each connection
 *             wakes ONE of the accepts that wait). Both are accepted
 *             when the files are free.
 *          2. A third peer fails the accept of a third clisrv. The
 *             files are released and the first peer closes: its clisrv
 *             starts its accept by itself and takes the third peer from
 *             the backlog, before the retry of the server. The accept
 *             started again by the retry then waits BEHIND the accept
 *             of the fourth clisrv, which never failed and takes the
 *             next peer: that connection is the recovery. (Told only by
 *             the clisrv that failed, the server would read not
 *             listening until a connection reached that one.)
 *          3. A fifth peer fails the accept of the only clisrv that
 *             waits: said again, and the server is stopped while that
 *             accept waits for its retry: nothing said, nothing left
 *             behind (the memory check of main()).
 *
 *          How the accepts are made to fail: as in
 *          test_c_tcp_s_accept_fails (the limit of open files set by
 *          main(), /dev/null opened until no number is left, the peers
 *          raw sockets made BEFORE).
 *
 *          An accept that waits takes nothing from the backlog by
 *          itself: the kernel wakes it only when a connection arrives.
 *          An accept that is started takes what the backlog holds.
 *
 *          The times (the yuno's tick is 50 ms), from each failure:
 *              0       two accepts fail: ONE ERROR, a retry in 1 s
 *              300     not listening, ST_IDLE, nobody accepted
 *              1000    (server) the two accepts started again fail too,
 *                      in silence: 2 s more
 *              2000    the files are released
 *              2500    still nobody accepted: the wait doubled
 *              3000    (server) the two accepts started again take the
 *                      two peers: ONE INFO
 *              4000    listening, two connections; every file is taken
 *                      again and a third peer connects: the ERROR
 *
 *              0       the third accept fails: ONE ERROR, a retry in 1 s
 *              300     not listening; the files are released and the
 *                      first peer closes: its clisrv takes the third
 *              500     two connections, three accepted, not listening:
 *                      a connection accepted before the retry is not
 *                      the recovery
 *              1000    (server) the accept that failed is started again:
 *                      nobody waits in the backlog
 *              1500    still not listening; a fourth peer connects, and
 *                      the clisrv that never failed takes it: ONE INFO
 *              1800    listening, three connections; every file is
 *                      taken again and a fifth peer connects: the ERROR
 *
 *              300     not listening; the server is stopped
 *          No phase is nearer than 500 ms to a retry of the server, and
 *          the test runs alone (RUN_SERIAL).
 *
 *          The yuno's `timeout_stats` is 0: its periodic stats open files
 *          of /proc, and would say so while none can be opened.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include "c_test_clisrv_accept_fails.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SERVER_PORT 7904
#define PEERS       5

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int take_all_files(hgobj gobj);
PRIVATE void release_files(hgobj gobj);
PRIVATE int connect_peer(int fd, int port);
PRIVATE void test_error(hgobj gobj, const char *msg, int got, int expected);
PRIVATE void make_peer(hgobj gobj, int idx);
PRIVATE void check_server(hgobj gobj, const char *when, BOOL listening, int connxs, int tconnxs);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int clisrv_accept_fails_reached_end = 0;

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
    int phase;
    int fd_peer[PEERS];
    int files[TEST_NOFILE];     // the files that take every number
    int n_files;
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
    release_files(gobj);
    for(int i=0; i<PEERS; i++) {
        if(priv->fd_peer[i] >= 0) {
            close(priv->fd_peer[i]);
            priv->fd_peer[i] = -1;
        }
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
    priv->server_port = gobj_find_child(gate, json_pack("{s:s}", "__gclass_name__", C_TCP_S));
    set_timeout(priv->timer, 200);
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
 *  Open files until no number is left: 0 when the last open failed with
 *  EMFILE
 ***************************************************************************/
PRIVATE int take_all_files(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    while(priv->n_files < TEST_NOFILE) {
        int fd = open("/dev/null", O_RDONLY|O_CLOEXEC);
        if(fd < 0) {
            return (errno == EMFILE)? 0 : -1;   // the test says it
        }
        priv->files[priv->n_files++] = fd;
    }
    return -1;  // the limit of main() is not in force; the test says it
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void release_files(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    while(priv->n_files > 0) {
        close(priv->files[--priv->n_files]);
    }
}

/***************************************************************************
 *  Connect a raw socket to 127.0.0.1:<port>; it sends nothing. The kernel
 *  ends the handshake by itself: it is in the backlog with no accept.
 ***************************************************************************/
PRIVATE int connect_peer(int fd, int port)
{
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return connect(fd, (struct sockaddr *)&addr, sizeof(addr));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_error(hgobj gobj, const char *msg, int got, int expected)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", msg,
        "got",          "%d", got,
        "expected",     "%d", expected,
        NULL
    );
}

/***************************************************************************
 *  A raw socket for a peer, made while there are numbers
 ***************************************************************************/
PRIVATE void make_peer(hgobj gobj, int idx)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->fd_peer[idx] = socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC, 0);
    if(priv->fd_peer[idx] < 0) {
        test_error(gobj, "TEST: cannot make the socket of a peer", errno, 0);
    }
}

/***************************************************************************
 *  The server is ALWAYS in ST_IDLE: a failed accept of a clisrv is not a
 *  stop. `listening` says whether all its clisrvs accept, `connxs` the
 *  peers they hold and `tconnxs` the ones they accepted.
 ***************************************************************************/
PRIVATE void check_server(hgobj gobj, const char *when, BOOL listening, int connxs, int tconnxs)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_in_this_state(priv->server_port, ST_IDLE)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the server left ST_IDLE",
            "when",         "%s", when,
            "state",        "%s", gobj_current_state(priv->server_port),
            NULL
        );
    }
    BOOL is_listening = gobj_read_bool_attr(priv->server_port, "listening");
    if(is_listening != listening) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: wrong 'listening'",
            "when",         "%s", when,
            "got",          "%d", is_listening,
            "expected",     "%d", listening,
            NULL
        );
    }
    int connected = (int)gobj_read_integer_attr(priv->server_port, "connxs");
    if(connected != connxs) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: wrong 'connxs'",
            "when",         "%s", when,
            "got",          "%d", connected,
            "expected",     "%d", connxs,
            NULL
        );
    }
    int accepted = (int)gobj_read_integer_attr(priv->server_port, "tconnxs");
    if(accepted != tconnxs) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: wrong 'tconnxs'",
            "when",         "%s", when,
            "got",          "%d", accepted,
            "expected",     "%d", tconnxs,
            NULL
        );
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The phases
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->phase++;

    switch(priv->phase) {
        case 1:
            check_server(gobj, "at the start", TRUE, 0, 0);
            make_peer(gobj, 0);
            make_peer(gobj, 1);
            if(take_all_files(gobj) < 0) {
                test_error(gobj, "TEST: the open files did not end with EMFILE",
                    priv->n_files, TEST_NOFILE
                );
            }
            /*
             *  Each connection wakes ONE of the accepts that wait: two
             *  clisrvs fail, the others still wait
             */
            if(connect_peer(priv->fd_peer[0], SERVER_PORT) < 0 ||
                    connect_peer(priv->fd_peer[1], SERVER_PORT) < 0) {
                test_error(gobj, "TEST: cannot connect to the server", errno, 0);
            }
            set_timeout(priv->timer, 300);
            break;

        case 2:
            check_server(gobj, "after the failed accepts", FALSE, 0, 0);
            set_timeout(priv->timer, 1700);
            break;

        case 3:
            check_server(gobj, "after the retry that failed", FALSE, 0, 0);
            release_files(gobj);
            set_timeout(priv->timer, 500);
            break;

        case 4:
            check_server(gobj, "files free, before the next retry", FALSE, 0, 0);
            set_timeout(priv->timer, 1500);
            break;

        case 5:
            check_server(gobj, "after the retry that accepts", TRUE, 2, 2);
            make_peer(gobj, 2);
            if(take_all_files(gobj) < 0) {
                test_error(gobj, "TEST: the open files did not end with EMFILE (2)",
                    priv->n_files, TEST_NOFILE
                );
            }
            if(connect_peer(priv->fd_peer[2], SERVER_PORT) < 0) {
                test_error(gobj, "TEST: cannot connect the third peer", errno, 0);
            }
            set_timeout(priv->timer, 300);
            break;

        case 6:
            check_server(gobj, "after the third failed accept", FALSE, 2, 2);
            /*
             *  The files first: the clisrv of the peer that closes
             *  starts its accept by itself, and takes the third peer
             */
            release_files(gobj);
            close(priv->fd_peer[0]);
            priv->fd_peer[0] = -1;
            set_timeout(priv->timer, 200);
            break;

        case 7:
            check_server(gobj, "a peer accepted before the retry", FALSE, 2, 3);
            set_timeout(priv->timer, 1000);
            break;

        case 8:
            check_server(gobj, "after the retry, nobody in the backlog", FALSE, 2, 3);
            /*
             *  Taken by the clisrv whose accept never failed: it waits
             *  before the one started again
             */
            make_peer(gobj, 3);
            if(connect_peer(priv->fd_peer[3], SERVER_PORT) < 0) {
                test_error(gobj, "TEST: cannot connect the fourth peer", errno, 0);
            }
            set_timeout(priv->timer, 300);
            break;

        case 9:
            check_server(gobj, "a peer accepted after the retry", TRUE, 3, 4);
            /*
             *  The three peers stay connected: the clisrv whose accept
             *  failed last is the only one that waits now
             */
            make_peer(gobj, 4);
            if(take_all_files(gobj) < 0) {
                test_error(gobj, "TEST: the open files did not end with EMFILE (3)",
                    priv->n_files, TEST_NOFILE
                );
            }
            if(connect_peer(priv->fd_peer[4], SERVER_PORT) < 0) {
                test_error(gobj, "TEST: cannot connect the fifth peer", errno, 0);
            }
            set_timeout(priv->timer, 300);
            break;

        default:
            check_server(gobj, "after the last failed accept", FALSE, 3, 4);
            release_files(gobj);
            /*
             *  A stop with an accept waiting for its retry: the clisrvs
             *  go with their server, the one that failed at once
             */
            gobj_stop(priv->server_port);
            if(gobj_in_this_state(priv->server_port, ST_IDLE)) {
                test_error(gobj, "TEST: the stopped server is in ST_IDLE", 1, 0);
            }
            if(gobj_read_bool_attr(priv->server_port, "listening")) {
                test_error(gobj, "TEST: the stopped server reads listening", 1, 0);
            }
            clisrv_accept_fails_reached_end = 1;
            set_yuno_must_die();
            break;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What the gate publishes
 ***************************************************************************/
PRIVATE int ac_channel(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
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
GOBJ_DEFINE_GCLASS(C_TEST_CLISRV_ACCEPT_FAILS);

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
        {EV_ON_OPEN,                ac_channel,                 0},
        {EV_ON_CLOSE,               ac_channel,                 0},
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
PUBLIC int register_c_test_clisrv_accept_fails(void)
{
    return create_gclass(C_TEST_CLISRV_ACCEPT_FAILS);
}
