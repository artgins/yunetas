/****************************************************************************
 *          C_GATE_ACKS.C
 *
 *          Driver of the test of a gate that acknowledges a message to its
 *          device when the message is in the disk: a C_PROT_MQTT2 with
 *          `ack_by_upper_level` in front of a C_QIOGATE. This driver is the
 *          main gclass of the gate: the subscriber of its input side
 *          (C_IOGATE > C_CHANNEL > C_PROT_MQTT2 > C_FAKE_TRANSPORT) and of
 *          its queue. The client's packets are written by hand.
 *
 *              1. Three QoS 1 and one QoS 2 PUBLISH in a row go to the
 *                 queue, which takes them: nothing is answered yet. Their
 *                 PUBACK and PUBREC go when EV_QUEUE_SYNCED says that they
 *                 are in the disk (red against 7.35.0: they were answered at
 *                 once, and a power cut lost them).
 *              2. The upper level acknowledges three messages out of order:
 *                 the PUBACKs go in the order of the messages.
 *              3. A QoS 1 and a QoS 2 PUBLISH sent again (DUP) before they
 *                 are acknowledged: not delivered again, and answered once.
 *                 The QoS 2 sent again after its PUBREC gets another one. A
 *                 QoS 1 with a packet id in use and no DUP is another
 *                 message: delivered, and answered too.
 *              4. A message acknowledged before the upper level returns from
 *                 it is answered at that return.
 *              5. The upper level refuses a message with another one waiting:
 *                 none of the two is answered, the connection ends, and the
 *                 late acknowledgement of the first one does nothing.
 *              6. The next connection (MQTT 5) sends the first one again,
 *                 with its packet id: the acknowledgement of the old one
 *                 does not answer it, its own does. The reason code of a
 *                 PUBACK is the one of what the upper level returned.
 *              7. The disk fails (an EV_TRANGER_SYNCED of -1): the upper
 *                 level ends the connection, and the message is not answered.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <yunetas.h>
#include <c_prot_mqtt2.h>
#include "c_fake_transport.h"
#include "c_gate_acks.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define CHANNEL             "input-1"
#define CLIENT_ID           "gate_cl"
#define CLIENT_ID5          "gate_cl5"
#define USERNAME            "DVES_USER"
#define PASSWORD            "nobody-checks-it"

enum mode {
    TO_THE_QUEUE,   // it goes to the queue, and is acknowledged when it is in the disk
    BY_HAND,        // it is taken, and the test acknowledges it
    AT_ONCE,        // it is acknowledged before returning from it
    REFUSED,        // it is not taken
};

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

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
    hgobj input;
    hgobj prot;
    hgobj fake;
    int phase;
    BOOL mqtt5;             // the protocol of the connection, to parse what the server writes
    gbuffer_t *rx;          // what the protocol wrote, not parsed yet
    json_t *got;            // what the server wrote and what the upper level got, in order
    hgobj queue;
    int mode;               // what the upper level does with a message (enum mode)
    json_t *ack_ids;        // of the messages got in BY_HAND, in order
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
    priv->rx = gbuffer_create(4*1024, 64*1024);
    priv->got = json_array();
    priv->ack_ids = json_array();

    priv->input = gobj_create(
        "__input_side__",
        C_IOGATE,
        json_pack("{s:I}", "subscriber", (json_int_t)(uintptr_t)gobj),
        gobj
    );
    hgobj channel = gobj_create(
        CHANNEL,
        C_CHANNEL,
        json_pack("{s:I}", "subscriber", (json_int_t)(uintptr_t)priv->input),
        priv->input
    );
    priv->prot = gobj_create(
        "gate_prot",
        C_PROT_MQTT2,
        json_pack("{s:b, s:b, s:b}",
            "iamServer", 1,
            "allow_anonymous", 1,
            "ack_by_upper_level", 1
        ),
        channel
    );
    gobj_set_bottom_gobj(channel, priv->prot);

    priv->fake = gobj_create(
        "fake_transport",
        C_FAKE_TRANSPORT,
        json_pack("{s:I}", "sink", (json_int_t)(uintptr_t)gobj),
        priv->prot
    );
    gobj_set_bottom_gobj(priv->prot, priv->fake);
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    GBUFFER_DECREF(priv->rx)
    JSON_DECREF(priv->got)
    JSON_DECREF(priv->ack_ids)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);
    gobj_start_tree(priv->input);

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
    if(gobj_is_running(priv->input)) {
        gobj_stop_tree(priv->input);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Its bottom side never opens: the messages stay in the queue
     */
    priv->queue = gobj_find_service("output-q", TRUE);
    gobj_set_bottom_gobj(priv->queue, gobj);
    gobj_subscribe_event(priv->queue, EV_QUEUE_SYNCED, 0, gobj);
    gobj_start_tree(priv->queue);
    set_timeout(priv->timer, 100);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_unsubscribe_event(priv->queue, EV_QUEUE_SYNCED, 0, gobj);
    gobj_stop_tree(priv->queue);

    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Write the client's bytes into the protocol
 ***************************************************************************/
