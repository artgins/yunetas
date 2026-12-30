/***********************************************************************
 *          C_TEST9.C
 *
 *          A C_WEBSOCKET server reads a burst of small frames at a
 *          constant depth of the stack, and refuses a fragmented message
 *          bigger than a message can be.
 *
 *          The server has ONE channel. A raw client (C_PROT_RAW) upgrades
 *          and then, on the same connection:
 *
 *          1. It sends BURST_FRAMES text frames of one byte in ONE write.
 *             The server delivers them all, and every one at the same
 *             depth of the stack: the test compares the address of the
 *             frame of its action, over all the deliveries.
 *             Up to 7.33.0 each frame with payload cost two nested
 *             gobj_send_event(): the frames of one read (4 KB) were some
 *             hundreds of KB deep (red: "The depth of the stack grows
 *             with the frames of a read").
 *
 *          2. It sends "abc", "def" and "ghi" as one message of three
 *             frames. The server delivers "abcdefghi".
 *
 *          3. It sends a message in frames of BIG_FRAME bytes, each one
 *             under the max of a frame, the two of them over the max of a
 *             message (the max block of the yuno less one byte: 1 MB
 *             here, set in the main). The server closes at the second one
 *             with 1009 and ONE warning, and delivers nothing. Up to
 *             7.33.0 the second frame was appended as far as it fitted
 *             with three errors, and the final frame, sent here after a
 *             while only if the server did not close, delivered the
 *             message cut at the max (red: "A fragmented message bigger
 *             than the max was delivered").
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <limits.h>
#include <string.h>

#include "c_test9.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define WATCHDOG_MS     15000
#define FINAL_FRAME_MS  1500        // the wait before the final frame of the big message
#define BURST_FRAMES    3000
#define MAX_STACK_SPAN  (64*1024)   // the deliveries of a burst are no farther apart than this
#define BIG_FRAME       600000
#define CLOSE_1009      "\x88\x02\x03\xf1"

typedef enum {
    PHASE_UPGRADE = 0,
    PHASE_BURST,
    PHASE_FRAGMENTS,
    PHASE_TOO_BIG,
    PHASE_TOO_BIG_FINAL,    // the server did not close: the final frame was sent
} phase_t;
#define RFC_KEY         "dGhlIHNhbXBsZSBub25jZQ=="          // RFC 6455 1.3

/***************************************************************************
 *              Structures
 ***************************************************************************/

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
SDATA (DTP_INTEGER,     "timeout",          SDF_RD,             "1000",     "Timeout"),
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,          "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES  = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    json_int_t timeout;
    hgobj timer;

    hgobj gobj_input_side;
    hgobj gobj_output_side;
    hgobj channel;          // of the raw client
    phase_t phase;
    int delivered;          // messages of the burst the server delivered
    uintptr_t stack_min;    // where the stack was at those deliveries
    uintptr_t stack_max;
    BOOL closed_1009;       // the client got the Close 1009
    gbuffer_t *answer;      // what the client got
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
    priv->answer = gbuffer_create(4096, 64*1024);

    /*
     *  Do copy of heavy-used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(timeout,               gobj_read_integer_attr)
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

    set_timeout(priv->timer, 1000); // then the first client connects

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

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    GBUFFER_DECREF(priv->answer)
}



                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  A client connects: its C_TCP, which C_PROT_RAW leaves to its host
 ***************************************************************************/
PRIVATE void start_client(hgobj gobj, int n)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char name[NAME_MAX];
    snprintf(name, sizeof(name), "case-%d", n);
    hgobj channel = gobj_child_by_name(priv->gobj_output_side, name);
    hgobj prot = gobj_child_by_name(channel, name);
    gobj_start(gobj_child_by_name(prot, name));
}

/***************************************************************************
 *  A client sends these bytes
 ***************************************************************************/
