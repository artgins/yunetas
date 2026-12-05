/****************************************************************************
 *          C_BROKER_RESTART.C
 *
 *          Driver of the test of the sessions that were CONNECTED when the
 *          broker died: no connection of the broker closed them, and at
 *          its next start they are closed as of that start (their will,
 *          their Session Expiry).
 *
 *          The test runs the yuno TWICE on one store (main_broker_restart.c):
 *          the first run, in a child process, connects the clients and
 *          kills itself with SIGKILL; the second starts on the store it
 *          left. The clients are RAW plain sockets of this driver that
 *          write the MQTT packets by hand and read every 20 ms.
 *
 *          Run 1, the broker that dies:
 *              rs_w    MQTT 3.1.1, clean session 0: SUBSCRIBE w/# QoS 1,
 *                      then DISCONNECT. The witness of the wills.
 *              rs_r    MQTT 5, Session Expiry 4: CONNECT, DISCONNECT, and
 *                      a new connection that resumes the session.
 *              rs_a    MQTT 5, Session Expiry 4, no will.
 *              rs_b    MQTT 5, Session Expiry 60, a will to w/b (QoS 1).
 *              rs_c    MQTT 5, Session Expiry 60, a will to w/c (QoS 1)
 *                      with Will Delay 1.
 *              rs_d    MQTT 3.1.1, clean session 1, a will to w/d (QoS 1).
 *          rs_r, rs_a, rs_b, rs_c and rs_d stay connected. 5 s after the
 *          DISCONNECT of rs_r (more than the Session Expiry of rs_r and
 *          rs_a) the process kills itself.
 *
 *          Run 2, the broker that starts on that store:
 *              1. At once: the session of rs_d (it ended with its
 *                 connection) is not there; those of rs_r, rs_a, rs_b and
 *                 rs_c are. rs_w connects, session present 1, and gets
 *                 from its queue the wills w/b and w/d, published at the
 *                 start. Not w/c: its delay counts from the start. rs_t
 *                 connects: MQTT 5, Session Expiry 1.
 *              2. 2 s later: rs_r and rs_a are still there (their Session
 *                 Expiry counts from the start).
 *              3. In 5 s: rs_w has got w/c, once.
 *              4. In 8 s: the sessions of rs_r and rs_a have expired;
 *                 those of rs_b, rs_c and rs_w stay. Each will came once.
 *              5. A second connection of rs_t, with the first still open
 *                 and older than its Session Expiry: a take-over that
 *                 resumes the session (session present 1).
 *
 *          Up to 7.33.0 the record of a connected session kept the time
 *          of its previous close (rs_r) or of its creation (the others),
 *          and the Session Expiry was counted from it: rs_r and rs_a
 *          expired at the first tick of the second run, the will of rs_b
 *          was not published, the session of rs_d stayed in the store
 *          with its will, and the take-over of rs_t found its session
 *          expired (session present 0).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <yunetas.h>
#include "c_broker_restart.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BROKER_PORT         18151
#define TREEDB_SERVICE      "treedb_mqtt_broker"

#define STEP_MSEC           5000        // a step that takes longer failed
#define RX_MAX              (16*1024)

#define DIE_AFTER_MSEC      5000        // run 1: from the DISCONNECT of rs_r to the SIGKILL
#define STILL_THERE_MSEC    2000        // run 2: rs_r and rs_a have not expired yet
#define DELAYED_WILL_MSEC   5000        // run 2: w/c has come by then
#define EXPIRED_MSEC        8000        // run 2: rs_r and rs_a have expired by then

enum {
    CL_W = 0,
    CL_R,
    CL_A,
    CL_B,
    CL_C,
    CL_D,
    CL_T,
    CL_T2,      // a second connection of rs_t
    N_CLIENTS
};
PRIVATE const char *client_ids[N_CLIENTS] = {
    "rs_w", "rs_r", "rs_a", "rs_b", "rs_c", "rs_d", "rs_t", "rs_t"
};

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
    int connack_sp;         // session present of the last CONNACK
    int suback;
    int will_b;             // PUBLISH of w/b, w/c, w/d got
    int will_c;
    int will_d;
    int other;              // any other PUBLISH
} client_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void close_clients(hgobj gobj);

/***************************************************************************
 *              Data
 ***************************************************************************/
