/****************************************************************************
 *          C_PUBLISH_OVERSIZE.C
 *
 *          Driver of the test of the PUBLISH a broker does not send to a
 *          subscriber because it is past the Maximum Packet Size the
 *          subscriber announced [MQTT-3.1.2-25]. Two RAW MQTT 5 clients on
 *          plain sockets of this driver:
 *
 *              S connects with Maximum Packet Size 60 and Topic Alias
 *              Maximum 10, and subscribes to o/# (QoS 0).
 *
 *              P publishes (QoS 0, each with a Message Expiry Interval, so
 *              the broker makes two properties for each forward: the
 *              expiry and the topic alias):
 *                  1. 50 messages of 100 bytes to o/a: none fits in 60;
 *                  2. "ok1" to o/a;
 *                  3. "ok2" to o/a;
 *                  4. one message of 100 bytes to o/b: it does not fit;
 *                  5. "ok3" to o/b.
 *
 *          S must get exactly three PUBLISH:
 *              "ok1" with the topic o/a and the alias 1 (the first packet
 *                  that tells S the alias);
 *              "ok2" with an empty topic and the alias 1;
 *              "ok3" with the topic o/b and the alias 2.
 *          The broker says the 51 drops with ONE WARNING ("Dropping too
 *          large outgoing PUBLISH") and counts them in the
 *          `msgs_dropped_oversize` of the connection, and ends with no leak.
 *
 *          Up to 7.33.0 send__publish() held the alias of a topic before
 *          it knew that the packet went, and freed its two properties only
 *          when it did: "ok1" came with an EMPTY topic and the alias 1,
 *          which S had never been told (a Protocol Error for a client: it
 *          disconnects), "ok3" the same with the alias 2, each drop logged
 *          a WARNING, and 2 json per drop were never freed (red with
 *          CONFIG_DEBUG_TRACK_MEMORY: "system memory not free").
 *
 *          Each step waits for the packet it depends on. The timer is only
 *          a guard that names the step that did not come.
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
#include "c_publish_oversize.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_PORT         18132
#define SUB_CLIENT_ID       "ovs_sub"
#define N_TOO_LARGE         50          // to o/a, and one more to o/b
#define TOO_LARGE_PAYLOAD   100
#define MAX_PUBLISH         8
#define STEP_LIMIT_MS       20000       // a limit for a hang, no measure of speed

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    char topic[16];
    int alias;          // 0: none
    char payload[16];
} publish_got_t;

typedef struct {
    int fd;
    uint8_t rx[4096];
    size_t rxlen;
    int connack;        // -1: not come
    int suback;
    int pingresp;
    int n_publish;
    publish_got_t publish[MAX_PUBLISH];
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
    uint64_t t_limit;       // guard of the step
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
PRIVATE void test_error(hgobj gobj, const char *msg, const char *got, const char *expected)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", msg,
        "got",          "%s", got,
        "expected",     "%s", expected,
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
}

/***************************************************************************
 *  The raw client writes: all of it fits in the send buffer of its socket
 *  (a few KB), and the broker reads it in the loop of this same process
 ***************************************************************************/
PRIVATE void rc_send(hgobj gobj, raw_client_t *rc, const void *bf, size_t len)
{
    if(rc->fd < 0) {
        return; // Error already logged
    }
    ssize_t sent = send(rc->fd, bf, len, MSG_DONTWAIT|MSG_NOSIGNAL);
    if(sent != (ssize_t)len) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: the raw client cannot write",
            "sent",         "%d", (int)sent,
            "len",          "%d", (int)len,
            "errno",        "%s", strerror(errno),
            NULL
        );
    }
}

/***************************************************************************
 *  A PUBLISH of MQTT 5 the broker forwarded (QoS 0): its topic, its Topic
 *  Alias and its payload, as they are on the wire
 ***************************************************************************/
PRIVATE void rc_publish(hgobj gobj, raw_client_t *rc, const uint8_t *body, size_t len)
{
    if(rc->n_publish >= MAX_PUBLISH) {
        rc->n_publish++;
        return;     // said by the check of the count
    }
    publish_got_t *got = &rc->publish[rc->n_publish++];

    size_t tlen = len >= 2? (((size_t)body[0] << 8) | body[1]) : len;
    if(2 + tlen + 1 > len || tlen >= sizeof(got->topic) || body[2 + tlen] > 0x7F) {
        test_error(gobj, "TEST: a PUBLISH that cannot be read", "", "");
        return;
    }
    memcpy(got->topic, body + 2, tlen);
    size_t proplen = body[2 + tlen];
    const uint8_t *prop = body + 2 + tlen + 1;
    if(2 + tlen + 1 + proplen > len) {
        test_error(gobj, "TEST: a PUBLISH with properties past its end", "", "");
        return;
    }
    size_t i = 0;
    while(i < proplen) {
        if(prop[i] == 0x23 && i + 3 <= proplen) {           // Topic Alias
            got->alias = (prop[i + 1] << 8) | prop[i + 2];
            i += 3;
        } else if(prop[i] == 0x02 && i + 5 <= proplen) {    // Message Expiry Interval
            i += 5;
        } else {
            test_error(gobj, "TEST: a PUBLISH with a property not expected", "", "");
            return;
        }
    }
    size_t plen = len - (2 + tlen + 1 + proplen);
    if(plen >= sizeof(got->payload)) {
        plen = sizeof(got->payload) - 1;
    }
    memcpy(got->payload, prop + proplen, plen);
}

