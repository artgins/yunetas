/***********************************************************************
 *          C_TASK.C
 *          Task GClass.
 *

        "jobs": [
            {
                "exec_action", "$local_method",
                "exec_timeout", 10000,
                "exec_result", "$local_method",
            },
            ...
        ]
                being "$local_method" a local method of gobj_jobs
                "exec_timeout" in milliseconds: the time of the job, armed when it
                runs first. C_TASK runs a job again each time gobj_results
                says EV_ON_OPEN (a connection that was cut and opens again),
                and that run keeps the time left: up to 7.30.14 each one armed
                exec_timeout again, and a connection that broke more often
                than exec_timeout kept the task alive for ever.
                "exec_timeout": 0 is no time: the job waits for its result
                with no limit (a job that waits for a person). Without the
                key, the attr "timeout".
                Any other key of a job is the job's own data: its methods
                find their job with the attr "idx_job" (the job that runs,
                from 0):
                    json_t *jn_job = json_array_get(
                        gobj_read_json_attr(task, "jobs"),
                        gobj_read_integer_attr(task, "idx_job")
                    );

        "input_data": tasks can use for they want
        "output_data": tasks can use for they want
        "gobj_jobs": json integer with a hgobj or json string with a unique gobj
        "gobj_results": json integer with a hgobj or json string with a unique gobj


    if exec_action() or exec_result() return -1 then the job is stopped

    The first job runs at the start of the task if gobj_results is connected:
    its attr "connected" is true, read through the chain of bottoms (the task
    is a top of gobj_results), or no gobj of that chain has the attr (a
    worker of the same process is always there). Otherwise the first job
    waits for EV_ON_OPEN. Up to 7.34.14 a chain with no "connected" logged
    "GClass Attribute NOT FOUND" at the start, and the task never ran.

    The twin of this gclass in JavaScript is C_TASK of gobj-js (src/c_task.js,
    7.34.0+): the same attributes, states, events, trace levels and end.

            Tasks
                - gobj_jobs: gobj defining the jobs (local methods)
                - gobj_results: GObj executing the jobs,
                    - set as bottom gobj
                    - inform of results of the jobs with the api
                        EV_ON_OPEN
                        EV_ON_CLOSE
                        EV_ON_MESSAGE ->
                            {
                                result: 0 or -1,
                                data:
                            }

 *  Task End (Event EV_END_TASK) will be called with next result values:

    switch(result) {
        case -1:
            // Error from some task action
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", "Task End with error",
                "comment",      "%s", comment,
                "src",          "%s", gobj_full_name(src),
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "Task End with error");
            break;
        case -2:
            // Error from task manager: timeout, incomplete task
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", "Task End by timeout",
                "comment",      "%s", comment,
                "src",          "%s", gobj_full_name(src),
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "Task End by timeout");
            break;
        case 0:
            // Task end ok
            break;
    }

 *
 *          HACK if gobj is volatil then will self auto-destroy on stop
 *
 *  The end of a task does NOT run where it is decided. A timeout is decided
 *  inside the publication of the task's own C_TIMER (EV_TIMEOUT), and a
 *  result may arrive inside the job's action (a local service that answers
 *  in the call), with that action still running on the task further up the
 *  stack: the end of a volatile task would free the timer, or the task,
 *  under code that goes on with it. So every end posts EV_FINISH_TASK to
 *  the task (gobj_post_event()) and moves to ST_WAIT_STOPPED; the end runs
 *  in the next turn of the loop, with the same EV_END_TASK as ever (result
 *  0, -1 or -2). What gobj_results says in between is about a job that is
 *  over, and it is ignored. Up to 7.26.9 the task ended at once, and C_TIMER,
 *  execute_action() and the kernel read the freed memory afterwards.
 *
 *  A task stopped inside one of its results (its owner stops it in what
 *  the result published) runs no next job: the run is over there. If the
 *  owner starts it again there, the new run stays in its first job: the
 *  result that returns is of the run before.
 *
 *  While its end waits its turn the owner can still act: a task it STOPS
 *  publishes no EV_END_TASK (a volatile one is destroyed all the same), and
 *  a task it STARTS again drops the end of the previous run (each end names
 *  its run). An owner that keeps the task in a pointer compares `src` of an
 *  EV_END_TASK with it all the same. A task stopped in the middle of a run,
 *  with no end of THAT run waiting, is its owner's to destroy, volatile or
 *  not, as it always was -- also after a restart, whose dropped end is of
 *  the run before: the owner that started it again took it back, and may
 *  keep it stopped to start it once more.
 *
 *  The end, when it runs, stops the task BEFORE it publishes EV_END_TASK,
 *  and a volatile task is destroyed on the next turn: what a subscriber
 *  does with the task in EV_END_TASK stands, and nothing reads the task
 *  after that publication. An owner may start the task again there (up to
 *  7.30.14 the end stopped that new run as soon as the publication
 *  returned); a volatile task started again is not destroyed.
 *
 *          Copyright (c) 2021 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <command_parser.h>

#include "msg_ievent.h"
#include "c_timer.h"
#include "c_task.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int execute_action(hgobj gobj);
PRIVATE int end_task(hgobj gobj, int result);
GOBJ_DECLARE_EVENT(EV_FINISH_TASK);     // defined with the gclass, below

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING, "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,  "level",        0,              0,          "level=1: search in bottoms, level=2: search in all childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING, "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING, "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias-------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,     pm_help,        cmd_help,       "Command's help"),
SDATACM (DTP_SCHEMA,    "authzs",           0,          pm_authzs,      cmd_authzs,     "Authorization's help"),
SDATA_END()
};


/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag------------default---------description---------- */
SDATA (DTP_JSON,        "jobs",             SDF_RD,         0,              "Jobs"),
SDATA (DTP_JSON,        "input_data",       SDF_RD,         "{}",           "Input Jobs Data. Use as you want. Available in exec_action() and exec_result() action methods."),
SDATA (DTP_JSON,        "output_data",      SDF_RD,         "{}",           "Output Jobs Data. Use as you want. Available in exec_action() and exec_result() action methods."),
SDATA (DTP_JSON,        "gobj_jobs",        SDF_RD,         0,              "GObj defining the jobs: json integer with a hgobj or json string with a unique gobj"),
SDATA (DTP_JSON,        "gobj_results",     SDF_RD,         0,              "GObj executing the jobs: json integer with a hgobj or json string with a unique gobj"),
SDATA (DTP_INTEGER,     "timeout",          SDF_PERSIST|SDF_WR,"10000",     "Action Timeout"),
SDATA (DTP_INTEGER,     "idx_job",          SDF_RD|SDF_STATS,"0",           "The job that runs, from 0: its methods read jobs[idx_job]. EV_END_TASK says where the task ended (last_job)"),
SDATA (DTP_POINTER,     "user_data",        0,              0,              "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,              0,              "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,              0,              "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *  HACK strict ascendant value!
 *  required paired correlative strings
 *  in s_user_trace_level
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES  = 0x0001,
    TRACE_MESSAGES2 = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{"messages2",       "Trace messages with data"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t pm_authz_sample[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING, "param sample",    0,              0,          "Param ..."),

/*-PM-----type--------------name----------------flag--------authpath--------description-- */
SDATA_END()
};

PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name------------flag----alias---items---------------description--*/
SDATAAUTHZ (DTP_SCHEMA, "sample",       0,      0,      pm_authz_sample,    "Permission to ..."),
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    int32_t timeout;
    hgobj timer;

    json_t *jobs;
    int max_job;
    int idx_job;

    hgobj gobj_jobs;
    hgobj gobj_results;

    json_int_t run;     // each start begins a run; a posted end names its own
    int armed_job;      // the job whose exec_timeout runs in this run, -1: none yet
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

    json_t *jn_gobj_results = gobj_read_json_attr(gobj, "gobj_results");
    if(json_is_integer(jn_gobj_results)) {
        priv->gobj_results = (hgobj)(size_t)json_integer_value(jn_gobj_results);
        if(gobj_is_volatil(priv->gobj_results)) {
            // gobj_log_error(gobj, 0,
            //     "function",     "%s", __FUNCTION__,
            //     "msgset",       "%s", MSGSET_INTERNAL,
            //     "msg",          "%s", "WARNING don't use volatil gobjs in gobj_results",
            //     "dst",          "%s", gobj_name(priv->gobj_results),
            //     NULL
            // );
        }

    } else if(json_is_string(jn_gobj_results)) {
        const char *sdst = json_string_value(jn_gobj_results);
        priv->gobj_results = gobj_find_service(sdst, TRUE);

    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gobj_results must be a json integer or string",
            "gobj_results", "%j", jn_gobj_results,
            NULL
        );
    }

    json_t *jn_gobj_jobs = gobj_read_json_attr(gobj, "gobj_jobs");
    if(json_is_integer(jn_gobj_jobs)) {
        priv->gobj_jobs = (hgobj)(size_t)json_integer_value(jn_gobj_jobs);
        if(gobj_is_volatil(priv->gobj_jobs)) {
            // gobj_log_error(gobj, 0,
            //     "function",     "%s", __FUNCTION__,
            //     "msgset",       "%s", MSGSET_INTERNAL,
            //     "msg",          "%s", "WARNING don't use volatil gobjs in gobj_jobs",
            //     "dst",          "%s", gobj_name(priv->gobj_jobs),
            //     NULL
            // );
        }

    } else if(json_is_string(jn_gobj_jobs)) {
        const char *sdst = json_string_value(jn_gobj_jobs);
        priv->gobj_jobs = gobj_find_service(sdst, TRUE);

    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "gobj_jobs must be a json integer or string",
            "gobj_jobs", "%j", jn_gobj_jobs,
            NULL
        );
    }

    /*
     *  Do copy of heavy-used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(timeout,               gobj_read_integer_attr)
    SET_PRIV(jobs,                  gobj_read_json_attr)

    priv->max_job = json_array_size(priv->jobs);
    gobj_set_bottom_gobj(gobj, priv->gobj_results);
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(timeout,             gobj_read_integer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method reading
 ***************************************************************************/
