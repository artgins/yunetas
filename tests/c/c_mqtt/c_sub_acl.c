/****************************************************************************
 *          C_SUB_ACL.C
 *
 *          Driver of the test of what a SUBSCRIBE is refused and granted.
 *
 *          The broker has enable_acl on, `deny_subscribes`
 *          ["denied/topic"], and its treedb (authored here):
 *
 *              g_plus    subscribe_acl=["room/+", "tree/#", "end/marker"]
 *              g_open    (no patterns: allow-all)
 *              acl_plus                                  -> g_plus
 *              acl_deny, acl_victim, acl_ghost,
 *              acl_evil, acl_pub                         -> g_open
 *
 *          The clients are RAW: C_TCPs of this gclass that write the MQTT
 *          3.1.1 packets by hand. Five of them subscribe, one after the
 *          other, and the SUBACK of each is compared code by code:
 *
 *              1. acl_plus: a `+` of a pattern grants one level, never the
 *                 `#` that asks for all of them. `room/#` and
 *                 `$share/g/room/#` are refused (0x80); `room/+`, `room/a`,
 *                 `tree/+/x` and `tree/#` are granted; `other/x`, of no
 *                 pattern, is refused. Up to 7.33.0 `room/+` granted
 *                 `room/#`: the pattern was compared as if the filter
 *                 asked were a topic, and its `+` took the `#` as a level.
 *              2. acl_deny: a topic of deny_subscribes is refused as it is
 *                 and as the filter of a shared subscription
 *                 (`$share/g/denied/topic`, granted up to 7.33.0).
 *                 `denied/+` and `denied/other` are granted: the list
 *                 names filters, it protects no topic.
 *              3. acl_victim subscribes `t/x`, and acl_ghost nothing but
 *                 the marker.
 *              4. acl_evil subscribes `t/x/@subs/acl_ghost`. "@subs" was
 *                 the key where a node of the subscription tree kept its
 *                 subscribers, beside the keys of its child levels: up to
 *                 7.33.0 that filter went INTO the subscribers of `t/x`
 *                 and made acl_ghost one of them.
 *
 *          Then acl_pub publishes (QoS 0) `room/a/deep`, `room/a`, `t/x`,
 *          `t/x/@subs/acl_ghost`, `denied/topic` and `end/marker`, which
 *          every subscriber has: when a client gets the marker, it has got
 *          all it was going to get. Each must have got exactly its own.
 *
 *              5. acl_evil subscribes `t/x/@subs/acl_victim/qos/z`: up to
 *                 7.33.0 the path ended in the integer that held the QoS
 *                 of acl_victim, the SUBSCRIBE got no SUBACK and the node
 *                 made for it was released twice. acl_pub publishes `t/x`,
 *                 that topic and the marker again.
 *
 *          Each step waits for the packet it depends on (CONNACK, SUBACK,
 *          the marker), read from the bytes each client receives. The
 *          timer is only a guard: it fires when a step does not come, and
 *          the test fails naming it.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <yunetas.h>
#include <c_prot_mqtt2.h>
#include "c_sub_acl.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_URL      "tcp://127.0.0.1:18142"
#define TREEDB_SERVICE  "treedb_mqtt_broker"
#define GUARD_MSEC      5000    // a step that does not come in this time fails the test; well under the 10 s of the auto kill

#define MARKER_TOPIC    "end/marker"
#define ROUNDS          2       // the times acl_pub publishes, each ended by the marker

/*
 *  The clients, and the index of each one's transport and receive buffer
 */
typedef enum {
    CL_PLUS = 0,    // acl_plus: its group grants `room/+`, `tree/#` and the marker
    CL_DENY,        // acl_deny: asks for the topic of deny_subscribes
    CL_VICTIM,      // acl_victim: subscribes `t/x`
    CL_GHOST,       // acl_ghost: subscribes the marker only
    CL_EVIL,        // acl_evil: subscribes filters with a level "@subs"
    CL_PUB,         // acl_pub: publishes
    CL_MAX
} client_t;
#define CL_SUBSCRIBERS  CL_PUB  // the clients before it subscribe

