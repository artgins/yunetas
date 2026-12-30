/****************************************************************************
 *          C_CLOSED_IN_SEND.C
 *
 *          Driver of the test of a connection that a send closes on the
 *          spot. A transport whose write fails closes inside the EV_TX_DATA,
 *          and the close of C_PROT_MQTT2 frees its queues: the code that
 *          walks a queue and sends each message must not touch it again.
 *
 *          No broker and no socket. Two protocol gobjs, a client and a
 *          server, each on a C_FAKE_TRANSPORT whose sink is this driver. The
 *          driver plays the peer, and closes the connection (EV_DISCONNECTED)
 *          inside the write of the packet it is armed for (`close_at`).
 *
 *          Client, with a session that outlives the connection:
 *              1. Two QoS 1 PUBLISH with no ack. In the next connection the
 *                 redelivery of the first closes: the second is not sent,
 *                 and the session does not open (no EV_ON_OPEN). In the next
 *                 one both come.
 *              2. A new QoS 1 PUBLISH whose send closes comes again in the
 *                 next connection.
 *              3. Two QoS 2 PUBLISH that wait for their PUBCOMP: the PUBREL
 *                 of the first closes, and both come in the next connection.
 *          Server:
 *              4. The CONNACK closes: the connection that is gone opens no
 *                 queues and is not in session.
 *              5. Three incoming QoS 2 messages, reloaded with room for one:
 *                 the PUBREL of the first releases the second, whose PUBREC
 *                 closes. The third is not touched.
 *              6. The delivery of a QoS 2 message to the upper level closes
 *                 the connection it came by (its client is a subscriber too).
 *                 It was delivered: it leaves the queue, and the PUBREL of
 *                 the next connection does not deliver it again.
 *
 *          Up to 7.44.5 each one went on with the freed queue, and 1 and 4
 *          opened a session with no connection.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <yunetas.h>
#include <c_prot_mqtt2.h>
#include "c_fake_transport.h"
#include "c_closed_in_send.h"
#include "test_work_dir.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define CLIENT_ID       "in_send_cl"
#define SERVER_PEER_ID  "in_send_peer"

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
    hgobj gobj_tranger;
    hgobj client;
    hgobj client_fake;
    hgobj server;
    hgobj server_fake;
    hgobj prot;             // the one being tested, with its transport
    hgobj fake;
    int phase;
    const char *close_at;   // close inside the write of the packet, or the event, that begins so
    json_t *got;            // what the protocol wrote and published, in order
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
    priv->got = json_array();

    char queues_dir[PATH_MAX];
    build_path(queues_dir, sizeof(queues_dir), test_work_dir(), "qmsgs", NULL);
    priv->gobj_tranger = gobj_create_service(
        "tranger_queues",
        C_TRANGER,
        json_pack("{s:s, s:b}",
            "path", queues_dir,
            "master", 1
        ),
        gobj
    );

    priv->client = gobj_create(
        "mqtt_client",
        C_PROT_MQTT2,
        json_pack("{s:b, s:s, s:s, s:s}",
            "iamServer", 0,
            "mqtt_client_id", CLIENT_ID,
            "mqtt_clean_session", "0",
            "mqtt_session_expiry_interval", "60"
        ),
        gobj
    );
    priv->client_fake = gobj_create(
        "client_transport",
        C_FAKE_TRANSPORT,
        json_pack("{s:I}", "sink", (json_int_t)(uintptr_t)gobj),
        priv->client
    );
    gobj_set_bottom_gobj(priv->client, priv->client_fake);

    priv->server = gobj_create(
        "mqtt_server",
        C_PROT_MQTT2,
        json_pack("{s:b, s:b}",
            "iamServer", 1,
            "allow_anonymous", 1
        ),
        gobj
    );
    priv->server_fake = gobj_create(
        "server_transport",
        C_FAKE_TRANSPORT,
        json_pack("{s:I}", "sink", (json_int_t)(uintptr_t)gobj),
        priv->server
    );
    gobj_set_bottom_gobj(priv->server, priv->server_fake);
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->got)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);
    gobj_start(priv->gobj_tranger);
    void *tranger = gobj_read_pointer_attr(priv->gobj_tranger, "tranger");
    gobj_write_pointer_attr(priv->client, "tranger_queues", tranger);
    gobj_write_pointer_attr(priv->server, "tranger_queues", tranger);
    gobj_start(priv->client);   // each one starts its bottom
    gobj_start(priv->server);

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
    if(gobj_is_running(priv->client)) {
        gobj_stop(priv->client);
    }
    if(gobj_is_running(priv->server)) {
        gobj_stop(priv->server);
    }
    if(gobj_is_running(priv->gobj_tranger)) {
        gobj_stop(priv->gobj_tranger);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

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

    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The connection ends, seen by the protocol
 ***************************************************************************/