PRIVATE SData_Value_t mt_reading(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    SData_Value_t v = {0,{0}};
    if(strcmp(name, "idx_job")==0) {
        v.found = 1;
        v.v.i = priv->idx_job;
    }
    return v;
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

    /*
     *  Subscribe to gobj_results events
     *  TODO gobj_results puede dar soporte a varias tasks,
     *  hay que suscribirse con algún tipo de id.
     *  Si tienes multi tasks puedes solucionar este problema
     *  usando Object with __queries_in_queue__, mira el ejemplo de Dba_postgres y Postgres
     */
    gobj_subscribe_event(priv->gobj_results, NULL, 0, gobj);

    gobj_change_state(gobj, ST_IDLE);   // a task that ended is left in ST_WAIT_STOPPED
    priv->run++;
    priv->idx_job = 0; // First job at start
    priv->armed_job = -1;
    if(!gobj_has_bottom_attr(gobj, "connected") || gobj_read_bool_attr(gobj, "connected")) {
        execute_action(gobj);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->idx_job = 0; // Reset First job
    gobj_unsubscribe_event(priv->gobj_results, NULL, NULL, gobj);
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
 *  Task End will be called with next result values:

    switch(result) {
        case -1:
            // Error from some task action
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", "Task End with error",
                "comment",      "%s", comment,
                "src",          "%s", gobj_full_name(src),
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "Task End with error");
            break;
        case -2:
            // Error from task manager: timeout, incomplete task
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", "Task End by timeout",
                "comment",      "%s", comment,
                "src",          "%s", gobj_full_name(src),
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "Task End by timeout");
            break;
        case 0:
            // Task end ok
            break;
    }
 ***************************************************************************/