PRIVATE const char *client_ids[CL_MAX] = {
    "acl_plus", "acl_deny", "acl_victim", "acl_ghost", "acl_evil", "acl_pub"
};

/*
 *  What each subscriber asks for, and the SUBACK code of each filter
 */
#define MAX_FILTERS     8
typedef struct {
    const char *filters[MAX_FILTERS + 1];
    uint8_t codes[MAX_FILTERS];
} subscribe_t;

PRIVATE const subscribe_t subscribes[CL_SUBSCRIBERS] = {
    [CL_PLUS] = {
        {"room/#", "room/+", "room/a", "tree/+/x", "tree/#", "$share/g/room/#", "other/x", MARKER_TOPIC, NULL},
        {0x80,     0x00,     0x00,     0x00,       0x00,     0x80,              0x80,      0x00}
    },
    [CL_DENY] = {
        {"$share/g/denied/topic", "denied/topic", "denied/+", "denied/other", MARKER_TOPIC, NULL},
        {0x80,                    0x80,           0x00,       0x00,           0x00}
    },
    [CL_VICTIM] = {
        {"t/x", MARKER_TOPIC, NULL},
        {0x00,  0x00}
    },
    [CL_GHOST] = {
        {MARKER_TOPIC, NULL},
        {0x00}
    },
    [CL_EVIL] = {
        {"t/x/@subs/acl_ghost", MARKER_TOPIC, NULL},
        {0x00,                  0x00}
    },
};

#define EVIL_FILTER2    "t/x/@subs/acl_victim/qos/z"    // the second SUBSCRIBE of acl_evil

/*
 *  What acl_pub publishes in each round, and the topics each subscriber
 *  must have got at the end, in their order
 */
PRIVATE const char *publishes[ROUNDS][8] = {
    {"room/a/deep", "room/a", "t/x", "t/x/@subs/acl_ghost", "denied/topic", MARKER_TOPIC, NULL},
    {"t/x", EVIL_FILTER2, MARKER_TOPIC, NULL},
};

PRIVATE const char *expected_topics[CL_SUBSCRIBERS] = {
    [CL_PLUS]   = "room/a," MARKER_TOPIC "," MARKER_TOPIC ",",
    [CL_DENY]   = "denied/topic," MARKER_TOPIC "," MARKER_TOPIC ",",
    [CL_VICTIM] = "t/x," MARKER_TOPIC ",t/x," MARKER_TOPIC ",",
    [CL_GHOST]  = MARKER_TOPIC "," MARKER_TOPIC ",",
    [CL_EVIL]   = "t/x/@subs/acl_ghost," MARKER_TOPIC "," EVIL_FILTER2 "," MARKER_TOPIC ",",
};

/*
 *  MQTT 3.1.1 packet types
 */