/***************************************************************************
 *  Read what came for a raw client, and note its packets
 ***************************************************************************/
PRIVATE void rc_poll(hgobj gobj, raw_client_t *rc)
{
    if(rc->fd < 0) {
        return;
    }
    ssize_t got;
    while((got = recv(rc->fd, rc->rx + rc->rxlen, sizeof(rc->rx) - rc->rxlen, MSG_DONTWAIT)) > 0) {
        rc->rxlen += (size_t)got;
        size_t off = 0;
        while(rc->rxlen - off >= 2) {
            size_t remaining = rc->rx[off + 1];     // every packet of this test is shorter than 128
            if(remaining > 0x7F) {
                test_error(gobj, "TEST: a packet longer than expected", "", "");
                rc->rxlen = 0;
                return;
            }
            if(rc->rxlen - off < 2 + remaining) {
                break;
            }
            const uint8_t *body = rc->rx + off + 2;
            switch(rc->rx[off] & 0xF0) {
                case 0x20:  // CONNACK
                    rc->connack = remaining >= 2? body[1] : 0xFF;
                    break;
                case 0x90:  // SUBACK
                    rc->suback++;
                    break;
                case 0xD0:  // PINGRESP
                    rc->pingresp++;
                    break;
                case 0x30:  // PUBLISH
                    rc_publish(gobj, rc, body, remaining);
                    break;
                default:
                    test_error(gobj, "TEST: a packet not expected", "", "");
                    break;
            }
            off += 2 + remaining;
        }
        memmove(rc->rx, rc->rx + off, rc->rxlen - off);
        rc->rxlen -= off;
    }
}

/***************************************************************************
 *  A QoS 0 PUBLISH of MQTT 5 with a Message Expiry Interval of 60 s
 ***************************************************************************/
PRIVATE void send_publish(hgobj gobj, raw_client_t *rc, const char *topic, const char *payload, size_t payloadlen)
{
    uint8_t bf[160];
    size_t tlen = strlen(topic);
    size_t n = 0;

    bf[n++] = 0x30;
    bf[n++] = (uint8_t)(2 + tlen + 1 + 5 + payloadlen);     // under 128
    bf[n++] = 0x00;
    bf[n++] = (uint8_t)tlen;
    memcpy(bf + n, topic, tlen);
    n += tlen;
    bf[n++] = 0x05;     // properties length
    bf[n++] = 0x02;     // Message Expiry Interval
    bf[n++] = 0x00;
    bf[n++] = 0x00;
    bf[n++] = 0x00;
    bf[n++] = 0x3C;
    memcpy(bf + n, payload, payloadlen);
    n += payloadlen;
    rc_send(gobj, rc, bf, n);
}

/***************************************************************************
 *  The broker's side of the connection of a client id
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
 *  What S got against what it must get
 ***************************************************************************/