PRIVATE int stop_task(hgobj gobj, int result)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw_task = json_pack("{s:i, s:i, s:O, s:O}",
        "result", result,
        "last_job", priv->idx_job,
        "input_data", gobj_read_json_attr(gobj, "input_data"),
        "output_data", gobj_read_json_attr(gobj, "output_data")
    );
    if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
        if(result < 0) {
            if(result == -2) {
                gobj_trace_json_masked(gobj, kw_task, "💎💎Task END ⏫⏫ ⏳ ERROR, gobj %s", gobj_name(gobj));
            } else {
                gobj_trace_json_masked(gobj, kw_task, "💎💎Task END ⏫⏫ 🔴 ERROR, gobj %s", gobj_name(gobj));
            }
        } else {
            gobj_trace_json_masked(gobj, kw_task, "💎💎Task END ⏫⏫ 🔵 OK, gobj %s", gobj_name(gobj));
        }
    } else if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        if(result < 0) {
            if(result == -2) {
                gobj_trace_msg(gobj, "💎💎Task END ⏫⏫ ⏳ ERROR, gobj %s", gobj_name(gobj));
            } else {
                gobj_trace_msg(gobj, "💎💎Task END ⏫⏫ 🔴 ERROR, gobj %s", gobj_name(gobj));
            }
        } else {
            gobj_trace_msg(gobj, "💎💎Task END ⏫⏫ 🔵 OK, gobj %s", gobj_name(gobj));
        }
    }

    /*
     *  Stopped, and a volatile one its destroy posted, BEFORE the end is
     *  published: the publication is the last thing done with the task here,
     *  so what a subscriber does with it there stands (it starts it again,
     *  or destroys it, which drops the posted destroy)
     */
    if(gobj_is_running(gobj)) {
        gobj_stop(gobj);
    }
    if(gobj_is_volatil(gobj)) {
        json_t *kw_destroy = json_pack("{s:i, s:I}", "result", result, "run", priv->run);
        if(gobj_post_event(gobj, EV_FINISH_TASK, kw_destroy, gobj) < 0) {
            // Error already logged: the task stays, its owner destroys it with its own
        }
    }

    gobj_publish_event(gobj,
        EV_END_TASK,
        kw_task
    );
    return 0;
}

