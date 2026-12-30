/****************************************************************************
 *          C_PACKET_EDGES.C
 *
 *          Driver of the test of the edges of the packets of C_PROT_MQTT2: a
 *          smaller window after a reconnection, a packet id in use, the byte
 *          of the version, a header that announces too much, a property that
 *          does not fit, and the password of a CONNECT in the traces.
 *
 *          No broker and no socket. Two protocol gobjs, a client and a
 *          server, each on a C_FAKE_TRANSPORT whose sink is this driver, that
 *          plays the peer.
 *
 *          Client, with a session that outlives the connection:
 *              1. Two QoS 1 PUBLISH with no ack, a QoS 2 one that waits for
 *                 its PUBCOMP and another that waits for its PUBREC. The next
 *                 CONNACK says Receive Maximum 1: they are sent again one by
 *                 one, each when the ack of the one before frees the window.
 *                 Up to 7.44.5 only the first was: the others went in flight
 *                 and were never sent in that connection.
 *          Server:
 *              2. A QoS 2 PUBLISH whose packet id waits for its PUBREL, sent
 *                 again without DUP: one message is delivered. Up to 7.44.5
 *                 two copies waited, and the next PUBREL delivered the other.
 *              3. A CONNECT with the version byte 0x85: MQTT 5, and its
 *                 properties are read. Up to 7.44.5 they were read as the
 *                 client id. With no Session Expiry its session ends with
 *                 the connection, as with the byte 0x05.
 *              4. A PUBLISH whose header announces 256 MB: refused with one
 *                 WARNING, with no max_packet_size configured. Up to 7.44.5
 *                 the buffer was asked for: three ERRORs, two with a stack.
 *              5. A property longer than the length of the properties: a
 *                 malformed packet, said by its name.
 *          Both:
 *              6. The dumps of the traffic hide a CONNECT with a password,
 *                 also a second one in an open session, in one read with a
 *                 PINGREQ before it, and an AUTH. The main looks for the
 *                 password in all the log.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <yunetas.h>
#include <c_prot_mqtt2.h>
#include "c_fake_transport.h"
#include "c_packet_edges.h"
#include "test_work_dir.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define CLIENT_ID       "edges_cl"
#define SERVER_PEER_ID  "edges_peer"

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
        json_pack("{s:b, s:s, s:s, s:s, s:s, s:s}",
            "iamServer", 0,
            "mqtt_client_id", CLIENT_ID,
            "mqtt_clean_session", "0",
            "user_id", "edges",
            "user_passw", EDGES_PASSWORD,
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
 *  Note what was got
 ***************************************************************************/
PRIVATE void note(hgobj gobj, const char *line)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_append_new(priv->got, json_string(line));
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
 *  The client connects, and the "broker" accepts, with its Receive Maximum
 ***************************************************************************/
PRIVATE void client_connects(hgobj gobj, BOOL session_present, uint8_t receive_maximum)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event(priv->prot, EV_CONNECTED, 0, priv->fake);
    uint8_t connack[] = {
        0x20, 0x06, session_present? 0x01 : 0x00, 0x00,
        0x03, 0x21, 0x00, receive_maximum
    };
    peer_sends(gobj, connack, sizeof(connack));
}

/***************************************************************************
 *  A peer connects to the server, MQTT 5, with a session of 60 s, and a
 *  password if `password`
 ***************************************************************************/
