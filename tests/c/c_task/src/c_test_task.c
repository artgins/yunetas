/***********************************************************************
 *          C_TEST_TASK.C
 *
 *          Test of how a C_TASK ends: the gobj_jobs of its tasks, with
 *          one job each (job_action, then job_result).
 *
 *      A) The job's timeout fires: the task's own C_TIMER publishes
 *         EV_TIMEOUT. EV_END_TASK arrives with result -2, once, and the
 *         volatile task is gone afterwards. Up to 7.26.9 the task ended
 *         INSIDE that publication of its timer, and its destroy freed the
 *         timer under it: the kernel and C_TIMER then read freed memory
 *         (run it under ASan to see it), and the kernel now says it with
 *         an ERROR, which would fail this test.
 *
 *      B) The task is timed out from outside (an EV_TIMEOUT sent to it, as
 *         C_AUTH_BFF's watchdog does) and its result arrives right after,
 *         before the end of the task was delivered. The late result is
 *         not processed, and EV_END_TASK still arrives once, with -2.
 *
 *      C) The job's result arrives: EV_END_TASK with result 0, once, on the
 *         next turn of the loop. Every end of a task runs there since
 *         7.27.0, not inside the publication of gobj_results.
 *
 *      D) The job's result arrives INSIDE the job's action (a local service
 *         that answers in the call). The task ends inside an inner dispatch
 *         of its own (ac_on_message) while an outer one (ac_on_open ->
 *         execute_action) is still running on it. Up to 7.26.9 the inner
 *         one destroyed the task and the outer one went on on freed memory
 *         (ASan), which the kernel now says with an ERROR. EV_END_TASK with
 *         result 0 arrives once, on the next turn, and the result is
 *         processed once.
 *
 *      E) The job's result arrives, and the owner STOPS the task before its
 *         end was delivered (C_AUTH_BFF when the browser goes away). The
 *         owner hears no EV_END_TASK, and the volatile task is gone: its
 *         end was decided: no stale EV_END_TASK of a task its owner left.
 *
 *      F) A task that is not volatile is answered, stopped and STARTED
 *         again before its end was delivered, and answered again. The end
 *         of the first run does not end the second: EV_END_TASK arrives
 *         once, with the result of the second run.
 *
 *      G) The connection of the job breaks and opens again more often than
 *         its exec_timeout (EV_ON_OPEN every 100 ms, a timeout of 400 ms):
 *         the job runs again each time, and keeps the time it had. The task
 *         ends by timeout, -2, long before the reopenings stop. Up to
 *         7.30.14 each run armed exec_timeout again, and the task lived as
 *         long as the connection kept breaking.
 *
 *      H) The owner starts a task that is not volatile AGAIN inside its
 *         EV_END_TASK, and the new run is answered: a second EV_END_TASK,
 *         with result 0. Up to 7.30.14 the end stopped the task when the
 *         publication returned, the new run included, and the second end
 *         never came.
 *
 *      I) A task whose gobj_results has no attr "connected" (a worker of the
 *         same process) runs its first job at its start, with no EV_ON_OPEN.
 *         Its two jobs carry a key of their own ("step"), and their methods
 *         find their job with the attr "idx_job" of the task. Up to 7.34.14
 *         the start read "connected" through the bottom of the task, logged
 *         "GClass Attribute NOT FOUND", and the first job never ran; and
 *         "idx_job" did not exist.
 *
 *      J) The owner stops a task that is not volatile and starts it AGAIN
 *         inside its job's result. The result is of the run before: the new
 *         run waits in its first job, and its own answer ends it, with
 *         result 0 and two results processed. Up to 7.34.57 the result that
 *         returned moved the new run to the next job: here, to its end.
 *
 *      K) The owner stops the task inside its job's action (what the action
 *         writes fails, and the owner lets the task go). Nothing more comes
 *         of it: no EV_END_TASK, and no timeout. Up to 7.44.5 the action
 *         that returned armed the time of the job on the stopped task, which
 *         said "Task failed by timeout" in its output_data later.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include "c_test_results.h"
#include "c_test_local_results.h"
#include "c_test_task.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SHORT_TIMEOUT_MS    300     // case A: fires on the timer of the task
#define LONG_TIMEOUT_MS     60000   // cases B and C: never fires
#define REOPEN_TIMEOUT_MS   400     // case G: the time of the job
#define REOPEN_EVERY_MS     100     // case G: the connection opens again so often
#define REOPENS_MAX         20      // case G: then it stops breaking (2 s)

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE hgobj create_task(hgobj gobj, const char *name, json_int_t exec_timeout, BOOL volatil);
PRIVATE int start_case_a(hgobj gobj);
PRIVATE int start_case_b(hgobj gobj);
PRIVATE int start_case_c(hgobj gobj);
PRIVATE int start_case_d(hgobj gobj);
PRIVATE int start_case_e(hgobj gobj);
PRIVATE int start_case_f(hgobj gobj);
PRIVATE int start_case_g(hgobj gobj);
PRIVATE int start_case_h(hgobj gobj);
PRIVATE int start_case_i(hgobj gobj);
PRIVATE int start_case_j(hgobj gobj);
PRIVATE int start_case_k(hgobj gobj);
PRIVATE int check_case(
    hgobj gobj,
    const char *case_name,
    int expected_result,
    int expected_last_job,
    const char *expected_comment,
    int expected_results
);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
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
    hgobj results;              // the gobj_results of every task
    hgobj local_results;        // case I: a gobj_results with no attr "connected"
    hgobj timer;                // case G: the connection that opens again. Case K: the wait

    char cur_case[2];           // "A" ... "K"
    int ends;                   // EV_END_TASK of the current case
    int last_result;
    int last_job;
    char last_comment[NAME_MAX];
    int results_processed;      // job_result calls of the current case
    BOOL answer_in_action;      // case D: the results answers inside job_action
    int reopens;                // case G: EV_ON_OPEN sent again so far
    int reopens_at_end;         // case G: when EV_END_TASK came
    char where[NAME_MAX];       // case I: "<idx_job>:<step>" of each method call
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

    priv->results = gobj_create_service("results", C_TEST_RESULTS, 0, gobj);
    priv->local_results = gobj_create_service("local_results", C_TEST_LOCAL_RESULTS, 0, gobj);
    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }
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
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    gobj_post_event(gobj, EV_TEST_RUN, 0, gobj);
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
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The action of the job: ask, and wait for the answer.
 ***************************************************************************/
