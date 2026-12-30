/****************************************************************************
 *          C_TEST_GOBJ_COMMANDS.C
 *
 *          Asks its yuno (c_yuno.c) for commands over a gobj:
 *
 *            1. `disable-gobj` of a volatil gobj that is destroyed when it
 *               stops: the answer has its name. Up to 7.44.5 the name was
 *               read of the gobj freed.
 *            2. `reset-all-traces gobj=<name>`: it takes off the levels of
 *               the gclass too, and the levels saved say so. Up to 7.44.5
 *               the saved ones kept them, and they came back at the next
 *               start.
 *            3. `remove-persistent-attrs` of a gobj that is not a service:
 *               refused with -1. Up to 7.44.5 it answered 0, and left a
 *               file with an empty dict.
 *            4. The traces saved by main_test1.c, where a level is a number,
 *               not a name: left out with an ERROR. Up to 7.44.5 it turned
 *               on all the traces of its gclass, and the first global one.
 *            5. A gobj by its path: the yuno by its full name. Up to 7.44.5
 *               only `__yuno__` found it.
 *
 *          One gclass with two roles: the driver, a service, and the
 *          volatil gobj (`is_volatil_child`), which publishes EV_STOPPED
 *          when it stops. The driver destroys it there.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <limits.h>

#include "c_test_gobj_commands.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define CHILD_NAME  "short_lived"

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
SDATA (DTP_BOOLEAN,     "is_volatil_child", SDF_RD,             0,          "The volatil gobj, not the driver"),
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

    if(!gobj_read_bool_attr(gobj, "is_volatil_child")) {
        priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
        return;
    }

    /*
     *  CHILD subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(!subscriber) {
        subscriber = gobj_parent(gobj);
    }
    gobj_subscribe_event(gobj, NULL, NULL, subscriber);
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->timer) {
        gobj_start(priv->timer);
    }
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->timer) {
        gobj_publish_event(gobj, EV_STOPPED, 0);    // its last act: the driver destroys it
        return 0;
    }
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
PRIVATE void check(hgobj gobj, const char *what, BOOL ok)
{
    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "what",         "%s", what,
            NULL
        );
    }
}

/***************************************************************************
 *  A command of the yuno: its result, and its comment in `comment`
 ***************************************************************************/
PRIVATE int ask_yuno(hgobj gobj, const char *command, json_t *kw, char *comment, size_t comment_size)
{
    json_t *resp = gobj_command(gobj_yuno(), command, kw, gobj);
    int result = (int)kw_get_int(gobj, resp, "result", -2, 0);
    if(comment) {
        snprintf(comment, comment_size, "%s", kw_get_str(gobj, resp, "comment", "", 0));
    }
    JSON_DECREF(resp)
    return result;
}

/***************************************************************************
 *  The levels of this gclass that the yuno has saved
 ***************************************************************************/
PRIVATE size_t saved_levels(hgobj gobj)
{
    json_t *jn_trace_levels = gobj_read_json_attr(gobj_yuno(), "trace_levels");
    return json_array_size(json_object_get(jn_trace_levels, C_TEST_GOBJ_COMMANDS));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void run_checks(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    char comment[256];

    /*
     *  5. a gobj by its path
     */
    hgobj yuno = gobj_yuno();
    char path[PATH_MAX];
    check(gobj, "the yuno by its full name", gobj_find_gobj(gobj_full_name(yuno)) == yuno);
    check(gobj, "a child by its full name", gobj_find_gobj(gobj_full_name(priv->timer)) == priv->timer);
    check(gobj, "the name of the gobj and of its child is the gobj", gobj_search_path(gobj, gobj_name(priv->timer)) == gobj);
    snprintf(path, sizeof(path), "%s`%s", gobj_name(gobj), gobj_name(priv->timer));
    check(gobj, "a child with the name of its parent", gobj_search_path(gobj, path) == priv->timer);
    snprintf(path, sizeof(path), "%s`nobody", gobj_full_name(yuno));
    check(gobj, "a path that ends in nobody", gobj_find_gobj(path) == NULL);
    check(gobj, "a name of nobody", gobj_find_gobj("nobody") == NULL);
    check(gobj, "view-gobj of the yuno by its full name",
        ask_yuno(gobj, "view-gobj", json_pack("{s:s}", "gobj_name", gobj_full_name(yuno)), 0, 0) == 0);

    /*
     *  4. what the yuno did at its start with the traces saved
     */
    check(gobj, "a saved global level that is no name turns on nothing",
        gobj_global_trace_level2() == 0);
    check(gobj, "a saved level of a gclass that is no name turns on nothing",
        gobj_trace_level(gobj) == 0);

    /*
     *  1. disable-gobj
     */
    hgobj child = gobj_create_volatil(
        CHILD_NAME,
        C_TEST_GOBJ_COMMANDS,
        json_pack("{s:b}", "is_volatil_child", 1),
        gobj
    );
    gobj_start(child);
    check(gobj, "disable-gobj answers 0",
        ask_yuno(gobj, "disable-gobj",
            json_pack("{s:s}", "gobj_name", gobj_full_name(child)),
            comment, sizeof(comment)) == 0
    );
    check(gobj, "disable-gobj answers the name of the gobj",
        strstr(comment, CHILD_NAME) && strstr(comment, "disabled"));
    check(gobj, "the volatil gobj is gone", !gobj_child_by_name(gobj, CHILD_NAME));

    /*
     *  2. reset-all-traces
     */
    check(gobj, "set-gclass-trace answers 0",
        ask_yuno(gobj, "set-gclass-trace",
            json_pack("{s:s, s:s, s:b}",
                "gclass", C_TEST_GOBJ_COMMANDS, "level", "messages", "set", 1),
            0, 0) == 0
    );
    check(gobj, "the level is saved", saved_levels(gobj) == 1);
    check(gobj, "reset-all-traces answers 0",
        ask_yuno(gobj, "reset-all-traces", json_pack("{s:s}", "gobj", gobj_name(gobj)), 0, 0) == 0
    );
    check(gobj, "the gclass has no level",
        !(gobj_trace_level(gobj) & TRACE_MESSAGES));
    check(gobj, "no level of the gclass is saved", saved_levels(gobj) == 0);

    /*
     *  3. remove-persistent-attrs
     */
    check(gobj, "remove-persistent-attrs of a gobj that is not a service is refused",
        ask_yuno(gobj, "remove-persistent-attrs",
            json_pack("{s:s, s:b}", "gobj_name", gobj_full_name(priv->timer), "__all__", 1),
            0, 0) < 0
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
    run_checks(gobj);

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The volatil gobj stopped: this is its end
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
GOBJ_DEFINE_GCLASS(C_TEST_GOBJ_COMMANDS);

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
        {EV_STOPPED,                ac_stopped,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_TIMEOUT,                0},
        {EV_STOPPED,                EVF_OUTPUT_EVENT},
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
PUBLIC int register_c_test_gobj_commands(void)
{
    return create_gclass(C_TEST_GOBJ_COMMANDS);
}
