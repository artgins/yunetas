/***********************************************************************
 *          C_TEST_TASKS.C
 *
 *          Test of C_TASK_MANAGER. This gclass is the service of the task
 *          kinds (their build_jobs and the methods of their jobs) and the
 *          driver of the cases. It follows the tasks as a client does:
 *          EV_TASK_CHANGED, and commands. Every result method writes its
 *          step in the output_data of the task.
 *
 *      A) Kinds and a list of jobs: add-task-kind refuses a kind that
 *         exists and a worker gclass that is not registered, and adds a
 *         good one, and from outside the yuno it always asks its
 *         permission. create-task refuses an unknown kind, and a kind whose
 *         build_jobs answers STOP_TASK() (no list, no crash). A task of three
 *         steps: answered inside the action, skipped, answered later. Its
 *         methods get the task, idx_job and their job; its worker gets
 *         task_id and task_group. It ends done, with done/skipped/done.
 *
 *      B) A turn between two tasks: the second waits for the turn (its
 *         detail names the holder), and its job runs only after the job of
 *         the first ended.
 *
 *      C) after_group with two waiting jobs, and create-tasks: a group of
 *         three, made at once. Two tasks wait in an after_group job for the
 *         third. When it ends, the first to arrive runs its job, and the
 *         second waits for it. create-tasks and create-task refuse a group
 *         with live tasks, and a list with one bad task makes none.
 *
 *      D) unique_by and the forced stop: a second live task with the same
 *         node is refused, and the answer names the live one. A forced stop
 *         ends a task in the middle of a job, and the node is free again.
 *
 *      E) Questions: the record shows the question with its own keys; an
 *         answer outside the options is refused; "yes" goes on to the next
 *         step, "no" makes the result method stop the task.
 *
 *      F) Stops: a soft stop lets the job end and starts no next job; a
 *         soft stop of a task that waits for a turn stops it at once; a
 *         forced stop gives the turn back; a group stops at once.
 *
 *      G) A step that fails, with its why and detail, and a step that
 *         times out. Then list-tasks, task-status and the stats.
 *
 *      H) The store and the resume: the manager pauses (its runs go, its
 *         store closes) and plays again (it reads the store) while h1 is
 *         in the middle of its steps, h2 holds a turn that h3 waits for, h4
 *         got its answer just before the pause (the answer has not reached
 *         its C_TASK yet), h6 waits for an answer and h5 is stopping. Two
 *         records are added to
 *         the store meanwhile: a live task of a kind that is gone, and a
 *         task that ended 100 days ago. After the play: h1 runs its job
 *         again and sees the output_data of its first step; h2 gets its
 *         turn first and runs its job again, then h3 runs; h4 is not asked
 *         again and goes on with its answer; h6 is asked again; h5 ends
 *         stopped; the task of the gone kind ends failed;
 *         the old task is forgotten, and its key is out of the store.
 *
 *      The cases below use the kind "plan": its jobs come in task_params.
 *
 *      I) A worker whose link opens again (EV_ON_OPEN) while its task waits
 *         for a turn or for its group: C_TASK runs the wait again, and the
 *         task is once in the queue. i2 waits for the turn of i1, and
 *         reopens twice: it gets the turn once, and its next job ends when
 *         its worker says. i4 waits for its group, and reopens: i5 runs
 *         after i4 ended. i5 reopens with its wait granted, and not over
 *         yet: it does not go back to the queue. Up to 7.34.57 the turn
 *         came to i2 again and ended its next job, which still ran, and i5
 *         ran with i4.
 *
 *      J) after_group with a number: of the tasks that wait, the lowest runs
 *         first, and true is 1; the same number goes by arrival.
 *
 *      K) needs_group_done. k1 is stopped by hand: k2 and k3 wait, and end
 *         stopped at once (group-failed, and the detail names k1); k4 is in
 *         its first job, and ends so when it arrives; k5 has no
 *         needs_group_done, and runs. The name of the group is used again:
 *         the tasks of before do not count, and k7 runs. A task that ends
 *         failed counts too (k8, k9). A stop of the whole group ends each
 *         task once (k10, k11). needs_group_done without after_group is
 *         refused.
 *
 *      The cases below are tables (batch_step_t): which tasks hold their
 *      step at once, and what the test does then. A task more, or one less,
 *      fails the case.
 *
 *      L) group_parallel. l1 runs alone (number 1); l2 to l5 run two at
 *         once (number 2), and when the last of them runs alone, number 3
 *         waits; l6 to l8 have no limit and run at once. The keys with a
 *         wrong value, or without after_group, are refused. A task that
 *         waits and does not go next is not written again each time that
 *         the others change.
 *
 *      M) stop_at_failures. With 2, the group goes on after the first
 *         failure. At the second one, the tasks that wait end stopped (the
 *         detail names it), the one that runs goes on, and m7, which has
 *         no limit, runs after it. So does m8, with 3: the tasks that the
 *         failures stopped are no failures. The why of the stop of m3 is
 *         "group-failed", from outside: it counts as any failure.
 *
 *      N) needs_previous_done. n1, of number 1, fails: n3 and n4 do not
 *         run, below their limit of failures; n5 does not need it, and
 *         runs. n2 ends skipped, which is no failure.
 *
 *      O) needs_previous_done: a failure of the same number does not count.
 *
 *      P) needs_previous_done: a task with no after_group runs before every
 *         number, so its failure counts.
 *
 *      Q) The resume of a group: the manager pauses and plays with two
 *         tasks running. The same two go on, and no other; and a failure
 *         of before the pause counts after it.
 *
 *      R) needs_previous_done with a number, 1: r2, of number 2, fails, and
 *         r3, of number 3, runs. S) the same when s1, of number 1, fails:
 *         no other runs, also the ones of number 3.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>

#include "c_test_task_worker.h"
#include "c_test_tasks.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define CASE_TIMEOUT_MS     5000    // a case that has not ended by then fails
#define SLOW_TIMEOUT_MS     200     // case G: the exec_timeout of a step
#define GONE_TASK_ID        "20200101T000000-0001"  // case H: a live task of a kind that is gone
#define OLD_TASK_ID         "20200101T000000-0002"  // case H: a task that ended 100 days ago
#define OLD_DAYS            100
#define SETTLE_TURNS        20      // cases L to S: turns of the loop with no change

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    const char *holding;    // the tasks that hold their step at once, as they were made
    char op;                // 'r' the step of `name` ends, 's' stop it by force, 'p' the manager pauses and plays,
                            // 'w' as 's', with the why of a stop of the group
    const char *name;
} batch_step_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void start_case(hgobj gobj, char c);
PRIVATE void check_str(hgobj gobj, const char *what, const char *got, const char *expected);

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
    hgobj manager;
    hgobj timer;

    char cur_case;              // 'A' ... 'S'
    json_t *ids;                // {name: task_id}
    json_t *names;              // {task_id: name}
    json_t *workers;            // {task_id: worker} of a step that holds
    json_t *seqs;               // {task_id: the last seq seen}
    json_t *flags;              // {flag: true}: what the current case saw or did
    json_t *trail;              // ["<name>.<step>@<idx_job>", "<name>.<step>=<result>", ...]
    char in_turn[NAME_MAX];     // the task whose job holds a turn now
    int total_tasks;
    int looks;                  // a count of the current case
    const batch_step_t *steps;  // cases L to S: the steps, the last with no op
    const char *expected_ends;  // cases L to S: how each task must end
    int cur_step;
    BOOL settling;              // an EV_TEST_SETTLE is posted
    json_t *ends;               // cases L to S: {name: how it ended}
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
    priv->ids = json_object();
    priv->names = json_object();
    priv->workers = json_object();
    priv->seqs = json_object();
    priv->flags = json_object();
    priv->trail = json_array();
    priv->ends = json_object();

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
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->ids)
    JSON_DECREF(priv->names)
    JSON_DECREF(priv->workers)
    JSON_DECREF(priv->seqs)
    JSON_DECREF(priv->flags)
    JSON_DECREF(priv->trail)
    JSON_DECREF(priv->ends)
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
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->manager = gobj_find_service("tasks", TRUE);
    if(priv->manager) {
        gobj_subscribe_event(priv->manager, EV_TASK_CHANGED, 0, gobj);
    }
    gobj_post_event(gobj, EV_TEST_RUN, 0, gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->manager) {
        gobj_unsubscribe_event(priv->manager, EV_TASK_CHANGED, 0, gobj);
    }
    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  A job of a step of the kinds
 ***************************************************************************/
PRIVATE json_t *step_job(const char *step, const char *answer)
{
    return json_pack("{s:s, s:s, s:s, s:s}",
        "action", "run_step",
        "result", "step_result",
        "step", step,
        "answer", answer
    );
}

/***************************************************************************
 *  build_jobs of every kind: the list of jobs, owned by the caller
 ***************************************************************************/
PRIVATE json_t *build_jobs(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    const char *task_kind = kw_get_str(gobj, kw, "task_kind", "", KW_REQUIRED);
    json_t *jobs = json_array();
    json_t *job;

    if(strcmp(task_kind, "steps")==0 || strcmp(task_kind, "added")==0) {
        json_array_append_new(jobs, step_job("one", "now"));
        json_array_append_new(jobs, step_job("two", "skip"));
        json_array_append_new(jobs, step_job("three", "later"));

    } else if(strcmp(task_kind, "turns")==0) {
        job = step_job("build", "hold");
        json_object_set_new(job, "turn", json_string("builder"));
        json_array_append_new(jobs, job);

    } else if(strcmp(task_kind, "group")==0) {
        json_array_append_new(jobs, step_job("first", "later"));
        job = step_job("last", "later");
        json_object_set_new(job, "after_group", json_true());
        json_array_append_new(jobs, job);

    } else if(strcmp(task_kind, "group_long")==0) {
        json_array_append_new(jobs, step_job("long", "hold"));

    } else if(strcmp(task_kind, "unique")==0) {
        json_array_append_new(jobs, step_job("work", "hold"));

    } else if(strcmp(task_kind, "ask")==0) {
        json_array_append_new(jobs, json_pack("{s:{s:s, s:s, s:[s,s]}, s:s}",
            "question",
                "text", "confirm",
                "node", "n1",
                "options", "yes", "no",
            "result", "answer_result"
        ));
        json_array_append_new(jobs, step_job("after", "now"));

    } else if(strcmp(task_kind, "soft")==0) {
        json_array_append_new(jobs, step_job("one", "hold"));
        json_array_append_new(jobs, step_job("two", "now"));

    } else if(strcmp(task_kind, "solo_turn")==0) {
        job = step_job("solo", "hold");
        json_object_set_new(job, "turn", json_string("solo"));
        json_array_append_new(jobs, job);

    } else if(strcmp(task_kind, "fail")==0) {
        job = step_job("broken", "fail");
        json_object_del(job, "result");     // no result method: a result < 0 stops the task
        json_array_append_new(jobs, job);
        json_array_append_new(jobs, step_job("never", "now"));

    } else if(strcmp(task_kind, "slow")==0) {
        job = step_job("slow", "hold");
        json_object_set_new(job, "exec_timeout", json_integer(SLOW_TIMEOUT_MS));
        json_array_append_new(jobs, job);

    } else if(strcmp(task_kind, "resume")==0) {
        json_array_append_new(jobs, step_job("r1", "now"));
        json_array_append_new(jobs, step_job("r2", "hold"));
        json_array_append_new(jobs, step_job("r3", "now"));

    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "build_jobs of an unknown kind",
            "task_kind",    "%s", task_kind,
            NULL
        );
    }

    KW_DECREF(kw)
    return jobs;
}

