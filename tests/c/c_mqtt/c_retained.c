/****************************************************************************
 *          C_RETAINED.C
 *
 *          Driver of the test of what a SUBSCRIBE gets of the retained
 *          messages of the broker: which ones, in which order, with which
 *          QoS, flag and properties. It pins the behaviour, so a change of
 *          how the broker FINDS them cannot change what it delivers. The
 *          clients are RAW plain sockets of this driver that write the MQTT
 *          packets by hand and read every 20 ms.
 *
 *          A script of steps (see `script`). A publisher (MQTT 5) stores
 *          retained messages; then, for each filter, a new client
 *          subscribes and sends a PINGREQ: what it got before the PINGRESP
 *          must be the list of the step, entry by entry and in its order.
 *
 *              - a filter without wildcards gets its topic, and only it;
 *              - `+` takes one level, `#` the rest and the parent level
 *                (`r/#` gets `r`); `r/a/` and `/r` are topics of their own;
 *              - the order is the one the messages were first stored in;
 *              - a filter that starts with a wildcard gets no topic that
 *                starts with `$` [MQTT-4.7.2-1]; `$foo/#` gets them;
 *              - `$SYS` topics are not stored;
 *              - a shared subscription gets no retained message;
 *              - the message goes with the retain flag, and with the lower
 *                of its QoS and the one of the subscription;
 *              - MQTT 3.1.1 gets them at every SUBSCRIBE, and so does MQTT 5
 *                with Retain Handling 0; with 1, only when the subscription
 *                is new; with 2, never; the Subscription Identifier goes in
 *                each one;
 *              - two filters of one SUBSCRIBE get theirs one after the
 *                other, a topic of both twice;
 *              - an empty payload deletes the message, a new payload
 *                replaces it in its place;
 *              - a message past its Message Expiry Interval is not sent,
 *                and before it goes with the interval that is left;
 *              - a topic `$share/<group>/<topic>` published as retained is
 *                delivered to a subscription of `<topic>`, of `+` and of
 *                `#`: the broker reads a published topic as it reads a
 *                filter, live and retained alike. Pinned as it is, not as
 *                it should be.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <yunetas.h>
#include "c_retained.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_PORT         18140

#define STEP_MSEC           5000        // a step that takes longer failed
#define RX_MAX              (16*1024)
#define MAX_ENTRIES         16
#define ENTRY_SIZE          96

#define RH_NEW              0x10        // Retain Handling 1, in the options of a filter
#define RH_NEVER            0x20        // Retain Handling 2

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    int fd;
    int version;
    uint8_t rx[RX_MAX];
    size_t rx_len;
    BOOL closed;            // the broker closed it
    int connack;
    int suback;
    int pingresp;
    int n_entries;          // the PUBLISHes received, as "<topic>=<payload> q<qos> r<retain>[ id<n>][ exp]"
    char entries[MAX_ENTRIES][ENTRY_SIZE];
} client_t;

typedef enum {
    OP_PUB = 1,     // the publisher stores (or deletes) a retained message
    OP_SUB,         // a new client subscribes: what it gets
    OP_SUB_AGAIN,   // the same client subscribes again: what it gets now
    OP_SLEEP,
    OP_END
} op_type_t;

typedef struct {
    op_type_t op;
    int version;            // OP_SUB: 4 or 5
    const char *a;          // OP_PUB: topic. OP_SUB: filter
    const char *b;          // OP_PUB: payload ("" deletes). OP_SUB: a second filter, or NULL
    int qos;
    int option;             // OP_PUB: Message Expiry Interval, 0 none. OP_SUB: RH_NEW, RH_NEVER
    int n;                  // OP_SUB: Subscription Identifier, 0 none. OP_SLEEP: msec
    const char *expect[MAX_ENTRIES];
} op_t;

/***************************************************************************
 *              The script
 ***************************************************************************/