#define PKT_CONNACK     2
#define PKT_PUBLISH     3
#define PKT_SUBACK      9

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void send_bytes(hgobj gobj, hgobj gobj_tcp, const uint8_t *bf, size_t len);
PRIVATE void send_connect(hgobj gobj, hgobj gobj_tcp, const char *client_id);
PRIVATE void on_packet(hgobj gobj, client_t cl, uint8_t first, const uint8_t *v, uint32_t len);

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
    hgobj tcp[CL_MAX];
    gbuffer_t *rx[CL_MAX];  // what the broker sent to each client, not parsed yet
    BOOL started;           // the model authored, the first client started
    const char *waiting;    // the step the guard names when it fires
    BOOL done;
    char topics[CL_SUBSCRIBERS][512];   // the topics of the PUBLISHes each subscriber got, each followed by a comma
    int markers[CL_SUBSCRIBERS];        // the markers each subscriber got
    int round;                          // the round acl_pub is publishing
    int suback_failures;                // SUBACKs that are not the expected one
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
    for(int cl = 0; cl < CL_MAX; cl++) {
        priv->tcp[cl] = gobj_create(client_ids[cl], C_TCP, json_pack("{s:s}", "url", BROKER_URL), gobj);
        priv->rx[cl] = gbuffer_create(1024, 1024);
    }
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int cl = 0; cl < CL_MAX; cl++) {
        GBUFFER_DECREF(priv->rx[cl])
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

    if(!priv->done) {
        /*
         *  The auto kill of the main, before the guard: without this, a
         *  test that checked nothing would end with no error
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: stopped before its end",
            "waiting",      "%s", priv->waiting? priv->waiting : "",
            NULL
        );
    }
    clear_timeout(priv->timer);
    gobj_stop(priv->timer);
    for(int cl = 0; cl < CL_MAX; cl++) {
        if(gobj_is_running(priv->tcp[cl])) {
            gobj_stop(priv->tcp[cl]);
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

    set_timeout(priv->timer, 500);  // once the broker and its treedb are up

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
 *  Write raw bytes to the broker
 ***************************************************************************/
PRIVATE void send_bytes(hgobj gobj, hgobj gobj_tcp, const uint8_t *bf, size_t len)
{
    gbuffer_t *gbuf = gbuffer_create(len, len);
    gbuffer_append(gbuf, (void *)bf, len);
    gobj_send_event(
        gobj_tcp,
        EV_TX_DATA,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),    // the kw owns it
        gobj
    );
}

/***************************************************************************
 *  CONNECT, MQTT 3.1.1, clean session
 ***************************************************************************/
PRIVATE void send_connect(hgobj gobj, hgobj gobj_tcp, const char *client_id)
{
    uint8_t bf[128];
    size_t len_id = strlen(client_id);
    size_t remaining = 10 + 2 + len_id;
    if(remaining > 127) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: CONNECT too long for one byte of length",
            "client_id",    "%s", client_id,
            NULL
        );
        return;
    }

    size_t n = 0;
    bf[n++] = 0x10;                     // CONNECT
    bf[n++] = (uint8_t)remaining;
    bf[n++] = 0x00; bf[n++] = 0x04;
    memcpy(bf + n, "MQTT", 4); n += 4;
    bf[n++] = 0x04;                     // protocol level 3.1.1
    bf[n++] = 0x02;                     // clean session
    bf[n++] = 0x00; bf[n++] = 0x3C;     // keep alive 60 s
    bf[n++] = (uint8_t)(len_id >> 8); bf[n++] = (uint8_t)(len_id & 0xFF);
    memcpy(bf + n, client_id, len_id); n += len_id;
    send_bytes(gobj, gobj_tcp, bf, n);
}

/***************************************************************************
 *  SUBSCRIBE of `filters` (QoS 0, a NULL ends them), with `packet_id`
 ***************************************************************************/
PRIVATE void send_subscribe(hgobj gobj, hgobj gobj_tcp, const char * const *filters, uint8_t packet_id)
{
    uint8_t bf[512];
    size_t remaining = 2;
    for(int i = 0; filters[i]; i++) {
        remaining += 2 + strlen(filters[i]) + 1;
    }
    if(remaining + 3 > sizeof(bf)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: SUBSCRIBE too long for the buffer",
            NULL
        );
        return;
    }
    size_t n = 0;
    bf[n++] = 0x82;                     // SUBSCRIBE
    if(remaining > 127) {
        bf[n++] = (uint8_t)((remaining & 0x7F) | 0x80);
        bf[n++] = (uint8_t)(remaining >> 7);
    } else {
        bf[n++] = (uint8_t)remaining;
    }
    bf[n++] = 0x00; bf[n++] = packet_id;
    for(int i = 0; filters[i]; i++) {
        size_t len = strlen(filters[i]);
        bf[n++] = (uint8_t)(len >> 8); bf[n++] = (uint8_t)(len & 0xFF);
        memcpy(bf + n, filters[i], len); n += len;
        bf[n++] = 0x00;                 // QoS 0
    }
    send_bytes(gobj, gobj_tcp, bf, n);
}

/***************************************************************************
 *  PUBLISH of `topic`, QoS 0, with a payload of one byte
 ***************************************************************************/