PRIVATE void peer_sends(hgobj gobj, const uint8_t *bf, size_t len)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = gbuffer_create(len, len);
    gbuffer_append(gbuf, (void *)bf, len);
    gobj_send_event(
        priv->prot,
        EV_RX_DATA,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),    // the kw owns it
        priv->fake
    );
}

/***************************************************************************
 *  Fixed header of a packet: type and a two-byte remaining length
 ***************************************************************************/
PRIVATE size_t put_fixed_header(uint8_t *bf, uint8_t type, size_t remaining)
{
    bf[0] = type;
    bf[1] = (uint8_t)((remaining & 0x7F) | 0x80);
    bf[2] = (uint8_t)(remaining >> 7);
    return 3;
}

/***************************************************************************
 *  A string of the packet: two-byte length, then the bytes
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
 *  CONNECT, MQTT 3.1.1 with a username and a password, or MQTT 5 without
 ***************************************************************************/
PRIVATE void peer_connect(hgobj gobj, BOOL mqtt5)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint8_t bf[512];
    size_t n;

    priv->mqtt5 = mqtt5;
    gobj_send_event(priv->prot, EV_CONNECTED, 0, priv->fake);

    if(mqtt5) {
        static const uint8_t head5[] = {
            0x00, 0x04, 'M', 'Q', 'T', 'T', 0x05,   // protocol name, level 5
            0x02,                                   // flags: clean start
            0x00, 0x3C,                             // keep alive 60 s
            0x00                                    // properties length
        };
        n = put_fixed_header(bf, 0x10, sizeof(head5) + 2 + strlen(CLIENT_ID5));
        memcpy(bf + n, head5, sizeof(head5));
        n += sizeof(head5);
        n += put_string(bf + n, CLIENT_ID5);
    } else {
        static const uint8_t head311[] = {
            0x00, 0x04, 'M', 'Q', 'T', 'T', 0x04,   // protocol name, level 4 (3.1.1)
            0xC2,                                   // flags: username, password, clean session
            0x00, 0x3C                              // keep alive 60 s
        };
        n = put_fixed_header(bf, 0x10,
            sizeof(head311) + 2 + strlen(CLIENT_ID) + 2 + strlen(USERNAME) + 2 + strlen(PASSWORD)
        );
        memcpy(bf + n, head311, sizeof(head311));
        n += sizeof(head311);
        n += put_string(bf + n, CLIENT_ID);
        n += put_string(bf + n, USERNAME);
        n += put_string(bf + n, PASSWORD);
    }
    peer_sends(gobj, bf, n);
}

/***************************************************************************
 *  PUBLISH
 ***************************************************************************/
PRIVATE void peer_publish(hgobj gobj, int qos, BOOL dup, uint16_t mid, const char *topic, const char *payload)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint8_t bf[512];
    size_t n;

    size_t remaining = 2 + strlen(topic) + (qos? 2 : 0) + (priv->mqtt5? 1 : 0) + strlen(payload);
    n = put_fixed_header(bf, (uint8_t)(0x30 | (dup? 0x08 : 0) | (qos << 1)), remaining);
    n += put_string(bf + n, topic);
    if(qos) {
        bf[n++] = (uint8_t)(mid >> 8);
        bf[n++] = (uint8_t)(mid & 0xFF);
    }
    if(priv->mqtt5) {
        bf[n++] = 0x00;     // properties length
    }
    memcpy(bf + n, payload, strlen(payload));
    n += strlen(payload);
    peer_sends(gobj, bf, n);
}

