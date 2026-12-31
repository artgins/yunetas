/****************************************************************************
 *          C_QOS0_NOT_READ.C
 *
 *          Driver of the test of max_qos0_unwritten_bytes: what the
 *          transport of a subscriber that does not read its socket holds
 *          of the QoS 0 messages forwarded to it is bounded, and a
 *          subscriber that reads loses nothing. The broker's side has
 *          max_qos0_unwritten_bytes 1000000. Three RAW MQTT 3.1.1 clients
 *          on plain sockets of this driver, read every 20 ms:
 *
 *              nr_stall    subscribes f/# (QoS 0) and does not read.
 *              nr_read     subscribes f/# (QoS 0) and reads everything.
 *              nr_pub      publishes QoS 0 messages of 1000 bytes to f/x,
 *                          100 every 20 ms, and waits while nr_read has
 *                          500 or more of them to get: nr_read reads, and
 *                          a loaded machine must not make it one that does
 *                          not.
 *
 *          1. nr_pub publishes 16000 messages (16 MB). nr_read gets the
 *             16000. The transport of nr_stall holds no more than the
 *             limit and one message; the rest was dropped, counted in
 *             msgs_dropped_qos0 of its connection, with ONE WARNING "Mqtt:
 *             the client does not read, QoS 0 messages to it past
 *             max_qos0_unwritten_bytes dropped". Nothing of nr_read was
 *             dropped.
 *          2. nr_stall reads: it gets what waited for it, and what it got
 *             plus what was dropped is the 16000.
 *          3. nr_pub publishes one more message: both get it.
 *
 *          Without the limit (the default, and up to 7.33.0) the transport
 *          of nr_stall held all that its socket did not take: about 12 MB
 *          of the 16.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <yunetas.h>
#include "c_qos0_not_read.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_PORT         18152
#define QOS0_LIMIT          1000000     // max_qos0_unwritten_bytes of the broker's side, in main_qos0_not_read.c

#define STEP_MSEC           30000       // a limit for a hang, no measure of speed
#define RX_MAX              (64*1024)
#define PAYLOAD_SIZE        1000
#define N_FLOOD             16000
#define BATCH               100         // messages in each write of nr_pub
#define MAX_BEHIND          500         // messages that nr_read can have to get: half of QOS0_LIMIT
#define PACKET_MAX          (PAYLOAD_SIZE + 16)

enum {
    CL_STALL = 0,
    CL_READ,
    CL_PUB,
    N_CLIENTS
};
PRIVATE const char *client_ids[N_CLIENTS] = {"nr_stall", "nr_read", "nr_pub"};

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    int fd;
    uint8_t rx[RX_MAX];
    size_t rx_len;
    BOOL closed;            // the broker closed it
    int connack;
    int suback;
    json_int_t publish;     // PUBLISH got
} client_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void close_clients(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type----------name-----------flag----default-----description---------*/
SDATA (DTP_POINTER,   "user_data",   0,      0,          "user data"),
SDATA (DTP_POINTER,   "subscriber",  0,      0,          "subscriber of output-events"),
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
    int step;
    uint64_t t_step;        // the deadline of the step
    uint64_t t_settle;
    BOOL failed;
    BOOL done;
    client_t cl[N_CLIENTS];
    uint8_t tx[BATCH * PACKET_MAX];     // what nr_pub is writing
    size_t tx_len;
    size_t tx_off;
    json_int_t published;   // messages of nr_pub written whole
    json_int_t to_publish;
    json_int_t dropped;     // msgs_dropped_qos0 of nr_stall after the flood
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

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    for(int i=0; i<N_CLIENTS; i++) {
        priv->cl[i].fd = -1;
    }
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    close_clients(gobj);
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

    if(!priv->done && !priv->failed) {
        /*
         *  The yuno goes (its auto-kill) and the test has not ended:
         *  nothing was checked
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: stopped before its end",
            "step",         "%d", priv->step,
            NULL
        );
    }

    clear_timeout(priv->timer);
    gobj_stop(priv->timer);
    close_clients(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->t_step = start_msectimer(STEP_MSEC);
    priv->t_settle = start_msectimer(300);     // the broker listening
    set_timeout_periodic(priv->timer, 20);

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
 *  A step did not end: say it, once, and end
 ***************************************************************************/
PRIVATE void case_failed(hgobj gobj, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->failed) {
        return;
    }
    priv->failed = TRUE;
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", what,
        "step",         "%d", priv->step,
        "published",    "%ld", (long)priv->published,
        "stall_got",    "%ld", (long)priv->cl[CL_STALL].publish,
        "read_got",     "%ld", (long)priv->cl[CL_READ].publish,
        NULL
    );
    clear_timeout(priv->timer);
    set_yuno_must_die();
}