PRIVATE const op_t script[] = {
    {OP_PUB, 0, "r/a/1",        "A1",   0, 0, 0, {0}},
    {OP_PUB, 0, "r/a/2",        "A2",   1, 0, 0, {0}},
    {OP_PUB, 0, "r/b/1",        "B1",   2, 0, 0, {0}},
    {OP_PUB, 0, "r/b/1/x",      "B1X",  0, 0, 0, {0}},
    {OP_PUB, 0, "r",            "R",    0, 0, 0, {0}},
    {OP_PUB, 0, "/r",           "SR",   0, 0, 0, {0}},
    {OP_PUB, 0, "r/a/",         "AS",   0, 0, 0, {0}},
    {OP_PUB, 0, "$foo/x",       "FX",   0, 0, 0, {0}},
    {OP_PUB, 0, "other",        "O",    0, 0, 0, {0}},
    {OP_PUB, 0, "$SYS/x",       "SYS",  0, 0, 0, {0}},
    {OP_PUB, 0, "$share/g/q",   "SQ",   0, 0, 0, {0}},

    {OP_SUB, 4, "r/a/1",        NULL,   0, 0, 0, {"r/a/1=A1 q0 r1"}},
    {OP_SUB_AGAIN, 4, "r/a/1",  NULL,   0, 0, 0, {"r/a/1=A1 q0 r1"}},
    {OP_SUB, 4, "r/a/3",        NULL,   0, 0, 0, {0}},
    {OP_SUB, 4, "r/+/1",        NULL,   2, 0, 0, {"r/a/1=A1 q0 r1", "r/b/1=B1 q2 r1"}},
    {OP_SUB, 4, "r/+",          NULL,   0, 0, 0, {0}},
    {OP_SUB, 4, "r/a/+",        NULL,   0, 0, 0, {"r/a/1=A1 q0 r1", "r/a/2=A2 q0 r1", "r/a/=AS q0 r1"}},
    {OP_SUB, 4, "r/#",          NULL,   1, 0, 0, {
        "r/a/1=A1 q0 r1", "r/a/2=A2 q1 r1", "r/b/1=B1 q1 r1", "r/b/1/x=B1X q0 r1", "r=R q0 r1", "r/a/=AS q0 r1"
    }},
    {OP_SUB, 4, "#",            NULL,   0, 0, 0, {
        "r/a/1=A1 q0 r1", "r/a/2=A2 q0 r1", "r/b/1=B1 q0 r1", "r/b/1/x=B1X q0 r1", "r=R q0 r1",
        "/r=SR q0 r1", "r/a/=AS q0 r1", "other=O q0 r1", "$share/g/q=SQ q0 r1"
    }},
    {OP_SUB, 4, "+",            NULL,   0, 0, 0, {"r=R q0 r1", "other=O q0 r1", "$share/g/q=SQ q0 r1"}},
    {OP_SUB, 4, "+/x",          NULL,   0, 0, 0, {0}},
    {OP_SUB, 4, "+/r",          NULL,   0, 0, 0, {"/r=SR q0 r1"}},
    {OP_SUB, 4, "$foo/#",       NULL,   0, 0, 0, {"$foo/x=FX q0 r1"}},
    {OP_SUB, 4, "$foo/x",       NULL,   0, 0, 0, {"$foo/x=FX q0 r1"}},
    {OP_SUB, 4, "$SYS/#",       NULL,   0, 0, 0, {0}},
    {OP_SUB, 4, "$share/g/r/#", NULL,   0, 0, 0, {0}},
    {OP_SUB, 4, "q",            NULL,   0, 0, 0, {"$share/g/q=SQ q0 r1"}},
    {OP_SUB, 4, "r/a/1",        "r/a/+",0, 0, 0, {
        "r/a/1=A1 q0 r1", "r/a/1=A1 q0 r1", "r/a/2=A2 q0 r1", "r/a/=AS q0 r1"
    }},

    {OP_SUB, 5, "r/a/+",        NULL,   1, 0, 7, {
        "r/a/1=A1 q0 r1 id7", "r/a/2=A2 q1 r1 id7", "r/a/=AS q0 r1 id7"
    }},
    {OP_SUB_AGAIN, 5, "r/a/+",  NULL,   1, 0, 0, {"r/a/1=A1 q0 r1", "r/a/2=A2 q1 r1", "r/a/=AS q0 r1"}},
    {OP_SUB, 5, "r/a/1",        NULL,   0, RH_NEW, 0, {"r/a/1=A1 q0 r1"}},
    {OP_SUB_AGAIN, 5, "r/a/1",  NULL,   0, RH_NEW, 0, {0}},
    {OP_SUB, 5, "r/#",          NULL,   0, RH_NEVER, 0, {0}},

    {OP_PUB, 0, "r/b/1",        "",     0, 0, 0, {0}},     // deleted
    {OP_PUB, 0, "r/a/1",        "A1bis",1, 0, 0, {0}},     // replaced
    {OP_PUB, 0, "nothing",      "",     0, 0, 0, {0}},     // a delete of nothing
    {OP_SUB, 4, "r/+/1",        NULL,   1, 0, 0, {"r/a/1=A1bis q1 r1"}},
    {OP_SUB, 4, "r/#",          NULL,   0, 0, 0, {
        "r/a/1=A1bis q0 r1", "r/a/2=A2 q0 r1", "r/b/1/x=B1X q0 r1", "r=R q0 r1", "r/a/=AS q0 r1"
    }},

    {OP_PUB, 0, "e/1",          "E1",   0, 2, 0, {0}},     // expires in 2 s
    {OP_SUB, 5, "e/#",          NULL,   0, 0, 0, {"e/1=E1 q0 r1 exp"}},
    {OP_SLEEP, 0, NULL,         NULL,   0, 0, 3300, {0}},
    {OP_SUB, 5, "e/#",          NULL,   0, 0, 0, {0}},
    {OP_SUB, 4, "#",            NULL,   0, 0, 0, {
        "r/a/1=A1bis q0 r1", "r/a/2=A2 q0 r1", "r/b/1/x=B1X q0 r1", "r=R q0 r1",
        "/r=SR q0 r1", "r/a/=AS q0 r1", "other=O q0 r1", "$share/g/q=SQ q0 r1"
    }},

    {OP_END, 0, NULL, NULL, 0, 0, 0, {0}}
};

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
    int step;               // index in the script
    int phase;              // of the step
    uint64_t t_step;        // the deadline of the step
    uint64_t t_settle;
    BOOL failed;
    BOOL done;              // the script reached its end
    uint16_t mid;
    int pings;              // PINGREQs the client of the step has sent
    client_t pub;
    client_t sub;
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
    priv->pub.fd = -1;
    priv->sub.fd = -1;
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

    if(!priv->done) {
        /*
         *  The auto kill of the main, before the end of the script:
         *  without this, a test that checked nothing would end with no
         *  error
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: stopped before its end",
            "step",         "%d", priv->step,
            "phase",        "%d", priv->phase,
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
        "phase",        "%d", priv->phase,
        "pub_connack",  "%d", priv->pub.connack,
        "pub_pingresp", "%d", priv->pub.pingresp,
        "sub_connack",  "%d", priv->sub.connack,
        "sub_suback",   "%d", priv->sub.suback,
        "sub_pingresp", "%d", priv->sub.pingresp,
        NULL
    );
    clear_timeout(priv->timer);
    set_yuno_must_die();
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
 *  Connect a raw client and send its CONNECT, clean session / Clean Start
 ***************************************************************************/
PRIVATE void client_connect(hgobj gobj, client_t *cl, int version, const char *client_id)
{
    if(cl->fd >= 0) {
        close(cl->fd);
    }
    memset(cl, 0, sizeof(*cl));
    cl->version = version;
    cl->fd = socket(AF_INET, SOCK_STREAM, 0);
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
    body[n++] = (uint8_t)version;
    body[n++] = 0x02;                               // clean session / clean start
    body[n++] = 0x00; body[n++] = 60;               // keep alive
    if(version == 5) {
        body[n++] = 0;                              // properties
    }
    n += put_string(body + n, client_id);
    send_packet(gobj, cl, 0x10, body, n);
}

/***************************************************************************
 *  PUBLISH with the retain flag (MQTT 5): Message Expiry Interval, 0 none
 ***************************************************************************/
PRIVATE void client_publish_retained(
    hgobj gobj,
    client_t *cl,
    uint16_t mid,
    const char *topic,
    const char *payload,
    int qos,
    int expiry
) {
    uint8_t body[256];
    size_t n = 0;
    n += put_string(body + n, topic);
    if(qos > 0) {
        body[n++] = (uint8_t)(mid >> 8); body[n++] = (uint8_t)(mid & 0xFF);
    }
    if(expiry > 0) {
        body[n++] = 5;                              // properties
        body[n++] = 0x02;                           // Message Expiry Interval
        body[n++] = (uint8_t)(expiry >> 24); body[n++] = (uint8_t)(expiry >> 16);
        body[n++] = (uint8_t)(expiry >> 8);  body[n++] = (uint8_t)(expiry & 0xFF);
    } else {
        body[n++] = 0;
    }
    size_t len = strlen(payload);
    memcpy(body + n, payload, len); n += len;
    send_packet(gobj, cl, (uint8_t)(0x30 | (qos << 1) | 0x01), body, n);
}

/***************************************************************************
 *  PUBREL of a QoS 2 PUBLISH (MQTT 5 accepts the short form)
 ***************************************************************************/
PRIVATE void client_pubrel(hgobj gobj, client_t *cl, uint16_t mid)
{
    uint8_t body[2];
    body[0] = (uint8_t)(mid >> 8); body[1] = (uint8_t)(mid & 0xFF);
    send_packet(gobj, cl, 0x62, body, sizeof(body));
}

/***************************************************************************
 *  SUBSCRIBE of one or two filters with one QoS, the options of MQTT 5
 *  (Retain Handling) and a Subscription Identifier (0 none)
 ***************************************************************************/
PRIVATE void client_subscribe(
    hgobj gobj,
    client_t *cl,
    uint16_t mid,
    const char *filter1,
    const char *filter2,
    int qos,
    int option,
    int identifier
) {
    uint8_t body[384];
    size_t n = 0;
    body[n++] = (uint8_t)(mid >> 8); body[n++] = (uint8_t)(mid & 0xFF);
    if(cl->version == 5) {
        if(identifier > 0) {
            body[n++] = 2;                          // properties
            body[n++] = 0x0B;                       // Subscription Identifier
            body[n++] = (uint8_t)identifier;        // under 128: one byte
        } else {
            body[n++] = 0;
        }
    }
    n += put_string(body + n, filter1);
    body[n++] = (uint8_t)(qos | ((cl->version == 5)? option : 0));
    if(filter2) {
        n += put_string(body + n, filter2);
        body[n++] = (uint8_t)(qos | ((cl->version == 5)? option : 0));
    }
    send_packet(gobj, cl, 0x82, body, n);
}

/***************************************************************************
 *  PINGREQ: its PINGRESP comes after everything the broker wrote before
 ***************************************************************************/
PRIVATE void client_ping(hgobj gobj, client_t *cl)
{
    send_packet(gobj, cl, 0xC0, NULL, 0);
}

/***************************************************************************
 *  A PUBLISH a client received, as a line: "<topic>=<payload> q<qos>
 *  r<retain>[ id<n>][ exp]" (id: Subscription Identifier, exp: it has a
 *  Message Expiry Interval, above 0 and not above 2)
 ***************************************************************************/
PRIVATE void client_take_publish(hgobj gobj, client_t *cl, uint8_t header, const uint8_t *body, size_t len)
{
    int qos = (header >> 1) & 0x03;
    int retain = header & 0x01;
    char extra[32] = "";
    size_t p = 0;

    if(len < 2) {
        case_failed(gobj, "TEST: short PUBLISH");
        return;
    }
    size_t tlen = ((size_t)body[0] << 8) | body[1];
    p = 2 + tlen;
    if(qos > 0) {
        p += 2;
    }
    if(p > len) {
        case_failed(gobj, "TEST: short PUBLISH");
        return;
    }
    if(cl->version == 5) {
        if(p >= len) {
            case_failed(gobj, "TEST: PUBLISH without properties");
            return;
        }
        size_t plen = body[p++];                    // under 128 in this test
        size_t end = p + plen;
        if(end > len) {
            case_failed(gobj, "TEST: short properties");
            return;
        }
        while(p < end) {
            uint8_t id = body[p++];
            if(id == 0x0B && p < end) {             // Subscription Identifier
                snprintf(extra + strlen(extra), sizeof(extra) - strlen(extra), " id%d", (int)body[p]);
                p += 1;
            } else if(id == 0x02 && p + 4 <= end) { // Message Expiry Interval
                uint32_t v = ((uint32_t)body[p] << 24) | ((uint32_t)body[p+1] << 16) |
                    ((uint32_t)body[p+2] << 8) | body[p+3];
                snprintf(extra + strlen(extra), sizeof(extra) - strlen(extra),
                    (v > 0 && v <= 2)? " exp" : " exp?"
                );
                p += 4;
            } else {
                case_failed(gobj, "TEST: property not expected in a PUBLISH");
                return;
            }
        }
        p = end;
    }
    if(cl->n_entries >= MAX_ENTRIES) {
        case_failed(gobj, "TEST: too many PUBLISHes");
        return;
    }
    snprintf(cl->entries[cl->n_entries], ENTRY_SIZE, "%.*s=%.*s q%d r%d%s",
        (int)tlen, (const char *)body + 2,
        (int)(len - p), (const char *)body + p,
        qos, retain, extra
    );
    cl->n_entries++;
}

/***************************************************************************
 *  Read what a client has, and take its packets
 ***************************************************************************/
PRIVATE void client_read(hgobj gobj, client_t *cl)
{
    if(cl->fd < 0 || cl->closed) {
        return;
    }
    while(cl->rx_len < sizeof(cl->rx)) {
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
    }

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
        uint8_t *body = cl->rx + p + i;
        switch(cl->rx[p] >> 4) {
            case 2:
                cl->connack++;
                break;
            case 3:
                client_take_publish(gobj, cl, cl->rx[p], body, remaining);
                break;
            case 5:     // PUBREC of the publisher's QoS 2: release it
                if(remaining >= 2) {
                    client_pubrel(gobj, cl, (uint16_t)((body[0] << 8) | body[1]));
                }
                break;
            case 9:
                cl->suback++;
                break;
            case 13:
                cl->pingresp++;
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

/***************************************************************************
 *  Close the raw clients
 ***************************************************************************/
PRIVATE void close_clients(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->pub.fd >= 0) {
        close(priv->pub.fd);
        priv->pub.fd = -1;
    }
    if(priv->sub.fd >= 0) {
        close(priv->sub.fd);
        priv->sub.fd = -1;
    }
}

/***************************************************************************
 *  What the subscriber of the step got is the list of the step: an ERROR
 *  for each difference (the test fails), and the test goes on
 ***************************************************************************/
PRIVATE void check_entries(hgobj gobj, const op_t *op)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    client_t *cl = &priv->sub;

    int expected = 0;
    while(expected < MAX_ENTRIES && op->expect[expected]) {
        expected++;
    }
    int n = (cl->n_entries > expected)? cl->n_entries : expected;
    for(int i=0; i<n; i++) {
        const char *want = (i < expected)? op->expect[i] : "(nothing)";
        const char *got = (i < cl->n_entries)? cl->entries[i] : "(nothing)";
        if(strcmp(want, got) != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: retained message delivered, not the expected one",
                "step",         "%d", priv->step,
                "filter",       "%s", op->a,
                "position",     "%d", i,
                "expected",     "%s", want,
                "got",          "%s", got,
                NULL
            );
        }
    }
    if(cl->suback != 1) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: SUBACKs of the step",
            "step",         "%d", priv->step,
            "got",          "%d", cl->suback,
            NULL
        );
    }
}

