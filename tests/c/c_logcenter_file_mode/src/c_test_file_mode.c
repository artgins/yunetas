/****************************************************************************
 *          C_TEST_FILE_MODE.C
 *
 *          Checks the mode of the log file of logcenter (C_LOGCENTER, its
 *          source compiled into this test). The file holds the records of
 *          every yuno of the node, so it is made for the user and the
 *          group of the yuno (0660: the rpermission of the environment
 *          without the bits of the other users), as the log files of each
 *          yuno are. Up to 7.33.0 it was 0664.
 *
 *              1. the file was there with 0664 before the yuno started:
 *                 the open narrowed it to 0660
 *              2. logcenter is paused (its file is closed), the file is
 *                 removed, and logcenter plays again: the new file is 0660
 *              3. the same with the attribute `rpermission` of logcenter
 *                 at 436 (0664): the new file is 0664
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include "c_test_file_mode.h"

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
    int step;
    int wrong;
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
        "msg",          "%s", "log file mode check FAILED",
        "what",         "%s", what,
        "detail",       "%s", detail? detail : "",
        NULL
    );
}

/***************************************************************************
 *  The mode of the log file of logcenter
 ***************************************************************************/
PRIVATE void check_log_mode(hgobj gobj, const char *what, int expected)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    struct stat st;
    if(stat(LOG_FILE, &st) < 0) {
        check_failed(gobj, "the log file is not there", what);
        priv->wrong++;
        return;
    }
    if((int)(st.st_mode & 07777) != expected) {
        char detail[PATH_MAX + 80];
        snprintf(detail, sizeof(detail), "%s: mode %04o, expected %04o",
            what, (unsigned)(st.st_mode & 07777), (unsigned)expected
        );
        check_failed(gobj, "the mode of the log file", detail);
        priv->wrong++;
    }
}

/***************************************************************************
 *  Logcenter closes its file (pause), the file is removed, and logcenter
 *  makes it again (play)
 ***************************************************************************/
PRIVATE void make_the_file_again(hgobj gobj, int rpermission)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    hgobj logcenter = gobj_find_service("logcenter", TRUE);

    gobj_pause(logcenter);
    if(unlink(LOG_FILE) < 0) {
        check_failed(gobj, "cannot remove the log file", strerror(errno));
        priv->wrong++;
    }
    if(rpermission) {
        gobj_write_integer_attr(logcenter, "rpermission", rpermission);
    }
    gobj_play(logcenter);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    switch(priv->step++) {
    case 0:
        check_log_mode(gobj, "1. a file that was there with 0664", 0660);
        make_the_file_again(gobj, 0);
        set_timeout(priv->timer, 100);
        break;
    case 1:
        check_log_mode(gobj, "2. a new file", 0660);
        make_the_file_again(gobj, 0664);
        set_timeout(priv->timer, 100);
        break;
    default:
        check_log_mode(gobj, "3. a new file, rpermission 436", 0664);
        if(!priv->wrong) {
            gobj_log_info(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INFO,
                "msg",          "%s", "TEST: the log file of logcenter has its mode",
                NULL
            );
        }
        set_yuno_must_die();
        break;
    }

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
GOBJ_DEFINE_GCLASS(C_TEST_FILE_MODE);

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
PUBLIC int register_c_test_file_mode(void)
{
    return create_gclass(C_TEST_FILE_MODE);
}
