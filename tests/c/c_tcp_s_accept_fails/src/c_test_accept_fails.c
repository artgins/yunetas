/***********************************************************************
 *          C_TEST_ACCEPT_FAILS.C
 *
 *          Driver of test_c_tcp_s_accept_fails.
 *
 *          An accept of a C_TCP_S with child_tree_filter (the legacy
 *          method: the server holds the only accept of its port) fails
 *          with EMFILE, and the server goes on: its port stays open, ONE
 *          error says it, the accept is tried again from 1 s, the wait
 *          doubling, and the connection that waited in the backlog is
 *          accepted when a file is free, with one info. Up to 7.33.0 the
 *          failed accept was taken for the end of a stop: the listen
 *          socket closed, ST_STOPPED, nothing said, nothing tried.
 *
 *          Then a second accept fails: it is another failure and is said
 *          again, and the server is stopped while its accept waits for
 *          the retry. The stop ends at once (ST_STOPPED), says nothing
 *          and leaves nothing behind (the memory check of main()).
 *
 *          How the accept is made to fail: main() sets the limit of open
 *          files to TEST_NOFILE, soft and hard (C_YUNO raises the soft one
 *          to the hard one), and the test opens /dev/null until no number
 *          is left. The accept already waits in the kernel: it asks for
 *          its socket number when a connection comes, so the peer (a raw
 *          socket made BEFORE the numbers are taken) connects after.
 *          An accept submitted with no number left fails at once, with no
 *          connection: that is why a retry is never immediate.
 *
 *          The times (the yuno's tick is 50 ms), from the failure:
 *              0       the accept fails: the ERROR, a retry in 1 s
 *              300     not listening, ST_IDLE, nobody accepted
 *              1000    (server) the retry fails too, in silence: 2 s more
 *              2000    the files are released
 *              2500    still nobody accepted: the wait doubled, and a
 *                      retry does not spin
 *              3000    (server) the retry accepts the peer: the INFO
 *              4000    listening, one connection; every file is taken
 *                      again and a second peer connects: the ERROR
 *              4300    not listening; the server is stopped: ST_STOPPED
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
#include "c_test_accept_fails.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SERVER_PORT 7895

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
PRIVATE void check_server(hgobj gobj, const char *when, BOOL listening, int tconnxs);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int accept_fails_reached_end = 0;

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
    int fd_peer;
    int fd_peer2;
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
    priv->fd_peer = -1;
    priv->fd_peer2 = -1;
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
    if(priv->fd_peer >= 0) {
        close(priv->fd_peer);
        priv->fd_peer = -1;
    }
    if(priv->fd_peer2 >= 0) {
        close(priv->fd_peer2);
        priv->fd_peer2 = -1;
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
 *  The server is ALWAYS in ST_IDLE, its socket open: a failed accept is
 *  not a stop. `listening` says whether it accepts.
 ***************************************************************************/
PRIVATE void check_server(hgobj gobj, const char *when, BOOL listening, int tconnxs)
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
    const char *health_why = gobj_read_str_attr(gobj_yuno(), "health_why");
    if(strcmp(health_why, listening? "" : "not_accepting")!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: wrong 'health_why' of the yuno",
            "when",         "%s", when,
            "got",          "%s", health_why,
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
            check_server(gobj, "at the start", TRUE, 0);
            priv->fd_peer = socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC, 0);
            if(priv->fd_peer < 0) {
                test_error(gobj, "TEST: cannot make the socket of the peer", errno, 0);
            }
            if(take_all_files(gobj) < 0) {
                test_error(gobj, "TEST: the open files did not end with EMFILE",
                    priv->n_files, TEST_NOFILE
                );
            }
            if(connect_peer(priv->fd_peer, SERVER_PORT) < 0) {
                test_error(gobj, "TEST: cannot connect to the server", errno, 0);
            }
            set_timeout(priv->timer, 300);
            break;

        case 2:
            check_server(gobj, "after the failed accept", FALSE, 0);
            set_timeout(priv->timer, 1700);
            break;

        case 3:
            check_server(gobj, "after the retry that failed", FALSE, 0);
            release_files(gobj);
            set_timeout(priv->timer, 500);
            break;

        case 4:
            check_server(gobj, "files free, before the next retry", FALSE, 0);
            set_timeout(priv->timer, 1500);
            break;

        case 5:
            {
                check_server(gobj, "after the retry that accepts", TRUE, 1);
                int connxs = (int)gobj_read_integer_attr(priv->server_port, "connxs");
                if(connxs != 1) {
                    test_error(gobj, "TEST: the peer that waited is not connected", connxs, 1);
                }
                /*
                 *  The first peer stays connected: its close would free a
                 *  number of the server at a moment the test does not know
                 */
                priv->fd_peer2 = socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC, 0);
                if(priv->fd_peer2 < 0) {
                    test_error(gobj, "TEST: cannot make the socket of the second peer", errno, 0);
                }
                if(take_all_files(gobj) < 0) {
                    test_error(gobj, "TEST: the open files did not end with EMFILE (2)",
                        priv->n_files, TEST_NOFILE
                    );
                }
                if(connect_peer(priv->fd_peer2, SERVER_PORT) < 0) {
                    test_error(gobj, "TEST: cannot connect the second peer", errno, 0);
                }
                set_timeout(priv->timer, 300);
            }
            break;

        default:
            {
                check_server(gobj, "after the second failed accept", FALSE, 1);
                release_files(gobj);
                /*
                 *  A stop with the accept waiting for its retry
                 */
                gobj_stop(priv->server_port);
                if(!gobj_in_this_state(priv->server_port, ST_STOPPED)) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: the stopped server is not in ST_STOPPED",
                        "state",        "%s", gobj_current_state(priv->server_port),
                        NULL
                    );
                }
                if(gobj_read_bool_attr(priv->server_port, "listening")) {
                    test_error(gobj, "TEST: the stopped server reads listening", 1, 0);
                }
                accept_fails_reached_end = 1;
                set_yuno_must_die();
            }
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
GOBJ_DEFINE_GCLASS(C_TEST_ACCEPT_FAILS);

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
PUBLIC int register_c_test_accept_fails(void)
{
    return create_gclass(C_TEST_ACCEPT_FAILS);
}
