/***********************************************************************
 *          C_TEST14.C
 *
 *          A class to test C_TCP: `max_tx_bytes`, the bound of the bytes it
 *          holds to send.
 *
 *          Four clients of the test with `max_tx_bytes` 3000, each to a
 *          listener of its own; the test accepts each connection and gives
 *          it to a clisrv (legacy method), so both ends are C_TCPs of this
 *          yuno. Three connect at once (not in 3 s: the test fails), and
 *          200 ms later (the last write of the TLS handshake is out):
 *
 *              1. The client in clear is sent 3 messages of 1000 bytes in
 *                 one turn: taken (0), `cur_tx_bytes` 3000. The fourth is
 *                 refused (-1) and drops the connection with ONE warning:
 *                 ST_WAIT_STOPPED, and at once it holds only the message
 *                 being written (`cur_tx_queue` 0, `cur_tx_bytes` 1000). A
 *                 fifth is one sent to a connection that closes. At its
 *                 EV_DISCONNECTED `disconnect_cause` names max_tx_bytes
 *              2. The same over TLS
 *              3. The third is sent ONE message of 10000 bytes, with
 *                 nothing before it: it goes, the connection stays up, and
 *                 its clisrv gets it whole
 *              4. The fourth connects on demand (`timeout_inactivity`,
 *                 `connect_on_start` false): 5 messages of 1000 bytes in
 *                 one turn, '0' to '4', while it is not connected. The two
 *                 oldest are thrown away (one ERROR at the first, one
 *                 warning with the count when it connects), and its clisrv
 *                 gets '2', '3' and '4'
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "c_test14.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define MSG_SIZE        1000
#define BIG_SIZE        10000
#define MAX_TX_BYTES    3000

enum {
    CLEAR = 0,
    TLS,
    BIG,
    ON_DEMAND,
    N_PAIRS
};

enum {
    PHASE_CONNECT = 0,      // the accepts of the clients' connections, polled
    PHASE_SETTLE,           // connected, the handshake's last write goes
    PHASE_CLEAR,            // the client in clear dropped, waiting its end
    PHASE_TLS,              // the TLS client dropped, waiting its end
    PHASE_BIG,              // the message alone sent, waiting it in its clisrv
    PHASE_ON_DEMAND,        // the messages of the client not connected
    PHASE_END
};

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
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
    hgobj timer;
    hgobj gobj_tcp[N_PAIRS];
    hgobj gobj_clisrv[N_PAIRS];
    int fd_listen[N_PAIRS];
    BOOL connected[N_PAIRS];
    BOOL disconnected[N_PAIRS];
    size_t received[N_PAIRS];
    char on_demand_text[8];     // the first letter of each message of the client on demand
    hytls ytls_server;
    int phase;
    uint64_t watchdog;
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

    /*
     *  The TLS of the server end
     */
    json_t *jn_crypto = json_pack("{s:s, s:s, s:s}",
        "library", TLS_LIBRARY_NAME,
        "ssl_certificate", "/yuneta/agent/certs/localhost.crt",
        "ssl_certificate_key", "/yuneta/agent/certs/localhost.key"
    );
    priv->ytls_server = ytls_init(gobj, jn_crypto, TRUE);
    JSON_DECREF(jn_crypto)
    if(!priv->ytls_server) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: cannot create the TLS of the server end",
            NULL
        );
    }

    /*
     *  A listener of the test per client, non-blocking, on a port of the
     *  kernel's choice
     */
    const char *names[N_PAIRS] = {"clear_client", "tls_client", "big_client", "on_demand_client"};
    for(int i=0; i<N_PAIRS; i++) {
        char url[64] = "";
        priv->fd_listen[i] = socket(AF_INET, SOCK_STREAM|SOCK_NONBLOCK, 0);
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t addrlen = sizeof(addr);
        if(priv->fd_listen[i] < 0 ||
                bind(priv->fd_listen[i], (struct sockaddr *)&addr, sizeof(addr))<0 ||
                listen(priv->fd_listen[i], 4)<0 ||
                getsockname(priv->fd_listen[i], (struct sockaddr *)&addr, &addrlen)<0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "TEST: cannot create the listener",
                NULL
            );
        } else {
            snprintf(url, sizeof(url), "%s://127.0.0.1:%d",
                i==TLS? "tcps" : "tcp",
                (int)ntohs(addr.sin_port)
            );
        }

        json_t *kw = json_pack("{s:s, s:i, s:i}",
            "url", url,
            "timeout_between_connections", -1,
            "max_tx_bytes", MAX_TX_BYTES
        );
        if(i == TLS) {
            json_object_set_new(kw, "crypto", json_pack("{s:s, s:s, s:s}",
                "library", TLS_LIBRARY_NAME,
                "ssl_trusted_certificate", "/yuneta/agent/certs/localhost.crt",
                "ssl_server_name", "localhost"
            ));
        } else if(i == ON_DEMAND) {
            json_object_set_new(kw, "timeout_inactivity", json_integer(20000));
            json_object_set_new(kw, "connect_on_start", json_false());
        }
        priv->gobj_tcp[i] = gobj_create(names[i], C_TCP, kw, gobj);
    }
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<N_PAIRS; i++) {
        if(priv->fd_listen[i] >= 0) {
            close(priv->fd_listen[i]);
            priv->fd_listen[i] = -1;
        }
    }
    EXEC_AND_RESET(ytls_cleanup, priv->ytls_server)  // the clisrvs, children, are gone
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

    clear_timeout0(priv->timer);
    gobj_stop(priv->timer);
    for(int i=0; i<N_PAIRS; i++) {
        if(priv->gobj_tcp[i] && gobj_is_running(priv->gobj_tcp[i])) {
            gobj_stop(priv->gobj_tcp[i]);
        }
        if(priv->gobj_clisrv[i] && gobj_is_running(priv->gobj_clisrv[i])) {
            gobj_stop(priv->gobj_clisrv[i]);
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

    priv->watchdog = start_msectimer(3000);     // no phase must take this long
    for(int i=0; i<N_PAIRS; i++) {
        gobj_start(priv->gobj_tcp[i]);
    }
    set_timeout0(priv->timer, 10);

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
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_fail(hgobj gobj, const char *what, hgobj gobj_tcp)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", what,
        "client",       "%s", gobj_tcp? gobj_name(gobj_tcp) : "",
        "state",        "%s", gobj_tcp? gobj_current_state(gobj_tcp) : "",
        NULL
    );
}

