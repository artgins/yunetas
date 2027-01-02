/***********************************************************************
 *          c_task_manager.c
 *          Task_manager GClass.
 *
 *          The long tasks of a yuno, as a service: each one a C_TASK with
 *          a record that clients see, follow and command.
 *
 *  The design is kernel/c/root-linux/DESIGN-task-manager.md.
 *
 *  Task kinds: what a project writes
 *  ---------------------------------
 *  A kind names, in the attr `kinds` or with the command `add-task-kind`:
 *
 *      "update-node": {
 *          "gobj_jobs": "deploy",              a service of the project
 *          "build_jobs": "build_update_node",  its local method: the list of jobs
 *          "worker_gclass": "C_NODE_STEP",     one worker per task does the jobs
 *          "unique_by": ["node"]               optional: one live task per value
 *      }
 *
 *  `build_jobs` gets {task_kind, task_params, task_group} and returns the
 *  list of jobs (owned by the caller). A job is a dict:
 *
 *      action          the local method of gobj_jobs that starts the job
 *      result          the local method that reads the result, optional:
 *                      without it a worker's result < 0 stops the task
 *      exec_timeout    ms, 0 no limit. Without it, the default of C_TASK
 *      turn            the name of a shared resource: one job of the yuno
 *                      at a time holds it
 *      after_group     the job runs when the other tasks of its group ended.
 *                      A number orders the ones that wait so: the lowest
 *                      runs first, and true is 1
 *      group_parallel  with after_group: how many tasks of the same number
 *                      run at once. 1 without it, 0 is no limit
 *      needs_group_done    with after_group: if a task of the group ended
 *                      failed, timeout or stopped, the job does not run and
 *                      the task ends stopped
 *      stop_at_failures    with after_group, in place of needs_group_done:
 *                      the same when that number of tasks ended so. The
 *                      ones that run already go on
 *      needs_previous_done     with after_group: the same when a task with a
 *                      lower number, or with no after_group, ended so. A
 *                      number N in place of true: with a number up to N
 *      question        a dict: the job asks a person (no action), no limit
 *      other keys      the job's own data
 *
 *  The methods of a kind get `src` = the C_TASK (its worker is
 *  gobj_bottom_gobj(src)) and a kw that they own:
 *      action: {task_id, task_kind, task_group, task_params, idx_job, job}
 *      result: the same, and {result, skipped, why, detail, data} of the worker
 *  `idx_job` is the index in the list of the record, `job` a copy of the job.
 *
 *  The worker
 *  ----------
 *  The manager creates one worker per task, a plain child of the manager
 *  (not a pure child, no subscriber), and writes task_id, task_kind,
 *  task_group and task_params in the attrs of those names that the worker's
 *  gclass declares. So the gclass uses the SERVICE subscription model: it
 *  subscribes nobody, and the C_TASK subscribes to it at its start. The
 *  worker publishes EV_ON_MESSAGE {result, skipped, why, detail, data} when a
 *  job ends; and EV_ON_OPEN/EV_ON_CLOSE with an attr "connected" when it
 *  depends on a link. It may subscribe to EV_TASK_CHANGED of the manager, and
 *  then it posts to itself and acts there, never inside that publication.
 *
 *  How a task runs: the manager wraps the methods
 *  -----------------------------------------------
 *  The record keeps the jobs as `build_jobs` made them, with the waits of
 *  the manager put before them ({"manager": true, "wait": "group", "order":
 *  1, "parallel": 1, "needs_done": false, "stop_at_failures": 0,
 *  "needs_previous_done": false} before a job with after_group,
 *  {"manager": true, "wait": "turn", "turn": ...} before a job with a turn).
 *  The C_TASK of the task gets only
 *  {exec_action, exec_result, exec_timeout} per job: the methods of the
 *  manager (task_action, task_question, task_take_turn, task_wait_group,
 *  task_result), which find the job of the record with the idx_job of the
 *  C_TASK, write the record, and call the methods of the kind. The manager
 *  is the gobj_jobs of every C_TASK, and a C_TASK carries the task_id as
 *  its name. A wait of the manager (a turn, the group, a question) ends with
 *  an EV_ON_MESSAGE {result: 0} that the manager sends to the C_TASK, from an
 *  event it posts to itself (EV_WAIT_OVER): never inside the call that
 *  decides it. A C_TASK runs its job again at each EV_ON_OPEN of its worker:
 *  a wait that began already stays as it is, once in its queue.
 *
 *  The end
 *  -------
 *  At EV_END_TASK the record ends as done (0), failed (-1), timeout (-2), or
 *  stopped when a soft stop was asked. A stop at once (force=1, or a task
 *  that waits in a job of the manager) stops the C_TASK, which then
 *  publishes no EV_END_TASK, and the manager writes the end itself. In both
 *  cases the turns of the task go back, and the C_TASK and the worker are
 *  destroyed from an event that the manager posts to itself (EV_DESTROY_TASK).
 *
 *  Each change of a record publishes EV_TASK_CHANGED {task: <a copy of the
 *  record>}, whose `seq` grows. A subscriber takes only some tasks with a
 *  __filter__ on the record: {"task": {"task_group": "update-all"}}.
 *
 *  The store and the resume
 *  ------------------------
 *  Each change of a record is also appended, whole, to the timeranger2 topic
 *  "tasks" (key task_id, time key tm) of the store in `tranger_path` (built
 *  under the store of the yuno when empty). The store is a C_TRANGER
 *  service, "tranger_<name of the manager>", opened in mt_play and closed in
 *  mt_pause. The record carries the input_data and output_data of its C_TASK
 *  as they are at each change.
 *
 *  At the play the manager reads the last record of each key, forgets (and
 *  deletes from the store) the tasks that ended more than keep_history_days
 *  ago, and resumes the live ones:
 *      - a task of a kind that is not registered ends failed, unknown-kind;
 *      - a task that was stopping ends stopped: its job does not run again;
 *      - each turn goes first to the task that held it (turns_held);
 *      - the tasks that ran start before the tasks that waited, so they are
 *        the first in the queues of the turns and the groups;
 *      - a task starts again at its job, or at the wait for the turn just
 *        before it when the job has a turn: a job never runs without its
 *        turn. So the action of a job must be safe to run twice;
 *      - a question answered at the stop is not asked again.
 *  A store that does not open is an ERROR at `on_critical_error`: with the
 *  default (2) the yuno exits; with 0 the manager plays and takes no task
 *  (tasks_ready stays false) until it plays again.
 *
 *  Permissions
 *  -----------
 *  Each command is SDF_AUTHZ_X: its permission is asked when the yuno sets
 *  `enable_command_authz`. EV_TASK_CHANGED is EVF_AUTHZ_SUBSCRIBE: asked when
 *  the yuno sets `enable_subscription_authz`. `add-task-kind` from outside
 *  the yuno ALWAYS asks its permission (fail-closed): a kind names the
 *  service, the method and the gclass that the manager runs.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <time.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include <kwid.h>
#include <command_parser.h>
#include <timeranger2.h>

#include "msg_ievent.h"
#include "yunetas_environment.h"
#include "c_tranger.h"
#include "c_task.h"
#include "c_task_manager.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SECONDS_IN_A_DAY    86400
#define TOPIC_TASKS         "tasks"
#define TASKS_NOT_READABLE  "The store of the tasks is encrypted, and its keys do not read all of it (keys_file): the manager takes no task"

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    json_t *record;     // the record of the task (in priv->tasks)
    json_t *run;        // its gobjs (in priv->runs)
    json_t *job;        // the job that runs (in the record)
    int idx_job;        // its index in the jobs of the record
} job_ref_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int save_record(hgobj gobj, json_t *record);
PRIVATE int finish_task(
    hgobj gobj,
    json_t *record,
    const char *state,
    const char *why,
    const char *detail,
    const char *job_result
);
PRIVATE void check_group(hgobj gobj, const char *task_group);
PRIVATE int check_kind(hgobj gobj, const char *task_kind, json_t *kind, json_t **comment);
PRIVATE BOOL state_is_live(const char *state);
PRIVATE BOOL is_yes(json_t *value);
PRIVATE void drop_runs(hgobj gobj);
PRIVATE json_t *build_record(
    hgobj gobj,
    const char *task_kind,
    json_t *task_params,
    const char *task_group,
    const char *created_by,
    json_t *pending,
    json_t **comment
);
PRIVATE json_t *first_live_task_of_group(hgobj gobj, const char *task_group);
PRIVATE int start_task(hgobj gobj, json_t *record, int offset);
PRIVATE void forget_old_tasks(hgobj gobj);
PRIVATE int stop_one_task(hgobj gobj, json_t *record, BOOL force, const char *why, const char *detail);
PRIVATE json_t *find_group_failures(hgobj gobj, const char *group_id);
PRIVATE BOOL wait_can_fail(hgobj gobj, json_t *wait);
PRIVATE json_t *failure_that_stops(hgobj gobj, json_t *failures, json_t *wait);
PRIVATE void set_record_state(json_t *record, const char *state, const char *why, const char *detail);
PRIVATE int post_wait_over(hgobj gobj, json_t *record, json_t *data);
PRIVATE hgobj run_task(hgobj gobj, json_t *run);
PRIVATE void write_job_result(
    hgobj gobj,
    job_ref_t *ref,
    const char *result,
    const char *why,
    const char *detail,
    json_t *data    // not owned
);
PRIVATE hgobj run_worker(hgobj gobj, json_t *run);
PRIVATE int open_store(hgobj gobj);
PRIVATE void close_store(hgobj gobj);
PRIVATE int load_tasks(hgobj gobj);
PRIVATE void resume_tasks(hgobj gobj);
GOBJ_DECLARE_EVENT(EV_WAIT_OVER);       // defined with the gclass, below
GOBJ_DECLARE_EVENT(EV_DESTROY_TASK);    // defined with the gclass, below

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_create_task(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_create_tasks(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_tasks(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_task_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_stop_task(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_answer_task(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_add_task_kind(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_task_kinds(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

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
PRIVATE sdata_desc_t pm_create_task[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "task_kind",    0,              0,          "The kind of the task"),
SDATAPM (DTP_DICT,      "task_params",  0,              0,          "The parameters of the task"),
SDATAPM (DTP_STRING,    "task_group",   0,              0,          "Optional: the group of the task. It must have no live task"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_create_tasks[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "task_group",   0,              0,          "The group of the tasks. It must have no live task"),
SDATAPM (DTP_LIST,      "task_list",    0,              0,          "The tasks: [{task_kind, task_params}]. If one is refused, none is made"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_tasks[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "task_kind",    0,              0,          "Only the tasks of this kind"),
SDATAPM (DTP_STRING,    "task_group",   0,              0,          "Only the tasks of this group"),
SDATAPM (DTP_STRING,    "task_state",   0,              0,          "Only the tasks in this state"),
SDATAPM (DTP_INTEGER,   "ended_days",   0,              0,          "The ended tasks of the last days. Default: the attr list_ended_days"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_task_status[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "task_id",      0,              0,          "The task"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_stop_task[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "task_id",      0,              0,          "The task to stop"),
SDATAPM (DTP_STRING,    "task_group",   0,              0,          "Or every live task of this group"),
SDATAPM (DTP_BOOLEAN,   "force",        0,              0,          "Stop now, also the job that runs. Default: the job that runs ends first"),
SDATAPM (DTP_STRING,    "why",          0,              "stop-task", "A short key: why the task stops"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_answer_task[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "task_id",      0,              0,          "The task that asks"),
SDATAPM (DTP_JSON,      "answer",       0,              0,          "The answer: one of the options of the question, if it has them"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_add_task_kind[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "task_kind",    0,              0,          "The name of the kind"),
SDATAPM (DTP_STRING,    "gobj_jobs",    0,              0,          "The service with the local methods of the kind"),
SDATAPM (DTP_STRING,    "build_jobs",   0,              0,          "Its local method that makes the list of jobs"),
SDATAPM (DTP_STRING,    "worker_gclass",0,              0,          "The gclass of the worker of each task"),
SDATAPM (DTP_LIST,      "unique_by",    0,              0,          "Optional: keys of task_params. One live task of the kind per value"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),

/*-CMD2---type----------name----------------flag------------ali-items---------------json_fn-------------description--*/
SDATACM2 (DTP_SCHEMA,   "create-task",      SDF_AUTHZ_X,    0,  pm_create_task,     cmd_create_task,    "Make and start a task"),
SDATACM2 (DTP_SCHEMA,   "create-tasks",     SDF_AUTHZ_X,    0,  pm_create_tasks,    cmd_create_tasks,   "Make a group of tasks at once: every record first, then every start"),
SDATACM2 (DTP_SCHEMA,   "list-tasks",       SDF_AUTHZ_X,    0,  pm_list_tasks,      cmd_list_tasks,     "The live tasks, and the tasks ended in the last days"),
SDATACM2 (DTP_SCHEMA,   "task-status",      SDF_AUTHZ_X,    0,  pm_task_status,     cmd_task_status,    "The record of a task"),
SDATACM2 (DTP_SCHEMA,   "stop-task",        SDF_AUTHZ_X,    0,  pm_stop_task,       cmd_stop_task,      "Stop a task, or every live task of a group"),
SDATACM2 (DTP_SCHEMA,   "answer-task",      SDF_AUTHZ_X,    0,  pm_answer_task,     cmd_answer_task,    "Answer the question of a task"),
SDATACM2 (DTP_SCHEMA,   "add-task-kind",    SDF_AUTHZ_X,    0,  pm_add_task_kind,   cmd_add_task_kind,  "Add a task kind"),
SDATACM2 (DTP_SCHEMA,   "list-task-kinds",  SDF_AUTHZ_X,    0,  0,                  cmd_list_task_kinds,"The task kinds"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_DICT,    "kinds",            SDF_RD,             "{}",       "The task kinds: {task_kind: {gobj_jobs, build_jobs, worker_gclass, unique_by}}. Also the command add-task-kind"),
SDATA (DTP_INTEGER, "keep_history_days",SDF_WR,             "90",       "The tasks that ended more days ago are forgotten: out of memory, and their keys deleted from the store. 0: no limit, every task stays"),
SDATA (DTP_INTEGER, "list_ended_days",  SDF_WR,             "7",        "list-tasks shows the tasks ended in the last days (its ended_days)"),
SDATA (DTP_STRING,  "tranger_path",     SDF_RD,             "",         "The store of the tasks (a timeranger2 database). Empty: <store of the yuno>/<role>/<realm owner>/<realm id>/<name of the manager>"),
SDATA (DTP_INTEGER, "on_critical_error",SDF_RD,             "2",        "A store that does not open, and the critical errors of the store (its C_TRANGER): 2 (LOG_OPT_EXIT_ZERO) exits the yuno with code 0. 0: the yuno goes on, and the manager takes no task until it plays again with its store open"),
SDATA (DTP_STRING,  "keys_file",        SDF_RD,             "",         "Encryption at rest of the tasks: the keys_file of the C_TRANGER of their store, the path of the file with its keys, never the keys. A store whose keys do not load, or lack a version, does not open (on_critical_error). Empty: a plain store"),
SDATA (DTP_BOOLEAN, "tasks_ready",      SDF_RD|SDF_STATS,   "0",        "TRUE when the manager takes tasks: while it plays with its store open"),
SDATA (DTP_INTEGER, "tasks_running",    SDF_RD|SDF_STATS,   "0",        "Tasks running or stopping"),
SDATA (DTP_INTEGER, "tasks_waiting",    SDF_RD|SDF_STATS,   "0",        "Tasks waiting for a turn, their group or an answer"),
SDATA (DTP_INTEGER, "tasks_ended",      SDF_RD|SDF_STATS,   "0",        "Ended tasks in memory"),
SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_POINTER, "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER, "user_data2",       0,                  0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_TASKS     = 0x0001,
    TRACE_TASKS2    = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"tasks",           "Trace each change of a task record"},
{"tasks2",          "Trace each change of a task record, with the record"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATAAUTHZ (DTP_SCHEMA, "add-task-kind",    0,      0,      0,      "Permission to add a task kind from outside the yuno: it picks the service, the method and the gclass that run. Always asked, whatever enable_command_authz says"),
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    json_t *kinds;              // the attr "kinds"
    json_int_t keep_history_days;
    json_int_t list_ended_days;

    BOOL ready;
    hgobj gobj_tranger;         // the store: a C_TRANGER service, while the manager plays
    json_t *tranger;
    json_int_t run_seq;         // the last run made: a wait posted for an older run is ignored
    json_t *tasks;              // {task_id: record}: live and ended
    json_t *runs;               // {task_id: {task, worker, offset, job_idx, job_started_at, run_seq}}
    json_t *turns;              // {turn: {holder: task_id or "", queue: [task_id]}}
    json_t *group_queues;       // {task_group: [task_id]}: waiting in an after_group job, by arrival
    BOOL checking_group;

    char last_id_stamp[32];
    int last_id_seq;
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

    priv->tasks = json_object();
    priv->runs = json_object();
    priv->turns = json_object();
    priv->group_queues = json_object();

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(kinds,                 gobj_read_json_attr)
    SET_PRIV(keep_history_days,     gobj_read_integer_attr)
    SET_PRIV(list_ended_days,       gobj_read_integer_attr)

    const char *task_kind;
    json_t *kind;
    void *n;
    json_object_foreach_safe(priv->kinds, n, task_kind, kind) {
        json_t *comment = NULL;
        if(check_kind(gobj, task_kind, kind, &comment) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Task kind refused",
                "task_kind",    "%s", task_kind,
                "comment",      "%s", json_string_value(comment),
                NULL
            );
            JSON_DECREF(comment)
            json_object_del(priv->kinds, task_kind);
        }
    }
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(keep_history_days,   gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(list_ended_days,   gobj_read_integer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method reading
 ***************************************************************************/
PRIVATE SData_Value_t mt_reading(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    SData_Value_t v = {0,{0}};
    int which;
    if(strcmp(name, "tasks_running")==0) {
        which = 0;
    } else if(strcmp(name, "tasks_waiting")==0) {
        which = 1;
    } else if(strcmp(name, "tasks_ended")==0) {
        which = 2;
    } else {
        return v;
    }

    json_int_t count = 0;
    const char *task_id;
    json_t *record;
    json_object_foreach(priv->tasks, task_id, record) {
        const char *state = kw_get_str(gobj, record, "state", "", KW_REQUIRED);
        int is;
        if(!state_is_live(state)) {
            is = 2;
        } else if(strncmp(state, "waiting_", 8)==0) {
            is = 1;
        } else {
            is = 0;
        }
        if(is == which) {
            count++;
        }
    }
    v.found = 1;
    v.v.i = count;
    return v;
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->tasks)
    JSON_DECREF(priv->runs)
    JSON_DECREF(priv->turns)
    JSON_DECREF(priv->group_queues)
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
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->ready = FALSE;
    gobj_write_bool_attr(gobj, "tasks_ready", FALSE);
    drop_runs(gobj);
    close_store(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(open_store(gobj) < 0) {
        return 0;   // Error already logged: the manager plays and takes no task
    }
    if(load_tasks(gobj) < 0) {
        close_store(gobj);
        return 0;   // Error already logged
    }
    forget_old_tasks(gobj);

    priv->ready = TRUE;
    gobj_write_bool_attr(gobj, "tasks_ready", TRUE);
    resume_tasks(gobj);

    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->ready = FALSE;
    gobj_write_bool_attr(gobj, "tasks_ready", FALSE);
    drop_runs(gobj);
    close_store(gobj);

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
    /*
     *  The authzs doc is a LIST: it goes in `jn_data`, never in
     *  `jn_comment`, which must be a json string -- the client reads it
     *  with kw_get_str(). And a command handler must always come back
     *  through msg_iev_build_response(): it is what sets `__md_iev__`
     *  back, and an answer without it never reaches the requester.
     */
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

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *build_not_ready_response(hgobj gobj, json_t *kw)
{
    return msg_iev_build_response(
        gobj,
        -1,
        json_sprintf("%s: the task manager does not take tasks: it is not playing, or its store did not open",
            gobj_yuno_role_plus_name()
        ),
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_create_task(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->ready) {
        return build_not_ready_response(gobj, kw);
    }

    const char *task_kind = kw_get_str(gobj, kw, "task_kind", "", 0);
    json_t *task_params = kw_get_dict(gobj, kw, "task_params", 0, 0);
    const char *task_group = kw_get_str(gobj, kw, "task_group", "", 0);
    const char *created_by = kw_get_str(gobj, kw, "__username__", "", 0);

    if(!empty_string(task_group)) {
        json_t *live = first_live_task_of_group(gobj, task_group);
        if(live) {
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: the task group '%s' has a live task (%s): it was created already",
                    gobj_yuno_role_plus_name(), task_group,
                    kw_get_str(gobj, live, "task_id", "", KW_REQUIRED)
                ),
                0,
                0,
                kw  // owned
            );
        }
    }

    json_t *comment = NULL;
    json_t *record = build_record(
        gobj, task_kind, task_params, task_group, created_by, NULL, &comment
    );
    if(!record) {
        json_t *jn_comment = json_sprintf("%s: %s",
            gobj_yuno_role_plus_name(), json_string_value(comment)
        );
        JSON_DECREF(comment)
        return msg_iev_build_response(gobj, -1, jn_comment, 0, 0, kw);
    }

    forget_old_tasks(gobj);
    const char *task_id = kw_get_str(gobj, record, "task_id", "", KW_REQUIRED);
    json_object_set_new(priv->tasks, task_id, record);
    save_record(gobj, record);
    start_task(gobj, record, 0);

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        kw_duplicate(gobj, record),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_create_tasks(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->ready) {
        return build_not_ready_response(gobj, kw);
    }

    const char *task_group = kw_get_str(gobj, kw, "task_group", "", 0);
    json_t *task_list = kw_get_list(gobj, kw, "task_list", 0, 0);
    const char *created_by = kw_get_str(gobj, kw, "__username__", "", 0);

    if(empty_string(task_group)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: what task_group?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(json_array_size(task_list)==0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: what task_list? A list of {task_kind, task_params}",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }
    json_t *live = first_live_task_of_group(gobj, task_group);
    if(live) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the task group '%s' has a live task (%s): it was created already",
                gobj_yuno_role_plus_name(), task_group,
                kw_get_str(gobj, live, "task_id", "", KW_REQUIRED)
            ),
            0,
            0,
            kw  // owned
        );
    }

    /*
     *  Every record first: a task that starts sees the whole group
     */
    json_t *pending = json_array();
    size_t idx;
    json_t *item;
    json_array_foreach(task_list, idx, item) {
        json_t *comment = NULL;
        json_t *record = NULL;
        if(!json_is_object(item)) {
            comment = json_string("it is not a dict {task_kind, task_params}");
        } else {
            json_t *task_params = json_object_get(item, "task_params");
            if(task_params && !json_is_object(task_params)) {
                comment = json_string("its task_params is not a dict");
            } else {
                record = build_record(
                    gobj,
                    kw_get_str(gobj, item, "task_kind", "", 0),
                    task_params,
                    task_group,
                    created_by,
                    pending,
                    &comment
                );
            }
        }
        if(!record) {
            json_t *jn_comment = json_sprintf("%s: task %d of task_list: %s",
                gobj_yuno_role_plus_name(), (int)idx, json_string_value(comment)
            );
            JSON_DECREF(comment)
            JSON_DECREF(pending)
            return msg_iev_build_response(gobj, -1, jn_comment, 0, 0, kw);
        }
        json_array_append_new(pending, record);
    }

    forget_old_tasks(gobj);
    json_t *record;
    json_array_foreach(pending, idx, record) {
        const char *task_id = kw_get_str(gobj, record, "task_id", "", KW_REQUIRED);
        json_object_set(priv->tasks, task_id, record);
    }
    json_array_foreach(pending, idx, record) {
        save_record(gobj, record);
        start_task(gobj, record, 0);
    }

    json_t *jn_data = json_array();
    json_array_foreach(pending, idx, record) {
        json_array_append_new(jn_data, kw_duplicate(gobj, record));
    }
    JSON_DECREF(pending)

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_tasks(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_kind = kw_get_str(gobj, kw, "task_kind", "", 0);
    const char *task_group = kw_get_str(gobj, kw, "task_group", "", 0);
    const char *task_state = kw_get_str(gobj, kw, "task_state", "", 0);
    json_int_t ended_days = kw_get_int(gobj, kw, "ended_days", priv->list_ended_days, 0);
    json_int_t ended_since = (json_int_t)time_in_seconds() - ended_days * SECONDS_IN_A_DAY;

    json_t *jn_data = json_array();
    const char *task_id;
    json_t *record;
    json_object_foreach(priv->tasks, task_id, record) {
        const char *state = kw_get_str(gobj, record, "state", "", KW_REQUIRED);
        if(!empty_string(task_kind) &&
                strcmp(task_kind, kw_get_str(gobj, record, "task_kind", "", 0))!=0) {
            continue;
        }
        if(!empty_string(task_group) &&
                strcmp(task_group, kw_get_str(gobj, record, "task_group", "", 0))!=0) {
            continue;
        }
        if(!empty_string(task_state) && strcmp(task_state, state)!=0) {
            continue;
        }
        if(!state_is_live(state) && kw_get_int(gobj, record, "ended_at", 0, 0) < ended_since) {
            continue;
        }
        json_array_append_new(jn_data, kw_duplicate(gobj, record));
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_task_status(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, kw, "task_id", "", 0);
    json_t *record = json_object_get(priv->tasks, task_id);
    if(!record) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: task not found: '%s'", gobj_yuno_role_plus_name(), task_id),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        kw_duplicate(gobj, record),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_stop_task(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->ready) {
        return build_not_ready_response(gobj, kw);
    }

    const char *task_id = kw_get_str(gobj, kw, "task_id", "", 0);
    const char *task_group = kw_get_str(gobj, kw, "task_group", "", 0);
    BOOL force = kw_get_bool(gobj, kw, "force", 0, 0);
    const char *why = kw_get_str(gobj, kw, "why", "stop-task", 0);
    if(empty_string(why)) {
        why = "stop-task";
    }

    json_t *targets = json_array();
    if(!empty_string(task_id)) {
        json_t *record = json_object_get(priv->tasks, task_id);
        if(!record) {
            JSON_DECREF(targets)
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: task not found: '%s'", gobj_yuno_role_plus_name(), task_id),
                0,
                0,
                kw  // owned
            );
        }
        if(!state_is_live(kw_get_str(gobj, record, "state", "", KW_REQUIRED))) {
            JSON_DECREF(targets)
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: the task '%s' ended already", gobj_yuno_role_plus_name(), task_id),
                0,
                0,
                kw  // owned
            );
        }
        json_array_append(targets, record);

    } else if(!empty_string(task_group)) {
        const char *id;
        json_t *record;
        json_object_foreach(priv->tasks, id, record) {
            if(strcmp(task_group, kw_get_str(gobj, record, "task_group", "", 0))==0 &&
                    state_is_live(kw_get_str(gobj, record, "state", "", KW_REQUIRED))) {
                json_array_append(targets, record);
            }
        }
        if(json_array_size(targets)==0) {
            JSON_DECREF(targets)
            return msg_iev_build_response(
                gobj,
                -1,
                json_sprintf("%s: the task group '%s' has no live task",
                    gobj_yuno_role_plus_name(), task_group
                ),
                0,
                0,
                kw  // owned
            );
        }

    } else {
        JSON_DECREF(targets)
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: what task_id or task_group?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }

    size_t idx;
    json_t *record;
    json_array_foreach(targets, idx, record) {
        if(state_is_live(kw_get_str(gobj, record, "state", "", KW_REQUIRED))) {
            stop_one_task(gobj, record, force, why, "");
        }   // else: it needed its group done, and the stop of another one ended it
    }

    json_t *jn_data = json_array();
    json_array_foreach(targets, idx, record) {
        json_array_append_new(jn_data, kw_duplicate(gobj, record));
    }
    JSON_DECREF(targets)

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_data,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_answer_task(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->ready) {
        return build_not_ready_response(gobj, kw);
    }

    const char *task_id = kw_get_str(gobj, kw, "task_id", "", 0);
    json_t *answer = json_object_get(kw, "answer");
    const char *answered_by = kw_get_str(gobj, kw, "__username__", "", 0);

    json_t *record = json_object_get(priv->tasks, task_id);
    if(!record) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: task not found: '%s'", gobj_yuno_role_plus_name(), task_id),
            0,
            0,
            kw  // owned
        );
    }
    if(strcmp(kw_get_str(gobj, record, "state", "", KW_REQUIRED), "waiting_answer")!=0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the task '%s' waits for no answer", gobj_yuno_role_plus_name(), task_id),
            0,
            0,
            kw  // owned
        );
    }
    if(json_absent(answer)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: what answer?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    json_t *options = kw_get_dict_value(gobj, record, "question`options", 0, 0);
    if(json_is_array(options) && json_array_size(options)>0 && json_list_find(options, answer)<0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the answer must be one of the options of the question",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    json_t *answers = kw_get_list(gobj, record, "answers", 0, KW_REQUIRED);
    json_array_append_new(answers, json_pack("{s:I, s:O, s:s, s:I}",
        "idx_job", kw_get_int(gobj, record, "idx_job", 0, KW_REQUIRED),
        "answer", answer,
        "answered_by", answered_by,
        "answered_at", (json_int_t)time_in_seconds()
    ));
    json_object_set_new(record, "question", json_null());
    set_record_state(record, "running", "", "");
    save_record(gobj, record);
    post_wait_over(gobj, record, json_pack("{s:O}", "answer", answer));

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        kw_duplicate(gobj, record),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_add_task_kind(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  A kind names the code that runs: from outside the yuno (the entry gate
     *  set __username__) it always asks its permission, fail-closed. The
     *  configuration and the yuno's own code add kinds with no question.
     */
    const char *username = kw_get_str(gobj, kw, "__username__", "", 0);
    if(!empty_string(username) && src != gobj &&
            !gobj_user_has_authz(gobj, "add-task-kind", kw_incref(kw), src)) {
        return msg_iev_build_response(
            gobj,
            -403,
            json_sprintf("%s: no permission to 'add-task-kind' in service '%s'",
                gobj_yuno_role_plus_name(), gobj_name(gobj)
            ),
            0,
            0,
            kw  // owned
        );
    }

    const char *task_kind = kw_get_str(gobj, kw, "task_kind", "", 0);
    if(empty_string(task_kind)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: what task_kind?", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    if(json_object_get(priv->kinds, task_kind)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the task kind '%s' exists already", gobj_yuno_role_plus_name(), task_kind),
            0,
            0,
            kw  // owned
        );
    }

    json_t *kind = json_pack("{s:s, s:s, s:s}",
        "gobj_jobs", kw_get_str(gobj, kw, "gobj_jobs", "", 0),
        "build_jobs", kw_get_str(gobj, kw, "build_jobs", "", 0),
        "worker_gclass", kw_get_str(gobj, kw, "worker_gclass", "", 0)
    );
    json_t *unique_by = json_object_get(kw, "unique_by");
    if(unique_by) {
        json_object_set(kind, "unique_by", unique_by);
    }
    json_t *comment = NULL;
    if(check_kind(gobj, task_kind, kind, &comment) < 0) {
        json_t *jn_comment = json_sprintf("%s: task kind '%s' refused: %s",
            gobj_yuno_role_plus_name(), task_kind, json_string_value(comment)
        );
        JSON_DECREF(comment)
        JSON_DECREF(kind)
        return msg_iev_build_response(gobj, -1, jn_comment, 0, 0, kw);
    }
    json_object_set_new(priv->kinds, task_kind, kind);

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        kw_duplicate(gobj, priv->kinds),
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_task_kinds(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        kw_duplicate(gobj, priv->kinds),
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  Resolve the job that the C_TASK `task` runs now. FALSE (logged) when
 *  the caller is not one of the tasks of this manager.
 ***************************************************************************/
PRIVATE BOOL find_job_of_task(hgobj gobj, hgobj task, const char *lmethod, job_ref_t *ref)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = task? gobj_name(task) : "";
    json_t *run = json_object_get(priv->runs, task_id);
    json_t *record = json_object_get(priv->tasks, task_id);
    if(!run || !record || run_task(gobj, run) != task) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "A method of the task manager called by a gobj that is not one of its tasks",
            "lmethod",      "%s", lmethod,
            "src",          "%s", task? gobj_full_name(task) : "",
            NULL
        );
        return FALSE;
    }

    int idx_job = (int)gobj_read_integer_attr(task, "idx_job") +
        (int)kw_get_int(gobj, run, "offset", 0, KW_REQUIRED);
    json_t *job = json_array_get(kw_get_list(gobj, record, "jobs", 0, KW_REQUIRED), (size_t)idx_job);
    if(!job) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The job of the task is not in its record",
            "lmethod",      "%s", lmethod,
            "task_id",      "%s", task_id,
            "idx_job",      "%d", idx_job,
            NULL
        );
        return FALSE;
    }

    ref->record = record;
    ref->run = run;
    ref->job = job;
    ref->idx_job = idx_job;
    return TRUE;
}