PRIVATE json_t *job_action(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    if(priv->answer_in_action) {
        gobj_send_event(priv->results, EV_TEST_ANSWER, 0, gobj);
    }
    if(strcmp(priv->cur_case, "K")==0) {
        gobj_stop(src);
    }
    CONTINUE_TASK()
}

/***************************************************************************
 *  The result of the job.
 ***************************************************************************/
PRIVATE json_t *job_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->results_processed++;

    KW_DECREF(kw)

    if(strcmp(priv->cur_case, "J")==0 && priv->results_processed == 1) {
        gobj_stop(src);
        gobj_start(src);
        gobj_send_event(priv->results, EV_TEST_OPEN, 0, gobj);
    }
    CONTINUE_TASK()
}

/***************************************************************************
 *  Case I: where the method is, as the task says it: its idx_job, and the
 *  "step" of that job.
 ***************************************************************************/
PRIVATE void note_where(hgobj gobj, hgobj task)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t idx_job = gobj_read_integer_attr(task, "idx_job");
    json_t *jn_job = json_array_get(gobj_read_json_attr(task, "jobs"), (size_t)idx_job);
    const char *step = kw_get_str(gobj, jn_job, "step", "", KW_REQUIRED);

    size_t len = strlen(priv->where);
    snprintf(priv->where + len, sizeof(priv->where) - len, "%s%d:%s",
        len? " " : "", (int)idx_job, step
    );
}

/***************************************************************************
 *  Case I: the action of the job; its worker answers inside the call.
 ***************************************************************************/
PRIVATE json_t *job_where_action(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    note_where(gobj, src);
    gobj_send_event(priv->local_results, EV_TEST_ANSWER, 0, gobj);
    CONTINUE_TASK()
}

/***************************************************************************
 *  Case I: the result of the job.
 ***************************************************************************/
PRIVATE json_t *job_where_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->results_processed++;
    note_where(gobj, src);

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  A task with one job, that waits for EV_ON_OPEN of the results.
 ***************************************************************************/