/***************************************************************************
 *  Decide the end of the task: it runs in the next turn of the loop
 *  (ac_finish_task), never inside the dispatch that decides it.
 ***************************************************************************/
PRIVATE int end_task(hgobj gobj, int result)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kw_finish = json_pack("{s:i, s:I}", "result", result, "run", priv->run);
    if(gobj_post_event(gobj, EV_FINISH_TASK, kw_finish, gobj) < 0) {
        // Error already logged: an end in place is better than no end at all
        return stop_task(gobj, result);
    }
    gobj_change_state(gobj, ST_WAIT_STOPPED);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int execute_action(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->idx_job > priv->max_job) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cur_job index overflow",
            "cur_job",      "%d", priv->idx_job,
            "max_job",      "%d", priv->max_job,
            NULL
        );
        end_task(gobj, -2); // -2 WARNING about incomplete task
        return 0;
    }
    json_t *jn_job_ = json_array_get(priv->jobs, priv->idx_job);
    if(!jn_job_) {
        end_task(gobj, 0);
        return 0;
    }

    const char *action = kw_get_str(gobj, jn_job_, "exec_action", "", KW_REQUIRED);
    json_int_t exec_timeout = kw_get_int(gobj, jn_job_, "exec_timeout", priv->timeout, 0);

    if(gobj_trace_level(gobj) & (TRACE_MESSAGES|TRACE_MESSAGES2)) {
        gobj_trace_msg(gobj, "💎💎Task ⏩ exec ACTION %s(%d '%s')", gobj_name(gobj), priv->idx_job, action);
    }

    int idx_job = priv->idx_job;
    json_int_t run = priv->run;
    int ret = (int)(size_t)gobj_local_method(
        priv->gobj_jobs,
        action,
        0,
        gobj
    );

    if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
        json_t *kw_task = json_pack("{s:O, s:O}",
            "input_data", gobj_read_json_attr(gobj, "input_data"),
            "output_data", gobj_read_json_attr(gobj, "output_data")
        );
        if(ret < 0) {
            gobj_trace_json_masked(gobj, kw_task,
                "💎💎Task ⏪ exec ACTION %s(%d '%s') 🔴 ERROR",
                gobj_name(gobj), priv->idx_job, action
            );
        } else {
            gobj_trace_json_masked(gobj, kw_task,
                "💎💎Task ⏪ exec ACTION %s(%d '%s') 🔵 OK",
                gobj_name(gobj), priv->idx_job, action
            );
        }
        json_decref(kw_task);
    } else if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        if(ret < 0) {
            gobj_trace_msg(gobj, "💎💎Task ⏪ exec ACTION %s(%d '%s') 🔴 ERROR",
                gobj_name(gobj), priv->idx_job, action
            );
        } else {
            gobj_trace_msg(gobj, "💎💎Task ⏪ exec ACTION %s(%d '%s') 🔵 OK",
                gobj_name(gobj), priv->idx_job, action
            );
        }
    }

    if(!gobj_is_running(gobj) || priv->run != run || priv->idx_job != idx_job ||
            !gobj_in_this_state(gobj, ST_IDLE)) {
        return 0;   // stopped in the action, the result came inside it, or a new run: the task went on without this call
    }

    if(ret < 0) {
        end_task(gobj, -1);
    } else if(priv->armed_job != priv->idx_job) {
        // a job run again (EV_ON_OPEN) keeps its time: a connection that breaks sooner would keep it for ever
        priv->armed_job = priv->idx_job;
        set_timeout(priv->timer, exec_timeout);
    }

    return 0;
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *  Connected
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    execute_action(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Disconnected
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_job_ = json_array_get(priv->jobs, priv->idx_job);

    const char *action = kw_get_str(gobj, jn_job_, "exec_result", "", KW_REQUIRED);

    if(gobj_trace_level(gobj) & (TRACE_MESSAGES|TRACE_MESSAGES2)) {
        gobj_trace_msg(gobj, "💎💎Task ⏩ exec RESULT %s(%d '%s')", gobj_name(gobj), priv->idx_job, action);
    }

    /*
     *  kw_incref(), not json_incref(): the lmethod will KW_DECREF() this kw,
     *  and kw_decref() drops the serialized binary fields (gbuffer) on EVERY
     *  call, not just the last one. A json_incref() here would leave the
     *  gbuffer with one incref less than its decrefs: double free.
     */
    json_int_t run = priv->run;
    int ret = (int)(size_t)gobj_local_method(
        priv->gobj_jobs,
        action,
        kw_incref(kw),
        gobj
    );

    if(gobj_trace_level(gobj) & TRACE_MESSAGES2) {
        json_t *kw_task = json_pack("{s:O, s:O}",
            "input_data", gobj_read_json_attr(gobj, "input_data"),
            "output_data", gobj_read_json_attr(gobj, "output_data")
        );
        if(ret < 0) {
            gobj_trace_json_masked(gobj, kw_task,
                "💎💎Task ⏪ exec RESULT %s(%d '%s') 🔴 ERROR",
                gobj_name(gobj), priv->idx_job, action
            );
        } else {
            gobj_trace_json_masked(gobj, kw_task,
                "💎💎Task ⏪ exec RESULT %s(%d '%s') 🔵 OK",
                gobj_name(gobj), priv->idx_job, action
            );
        }
        json_decref(kw_task);
    } else if(gobj_trace_level(gobj) & TRACE_MESSAGES) {
        if(ret < 0) {
            gobj_trace_msg(gobj, "💎💎Task ⏪ exec RESULT %s(%d '%s') 🔴 ERROR",
                gobj_name(gobj), priv->idx_job, action
            );
        } else {
            gobj_trace_msg(gobj, "💎💎Task ⏪ exec RESULT %s(%d '%s') 🔵 OK",
                gobj_name(gobj), priv->idx_job, action
            );
        }
    }

    if(!gobj_is_running(gobj) || priv->run != run) {
        /*
         *  Stopped inside its result (its owner stopped it in what the
         *  result published), and perhaps started again: the run of this
         *  result is over, no next job
         */
        KW_DECREF(kw)
        return 0;
    }
    if(ret < 0) {
        end_task(gobj, -1);
    } else {
        priv->idx_job++;
        execute_action(gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    if(gobj_is_volatil(gobj)) {
        gobj_destroy(gobj);
    }
    return 0;
}

/***************************************************************************
 *  Timeout waiting result. It comes inside the publication of the task's
 *  own C_TIMER: the end runs in the next turn (end_task).
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    json_t *output_data = gobj_read_json_attr(gobj, "output_data");
    json_object_set_new(
        output_data,
        "comment",
        json_sprintf("Task failed by timeout")
    );

    KW_DECREF(kw)
    end_task(gobj, -2); // -2 WARNING about incomplete task
    return 0;
}

/***************************************************************************
 *  The end of the task, in its own turn of the loop. Its owner may have
 *  acted while it waited:
 *  - started the task again (a run after the one that ended): this end is
 *    not the run's that is going on, and it is dropped -- in ST_IDLE, or
 *    in ST_WAIT_STOPPED when the new run has ended too, its own end posted
 *    after this one;
 *  - stopped it: the owner left the task, and hears no end. A volatile one
 *    is destroyed all the same, as its end would have done.
 ***************************************************************************/
PRIVATE int ac_finish_task(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int result = (int)kw_get_int(gobj, kw, "result", -2, KW_REQUIRED);
    json_int_t run = kw_get_int(gobj, kw, "run", 0, KW_REQUIRED);
    KW_DECREF(kw)

    if(run != priv->run) {
        if(gobj_trace_level(gobj) & (TRACE_MESSAGES|TRACE_MESSAGES2)) {
            gobj_trace_msg(gobj, "💎💎Task ⏳ end of a run before a restart, ignored, gobj %s",
                gobj_name(gobj)
            );
        }
        return 0;
    }

    if(!gobj_is_running(gobj)) {
        if(gobj_trace_level(gobj) & (TRACE_MESSAGES|TRACE_MESSAGES2)) {
            gobj_trace_msg(gobj, "💎💎Task ⏳ stopped: by its owner before its end, or its end already published, gobj %s",
                gobj_name(gobj)
            );
        }
        if(gobj_is_volatil(gobj)) {
            gobj_destroy(gobj);
        }
        return 0;
    }

    stop_task(gobj, result);
    return 0;
}

/***************************************************************************
 *  The end of the task waits for its turn: what gobj_results says now is
 *  about a job that is over. Up to 7.26.9 the task was destroyed by then,
 *  and none of this reached it.
 ***************************************************************************/
PRIVATE int ac_late_event(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_trace_level(gobj) & (TRACE_MESSAGES|TRACE_MESSAGES2)) {
        gobj_trace_msg(gobj, "💎💎Task ⏳ %s after its end, ignored, gobj %s",
            event, gobj_name(gobj)
        );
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
    .mt_writing = mt_writing,
    .mt_reading = mt_reading,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TASK);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_END_TASK);
GOBJ_DEFINE_EVENT(EV_FINISH_TASK);  // private: posted to itself, the end of the task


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
        {EV_ON_MESSAGE,             ac_on_message,          0},
        {EV_ON_OPEN,                ac_on_open,             0},
        {EV_ON_CLOSE,               ac_on_close,            0},
        {EV_TIMEOUT,                ac_timeout,             0},
        {EV_STOPPED,                ac_stopped,             0},
        {EV_FINISH_TASK,            ac_finish_task,         0}, // only the end of a run before a restart
        {0,0,0}
    };
    ev_action_t st_wait_stopped[] = {
        {EV_FINISH_TASK,            ac_finish_task,         0},
        {EV_ON_MESSAGE,             ac_late_event,          0},
        {EV_ON_OPEN,                ac_late_event,          0},
        {EV_ON_CLOSE,               ac_late_event,          0},
        {EV_TIMEOUT,                ac_late_event,          0},
        {EV_STOPPED,                ac_late_event,          0},
        {0,0,0}
    };
    states_t states[] = {
        {ST_IDLE,           st_idle},
        {ST_WAIT_STOPPED,   st_wait_stopped},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_END_TASK,       EVF_OUTPUT_EVENT},

        {EV_ON_MESSAGE,     0},
        {EV_ON_OPEN,        0},
        {EV_ON_CLOSE,       0},
        {EV_TIMEOUT,        0},
        {EV_STOPPED,        0},
        {EV_FINISH_TASK,    0},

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
        0,  //lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,  // authz_table,
        command_table,  // command_table,
        s_user_trace_level,  // s_user_trace_level
        0   // gclass_flag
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
PUBLIC int register_c_task(void)
{
    return create_gclass(C_TASK);
}