/***************************************************************************
 *  PUBACK (0x40), PUBREC (0x50), PUBREL (0x62), PUBCOMP (0x70)
 ***************************************************************************/
PRIVATE void peer_ack(hgobj gobj, uint8_t type, uint16_t mid)
{
    uint8_t bf[4] = {type, 0x02, (uint8_t)(mid >> 8), (uint8_t)(mid & 0xFF)};
    peer_sends(gobj, bf, sizeof(bf));
}

/***************************************************************************
 *  What the server wrote, as lines in `got`
 ***************************************************************************/
PRIVATE void parse_rx(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    while(gbuffer_leftbytes(priv->rx) >= 2) {
        const uint8_t *p = gbuffer_cur_rd_pointer(priv->rx);
        size_t avail = gbuffer_leftbytes(priv->rx);
        uint32_t remaining = 0;
        uint32_t multiplier = 1;
        size_t hdr = 1;
        while(hdr < avail) {
            uint8_t b = p[hdr++];
            remaining += (b & 0x7F) * multiplier;
            multiplier *= 128;
            if(!(b & 0x80)) {
                break;
            }
        }
        if(hdr + remaining > avail) {
            return; // incomplete
        }
        uint8_t type = p[0] >> 4;
        const uint8_t *v = p + hdr;
        int mid = (remaining >= 2)? ((v[0] << 8) | v[1]) : 0;
        char line[256];
        line[0] = 0;

        switch(type) {
            case 2:     // CONNACK
                snprintf(line, sizeof(line), "CONNACK %d", remaining >= 2? v[1] : -1);
                break;
            case 3:     // PUBLISH
                {
                    int qos = (p[0] >> 1) & 0x03;
                    int tlen = (v[0] << 8) | v[1];
                    uint32_t i = 2 + tlen + (qos? 2 : 0);
                    if(priv->mqtt5) {
                        i += 1 + v[i];
                    }
                    snprintf(line, sizeof(line), "PUBLISH %.*s q%d %.*s",
                        tlen, (const char *)v + 2, qos, (int)(remaining - i), (const char *)v + i
                    );
                }
                break;
            case 4:     // PUBACK
                snprintf(line, sizeof(line), "PUBACK %d %d", mid, remaining > 2? v[2] : 0);
                break;
            case 5:     // PUBREC
                snprintf(line, sizeof(line), "PUBREC %d", mid);
                break;
            case 6:     // PUBREL
                snprintf(line, sizeof(line), "PUBREL %d", mid);
                break;
            case 7:     // PUBCOMP
                snprintf(line, sizeof(line), "PUBCOMP %d", mid);
                break;
            case 9:     // SUBACK
            case 11:    // UNSUBACK
                {
                    int l = snprintf(line, sizeof(line), "%s %d", type==9? "SUBACK":"UNSUBACK", mid);
                    uint32_t i = 2;
                    if(priv->mqtt5) {
                        i += 1 + v[2];
                    }
                    for(; i < remaining && l < (int)sizeof(line) - 8; i++) {
                        l += snprintf(line + l, sizeof(line) - l, " %d", v[i]);
                    }
                }
                break;
            case 14:    // DISCONNECT
                snprintf(line, sizeof(line), "DISCONNECT %d", remaining >= 1? v[0] : 0);
                break;
            default:
                snprintf(line, sizeof(line), "TYPE %d", type);
                break;
        }
        json_array_append_new(priv->got, json_string(line));
        gbuffer_get(priv->rx, hdr + remaining);
    }
}

/***************************************************************************
 *  Compare what was got with the lines expected, and forget it
 ***************************************************************************/
