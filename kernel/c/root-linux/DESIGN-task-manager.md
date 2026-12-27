# Design: `C_TASK_MANAGER`, the tasks of a yuno as a service

Status: **IMPLEMENTED**, version 2 (2026-12-11). Version 2 takes the review of
the first consumer, a deploy center application (§15). The decisions of §14
were taken on 2026-12-11, and the permission model was confirmed on
2026-12-12 (§11). Both phases of §13 are built: `src/c_task_manager.c` and
`tests/c/c_task_manager`. §16 and §17 list what each phase changed in this
text.

## Summary

`C_TASK_MANAGER` is a new service gclass of the kernel (`root-linux`). It keeps
the long tasks of a yuno: it runs them, writes each change to disk, publishes
each change, answers commands, and resumes the tasks that were alive when the
yuno stopped. Each task is a `C_TASK` of the kernel, which does not change.

The requirements, decided on 2026-12-11:

1. A task lives in the yuno, so it goes on when the page that started it
   closes.
2. A task goes on after a restart of the yuno, at the job where it was.
3. A job that waits for a person waits with no time limit.
4. Any client sees every task and every change. Every action is also a
   command.

What a project writes is a **task kind**: a function that makes the list of
jobs from the parameters, the methods of the jobs, and a worker gclass that
does the jobs. Everything else is the manager's.

```bash
# Start a group of tasks at once, follow it, answer a question, stop the group
ycommand -c 'command-yuno id=<id> service=tasks command=create-tasks task_group=update-all task_list=[{"task_kind":"update-node","task_params":{"node":"n1"}},{"task_kind":"update-node","task_params":{"node":"n2"}}]'
ycommand -c 'command-yuno id=<id> service=tasks command=list-tasks task_group=update-all'
ycommand -c 'command-yuno id=<id> service=tasks command=answer-task task_id=<task_id> answer=yes'
ycommand -c 'command-yuno id=<id> service=tasks command=stop-task task_group=update-all'
```

## 1. The problem

`C_TASK` runs a list of jobs, one after the other. It is the right sequencer,
but it is not enough for a long task:

| What a long task needs | What `C_TASK` is |
|---|---|
| An identity that a client can name | An unnamed child gobj |
| To be seen from another yuno or a page | A child: only a named service can be the end of an inter-yuno message |
| To survive a restart of the yuno | It lives in memory only |
| A record of what it did | Its end event, once |
| Commands (list, status, stop) | None |

A project that needs long tasks writes all of that around `C_TASK`. A deploy
center application is the first case: "update every node" builds, packages,
installs and restarts agents on many nodes, and takes hours. The difficult
parts (persistence, resume after a restart, a question to a person, one job
at a time on a shared resource) are the same in every project. So they belong
in the SDK, once.

## 2. What `C_TASK_MANAGER` does

It is a service gclass. A yuno that needs tasks creates one, as a public
service, usually with the name `tasks`. The manager:

1. Keeps a record of every task (§4).
2. Creates the `C_TASK` and the worker of each task, and destroys them at the
   end (§5).
3. Gives one job at a time to each shared resource (§6).
4. Makes a job wait until the other tasks of its group end (§7).
5. Asks a person and waits for the answer (§8).
6. Writes each change of a record to a timeranger2 topic, and resumes the live
   tasks when it plays (§9).
7. Publishes `EV_TASK_CHANGED` with the whole record on each change (§10).
8. Answers commands (§11).

`C_TASK` does not change. The manager uses the two things that 7.34.15 added
to it: the attr `idx_job`, and a `gobj_results` with no attr `connected` that
is always there.

## 3. Task kinds: the part that a project writes

A task kind is a recipe compiled into the project. It has these keys:

