/****************************************************************************
 *          C_ACL_LIVE.C
 *
 *          Driver of the test of a change of the read ACL with the
 *          subscriptions alive: what the ACL refuses now is not delivered
 *          any more, with no new SUBSCRIBE and no restart.
 *
 *          The broker starts with enable_acl OFF. Its treedb (authored here):
 *
 *              g_edit    subscribe_acl=["a/#", "end/marker"]
 *              g_a       subscribe_acl=["a/#", "end/marker"]
 *              g_b       subscribe_acl=["b/#", "end/marker"]
 *              g_none    subscribe_acl=["c/#", "end/marker"]
 *              g_open    (no patterns: allow-all)
 *
 *              live_off                      -> g_none
 *              live_edit, live_saved         -> g_edit
 *              live_left                     -> g_a and g_b
 *              live_moved, live_gone         -> g_a
 *              live_pub                      -> g_open
 *
 *          The clients are RAW: C_TCPs of this gclass that write the MQTT
 *          3.1.1 packets by hand. Each one subscribes `a/x` and the marker
 *          (live_left `b/x` too), all granted: there is no ACL yet.
 *          live_saved has a persistent session, and live_moved subscribes a
 *          wildcard and a shared subscription too.
 *
 *              1. enable_acl is written TRUE: live_off loses `a/x`, no
 *                 pattern of its group covers it. The other ones keep it.
 *                 live_pub publishes `a/x`, `b/x` and the marker.
 *              2. In one action: `a/#` leaves g_edit (live_edit and
 *                 live_saved lose `a/x`, live_saved in its session too);
 *                 live_left is unlinked from g_a (it keeps `b/x`);
 *                 live_moved is updated with autolink to g_b and g_a, which
 *                 unlinks it, links it to g_b, that does not grant `a/x`,
 *                 and then to g_a: it loses nothing; and the node of
 *                 live_gone is deleted: an unknown client holds nothing.
 *                 The broker makes ONE check of all of it, after the
 *                 action, and says it in one WARNING. live_pub publishes
 *                 the same again.
 *
 *              3. Another column of g_a is written: its ACL is the same, and
 *                 the broker asks nobody (the machine trace of the broker
 *                 shows its EV_CHECK_SUBSCRIPTIONS).
 *              4. With `with_link_events` off, live_moved is unlinked from
 *                 g_a (it stays in g_b). It arrives as the update of g_a,
 *                 with the same ACL: all the clients are asked, once, and
 *                 live_moved loses `a/x`, `a/+` and the shared one. live_pub
 *                 publishes the same again.
 *
 *          The marker is the last of each round: when a client gets it, it
 *          has got all it was going to get. live_gone has no marker after
 *          the first round, so its PINGRESP tells it.
 *
 *          Up to 7.44.5 each one went on receiving `a/x` until its session
 *          ended or the broker started again.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <yunetas.h>
#include <c_mqtt_broker.h>
#include <c_prot_mqtt2.h>
#include "c_acl_live.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_URL      "tcp://127.0.0.1:18155"
#define BROKER_SERVICE  "mqtt_broker"
#define TREEDB_SERVICE  "treedb_mqtt_broker"
#define GUARD_MSEC      5000    // a step that does not come in this time fails the test; well under the 10 s of the auto kill

#define MARKER_TOPIC    "end/marker"
#define ROUNDS          3       // the times live_pub publishes, each ended by the marker

/*
 *  The clients, and the index of each one's transport and receive buffer
 */
typedef enum {
    CL_OFF = 0,     // live_off: subscribed with no ACL, its group does not grant it
    CL_EDIT,        // live_edit: its group loses the pattern
    CL_SAVED,       // live_saved: the same, with a persistent session
    CL_LEFT,        // live_left: unlinked from one of its two groups
    CL_MOVED,       // live_moved: its links are made again, in steps
    CL_GONE,        // live_gone: its node is deleted
    CL_PUB,         // live_pub: publishes
    CL_MAX
} client_t;
#define CL_SUBSCRIBERS  CL_PUB  // the clients before it subscribe

typedef struct {
    const char *id;
    const char *groups[3];      // a NULL ends them
    BOOL persistent;            // clean session off
    const char *filters[5];     // what it subscribes, a NULL ends them
    const char *expected;       // the topics it must have got at the end, in their order
} live_client_t;

