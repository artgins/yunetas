/***********************************************************************
 *          C_TEST15.C
 *
 *          Test: a C_TCP with an rx_buffer_size above 32 KB, over TLS
 *
 *          mbedTLS takes the encrypted bytes through a buffer of 32 KB.
 *          Up to 7.33.0 what a read brought beyond the room of that buffer
 *          was dropped ("encrypted_buffer full, dropping data"), and the
 *          connection broke at the next record.
 *
 *          Tasks
 *          - Play pepon as server with echo
 *          - Open __out_side__
 *          - On open, pause the reading of the client's C_TCP (rx_paused)
 *            and send a message of 1 MB
 *          - 500 ms after, with the echo waiting in the socket, resume the
 *            reading: its next read brings more than 32 KB
 *          - On receiving the echo, verify that it is whole, and that one
 *            read brought more than 32 KB (with no such read the test
 *            proves nothing)
 *          - Shutdown
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include <c_pepon.h>
#include "c_test15.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define LARGE_MESSAGE_SIZE  (1024 * 1024)
#define TLS_ENGINE_BUFFER   (32 * 1024)     // what mbedTLS takes at once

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

    hgobj pepon;

    hgobj gobj_output_side;
    json_int_t txMsgs;
    json_int_t rxMsgs;

    char *pattern_buf;          // Sent pattern for verification

    hgobj gobj_tcp;             // the client's C_TCP
    BOOL sent;
    json_int_t reads;           // rxMsgs and rxBytes of gobj_tcp at the last look
    json_int_t bytes;
    json_int_t biggest_read;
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
    json_t *kw_pepon = json_pack("{s:b}",
        "do_echo", 1
    );
    priv->pepon = gobj_create_pure_child("server", C_PEPON, kw_pepon, gobj);

    /*
     *  Build a deterministic 1 MB pattern buffer for verification
     */
    priv->pattern_buf = GBMEM_MALLOC(LARGE_MESSAGE_SIZE);
    for(int i = 0; i < LARGE_MESSAGE_SIZE; i++) {
        priv->pattern_buf[i] = (char)(i % 251); // prime modulus avoids alignment artefacts
    }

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
    if(!gobj_is_running(priv->pepon)) {
        gobj_start(priv->pepon);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_stop(priv->timer);
    gobj_stop(priv->pepon);

    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_play(priv->pepon);
    set_timeout(priv->timer, 1000); // timeout to connecting

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    gobj_pause(priv->pepon);

    return 0;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    GBMEM_FREE(priv->pattern_buf);
}



                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The size of each read of the client: what rxBytes grew when rxMsgs
 *  grew by one
 ***************************************************************************/
PRIVATE void look_at_the_read(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t reads = gobj_read_integer_attr(priv->gobj_tcp, "rxMsgs");
    json_int_t bytes = gobj_read_integer_attr(priv->gobj_tcp, "rxBytes");
    if(reads == priv->reads + 1 && bytes - priv->bytes > priv->biggest_read) {
        priv->biggest_read = bytes - priv->bytes;
    }
    priv->reads = reads;
    priv->bytes = bytes;
}



                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Connected
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->gobj_tcp = gobj_bottom_gobj(          // the protocol's transport
        gobj_child_by_name(
            gobj_child_by_name(priv->gobj_output_side, "output"),
            "output"
        )
    );
    if(!priv->gobj_tcp || gobj_gclass_name(priv->gobj_tcp) != C_TCP) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the client has no C_TCP",
            NULL
        );
        set_yuno_must_die();
        JSON_DECREF(kw)
        return 0;
    }
    gobj_subscribe_event(priv->gobj_tcp, EV_RX_DATA, NULL, gobj);
    set_timeout(priv->timer, 100);  // to send the large message

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout_to_connect(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->gobj_output_side = gobj_find_service("__output_side__", TRUE);
    gobj_subscribe_event(priv->gobj_output_side, NULL, 0, gobj);
    gobj_start_tree(priv->gobj_output_side);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Send a 1 MB message with the reading paused, and resume it when the
 *  echo waits in the socket
 ***************************************************************************/
PRIVATE int ac_timeout_send_or_resume(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->sent) {
        gobj_write_bool_attr(priv->gobj_tcp, "rx_paused", FALSE);
        JSON_DECREF(kw)
        return 0;
    }
    priv->sent = TRUE;
    gobj_write_bool_attr(priv->gobj_tcp, "rx_paused", TRUE);
    set_timeout(priv->timer, 500);

    gbuffer_t *gbuf_to_send = gbuffer_create(LARGE_MESSAGE_SIZE, LARGE_MESSAGE_SIZE);
    gbuffer_append(gbuf_to_send, priv->pattern_buf, LARGE_MESSAGE_SIZE);

    priv->txMsgs++;

    json_t *kw_send = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf_to_send
    );
    gobj_send_event(priv->gobj_output_side, EV_SEND_MESSAGE, kw_send, gobj);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->rxMsgs == 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: the connection ended before its echo",
            "biggest_read", "%d", (int)priv->biggest_read,
            NULL
        );
        set_yuno_must_die();
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A part of the echo, in clear, from the client's C_TCP
 ***************************************************************************/
PRIVATE int ac_rx_data(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    look_at_the_read(gobj);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Receive the echoed message and verify integrity
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->rxMsgs++;
    look_at_the_read(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);

    size_t received_len = gbuffer_leftbytes(gbuf);
    char *p = gbuffer_cur_rd_pointer(gbuf);

    if(received_len != LARGE_MESSAGE_SIZE) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Large message size mismatch",
            "expected",     "%d", (int)LARGE_MESSAGE_SIZE,
            "received",     "%d", (int)received_len,
            NULL
        );
    } else if(memcmp(p, priv->pattern_buf, LARGE_MESSAGE_SIZE) != 0) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Large message content mismatch",
            NULL
        );
    } else if(priv->biggest_read <= TLS_ENGINE_BUFFER) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: no read above 32 KB, nothing was tested",
            "biggest_read", "%d", (int)priv->biggest_read,
            "reads",        "%d", (int)priv->reads,
            NULL
        );
    } else {
        gobj_log_warning(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Large message OK",
            "biggest_read", "%d", (int)priv->biggest_read,
            NULL
        );
    }

    set_yuno_must_die();

    KW_DECREF(kw)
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
GOBJ_DEFINE_GCLASS(C_TEST15);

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
    ev_action_t st_closed[] = {
        {EV_STOPPED,                ac_stopped,                 0},
        {EV_TIMEOUT,                ac_timeout_to_connect,      0},
        {EV_ON_OPEN,                ac_on_open,                 ST_OPENED},
        {0,0,0}
    };
    ev_action_t st_opened[] = {
        {EV_RX_DATA,                ac_rx_data,                 0},
        {EV_ON_MESSAGE,             ac_on_message,              0},
        {EV_ON_CLOSE,               ac_on_close,                ST_CLOSED},
        {EV_TIMEOUT,                ac_timeout_send_or_resume,  0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_CLOSED,                 st_closed},
        {ST_OPENED,                 st_opened},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_ON_OPEN,                0},
        {EV_ON_MESSAGE,             0},
        {EV_RX_DATA,                0},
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
PUBLIC int register_c_test15(void)
{
    return create_gclass(C_TEST15);
}
