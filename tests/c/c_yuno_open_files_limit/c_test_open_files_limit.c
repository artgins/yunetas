/****************************************************************************
 *          C_TEST_OPEN_FILES_LIMIT.C
 *
 *          Checks the limit of open files its yuno left the process with
 *          (c_yuno.c, set_limit_open_files()) when the process was started
 *          with a hard limit ABOVE fs.nr_open, the limit nofile_model.c
 *          gives it (-Wl,--wrap=getrlimit,--wrap=setrlimit):
 *              - the hard limit is fs.nr_open, and so is the soft one;
 *              - `limit_open_files_done` of the yuno says fs.nr_open;
 *              - the yuno asked for nothing the kernel refuses;
 *              - a setrlimit() that only lowers the soft limit, as a shell
 *                of the agent's console does with `ulimit -Sn 1024`, is
 *                taken.
 *          Up to 7.33.0 the limit stayed above fs.nr_open, where Linux
 *          refuses every setrlimit(), also the last one.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <errno.h>
#include <sys/resource.h>

#include "nofile_model.h"
#include "c_test_open_files_limit.h"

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
PRIVATE void check_failed(hgobj gobj, const char *what, unsigned long long found, unsigned long long expected)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "open files limit check FAILED",
        "what",         "%s", what,
        "found",        "%llu", found,
        "expected",     "%llu", expected,
        NULL
    );
}

/***************************************************************************
 *  The limit the yuno left, and what can be done with it
 ***************************************************************************/
PRIVATE void check_open_files_limit(hgobj gobj)
{
    unsigned long long nr_open = nofile_model_nr_open();
    struct rlimit rl;
    nofile_model_get(&rl);

    if((unsigned long long)rl.rlim_max != nr_open) {
        check_failed(gobj, "the hard limit is not fs.nr_open",
            (unsigned long long)rl.rlim_max, nr_open);
    }
    if((unsigned long long)rl.rlim_cur != nr_open) {
        check_failed(gobj, "the soft limit is not fs.nr_open",
            (unsigned long long)rl.rlim_cur, nr_open);
    }
    unsigned long long done = (unsigned long long)gobj_read_integer_attr(
        gobj_yuno(), "limit_open_files_done"
    );
    if(done != nr_open) {
        check_failed(gobj, "limit_open_files_done is not fs.nr_open", done, nr_open);
    }
    /*
     *  The other "_done" of the yuno: with memory for the ring, the default
     */
    unsigned long long entries = (unsigned long long)gobj_read_integer_attr(
        gobj_yuno(), "io_uring_entries_done"
    );
    if(entries != 2400) {
        check_failed(gobj, "io_uring_entries_done is not the default", entries, 2400);
    }
    if(nofile_model_refused() != 0) {
        check_failed(gobj, "the yuno asked for a limit the kernel refuses",
            (unsigned long long)nofile_model_refused(), 0);
    }

    /*
     *  ulimit -Sn 1024
     */
    if(getrlimit(RLIMIT_NOFILE, &rl) != 0) {
        check_failed(gobj, "getrlimit() of the test", (unsigned long long)errno, 0);
    } else {
        rl.rlim_cur = 1024;
        if(setrlimit(RLIMIT_NOFILE, &rl) != 0) {
            check_failed(gobj, "the soft limit cannot be lowered: setrlimit() errno",
                (unsigned long long)errno, 0);
        }
    }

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
    check_open_files_limit(gobj);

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
GOBJ_DEFINE_GCLASS(C_TEST_OPEN_FILES_LIMIT);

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
PUBLIC int register_c_test_open_files_limit(void)
{
    return create_gclass(C_TEST_OPEN_FILES_LIMIT);
}