PRIVATE void expect(hgobj gobj, const char *step, const char **lines)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    parse_rx(gobj);

    json_t *expected = json_array();
    for(int i=0; lines[i]; i++) {
        json_array_append_new(expected, json_string(lines[i]));
    }
    if(!json_equal(priv->got, expected)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: not what was expected",
            "step",         "%s", step,
            "got",          "%j", priv->got,
            "expected",     "%j", expected,
            NULL
        );
    }
    JSON_DECREF(expected)
    json_array_clear(priv->got);
}

/***************************************************************************
 *  Acknowledge a message to its device, by the channel it came in by
 ***************************************************************************/
PRIVATE void acknowledge(hgobj gobj, const char *channel_name, json_int_t ack_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj channel = gobj_child_by_name(priv->input, channel_name);
    if(!channel || !gobj_read_bool_attr(channel, "opened")) {
        return; // the device has left: it sends the message again
    }
    gobj_send_event(priv->input, EV_SEND_MESSAGE,
        json_pack("{s:I, s:{s:s}}", "mqtt_ack", ack_id, "__temp__", "channel", channel_name), gobj
    );
}

/***************************************************************************
 *  Acknowledge the nth message got by hand
 ***************************************************************************/
PRIVATE void acknowledge_nth(hgobj gobj, int nth)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    acknowledge(gobj, CHANNEL, json_integer_value(json_array_get(priv->ack_ids, nth)));
}

/***************************************************************************
 *  The messages go to the queue. What EV_QUEUE_SYNCED does is in phase 2
 ***************************************************************************/
PRIVATE void run_queue(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->mode = TO_THE_QUEUE;
    peer_connect(gobj, FALSE);
    expect(gobj, "1. CONNECT 3.1.1", (const char *[]){
        "OPEN " CLIENT_ID,
        "CONNACK 0",
        NULL
    });

    peer_publish(gobj, 1, FALSE, 1, "t/1", "p1");
    peer_publish(gobj, 1, FALSE, 2, "t/1", "p2");
    peer_publish(gobj, 2, FALSE, 3, "t/2", "p3");
    peer_publish(gobj, 1, FALSE, 4, "t/1", "p4");
    expect(gobj, "1. PUBLISH taken by the queue, not in the disk yet", (const char *[]){
        "MSG t/1 q1 p1",
        "MSG t/1 q1 p2",
        "MSG t/2 q2 p3",
        "MSG t/1 q1 p4",
        NULL
    });
}

/***************************************************************************
 *  The messages are taken, and acknowledged by hand
 ***************************************************************************/
PRIVATE void run_by_hand(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    peer_ack(gobj, 0x62, 3);
    expect(gobj, "1. PUBREL of the QoS 2", (const char *[]){
        "PUBCOMP 3",
        NULL
    });

    priv->mode = BY_HAND;
    peer_publish(gobj, 1, FALSE, 5, "t/1", "p5");
    peer_publish(gobj, 1, FALSE, 6, "t/1", "p6");
    peer_publish(gobj, 1, FALSE, 7, "t/1", "p7");
    acknowledge_nth(gobj, 2);
    expect(gobj, "2. the third one acknowledged, it waits for the first", (const char *[]){
        "MSG t/1 q1 p5",
        "MSG t/1 q1 p6",
        "MSG t/1 q1 p7",
        NULL
    });
    acknowledge_nth(gobj, 0);
    acknowledge_nth(gobj, 1);
    expect(gobj, "2. PUBACK in the order of the messages", (const char *[]){
        "PUBACK 5 0",
        "PUBACK 6 0",
        "PUBACK 7 0",
        NULL
    });

    json_array_clear(priv->ack_ids);
    peer_publish(gobj, 1, FALSE, 8, "t/1", "p8");
    peer_publish(gobj, 1, TRUE, 8, "t/1", "p8");
    peer_publish(gobj, 2, FALSE, 9, "t/2", "p9");
    peer_publish(gobj, 2, TRUE, 9, "t/2", "p9");
    peer_publish(gobj, 1, FALSE, 8, "t/1", "p8b");
    expect(gobj, "3. sent again before they are acknowledged", (const char *[]){
        "MSG t/1 q1 p8",
        "MSG t/2 q2 p9",
        "MSG t/1 q1 p8b",
        NULL
    });
    acknowledge_nth(gobj, 0);
    acknowledge_nth(gobj, 1);
    acknowledge_nth(gobj, 2);
    peer_publish(gobj, 2, TRUE, 9, "t/2", "p9");
    peer_ack(gobj, 0x62, 9);
    expect(gobj, "3. answered once", (const char *[]){
        "PUBACK 8 0",
        "PUBREC 9",
        "PUBACK 8 0",
        "PUBREC 9",
        "PUBCOMP 9",
        NULL
    });

    priv->mode = AT_ONCE;
    peer_publish(gobj, 1, FALSE, 10, "t/1", "p10");
    expect(gobj, "4. acknowledged before its return", (const char *[]){
        "MSG t/1 q1 p10",
        "PUBACK 10 0",
        NULL
    });

    json_array_clear(priv->ack_ids);
    priv->mode = BY_HAND;
    peer_publish(gobj, 1, FALSE, 11, "t/1", "p11");
    priv->mode = REFUSED;
    peer_publish(gobj, 1, FALSE, 12, "t/1", "p12");
    acknowledge_nth(gobj, 0);
    expect(gobj, "5. the second one refused", (const char *[]){
        "MSG t/1 q1 p11",
        "MSG t/1 q1 p12",
        NULL
    });
}