PRIVATE void peer_connects(hgobj gobj, uint8_t version_byte, const char *password)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const uint8_t head[] = {
        0x00, 0x04, 'M', 'Q', 'T', 'T', version_byte,
        password? 0xC0 : 0x00,                  // flags: no clean start
        0x00, 0x3C,                             // keep alive 60 s
        0x05,                                   // properties length
        0x11, 0x00, 0x00, 0x00, 0x3C            // Session Expiry Interval 60
    };
    const char *strings[] = {SERVER_PEER_ID, password? "edges" : NULL, password, NULL};
    uint8_t bf[128];
    size_t len = 2;
    memcpy(bf + len, head, sizeof(head));
    len += sizeof(head);
    for(int i=0; strings[i]; i++) {
        size_t l = strlen(strings[i]);
        bf[len++] = 0;
        bf[len++] = (uint8_t)l;
        memcpy(bf + len, strings[i], l);
        len += l;
    }
    bf[0] = 0x10;
    bf[1] = (uint8_t)(len - 2);

    gobj_send_event(priv->prot, EV_CONNECTED, 0, priv->fake);
    peer_sends(gobj, bf, len);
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
     *  1. A smaller window in the second connection
     */
    client_connects(gobj, FALSE, 10);
    client_publishes(gobj, 1, "a");
    client_publishes(gobj, 1, "b");
    client_publishes(gobj, 2, "c");
    client_publishes(gobj, 2, "d");
    peer_ack(gobj, 0x50, 3);
    close_connection(gobj);
    expect(gobj, "1. four messages not finished", (const char *[]){
        "CONNECT", "OPEN",
        "PUBLISH 1 q1 a", "PUBLISH 2 q1 b", "PUBLISH 3 q2 c", "PUBLISH 4 q2 d", "PUBREL 3",
        "CLOSE", NULL
    });
    client_connects(gobj, TRUE, 1);
    expect(gobj, "1. only the first fits", (const char *[]){
        "CONNECT", "PUBLISH 1 q1 dup a", "OPEN", NULL
    });
    peer_ack(gobj, 0x40, 1);
    peer_ack(gobj, 0x40, 2);
    peer_ack(gobj, 0x70, 3);
    peer_ack(gobj, 0x50, 4);
    peer_ack(gobj, 0x70, 4);
    expect(gobj, "1. the others, one by one", (const char *[]){
        "PUBLISH 2 q1 dup b", "PUBREL 3", "PUBLISH 4 q2 dup d", "PUBREL 4", NULL
    });
    close_connection(gobj);
    client_connects(gobj, TRUE, 10);
    close_connection(gobj);
    expect(gobj, "1. none is left", (const char *[]){
        "CLOSE", "CONNECT", "OPEN", "CLOSE", NULL
    });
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
     *  2. A packet id in use, without DUP. The second PUBREL finds nothing
     */
    peer_connects(gobj, 0x05, NULL);
    peer_publish_qos2(gobj, 10, 'x');
    peer_publish_qos2(gobj, 10, 'x');
    peer_ack(gobj, 0x62, 10);
    peer_ack(gobj, 0x62, 10);
    close_connection(gobj);
    expect(gobj, "2. a packet id in use", (const char *[]){
        "OPEN", "CONNACK 0", "PUBREC 10", "PUBREC 10", "MSG x", "PUBCOMP 10", "PUBCOMP 10", "CLOSE", NULL
    });

    /*
     *  3. The version byte 0x85
     */
    peer_connects(gobj, 0x85, NULL);
    const char *client_id = gobj_read_str_attr(priv->prot, "client_id");
    if(strcmp(client_id, SERVER_PEER_ID)!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the client id is not the one of the CONNECT",
            "client_id",    "%s", client_id,
            NULL
        );
    }
    expect(gobj, "3. the version byte 0x85", (const char *[]){
        "OPEN", "CONNACK 0", NULL
    });

    /*
     *  4. A header that announces 256 MB, in the same connection. The peer
     *  closes at the DISCONNECT, as a client does
     */
    static const uint8_t huge[] = {0x30, 0xFF, 0xFF, 0xFF, 0x7F};
    peer_sends(gobj, huge, sizeof(huge));
    close_connection(gobj);
    expect(gobj, "4. a header that announces 256 MB", (const char *[]){
        "DISCONNECT 149", "CLOSE", NULL
    });

    /*
     *  3. The version byte 0x85, no clean start and no Session Expiry
     */
    static const uint8_t no_expiry[] = {
        0x10, 14,                               // CONNECT, remaining length
        0x00, 0x04, 'M', 'Q', 'T', 'T', 0x85,
        0x00,                                   // flags: no clean start
        0x00, 0x3C,                             // keep alive 60 s
        0x00,                                   // properties length
        0x00, 0x01, 'e'                         // client id
    };
    gobj_send_event(priv->prot, EV_CONNECTED, 0, priv->fake);
    peer_sends(gobj, no_expiry, sizeof(no_expiry));
    json_int_t expiry = gobj_read_integer_attr(priv->prot, "session_expiry_interval");
    if(expiry != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: a session with no Session Expiry outlives its connection",
            "expiry",       "%lld", (long long)expiry,
            NULL
        );
    }
    close_connection(gobj);
    expect(gobj, "3. the version byte 0x85, with no Session Expiry", (const char *[]){
        "OPEN", "CONNACK 0", "CLOSE", NULL
    });

    /*
     *  5. A Message Expiry Interval (5 bytes) in properties of 2
     */
    peer_connects(gobj, 0x05, NULL);
    static const uint8_t publish[] = {
        0x30, 10,                               // PUBLISH QoS 0, remaining length
        0x00, 1, 't',
        0x02,                                   // properties length
        0x02, 0x00, 0x00, 0x00, 0x3C,           // Message Expiry Interval 60
        'p'
    };
    peer_sends(gobj, publish, sizeof(publish));
    close_connection(gobj);
    expect(gobj, "5. a property that does not fit", (const char *[]){
        "OPEN", "CONNACK 0", "DISCONNECT 129", "CLOSE", NULL
    });
}