/***************************************************************************
 *  A job of the task starts: the record and the run say which one
 ***************************************************************************/
PRIVATE void begin_job(job_ref_t *ref, const char *state, const char *why, const char *detail)
{
    json_object_set_new(ref->record, "idx_job", json_integer(ref->idx_job));
    set_record_state(ref->record, state, why, detail);
    json_object_set_new(ref->run, "job_idx", json_integer(ref->idx_job));
    json_object_set_new(ref->run, "job_started_at", json_integer((json_int_t)time_in_seconds()));
}

/***************************************************************************
 *  The kw of the methods of a kind
 ***************************************************************************/
PRIVATE json_t *build_method_kw(hgobj gobj, job_ref_t *ref)
{
    return json_pack("{s:s, s:s, s:s, s:o, s:i, s:o}",
        "task_id", kw_get_str(gobj, ref->record, "task_id", "", KW_REQUIRED),
        "task_kind", kw_get_str(gobj, ref->record, "task_kind", "", KW_REQUIRED),
        "task_group", kw_get_str(gobj, ref->record, "task_group", "", 0),
        "task_params", kw_duplicate(gobj, kw_get_dict(gobj, ref->record, "task_params", 0, KW_REQUIRED)),
        "idx_job", ref->idx_job,
        "job", kw_duplicate(gobj, ref->job)
    );
}