/***************************************************************************
 *  The next connection
 ***************************************************************************/
PRIVATE void run_mqtt5(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    expect(gobj, "5. the drop", (const char *[]){
        "CLOSE " CLIENT_ID,
        NULL
    });

    peer_connect(gobj, TRUE);
    priv->mode = BY_HAND;
    peer_publish(gobj, 1, TRUE, 11, "t/1", "p11");
    acknowledge_nth(gobj, 0);
    expect(gobj, "6. the old acknowledgement does not answer the message sent again", (const char *[]){
        "OPEN " CLIENT_ID5,
        "CONNACK 0",
        "MSG t/1 q1 p11",
        NULL
    });
    acknowledge_nth(gobj, 1);
    priv->mode = AT_ONCE;
    peer_publish(gobj, 1, FALSE, 12, "t/1", "p12");
    expect(gobj, "6. its own does", (const char *[]){
        "PUBACK 11 16",
        "MSG t/1 q1 p12",
        "PUBACK 12 0",
        NULL
    });

    priv->mode = TO_THE_QUEUE;
    peer_publish(gobj, 1, FALSE, 13, "t/1", "p13");
    gobj_send_event(priv->queue, EV_TRANGER_SYNCED,
        json_pack("{s:I, s:i}", "gen", (json_int_t)INT64_MAX, "result", -1), gobj
    );
    expect(gobj, "7. the disk fails", (const char *[]){
        "MSG t/1 q1 p13",
        "SYNCED -1 13",
        "DISCONNECT 0",
        NULL
    });
    gobj_send_event(priv->prot, EV_DISCONNECTED, 0, priv->fake);    // the client closes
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
            run_queue(gobj);
            set_timeout(priv->timer, 300);  // the sync of the queue
            break;

        case 2:
            expect(gobj, "1. in the disk", (const char *[]){
                "SYNCED 0 1",       // the sync that the first one asked
                "PUBACK 1 0",
                "SYNCED 0 2 3 4",   // the others came while it was on
                "PUBACK 2 0",
                "PUBREC 3",
                "PUBACK 4 0",
                NULL
            });
            run_by_hand(gobj);
            set_timeout(priv->timer, 100);  // the drop comes on the next cycle
            break;

        case 3:
            run_mqtt5(gobj);
            set_timeout(priv->timer, 300);
            break;

        default:
            expect(gobj, "7. the drop, and nothing more of the queue", (const char *[]){
                "CLOSE " CLIENT_ID5,
                NULL
            });
            if(gobj_read_integer_attr(priv->queue, "acks_waiting") != 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "TEST: the queue has senders waiting",
                    NULL
                );
            }
            set_yuno_must_die();
            break;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What the protocol writes, through the fake transport
 ***************************************************************************/