/***************************************************************************
 *  6. The traffic of a CONNECT with a password: the client's (it had it in
 *  each connection), and the server's, in one read and in two
 ***************************************************************************/
PRIVATE void run_traces(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const char *levels[] = {"traffic", "traffic-payload", NULL};
    for(int i=0; levels[i]; i++) {
        gobj_set_gobj_trace(priv->client, levels[i], TRUE, 0);
        gobj_set_gobj_trace(priv->server, levels[i], TRUE, 0);
    }

    json_array_clear(priv->got);
    priv->prot = priv->client;
    priv->fake = priv->client_fake;
    client_connects(gobj, TRUE, 10);
    close_connection(gobj);

    priv->prot = priv->server;
    priv->fake = priv->server_fake;
    peer_connects(gobj, 0x05, EDGES_PASSWORD);
    close_connection(gobj);
    expect(gobj, "6. a CONNECT with a password", (const char *[]){
        "CONNECT", "OPEN", "CLOSE", "OPEN", "CONNACK 0", "CLOSE", NULL
    });

    uint8_t bf[64] = {0xC0, 0x00, 0x10};        // PINGREQ, and a CONNECT that is not whole
    size_t len = strlen(EDGES_PASSWORD);
    bf[3] = (uint8_t)(len + 10);
    memcpy(bf + 4, EDGES_PASSWORD, len);
    peer_connects(gobj, 0x05, NULL);
    peer_sends(gobj, bf, 4 + len);
    close_connection(gobj);

    bf[2] = 0xF0;                               // AUTH, alone
    peer_connects(gobj, 0x05, NULL);
    peer_sends(gobj, bf + 2, 2 + len);
    close_connection(gobj);
    expect(gobj, "6. a second CONNECT, an AUTH", (const char *[]){
        "OPEN", "CONNACK 0", "TYPE 13", "CLOSE", "OPEN", "CONNACK 0", "CLOSE", NULL
    });

    for(int i=0; levels[i]; i++) {
        gobj_set_gobj_trace(priv->client, levels[i], FALSE, 0);
        gobj_set_gobj_trace(priv->server, levels[i], FALSE, 0);
    }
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

        case 3:
            run_traces(gobj);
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
            snprintf(line, sizeof(line), "PUBLISH %d q%d %s%c",
                (v[3] << 8) | v[4], (p[0] >> 1) & 0x03, (p[0] & 0x08)? "dup " : "", p[len - 1]
            );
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
        case 14:
            snprintf(line, sizeof(line), "DISCONNECT %d", v[0]);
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
GOBJ_DEFINE_GCLASS(C_PACKET_EDGES);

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
PUBLIC int register_c_packet_edges(void)
{
    return create_gclass(C_PACKET_EDGES);
}