/***************************************************************************
 *  build_jobs of the kind "plan": the jobs that the case wrote
 ***************************************************************************/
PRIVATE json_t *build_plan(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    json_t *jobs = kw_duplicate(gobj, kw_get_list(gobj, kw, "task_params`jobs", 0, KW_REQUIRED));
    KW_DECREF(kw)
    return jobs;
}

/***************************************************************************
 *  A job of a plan. `waits`: its after_group, and its needs_group_done
 ***************************************************************************/
PRIVATE json_t *plan_job(const char *step, const char *answer, const char *turn, json_t *after_group, BOOL needs)
{
    json_t *job = step_job(step, answer);
    if(turn) {
        json_object_set_new(job, "turn", json_string(turn));
    }
    if(after_group) {
        json_object_set_new(job, "after_group", after_group);
    }
    if(needs) {
        json_object_set_new(job, "needs_group_done", json_true());
    }
    return job;
}

/***************************************************************************
 *  A task of a plan, for create-tasks: one or two jobs
 ***************************************************************************/
PRIVATE json_t *plan_task(const char *name, json_t *job1, json_t *job2)
{
    json_t *jobs = json_array();
    json_array_append_new(jobs, job1);
    if(job2) {
        json_array_append_new(jobs, job2);
    }
    return json_pack("{s:s, s:{s:s, s:o}}",
        "task_kind", "plan",
        "task_params",
            "name", name,
            "jobs", jobs
    );
}

/***************************************************************************
 *  The build_jobs of a kind that names a method of a job by mistake: it
 *  answers STOP_TASK(), which is no list
 ***************************************************************************/
PRIVATE json_t *stop_build(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    STOP_TASK()
}

/***************************************************************************
 *  The action of a step: the worker does it
 ***************************************************************************/
PRIVATE json_t *run_step(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, kw, "task_id", "", KW_REQUIRED);
    const char *task_group = kw_get_str(gobj, kw, "task_group", "", KW_REQUIRED);
    const char *name = kw_get_str(gobj, kw, "task_params`name", "", KW_REQUIRED);
    int idx_job = (int)kw_get_int(gobj, kw, "idx_job", -1, KW_REQUIRED);
    const char *step = kw_get_str(gobj, kw, "job`step", "", KW_REQUIRED);
    const char *answer = kw_get_str(gobj, kw, "job`answer", "", KW_REQUIRED);
    const char *turn = kw_get_str(gobj, kw, "job`turn", "", 0);

    json_array_append_new(priv->trail, json_sprintf("%s.%s@%d", name, step, idx_job));

    if(strcmp(name, "h1")==0 && idx_job > 0) {
        json_t *output_data = gobj_read_json_attr(src, "output_data");
        check_str(gobj, "h1 output_data r1", kw_get_str(gobj, output_data, "r1", "", 0), "done");
    }

    hgobj worker = gobj_bottom_gobj(src);
    if(!worker || strcmp(gobj_read_str_attr(worker, "task_id"), task_id)!=0 ||
            strcmp(gobj_read_str_attr(worker, "task_group"), task_group)!=0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The worker of the task is not the bottom of its C_TASK, or has not its attrs",
            "task_id",      "%s", task_id,
            NULL
        );
        KW_DECREF(kw)
        STOP_TASK()
    }

    if(!empty_string(turn)) {
        if(!empty_string(priv->in_turn)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "Two jobs hold a turn at once",
                "task_id",      "%s", task_id,
                "holder",       "%s", priv->in_turn,
                NULL
            );
        }
        snprintf(priv->in_turn, sizeof(priv->in_turn), "%s", task_id);
    }

    if(strcmp(answer, "hold")==0) {
        json_object_set_new(priv->workers, task_id, json_integer((json_int_t)(size_t)worker));
        gobj_post_event(gobj, EV_TEST_HELD, json_pack("{s:s, s:s}", "task_id", task_id, "name", name), gobj);
    }
    gobj_send_event(worker, EV_TEST_STEP, json_pack("{s:s, s:s}", "step", step, "answer", answer), gobj);

    KW_DECREF(kw)
    CONTINUE_TASK()
}

/***************************************************************************
 *  The result of a step
 ***************************************************************************/
PRIVATE json_t *step_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, kw, "task_id", "", KW_REQUIRED);
    const char *name = kw_get_str(gobj, kw, "task_params`name", "", KW_REQUIRED);
    const char *step = kw_get_str(gobj, kw, "job`step", "", KW_REQUIRED);
    const char *turn = kw_get_str(gobj, kw, "job`turn", "", 0);
    int result = (int)kw_get_int(gobj, kw, "result", -1, KW_REQUIRED);
    BOOL skipped = kw_get_bool(gobj, kw, "skipped", 0, KW_REQUIRED);

    json_array_append_new(priv->trail, json_sprintf("%s.%s=%s",
        name, step, (result < 0)? "failed" : skipped? "skipped" : "done"
    ));
    json_t *output_data = gobj_read_json_attr(src, "output_data");
    if(json_is_object(output_data)) {
        json_object_set_new(output_data, step, json_string((result < 0)? "failed" : "done"));
    }
    if(!empty_string(turn) && strcmp(priv->in_turn, task_id)==0) {
        priv->in_turn[0] = 0;
    }

    KW_DECREF(kw)
    if(result < 0) {
        STOP_TASK()
    }
    CONTINUE_TASK()
}

/***************************************************************************
 *  The result of a question: "yes" goes on
 ***************************************************************************/
PRIVATE json_t *answer_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *name = kw_get_str(gobj, kw, "task_params`name", "", KW_REQUIRED);
    const char *answer = kw_get_str(gobj, kw, "data`answer", "", KW_REQUIRED);
    BOOL yes = strcmp(answer, "yes")==0;

    json_array_append_new(priv->trail, json_sprintf("%s.answer=%s", name, answer));

    KW_DECREF(kw)
    if(!yes) {
        STOP_TASK()
    }
    CONTINUE_TASK()
}

/***************************************************************************
 *  Log a failed check: the test counts every ERROR
 ***************************************************************************/
PRIVATE void fail(hgobj gobj, const char *what, const char *got, const char *expected)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "TEST FAIL",
        "case",         "%c", priv->cur_case,
        "what",         "%s", what,
        "got",          "%s", got? got : "",
        "expected",     "%s", expected? expected : "",
        NULL
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check_str(hgobj gobj, const char *what, const char *got, const char *expected)
{
    if(strcmp(got? got : "", expected)!=0) {
        fail(gobj, what, got, expected);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check_int(hgobj gobj, const char *what, json_int_t got, json_int_t expected)
{
    if(got != expected) {
        char sgot[32], sexpected[32];
        snprintf(sgot, sizeof(sgot), "%lld", (long long)got);
        snprintf(sexpected, sizeof(sexpected), "%lld", (long long)expected);
        fail(gobj, what, sgot, sexpected);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL flag_is(hgobj gobj, const char *flag)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    return json_object_get(priv->flags, flag)? TRUE : FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void flag_set(hgobj gobj, const char *flag)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_object_set_new(priv->flags, flag, json_true());
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *id_of(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    return json_string_value(json_object_get(priv->ids, name));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL state_ended(const char *state)
{
    return strcmp(state, "done")==0 || strcmp(state, "failed")==0 ||
        strcmp(state, "timeout")==0 || strcmp(state, "stopped")==0;
}

/***************************************************************************
 *  The position of an entry in the trail, -1 if it is not there
 ***************************************************************************/
PRIVATE int trail_pos(hgobj gobj, const char *entry)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    return json_list_str_index(priv->trail, entry, FALSE);
}

/***************************************************************************
 *  The entries of the trail of one task, joined by spaces
 ***************************************************************************/
PRIVATE void check_trail(hgobj gobj, const char *name, const char *expected)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char prefix[NAME_MAX];
    snprintf(prefix, sizeof(prefix), "%s.", name);
    char got[1024] = "";
    size_t idx;
    json_t *jn_entry;
    json_array_foreach(priv->trail, idx, jn_entry) {
        const char *entry = json_string_value(jn_entry);
        if(strncmp(entry, prefix, strlen(prefix))==0) {
            size_t len = strlen(got);
            snprintf(got + len, sizeof(got) - len, "%s%s", len? " " : "", entry);
        }
    }
    check_str(gobj, name, got, expected);
}

/***************************************************************************
 *  Register a task made by the manager
 ***************************************************************************/
PRIVATE void note_task(hgobj gobj, json_t *record)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, record, "task_id", "", KW_REQUIRED);
    const char *name = kw_get_str(gobj, record, "task_params`name", "", KW_REQUIRED);
    json_object_set_new(priv->ids, name, json_string(task_id));
    json_object_set_new(priv->names, task_id, json_string(name));
    priv->total_tasks++;
}

/***************************************************************************
 *  A command that must be done: its data (YOURS), or NULL (logged)
 ***************************************************************************/
PRIVATE json_t *cmd_ok(hgobj gobj, const char *command, json_t *kw)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *resp = gobj_command(priv->manager, command, kw, gobj);
    if(kw_get_int(gobj, resp, "result", -1, 0) < 0) {
        fail(gobj, command, kw_get_str(gobj, resp, "comment", "", 0), "done");
        JSON_DECREF(resp)
        return NULL;
    }
    json_t *data = json_incref(json_object_get(resp, "data"));
    JSON_DECREF(resp)
    return data;
}

/***************************************************************************
 *  A command that must be refused, with `expected` in its comment
 ***************************************************************************/
PRIVATE void cmd_refused(hgobj gobj, const char *command, json_t *kw, const char *expected)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *resp = gobj_command(priv->manager, command, kw, gobj);
    const char *comment = kw_get_str(gobj, resp, "comment", "", 0);
    if(kw_get_int(gobj, resp, "result", 0, 0) >= 0 || !strstr(comment, expected)) {
        fail(gobj, command, comment, expected);
    }
    JSON_DECREF(resp)
}

/***************************************************************************
 *  create-task: its task_id, or NULL (logged)
 ***************************************************************************/
PRIVATE const char *create_task(
    hgobj gobj,
    const char *task_kind,
    const char *name,
    const char *node,
    const char *task_group
)
{
    json_t *kw = json_pack("{s:s, s:{s:s}, s:s}",
        "task_kind", task_kind,
        "task_params", "name", name,
        "task_group", task_group
    );
    if(node) {
        json_object_set_new(json_object_get(kw, "task_params"), "node", json_string(node));
    }
    json_t *record = cmd_ok(gobj, "create-task", kw);
    if(!record) {
        return NULL;    // Error already logged
    }
    note_task(gobj, record);
    JSON_DECREF(record)
    return id_of(gobj, name);
}

/***************************************************************************
 *  create-tasks: the group, made at once
 ***************************************************************************/
PRIVATE void create_tasks(hgobj gobj, const char *task_group, json_t *task_list)
{
    json_t *records = cmd_ok(gobj, "create-tasks",
        json_pack("{s:s, s:o}", "task_group", task_group, "task_list", task_list)
    );
    size_t idx;
    json_t *record;
    json_array_foreach(records, idx, record) {
        note_task(gobj, record);
    }
    JSON_DECREF(records)
}

