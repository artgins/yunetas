/****************************************************************************
 *          C_QUEUE_LIMITS.C
 *
 *          Driver of the test of max_queued_messages and max_queued_bytes:
 *          what a broker keeps for a subscriber that takes nothing is
 *          bounded when a limit is set, with a connection and without
 *          one, and not bounded by default. The broker's side has
 *          max_inflight_messages 5 and the default of the two limits (0,
 *          none). The limits of the test are attributes of this driver,
 *          set in its kw (max_queued_messages 30, max_queued_bytes 2000),
 *          and it writes them on the broker's side when a step says. Two
 *          RAW MQTT 3.1.1 clients on plain sockets of this driver:
 *
 *              S, a persistent session (clean session 0), subscribes to
 *              q/# (QoS 1). It reads everything, and acknowledges or not
 *              as each step says.
 *              P publishes QoS 1 messages of 64 bytes to q/x and reads
 *              its PUBACKs: it must get one for EVERY message (a
 *              publisher is not told of a subscriber's full queue).
 *
 *          0. The default, no limit: S does not acknowledge, P publishes
 *             z0001..z0100: S has 5 in flight and its queue holds the 100,
 *             and when S acknowledges it gets the 100. Nothing is dropped
 *             and no WARNING is said. Then max_queued_messages 30 is
 *             written on the broker's side (S connected).
 *          A. S does not acknowledge, P publishes a0001..a0100: S has 5
 *             in flight, 30 wait queued (35 pending in its queue), 65 are
 *             dropped, ONE WARNING. S acknowledges: it gets a0001..a0035
 *             and nothing more. Then a0101, published with the queue
 *             empty, is delivered.
 *          B. The same again with b0001..b0050: the next time the queue
 *             begins to drop is said again (a second WARNING), and S gets
 *             b0001..b0035.
 *          C. S disconnects. P publishes c0001..c0100 to the session with
 *             no connection: 30 are kept (nothing is in flight for it),
 *             70 dropped, ONE WARNING of the broker. S comes back
 *             (session present 1) and gets c0001..c0030.
 *          D. The limits change while S is connected: no maximum of
 *             messages, max_queued_bytes 2000. S does not acknowledge, P
 *             publishes d0001..d0100: 5 in flight and what fits in 2000
 *             bytes of records queued (the record of a message of 64
 *             bytes takes more than 64: at most 2000/64 + 1 of them), ONE
 *             WARNING.
 *          E. S goes away with no DISCONNECT. P publishes e0001..e0050:
 *             the queue already holds more than 2000 bytes, all are
 *             dropped, ONE WARNING of the broker: the limits a connection
 *             changed were saved with the queue.
 *          F. The retained messages of a SUBSCRIBE whose connection ended
 *             before they were sent: P retains 10 messages in r/0..r/9, and
 *             this driver gives the broker the SUBSCRIBE of S to r/#, with
 *             S gone. All are dropped as in E, with no other WARNING. Up to
 *             7.34.57 they passed the limit.
 *
 *          Up to 7.33.0 the two attributes were declared, documented and
 *          never asked (the step 0 passes there, the rest does not): S got
 *          the 100 messages of A and the 50 of B, its
 *          session kept the 100 of C on disk (and every one after them,
 *          for ever: an MQTT 3.1.1 session does not expire), and no
 *          WARNING was said.
 *
 *          Each step waits for the packets it depends on. The timer is
 *          only a guard that names the step that did not come.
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
#include <c_prot_mqtt2.h>
#include "c_queue_limits.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_PORT         18131
#define BROKER_SERVICE      "mqtt_broker"
#define OUT_QUEUE           "ql_sub-OUT"
#define MAX_INFLIGHT        5           // of the broker's side, in main_queue_limits.c
#define N_DEFAULT           100         // of the step 0
#define PAYLOAD_SIZE        64
#define MAX_PUBLISH         256
#define STEP_LIMIT_MS       30000       // a limit for a hang, no measure of speed
#define SETTLE_MS           400         // nothing more must come

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    int fd;
    gbuffer_t *tx;          // what the kernel did not take yet
    uint8_t rx[16*1024];
    size_t rxlen;
    BOOL acking;            // a PUBLISH is answered with its PUBACK as it comes
    int connack;            // -1: not come; else its Session Present
    int suback;
    int pubacks;
    int n_publish;          // PUBLISH got on this connection
    char publish[MAX_PUBLISH][6];   // the 5 first bytes of the payload of each
    int n_unacked;
    uint16_t unacked[MAX_PUBLISH];  // packet ids not acknowledged yet
} raw_client_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void rc_close(raw_client_t *rc);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type----------name-----------flag----default-----description---------*/
SDATA (DTP_INTEGER,   "max_queued_messages", SDF_RD, 0,  "max_queued_messages the test writes on the broker's side after the step of the default"),
SDATA (DTP_INTEGER,   "max_queued_bytes", SDF_RD, 0,     "max_queued_bytes the test writes on the broker's side in the step D"),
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
    raw_client_t sub;       // S
    raw_client_t pub;       // P
    int phase;
    uint64_t t_limit;       // the time a step lets pass
    uint64_t t_guard;       // the limit of a step that waits for packets
    int guarded_phase;      // the step t_guard is of
    int published;          // by P, in all
    int base;               // PUBLISH that S had got when the step began
    int pending_d;          // what the queue of S held at the end of D
    int max_queued;         // max_queued_messages of the test
    int max_queued_bytes;   // max_queued_bytes of the test
    int wait_count;         // PUBLISH that S must get in the step, with its queue empty after them
    BOOL done;              // every step was checked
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
    priv->sub.fd = -1;
    priv->pub.fd = -1;
    priv->guarded_phase = -1;
    priv->max_queued = (int)gobj_read_integer_attr(gobj, "max_queued_messages");
    priv->max_queued_bytes = (int)gobj_read_integer_attr(gobj, "max_queued_bytes");
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    rc_close(&priv->sub);
    rc_close(&priv->pub);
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
         *  The auto kill of the main, before the last step: without this,
         *  a test that checked nothing would end with no error
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: stopped before its end",
            "phase",        "%d", priv->phase,
            NULL
        );
    }
    clear_timeout(priv->timer);
    gobj_stop(priv->timer);

    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_timeout(priv->timer, 300);  // once the broker listens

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
 *  A raw client: a plain socket of this driver, connected to the broker
 ***************************************************************************/
