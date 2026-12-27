/***********************************************************************
 *          C_TEST15.C
 *
 *          A class to test C_TCP: EV_DROP with "after_tx", a drop after
 *          what is held is sent.
 *
 *          The cases, all at once, each a connection of its own. The peers
 *          are raw sockets of the test (a 64 KB receive buffer), but in the
 *          TLS cases, where both ends are C_TCPs:
 *
 *              SLOW        a clisrv is sent 8 MB in chunks of 1 MB and
 *                          dropped in the same turn: it waits in
 *                          ST_WAIT_DISCONNECTED. The peer sends 1000 bytes
 *                          after the drop, and reads up to 1 MB every 20
 *                          ms: it must get the 8 MB and then the END of
 *                          the connection, not a reset. The host gets
 *                          nothing after its drop: no EV_RX_DATA, no
 *                          EV_TX_READY. A message sent after the drop is
 *                          one sent to a connection that closes
 *              SLOW_CLIENT the same with a client, 4 MB
 *              LINGER      2 MB to a peer that reads 16 KB every 20 ms,
 *                          with `timeout_linger` 100 and no
 *                          `timeout_after_tx`: the kernel holds
 *                          the last bytes long after they are written, and
 *                          the peer must get them all, because the time
 *                          starts again while it takes them
 *              PAUSED_PEER 2 MB, that the kernel takes at once, to a peer
 *                          that reads nothing in the first 3 seconds, with
 *                          `timeout_linger` 500: it gets them all
 *              TRICKLE     8 MB to a peer that reads 8 KB every 20 ms:
 *                          `timeout_after_tx` 4000 drops it, with ONE
 *                          warning, while there is still a lot to write
 *              TRICKLE_END 2 MB to one that reads 4 KB: the kernel takes it
 *                          all at once, and `timeout_after_tx` 6000 drops it
 *                          in the linger, that would go on
 *              ONE_MESSAGE 8 MB in ONE message to a peer that reads 8 KB
 *                          every 20 ms: `timeout_after_tx` 3000 cancels its
 *                          write, that goes on by itself for 20 seconds
 *              ONE_PLAIN   the same with a plain EV_DROP: the rest of the
 *                          write goes for `timeout_stop_tx` 2000, no more
 *              HALF_CLOSE  2 MB to a peer that ends its side at once
 *                          (shutdown(SHUT_WR)): the end of the connection,
 *                          as in ST_CONNECTED, though it could still read
 *              PAUSED      a clisrv whose reading is paused (rx_paused,
 *                          the read held) with nothing to send: the peer
 *                          gets the end, closes, and the clisrv sees it
 *              NO_CLOSE    the peer reads its 100 bytes and the end, and
 *                          does not close: `timeout_linger` 1000 ends it
 *              BIG_NO_CLOSE the same with 2 MB, that the kernel still holds
 *                          when they are written: the peer takes them at
 *                          once, and `timeout_linger` 2000 counts from the
 *                          last byte it took, not from the first look that
 *                          finds them taken (that was twice the time)
 *              NO_READ     8 MB to a peer that never reads:
 *                          `timeout_stop_tx` 1000 aborts it, one warning
 *              NO_READ_END the same with 2 MB, that the kernel takes at
 *                          once: `timeout_linger` 500 does not close it in
 *                          silence, `timeout_stop_tx` does with its warning
 *              PLAIN       a plain EV_DROP while it waits for a peer that
 *                          does not close (`timeout_linger` 60000) ends it
 *                          at once
 *              STOP        the same with a stop
 *              TLS_DATA    a TLS client is sent 3 MB and dropped: its TLS
 *                          peer gets the 3 MB, and the end closes both
 *              TLS_IDLE    a TLS client with nothing to send: it writes
 *                          its close_notify before the end
 *              ON_CONNECT  a client on demand with 3 messages queued,
 *                          dropped by its host in its EV_CONNECTED: they
 *                          are sent
 *
 *          Every one ends with its EV_DISCONNECTED, `disconnect_cause`
 *          "Local dropping".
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
#include "c_test15.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define MB              (1024*1024)
#define PEER_RCVBUF     (64*1024)
#define PAUSED_PEER_MS  3000        // it reads nothing in this time after the drop

enum {
    SLOW = 0,
    SLOW_CLIENT,
    LINGER,
    PAUSED_PEER,
    TRICKLE,
    TRICKLE_END,
    ONE_MESSAGE,
    ONE_PLAIN,
    HALF_CLOSE,
    PAUSED,
    NO_CLOSE,
    BIG_NO_CLOSE,
    NO_READ,
    NO_READ_END,
    PLAIN,
    STOP,
    TLS_DATA,
    TLS_IDLE,
    ON_CONNECT,
    N_CASES
};

enum {
    PHASE_CONNECT = 0,      // the connections of the clients, polled
    PHASE_SETTLE,           // the last write of the TLS handshakes goes
    PHASE_DROPPED,          // every case dropped, the peers read
    PHASE_END
};

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    const char *name;
    BOOL client;            // the C_TCP under test is a client, else a clisrv
    BOOL tls;               // the peer is a TLS clisrv, else a socket of the test
    size_t to_send;
    size_t chunk;
    int timeout_linger;
    int timeout_after_tx;
    int timeout_stop_tx;
    size_t peer_reads;      // at most, every 20 ms
    BOOL peer_closes;       // when it reads the end
    json_int_t min_ms;      // from the drop to EV_DISCONNECTED
    json_int_t max_ms;
} case_t;

PRIVATE const case_t cases[N_CASES] = {
/*   name            client  tls     to_send chunk    linger  all     stop_tx  reads    closes  min_ms  max_ms */
    {"slow",         FALSE,  FALSE,  8*MB,   MB,      5000,   60000,  1000,    MB,      TRUE,   100,    3000},
    {"slow_client",  TRUE,   FALSE,  4*MB,   MB,      5000,   60000,  1000,    MB,      TRUE,   60,     3000},
    {"linger",       FALSE,  FALSE,  2*MB,   MB,      100,    0,      5000,    16*1024, TRUE,   1500,   9000},
    {"paused_peer",  FALSE,  FALSE,  2*MB,   MB,      500,    60000,  10000,   MB,      TRUE,   2900,   6000},
    {"trickle",      FALSE,  FALSE,  8*MB,   64*1024, 5000,   4000,   3000,    8*1024,  FALSE,  3900,   8000},
    {"trickle_end",  FALSE,  FALSE,  2*MB,   MB,      2000,   6000,   5000,    4*1024,  FALSE,  5900,   9000},
    {"one_message",  FALSE,  FALSE,  8*MB,   8*MB,    1000,   3000,   1000,    8*1024,  FALSE,  2900,   5500},
    {"one_plain",    FALSE,  FALSE,  8*MB,   8*MB,    1000,   60000,  2000,    8*1024,  FALSE,  1900,   4500},
    {"half_close",   FALSE,  FALSE,  2*MB,   MB,      5000,   60000,  5000,    0,       FALSE,  0,      3000},
    {"paused",       FALSE,  FALSE,  0,      0,       5000,   60000,  1000,    MB,      TRUE,   0,      1000},
    {"no_close",     FALSE,  FALSE,  100,    100,     1000,   60000,  1000,    MB,      FALSE,  900,    4500},
    {"big_no_close", FALSE,  FALSE,  2*MB,   MB,      2000,   60000,  1000,    MB,      FALSE,  1900,   3900},
    {"no_read",      FALSE,  FALSE,  8*MB,   MB,      5000,   60000,  1000,    0,       FALSE,  900,    9000},
    {"no_read_end",  FALSE,  FALSE,  2*MB,   MB,      500,    60000,  2000,    0,       FALSE,  1900,   9000},
    {"plain",        FALSE,  FALSE,  100,    100,     60000,  0,      1000,    MB,      FALSE,  400,    1500},
    {"stop",         FALSE,  FALSE,  100,    100,     60000,  60000,  1000,    MB,      FALSE,  400,    1500},
    {"tls_data",     TRUE,   TRUE,   3*MB,   MB,      5000,   60000,  1000,    MB,      TRUE,   0,      3000},
    {"tls_idle",     TRUE,   TRUE,   0,      0,       5000,   60000,  1000,    MB,      TRUE,   0,      1000},
    {"on_connect",   TRUE,   FALSE,  300,    100,     5000,   60000,  1000,    MB,      TRUE,   0,      3000},
};

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void create_the_case(hgobj gobj, int i);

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
    hgobj gobj_tcp[N_CASES];        // the C_TCP under test
    hgobj gobj_peer[N_CASES];       // a TLS peer
    int fd_peer[N_CASES];           // a raw peer
    int fd_listen[N_CASES];
    BOOL connected[N_CASES];
    BOOL dropped[N_CASES];
    BOOL disconnected[N_CASES];
    BOOL peer_got_the_end[N_CASES];
    size_t received[N_CASES];       // by the peer
    json_int_t tls_idle_tx_bytes;   // at its drop
    hytls ytls_server;
    int phase;
    uint64_t t_dropped;             // time_in_milliseconds_monotonic() of the drops
    uint64_t watchdog;
    BOOL ended_by_hand;             // PLAIN and STOP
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

    for(int i=0; i<N_CASES; i++) {
        priv->fd_peer[i] = -1;
        create_the_case(gobj, i);
    }
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<N_CASES; i++) {
        if(priv->fd_listen[i] >= 0) {
            close(priv->fd_listen[i]);
            priv->fd_listen[i] = -1;
        }
        if(priv->fd_peer[i] >= 0) {
            close(priv->fd_peer[i]);
            priv->fd_peer[i] = -1;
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
    for(int i=0; i<N_CASES; i++) {
        if(priv->gobj_tcp[i] && gobj_is_running(priv->gobj_tcp[i])) {
            gobj_stop(priv->gobj_tcp[i]);
        }
        if(priv->gobj_peer[i] && gobj_is_running(priv->gobj_peer[i])) {
            gobj_stop(priv->gobj_peer[i]);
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

    priv->watchdog = start_msectimer(3000);     // the connections must not take this long
    for(int i=0; i<N_CASES; i++) {
        if(i == ON_CONNECT) {
            continue;   // connects with its first message
        }
        if(priv->gobj_tcp[i]) {
            gobj_start(priv->gobj_tcp[i]);
        }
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
PRIVATE void test_fail(hgobj gobj, const char *what, int i, json_int_t value, json_int_t expected)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", what,
        "case",         "%s", cases[i].name,
        "state",        "%s", priv->gobj_tcp[i]? gobj_current_state(priv->gobj_tcp[i]) : "",
        "value",        "%ld", (long)value,
        "expected",     "%ld", (long)expected,
        NULL
    );
}

/***************************************************************************
 *  A listener of the test, and the C_TCP of the case: a client of that
 *  listener, or a clisrv (legacy method) given a connection of a socket of
 *  the test, the peer
 ***************************************************************************/
PRIVATE void create_the_case(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const case_t *c = &cases[i];

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t addrlen = sizeof(addr);
    int rcvbuf = PEER_RCVBUF;

    priv->fd_listen[i] = socket(AF_INET, SOCK_STREAM, 0);
    if(priv->fd_listen[i] < 0 ||
            setsockopt(priv->fd_listen[i], SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf))<0 ||
            bind(priv->fd_listen[i], (struct sockaddr *)&addr, sizeof(addr))<0 ||
            listen(priv->fd_listen[i], 4)<0 ||
            getsockname(priv->fd_listen[i], (struct sockaddr *)&addr, &addrlen)<0) {
        test_fail(gobj, "TEST: cannot create the listener", i, errno, 0);
        return;
    }

    json_t *kw = json_pack("{s:i, s:i, s:i}",
        "timeout_linger", c->timeout_linger,
        "timeout_after_tx", c->timeout_after_tx,
        "timeout_stop_tx", c->timeout_stop_tx
    );

    if(c->client) {
        char url[64];
        snprintf(url, sizeof(url), "%s://127.0.0.1:%d", c->tls? "tcps" : "tcp", (int)ntohs(addr.sin_port));
        json_object_set_new(kw, "url", json_string(url));
        json_object_set_new(kw, "timeout_between_connections", json_integer(-1));
        if(c->tls) {
            json_object_set_new(kw, "crypto", json_pack("{s:s, s:s, s:s}",
                "library", TLS_LIBRARY_NAME,
                "ssl_trusted_certificate", "/yuneta/agent/certs/localhost.crt",
                "ssl_server_name", "localhost"
            ));
        }
        if(i == ON_CONNECT) {
            json_object_set_new(kw, "timeout_inactivity", json_integer(20000));
            json_object_set_new(kw, "connect_on_start", json_false());
        }
    } else {
        priv->fd_peer[i] = socket(AF_INET, SOCK_STREAM, 0);
        if(priv->fd_peer[i] < 0 ||
                setsockopt(priv->fd_peer[i], SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf))<0 ||
                connect(priv->fd_peer[i], (struct sockaddr *)&addr, sizeof(addr))<0) {
            test_fail(gobj, "TEST: cannot connect the peer", i, errno, 0);
        }
        int fd = accept4(priv->fd_listen[i], NULL, NULL, SOCK_NONBLOCK);
        if(fd < 0) {
            test_fail(gobj, "TEST: cannot accept the peer", i, errno, 0);
        }
        json_object_set_new(kw, "__clisrv__", json_true());
        json_object_set_new(kw, "fd_clisrv", json_integer(fd));
    }
    priv->gobj_tcp[i] = gobj_create(c->name, C_TCP, kw, gobj);
}

/***************************************************************************
 *  The peer of a client: a socket of the test, or a TLS clisrv
 ***************************************************************************/
PRIVATE void accept_the_client(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!cases[i].client || priv->fd_peer[i] >= 0 || priv->gobj_peer[i]) {
        return;
    }
    struct sockaddr_in addr;
    socklen_t addrlen = sizeof(addr);
    fd_set set;
    FD_ZERO(&set);
    FD_SET(priv->fd_listen[i], &set);
    struct timeval now = {0, 0};
    if(select(priv->fd_listen[i]+1, &set, NULL, NULL, &now) <= 0) {
        return;     // not yet
    }
    int fd = accept4(priv->fd_listen[i], (struct sockaddr *)&addr, &addrlen, SOCK_NONBLOCK);
    if(fd < 0) {
        test_fail(gobj, "TEST: cannot accept the client", i, errno, 0);
        return;
    }
    if(!cases[i].tls) {
        priv->fd_peer[i] = fd;
        return;
    }

    char name[32];
    snprintf(name, sizeof(name), "%s_peer", cases[i].name);
    priv->gobj_peer[i] = gobj_create(
        name,
        C_TCP,
        json_pack("{s:b, s:I}",
            "__clisrv__", 1,
            "fd_clisrv", (json_int_t)fd
        ),
        gobj
    );
    gobj_write_bool_attr(priv->gobj_peer[i], "use_ssl", TRUE);
    gobj_write_pointer_attr(priv->gobj_peer[i], "ytls", priv->ytls_server);
    gobj_start(priv->gobj_peer[i]);
}