PRIVATE void close_connection(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event(priv->prot, EV_DISCONNECTED, 0, priv->fake);
}

/***************************************************************************
 *  Note what was got, and close here if it is what `close_at` waits for
 ***************************************************************************/
PRIVATE void note(hgobj gobj, const char *line)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_append_new(priv->got, json_string(line));
    if(priv->close_at && strncmp(line, priv->close_at, strlen(priv->close_at))==0) {
        priv->close_at = NULL;
        close_connection(gobj);
    }
}

/***************************************************************************
 *  Write the peer's bytes into the protocol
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
 *  PUBACK 0x40, PUBREC 0x50, PUBREL 0x62 or PUBCOMP 0x70, MQTT 5 short form
 ***************************************************************************/
PRIVATE void peer_ack(hgobj gobj, uint8_t type, uint16_t mid)
{
    uint8_t ack[] = {type, 0x02, (uint8_t)(mid >> 8), (uint8_t)(mid & 0xFF)};
    peer_sends(gobj, ack, sizeof(ack));
}

/***************************************************************************
 *  A QoS 2 PUBLISH of the peer, topic "t", its payload one letter
 ***************************************************************************/
PRIVATE void peer_publish_qos2(hgobj gobj, uint16_t mid, char letter)
{
    uint8_t publish[] = {
        0x34, 7,                                // PUBLISH QoS 2, remaining length
        0x00, 1, 't',
        (uint8_t)(mid >> 8), (uint8_t)(mid & 0xFF),
        0x00,                                   // properties length
        (uint8_t)letter
    };
    peer_sends(gobj, publish, sizeof(publish));
}

/***************************************************************************
 *  The client connects, and the "broker" accepts
 ***************************************************************************/
PRIVATE void client_connects(hgobj gobj, BOOL session_present)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event(priv->prot, EV_CONNECTED, 0, priv->fake);
    uint8_t connack[] = {0x20, 0x03, session_present? 0x01 : 0x00, 0x00, 0x00};
    peer_sends(gobj, connack, sizeof(connack));
}

/***************************************************************************
 *  A peer connects to the server, MQTT 5, with a session of 60 s
 ***************************************************************************/
PRIVATE void peer_connects(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    static const uint8_t head[] = {
        0x00, 0x04, 'M', 'Q', 'T', 'T', 0x05,   // protocol name, level 5
        0x00,                                   // flags: no clean start
        0x00, 0x3C,                             // keep alive 60 s
        0x05,                                   // properties length
        0x11, 0x00, 0x00, 0x00, 0x3C            // Session Expiry Interval 60
    };
    size_t id_len = strlen(SERVER_PEER_ID);
    uint8_t bf[128];
    bf[0] = 0x10;
    bf[1] = (uint8_t)(sizeof(head) + 2 + id_len);
    memcpy(bf + 2, head, sizeof(head));
    bf[2 + sizeof(head)] = 0;
    bf[3 + sizeof(head)] = (uint8_t)id_len;
    memcpy(bf + 4 + sizeof(head), SERVER_PEER_ID, id_len);

    gobj_send_event(priv->prot, EV_CONNECTED, 0, priv->fake);
    peer_sends(gobj, bf, 4 + sizeof(head) + id_len);
}

/***************************************************************************
 *  The client publishes, topic "t", its payload one letter
 ***************************************************************************/
PRIVATE void client_publishes(hgobj gobj, int qos, const char *letter)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = gbuffer_create(1, 1);
    gbuffer_append_string(gbuf, letter);
    gobj_send_event(
        priv->prot,
        EV_MQTT_PUBLISH,
        json_pack("{s:s, s:i, s:I}",
            "topic", "t",
            "qos", qos,
            "gbuffer", (json_int_t)(uintptr_t)gbuf  // the kw owns it
        ),
        gobj
    );
}