PRIVATE hgobj create_task(hgobj gobj, const char *name, json_int_t exec_timeout, BOOL volatil)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->ends = 0;
    priv->last_result = 1;      // no end task yet
    priv->last_job = -1;
    priv->last_comment[0] = 0;
    priv->results_processed = 0;

    json_t *kw_task = json_pack("{s:I, s:I, s:[{s:s, s:s, s:I}]}",
        "gobj_jobs",    (json_int_t)(uintptr_t)gobj,
        "gobj_results", (json_int_t)(uintptr_t)priv->results,
        "jobs",
            "exec_action",  "job_action",
            "exec_result",  "job_result",
            "exec_timeout", exec_timeout
    );

    hgobj task = gobj_create(name, C_TASK, kw_task, gobj);
    if(!task) {
        // Error already logged
        return NULL;
    }
    gobj_subscribe_event(task, EV_END_TASK, 0, gobj);
    gobj_set_volatil(task, volatil);
    gobj_start(task);

    /*
     *  The task runs its job when the results says it is open
     */
    gobj_send_event(priv->results, EV_TEST_OPEN, 0, gobj);

    return task;
}

/***************************************************************************
 *  Case A: the timer of the task fires.
 ***************************************************************************/
PRIVATE int start_case_a(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "A");
    create_task(gobj, "task_a", SHORT_TIMEOUT_MS, TRUE);
    return 0;
}

/***************************************************************************
 *  Case B: timed out from outside, and the answer arrives right after.
 ***************************************************************************/
PRIVATE int start_case_b(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "B");
    hgobj task = create_task(gobj, "task_b", LONG_TIMEOUT_MS, TRUE);
    if(!task) {
        // Error already logged
        return -1;
    }

    gobj_send_event(task, EV_TIMEOUT, 0, gobj);
    gobj_send_event(priv->results, EV_TEST_ANSWER, 0, gobj);
    return 0;
}

/***************************************************************************
 *  Case C: the answer arrives, the task ends inside it.
 ***************************************************************************/
PRIVATE int start_case_c(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "C");
    if(!create_task(gobj, "task_c", LONG_TIMEOUT_MS, TRUE)) {
        // Error already logged
        return -1;
    }

    gobj_send_event(priv->results, EV_TEST_ANSWER, 0, gobj);

    if(priv->ends != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The end of a task came inside the publication of its gobj_results",
            "ends",         "%d", priv->ends,
            NULL
        );
    }
    return 0;
}

/***************************************************************************
 *  Case D: the answer comes inside the job's action.
 ***************************************************************************/
PRIVATE int start_case_d(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "D");
    priv->answer_in_action = TRUE;
    if(!create_task(gobj, "task_d", LONG_TIMEOUT_MS, TRUE)) {
        // Error already logged
        return -1;
    }
    priv->answer_in_action = FALSE;
    return 0;
}

/***************************************************************************
 *  Case E: answered, and stopped by its owner before its end was delivered.
 ***************************************************************************/
PRIVATE int start_case_e(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "E");
    hgobj task = create_task(gobj, "task_e", LONG_TIMEOUT_MS, TRUE);
    if(!task) {
        // Error already logged
        return -1;
    }

    gobj_send_event(priv->results, EV_TEST_ANSWER, 0, gobj);
    gobj_stop(task);

    /*
     *  No EV_END_TASK will come to post the check: post it now, after the
     *  end of the task in the queue
     */
    gobj_post_event(gobj, EV_TEST_CHECK, 0, gobj);
    return 0;
}

/***************************************************************************
 *  Case F: answered, stopped, started again and answered again, all before
 *  the end of the first run was delivered.
 ***************************************************************************/
PRIVATE int start_case_f(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "F");
    hgobj task = create_task(gobj, "task_f", LONG_TIMEOUT_MS, FALSE);
    if(!task) {
        // Error already logged
        return -1;
    }

    gobj_send_event(priv->results, EV_TEST_ANSWER, 0, gobj);
    gobj_stop(task);
    gobj_start(task);
    gobj_send_event(priv->results, EV_TEST_ANSWER, 0, gobj);
    return 0;
}

/***************************************************************************
 *  Case G: the connection opens again every REOPEN_EVERY_MS, more often
 *  than the time of the job.
 ***************************************************************************/
PRIVATE int start_case_g(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "G");
    priv->reopens = 0;
    priv->reopens_at_end = -1;
    if(!create_task(gobj, "task_g", REOPEN_TIMEOUT_MS, TRUE)) {
        // Error already logged
        return -1;
    }
    set_timeout_periodic(priv->timer, REOPEN_EVERY_MS);
    return 0;
}