/***************************************************************************
 *  stop-task of one task: the state of the record in the answer
 ***************************************************************************/
PRIVATE void stop_task(hgobj gobj, const char *name, BOOL force, const char *expected_state)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = id_of(gobj, name);
    json_t *records = cmd_ok(gobj, "stop-task",
        json_pack("{s:s, s:b}", "task_id", task_id? task_id : "", "force", force)
    );
    check_str(gobj, name,
        kw_get_str(gobj, json_array_get(records, 0), "state", "", 0), expected_state
    );
    JSON_DECREF(records)
    if(task_id && strcmp(expected_state, "stopped")==0 && strcmp(priv->in_turn, task_id)==0) {
        priv->in_turn[0] = 0;
    }
}

/***************************************************************************
 *  The worker of a step that holds ends it
 ***************************************************************************/
PRIVATE void release(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = id_of(gobj, name);
    hgobj worker = (hgobj)(size_t)json_integer_value(json_object_get(priv->workers, task_id? task_id : ""));
    if(!worker) {
        fail(gobj, "release", name, "a worker that holds a step");
        return;
    }
    json_object_del(priv->workers, task_id);
    gobj_send_event(worker, EV_TEST_RELEASE, 0, gobj);
}

/***************************************************************************
 *  The entry n of the results of a record
 ***************************************************************************/
PRIVATE json_t *result_n(hgobj gobj, json_t *record, size_t n)
{
    return json_array_get(kw_get_list(gobj, record, "results", 0, KW_REQUIRED), n);
}

/***************************************************************************
 *  The end of a case: the next one starts
 ***************************************************************************/
PRIVATE void end_case(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char msg[32];
    snprintf(msg, sizeof(msg), "case %c ok", priv->cur_case);
    gobj_log_info(gobj, 0,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", msg,
        NULL
    );
    clear_timeout(priv->timer);
    if(priv->cur_case < 'S') {
        start_case(gobj, (char)(priv->cur_case + 1));
    } else {
        priv->cur_case = 0;
        gobj_post_event(gobj, EV_TEST_NO_LIMIT, 0, gobj);
    }
}

/***************************************************************************
 *  Case A: kinds, and a task of three steps
 ***************************************************************************/
PRIVATE void start_case_a(hgobj gobj)
{
    cmd_refused(gobj, "add-task-kind", json_pack("{s:s, s:s, s:s, s:s}",
        "task_kind", "steps", "gobj_jobs", "test_tasks",
        "build_jobs", "build_jobs", "worker_gclass", "C_TEST_TASK_WORKER"
    ), "exists already");
    cmd_refused(gobj, "add-task-kind", json_pack("{s:s, s:s, s:s, s:s}",
        "task_kind", "bad", "gobj_jobs", "test_tasks",
        "build_jobs", "build_jobs", "worker_gclass", "C_NOT_REGISTERED"
    ), "is not registered");
    json_t *kinds = cmd_ok(gobj, "add-task-kind", json_pack("{s:s, s:s, s:s, s:s}",
        "task_kind", "added", "gobj_jobs", "test_tasks",
        "build_jobs", "build_jobs", "worker_gclass", "C_TEST_TASK_WORKER"
    ));
    JSON_DECREF(kinds)
    kinds = cmd_ok(gobj, "list-task-kinds", json_object());
    if(!json_object_get(kinds, "added") || !json_object_get(kinds, "steps") ||
            json_object_get(kinds, "bad")) {
        fail(gobj, "list-task-kinds", "", "added and steps, not bad");
    }
    JSON_DECREF(kinds)
    cmd_refused(gobj, "add-task-kind", json_pack("{s:s, s:s, s:s, s:s, s:s}",
        "task_kind", "outside", "gobj_jobs", "test_tasks",
        "build_jobs", "build_jobs", "worker_gclass", "C_TEST_TASK_WORKER",
        "__username__", "someone@example.com"
    ), "no permission to 'add-task-kind'");
    cmd_refused(gobj, "create-task", json_pack("{s:s, s:{s:s}}",
        "task_kind", "nope", "task_params", "name", "x"
    ), "unknown task_kind");
    cmd_refused(gobj, "create-task", json_pack("{s:s, s:{s:s}}",
        "task_kind", "bad_build", "task_params", "name", "x"
    ), "did not return a list of jobs");

    create_task(gobj, "steps", "a", NULL, "");
}

PRIVATE void case_a_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    if(strcmp(name, "a")!=0 || !strcmp(state, "running")) {
        return;
    }
    check_str(gobj, "a state", state, "done");
    check_int(gobj, "a results", (json_int_t)json_array_size(kw_get_list(gobj, record, "results", 0, KW_REQUIRED)), 3);
    check_str(gobj, "a result 0", kw_get_str(gobj, result_n(gobj, record, 0), "result", "", 0), "done");
    check_str(gobj, "a result 1", kw_get_str(gobj, result_n(gobj, record, 1), "result", "", 0), "skipped");
    check_str(gobj, "a why 1", kw_get_str(gobj, result_n(gobj, record, 1), "why", "", 0), "done-already");
    check_str(gobj, "a result 2", kw_get_str(gobj, result_n(gobj, record, 2), "result", "", 0), "done");
    check_str(gobj, "a data 2", kw_get_str(gobj, result_n(gobj, record, 2), "data`step", "", 0), "three");
    check_trail(gobj, "a", "a.one@0 a.one=done a.two@1 a.two=skipped a.three@2 a.three=done");
    end_case(gobj);
}

/***************************************************************************
 *  Case B: a turn between two tasks
 ***************************************************************************/
PRIVATE void start_case_b(hgobj gobj)
{
    create_task(gobj, "turns", "b1", NULL, "");
    create_task(gobj, "turns", "b2", NULL, "");
}

PRIVATE void try_case_b(hgobj gobj)
{
    if(flag_is(gobj, "b1_held") && flag_is(gobj, "b2_waits") && !flag_is(gobj, "b1_released")) {
        flag_set(gobj, "b1_released");
        release(gobj, "b1");
    }
}

PRIVATE void case_b_held(hgobj gobj, const char *name)
{
    if(strcmp(name, "b1")==0) {
        flag_set(gobj, "b1_held");
        try_case_b(gobj);
    } else if(strcmp(name, "b2")==0) {
        if(trail_pos(gobj, "b1.build=done") < 0) {
            fail(gobj, "b2", "its job runs", "after the job of b1 ended");
        }
        release(gobj, "b2");
    }
}

PRIVATE void case_b_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    if(strcmp(name, "b1")==0) {
        if(strcmp(state, "running")==0 && kw_get_int(gobj, record, "idx_job", 0, 0)==1 &&
                json_array_size(kw_get_list(gobj, record, "results", 0, 0))==1) {
            flag_set(gobj, "b1_holds");
            check_str(gobj, "b1 turns_held",
                json_string_value(json_array_get(kw_get_list(gobj, record, "turns_held", 0, 0), 0)),
                "builder"
            );
        }
        return;
    }
    if(strcmp(name, "b2")!=0) {
        return;
    }
    if(strcmp(state, "waiting_turn")==0) {
        char detail[NAME_MAX];
        snprintf(detail, sizeof(detail), "builder: %s", id_of(gobj, "b1"));
        check_str(gobj, "b2 detail", kw_get_str(gobj, record, "detail", "", 0), detail);
        flag_set(gobj, "b2_waits");
        try_case_b(gobj);
    } else if(strcmp(state, "done")==0) {
        if(!flag_is(gobj, "b1_holds")) {
            fail(gobj, "b1", "never seen in its job with the turn", "seen");
        }
        check_int(gobj, "b2 results", (json_int_t)json_array_size(kw_get_list(gobj, record, "results", 0, 0)), 2);
        check_int(gobj, "b2 turns_held", (json_int_t)json_array_size(kw_get_list(gobj, record, "turns_held", 0, 0)), 0);
        check_trail(gobj, "b1", "b1.build@1 b1.build=done");
        check_trail(gobj, "b2", "b2.build@1 b2.build=done");
        end_case(gobj);
    } else if(strcmp(state, "running")!=0) {
        fail(gobj, "b2 state", state, "done");
    }
}

/***************************************************************************
 *  Case C: after_group with two waiting jobs, and create-tasks
 ***************************************************************************/
PRIVATE void start_case_c(hgobj gobj)
{
    create_tasks(gobj, "g", json_pack("[{s:s, s:{s:s}}, {s:s, s:{s:s}}, {s:s, s:{s:s}}]",
        "task_kind", "group", "task_params", "name", "c1",
        "task_kind", "group", "task_params", "name", "c2",
        "task_kind", "group_long", "task_params", "name", "c3"
    ));
    cmd_refused(gobj, "create-tasks", json_pack("{s:s, s:[{s:s, s:{s:s}}]}",
        "task_group", "g",
        "task_list", "task_kind", "group", "task_params", "name", "c9"
    ), "has a live task");
    cmd_refused(gobj, "create-task", json_pack("{s:s, s:{s:s}, s:s}",
        "task_kind", "group", "task_params", "name", "c9", "task_group", "g"
    ), "has a live task");
    cmd_refused(gobj, "create-tasks", json_pack("{s:s, s:[{s:s, s:{s:s}}, {s:s, s:{s:s}}]}",
        "task_group", "g2",
        "task_list",
            "task_kind", "group", "task_params", "name", "y1",
            "task_kind", "nope", "task_params", "name", "y2"
    ), "task 1 of task_list");
    json_t *records = cmd_ok(gobj, "list-tasks", json_pack("{s:s}", "task_group", "g2"));
    check_int(gobj, "tasks of g2", (json_int_t)json_array_size(records), 0);
    JSON_DECREF(records)
}

PRIVATE void try_case_c(hgobj gobj)
{
    if(flag_is(gobj, "c1_waits_c3") && flag_is(gobj, "c2_waits_c3") &&
            flag_is(gobj, "c3_held") && !flag_is(gobj, "c3_released")) {
        flag_set(gobj, "c3_released");
        release(gobj, "c3");
    }
}

PRIVATE void case_c_held(hgobj gobj, const char *name)
{
    if(strcmp(name, "c3")==0) {
        flag_set(gobj, "c3_held");
        try_case_c(gobj);
    }
}

PRIVATE void case_c_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    char c3_running[NAME_MAX];
    snprintf(c3_running, sizeof(c3_running), "%s running", id_of(gobj, "c3"));
    char c1_running[NAME_MAX];
    snprintf(c1_running, sizeof(c1_running), "%s running", id_of(gobj, "c1"));
    const char *detail = kw_get_str(gobj, record, "detail", "", 0);

    if(strcmp(state, "waiting_group")==0) {
        if(strcmp(name, "c1")==0 && strcmp(detail, c3_running)==0) {
            flag_set(gobj, "c1_waits_c3");
        } else if(strcmp(name, "c2")==0 && empty_string(detail)) {
            flag_set(gobj, "c2_waits_c3");      // c1 goes next, so only c1 names c3
        } else if(strcmp(name, "c2")==0 && strcmp(detail, c1_running)==0) {
            flag_set(gobj, "c2_waits_c1");
        }
        try_case_c(gobj);
        return;
    }
    if(strcmp(state, "running")==0) {
        return;
    }
    if(strcmp(state, "done")!=0) {
        fail(gobj, name, state, "done");
        return;
    }
    if(strcmp(name, "c1")==0) {
        check_int(gobj, "c1 results", (json_int_t)json_array_size(kw_get_list(gobj, record, "results", 0, 0)), 3);
    }
    if(strcmp(name, "c2")!=0) {
        return;
    }
    if(!flag_is(gobj, "c2_waits_c1")) {
        fail(gobj, "c2", "it did not wait for c1", "it waits for c1");
    }
    int c3_end = trail_pos(gobj, "c3.long=done");
    int c1_last = trail_pos(gobj, "c1.last@2");
    int c1_last_end = trail_pos(gobj, "c1.last=done");
    int c2_last = trail_pos(gobj, "c2.last@2");
    if(!(c3_end >= 0 && c3_end < c1_last && c1_last < c1_last_end && c1_last_end < c2_last)) {
        fail(gobj, "after_group order", "", "c3 ends, then c1 runs its last step, then c2");
    }
    end_case(gobj);
}