/***************************************************************************
 *  By blocks, not byte by byte: the cases send some 60 MB in ONE turn, and
 *  the peers live in this process. Byte by byte that turn took 2.4 seconds
 *  in a slow machine (a riscv64 board): no peer read in all that time, and
 *  the timeouts of 1 second ended.
 ***************************************************************************/
PRIVATE int send_bytes(hgobj gobj, hgobj gobj_tcp, size_t len)
{
    char block[16*1024];
    memset(block, 'x', sizeof(block));

    gbuffer_t *gbuf = gbuffer_create(len, len);
    size_t left = len;
    while(left > 0) {
        size_t n = MIN(left, sizeof(block));
        gbuffer_append(gbuf, block, n);
        left -= n;
    }
    return gobj_send_event(
        gobj_tcp,
        EV_TX_DATA,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),    // the kw owns it
        gobj
    );
}

/***************************************************************************
 *  All that the case sends, and its drop, in one turn
 ***************************************************************************/
PRIVATE void drop_the_case(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    hgobj gobj_tcp = priv->gobj_tcp[i];

    if(i != ON_CONNECT) {   // queued already
        for(size_t sent=0; sent<cases[i].to_send; sent += cases[i].chunk) {
            send_bytes(gobj, gobj_tcp, cases[i].chunk);
        }
    }
    if(i == TLS_IDLE) {
        priv->tls_idle_tx_bytes = gobj_read_integer_attr(gobj_tcp, "txBytes");
    }

    priv->dropped[i] = TRUE;
    if(i == ONE_PLAIN) {
        gobj_send_event(gobj_tcp, EV_DROP, 0, gobj);
        return;
    }
    gobj_send_event(gobj_tcp, EV_DROP, json_pack("{s:b}", "after_tx", 1), gobj);
    if(!gobj_in_this_state(gobj_tcp, ST_WAIT_DISCONNECTED)) {
        test_fail(gobj, "TEST: the drop after tx does not wait", i, 0, 0);
    }
    gobj_send_event(gobj_tcp, EV_DROP, json_pack("{s:b}", "after_tx", 1), gobj);
    if(!gobj_in_this_state(gobj_tcp, ST_WAIT_DISCONNECTED)) {
        test_fail(gobj, "TEST: a second drop after tx changed the first", i, 0, 0);
    }

    if(i == HALF_CLOSE) {
        shutdown(priv->fd_peer[i], SHUT_WR);
    }
    if(i == SLOW) {
        if(send_bytes(gobj, gobj_tcp, 7) != -1) {   // nobody gets it: the connection closes
            test_fail(gobj, "TEST: a message after the drop was taken", i, 0, -1);
        }
        char data[1000];
        memset(data, 'p', sizeof(data));
        if(send(priv->fd_peer[i], data, sizeof(data), MSG_NOSIGNAL) != (ssize_t)sizeof(data)) {
            test_fail(gobj, "TEST: the peer cannot send", i, errno, 0);
        }
    }
}

