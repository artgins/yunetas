/****************************************************************************
 *          C_SESSION_PATHS.C
 *
 *          Driver of the test of the paths of a session of the broker that
 *          the performance round of 7.33 changed. What a client sees must
 *          be what it saw before.
 *
 *          The clients are RAW: C_TCP of this gclass that write the MQTT
 *          packets by hand.
 *
 *              pp_a    MQTT 3.1.1, clean session
 *              pp_b    MQTT 5, Session Expiry 60, a will with Will Delay 1
 *              pp_c    MQTT 3.1.1, clean session: it gets the will, and
 *                      publishes to the others
 *              pp_d    MQTT 5, Session Expiry 2, three normal subscriptions
 *                      and a shared one
 *              pp_e    MQTT 5, Session Expiry 3, a will with Will Delay 1
 *
 *          1. The payload timer (timeout_payload, 1 s here). CONNECT,
 *             SUBSCRIBE and a PUBLISH in ONE write: every packet whole in
 *             the read, all processed. A PUBLISH cut in two writes 0.3 s
 *             apart: delivered when its last byte comes, not before. A
 *             PUBLISH whose payload never comes whole: the broker says
 *             "Timeout waiting mqtt PAYLOAD data" and closes pp_a.
 *          2. The queues of a session that ends with its connection are
 *             opened at its first QoS 1 or 2 message: while pp_a only uses
 *             QoS 0 the store of the queues holds no topic of it; after
 *             its first QoS 1 message (delivered and acked) it holds both;
 *             after its close, none. pp_c publishes with QoS 1 and gets
 *             nothing with it: still no topic of it. Then it publishes
 *             with QoS 2: its topics are there at the PUBREC, and its
 *             PUBREL gets its PUBCOMP.
 *          3. The 1 second timer of the broker: the will of pp_b is
 *             published once, after its Will Delay; the retained message
 *             with a Message Expiry Interval of 3 s leaves the store; the
 *             session of pp_d expires, and takes its subscriptions (the
 *             normal one and the shared one, its group with it) and the
 *             topics of its queues. The session of pp_b stays. The
 *             session of pp_e expires AFTER its delayed will was
 *             published: the time of its disconnect outlives its will.
 *          4. The subscriptions of a session that ends leave the trees,
 *             and the branches left empty with them: when the last client
 *             has gone, `normal-subs` and `shared-subs` answer {}.
 *          5. The fan-out of a PUBLISH. pp_c publishes o/x with QoS 1:
 *             pp_d, which holds o/+ (QoS 0, Subscription Identifier 5) and
 *             o/# (QoS 1, Subscription Identifier 9), gets it ONCE, with
 *             QoS 1 and both identifiers; pp_c, which holds o/x with QoS
 *             0 and no identifier, gets it with QoS 0 and none. And s/1
 *             goes to pp_d by its shared subscription, with no identifier.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <yunetas.h>
#include <c_prot_mqtt2.h>
#include <tr2q_mqtt.h>
#include "c_session_paths.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_URL          "tcp://127.0.0.1:18143"
#define BROKER_SERVICE      "mqtt_broker"
#define TREEDB_SERVICE      "treedb_mqtt_broker"
#define QUEUES_SERVICE      "tranger_queues"

enum {
    CL_A = 0,
    CL_B,
    CL_C,
    CL_D,
    CL_E,
    N_CLIENTS
};
PRIVATE const char *client_ids[N_CLIENTS] = {"pp_a", "pp_b", "pp_c", "pp_d", "pp_e"};

#define A_QOS1_MID          7
#define C_QOS2_MID          11
#define RETAINED_ID         "r#exp"     // the retained topic r/exp, as the store names it

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void send_bytes(hgobj gobj, hgobj tcp, const uint8_t *bf, size_t len);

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
typedef struct _CLIENT {
    hgobj tcp;
    gbuffer_t *rx;          // what the broker sent, not parsed yet
    int connack;            // reason of the CONNACK, -1 none
    int subacks;
    int pubacks;            // PUBACKs of A_QOS1_MID
    int pubrecs;            // PUBRECs of C_QOS2_MID
    int pubcomps;           // PUBCOMPs of C_QOS2_MID
    int publishes;          // PUBLISH packets got
    int wills_b;            // PUBLISH packets got of the topic w/b
    int wills_e;            // PUBLISH packets got of the topic w/e
    int qos1_mid;           // packet id of the last QoS 1 PUBLISH got, -1 none
    char last_topic[64];
    char last_payload[64];
    int last_qos;
    int last_ids;           // Subscription Identifiers of the last PUBLISH got, one bit each
    int last_n_ids;
    int closed;             // EV_DISCONNECTED got
} CLIENT;

typedef struct _PRIVATE_DATA {
    hgobj timer;
    int phase;
    BOOL done;              // the last phase was checked
    CLIENT clients[N_CLIENTS];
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
        CLIENT *cl = &priv->clients[i];
        cl->tcp = gobj_create(
            client_ids[i],
            C_TCP,
            json_pack("{s:s}", "url", BROKER_URL),
            gobj
        );
        cl->rx = gbuffer_create(4*1024, 4*1024);
        cl->connack = -1;
        cl->qos1_mid = -1;
    }
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<N_CLIENTS; i++) {
        GBUFFER_DECREF(priv->clients[i].rx)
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
         *  The auto kill of the main, before the last phase: without this,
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
    for(int i=0; i<N_CLIENTS; i++) {
        if(gobj_is_running(priv->clients[i].tcp)) {
            gobj_stop(priv->clients[i].tcp);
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
 *  Write raw bytes to the broker
 ***************************************************************************/