/***************************************************************************
 *  Case D: unique_by, and the forced stop
 ***************************************************************************/
PRIVATE void start_case_d(hgobj gobj)
{
    const char *d1 = create_task(gobj, "unique", "d1", "n1", "");
    cmd_refused(gobj, "create-task", json_pack("{s:s, s:{s:s, s:s}}",
        "task_kind", "unique", "task_params", "name", "d1b", "node", "n1"
    ), d1? d1 : "?");
    create_task(gobj, "unique", "d2", "n2", "");
}

PRIVATE void case_d_held(hgobj gobj, const char *name)
{
    if(strcmp(name, "d1")==0) {
        flag_set(gobj, "d1_held");
    } else if(strcmp(name, "d2")==0) {
        flag_set(gobj, "d2_held");
    } else {
        return;
    }
    if(flag_is(gobj, "d1_held") && flag_is(gobj, "d2_held") && !flag_is(gobj, "d_stopped")) {
        flag_set(gobj, "d_stopped");
        stop_task(gobj, "d1", TRUE, "stopped");
        stop_task(gobj, "d2", TRUE, "stopped");
        create_task(gobj, "unique", "d3", "n1", "");    // n1 is free: d1 ended
        stop_task(gobj, "d3", TRUE, "stopped");
    }
}

PRIVATE void case_d_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    if(strcmp(name, "d3")!=0 || strcmp(state, "stopped")!=0) {
        return;
    }
    check_int(gobj, "d3 results", (json_int_t)json_array_size(kw_get_list(gobj, record, "results", 0, 0)), 1);
    check_str(gobj, "d3 result 0", kw_get_str(gobj, result_n(gobj, record, 0), "result", "", 0), "stopped");
    check_str(gobj, "d3 why", kw_get_str(gobj, record, "why", "", 0), "stop-task");
    check_trail(gobj, "d1", "d1.work@0");
    end_case(gobj);
}

/***************************************************************************
 *  Case E: questions
 ***************************************************************************/
PRIVATE void start_case_e(hgobj gobj)
{
    create_task(gobj, "ask", "e1", NULL, "");
    create_task(gobj, "ask", "e2", NULL, "");
}

PRIVATE void case_e_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    if(strcmp(state, "waiting_answer")==0) {
        check_str(gobj, "question text", kw_get_str(gobj, record, "question`text", "", 0), "confirm");
        check_str(gobj, "question node", kw_get_str(gobj, record, "question`node", "", 0), "n1");
        const char *task_id = id_of(gobj, name);
        if(strcmp(name, "e1")==0 && !flag_is(gobj, "e1_answered")) {
            flag_set(gobj, "e1_answered");
            cmd_refused(gobj, "answer-task", json_pack("{s:s, s:s}",
                "task_id", task_id, "answer", "maybe"
            ), "one of the options");
            json_t *answered = cmd_ok(gobj, "answer-task", json_pack("{s:s, s:s}",
                "task_id", task_id, "answer", "yes"
            ));
            check_str(gobj, "e1 answered", kw_get_str(gobj, answered, "state", "", 0), "running");
            JSON_DECREF(answered)
            cmd_refused(gobj, "answer-task", json_pack("{s:s, s:s}",
                "task_id", task_id, "answer", "yes"
            ), "waits for no answer");
        } else if(strcmp(name, "e2")==0 && !flag_is(gobj, "e2_answered")) {
            flag_set(gobj, "e2_answered");
            json_t *answered = cmd_ok(gobj, "answer-task", json_pack("{s:s, s:s}",
                "task_id", task_id, "answer", "no"
            ));
            JSON_DECREF(answered)
        }
        return;
    }

    if(strcmp(name, "e1")==0 && strcmp(state, "done")==0) {
        json_t *answers = kw_get_list(gobj, record, "answers", 0, 0);
        check_str(gobj, "e1 answer", kw_get_str(gobj, json_array_get(answers, 0), "answer", "", 0), "yes");
        check_str(gobj, "e1 data answer",
            kw_get_str(gobj, result_n(gobj, record, 0), "data`answer", "", 0), "yes"
        );
        check_int(gobj, "e1 results", (json_int_t)json_array_size(kw_get_list(gobj, record, "results", 0, 0)), 2);
        check_trail(gobj, "e1", "e1.answer=yes e1.after@1 e1.after=done");
        flag_set(gobj, "e1_done");
    } else if(strcmp(name, "e2")==0 && strcmp(state, "failed")==0) {
        check_str(gobj, "e2 why", kw_get_str(gobj, record, "why", "", 0), "job-failed");
        check_trail(gobj, "e2", "e2.answer=no");
        flag_set(gobj, "e2_done");
    } else if(strcmp(state, "running")!=0) {
        fail(gobj, name, state, "e1 done, e2 failed");
    }
    if(flag_is(gobj, "e1_done") && flag_is(gobj, "e2_done")) {
        end_case(gobj);
    }
}

/***************************************************************************
 *  Case F: stops
 ***************************************************************************/
PRIVATE void start_case_f(hgobj gobj)
{
    create_task(gobj, "soft", "f1", NULL, "");
    create_task(gobj, "solo_turn", "f2", NULL, "");
    create_task(gobj, "solo_turn", "f3", NULL, "");
    create_tasks(gobj, "gf", json_pack("[{s:s, s:{s:s}}, {s:s, s:{s:s}}]",
        "task_kind", "soft", "task_params", "name", "f4",
        "task_kind", "soft", "task_params", "name", "f5"
    ));
}

PRIVATE void try_case_f(hgobj gobj)
{
    if(flag_is(gobj, "f2_held") && flag_is(gobj, "f3_waits") && !flag_is(gobj, "f23_stopped")) {
        flag_set(gobj, "f23_stopped");
        stop_task(gobj, "f3", FALSE, "stopped");    // it waits for a turn: at once
        stop_task(gobj, "f2", TRUE, "stopped");     // the turn goes back
        create_task(gobj, "solo_turn", "f6", NULL, "");
    }
    if(flag_is(gobj, "f4_held") && flag_is(gobj, "f5_held") && !flag_is(gobj, "gf_stopped")) {
        flag_set(gobj, "gf_stopped");
        json_t *records = cmd_ok(gobj, "stop-task", json_pack("{s:s, s:b}",
            "task_group", "gf", "force", 1
        ));
        check_int(gobj, "gf stopped", (json_int_t)json_array_size(records), 2);
        size_t idx;
        json_t *record;
        json_array_foreach(records, idx, record) {
            check_str(gobj, "gf state", kw_get_str(gobj, record, "state", "", 0), "stopped");
        }
        JSON_DECREF(records)
    }
}

PRIVATE void case_f_held(hgobj gobj, const char *name)
{
    if(strcmp(name, "f1")==0) {
        stop_task(gobj, "f1", FALSE, "stopping");   // its job runs: it ends first
        release(gobj, "f1");
    } else if(strcmp(name, "f2")==0) {
        flag_set(gobj, "f2_held");
    } else if(strcmp(name, "f4")==0) {
        flag_set(gobj, "f4_held");
    } else if(strcmp(name, "f5")==0) {
        flag_set(gobj, "f5_held");
    } else if(strcmp(name, "f6")==0) {
        stop_task(gobj, "f6", TRUE, "stopped");     // it got the turn of f2
    }
    try_case_f(gobj);
}

PRIVATE void case_f_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    if(strcmp(name, "f3")==0 && strcmp(state, "waiting_turn")==0) {
        flag_set(gobj, "f3_waits");
        try_case_f(gobj);
        return;
    }
    if(strcmp(state, "stopped")!=0) {
        return;
    }
    if(strcmp(name, "f1")==0) {
        check_str(gobj, "f1 why", kw_get_str(gobj, record, "why", "", 0), "stop-task");
        check_int(gobj, "f1 results", (json_int_t)json_array_size(kw_get_list(gobj, record, "results", 0, 0)), 1);
        check_str(gobj, "f1 result 0", kw_get_str(gobj, result_n(gobj, record, 0), "result", "", 0), "done");
        check_trail(gobj, "f1", "f1.one@0 f1.one=done");
    } else if(strcmp(name, "f3")==0) {
        check_int(gobj, "f3 results", (json_int_t)json_array_size(kw_get_list(gobj, record, "results", 0, 0)), 1);
        check_str(gobj, "f3 result 0", kw_get_str(gobj, result_n(gobj, record, 0), "result", "", 0), "stopped");
        check_trail(gobj, "f3", "");
    }
    char flag[NAME_MAX];
    snprintf(flag, sizeof(flag), "%s_ended", name);
    flag_set(gobj, flag);
    if(flag_is(gobj, "f1_ended") && flag_is(gobj, "f2_ended") && flag_is(gobj, "f3_ended") &&
            flag_is(gobj, "f4_ended") && flag_is(gobj, "f5_ended") && flag_is(gobj, "f6_ended")) {
        check_trail(gobj, "f6", "f6.solo@1");
        end_case(gobj);
    }
}

/***************************************************************************
 *  Case G: a step that fails, a step that times out; the lists and stats
 ***************************************************************************/
PRIVATE void start_case_g(hgobj gobj)
{
    create_task(gobj, "fail", "g1", NULL, "");
    create_task(gobj, "slow", "g2", NULL, "");
}

PRIVATE void case_g_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strcmp(state, "running")==0) {
        return;
    }
    if(strcmp(name, "g1")==0) {
        check_str(gobj, "g1 state", state, "failed");
        check_str(gobj, "g1 why", kw_get_str(gobj, record, "why", "", 0), "broken");
        check_str(gobj, "g1 detail", kw_get_str(gobj, record, "detail", "", 0), "the step broke");
        check_str(gobj, "g1 result 0", kw_get_str(gobj, result_n(gobj, record, 0), "result", "", 0), "failed");
        check_trail(gobj, "g1", "g1.broken@0");
        flag_set(gobj, "g1_ended");
    } else if(strcmp(name, "g2")==0) {
        check_str(gobj, "g2 state", state, "timeout");
        check_str(gobj, "g2 why", kw_get_str(gobj, record, "why", "", 0), "timeout");
        check_str(gobj, "g2 result 0", kw_get_str(gobj, result_n(gobj, record, 0), "result", "", 0), "timeout");
        flag_set(gobj, "g2_ended");
    }
    if(!flag_is(gobj, "g1_ended") || !flag_is(gobj, "g2_ended")) {
        return;
    }

    json_t *records = cmd_ok(gobj, "list-tasks", json_object());
    check_int(gobj, "list-tasks", (json_int_t)json_array_size(records), priv->total_tasks);
    JSON_DECREF(records)
    check_int(gobj, "tasks_ended", gobj_read_integer_attr(priv->manager, "tasks_ended"), priv->total_tasks);
    check_int(gobj, "tasks_running", gobj_read_integer_attr(priv->manager, "tasks_running"), 0);
    check_int(gobj, "tasks_waiting", gobj_read_integer_attr(priv->manager, "tasks_waiting"), 0);
    cmd_refused(gobj, "task-status", json_pack("{s:s}", "task_id", "nope"), "task not found");
    json_t *status = cmd_ok(gobj, "task-status", json_pack("{s:s}", "task_id", id_of(gobj, "g1")));
    check_str(gobj, "task-status g1", kw_get_str(gobj, status, "state", "", 0), "failed");
    JSON_DECREF(status)
    end_case(gobj);
}