PRIVATE void send_bytes(hgobj gobj, hgobj channel, const char *bytes, size_t len)
{
    gbuffer_t *gbuf = gbuffer_create(len, len);
    gbuffer_append(gbuf, (void *)bytes, len);
    gobj_send_event(
        channel,
        EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_fail(const char *what, long n)
{
    gobj_log_error(0, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", what,
        "n",            "%ld", n,
        NULL
    );
}

/***************************************************************************
 *  The client sends a frame of `len` bytes 'x', masked with a key of
 *  zeros: `opcode_fin` is its first byte (0x01 text not final, 0x00
 *  continuation not final, 0x80 continuation final)
 ***************************************************************************/
PRIVATE void send_frame(hgobj gobj, hgobj channel, uint8_t opcode_fin, size_t len)
{
    gbuffer_t *gbuf = gbuffer_create(len + 16, len + 16);
    uint8_t head[14];
    size_t head_len = 0;
    head[head_len++] = opcode_fin;
    if(len < 126) {
        head[head_len++] = 0x80 | (uint8_t)len;
    } else if(len <= 0xFFFF) {
        head[head_len++] = 0x80 | 126;
        head[head_len++] = (uint8_t)(len >> 8);
        head[head_len++] = (uint8_t)len;
    } else {
        head[head_len++] = 0x80 | 127;
        for(int shift = 56; shift >= 0; shift -= 8) {
            head[head_len++] = (uint8_t)((uint64_t)len >> shift);
        }
    }
    memset(head + head_len, 0, 4);  // the masking key
    head_len += 4;
    gbuffer_append(gbuf, head, head_len);
    if(len > 0) {
        memset(gbuffer_cur_wr_pointer(gbuf), 'x', len);
        gbuffer_set_wr(gbuf, head_len + len);
    }
    gobj_send_event(
        channel,
        EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf),
        gobj
    );
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  First timeout: the server listens, the client connects.
 *  In PHASE_TOO_BIG: the server did not close at the frame that passed the
 *  max, so the final frame of the message goes.
 *  Else: the watchdog.
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_output_side) {
        priv->gobj_output_side = gobj_find_service("__output_side__", TRUE);
        gobj_subscribe_event(priv->gobj_output_side, NULL, 0, gobj);
        gobj_start_tree(priv->gobj_output_side);
        start_client(gobj, 0);
        set_timeout(priv->timer, WATCHDOG_MS);
    } else if(priv->phase == PHASE_TOO_BIG) {
        priv->phase = PHASE_TOO_BIG_FINAL;
        send_frame(gobj, priv->channel, 0x80, 1);
        set_timeout(priv->timer, WATCHDOG_MS);
    } else {
        test_fail("The test did not end", priv->phase);
        set_yuno_must_die();
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The client connected: its upgrade
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_output_side) {
        priv->channel = (hgobj)(uintptr_t)kw_get_int(
            gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED
        );
        static const char upgrade[] =
            "GET / HTTP/1.1\r\n"
            "Host: 127.0.0.1:7956\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Key: " RFC_KEY "\r\n"
            "Sec-WebSocket-Version: 13\r\n"
            "\r\n";
        send_bytes(gobj, priv->channel, upgrade, sizeof(upgrade) - 1);
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  What the client gets: its 101, then the burst goes, in one write; at
 *  the end the Close 1009.
 ***************************************************************************/
PRIVATE void client_rx(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_append_gbuf(priv->answer, gbuf);
    char *p = gbuffer_cur_rd_pointer(priv->answer);
    size_t len = gbuffer_leftbytes(priv->answer);

    if(priv->phase == PHASE_UPGRADE) {
        if(!memmem(p, len, "\r\n\r\n", 4)) {
            return;
        }
        if(!memmem(p, len, "HTTP/1.1 101 Switching Protocols\r\n", 34)) {
            test_fail("The upgrade was not answered a 101", 0);
        }
        gbuffer_clear(priv->answer);
        priv->phase = PHASE_BURST;

        /*
         *  BURST_FRAMES text frames "a", masked with a key of zeros
         */
        static const char frame[] = "\x81\x81" "\0\0\0\0" "a";
        size_t frame_len = sizeof(frame) - 1;
        gbuffer_t *burst = gbuffer_create(BURST_FRAMES * frame_len, BURST_FRAMES * frame_len);
        for(int i = 0; i < BURST_FRAMES; i++) {
            gbuffer_append(burst, (void *)frame, frame_len);
        }
        gobj_send_event(
            priv->channel,
            EV_SEND_MESSAGE,
            json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)burst),
            gobj
        );
        return;
    }

    if(memmem(p, len, CLOSE_1009, sizeof(CLOSE_1009) - 1)) {
        priv->closed_1009 = TRUE;
    }
}