/***************************************************************************
 *  A check of a step: an ERROR (the test fails) when it does not hold,
 *  and the test goes on, so one run shows every check that fails
 ***************************************************************************/
PRIVATE void check(hgobj gobj, BOOL ok, const char *what, json_int_t got, json_int_t expected)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", what,
            "step",         "%d", priv->step,
            "got",          "%ld", (long)got,
            "expected",     "%ld", (long)expected,
            NULL
        );
    }
}

/***************************************************************************
 *  The connection of a client in the broker: its C_PROT_MQTT2
 ***************************************************************************/
PRIVATE hgobj connection_of(hgobj gobj, const char *client_id)
{
    hgobj prot = NULL;
    json_t *jn_filter = json_pack("{s:s, s:s}",
        "__gclass_name__", "C_PROT_MQTT2",
        "client_id", client_id
    );
    json_t *dl = gobj_match_children_tree(gobj_find_service("__input_side__", TRUE), jn_filter);
    if(json_array_size(dl) != 1) {
        case_failed(gobj, "TEST: the connection of a client not found");
    } else {
        prot = (hgobj)(uintptr_t)json_integer_value(json_array_get(dl, 0));
    }
    gobj_free_iter(dl);
    return prot;
}

/***************************************************************************
 *  An integer attribute of the connection of a client, or of its transport
 *  (-1: no such connection, or no such attribute)
 ***************************************************************************/
PRIVATE json_int_t connection_attr(hgobj gobj, const char *client_id, BOOL transport, const char *attr)
{
    hgobj prot = connection_of(gobj, client_id);
    if(!prot) {
        return -1;  // Error already logged
    }
    hgobj target = transport? gobj_bottom_gobj(prot) : prot;
    if(!target || !gobj_has_attr(target, attr)) {
        return -1;
    }
    return gobj_read_integer_attr(target, attr);
}

/***************************************************************************
 *  The remaining length of a packet
 ***************************************************************************/
PRIVATE size_t put_remaining_length(uint8_t *bf, size_t remaining)
{
    size_t n = 0;
    do {
        uint8_t b = (uint8_t)(remaining % 128);
        remaining /= 128;
        if(remaining > 0) {
            b |= 0x80;
        }
        bf[n++] = b;
    } while(remaining > 0);
    return n;
}

/***************************************************************************
 *  Send a packet: its fixed header and its body
 ***************************************************************************/
PRIVATE void send_packet(hgobj gobj, client_t *cl, uint8_t type, const uint8_t *body, size_t len)
{
    uint8_t bf[512];
    size_t n = 0;
    bf[n++] = type;
    n += put_remaining_length(bf + n, len);
    if(n + len > sizeof(bf)) {
        case_failed(gobj, "TEST: packet too big");
        return;
    }
    if(len > 0) {
        memcpy(bf + n, body, len);
        n += len;
    }
    if(send(cl->fd, bf, n, MSG_NOSIGNAL) != (ssize_t)n) {
        case_failed(gobj, "TEST: cannot send a packet");
    }
}

/***************************************************************************
 *  A string of MQTT: its length and its bytes
 ***************************************************************************/
PRIVATE size_t put_string(uint8_t *bf, const char *s)
{
    size_t len = strlen(s);
    bf[0] = (uint8_t)(len >> 8);
    bf[1] = (uint8_t)(len & 0xFF);
    memcpy(bf + 2, s, len);
    return 2 + len;
}

/***************************************************************************
 *  Connect a raw client (MQTT 3.1.1, clean session) and send its CONNECT.
 *  small_rcvbuf: its socket takes little, so one that does not read stops
 *  its peer soon
 ***************************************************************************/