/***************************************************************************
 *  Case H: answered; the owner starts it again in its EV_END_TASK
 *  (ac_end_task), and answers the new run.
 ***************************************************************************/
PRIVATE int start_case_h(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "H");
    if(!create_task(gobj, "task_h", LONG_TIMEOUT_MS, FALSE)) {
        // Error already logged
        return -1;
    }
    gobj_send_event(priv->results, EV_TEST_ANSWER, 0, gobj);
    return 0;
}

/***************************************************************************
 *  Case I: a gobj_results with no attr "connected": the jobs run at the
 *  start of the task. Each method notes its idx_job and the "step" of its
 *  job.
 ***************************************************************************/
PRIVATE int start_case_i(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "I");
    priv->ends = 0;
    priv->last_result = 1;      // no end task yet
    priv->last_job = -1;
    priv->last_comment[0] = 0;
    priv->results_processed = 0;
    priv->where[0] = 0;

    json_t *kw_task = json_pack("{s:I, s:I, s:[{s:s, s:s, s:s, s:I}, {s:s, s:s, s:s, s:I}]}",
        "gobj_jobs",    (json_int_t)(uintptr_t)gobj,
        "gobj_results", (json_int_t)(uintptr_t)priv->local_results,
        "jobs",
            "exec_action",  "job_where_action",
            "exec_result",  "job_where_result",
            "step",         "one",
            "exec_timeout", (json_int_t)LONG_TIMEOUT_MS,

            "exec_action",  "job_where_action",
            "exec_result",  "job_where_result",
            "step",         "two",
            "exec_timeout", (json_int_t)LONG_TIMEOUT_MS
    );

    hgobj task = gobj_create("task_i", C_TASK, kw_task, gobj);
    if(!task) {
        // Error already logged
        return -1;
    }
    gobj_subscribe_event(task, EV_END_TASK, 0, gobj);
    gobj_set_volatil(task, TRUE);
    gobj_start(task);

    if(empty_string(priv->where)) {
        /*
         *  Nothing ran: no end will come to post the check
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "A task whose gobj_results has no attr connected did not run at its start",
            NULL
        );
        gobj_post_event(gobj, EV_TEST_CHECK, 0, gobj);
    }
    return 0;
}

/***************************************************************************
 *  Case J: answered; its result stops the task and starts it again
 *  (job_result), and then the new run is answered.
 ***************************************************************************/
PRIVATE int start_case_j(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "J");
    if(!create_task(gobj, "task_j", LONG_TIMEOUT_MS, FALSE)) {
        // Error already logged
        return -1;
    }
    gobj_send_event(priv->results, EV_TEST_ANSWER, 0, gobj);
    gobj_send_event(priv->results, EV_TEST_ANSWER, 0, gobj);
    return 0;
}

/***************************************************************************
 *  Case K: stopped inside its job's action (job_action). The check comes
 *  after the time that the job had.
 ***************************************************************************/
PRIVATE int start_case_k(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    snprintf(priv->cur_case, sizeof(priv->cur_case), "%s", "K");
    if(!create_task(gobj, "task_k", SHORT_TIMEOUT_MS, FALSE)) {
        // Error already logged
        return -1;
    }
    set_timeout_periodic(priv->timer, 3*SHORT_TIMEOUT_MS);
    return 0;
}

/***************************************************************************
 *  What the end of a case must have left.
 ***************************************************************************/
PRIVATE int check_case(
    hgobj gobj,
    const char *case_name,
    int expected_result,
    int expected_last_job,
    const char *expected_comment,
    int expected_results
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    int ret = 0;

    if(priv->ends != 1 ||
        priv->last_result != expected_result ||
        priv->last_job != expected_last_job ||
        strcmp(priv->last_comment, expected_comment) != 0 ||
        priv->results_processed != expected_results
    ) {
        gobj_log_error(gobj, 0,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INTERNAL,
            "msg",              "%s", "The end of the task is not what it should be",
            "case",             "%s", case_name,
            "ends",             "%d", priv->ends,
            "result",           "%d", priv->last_result,
            "last_job",         "%d", priv->last_job,
            "comment",          "%s", priv->last_comment,
            "results",          "%d", priv->results_processed,
            "expected_result",  "%d", expected_result,
            "expected_last_job","%d", expected_last_job,
            "expected_results", "%d", expected_results,
            NULL
        );
        ret = -1;
    }

    json_t *jn_tasks = gobj_match_children(gobj, json_pack("{s:s}",
        "__gclass_name__", C_TASK
    ));
    if(json_array_size(jn_tasks) != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "A volatile task is still there after its end",
            "case",         "%s", case_name,
            "tasks",        "%d", (int)json_array_size(jn_tasks),
            NULL
        );
        ret = -1;
    }
    gobj_free_iter(jn_tasks);

    return ret;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_run(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    start_case_a(gobj);
    return 0;
}

