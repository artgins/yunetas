/****************************************************************************
 *          C_QUEUE_WATCHERS.C
 *
 *          Driver of the test of the inotify instances that the queues of
 *          the clients of the broker hold.
 *
 *          A master tranger watches `disks/` of each topic it opens, to
 *          feed the realtime readers of other processes: one inotify
 *          instance per open topic. Each session of the broker with queues
 *          has two topics (`<client id>-IN`, `<client id>-OUT`), so its
 *          sessions spent two instances each of
 *          `fs.inotify.max_user_instances`, a limit of the USER (4096 with
 *          the package): about 2,000 sessions with queues left every yuno
 *          of the node without inotify. Here the tranger of the queues is
 *          configured with `watch_rt_disks` false (main_queue_watchers.c).
 *
 *          The clients are RAW: C_TCP of this gclass that write the MQTT
 *          packets by hand, MQTT 3.1.1 with a persistent session (their
 *          queues are opened at the CONNECT).
 *
 *          1. N clients connect: the store holds the two topics of each,
 *             and the yuno holds as many inotify instances as before them.
 *          2. The queues work as with the watch: qw_0 subscribes k/# with
 *             QoS 1 and goes; qw_1 publishes k/1 with QoS 1 and gets its
 *             PUBACK; `list-queues` of the broker lists the message that
 *             waits; qw_0 comes back, finds its session and gets it.
 *          3. Every client goes: the instances are still those of the
 *             start.
 *
 *          Each phase waits for what it needs (it looks every 0.1 s, up to
 *          10 s), so the test does not depend on the load of the machine.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <limits.h>
#include <yunetas.h>
#include <c_prot_mqtt2.h>
#include <tr2q_mqtt.h>
#include "c_queue_watchers.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_URL          "tcp://127.0.0.1:18150"
#define BROKER_SERVICE      "mqtt_broker"
#define QUEUES_SERVICE      "tranger_queues"

#ifndef N_CLIENTS
#define N_CLIENTS           8       // as many channels in the gate of main_queue_watchers.c
#endif

#define QOS1_MID            7
#define MAX_WAITS           100     // of 0.1 s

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
    char client_id[32];
    gbuffer_t *rx;          // what the broker sent, not parsed yet
    int connacks;           // CONNACKs with reason 0
    int session_present;    // of the last CONNACK
    int subacks;
    int pubacks;            // PUBACKs of QOS1_MID
    int publishes;          // PUBLISH packets got
    int qos1_mid;           // packet id of the last QoS 1 PUBLISH got, -1 none
    char last_topic[64];
    char last_payload[64];
    int closed;             // EV_DISCONNECTED got
} CLIENT;

typedef struct _PRIVATE_DATA {
    hgobj timer;
    int phase;
    int waits;
    int inotify_start;      // inotify instances of the yuno before the clients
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
        snprintf(cl->client_id, sizeof(cl->client_id), "qw_%d", i);
        cl->tcp = gobj_create(
            cl->client_id,
            C_TCP,
            json_pack("{s:s}", "url", BROKER_URL),
            gobj
        );
        cl->rx = gbuffer_create(4*1024, 4*1024);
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
 *  CONNECT of MQTT 3.1.1 with a persistent session (no clean session).
 *  Packets under 128 bytes: the remaining length is one byte
 ***************************************************************************/
PRIVATE size_t build_connect311(uint8_t *bf, const char *client_id)
{
    size_t n = 2;
    n += put_str(bf + n, "MQTT");
    bf[n++] = 0x04;     // level 4
    bf[n++] = 0x00;     // no clean session
    bf[n++] = 0x00;     // keep alive: none
    bf[n++] = 0x00;
    n += put_str(bf + n, client_id);
    bf[0] = 0x10;
    bf[1] = (uint8_t)(n - 2);
    return n;
}

/***************************************************************************
 *  SUBSCRIBE of one filter
 ***************************************************************************/
PRIVATE size_t build_subscribe(uint8_t *bf, uint16_t mid, const char *filter, uint8_t qos)
{
    size_t n = 2;
    bf[n++] = (uint8_t)(mid >> 8);
    bf[n++] = (uint8_t)(mid & 0xFF);
    n += put_str(bf + n, filter);
    bf[n++] = qos;
    bf[0] = 0x82;
    bf[1] = (uint8_t)(n - 2);
    return n;
}

/***************************************************************************
 *  PUBLISH of MQTT 3.1.1
 ***************************************************************************/