/***************************************************************************
 *  The service with the methods of the kind of the task
 ***************************************************************************/
PRIVATE hgobj find_kind_gobj_jobs(hgobj gobj, json_t *record)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_kind = kw_get_str(gobj, record, "task_kind", "", KW_REQUIRED);
    json_t *kind = json_object_get(priv->kinds, task_kind);
    const char *gobj_jobs = kind? kw_get_str(gobj, kind, "gobj_jobs", "", KW_REQUIRED) : "";
    hgobj service = gobj_find_service(gobj_jobs, FALSE);
    if(!service) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The service of the task kind is not found",
            "task_kind",    "%s", task_kind,
            "gobj_jobs",    "%s", gobj_jobs,
            NULL
        );
    }
    return service;
}

/***************************************************************************
 *  A soft stop was asked while the job before this one ran: no job starts
 ***************************************************************************/
PRIVATE BOOL is_stopping(hgobj gobj, json_t *record)
{
    return strcmp(kw_get_str(gobj, record, "state", "", KW_REQUIRED), "stopping")==0;
}

/***************************************************************************
 *  exec_action of a job of the kind: write the record, call its action
 ***************************************************************************/
PRIVATE json_t *lm_task_action(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    KW_DECREF(kw)

    job_ref_t ref;
    if(!find_job_of_task(gobj, src, lmethod, &ref)) {
        STOP_TASK()  // Error already logged
    }
    if(is_stopping(gobj, ref.record)) {
        STOP_TASK()
    }

    begin_job(&ref, "running", "", "");
    save_record(gobj, ref.record);

    hgobj kind_jobs = find_kind_gobj_jobs(gobj, ref.record);
    if(!kind_jobs) {
        STOP_TASK()  // Error already logged
    }
    const char *action = kw_get_str(gobj, ref.job, "action", "", KW_REQUIRED);
    return gobj_local_method(kind_jobs, action, build_method_kw(gobj, &ref), src);
}

/***************************************************************************
 *  The wait of this job began already: C_TASK runs a job again at each
 *  EV_ON_OPEN of its worker. The task is in the queue, or the wait was
 *  granted and its EV_WAIT_OVER is posted: queued again, it would get later
 *  a turn that it did not ask for, or run with another task of its group.
 ***************************************************************************/
PRIVATE BOOL wait_began(hgobj gobj, job_ref_t *ref)
{
    return kw_get_int(gobj, ref->run, "job_idx", -1, KW_REQUIRED) == ref->idx_job;
}

/***************************************************************************
 *  exec_action of a question: the record asks, the job waits with no limit
 ***************************************************************************/
PRIVATE json_t *lm_task_question(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    KW_DECREF(kw)

    job_ref_t ref;
    if(!find_job_of_task(gobj, src, lmethod, &ref)) {
        STOP_TASK()  // Error already logged
    }
    if(is_stopping(gobj, ref.record)) {
        STOP_TASK()
    }

    /*
     *  Answered already: the answer came, and the task was resumed (or its
     *  job run again) before the answer reached the C_TASK
     */
    json_t *answers = kw_get_list(gobj, ref.record, "answers", 0, KW_REQUIRED);
    size_t idx;
    json_t *answered;
    json_array_foreach(answers, idx, answered) {
        if(kw_get_int(gobj, answered, "idx_job", -1, 0) == ref.idx_job) {
            json_t *answer = json_object_get(answered, "answer");
            begin_job(&ref, "running", "", "");
            json_object_set_new(ref.record, "question", json_null());
            save_record(gobj, ref.record);
            post_wait_over(gobj, ref.record, json_pack("{s:O}", "answer", answer? answer : json_null()));
            CONTINUE_TASK()
        }
    }

    begin_job(&ref, "waiting_answer", "question", "");
    json_object_set_new(ref.record, "question",
        kw_duplicate(gobj, kw_get_dict(gobj, ref.job, "question", 0, KW_REQUIRED))
    );
    save_record(gobj, ref.record);
    CONTINUE_TASK()
}

/***************************************************************************
 *  The turn is the task's now: the wait of its job is over
 ***************************************************************************/
PRIVATE int grant_turn(hgobj gobj, json_t *turn, const char *turn_name, json_t *record)
{
    json_object_set_new(turn, "holder", json_string(kw_get_str(gobj, record, "task_id", "", KW_REQUIRED)));
    json_array_append_new(kw_get_list(gobj, record, "turns_held", 0, KW_REQUIRED), json_string(turn_name));
    set_record_state(record, "running", "", "");
    save_record(gobj, record);
    return post_wait_over(gobj, record, NULL);
}

/***************************************************************************
 *  exec_action of a wait for a turn: take it, or wait in its queue
 ***************************************************************************/