PRIVATE void send_bytes(hgobj gobj, hgobj tcp, const uint8_t *bf, size_t len)
{
    gbuffer_t *gbuf = gbuffer_create(len, len);
    gbuffer_append(gbuf, (void *)bf, len);
    gobj_send_event(
        tcp,
        EV_TX_DATA,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),    // the kw owns it
        gobj
    );
}

/***************************************************************************
 *  A string of MQTT: its length in two bytes, and its bytes
 ***************************************************************************/
PRIVATE size_t put_str(uint8_t *bf, const char *s)
{
    size_t len = strlen(s);
    bf[0] = (uint8_t)(len >> 8);
    bf[1] = (uint8_t)(len & 0xFF);
    memcpy(bf + 2, s, len);
    return 2 + len;
}

/***************************************************************************
 *  CONNECT of MQTT 3.1.1 with a clean session. Packets under 128 bytes:
 *  the remaining length is one byte
 ***************************************************************************/
PRIVATE size_t build_connect311(uint8_t *bf, const char *client_id)
{
    size_t n = 2;
    n += put_str(bf + n, "MQTT");
    bf[n++] = 0x04;     // level 4
    bf[n++] = 0x02;     // clean session
    bf[n++] = 0x00;     // keep alive: none
    bf[n++] = 0x00;
    n += put_str(bf + n, client_id);
    bf[0] = 0x10;
    bf[1] = (uint8_t)(n - 2);
    return n;
}

/***************************************************************************
 *  CONNECT of MQTT 5 with Clean Start, a Session Expiry Interval and,
 *  with will_topic, a will of that topic with a Will Delay Interval of 1 s
 ***************************************************************************/
PRIVATE size_t build_connect5(
    uint8_t *bf,
    const char *client_id,
    uint8_t session_expiry,
    const char *will_topic
) {
    size_t n = 2;
    n += put_str(bf + n, "MQTT");
    bf[n++] = 0x05;     // level 5
    bf[n++] = will_topic? 0x06 : 0x02;  // clean start, and the will
    bf[n++] = 0x00;     // keep alive: none
    bf[n++] = 0x00;
    bf[n++] = 5;        // properties length
    bf[n++] = 0x11;     // Session Expiry Interval
    bf[n++] = 0;
    bf[n++] = 0;
    bf[n++] = 0;
    bf[n++] = session_expiry;
    n += put_str(bf + n, client_id);
    if(will_topic) {
        bf[n++] = 5;    // will properties length
        bf[n++] = 0x18; // Will Delay Interval
        bf[n++] = 0;
        bf[n++] = 0;
        bf[n++] = 0;
        bf[n++] = 1;
        n += put_str(bf + n, will_topic);
        n += put_str(bf + n, "bye");
    }
    bf[0] = 0x10;
    bf[1] = (uint8_t)(n - 2);
    return n;
}