PRIVATE const live_client_t clients[CL_MAX] = {
    [CL_OFF]    = {"live_off", {"g_none"}, FALSE, {"a/x", MARKER_TOPIC},
                    MARKER_TOPIC "," MARKER_TOPIC "," MARKER_TOPIC ","},
    [CL_EDIT]   = {"live_edit", {"g_edit"}, FALSE, {"a/x", MARKER_TOPIC},
                    "a/x," MARKER_TOPIC "," MARKER_TOPIC "," MARKER_TOPIC ","},
    [CL_SAVED]  = {"live_saved", {"g_edit"}, TRUE, {"a/x", MARKER_TOPIC},
                    "a/x," MARKER_TOPIC "," MARKER_TOPIC "," MARKER_TOPIC ","},
    [CL_LEFT]   = {"live_left", {"g_a", "g_b"}, FALSE, {"a/x", "b/x", MARKER_TOPIC},
                    "a/x,b/x," MARKER_TOPIC ",b/x," MARKER_TOPIC ",b/x," MARKER_TOPIC ","},
    [CL_MOVED]  = {"live_moved", {"g_a"}, FALSE, {"a/x", "a/+", "$share/s/a/x", MARKER_TOPIC},
                    "a/x,a/x," MARKER_TOPIC ",a/x,a/x," MARKER_TOPIC "," MARKER_TOPIC ","},
    [CL_GONE]   = {"live_gone", {"g_a"}, FALSE, {"a/x", MARKER_TOPIC},
                    "a/x," MARKER_TOPIC ","},
    [CL_PUB]    = {"live_pub", {"g_open"}, FALSE, {NULL}, NULL},
};

/*
 *  The groups, and the pattern each one has besides the marker
 */
PRIVATE const char *groups[][2] = {
    {"g_edit",  "a/#"},
    {"g_a",     "a/#"},
    {"g_b",     "b/#"},
    {"g_none",  "c/#"},
    {"g_open",  NULL},
    {NULL,      NULL}
};

PRIVATE const char *publishes[] = {"a/x", "b/x", MARKER_TOPIC, NULL};   // of each round

/*
 *  MQTT 3.1.1 packet types
 */
#define PKT_CONNACK     2
#define PKT_PUBLISH     3
#define PKT_SUBACK      9
#define PKT_PINGRESP    13

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void send_bytes(hgobj gobj, hgobj gobj_tcp, const uint8_t *bf, size_t len);
PRIVATE void send_connect(hgobj gobj, client_t cl);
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
    int round;                          // the round live_pub is publishing
    int checks;                         // the checks of the broker traced before the step that counts them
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
        priv->tcp[cl] = gobj_create(clients[cl].id, C_TCP, json_pack("{s:s}", "url", BROKER_URL), gobj);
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
 *  CONNECT, MQTT 3.1.1
 ***************************************************************************/
PRIVATE void send_connect(hgobj gobj, client_t cl)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint8_t bf[128];
    const char *client_id = clients[cl].id;     // short: the packet has one byte of length
    size_t len_id = strlen(client_id);

    size_t n = 0;
    bf[n++] = 0x10;                     // CONNECT
    bf[n++] = (uint8_t)(10 + 2 + len_id);
    bf[n++] = 0x00; bf[n++] = 0x04;
    memcpy(bf + n, "MQTT", 4); n += 4;
    bf[n++] = 0x04;                     // protocol level 3.1.1
    bf[n++] = clients[cl].persistent? 0x00 : 0x02;  // clean session
    bf[n++] = 0x00; bf[n++] = 0x3C;     // keep alive 60 s
    bf[n++] = (uint8_t)(len_id >> 8); bf[n++] = (uint8_t)(len_id & 0xFF);
    memcpy(bf + n, client_id, len_id); n += len_id;
    send_bytes(gobj, priv->tcp[cl], bf, n);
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
 *  A round of live_pub: its topics, the marker the last
 ***************************************************************************/
PRIVATE void publish_round(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->waiting = "the marker at every subscriber";
    for(int i = 0; publishes[i]; i++) {
        send_publish(gobj, priv->tcp[CL_PUB], publishes[i]);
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
 *  The filters of the session of live_saved: the marker alone
 ***************************************************************************/
PRIVATE void check_saved_session(hgobj gobj)
{
    json_t *session = gobj_get_node(
        gobj_find_service(TREEDB_SERVICE, TRUE),
        "sessions",
        json_pack("{s:s}", "id", clients[CL_SAVED].id),
        NULL,
        gobj
    );
    json_t *subscriptions = json_object_get(session, "subscriptions");
    const char *topic_filter = json_string_value(
        json_object_get(json_array_get(subscriptions, 0), "topic_filter")
    );
    if(json_array_size(subscriptions) != 1 || !topic_filter || strcmp(topic_filter, MARKER_TOPIC) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the session does not hold the marker alone",
            "subscriptions","%j", subscriptions? subscriptions : json_null(),
            NULL
        );
    }
    JSON_DECREF(session)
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
        if(strcmp(priv->topics[cl], clients[cl].expected) != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: a subscriber did not get exactly its topics",
                "client_id",    "%s", clients[cl].id,
                "got",          "%s", priv->topics[cl],
                "expected",     "%s", clients[cl].expected,
                NULL
            );
        }
    }
    check_saved_session(gobj);
    for(int cl = 0; cl < CL_MAX; cl++) {
        if(gobj_is_running(priv->tcp[cl])) {
            gobj_stop(priv->tcp[cl]);
        }
    }
    set_yuno_must_die();
}

