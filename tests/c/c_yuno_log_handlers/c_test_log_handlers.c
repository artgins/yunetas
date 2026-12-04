/****************************************************************************
 *          C_TEST_LOG_HANDLERS.C
 *
 *          Asks its yuno for `add-log-handler` (c_yuno.c,
 *          cmd_add_log_handler()) of type udp: a `bf_size` or an
 *          `udp_frame_size` that is negative or above its limit is
 *          refused with -1, in kw or on the line, and the sizes in range
 *          are taken. Up to 7.33.0 `bf_size=-1` answered 0 and added a
 *          handler with a buffer of 0 bytes: the next record was written
 *          past it.
 *
 *          The udp handlers point to 127.0.0.1:7951, where nobody
 *          listens: the test binds no port.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include "c_test_log_handlers.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define UDP_URL     "udp://127.0.0.1:7951"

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
    hgobj timer;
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

    clear_timeout(priv->timer);
    gobj_stop(priv->timer);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_timeout(priv->timer, 100);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    return 0;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
}




                    /***************************
                     *      Commands
                     ***************************/




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  An error of the check, said
 ***************************************************************************/
PRIVATE void check_failed(hgobj gobj, const char *what, const char *detail)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "add-log-handler check FAILED",
        "what",         "%s", what,
        "detail",       "%s", detail? detail : "",
        NULL
    );
}

/***************************************************************************
 *  add-log-handler with this kw (owned) or this line: its result.
 *  A handler that is added is removed at once: one that was added with
 *  a size that must be refused has a buffer that no record fits in.
 ***************************************************************************/
PRIVATE void check_add_log_handler(
    hgobj gobj,
    const char *command,
    json_t *kw,
    const char *handler_name,
    int expected,
    const char *what
)
{
    json_t *resp = gobj_command(gobj_yuno(), command, kw, gobj);
    int result = (int)kw_get_int(gobj, resp, "result", -2, 0);
    JSON_DECREF(resp)

    if(gobj_log_exist_handler(handler_name)) {
        gobj_log_del_handler(handler_name);
        if(expected != 0) {
            check_failed(gobj, "a handler was added", what);
        }
    } else if(expected == 0) {
        check_failed(gobj, "the handler was not added", what);
    }
    if(result != expected) {
        check_failed(gobj, "the result of add-log-handler", what);
    }
}

/***************************************************************************
 *  add-log-handler: the sizes it refuses and the ones it takes
 ***************************************************************************/
PRIVATE void check_log_handlers(hgobj gobj)
{
    check_add_log_handler(gobj, "add-log-handler",
        json_pack("{s:s, s:s, s:s, s:I}",
            "name", "u1", "type", "udp", "url", UDP_URL, "bf_size", (json_int_t)-1),
        "u1", -1, "kw bf_size -1"
    );
    check_add_log_handler(gobj, "add-log-handler",
        json_pack("{s:s, s:s, s:s, s:I}",
            "name", "u2", "type", "udp", "url", UDP_URL,
            "bf_size", (json_int_t)UDPC_MAX_BUFFER_SIZE + 1),
        "u2", -1, "kw bf_size above the limit"
    );
    check_add_log_handler(gobj, "add-log-handler",
        json_pack("{s:s, s:s, s:s, s:I}",
            "name", "u3", "type", "udp", "url", UDP_URL, "udp_frame_size", (json_int_t)-1),
        "u3", -1, "kw udp_frame_size -1"
    );
    check_add_log_handler(gobj, "add-log-handler",
        json_pack("{s:s, s:s, s:s, s:I}",
            "name", "u4", "type", "udp", "url", UDP_URL,
            "udp_frame_size", (json_int_t)UDPC_MAX_UDP_FRAME_SIZE + 1),
        "u4", -1, "kw udp_frame_size above the limit"
    );
    check_add_log_handler(gobj,
        "add-log-handler name=u5 type=udp url=" UDP_URL " bf_size=-1",
        0,
        "u5", -1, "line bf_size=-1"
    );
    check_add_log_handler(gobj, "add-log-handler",
        json_pack("{s:s, s:s, s:s, s:I, s:I, s:I}",
            "name", "u6", "type", "udp", "url", UDP_URL,
            "bf_size", (json_int_t)4096,
            "udp_frame_size", (json_int_t)512,
            "output_format", (json_int_t)0),
        "u6", 0, "kw sizes in range"
    );
    check_add_log_handler(gobj,
        "add-log-handler name=u7 type=udp url=" UDP_URL " bf_size=4096 udp_frame_size=512",
        0,
        "u7", 0, "line sizes in range"
    );
    check_add_log_handler(gobj,
        "add-log-handler name=u8 type=udp url=" UDP_URL,
        0,
        "u8", 0, "no sizes: the defaults"
    );

    set_yuno_must_die();
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    check_log_handlers(gobj);

    JSON_DECREF(kw)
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
GOBJ_DEFINE_GCLASS(C_TEST_LOG_HANDLERS);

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
        {EV_TIMEOUT,                ac_timeout,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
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
PUBLIC int register_c_test_log_handlers(void)
{
    return create_gclass(C_TEST_LOG_HANDLERS);
}
