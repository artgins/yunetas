/****************************************************************************
 *          C_RETAINED_LIMIT_LIMIT.C
 *
 *          Driver of the test of the bounds of the retained messages of the
 *          broker: max_retained_messages and max_retained_payload, both 0
 *          (no limit) by default. The clients are RAW plain sockets of this
 *          driver that write the MQTT packets by hand and read every 20 ms.
 *
 *          A subscriber of `t/#` (MQTT 3.1.1) stays connected from the
 *          start: it must get every message LIVE, kept or not. A publisher
 *          (MQTT 5) follows the script, and after each group a new client
 *          subscribes `t/#` to see what the broker keeps.
 *
 *              0. The broker runs with its defaults: both attributes read
 *                 0. d/1 .. d/5, one of them with 9 bytes, are all kept and
 *                 nothing is logged. They are deleted, and the limits are
 *                 written with the write-attr of the yuno:
 *                 max_retained_messages 3, max_retained_payload 8.
 *              1. t/1, t/2, t/3 are kept: the broker holds 3.
 *              2. t/4, QoS 1, a NEW topic past the 3: NOT kept, delivered
 *                 live, and its PUBACK says Success (0x00). ONE WARNING,
 *                 "Mqtt: retained message not kept, past the limit of the
 *                 broker".
 *              3. t/2 again, a topic that holds one: replaced, at the limit.
 *              4. t/5 .. t/8: not kept (their WARNING is inside the 10 s of
 *                 the first: not said).
 *              5. t/1 with an empty payload: deleted, the broker holds 2.
 *                 t/9: kept, it holds 3 again.
 *              6. t/3 with 9 bytes, past max_retained_payload: not kept,
 *                 delivered live, and t/3 keeps the message it had.
 *              7. A client with a retained will on t/w closes without
 *                 DISCONNECT: the will is delivered live and not kept.
 *              8. max_retained_messages written 0 on the running broker (no
 *                 limit), with the write-attr of the yuno: t/10 is kept,
 *                 the broker holds 4.
 *              9. A topic that starts with '.', and one of 258 bytes, QoS 1:
 *                 the store has no name for them, so they are not kept, and
 *                 their PUBACK is the usual one. Up to 7.44.5 each one cost two
 *                 ERRORs, with a stack.
 *
 *          Up to 7.33.0 the broker had no such attributes: every retained
 *          topic was kept, for good, each one about 6 KB of memory, 12 KB
 *          of disk and two open files, and any client that may publish
 *          chose how many.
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
#include "c_retained_limit.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_PORT         18141
#define BROKER_SERVICE      "mqtt_broker"

#define STEP_MSEC           5000        // a step that takes longer failed
#define RX_MAX              (16*1024)
#define MAX_ENTRIES         16
#define ENTRY_SIZE          96
#define LETTERS_64          "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl"
#define LONG_LEVEL          LETTERS_64 LETTERS_64 LETTERS_64 LETTERS_64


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
    int puback;             // PUBACKs received
    int puback_reason;      // the reason code of the last one
    int n_entries;          // the PUBLISHes received, as "<topic>=<payload> q<qos> r<retain>"
    char entries[MAX_ENTRIES][ENTRY_SIZE];
} client_t;

typedef enum {
    OP_LIVE = 1,    // the subscriber of t/# that stays connects
    OP_PUB,         // the publisher sends a retained PUBLISH
    OP_SUB,         // a new client subscribes: what the broker keeps
    OP_WILL,        // a client with a retained will closes without DISCONNECT
    OP_DEFAULTS,    // the two limits read 0 on a broker that sets none
    OP_ATTR,        // a limit is written on the running broker
    OP_END
} op_type_t;

typedef struct {
    op_type_t op;
    const char *a;          // OP_PUB, OP_WILL: topic. OP_SUB: filter. OP_ATTR: attribute
    const char *b;          // OP_PUB, OP_WILL: payload ("" deletes)
    int qos;
    int n;                  // OP_PUB: the reason code its PUBACK must have (QoS 1). OP_ATTR: the value
    const char *expect[MAX_ENTRIES];
} op_t;

/***************************************************************************
 *              The script
 ***************************************************************************/
