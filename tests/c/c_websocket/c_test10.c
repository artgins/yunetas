/***********************************************************************
 *          C_TEST10.C
 *
 *          What a C_WEBSOCKET server sends last arrives before the close.
 *
 *          The peers are raw sockets of the test, one after another. Each
 *          one must get all the server sent, and then the end of the
 *          connection: a reset (ECONNRESET) can take the last bytes away
 *          before the peer reads them.
 *
 *              REFUSED     an upgrade of version 7: its answer is a 426
 *              BAD_FRAME   a continuation with no message begun: the Close
 *                          frame, 1002
 *              PEER_CLOSE  a Close frame of the peer, 1000: its echo
 *              BIG_BAD     a message, answered with 2 MB, and in the same
 *                          write the bad frame: the 2 MB, then the Close
 *              HOST        a message. The host answers it with 2 MB and at
 *                          once drops the channel, by the gate, with
 *                          "after_tx": the peer, which reads 64 KB every
 *                          20 ms, gets the 2 MB. A message after the drop
 *                          is not sent, and the host is told -1
 *              LIMIT       the same with a `max_tx_bytes` of 2 MB in the
 *                          transport: the frame has 10 bytes more, but it
 *                          is one message with nothing before it, and goes
 *              OVER        the same limit, and a second message, that
 *                          passes it: the host is told -1, and the
 *                          connection is dropped
 *              OVER_TWO    the same with a second message of 70000 bytes,
 *                          a frame that goes in two writes
 *              LATE        BIG_BAD, and in the next turn, the connection
 *                          closing, the host sends two messages, refused
 *                          with ONE warning, and a drop with "after_tx",
 *                          that changes nothing
 *              LATE_DROP   BIG_BAD, and in the next turn a plain drop of
 *                          the host: it ends the connection at once
 *
 *          Up to 7.39.0 the server closed at once, and what was still to be
 *          sent was lost: the two peers of the 2 MB got the head of the frame
 *          (red). The small answers arrived also then, on a loopback.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "c_test10.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SERVER_PORT     7905
#define WATCHDOG_MS     5000                                // of each peer
#define READ_EVERY_MS   20
#define BIG_MESSAGE     (2*1024*1024)
#define RFC_KEY         "dGhlIHNhbXBsZSBub25jZQ=="          // RFC 6455 1.3
#define UPGRADE(version) \
    "GET / HTTP/1.1\r\n" \
    "Host: 127.0.0.1\r\n" \
    "Upgrade: websocket\r\n" \
    "Connection: Upgrade\r\n" \
    "Sec-WebSocket-Key: " RFC_KEY "\r\n" \
    "Sec-WebSocket-Version: " version "\r\n" \
    "\r\n"

enum {
    REFUSED,
    BAD_FRAME,
    PEER_CLOSE,
    BIG_BAD,
    HOST,
    LIMIT,
    OVER,
    OVER_TWO,
    LATE,
    LATE_DROP,
    N_CASES
};

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    const char *name;
    const char *upgrade;
    const char *frame;          // sent after the 101, masked with a key of zeros
    size_t frame_len;
    const char *last;           // what the server sends last
    size_t last_len;
    size_t big_len;             // or what comes behind the 101, when it is the big message
} case_t;

PRIVATE const case_t cases[N_CASES] = {
    {"refused",     UPGRADE("7"),   NULL, 0,                            "HTTP/1.1 4", 10, 0},
    {"bad_frame",   UPGRADE("13"),  "\x80\x81" "\0\0\0\0" "b", 7,       "\x88\x02\x03\xEA", 4, 0},
    {"peer_close",  UPGRADE("13"),  "\x88\x82" "\0\0\0\0" "\x03\xE8", 8, "\x88\x02\x03\xE8", 4, 0},
    {"big_bad",     UPGRADE("13"),  "\x81\x83" "\0\0\0\0" "big" "\x80\x81" "\0\0\0\0" "b", 16,
                                                                        NULL, 0, 10 + BIG_MESSAGE + 4},
    {"host",        UPGRADE("13"),  "\x81\x83" "\0\0\0\0" "big", 9,     NULL, 0, 10 + BIG_MESSAGE},
    {"limit",       UPGRADE("13"),  "\x81\x83" "\0\0\0\0" "big", 9,     NULL, 0, 10 + BIG_MESSAGE},
    {"over",        UPGRADE("13"),  "\x81\x83" "\0\0\0\0" "big", 9,     NULL, 0, 0},
    {"over_two",    UPGRADE("13"),  "\x81\x83" "\0\0\0\0" "big", 9,     NULL, 0, 0},
    {"late",        UPGRADE("13"),  "\x81\x83" "\0\0\0\0" "big" "\x80\x81" "\0\0\0\0" "b", 16,
                                                                        NULL, 0, 10 + BIG_MESSAGE + 4},
    {"late_drop",   UPGRADE("13"),  "\x81\x83" "\0\0\0\0" "big" "\x80\x81" "\0\0\0\0" "b", 16,
                                                                        NULL, 0, 0},
};

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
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
    hgobj gobj_input_side;
    hgobj channel;              // of the case that is on
    int i;                      // the case that is on
    int fd;                     // its peer
    BOOL upgraded;
    size_t after_the_head;      // bytes that came behind the answer to the upgrade
    size_t len;
    char got[4096];             // the first bytes it got
    uint64_t watchdog;
    int opens;
    int closes;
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

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
    priv->fd = -1;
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

    priv->gobj_input_side = gobj_find_service("__input_side__", TRUE);
    gobj_subscribe_event(priv->gobj_input_side, NULL, 0, gobj);
    gobj_start_tree(priv->gobj_input_side);

    set_timeout0(priv->timer, 100);     // then the first peer connects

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
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_fail(hgobj gobj, const char *what, json_int_t value, json_int_t expected)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", what,
        "case",         "%s", priv->i < N_CASES? cases[priv->i].name : "",
        "value",        "%ld", (long)value,
        "expected",     "%ld", (long)expected,
        NULL
    );
}

/***************************************************************************
 *  The host drops the channel, by the gate
 ***************************************************************************/
