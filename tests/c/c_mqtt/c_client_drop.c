/****************************************************************************
 *          C_CLIENT_DROP.C
 *
 *          Driver of the test of the close of a C client of C_PROT_MQTT2:
 *          the sender of a DISCONNECT closes the network connection
 *          [MQTT-3.14.4-2], so a client that is dropped (EV_DROP) sends
 *          its DISCONNECT and drops its transport as soon as it is
 *          written.
 *
 *          The client (a C_PROT_MQTT2 with iamServer false, MQTT 5, with a
 *          retained will) connects to the embedded broker, whose
 *          timeout_close is the default (3000 ms):
 *            1. Timer (500 ms): start the client.
 *            2. EV_ON_OPEN (its CONNACK): EV_DROP to the client.
 *            3. EV_ON_CLOSE must come in less than 1000 ms, and neither
 *               side says a WARNING.
 *            4. 300 ms later: the broker holds no retained message. The
 *               DISCONNECT reached it and it discarded the will: the
 *               close was not taken as a connection lost.
 *
 *          Up to 7.33.0 the client waited timeout_close for the broker to
 *          close, and the broker waited the same for the client: both
 *          closed 3 s later, with the WARNINGs "Client did not close after
 *          its DISCONNECT, closed by the server" (the broker) and "Timeout
 *          waiting mqtt disconnected" (the client).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include <c_mqtt_broker.h>
#include <c_prot_mqtt2.h>
#include "c_client_drop.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TREEDB_SERVICE  "treedb_mqtt_broker"
#define CLOSE_MSEC      1000    // the client must be disconnected in less: timeout_close is 3000
#define GUARD_MSEC      6000    // a step that does not come in this time fails the test; under the 15 s of the auto kill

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
    int phase;              // 0 not connected yet, 1 dropped, 2 closed, 3 done
    uint64_t t_drop;        // msectimer started at the EV_DROP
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

    if(priv->phase != 3) {
        /*
         *  The auto kill of the main, before the last check
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST: stopped before its end",
            "phase",        "%d", priv->phase,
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
 *  The timer: start the client; a close that did not come; the last check
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    switch(priv->phase) {
        case 0:
            gobj_start_tree(priv->gobj_output_side);
            set_timeout(priv->timer, GUARD_MSEC);
            break;

        case 1:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: the client dropped was not disconnected, or never connected",
                "guard_msec",   "%d", GUARD_MSEC,
                NULL
            );
            priv->phase = 3;
            set_yuno_must_die();
            break;

        case 2:
            {
                /*
                 *  A normal DISCONNECT discards the will: none retained
                 */
                json_t *retains = gobj_list_nodes(
                    gobj_find_service(TREEDB_SERVICE, TRUE),
                    "retained_msgs",
                    NULL,
                    NULL,
                    gobj
                );
                if(json_array_size(retains) != 0) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "TEST: the will of a client that sent DISCONNECT was published",
                        "retained",     "%d", (int)json_array_size(retains),
                        NULL
                    );
                }
                JSON_DECREF(retains)
                gobj_log_info(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INFO,
                    "msg",          "%s", "TEST: client drop done",
                    NULL
                );
                priv->phase = 3;
                set_yuno_must_die();
            }
            break;

        default:
            break;
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The CONNACK of the client: drop it
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_output_side && priv->phase == 0) {
        priv->phase = 1;
        priv->t_drop = start_msectimer(CLOSE_MSEC);
        set_timeout(priv->timer, GUARD_MSEC);
        gobj_send_event(priv->gobj_output_side, EV_DROP, json_object(), gobj);
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The client is disconnected: in time?
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_output_side && priv->phase == 1) {
        if(test_msectimer(priv->t_drop)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "TEST: the client dropped took too long to be disconnected",
                "limit_msec",   "%d", CLOSE_MSEC,
                NULL
            );
        }
        priv->phase = 2;
        gobj_stop_tree(priv->gobj_output_side);     // a C_TCP connects again by itself
        set_timeout(priv->timer, 300);
    }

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
GOBJ_DEFINE_GCLASS(C_CLIENT_DROP);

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
PUBLIC int register_c_client_drop(void)
{
    return create_gclass(C_CLIENT_DROP);
}