/***************************************************************************
 *  What the server delivers
 ***************************************************************************/
PRIVATE void server_rx(hgobj gobj, gbuffer_t *gbuf)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    /*
     *  Where the stack is now. Not the address of a local: with ASan a
     *  local can be in the heap
     */
    uintptr_t stack = (uintptr_t)__builtin_frame_address(0);

    size_t len = gbuffer_leftbytes(gbuf);
    char *p = gbuffer_cur_rd_pointer(gbuf);

    switch(priv->phase) {
    case PHASE_BURST:
        if(len != 1 || p[0] != 'a') {
            test_fail("A frame of the burst was not delivered as sent", (long)len);
        }
        if(priv->delivered == 0) {
            priv->stack_min = priv->stack_max = stack;
        }
        priv->stack_min = MIN(priv->stack_min, stack);
        priv->stack_max = MAX(priv->stack_max, stack);
        priv->delivered++;
        if(priv->delivered == BURST_FRAMES) {
            uintptr_t span = priv->stack_max - priv->stack_min;
            if(span > MAX_STACK_SPAN) {
                test_fail("The depth of the stack grows with the frames of a read", (long)span);
            }
            priv->phase = PHASE_FRAGMENTS;
            static const char frames[] =
                "\x01\x83" "\0\0\0\0" "abc"     // text, not final
                "\x00\x83" "\0\0\0\0" "def"     // continuation, not final
                "\x80\x83" "\0\0\0\0" "ghi";    // continuation, final
            send_bytes(gobj, priv->channel, frames, sizeof(frames) - 1);
        }
        break;

    case PHASE_FRAGMENTS:
        if(len != 9 || memcmp(p, "abcdefghi", 9) != 0) {
            test_fail("The message of three frames was not delivered whole", (long)len);
        }
        priv->phase = PHASE_TOO_BIG;
        send_frame(gobj, priv->channel, 0x01, BIG_FRAME);   // text, not final
        send_frame(gobj, priv->channel, 0x00, BIG_FRAME);   // continuation, not final
        set_timeout(priv->timer, FINAL_FRAME_MS);
        break;

    default:
        test_fail("A fragmented message bigger than the max was delivered", (long)len);
        clear_timeout(priv->timer);
        set_yuno_must_die();
        break;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    if(gbuf) {
        if(src == priv->gobj_output_side) {
            client_rx(gobj, gbuf);
        } else {
            server_rx(gobj, gbuf);
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The client is closed: by the 1009 of the message too big, the end
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_output_side) {
        if(priv->phase != PHASE_TOO_BIG) {
            test_fail("The client was closed out of its turn", priv->phase);
        } else if(!priv->closed_1009) {
            test_fail("The client was closed without the Close 1009", priv->phase);
        }
        clear_timeout(priv->timer);
        set_yuno_must_die();
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    JSON_DECREF(kw)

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
GOBJ_DEFINE_GCLASS(C_TEST9);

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
        {EV_ON_OPEN,                ac_on_open,                 0},
        {EV_ON_MESSAGE,             ac_on_message,              0},
        {EV_ON_CLOSE,               ac_on_close,                0},
        {EV_TIMEOUT,                ac_timeout,                 0},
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
PUBLIC int register_c_test9(void)
{
    return create_gclass(C_TEST9);
}