PRIVATE json_t *lm_task_take_turn(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    job_ref_t ref;
    if(!find_job_of_task(gobj, src, lmethod, &ref)) {
        STOP_TASK()  // Error already logged
    }
    if(is_stopping(gobj, ref.record)) {
        STOP_TASK()
    }

    if(wait_began(gobj, &ref)) {
        CONTINUE_TASK()
    }

    const char *task_id = kw_get_str(gobj, ref.record, "task_id", "", KW_REQUIRED);
    const char *turn_name = kw_get_str(gobj, ref.job, "turn", "", KW_REQUIRED);
    json_t *turn = json_object_get(priv->turns, turn_name);
    if(!turn) {
        turn = json_pack("{s:s, s:[]}", "holder", "", "queue");
        json_object_set_new(priv->turns, turn_name, turn);
    }

    const char *holder = kw_get_str(gobj, turn, "holder", "", KW_REQUIRED);
    if(empty_string(holder)) {
        begin_job(&ref, "running", "", "");
        grant_turn(gobj, turn, turn_name, ref.record);

    } else if(strcmp(holder, task_id)==0) {
        begin_job(&ref, "running", "", "");
        save_record(gobj, ref.record);
        post_wait_over(gobj, ref.record, NULL);

    } else {
        json_array_append_new(kw_get_list(gobj, turn, "queue", 0, KW_REQUIRED), json_string(task_id));
        json_t *jn_detail = json_sprintf("%s: %s", turn_name, holder);
        begin_job(&ref, "waiting_turn", "turn", json_string_value(jn_detail));
        JSON_DECREF(jn_detail)
        save_record(gobj, ref.record);
    }

    CONTINUE_TASK()
}

/***************************************************************************
 *  exec_action of a wait for the group: wait in the queue of the group. A
 *  job that needs its group done does not wait when a task of it ended badly
 ***************************************************************************/
PRIVATE json_t *lm_task_wait_group(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    job_ref_t ref;
    if(!find_job_of_task(gobj, src, lmethod, &ref)) {
        STOP_TASK()  // Error already logged
    }
    if(is_stopping(gobj, ref.record)) {
        STOP_TASK()
    }

    if(wait_began(gobj, &ref)) {
        CONTINUE_TASK()
    }

    if(wait_can_fail(gobj, ref.job)) {
        json_t *failures = find_group_failures(gobj, kw_get_str(gobj, ref.record, "group_id", "", 0));
        json_t *jn_detail = failure_that_stops(gobj, failures, ref.job);
        JSON_DECREF(failures)
        if(jn_detail) {
            json_object_set_new(ref.record, "stopped_by_group", json_true());
            begin_job(&ref, "stopping", "group-failed", json_string_value(jn_detail));
            JSON_DECREF(jn_detail)
            save_record(gobj, ref.record);
            STOP_TASK()     // it ends stopped, with this why and this detail
        }
    }

    const char *task_group = kw_get_str(gobj, ref.record, "task_group", "", KW_REQUIRED);
    json_t *queue = json_object_get(priv->group_queues, task_group);
    if(!queue) {
        queue = json_array();
        json_object_set_new(priv->group_queues, task_group, queue);
    }
    json_array_append_new(queue, json_string(kw_get_str(gobj, ref.record, "task_id", "", KW_REQUIRED)));

    begin_job(&ref, "waiting_group", "group", "");
    save_record(gobj, ref.record);  // and the group is checked: the wait may be over now
    CONTINUE_TASK()
}

/***************************************************************************
 *  The task gives back a turn that it holds
 ***************************************************************************/
PRIVATE void drop_turn(hgobj gobj, json_t *record, const char *turn_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, record, "task_id", "", KW_REQUIRED);
    json_t *turn = json_object_get(priv->turns, turn_name);
    if(turn && strcmp(kw_get_str(gobj, turn, "holder", "", KW_REQUIRED), task_id)==0) {
        json_object_set_new(turn, "holder", json_string(""));
    }
    json_t *turns_held = kw_get_list(gobj, record, "turns_held", 0, KW_REQUIRED);
    int idx = json_list_str_index(turns_held, turn_name, FALSE);
    if(idx >= 0) {
        json_array_remove(turns_held, (size_t)idx);
    }
}

/***************************************************************************
 *  A free turn goes to the first task of its queue
 ***************************************************************************/
PRIVATE void give_turn_to_next(hgobj gobj, const char *turn_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *turn = json_object_get(priv->turns, turn_name);
    if(!turn || !empty_string(kw_get_str(gobj, turn, "holder", "", KW_REQUIRED))) {
        return;
    }
    json_t *queue = kw_get_list(gobj, turn, "queue", 0, KW_REQUIRED);
    while(json_array_size(queue) > 0) {
        json_t *next = json_object_get(priv->tasks, json_string_value(json_array_get(queue, 0)));
        json_array_remove(queue, 0);
        if(next && state_is_live(kw_get_str(gobj, next, "state", "", KW_REQUIRED))) {
            grant_turn(gobj, turn, turn_name, next);
            return;
        }
    }
    json_object_del(priv->turns, turn_name);
}

/***************************************************************************
 *  The result of a job: read it with the result method of the kind, if the
 *  job has one, and write the entry of the job in the results of the record
 ***************************************************************************/
PRIVATE json_t *lm_task_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    job_ref_t ref;
    if(!find_job_of_task(gobj, src, lmethod, &ref)) {
        KW_DECREF(kw)
        STOP_TASK()  // Error already logged
    }

    int result = (int)kw_get_int(gobj, kw, "result", 0, 0);
    BOOL skipped = kw_get_bool(gobj, kw, "skipped", 0, 0);
    const char *why = kw_get_str(gobj, kw, "why", "", 0);
    const char *detail = kw_get_str(gobj, kw, "detail", "", 0);
    json_t *data = json_object_get(kw, "data");

    int ret = (result < 0)? -1 : 0;
    const char *result_method = kw_get_str(gobj, ref.job, "result", "", 0);
    if(!empty_string(result_method)) {
        hgobj kind_jobs = find_kind_gobj_jobs(gobj, ref.record);
        if(!kind_jobs) {
            ret = -1;   // Error already logged
        } else {
            json_t *kw_method = build_method_kw(gobj, &ref);
            json_object_set_new(kw_method, "result", json_integer(result));
            json_object_set_new(kw_method, "skipped", json_boolean(skipped));
            json_object_set_new(kw_method, "why", json_string(why));
            json_object_set_new(kw_method, "detail", json_string(detail));
            json_object_set(kw_method, "data", data? data : json_null());
            ret = (int)(size_t)gobj_local_method(kind_jobs, result_method, kw_method, src);
        }
    }

    write_job_result(gobj, &ref, (ret < 0)? "failed" : skipped? "skipped" : "done", why, detail, data);
    KW_DECREF(kw)

    const char *turn_name = kw_get_str(gobj, ref.job, "turn", "", 0);
    BOOL held_turn = !empty_string(turn_name) && !kw_get_bool(gobj, ref.job, "manager", 0, 0);
    if(held_turn) {
        drop_turn(gobj, ref.record, turn_name);
    }

    json_t *jobs = kw_get_list(gobj, ref.record, "jobs", 0, KW_REQUIRED);
    if(ret >= 0 && is_stopping(gobj, ref.record) && (size_t)ref.idx_job + 1 < json_array_size(jobs)) {
        ret = -1;   // the soft stop: no next job
    }

    save_record(gobj, ref.record);
    if(held_turn) {
        give_turn_to_next(gobj, turn_name);
    }

    if(ret < 0) {
        STOP_TASK()
    }
    CONTINUE_TASK()
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL state_is_live(const char *state)
{
    return strcmp(state, "running")==0 ||
        strcmp(state, "waiting_turn")==0 ||
        strcmp(state, "waiting_group")==0 ||
        strcmp(state, "waiting_answer")==0 ||
        strcmp(state, "stopping")==0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE hgobj run_task(hgobj gobj, json_t *run)
{
    return (hgobj)(size_t)kw_get_int(gobj, run, "task", 0, KW_REQUIRED);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE hgobj run_worker(hgobj gobj, json_t *run)
{
    return (hgobj)(size_t)kw_get_int(gobj, run, "worker", 0, KW_REQUIRED);
}

/***************************************************************************
 *  why and detail may be strings of the record itself: copied first
 ***************************************************************************/
PRIVATE void set_record_state(json_t *record, const char *state, const char *why, const char *detail)
{
    json_t *jn_state = json_string(state);
    json_t *jn_why = json_string(why);
    json_t *jn_detail = json_string(detail);
    json_object_set_new(record, "state", jn_state);
    json_object_set_new(record, "why", jn_why);
    json_object_set_new(record, "detail", jn_detail);
}

/***************************************************************************
 *  Each change of a record: its seq grows, it takes the data of its C_TASK,
 *  it is appended to the store, it is published, and its group is checked
 *  (the change may end the wait of a task of the group)
 ***************************************************************************/
PRIVATE int save_record(hgobj gobj, json_t *record)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_object_set_new(record, "seq", json_integer(kw_get_int(gobj, record, "seq", 0, KW_REQUIRED) + 1));
    json_object_set_new(record, "tm", json_integer((json_int_t)time_in_seconds()));

    json_t *run = json_object_get(priv->runs, kw_get_str(gobj, record, "task_id", "", KW_REQUIRED));
    hgobj task = run? run_task(gobj, run) : NULL;
    if(task && !gobj_is_destroying(task)) {
        const char *keys[] = {"input_data", "output_data", 0};
        for(int i=0; keys[i]; i++) {
            json_t *data = gobj_read_json_attr(task, keys[i]);
            if(json_is_object(data)) {
                json_object_set_new(record, keys[i], kw_duplicate(gobj, data));
            }
        }
    }

    if(priv->tranger) {
        md2_record_ex_t md_record;
        if(tranger2_append_record(priv->tranger, TOPIC_TASKS, 0, 0, &md_record, kw_duplicate(gobj, record)) < 0) {
            // Error already logged: the record in memory goes on, the next change appends it whole
        }
    }

    if(gobj_trace_level(gobj) & TRACE_TASKS2) {
        gobj_trace_json(gobj, record, "task %s: %s",
            kw_get_str(gobj, record, "task_id", "", KW_REQUIRED),
            kw_get_str(gobj, record, "state", "", KW_REQUIRED)
        );
    } else if(gobj_trace_level(gobj) & TRACE_TASKS) {
        gobj_trace_msg(gobj, "task %s: %s, idx_job %d, why '%s', detail '%s'",
            kw_get_str(gobj, record, "task_id", "", KW_REQUIRED),
            kw_get_str(gobj, record, "state", "", KW_REQUIRED),
            (int)kw_get_int(gobj, record, "idx_job", 0, KW_REQUIRED),
            kw_get_str(gobj, record, "why", "", KW_REQUIRED),
            kw_get_str(gobj, record, "detail", "", KW_REQUIRED)
        );
    }

    gobj_publish_event(gobj, EV_TASK_CHANGED, json_pack("{s:o}", "task", kw_duplicate(gobj, record)));

    const char *task_group = kw_get_str(gobj, record, "task_group", "", 0);
    if(!empty_string(task_group) && !priv->checking_group) {
        check_group(gobj, task_group);
    }
    return 0;
}

/***************************************************************************
 *  The end of the wait of a job of the manager, in the next turn of the loop
 ***************************************************************************/
PRIVATE int post_wait_over(hgobj gobj, json_t *record, json_t *data)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, record, "task_id", "", KW_REQUIRED);
    json_t *run = json_object_get(priv->runs, task_id);
    json_t *kw_wait = json_pack("{s:s, s:I, s:I}",
        "task_id", task_id,
        "idx_job", kw_get_int(gobj, record, "idx_job", 0, KW_REQUIRED),
        "run_seq", run? kw_get_int(gobj, run, "run_seq", 0, KW_REQUIRED) : (json_int_t)0
    );
    if(data) {
        json_object_set_new(kw_wait, "data", data);
    }
    return gobj_post_event(gobj, EV_WAIT_OVER, kw_wait, gobj);
}

/***************************************************************************
 *  The entry of the job that ran in the results of the record
 ***************************************************************************/
PRIVATE void write_job_result(
    hgobj gobj,
    job_ref_t *ref,
    const char *result,
    const char *why,
    const char *detail,
    json_t *data    // not owned
)
{
    json_t *results = kw_get_list(gobj, ref->record, "results", 0, KW_REQUIRED);
    json_array_append_new(results, json_pack("{s:i, s:s, s:s, s:s, s:O, s:I, s:I}",
        "idx_job", ref->idx_job,
        "result", result,
        "why", why,
        "detail", detail,
        "data", data? data : json_null(),
        "started_at", kw_get_int(gobj, ref->run, "job_started_at", 0, KW_REQUIRED),
        "ended_at", (json_int_t)time_in_seconds()
    ));
    json_object_set_new(ref->run, "job_idx", json_integer(-1));
}

/***************************************************************************
 *  The first live task of the group, or NULL
 ***************************************************************************/
PRIVATE json_t *first_live_task_of_group(hgobj gobj, const char *task_group)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id;
    json_t *record;
    json_object_foreach(priv->tasks, task_id, record) {
        if(strcmp(task_group, kw_get_str(gobj, record, "task_group", "", 0))==0 &&
                state_is_live(kw_get_str(gobj, record, "state", "", KW_REQUIRED))) {
            return record;
        }
    }
    return NULL;
}

/***************************************************************************
 *  The number of after_group that a task has now: the one of the last wait
 *  for the group that it came to, or of the first one that it will come to.
 *  A task with none runs before every number: INT64_MIN.
 *  `came` says if it came to a wait.
 ***************************************************************************/
