# Task & Timer GClasses

Async task execution, the long tasks of a yuno, timers, and counters.

**Source:** `kernel/c/root-linux/src/c_task.c`, `c_task_manager.c`, `c_timer.c`,
`c_timer0.c`, `c_counter.c`

---

(gclass-c-task)=
## C_TASK

Task execution engine — runs a list of jobs, one after the other, each one
an action and the result it waits for, with a timeout per job.

The JavaScript twin is `C_TASK` of gobj-js (7.34.0+), with the same
attributes, states, events, trace levels and end: see
[C_TASK in gobj-js](../js/builtin_gclasses.md#js_register_c_task).

| Property | Value |
|----------|-------|
| **States** | `ST_IDLE` (working), `ST_WAIT_STOPPED` (its end waits for the next turn of the loop) |
| **Input events** | from `gobj_results`: `EV_ON_OPEN`, `EV_ON_MESSAGE`, `EV_ON_CLOSE`, `EV_STOPPED`. Also `EV_TIMEOUT` (its own `C_TIMER`, or sent from outside), and `EV_FINISH_TASK` (private, posted to itself. In `ST_IDLE`, only the one of a run before a restart arrives, and it is dropped.) |
| **Output events** | `EV_END_TASK` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `jobs` | `json` | The jobs: a list of `{"exec_action", "exec_result", "exec_timeout"}`. The first two are names of local methods of `gobj_jobs`. `exec_timeout` is in milliseconds, and 0 is no time limit. Any other key of a job is the job's own data. |
| `input_data` | `json` | Data for the jobs, as they want. |
| `output_data` | `json` | Data the jobs leave, as they want. A timeout adds `"comment": "Task failed by timeout"`. |
| `gobj_jobs` | `json` | The gobj that defines the jobs: a json integer with its `hgobj`, or the name of a service. |
| `gobj_results` | `json` | The gobj that runs them and answers (an http client, a database client): an `hgobj` or a service name. It is the task's bottom gobj, and the task subscribes to everything it publishes. |
| `timeout` | `integer` | Default `exec_timeout`, in milliseconds (`10000`). |
| `idx_job` | `integer` | The job that runs, from 0 (7.34.15+). The methods of a job read it to find their job and the job's own keys. Read only. |

### How it runs

At its start the task runs the first action if `gobj_results` is connected,
or waits for its `EV_ON_OPEN`. The task reads the attr `connected` down the
chain of bottoms (the task is a top of `gobj_results`). If no gobj of that
chain has the attr, `gobj_results` is always there: a worker of the same
process has no connection to wait for (7.34.15+). Up to 7.34.14 such a chain
logged *"GClass Attribute NOT FOUND"* at the start, and the first job never
ran. An action returns `0` to wait for
the result (`CONTINUE_TASK()`, and the job's timeout is armed) or `-1` to stop
(`STOP_TASK()`). The result arrives as `EV_ON_MESSAGE` of `gobj_results`,
and goes to the job's result method: `-1` stops, anything else goes on to the
next job.

A job with `"exec_timeout": 0` has no time limit. It waits for its result
as long as it takes, for example a job that waits for a person to answer.
Without the key, the job takes the attr `timeout`.

A job finds its own data with `idx_job`. Put the data in the job, next to
its methods, and read it in the method (7.34.15+):

```C
PRIVATE json_t *action_send_step(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    // src is the task
    json_t *jn_job = json_array_get(
        gobj_read_json_attr(src, "jobs"),
        (size_t)gobj_read_integer_attr(src, "idx_job")
    );
    const char *step = kw_get_str(gobj, jn_job, "step", "", KW_REQUIRED);
    // ... ask gobj_results to do the step
    KW_DECREF(kw)
    CONTINUE_TASK()
}
```

```C
json_t *kw_task = json_pack("{s:I, s:I, s:[{s:s, s:s, s:s, s:i}, {s:s, s:s, s:s, s:i}]}",
    "gobj_jobs",    (json_int_t)(uintptr_t)gobj,
    "gobj_results", (json_int_t)(uintptr_t)priv->gobj_worker,
    "jobs",
        "exec_action", "action_send_step", "exec_result", "result_step",
        "step", "build", "exec_timeout", 600000,
        "exec_action", "action_send_step", "exec_result", "result_step",
        "step", "confirm", "exec_timeout", 0     // waits for a person
);
```

The job runs AGAIN each time `gobj_results` says `EV_ON_OPEN` (a connection
that was cut and opens again: a database client that reconnects, an HTTP
client after a close). The job's action decides whether to send its request
again. The time of the job does not start again: `exec_timeout` is armed once
per job, when it runs first, so a connection that breaks more often than
`exec_timeout` cannot keep a task alive. Up to 7.30.14 each run armed it
again. With `"exec_timeout": 20000`, a job that ran at 0 s and again at 15 s
and 30 s (the connection was cut twice) ends by timeout at 20 s.

The end is `EV_END_TASK`:

| `result` | When |
|---|---|
| `0` | The last job answered. |
| `-1` | An action or a result returned `-1`. |
| `-2` | A job timed out (`output_data` says *"Task failed by timeout"*). |

The kw is `{result, last_job, input_data, output_data}`. It is published on
the turn of the loop after the end is decided (see below). The task is
stopped BEFORE `EV_END_TASK` is published, and a volatile task destroys itself
on the turn after. The publication is the last thing the end does with the
task, so what a subscriber does with it in `EV_END_TASK` stands: it can start
the task again for a new run (a volatile one is then not destroyed). Up to
7.30.14 the task was stopped after the publication, which stopped that new
run too.

```C
PRIVATE int ac_end_task(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->requests_waiting > 0) {    // a task that is not volatile: its next run
        gobj_start(src);
    }
    KW_DECREF(kw)
    return 0;
}
```

```C
json_t *kw_task = json_pack("{s:I, s:I, s:[{s:s, s:s, s:i}]}",
    "gobj_jobs",    (json_int_t)(uintptr_t)gobj,            // its local methods run the jobs
    "gobj_results", (json_int_t)(uintptr_t)priv->gobj_http, // the client that answers
    "jobs",
        "exec_action",  "action_get_token",
        "exec_result",  "result_get_token",
        "exec_timeout", 5000
);
hgobj task = gobj_create("auth", C_TASK, kw_task, gobj);
gobj_subscribe_event(task, EV_END_TASK, 0, gobj);
gobj_set_volatil(task, TRUE);   // destroys itself after EV_END_TASK
gobj_start(task);
```

### The end runs in the next turn

The end of a task is never run where it is decided. A timeout is decided
inside the publication of the task's own `C_TIMER`, and a result can arrive
inside the job's action (a local service that answers in the call), with that
action still running on the task further up the stack: ending a volatile task
there frees the timer, or the task, under code that goes on with it. So every
end posts `EV_FINISH_TASK` to the task
([`gobj_post_event()`](../gobj/events_state.md#gobj_post_event)), and
`EV_END_TASK` is published from that action, on the next turn of the loop. A
timeout sent from outside (`C_AUTH_BFF`'s watchdog sends `EV_TIMEOUT` to a task
stuck connecting) takes the same path.

In between, the task is in `ST_WAIT_STOPPED`, and what `gobj_results` says
belongs to a job that is over: a late answer is not processed, and the end is
published once. A job's action whose result came inside it leaves the task as
that result left it (it arms no timeout, and does not end the task again).

The owner can act in that turn too, and it wins (7.27.0):

- A task its owner STOPS publishes no `EV_END_TASK` (the owner left it), and
  a volatile one is destroyed all the same. A stopped task is destroyed by
  nobody else: an owner that stops a task it no longer wants destroys it
  (`C_AUTH_BFF` does when the browser goes away).
- A task its owner starts AGAIN drops the end of the run before (each end
  names its run, and `mt_start` begins a new one), so `EV_FINISH_TASK` is
  declared in `ST_IDLE` too, where only such an end can arrive.

An owner that keeps the task in a pointer compares `src` of `EV_END_TASK` with
it, and ignores (and logs) the end of a task it no longer has in flight:

```C
PRIVATE int ac_end_task(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!src || src != priv->gobj_task) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "EV_END_TASK of a task not in flight, ignored",
            NULL
        );
        KW_DECREF(kw)
        return 0;
    }
    priv->gobj_task = NULL;     // the volatile task destroys itself at its end
    ...
}
```

Up to 7.26.9 the task ended at once: the timer, or the task, was freed under
code still running on it, and `C_TIMER`, `execute_action()` and the kernel
read it afterwards (the kernel now says it with an ERROR, see
[`gobj_destroy()`](../gobj/creation.md#gobj_destroy)). `tests/c/c_task`.

### Trace levels

| Level | What it prints |
|---|---|
| `messages` | One line for each job that runs, for each result, and for the end of the task. |
| `messages2` | The same, with the `input_data` and the `output_data` of the task. |

`output_data` can hold a credential. `messages2`, and the traces of a task that
ends with an error, show `********` for each key with the name of a secret
([`json_mask_secrets()`](#json_mask_secrets)). Up to 7.44.5 they showed the
value. So give such a key a name that says it:

```c
json_object_set_new(output_data, "_password", json_string(password));       // masked
json_object_set_new(output_data, "_secret_code", json_string(code));        // masked
json_object_set_new(output_data, "_code", json_string(code));               // printed
```

---

(gclass-c-task-manager)=
## C_TASK_MANAGER

The service of the long tasks of a yuno (7.34.15+). Each task is a `C_TASK`
with a record. Clients see the record, follow each change of it, and command
the task. A task lives in the yuno, so it goes on when the page that started
it closes.

The manager writes each change of a record to a timeranger2 store. When the
yuno starts again, the manager resumes the tasks that were alive (see
[The store and the resume](#c-task-manager-store)). The design is
`kernel/c/root-linux/DESIGN-task-manager.md`.

| Property | Value |
|----------|-------|
| **States** | `ST_IDLE` |
| **Input events** | `EV_END_TASK` of its tasks. `EV_WAIT_OVER` and `EV_DESTROY_TASK` (private, posted to itself). |
| **Output events** | `EV_TASK_CHANGED` (public, its subscribers are optional) |
| **Commands** | `create-task`, `create-tasks`, `list-tasks`, `task-status`, `stop-task`, `answer-task`, `add-task-kind`, `list-task-kinds` |

Start one task, and read its record with the `task_id` of the answer:

```bash
ycommand -c 'command-yuno id=<id> service=tasks command=create-task task_kind=update-node task_params={"node":"n1"}'
ycommand -c 'command-yuno id=<id> service=tasks command=task-status task_id=20261211T201530-0003'
```

The two answer [the record](#c-task-manager-record) of the task.

Start a group of tasks, follow it, answer a question, and stop the group:

```bash
ycommand -c 'command-yuno id=<id> service=tasks command=create-tasks task_group=update-all task_list=[{"task_kind":"update-node","task_params":{"node":"n1"}},{"task_kind":"update-node","task_params":{"node":"n2"}}]'
ycommand -c 'command-yuno id=<id> service=tasks command=list-tasks task_group=update-all'
ycommand -c 'command-yuno id=<id> service=tasks command=answer-task task_id=<task_id> answer=yes'
ycommand -c 'command-yuno id=<id> service=tasks command=stop-task task_group=update-all'
```

`list-tasks` takes more filters, and `stop-task` takes the cause of the stop:

| Parameter | Command | What it does |
|---|---|---|
| `task_kind` | `list-tasks` | Only the tasks of this kind: `task_kind=update-node` |
| `task_state` | `list-tasks` | Only the tasks in this `state`: `task_state=waiting_answer` |
| `ended_days` | `list-tasks` | The tasks that ended in these last days: `ended_days=30`. With `0`, none of the ones that ended |
| `why` | `stop-task` | A short key, in the `why` of the record: `why=wrong-version`. Without it, `stop-task` |

When `tasks_ready` is false, `create-task`, `create-tasks`, `stop-task` and `answer-task` answer `-1` *"the task manager does
not take tasks: it is not playing, or its store did not open"*. The other commands answer with what is in memory.

### Task kinds: the part of a project

A task kind is a recipe of the project. It names a service of the project
(`gobj_jobs`), the local method of that service that makes the list of jobs
(`build_jobs`), and the gclass of the worker that does the jobs
(`worker_gclass`). `unique_by` is optional: a list of keys of `task_params`.
The manager refuses a second live task of the kind with the same values.

Declare the kinds in the configuration of the manager. The command
`add-task-kind` adds one while the yuno runs.

```C
PRIVATE char fixed_config[]= "\
{                                                                   \n\
    'services': [                                                   \n\
        {                                                           \n\
            'name': 'tasks',                                        \n\
            'gclass': 'C_TASK_MANAGER',                             \n\
            'as_service': true,                                     \n\
            'autostart': true,                                      \n\
            'autoplay': true,                                       \n\
            'kw': {                                                 \n\
                'tranger_path': '/yuneta/store/tasks',              \n\
                'kinds': {                                          \n\
                    'update-node': {                                \n\
                        'gobj_jobs': 'deploy',                      \n\
                        'build_jobs': 'build_update_node',          \n\
                        'worker_gclass': 'C_NODE_STEP',             \n\
                        'unique_by': ['node']                       \n\
                    }                                               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";
```

`as_service` makes a gobj a service, which others find by its name. An entry of `services` is always one, so it can go
without that key. A manager that is a child in a tree needs it.

Add a kind while the yuno runs, and read the kinds that there are:

```bash
ycommand -c 'command-yuno id=<id> service=tasks command=add-task-kind task_kind=update-node gobj_jobs=deploy build_jobs=build_update_node worker_gclass=C_NODE_STEP unique_by=["node"]'
ycommand -c 'command-yuno id=<id> service=tasks command=list-task-kinds'
```

CAUTION: a kind of `add-task-kind` is only in memory. After a restart of the yuno it is not there, and its live tasks
end `failed`, with `why` `unknown-kind`. Write in the configuration each kind that must continue.

The two commands answer all the kinds:

```json
{"update-node": {"gobj_jobs": "deploy", "build_jobs": "build_update_node", "worker_gclass": "C_NODE_STEP", "unique_by": ["node"]}}
```

`build_jobs` gets `{task_kind, task_params, task_group}` and returns the list
of jobs. The caller owns the list. The list is fixed when the task is made.
So `build_jobs` returns every step that the kind can need, and the worker
answers at once with `skipped` for a step that is done already.

```C
PRIVATE json_t *build_update_node(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    json_t *jobs = json_pack("[{s:s, s:s, s:s, s:i, s:s}, {s:{s:s, s:[s,s]}}, {s:s, s:s, s:s, s:b}]",
        "action", "launch_step", "result", "step_result", "step", "build",
            "exec_timeout", 3600000, "turn", "builder",
        "question", "text", "confirm install", "options", "yes", "no",
        "action", "launch_step", "result", "step_result", "step", "restart-agent",
            "after_group", 1
    );
    KW_DECREF(kw)
    return jobs;    // owned by the caller
}
```

A job has these keys:

| Key | What it is |
|-----|------------|
| `action` | The local method of `gobj_jobs` that starts the job. |
| `result` | The local method that reads the result. It returns `CONTINUE_TASK()` or `STOP_TASK()`. Optional: without it, a result below 0 of the worker stops the task. |
| `exec_timeout` | The time of the job in milliseconds. 0 is no limit. Without it, the default of `C_TASK` (10 seconds). |
| `turn` | The name of a shared resource. Only one job of the yuno holds a turn at a time. |
| `after_group` | The job runs when the other tasks of its group ended. `true`, or a number that is not 0: of the tasks that wait so, the lowest number runs first. `true` is 1. |
| `group_parallel` | Only with `after_group`. How many tasks with the same number run at once. Without it, 1. With 0, all of them. |
| `needs_group_done` | Only with `after_group`. If a task of the group ended `failed`, `timeout` or `stopped`, the job does not run and its task ends `stopped`. |
| `stop_at_failures` | Only with `after_group`, in place of `needs_group_done`. The number of failures of the group that stops the task: `2` stops it at the second one. Without it, or with 0, no number of failures stops it. |
| `needs_previous_done` | Only with `after_group`. `true`: if a task with a lower number, or with no `after_group`, did not end `done`, the job does not run and its task ends `stopped`. A number that is not 0, in place of `true`, is the highest number that counts: `1` looks only at the tasks with a number up to 1. |
| `question` | A dict: the job asks a person. It has no `action`, and no time limit. |
| other keys | The job's own data. |

The methods of a kind get the `C_TASK` as `src`, and a `kw` that they own:
`{task_id, task_kind, task_group, task_params, idx_job, job}`. `idx_job` is
the index of the job in the record, and `job` is a copy of the job. A result
method also gets what the worker published: `{result, skipped, why, detail,
data}`. The worker is the bottom gobj of the `C_TASK`:

```C
PRIVATE json_t *launch_step(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    const char *step = kw_get_str(gobj, kw, "job`step", "", KW_REQUIRED);
    hgobj worker = gobj_bottom_gobj(src);   // src is the C_TASK
    gobj_send_event(worker, EV_RUN_STEP, json_pack("{s:s}", "step", step), gobj);
    KW_DECREF(kw)
    CONTINUE_TASK()
}
```

### The worker

The manager makes one worker for each task. The worker gclass has this
contract:

1. The manager creates it as a plain child of the manager, with no
   subscriber. So the gclass uses the SERVICE subscription model: it
   subscribes nobody, and the `C_TASK` subscribes to it at its start.
2. The manager writes `task_id`, `task_kind`, `task_group` and `task_params`
   in the attrs with those names that the gclass declares.
3. It publishes `EV_ON_MESSAGE {result, skipped, why, detail, data}` when a
   job ends. `skipped` is true for a step that was done already. `why` is a
   short key, and `detail` is free text.
4. If it depends on a link that can break, it has the attr `connected` and
   publishes `EV_ON_OPEN` and `EV_ON_CLOSE`.
5. It can subscribe to `EV_TASK_CHANGED` of the manager. In that callback it
   posts an event to itself and acts there, because the publication of the
   manager is still running.

(c-task-manager-record)=
### The record

The record is the only state of a task. Each change of it publishes
`EV_TASK_CHANGED {task: <a copy of the record>}`.

A subscriber of `EV_TASK_CHANGED` does not pause, stop or destroy the manager
in that event, because the manager still works with its tasks. It posts an
event to itself and acts there:

```C
PRIVATE int ac_task_changed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(strcmp(kw_get_str(gobj, kw, "task`state", "", KW_REQUIRED), "failed")==0) {
        gobj_post_event(gobj, EV_STOP_TASK_MANAGER, json_object(), gobj);
    }
    KW_DECREF(kw)
    return 0;
}
```

| Field | What it is |
|-------|------------|
| `task_id` | Made by the manager, ordered by time: `20261211T201530-0003`. |
| `task_kind`, `task_group`, `task_params` | What made the task. |
| `group_id` | The `task_id` of the first task that was made together with this one. It tells two groups with the same name from each other. |
| `jobs` | The jobs of the kind, with the waits of the manager put before them: `{"manager": true, "wait": "group", "order": 1, "parallel": 1, "needs_done": false, "stop_at_failures": 0, "needs_previous_done": false}` before a job with `after_group`, and `{"manager": true, "wait": "turn", "turn": "builder"}` before a job with a `turn`. |
| `idx_job` | The job that runs, from 0. |
| `state` | `running`, `waiting_turn`, `waiting_group`, `waiting_answer`, `stopping`, `done`, `failed`, `timeout` or `stopped`. |
| `why`, `detail` | A short key and a free text: why the task ended, or what it waits for. |
| `stopped_by_group` | `true` when the failures of its group stopped the task (`needs_group_done`, `stop_at_failures` or `needs_previous_done`). Only the manager writes it. |
| `results` | One entry for each job that ran: `{idx_job, result, why, detail, data, started_at, ended_at}`. `result` is `done`, `skipped`, `failed`, `timeout` or `stopped`. |
| `question`, `answers` | The question that waits, or `null`. The answers: `{idx_job, answer, answered_by, answered_at}`. |
| `turns_held` | The turns that the task holds now. |
| `input_data`, `output_data` | The data of the jobs, as in `C_TASK`. |
| `created_by`, `created_at`, `started_at`, `ended_at`, `tm` | Who made the task, and when. The times are seconds since the epoch. `tm` is the time of the change. |
| `seq` | A number that grows on each change. A client keeps the record with the higher `seq`. |

```json
{
    "task_id": "20261211T201530-0003",
    "task_kind": "update-node",
    "task_group": "update-all",
    "task_params": {"node": "n1"},
    "idx_job": 2,
    "state": "waiting_answer",
    "why": "question",
    "detail": "",
    "stopped_by_group": false,
    "results": [
        {"idx_job": 0, "result": "done", "why": "", "detail": "", "data": null, "started_at": 1797016530, "ended_at": 1797016530},
        {"idx_job": 1, "result": "skipped", "why": "built-already", "detail": "", "data": {}, "started_at": 1797016530, "ended_at": 1797016531}
    ],
    "question": {"text": "confirm install", "options": ["yes", "no"]},
    "turns_held": [],
    "seq": 9
}
```

### Turns, groups and questions

A job with a `turn` waits until no other job of the yuno holds that turn. The
tasks that wait for it get it in order of arrival. While a task waits,
`state` is `waiting_turn` and `detail` names the turn and its holder
(`builder: 20261211T201530-0001`). The turn goes back when the job ends, or
when the task ends.

A job with `after_group` waits until every other live task of its group ended,
or waits in an `after_group` job too. Of the tasks that wait so, the one with
the lowest number in `after_group` runs, and the others wait until it ends. Two
tasks with the same number run in order of arrival, one at a time, or as many at
once as `group_parallel` says. While a task waits, `state` is
`waiting_group` and `why` is `group`. The `detail` of the task that goes next
names the task that it waits for and its state (`20261211T201530-0004
waiting_answer`). The `detail` of the others is empty. Make a group with
`create-tasks`: it makes every record before it starts any task.
`create-task` refuses a group that has live tasks.

Put `needs_group_done` on a job that must not run after a failure in its group.
When a task of the group ends `failed`, `timeout` or `stopped`, the tasks that
wait in such a job stop at once. A task that is not there yet stops when it
arrives. The task ends `stopped`, its `why` is `group-failed`, and its `detail`
names the task that failed and its state (`20261211T201530-0004 timeout`). A
task that a person stopped with `stop-task` counts as a failure. Only the tasks
that `create-tasks` made together count. An old failure in a group with the
same name does not.

This example updates the nodes of a group in order. The nodes of test have no
`after_group`, so they go first. The nodes of production go next, one at a
time. The last node goes after all of them. If one node fails, the nodes that
wait are not updated:

```C
/*  a node of test  */
json_pack("{s:s, s:s, s:s}",
    "action", "launch_step", "result", "step_result", "step", "install");

/*  a node of production  */
json_pack("{s:s, s:s, s:s, s:i, s:b}",
    "action", "launch_step", "result", "step_result", "step", "install",
    "after_group", 1, "needs_group_done", 1);

/*  the node that goes last  */
json_pack("{s:s, s:s, s:s, s:i, s:b}",
    "action", "launch_step", "result", "step_result", "step", "install",
    "after_group", 2, "needs_group_done", 1);
```

Update many nodes in batches with three keys. Two nodes go first, as a proof. If
one of them fails, no other node is updated. Then the rest go, ten at once, and
the third failure stops the nodes that wait:

```C
/*  one of the two nodes that go first  */
json_pack("{s:s, s:s, s:s, s:i, s:i}",
    "action", "launch_step", "result", "step_result", "step", "install",
    "after_group", 1, "group_parallel", 2);

/*  one of the rest  */
json_pack("{s:s, s:s, s:s, s:i, s:i, s:i, s:b}",
    "action", "launch_step", "result", "step_result", "step", "install",
    "after_group", 2, "group_parallel", 10,
    "stop_at_failures", 3, "needs_previous_done", 1);
```

These rules apply to the batches:

- Each task has its own keys, and the keys that count are those of the task that
  wants to start. Give the same keys to all the tasks with one number.
- A task takes a place from its start until it ends, also while it waits for a
  turn or for an answer.
- A task with a higher number does not start until all the tasks with a lower
  number ended.
- A stop does not touch the tasks that run. Only the tasks that wait end
  `stopped`, with `why` `group-failed` and `stopped_by_group` `true`, and they
  do not count as failures.
- `stop_at_failures` counts the failures of the whole group, of every number.
- With `true`, `needs_previous_done` looks at every lower number. With three or
  more numbers, give it the number of the proof. For example, a last task with
  `"after_group", 3, "needs_previous_done", 1` does not run if the proof failed,
  and one failure of the number 2 does not stop it.
- A task with a job that ended `skipped` is `done`, so it is not a failure.
- After a restart of the yuno, the tasks that ran go on, and the failures of
  before the restart count.

`create-task` and `create-tasks` refuse a value that is not correct: a
`group_parallel` or a `stop_at_failures` that is not an integer, 0 or more, a
`needs_previous_done` that is not a boolean or a number that is not 0, one of the three without
`after_group`, and `stop_at_failures` together with `needs_group_done`.

Put `after_group` on one job of the task only. A second one sends the task to
wait for its group again.

A job with a `question` writes the question to the record, with `state`
`waiting_answer`, and waits with no limit. A person answers with
`answer-task`. If the question has `options`, the answer must be one of them.
The manager keeps every key of the question as it is, so `text` can be an
i18n key. The result method of the job reads the answer in `data`:

```C
PRIVATE json_t *confirm_result(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    BOOL yes = strcmp(kw_get_str(gobj, kw, "data`answer", "", KW_REQUIRED), "yes")==0;
    KW_DECREF(kw)
    if(!yes) {
        STOP_TASK()
    }
    CONTINUE_TASK()
}
```

### Stop

`stop-task` takes a `task_id`, or a `task_group` for every live task of the
group. By default the stop is soft: the job that runs ends normally, no next
job starts, and the task is `stopped`. If that job was the last one and it
ended well, the task is `done`. A task that waits for a turn, its group or an
answer stops at once, because nothing runs. With `force=1` the manager stops
the task now. The work that the job started outside the yuno can still run,
so the soft stop is the default.

(c-task-manager-store)=
### The store and the resume

The manager appends the whole record to the topic `tasks` of its store on each
change. The key is `task_id` and the time key is `tm`. So the last record of a
key is the state of the task, and all its records are its history. Read the
history of one task with `tr2list`:

```bash
tr2list /yuneta/store/tasks/tasks --key=20261211T201530-0003 -l3
```

The store is the directory in `tranger_path`. When `tranger_path` is empty,
the manager makes it under the store of the yuno:
`/yuneta/store/<role>/<realm owner>/<realm id>/<name of the manager>`. The
manager opens the store when it plays, as a `C_TRANGER` service with the name
`tranger_<name of the manager>`, and closes it when it pauses.

When the manager plays, it reads the last record of each key and resumes
every live task:

1. A task whose kind is not registered ends `failed`, with `why`
   `unknown-kind`, and an ERROR in the log.
2. A task that was `stopping` ends `stopped`. Its job does not run again.
3. Each turn goes first to the task that held it (`turns_held`).
4. The tasks that ran start before the tasks that waited. So they are first
   in the queues of the turns and the groups.
5. A task starts again at its job. When that job has a `turn`, the task
   starts at the wait for the turn just before it, so the job never runs
   without its turn.
6. A question that got its answer just before the stop is not asked again.
   A question with no answer is asked again.
7. The `C_TASK` gets back the `input_data` and the `output_data` of the
   record. The record takes them from the `C_TASK` on each change.

So the action of a job must be safe to run twice. For example, a job that
builds a package asks first whether the build is done already:

```C
PRIVATE json_t *launch_build(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    hgobj worker = gobj_bottom_gobj(src);   // src is the C_TASK
    // The worker asks the node for the state of the build. Done: it answers
    // skipped. Running: it follows it. Not there, or dead: it starts it.
    gobj_send_event(worker, EV_ENSURE_BUILD, json_object(), gobj);
    KW_DECREF(kw)
    CONTINUE_TASK()
}
```

The tasks that ended more than `keep_history_days` ago are forgotten when the
manager plays, and when it makes a task: their keys are deleted from the
store.

CAUTION: do not set `keep_history_days` to 0 to keep all the tasks. Here, 0 does not say "no limit", as it does in
`exec_timeout` and in `group_parallel`. With 0, or with a number below 0, the manager deletes **every** task that
ended, the next time that it plays or makes a task. To keep the tasks for a long time, write a large number of days,
for example 100 years:

```json
"kw": {
    "keep_history_days": 36500
}
```

A store that does not open is an ERROR at `on_critical_error`. With the
default, 2, the yuno exits. With 0 the manager plays but takes no task, and
`tasks_ready` stays false until it plays again with its store open. Set 0 in
a yuno whose role is not its tasks. The same happens when the store is encrypted and its keys do not
read all of it: *"The store of the tasks is encrypted, and its keys do not read all of it (keys_file): the
manager takes no task"*.

To encrypt the tasks (7.46.0+), make the keys with the agent (`create-store-key name=tasks`) and give their path to the
manager:

```json
"kw": {
    "keys_file": "/yuneta/agent/keys/tasks.keys"
}
```

After a rotation, send `reload-keys` to its tranger, the service `tranger_<name of the manager>`. The `task_id` of each task stays in
clear.

### Follow the tasks

A client subscribes to `EV_TASK_CHANGED`, then sends `list-tasks`. A
`__filter__` on the record takes only some tasks. The answer between yunos goes
back by the name of a service, so a page subscribes from a service gobj of its
own.

```C
gobj_subscribe_event(
    gobj_find_service("tasks", TRUE),
    EV_TASK_CHANGED,
    json_pack("{s:{s:{s:s}}}", "__filter__", "task", "task_group", "update-all"),
    gobj
);
```

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `kinds` | `dict` | The task kinds: `{task_kind: {gobj_jobs, build_jobs, worker_gclass, unique_by}}`. |
| `tranger_path` | `string` | The store of the tasks. Empty: a directory under the store of the yuno. |
| `on_critical_error` | `integer` | What a store that does not open does: `2` (the default) exits the yuno, `0` goes on and takes no task. |
| `keys_file` | `string` | Encryption at rest of the tasks: the [`keys_file`](#c-tranger-keys-file) of their store (7.46.0+). Empty, the default: a plain store. |
| `keep_history_days` | `integer` | The tasks that ended more days ago are forgotten, and their keys deleted from the store (`90`). `0`, or a number below 0, deletes all the tasks that ended. |
| `list_ended_days` | `integer` | `list-tasks` shows the tasks that ended in the last days (`7`). Its parameter `ended_days` changes it for one call. With `0` the list has no task that ended. |
| `tasks_ready` | `boolean` | TRUE while the manager plays with its store open. Else it takes no task. |
| `tasks_running`, `tasks_waiting`, `tasks_ended` | `integer` | Stats: the tasks running or stopping, the tasks that wait, and the ended tasks in memory. |

Trace levels: `tasks` (each change of a record) and `tasks2` (with the whole
record). Every parameter that names something of a task starts with `task_`,
because `command-yuno` takes its whole `kw` as the filter that selects the
yuno. `tests/c/c_task_manager`.

### Permissions

Each command has its own permission (`SDF_AUTHZ_X`). The yuno asks it only
when it sets `enable_command_authz`. A subscription to `EV_TASK_CHANGED` asks
its permission only when the yuno sets `enable_subscription_authz`. Set both
in a yuno whose tasks act on other machines. Without them, every client that
the entry gate lets in can make, stop and answer tasks, and see every record.

`add-task-kind` from outside the yuno always asks the permission
`add-task-kind`, whatever `enable_command_authz` says. A yuno with no `C_AUTHZ`
refuses it. A kind names the service, the method and the gclass that the
manager runs, so only the configuration and the code of the yuno add one
freely.

---

(gclass-c-timer)=
## C_TIMER

High-level timer — recommended for general use. Uses periodic yuno
events with millisecond configuration. See the
[Timer API](../runtime/timer.md) for helper functions.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |
| **Output events** | `EV_TIMEOUT` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `periodic` | `bool` | `TRUE` for recurring, `FALSE` for one-shot. |
| `msec` | `integer` | Timeout / interval in milliseconds. |
| `subscriber` | `pointer` | Gobj receiving `EV_TIMEOUT`. |

### Notes

- Do not call `gobj_start()` / `gobj_stop()` directly — use
  [`set_timeout()`](../runtime/timer.md#set_timeout),
  [`set_timeout_periodic()`](../runtime/timer.md#set_timeout_periodic),
  and [`clear_timeout()`](../runtime/timer.md#clear_timeout).

---

(gclass-c-timer0)=
## C_TIMER0

Low-level timer — uses io_uring directly. Each instance opens a file
descriptor. **Prefer C_TIMER** unless you need lower-level control.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |
| **Output events** | `EV_TIMEOUT` |

### Key attributes

Same as [C_TIMER](#gclass-c-timer).

### Notes

- Use [`set_timeout0()`](../runtime/timer.md#set_timeout0),
  [`set_timeout_periodic0()`](../runtime/timer.md#set_timeout_periodic0),
  and [`clear_timeout0()`](../runtime/timer.md#clear_timeout0).
- **Not for a deferral.** A timer of one millisecond, armed to continue on the
  next cycle of the loop, is not a time: it costs an io_uring timeout for
  something with nothing to wait for, and every continuation then arrives as
  `EV_TIMEOUT`, so the `machine` trace says "timeout" instead of what happened.
  Use [`gobj_post_event()`](../gobj/events_state.md#gobj_post_event) for
  that, and a timer when there is a real time to measure.
- **Cleared and armed again in one turn of the loop** (a pause and a play):
  the cancel of the first arm is in flight, and the io_uring timer cannot
  start until it ends. The new arm is kept and done when the cancel comes
  back, and that cancel is not published as `EV_STOPPED`: the timer runs.
  Up to 7.25.21 the arm failed (*"cannot start timer: is CANCELING"*) and the
  timer stayed off.

  ```C
  PRIVATE int mt_pause(hgobj gobj)
  {
      clear_timeout0(priv->timer);    // the cancel goes out
      return 0;
  }
  PRIVATE int mt_play(hgobj gobj)
  {
      set_timeout_periodic0(priv->timer, priv->timeout);  // kept, done when the cancel ends
      return 0;
  }
  ```

  If the gobj is stopped in that same turn (`gobj_stop()` and an arm), the
  cancel is a stop after all: `EV_STOPPED` is said and the arm dropped. Up to
  7.25.22 nothing was said.
- **A stopped timer never ends the loop.** Its callback answers 0 whatever
  the state of its gobj. The yuno's loop ends with `set_yuno_must_die()`.
  Up to 7.25.22 it answered -1 when its gobj was not running, and `yev_loop`
  ends the loop on a -1: a child timer stopped while the yuno ran -- a
  service stopped alone, clearing and stopping its own timer in `mt_stop`
  -- stopped the whole yuno.

  ```C
  PRIVATE int mt_stop(hgobj gobj)
  {
      clear_timeout0(priv->timer);
      gobj_stop(priv->timer);         // its cancel comes back as EV_STOPPED; the yuno runs on
      return 0;
  }
  ```

---

(gclass-c-counter)=
## C_COUNTER

Event counter — counts incoming events until it reaches a target count or
it expires, then publishes a final event. The agent counts with it the
yunos that answer a `run-yuno`, `kill-yuno`, `play-yuno` or `pause-yuno`.

| Property | Value |
|----------|-------|
| **States** | `ST_IDLE` (counting), `ST_WAIT_STOPPED` (expired, its final count waits for the next turn of the loop) |
| **Input events** | `EV_COUNT` (an event to count), `EV_TIMEOUT` (its own `C_TIMER`, or sent from outside), `EV_COUNT_EXPIRED` (private, posted to itself. In `ST_IDLE`, only the one of a run before a restart arrives, and it is dropped.) |
| **Output events** | `final_event_name` (default `EV_FINAL_COUNT`) |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `max_count` | `integer` | Target event count. |
| `expiration_timeout` | `integer` | Milliseconds until it expires, count reached or not. |
| `final_event_name` | `string` | Event published at the end (`EV_FINAL_COUNT`), with `{info, max_count, cur_count}`. |
| `input_schema` | `json` | What counts: a list of `{"event", "filters"}`. `event` is compared with the `__original_event_name__` of the kw, `filters` (optional) with the kw. |
| `info` | `string` | Put in the final event. |

The events reach it through a subscription renamed to `EV_COUNT`, which adds
`__original_event_name__` to each kw:

```C
json_t *kw_counter = json_pack("{s:s, s:i, s:i, s:[{s:s}]}",
    "info", "yunos to run",
    "max_count", 3,
    "expiration_timeout", 10000,
    "input_schema",
        "event", "EV_ON_OPEN"
);
hgobj counter = gobj_create_volatil("run", C_COUNTER, kw_counter, gobj);
gobj_subscribe_event(gobj_input_side, EV_ON_OPEN,
    json_pack("{s:{s:s}}", "__config__", "__rename_event_name__", EV_COUNT),
    counter
);
gobj_subscribe_event(counter, EV_FINAL_COUNT, 0, gobj);
gobj_start(counter);
```

A volatile counter destroys itself after its final count.

### The expiration ends the counter in the next turn

`EV_TIMEOUT` comes inside the publication of the counter's own `C_TIMER`, and
a volatile counter destroys itself, and that timer with it, after its final
count. So the expiration posts `EV_COUNT_EXPIRED` to the counter, and the
final count is published from that action, on the next turn of the loop. A
count that arrives in between does not count (`ST_WAIT_STOPPED`). The final
count of a count reached is published where it happens, inside the last
`EV_COUNT`. Up to 7.26.9 the expiration published and destroyed at once, and
`C_TIMER` and the kernel read the freed timer afterwards. `tests/c/c_counter`.

As with `C_TASK`, the owner wins the turn in between: a counter it STOPS
publishes no final count (a volatile one is destroyed all the same), and one
it starts AGAIN drops the expiration of the run before (`EV_COUNT_EXPIRED` is
declared in `ST_IDLE` for it).
