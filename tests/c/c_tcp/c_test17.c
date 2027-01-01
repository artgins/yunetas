/***********************************************************************
 *          C_TEST17.C
 *
 *          A class to test C_TCP: the end of a connection that its peer
 *          ended first, when that end is lost on its way.
 *
 *          The peer closes only its sending side (shutdown(SHUT_WR)) and
 *          waits for the end of the other, as `nc` does, or a client of
 *          HTTP that said all it had to say. The C_TCP answers with the end
 *          of its own side and closes its socket at once. What it sent last
 *          can be lost in the network, or not go out yet because the kernel
 *          is short of memory: somebody must send it again.
 *
 *          The peers are raw sockets of the test, each with a filter that
 *          throws away every segment with data or with the end (PSH, FIN),
 *          as a network that loses them, for LOST_MS. Then the filter goes,
 *          and the peer must get what was sent to it, and the END of the
 *          connection: not a reset, and not a wait for ever. The gobj waits
 *          for nothing: its EV_DISCONNECTED comes while all is still lost.
 *
 *          The cases, all at once, each a connection of its own:
 *
 *              END         a clisrv with nothing to send
 *              LAST_DATA   the peer sends its request and ends its side, and
 *                          the host answers 1000 bytes in its EV_RX_DATA
 *              DESTROYED   the host stops and destroys the clisrv in the
 *                          turn where the peer ends its side: the socket is
 *                          closed by the destroy
 *              CLIENT      a client is sent 1000 bytes and dropped with
 *                          "after_tx": its side ends first, and the peer
 *                          ends its own before it gets that
 *              GONE        as END, and the filter stays: the kernel keeps
 *                          the socket, and no more than `timeout_stop_tx`
 *              NOT_READ    no filter, and the clisrv sent 2 MB that its peer
 *                          does not read: most of it never went out. The
 *                          kernel does not keep that: the peer gets a reset
 *
 *          Up to 7.46.0 the socket was freed at its close, in silence, and
 *          nobody sent its last segments again: the peer waited for ever
 *          (client), or got a reset for its own end, if that was not
 *          acknowledged yet (the others).
 *
 *          A filter of a TCP socket needs a permission in some kernels: see
 *          run_test17.sh.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <linux/filter.h>
#include "c_test17.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define MB              (1024*1024)
#define PEER_RCVBUF     (64*1024)
#define LOST_MS         300         // the filters stay this long after the last end of a gobj
#define GONE_STOP_TX    3000        // timeout_stop_tx of GONE
#define GONE_MAX_MS     9000        // the kernel gives the socket of GONE up before

enum {
    END = 0,
    LAST_DATA,
    DESTROYED,
    CLIENT,
    GONE,
    NOT_READ,
    N_CASES
};

enum {
    PHASE_CONNECT = 0,      // the connection of the client, polled
    PHASE_ENDED,            // every peer ended its side, and gets nothing
    PHASE_LOST,             // every gobj ended
    PHASE_BACK,             // the filters are gone
    PHASE_END
};

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    const char *name;
    BOOL client;            // the C_TCP under test is a client, else a clisrv
    size_t to_receive;      // by the peer. NOT_READ: less than this
    int timeout_stop_tx;
} case_t;

PRIVATE const case_t cases[N_CASES] = {
/*   name            client  to_receive  stop_tx */
    {"end",          FALSE,  0,          10000},
    {"last_data",    FALSE,  1000,       10000},
    {"destroyed",    FALSE,  0,          10000},
    {"client",       TRUE,   1000,       10000},
    {"gone",         FALSE,  0,          GONE_STOP_TX},
    {"not_read",     FALSE,  2*MB,       10000},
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
    int fd_peer[N_CASES];           // a raw peer
    int fd_listen[N_CASES];
    unsigned port_peer[N_CASES];
    unsigned port_tcp[N_CASES];     // of the C_TCP under test
    BOOL connected[N_CASES];
    BOOL disconnected[N_CASES];
    BOOL peer_got_the_end[N_CASES];
    size_t received[N_CASES];       // by the peer
    int phase;
    uint64_t t_phase;               // time_in_milliseconds_monotonic() of the start of the phase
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
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", what,
        "case",         "%s", cases[i].name,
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

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t addrlen = sizeof(addr);
    int rcvbuf = PEER_RCVBUF;

    priv->fd_listen[i] = socket(AF_INET, SOCK_STREAM, 0);
    if(priv->fd_listen[i] < 0 ||
            bind(priv->fd_listen[i], (struct sockaddr *)&addr, sizeof(addr))<0 ||
            listen(priv->fd_listen[i], 4)<0 ||
            getsockname(priv->fd_listen[i], (struct sockaddr *)&addr, &addrlen)<0) {
        test_fail(gobj, "TEST: cannot create the listener", i, errno, 0);
        return;
    }

    json_t *kw = json_pack("{s:i}",
        "timeout_stop_tx", cases[i].timeout_stop_tx
    );

    if(cases[i].client) {
        char url[64];
        snprintf(url, sizeof(url), "tcp://127.0.0.1:%d", (int)ntohs(addr.sin_port));
        json_object_set_new(kw, "url", json_string(url));
        json_object_set_new(kw, "timeout_between_connections", json_integer(-1));
        json_object_set_new(kw, "timeout_linger", json_integer(20000));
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
        set_tcp_socket_options(fd, 0);      // as the accept of C_TCP_S
        json_object_set_new(kw, "__clisrv__", json_true());
        json_object_set_new(kw, "fd_clisrv", json_integer(fd));
    }
    priv->gobj_tcp[i] = gobj_create(cases[i].name, C_TCP, kw, gobj);
}