PRIVATE json_int_t group_order_of(hgobj gobj, json_t *record, BOOL *came)
{
    json_int_t order = INT64_MIN;
    json_int_t idx_job = kw_get_int(gobj, record, "idx_job", 0, KW_REQUIRED);
    BOOL found = FALSE;
    *came = FALSE;

    size_t idx;
    json_t *job;
    json_array_foreach(kw_get_list(gobj, record, "jobs", 0, KW_REQUIRED), idx, job) {
        if(!kw_get_bool(gobj, job, "manager", 0, 0) ||
                strcmp(kw_get_str(gobj, job, "wait", "", 0), "group")!=0) {
            continue;
        }
        if((json_int_t)idx > idx_job) {
            if(!found) {
                order = kw_get_int(gobj, job, "order", 1, 0);
            }
            break;
        }
        found = TRUE;
        *came = TRUE;
        order = kw_get_int(gobj, job, "order", 1, 0);
    }
    return order;
}

/***************************************************************************
 *  The tasks of the group that ended and are not done, as they were made:
 *  [{task_id, state, order}] (YOURS). Only the tasks made with it count: the
 *  name of a group is used again, and the ended ones stay some days. A task
 *  that the failures of the group stopped is not one more failure: the
 *  manager marks it, because a client or a worker can give any `why`.
 ***************************************************************************/
PRIVATE json_t *find_group_failures(hgobj gobj, const char *group_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *failures = json_array();
    const char *task_id;
    json_t *record;
    json_object_foreach(priv->tasks, task_id, record) {
        const char *state = kw_get_str(gobj, record, "state", "", KW_REQUIRED);
        if(state_is_live(state) || strcmp(state, "done")==0 ||
                strcmp(group_id, kw_get_str(gobj, record, "group_id", "", 0))!=0 ||
                kw_get_bool(gobj, record, "stopped_by_group", 0, 0)) {
            continue;
        }
        BOOL came;
        json_array_append_new(failures, json_pack("{s:s, s:s, s:I}",
            "task_id", task_id,
            "state", state,
            "order", group_order_of(gobj, record, &came)
        ));
    }
    return failures;
}

/***************************************************************************
 *  How many failures of the group stop the task that waits, 0 none does.
 *  The records of before stop_at_failures have only needs_done.
 ***************************************************************************/
PRIVATE json_int_t failures_limit(hgobj gobj, json_t *wait)
{
    if(kw_get_bool(gobj, wait, "needs_done", 0, 0)) {
        return 1;
    }
    return kw_get_int(gobj, wait, "stop_at_failures", 0, 0);
}

/***************************************************************************
 *  Can a failure of the group stop the task that waits so?
 ***************************************************************************/
PRIVATE BOOL wait_can_fail(hgobj gobj, json_t *wait)
{
    return failures_limit(gobj, wait) > 0 || is_yes(json_object_get(wait, "needs_previous_done"));
}

/***************************************************************************
 *  "<task_id> <state>" of the failure that stops the task that waits so
 *  (YOURS), or NULL: the one that reaches its limit, or one of a task with a
 *  number up to the one of needs_previous_done (true: any before its own)
 ***************************************************************************/
PRIVATE json_t *failure_that_stops(hgobj gobj, json_t *failures, json_t *wait)
{
    json_int_t limit = failures_limit(gobj, wait);
    json_int_t order = kw_get_int(gobj, wait, "order", 1, 0);
    json_t *previous = json_object_get(wait, "needs_previous_done");
    BOOL needs_previous_done = is_yes(previous);
    json_int_t last_previous = json_is_integer(previous)? json_integer_value(previous) : order - 1;

    size_t idx;
    json_t *failure;
    json_array_foreach(failures, idx, failure) {
        if((limit > 0 && (json_int_t)idx + 1 >= limit) ||
                (needs_previous_done && kw_get_int(gobj, failure, "order", 0, KW_REQUIRED) <= last_previous)) {
            return json_sprintf("%s %s",
                kw_get_str(gobj, failure, "task_id", "", KW_REQUIRED),
                kw_get_str(gobj, failure, "state", "", KW_REQUIRED)
            );
        }
    }
    return NULL;
}

/***************************************************************************
 *  The job of the manager that a task of the queue of its group waits in,
 *  or NULL if it does not wait
 ***************************************************************************/
PRIVATE json_t *group_wait_of(hgobj gobj, json_t *record)
{
    if(!record || !state_is_live(kw_get_str(gobj, record, "state", "", KW_REQUIRED))) {
        return NULL;
    }
    return json_array_get(
        kw_get_list(gobj, record, "jobs", 0, KW_REQUIRED),
        (size_t)kw_get_int(gobj, record, "idx_job", 0, KW_REQUIRED)
    );
}

/***************************************************************************
 *  The tasks of the queue that the failures of the group stop, stop now. One
 *  that stops leaves the queue (finish_task()).
 ***************************************************************************/
PRIVATE void stop_waiters_of_failed_group(hgobj gobj, json_t *queue)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*  The tasks of a queue were made together: the history is walked once.
     *  The ones that stop here are no failures, so the list stays good.  */
    json_t *failures = NULL;
    const char *failures_of = "";
    size_t idx = 0;
    while(idx < json_array_size(queue)) {
        json_t *waiting = json_object_get(priv->tasks, json_string_value(json_array_get(queue, idx)));
        json_t *wait = group_wait_of(gobj, waiting);
        if(!wait || !wait_can_fail(gobj, wait)) {
            idx++;
            continue;
        }
        const char *group_id = kw_get_str(gobj, waiting, "group_id", "", 0);
        if(!failures || strcmp(failures_of, group_id)!=0) {
            JSON_DECREF(failures)
            failures = find_group_failures(gobj, group_id);
            failures_of = group_id;
        }
        json_t *jn_detail = failure_that_stops(gobj, failures, wait);
        if(!jn_detail) {
            idx++;
            continue;
        }
        json_object_set_new(waiting, "stopped_by_group", json_true());
        stop_one_task(gobj, waiting, TRUE, "group-failed", json_string_value(jn_detail));
        JSON_DECREF(jn_detail)
    }
    JSON_DECREF(failures)
}

/***************************************************************************
 *  The index in the queue of the task that goes on first: the lowest number
 *  of after_group, and of two with the same one the first to arrive
 ***************************************************************************/
PRIVATE size_t next_of_group(hgobj gobj, json_t *queue)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t next = 0;
    json_int_t lowest = 0;
    BOOL found = FALSE;
    size_t idx;
    json_t *jn_id;
    json_array_foreach(queue, idx, jn_id) {
        json_t *wait = group_wait_of(gobj, json_object_get(priv->tasks, json_string_value(jn_id)));
        json_int_t order = wait? kw_get_int(gobj, wait, "order", 1, 0) : 1;
        if(!found || order < lowest) {
            found = TRUE;
            lowest = order;
            next = idx;
        }
    }
    return next;
}

/***************************************************************************
 *  The live tasks of the group that went on from their wait: how many, their
 *  number and the first of them. Returns a task that lets no other go on, or
 *  NULL: one that did not come to its wait yet, or that runs with another
 *  number than the first.
 ***************************************************************************/
PRIVATE json_t *count_group_running(
    hgobj gobj,
    const char *task_group,
    json_t *queue,
    json_int_t *count,
    json_int_t *order,
    json_t **first
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    *count = 0;
    *order = 0;
    *first = NULL;

    const char *task_id;
    json_t *record;
    json_object_foreach(priv->tasks, task_id, record) {
        const char *state = kw_get_str(gobj, record, "state", "", KW_REQUIRED);
        if(strcmp(task_group, kw_get_str(gobj, record, "task_group", "", 0))!=0 ||
                !state_is_live(state) || json_list_str_index(queue, task_id, FALSE) >= 0) {
            continue;
        }
        BOOL came;
        json_int_t its_order = group_order_of(gobj, record, &came);
        if(!came || strcmp(state, "waiting_group")==0) {
            return record;  // waiting_group and not in the queue: the resume has not started it yet
        }
        if(*first && its_order != *order) {
            return record;
        }
        if(!*first) {
            *first = record;
            *order = its_order;
        }
        (*count)++;
    }
    return NULL;
}

/***************************************************************************
 *  The tasks that wait in an after_group job of the group: the ones with the
 *  lowest number go on, as many at once as their group_parallel says, when
 *  every other live task of the group waits so too. The others wait for a
 *  live task that does not wait so. Only the one that goes next says it: its
 *  detail names that task with its state. The detail of the rest is empty,
 *  so a change of that task writes one record, not one for each that waits.
 *  Before that, the ones that the failures of the group stop, stop.
 ***************************************************************************/
PRIVATE void check_group(hgobj gobj, const char *task_group)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *queue = json_object_get(priv->group_queues, task_group);
    if(json_array_size(queue)==0 || priv->checking_group) {
        return;
    }
    priv->checking_group = TRUE;

    stop_waiters_of_failed_group(gobj, queue);

    json_int_t running;
    json_int_t running_order;
    json_t *first_running;
    json_t *blocker = count_group_running(gobj, task_group, queue, &running, &running_order, &first_running);

    while(!blocker && json_array_size(queue) > 0) {
        size_t next = next_of_group(gobj, queue);
        json_t *head = json_object_get(priv->tasks, json_string_value(json_array_get(queue, next)));
        json_t *wait = group_wait_of(gobj, head);
        if(!wait) {
            json_array_remove(queue, next);     // it ended
            continue;
        }
        json_int_t order = kw_get_int(gobj, wait, "order", 1, 0);
        json_int_t parallel = kw_get_int(gobj, wait, "parallel", 1, 0);
        if(running > 0 && (order != running_order || (parallel > 0 && running >= parallel))) {
            blocker = first_running;
            break;
        }
        json_array_remove(queue, next);
        set_record_state(head, "running", "", "");
        save_record(gobj, head);
        post_wait_over(gobj, head, NULL);
        if(running == 0) {
            first_running = head;
            running_order = order;
        }
        running++;
    }

    if(blocker) {
        json_t *jn_detail = json_sprintf("%s %s",
            kw_get_str(gobj, blocker, "task_id", "", KW_REQUIRED),
            kw_get_str(gobj, blocker, "state", "", KW_REQUIRED)
        );
        size_t next = next_of_group(gobj, queue);
        size_t idx;
        json_t *jn_id;
        json_array_foreach(queue, idx, jn_id) {
            const char *detail = (idx == next)? json_string_value(jn_detail) : "";
            json_t *waiting = json_object_get(priv->tasks, json_string_value(jn_id));
            if(!waiting) {
                continue;
            }
            if(strcmp(kw_get_str(gobj, waiting, "detail", "", KW_REQUIRED), detail)!=0 ||
                    strcmp(kw_get_str(gobj, waiting, "state", "", KW_REQUIRED), "waiting_group")!=0) {
                set_record_state(waiting, "waiting_group", "group", detail);
                save_record(gobj, waiting);
            }
        }
        JSON_DECREF(jn_detail)
    }

    if(json_array_size(queue)==0) {
        json_object_del(priv->group_queues, task_group);
    }
    priv->checking_group = FALSE;
}

/***************************************************************************
 *  A new task id, ordered by time: 20261211T201530-0003
 ***************************************************************************/
PRIVATE void make_task_id(hgobj gobj, char *bf, size_t bfsize)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    time_t t = time_in_seconds();
    struct tm tm;
    localtime_r(&t, &tm);
    char stamp[32];
    strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%S", &tm);
    if(strcmp(stamp, priv->last_id_stamp)==0) {
        priv->last_id_seq++;
    } else {
        snprintf(priv->last_id_stamp, sizeof(priv->last_id_stamp), "%s", stamp);
        priv->last_id_seq = 1;
    }
    snprintf(bf, bfsize, "%s-%04d", stamp, priv->last_id_seq);
    while(json_object_get(priv->tasks, bf)) {
        priv->last_id_seq++;
        snprintf(bf, bfsize, "%s-%04d", stamp, priv->last_id_seq);
    }
}

/***************************************************************************
 *  A kind: its keys and its worker gclass. 0, or -1 with the comment (YOURS)
 ***************************************************************************/
PRIVATE int check_kind(hgobj gobj, const char *task_kind, json_t *kind, json_t **comment)
{
    if(!json_is_object(kind)) {
        *comment = json_string("a task kind is a dict {gobj_jobs, build_jobs, worker_gclass, unique_by}");
        return -1;
    }
    const char *keys[] = {"gobj_jobs", "build_jobs", "worker_gclass", 0};
    for(int i=0; keys[i]; i++) {
        if(empty_string(json_string_value(json_object_get(kind, keys[i])))) {
            *comment = json_sprintf("what %s?", keys[i]);
            return -1;
        }
    }
    const char *worker_gclass = json_string_value(json_object_get(kind, "worker_gclass"));
    if(!gclass_find_by_name(worker_gclass)) {
        *comment = json_sprintf("the worker gclass '%s' is not registered", worker_gclass);
        return -1;
    }
    json_t *unique_by = json_object_get(kind, "unique_by");
    if(unique_by) {
        if(!json_is_array(unique_by)) {
            *comment = json_string("unique_by must be a list of keys of task_params");
            return -1;
        }
        size_t idx;
        json_t *jn_key;
        json_array_foreach(unique_by, idx, jn_key) {
            if(empty_string(json_string_value(jn_key))) {
                *comment = json_string("unique_by must be a list of keys of task_params");
                return -1;
            }
        }
    }
    return 0;
}

/***************************************************************************
 *  A key of a job that says yes: true, or a number that is not 0
 ***************************************************************************/