PRIVATE int rc_connect(hgobj gobj, raw_client_t *rc)
{
    memset(rc, 0, sizeof(*rc));
    rc->connack = -1;
    rc->fd = socket(AF_INET, SOCK_STREAM, 0);
    if(rc->fd < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: socket() FAILED",
            "errno",        "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(BROKER_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if(connect(rc->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: cannot connect the raw client",
            "errno",        "%s", strerror(errno),
            NULL
        );
        rc_close(rc);
        return -1;
    }
    rc->tx = gbuffer_create(4096, 1024*1024);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void rc_close(raw_client_t *rc)
{
    if(rc->fd >= 0) {
        close(rc->fd);
        rc->fd = -1;
    }
    GBUFFER_DECREF(rc->tx)
}

/***************************************************************************
 *  Write what the kernel takes of what the raw client has to send; the
 *  rest goes at the next turn of the timer
 ***************************************************************************/
PRIVATE void rc_flush(hgobj gobj, raw_client_t *rc)
{
    if(rc->fd < 0 || !rc->tx) {
        return;
    }
    while(gbuffer_leftbytes(rc->tx) > 0) {
        ssize_t sent = send(
            rc->fd, gbuffer_cur_rd_pointer(rc->tx), gbuffer_leftbytes(rc->tx), MSG_DONTWAIT|MSG_NOSIGNAL
        );
        if(sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return;
        }
        if(sent <= 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "TEST: the raw client cannot write",
                "errno",        "%s", strerror(errno),
                NULL
            );
            gbuffer_clear(rc->tx);
            return;
        }
        gbuffer_get(rc->tx, (size_t)sent);
    }
    gbuffer_clear(rc->tx);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void rc_send(hgobj gobj, raw_client_t *rc, const void *bf, size_t len)
{
    if(rc->fd < 0 || !rc->tx) {
        return; // Error already logged
    }
    gbuffer_append(rc->tx, (void *)bf, len);
    rc_flush(gobj, rc);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void send_puback(hgobj gobj, raw_client_t *rc, uint16_t mid)
{
    uint8_t puback[] = {0x40, 0x02, (uint8_t)(mid >> 8), (uint8_t)(mid & 0xFF)};
    rc_send(gobj, rc, puback, sizeof(puback));
}

/***************************************************************************
 *  A packet of the broker came whole
 ***************************************************************************/
PRIVATE void rc_packet(hgobj gobj, raw_client_t *rc, uint8_t head, const uint8_t *body, size_t len)
{
    switch(head & 0xF0) {
        case 0x20:  // CONNACK
            rc->connack = (len >= 2 && body[1] == 0)? (body[0] & 0x01) : 0xFF;
            break;
        case 0x90:  // SUBACK
            rc->suback++;
            break;
        case 0x40:  // PUBACK
            rc->pubacks++;
            break;
        case 0x30:  // PUBLISH QoS 1: topic, packet id, payload
            {
                size_t tlen = len >= 2? (((size_t)body[0] << 8) | body[1]) : len;
                if(((head >> 1) & 0x03) != 1 || 2 + tlen + 2 + 5 > len) {
                    test_error(gobj, "TEST: a PUBLISH that is not one of the test", (int)head, 0x32);
                    break;
                }
                uint16_t mid = (uint16_t)((body[2 + tlen] << 8) | body[2 + tlen + 1]);
                if(rc->n_publish < MAX_PUBLISH) {
                    memcpy(rc->publish[rc->n_publish], body + 2 + tlen + 2, 5);
                    rc->publish[rc->n_publish][5] = 0;
                }
                rc->n_publish++;
                if(rc->acking) {
                    send_puback(gobj, rc, mid);
                } else if(rc->n_unacked < MAX_PUBLISH) {
                    rc->unacked[rc->n_unacked++] = mid;
                }
            }
            break;
        default:
            test_error(gobj, "TEST: a packet not expected", (int)head, 0);
            break;
    }
}

/***************************************************************************
 *  Read what came for a raw client, and write what it could not
 ***************************************************************************/
PRIVATE void rc_poll(hgobj gobj, raw_client_t *rc)
{
    if(rc->fd < 0) {
        return;
    }
    rc_flush(gobj, rc);

    ssize_t got;
    while((got = recv(rc->fd, rc->rx + rc->rxlen, sizeof(rc->rx) - rc->rxlen, MSG_DONTWAIT)) > 0) {
        rc->rxlen += (size_t)got;
        size_t off = 0;
        while(rc->rxlen - off >= 2) {
            size_t remaining = rc->rx[off + 1];     // every packet of this test is shorter than 128
            if(remaining > 0x7F) {
                test_error(gobj, "TEST: a packet longer than expected", (int)remaining, 0x7F);
                rc->rxlen = 0;
                return;
            }
            if(rc->rxlen - off < 2 + remaining) {
                break;
            }
            rc_packet(gobj, rc, rc->rx[off], rc->rx + off + 2, remaining);
            off += 2 + remaining;
        }
        memmove(rc->rx, rc->rx + off, rc->rxlen - off);
        rc->rxlen -= off;
    }
}

/***************************************************************************
 *  CONNECT of MQTT 3.1.1, keep alive 0 (no timer)
 ***************************************************************************/
PRIVATE void send_connect(hgobj gobj, raw_client_t *rc, const char *client_id, BOOL clean_session)
{
    uint8_t bf[64];
    size_t idlen = strlen(client_id);
    size_t n = 0;

    bf[n++] = 0x10;
    bf[n++] = (uint8_t)(10 + 2 + idlen);
    bf[n++] = 0x00;
    bf[n++] = 0x04;
    memcpy(bf + n, "MQTT", 4);
    n += 4;
    bf[n++] = 0x04;     // level 4 (3.1.1)
    bf[n++] = clean_session? 0x02 : 0x00;
    bf[n++] = 0x00;
    bf[n++] = 0x00;
    bf[n++] = 0x00;
    bf[n++] = (uint8_t)idlen;
    memcpy(bf + n, client_id, idlen);
    n += idlen;
    rc_send(gobj, rc, bf, n);
}

/***************************************************************************
 *  P publishes `count` QoS 1 messages to q/x: <series><number> and a filler
 ***************************************************************************/
PRIVATE void publish_series(hgobj gobj, char series, int from, int count)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<count; i++) {
        uint8_t bf[2 + 2 + 3 + 2 + PAYLOAD_SIZE + 1];
        size_t n = 0;

        priv->published++;
        bf[n++] = 0x32;     // PUBLISH QoS 1
        bf[n++] = (uint8_t)(2 + 3 + 2 + PAYLOAD_SIZE);
        bf[n++] = 0x00;
        bf[n++] = 0x03;
        memcpy(bf + n, "q/x", 3);
        n += 3;
        bf[n++] = (uint8_t)(priv->published >> 8);
        bf[n++] = (uint8_t)(priv->published & 0xFF);
        memset(bf + n, '.', PAYLOAD_SIZE);
        snprintf((char *)bf + n, PAYLOAD_SIZE + 1, "%c%04d", series, from + i);
        bf[n + 5] = '.';
        n += PAYLOAD_SIZE;
        gbuffer_append(priv->pub.tx, bf, n);
    }
    rc_flush(gobj, &priv->pub);
}