| Key | What it is |
|---|---|
| `task_kind` | The name of the kind, for example `update-node`. |
| `gobj_jobs` | The name of a service of the project. Its gclass has the local methods: `build_jobs` and the methods of the jobs. |
| `build_jobs` | The name of the local method that makes the list of jobs from the parameters of a task. |
| `worker_gclass` | The gclass of the worker. The manager creates one worker for each task. The worker is the `gobj_results` of the `C_TASK` of that task. |
| `unique_by` | Optional. A list of keys of `task_params`. `create-task` refuses a second live task of the kind with the same values (§11). |

The project declares its kinds in the configuration of the manager:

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

The configuration is sugar over a runtime API: the command `add-task-kind`
adds a kind while the yuno runs (§11). The kinds must be there before the
manager plays, because the resume (§9) needs them.

`build_jobs` gets the parameters in `kw` and returns the list of jobs. The list
is fixed when the task is created. So `build_jobs` returns every step that the
kind can need, and the action of a step that is done already, or does not
apply, answers at once that it skipped it. A job names the methods of the
kind, and carries its own data (`step` here):

```C
PRIVATE json_t *build_update_node(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    const char *node = kw_get_str(gobj, kw, "task_params`node", "", KW_REQUIRED);
    json_t *jobs = json_pack("[{s:s, s:s, s:s, s:i, s:s}, {s:o}, {s:s, s:s, s:s, s:i, s:b}]",
        "action", "launch_step", "result", "step_result", "step", "build",
            "exec_timeout", 3600000, "turn", "builder",
        "question", json_pack("{s:s, s:s, s:[s,s]}",
            "text", "confirm install", "node", node, "options", "yes", "no"),
        "action", "launch_step", "result", "step_result", "step", "restart-agent",
            "exec_timeout", 600000, "after_group", 1
    );
    KW_DECREF(kw)
    return jobs;    // owned by the caller
}
```

A job has these keys:

| Key | What it is |
|---|---|
| `action` | The local method of `gobj_jobs` that starts the job. It asks the worker for something. |
| `result` | The local method of `gobj_jobs` that reads the result. It returns `CONTINUE_TASK()` or `STOP_TASK()`. Optional: without it, a result below 0 of the worker stops the task. |
| `exec_timeout` | The time of the job in milliseconds. 0 is no limit. A question job has no limit always. |
| `turn` | Optional. The name of a shared resource. The job runs only when no other job of the yuno holds that turn (§6). |
| `after_group` | Optional. The job runs only when the other tasks of its group ended (§7). |
| `group_parallel` | Optional, with `after_group`. How many tasks with the same number run at once (§19). |
| `needs_group_done` | Optional, with `after_group`. The job does not run after a failure in its group (§18). |
| `stop_at_failures` | Optional, with `after_group`. The same, at that number of failures (§19). |
| `needs_previous_done` | Optional, with `after_group`. The same, after a failure of a lower number (§19). |
| `question` | Optional. The job is a question to a person (§8). It has no `action`. |
| other keys | The job's own data. |

The methods of a kind get the task as `src` and a `kw` that they own:

- `action`: `{task_id, task_kind, task_group, task_params, idx_job, job}`.
- `result`: the same keys, and what the worker published: `{result, skipped,
  why, detail, data}`.

`idx_job` is the index in the list of the record, and `job` is a copy of the
job as `build_jobs` made it. So a method does not look for its job, and the resume
(§9) does not change what a method sees. The worker of the task is the bottom
gobj of the `C_TASK`:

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

The worker of a kind is a gclass with a small contract:

1. The manager creates it as a plain child of the manager, with no
   subscriber. So its gclass uses the SERVICE subscription model: it
   subscribes nobody, and the `C_TASK` subscribes to it. The manager writes
   `task_id`, `task_kind`, `task_group` and `task_params` in the attrs with
   those names that the gclass declares.
2. It publishes `EV_ON_MESSAGE {result, skipped, why, detail, data}` when a job
   ends. `skipped` is true when the step was done already or does not apply.
   `why` is a short key, and `detail` is free text.
3. If it depends on a link that can break, it also publishes `EV_ON_OPEN` and
   `EV_ON_CLOSE`, and has the attr `connected`.
4. It does not publish `EV_STOPPED`.
5. It can subscribe to `EV_TASK_CHANGED` of the manager, with a `__filter__`
   on its `task_group`. A task that waits for a package that another task of
   its group makes needs this: it fails when that task fails, and does not
   wait. In that callback the worker posts an event to itself and acts there,
   because the publication of the manager is still running.

## 4. The task record

The manager keeps one record for each task. The record is the only state of a
task: the manager writes it to disk (§9) and publishes it (§10).

| Field | What it is |
|---|---|
| `task_id` | Made by the manager, unique, ordered by time (`20261211T201530-0003`). A client never chooses it. |
| `task_kind` | The kind. |
| `task_group` | Optional. The name of the group of tasks that `create-tasks` made together. |
| `group_id` | The `task_id` of the first task that was made together with this one (§18). |
| `task_params` | The parameters of the task. |
| `jobs` | The list of jobs, as `build_jobs` made it, with the jobs of the manager (§6, §7) in it: `{"manager": true, "wait": "group", "order": 1, "parallel": 1, "needs_done": false, "stop_at_failures": 0, "needs_previous_done": false}` and `{"manager": true, "wait": "turn", "turn": "builder"}`. A client does not count a job with `"manager": true` as a step. |
| `idx_job` | The job that runs, from 0. |
| `state` | `running`, `waiting_turn`, `waiting_group`, `waiting_answer`, `stopping`, `done`, `failed`, `timeout` or `stopped`. |
| `why` | A short key: why the task ended, or what it waits for. |
| `detail` | Free text, for example the error of a step. |
| `stopped_by_group` | `true` when the failures of its group stopped the task (§18, §19). |
| `results` | One entry for each job that ran (below). |
| `question` | The question that waits for an answer, or `null`. |
| `answers` | The answers that the task got: `{idx_job, answer, answered_by, answered_at}`. |
| `turns_held` | The turns that the task holds now (§6). |
| `input_data`, `output_data` | The data of the jobs, as in `C_TASK`. |
| `created_by`, `created_at`, `started_at`, `ended_at` | Who started it, and when, in seconds since the epoch. |
| `tm` | The time of the change, in seconds since the epoch: the time key of the store (§9). |
| `seq` | A number that grows on each change of the record. |

An entry of `results` is `{idx_job, result, why, detail, data, started_at,
ended_at}`. `result` is `done`, `skipped`, `failed`, `timeout` or `stopped`. A
client shows from it the steps done ("2 of 4"), the steps skipped, and what
each step left in `data` (for example the reference of its log).

An example of a record while the task waits for a person:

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
    "results": [
        {"idx_job": 0, "result": "done", "why": "", "detail": "", "data": {}},
        {"idx_job": 1, "result": "skipped", "why": "built-already", "detail": "", "data": {}}
    ],
    "question": {"text": "confirm install", "node": "n1", "options": ["yes", "no"]},
    "turns_held": [],
    "created_by": "operator@example.com",
    "created_at": 1797016530,
    "seq": 9
}
```

