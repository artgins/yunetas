/***********************************************************************
 *          c_perf_timer.c
 *          Perf_timer GClass.
 *
 *          Benchmark of arming and disarming a C_TIMER while N other
 *          C_TIMER are armed in the yuno: a server with N connections,
 *          each one with a keepalive or an inactivity timer, arms and
 *          disarms one of them with every message. An armed C_TIMER is a
 *          subscription to the EV_TIMEOUT_PERIODIC of the yuno, so the cost
 *          can grow with N.
 *
 *          `timers` is the top N (10 000 by default), `pairs` the pairs of
 *          one case (100 000). One step per timeout of its own timer, so
 *          the loop runs between two. A step arms timers (periodic, of an
 *          hour: none fires) until N of them are armed, N being timers/100,
 *          timers/10 and timers, and then times three cases:
 *            newest_<N>   one more timer armed (set_timeout()) and disarmed
 *                         (clear_timeout()): the last one armed
 *            oldest_<N>   the timer armed the longest ago disarmed and
 *                         armed again, in turn
 *            random_<N>   the same with a timer picked at random (a fixed
 *                         sequence)
 *          Each case prints one line of JSON (see main.c) and the yuno dies
 *          after the last step. A timer that fires is logged as an ERROR,
 *          and main.c counts them.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <time.h>

#include "c_perf_timer.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define BENCH   "perf_c_timer"
#define STEPS   3
#define ARMED_MSEC  (3600*1000)     // an hour: an armed timer of the benchmark never fires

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

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_INTEGER, "timers",           SDF_RD,             "10000",    "Timers armed in the last step (the steps arm timers/100, timers/10 and timers)"),
SDATA (DTP_INTEGER, "pairs",            SDF_RD,             "100000",   "Arm + disarm pairs of each case"),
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
    hgobj timer;        // the timer of the steps
    hgobj extra;        // the timer of the case `newest`
    hgobj *timers;      // the armed timers, the oldest first
    int timers_max;
    int timers_armed;
    int pairs;
    int step;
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
    priv->extra = gobj_create_pure_child("extra", C_TIMER, 0, gobj);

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

    priv->timers_max = (int)gobj_read_integer_attr(gobj, "timers");
    priv->pairs = (int)gobj_read_integer_attr(gobj, "pairs");
    if(priv->timers_max < 1) {
        priv->timers_max = 1;
    }
    if(priv->pairs < 1) {
        priv->pairs = 1;
    }
    priv->timers = gbmem_malloc(sizeof(hgobj) * (size_t)priv->timers_max);
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The children, the timers, are destroyed before this
     */
    GBMEM_FREE(priv->timers)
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
     *  A C_TIMER with no time stops itself (and leaves the yuno's
     *  EV_TIMEOUT_PERIODIC)
     */
    clear_timeout(priv->extra);
    for(int i = 0; i < priv->timers_armed; i++) {
        clear_timeout(priv->timers[i]);
    }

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




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Arm timers until `n` of them are armed
 ***************************************************************************/
PRIVATE int arm_timers(hgobj gobj, int n)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    while(priv->timers_armed < n) {
        hgobj timer = gobj_create_pure_child("armed", C_TIMER, 0, gobj);
        if(!timer) {
            return -1;  // Error already logged
        }
        set_timeout_periodic(timer, ARMED_MSEC);
        priv->timers[priv->timers_armed++] = timer;
    }
    return 0;
}

/***************************************************************************
 *  The cases. Not inlined: a profile names each one
 ***************************************************************************/
__attribute__((noinline)) PRIVATE void case_newest(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i = 0; i < priv->pairs; i++) {
        set_timeout(priv->extra, ARMED_MSEC);
        clear_timeout(priv->extra);
    }
}

__attribute__((noinline)) PRIVATE void case_oldest(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i = 0; i < priv->pairs; i++) {
        hgobj timer = priv->timers[i % priv->timers_armed];
        clear_timeout(timer);
        set_timeout_periodic(timer, ARMED_MSEC);
    }
}

__attribute__((noinline)) PRIVATE void case_random(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint32_t x = 12345;
    for(int i = 0; i < priv->pairs; i++) {
        x = x*1664525u + 1013904223u;
        hgobj timer = priv->timers[(x>>8) % (uint32_t)priv->timers_armed];
        clear_timeout(timer);
        set_timeout_periodic(timer, ARMED_MSEC);
    }
}

/***************************************************************************
 *  One case, timed: `pairs` pairs with `timers_armed` timers armed
 ***************************************************************************/
PRIVATE void run_case(hgobj gobj, const char *name, void (*fn)(hgobj gobj))
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    fn(gobj);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double seconds = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec)/1e9;

    printf("{\"bench\": \"%s\", \"case\": \"%s_%d\", \"timers\": %d, \"seconds\": %.6f, "
        "\"ops\": %d, \"ns_per_op\": %.1f}\n",
        BENCH, name, priv->timers_armed, priv->timers_armed, seconds,
        priv->pairs, seconds*1e9/priv->pairs
    );
    fflush(stdout);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  ONE step per timeout: the loop runs between two
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src != priv->timer) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "A timer of the benchmark fired",
            "src",          "%s", gobj_short_name(src),
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }

    /*
     *  timers/100, timers/10, timers: a step that would arm no more
     *  timers than the one before is skipped
     */
    int n = priv->timers_max;
    for(int i = priv->step; i < STEPS - 1; i++) {
        n /= 10;
    }
    if(n < 1) {
        n = 1;
    }
    priv->step++;

    if(n > priv->timers_armed || priv->timers_armed == 0) {
        if(arm_timers(gobj, n) < 0) {
            set_yuno_must_die();
            KW_DECREF(kw)
            return -1;  // Error already logged
        }
        run_case(gobj, "newest", case_newest);
        run_case(gobj, "oldest", case_oldest);
        run_case(gobj, "random", case_random);
    }

    if(priv->step < STEPS) {
        set_timeout(priv->timer, 10);
    } else {
        set_yuno_must_die();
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
GOBJ_DEFINE_GCLASS(C_PERF_TIMER);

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
        {EV_TIMEOUT_PERIODIC,       ac_timeout,              0},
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
        {EV_TIMEOUT_PERIODIC,       0},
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
PUBLIC int register_c_perf_timer(void)
{
    return create_gclass(C_PERF_TIMER);
}