int broker_restart_phase = 0;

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
    int step;
    uint64_t t_step;        // the deadline of the step
    uint64_t t_settle;
    uint64_t t_wait;        // a step that waits for a time
    BOOL failed;
    BOOL done;
    client_t cl[N_CLIENTS];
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
        priv->cl[i].fd = -1;
    }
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

    if(!priv->done && !priv->failed) {
        /*
         *  The yuno goes (its auto-kill) and the test has not ended:
         *  nothing was checked
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: stopped before its end",
            "phase",        "%d", broker_restart_phase,
            "step",         "%d", priv->step,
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
        "phase",        "%d", broker_restart_phase,
        "step",         "%d", priv->step,
        "w_connack",    "%d", priv->cl[CL_W].connack,
        "w_suback",     "%d", priv->cl[CL_W].suback,
        "will_b",       "%d", priv->cl[CL_W].will_b,
        "will_c",       "%d", priv->cl[CL_W].will_c,
        "will_d",       "%d", priv->cl[CL_W].will_d,
        NULL
    );
    clear_timeout(priv->timer);
    set_yuno_must_die();
}

/***************************************************************************
 *  A check of a step: an ERROR (the test fails) when it does not hold,
 *  and the test goes on, so one run shows every check that fails
 ***************************************************************************/
PRIVATE void check(hgobj gobj, BOOL ok, const char *what, json_int_t got, json_int_t expected)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", what,
            "step",         "%d", priv->step,
            "got",          "%ld", (long)got,
            "expected",     "%ld", (long)expected,
            NULL
        );
    }
}

/***************************************************************************
 *  The store holds the session of a client
 ***************************************************************************/
PRIVATE BOOL session_exists(hgobj gobj, const char *client_id)
{
    BOOL found = FALSE;
    json_t *sessions = gobj_list_nodes(
        gobj_find_service(TREEDB_SERVICE, TRUE),
        "sessions",
        NULL,
        NULL,
        gobj
    );
    size_t idx; json_t *session;
    json_array_foreach(sessions, idx, session) {
        const char *id = json_string_value(json_object_get(session, "id"));
        if(id && strcmp(id, client_id) == 0) {
            found = TRUE;
            break;
        }
    }
    JSON_DECREF(sessions)
    return found;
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
 *  Connect a raw client and send its CONNECT: clean session / Clean Start,
 *  MQTT 5 Session Expiry Interval (-1 none), a will of QoS 1 (NULL none)
 *  and its MQTT 5 Will Delay Interval (0 none)
 ***************************************************************************/
PRIVATE void client_connect(
    hgobj gobj,
    int idx,
    int version,
    BOOL clean,
    int expiry,
    const char *will_topic,
    int will_delay
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    client_t *cl = &priv->cl[idx];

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

    uint8_t body[192];
    size_t n = 0;
    n += put_string(body + n, "MQTT");
    body[n++] = (uint8_t)version;
    uint8_t flags = clean? 0x02 : 0x00;             // clean session / clean start
    if(will_topic) {
        flags |= 0x04 | 0x08;                       // will, of QoS 1
    }
    body[n++] = flags;
    body[n++] = 0x00; body[n++] = 60;               // keep alive
    if(version == 5) {
        if(expiry >= 0) {
            body[n++] = 5;                          // properties
            body[n++] = 0x11;                       // Session Expiry Interval
            body[n++] = (uint8_t)(expiry >> 24); body[n++] = (uint8_t)(expiry >> 16);
            body[n++] = (uint8_t)(expiry >> 8);  body[n++] = (uint8_t)(expiry & 0xFF);
        } else {
            body[n++] = 0;
        }
    }
    n += put_string(body + n, client_ids[idx]);
    if(will_topic) {
        if(version == 5) {
            if(will_delay > 0) {
                body[n++] = 5;                      // will properties
                body[n++] = 0x18;                   // Will Delay Interval
                body[n++] = (uint8_t)(will_delay >> 24); body[n++] = (uint8_t)(will_delay >> 16);
                body[n++] = (uint8_t)(will_delay >> 8);  body[n++] = (uint8_t)(will_delay & 0xFF);
            } else {
                body[n++] = 0;
            }
        }
        n += put_string(body + n, will_topic);
        n += put_string(body + n, "gone");          // the will payload
    }
    send_packet(gobj, cl, 0x10, body, n);
}

/***************************************************************************
 *  SUBSCRIBE of a filter (MQTT 3.1.1)
 ***************************************************************************/
PRIVATE void client_subscribe(hgobj gobj, client_t *cl, uint16_t mid, const char *filter, int qos)
{
    uint8_t body[128];
    size_t n = 0;
    body[n++] = (uint8_t)(mid >> 8); body[n++] = (uint8_t)(mid & 0xFF);
    n += put_string(body + n, filter);
    body[n++] = (uint8_t)qos;
    send_packet(gobj, cl, 0x82, body, n);
}

/***************************************************************************
 *  DISCONNECT, and close
 ***************************************************************************/
PRIVATE void client_disconnect(hgobj gobj, client_t *cl)
{
    if(cl->version == 5) {
        uint8_t body[2] = {0x00, 0x00};             // Normal disconnection, no properties
        send_packet(gobj, cl, 0xE0, body, sizeof(body));
    } else {
        send_packet(gobj, cl, 0xE0, NULL, 0);
    }
    close(cl->fd);
    cl->fd = -1;
}

/***************************************************************************
 *  A PUBLISH a client got (MQTT 3.1.1): count it by its topic, and
 *  acknowledge it
 ***************************************************************************/
PRIVATE void on_publish(hgobj gobj, client_t *cl, uint8_t first, const uint8_t *body, size_t len)
{
    if(len < 2) {
        cl->other++;
        return;
    }
    size_t tlen = ((size_t)body[0] << 8) | body[1];
    if(2 + tlen > len) {
        cl->other++;
        return;
    }
    const char *topic = (const char *)body + 2;
    if(tlen == 3 && memcmp(topic, "w/b", 3) == 0) {
        cl->will_b++;
    } else if(tlen == 3 && memcmp(topic, "w/c", 3) == 0) {
        cl->will_c++;
    } else if(tlen == 3 && memcmp(topic, "w/d", 3) == 0) {
        cl->will_d++;
    } else {
        cl->other++;
    }
    int qos = (first >> 1) & 0x03;
    if(qos == 1 && 2 + tlen + 2 <= len) {
        send_packet(gobj, cl, 0x40, body + 2 + tlen, 2);    // PUBACK
    }
}

/***************************************************************************
 *  Read what a client has, and count its packets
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
                cl->connack_sp = (remaining >= 1)? (body[0] & 0x01) : -1;
                break;
            case 3:
                on_publish(gobj, cl, cl->rx[p], body, remaining);
                break;
            case 9:
                cl->suback++;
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

    for(int i=0; i<N_CLIENTS; i++) {
        if(priv->cl[i].fd >= 0) {
            close(priv->cl[i].fd);
            priv->cl[i].fd = -1;
        }
    }
}

/***************************************************************************
 *  The next step, with its deadline
 ***************************************************************************/
PRIVATE void next_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step++;
    priv->t_step = start_msectimer(STEP_MSEC);
}