PRIVATE void send_publish(hgobj gobj, hgobj gobj_tcp, const char *topic)
{
    uint8_t bf[128];
    size_t len_topic = strlen(topic);
    if(2 + len_topic + 1 > 127) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: PUBLISH too long for one byte of length",
            "topic",        "%s", topic,
            NULL
        );
        return;
    }
    size_t n = 0;
    bf[n++] = 0x30;                     // PUBLISH, QoS 0
    bf[n++] = (uint8_t)(2 + len_topic + 1);
    bf[n++] = (uint8_t)(len_topic >> 8); bf[n++] = (uint8_t)(len_topic & 0xFF);
    memcpy(bf + n, topic, len_topic); n += len_topic;
    bf[n++] = 'x';
    send_bytes(gobj, gobj_tcp, bf, n);
}

/***************************************************************************
 *  A round of acl_pub: its topics, the marker the last
 ***************************************************************************/
PRIVATE void publish_round(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->waiting = "the marker at every subscriber";
    for(int i = 0; publishes[priv->round][i]; i++) {
        send_publish(gobj, priv->tcp[CL_PUB], publishes[priv->round][i]);
    }
}

/***************************************************************************
 *  Parse the whole packets a client received, each one to on_packet()
 ***************************************************************************/
PRIVATE void parse_rx(hgobj gobj, client_t cl)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    gbuffer_t *rx = priv->rx[cl];

    while(gbuffer_leftbytes(rx) >= 2) {
        const uint8_t *p = gbuffer_cur_rd_pointer(rx);
        size_t avail = gbuffer_leftbytes(rx);
        uint32_t remaining = 0;
        uint32_t multiplier = 1;
        size_t hdr = 1;
        BOOL whole_length = FALSE;
        while(hdr < avail) {
            uint8_t b = p[hdr++];
            remaining += (b & 0x7F) * multiplier;
            multiplier *= 128;
            if(!(b & 0x80)) {
                whole_length = TRUE;
                break;
            }
        }
        if(!whole_length || hdr + remaining > avail) {
            return; // incomplete: the rest comes with the next EV_RX_DATA
        }
        uint8_t first = p[0];
        uint8_t packet[256];
        uint32_t len = remaining < sizeof(packet)? remaining : (uint32_t)sizeof(packet);
        if(len < remaining) {
            /*
             *  No packet of this test is that long: one that is breaks
             *  what on_packet() reads, and is said
             */
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: a packet longer than the parse buffer, truncated",
                "remaining",    "%d", (int)remaining,
                NULL
            );
        }
        memcpy(packet, p + hdr, len);
        gbuffer_get(rx, hdr + remaining);
        on_packet(gobj, cl, first, packet, len);
        if(priv->done) {
            return;
        }
    }
}

/***************************************************************************
 *  The end: what each subscriber got, then the yuno goes
 ***************************************************************************/
PRIVATE void finish(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->done = TRUE;
    clear_timeout(priv->timer);

    for(int cl = 0; cl < CL_SUBSCRIBERS; cl++) {
        if(strcmp(priv->topics[cl], expected_topics[cl]) != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: a subscriber did not get exactly its topics",
                "client_id",    "%s", client_ids[cl],
                "got",          "%s", priv->topics[cl],
                "expected",     "%s", expected_topics[cl],
                NULL
            );
        }
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "TEST: SUBSCRIBE refused and granted done",
        "suback_failures", "%d", priv->suback_failures,
        NULL
    );
    for(int cl = 0; cl < CL_MAX; cl++) {
        if(gobj_is_running(priv->tcp[cl])) {
            gobj_stop(priv->tcp[cl]);
        }
    }
    set_yuno_must_die();
}

/***************************************************************************
 *  A SUBACK: the packet id, then one code for each filter asked
 ***************************************************************************/