/***************************************************************************
 *  Case H: the store and the resume
 ***************************************************************************/
PRIVATE void start_case_h(hgobj gobj)
{
    create_task(gobj, "resume", "h1", NULL, "");
    create_task(gobj, "turns", "h2", NULL, "");
    create_task(gobj, "turns", "h3", NULL, "");
    create_task(gobj, "ask", "h4", NULL, "");
    create_task(gobj, "soft", "h5", NULL, "");
    create_task(gobj, "ask", "h6", NULL, "");
}

PRIVATE void try_case_h(hgobj gobj)
{
    if(flag_is(gobj, "h1_held") && flag_is(gobj, "h2_held") && flag_is(gobj, "h3_waits") &&
            flag_is(gobj, "h4_asks") && flag_is(gobj, "h5_stopping") && flag_is(gobj, "h6_asks") &&
            !flag_is(gobj, "restart")) {
        flag_set(gobj, "restart");
        gobj_post_event(gobj, EV_TEST_RESTART, 0, gobj);
    }
}

PRIVATE void case_h_held(hgobj gobj, const char *name)
{
    if(!flag_is(gobj, "restarted")) {
        if(strcmp(name, "h5")==0) {
            stop_task(gobj, "h5", FALSE, "stopping");   // and the yuno stops during its job
            flag_set(gobj, "h5_stopping");
        } else {
            char flag[NAME_MAX];
            snprintf(flag, sizeof(flag), "%s_held", name);
            flag_set(gobj, flag);
        }
        try_case_h(gobj);
        return;
    }
    if(strcmp(name, "h3")==0 && trail_pos(gobj, "h2.build=done") < 0) {
        fail(gobj, "h3", "its job runs", "after the job of h2 ended");
    }
    release(gobj, name);
}

PRIVATE void case_h_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    if(!flag_is(gobj, "restarted")) {
        if(strcmp(name, "h3")==0 && strcmp(state, "waiting_turn")==0) {
            flag_set(gobj, "h3_waits");
        } else if(strcmp(name, "h4")==0 && strcmp(state, "waiting_answer")==0) {
            flag_set(gobj, "h4_asks");
        } else if(strcmp(name, "h6")==0 && strcmp(state, "waiting_answer")==0) {
            flag_set(gobj, "h6_asks");
        }
        try_case_h(gobj);
        return;
    }

    if(strcmp(state, "waiting_answer")==0) {
        if(strcmp(name, "h6")!=0) {
            fail(gobj, name, "asked again after the resume", "only h6, which had no answer");
            return;
        }
        check_str(gobj, "h6 question again", kw_get_str(gobj, record, "question`text", "", 0), "confirm");
        json_t *answered = cmd_ok(gobj, "answer-task", json_pack("{s:s, s:s}",
            "task_id", id_of(gobj, "h6"), "answer", "yes"
        ));
        JSON_DECREF(answered)
        return;
    }
    if(strcmp(state, "running")==0 || strncmp(state, "waiting_", 8)==0) {
        return;
    }

    if(strcmp(name, "h1")==0) {
        check_str(gobj, "h1 state", state, "done");
        check_int(gobj, "h1 results", (json_int_t)json_array_size(kw_get_list(gobj, record, "results", 0, 0)), 3);
        check_str(gobj, "h1 output_data r3", kw_get_str(gobj, record, "output_data`r3", "", 0), "done");
        check_trail(gobj, "h1", "h1.r1@0 h1.r1=done h1.r2@1 h1.r2@1 h1.r2=done h1.r3@2 h1.r3=done");
    } else if(strcmp(name, "h2")==0) {
        check_str(gobj, "h2 state", state, "done");
        check_trail(gobj, "h2", "h2.build@1 h2.build@1 h2.build=done");
    } else if(strcmp(name, "h3")==0) {
        check_str(gobj, "h3 state", state, "done");
        check_trail(gobj, "h3", "h3.build@1 h3.build=done");
    } else if(strcmp(name, "h4")==0 || strcmp(name, "h6")==0) {
        check_str(gobj, name, state, "done");
        check_int(gobj, "answers", (json_int_t)json_array_size(kw_get_list(gobj, record, "answers", 0, 0)), 1);
        char trail[NAME_MAX];
        snprintf(trail, sizeof(trail), "%s.answer=yes %s.after@1 %s.after=done", name, name, name);
        check_trail(gobj, name, trail);
    } else if(strcmp(name, "h5")==0) {
        check_str(gobj, "h5 state", state, "stopped");
        check_str(gobj, "h5 why", kw_get_str(gobj, record, "why", "", 0), "stop-task");
        check_int(gobj, "h5 results", (json_int_t)json_array_size(kw_get_list(gobj, record, "results", 0, 0)), 0);
        check_trail(gobj, "h5", "h5.one@0");
    } else if(strcmp(name, "hx")==0) {
        check_str(gobj, "hx state", state, "failed");
        check_str(gobj, "hx why", kw_get_str(gobj, record, "why", "", 0), "unknown-kind");
        check_str(gobj, "hx detail", kw_get_str(gobj, record, "detail", "", 0), "gone");
        check_trail(gobj, "hx", "");
    }

    char flag[NAME_MAX];
    snprintf(flag, sizeof(flag), "%s_ended", name);
    flag_set(gobj, flag);
    const char *names[] = {"h1", "h2", "h3", "h4", "h5", "h6", "hx", 0};
    for(int i=0; names[i]; i++) {
        snprintf(flag, sizeof(flag), "%s_ended", names[i]);
        if(!flag_is(gobj, flag)) {
            return;
        }
    }

    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    json_t *records = cmd_ok(gobj, "list-tasks", json_pack("{s:i}", "ended_days", OLD_DAYS * 10));
    check_int(gobj, "list-tasks after the resume", (json_int_t)json_array_size(records), priv->total_tasks);
    JSON_DECREF(records)
    check_int(gobj, "tasks_running", gobj_read_integer_attr(priv->manager, "tasks_running"), 0);
    check_int(gobj, "tasks_waiting", gobj_read_integer_attr(priv->manager, "tasks_waiting"), 0);
    end_case(gobj);
}

/***************************************************************************
 *  A record of the store as the manager writes it
 ***************************************************************************/
PRIVATE json_t *store_record(
    const char *task_id,
    const char *task_kind,
    const char *name,
    const char *state,
    json_int_t tm,
    json_int_t ended_at
)
{
    return json_pack("{s:s, s:s, s:s, s:{s:s}, s:[{s:s, s:s, s:s, s:s}], s:i, s:s, s:s, s:s,"
        " s:[], s:n, s:[], s:[], s:{}, s:{}, s:s, s:I, s:I, s:I, s:I, s:I}",
        "task_id", task_id,
        "task_kind", task_kind,
        "task_group", "",
        "task_params", "name", name,
        "jobs", "action", "run_step", "result", "step_result", "step", "x", "answer", "now",
        "idx_job", 0,
        "state", state,
        "why", "",
        "detail", "",
        "results",
        "question",
        "answers",
        "turns_held",
        "input_data",
        "output_data",
        "created_by", "",
        "created_at", tm,
        "started_at", tm,
        "ended_at", ended_at,
        "seq", (json_int_t)3,
        "tm", tm
    );
}

/***************************************************************************
 *  A record into the store of the manager, while it is paused
 ***************************************************************************/
PRIVATE void add_record_to_store(hgobj gobj, json_t *record)    // owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *tranger = tranger2_startup(
        gobj,
        json_pack("{s:s, s:s, s:b}",
            "path", gobj_read_str_attr(priv->manager, "tranger_path"),
            "filename_mask", "%Y-%m",
            "master", 1
        ),
        0
    );
    if(!tranger || !tranger2_open_topic(tranger, "tasks", TRUE)) {
        fail(gobj, "the store of the tasks", "it does not open", "it opens while the manager is paused");
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        JSON_DECREF(record)
        return;
    }

    md2_record_ex_t md_record;
    if(tranger2_append_record(tranger, "tasks", 0, 0, &md_record, record) < 0) {
        fail(gobj, "tranger2_append_record", "", "the record appended");
    }
    tranger2_shutdown(tranger);
}

/***************************************************************************
 *  Case H, while the manager is paused: two records into its store
 ***************************************************************************/
PRIVATE void add_records_to_store(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t now = (json_int_t)time_in_seconds();
    json_int_t old = now - OLD_DAYS * 86400;
    add_record_to_store(gobj, store_record(GONE_TASK_ID, "gone", "hx", "running", now, 0));
    add_record_to_store(gobj, store_record(OLD_TASK_ID, "steps", "hold", "done", old, old));

    json_object_set_new(priv->ids, "hx", json_string(GONE_TASK_ID));
    json_object_set_new(priv->names, GONE_TASK_ID, json_string("hx"));
    priv->total_tasks++;
}

/***************************************************************************
 *  Case H: the keys of the store of the running manager
 ***************************************************************************/
PRIVATE void check_store_keys(hgobj gobj)
{
    hgobj gobj_tranger = gobj_find_service("tranger_tasks", FALSE);
    json_t *tranger = gobj_tranger? gobj_read_pointer_attr(gobj_tranger, "tranger") : NULL;
    if(!tranger) {
        fail(gobj, "the service tranger_tasks", "not found", "the store of the manager");
        return;
    }
    json_t *keys = tranger2_list_keys(tranger, "tasks");
    if(json_list_str_index(keys, OLD_TASK_ID, FALSE) >= 0) {
        fail(gobj, "the key of the old task", "in the store", "deleted");
    }
    if(json_list_str_index(keys, GONE_TASK_ID, FALSE) < 0) {
        fail(gobj, "the key of the task of a gone kind", "not in the store", "in the store");
    }
    JSON_DECREF(keys)
}

/***************************************************************************
 *  The worker of a task publishes EV_ON_OPEN: its link opened again
 ***************************************************************************/
PRIVATE void reopen(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj worker = gobj_find_child(priv->manager, json_pack("{s:s, s:s}",
        "__gclass_name__", C_TEST_TASK_WORKER,
        "__gobj_name__", id_of(gobj, name)
    ));
    if(!worker) {
        fail(gobj, "reopen", name, "a worker");
        return;
    }
    gobj_send_event(worker, EV_TEST_REOPEN, 0, gobj);
}

/***************************************************************************
 *  Case I: a worker whose link opens again while its task waits
 ***************************************************************************/
PRIVATE void start_case_i(hgobj gobj)
{
    create_tasks(gobj, "i", json_pack("[o, o, o]",
        plan_task("i1", plan_job("build", "hold", "builder", 0, FALSE), 0),
        plan_task("i2", plan_job("build", "hold", "builder", 0, FALSE), plan_job("tail", "hold", 0, 0, FALSE)),
        plan_task("i3", plan_job("build", "hold", "builder", 0, FALSE), 0)
    ));
}