PRIVATE size_t build_publish311(uint8_t *bf, const char *topic, const char *payload, uint8_t qos, uint16_t mid)
{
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
                if(remaining >= 2 && v[1] == 0) {
                    cl->connacks++;
                    cl->session_present = v[0] & 0x01;
                }
                break;
            case 3:     // PUBLISH
                {
                    int qos = (p[0] >> 1) & 0x03;
                    size_t topic_len = (size_t)((v[0] << 8) | v[1]);
                    size_t n = 2 + topic_len;
                    snprintf(cl->last_topic, sizeof(cl->last_topic), "%.*s", (int)topic_len, v + 2);
                    if(qos > 0) {
                        cl->qos1_mid = (v[n] << 8) | v[n + 1];
                        n += 2;
                    }
                    snprintf(cl->last_payload, sizeof(cl->last_payload), "%.*s",
                        (int)(remaining - n), v + n
                    );
                    cl->publishes++;
                }
                break;
            case 4:     // PUBACK
                if(remaining >= 2 && ((v[0] << 8) | v[1]) == QOS1_MID) {
                    cl->pubacks++;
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
 *  The inotify instances this process holds; -1 if they cannot be counted
 ***************************************************************************/
PRIVATE int inotify_instances(hgobj gobj)
{
    DIR *dir = opendir("/proc/self/fd");
    if(!dir) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "TEST: cannot open /proc/self/fd",
            "serror",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }

    int n = 0;
    struct dirent *entry;
    while((entry = readdir(dir))) {
        char path[PATH_MAX];
        char target[PATH_MAX];
        if(entry->d_name[0] == '.') {
            continue;
        }
        if(!build_path(path, sizeof(path), "/proc/self/fd", entry->d_name, NULL)) {
            continue;   // Error already logged
        }
        ssize_t len = readlink(path, target, sizeof(target) - 1);
        if(len <= 0) {
            continue;   // the fd of this opendir(), or one closed meanwhile
        }
        target[len] = 0;
        if(strstr(target, "inotify")) {
            n++;
        }
    }
    closedir(dir);
    return n;
}

/***************************************************************************
 *  The topics of the queues of every client that the store holds
 ***************************************************************************/
PRIVATE int queue_topics(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *tranger = gobj_read_pointer_attr(gobj_find_service(QUEUES_SERVICE, TRUE), "tranger");
    const char *directory = kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED);
    int n = 0;

    mqtt_msg_direction_t directions[] = {mqtt_md_in, mqtt_md_out};
    for(int i=0; i<N_CLIENTS; i++) {
        for(int j=0; j<2; j++) {
            char queue_name[NAME_MAX];
            char path[PATH_MAX];
            build_queue_name(queue_name, sizeof(queue_name), priv->clients[i].client_id, directions[j]);
            if(!build_path(path, sizeof(path), directory, queue_name, NULL)) {
                return -1;  // Error already logged
            }
            if(access(path, F_OK) == 0) {
                n++;
            }
        }
    }
    return n;
}

/***************************************************************************
 *  How many clients have got so many CONNACKs
 ***************************************************************************/
PRIVATE int clients_connacked(hgobj gobj, int connacks)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int n = 0;

    for(int i=0; i<N_CLIENTS; i++) {
        if(priv->clients[i].connacks >= connacks) {
            n++;
        }
    }
    return n;
}

/***************************************************************************
 *  How many clients have their connection closed
 ***************************************************************************/
PRIVATE int clients_closed(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int n = 0;

    for(int i=0; i<N_CLIENTS; i++) {
        if(!gobj_is_running(priv->clients[i].tcp)) {
            n++;
        }
    }
    return n;
}

/***************************************************************************
 *  Is what the phase waits for there? If not, look again in 0.1 s; after
 *  MAX_WAITS, say what is missing and end the test
 ***************************************************************************/