/***************************************************************************
 *  P retains `count` QoS 1 messages, in r/0, r/1...
 ***************************************************************************/
PRIVATE void publish_retained(hgobj gobj, int count)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<count && i<10; i++) {
        priv->published++;
        uint8_t bf[] = {
            0x33, 2 + 3 + 2 + 5,    // PUBLISH QoS 1, retain
            0x00, 0x03, 'r', '/', (uint8_t)('0' + i),
            (uint8_t)(priv->published >> 8), (uint8_t)(priv->published & 0xFF),
            'r', '0', '0', '0', (uint8_t)('0' + i)
        };
        gbuffer_append(priv->pub.tx, bf, sizeof(bf));
    }
    rc_flush(gobj, &priv->pub);
}

/***************************************************************************
 *  The SUBSCRIBE of S to r/#, as the broker gets it from the channel of S
 ***************************************************************************/
PRIVATE void broker_gets_subscribe(hgobj gobj)
{
    gbuffer_t *gbuf = gbuffer_create(1, 1);     // the reason codes: dies with the kw
    json_t *kw = json_pack("{s:s, s:i, s:[{s:s, s:i, s:i, s:i, s:i}], s:I, s:i, s:i}",
        "client_id", "ql_sub",
        "protocol_version", (int)mqtt_p_mqtt311,
        "subs",
            "sub", "r/#",
            "subscription_identifier", 0,
            "qos", 1,
            "subscription_options", 0,
            "retain_handling", 0,
        "gbuffer", (json_int_t)(uintptr_t)gbuf,
        "mid", 1,
        "max_subscriptions_per_client", 0
    );
    gobj_send_event(
        gobj_find_service(BROKER_SERVICE, TRUE),
        EV_MQTT_SUBSCRIBE,
        kw,
        gobj_find_service("__input_side__", TRUE)
    );
}