PRIVATE void check_suback(
    hgobj gobj,
    client_t cl,
    const uint8_t *v,
    uint32_t len,
    const char * const *filters,
    const uint8_t *codes
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int n_filters = 0;
    while(filters[n_filters]) {
        n_filters++;
    }
    if(len != 2 + (uint32_t)n_filters) {
        priv->suback_failures++;
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: a SUBACK without a code for each filter",
            "client_id",    "%s", client_ids[cl],
            "got",          "%d", (int)len - 2,
            "expected",     "%d", n_filters,
            NULL
        );
        return;
    }
    for(int i = 0; i < n_filters; i++) {
        if(v[2 + i] != codes[i]) {
            priv->suback_failures++;
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: a filter with a SUBACK code that is not the expected",
                "client_id",    "%s", client_ids[cl],
                "filter",       "%s", filters[i],
                "got",          "%d", (int)v[2 + i],
                "expected",     "%d", (int)codes[i],
                NULL
            );
        }
    }
}

/***************************************************************************
 *  A PUBLISH a subscriber got: its topic is noted. With the marker of
 *  every subscriber the round is over
 ***************************************************************************/
PRIVATE void on_publish(hgobj gobj, client_t cl, const uint8_t *v, uint32_t len)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(len < 2) {
        return;
    }
    uint16_t topic_len = (uint16_t)((v[0] << 8) | v[1]);
    if(2 + (uint32_t)topic_len > len) {
        return;
    }
    char topic[128];
    snprintf(topic, sizeof(topic), "%.*s", (int)topic_len, (const char *)(v + 2));
    size_t used = strlen(priv->topics[cl]);
    snprintf(priv->topics[cl] + used, sizeof(priv->topics[cl]) - used, "%s,", topic);

    if(strcmp(topic, MARKER_TOPIC) != 0) {
        return;
    }
    priv->markers[cl]++;
    for(int i = 0; i < CL_SUBSCRIBERS; i++) {
        if(priv->markers[i] <= priv->round) {
            return; // a subscriber has not got the marker of this round yet
        }
    }
    priv->round++;
    if(priv->round >= ROUNDS) {
        finish(gobj);
        return;
    }
    /*
     *  5. A filter whose path, in the old tree, ended in a number
     */
    const char *filters[] = {EVIL_FILTER2, NULL};
    priv->waiting = "the second SUBACK of acl_evil";
    send_subscribe(gobj, priv->tcp[CL_EVIL], filters, 2);
}

/***************************************************************************
 *  A packet the broker sent to client `cl`: the step it unblocks
 ***************************************************************************/
PRIVATE void on_packet(hgobj gobj, client_t cl, uint8_t first, const uint8_t *v, uint32_t len)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint8_t type = first >> 4;

    if(cl == CL_PUB) {
        if(type == PKT_CONNACK) {
            publish_round(gobj);
        }
        return;
    }

    if(type == PKT_CONNACK) {
        priv->waiting = "the SUBACK of a subscriber";
        send_subscribe(gobj, priv->tcp[cl], subscribes[cl].filters, 1);

    } else if(type == PKT_SUBACK && len >= 2 && v[1] == 1) {
        check_suback(gobj, cl, v, len, subscribes[cl].filters, subscribes[cl].codes);
        /*
         *  The next subscriber; after the last, the publisher
         */
        priv->waiting = "the CONNACK of the next client";
        gobj_start(priv->tcp[cl + 1]);

    } else if(type == PKT_SUBACK && len >= 2 && v[1] == 2) {
        const char *filters[] = {EVIL_FILTER2, NULL};
        const uint8_t codes[] = {0x00};
        check_suback(gobj, cl, v, len, filters, codes);
        publish_round(gobj);

    } else if(type == PKT_PUBLISH) {
        on_publish(gobj, cl, v, len);
    }
}

/***************************************************************************
 *  The ACL model in the broker's treedb (see the file header)
 ***************************************************************************/