PRIVATE BOOL phase_ready(hgobj gobj, BOOL ready, const char *waiting_for)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(ready) {
        priv->waits = 0;
        return TRUE;
    }
    if(++priv->waits > MAX_WAITS) {
        test_error(gobj, waiting_for, priv->phase, priv->phase);
        set_yuno_must_die();
        return FALSE;
    }
    set_timeout(priv->timer, 100);
    return FALSE;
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
    CLIENT *c0 = &priv->clients[0];
    CLIENT *c1 = &priv->clients[1];
    uint8_t bf[256];
    size_t n;

    for(int i=0; i<N_CLIENTS; i++) {
        parse_rx(gobj, i);
    }

    switch(priv->phase) {
        case 0:
            /*
             *  1. Every client connects
             */
            priv->inotify_start = inotify_instances(gobj);
            for(int i=0; i<N_CLIENTS; i++) {
                gobj_start(priv->clients[i].tcp);   // its CONNECT goes at EV_CONNECTED
            }
            priv->phase++;
            set_timeout(priv->timer, 100);
            break;

        case 1:
            if(!phase_ready(gobj,
                clients_connacked(gobj, 1) == N_CLIENTS && queue_topics(gobj) == 2*N_CLIENTS,
                "TEST: the clients did not connect, or their queues were not opened"
            )) {
                break;
            }
            {
                int now = inotify_instances(gobj);
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "TEST: inotify instances with the clients connected",
                    "clients",      "%d", N_CLIENTS,
                    "before",       "%d", priv->inotify_start,
                    "now",          "%d", now,
                    NULL
                );
                if(priv->inotify_start < 0 || now != priv->inotify_start) {
                    test_error(gobj,
                        "TEST: the queues of the clients hold inotify instances",
                        now, priv->inotify_start
                    );
                }
            }

            /*
             *  2. qw_0 subscribes with QoS 1
             */
            n = build_subscribe(bf, 1, "k/#", 1);
            send_bytes(gobj, c0->tcp, bf, n);
            priv->phase++;
            set_timeout(priv->timer, 100);
            break;

        case 2:
            if(!phase_ready(gobj, c0->subacks == 1, "TEST: the SUBSCRIBE was not answered")) {
                break;
            }
            gobj_stop(c0->tcp);     // it goes with no DISCONNECT
            priv->phase++;
            set_timeout(priv->timer, 100);
            break;

        case 3:
            if(!phase_ready(gobj, c0->closed == 1, "TEST: the connection of qw_0 did not close")) {
                break;
            }
            n = build_publish311(bf, "k/1", "kept", 1, QOS1_MID);
            send_bytes(gobj, c1->tcp, bf, n);
            priv->phase++;
            set_timeout(priv->timer, 100);
            break;

        case 4:
            if(!phase_ready(gobj, c1->pubacks == 1, "TEST: the QoS 1 PUBLISH was not acked")) {
                break;
            }
            {
                char queue_name[NAME_MAX];
                build_queue_name(queue_name, sizeof(queue_name), c0->client_id, mqtt_md_out);
                json_t *response = gobj_command(
                    gobj_find_service(BROKER_SERVICE, TRUE),
                    "list-queues",
                    json_pack("{s:s}", "queue", queue_name),
                    gobj
                );
                int result = (int)kw_get_int(gobj, response, "result", -1, 0);
                int waiting = (int)json_array_size(kw_get_dict_value(gobj, response, "data", 0, 0));
                if(result != 0 || waiting != 1) {
                    test_error(gobj, "TEST: list-queues does not list the message that waits", waiting, 1);
                }
                JSON_DECREF(response)
            }
            gobj_start(c0->tcp);    // qw_0 comes back
            priv->phase++;
            set_timeout(priv->timer, 100);
            break;

        case 5:
            if(!phase_ready(gobj,
                c0->connacks == 2 && c0->publishes == 1,
                "TEST: the client that came back did not get the message that waited in its queue"
            )) {
                break;
            }
            if(!c0->session_present) {
                test_error(gobj, "TEST: the client that came back did not find its session", 0, 1);
            }
            if(strcmp(c0->last_topic, "k/1") != 0 || strcmp(c0->last_payload, "kept") != 0 || c0->qos1_mid < 0) {
                test_error(gobj, "TEST: the message that waited in the queue is not the one published", c0->qos1_mid, 1);
            } else {
                uint8_t ack[] = {0x40, 0x02, (uint8_t)(c0->qos1_mid >> 8), (uint8_t)(c0->qos1_mid & 0xFF)};
                send_bytes(gobj, c0->tcp, ack, sizeof(ack));
            }

            /*
             *  3. Every client goes
             */
            for(int i=0; i<N_CLIENTS; i++) {
                static const uint8_t disconnect[] = {0xE0, 0x00};
                send_bytes(gobj, priv->clients[i].tcp, disconnect, sizeof(disconnect));
            }
            priv->phase++;
            set_timeout(priv->timer, 300);
            break;

        case 6:
            for(int i=0; i<N_CLIENTS; i++) {
                if(gobj_is_running(priv->clients[i].tcp)) {
                    gobj_stop(priv->clients[i].tcp);    // a C_TCP connects again by itself
                }
            }
            priv->phase++;
            set_timeout(priv->timer, 100);
            break;

        case 7:
            if(!phase_ready(gobj, clients_closed(gobj) == N_CLIENTS, "TEST: the clients did not close")) {
                break;
            }
            {
                int now = inotify_instances(gobj);
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "TEST: inotify instances with the clients gone",
                    "clients",      "%d", N_CLIENTS,
                    "before",       "%d", priv->inotify_start,
                    "now",          "%d", now,
                    NULL
                );
                if(now != priv->inotify_start) {
                    test_error(gobj,
                        "TEST: the queues of sessions with no connection hold inotify instances",
                        now, priv->inotify_start
                    );
                }
            }
            priv->phase++;
            set_timeout(priv->timer, 100);
            break;

        default:
            priv->done = TRUE;
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "TEST: queue watchers done",
                NULL
            );
            set_yuno_must_die();
            break;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Connected: the CONNECT of the client
 ***************************************************************************/
PRIVATE int ac_connected(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    uint8_t bf[256];

    for(int i=0; i<N_CLIENTS; i++) {
        if(src == priv->clients[i].tcp) {
            size_t n = build_connect311(bf, priv->clients[i].client_id);
            send_bytes(gobj, src, bf, n);
        }
    }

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
GOBJ_DEFINE_GCLASS(C_QUEUE_WATCHERS);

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
PUBLIC int register_c_queue_watchers(void)
{
    return create_gclass(C_QUEUE_WATCHERS);
}
