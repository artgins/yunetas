/****************************************************************************
 *          C_FAKE_BOTTOM.C
 *
 *          What goes below a protocol gobj (C_WEBSOCKET, C_PROT_HTTP_SR...)
 *          or a gate (C_IEVENT_SRV, C_IEVENT_CLI) that a test drives by
 *          hand: it has no socket. What the gobj above writes (EV_TX_DATA,
 *          EV_SEND_MESSAGE) goes to the `sink` gobj as EV_RX_DATA, at once,
 *          inside the write. A drop (EV_DROP) does nothing: the test says
 *          when a connection ends.
 *
 *          The driver plays the peer, with this gobj as the src:
 *
 *              gobj_send_event(prot, EV_CONNECTED, 0, fake);
 *              gobj_send_event(prot, EV_RX_DATA, {"gbuffer": gbuf}, fake);
 *              gobj_send_event(prot, EV_DISCONNECTED, 0, fake);
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <yunetas.h>
#include "c_fake_bottom.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type----------name-----------flag------------default---------description---------*/
SDATA (DTP_STRING,    "peername",    SDF_RD,         "127.0.0.1:1", "Peer, as a C_TCP says it"),
SDATA (DTP_STRING,    "sockname",    SDF_RD,         "127.0.0.1:2", "Local, as a C_TCP says it"),
SDATA (DTP_BOOLEAN,   "connected",   0,              0,             "As a C_TCP says it. The driver writes it"),
SDATA (DTP_POINTER,   "sink",        0,              0,             "Who receives what the gobj above writes, as EV_RX_DATA"),
SDATA (DTP_POINTER,   "user_data",   0,              0,             "user data"),
SDATA (DTP_POINTER,   "subscriber",  0,              0,             "subscriber of output-events"),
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
    hgobj sink;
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

    priv->sink = gobj_read_pointer_attr(gobj, "sink");
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  What the gobj above writes goes to the sink
 ***************************************************************************/
PRIVATE int ac_write(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return gobj_send_event(priv->sink, EV_RX_DATA, kw, gobj);
}

/***************************************************************************
 *  The test says when the connection ends
 ***************************************************************************/
PRIVATE int ac_drop(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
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
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_FAKE_BOTTOM);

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
        {EV_TX_DATA,            ac_write,           0},
        {EV_SEND_MESSAGE,       ac_write,           0},
        {EV_DROP,               ac_drop,            0},
        {0, 0, 0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TX_DATA,            0},
        {EV_SEND_MESSAGE,       0},
        {EV_DROP,               0},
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
PUBLIC int register_c_fake_bottom(void)
{
    return create_gclass(C_FAKE_BOTTOM);
}