PRIVATE int author_acl_model(hgobj gobj, hgobj treedb)
{
    json_t *g_plus = gobj_create_node(
        treedb,
        "client_groups",
        json_pack("{s:s, s:s, s:[], s:[sss]}",
            "id",               "g_plus",
            "language",         "en",
            "publish_acl",
            "subscribe_acl",    "room/+", "tree/#", MARKER_TOPIC
        ),
        NULL,
        gobj
    );
    json_t *g_open = gobj_create_node(
        treedb,
        "client_groups",
        json_pack("{s:s, s:s, s:[], s:[]}",
            "id",               "g_open",
            "language",         "en",
            "publish_acl",
            "subscribe_acl"
        ),
        NULL,
        gobj
    );
    if(!g_plus || !g_open) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "TEST: cannot author the groups",
            NULL
        );
        JSON_DECREF(g_plus)
        JSON_DECREF(g_open)
        return -1;
    }

    int ret = 0;
    for(int cl = 0; cl < CL_MAX; cl++) {
        json_t *client = gobj_create_node(
            treedb,
            "clients",
            json_pack("{s:s}", "id", client_ids[cl]),
            NULL,
            gobj
        );
        if(!client) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", "TEST: cannot author a client",
                "client_id",    "%s", client_ids[cl],
                NULL
            );
            ret = -1;
            continue;
        }
        json_t *group = (cl == CL_PLUS)? g_plus : g_open;
        ret += gobj_link_nodes(
            treedb,
            "clients",          // hook (on parent client_groups)
            "client_groups",    // parent topic
            json_incref(group), // owned
            "clients",          // child topic
            client,             // owned
            gobj
        );
    }
    JSON_DECREF(g_plus)
    JSON_DECREF(g_open)

    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "TEST: cannot link the clients to their groups",
            NULL
        );
    }
    return ret < 0? -1 : 0;
}

/***************************************************************************
 *  The client of a transport
 ***************************************************************************/
PRIVATE int client_of(hgobj gobj, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int cl = 0; cl < CL_MAX; cl++) {
        if(priv->tcp[cl] == src) {
            return cl;
        }
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "TEST: an event of an unknown transport",
        "src",          "%s", gobj_short_name(src),
        NULL
    );
    return -1;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The first timeout starts the test; any other is a step that did not
 *  come
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->started) {
        priv->started = TRUE;
        hgobj treedb = gobj_find_service(TREEDB_SERVICE, TRUE);
        if(!treedb || author_acl_model(gobj, treedb) < 0) {
            // Error already logged
            set_yuno_must_die();
            KW_DECREF(kw)
            return 0;
        }
        /*
         *  1. The first subscriber; each SUBACK starts the next client
         */
        priv->waiting = "the CONNACK of acl_plus";
        gobj_start(priv->tcp[CL_PLUS]);
        set_timeout(priv->timer, GUARD_MSEC);
        KW_DECREF(kw)
        return 0;
    }

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "TEST: a step did not come",
        "waiting",      "%s", priv->waiting? priv->waiting : "",
        NULL
    );
    finish(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Connected: the CONNECT of each client
 ***************************************************************************/
PRIVATE int ac_connected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int cl = client_of(gobj, src);
    if(cl >= 0) {
        send_connect(gobj, priv->tcp[cl], client_ids[cl]);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What the broker sends: each client's bytes, parsed into packets
 ***************************************************************************/
PRIVATE int ac_rx_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int cl = client_of(gobj, src);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    if(cl >= 0 && gbuf && !priv->done) {
        gbuffer_append_gbuf(priv->rx[cl], gbuf);
        parse_rx(gobj, (client_t)cl);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The transports' other events: nothing to do
 ***************************************************************************/
PRIVATE int ac_transport_event(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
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
GOBJ_DEFINE_GCLASS(C_SUB_ACL);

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
        {EV_CONNECTED,          ac_connected,       0},
        {EV_RX_DATA,            ac_rx_data,         0},
        {EV_DISCONNECTED,       ac_transport_event, 0},
        {EV_TX_READY,           ac_transport_event, 0},
        {EV_STOPPED,            ac_transport_event, 0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_CONNECTED,          0},
        {EV_RX_DATA,            0},
        {EV_DISCONNECTED,       0},
        {EV_TX_READY,           0},
        {EV_STOPPED,            0},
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
PUBLIC int register_c_sub_acl(void)
{
    return create_gclass(C_SUB_ACL);
}