/***************************************************************************
 *  A SUBACK: every filter granted, there is no ACL yet
 ***************************************************************************/
PRIVATE void check_suback(hgobj gobj, client_t cl, const uint8_t *v, uint32_t len)
{
    uint32_t n_filters = 0;
    while(clients[cl].filters[n_filters]) {
        n_filters++;
    }
    BOOL granted = (len == 2 + n_filters);
    for(uint32_t i = 2; i < len; i++) {
        if(v[i] != 0) {
            granted = FALSE;
        }
    }
    if(!granted) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: a SUBACK that does not grant every filter",
            "client_id",    "%s", clients[cl].id,
            NULL
        );
    }
}

/***************************************************************************
 *  2. The ACL of the clients changes, each one's in its way
 ***************************************************************************/
PRIVATE void change_acl(hgobj gobj)
{
    hgobj treedb = gobj_find_service(TREEDB_SERVICE, TRUE);
    int ret = 0;

    json_t *node = gobj_update_node(
        treedb,
        "client_groups",
        json_pack("{s:s, s:[s]}",
            "id",               "g_edit",
            "subscribe_acl",    MARKER_TOPIC
        ),
        NULL,
        gobj
    );
    ret += node? 0 : -1;
    JSON_DECREF(node)

    ret += gobj_unlink_nodes(
        treedb,
        "clients",
        "client_groups",
        json_pack("{s:s}", "id", "g_a"),
        "clients",
        json_pack("{s:s}", "id", clients[CL_LEFT].id),
        gobj
    );

    node = gobj_update_node(
        treedb,
        "clients",
        json_pack("{s:s, s:[ss]}",
            "id",               clients[CL_MOVED].id,
            "client_groups",    "client_groups^g_b^clients", "client_groups^g_a^clients"
        ),
        json_pack("{s:b}", "autolink", 1),
        gobj
    );
    ret += node? 0 : -1;
    JSON_DECREF(node)

    ret += gobj_delete_node(
        treedb,
        "clients",
        json_pack("{s:s}", "id", clients[CL_GONE].id),
        json_pack("{s:b}", "force", 1),
        gobj
    );

    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "TEST: cannot change the ACL",
            NULL
        );
    }
}

/***************************************************************************
 *  A PINGREQ of live_gone, which holds nothing: its PINGRESP says that the
 *  broker did all it had to do before it
 ***************************************************************************/
PRIVATE void ping_gone(hgobj gobj, const char *waiting)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const uint8_t pingreq[] = {0xC0, 0x00};
    priv->waiting = waiting;
    send_bytes(gobj, priv->tcp[CL_GONE], pingreq, sizeof(pingreq));
}

/***************************************************************************
 *  3. Another column of a group: no ACL changes
 ***************************************************************************/
PRIVATE void change_other_column(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_set_gobj_trace(gobj_find_service(BROKER_SERVICE, TRUE), "machine", TRUE, 0);
    priv->checks = checks_traced;

    json_t *node = gobj_update_node(
        gobj_find_service(TREEDB_SERVICE, TRUE),
        "client_groups",
        json_pack("{s:s, s:s}", "id", "g_a", "description", "another column"),
        NULL,
        gobj
    );
    if(!node) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "TEST: cannot write the description of a group",
            NULL
        );
    }
    JSON_DECREF(node)
    ping_gone(gobj, "the PINGRESP of live_gone, after another column");
}

/***************************************************************************
 *  4. The link of a client removed, with no event of its own
 ***************************************************************************/
PRIVATE void unlink_without_events(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj treedb = gobj_find_service(TREEDB_SERVICE, TRUE);
    gobj_write_bool_attr(treedb, "with_link_events", FALSE);
    priv->checks = checks_traced;

    int ret = gobj_unlink_nodes(
        treedb,
        "clients",
        "client_groups",
        json_pack("{s:s}", "id", "g_a"),
        "clients",
        json_pack("{s:s}", "id", clients[CL_MOVED].id),
        gobj
    );
    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "TEST: cannot take a client out of a group",
            NULL
        );
    }
}