/***************************************************************************
 *  An attribute of a client must have a value, or the test fails
 ***************************************************************************/
PRIVATE void check_attr(hgobj gobj, hgobj gobj_tcp, const char *attr, json_int_t expected, const char *when)
{
    json_int_t value = gobj_read_integer_attr(gobj_tcp, attr);
    if(value != expected) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: a counter of the transport is wrong",
            "client",       "%s", gobj_name(gobj_tcp),
            "attr",         "%s", attr,
            "when",         "%s", when,
            "value",        "%ld", (long)value,
            "expected",     "%ld", (long)expected,
            NULL
        );
    }
}

/***************************************************************************
 *  The connection of a client, accepted by the test, goes to a clisrv.
 *  0: accepted, 1: not yet, -1: error (logged)
 ***************************************************************************/
PRIVATE int accept_the_client(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->gobj_clisrv[i]) {
        return 0;
    }
    int fd = accept4(priv->fd_listen[i], NULL, NULL, SOCK_NONBLOCK);
    if(fd < 0) {
        if(errno == EAGAIN || errno == EWOULDBLOCK) {
            return 1;
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: cannot accept the client",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    const char *names[N_PAIRS] = {"clear_clisrv", "tls_clisrv", "big_clisrv", "on_demand_clisrv"};
    priv->gobj_clisrv[i] = gobj_create(
        names[i],
        C_TCP,
        json_pack("{s:b, s:I}",
            "__clisrv__", 1,
            "fd_clisrv", (json_int_t)fd
        ),
        gobj
    );
    if(i == TLS) {
        gobj_write_bool_attr(priv->gobj_clisrv[i], "use_ssl", TRUE);
        gobj_write_pointer_attr(priv->gobj_clisrv[i], "ytls", priv->ytls_server);
    }
    gobj_start(priv->gobj_clisrv[i]);
    return 0;
}

/***************************************************************************
 *  A message of `size` times `letter`. Returns what the C_TCP answers
 ***************************************************************************/
PRIVATE int send_message(hgobj gobj, hgobj gobj_tcp, char letter, size_t size)
{
    char data[BIG_SIZE];
    memset(data, letter, sizeof(data));

    gbuffer_t *gbuf = gbuffer_create(size, size);
    gbuffer_append(gbuf, data, size);
    return gobj_send_event(
        gobj_tcp,
        EV_TX_DATA,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),    // the kw owns it
        gobj
    );
}