PRIVATE void try_case_i(hgobj gobj)
{
    if(flag_is(gobj, "i1_held") && flag_is(gobj, "i2_waits") && flag_is(gobj, "i3_waits") &&
            !flag_is(gobj, "i1_released")) {
        flag_set(gobj, "i1_released");
        reopen(gobj, "i2");
        reopen(gobj, "i2");
        release(gobj, "i1");
    }
    if(flag_is(gobj, "i6_held") && flag_is(gobj, "i4_waits") && flag_is(gobj, "i5_waits") &&
            !flag_is(gobj, "i6_released")) {
        flag_set(gobj, "i6_released");
        reopen(gobj, "i4");
        release(gobj, "i6");
    }
}

PRIVATE void look_again(hgobj gobj, const char *task_id, const char *name)
{
    gobj_post_event(gobj, EV_TEST_HELD, json_pack("{s:s, s:s}", "task_id", task_id, "name", name), gobj);
}

PRIVATE void case_i_held(hgobj gobj, const char *task_id, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strcmp(name, "i2")==0) {
        if(trail_pos(gobj, "i2.tail@2") < 0) {
            release(gobj, "i2");        // its job with the turn
        } else if(flag_is(gobj, "i3_done")) {
            if(++priv->looks < 5) {     // some turns of the loop: the turn would come to i2 again in them
                look_again(gobj, task_id, name);
                return;
            }
            flag_set(gobj, "i2_released");
            release(gobj, "i2");
        }
        return;
    }
    if(strcmp(name, "i3")==0) {
        if(trail_pos(gobj, "i2.build=done") < 0) {
            fail(gobj, "i3", "it has the turn", "after the job of i2 ended");
        }
        release(gobj, "i3");
        return;
    }
    if(strcmp(name, "i4")==0 && priv->looks < 5) {
        priv->looks++;                  // some turns of the loop: i5 would run in them
        look_again(gobj, task_id, name);
        return;
    }
    if(strcmp(name, "i4")==0 || strcmp(name, "i5")==0) {
        release(gobj, name);
        return;
    }
    char flag[NAME_MAX];
    snprintf(flag, sizeof(flag), "%s_held", name);
    flag_set(gobj, flag);
    try_case_i(gobj);
}

PRIVATE void case_i_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strncmp(state, "waiting_", 8)==0) {
        char flag[NAME_MAX];
        snprintf(flag, sizeof(flag), "%s_waits", name);
        flag_set(gobj, flag);
        try_case_i(gobj);
        return;
    }
    if(strcmp(state, "running")==0) {
        if(strcmp(name, "i5")==0 && kw_get_int(gobj, record, "idx_job", -1, 0)==0 &&
                flag_is(gobj, "i5_waits") && !flag_is(gobj, "i5_reopened")) {
            flag_set(gobj, "i5_reopened");
            reopen(gobj, "i5");         // granted, and its EV_WAIT_OVER is still posted
        }
        return;
    }
    if(strcmp(state, "done")!=0) {
        fail(gobj, name, state, "done");
        return;
    }
    if(strcmp(name, "i3")==0) {
        flag_set(gobj, "i3_done");
        look_again(gobj, id_of(gobj, "i2"), "i2");
    } else if(strcmp(name, "i2")==0) {
        if(!flag_is(gobj, "i2_released")) {
            fail(gobj, "i2", "its last job ended by the turn that i3 gave back", "it ends when its worker says");
        }
        priv->looks = 0;
        create_tasks(gobj, "i", json_pack("[o, o, o]",
            plan_task("i4", plan_job("last", "hold", 0, json_true(), FALSE), 0),
            plan_task("i5", plan_job("last", "hold", 0, json_true(), FALSE), 0),
            plan_task("i6", plan_job("long", "hold", 0, 0, FALSE), 0)
        ));
    } else if(strcmp(name, "i5")==0) {
        int i4_end = trail_pos(gobj, "i4.last=done");
        int i5_last = trail_pos(gobj, "i5.last@1");
        if(!(i4_end >= 0 && i4_end < i5_last)) {
            fail(gobj, "after_group order", "i5 runs with i4", "i5 runs after i4 ended");
        }
        if(!flag_is(gobj, "i5_reopened")) {
            fail(gobj, "i5", "it did not reopen", "it reopens with its wait granted");
        }
        check_trail(gobj, "i2", "i2.build@1 i2.build=done i2.tail@2 i2.tail=done");
        check_trail(gobj, "i5", "i5.last@1 i5.last=done");
        end_case(gobj);
    }
}

/***************************************************************************
 *  Case J: after_group with a number
 ***************************************************************************/
PRIVATE void start_case_j(hgobj gobj)
{
    create_tasks(gobj, "j", json_pack("[o, o, o, o, o]",
        plan_task("j1", plan_job("last", "later", 0, json_integer(3), FALSE), 0),
        plan_task("j2", plan_job("last", "later", 0, json_integer(1), FALSE), 0),
        plan_task("j3", plan_job("last", "later", 0, json_integer(2), FALSE), 0),
        plan_task("j4", plan_job("last", "later", 0, json_true(), FALSE), 0),
        plan_task("j5", plan_job("long", "hold", 0, 0, FALSE), 0)
    ));
}

PRIVATE void case_j_held(hgobj gobj, const char *name)
{
    release(gobj, "j5");
}

PRIVATE void case_j_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(state_ended(state) && ++priv->looks == 5) {
        const char *order[] = {
            "j5.long=done", "j2.last@1", "j2.last=done", "j4.last@1", "j4.last=done",
            "j3.last@1", "j3.last=done", "j1.last@1", "j1.last=done", 0
        };
        for(int i=1; order[i]; i++) {
            if(trail_pos(gobj, order[i-1]) < 0 || trail_pos(gobj, order[i-1]) > trail_pos(gobj, order[i])) {
                fail(gobj, "after_group with a number", order[i], order[i-1]);
            }
        }
        end_case(gobj);
    }
}

/***************************************************************************
 *  Case K: needs_group_done
 ***************************************************************************/
PRIVATE void start_case_k(hgobj gobj)
{
    cmd_refused(gobj, "create-tasks", json_pack("{s:s, s:[o]}",
        "task_group", "k",
        "task_list", plan_task("kx", plan_job("last", "later", 0, 0, TRUE), 0)
    ), "needs_group_done without after_group");

    create_tasks(gobj, "k", json_pack("[o, o, o, o, o]",
        plan_task("k1", plan_job("long", "hold", 0, 0, FALSE), 0),
        plan_task("k2", plan_job("last", "later", 0, json_integer(1), TRUE), 0),
        plan_task("k3", plan_job("last", "later", 0, json_integer(2), TRUE), 0),
        plan_task("k4", plan_job("first", "hold", 0, 0, FALSE), plan_job("last", "later", 0, json_true(), TRUE)),
        plan_task("k5", plan_job("last", "later", 0, json_integer(3), FALSE), 0)
    ));
}

PRIVATE void case_k_held(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strcmp(name, "k1")==0 || strcmp(name, "k4")==0) {
        if(++priv->looks == 2) {
            stop_task(gobj, "k1", TRUE, "stopped");
        }
    } else if(strcmp(name, "k10")==0) {
        json_t *records = cmd_ok(gobj, "stop-task", json_pack("{s:s, s:b}", "task_group", "k", "force", 1));
        size_t idx;
        json_t *record;
        json_array_foreach(records, idx, record) {
            check_str(gobj, "a task of the group stopped",
                kw_get_str(gobj, record, "state", "", 0), "stopped"
            );
            check_int(gobj, "the entries of its results",
                (json_int_t)json_array_size(kw_get_list(gobj, record, "results", 0, 0)), 1
            );
        }
        check_int(gobj, "tasks stopped", (json_int_t)json_array_size(records), 2);
        JSON_DECREF(records)
    }
}

/***************************************************************************
 *  The task ended stopped, because `other` of its group ended `state`
 ***************************************************************************/
PRIVATE void check_group_failed(hgobj gobj, json_t *record, const char *name, const char *other, const char *state)
{
    char detail[NAME_MAX];
    snprintf(detail, sizeof(detail), "%s %s", id_of(gobj, other), state);
    check_str(gobj, name, kw_get_str(gobj, record, "state", "", 0), "stopped");
    check_str(gobj, name, kw_get_str(gobj, record, "why", "", 0), "group-failed");
    check_str(gobj, name, kw_get_str(gobj, record, "detail", "", 0), detail);
    char entry[NAME_MAX];
    for(int i=0; i<3; i++) {
        snprintf(entry, sizeof(entry), "%s.last@%d", name, i);
        if(trail_pos(gobj, entry) >= 0) {
            fail(gobj, name, "its job ran", "it does not run");
        }
    }
}

PRIVATE void case_k_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    if(!state_ended(state)) {
        return;
    }
    flag_set(gobj, name);
    if(strcmp(name, "k2")==0 || strcmp(name, "k3")==0) {
        check_group_failed(gobj, record, name, "k1", "stopped");
        if(flag_is(gobj, "k2") && flag_is(gobj, "k3")) {
            if(flag_is(gobj, "k5")) {
                fail(gobj, "k5", "it ran", "it waits for k4");
            }
            release(gobj, "k4");
        }
    } else if(strcmp(name, "k4")==0) {
        check_group_failed(gobj, record, name, "k1", "stopped");
    } else if(strcmp(name, "k5")==0) {
        check_str(gobj, "k5", state, "done");
        if(!flag_is(gobj, "k4")) {
            fail(gobj, "k5", "it ran", "after k4 ended");
        }
        create_tasks(gobj, "k", json_pack("[o, o]",
            plan_task("k6", plan_job("long", "later", 0, 0, FALSE), 0),
            plan_task("k7", plan_job("last", "later", 0, json_true(), TRUE), 0)
        ));
    } else if(strcmp(name, "k7")==0) {
        check_str(gobj, "k7", state, "done");
        create_tasks(gobj, "k", json_pack("[o, o]",
            plan_task("k8", plan_job("broken", "fail", 0, 0, FALSE), 0),
            plan_task("k9", plan_job("last", "later", 0, json_true(), TRUE), 0)
        ));
    } else if(strcmp(name, "k9")==0) {
        check_group_failed(gobj, record, name, "k8", "failed");
        create_tasks(gobj, "k", json_pack("[o, o]",
            plan_task("k10", plan_job("long", "hold", 0, 0, FALSE), 0),
            plan_task("k11", plan_job("last", "later", 0, json_true(), TRUE), 0)
        ));
    } else if(strcmp(name, "k11")==0) {
        check_group_failed(gobj, record, name, "k10", "stopped");
        end_case(gobj);
    }
}

/***************************************************************************
 *  A task of a batch: one step in its group, with the keys of `extra`
 ***************************************************************************/
PRIVATE json_t *batch_task(const char *name, const char *answer, int after_group, json_t *extra)
{
    json_t *job = plan_job("work", answer, 0, json_integer(after_group), FALSE);
    if(extra) {
        json_object_update_new(job, extra);
    }
    return plan_task(name, job, 0);
}

/***************************************************************************
 *  Something changed: look when nothing more changes
 ***************************************************************************/