## 5. How a task runs: the manager wraps the methods

The manager is the `gobj_jobs` of every `C_TASK` that it creates, and the
`C_TASK` has the `task_id` as its name. The jobs that it gives to the `C_TASK`
call methods of the manager only. The methods of the kind stay in the record:

```json
{"exec_action": "task_action", "exec_result": "task_result", "exec_timeout": 3600000}
```

The other methods of the manager are `task_question` (§8), `task_take_turn`
(§6) and `task_wait_group` (§7). Every job has `task_result` as its result.

1. `C_TASK` calls `task_action` of the manager.
2. `task_action` finds the job of the record with the `idx_job` of the
   `C_TASK`, writes `state` and `idx_job` to the record, saves the record, and
   publishes it.
3. `task_action` calls the `action` of the kind with `gobj_local_method()`,
   with the `kw` of §3, and returns what it returns.
4. The worker publishes `EV_ON_MESSAGE`, and `C_TASK` calls `task_result`.
5. `task_result` calls the `result` of the kind, and writes the entry of the
   job in `results`. The entry is `failed` when the kind returns
   `STOP_TASK()`, `skipped` when the worker said `skipped`, and `done` in
   the other cases. Then it returns what the kind returned.
6. At `EV_END_TASK` the manager writes the end to the record: `done` (0),
   `failed` (-1) or `timeout` (-2). Then it posts an event to itself, and in
   that action it destroys the task and the worker.