/***************************************************************************
 *  Three messages fit, the fourth drops the connection
 ***************************************************************************/
PRIVATE void pass_the_bound(hgobj gobj, hgobj gobj_tcp)
{
    for(int i=0; i<3; i++) {
        if(send_message(gobj, gobj_tcp, 'x', MSG_SIZE) != 0) {
            test_fail(gobj, "TEST: a message that fits in max_tx_bytes was refused", gobj_tcp);
        }
    }
    check_attr(gobj, gobj_tcp, "cur_tx_bytes", MAX_TX_BYTES, "three messages sent");
    if(!gobj_in_this_state(gobj_tcp, ST_CONNECTED)) {
        test_fail(gobj, "TEST: the messages that fit in max_tx_bytes dropped the connection", gobj_tcp);
    }

    if(send_message(gobj, gobj_tcp, 'x', MSG_SIZE) != -1) {
        test_fail(gobj, "TEST: the message that passes max_tx_bytes was not refused", gobj_tcp);
    }
    if(!gobj_in_this_state(gobj_tcp, ST_WAIT_STOPPED)) {
        test_fail(gobj, "TEST: the message that passes max_tx_bytes did not drop the connection", gobj_tcp);
    }
    check_attr(gobj, gobj_tcp, "cur_tx_queue", 0, "dropped");
    check_attr(gobj, gobj_tcp, "cur_tx_bytes", MSG_SIZE, "dropped");

    send_message(gobj, gobj_tcp, 'x', MSG_SIZE);
}

/***************************************************************************
 *  The next phase, with its own time
 ***************************************************************************/
PRIVATE void next_phase(hgobj gobj, int phase)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->phase = phase;
    priv->watchdog = start_msectimer(3000);
}

/***************************************************************************
 *  Which gobj of `gobjs` is src, or -1
 ***************************************************************************/
