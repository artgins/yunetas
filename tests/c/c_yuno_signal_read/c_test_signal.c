/****************************************************************************
 *          C_TEST_SIGNAL.C
 *
 *          The yuno reads its signals with an io_uring read on a signalfd
 *          (c_yuno.c). Here that fd is closed under the pending read and its
 *          number taken by /dev/null, as a wrong close of a stale fd would
 *          do: the pending read still holds the signalfd and gets a SIGPIPE
 *          (in the mask, ignored), and the read armed again after it is on
 *          /dev/null, which ends at once. Up to 7.28.1 the yuno did not read
 *          its signals again, said nothing, and a SIGQUIT did nothing: this
 *          test hung (its auto-kill, a SIGALRM, is read the same way). Now
 *          the yuno says it, reads them on a new signalfd, and the SIGQUIT
 *          sent next stops it.
 *
 *          Steps, on the timeouts of a C_TIMER (it ticks by the second): the
 *          first one swaps the fd and sends the SIGPIPE, the next one sends
 *          the SIGQUIT. Its mt_stop() asks the stop again, as a stop that
 *          reaches a daemon twice does: "Exit to die" must be said once.
 *
 *          With `system_calls` the fd is not swapped: the yuno calls
 *          system() that many times instead, 10 in each cycle of the loop,
 *          and then sends the SIGQUIT. system() blocks SIGCHLD, so each
 *          child wakes up the read with no signal to give, and io_uring ends
 *          it with EAGAIN after 128 of those. Up to 7.44.5 each end counted
 *          as a failure, and after 11 (1408 calls) the yuno was deaf.
 *
 *          With `idle` nothing is done: only the auto-kill ends the yuno.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "c_test_signal.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SYSTEM_CALLS_PER_CYCLE  10  // few: a read that ended is armed again in the next cycle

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
SDATA (DTP_INTEGER,     "system_calls",     SDF_RD,             "0",        "Calls to system() before the SIGQUIT, in place of the swap of the signalfd"),
SDATA (DTP_BOOLEAN,     "idle",             SDF_RD,             "0",        "Do nothing: only its auto-kill ends the yuno"),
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
    json_int_t system_calls;    // the ones left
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
    priv->system_calls = gobj_read_integer_attr(gobj, "system_calls");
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

    /*
     *  A stop that comes again while the yuno stops, as a daemon gets it
     *  (from its watcher, which passes its SIGQUIT on, and from whoever
     *  stops it): "Exit to die" is said once
     */
    set_yuno_must_die();
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_read_bool_attr(gobj, "idle")) {
        return 0;
    }
    if(priv->system_calls > 0) {
        gobj_post_event(gobj, EV_CALL_SYSTEM, 0, gobj);
    } else {
        set_timeout(priv->timer, 100);
    }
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
 *  The fd of the yuno's signalfd, -1 if none
 ***************************************************************************/
PRIVATE int find_signalfd(void)
{
    for(int fd = 0; fd < 1024; fd++) {
        char proc_fd[64];
        snprintf(proc_fd, sizeof(proc_fd), "/proc/self/fd/%d", fd);
        char link[PATH_MAX];
        ssize_t n = readlink(proc_fd, link, sizeof(link) - 1);
        if(n <= 0) {
            continue;
        }
        link[n] = 0;
        if(strstr(link, "signalfd")) {
            return fd;
        }
    }
    return -1;
}

/***************************************************************************
 *  The signalfd closed under its pending read, its number taken by
 *  /dev/null; then a SIGPIPE, which the pending read gets
 ***************************************************************************/
PRIVATE int swap_signalfd(hgobj gobj)
{
    int sfd = find_signalfd();
    if(sfd < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "the yuno has no signalfd",
            NULL
        );
        return -1;
    }
    int null_fd = open("/dev/null", O_RDONLY|O_CLOEXEC);
    if(null_fd < 0 || dup2(null_fd, sfd) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "cannot put /dev/null on the signalfd",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    close(null_fd);
    raise(SIGPIPE);
    return 0;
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
            if(swap_signalfd(gobj) < 0) {
                // Error already logged
                set_yuno_must_die();
                break;
            }
            set_timeout(priv->timer, 500);
            break;
        case 1:
            raise(SIGQUIT);     // only a yuno that still reads its signals stops
            break;
        default:
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "unexpected step",
                "step",         "%d", priv->step,
                NULL
            );
            break;
    }

    JSON_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Some calls to system() in each cycle, so that the loop gets the end of
 *  the read between them; the last cycle sends the SIGQUIT
 ***************************************************************************/
PRIVATE int ac_call_system(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i = 0; i < SYSTEM_CALLS_PER_CYCLE && priv->system_calls > 0; i++) {
        priv->system_calls--;
        if(system("true") != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "system() failed",
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            priv->system_calls = 0;
        }
    }

    if(priv->system_calls > 0) {
        gobj_post_event(gobj, EV_CALL_SYSTEM, 0, gobj);
    } else {
        raise(SIGQUIT);     // only a yuno that still reads its signals stops
    }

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
GOBJ_DEFINE_GCLASS(C_TEST_SIGNAL);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_CALL_SYSTEM);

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
        {EV_CALL_SYSTEM,            ac_call_system,             0},
        {EV_TIMEOUT,                ac_timeout,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_CALL_SYSTEM,            0},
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
PUBLIC int register_c_test_signal(void)
{
    return create_gclass(C_TEST_SIGNAL);
}