This is how the manager sees every step without a change to `C_TASK`, and a
kind writes plain methods. The tasks are not volatile: the manager destroys
them. So a worker that stops cannot make a task go away with no record.

## 6. Turns: one job at a time on a shared resource

Some resources take one job at a time: a build machine, a package repository,
the agent of the node. A job that names a `turn` runs only when no other job
of the yuno holds that turn. The others wait in order of arrival.

The wait is a job of its own, so it does not take time from the job. When the
manager gets the list from `build_jobs`, it puts a job of its own before each
job with a `turn`:

```json
{"manager": true, "wait": "turn", "turn": "builder"}
```

The `C_TASK` runs it with `task_take_turn`, and no time limit. It takes the
turn, or puts the task in the queue of the turn with `state` `waiting_turn`,
and `detail` names the turn and its holder. When the turn is the task's, the
manager posts `EV_WAIT_OVER` to itself, and in that action it sends
`EV_ON_MESSAGE {result: 0}` to the `C_TASK`, which it owns. The turn goes back when the job with the turn ends, or when the task
ends. The record shows the wait as a job, so a client sees what the task
waits for.

A turn orders tasks only. A command that an operator runs by hand, outside a
task, takes no turn. A project that wants such commands in the same order
makes each of them a task of one job.

## 7. A job that waits for the rest of its group

Some jobs must run after every other task of the group. For example, a deploy
center updates its own agent after the other nodes, because that agent
restarts under it. The other steps of the same task run early, because other
tasks wait for their results. So the wait is a key of the JOB, `after_group`,
not of the task.

The manager puts a job of its own before such a job, with no time limit and
`"manager": true`, as for a turn. The job with `after_group` runs when every
other task of its group ended, or waits in an `after_group` job too. Among the
tasks that wait so, the first to arrive runs. The next one waits until the
task of the first one ends, because that task does not wait any more. A number
in `after_group` gives the order (§18), and `group_parallel` lets several run
at once (§19).

While the job waits, `state` is `waiting_group` and `why` is `group`. In the task
that goes next, `detail` names the task that it waits for and the state of that
task (`20261211T201530-0004 waiting_answer`). In the others it is empty (§19). A
task of the group that waits for a person keeps the job waiting, with no limit,
and that `detail` says so.

A group is created at once, with `create-tasks` (§11). The manager makes every
record of the list before it starts any task. Without this, a task created
first, whose only step is an `after_group` job, is for a moment the last live
task of its group, and runs first. For the same reason `create-task` refuses a
`task_group` that has live tasks.

## 8. A question to a person

A job with a `question` asks a person. The manager does the whole job:

1. `task_action` writes the question to the record, with `state`
   `waiting_answer`, and publishes it. The job has no time limit.
2. A client shows the question. A person answers with the command
   `answer-task task_id=<id> answer=<answer>`. If the question has
   `options`, the answer must be one of them.
3. The manager writes the answer to `answers`, with who answered and when,
   and sends `EV_ON_MESSAGE {result: 0, data: {answer}}` to the `C_TASK`.
4. If the job has a `result` method, the kind reads the answer and returns
   `CONTINUE_TASK()` or `STOP_TASK()`. Without one, the task goes on.

The manager keeps every key of `question` and publishes it as it is. So `text`
can be a key of i18n, and the other keys (`node` in §3) are the data of its
text. One permission (`answer-task`) lets a person answer.

The question survives a restart of the yuno: the record keeps it, and the
resumed job asks it again (§9). Nobody has to have a page open while the task
waits.

