/****************************************************************************
 *          C_CLIENT_LAST_BYTES.C
 *
 *          Driver of the test of the last bytes of a C client of
 *          C_PROT_MQTT2: what it sent before its close, and its DISCONNECT,
 *          must arrive to a server that reads slowly.
 *
 *          The server is a raw socket of this driver: it answers the CONNECT
 *          (MQTT 3.1.1) with a CONNACK, and reads 64 KB every 20 ms. At its
 *          EV_ON_OPEN the client publishes 2 MB in QoS 0 and is dropped at
 *          once (EV_DROP). The server must get the PUBLISH whole, the
 *          DISCONNECT (E0 00) as the last two bytes, and then the end of the
 *          connection.
 *
 *          Up to 7.39.0 the client dropped its transport when the DISCONNECT
 *          was written: the kernel still held it, the server got neither the
 *          rest of the PUBLISH nor the DISCONNECT, and a broker published the
 *          will of a client that had said goodbye (red: "TEST: the server did
 *          not get all").
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <yunetas.h>
#include <c_prot_mqtt2.h>
#include "c_client_last_bytes.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SERVER_PORT     18154
#define READ_EVERY_MS   20
#define GUARD_MSEC      8000        // under the 15 s of the auto kill
#define PAYLOAD_SIZE    (2*1024*1024)
#define TOPIC           "last/bytes"
#define PUBLISH_SIZE    (1 + 4 + 2 + sizeof(TOPIC) - 1 + PAYLOAD_SIZE)  // QoS 0: no packet id
#define DISCONNECT_SIZE 2

/***************************************************************************
 *              Structures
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
    hgobj gobj_output_side;
    uint64_t guard;
    int fd_listen;
    int fd;                     // the connection of the client
    size_t connect_size;        // the bytes of its CONNECT, 0 until it comes
    size_t received;            // all of them
    uint8_t last[DISCONNECT_SIZE];
    BOOL server_got_the_end;
    BOOL client_closed;
} PRIVATE_DATA;




                    /***************************
                     *      Framework Methods
                     ***************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
    priv->fd_listen = -1;
    priv->fd = -1;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->fd >= 0) {
        close(priv->fd);
        priv->fd = -1;
    }
    if(priv->fd_listen >= 0) {
        close(priv->fd_listen);
        priv->fd_listen = -1;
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

    gobj_stop(priv->timer);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(SERVER_PORT);
    int on = 1;

    priv->fd_listen = socket(AF_INET, SOCK_STREAM|SOCK_NONBLOCK, 0);
    if(priv->fd_listen < 0 ||
            setsockopt(priv->fd_listen, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) < 0 ||
            bind(priv->fd_listen, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
            listen(priv->fd_listen, 1) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the server cannot listen",
            "error",        "%s", strerror(errno),
            NULL
        );
        set_yuno_must_die();
        return -1;
    }

    priv->gobj_output_side = gobj_find_service("__output_side__", TRUE);
    gobj_subscribe_event(priv->gobj_output_side, NULL, 0, gobj);
    gobj_start_tree(priv->gobj_output_side);

    priv->guard = start_msectimer(GUARD_MSEC);
    set_timeout0(priv->timer, READ_EVERY_MS);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout0(priv->timer);
    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_fail(hgobj gobj, const char *what, json_int_t value, json_int_t expected)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", what,
        "value",        "%ld", (long)value,
        "expected",     "%ld", (long)expected,
        NULL
    );
}

/***************************************************************************
 *  The server reads, 64 KB at most, and answers the CONNECT
 ***************************************************************************/