/***************************************************************************
 *  A raw peer reads, up to its limit: its bytes, then the end of the
 *  connection, and never a reset
 ***************************************************************************/
PRIVATE BOOL is_cut(int i)
{
    return (i == TRICKLE || i == TRICKLE_END || i == ONE_MESSAGE || i == ONE_PLAIN)? TRUE : FALSE;  // it does not get it all
}

PRIVATE void peer_reads(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char data[16*1024];

    if(priv->fd_peer[i] < 0 || !cases[i].peer_reads || priv->peer_got_the_end[i]) {
        return;
    }
    if(i == PAUSED_PEER && time_in_milliseconds_monotonic() - priv->t_dropped < PAUSED_PEER_MS) {
        return;
    }
    size_t total = 0;
    while(total < cases[i].peer_reads) {
        ssize_t n = recv(priv->fd_peer[i], data, MIN(sizeof(data), cases[i].peer_reads - total), MSG_DONTWAIT);
        if(n > 0) {
            total += (size_t)n;
            priv->received[i] += (size_t)n;
            continue;
        }
        if(n == 0) {
            priv->peer_got_the_end[i] = TRUE;
            if(priv->received[i] != cases[i].to_send && !is_cut(i)) {
                test_fail(gobj, "TEST: the end came before all that was sent", i,
                    (json_int_t)priv->received[i], (json_int_t)cases[i].to_send
                );
            }
            if(cases[i].peer_closes) {
                close(priv->fd_peer[i]);
                priv->fd_peer[i] = -1;
            }
        } else if(errno != EAGAIN && errno != EWOULDBLOCK) {
            priv->peer_got_the_end[i] = TRUE;
            if(!is_cut(i)) {
                test_fail(gobj, "TEST: the peer got a reset, not the end", i, errno, 0);
            }
        }
        break;
    }
}

