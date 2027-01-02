/***********************************************************************
 *          C_TEST_LOW_DISK.C
 *
 *          GClass to test what the configuration of C_LOGCENTER says and the
 *          yuno did not do
 *
 *          The driver is the service `emailsender` of the yuno. The disk is
 *          always low (min_free_disk 101), and logcenter looks at it 10 s
 *          after its start.
 *
 *              1. send_summary_disabled stops the summary of each day, and
 *                 not the email of a disk that is low. Up to 7.48.1 it
 *                 stopped the two.
 *              2. `subject` is the subject of the email, after the name of
 *                 the node. Up to 7.48.1 nobody read it.
 *              3. timeout_restart_yuneta and queue_restart_limit have a
 *                 minimum, 3600 and 10000, that the command of their own
 *                 asks for. Written by a configuration or a write-attr they
 *                 have it too, with a WARNING. 0 is no restart. Up to 7.48.1
 *                 only the command looked at it.
 *
 *          Copyright (c) 2027, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <limits.h>
#include "c_test_low_disk.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define WATCHDOG_MS     15000

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE BOOL minimums_are(hgobj gobj, const char *text);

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
PRIVATE const trace_level_t s_user_trace_level[16] = {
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

    hgobj logcenter = gobj_find_service("logcenter", TRUE);
    BOOL ok = minimums_are(gobj, "timeout_restart_yuneta: 3600 seconds, queue_restart_limit: 10000");
    gobj_write_integer_attr(logcenter, "queue_restart_limit", 20000);
    ok = minimums_are(gobj, "timeout_restart_yuneta: 3600 seconds, queue_restart_limit: 20000") && ok;
    gobj_write_integer_attr(logcenter, "queue_restart_limit", 7);
    ok = minimums_are(gobj, "timeout_restart_yuneta: 3600 seconds, queue_restart_limit: 10000") && ok;
    gobj_write_integer_attr(logcenter, "queue_restart_limit", 0);
    ok = minimums_are(gobj, "timeout_restart_yuneta: 3600 seconds, queue_restart_limit: 0") && ok;
    if(ok) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: the minimums are used",
            NULL
        );
    }

    set_timeout(priv->timer, WATCHDOG_MS);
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




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The command with no `enable` answers what is in use
 ***************************************************************************/
PRIVATE BOOL minimums_are(hgobj gobj, const char *text)
{
    json_t *jn_resp = gobj_command(
        gobj_find_service("logcenter", TRUE), "restart-yuneta-on-queue-alarm", json_object(), gobj
    );
    const char *comment = kw_get_str(gobj, jn_resp, "comment", "", KW_REQUIRED);
    const char *p = strstr(comment, text);
    BOOL ok = p && p[strlen(text)] == 0;
    if(!ok) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL: not these values",
            "expected",     "%s", text,
            "comment",      "%s", comment,
            NULL
        );
    }
    JSON_DECREF(jn_resp)
    return ok;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The only email: the one of the disk
 ***************************************************************************/
PRIVATE int ac_send_email(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    char subject[HOST_NAME_MAX + 64];
    snprintf(subject, sizeof(subject), "%s: the log of my node", get_hostname());
    if(strcmp(kw_get_str(gobj, kw, "to", "", KW_REQUIRED), "ops@example.invalid")==0 &&
            strcmp(kw_get_str(gobj, kw, "subject", "", KW_REQUIRED), subject)==0) {
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "TEST: the email of the low disk came",
            NULL
        );
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL: not this email",
            "subject",      "%s", kw_get_str(gobj, kw, "subject", "", 0),
            "to",           "%s", kw_get_str(gobj, kw, "to", "", 0),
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
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "TEST FAIL: the disk is low and no email says it",
        NULL
    );
    set_yuno_must_die();

    KW_DECREF(kw)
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
GOBJ_DEFINE_GCLASS(C_TEST_LOW_DISK);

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
        {EV_SEND_EMAIL,             ac_send_email,              0},
        {EV_TIMEOUT,                ac_timeout,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_SEND_EMAIL,             0},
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
        s_user_trace_level,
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
PUBLIC int register_c_test_low_disk(void)
{
    return create_gclass(C_TEST_LOW_DISK);
}