/***************************************************************************
 *  SUBSCRIBE of one filter; in MQTT 5, with a Subscription Identifier
 *  when sub_id is not 0
 ***************************************************************************/
PRIVATE size_t build_subscribe(
    uint8_t *bf,
    BOOL mqtt5,
    uint16_t mid,
    const char *filter,
    uint8_t qos,
    uint8_t sub_id
) {
    size_t n = 2;
    bf[n++] = (uint8_t)(mid >> 8);
    bf[n++] = (uint8_t)(mid & 0xFF);
    if(mqtt5 && sub_id) {
        bf[n++] = 2;    // properties length
        bf[n++] = 0x0B; // Subscription Identifier
        bf[n++] = sub_id;
    } else if(mqtt5) {
        bf[n++] = 0;    // properties length
    }
    n += put_str(bf + n, filter);
    bf[n++] = qos;
    bf[0] = 0x82;
    bf[1] = (uint8_t)(n - 2);
    return n;
}

/***************************************************************************
 *  PUBLISH of MQTT 3.1.1. `declared_extra` bytes more are announced in the
 *  remaining length than the packet carries: a payload that never comes
 ***************************************************************************/
PRIVATE size_t build_publish311(
    uint8_t *bf,
    const char *topic,
    const char *payload,
    uint8_t qos,
    uint16_t mid,
    size_t declared_extra
) {
    size_t n = 2;
    n += put_str(bf + n, topic);
    if(qos > 0) {
        bf[n++] = (uint8_t)(mid >> 8);
        bf[n++] = (uint8_t)(mid & 0xFF);
    }
    size_t len = strlen(payload);
    memcpy(bf + n, payload, len);
    n += len;
    bf[0] = (uint8_t)(0x30 | (qos << 1));
    bf[1] = (uint8_t)(n - 2 + declared_extra);
    return n;
}

/***************************************************************************
 *  PUBLISH of MQTT 5, QoS 0, retained, with a Message Expiry Interval
 ***************************************************************************/
PRIVATE size_t build_publish5_retained(uint8_t *bf, const char *topic, const char *payload, uint8_t expiry)
{
    size_t n = 2;
    n += put_str(bf + n, topic);
    bf[n++] = 5;        // properties length
    bf[n++] = 0x02;     // Message Expiry Interval
    bf[n++] = 0;
    bf[n++] = 0;
    bf[n++] = 0;
    bf[n++] = expiry;
    size_t len = strlen(payload);
    memcpy(bf + n, payload, len);
    n += len;
    bf[0] = 0x31;
    bf[1] = (uint8_t)(n - 2);
    return n;
}

/***************************************************************************
 *  Parse what the broker sent to a client
 ***************************************************************************/