/***************************************************************************
 *  S acknowledges from now on, beginning with what it holds
 ***************************************************************************/
PRIVATE void sub_acknowledges(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->sub.acking = TRUE;
    for(int i=0; i<priv->sub.n_unacked; i++) {
        send_puback(gobj, &priv->sub, priv->sub.unacked[i]);
    }
    priv->sub.n_unacked = 0;
}

/***************************************************************************
 *  How many messages wait in the queue of S (`list-queues queue=<out>`)
 ***************************************************************************/
PRIVATE int list_pending(hgobj gobj)
{
    hgobj broker = gobj_find_service(BROKER_SERVICE, TRUE);
    json_t *response = gobj_command(broker, "list-queues",
        json_pack("{s:s}", "queue", OUT_QUEUE), gobj
    );
    int n = -1;
    if(kw_get_int(gobj, response, "result", -1, 0) == 0) {
        json_t *data = kw_get_list(gobj, response, "data", 0, 0);
        n = data? (int)json_array_size(data): -1;
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: list-queues FAILED",
            "comment",      "%s", kw_get_str(gobj, response, "comment", "", 0),
            NULL
        );
    }
    JSON_DECREF(response)
    return n;
}

/***************************************************************************
 *  The broker's side of the connection of a client id, NULL with none
 ***************************************************************************/