PRIVATE const op_t script[] = {
    {OP_LIVE, "t/#",    NULL,       0, 0, {0}},

    {OP_DEFAULTS, NULL, NULL,       0, 0, {0}},             // 0. no limit: all kept, no log
    {OP_PUB, "d/1",     "1",        0, 0, {0}},
    {OP_PUB, "d/2",     "2",        0, 0, {0}},
    {OP_PUB, "d/3",     "3",        0, 0, {0}},
    {OP_PUB, "d/4",     "4",        0, 0, {0}},
    {OP_PUB, "d/5",     "123456789",0, 0, {0}},
    {OP_SUB, "d/#",     NULL,       0, 0, {
        "d/1=1 q0 r1", "d/2=2 q0 r1", "d/3=3 q0 r1", "d/4=4 q0 r1", "d/5=123456789 q0 r1"
    }},
    {OP_PUB, "d/1",     "",         0, 0, {0}},
    {OP_PUB, "d/2",     "",         0, 0, {0}},
    {OP_PUB, "d/3",     "",         0, 0, {0}},
    {OP_PUB, "d/4",     "",         0, 0, {0}},
    {OP_PUB, "d/5",     "",         0, 0, {0}},
    {OP_ATTR, "max_retained_messages", NULL, 0, 3, {0}},
    {OP_ATTR, "max_retained_payload", NULL, 0, 8, {0}},

    {OP_PUB, "t/1",     "1",        0, 0, {0}},
    {OP_PUB, "t/2",     "2",        0, 0, {0}},
    {OP_PUB, "t/3",     "3",        1, 0, {0}},
    {OP_SUB, "t/#",     NULL,       0, 0, {"t/1=1 q0 r1", "t/2=2 q0 r1", "t/3=3 q0 r1"}},

    {OP_PUB, "t/4",     "4",        1, 0, {0}},             // 2. past the 3: not kept
    {OP_SUB, "t/#",     NULL,       0, 0, {"t/1=1 q0 r1", "t/2=2 q0 r1", "t/3=3 q0 r1"}},

    {OP_PUB, "t/2",     "new",      0, 0, {0}},             // 3. replaced at the limit
    {OP_PUB, "t/5",     "5",        0, 0, {0}},             // 4.
    {OP_PUB, "t/6",     "6",        0, 0, {0}},
    {OP_PUB, "t/7",     "7",        0, 0, {0}},
    {OP_PUB, "t/8",     "8",        0, 0, {0}},
    {OP_SUB, "t/#",     NULL,       0, 0, {"t/1=1 q0 r1", "t/2=new q0 r1", "t/3=3 q0 r1"}},

    {OP_PUB, "t/1",     "",         0, 0, {0}},             // 5. deleted: 2
    {OP_PUB, "t/9",     "9",        0, 0, {0}},             // kept: 3
    {OP_PUB, "t/3",     "123456789",0, 0, {0}},             // 6. payload past the 8 bytes
    {OP_PUB, "t/big",   "123456789",0, 0, {0}},
    {OP_WILL, "t/w",    "W",        0, 0, {0}},             // 7.
    {OP_SUB, "t/#",     NULL,       0, 0, {"t/2=new q0 r1", "t/3=3 q0 r1", "t/9=9 q0 r1"}},

    {OP_ATTR, "max_retained_messages", NULL, 0, 0, {0}},    // 8. no limit
    {OP_PUB, "t/10",    "10",       0, 0, {0}},
    {OP_SUB, "t/#",     NULL,       0, 0, {"t/2=new q0 r1", "t/3=3 q0 r1", "t/9=9 q0 r1", "t/10=10 q0 r1"}},

    {OP_PUB, ".h/1",    "1",        1, 0x10, {0}},          // 9. topics that the store cannot name
    {OP_PUB, "l/" LONG_LEVEL, "1",  1, 0x10, {0}},          // 0x10: nobody is subscribed
    {OP_SUB, "t/#",     NULL,       0, 0, {"t/2=new q0 r1", "t/3=3 q0 r1", "t/9=9 q0 r1", "t/10=10 q0 r1"}},

    {OP_END, NULL,      NULL,       0, 0, {0}}
};

/*
 *  What the subscriber that stays got, live: every message, kept or not,
 *  but the empty payload that deletes
 */
PRIVATE const char *live_expect[MAX_ENTRIES] = {
    "t/1=1 q0 r0", "t/2=2 q0 r0", "t/3=3 q0 r0", "t/4=4 q0 r0", "t/2=new q0 r0",
    "t/5=5 q0 r0", "t/6=6 q0 r0", "t/7=7 q0 r0", "t/8=8 q0 r0", "t/9=9 q0 r0",
    "t/3=123456789 q0 r0", "t/big=123456789 q0 r0", "t/w=W q0 r0", "t/10=10 q0 r0"
};
#define LIVE_BEFORE_WILL    12      // what it holds when the will is sent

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
    client_t live;
    client_t will;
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
    priv->live.fd = -1;
    priv->will.fd = -1;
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
        "live_entries", "%d", priv->live.n_entries,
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
 *  Connect a raw client and send its CONNECT, clean session / Clean Start;
 *  with a retained will of QoS 0 when will_topic is given (MQTT 3.1.1)
 ***************************************************************************/