/***************************************************************************
 *  Compare what was got with the lines expected, and forget it
 ***************************************************************************/
PRIVATE void expect(hgobj gobj, const char *step, const char **lines)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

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
    if(priv->close_at) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the send that had to close did not come",
            "step",         "%s", step,
            "close_at",     "%s", priv->close_at,
            NULL
        );
        priv->close_at = NULL;
    }
    JSON_DECREF(expected)
    json_array_clear(priv->got);
}

/***************************************************************************
 *  The packet ids of the client are the rowids of its queue: 1, 2, 3...
 ***************************************************************************/
PRIVATE void run_client(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->prot = priv->client;
    priv->fake = priv->client_fake;

    /*
     *  1. The redelivery of the first of two closes
     */
    client_connects(gobj, FALSE);
    client_publishes(gobj, 1, "a");
    client_publishes(gobj, 1, "b");
    close_connection(gobj);
    expect(gobj, "1. two QoS 1 with no ack", (const char *[]){
        "CONNECT", "OPEN", "PUBLISH 1 q1 a", "PUBLISH 2 q1 b", "CLOSE", NULL
    });
    priv->close_at = "PUBLISH";
    client_connects(gobj, TRUE);
    expect(gobj, "1. the first redelivery closes", (const char *[]){
        "CONNECT", "PUBLISH 1 q1 a", NULL
    });
    client_connects(gobj, TRUE);
    expect(gobj, "1. both in the next connection", (const char *[]){
        "CONNECT", "PUBLISH 1 q1 a", "PUBLISH 2 q1 b", "OPEN", NULL
    });
    peer_ack(gobj, 0x40, 1);
    peer_ack(gobj, 0x40, 2);

    /*
     *  2. The first send of a message closes
     */
    json_array_clear(priv->got);
    priv->close_at = "PUBLISH";
    client_publishes(gobj, 1, "c");
    expect(gobj, "2. the send of a new message closes", (const char *[]){
        "PUBLISH 3 q1 c", "CLOSE", NULL
    });
    client_connects(gobj, TRUE);
    expect(gobj, "2. it comes in the next connection", (const char *[]){
        "CONNECT", "PUBLISH 3 q1 c", "OPEN", NULL
    });
    peer_ack(gobj, 0x40, 3);

    /*
     *  3. The PUBREL of the first of two closes
     */
    json_array_clear(priv->got);
    client_publishes(gobj, 2, "d");
    client_publishes(gobj, 2, "e");
    peer_ack(gobj, 0x50, 4);
    peer_ack(gobj, 0x50, 5);
    close_connection(gobj);
    expect(gobj, "3. two QoS 2 with no PUBCOMP", (const char *[]){
        "PUBLISH 4 q2 d", "PUBLISH 5 q2 e", "PUBREL 4", "PUBREL 5", "CLOSE", NULL
    });
    priv->close_at = "PUBREL";
    client_connects(gobj, TRUE);
    expect(gobj, "3. the first PUBREL closes", (const char *[]){
        "CONNECT", "PUBREL 4", NULL
    });
    client_connects(gobj, TRUE);
    expect(gobj, "3. both in the next connection", (const char *[]){
        "CONNECT", "PUBREL 4", "PUBREL 5", "OPEN", NULL
    });
    peer_ack(gobj, 0x70, 4);
    peer_ack(gobj, 0x70, 5);
    close_connection(gobj);
    json_array_clear(priv->got);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void run_server(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    priv->prot = priv->server;
    priv->fake = priv->server_fake;

    /*
     *  4. The CONNACK closes
     */
    priv->close_at = "CONNACK";
    peer_connects(gobj);
    expect(gobj, "4. the CONNACK closes", (const char *[]){
        "OPEN", "CONNACK 0", "CLOSE", NULL
    });
    if(gobj_read_bool_attr(priv->prot, "in_session")) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: a connection closed by its CONNACK is in session",
            NULL
        );
    }

    /*
     *  5. The PUBREC of a queued incoming message closes. The PUBCOMP of
     *  the released one is written after it: a transport that is closed
     *  drops it, and this one shows it
     */
    peer_connects(gobj);
    peer_publish_qos2(gobj, 10, 'x');
    peer_publish_qos2(gobj, 11, 'y');
    peer_publish_qos2(gobj, 12, 'z');
    close_connection(gobj);
    expect(gobj, "5. three incoming QoS 2", (const char *[]){
        "OPEN", "CONNACK 0", "PUBREC 10", "PUBREC 11", "PUBREC 12", "CLOSE", NULL
    });
    gobj_write_integer_attr(priv->prot, "max_inflight_messages", 1);
    peer_connects(gobj);
    priv->close_at = "PUBREC";
    peer_ack(gobj, 0x62, 10);
    expect(gobj, "5. the PUBREC of the second closes", (const char *[]){
        "OPEN", "CONNACK 0", "MSG x", "PUBREC 11", "CLOSE", "PUBCOMP 10", NULL
    });

    /*
     *  6. The delivery of a QoS 2 message closes: it is out of the queue,
     *  and its PUBREL sent again finds nothing (a WARNING, and its PUBCOMP)
     */
    peer_connects(gobj);
    priv->close_at = "MSG";
    peer_ack(gobj, 0x62, 11);
    expect(gobj, "6. the delivery closes", (const char *[]){
        "OPEN", "CONNACK 0", "MSG y", "CLOSE", "PUBCOMP 11", NULL
    });
    peer_connects(gobj);
    peer_ack(gobj, 0x62, 11);
    peer_ack(gobj, 0x62, 12);
    close_connection(gobj);
    expect(gobj, "6. only the other, in the next connection", (const char *[]){
        "OPEN", "CONNACK 0", "PUBCOMP 11", "MSG z", "PUBCOMP 12", "CLOSE", NULL
    });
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
            run_client(gobj);
            set_timeout(priv->timer, 100);
            break;

        case 2:
            run_server(gobj);
            set_timeout(priv->timer, 100);
            break;

        default:
            set_yuno_must_die();
            break;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A packet that the protocol writes, through the fake transport: one in
 *  each write
 ***************************************************************************/