/***************************************************************************
 *  The peer of the client
 ***************************************************************************/
PRIVATE void accept_the_client(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!cases[i].client || priv->fd_peer[i] >= 0) {
        return;
    }
    fd_set set;
    FD_ZERO(&set);
    FD_SET(priv->fd_listen[i], &set);
    struct timeval now = {0, 0};
    if(select(priv->fd_listen[i]+1, &set, NULL, NULL, &now) <= 0) {
        return;     // not yet
    }
    priv->fd_peer[i] = accept4(priv->fd_listen[i], NULL, NULL, SOCK_NONBLOCK);
    if(priv->fd_peer[i] < 0) {
        test_fail(gobj, "TEST: cannot accept the client", i, errno, 0);
    }
}

/***************************************************************************
 *  From now on the network loses every segment to the peer with data or
 *  with the end of the connection. A filter of a TCP socket sees the
 *  segment from its TCP header: the flags are its byte 13
 ***************************************************************************/
PRIVATE void lose_what_comes(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    struct sock_filter code[] = {
        BPF_STMT(BPF_LD|BPF_B|BPF_ABS, 13),
        BPF_JUMP(BPF_JMP|BPF_JSET|BPF_K, 0x01|0x08, 0, 1),      // FIN, PSH
        BPF_STMT(BPF_RET|BPF_K, 0),
        BPF_STMT(BPF_RET|BPF_K, 0xFFFFFFFF),
    };
    struct sock_fprog filter = {
        .len = sizeof(code)/sizeof(code[0]),
        .filter = code
    };
    if(setsockopt(priv->fd_peer[i], SOL_SOCKET, SO_ATTACH_FILTER, &filter, sizeof(filter)) < 0) {
        test_fail(gobj, "TEST: cannot attach the filter", i, errno, 0);
    }
}