PRIVATE BOOL is_yes(json_t *value)
{
    return json_is_true(value) || (json_is_integer(value) && json_integer_value(value) != 0);
}

/***************************************************************************
 *  The jobs that build_jobs made. NULL, or the refusal (YOURS)
 ***************************************************************************/
PRIVATE json_t *check_jobs(json_t *jobs)
{
    if(!json_is_array(jobs)) {
        return json_string("build_jobs did not return a list of jobs");
    }
    size_t idx;
    json_t *job;
    json_array_foreach(jobs, idx, job) {
        if(!json_is_object(job)) {
            return json_sprintf("job %d is not a dict", (int)idx);
        }
        if(json_object_get(job, "manager") || json_object_get(job, "wait")) {
            return json_sprintf("job %d: the keys 'manager' and 'wait' are the manager's", (int)idx);
        }
        json_t *question = json_object_get(job, "question");
        if(question) {
            if(!json_is_object(question)) {
                return json_sprintf("job %d: its question is not a dict", (int)idx);
            }
            json_t *options = json_object_get(question, "options");
            if(options && !json_is_array(options)) {
                return json_sprintf("job %d: the options of its question are not a list", (int)idx);
            }
        } else if(empty_string(json_string_value(json_object_get(job, "action")))) {
            return json_sprintf("job %d: what action?", (int)idx);
        }
        json_t *result = json_object_get(job, "result");
        if(result && !json_is_string(result)) {
            return json_sprintf("job %d: its result is not the name of a method", (int)idx);
        }
        json_t *turn = json_object_get(job, "turn");
        if(turn && empty_string(json_string_value(turn))) {
            return json_sprintf("job %d: its turn is not a name", (int)idx);
        }
        if(is_yes(json_object_get(job, "needs_group_done")) && !is_yes(json_object_get(job, "after_group"))) {
            return json_sprintf("job %d: needs_group_done without after_group", (int)idx);
        }
        const char *numbers[] = {"group_parallel", "stop_at_failures", 0};
        for(int i=0; numbers[i]; i++) {
            json_t *number = json_object_get(job, numbers[i]);
            if(!number) {
                continue;
            }
            if(!json_is_integer(number) || json_integer_value(number) < 0) {
                return json_sprintf("job %d: its %s is not a number, 0 or more", (int)idx, numbers[i]);
            }
            if(!is_yes(json_object_get(job, "after_group"))) {
                return json_sprintf("job %d: %s without after_group", (int)idx, numbers[i]);
            }
        }
        if(is_yes(json_object_get(job, "stop_at_failures")) && is_yes(json_object_get(job, "needs_group_done"))) {
            return json_sprintf("job %d: stop_at_failures and needs_group_done, only one of them", (int)idx);
        }
        json_t *needs_previous_done = json_object_get(job, "needs_previous_done");
        if(needs_previous_done && !json_is_boolean(needs_previous_done) &&
                (!json_is_integer(needs_previous_done) || json_integer_value(needs_previous_done) == 0)) {
            return json_sprintf("job %d: its needs_previous_done is not true, false or a number that is not 0", (int)idx);
        }
        if(is_yes(needs_previous_done) && !is_yes(json_object_get(job, "after_group"))) {
            return json_sprintf("job %d: needs_previous_done without after_group", (int)idx);
        }
        json_t *exec_timeout = json_object_get(job, "exec_timeout");
        if(exec_timeout && !(json_is_integer(exec_timeout) && json_integer_value(exec_timeout) >= 0)) {
            return json_sprintf("job %d: its exec_timeout is not milliseconds", (int)idx);
        }
    }
    return NULL;
}

/***************************************************************************
 *  The jobs of the record: the jobs of the kind, each with the waits of
 *  the manager before it (the group first: a task that waits for its group
 *  holds no turn)
 ***************************************************************************/
PRIVATE json_t *expand_jobs(hgobj gobj, json_t *jobs, const char *task_group)
{
    json_t *expanded = json_array();
    size_t idx;
    json_t *job;
    json_array_foreach(jobs, idx, job) {
        json_t *after_group = json_object_get(job, "after_group");
        if(!empty_string(task_group) && is_yes(after_group)) {
            json_t *parallel = json_object_get(job, "group_parallel");
            json_t *previous = json_object_get(job, "needs_previous_done");
            json_array_append_new(expanded, json_pack("{s:b, s:s, s:I, s:I, s:b, s:I, s:o}",
                "manager", 1,
                "wait", "group",
                "order", json_is_integer(after_group)? json_integer_value(after_group) : (json_int_t)1,
                "parallel", parallel? json_integer_value(parallel) : (json_int_t)1,
                "needs_done", is_yes(json_object_get(job, "needs_group_done")),
                "stop_at_failures", json_integer_value(json_object_get(job, "stop_at_failures")),
                "needs_previous_done", previous? json_deep_copy(previous) : json_false()
            ));
        }
        const char *turn = json_string_value(json_object_get(job, "turn"));
        if(!empty_string(turn)) {
            json_array_append_new(expanded,
                json_pack("{s:b, s:s, s:s}", "manager", 1, "wait", "turn", "turn", turn)
            );
        }
        json_array_append_new(expanded, kw_duplicate(gobj, job));
    }
    return expanded;
}

/***************************************************************************
 *  Two values of task_params are the same (an absent key is a null)
 ***************************************************************************/
PRIVATE BOOL same_param(json_t *a, json_t *b)
{
    if(json_absent(a) && json_absent(b)) {
        return TRUE;
    }
    return json_equal(a, b)? TRUE : FALSE;
}

/***************************************************************************
 *  A live task (in the manager or in `pending`) of the kind with the same
 *  values of unique_by, or NULL
 ***************************************************************************/
PRIVATE json_t *find_same_task(
    hgobj gobj,
    const char *task_kind,
    json_t *unique_by,
    json_t *task_params,
    json_t *records,
    BOOL is_list
)
{
    size_t idx = 0;
    void *iter = is_list? NULL : json_object_iter(records);
    while(1) {
        json_t *record;
        if(is_list) {
            record = json_array_get(records, idx++);
        } else {
            record = iter? json_object_iter_value(iter) : NULL;
            iter = iter? json_object_iter_next(records, iter) : NULL;
        }
        if(!record) {
            return NULL;
        }
        if(strcmp(task_kind, kw_get_str(gobj, record, "task_kind", "", KW_REQUIRED))!=0 ||
                !state_is_live(kw_get_str(gobj, record, "state", "", KW_REQUIRED))) {
            continue;
        }
        json_t *other_params = kw_get_dict(gobj, record, "task_params", 0, KW_REQUIRED);
        BOOL same = TRUE;
        size_t k;
        json_t *jn_key;
        json_array_foreach(unique_by, k, jn_key) {
            const char *key = json_string_value(jn_key);
            if(!same_param(json_object_get(task_params, key), json_object_get(other_params, key))) {
                same = FALSE;
                break;
            }
        }
        if(same) {
            return record;
        }
    }
}

/***************************************************************************
 *  A new record, not yet in the manager. NULL with the refusal in
 *  `comment` (YOURS): an unknown kind, a live task with the same values of
 *  unique_by (in the manager or in `pending`), or jobs that do not fit.
 ***************************************************************************/
PRIVATE json_t *build_record(
    hgobj gobj,
    const char *task_kind,
    json_t *task_params,
    const char *task_group,
    const char *created_by,
    json_t *pending,
    json_t **comment
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *kind = json_object_get(priv->kinds, task_kind);
    if(empty_string(task_kind) || !kind) {
        *comment = json_sprintf("unknown task_kind: '%s'", task_kind);
        return NULL;
    }

    json_t *params = task_params? kw_duplicate(gobj, task_params) : json_object();

    json_t *unique_by = json_object_get(kind, "unique_by");
    if(json_array_size(unique_by) > 0) {
        json_t *same = find_same_task(gobj, task_kind, unique_by, params, priv->tasks, FALSE);
        if(!same && pending) {
            same = find_same_task(gobj, task_kind, unique_by, params, pending, TRUE);
        }
        if(same) {
            *comment = json_sprintf("a live task of the kind '%s' has the same %s: %s",
                task_kind, "unique_by", kw_get_str(gobj, same, "task_id", "", KW_REQUIRED)
            );
            JSON_DECREF(params)
            return NULL;
        }
    }

    const char *gobj_jobs = kw_get_str(gobj, kind, "gobj_jobs", "", KW_REQUIRED);
    hgobj kind_jobs = gobj_find_service(gobj_jobs, FALSE);
    if(!kind_jobs) {
        *comment = json_sprintf("the service '%s' of the task kind '%s' is not found",
            gobj_jobs, task_kind
        );
        JSON_DECREF(params)
        return NULL;
    }

    json_t *jobs = gobj_local_method(
        kind_jobs,
        kw_get_str(gobj, kind, "build_jobs", "", KW_REQUIRED),
        json_pack("{s:s, s:o, s:s}",
            "task_kind", task_kind,
            "task_params", kw_duplicate(gobj, params),
            "task_group", task_group
        ),
        gobj
    );
    if(jobs == (json_t *)(intptr_t)-1) {
        jobs = NULL;    // a method that answers STOP_TASK(): not a build_jobs
    }
    json_t *refusal = check_jobs(jobs);
    if(refusal) {
        *comment = json_sprintf("task kind '%s': %s", task_kind, json_string_value(refusal));
        JSON_DECREF(refusal)
        JSON_DECREF(jobs)
        JSON_DECREF(params)
        return NULL;
    }

    char task_id[64];
    make_task_id(gobj, task_id, sizeof(task_id));
    json_int_t now = (json_int_t)time_in_seconds();
    json_t *first = json_array_get(pending, 0);     // of the tasks made with this one
    json_t *record = json_pack(
        "{s:s, s:s, s:s, s:s, s:o, s:o, s:i, s:s, s:s, s:s, s:b, s:[], s:n, s:[], s:[], s:{}, s:{},"
        " s:s, s:I, s:I, s:I, s:I, s:I}",
        "task_id", task_id,
        "task_kind", task_kind,
        "task_group", task_group,
        "group_id", first? kw_get_str(gobj, first, "task_id", "", KW_REQUIRED) : task_id,
        "task_params", params,
        "jobs", expand_jobs(gobj, jobs, task_group),
        "idx_job", 0,
        "state", "running",
        "why", "",
        "detail", "",
        "stopped_by_group", 0,
        "results",
        "question",
        "answers",
        "turns_held",
        "input_data",
        "output_data",
        "created_by", created_by,
        "created_at", now,
        "started_at", now,
        "ended_at", (json_int_t)0,
        "seq", (json_int_t)0,
        "tm", now
    );
    JSON_DECREF(jobs)
    return record;
}

/***************************************************************************
 *  The jobs of the C_TASK of a task: the methods of the manager, from the
 *  job `offset` of the record
 ***************************************************************************/
PRIVATE json_t *build_task_jobs(hgobj gobj, json_t *jobs, int offset)
{
    json_t *task_jobs = json_array();
    size_t idx;
    json_t *job;
    json_array_foreach(jobs, idx, job) {
        if((int)idx < offset) {
            continue;
        }
        const char *exec_action;
        json_t *exec_timeout = NULL;
        if(kw_get_bool(gobj, job, "manager", 0, 0)) {
            const char *wait = kw_get_str(gobj, job, "wait", "", KW_REQUIRED);
            exec_action = (strcmp(wait, "turn")==0)? "task_take_turn" : "task_wait_group";
            exec_timeout = json_integer(0);
        } else if(json_object_get(job, "question")) {
            exec_action = "task_question";
            exec_timeout = json_integer(0);
        } else {
            exec_action = "task_action";
            exec_timeout = json_incref(json_object_get(job, "exec_timeout"));
        }
        json_t *task_job = json_pack("{s:s, s:s}",
            "exec_action", exec_action,
            "exec_result", "task_result"
        );
        if(exec_timeout) {
            json_object_set_new(task_job, "exec_timeout", exec_timeout);
        }
        json_array_append_new(task_jobs, task_job);
    }
    return task_jobs;
}

/***************************************************************************
 *  The worker and the C_TASK of a task, from the job `offset` of its record
 ***************************************************************************/
