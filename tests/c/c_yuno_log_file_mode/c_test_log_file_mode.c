/****************************************************************************
 *          C_TEST_LOG_FILE_MODE.C
 *
 *          Checks the mode of the files of the "file" log handlers of its
 *          yuno (entry_point.c): a log is made for the user and the group
 *          of the yuno (0660: the rpermission of the environment without
 *          the bits of the other users), a handler with its own
 *          `rpermission` has that mode, and a log that was already there
 *          with 0664 is narrowed to 0660. Up to 7.33.0 the three were
 *          0664.
 *
 *          And the mode of its yuno.pid: 0644, only its user writes it,
 *          because yshutdown kills the pid that it says. Up to 7.34.57 it
 *          was 0666.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <errno.h>
#include <sys/stat.h>

#include "c_test_log_file_mode.h"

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
 *  The mode of a log file of the yuno
 ***************************************************************************/
PRIVATE void check_log_mode(hgobj gobj, const char *filename, int expected)
{
    char path[PATH_MAX];
    if(!yuneta_log_file(path, sizeof(path), filename, FALSE)) {
        check_failed(gobj, "no path for the log file", filename);
        return;
    }
    struct stat st;
    if(stat(path, &st) < 0) {
        check_failed(gobj, "the log file is not there", path);
        return;
    }
    if((int)(st.st_mode & 07777) != expected) {
        char detail[PATH_MAX + 80];
        snprintf(detail, sizeof(detail), "%s: mode %04o, expected %04o",
            path, (unsigned)(st.st_mode & 07777), (unsigned)expected
        );
        check_failed(gobj, "the mode of a log file", detail);
    }
}

/***************************************************************************
 *  The files of the three "file" handlers of the yuno
 ***************************************************************************/
PRIVATE void check_log_files(hgobj gobj)
{
    char path[PATH_MAX];
    struct stat st;
    if(!yuneta_bin_file(path, sizeof(path), "yuno.pid", FALSE) || stat(path, &st) < 0) {
        check_failed(gobj, "yuno.pid is not there", path);
    } else if((st.st_mode & 07777) != 0644) {
        char detail[80];
        snprintf(detail, sizeof(detail), "mode %04o, expected 0644", (unsigned)(st.st_mode & 07777));
        check_failed(gobj, "the mode of yuno.pid", detail);
    }

    check_log_mode(gobj, "new.log", 0660);
    check_log_mode(gobj, "own_mode.log", 0664);
    check_log_mode(gobj, "old.log", 0660);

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
    check_log_files(gobj);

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
GOBJ_DEFINE_GCLASS(C_TEST_LOG_FILE_MODE);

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
PUBLIC int register_c_test_log_file_mode(void)
{
    return create_gclass(C_TEST_LOG_FILE_MODE);
}