/***************************************************************************
 *  The checks of the broker since the step began
 ***************************************************************************/
PRIVATE void expect_checks(hgobj gobj, int expected, const char *step)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int checks = checks_traced - priv->checks;
    if(checks != expected) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the broker did not ask the ACL the times expected",
            "step",         "%s", step,
            "checks",       "%d", checks,
            "expected",     "%d", expected,
            NULL
        );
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
        if(i == CL_GONE && priv->round > 0) {
            continue;   // it holds nothing now
        }
        if(priv->markers[i] <= priv->round) {
            return;     // a subscriber has not got the marker of this round yet
        }
    }
    priv->round++;
    if(priv->round == 1) {
        change_acl(gobj);
        publish_round(gobj);
    } else if(priv->round == 2) {
        change_other_column(gobj);
    } else {
        ping_gone(gobj, "the PINGRESP of live_gone, at the end");
    }
}

/***************************************************************************
 *  A packet the broker sent to client `cl`: the step it unblocks
 ***************************************************************************/
PRIVATE void on_packet(hgobj gobj, client_t cl, uint8_t first, const uint8_t *v, uint32_t len)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint8_t type = first >> 4;

    if(type == PKT_CONNACK) {
        if(cl == CL_PUB) {
            publish_round(gobj);
            return;
        }
        priv->waiting = "the SUBACK of a subscriber";
        send_subscribe(gobj, priv->tcp[cl], clients[cl].filters, 1);

    } else if(type == PKT_SUBACK && len >= 2) {
        check_suback(gobj, cl, v, len);
        if(cl + 1 == CL_PUB) {
            /*
             *  1. Every subscriber is in: the ACL goes on
             */
            gobj_write_bool_attr(gobj_find_service(BROKER_SERVICE, TRUE), "enable_acl", TRUE);
        }
        priv->waiting = "the CONNACK of the next client";
        gobj_start(priv->tcp[cl + 1]);

    } else if(type == PKT_PUBLISH) {
        on_publish(gobj, cl, v, len);

    } else if(type == PKT_PINGRESP && cl == CL_GONE) {
        if(priv->round < ROUNDS) {
            expect_checks(gobj, 0, "another column");
            unlink_without_events(gobj);
            publish_round(gobj);
        } else {
            expect_checks(gobj, 1, "an unlink with no event");
            finish(gobj);
        }
    }
}

/***************************************************************************
 *  The ACL model in the broker's treedb (see the file header)
 ***************************************************************************/
PRIVATE int author_acl_model(hgobj gobj, hgobj treedb)
{
    int ret = 0;

    for(int i = 0; groups[i][0]; i++) {
        json_t *subscribe_acl = json_array();
        if(groups[i][1]) {
            json_array_append_new(subscribe_acl, json_string(groups[i][1]));
            json_array_append_new(subscribe_acl, json_string(MARKER_TOPIC));
        }
        json_t *group = gobj_create_node(
            treedb,
            "client_groups",
            json_pack("{s:s, s:s, s:[], s:o}",
                "id",               groups[i][0],
                "language",         "en",
                "publish_acl",
                "subscribe_acl",    subscribe_acl
            ),
            NULL,
            gobj
        );
        ret += group? 0 : -1;
        JSON_DECREF(group)
    }

    for(int cl = 0; cl < CL_MAX; cl++) {
        json_t *client = gobj_create_node(
            treedb,
            "clients",
            json_pack("{s:s}", "id", clients[cl].id),
            NULL,
            gobj
        );
        ret += client? 0 : -1;
        JSON_DECREF(client)
        for(int i = 0; clients[cl].groups[i]; i++) {
            ret += gobj_link_nodes(
                treedb,
                "clients",          // hook (on parent client_groups)
                "client_groups",    // parent topic
                json_pack("{s:s}", "id", clients[cl].groups[i]),
                "clients",          // child topic
                json_pack("{s:s}", "id", clients[cl].id),
                gobj
            );
        }
    }

    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "TEST: cannot author the groups and their clients",
            NULL
        );
        return -1;
    }
    return 0;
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
         *  The first subscriber; each SUBACK starts the next client
         */
        priv->waiting = "the CONNACK of the first client";
        gobj_start(priv->tcp[CL_OFF]);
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
    int cl = client_of(gobj, src);
    if(cl >= 0) {
        send_connect(gobj, (client_t)cl);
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
GOBJ_DEFINE_GCLASS(C_ACL_LIVE);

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
PUBLIC int register_c_acl_live(void)
{
    return create_gclass(C_ACL_LIVE);
}