PRIVATE void client_connect(
    hgobj gobj,
    client_t *cl,
    int version,
    const char *client_id,
    const char *will_topic,
    const char *will_payload
) {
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
    body[n++] = will_topic? 0x26 : 0x02;            // clean session; will, will retain
    body[n++] = 0x00; body[n++] = 60;               // keep alive
    if(version == 5) {
        body[n++] = 0;                              // properties
    }
    n += put_string(body + n, client_id);
    if(will_topic) {
        n += put_string(body + n, will_topic);
        n += put_string(body + n, will_payload);
    }
    send_packet(gobj, cl, 0x10, body, n);
}

/***************************************************************************
 *  PUBLISH with the retain flag (MQTT 5), QoS 0 or 1
 ***************************************************************************/
PRIVATE void client_publish_retained(
    hgobj gobj,
    client_t *cl,
    uint16_t mid,
    const char *topic,
    const char *payload,
    int qos
) {
    uint8_t body[512];
    size_t n = 0;
    n += put_string(body + n, topic);
    if(qos > 0) {
        body[n++] = (uint8_t)(mid >> 8); body[n++] = (uint8_t)(mid & 0xFF);
    }
    body[n++] = 0;                                  // properties
    size_t len = strlen(payload);
    memcpy(body + n, payload, len); n += len;
    send_packet(gobj, cl, (uint8_t)(0x30 | (qos << 1) | 0x01), body, n);
}

/***************************************************************************
 *  SUBSCRIBE of a filter, QoS 0
 ***************************************************************************/
PRIVATE void client_subscribe(hgobj gobj, client_t *cl, uint16_t mid, const char *filter)
{
    uint8_t body[128];
    size_t n = 0;
    body[n++] = (uint8_t)(mid >> 8); body[n++] = (uint8_t)(mid & 0xFF);
    if(cl->version == 5) {
        body[n++] = 0;                              // properties
    }
    n += put_string(body + n, filter);
    body[n++] = 0;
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
 *  r<retain>" (the subscribers of this test are MQTT 3.1.1: no properties)
 ***************************************************************************/
PRIVATE void client_take_publish(hgobj gobj, client_t *cl, uint8_t header, const uint8_t *body, size_t len)
{
    int qos = (header >> 1) & 0x03;
    int retain = header & 0x01;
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
    if(cl->n_entries >= MAX_ENTRIES) {
        case_failed(gobj, "TEST: too many PUBLISHes");
        return;
    }
    snprintf(cl->entries[cl->n_entries], ENTRY_SIZE, "%.*s=%.*s q%d r%d",
        (int)tlen, (const char *)body + 2,
        (int)(len - p), (const char *)body + p,
        qos, retain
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
            case 4:     // PUBACK of the publisher (MQTT 5): a reason code after the packet id, or Success
                cl->puback++;
                cl->puback_reason = (remaining >= 3)? body[2] : 0;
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
    if(priv->live.fd >= 0) {
        close(priv->live.fd);
        priv->live.fd = -1;
    }
    if(priv->will.fd >= 0) {
        close(priv->will.fd);
        priv->will.fd = -1;
    }
}

/***************************************************************************
 *  What a subscriber got is this list: an ERROR for each difference (the
 *  test fails), and the test goes on
 ***************************************************************************/
PRIVATE void check_entries(hgobj gobj, client_t *cl, const char *who, const char * const *expect)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int expected = 0;
    while(expected < MAX_ENTRIES && expect[expected]) {
        expected++;
    }
    int n = (cl->n_entries > expected)? cl->n_entries : expected;
    for(int i=0; i<n; i++) {
        const char *want = (i < expected)? expect[i] : "(nothing)";
        const char *got = (i < cl->n_entries)? cl->entries[i] : "(nothing)";
        if(strcmp(want, got) != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: message delivered, not the expected one",
                "step",         "%d", priv->step,
                "who",          "%s", who,
                "position",     "%d", i,
                "expected",     "%s", want,
                "got",          "%s", got,
                NULL
            );
        }
    }
}

/***************************************************************************
 *  How many retained messages the broker keeps (`list-retains`)
 ***************************************************************************/