## 9. Persistence and resume

The manager writes each change of a record to a timeranger2 topic `tasks`,
with `task_id` as the key and `tm` as the time key. Each change appends the
whole record. The last record of a key is the state of the task. All its
records are the history of the task: what it did, who answered, when.

When the manager plays, it reads the last record of each key. It forgets the
tasks that ended more than `keep_history_days` ago (§12). It resumes every
task whose `state` is `running`, `waiting_turn`, `waiting_group`,
`waiting_answer` or `stopping`:

1. It finds the first job to run again. That is the job at `idx_job`, or the
   job of the manager just before it, when the job at `idx_job` waits for a
   turn or for its group. A job with a turn never runs without its turn.
2. It creates a new worker and a new `C_TASK`. The jobs of the new `C_TASK`
   start at that job. The manager keeps the offset, and adds it to the
   `idx_job` of the record and of the `kw` of the methods.
3. It gives back `input_data` and `output_data`.
4. It gives each turn first to the task that held it at the stop
   (`turns_held`), and opens the queues of the turns after that.
5. It starts the tasks that ran before the tasks that waited, so the tasks
   that ran are the first in the queues of the turns and the groups.
6. The first job runs again from its action. A question that got its answer
   just before the stop is not asked again: the job goes on with the answer
   of `answers`.

A job with `after_group` that ran at the stop runs again at once, with no
wait: its group let it run, and the other tasks of the group wait for it.

So the rule for a kind is: **the action of a job must be safe to run twice.**
For example, a task was in its job `build` when the yuno stopped. At the
resume, the action of `build` asks the node for the state of the build. If the
build is done, it answers that it skipped it. If the build still runs, the
worker follows it. If the build died, the action starts it again. `C_TASK`
already asks the same: it runs a job again on each `EV_ON_OPEN`.

A task that was `stopping` at the stop ends as `stopped` at the resume: its job
does not run again. If the kind of a live task is not registered when the
manager plays, the task ends as `failed`, with `why` `unknown-kind`, and an
ERROR in the log. `unique_by` counts the resumed tasks as live.

Why a timeranger2 topic, and not a treedb: a task is a series of changes, and
the topic keeps all of them with no extra code. A treedb holds the structure
of what exists, and keeps only the last value of a node.

## 10. Publication and synchronization

On each change of a record, the manager publishes `EV_TASK_CHANGED {task:
<the record>}`. The event is public (`EVF_PUBLIC_EVENT`), and its subscribers
are optional (`EVF_NO_WARN_SUBS`). It carries the whole record, never the
difference. So a client that gets two events in the wrong order keeps the one
with the higher `seq`.

A client follows the tasks in two steps:

1. It subscribes to `EV_TASK_CHANGED`. A `__filter__` takes only some tasks.
   It matches the published `kw`, so it names the record:
   `{"task": {"task_group": "update-all"}}`.
2. It sends `list-tasks`, and keeps, for each task, the record with the
   higher `seq` (from the answer or from an event).

When a page opens again, or its link opens again, it does the two steps again.
There is no polling. A page subscribes from a service gobj of its own,
because the answer between yunos goes back by the name of a service.

## 11. Commands

| Command | Parameters | What it does |
|---|---|---|
| `create-task` | `task_kind`, `task_params` (json), `task_group` | Makes and starts a task. It answers with the record. |
| `create-tasks` | `task_group`, `task_list` (json: `[{task_kind, task_params}]`) | Makes a group at once: every record first, then it starts every task. If one task is refused, it makes none. |
| `list-tasks` | `task_kind`, `task_group`, `task_state`, `ended_days` | The live tasks, and the tasks that ended in the last `ended_days` days (default: the attr `list_ended_days`). |
| `task-status` | `task_id` | The record of one task. |
| `stop-task` | `task_id` or `task_group`, `force`, `why` (default `stop-task`) | Stops a task or every live task of a group (below). |
| `answer-task` | `task_id`, `answer` (json) | Answers the question of the task. |
| `add-task-kind` | `task_kind`, `gobj_jobs`, `build_jobs`, `worker_gclass`, `unique_by` | Adds a kind, the runtime API of the configuration. |
| `list-task-kinds` | | The kinds. |