PRIVATE void check_publish(hgobj gobj, int idx, const char *topic, int alias, const char *payload)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    publish_got_t *got = &priv->sub.publish[idx];
    char s_got[80];
    char s_expected[80];

    snprintf(s_got, sizeof(s_got), "topic '%s' alias %d payload '%s'", got->topic, got->alias, got->payload);
    snprintf(s_expected, sizeof(s_expected), "topic '%s' alias %d payload '%s'", topic, alias, payload);
    if(strcmp(s_got, s_expected) != 0) {
        test_error(gobj, "TEST: a PUBLISH after a drop by size came with the wrong topic or alias",
            s_got, s_expected
        );
    }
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
    BOOL done = FALSE;
    BOOL guarded = TRUE;    // the step has a limit to get what it waits for

    rc_poll(gobj, &priv->sub);
    rc_poll(gobj, &priv->pub);

    switch(priv->phase) {
        case 0:
            {
                static const uint8_t connect[] = {
                    0x10, 28,                               // CONNECT, remaining length
                    0x00, 0x04, 'M', 'Q', 'T', 'T', 0x05,   // protocol name, level 5
                    0x02,                                   // flags: clean start
                    0x00, 0x00,                             // keep alive 0: no timer
                    0x08,                                   // properties length
                    0x27, 0x00, 0x00, 0x00, 0x3C,           // Maximum Packet Size 60
                    0x22, 0x00, 0x0A,                       // Topic Alias Maximum 10
                    0x00, 0x07, 'o', 'v', 's', '_', 's', 'u', 'b'
                };
                static const uint8_t subscribe[] = {
                    0x82, 0x09, 0x00, 0x01,                 // SUBSCRIBE, packet id 1
                    0x00,                                   // properties length
                    0x00, 0x03, 'o', '/', '#', 0x00         // o/# QoS 0
                };
                rc_connect(gobj, &priv->sub);
                rc_send(gobj, &priv->sub, connect, sizeof(connect));
                rc_send(gobj, &priv->sub, subscribe, sizeof(subscribe));
                priv->phase++;
                priv->t_limit = start_msectimer(STEP_LIMIT_MS);
            }
            break;

        case 1:
            if(priv->sub.suback) {
                static const uint8_t connect[] = {
                    0x10, 20,                               // CONNECT, remaining length
                    0x00, 0x04, 'M', 'Q', 'T', 'T', 0x05,   // protocol name, level 5
                    0x02,                                   // flags: clean start
                    0x00, 0x00,                             // keep alive 0: no timer
                    0x00,                                   // properties length
                    0x00, 0x07, 'o', 'v', 's', '_', 'p', 'u', 'b'
                };
                rc_connect(gobj, &priv->pub);
                rc_send(gobj, &priv->pub, connect, sizeof(connect));
                priv->phase++;
                priv->t_limit = start_msectimer(STEP_LIMIT_MS);
            }
            break;

        case 2:
            if(priv->pub.connack == 0) {
                static const uint8_t pingreq[] = {0xC0, 0x00};
                char large[TOO_LARGE_PAYLOAD];
                memset(large, 'p', sizeof(large));
                for(int i=0; i<N_TOO_LARGE; i++) {
                    send_publish(gobj, &priv->pub, "o/a", large, sizeof(large));
                }
                send_publish(gobj, &priv->pub, "o/a", "ok1", 3);
                send_publish(gobj, &priv->pub, "o/a", "ok2", 3);
                send_publish(gobj, &priv->pub, "o/b", large, sizeof(large));
                send_publish(gobj, &priv->pub, "o/b", "ok3", 3);
                rc_send(gobj, &priv->pub, pingreq, sizeof(pingreq));    // answered once all are taken
                priv->phase++;
                priv->t_limit = start_msectimer(STEP_LIMIT_MS);
            }
            break;

        case 3:
            if(priv->pub.pingresp && priv->sub.n_publish >= 3) {
                priv->phase++;
                priv->t_limit = start_msectimer(300);   // nothing more must come
            }
            break;

        case 4:
            guarded = FALSE;
            if(test_msectimer(priv->t_limit)) {
                if(priv->sub.n_publish != 3) {
                    char s_got[16];
                    snprintf(s_got, sizeof(s_got), "%d", priv->sub.n_publish);
                    test_error(gobj, "TEST: the subscriber did not get the three PUBLISH that fit", s_got, "3");
                }
                check_publish(gobj, 0, "o/a", 1, "ok1");
                check_publish(gobj, 1, "", 1, "ok2");
                check_publish(gobj, 2, "o/b", 2, "ok3");

                hgobj prot = broker_side_of(SUB_CLIENT_ID);
                json_int_t dropped = (prot && gobj_has_attr(prot, "msgs_dropped_oversize"))?
                    gobj_read_integer_attr(prot, "msgs_dropped_oversize") : -1;
                if(dropped != N_TOO_LARGE + 1) {
                    char s_got[16];
                    char s_expected[16];
                    snprintf(s_got, sizeof(s_got), "%d", (int)dropped);
                    snprintf(s_expected, sizeof(s_expected), "%d", N_TOO_LARGE + 1);
                    test_error(gobj, "TEST: msgs_dropped_oversize does not count the PUBLISH dropped by size",
                        s_got, s_expected
                    );
                }

                static const uint8_t disconnect[] = {0xE0, 0x00};
                rc_send(gobj, &priv->sub, disconnect, sizeof(disconnect));
                rc_send(gobj, &priv->pub, disconnect, sizeof(disconnect));
                rc_close(&priv->sub);
                rc_close(&priv->pub);
                priv->phase++;
                priv->t_limit = start_msectimer(500);   // the broker closes its sides
            }
            break;

        default:
            guarded = FALSE;
            if(test_msectimer(priv->t_limit)) {
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "TEST: publish oversize done",
                    NULL
                );
                priv->done = TRUE;
                done = TRUE;
            }
            break;
    }

    if(guarded && test_msectimer(priv->t_limit)) {
        char s_phase[16];
        snprintf(s_phase, sizeof(s_phase), "%d", priv->phase);
        test_error(gobj, "TEST: the step did not get the packet it waits for", s_phase, "");
        done = TRUE;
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
GOBJ_DEFINE_GCLASS(C_PUBLISH_OVERSIZE);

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
PUBLIC int register_c_publish_oversize(void)
{
    return create_gclass(C_PUBLISH_OVERSIZE);
}