PRIVATE int retained_kept(hgobj gobj)
{
    json_t *response = gobj_command(
        gobj_find_service(BROKER_SERVICE, TRUE), "list-retains", 0, gobj
    );
    json_t *data = kw_get_list(gobj, response, "data", 0, KW_REQUIRED);
    int n = data? (int)json_array_size(data) : -1;
    JSON_DECREF(response)
    return n;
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
    client_t *pub = &priv->pub, *sub = &priv->sub, *live = &priv->live, *will = &priv->will;
    const op_t *op = &script[priv->step];

    switch(op->op) {
        case OP_LIVE:
            if(priv->phase == 0) {
                client_connect(gobj, live, 4, "limit_live", NULL, NULL);
                client_connect(gobj, pub, 5, "limit_pub", NULL, NULL);
                priv->phase = 1;
            } else if(priv->phase == 1 && live->connack == 1 && pub->connack == 1) {
                client_subscribe(gobj, live, 1, op->a);
                priv->phase = 2;
            } else if(priv->phase == 2 && live->suback == 1) {
                next_step(gobj);
            }
            break;

        case OP_PUB:
            if(priv->phase == 0) {
                priv->pings = pub->pingresp + 1;
                pub->puback_reason = -1;
                client_publish_retained(gobj, pub, ++priv->mid, op->a, op->b, op->qos);
                client_ping(gobj, pub);
                priv->phase = 1;
            } else if(priv->phase == 1 && pub->pingresp == priv->pings) {
                if(op->qos == 1 && pub->puback_reason != op->n) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: reason code of the PUBACK",
                        "step",         "%d", priv->step,
                        "got",          "%d", pub->puback_reason,
                        "expected",     "%d", op->n,
                        NULL
                    );
                }
                next_step(gobj);
            }
            break;

        case OP_SUB:
            if(priv->phase == 0) {
                client_connect(gobj, sub, 4, "limit_sub", NULL, NULL);
                priv->phase = 1;
            } else if(priv->phase == 1 && sub->connack == 1) {
                client_subscribe(gobj, sub, 1, op->a);
                client_ping(gobj, sub);
                priv->phase = 2;
            } else if(priv->phase == 2 && sub->pingresp == 1) {
                check_entries(gobj, sub, "the broker keeps", op->expect);
                int expected = 0;
                while(expected < MAX_ENTRIES && op->expect[expected]) {
                    expected++;
                }
                int kept = retained_kept(gobj);
                if(kept != expected) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: retained messages the broker keeps",
                        "step",         "%d", priv->step,
                        "got",          "%d", kept,
                        "expected",     "%d", expected,
                        NULL
                    );
                }
                next_step(gobj);
            }
            break;

        case OP_WILL:
            if(priv->phase == 0) {
                client_connect(gobj, will, 4, "limit_will", op->a, op->b);
                priv->phase = 1;
            } else if(priv->phase == 1 && will->connack == 1) {
                close(will->fd);        // no DISCONNECT: the broker publishes the will
                will->fd = -1;
                priv->phase = 2;
            } else if(priv->phase == 2 && live->n_entries == LIVE_BEFORE_WILL + 1) {
                next_step(gobj);
            }
            break;

        case OP_DEFAULTS:
            {
                hgobj broker = gobj_find_service(BROKER_SERVICE, TRUE);
                json_int_t messages = gobj_read_integer_attr(broker, "max_retained_messages");
                json_int_t payload = gobj_read_integer_attr(broker, "max_retained_payload");
                if(messages != 0 || payload != 0) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: the limits of the retained messages are not 0 by default",
                        "max_retained_messages", "%ld", (long)messages,
                        "max_retained_payload", "%ld", (long)payload,
                        NULL
                    );
                }
                next_step(gobj);
            }
            break;

        case OP_ATTR:
            {
                /*
                 *  As an operator writes it: the write-attr of the yuno
                 */
                char value[32];
                snprintf(value, sizeof(value), "%d", op->n);
                json_t *response = gobj_command(
                    gobj_yuno(),
                    "write-attr",
                    json_pack("{s:s, s:s, s:s}",
                        "gobj_name", BROKER_SERVICE,
                        "attribute", op->a,
                        "value", value
                    ),
                    gobj
                );
                int result = (int)kw_get_int(gobj, response, "result", -1, 0);
                if(result != 0) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: write-attr of a limit refused",
                        "attribute",    "%s", op->a,
                        "step",         "%d", priv->step,
                        "result",       "%d", result,
                        NULL
                    );
                }
                JSON_DECREF(response)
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
    client_read(gobj, &priv->live);
    client_read(gobj, &priv->will);

    if(script[priv->step].op == OP_END) {
        priv->done = TRUE;
        check_entries(gobj, &priv->live, "live", live_expect);
        clear_timeout(priv->timer);
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: retained limit done",
            NULL
        );
        set_yuno_must_die();
    } else if(priv->pub.closed || priv->sub.closed || priv->live.closed) {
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
GOBJ_DEFINE_GCLASS(C_RETAINED_LIMIT);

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
PUBLIC int register_c_retained_limit(void)
{
    return create_gclass(C_RETAINED_LIMIT);
}