`create-task` and `create-tasks` refuse a task in two cases. If the kind has
`unique_by` and a live task of the kind has the same values, the answer names
the `task_id` of that task. If `task_group` has live tasks, the group was
created already (§7).

`stop-task` stops softly by default. The task goes to `stopping`: the job that
runs goes on to its normal end, no next job starts, and then the task is
`stopped`. If the job that runs was the last one and it ended well, the task
is `done`. A task that waits in a job of the manager (a turn, its group, a
question) stops at once, because nothing runs. With `force=1` the manager stops the `C_TASK`
and destroys the worker now, and the task is `stopped`. The real work that the
job started (a build on a node) can still run, and `unique_by` then lets a new
task start next to it. That is why the soft stop is the default.

Every parameter that names something of a task starts with `task_`.
`command-yuno` uses all of its `kw` as the filter that selects the yuno, so a
parameter with the name of a column of the yuno record (`id`, `date`, ...)
selects no yuno. `task_id` is never `id`.

Each command has its own permission (`SDF_AUTHZ_X`), so an installation can
let an operator answer questions and not start tasks. The yuno asks these
permissions when it sets `enable_command_authz`, and the permission of a
subscription to `EV_TASK_CHANGED` (`EVF_AUTHZ_SUBSCRIBE`) when it sets
`enable_subscription_authz`. `add-task-kind` from outside the yuno always asks
its permission, fail-closed: a kind names the code that the manager runs.
Decided on 2026-12-12: the other commands stay opt-in, as in the rest of the
SDK. A yuno whose tasks act on other machines sets both attrs.

## 12. Failures, lifecycle and attributes

- If the store cannot open, the manager logs an ERROR and does as its attr
  `on_critical_error` says, as `C_TRANGER` does (default 2: the yuno exits).
  Each yuno decides whether it dies. With 0 the manager plays and takes no
  task until it plays again with its store open. The attr `tasks_ready` says
  if the manager can take tasks.
- The manager starts its work in `mt_play`: it opens the store and resumes the
  tasks there.
- The end of a task follows the rules of the kernel: the manager destroys the
  task and the worker from an event that it posts to itself, never inside the
  publication of `EV_END_TASK`.
- `keep_history_days` (default 90): a task that ended more days ago is
  forgotten, and its key is deleted from the store with
  `tranger2_delete_key()`. A key is a task, so it goes whole. This is done when
  the manager plays and when it makes a task.
- `tranger_path`: the store. Empty: a directory under the store of the yuno,
  `<role>/<realm owner>/<realm id>/<name of the manager>`. The store is a
  `C_TRANGER` service, `tranger_<name of the manager>`, opened in `mt_play`
  and closed in `mt_pause`.
- `list_ended_days` (default 7): the default of `ended_since` in `list-tasks`.
- Trace levels: `tasks` (each change of a record) and `tasks2` (with the whole
  record).
- Stats: `tasks_running`, `tasks_waiting`, `tasks_ended`.

## 13. What changes where

In the SDK:

- `kernel/c/root-linux/src/c_task_manager.c`, a service gclass. Its `.h`
  publishes only the gclass and its `register_c_task_manager()`.
- `tests/c/c_task_manager`: kinds, a list of jobs with skipped steps, turns
  between two tasks, `after_group` with two waiting jobs, `create-tasks` and
  its refusals, `unique_by`, a question and its answer, the soft and the
  forced stop, and a restart of the yuno that resumes a task in the middle, a
  task that holds a turn, and a task that waits for an answer.
- A section on the doc page of the task gclasses.
- `C_TASK` does not change, in C or in JS.
- No JavaScript twin for now. A page lists the tasks, subscribes and answers,
  and the JS `C_TASK` already covers a sequence inside a page.