PRIVATE void client_connect(hgobj gobj, int idx, BOOL small_rcvbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    client_t *cl = &priv->cl[idx];

    memset(cl, 0, sizeof(*cl));
    cl->fd = socket(AF_INET, SOCK_STREAM, 0);
    if(cl->fd >= 0 && small_rcvbuf) {
        int size = 8192;
        setsockopt(cl->fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(BROKER_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if(cl->fd < 0 || connect(cl->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: cannot connect the raw client",
            "errno",        "%s", strerror(errno),
            NULL
        );
        case_failed(gobj, "TEST: cannot connect");
        return;
    }

    uint8_t body[128];
    size_t n = 0;
    n += put_string(body + n, "MQTT");
    body[n++] = 4;
    body[n++] = 0x02;                               // clean session
    body[n++] = 0x00; body[n++] = 60;               // keep alive
    n += put_string(body + n, client_ids[idx]);
    send_packet(gobj, cl, 0x10, body, n);
}

/***************************************************************************
 *  SUBSCRIBE of a filter
 ***************************************************************************/
PRIVATE void client_subscribe(hgobj gobj, client_t *cl, uint16_t mid, const char *filter, int qos)
{
    uint8_t body[128];
    size_t n = 0;
    body[n++] = (uint8_t)(mid >> 8); body[n++] = (uint8_t)(mid & 0xFF);
    n += put_string(body + n, filter);
    body[n++] = (uint8_t)qos;
    send_packet(gobj, cl, 0x82, body, n);
}

/***************************************************************************
 *  nr_pub writes: the rest of its last batch first, then a new batch of
 *  PUBLISH QoS 0 to f/x while there are messages to publish and nr_read is
 *  not behind. Its socket does not block: what it does not take goes in the
 *  next call
 ***************************************************************************/
PRIVATE void publisher_write(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    client_t *cl = &priv->cl[CL_PUB];

    if(priv->tx_off == priv->tx_len && priv->published - priv->cl[CL_READ].publish < MAX_BEHIND) {
        priv->tx_off = 0;
        priv->tx_len = 0;
        for(int i=0; i<BATCH && priv->published < priv->to_publish; i++) {
            uint8_t *bf = priv->tx + priv->tx_len;
            size_t n = 0;
            bf[n++] = 0x30;                         // PUBLISH, QoS 0
            n += put_remaining_length(bf + n, 2 + 3 + PAYLOAD_SIZE);
            n += put_string(bf + n, "f/x");
            memset(bf + n, 'x', PAYLOAD_SIZE);
            n += PAYLOAD_SIZE;
            priv->tx_len += n;
            priv->published++;
        }
    }
    if(priv->tx_off < priv->tx_len) {
        ssize_t sent = send(cl->fd, priv->tx + priv->tx_off, priv->tx_len - priv->tx_off,
            MSG_NOSIGNAL|MSG_DONTWAIT
        );
        if(sent > 0) {
            priv->tx_off += (size_t)sent;
        } else if(sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            case_failed(gobj, "TEST: nr_pub cannot write");
        }
    }
}

/***************************************************************************
 *  Read all that a client has, and count its packets
 ***************************************************************************/
PRIVATE void client_read(hgobj gobj, client_t *cl)
{
    while(cl->fd >= 0 && !cl->closed) {
        ssize_t got = recv(cl->fd, cl->rx + cl->rx_len, sizeof(cl->rx) - cl->rx_len, MSG_DONTWAIT);
        if(got < 0) {
            if(errno != EAGAIN && errno != EWOULDBLOCK) {
                cl->closed = TRUE;
            }
            break;
        }
        if(got == 0) {
            cl->closed = TRUE;
            break;
        }
        cl->rx_len += (size_t)got;

        size_t p = 0;
        while(cl->rx_len - p >= 2) {
            size_t remaining = 0, mult = 1, i = 1;
            BOOL complete = FALSE;
            while(p + i < cl->rx_len && i < 5) {
                uint8_t b = cl->rx[p + i];
                remaining += (b & 0x7F) * mult;
                mult *= 128;
                i++;
                if(!(b & 0x80)) {
                    complete = TRUE;
                    break;
                }
            }
            if(!complete || p + i + remaining > cl->rx_len) {
                break;
            }
            switch(cl->rx[p] >> 4) {
                case 2:
                    cl->connack++;
                    break;
                case 3:
                    cl->publish++;
                    break;
                case 9:
                    cl->suback++;
                    break;
                default:
                    break;
            }
            p += i + remaining;
        }
        if(p > 0) {
            memmove(cl->rx, cl->rx + p, cl->rx_len - p);
            cl->rx_len -= p;
        }
    }
}

/***************************************************************************
 *  Close the raw clients
 ***************************************************************************/
PRIVATE void close_clients(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<N_CLIENTS; i++) {
        if(priv->cl[i].fd >= 0) {
            close(priv->cl[i].fd);
            priv->cl[i].fd = -1;
        }
    }
}

/***************************************************************************
 *  The next step, with its deadline
 ***************************************************************************/
PRIVATE void next_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step++;
    priv->t_step = start_msectimer(STEP_MSEC);
}

/***************************************************************************
 *  Run the current step: each one waits for what the previous one sent
 ***************************************************************************/
PRIVATE void run_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    client_t *stall = &priv->cl[CL_STALL], *reader = &priv->cl[CL_READ], *pub = &priv->cl[CL_PUB];

    switch(priv->step) {
        case 0:
            client_connect(gobj, CL_STALL, TRUE);
            client_connect(gobj, CL_READ, FALSE);
            client_connect(gobj, CL_PUB, FALSE);
            next_step(gobj);
            break;
        case 1:
            if(stall->connack == 1 && reader->connack == 1 && pub->connack == 1) {
                client_subscribe(gobj, stall, 1, "f/#", 0);
                client_subscribe(gobj, reader, 1, "f/#", 0);
                next_step(gobj);
            }
            break;
        case 2:
            if(stall->suback == 1 && reader->suback == 1) {
                priv->to_publish = N_FLOOD;
                next_step(gobj);
            }
            break;
        case 3:
            publisher_write(gobj);
            if(reader->publish == N_FLOOD) {
                /*
                 *  nr_read has the last message, so the broker has
                 *  forwarded every one: what the transport of nr_stall
                 *  holds now is all it will hold
                 */
                json_int_t held = connection_attr(gobj, client_ids[CL_STALL], TRUE, "cur_tx_bytes");
                check(gobj, held >= 0 && held <= QOS0_LIMIT + PACKET_MAX,
                    "TEST: the transport of a subscriber that does not read holds more than max_qos0_unwritten_bytes",
                    held, QOS0_LIMIT
                );
                priv->dropped = connection_attr(gobj, client_ids[CL_STALL], FALSE, "msgs_dropped_qos0");
                check(gobj, priv->dropped > 0,
                    "TEST: no QoS 0 message to the subscriber that does not read was dropped",
                    priv->dropped, 1
                );
                json_int_t dropped_reader = connection_attr(gobj, client_ids[CL_READ], FALSE, "msgs_dropped_qos0");
                check(gobj, dropped_reader == 0,
                    "TEST: QoS 0 messages to the subscriber that reads were dropped",
                    dropped_reader, 0
                );
                next_step(gobj);
            }
            break;
        case 4:
            client_read(gobj, stall);
            if(connection_attr(gobj, client_ids[CL_STALL], TRUE, "cur_tx_bytes") == 0 &&
                    stall->publish + (priv->dropped > 0? priv->dropped : 0) >= N_FLOOD) {
                check(gobj, stall->publish + priv->dropped == N_FLOOD,
                    "TEST: what the subscriber that did not read got, plus what was dropped, is not what was published",
                    stall->publish + priv->dropped, N_FLOOD
                );
                priv->to_publish = N_FLOOD + 1;
                next_step(gobj);
            }
            break;
        case 5:
            publisher_write(gobj);
            client_read(gobj, stall);
            if(reader->publish == N_FLOOD + 1 && stall->publish + priv->dropped == N_FLOOD + 1) {
                json_int_t dropped = connection_attr(gobj, client_ids[CL_STALL], FALSE, "msgs_dropped_qos0");
                check(gobj, dropped == priv->dropped,
                    "TEST: a QoS 0 message to a subscriber that reads again was dropped",
                    dropped, priv->dropped
                );
                priv->step = 99;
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
 *  Every 20 ms: read the clients that read, and run the step
 ***************************************************************************/
PRIVATE int ac_timeout_periodic(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->failed || priv->done) {
        KW_DECREF(kw)
        return 0;
    }

    client_read(gobj, &priv->cl[CL_READ]);
    client_read(gobj, &priv->cl[CL_PUB]);
    if(priv->step <= 2) {
        client_read(gobj, &priv->cl[CL_STALL]);     // its CONNACK and its SUBACK
    }

    if(priv->step == 99) {
        priv->done = TRUE;
        clear_timeout(priv->timer);
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: QoS 0 to a subscriber that does not read done",
            "dropped",      "%ld", (long)priv->dropped,
            "stall_got",    "%ld", (long)priv->cl[CL_STALL].publish,
            NULL
        );
        set_yuno_must_die();
    } else if(test_msectimer(priv->t_step)) {
        case_failed(gobj, "TEST: a step did not end");
    } else if(priv->step > 0 || test_msectimer(priv->t_settle)) {
        run_step(gobj);     // the first step waits for the broker to listen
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
GOBJ_DEFINE_GCLASS(C_QOS0_NOT_READ);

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
        {EV_TIMEOUT_PERIODIC,   ac_timeout_periodic,0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT_PERIODIC,   0},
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
PUBLIC int register_c_qos0_not_read(void)
{
    return create_gclass(C_QOS0_NOT_READ);
}