PRIVATE int start_task(hgobj gobj, json_t *record, int offset)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, record, "task_id", "", KW_REQUIRED);
    const char *task_kind = kw_get_str(gobj, record, "task_kind", "", KW_REQUIRED);
    json_t *kind = json_object_get(priv->kinds, task_kind);
    const char *worker_gclass = kind? kw_get_str(gobj, kind, "worker_gclass", "", KW_REQUIRED) : "";
    hgclass gclass = gclass_find_by_name(worker_gclass);
    if(!gclass) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The worker gclass of the task kind is not registered",
            "task_kind",    "%s", task_kind,
            "worker_gclass","%s", worker_gclass,
            NULL
        );
        return finish_task(gobj, record, "failed", "start-failed", "worker gclass not registered", "");
    }

    json_t *kw_worker = json_object();
    const char *keys[] = {"task_id", "task_kind", "task_group", "task_params", 0};
    for(int i=0; keys[i]; i++) {
        if(gclass_has_attr(gclass, keys[i])) {
            json_object_set(kw_worker, keys[i], json_object_get(record, keys[i]));
        }
    }
    hgobj worker = gobj_create(task_id, worker_gclass, kw_worker, gobj);
    if(!worker) {
        // Error already logged
        return finish_task(gobj, record, "failed", "start-failed", "worker not created", "");
    }

    json_t *kw_task = json_pack("{s:o, s:I, s:I, s:o, s:o}",
        "jobs", build_task_jobs(gobj, kw_get_list(gobj, record, "jobs", 0, KW_REQUIRED), offset),
        "gobj_jobs", (json_int_t)(size_t)gobj,
        "gobj_results", (json_int_t)(size_t)worker,
        "input_data", kw_duplicate(gobj, kw_get_dict(gobj, record, "input_data", 0, KW_REQUIRED)),
        "output_data", kw_duplicate(gobj, kw_get_dict(gobj, record, "output_data", 0, KW_REQUIRED))
    );
    hgobj task = gobj_create_pure_child(task_id, C_TASK, kw_task, gobj);
    if(!task) {
        // Error already logged
        gobj_destroy(worker);
        return finish_task(gobj, record, "failed", "start-failed", "C_TASK not created", "");
    }

    priv->run_seq++;
    json_object_set_new(priv->runs, task_id, json_pack("{s:I, s:I, s:i, s:i, s:I, s:I}",
        "task", (json_int_t)(size_t)task,
        "worker", (json_int_t)(size_t)worker,
        "offset", offset,
        "job_idx", -1,
        "job_started_at", (json_int_t)0,
        "run_seq", priv->run_seq
    ));

    gobj_start_tree(worker);
    gobj_start(task);   // its first job may run now
    return 0;
}

/***************************************************************************
 *  The end of a task: the entry of the job that ran, the end in the record,
 *  its turns back, out of the queues; and its gobjs destroyed in the next
 *  turn of the loop.
 ***************************************************************************/
PRIVATE int finish_task(
    hgobj gobj,
    json_t *record,
    const char *state,
    const char *why,
    const char *detail,
    const char *job_result
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, record, "task_id", "", KW_REQUIRED);
    json_t *run = json_object_get(priv->runs, task_id);

    if(run && kw_get_int(gobj, run, "job_idx", -1, KW_REQUIRED) >= 0) {
        job_ref_t ref = {
            .record = record,
            .run = run,
            .job = NULL,
            .idx_job = (int)kw_get_int(gobj, run, "job_idx", -1, KW_REQUIRED)
        };
        write_job_result(gobj, &ref, job_result, why, detail, NULL);
    }

    set_record_state(record, state, why, detail);
    json_object_set_new(record, "question", json_null());
    json_object_set_new(record, "ended_at", json_integer((json_int_t)time_in_seconds()));

    json_t *turns_held = kw_duplicate(gobj, kw_get_list(gobj, record, "turns_held", 0, KW_REQUIRED));
    size_t idx;
    json_t *jn_turn;
    json_array_foreach(turns_held, idx, jn_turn) {
        drop_turn(gobj, record, json_string_value(jn_turn));
    }

    const char *turn_name;
    json_t *turn;
    json_object_foreach(priv->turns, turn_name, turn) {
        json_t *queue = kw_get_list(gobj, turn, "queue", 0, KW_REQUIRED);
        int i = json_list_str_index(queue, task_id, FALSE);
        if(i >= 0) {
            json_array_remove(queue, (size_t)i);
        }
    }
    const char *task_group = kw_get_str(gobj, record, "task_group", "", 0);
    json_t *group_queue = json_object_get(priv->group_queues, task_group);
    if(group_queue) {
        int i = json_list_str_index(group_queue, task_id, FALSE);
        if(i >= 0) {
            json_array_remove(group_queue, (size_t)i);
        }
    }

    save_record(gobj, record);

    json_array_foreach(turns_held, idx, jn_turn) {
        give_turn_to_next(gobj, json_string_value(jn_turn));
    }
    JSON_DECREF(turns_held)

    if(run) {
        if(gobj_post_event(gobj, EV_DESTROY_TASK, json_pack("{s:s}", "task_id", task_id), gobj) < 0) {
            // Error already logged: the gobjs of the task stay until the manager stops
        }
    }
    return 0;
}

/***************************************************************************
 *  A stop: soft when a job of the kind runs (it ends first, no next job
 *  starts), at once when forced or when nothing of the kind runs
 ***************************************************************************/
PRIVATE int stop_one_task(hgobj gobj, json_t *record, BOOL force, const char *why, const char *detail)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, record, "task_id", "", KW_REQUIRED);
    json_t *run = json_object_get(priv->runs, task_id);

    BOOL kind_job_runs = FALSE;
    if(run) {
        json_int_t job_idx = kw_get_int(gobj, run, "job_idx", -1, KW_REQUIRED);
        json_t *job = job_idx >= 0?
            json_array_get(kw_get_list(gobj, record, "jobs", 0, KW_REQUIRED), (size_t)job_idx) : NULL;
        kind_job_runs = job && !kw_get_bool(gobj, job, "manager", 0, 0) &&
            !json_object_get(job, "question");
    }

    if(!force && kind_job_runs) {
        if(!is_stopping(gobj, record)) {
            set_record_state(record, "stopping", why, detail);
            save_record(gobj, record);
        }
        return 0;
    }

    if(run) {
        hgobj task = run_task(gobj, run);
        if(gobj_is_running(task)) {
            gobj_stop(task);    // it publishes no EV_END_TASK: the end is written here
        }
        hgobj worker = run_worker(gobj, run);
        if(gobj_is_running(worker)) {
            gobj_stop_tree(worker);
        }
    }
    return finish_task(gobj, record, "stopped", why, detail, "stopped");
}

/***************************************************************************
 *  The gobjs of the live tasks go (the manager pauses or stops); their
 *  records stay as they are
 ***************************************************************************/
PRIVATE void drop_runs(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id;
    json_t *run;
    void *n;
    json_object_foreach_safe(priv->runs, n, task_id, run) {
        hgobj task = run_task(gobj, run);
        hgobj worker = run_worker(gobj, run);
        json_object_del(priv->runs, task_id);
        if(gobj_is_running(task)) {
            gobj_stop(task);
        }
        gobj_destroy(task);
        if(gobj_is_running(worker)) {
            gobj_stop_tree(worker);
        }
        gobj_destroy(worker);
    }
    json_object_clear(priv->turns);
    json_object_clear(priv->group_queues);
}

/***************************************************************************
 *  The tasks that ended more than keep_history_days ago: out of memory, and
 *  their keys out of the store (a key is a task: it goes whole). 0, no limit:
 *  none goes. Up to 7.48.1 every one went.
 ***************************************************************************/
PRIVATE void forget_old_tasks(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->keep_history_days <= 0) {
        return;
    }
    json_int_t older = (json_int_t)time_in_seconds() - priv->keep_history_days * SECONDS_IN_A_DAY;
    const char *task_id;
    json_t *record;
    void *n;
    json_object_foreach_safe(priv->tasks, n, task_id, record) {
        if(!state_is_live(kw_get_str(gobj, record, "state", "", KW_REQUIRED)) &&
                !json_object_get(priv->runs, task_id) &&
                kw_get_int(gobj, record, "ended_at", 0, KW_REQUIRED) < older) {
            if(priv->tranger && tranger2_delete_key(priv->tranger, TOPIC_TASKS, task_id) < 0) {
                // Error already logged: the key stays on disk, forgotten again at the next play
            }
            json_object_del(priv->tasks, task_id);
        }
    }
}

/***************************************************************************
 *  Can the store read all its records? An encrypted one with no keys, or
 *  with keys that lack a version, cannot, and a task that is not read would
 *  be a task that does not exist.
 ***************************************************************************/
PRIVATE BOOL store_is_readable(hgobj gobj, json_t *tranger)
{
    json_t *jn_keys_info = tranger2_keys_info(tranger);
    BOOL readable = kw_get_bool(gobj, jn_keys_info, "reads_all", 0, KW_REQUIRED);
    JSON_DECREF(jn_keys_info)
    return readable;
}

/***************************************************************************
 *  The store of the tasks: a C_TRANGER service with the topic "tasks".
 *  -1 when it does not open: an ERROR at on_critical_error.
 ***************************************************************************/
PRIVATE int open_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->tranger) {
        return 0;
    }
    log_opt_t on_critical_error = (log_opt_t)gobj_read_integer_attr(gobj, "on_critical_error");

    const char *path = gobj_read_str_attr(gobj, "tranger_path");
    if(empty_string(path)) {
        char path_[PATH_MAX];
        if(!yuneta_realm_store_dir(
                path_,
                sizeof(path_),
                gobj_yuno_role(),
                gobj_yuno_realm_owner(),
                gobj_yuno_realm_id(),
                "",
                gobj_name(gobj),
                TRUE)) {
            gobj_log_error(gobj, on_critical_error,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_CONFIGURATION,
                "msg",          "%s", "The store of the tasks has no path, and none can be made: the manager takes no task",
                NULL
            );
            return -1;
        }
        gobj_write_str_attr(gobj, "tranger_path", path_);
        path = gobj_read_str_attr(gobj, "tranger_path");
    }

    json_t *kw_tranger = json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path,
        "filename_mask", "%Y-%m",
        "master", 1,
        "on_critical_error", (int)on_critical_error,
        "keys_file", gobj_read_str_attr(gobj, "keys_file")
    );
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "tranger_%s", gobj_name(gobj));
    priv->gobj_tranger = gobj_create_service(name, C_TRANGER, kw_tranger, gobj);
    if(priv->gobj_tranger) {
        gobj_start(priv->gobj_tranger);
        priv->tranger = gobj_read_pointer_attr(priv->gobj_tranger, "tranger");
    }

    const char *fault = NULL;
    if(!priv->tranger) {
        fault = "The store of the tasks cannot be opened: the manager takes no task";
    } else if(!json_is_true(json_object_get(priv->tranger, "master"))) {
        fault = "The store of the tasks has another master: the manager takes no task";
    } else if(!store_is_readable(gobj, priv->tranger)) {
        fault = TASKS_NOT_READABLE;
    } else if(!tranger2_create_topic(
            priv->tranger,
            TOPIC_TASKS,
            "task_id",      // pkey
            "tm",           // tkey
            0,              // jn_topic_ext
            sf_string_key,
            0,              // jn_cols
            0               // jn_var
        )) {
        fault = "The topic of the tasks cannot be opened: the manager takes no task";
    }
    if(fault) {
        gobj_log_error(gobj, on_critical_error,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", fault,
            "path",         "%s", path,
            NULL
        );
        close_store(gobj);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void close_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->tranger = NULL;
    if(priv->gobj_tranger) {
        if(gobj_is_running(priv->gobj_tranger)) {
            gobj_stop(priv->gobj_tranger);
        }
        EXEC_AND_RESET(gobj_destroy, priv->gobj_tranger)
    }
}

/***************************************************************************
 *  A record read from the store has the shape that the manager reads
 ***************************************************************************/
PRIVATE BOOL record_is_whole(json_t *record, const char *key)
{
    const char *strings[] = {"task_id", "task_kind", "task_group", "state", "why", "detail", 0};
    for(int i=0; strings[i]; i++) {
        if(!json_is_string(json_object_get(record, strings[i]))) {
            return FALSE;
        }
    }
    const char *lists[] = {"jobs", "results", "answers", "turns_held", 0};
    for(int i=0; lists[i]; i++) {
        if(!json_is_array(json_object_get(record, lists[i]))) {
            return FALSE;
        }
    }
    const char *dicts[] = {"task_params", "input_data", "output_data", 0};
    for(int i=0; dicts[i]; i++) {
        if(!json_is_object(json_object_get(record, dicts[i]))) {
            return FALSE;
        }
    }
    const char *integers[] = {"idx_job", "seq", "ended_at", 0};
    for(int i=0; integers[i]; i++) {
        if(!json_is_integer(json_object_get(record, integers[i]))) {
            return FALSE;
        }
    }
    return strcmp(json_string_value(json_object_get(record, "task_id")), key)==0;
}

/***************************************************************************
 *  The last record of a key of the store: the state of its task
 ***************************************************************************/
PRIVATE int load_task_record(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator, don't own
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record   // owned
)
{
    hgobj gobj = (hgobj)(uintptr_t)kw_get_int(0, list, "task_manager", 0, KW_REQUIRED);
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(jn_record) {
        json_object_del(jn_record, "__md_tranger__");
    }
    if(!jn_record || !record_is_whole(jn_record, key)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The last record of a task in the store is not a task record: the task is left out",
            "key",          "%s", key,
            "rowid",        "%lld", (long long)rowid,
            NULL
        );
        JSON_DECREF(jn_record)
        return 0;
    }
    json_object_set_new(priv->tasks, key, jn_record);
    return 0;
}

/***************************************************************************
 *  The records of the tasks: the last one of each key of the store
 ***************************************************************************/