PRIVATE int ac_rx_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    const uint8_t *p = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);
    const uint8_t *v = p + 2;       // every packet of this test is shorter than 128 bytes
    int mid = (len >= 4)? ((v[0] << 8) | v[1]) : 0;
    char line[64];

    switch(p[0] >> 4) {
        case 1:
            snprintf(line, sizeof(line), "CONNECT");
            break;
        case 2:
            snprintf(line, sizeof(line), "CONNACK %d", v[1]);
            break;
        case 3:     // topic "t", QoS 1 or 2: the packet id after it, the payload one letter
            snprintf(line, sizeof(line), "PUBLISH %d q%d %c", (v[3] << 8) | v[4], (p[0] >> 1) & 0x03, p[len - 1]);
            break;
        case 5:
            snprintf(line, sizeof(line), "PUBREC %d", mid);
            break;
        case 6:
            snprintf(line, sizeof(line), "PUBREL %d", mid);
            break;
        case 7:
            snprintf(line, sizeof(line), "PUBCOMP %d", mid);
            break;
        default:
            snprintf(line, sizeof(line), "TYPE %d", p[0] >> 4);
            break;
    }
    note(gobj, line);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    note(gobj, "OPEN");

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    note(gobj, "CLOSE");

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A message for the upper level; the client says its own acks too
 ***************************************************************************/
PRIVATE int ac_on_iev_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_event_t iev_event = (gobj_event_t)(uintptr_t)kw_get_int(
        gobj, kw, "__iev_event__", 0, KW_REQUIRED
    );
    if(iev_event == EV_MQTT_MESSAGE) {
        gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
        char line[16];
        snprintf(line, sizeof(line), "MSG %c", gbuf? *(char *)gbuffer_cur_rd_pointer(gbuf) : '?');
        note(gobj, line);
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
GOBJ_DEFINE_GCLASS(C_CLOSED_IN_SEND);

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
        {EV_ON_IEV_MESSAGE,     ac_on_iev_message,  0},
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
        {EV_ON_IEV_MESSAGE,     0},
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
PUBLIC int register_c_closed_in_send(void)
{
    return create_gclass(C_CLOSED_IN_SEND);
}