/***************************************************************************
 *  EV_END_TASK. What it says is checked on the next cycle, when the
 *  volatile task must be gone.
 ***************************************************************************/
PRIVATE int ac_end_task(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->ends++;
    priv->last_result = (int)kw_get_int(gobj, kw, "result", 1, KW_REQUIRED);
    priv->last_job = (int)kw_get_int(gobj, kw, "last_job", -1, KW_REQUIRED);
    snprintf(priv->last_comment, sizeof(priv->last_comment), "%s",
        kw_get_str(gobj, kw, "output_data`comment", "", 0)
    );

    if(strcmp(priv->cur_case, "G")==0) {
        priv->reopens_at_end = priv->reopens;
        clear_timeout(priv->timer);
    }

    if(strcmp(priv->cur_case, "H")==0 && priv->ends == 1) {
        /*
         *  The new run: its job runs on EV_TEST_OPEN, and is answered. The
         *  check comes after its end, posted on the next turn
         */
        if(gobj_is_running(src)) {
            gobj_stop(src);
        }
        gobj_start(src);
        gobj_send_event(priv->results, EV_TEST_OPEN, 0, gobj);
        gobj_send_event(priv->results, EV_TEST_ANSWER, 0, gobj);
        gobj_post_event(gobj, EV_TEST_CHECK, 0, gobj);
        KW_DECREF(kw)
        return 0;
    }

    if(priv->ends == 1) {
        gobj_post_event(gobj, EV_TEST_CHECK, 0, gobj);
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Case G: the connection of the job opens again. Case K: the time of the
 *  job has passed
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    if(strcmp(priv->cur_case, "K")==0) {
        clear_timeout(priv->timer);
        gobj_post_event(gobj, EV_TEST_CHECK, 0, gobj);
        return 0;
    }

    priv->reopens++;
    if(priv->reopens >= REOPENS_MAX) {
        clear_timeout(priv->timer);
    }
    gobj_send_event(priv->results, EV_TEST_OPEN, 0, gobj);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_check(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    if(strcmp(priv->cur_case, "A")==0) {
        check_case(gobj, "A", -2, 0, "Task failed by timeout", 0);  // Error already logged
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case A ok",
            NULL
        );
        start_case_b(gobj);

    } else if(strcmp(priv->cur_case, "B")==0) {
        check_case(gobj, "B", -2, 0, "Task failed by timeout", 0);  // Error already logged
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case B ok",
            NULL
        );
        start_case_c(gobj);

    } else if(strcmp(priv->cur_case, "C")==0) {
        check_case(gobj, "C", 0, 1, "", 1);    // Error already logged
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case C ok",
            NULL
        );
        start_case_d(gobj);

    } else if(strcmp(priv->cur_case, "D")==0) {
        check_case(gobj, "D", 0, 1, "", 1);    // Error already logged
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case D ok",
            NULL
        );
        start_case_e(gobj);

    } else if(strcmp(priv->cur_case, "E")==0) {
        /*
         *  No end at all, and the volatile task gone: one of each is what
         *  check_case() asks, so the end that must NOT be is counted here
         */
        if(priv->ends != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "A task stopped by its owner published its end",
                "ends",         "%d", priv->ends,
                "result",       "%d", priv->last_result,
                NULL
            );
        }
        priv->ends = 1;
        priv->last_result = 0;
        priv->last_job = 1;
        check_case(gobj, "E", 0, 1, "", 1);    // Error already logged
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case E ok",
            NULL
        );
        start_case_f(gobj);

    } else if(strcmp(priv->cur_case, "F")==0) {
        hgobj task = gobj_child_by_name(gobj, "task_f");
        if(task) {
            if(gobj_is_running(task)) {
                gobj_stop(task);
            }
            gobj_destroy(task);
        }
        check_case(gobj, "F", 0, 1, "", 2);    // Error already logged
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case F ok",
            NULL
        );
        start_case_g(gobj);

    } else if(strcmp(priv->cur_case, "G")==0) {
        check_case(gobj, "G", -2, 0, "Task failed by timeout", 0);  // Error already logged
        if(priv->reopens_at_end < 0 || priv->reopens_at_end >= REOPENS_MAX) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "A job run again on each EV_ON_OPEN had its time armed again",
                "reopens",      "%d", priv->reopens_at_end,
                "reopens_max",  "%d", REOPENS_MAX,
                NULL
            );
        }
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case G ok",
            NULL
        );
        start_case_h(gobj);

    } else if(strcmp(priv->cur_case, "H")==0) {
        /*
         *  Case H: two ends, the second of the run started in the first
         */
        hgobj task = gobj_child_by_name(gobj, "task_h");
        if(task) {
            if(gobj_is_running(task)) {
                gobj_stop(task);
            }
            gobj_destroy(task);
        }
        if(priv->ends != 2 || priv->last_result != 0 || priv->results_processed != 2) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "A run started inside EV_END_TASK did not end",
                "ends",         "%d", priv->ends,
                "result",       "%d", priv->last_result,
                "results",      "%d", priv->results_processed,
                NULL
            );
        }
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case H ok",
            NULL
        );
        start_case_i(gobj);

    } else if(strcmp(priv->cur_case, "I")==0) {
        /*
         *  Case I: both jobs ran at the start, and each method found its job
         */
        check_case(gobj, "I", 0, 2, "", 2);    // Error already logged
        const char *expected_where = "0:one 0:one 1:two 1:two";
        if(strcmp(priv->where, expected_where) != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "The methods did not find their job with idx_job",
                "where",        "%s", priv->where,
                "expected",     "%s", expected_where,
                NULL
            );
        }
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case I ok",
            NULL
        );
        start_case_j(gobj);

    } else if(strcmp(priv->cur_case, "J")==0) {
        /*
         *  Case J: one end, of the run started inside the first result
         */
        hgobj task = gobj_child_by_name(gobj, "task_j");
        if(task) {
            if(gobj_is_running(task)) {
                gobj_stop(task);
            }
            gobj_destroy(task);
        }
        check_case(gobj, "J", 0, 1, "", 2);    // Error already logged
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case J ok",
            NULL
        );
        start_case_k(gobj);

    } else {
        /*
         *  Case K: no end, and nothing said of a timeout
         */
        hgobj task = gobj_child_by_name(gobj, "task_k");
        const char *comment = task?
            kw_get_str(gobj, gobj_read_json_attr(task, "output_data"), "comment", "", 0) : "no task";
        if(priv->ends != 0 || priv->results_processed != 0 || !empty_string(comment)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "A task stopped inside its action went on",
                "ends",         "%d", priv->ends,
                "results",      "%d", priv->results_processed,
                "comment",      "%s", comment,
                NULL
            );
        }
        if(task) {
            gobj_destroy(task);
        }
        gobj_log_info(gobj, 0,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "case K ok",
            NULL
        );
        set_yuno_must_die();
    }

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
};

/*---------------------------------------------*
 *              Local methods table
 *---------------------------------------------*/
PRIVATE LMETHOD lmt[] = {
    {"job_action",      job_action,     0},
    {"job_result",      job_result,     0},
    {"job_where_action",job_where_action,0},
    {"job_where_result",job_where_result,0},
    {0, 0, 0}
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_TASK);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_TEST_RUN);
GOBJ_DEFINE_EVENT(EV_TEST_CHECK);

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
        {EV_TEST_RUN,               ac_run,                 0},
        {EV_END_TASK,               ac_end_task,            0},
        {EV_TEST_CHECK,             ac_check,               0},
        {EV_TIMEOUT_PERIODIC,       ac_timeout,             0},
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
        {EV_TEST_RUN,               0},
        {EV_END_TASK,               0},
        {EV_TEST_CHECK,             0},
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
        lmt,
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
PUBLIC int register_c_test_task(void)
{
    return create_gclass(C_TEST_TASK);
}