PRIVATE void settle_batch(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->looks = 0;
    if(!priv->settling) {
        priv->settling = TRUE;
        gobj_post_event(gobj, EV_TEST_SETTLE, 0, gobj);
    }
}

/***************************************************************************
 *  Start a case of batches
 ***************************************************************************/
PRIVATE void start_batch(
    hgobj gobj,
    json_t *task_list,
    const batch_step_t *steps,
    const char *expected_ends
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->steps = steps;
    priv->expected_ends = expected_ends;
    priv->cur_step = 0;
    json_object_clear(priv->ends);
    create_tasks(gobj, "batch", task_list);
    settle_batch(gobj);
}

/***************************************************************************
 *  The names of the tasks that hold their step, as they were made
 ***************************************************************************/
PRIVATE void names_holding(hgobj gobj, char *bf, size_t bfsize)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    bf[0] = 0;
    const char *name;
    json_t *jn_id;
    json_object_foreach(priv->ids, name, jn_id) {
        if(json_object_get(priv->workers, json_string_value(jn_id))) {
            size_t len = strlen(bf);
            snprintf(bf + len, bfsize - len, "%s%s", len? " " : "", name);
        }
    }
}

/***************************************************************************
 *  A task of a batch ended: its state, or the failure that stopped it
 ***************************************************************************/
PRIVATE void batch_seen(hgobj gobj, const char *name, const char *state, json_t *record)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!state_ended(state)) {
        return;
    }
    json_t *how = NULL;
    if(strcmp(kw_get_str(gobj, record, "why", "", 0), "group-failed")==0) {
        const char *detail = kw_get_str(gobj, record, "detail", "", 0);
        const char *other;
        json_t *jn_id;
        json_object_foreach(priv->ids, other, jn_id) {
            const char *id = json_string_value(jn_id);
            if(strncmp(detail, id, strlen(id))==0) {
                how = json_sprintf("%s by %s%s", state, other, detail + strlen(id));
                break;
            }
        }
    }
    json_object_set_new(priv->ends, name, how? how : json_string(state));
    settle_batch(gobj);
}

/***************************************************************************
 *  Nothing changes any more: the tasks that hold are the ones of the step
 ***************************************************************************/
PRIVATE int ac_settle(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    if(++priv->looks < SETTLE_TURNS) {
        gobj_post_event(gobj, EV_TEST_SETTLE, 0, gobj);
        return 0;
    }
    priv->settling = FALSE;

    const batch_step_t *step = &priv->steps[priv->cur_step];
    char holding[NAME_MAX];
    names_holding(gobj, holding, sizeof(holding));
    if(strcmp(holding, step->holding)!=0) {
        char what[NAME_MAX];
        snprintf(what, sizeof(what), "the tasks that run at once, step %d", priv->cur_step);
        fail(gobj, what, holding, step->holding);
        set_yuno_must_die();
        return 0;
    }

    if(!step->op) {
        char ends[1024] = "";
        const char *name;
        json_t *how;
        json_object_foreach(priv->ids, name, how) {
            how = json_object_get(priv->ends, name);
            if(how) {
                size_t len = strlen(ends);
                snprintf(ends + len, sizeof(ends) - len, "%s%s: %s", len? ", " : "", name, json_string_value(how));
            }
        }
        check_str(gobj, "how each task ended", ends, priv->expected_ends);
        if(priv->cur_case == 'L') {
            check_int(gobj, "changes of l8, that does not go next",
                json_integer_value(json_object_get(priv->seqs, id_of(gobj, "l8"))), 7);
        }
        end_case(gobj);
        return 0;
    }

    priv->cur_step++;
    if(step->op == 'r') {
        release(gobj, step->name);
    } else if(step->op == 's') {
        stop_task(gobj, step->name, TRUE, "stopped");
    } else if(step->op == 'w') {
        json_t *records = cmd_ok(gobj, "stop-task", json_pack("{s:s, s:b, s:s}",
            "task_id", id_of(gobj, step->name), "force", 1, "why", "group-failed"
        ));
        JSON_DECREF(records)
    } else {
        gobj_pause(priv->manager);
        json_object_clear(priv->workers);   // the runs went with the pause
        gobj_play(priv->manager);
    }
    settle_batch(gobj);
    return 0;
}

/***************************************************************************
 *  Case L: group_parallel
 ***************************************************************************/
PRIVATE void refused_job(hgobj gobj, json_t *extra, const char *expected)
{
    json_t *job = plan_job("work", "now", 0, 0, FALSE);
    json_object_update_new(job, extra);
    cmd_refused(gobj, "create-tasks", json_pack("{s:s, s:[o]}",
        "task_group", "batch",
        "task_list", plan_task("lx", job, 0)
    ), expected);
}

PRIVATE void start_case_l(hgobj gobj)
{
    refused_job(gobj, json_pack("{s:i}", "group_parallel", 2), "group_parallel without after_group");
    refused_job(gobj, json_pack("{s:i, s:i}", "after_group", 1, "group_parallel", -1), "its group_parallel is not");
    refused_job(gobj, json_pack("{s:i, s:b}", "after_group", 1, "group_parallel", 1), "its group_parallel is not");
    refused_job(gobj, json_pack("{s:i}", "stop_at_failures", 2), "stop_at_failures without after_group");
    refused_job(gobj, json_pack("{s:i, s:s}", "after_group", 1, "stop_at_failures", "2"), "its stop_at_failures is not");
    refused_job(gobj, json_pack("{s:i, s:i, s:b}",
        "after_group", 1, "stop_at_failures", 2, "needs_group_done", 1), "only one of them");
    refused_job(gobj, json_pack("{s:b}", "needs_previous_done", 1), "needs_previous_done without after_group");
    refused_job(gobj, json_pack("{s:i, s:i}",
        "after_group", 1, "needs_previous_done", 0), "its needs_previous_done is not");
    refused_job(gobj, json_pack("{s:i, s:s}",
        "after_group", 1, "needs_previous_done", "1"), "its needs_previous_done is not");
    refused_job(gobj, json_pack("{s:i}", "needs_previous_done", 1), "needs_previous_done without after_group");

    static const batch_step_t steps[] = {
        {"l1",          'r', "l1"},
        {"l2 l3",       'r', "l2"},
        {"l3 l4",       'r', "l4"},
        {"l3 l5",       'r', "l5"},
        {"l3",          'r', "l3"},
        {"l6 l7 l8",    'r', "l6"},
        {"l7 l8",       'r', "l7"},
        {"l8",          'r', "l8"},
        {"",            0,   0}
    };
    start_batch(gobj, json_pack("[o, o, o, o, o, o, o, o]",
        batch_task("l1", "hold", 1, json_pack("{s:i}", "group_parallel", 2)),
        batch_task("l2", "hold", 2, json_pack("{s:i}", "group_parallel", 2)),
        batch_task("l3", "hold", 2, json_pack("{s:i}", "group_parallel", 2)),
        batch_task("l4", "hold", 2, json_pack("{s:i}", "group_parallel", 2)),
        batch_task("l5", "hold", 2, json_pack("{s:i}", "group_parallel", 2)),
        batch_task("l6", "hold", 3, json_pack("{s:i}", "group_parallel", 0)),
        batch_task("l7", "hold", 3, json_pack("{s:i}", "group_parallel", 0)),
        batch_task("l8", "hold", 3, json_pack("{s:i}", "group_parallel", 0))
    ), steps, "l1: done, l2: done, l3: done, l4: done, l5: done, l6: done, l7: done, l8: done");
}

/***************************************************************************
 *  Case M: stop_at_failures
 ***************************************************************************/
PRIVATE json_t *two_and_two(void)
{
    return json_pack("{s:i, s:i}", "group_parallel", 2, "stop_at_failures", 2);
}

PRIVATE void start_case_m(hgobj gobj)
{
    static const batch_step_t steps[] = {
        {"m1 m2",       's', "m1"},
        {"m2 m3",       'r', "m2"},
        {"m3 m4",       'w', "m3"},
        {"m4",          'r', "m4"},
        {"m7",          'r', "m7"},
        {"m8",          'r', "m8"},
        {"",            0,   0}
    };
    start_batch(gobj, json_pack("[o, o, o, o, o, o, o, o]",
        batch_task("m1", "hold", 1, two_and_two()),
        batch_task("m2", "hold", 1, two_and_two()),
        batch_task("m3", "hold", 1, two_and_two()),
        batch_task("m4", "hold", 1, two_and_two()),
        batch_task("m5", "hold", 1, two_and_two()),
        batch_task("m6", "hold", 1, two_and_two()),
        batch_task("m7", "hold", 2, json_pack("{s:i}", "stop_at_failures", 0)),
        batch_task("m8", "hold", 3, json_pack("{s:i}", "stop_at_failures", 3))
    ), steps, "m1: stopped, m2: done, m3: stopped, m4: done,"
        " m5: stopped by m3 stopped, m6: stopped by m3 stopped, m7: done, m8: done");
}

/***************************************************************************
 *  Case N: needs_previous_done, the first batch fails
 ***************************************************************************/
PRIVATE json_t *after_the_first(void)
{
    return json_pack("{s:i, s:i, s:b}", "group_parallel", 0, "stop_at_failures", 3, "needs_previous_done", 1);
}

PRIVATE void start_case_n(hgobj gobj)
{
    static const batch_step_t steps[] = {
        {"n1",          's', "n1"},
        {"n5",          'r', "n5"},
        {"",            0,   0}
    };
    start_batch(gobj, json_pack("[o, o, o, o, o]",
        batch_task("n1", "hold", 1, json_pack("{s:i}", "group_parallel", 2)),
        batch_task("n2", "skip", 1, json_pack("{s:i}", "group_parallel", 2)),
        batch_task("n3", "hold", 2, after_the_first()),
        batch_task("n4", "hold", 2, after_the_first()),
        batch_task("n5", "hold", 3, 0)
    ), steps, "n1: stopped, n2: done, n3: stopped by n1 stopped, n4: stopped by n1 stopped, n5: done");
}

/***************************************************************************
 *  Case O: needs_previous_done, a failure of the same number
 ***************************************************************************/
PRIVATE void start_case_o(hgobj gobj)
{
    static const batch_step_t steps[] = {
        {"o2",          's', "o2"},
        {"o3",          'r', "o3"},
        {"",            0,   0}
    };
    start_batch(gobj, json_pack("[o, o, o]",
        batch_task("o1", "skip", 1, 0),
        batch_task("o2", "hold", 2, json_pack("{s:b}", "needs_previous_done", 1)),
        batch_task("o3", "hold", 2, json_pack("{s:b}", "needs_previous_done", 1))
    ), steps, "o1: done, o2: stopped, o3: done");
}

/***************************************************************************
 *  Case P: needs_previous_done, a failure of a task with no after_group
 ***************************************************************************/
PRIVATE void start_case_p(hgobj gobj)
{
    static const batch_step_t steps[] = {
        {"",            0,   0}
    };
    start_batch(gobj, json_pack("[o, o]",
        plan_task("p1", plan_job("broken", "fail", 0, 0, FALSE), 0),
        batch_task("p2", "hold", 1, json_pack("{s:b}", "needs_previous_done", 1))
    ), steps, "p1: failed, p2: stopped by p1 failed");
}

/***************************************************************************
 *  Cases R and S: needs_previous_done with a number
 ***************************************************************************/