/***************************************************************************
 *  The next step, with its deadline
 ***************************************************************************/
PRIVATE void next_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step++;
    priv->phase = 0;
    priv->t_step = start_msectimer(STEP_MSEC);
}

/***************************************************************************
 *  Run the current step: each phase waits for what the previous one sent
 ***************************************************************************/
PRIVATE void run_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    client_t *pub = &priv->pub, *sub = &priv->sub;
    const op_t *op = &script[priv->step];

    switch(op->op) {
        case OP_PUB:
            if(priv->phase == 0) {
                if(pub->fd < 0) {
                    client_connect(gobj, pub, 5, "retained_pub");
                }
                priv->phase = 1;
            } else if(priv->phase == 1 && pub->connack == 1) {
                priv->pings = pub->pingresp + 1;
                client_publish_retained(gobj, pub, ++priv->mid, op->a, op->b, op->qos, op->option);
                priv->phase = 2;
            } else if(priv->phase == 2) {
                /*
                 *  A QoS 2 PUBLISH is stored at its PUBREL, which client_read()
                 *  sends at the PUBREC: the PINGREQ goes after one more tick
                 */
                client_ping(gobj, pub);
                priv->phase = 3;
            } else if(priv->phase == 3 && pub->pingresp == priv->pings) {
                next_step(gobj);
            }
            break;

        case OP_SUB:
            if(priv->phase == 0) {
                client_connect(gobj, sub, op->version, "retained_sub");
                priv->phase = 1;
            } else if(priv->phase == 1 && sub->connack == 1) {
                client_subscribe(gobj, sub, 1, op->a, op->b, op->qos, op->option, op->n);
                client_ping(gobj, sub);
                priv->phase = 2;
            } else if(priv->phase == 2 && sub->pingresp == 1) {
                check_entries(gobj, op);
                next_step(gobj);
            }
            break;

        case OP_SUB_AGAIN:
            if(priv->phase == 0) {
                sub->n_entries = 0;
                sub->suback = 0;
                priv->pings = sub->pingresp + 1;
                client_subscribe(gobj, sub, 2, op->a, op->b, op->qos, op->option, op->n);
                client_ping(gobj, sub);
                priv->phase = 2;
            } else if(priv->phase == 2 && sub->pingresp == priv->pings) {
                check_entries(gobj, op);
                next_step(gobj);
            }
            break;

        case OP_SLEEP:
            if(priv->phase == 0) {
                priv->t_settle = start_msectimer(op->n);
                priv->t_step = start_msectimer(op->n + STEP_MSEC);
                priv->phase = 1;
            } else if(test_msectimer(priv->t_settle)) {
                next_step(gobj);
            }
            break;

        case OP_END:
        default:
            break;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Every 20 ms: read the clients, then the step
 ***************************************************************************/
PRIVATE int ac_timeout_periodic(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    client_read(gobj, &priv->pub);
    client_read(gobj, &priv->sub);

    if(script[priv->step].op == OP_END) {
        priv->done = TRUE;
        clear_timeout(priv->timer);
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: retained messages done",
            NULL
        );
        set_yuno_must_die();
    } else if(priv->pub.closed || priv->sub.closed) {
        case_failed(gobj, "TEST: the broker closed a client");
    } else if(test_msectimer(priv->t_step)) {
        case_failed(gobj, "TEST: a step did not end");
    } else if(priv->step > 0 || priv->phase > 0 || test_msectimer(priv->t_settle)) {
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
GOBJ_DEFINE_GCLASS(C_RETAINED);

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
PUBLIC int register_c_retained(void)
{
    return create_gclass(C_RETAINED);
}