PRIVATE void drop_the_channel(hgobj gobj, BOOL after_tx)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_send_event(priv->gobj_input_side, EV_DROP,
        json_pack("{s:b, s:{s:I}}",
            "after_tx", after_tx,
            "__temp__",
                "channel_gobj", (json_int_t)(uintptr_t)priv->channel
        ),
        gobj
    );
}

/***************************************************************************
 *  The peer of a case connects and sends its upgrade
 ***************************************************************************/
PRIVATE void start_the_case(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(SERVER_PORT);

    const char *upgrade = cases[priv->i].upgrade;
    priv->fd = socket(AF_INET, SOCK_STREAM, 0);
    if(priv->fd < 0 || connect(priv->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
            send(priv->fd, upgrade, strlen(upgrade), MSG_NOSIGNAL) != (ssize_t)strlen(upgrade)) {
        test_fail(gobj, "TEST: the peer cannot connect", errno, 0);
    }
    priv->upgraded = FALSE;
    priv->after_the_head = 0;
    priv->len = 0;
    priv->watchdog = start_msectimer(WATCHDOG_MS);
}

/***************************************************************************
 *  The cases of a drop that does not wait for what is held
 ***************************************************************************/
PRIVATE BOOL is_cut(int i)
{
    return (i == LATE_DROP || i == OVER || i == OVER_TWO)? TRUE : FALSE;
}

/***************************************************************************
 *  The peer got the end of its connection: did it get all before it?
 ***************************************************************************/
PRIVATE void check_the_case(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const case_t *c = &cases[priv->i];

    if(c->last) {
        const char *p = priv->got + (priv->i == REFUSED? 0 : priv->len - priv->after_the_head);
        size_t len = priv->i == REFUSED? priv->len : priv->after_the_head;
        if(len < c->last_len || memcmp(p, c->last, c->last_len) != 0) {
            test_fail(gobj, "TEST: the last bytes of the server are not the ones due",
                (json_int_t)len, (json_int_t)c->last_len
            );
        }
    } else if(is_cut(priv->i)) {
        if(priv->after_the_head >= BIG_MESSAGE) {
            test_fail(gobj, "TEST: the drop waited for what was held",
                (json_int_t)priv->after_the_head, BIG_MESSAGE
            );
        }
    } else if(priv->after_the_head != c->big_len) {     // 10: the head of a frame of 64 bits of length
        test_fail(gobj, "TEST: the peer did not get the message before the drop",
            (json_int_t)priv->after_the_head, (json_int_t)c->big_len
        );
    }
}

/***************************************************************************
 *  The peer reads, 64 KB at most. Return TRUE when its connection ended
 ***************************************************************************/
PRIVATE BOOL peer_reads(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    static char data[64*1024];
    ssize_t n = recv(priv->fd, data, sizeof(data), MSG_DONTWAIT);
    if(n < 0) {
        if(errno == EAGAIN || errno == EWOULDBLOCK) {
            return FALSE;
        }
        if(!is_cut(priv->i)) {
            test_fail(gobj, "TEST: the peer got a reset, not the end", errno, 0);
        }
        return TRUE;
    }
    if(n == 0) {
        return TRUE;
    }

    if(priv->upgraded) {
        priv->after_the_head += (size_t)n;
    }
    size_t room = sizeof(priv->got) - priv->len;
    size_t to_copy = MIN(room, (size_t)n);
    memcpy(priv->got + priv->len, data, to_copy);
    priv->len += to_copy;

    if(!priv->upgraded && priv->i != REFUSED && memmem(priv->got, priv->len, "\r\n\r\n", 4)) {
        priv->upgraded = TRUE;
        if(memcmp(priv->got, "HTTP/1.1 101", 12) != 0) {
            test_fail(gobj, "TEST: the upgrade was not answered a 101", 0, 101);
        }
        const case_t *c = &cases[priv->i];
        if(send(priv->fd, c->frame, c->frame_len, MSG_NOSIGNAL) != (ssize_t)c->frame_len) {
            test_fail(gobj, "TEST: the peer cannot send", errno, 0);
        }
    }
    return FALSE;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The peers, one after another
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->i == N_CASES) {
        if(priv->opens != N_CASES-1 || priv->closes != N_CASES-1) {     // all but REFUSED
            test_fail(gobj, "TEST: the host did not see its sessions", priv->opens, priv->closes);
        }
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: the closes were checked",
            NULL
        );
        set_yuno_must_die();
        KW_DECREF(kw)
        return 0;
    }

    int next = READ_EVERY_MS;
    if(priv->fd < 0) {
        start_the_case(gobj);
    } else {
        BOOL ended = peer_reads(gobj);
        if(ended) {
            check_the_case(gobj);
        } else if(test_msectimer(priv->watchdog)) {
            test_fail(gobj, "TEST: the server did not close", (json_int_t)priv->len, 0);
            ended = TRUE;
        }
        if(ended) {
            close(priv->fd);
            priv->fd = -1;
            priv->i++;
            next = 200;     // the server sees it
        }
    }
    set_timeout0(priv->timer, next);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->opens++;

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The host: a big answer, and at once the drop, asked to the gate. In
 *  BIG_BAD it is the server who closes, at the frame that follows
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t channel = kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    gbuffer_t *gbuf = gbuffer_create(BIG_MESSAGE, BIG_MESSAGE);
    if(priv->i < BIG_BAD || !channel || !gbuf) {
        test_fail(gobj, "TEST: a message out of its case", 0, 0);
        GBUFFER_DECREF(gbuf)
        KW_DECREF(kw)
        return 0;
    }
    memset(gbuffer_cur_rd_pointer(gbuf), 'x', BIG_MESSAGE);
    gbuffer_set_wr(gbuf, BIG_MESSAGE);
    priv->channel = (hgobj)(uintptr_t)channel;
    BOOL limit = priv->i == LIMIT || priv->i == OVER || priv->i == OVER_TWO;
    gobj_write_integer_attr(priv->channel, "max_tx_bytes", limit? BIG_MESSAGE : 0);
    gobj_send_event((hgobj)(uintptr_t)channel, EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf), gobj);
    if(priv->i == HOST || priv->i == LIMIT) {
        drop_the_channel(gobj, TRUE);
        if(priv->i == HOST) {
            gbuf = gbuffer_create(100, 100);
            memset(gbuffer_cur_rd_pointer(gbuf), 'y', 100);
            gbuffer_set_wr(gbuf, 100);
            int ret = gobj_send_event(priv->channel, EV_SEND_MESSAGE,
                json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf), gobj);
            if(ret >= 0) {
                test_fail(gobj, "TEST: a message after the drop of the host was taken", ret, -1);
            }
        }
    } else if(priv->i == OVER || priv->i == OVER_TWO) {
        size_t len = priv->i == OVER? 100 : 70000;
        gbuf = gbuffer_create(len, len);
        memset(gbuffer_cur_rd_pointer(gbuf), 'y', len);
        gbuffer_set_wr(gbuf, len);
        int ret = gobj_send_event(priv->channel, EV_SEND_MESSAGE,
            json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf), gobj);
        if(ret >= 0) {
            test_fail(gobj, "TEST: a message over the limit was taken", ret, -1);
        }
    } else if(priv->i == LATE || priv->i == LATE_DROP) {
        gobj_post_event(gobj, EV_LATE, json_object(), gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The turn after the server sent its Close frame, with the 2 MB going out
 ***************************************************************************/
PRIVATE int ac_late(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->i == LATE) {
        for(int i=0; i<2; i++) {
            gbuffer_t *gbuf = gbuffer_create(16, 16);
            gbuffer_append_string(gbuf, "late");
            int ret = gobj_send_event(priv->channel, EV_SEND_MESSAGE,
                json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf), gobj);
            if(ret >= 0) {
                test_fail(gobj, "TEST: a message to a connection that closes was taken", ret, -1);
            }
        }
    }
    drop_the_channel(gobj, priv->i == LATE);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->closes++;

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)

    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
    }

    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST10);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_LATE);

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
        {EV_ON_OPEN,                ac_on_open,                 0},
        {EV_ON_MESSAGE,             ac_on_message,              0},
        {EV_ON_CLOSE,               ac_on_close,                0},
        {EV_TIMEOUT,                ac_timeout,                 0},
        {EV_LATE,                   ac_late,                    0},
        {EV_STOPPED,                ac_stopped,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_ON_OPEN,                0},
        {EV_ON_MESSAGE,             0},
        {EV_ON_CLOSE,               0},
        {EV_TIMEOUT,                0},
        {EV_LATE,                   0},
        {EV_STOPPED,                0},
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
        0,  // lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // authz_table,
        0,  // command_table,
        s_user_trace_level,  // s_user_trace_level,
        0   // gcflag_t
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
PUBLIC int register_c_test10(void)
{
    return create_gclass(C_TEST10);
}