/***************************************************************************
 *  Run 1: connect the clients, and die with them connected
 ***************************************************************************/
PRIVATE void run_step_dying(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    client_t *w = &priv->cl[CL_W], *r = &priv->cl[CL_R];

    switch(priv->step) {
        case 0:
            client_connect(gobj, CL_W, 4, FALSE, -1, NULL, 0);
            client_connect(gobj, CL_R, 5, TRUE, 4, NULL, 0);
            next_step(gobj);
            break;
        case 1:
            if(w->connack == 1 && r->connack == 1) {
                client_subscribe(gobj, w, 1, "w/#", 1);
                client_disconnect(gobj, r);
                priv->t_wait = start_msectimer(DIE_AFTER_MSEC);
                next_step(gobj);
            }
            break;
        case 2:
            if(w->suback == 1) {
                client_disconnect(gobj, w);
                priv->t_settle = start_msectimer(500);  // the broker closes both
                next_step(gobj);
            }
            break;
        case 3:
            if(!test_msectimer(priv->t_settle)) {
                break;
            }
            client_connect(gobj, CL_R, 5, FALSE, 4, NULL, 0);
            client_connect(gobj, CL_A, 5, TRUE, 4, NULL, 0);
            client_connect(gobj, CL_B, 5, TRUE, 60, "w/b", 0);
            client_connect(gobj, CL_C, 5, TRUE, 60, "w/c", 1);
            client_connect(gobj, CL_D, 4, TRUE, -1, "w/d", 0);
            next_step(gobj);
            break;
        case 4:
            if(r->connack == 1 && priv->cl[CL_A].connack == 1 && priv->cl[CL_B].connack == 1 &&
                    priv->cl[CL_C].connack == 1 && priv->cl[CL_D].connack == 1) {
                check(gobj, r->connack_sp == 1,
                    "TEST: rs_r did not resume its session", r->connack_sp, 1
                );
                if(r->connack_sp != 1) {
                    case_failed(gobj, "TEST: the first run cannot prepare the store");
                    break;
                }
                priv->step++;
                priv->t_step = start_msectimer(DIE_AFTER_MSEC + STEP_MSEC);
            }
            break;
        case 5:
            if(test_msectimer(priv->t_wait)) {
                /*
                 *  The broker dies with five clients connected: no close
                 *  of a connection, no stop of the yuno
                 */
                kill(getpid(), SIGKILL);
            }
            break;
        default:
            break;
    }
}

/***************************************************************************
 *  Run 2: what the broker does with the sessions the first run left
 ***************************************************************************/
