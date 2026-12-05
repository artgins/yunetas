/****************************************************************************
 *          C_TRUNCATED_UTF8.C
 *
 *          Regression test GClass: a string property that ends in a
 *          truncated UTF-8 sequence.
 *
 *          Up to 7.33.0 mqtt_validate_utf8() only saw a sequence short of
 *          exactly ONE byte. A 3-byte lead as the last byte of a string
 *          made it read the two continuation bytes past the string, in
 *          the bytes of the packet that follow (the sender chooses them),
 *          and accept it. jansson refused the string, the property was
 *          kept with no value, and the broker died (strlen of NULL in
 *          mqtt_write_string()) when it wrote the message to a v5
 *          subscriber.
 *
 *          Test sequence:
 *            1. Timer fires (500 ms) -> start MQTT client (output_side)
 *            2. EV_ON_OPEN (CONNACK)  -> subscribe to "test/topic"
 *            3. EV_MQTT_SUBSCRIBE (SUBACK) -> put on the wire, below the
 *               protocol, a RAW QoS 0 PUBLISH to "test/topic" with the
 *               property 03 00 01 E1 (a Content Type of one byte, a
 *               3-byte lead) and a payload that begins with 80 80
 *            4. The broker refuses the packet as malformed (see the
 *               expected logs in ac_suback) and no message comes back.
 *            5. Survival timer (700 ms) -> the broker lives: die, pass.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include <c_mqtt_broker.h>
#include <c_prot_mqtt2.h>
#include "c_truncated_utf8.h"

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
enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
    {"messages",    "Trace messages"},
    {0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    hgobj gobj_output_side;
    hgobj transport;
    BOOL done;              // the broker outlived the packet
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
         *  The auto kill of the main, before the survival timer: without
         *  this, a test that checked nothing would end with no error
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: stopped before its end",
            NULL
        );
    }
    gobj_stop(priv->timer);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->gobj_output_side = gobj_find_service("__output_side__", TRUE);
    gobj_subscribe_event(priv->gobj_output_side, NULL, 0, gobj);

    set_timeout(priv->timer, 500);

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
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Timer fired: start the MQTT client tree (initiate TCP connection)
 ***************************************************************************/
PRIVATE int ac_connect(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start_tree(priv->gobj_output_side);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  MQTT connected (CONNACK received): subscribe to "test/topic"
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The client's bottom transport (C_TCP), to write below the protocol
     */
    priv->transport = src;
    while(gobj_bottom_gobj(priv->transport)) {
        priv->transport = gobj_bottom_gobj(priv->transport);
    }

    json_t *kw_sub = json_pack("{s:[s], s:i, s:i}",
        "subs",     "test/topic",
        "qos",      0,
        "options",  0
    );
    json_t *kw_iev = iev_create(gobj, EV_MQTT_SUBSCRIBE, kw_sub);
    gobj_send_event(priv->gobj_output_side, EV_SEND_IEV, kw_iev, gobj);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  SUBACK received: a raw PUBLISH whose Content Type ends in a 3-byte lead
 ***************************************************************************/
PRIVATE int ac_suback(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    static const uint8_t publish[] = {
        0x30,                       // PUBLISH, QoS 0, no dup, no retain
        27,                         // remaining length: 12 + 1 + 4 + 10
        0x00, 0x0A, 't','e','s','t','/','t','o','p','i','c',
        0x04,                       // length of the properties
        0x03, 0x00, 0x01, 0xE1,     // Content Type: one byte, a 3-byte lead
        0x80, 0x80,                 // the payload: its continuation bytes
        'p','a','y','l','o','a','d','!'
    };

    /*
     *  Armed now: the session is up, so the only logs captured are the
     *  broker's refusal of this packet
     */
    set_expected_results(
        "test_mqtt_truncated_utf8",
        json_pack("[{s:s}]",
            "msg", "malformed utf8"
        ),
        NULL,           // no JSON comparison
        NULL,           // no ignore_keys
        TRUE            // verbose
    );

    gbuffer_t *gbuf = gbuffer_create(sizeof(publish), sizeof(publish));
    gbuffer_append(gbuf, (void *)publish, sizeof(publish));

    json_t *kw_tx = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf
    );
    gobj_send_event(priv->transport, EV_TX_DATA, kw_tx, gobj);

    /*
     *  If the broker lives, this timer fires and the test passes
     */
    set_timeout(priv->timer, 700);

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A message came back: the broker took the malformed packet
 ***************************************************************************/
PRIVATE int ac_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_APP,
        "msg",          "%s", "MQTT test FAILED: the broker delivered a malformed PUBLISH",
        NULL
    );

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Survival timer fired: the broker refused the packet and lives
 ***************************************************************************/
PRIVATE int ac_survived(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->done = TRUE;
    set_yuno_must_die();

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The broker dropped the connection after the malformed packet: expected
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  QoS 0 publish-sent confirmation: ignore silently
 ***************************************************************************/
PRIVATE int ac_publish_sent(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    JSON_DECREF(kw)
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

    JSON_DECREF(kw)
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
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TRUNCATED_UTF8);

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
    /*
     *  ST_IDLE: waiting for timer to fire (start MQTT connection)
     *           and then waiting for CONNACK (EV_ON_OPEN)
     */
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,            ac_connect,         0},             // start client
        {EV_ON_OPEN,            ac_on_open,         ST_CONNECTED},  // CONNACK → subscribe
        {EV_ON_CLOSE,           ac_on_close,        0},             // unexpected close
        {EV_STOPPED,            ac_stopped,         0},
        {0, 0, 0}
    };

    /*
     *  ST_CONNECTED: MQTT CONNACK received, do subscribe/publish/receive
     */
    ev_action_t st_connected[] = {
        {EV_MQTT_SUBSCRIBE,     ac_suback,          0},             // SUBACK -> inject
        {EV_MQTT_PUBLISH,       ac_publish_sent,    0},
        {EV_MQTT_MESSAGE,       ac_message,         0},             // must not come
        {EV_TIMEOUT,            ac_survived,        0},             // broker alive -> die
        {EV_ON_CLOSE,           ac_on_close,        0},             // broker dropped us
        {EV_STOPPED,            ac_stopped,         0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {ST_CONNECTED,          st_connected},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,            0},
        {EV_ON_OPEN,            0},
        {EV_ON_CLOSE,           0},
        {EV_MQTT_SUBSCRIBE,     0},
        {EV_MQTT_PUBLISH,       0},
        {EV_MQTT_MESSAGE,       0},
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
PUBLIC int register_c_truncated_utf8(void)
{
    return create_gclass(C_TRUNCATED_UTF8);
}