/***************************************************************************
 *  Which gobj of `gobjs` is src, or -1
 ***************************************************************************/
PRIVATE int which(hgobj *gobjs, hgobj src)
{
    for(int i=0; i<N_CASES; i++) {
        if(src == gobjs[i]) {
            return i;
        }
    }
    return -1;
}

/***************************************************************************
 *  Every case ended: what its peer got
 ***************************************************************************/
PRIVATE void check_the_end(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<N_CASES; i++) {
        if(!cases[i].peer_reads) {
            continue;
        }
        if(is_cut(i)) {
            if(priv->received[i] == 0 || priv->received[i] >= cases[i].to_send) {
                test_fail(gobj, "TEST: the peer that reads slowly was not cut", i,
                    (json_int_t)priv->received[i], (json_int_t)cases[i].to_send
                );
            }
            continue;
        }
        if(priv->received[i] != cases[i].to_send) {
            test_fail(gobj, "TEST: the peer did not get all that was sent", i,
                (json_int_t)priv->received[i], (json_int_t)cases[i].to_send
            );
        }
        if(!priv->peer_got_the_end[i]) {
            test_fail(gobj, "TEST: the peer did not get the end", i, 0, 1);
        }
    }
    json_int_t written = gobj_read_integer_attr(priv->gobj_tcp[TLS_IDLE], "txBytes") - priv->tls_idle_tx_bytes;
    if(written < 7) {       // the head of a TLS record and an alert, at least
        test_fail(gobj, "TEST: no close_notify before the end", TLS_IDLE, written, 24);
    }
    if(!gobj_in_this_state(priv->gobj_tcp[STOP], ST_STOPPED)) {
        test_fail(gobj, "TEST: the stop did not end", STOP, 0, 0);
    }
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
        if(i == PAUSED) {
            gobj_write_bool_attr(src, "rx_paused", TRUE);
        } else if(i == ON_CONNECT) {
            drop_the_case(gobj, i);     // inside its EV_CONNECTED
        }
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
    if(i >= 0) {
        if(!priv->dropped[i] || priv->disconnected[i]) {
            test_fail(gobj, "TEST: an EV_DISCONNECTED out of its time", i, 0, 0);
        }
        priv->disconnected[i] = TRUE;
        json_int_t ms = (json_int_t)(time_in_milliseconds_monotonic() - priv->t_dropped);
        if(ms < cases[i].min_ms || ms > cases[i].max_ms) {
            test_fail(gobj, "TEST: the drop did not end in its time", i, ms, cases[i].min_ms);
        }
        const char *cause = gobj_read_str_attr(src, "disconnect_cause");
        if(strcmp(cause, "Local dropping") != 0) {
            test_fail(gobj, cause, i, 0, 0);
        }
    }

    i = which(priv->gobj_peer, src);
    if(i >= 0) {
        priv->peer_got_the_end[i] = TRUE;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What the TLS peers receive. A C_TCP dropped publishes nothing more
 ***************************************************************************/
PRIVATE int ac_rx_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int i = which(priv->gobj_tcp, src);
    if(i >= 0 && priv->dropped[i]) {
        test_fail(gobj, "TEST: EV_RX_DATA after the drop", i, 0, 0);
    }

    i = which(priv->gobj_peer, src);
    if(i >= 0) {
        gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
        BOOL first = priv->received[i] == 0;
        priv->received[i] += gbuffer_leftbytes(gbuf);
        if(first) {
            send_bytes(gobj, src, 1000);    // what the dropped client throws away
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A C_TCP dropped publishes nothing more
 ***************************************************************************/
PRIVATE int ac_tx_ready(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int i = which(priv->gobj_tcp, src);
    if(i >= 0 && priv->dropped[i]) {
        test_fail(gobj, "TEST: EV_TX_READY after the drop", i, 0, 0);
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
    int n = 0;

    switch(priv->phase) {
        case PHASE_CONNECT:
            for(int i=0; i<N_CASES; i++) {
                accept_the_client(gobj, i);
                if(i == ON_CONNECT || (priv->connected[i] && (priv->fd_peer[i] >= 0 || priv->gobj_peer[i]))) {
                    n++;
                }
            }
            if(n == N_CASES) {
                priv->phase = PHASE_SETTLE;
                /*
                 *  The first read of the paused one ends, and the next is held
                 */
                if(send(priv->fd_peer[PAUSED], "p", 1, MSG_NOSIGNAL) != 1) {
                    test_fail(gobj, "TEST: the peer cannot send", PAUSED, errno, 0);
                }
                next = 200;
            }
            break;

        case PHASE_SETTLE:
            priv->phase = PHASE_DROPPED;
            priv->watchdog = start_msectimer(12000);
            priv->t_dropped = time_in_milliseconds_monotonic();
            for(int i=0; i<N_CASES; i++) {
                if(i == ON_CONNECT) {
                    gobj_start(priv->gobj_tcp[i]);
                    for(size_t sent=0; sent<cases[i].to_send; sent += cases[i].chunk) {
                        send_bytes(gobj, priv->gobj_tcp[i], cases[i].chunk);
                    }
                } else {
                    drop_the_case(gobj, i);
                }
            }
            break;

        case PHASE_DROPPED:
            accept_the_client(gobj, ON_CONNECT);
            for(int i=0; i<N_CASES; i++) {
                peer_reads(gobj, i);
                if(priv->disconnected[i] && (priv->peer_got_the_end[i] || !cases[i].peer_reads || is_cut(i))) {
                    n++;
                }
            }
            if(!priv->ended_by_hand && time_in_milliseconds_monotonic() - priv->t_dropped >= 500) {
                priv->ended_by_hand = TRUE;
                gobj_send_event(priv->gobj_tcp[PLAIN], EV_DROP, 0, gobj);
                gobj_stop(priv->gobj_tcp[STOP]);
            }
            if(n == N_CASES) {
                check_the_end(gobj);
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "TEST: the drops after tx were checked",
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
            for(int i=0; i<N_CASES; i++) {
                if(!priv->connected[i] || (priv->phase == PHASE_DROPPED &&
                        (!priv->disconnected[i] || (cases[i].peer_reads && !priv->peer_got_the_end[i] && !is_cut(i))))) {
                    test_fail(gobj, "TEST: a case did not end", i, (json_int_t)priv->received[i], (json_int_t)cases[i].to_send);
                }
            }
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
GOBJ_DEFINE_GCLASS(C_TEST15);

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
        {EV_TX_READY,           ac_tx_ready,            0},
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
PUBLIC int register_c_test15(void)
{
    return create_gclass(C_TEST15);
}