PRIVATE void run_step_restarted(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    client_t *w = &priv->cl[CL_W];

    switch(priv->step) {
        case 0:
            check(gobj, !session_exists(gobj, client_ids[CL_D]),
                "TEST: the session of rs_d, which ended with its connection, is in the store", 1, 0
            );
            check(gobj, session_exists(gobj, client_ids[CL_R]),
                "TEST: the session of rs_r is not in the store at the start", 0, 1
            );
            check(gobj, session_exists(gobj, client_ids[CL_A]),
                "TEST: the session of rs_a is not in the store at the start", 0, 1
            );
            check(gobj, session_exists(gobj, client_ids[CL_B]),
                "TEST: the session of rs_b is not in the store at the start", 0, 1
            );
            check(gobj, session_exists(gobj, client_ids[CL_C]),
                "TEST: the session of rs_c is not in the store at the start", 0, 1
            );
            client_connect(gobj, CL_W, 4, FALSE, -1, NULL, 0);
            client_connect(gobj, CL_T, 5, TRUE, 1, NULL, 0);
            priv->t_wait = start_msectimer(STILL_THERE_MSEC);
            next_step(gobj);
            break;
        case 1:
            if(w->connack == 1 && w->will_b >= 1 && w->will_d >= 1 && priv->cl[CL_T].connack == 1) {
                check(gobj, w->connack_sp == 1,
                    "TEST: rs_w did not resume its session", w->connack_sp, 1
                );
                check(gobj, w->will_c == 0,
                    "TEST: the delayed will of rs_c was published at the start", w->will_c, 0
                );
                next_step(gobj);
            }
            break;
        case 2:
            if(test_msectimer(priv->t_wait)) {
                check(gobj, session_exists(gobj, client_ids[CL_R]),
                    "TEST: the session of rs_r expired before its Session Expiry, counted from the start", 0, 1
                );
                check(gobj, session_exists(gobj, client_ids[CL_A]),
                    "TEST: the session of rs_a expired before its Session Expiry, counted from the start", 0, 1
                );
                priv->step++;
                priv->t_step = start_msectimer(DELAYED_WILL_MSEC);
            }
            break;
        case 3:
            if(w->will_c >= 1) {
                priv->step++;
                priv->t_step = start_msectimer(EXPIRED_MSEC);
            }
            break;
        case 4:
            if(!session_exists(gobj, client_ids[CL_R]) && !session_exists(gobj, client_ids[CL_A])) {
                check(gobj, session_exists(gobj, client_ids[CL_B]),
                    "TEST: the session of rs_b is not in the store at the end", 0, 1
                );
                check(gobj, session_exists(gobj, client_ids[CL_C]),
                    "TEST: the session of rs_c is not in the store at the end", 0, 1
                );
                check(gobj, session_exists(gobj, client_ids[CL_W]),
                    "TEST: the session of rs_w is not in the store at the end", 0, 1
                );
                check(gobj, w->will_b == 1, "TEST: the will of rs_b did not come once", w->will_b, 1);
                check(gobj, w->will_c == 1, "TEST: the will of rs_c did not come once", w->will_c, 1);
                check(gobj, w->will_d == 1, "TEST: the will of rs_d did not come once", w->will_d, 1);
                check(gobj, w->other == 0, "TEST: rs_w got another PUBLISH", w->other, 0);
                client_connect(gobj, CL_T2, 5, FALSE, 1, NULL, 0);
                next_step(gobj);
            }
            break;
        case 5:
            if(priv->cl[CL_T2].connack == 1) {
                check(gobj, priv->cl[CL_T2].connack_sp == 1,
                    "TEST: the take-over of rs_t, connected for longer than its Session Expiry, did not resume its session",
                    priv->cl[CL_T2].connack_sp, 1
                );
                priv->step = 99;
            }
            break;
        default:
            break;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Every 20 ms: read the clients, and run the step
 ***************************************************************************/
PRIVATE int ac_timeout_periodic(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->failed || priv->done) {
        KW_DECREF(kw)
        return 0;
    }

    for(int i=0; i<N_CLIENTS; i++) {
        client_read(gobj, &priv->cl[i]);
    }

    if(priv->step == 99) {
        priv->done = TRUE;
        clear_timeout(priv->timer);
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: broker restart done",
            NULL
        );
        set_yuno_must_die();
    } else if(test_msectimer(priv->t_step)) {
        case_failed(gobj, "TEST: a step did not end");
    } else if(priv->step > 0 || test_msectimer(priv->t_settle)) {
        // the first step waits for the broker to listen
        if(broker_restart_phase == 1) {
            run_step_dying(gobj);
        } else {
            run_step_restarted(gobj);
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
GOBJ_DEFINE_GCLASS(C_BROKER_RESTART);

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
PUBLIC int register_c_broker_restart(void)
{
    return create_gclass(C_BROKER_RESTART);
}