PRIVATE int load_tasks(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_object_clear(priv->tasks);

    json_t *match_cond = json_pack("{s:I, s:I, s:I}",
        "from_rowid", (json_int_t)-1,
        "to_rowid", (json_int_t)-1,     // not 0: no realtime
        "load_record_callback", (json_int_t)(uintptr_t)load_task_record
    );
    json_t *list = tranger2_open_list(
        priv->tranger,
        TOPIC_TASKS,
        match_cond,     // owned
        json_pack("{s:I}", "task_manager", (json_int_t)(uintptr_t)gobj),    // extra, owned
        "",             // rt_id
        FALSE,          // rt_by_disk
        gobj_short_name(gobj)
    );
    if(!list) {
        gobj_log_error(gobj, (log_opt_t)gobj_read_integer_attr(gobj, "on_critical_error"),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The tasks cannot be read from their store: the manager takes no task",
            "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
            NULL
        );
        return -1;
    }
    if(json_is_true(json_object_get(list, "load_failed"))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Some tasks cannot be read from their store: they are left out",
            "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
            NULL
        );
    }
    tranger2_close_list(priv->tranger, list);

    /*
     *  Asked again: the load can find a record of a version that the keys
     *  have not, and that nothing in the store said (open_store() asks before
     *  any record is read)
     */
    if(!store_is_readable(gobj, priv->tranger)) {
        gobj_log_error(gobj, (log_opt_t)gobj_read_integer_attr(gobj, "on_critical_error"),
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", TASKS_NOT_READABLE,
            "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
            NULL
        );
        json_object_clear(priv->tasks);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The job where a resumed task starts again: its job, or the wait for the
 *  turn just before it when the job has a turn (a job never runs without
 *  its turn). -1 if the record has no job at its idx_job.
 ***************************************************************************/
PRIVATE int resume_offset(hgobj gobj, json_t *record)
{
    json_t *jobs = kw_get_list(gobj, record, "jobs", 0, KW_REQUIRED);
    int idx_job = (int)kw_get_int(gobj, record, "idx_job", -1, KW_REQUIRED);
    json_t *job = (idx_job >= 0)? json_array_get(jobs, (size_t)idx_job) : NULL;
    if(!job) {
        return -1;
    }
    const char *turn = json_string_value(json_object_get(job, "turn"));
    if(!kw_get_bool(gobj, job, "manager", 0, 0) && !empty_string(turn) && idx_job > 0) {
        json_t *prev = json_array_get(jobs, (size_t)(idx_job - 1));
        if(kw_get_bool(gobj, prev, "manager", 0, 0) &&
                strcmp(kw_get_str(gobj, prev, "wait", "", 0), "turn")==0) {
            return idx_job - 1;
        }
    }
    return idx_job;
}

/***************************************************************************
 *  The live tasks of the store go on (the manager plays)
 ***************************************************************************/
PRIVATE void resume_tasks(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *ending = json_array();
    json_t *running = json_array();
    json_t *waiting = json_array();

    const char *task_id;
    json_t *record;
    json_object_foreach(priv->tasks, task_id, record) {
        const char *state = kw_get_str(gobj, record, "state", "", KW_REQUIRED);
        if(!state_is_live(state)) {
            continue;
        }
        if(!json_object_get(priv->kinds, kw_get_str(gobj, record, "task_kind", "", KW_REQUIRED)) ||
                strcmp(state, "stopping")==0) {
            json_array_append(ending, record);
        } else if(strncmp(state, "waiting_", 8)==0) {
            json_array_append(waiting, record);
        } else {
            json_array_append(running, record);
        }
    }

    size_t idx;
    json_array_foreach(ending, idx, record) {
        const char *task_kind = kw_get_str(gobj, record, "task_kind", "", KW_REQUIRED);
        if(!json_object_get(priv->kinds, task_kind)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_CONFIGURATION,
                "msg",          "%s", "The kind of a live task is not registered: the task ends failed",
                "task_id",      "%s", kw_get_str(gobj, record, "task_id", "", KW_REQUIRED),
                "task_kind",    "%s", task_kind,
                NULL
            );
            finish_task(gobj, record, "failed", "unknown-kind", task_kind, "");
        } else {
            json_t *jn_why = json_string(kw_get_str(gobj, record, "why", "", KW_REQUIRED));
            json_t *jn_detail = json_string(kw_get_str(gobj, record, "detail", "", KW_REQUIRED));
            finish_task(gobj, record, "stopped", json_string_value(jn_why), json_string_value(jn_detail), "");
            JSON_DECREF(jn_why)
            JSON_DECREF(jn_detail)
        }
    }

    /*
     *  Each turn first to the task that held it at the stop
     */
    json_t *lists[] = {running, waiting, 0};
    for(int i=0; lists[i]; i++) {
        json_array_foreach(lists[i], idx, record) {
            const char *id = kw_get_str(gobj, record, "task_id", "", KW_REQUIRED);
            json_t *turns_held = kw_get_list(gobj, record, "turns_held", 0, KW_REQUIRED);
            size_t t = 0;
            while(t < json_array_size(turns_held)) {
                const char *turn_name = json_string_value(json_array_get(turns_held, t));
                json_t *turn = json_object_get(priv->turns, turn_name? turn_name : "");
                if(empty_string(turn_name) || turn) {
                    gobj_log_error(gobj, 0,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "A turn held by two tasks at the stop, or with no name: the task does not hold it",
                        "task_id",      "%s", id,
                        "turn",         "%s", turn_name? turn_name : "",
                        "holder",       "%s", turn? kw_get_str(gobj, turn, "holder", "", 0) : "",
                        NULL
                    );
                    json_array_remove(turns_held, t);
                    continue;
                }
                json_object_set_new(priv->turns, turn_name, json_pack("{s:s, s:[]}", "holder", id, "queue"));
                t++;
            }
        }
    }

    /*
     *  The tasks that ran first: they are the first in the queues
     */
    for(int i=0; lists[i]; i++) {
        json_array_foreach(lists[i], idx, record) {
            if(!state_is_live(kw_get_str(gobj, record, "state", "", KW_REQUIRED))) {
                continue;   // ended while another task resumed
            }
            int offset = resume_offset(gobj, record);
            if(offset < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "A live task has no job at its idx_job: the task ends failed",
                    "task_id",      "%s", kw_get_str(gobj, record, "task_id", "", KW_REQUIRED),
                    "idx_job",      "%d", (int)kw_get_int(gobj, record, "idx_job", -1, KW_REQUIRED),
                    NULL
                );
                finish_task(gobj, record, "failed", "resume-failed", "no job at its idx_job", "");
                continue;
            }
            if(gobj_trace_level(gobj) & (TRACE_TASKS|TRACE_TASKS2)) {
                gobj_trace_msg(gobj, "task %s: resumed in state %s at job %d",
                    kw_get_str(gobj, record, "task_id", "", KW_REQUIRED),
                    kw_get_str(gobj, record, "state", "", KW_REQUIRED),
                    offset
                );
            }
            start_task(gobj, record, offset);
        }
    }

    JSON_DECREF(ending)
    JSON_DECREF(running)
    JSON_DECREF(waiting)
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  The end of a C_TASK of a task
 ***************************************************************************/
PRIVATE int ac_end_task(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = gobj_name(src);
    json_t *run = json_object_get(priv->runs, task_id);
    json_t *record = json_object_get(priv->tasks, task_id);
    if(!run || !record || run_task(gobj, run) != src) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "EV_END_TASK of a gobj that is not one of the tasks",
            "src",          "%s", gobj_full_name(src),
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    if(!state_is_live(kw_get_str(gobj, record, "state", "", KW_REQUIRED))) {
        if(gobj_trace_level(gobj) & (TRACE_TASKS|TRACE_TASKS2)) {
            gobj_trace_msg(gobj, "task %s: EV_END_TASK of a task that ended already, ignored", task_id);
        }
        KW_DECREF(kw)
        return 0;
    }

    json_t *input_data = json_object_get(kw, "input_data");
    if(json_is_object(input_data)) {
        json_object_set_new(record, "input_data", kw_duplicate(gobj, input_data));
    }
    json_t *output_data = json_object_get(kw, "output_data");
    if(json_is_object(output_data)) {
        json_object_set_new(record, "output_data", kw_duplicate(gobj, output_data));
    }

    int result = (int)kw_get_int(gobj, kw, "result", -1, KW_REQUIRED);
    KW_DECREF(kw)

    json_t *jn_why = NULL;
    json_t *jn_detail = NULL;
    const char *state;
    const char *job_result;
    if(result == 0) {
        state = "done";
        job_result = "done";
        jn_why = json_string("");
        jn_detail = json_string("");

    } else if(is_stopping(gobj, record)) {
        state = "stopped";
        job_result = "stopped";
        jn_why = json_string(kw_get_str(gobj, record, "why", "", KW_REQUIRED));
        jn_detail = json_string(kw_get_str(gobj, record, "detail", "", KW_REQUIRED));

    } else if(result == -2) {
        state = "timeout";
        job_result = "timeout";
        jn_why = json_string("timeout");
        jn_detail = json_string("");

    } else {
        state = "failed";
        job_result = "failed";
        if(kw_get_int(gobj, run, "job_idx", -1, KW_REQUIRED) >= 0) {
            jn_why = json_string("action-failed");  // its action refused: its result never came
            jn_detail = json_string("");
        } else {
            json_t *results = kw_get_list(gobj, record, "results", 0, KW_REQUIRED);
            json_t *last = json_array_get(results, json_array_size(results) - 1);
            const char *why = last? kw_get_str(gobj, last, "why", "", 0) : "";
            jn_why = json_string(empty_string(why)? "job-failed" : why);
            jn_detail = json_string(last? kw_get_str(gobj, last, "detail", "", 0) : "");
        }
    }

    finish_task(gobj, record, state, json_string_value(jn_why), json_string_value(jn_detail), job_result);
    JSON_DECREF(jn_why)
    JSON_DECREF(jn_detail)
    return 0;
}

/***************************************************************************
 *  The wait of a job of the manager is over: its result to the C_TASK
 ***************************************************************************/
PRIVATE int ac_wait_over(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, kw, "task_id", "", KW_REQUIRED);
    json_int_t idx_job = kw_get_int(gobj, kw, "idx_job", -1, KW_REQUIRED);
    json_int_t run_seq = kw_get_int(gobj, kw, "run_seq", 0, KW_REQUIRED);
    json_t *record = json_object_get(priv->tasks, task_id);
    json_t *run = json_object_get(priv->runs, task_id);
    hgobj task = run? run_task(gobj, run) : NULL;

    if(!record || !run ||
            kw_get_int(gobj, run, "run_seq", 0, KW_REQUIRED) != run_seq ||
            !state_is_live(kw_get_str(gobj, record, "state", "", KW_REQUIRED)) ||
            kw_get_int(gobj, record, "idx_job", -1, KW_REQUIRED) != idx_job ||
            kw_get_int(gobj, run, "job_idx", -1, KW_REQUIRED) != idx_job ||
            !gobj_is_running(task)) {
        if(gobj_trace_level(gobj) & (TRACE_TASKS|TRACE_TASKS2)) {
            gobj_trace_msg(gobj, "task %s: the wait of job %d is over already, ignored",
                task_id, (int)idx_job
            );
        }
        KW_DECREF(kw)
        return 0;
    }

    json_t *kw_result = json_pack("{s:i}", "result", 0);
    json_t *data = json_object_get(kw, "data");
    if(data) {
        json_object_set(kw_result, "data", data);
    }
    KW_DECREF(kw)

    gobj_send_event(task, EV_ON_MESSAGE, kw_result, gobj);
    return 0;
}

/***************************************************************************
 *  The gobjs of an ended task go, outside of every call of the task
 ***************************************************************************/
PRIVATE int ac_destroy_task(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, kw, "task_id", "", KW_REQUIRED);
    json_t *run = json_object_get(priv->runs, task_id);
    if(!run) {
        KW_DECREF(kw)
        return 0;   // gone with a pause of the manager
    }
    hgobj task = run_task(gobj, run);
    hgobj worker = run_worker(gobj, run);
    json_object_del(priv->runs, task_id);
    KW_DECREF(kw)

    if(gobj_is_running(task)) {
        gobj_stop(task);
    }
    gobj_destroy(task);
    if(gobj_is_running(worker)) {
        gobj_stop_tree(worker);
    }
    gobj_destroy(worker);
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
    .mt_reading = mt_reading,
};

/*---------------------------------------------*
 *          Local methods table
 *---------------------------------------------*/
PRIVATE LMETHOD lmt[] = {
    {"task_action",         lm_task_action,         0},
    {"task_question",       lm_task_question,       0},
    {"task_take_turn",      lm_task_take_turn,      0},
    {"task_wait_group",     lm_task_wait_group,     0},
    {"task_result",         lm_task_result,         0},
    {0, 0, 0}
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TASK_MANAGER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_TASK_CHANGED);
GOBJ_DEFINE_EVENT(EV_WAIT_OVER);        // private: posted to itself, a wait of the manager is over
GOBJ_DEFINE_EVENT(EV_DESTROY_TASK);     // private: posted to itself, the gobjs of an ended task go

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
        {EV_END_TASK,               ac_end_task,            0},
        {EV_WAIT_OVER,              ac_wait_over,           0},
        {EV_DESTROY_TASK,           ac_destroy_task,        0},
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
        {EV_TASK_CHANGED,           EVF_OUTPUT_EVENT|EVF_PUBLIC_EVENT|EVF_NO_WARN_SUBS|EVF_AUTHZ_SUBSCRIBE},

        {EV_END_TASK,               0},
        {EV_WAIT_OVER,              0},
        {EV_DESTROY_TASK,           0},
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
        lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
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
PUBLIC int register_c_task_manager(void)
{
    return create_gclass(C_TASK_MANAGER);
}