PRIVATE void server_reads(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    static uint8_t data[64*1024];
    ssize_t n = recv(priv->fd, data, sizeof(data), MSG_DONTWAIT);
    if(n < 0) {
        if(errno != EAGAIN && errno != EWOULDBLOCK) {
            test_fail(gobj, "TEST: the server got a reset, not the end", errno, 0);
            priv->server_got_the_end = TRUE;
        }
        return;
    }
    if(n == 0) {
        priv->server_got_the_end = TRUE;
        close(priv->fd);        // as a server does after a DISCONNECT
        priv->fd = -1;
        return;
    }

    for(ssize_t i = MAX(0, n - DISCONNECT_SIZE); i < n; i++) {
        memmove(priv->last, priv->last + 1, DISCONNECT_SIZE - 1);
        priv->last[DISCONNECT_SIZE - 1] = data[i];
    }
    priv->received += (size_t)n;

    if(!priv->connect_size) {
        static const uint8_t connack[] = {0x20, 0x02, 0x00, 0x00};
        priv->connect_size = (size_t)n;     // a CONNECT of some bytes, alone until its answer
        if(send(priv->fd, connack, sizeof(connack), MSG_NOSIGNAL) != (ssize_t)sizeof(connack)) {
            test_fail(gobj, "TEST: the server cannot send its CONNACK", errno, 0);
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check_the_end(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t expected = priv->connect_size + PUBLISH_SIZE + DISCONNECT_SIZE;
    if(priv->received != expected) {
        test_fail(gobj, "TEST: the server did not get all", (json_int_t)priv->received, (json_int_t)expected);
    } else if(priv->last[0] != 0xE0 || priv->last[1] != 0x00) {
        test_fail(gobj, "TEST: the last packet is not a DISCONNECT", priv->last[0], 0xE0);
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The turn of the server
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->server_got_the_end) {
        // only the close of the client is left
    } else if(priv->fd < 0) {
        priv->fd = accept(priv->fd_listen, NULL, NULL);
    } else {
        server_reads(gobj);
    }
    if(priv->client_closed && gobj_is_running(priv->gobj_output_side)) {
        gobj_stop_tree(priv->gobj_output_side);     // a C_TCP connects again by itself
    }

    if(priv->server_got_the_end && priv->client_closed) {
        check_the_end(gobj);
        set_yuno_must_die();
    } else if(test_msectimer(priv->guard)) {
        test_fail(gobj, "TEST: the client did not close, or the server did not see it",
            (json_int_t)priv->received, priv->client_closed
        );
        set_yuno_must_die();
    } else {
        set_timeout0(priv->timer, READ_EVERY_MS);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The CONNACK of the client: a big message, and at once its drop
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = gbuffer_create(PAYLOAD_SIZE, PAYLOAD_SIZE);
    if(!gbuf) {
        // Error already logged
        KW_DECREF(kw)
        return -1;
    }
    memset(gbuffer_cur_rd_pointer(gbuf), 'x', PAYLOAD_SIZE);
    gbuffer_set_wr(gbuf, PAYLOAD_SIZE);

    json_t *kw_iev = iev_create(
        gobj,
        EV_MQTT_PUBLISH,
        json_pack("{s:s, s:i, s:I}",
            "topic", TOPIC,
            "qos", 0,
            "gbuffer", (json_int_t)(uintptr_t)gbuf
        )
    );
    gobj_send_event(priv->gobj_output_side, EV_SEND_IEV, kw_iev, gobj);
    gobj_send_event(priv->gobj_output_side, EV_DROP, json_object(), gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The client says that its message was sent
 ***************************************************************************/
PRIVATE int ac_published(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Its tree is stopped in the next turn of the timer, not in its own publish
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->client_closed = TRUE;

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Volatil child stopped: destroy it
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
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
GOBJ_DEFINE_GCLASS(C_CLIENT_LAST_BYTES);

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
        {EV_ON_OPEN,            ac_on_open,         0},
        {EV_ON_CLOSE,           ac_on_close,        0},
        {EV_MQTT_PUBLISH,       ac_published,       0},
        {EV_STOPPED,            ac_stopped,         0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_ON_OPEN,            0},
        {EV_ON_CLOSE,           0},
        {EV_MQTT_PUBLISH,       0},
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
PUBLIC int register_c_client_last_bytes(void)
{
    return create_gclass(C_CLIENT_LAST_BYTES);
}
