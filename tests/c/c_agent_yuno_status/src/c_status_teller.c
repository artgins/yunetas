/***********************************************************************
 *          c_status_teller.c
 *          Status_teller GClass.
 *
 *          A yuno that says what it is told: busy, degraded, blocked (test of the agent)
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

#include "c_status_teller.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_tell_busy(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_tell_health(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_tell_alert(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_tell_min_sdk(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_end_child(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_block_loop(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_tell_busy[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "is_busy",      0,              "0",        "Busy or not"),
SDATAPM (DTP_STRING,    "why",          0,              "",         "Short code"),
SDATAPM (DTP_STRING,    "detail",       0,              "",         "Text"),
SDATAPM (DTP_BOOLEAN,   "by_child",     0,              "0",        "Said by a child gobj, not by this one"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_tell_health[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "is_health",    0,              "ok",       "ok or degraded"),
SDATAPM (DTP_STRING,    "why",          0,              "",         "Short code"),
SDATAPM (DTP_STRING,    "detail",       0,              "",         "Text"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_tell_alert[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_BOOLEAN,   "is_alert",     0,              "0",        "An alert, or not any more"),
SDATAPM (DTP_STRING,    "why",          0,              "",         "Short code"),
SDATAPM (DTP_STRING,    "about",        0,              "",         "Id of the alert"),
SDATAPM (DTP_STRING,    "detail",       0,              "",         "Text"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_tell_min_sdk[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "sdk",          0,              "",         "Version of the SDK"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_block_loop[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_INTEGER,   "seconds",      0,              "0",        "Seconds"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),
SDATACM (DTP_SCHEMA,    "tell-busy",        0,                  pm_tell_busy,   cmd_tell_busy,  "Tell the yuno that it is busy, or that it is over"),
SDATACM (DTP_SCHEMA,    "tell-health",      0,                  pm_tell_health, cmd_tell_health,"Tell the yuno its health"),
SDATACM (DTP_SCHEMA,    "tell-alert",       0,                  pm_tell_alert,  cmd_tell_alert, "Tell the yuno an alert, or that it is over"),
SDATACM (DTP_SCHEMA,    "tell-min-sdk",     0,                  pm_tell_min_sdk,cmd_tell_min_sdk,"Tell the yuno the oldest SDK that can open its stores"),
SDATACM (DTP_SCHEMA,    "end-child",        0,                  0,              cmd_end_child,  "Destroy the child, whatever it said"),
SDATACM (DTP_SCHEMA,    "block-loop",       0,                  pm_block_loop,  cmd_block_loop, "Block the event loop, after the answer"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_INTEGER, "timeout",          SDF_RD,             "1000",     "Timeout"),
SDATA (DTP_POINTER, "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER, "user_data2",       0,                  0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    hgobj child;            // it says what it is told, and it is destroyed by end-child
    int32_t timeout;
    json_int_t block_seconds;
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
    priv->child = gobj_create_pure_child("child", C_TIMER, 0, gobj);

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(timeout,               gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(timeout,             gobj_read_integer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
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

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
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
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    /*
     *  The authzs doc is a LIST: it goes in `jn_data`, never in
     *  `jn_comment`, which must be a json string -- the client reads it
     *  with kw_get_str(). And a command handler must always come back
     *  through msg_iev_build_response(): it is what sets `__md_iev__`
     *  back, and an answer without it never reaches the requester.
     */
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_authzs_doc(gobj, cmd, kw);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_resp,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_tell_busy(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj teller = kw_get_bool(gobj, kw, "by_child", 0, 0)? priv->child : gobj;
    int ret = -1;
    if(teller) {
        ret = gobj_send_event(gobj_yuno(), EV_YUNO_BUSY, json_pack("{s:b, s:s, s:s}",
            "busy", kw_get_bool(gobj, kw, "is_busy", 0, 0),
            "why", kw_get_str(gobj, kw, "why", "", 0),
            "detail", kw_get_str(gobj, kw, "detail", "", 0)
        ), teller);
    }
    return msg_iev_build_response(gobj, ret, 0, 0, 0, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_tell_health(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    int ret = gobj_send_event(gobj_yuno(), EV_YUNO_HEALTH, json_pack("{s:s, s:s, s:s}",
        "health", kw_get_str(gobj, kw, "is_health", "", 0),
        "why", kw_get_str(gobj, kw, "why", "", 0),
        "detail", kw_get_str(gobj, kw, "detail", "", 0)
    ), gobj);
    return msg_iev_build_response(gobj, ret, 0, 0, 0, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_tell_alert(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    int ret = gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:s}",
        "alert", kw_get_bool(gobj, kw, "is_alert", 0, 0),
        "why", kw_get_str(gobj, kw, "why", "", 0),
        "id", kw_get_str(gobj, kw, "about", "", 0),
        "detail", kw_get_str(gobj, kw, "detail", "", 0)
    ), gobj);
    return msg_iev_build_response(gobj, ret, 0, 0, 0, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_tell_min_sdk(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    int ret = gobj_send_event(gobj_yuno(), EV_YUNO_MIN_SDK, json_pack("{s:s}",
        "min_sdk_version", kw_get_str(gobj, kw, "sdk", "", 0)
    ), gobj);
    return msg_iev_build_response(gobj, ret, 0, 0, 0, kw);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_end_child(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->child) {
        if(gobj_is_running(priv->child)) {
            gobj_stop(priv->child);
        }
        gobj_destroy(priv->child);
        priv->child = NULL;
    }
    return msg_iev_build_response(gobj, 0, 0, 0, 0, kw);
}

/***************************************************************************
 *  The answer leaves first: the loop is blocked in ac_timeout()
 ***************************************************************************/
PRIVATE json_t *cmd_block_loop(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->block_seconds = kw_get_int(gobj, kw, "seconds", 0, 0);
    set_timeout(priv->timer, priv->timeout);
    return msg_iev_build_response(gobj, 0, 0, 0, 0, kw);
}




                    /***************************
                     *      Local Methods
                     ***************************/




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(unsigned left = (unsigned)priv->block_seconds; left > 0; ) {
        left = sleep(left);     // a signal does not end it
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
    .mt_writing = mt_writing,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_STATUS_TELLER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_TIMEOUT,                ac_timeout,              0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0, // local methods
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_status_teller(void)
{
    return create_gclass(C_STATUS_TELLER);
}