PRIVATE hgobj broker_side_of(const char *client_id)
{
    hgobj input_side = gobj_find_service("__input_side__", TRUE);
    for(hgobj channel = gobj_first_child(input_side); channel; channel = gobj_next_child(channel)) {
        for(hgobj child = gobj_first_child(channel); child; child = gobj_next_child(child)) {
            if(gobj_gclass_name(child) == C_PROT_MQTT2 &&
                    strcmp(gobj_read_str_attr(child, "client_id"), client_id) == 0) {
                return child;
            }
        }
    }
    return NULL;
}

/***************************************************************************
 *  The limits of the broker's side of every channel
 ***************************************************************************/
PRIVATE void set_broker_limits(hgobj gobj, int max_queued_messages, int max_queued_bytes)
{
    hgobj input_side = gobj_find_service("__input_side__", TRUE);
    for(hgobj channel = gobj_first_child(input_side); channel; channel = gobj_next_child(channel)) {
        for(hgobj child = gobj_first_child(channel); child; child = gobj_next_child(child)) {
            if(gobj_gclass_name(child) == C_PROT_MQTT2) {
                gobj_write_integer_attr(child, "max_queued_messages", max_queued_messages);
                gobj_write_integer_attr(child, "max_queued_bytes", max_queued_bytes);
            }
        }
    }
}

/***************************************************************************
 *  S must have got, since the step began, the `count` first messages of
 *  the series, in their order, and nothing else
 ***************************************************************************/
PRIVATE void check_series(hgobj gobj, char series, int count, const char *msg)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int got = priv->sub.n_publish - priv->base;
    if(got != count) {
        test_error(gobj, msg, got, count);
    }
    for(int i=0; i<got && i<count && priv->base + i < MAX_PUBLISH; i++) {
        char expected[16];
        snprintf(expected, sizeof(expected), "%c%04d", series, i + 1);
        if(strcmp(priv->sub.publish[priv->base + i], expected) != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: the subscriber got another message, or in another order",
                "got",          "%s", priv->sub.publish[priv->base + i],
                "expected",     "%s", expected,
                NULL
            );
            break;
        }
    }
}

/***************************************************************************
 *  The queue of S must hold `expected` messages
 ***************************************************************************/