PRIVATE void parse_rx(hgobj gobj, int idx)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    CLIENT *cl = &priv->clients[idx];
    BOOL mqtt5 = (idx == CL_B || idx == CL_D || idx == CL_E);

    while(gbuffer_leftbytes(cl->rx) >= 2) {
        const uint8_t *p = gbuffer_cur_rd_pointer(cl->rx);
        size_t avail = gbuffer_leftbytes(cl->rx);
        size_t remaining = p[1];    // every packet of this test is under 128 bytes
        if(2 + remaining > avail) {
            return; // incomplete
        }
        uint8_t type = p[0] >> 4;
        const uint8_t *v = p + 2;
        switch(type) {
            case 2:     // CONNACK
                if(remaining >= 2) {
                    cl->connack = v[1];
                }
                break;
            case 3:     // PUBLISH
                {
                    int qos = (p[0] >> 1) & 0x03;
                    size_t topic_len = (size_t)((v[0] << 8) | v[1]);
                    size_t n = 2 + topic_len;
                    snprintf(cl->last_topic, sizeof(cl->last_topic), "%.*s", (int)topic_len, v + 2);
                    cl->last_qos = qos;
                    cl->last_ids = 0;
                    cl->last_n_ids = 0;
                    if(qos > 0) {
                        cl->qos1_mid = (v[n] << 8) | v[n + 1];
                        n += 2;
                    }
                    if(mqtt5) {
                        size_t props = v[n++];
                        for(size_t i=0; i + 1 < props; i += 2) {
                            if(v[n + i] != 0x0B) {
                                break;  // only Subscription Identifiers under 128 come here
                            }
                            cl->last_ids |= 1 << (v[n + i + 1] & 0x1F);
                            cl->last_n_ids++;
                        }
                        n += props;
                    }
                    snprintf(cl->last_payload, sizeof(cl->last_payload), "%.*s",
                        (int)(remaining - n), v + n
                    );
                    cl->publishes++;
                    if(strcmp(cl->last_topic, "w/b") == 0) {
                        cl->wills_b++;
                    } else if(strcmp(cl->last_topic, "w/e") == 0) {
                        cl->wills_e++;
                    }
                }
                break;
            case 4:     // PUBACK
                if(remaining >= 2 && ((v[0] << 8) | v[1]) == A_QOS1_MID) {
                    cl->pubacks++;
                }
                break;
            case 5:     // PUBREC
                if(remaining >= 2 && ((v[0] << 8) | v[1]) == C_QOS2_MID) {
                    cl->pubrecs++;
                }
                break;
            case 7:     // PUBCOMP
                if(remaining >= 2 && ((v[0] << 8) | v[1]) == C_QOS2_MID) {
                    cl->pubcomps++;
                }
                break;
            case 9:     // SUBACK
                cl->subacks++;
                break;
            default:
                break;
        }
        gbuffer_get(cl->rx, 2 + remaining);
    }
}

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
 *  The topics of the queues of a client that the store holds: 0, 1 or 2
 ***************************************************************************/
PRIVATE int queue_topics(hgobj gobj, const char *client_id)
{
    json_t *tranger = gobj_read_pointer_attr(gobj_find_service(QUEUES_SERVICE, TRUE), "tranger");
    const char *directory = kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED);
    int n = 0;

    mqtt_msg_direction_t directions[] = {mqtt_md_in, mqtt_md_out};
    for(int i=0; i<2; i++) {
        char queue_name[NAME_MAX];
        char path[PATH_MAX];
        build_queue_name(queue_name, sizeof(queue_name), client_id, directions[i]);
        if(!build_path(path, sizeof(path), directory, queue_name, NULL)) {
            return -1;  // Error already logged
        }
        if(access(path, F_OK) == 0) {
            n++;
        }
    }
    return n;
}

/***************************************************************************
 *  Is this node in the treedb of the broker
 ***************************************************************************/
PRIVATE BOOL node_exists(hgobj gobj, const char *topic_name, const char *id)
{
    json_t *node = gobj_get_node(
        gobj_find_service(TREEDB_SERVICE, TRUE),
        topic_name,
        json_pack("{s:s}", "id", id),
        NULL,
        gobj
    );
    BOOL exists = node? TRUE : FALSE;
    JSON_DECREF(node)
    return exists;
}

/***************************************************************************
 *  A tree of subscriptions of the broker ("normal-subs", "shared-subs"),
 *  as text: yours, free it with GBMEM_FREE
 ***************************************************************************/
PRIVATE char *subs_tree(hgobj gobj, const char *command)
{
    json_t *response = gobj_command(gobj_find_service(BROKER_SERVICE, TRUE), command, 0, gobj);
    char *text = json2uglystr(kw_get_dict_value(gobj, response, "data", 0, KW_REQUIRED));
    JSON_DECREF(response)
    return text;
}