PRIVATE void lose_no_more(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int dummy = 0;

    if(setsockopt(priv->fd_peer[i], SOL_SOCKET, SO_DETACH_FILTER, &dummy, sizeof(dummy)) < 0) {
        test_fail(gobj, "TEST: cannot detach the filter", i, errno, 0);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int send_bytes(hgobj gobj, hgobj gobj_tcp, size_t len)
{
    char block[16*1024];
    memset(block, 'x', sizeof(block));

    gbuffer_t *gbuf = gbuffer_create(len, len);
    for(size_t left=len; left>0; left -= MIN(left, sizeof(block))) {
        gbuffer_append(gbuf, block, MIN(left, sizeof(block)));
    }
    return gobj_send_event(
        gobj_tcp,
        EV_TX_DATA,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),    // the kw owns it
        gobj
    );
}

/***************************************************************************
 *  The peer ends its side, and gets nothing of what comes
 ***************************************************************************/
PRIVATE void end_the_peer(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(i == NOT_READ) {
        send_bytes(gobj, priv->gobj_tcp[i], cases[i].to_receive);
        return;     // the peer ends its side later, when the kernel took it all
    }

    lose_what_comes(gobj, i);

    if(i == LAST_DATA) {
        if(send(priv->fd_peer[i], "request", 7, MSG_NOSIGNAL) != 7) {
            test_fail(gobj, "TEST: the peer cannot send", i, errno, 0);
        }
    }
    if(i == CLIENT) {
        send_bytes(gobj, priv->gobj_tcp[i], cases[i].to_receive);
        gobj_send_event(priv->gobj_tcp[i], EV_DROP, json_pack("{s:b}", "after_tx", 1), gobj);
        return;     // the peer ends its side later, when this one has ended
    }

    if(shutdown(priv->fd_peer[i], SHUT_WR) < 0) {
        test_fail(gobj, "TEST: the peer cannot end its side", i, errno, 0);
    }

    if(i == DESTROYED) {
        gobj_stop(priv->gobj_tcp[i]);
        EXEC_AND_RESET(gobj_destroy, priv->gobj_tcp[i])
        priv->disconnected[i] = TRUE;
    }
}

/***************************************************************************
 *  A peer reads its bytes, then the end of the connection, never a reset
 ***************************************************************************/
PRIVATE void peer_reads(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char data[2000];

    while(!priv->peer_got_the_end[i]) {
        ssize_t n = recv(priv->fd_peer[i], data, sizeof(data), MSG_DONTWAIT);
        if(n > 0) {
            priv->received[i] += (size_t)n;
            continue;
        }
        if(n == 0) {
            priv->peer_got_the_end[i] = TRUE;
            if(priv->received[i] != cases[i].to_receive) {
                test_fail(gobj, "TEST: the end came before all that was sent", i,
                    (json_int_t)priv->received[i], (json_int_t)cases[i].to_receive
                );
            }
        } else if(errno != EAGAIN && errno != EWOULDBLOCK) {
            priv->peer_got_the_end[i] = TRUE;
            if(i != NOT_READ) {
                test_fail(gobj, "TEST: the peer got a reset, not the end", i, errno, 0);
            } else if(priv->received[i] >= cases[i].to_receive) {
                test_fail(gobj, "TEST: the peer got what it did not read", i,
                    (json_int_t)priv->received[i], (json_int_t)cases[i].to_receive
                );
            }
        }
        break;
    }
}

/***************************************************************************
 *  The ports of a connection, asked while it is up
 ***************************************************************************/
PRIVATE void save_the_ports(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    struct sockaddr_in peer;
    struct sockaddr_in other;
    socklen_t len_peer = sizeof(peer);
    socklen_t len_other = sizeof(other);
    if(getsockname(priv->fd_peer[i], (struct sockaddr *)&peer, &len_peer) < 0 ||
            getpeername(priv->fd_peer[i], (struct sockaddr *)&other, &len_other) < 0) {
        test_fail(gobj, "TEST: no address of the peer", i, errno, 0);
        return;
    }
    priv->port_peer[i] = ntohs(peer.sin_port);
    priv->port_tcp[i] = ntohs(other.sin_port);
}

/***************************************************************************
 *  The state in the kernel of the socket that is on the other side of the
 *  peer, 0 if there is none (see TCP_LAST_ACK... in <netinet/tcp.h>)
 ***************************************************************************/
PRIVATE int state_of_the_other_side(hgobj gobj, int i)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    FILE *file = fopen("/proc/net/tcp", "r");
    if(!file) {
        test_fail(gobj, "TEST: cannot read /proc/net/tcp", i, errno, 0);
        return 0;
    }
    int state = 0;
    char line[512];
    while(fgets(line, sizeof(line), file)) {
        unsigned local_port, remote_port, st;
        if(sscanf(line, " %*d: %*x:%x %*x:%x %x", &local_port, &remote_port, &st) == 3 &&
                local_port == priv->port_tcp[i] && remote_port == priv->port_peer[i]) {
            state = (int)st;
            break;
        }
    }
    fclose(file);
    return state;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void start_phase(hgobj gobj, int phase, int max_ms)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->phase = phase;
    priv->t_phase = time_in_milliseconds_monotonic();
    priv->watchdog = start_msectimer(max_ms);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int which(hgobj gobj, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<N_CASES; i++) {
        if(src == priv->gobj_tcp[i]) {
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

    int i = which(gobj, src);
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

    int i = which(gobj, src);
    if(i >= 0) {
        if(priv->phase != PHASE_ENDED || priv->disconnected[i]) {
            test_fail(gobj, "TEST: an EV_DISCONNECTED out of its time", i, priv->phase, PHASE_ENDED);
        }
        priv->disconnected[i] = TRUE;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The request of LAST_DATA: answered here, before the end of the peer is read
 ***************************************************************************/
PRIVATE int ac_rx_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    int i = which(gobj, src);
    if(i == LAST_DATA) {
        send_bytes(gobj, src, cases[i].to_receive);
    } else {
        test_fail(gobj, "TEST: data of nobody", i<0? 0 : i, 0, 0);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  NOT_READ: the kernel took the 2 MB
 ***************************************************************************/
PRIVATE int ac_tx_ready(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(which(gobj, src) == NOT_READ) {
        shutdown(priv->fd_peer[NOT_READ], SHUT_WR);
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
    json_int_t elapsed = (json_int_t)(time_in_milliseconds_monotonic() - priv->t_phase);
    int n = 0;

    switch(priv->phase) {
        case PHASE_CONNECT:
            for(int i=0; i<N_CASES; i++) {
                accept_the_client(gobj, i);
                if(priv->connected[i] && priv->fd_peer[i] >= 0) {
                    n++;
                }
            }
            if(n == N_CASES) {
                start_phase(gobj, PHASE_ENDED, 5000);
                for(int i=0; i<N_CASES; i++) {
                    save_the_ports(gobj, i);
                    end_the_peer(gobj, i);
                }
            }
            break;

        case PHASE_ENDED:
            /*
             *  The client ended its side (FIN_WAIT_1, its end is not
             *  acknowledged): now its peer ends its own
             */
            if(!priv->disconnected[CLIENT] && state_of_the_other_side(gobj, CLIENT) == TCP_FIN_WAIT1) {
                shutdown(priv->fd_peer[CLIENT], SHUT_WR);
            }
            for(int i=0; i<N_CASES; i++) {
                if(priv->disconnected[i]) {
                    n++;
                }
            }
            if(n == N_CASES) {
                start_phase(gobj, PHASE_LOST, 3000);
            }
            break;

        case PHASE_LOST:
            if(elapsed >= LOST_MS) {
                int state = state_of_the_other_side(gobj, GONE);
                if(state != TCP_LAST_ACK) {
                    test_fail(gobj, "TEST: nobody sends the end again", GONE, state, TCP_LAST_ACK);
                }
                state = state_of_the_other_side(gobj, NOT_READ);
                if(state != 0) {
                    test_fail(gobj, "TEST: the kernel keeps what the peer does not read", NOT_READ, state, 0);
                }
                start_phase(gobj, PHASE_BACK, 10000);
                for(int i=0; i<N_CASES; i++) {
                    if(i != GONE && i != NOT_READ) {
                        lose_no_more(gobj, i);
                    }
                }
            }
            break;

        case PHASE_BACK:
            for(int i=0; i<N_CASES; i++) {
                if(i != GONE) {
                    peer_reads(gobj, i);
                } else if(!priv->peer_got_the_end[i] && state_of_the_other_side(gobj, i) == 0) {
                    priv->peer_got_the_end[i] = TRUE;
                    if(elapsed > GONE_MAX_MS) {
                        test_fail(gobj, "TEST: the kernel kept the socket too long", i, elapsed, GONE_MAX_MS);
                    }
                }
                if(priv->peer_got_the_end[i]) {
                    n++;
                }
            }
            if(n == N_CASES) {
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "TEST: the ends of the connections were checked",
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
                if(!priv->connected[i] ||
                        (priv->phase == PHASE_ENDED && !priv->disconnected[i]) ||
                        (priv->phase == PHASE_BACK && !priv->peer_got_the_end[i])) {
                    test_fail(gobj, "TEST: a case did not end", i, (json_int_t)priv->received[i], (json_int_t)cases[i].to_receive);
                }
            }
            priv->phase = PHASE_END;
            set_yuno_must_die();
        } else {
            set_timeout0(priv->timer, 20);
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
GOBJ_DEFINE_GCLASS(C_TEST17);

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
PUBLIC int register_c_test17(void)
{
    return create_gclass(C_TEST17);
}