PRIVATE int check_pending(hgobj gobj, int expected, const char *msg)
{
    int pending = list_pending(gobj);
    if(pending != expected) {
        test_error(gobj, msg, pending, expected);
    }
    return pending;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The steps: each waits for what it depends on
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    raw_client_t *sub = &priv->sub;
    raw_client_t *pub = &priv->pub;
    BOOL done = FALSE;
    BOOL guarded = TRUE;    // the step has a limit to get what it waits for

    rc_poll(gobj, sub);
    rc_poll(gobj, pub);

    switch(priv->phase) {
        case 0:
            {
                static const uint8_t subscribe[] = {
                    0x82, 0x08, 0x00, 0x01, 0x00, 0x03, 'q', '/', '#', 0x01     // q/# QoS 1
                };
                rc_connect(gobj, sub);
                send_connect(gobj, sub, "ql_sub", FALSE);
                rc_send(gobj, sub, subscribe, sizeof(subscribe));
                priv->phase++;
            }
            break;

        case 1:
            if(sub->suback) {
                rc_connect(gobj, pub);
                send_connect(gobj, pub, "ql_pub", TRUE);
                priv->phase++;
            }
            break;

        case 2:
            /*
             *  0. The default, no limit: S does not acknowledge
             */
            if(pub->connack == 0) {
                priv->base = sub->n_publish;
                publish_series(gobj, 'z', 1, N_DEFAULT);
                priv->phase = 20;
            }
            break;

        case 20:
            if(pub->pubacks == priv->published) {
                if(sub->n_publish - priv->base != MAX_INFLIGHT) {
                    test_error(gobj, "TEST: 0. not max_inflight_messages PUBLISH in flight",
                        sub->n_publish - priv->base, MAX_INFLIGHT
                    );
                }
                check_pending(gobj, N_DEFAULT,
                    "TEST: 0. with no limit (the default) the queue did not keep every message"
                );
                sub_acknowledges(gobj);
                priv->wait_count = N_DEFAULT;
                priv->phase++;
            }
            break;

        case 22:
            guarded = FALSE;
            if(test_msectimer(priv->t_limit)) {
                check_series(gobj, 'z', N_DEFAULT,
                    "TEST: 0. with no limit (the default) the subscriber did not get every message"
                );
                /*
                 *  A. With max_queued_messages, S does not acknowledge
                 */
                set_broker_limits(gobj, priv->max_queued, 0);
                sub->acking = FALSE;
                priv->base = sub->n_publish;
                publish_series(gobj, 'a', 1, 100);
                priv->phase = 3;
            }
            break;

        case 3:
            if(pub->pubacks == priv->published) {
                if(sub->n_publish - priv->base != MAX_INFLIGHT) {
                    test_error(gobj, "TEST: A. not max_inflight_messages PUBLISH in flight",
                        sub->n_publish - priv->base, MAX_INFLIGHT
                    );
                }
                check_pending(gobj, MAX_INFLIGHT + priv->max_queued,
                    "TEST: A. the queue of a subscriber that does not acknowledge is not bounded by max_queued_messages"
                );
                sub_acknowledges(gobj);
                priv->wait_count = MAX_INFLIGHT + priv->max_queued;
                priv->phase++;
            }
            break;

        case 4:
        case 9:
        case 14:
        case 21:
            /*
             *  S acknowledges: its queue empties
             */
            if(sub->n_publish - priv->base >= priv->wait_count && list_pending(gobj) == 0) {
                priv->phase++;
                priv->t_limit = start_msectimer(SETTLE_MS);
            }
            break;

        case 5:
            guarded = FALSE;
            if(test_msectimer(priv->t_limit)) {
                check_series(gobj, 'a', MAX_INFLIGHT + priv->max_queued,
                    "TEST: A. the subscriber did not get max_inflight_messages + max_queued_messages messages"
                );
                priv->base = sub->n_publish;
                publish_series(gobj, 'a', 101, 1);
                priv->phase++;
            }
            break;

        case 6:
            if(pub->pubacks == priv->published && sub->n_publish - priv->base == 1) {
                if(strcmp(sub->publish[priv->base % MAX_PUBLISH], "a0101") != 0) {
                    test_error(gobj, "TEST: A. the message published with the queue empty again did not come", 0, 101);
                }
                /*
                 *  B. Again: the next time the queue begins to drop
                 */
                sub->acking = FALSE;
                priv->base = sub->n_publish;
                publish_series(gobj, 'b', 1, 50);
                priv->phase++;
            }
            break;

        case 7:
            if(pub->pubacks == priv->published) {
                check_pending(gobj, MAX_INFLIGHT + priv->max_queued,
                    "TEST: B. the queue is not bounded the second time"
                );
                sub_acknowledges(gobj);
                priv->wait_count = MAX_INFLIGHT + priv->max_queued;
                priv->phase = 9;    // its queue empties, as in A
            }
            break;

        case 10:
            guarded = FALSE;
            if(test_msectimer(priv->t_limit)) {
                check_series(gobj, 'b', MAX_INFLIGHT + priv->max_queued,
                    "TEST: B. the subscriber did not get max_inflight_messages + max_queued_messages messages"
                );
                /*
                 *  C. S disconnects: its session stays, with no connection
                 */
                static const uint8_t disconnect[] = {0xE0, 0x00};
                rc_send(gobj, sub, disconnect, sizeof(disconnect));
                rc_close(sub);
                priv->phase++;
            }
            break;

        case 11:
            if(!broker_side_of("ql_sub")) {     // the broker saw it go
                publish_series(gobj, 'c', 1, 100);
                priv->phase++;
            }
            break;

        case 12:
            if(pub->pubacks == priv->published) {
                check_pending(gobj, priv->max_queued,
                    "TEST: C. the queue of a session with no connection is not bounded by max_queued_messages"
                );
                rc_connect(gobj, sub);
                sub->acking = TRUE;
                priv->base = 0;
                priv->wait_count = priv->max_queued;
                send_connect(gobj, sub, "ql_sub", FALSE);
                priv->phase++;
            }
            break;

        case 13:
            if(sub->connack >= 0) {
                if(sub->connack != 1) {
                    test_error(gobj, "TEST: C. the session was not kept", sub->connack, 1);
                }
                priv->phase++;
            }
            break;

        case 15:
            guarded = FALSE;
            if(test_msectimer(priv->t_limit)) {
                check_series(gobj, 'c', priv->max_queued,
                    "TEST: C. the session did not get max_queued_messages messages at its return"
                );
                /*
                 *  D. The limits change with S connected: only bytes
                 */
                set_broker_limits(gobj, 0, priv->max_queued_bytes);
                sub->acking = FALSE;
                priv->base = sub->n_publish;
                publish_series(gobj, 'd', 1, 100);
                priv->phase++;
            }
            break;

        case 16:
            if(pub->pubacks == priv->published) {
                priv->pending_d = list_pending(gobj);
                if(priv->pending_d <= MAX_INFLIGHT ||
                        priv->pending_d > MAX_INFLIGHT + priv->max_queued_bytes/PAYLOAD_SIZE + 1) {
                    test_error(gobj, "TEST: D. the queue of the subscriber is not bounded by max_queued_bytes",
                        priv->pending_d, MAX_INFLIGHT + priv->max_queued_bytes/PAYLOAD_SIZE + 1
                    );
                }
                /*
                 *  E. S goes away with no DISCONNECT
                 */
                rc_close(sub);
                priv->phase++;
            }
            break;

        case 17:
            if(!broker_side_of("ql_sub")) {     // the broker saw it go
                publish_series(gobj, 'e', 1, 50);
                priv->phase++;
            }
            break;

        case 18:
            if(pub->pubacks == priv->published) {
                check_pending(gobj, priv->pending_d,
                    "TEST: E. the queue of a session with no connection is not bounded by max_queued_bytes"
                );
                publish_retained(gobj, 10);
                priv->phase++;
            }
            break;

        case 19:
            if(pub->pubacks == priv->published) {
                broker_gets_subscribe(gobj);
                check_pending(gobj, priv->pending_d,
                    "TEST: F. the retained messages of a session with no connection pass max_queued_bytes"
                );
                static const uint8_t disconnect[] = {0xE0, 0x00};
                rc_send(gobj, pub, disconnect, sizeof(disconnect));
                rc_close(pub);
                priv->phase = 99;
                priv->t_limit = start_msectimer(SETTLE_MS);
            }
            break;

        default:
            guarded = FALSE;
            if(test_msectimer(priv->t_limit)) {
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "TEST: queue limits done",
                    "published",    "%d", priv->published,
                    NULL
                );
                priv->done = TRUE;
                done = TRUE;
            }
            break;
    }

    if(guarded) {
        if(priv->guarded_phase != priv->phase) {
            priv->guarded_phase = priv->phase;      // a new step: a new limit
            priv->t_guard = start_msectimer(STEP_LIMIT_MS);
        } else if(test_msectimer(priv->t_guard)) {
            test_error(gobj, "TEST: the step did not get the packets it waits for", priv->phase, 0);
            done = TRUE;
        }
    }
    if(done) {
        set_yuno_must_die();
    } else {
        set_timeout(priv->timer, 20);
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
GOBJ_DEFINE_GCLASS(C_QUEUE_LIMITS);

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
        {EV_TIMEOUT,            ac_timeout,         0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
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
PUBLIC int register_c_queue_limits(void)
{
    return create_gclass(C_QUEUE_LIMITS);
}