/***************************************************************************
 *  Does a tree of subscriptions name this client; with client_id NULL, is
 *  the tree empty
 ***************************************************************************/
PRIVATE BOOL in_subs(hgobj gobj, const char *command, const char *client_id)
{
    char *text = subs_tree(gobj, command);
    BOOL ret;
    if(client_id) {
        char quoted[NAME_MAX];
        snprintf(quoted, sizeof(quoted), "\"%s\"", client_id);
        ret = strstr(text, quoted)? TRUE : FALSE;
    } else {
        ret = (strcmp(text, "{}") == 0)? TRUE : FALSE;
    }
    GBMEM_FREE(text)
    return ret;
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
    CLIENT *a = &priv->clients[CL_A];
    CLIENT *b = &priv->clients[CL_B];
    CLIENT *c = &priv->clients[CL_C];
    CLIENT *d = &priv->clients[CL_D];
    CLIENT *e = &priv->clients[CL_E];
    uint8_t bf[256];
    size_t n;

    for(int i=0; i<N_CLIENTS; i++) {
        parse_rx(gobj, i);
    }

    priv->phase++;

    switch(priv->phase) {
        case 1:
            gobj_start(c->tcp);     // its packets go at EV_CONNECTED
            gobj_start(a->tcp);
            set_timeout(priv->timer, 400);
            break;

        case 2:
            /*
             *  1. Three packets whole in one read: all processed
             */
            if(a->connack != 0 || c->connack != 0) {
                test_error(gobj, "TEST: CONNECT not accepted", a->connack, 0);
            }
            if(a->subacks != 1) {
                test_error(gobj, "TEST: SUBSCRIBE of the first read not answered", a->subacks, 1);
            }
            if(a->publishes != 1 || strcmp(a->last_topic, "p/1") != 0 || strcmp(a->last_payload, "one") != 0) {
                test_error(gobj, "TEST: PUBLISH of the first read not delivered", a->publishes, 1);
            }

            /*
             *  2. Only QoS 0 so far: no topic of its queues
             */
            if(queue_topics(gobj, client_ids[CL_A]) != 0) {
                test_error(gobj,
                    "TEST: a clean session that only used QoS 0 has topics of queues in the store",
                    queue_topics(gobj, client_ids[CL_A]), 0
                );
            }

            /*
             *  1. A PUBLISH cut in two writes: its header and 4 of its bytes
             */
            n = build_publish311(bf, "p/2", "split!", 0, 0, 0);
            send_bytes(gobj, a->tcp, bf, n - 4);
            set_timeout(priv->timer, 300);
            break;

        case 3:
            if(a->publishes != 1) {
                test_error(gobj, "TEST: a PUBLISH delivered before its last byte", a->publishes, 1);
            }
            n = build_publish311(bf, "p/2", "split!", 0, 0, 0);
            send_bytes(gobj, a->tcp, bf + n - 4, 4);
            set_timeout(priv->timer, 300);
            break;

        case 4:
            if(a->publishes != 2 || strcmp(a->last_topic, "p/2") != 0 || strcmp(a->last_payload, "split!") != 0) {
                test_error(gobj, "TEST: the PUBLISH cut in two writes not delivered", a->publishes, 2);
            }
            if(a->closed) {
                test_error(gobj, "TEST: the client of the PUBLISH cut in two was closed", a->closed, 0);
            }

            /*
             *  2. Its first QoS 1 message
             */
            n = build_subscribe(bf, FALSE, 2, "q/#", 1, 0);
            n += build_publish311(bf + n, "q/1", "queued", 1, A_QOS1_MID, 0);
            send_bytes(gobj, a->tcp, bf, n);
            set_timeout(priv->timer, 400);
            break;

        case 5:
            if(a->subacks != 2 || a->pubacks != 1) {
                test_error(gobj, "TEST: the QoS 1 PUBLISH was not acked", a->pubacks, 1);
            }
            if(a->publishes != 3 || a->qos1_mid < 0 || strcmp(a->last_payload, "queued") != 0) {
                test_error(gobj, "TEST: the QoS 1 PUBLISH was not delivered with QoS 1", a->publishes, 3);
            } else {
                uint8_t ack[] = {0x40, 0x02, (uint8_t)(a->qos1_mid >> 8), (uint8_t)(a->qos1_mid & 0xFF)};
                send_bytes(gobj, a->tcp, ack, sizeof(ack));
            }
            if(queue_topics(gobj, client_ids[CL_A]) != 2) {
                test_error(gobj,
                    "TEST: a clean session with a QoS 1 message has not the two topics of its queues",
                    queue_topics(gobj, client_ids[CL_A]), 2
                );
            }

            /*
             *  1. A PUBLISH that announces 20 bytes more than it brings
             */
            n = build_publish311(bf, "p/3", "never", 0, 0, 20);
            send_bytes(gobj, a->tcp, bf, n);

            gobj_start(b->tcp);
            gobj_start(d->tcp);
            gobj_start(e->tcp);
            set_timeout(priv->timer, 400);
            break;

        case 6:
            if(b->connack != 0 || d->connack != 0 || e->connack != 0) {
                test_error(gobj, "TEST: CONNECT of MQTT 5 not accepted", d->connack, 0);
            }
            if(d->subacks != 4 || c->subacks != 2) {
                test_error(gobj, "TEST: SUBSCRIBE of pp_d not answered", d->subacks, 4);
            }
            if(a->closed) {
                test_error(gobj, "TEST: closed before timeout_payload", a->closed, 0);
            }
            if(!in_subs(gobj, "normal-subs", client_ids[CL_A]) ||
                    !in_subs(gobj, "normal-subs", client_ids[CL_D]) ||
                    !in_subs(gobj, "shared-subs", client_ids[CL_D])) {
                test_error(gobj, "TEST: subscriptions not in the trees", 0, 1);
            }
            if(!node_exists(gobj, "retained_msgs", RETAINED_ID)) {
                test_error(gobj, "TEST: retained message not stored", 0, 1);
            }
            if(queue_topics(gobj, client_ids[CL_D]) != 2) {
                test_error(gobj,
                    "TEST: a session that does not end with its connection has not the topics of its queues",
                    queue_topics(gobj, client_ids[CL_D]), 2
                );
            }

            /*
             *  5. A message to the shared subscription, then one to three
             *  filters of two clients
             */
            n = build_publish311(bf, "s/1", "share", 0, 0, 0);
            send_bytes(gobj, c->tcp, bf, n);
            set_timeout(priv->timer, 200);
            break;

        case 7:
            if(d->publishes != 1 || strcmp(d->last_topic, "s/1") != 0 || d->last_qos != 0 || d->last_n_ids != 0) {
                test_error(gobj, "TEST: the message to the shared subscription not delivered as it must", d->publishes, 1);
            }
            n = build_publish311(bf, "o/x", "fan", 1, 9, 0);
            send_bytes(gobj, c->tcp, bf, n);
            set_timeout(priv->timer, 200);
            break;

        case 8:
            if(d->publishes != 2 || strcmp(d->last_topic, "o/x") != 0 || strcmp(d->last_payload, "fan") != 0) {
                test_error(gobj, "TEST: a client with two filters that match did not get the message once", d->publishes, 2);
            }
            if(d->last_qos != 1 || d->last_n_ids != 2 || d->last_ids != ((1 << 5) | (1 << 9))) {
                test_error(gobj,
                    "TEST: a client with two filters that match did not get the highest QoS and both Subscription Identifiers",
                    d->last_ids, (1 << 5) | (1 << 9)
                );
            }
            if(c->publishes != 1 || strcmp(c->last_topic, "o/x") != 0 || c->last_qos != 0) {
                test_error(gobj, "TEST: a client with a QoS 0 filter did not get the message with QoS 0", c->publishes, 1);
            }

            /*
             *  2. A QoS 1 PUBLISH of a client waits in no queue; its first
             *  QoS 2 PUBLISH does, until its PUBREL
             */
            if(queue_topics(gobj, client_ids[CL_C]) != 0) {
                test_error(gobj,
                    "TEST: a clean session that published with QoS 1 has topics of queues in the store",
                    queue_topics(gobj, client_ids[CL_C]), 0
                );
            }
            n = build_publish311(bf, "z/1", "two", 2, C_QOS2_MID, 0);
            send_bytes(gobj, c->tcp, bf, n);

            /*
             *  3. pp_b, pp_d and pp_e go with no DISCONNECT
             */
            gobj_stop(b->tcp);
            gobj_stop(d->tcp);
            gobj_stop(e->tcp);
            set_timeout(priv->timer, 1300);
            break;

        case 9:
            /*
             *  1. timeout_payload closed pp_a, and its session ended
             */
            if(!a->closed) {
                test_error(gobj, "TEST: a payload that never came did not close the client", a->closed, 1);
            }
            if(c->pubrecs != 1 || queue_topics(gobj, client_ids[CL_C]) != 2) {
                test_error(gobj,
                    "TEST: the QoS 2 PUBLISH of a clean session not answered, or not kept in its queue",
                    queue_topics(gobj, client_ids[CL_C]), 2
                );
            } else {
                uint8_t pubrel[] = {0x62, 0x02, 0x00, C_QOS2_MID};
                send_bytes(gobj, c->tcp, pubrel, sizeof(pubrel));
            }
            if(in_subs(gobj, "normal-subs", client_ids[CL_A])) {
                test_error(gobj, "TEST: subscriptions of a session that ended are in the tree", 1, 0);
            }
            if(queue_topics(gobj, client_ids[CL_A]) != 0) {
                test_error(gobj,
                    "TEST: topics of the queues of a session that ended are in the store",
                    queue_topics(gobj, client_ids[CL_A]), 0
                );
            }
            if(gobj_is_running(a->tcp)) {
                gobj_stop(a->tcp);  // a C_TCP connects again by itself
            }
            set_timeout(priv->timer, 3200);
            break;

        case 10:
            /*
             *  3. 4.5 s after pp_b, pp_d and pp_e went. The broker counts in
             *  whole seconds and looks once a second: an interval of N
             *  seconds ends between N-1 and N+1 seconds later (the will,
             *  "more than" its delay: between N and N+2)
             */
            if(c->publishes != 3 || c->wills_b != 1 || strcmp(c->last_payload, "bye") != 0) {
                test_error(gobj, "TEST: the delayed will was not published once", c->wills_b, 1);
            }
            if(c->wills_e != 1) {
                test_error(gobj, "TEST: the delayed will of the session that expired was not published once", c->wills_e, 1);
            }
            if(node_exists(gobj, "sessions", client_ids[CL_E])) {
                test_error(gobj, "TEST: the session that expired after its delayed will is in the store", 1, 0);
            }
            if(node_exists(gobj, "retained_msgs", RETAINED_ID)) {
                test_error(gobj, "TEST: the retained message that expired is in the store", 1, 0);
            }
            if(node_exists(gobj, "sessions", client_ids[CL_D])) {
                test_error(gobj, "TEST: the session that expired is in the store", 1, 0);
            }
            if(!node_exists(gobj, "sessions", client_ids[CL_B])) {
                test_error(gobj, "TEST: the session that has not expired is not in the store", 0, 1);
            }
            if(in_subs(gobj, "normal-subs", client_ids[CL_D]) || !in_subs(gobj, "shared-subs", NULL)) {
                test_error(gobj, "TEST: subscriptions of the session that expired are in the trees", 1, 0);
            }
            if(queue_topics(gobj, client_ids[CL_D]) != 0) {
                test_error(gobj,
                    "TEST: topics of the queues of the session that expired are in the store",
                    queue_topics(gobj, client_ids[CL_D]), 0
                );
            }
            if(!in_subs(gobj, "normal-subs", client_ids[CL_C])) {
                test_error(gobj, "TEST: the subscription of a client in session left the tree", 0, 1);
            }
            if(c->pubcomps != 1) {
                test_error(gobj, "TEST: the PUBREL of the QoS 2 PUBLISH not answered", c->pubcomps, 1);
            }

            /*
             *  4. The last client goes
             */
            {
                static const uint8_t disconnect[] = {0xE0, 0x00};
                send_bytes(gobj, c->tcp, disconnect, sizeof(disconnect));
            }
            set_timeout(priv->timer, 300);
            break;

        case 11:
            if(gobj_is_running(c->tcp)) {
                gobj_stop(c->tcp);
            }
            set_timeout(priv->timer, 300);
            break;

        default:
            priv->done = TRUE;
            if(!in_subs(gobj, "normal-subs", NULL) || !in_subs(gobj, "shared-subs", NULL)) {
                char *normal = subs_tree(gobj, "normal-subs");
                char *shared = subs_tree(gobj, "shared-subs");
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "TEST: the trees of subscriptions are not empty at the end",
                    "normal",       "%s", normal,
                    "shared",       "%s", shared,
                    NULL
                );
                GBMEM_FREE(normal)
                GBMEM_FREE(shared)
            }
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "TEST: session paths done",
                "will",         "%d", c->publishes,
                NULL
            );
            set_yuno_must_die();
            break;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Connected: the first packets of each client, in one write
 ***************************************************************************/
