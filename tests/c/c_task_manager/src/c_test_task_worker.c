/***********************************************************************
 *          C_TEST_TASK_WORKER.C
 *
 *          The worker of the tasks of test_c_task_manager: one per task,
 *          created by C_TASK_MANAGER. It has no attr "connected" (it works
 *          in the same process), so a task runs its first job at its start.
 *
 *          EV_TEST_STEP {step, answer} does a step, and `answer` says how
 *          its result comes (EV_ON_MESSAGE):
 *              now     inside the call: inside the action of the job
 *              later   in the next turn of the loop
 *              skip    in the next turn, skipped: done already
 *              fail    in the next turn, result -1
 *              hold    when EV_TEST_RELEASE comes
 *
 *          EV_TEST_REOPEN publishes EV_ON_OPEN, as a worker does when its
 *          link was cut and opens again: C_TASK runs its job again.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include "c_test_task_worker.h"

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
SDATA (DTP_STRING,      "task_id",          SDF_RD,             "",         "The task, written by the manager"),
SDATA (DTP_STRING,      "task_kind",        SDF_RD,             "",         "Its kind, written by the manager"),
SDATA (DTP_STRING,      "task_group",       SDF_RD,             "",         "Its group, written by the manager"),
SDATA (DTP_DICT,        "task_params",      SDF_RD,             "{}",       "Its parameters, written by the manager"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
PRIVATE const trace_level_t s_user_trace_level[16] = {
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
    char held_step[NAME_MAX];   // the step that holds, "" none
} PRIVATE_DATA;




                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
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
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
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
PRIVATE int ac_step(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *step = kw_get_str(gobj, kw, "step", "", KW_REQUIRED);
    const char *answer = kw_get_str(gobj, kw, "answer", "", KW_REQUIRED);

    json_t *reply = NULL;
    if(strcmp(answer, "now")==0) {
        json_t *kw_now = json_pack("{s:i, s:{s:s}}", "result", 0, "data", "step", step);
        KW_DECREF(kw)
        return gobj_publish_event(gobj, EV_ON_MESSAGE, kw_now);

    } else if(strcmp(answer, "later")==0) {
        reply = json_pack("{s:i, s:{s:s}}", "result", 0, "data", "step", step);

    } else if(strcmp(answer, "skip")==0) {
        reply = json_pack("{s:i, s:b, s:s, s:{s:s}}",
            "result", 0, "skipped", 1, "why", "done-already", "data", "step", step
        );

    } else if(strcmp(answer, "fail")==0) {
        reply = json_pack("{s:i, s:s, s:s, s:{s:s}}",
            "result", -1, "why", "broken", "detail", "the step broke", "data", "step", step
        );

    } else if(strcmp(answer, "hold")==0) {
        snprintf(priv->held_step, sizeof(priv->held_step), "%s", step);

    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Unknown answer of a step",
            "answer",       "%s", answer,
            NULL
        );
    }

    if(reply) {
        gobj_post_event(gobj, EV_TEST_REPLY, reply, gobj);
    }
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_release(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)
    if(empty_string(priv->held_step)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Release of a worker that holds no step",
            "task_id",      "%s", gobj_read_str_attr(gobj, "task_id"),
            NULL
        );
        return -1;
    }
    json_t *kw_result = json_pack("{s:i, s:{s:s}}", "result", 0, "data", "step", priv->held_step);
    priv->held_step[0] = 0;
    return gobj_publish_event(gobj, EV_ON_MESSAGE, kw_result);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_reopen(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return gobj_publish_event(gobj, EV_ON_OPEN, 0);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_reply(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    return gobj_publish_event(gobj, EV_ON_MESSAGE, kw);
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
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_TASK_WORKER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_TEST_STEP);
GOBJ_DEFINE_EVENT(EV_TEST_RELEASE);
GOBJ_DEFINE_EVENT(EV_TEST_REPLY);
GOBJ_DEFINE_EVENT(EV_TEST_REOPEN);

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
        {EV_TEST_STEP,              ac_step,                0},
        {EV_TEST_RELEASE,           ac_release,             0},
        {EV_TEST_REPLY,             ac_reply,               0},
        {EV_TEST_REOPEN,            ac_reopen,              0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_ON_MESSAGE,             EVF_OUTPUT_EVENT},
        {EV_ON_OPEN,                EVF_OUTPUT_EVENT},

        {EV_TEST_STEP,              0},
        {EV_TEST_RELEASE,           0},
        {EV_TEST_REPLY,             0},
        {EV_TEST_REOPEN,            0},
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
        0, // command_table
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_test_task_worker(void)
{
    return create_gclass(C_TEST_TASK_WORKER);
}