PRIVATE int which(hgobj *gobjs, hgobj src)
{
    for(int i=0; i<N_PAIRS; i++) {
        if(src == gobjs[i]) {
            return i;
        }
    }
    return -1;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_connected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int i = which(priv->gobj_tcp, src);
    if(i >= 0) {
        priv->connected[i] = TRUE;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_disconnected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int i = which(priv->gobj_tcp, src);
    if(i == CLEAR || i == TLS) {
        priv->disconnected[i] = TRUE;
        check_attr(gobj, src, "cur_tx_bytes", 0, "disconnected");
        if(!strstr(gobj_read_str_attr(src, "disconnect_cause"), "max_tx_bytes")) {
            test_fail(gobj, "TEST: the cause of the drop is not max_tx_bytes", src);
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What the clisrvs receive
 ***************************************************************************/
PRIVATE int ac_rx_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    int i = which(priv->gobj_clisrv, src);
    if(i >= 0 && gbuf) {
        char *p = gbuffer_cur_rd_pointer(gbuf);
        size_t len = gbuffer_leftbytes(gbuf);
        for(size_t x=0; x<len; x++) {
            size_t pos = priv->received[i] + x;
            if(i == ON_DEMAND && pos % MSG_SIZE == 0 && pos/MSG_SIZE < sizeof(priv->on_demand_text)-1) {
                priv->on_demand_text[pos/MSG_SIZE] = p[x];
            }
        }
        priv->received[i] += len;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The other events of the transports: nothing to do
 ***************************************************************************/
PRIVATE int ac_transport_event(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The phases
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int next = 20;

    switch(priv->phase) {
        case PHASE_CONNECT:
            {
                int accepted = 0;
                for(int i=0; i<ON_DEMAND; i++) {
                    if(accept_the_client(gobj, i) == 0 && priv->connected[i]) {
                        accepted++;
                    }
                }
                if(accepted == ON_DEMAND) {
                    next_phase(gobj, PHASE_SETTLE);
                    next = 200;
                }
            }
            break;

        case PHASE_SETTLE:
            next_phase(gobj, PHASE_CLEAR);
            pass_the_bound(gobj, priv->gobj_tcp[CLEAR]);
            break;

        case PHASE_CLEAR:
            if(priv->disconnected[CLEAR]) {
                next_phase(gobj, PHASE_TLS);
                pass_the_bound(gobj, priv->gobj_tcp[TLS]);
            }
            break;

        case PHASE_TLS:
            if(priv->disconnected[TLS]) {
                next_phase(gobj, PHASE_BIG);
                if(send_message(gobj, priv->gobj_tcp[BIG], 'b', BIG_SIZE) != 0) {
                    test_fail(gobj, "TEST: a message alone over max_tx_bytes was refused", priv->gobj_tcp[BIG]);
                }
            }
            break;

        case PHASE_BIG:
            if(priv->received[BIG] == BIG_SIZE) {
                if(!gobj_in_this_state(priv->gobj_tcp[BIG], ST_CONNECTED)) {
                    test_fail(gobj, "TEST: a message alone over max_tx_bytes dropped the connection", priv->gobj_tcp[BIG]);
                }

                next_phase(gobj, PHASE_ON_DEMAND);
                for(int i=0; i<5; i++) {
                    if(send_message(gobj, priv->gobj_tcp[ON_DEMAND], (char)('0'+i), MSG_SIZE) != 0) {
                        test_fail(gobj, "TEST: a message to a client on demand was refused", priv->gobj_tcp[ON_DEMAND]);
                    }
                }
                check_attr(gobj, priv->gobj_tcp[ON_DEMAND], "cur_tx_bytes", MAX_TX_BYTES, "not connected");
                check_attr(gobj, priv->gobj_tcp[ON_DEMAND], "cur_tx_queue", 3, "not connected");
            }
            break;

        case PHASE_ON_DEMAND:
            accept_the_client(gobj, ON_DEMAND);
            if(priv->received[ON_DEMAND] >= MAX_TX_BYTES) {
                if(priv->received[ON_DEMAND] != MAX_TX_BYTES || strcmp(priv->on_demand_text, "234") != 0) {
                    test_fail(gobj, "TEST: the client on demand did not send its three last messages", priv->gobj_tcp[ON_DEMAND]);
                }
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "TEST: max_tx_bytes was checked",
                    NULL
                );
                priv->phase = PHASE_END;
                set_yuno_must_die();
            }
            break;

        default:
            break;
    }

    if(priv->phase != PHASE_END) {
        if(test_msectimer(priv->watchdog)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: a phase did not end in its time",
                "phase",        "%d", priv->phase,
                NULL
            );
            priv->phase = PHASE_END;
            set_yuno_must_die();
        } else {
            set_timeout0(priv->timer, next);
        }
    }

    KW_DECREF(kw)
    return 0;
}




                    /***************************
                     *      FSM
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST14);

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
        {EV_TIMEOUT,            ac_timeout,             0},
        {EV_CONNECTED,          ac_connected,           0},
        {EV_TX_READY,           ac_transport_event,     0},
        {EV_DISCONNECTED,       ac_disconnected,        0},
        {EV_STOPPED,            ac_transport_event,     0},
        {EV_RX_DATA,            ac_rx_data,             0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_CONNECTED,          0},
        {EV_TX_READY,           0},
        {EV_DISCONNECTED,       0},
        {EV_STOPPED,            0},
        {EV_RX_DATA,            0},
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
        0,              // lmt
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,              // authz_table
        0,              // command_table
        s_user_trace_level,
        0               // gcflag_t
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
PUBLIC int register_c_test14(void)
{
    return create_gclass(C_TEST14);
}