In a project, for example a deploy center application:

- Its kinds: `build_jobs`, the methods of the jobs, and the worker gclass.
- Its view of the tasks: `list-tasks`, `EV_TASK_CHANGED`, and a way to answer
  a question.

The work goes in two phases. Phase 1 is the manager in memory: kinds,
records, turns, `after_group`, questions, commands and events. Phase 2 is the
store and the resume. Each phase has its tests. The release that carries it
needs a performance study, because it changes `.c` files.

## 14. Open questions

None. These two were decided on 2026-12-11:

1. **The name.** `C_TASK_MANAGER`, with the service `tasks`, says the role: it
   creates, runs, keeps and ends tasks. The first consumer agrees.
2. **The defaults of the history:** 90 days for `keep_history_days`, and 7 days
   for `list_ended_days`.

## 15. The review of version 1

The first consumer, a deploy center application, read version 1. It found two
defects and asked for seven changes. Version 2 has all of them:

- Defect: a task created first, whose only step waits for its group, ran
  first. The fix is `create-tasks`, which makes a group at once (§7).
- Defect: the resume started at `idx_job`, after the job that takes the turn,
  so the job ran without its turn. The resume now starts at that job, and the
  task that held a turn gets it first (§9).
- A fixed list of jobs is enough when `build_jobs` returns every step and an
  action answers at once that it skipped a step (§3).
- A worker can follow the other tasks of its group (§3).
- `after_group` is a key of the job, with its rules for two waiting jobs and
  for a group that waits for a person (§7).
- `unique_by` refuses a second live task, and the answer names the live one
  (§11).
- The methods of a kind get `task_id`, `task_params`, `idx_job` and `job` in
  their `kw` (§3).
- The free keys of a question are kept and published as they are (§8).
- The record has a result for each job, marks the jobs of the manager, and
  splits `why` (a key) from `detail` (text) (§4).
- `stop-task` stops softly by default, has `force`, and takes a whole group
  (§11).
- A turn orders tasks only (§6). The history and the list of ended tasks have
  attrs (§12). The resume has an example (§9).

## 16. What phase 1 changed in this text

Phase 1 settled these details while it was built:

- The jobs of a `C_TASK` carry only the methods of the manager and the time.
  The methods of the kind stay in the record (§5).
- A job of the manager is `{"manager": true, "wait": "turn" | "group"}` (§4,
  §6). `EV_WAIT_OVER`, an event that the manager posts to itself, ends its
  wait.
- The methods of a kind also get `task_group`, and `job` is a copy (§3).
- A `result` method is optional for every job (§3).
- The worker gclass uses the SERVICE subscription model, and it gets the
  attrs that it declares (§3).
- The times of the record are seconds since the epoch, and the record has
  `tm` (§4).
- A job that waits for its group has `why` `group` and the task that it
  waits for in `detail` (§7).
- A `__filter__` names the record: `{"task": {...}}` (§10).
- `list-tasks` takes `ended_days`, not `ended_since` (§11).
- A soft stop during the last job, which ends well, leaves the task `done`
  (§11).
- After a security review: `add-task-kind` from outside the yuno always asks
  its permission, `EV_TASK_CHANGED` is `EVF_AUTHZ_SUBSCRIBE`, and a
  `build_jobs` that answers `STOP_TASK()` is refused, not read as a list
  (§11).

## 17. What phase 2 changed in this text

Phase 2 settled these details while it was built:

- The record takes the `input_data` and the `output_data` of its `C_TASK` on
  each change, so the resume gives back what the jobs wrote (§9).
- The resume starts the tasks that ran before the tasks that waited (§9).
- A job with `after_group` that ran at the stop runs again at once: it does
  not wait for its group again (§9).
- A question that got its answer just before the stop is not asked again
  (§9).
- `keep_history_days` deletes the key of a task with `tranger2_delete_key()`,
  not with the retention of files (§12).