PRIVATE json_t *after_number_one(void)
{
    return json_pack("{s:i, s:i, s:i}", "group_parallel", 0, "stop_at_failures", 3, "needs_previous_done", 1);
}

PRIVATE void start_case_r(hgobj gobj)
{
    static const batch_step_t steps[] = {
        {"r1",          'r', "r1"},
        {"r2",          's', "r2"},
        {"r3",          'r', "r3"},
        {"",            0,   0}
    };
    start_batch(gobj, json_pack("[o, o, o]",
        batch_task("r1", "hold", 1, 0),
        batch_task("r2", "hold", 2, after_number_one()),
        batch_task("r3", "hold", 3, after_number_one())
    ), steps, "r1: done, r2: stopped, r3: done");
}

PRIVATE void start_case_s(hgobj gobj)
{
    static const batch_step_t steps[] = {
        {"s1",          's', "s1"},
        {"",            0,   0}
    };
    start_batch(gobj, json_pack("[o, o, o]",
        batch_task("s1", "hold", 1, 0),
        batch_task("s2", "hold", 2, after_number_one()),
        batch_task("s3", "hold", 3, after_number_one())
    ), steps, "s1: stopped, s2: stopped by s1 stopped, s3: stopped by s1 stopped");
}

/***************************************************************************
 *  Case Q: the resume of a group
 ***************************************************************************/
PRIVATE void start_case_q(hgobj gobj)
{
    static const batch_step_t steps[] = {
        {"q1 q2",       'p', 0},
        {"q1 q2",       's', "q1"},
        {"q2 q3",       'p', 0},
        {"q2 q3",       's', "q2"},
        {"q3",          'p', 0},
        {"q3",          'r', "q3"},
        {"",            0,   0}
    };
    start_batch(gobj, json_pack("[o, o, o, o, o]",
        batch_task("q1", "hold", 1, two_and_two()),
        batch_task("q2", "hold", 1, two_and_two()),
        batch_task("q3", "hold", 1, two_and_two()),
        batch_task("q4", "hold", 1, two_and_two()),
        batch_task("q5", "hold", 1, two_and_two())
    ), steps, "q1: stopped, q2: stopped, q3: done, q4: stopped by q2 stopped, q5: stopped by q2 stopped");
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void start_case(hgobj gobj, char c)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->cur_case = c;
    json_object_clear(priv->flags);
    priv->looks = 0;
    set_timeout(priv->timer, CASE_TIMEOUT_MS);

    switch(c) {
        case 'A':
            start_case_a(gobj);
            break;
        case 'B':
            start_case_b(gobj);
            break;
        case 'C':
            start_case_c(gobj);
            break;
        case 'D':
            start_case_d(gobj);
            break;
        case 'E':
            start_case_e(gobj);
            break;
        case 'F':
            start_case_f(gobj);
            break;
        case 'G':
            start_case_g(gobj);
            break;
        case 'H':
            start_case_h(gobj);
            break;
        case 'I':
            start_case_i(gobj);
            break;
        case 'J':
            start_case_j(gobj);
            break;
        case 'K':
            start_case_k(gobj);
            break;
        case 'L':
            start_case_l(gobj);
            break;
        case 'M':
            start_case_m(gobj);
            break;
        case 'N':
            start_case_n(gobj);
            break;
        case 'O':
            start_case_o(gobj);
            break;
        case 'P':
            start_case_p(gobj);
            break;
        case 'Q':
            start_case_q(gobj);
            break;
        case 'R':
            start_case_r(gobj);
            break;
        case 'S':
            start_case_s(gobj);
            break;
        default:
            fail(gobj, "start_case", "", "A to S");
            break;
    }
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_run(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)
    if(!priv->manager || !gobj_read_bool_attr(priv->manager, "tasks_ready")) {
        fail(gobj, "tasks_ready", "the task manager does not play", "it plays");
        set_yuno_must_die();
        return -1;
    }
    start_case(gobj, 'A');
    return 0;
}

/***************************************************************************
 *  Inside the publication of the manager: posted, and seen in its own turn
 ***************************************************************************/
PRIVATE int ac_task_changed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    return gobj_post_event(gobj, EV_TEST_SEEN, kw, gobj);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_seen(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *record = kw_get_dict(gobj, kw, "task", 0, KW_REQUIRED);
    const char *task_id = kw_get_str(gobj, record, "task_id", "", KW_REQUIRED);
    const char *state = kw_get_str(gobj, record, "state", "", KW_REQUIRED);
    const char *name = json_string_value(json_object_get(priv->names, task_id));
    json_int_t seq = kw_get_int(gobj, record, "seq", 0, KW_REQUIRED);

    if(seq <= json_integer_value(json_object_get(priv->seqs, task_id))) {
        fail(gobj, "seq", task_id, "it grows on each change");
    }
    json_object_set_new(priv->seqs, task_id, json_integer(seq));

    if(state_ended(state)) {
        json_object_del(priv->workers, task_id);
        if(strcmp(priv->in_turn, task_id)==0) {
            priv->in_turn[0] = 0;
        }
    }

    if(!name) {
        fail(gobj, "a record of a task that the test did not make", task_id, "");
        KW_DECREF(kw)
        return -1;
    }

    switch(priv->cur_case) {
        case 'A':
            case_a_seen(gobj, name, state, record);
            break;
        case 'B':
            case_b_seen(gobj, name, state, record);
            break;
        case 'C':
            case_c_seen(gobj, name, state, record);
            break;
        case 'D':
            case_d_seen(gobj, name, state, record);
            break;
        case 'E':
            case_e_seen(gobj, name, state, record);
            break;
        case 'F':
            case_f_seen(gobj, name, state, record);
            break;
        case 'G':
            case_g_seen(gobj, name, state, record);
            break;
        case 'H':
            case_h_seen(gobj, name, state, record);
            break;
        case 'I':
            case_i_seen(gobj, name, state, record);
            break;
        case 'J':
            case_j_seen(gobj, name, state, record);
            break;
        case 'K':
            case_k_seen(gobj, name, state, record);
            break;
        case 'L':
        case 'M':
        case 'N':
        case 'O':
        case 'P':
        case 'Q':
        case 'R':
        case 'S':
            batch_seen(gobj, name, state, record);
            break;
        default:
            break;
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_held(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *task_id = kw_get_str(gobj, kw, "task_id", "", KW_REQUIRED);
    const char *name = kw_get_str(gobj, kw, "name", "", KW_REQUIRED);

    if(json_object_get(priv->workers, task_id)) {
        switch(priv->cur_case) {
            case 'B':
                case_b_held(gobj, name);
                break;
            case 'C':
                case_c_held(gobj, name);
                break;
            case 'D':
                case_d_held(gobj, name);
                break;
            case 'F':
                case_f_held(gobj, name);
                break;
            case 'H':
                case_h_held(gobj, name);
                break;
            case 'I':
                case_i_held(gobj, task_id, name);
                break;
            case 'J':
                case_j_held(gobj, name);
                break;
            case 'K':
                case_k_held(gobj, name);
                break;
            case 'L':
            case 'M':
            case 'N':
            case 'O':
            case 'P':
            case 'Q':
            case 'R':
            case 'S':
                settle_batch(gobj);
                break;
            default:
                break;
        }
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  Case H: the manager pauses, its store gets two records, it plays again
 ***************************************************************************/
PRIVATE int ac_restart(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    json_t *answered = cmd_ok(gobj, "answer-task", json_pack("{s:s, s:s}",
        "task_id", id_of(gobj, "h4"), "answer", "yes"
    ));
    JSON_DECREF(answered)   // its EV_WAIT_OVER is posted: it comes after the pause, for a run that is gone

    gobj_pause(priv->manager);
    if(gobj_read_bool_attr(priv->manager, "tasks_ready")) {
        fail(gobj, "tasks_ready", "true", "false while the manager is paused");
    }
    cmd_refused(gobj, "create-task", json_pack("{s:s, s:{s:s}}",
        "task_kind", "steps", "task_params", "name", "x"
    ), "it is not playing");
    json_t *status = cmd_ok(gobj, "task-status", json_pack("{s:s}", "task_id", id_of(gobj, "h2")));
    check_str(gobj, "h2 while paused", kw_get_str(gobj, status, "state", "", 0), "running");
    JSON_DECREF(status)

    json_object_clear(priv->workers);   // the runs went with the pause
    priv->in_turn[0] = 0;
    add_records_to_store(gobj);
    flag_set(gobj, "restarted");

    gobj_play(priv->manager);
    if(!gobj_read_bool_attr(priv->manager, "tasks_ready")) {
        fail(gobj, "tasks_ready", "false", "true when the manager plays again");
    }
    cmd_refused(gobj, "task-status", json_pack("{s:s}", "task_id", OLD_TASK_ID), "task not found");
    check_store_keys(gobj);
    return 0;
}

/***************************************************************************
 *  The end, with no task live: keep_history_days 0 is no limit, and a task that
 *  ended long ago stays. Up to 7.48.1 every task that ended was deleted.
 ***************************************************************************/
PRIVATE int ac_no_limit(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw)

    json_int_t old = (json_int_t)time_in_seconds() - OLD_DAYS * 86400;
    gobj_pause(priv->manager);
    add_record_to_store(gobj, store_record(OLD_TASK_ID, "steps", "hold", "done", old, old));
    gobj_write_integer_attr(priv->manager, "keep_history_days", 0);
    gobj_play(priv->manager);

    json_t *record = cmd_ok(gobj, "task-status", json_pack("{s:s}", "task_id", OLD_TASK_ID));
    if(record) {
        check_str(gobj, "the old task, with no limit", kw_get_str(gobj, record, "state", "", 0), "done");
    }
    JSON_DECREF(record)
    set_yuno_must_die();
    return 0;
}

/***************************************************************************
 *  A case that does not end
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    fail(gobj, "the case did not end", "", "");
    set_yuno_must_die();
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
    {"build_jobs",      build_jobs,     0},
    {"build_plan",      build_plan,     0},
    {"stop_build",      stop_build,     0},
    {"run_step",        run_step,       0},
    {"step_result",     step_result,    0},
    {"answer_result",   answer_result,  0},
    {0, 0, 0}
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST_TASKS);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_TEST_RUN);
GOBJ_DEFINE_EVENT(EV_TEST_SEEN);
GOBJ_DEFINE_EVENT(EV_TEST_HELD);
GOBJ_DEFINE_EVENT(EV_TEST_RESTART);
GOBJ_DEFINE_EVENT(EV_TEST_NO_LIMIT);
GOBJ_DEFINE_EVENT(EV_TEST_SETTLE);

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
        {EV_TASK_CHANGED,           ac_task_changed,        0},
        {EV_TEST_SEEN,              ac_seen,                0},
        {EV_TEST_HELD,              ac_held,                0},
        {EV_TEST_RESTART,           ac_restart,             0},
        {EV_TEST_NO_LIMIT,          ac_no_limit,            0},
        {EV_TEST_SETTLE,            ac_settle,              0},
        {EV_TIMEOUT,                ac_timeout,             0},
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
        {EV_TASK_CHANGED,           0},
        {EV_TEST_SEEN,              0},
        {EV_TEST_HELD,              0},
        {EV_TEST_RESTART,           0},
        {EV_TEST_NO_LIMIT,          0},
        {EV_TEST_SETTLE,            0},
        {EV_TIMEOUT,                0},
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
PUBLIC int register_c_test_tasks(void)
{
    return create_gclass(C_TEST_TASKS);
}
