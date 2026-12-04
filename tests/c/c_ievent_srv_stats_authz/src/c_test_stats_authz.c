/***********************************************************************
 *          C_TEST_STATS_AUTHZ.C
 *
 *          GClass to test the authorization of the stats requests of a peer
 *
 *          A stats request of a peer enters through C_IEVENT_SRV
 *          (EV_MT_STATS). When the yuno sets `enable_stats_authz` the peer's
 *          user needs `__read_stats__` to read the stats of a service, and
 *          `__reset_stats__` too to reset them (`stats` is "__reset__"), or
 *          the request is answered -403 and logged. Up to 7.33.0 nothing
 *          asked them: any session of a service read and reset its
 *          counters, also with `enable_command_authz` on.
 *
 *          This service (`tester`) has one stat, `hits`, that a reset
 *          writes to 0. It drives the test through three C_IEVENT_CLI of
 *          the same yuno, connected by websocket over loopback to the
 *          C_IEVENT_SRV gate, each authenticated as the user named by its
 *          `jwt` (see the authentication parser and the authz checker of
 *          main.c: `reader` holds `__read_stats__`, `admin` both, `nobody`
 *          none). `hits` is written to 5 before each request:
 *
 *              0. gate OFF, `nobody` resets              -> 0, hits 0
 *              1. gate ON,  `nobody` reads               -> -403, hits 5
 *              2.           `nobody` resets              -> -403, hits 5
 *              3.           `reader` reads               -> 0, its data
 *                                                           says hits 5
 *              4.           `reader` resets              -> -403, hits 5
 *              5.           `admin` resets               -> 0, hits 0
 *
 *          The refusals are WARNINGs, one of them per channel and 10 s: the
 *          one of 2 is counted, not said.
 *
 *          A wrong result is logged as an error, which the expected-logs
 *          check of main.c does not expect.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include "c_test_stats_authz.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define HITS    5   // the value of the stat `hits` before a reset is asked

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    const char *cli;        // the client that asks
    const char *stats;      // "" reads, "__reset__" resets
    BOOL gate;              // enable_stats_authz of the yuno
    int result;             // result of the answer
    int hits;               // `hits` after the answer
} step_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void check(hgobj gobj, const char *what, BOOL ok);
PRIVATE void post_step(hgobj gobj);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
int test_stats_authz_failed = 0;

PRIVATE const step_t steps[] = {
    {"cli_nobody",  "__reset__",    FALSE,  0,      0},
    {"cli_nobody",  "",             TRUE,   -403,   HITS},
    {"cli_nobody",  "__reset__",    TRUE,   -403,   HITS},
    {"cli_reader",  "",             TRUE,   0,      HITS},
    {"cli_reader",  "__reset__",    TRUE,   -403,   HITS},
    {"cli_admin",   "__reset__",    TRUE,   0,      0},
};
#define NSTEPS ((int)(sizeof(steps)/sizeof(steps[0])))

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_INTEGER,     "hits",             SDF_RSTATS,         "0",        "A stat a reset writes to 0"),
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
    int opened;             // clients in session
    int step;               // step whose answer is awaited; -1 before the first
} PRIVATE_DATA;




                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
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
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step = -1;

    hgobj input_side = gobj_find_service("__input_side__", TRUE);
    gobj_subscribe_event(input_side, NULL, 0, gobj);

    const char *clients[] = {"cli_nobody", "cli_reader", "cli_admin", NULL};
    for(int i=0; clients[i]; i++) {
        hgobj cli = gobj_find_service(clients[i], TRUE);
        gobj_subscribe_event(cli, NULL, 0, gobj);
        gobj_start_tree(cli);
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




                    /***************************
                     *      Commands
                     ***************************/








                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The request of the current step, through its client: answered later
 ***************************************************************************/
PRIVATE void post_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    const step_t *st = &steps[priv->step];

    gobj_write_bool_attr(gobj_yuno(), "enable_stats_authz", st->gate);
    gobj_write_integer_attr(gobj, "hits", HITS);

    json_t *jn_resp = gobj_stats(
        gobj_find_service(st->cli, TRUE),
        st->stats,
        json_pack("{s:s}", "service", gobj_name(gobj)),
        gobj
    );
    if(jn_resp) {
        check(gobj, "a stats request through a client is answered later", FALSE);
        JSON_DECREF(jn_resp)
    }
}

/***************************************************************************
 *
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
        test_stats_authz_failed++;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The answer of the current step
 ***************************************************************************/
PRIVATE int ac_stats_answer(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->step < 0 || priv->step >= NSTEPS) {
        check(gobj, "an answer of a step", FALSE);
        KW_DECREF(kw)
        return -1;
    }
    const step_t *st = &steps[priv->step];

    int answer_result = (int)kw_get_int(gobj, kw, "result", 99, 0);
    int hits = (int)gobj_read_integer_attr(gobj, "hits");
    if(answer_result != st->result || hits != st->hits ||
            strcmp(gobj_name(src), st->cli)!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "TEST FAIL",
            "what",         "%s", "a step did not end as expected",
            "step",         "%d", priv->step,
            "src",          "%s", gobj_name(src),
            "result",       "%d", answer_result,
            "hits",         "%d", hits,
            NULL
        );
        test_stats_authz_failed++;
    }
    if(st->result == 0 && st->stats[0] == 0) {
        check(gobj, "a read answers the stats",
            json_integer_value(json_object_get(json_object_get(kw, "data"), "hits")) == HITS);
    }
    if(st->result != 0) {
        check(gobj, "a refusal answers no stats", json_object_size(json_object_get(kw, "data")) == 0);
        check(gobj, "a refusal says why",
            strstr(kw_get_str(gobj, kw, "comment", "", 0), "No permission to") != NULL);
    }

    priv->step++;
    if(priv->step < NSTEPS) {
        post_step(gobj);
    } else {
        set_yuno_must_die();
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  Of the clients, not of the gate: the three in session, the first step
     */
    if(strcmp(gobj_gclass_name(src), C_IEVENT_CLI)==0) {
        priv->opened++;
        if(priv->opened == 3 && priv->step < 0) {
            priv->step = 0;
            post_step(gobj);
        }
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_is_volatil(src)) {
        gobj_destroy(src);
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
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_play = mt_play,
    .mt_pause = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_STATS_AUTHZ);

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
        {EV_ON_OPEN,                ac_on_open,                 0},
        {EV_ON_CLOSE,               ac_on_close,                0},
        {EV_MT_STATS_ANSWER,        ac_stats_answer,            0},
        {EV_STOPPED,                ac_stopped,                 0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,                   st_idle},
        {0, 0}
    };

    /*
     *  The answer is public: the client hands it to the service that asked
     */
    event_type_t event_types[] = {
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_STOPPED,                0},
        {EV_MT_STATS_ANSWER,        EVF_PUBLIC_EVENT},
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
PUBLIC int register_c_test_stats_authz(void)
{
    return create_gclass(C_TEST_STATS_AUTHZ);
}