PRIVATE int ac_connected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint8_t bf[256];
    size_t n = 0;

    if(src == priv->clients[CL_A].tcp) {
        n = build_connect311(bf, client_ids[CL_A]);
        n += build_subscribe(bf + n, FALSE, 1, "p/#", 0, 0);
        n += build_publish311(bf + n, "p/1", "one", 0, 0, 0);

    } else if(src == priv->clients[CL_C].tcp) {
        n = build_connect311(bf, client_ids[CL_C]);
        n += build_subscribe(bf + n, FALSE, 1, "w/#", 0, 0);
        n += build_subscribe(bf + n, FALSE, 2, "o/x", 0, 0);

    } else if(src == priv->clients[CL_B].tcp) {
        n = build_connect5(bf, client_ids[CL_B], 60, "w/b");
        n += build_publish5_retained(bf + n, "r/exp", "soon", 3);

    } else if(src == priv->clients[CL_E].tcp) {
        n = build_connect5(bf, client_ids[CL_E], 3, "w/e");

    } else if(src == priv->clients[CL_D].tcp) {
        n = build_connect5(bf, client_ids[CL_D], 2, NULL);
        n += build_subscribe(bf + n, TRUE, 1, "d/+/x", 1, 0);
        n += build_subscribe(bf + n, TRUE, 2, "$share/g/s/#", 0, 0);
        n += build_subscribe(bf + n, TRUE, 3, "o/+", 0, 5);
        n += build_subscribe(bf + n, TRUE, 4, "o/#", 1, 9);
    }
    send_bytes(gobj, src, bf, n);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What the broker sends
 ***************************************************************************/
PRIVATE int ac_rx_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    for(int i=0; gbuf && i<N_CLIENTS; i++) {
        if(src == priv->clients[i].tcp) {
            gbuffer_append_gbuf(priv->clients[i].rx, gbuf);
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A connection closed
 ***************************************************************************/
PRIVATE int ac_disconnected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i=0; i<N_CLIENTS; i++) {
        if(src == priv->clients[i].tcp) {
            priv->clients[i].closed++;
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The transport's other events: nothing to do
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
GOBJ_DEFINE_GCLASS(C_SESSION_PATHS);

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
        {EV_DISCONNECTED,       ac_disconnected,    0},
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
PUBLIC int register_c_session_paths(void)
{
    return create_gclass(C_SESSION_PATHS);
}