PRIVATE int ac_rx_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    if(gbuf) {
        gbuffer_append_gbuf(priv->rx, gbuf);
    }
    parse_rx(gobj);     // keep the order of what is written and what is published

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A CONNECT: no session kept, so no session present
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_append_new(priv->got,
        json_sprintf("OPEN %s", kw_get_str(gobj, kw, "id", "", KW_REQUIRED))
    );

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_append_new(priv->got,
        json_sprintf("CLOSE %s", kw_get_str(gobj, kw, "client_id", "", KW_REQUIRED))
    );

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A message of the client
 ***************************************************************************/
PRIVATE int ac_mqtt_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *topic = kw_get_str(gobj, kw, "topic", "", KW_REQUIRED);
    int qos = (int)kw_get_int(gobj, kw, "qos", 0, KW_REQUIRED);
    int mid = (int)kw_get_int(gobj, kw, "mid", 0, KW_REQUIRED);
    json_int_t ack_id = kw_get_int(gobj, kw, "ack_id", 0, KW_REQUIRED);
    const char *channel = kw_get_str(gobj, kw, "__temp__`channel", "", KW_REQUIRED);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    char payload[64];
    snprintf(payload, sizeof(payload), "%.*s",
        (int)gbuffer_leftbytes(gbuf), (const char *)gbuffer_cur_rd_pointer(gbuf)
    );
    json_array_append_new(priv->got, json_sprintf("MSG %s q%d %s", topic, qos, payload));

    int ret = 0;
    switch(priv->mode) {
        case TO_THE_QUEUE:
            ret = gobj_send_event(priv->queue, EV_SEND_MESSAGE,
                json_pack("{s:s, s:s, s:{s:{s:i, s:s, s:I}}}",
                    "id", topic,
                    "payload", payload,
                    "__temp__", "ack", "mid", mid, "channel", channel, "ack_id", ack_id
                ),
                gobj
            );
            break;
        case BY_HAND:
            json_array_append_new(priv->ack_ids, json_integer(ack_id));
            break;
        case AT_ONCE:
            acknowledge(gobj, channel, ack_id);
            ret = 1;
            break;
        case REFUSED:
        default:
            ret = -1;
            break;
    }

    KW_DECREF(kw)
    return ret;
}

/***************************************************************************
 *  Messages of the queue are in the disk, or not
 ***************************************************************************/
PRIVATE int ac_queue_synced(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t result = kw_get_int(gobj, kw, "result", -100, KW_REQUIRED);
    char line[128];
    int n = snprintf(line, sizeof(line), "SYNCED %d", (int)result);
    json_t *jn_acks = kw_get_list(gobj, kw, "acks", 0, KW_REQUIRED);
    int idx; json_t *jn_ack;
    json_array_foreach(jn_acks, idx, jn_ack) {
        n += snprintf(line + n, sizeof(line) - n, " %d", (int)kw_get_int(gobj, jn_ack, "mid", 0, KW_REQUIRED));
    }
    json_array_append_new(priv->got, json_string(line));

    json_array_foreach(jn_acks, idx, jn_ack) {
        const char *channel = kw_get_str(gobj, jn_ack, "channel", "", KW_REQUIRED);
        if(result < 0) {
            gobj_send_event(priv->input, EV_DROP, json_pack("{s:{s:s}}", "__temp__", "channel", channel), gobj);
        } else {
            acknowledge(gobj, channel, kw_get_int(gobj, jn_ack, "ack_id", 0, KW_REQUIRED));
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
GOBJ_DEFINE_GCLASS(C_GATE_ACKS);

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
        {EV_RX_DATA,            ac_rx_data,         0},
        {EV_ON_OPEN,            ac_on_open,         0},
        {EV_ON_CLOSE,           ac_on_close,        0},
        {EV_MQTT_MESSAGE,     ac_mqtt_message,  0},
        {EV_QUEUE_SYNCED,       ac_queue_synced,    0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_RX_DATA,            0},
        {EV_ON_OPEN,            0},
        {EV_ON_CLOSE,           0},
        {EV_MQTT_MESSAGE,     0},
        {EV_QUEUE_SYNCED,       0},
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
PUBLIC int register_c_gate_acks(void)
{
    return create_gclass(C_GATE_ACKS);
}