- The store is a `C_TRANGER` service, `tranger_<name of the manager>`, and
  `tranger_path` has a default (§12).
- A wait that the manager posted for a run that is gone is ignored: each run
  of a task has a number, and the posted event carries it.

## 18. An order in the group, and a stop when the group fails

The deploy center asked for both on 2026-12-22. It updates the nodes of test
before the nodes of production, and itself last. A job without the new keys
does what it did before.

- `after_group` takes a number. Of the tasks that wait for their group, the
  lowest number runs first, and equal numbers run by arrival. `true` is 1.
  Before, the order was only the order of arrival, or the order of the resume
  after a restart of the yuno.
- `needs_group_done`, together with `after_group`: when a task of the group
  ended in a state that is not `done`, the task of this job ends `stopped`,
  with `why` `group-failed` and the failed task in `detail`. The tasks that
  wait stop at once. A task that arrives later stops when it arrives.
  `build_jobs` cannot give `needs_group_done` without `after_group`: the task
  is refused.
- A task that a person stopped counts as a failure, as `failed` and `timeout`
  do. The user decided it: if one node of test did not get the version, the
  version is not proved.
- A group name is used again, and the records of the ended tasks stay for
  `keep_history_days`. So the record has `group_id`, the `task_id` of the first
  task made with it, and only the tasks with the same `group_id` count.
- A stop goes on from task to task, because each task that stops so is a task
  that is not `done`. `stop-task` of a whole group does not stop again a task
  that ended this way.

Refused: a number of round for each task, with a job key `after_rounds`. It is
a second kind of wait, and a task in `after_rounds` and a task in `after_group`
of the same group can wait for each other. It is necessary only when several
tasks of a later round must run at the same time.

`C_TASK` runs a job again at each `EV_ON_OPEN` of its worker. A wait that began
already stays as it is. Up to 7.34.57 the task went into the queue again, so it
got a second turn later, or it ran at the same time as the next task of its
group.

## 19. Batches in the group

The deploy center asked for them on 2026-12-27. It updates many nodes, several at
once, and stops at a number of failures that a person chooses: from the first
failure to never. A job without the new keys does what it did before.

- `group_parallel`, together with `after_group`: how many tasks with the same
  number run at once. Without it, 1. With 0, there is no limit. The number of
  the batch is `after_group`, so a second kind of wait is not necessary, and two
  tasks cannot wait for each other (the reason of the refusal in §18).
- `stop_at_failures`: the number of failures of the group that stops a task that
  waits. `needs_group_done` is the same as 1, and stays. A job cannot have the
  two. It is a new key because `needs_group_done` already takes a number, as
  true.
- `needs_previous_done`: a failure of a task with a lower number, or with no
  `after_group`, stops the task. It is for the batch that goes first as a proof,
  when the limit of failures of the next batch is higher than 1. With a number
  in place of `true`, only the tasks with a number up to it count. With three
  batches, the last one can then depend on the proof and not on one failure of
  the second one.
- The keys that count are those of the task that wants to start.
- A task that runs takes a place until it ends, also while it waits for a turn or
  for a person. A question that gives its place back lets more tasks than the
  limit run at once after the answers.
- A stop does not touch the tasks that run: a node in the middle of an update is
  worse than a node that ends it.
- A task that the failures of the group stopped is not one more failure. It
  counted before, and it changed nothing, because one failure was enough. The
  mark is the field `stopped_by_group` of the record, and not `why`: `stop-task`
  and the result of a worker can give any `why`.
- Only the task that goes next has a `detail` while it waits. Before, all of them
  named the task that they waited for, so each change of that task wrote and
  published every task that waited: 76,000 records with a group of 273 tasks, and
  now 2,500.
- The manager keeps no counter of the tasks that run. It reads them from the
  records: the number of a task is that of the last wait for the group that it
  came to. So the resume needs nothing more. The wait job of the record has
  `parallel`, `stop_at_failures` and `needs_previous_done`. The records of an
  older version do not have them, and the manager reads them with their defaults.
