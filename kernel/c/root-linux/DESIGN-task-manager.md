# Design: `C_TASK_MANAGER`, the tasks of a yuno as a service

Status: **PROPOSAL** (2026-12-11). Nothing is implemented. The proposal waits
for approval, and the open questions are in §13.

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
# Start a task, follow it, answer it, stop it
ycommand -c 'command-yuno id=<id> service=tasks command=create-task task_kind=update-node task_params={"node":"n1"}'
ycommand -c 'command-yuno id=<id> service=tasks command=list-tasks'
ycommand -c 'command-yuno id=<id> service=tasks command=answer-task task_id=<task_id> answer=yes'
ycommand -c 'command-yuno id=<id> service=tasks command=stop-task task_id=<task_id>'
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
4. Asks a person and waits for the answer (§7).
5. Writes each change of a record to a timeranger2 topic, and resumes the live
   tasks when it plays (§8).
6. Publishes `EV_TASK_CHANGED` with the whole record on each change (§9).
7. Answers commands (§10).

`C_TASK` does not change. The manager uses the two things that 7.34.15 added
to it: the attr `idx_job`, and a `gobj_results` with no attr `connected` that
is always there.

## 3. Task kinds: the part that a project writes

A task kind is a recipe compiled into the project. It has four keys:

| Key | What it is |
|---|---|
| `task_kind` | The name of the kind, for example `update-node`. |
| `gobj_jobs` | The name of a service of the project. Its gclass has the local methods: `build_jobs` and the methods of the jobs. |
| `build_jobs` | The name of the local method that makes the list of jobs from the parameters of a task. |
| `worker_gclass` | The gclass of the worker. The manager creates one worker for each task. The worker is the `gobj_results` of the `C_TASK` of that task. |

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
                        'worker_gclass': 'C_NODE_STEP'              \n\
                    }                                               \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";
```

The configuration is sugar over a runtime API: the command `add-task-kind`
adds a kind while the yuno runs (§10). The kinds must be there before the
manager plays, because the resume (§8) needs them.

`build_jobs` gets the parameters in `kw` and returns the list of jobs. A job
names the methods of the kind, and carries its own data (`step` here):

```C
PRIVATE json_t *build_update_node(hgobj gobj, const char *lmethod, json_t *kw, hgobj src)
{
    const char *node = kw_get_str(gobj, kw, "task_params`node", "", KW_REQUIRED);
    json_t *jobs = json_pack("[{s:s, s:s, s:s, s:i, s:s}, {s:o}, {s:s, s:s, s:s, s:i}]",
        "action", "launch_step", "result", "step_result", "step", "build",
            "exec_timeout", 3600000, "turn", "builder",
        "question", json_pack("{s:s, s:s, s:[s,s]}",
            "text", "install the new version on the node", "node", node,
            "options", "yes", "no"),
        "action", "launch_step", "result", "step_result", "step", "install",
            "exec_timeout", 600000
    );
    KW_DECREF(kw)
    return jobs;    // owned by the caller
}
```

A job has these keys:

| Key | What it is |
|---|---|
| `action` | The local method of `gobj_jobs` that starts the job. It asks the worker for something. |
| `result` | The local method of `gobj_jobs` that reads the result. It returns `CONTINUE_TASK()` or `STOP_TASK()`. For a question job it is optional. |
| `exec_timeout` | The time of the job in milliseconds. 0 is no limit. A question job has no limit always. |
| `turn` | Optional. The name of a shared resource. The job runs only when no other job of the yuno holds that turn (§6). |
| `question` | Optional. The job is a question to a person (§7). It has no `action`. |
| other keys | The job's own data. A method finds its job with `idx_job`. |

The worker of a kind is a gclass with a small contract. It publishes
`EV_ON_MESSAGE {result, data}` when a job is done. If it depends on a link
that can break, it also publishes `EV_ON_OPEN` and `EV_ON_CLOSE`, and has the
attr `connected`. It does not publish `EV_STOPPED`. It gets the record of its
task in its `kw` at creation (`task_id`, `task_params`).

## 4. The task record

The manager keeps one record for each task. The record is the only state of a
task: the manager writes it to disk (§8) and publishes it (§9).

| Field | What it is |
|---|---|
| `task_id` | Made by the manager, unique, ordered by time (`20261211T201530-0003`). A client never chooses it. |
| `task_kind` | The kind. |
| `task_group` | Optional. A name that the client gives to the tasks that it starts together, for example the tasks of "update every node". |
| `task_params` | The parameters that `create-task` got. |
| `jobs` | The list of jobs, as `build_jobs` made it, with the jobs of the manager (§6) in it. |
| `idx_job` | The job that runs, from 0. |
| `state` | `running`, `waiting_turn`, `waiting_answer`, `done`, `failed`, `timeout` or `stopped`. |
| `why` | Why it ended or why it waits, in a few words. |
| `question` | The question that waits for an answer, or `null`. |
| `answers` | The answers that the task got, with who answered and when. |
| `input_data`, `output_data` | The data of the jobs, as in `C_TASK`. |
| `created_by`, `created_at`, `started_at`, `ended_at` | Who started it, and when. |
| `seq` | A number that grows on each change of the record. |

An example of a record while the task waits for a person:

```json
{
    "task_id": "20261211T201530-0003",
    "task_kind": "update-node",
    "task_group": "update-all-20261211T2015",
    "task_params": {"node": "n1"},
    "idx_job": 2,
    "state": "waiting_answer",
    "why": "",
    "question": {"text": "install the new version on the node", "node": "n1", "options": ["yes", "no"]},
    "created_by": "operator@example.com",
    "created_at": "2026-12-11T20:15:30+0100",
    "seq": 7
}
```

## 5. How a task runs: the manager wraps the methods

The manager is the `gobj_jobs` of every `C_TASK` that it creates. The jobs
that it gives to the `C_TASK` call two methods of the manager, and keep the
methods of the kind as data:

```json
{"exec_action": "task_action", "exec_result": "task_result",
 "action": "launch_step", "result": "step_result", "step": "build", "exec_timeout": 3600000}
```

1. `C_TASK` calls `task_action` of the manager.
2. `task_action` finds the job with `idx_job`, writes `state` and `idx_job` to
   the record, saves the record, and publishes it.
3. `task_action` calls the `action` of the kind with `gobj_local_method()`,
   and returns what it returns.
4. The worker publishes `EV_ON_MESSAGE`, and `C_TASK` calls `task_result`.
5. `task_result` calls the `result` of the kind, writes the record, and
   returns what the kind returned.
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
{"exec_action": "take_turn", "exec_result": "turn_taken", "turn": "builder", "exec_timeout": 0}
```

`take_turn` takes the turn, or puts the task in the queue of the turn with
`state` `waiting_turn`. When the turn is free, the manager gives the result
to the task: it sends `EV_ON_MESSAGE {result: 0}` to the `C_TASK`, which it
owns. The turn goes back when the job with the turn ends, or when the task
ends. The record shows the wait as a job, so a client sees what the task
waits for.

## 7. A question to a person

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

The question survives a restart of the yuno: the record keeps it, and the
resumed job asks it again (§8). Nobody has to have a page open while the task
waits.

## 8. Persistence and resume

The manager writes each change of a record to a timeranger2 topic `tasks`,
with `task_id` as the key and `tm` as the time key. Each change appends the
whole record. The last record of a key is the state of the task. All its
records are the history of the task: what it did, who answered, when.

When the manager plays, it reads the last record of each key. It resumes every
task whose `state` is `running`, `waiting_turn` or `waiting_answer`:

1. It creates a new worker and a new `C_TASK`.
2. The jobs of the new `C_TASK` are `jobs[idx_job:]`. The manager keeps the
   offset, and adds it to the `idx_job` of the record.
3. It gives back `input_data` and `output_data`.
4. The job at `idx_job` runs again from its action.

So the rule for a kind is: **the action of a job must be safe to run twice.**
It detects that its step is already done and answers at once. `C_TASK` already
asks the same: it runs a job again on each `EV_ON_OPEN`. A turn is not on
disk: the resumed jobs take their turns again.

If the kind of a live task is not registered when the manager plays, the
task ends as `failed`, with `why` `unknown kind`, and an ERROR in the log.

Why a timeranger2 topic, and not a treedb: a task is a series of changes, and
the topic keeps all of them with no extra code. A treedb holds the structure
of what exists, and keeps only the last value of a node.

## 9. Publication and synchronization

On each change of a record, the manager publishes `EV_TASK_CHANGED {task:
<the record>}`. The event is public (`EVF_PUBLIC_EVENT`), and its subscribers
are optional (`EVF_NO_WARN_SUBS`). It carries the whole record, never the
difference. So a client that gets two events in the wrong order keeps the one
with the higher `seq`.

A client follows the tasks in two steps:

1. It subscribes to `EV_TASK_CHANGED`. A `__filter__` takes only some tasks,
   for example `{"task_group": "update-all-20261211T2015"}`.
2. It sends `list-tasks`, and keeps, for each task, the record with the
   higher `seq` (from the answer or from an event).

When a page opens again, or its link opens again, it does the two steps again.
There is no polling. A page subscribes from a service gobj of its own,
because the answer between yunos goes back by the name of a service.

## 10. Commands

| Command | Parameters | What it does |
|---|---|---|
| `create-task` | `task_kind`, `task_params` (json), `task_group` | Makes and starts a task. It answers with the record. |
| `list-tasks` | `task_kind`, `task_group`, `task_state`, `ended_since` | The live tasks, and the tasks that ended after `ended_since` (default: the last 7 days). |
| `task-status` | `task_id` | The record of one task. |
| `stop-task` | `task_id`, `why` | Stops the task. Its `state` is `stopped`. |
| `answer-task` | `task_id`, `answer` (json) | Answers the question of the task. |
| `add-task-kind` | `task_kind`, `gobj_jobs`, `build_jobs`, `worker_gclass` | Adds a kind, the runtime API of the configuration. |
| `list-task-kinds` | | The kinds. |

Every parameter that names something of a task starts with `task_`.
`command-yuno` uses all of its `kw` as the filter that selects the yuno, so a
parameter with the name of a column of the yuno record (`id`, `date`, ...)
selects no yuno. `task_id` is never `id`.

Each command has its own permission (`SDF_AUTHZ_X`), so an installation can
let an operator answer questions and not start tasks.

## 11. Failures and lifecycle

- If the store cannot open, the manager logs an ERROR and does as its attr
  `on_critical_error` says, as `C_TRANGER` does. Each yuno decides whether it
  dies. The attr `tasks_ready` says if the manager can take tasks.
- The manager starts its work in `mt_play`: it opens the store and resumes the
  tasks there.
- The end of a task follows the rules of the kernel: the manager destroys the
  task and the worker from an event that it posts to itself, never inside the
  publication of `EV_END_TASK`.
- Trace levels: `tasks` (each change of a record) and `tasks2` (with the whole
  record).
- Stats: `tasks_running`, `tasks_waiting`, `tasks_ended`.

## 12. What changes where

In the SDK:

- `kernel/c/root-linux/src/c_task_manager.c`, a service gclass. Its `.h`
  publishes only the gclass and its `register_c_task_manager()`.
- `tests/c/c_task_manager`: kinds, a list of jobs, turns between two tasks, a
  question and its answer, `stop-task`, and a restart of the yuno that resumes
  a task in the middle and a task that waits for an answer.
- A section on the doc page of the task gclasses.
- `C_TASK` does not change, in C or in JS.
- No JavaScript twin for now. A page lists the tasks and subscribes, and the
  JS `C_TASK` already covers a sequence inside a page.

In a project, for example a deploy center application:

- Its kinds: `build_jobs`, the methods of the jobs, and the worker gclass.
- Its view of the tasks: `list-tasks`, `EV_TASK_CHANGED`, and a way to answer
  a question.

The work goes in two phases. Phase 1 is the manager in memory: kinds,
records, turns, questions, commands and events. Phase 2 is the store and the
resume. Each phase has its tests. The release that carries it needs a
performance study, because it changes `.c` files.

## 13. Open questions

1. **The name.** `C_TASK_MANAGER` says the role: it creates, runs, keeps and
   ends tasks. Other names: `C_TASKS`, `C_TASK_SERVICE`.
2. **A job that waits for the other tasks of its group.** A deploy center
   updates its own agent after every other node of the group, because its
   agent restarts under it. A generic key, for example `"after_group": true`,
   makes the job wait until it is the last live task of its group. The other
   way is to leave this to the kind. The proposal is the generic key, done as a
   job of the manager, as a turn is.
3. **Two live tasks for the same thing.** Two `update-node` tasks for the same
   node at the same time are a mistake. The proposal: a kind can declare
   `"unique_by": ["node"]`, and `create-task` refuses a second live task with
   the same values.
4. **Who answers.** One permission for `answer-task`, or a role in each
   question.
5. **How long the history stays.** The topic is small (some records per task),
   but it grows for ever. The retention of timeranger2
   (`DESIGN-retention.md`) can delete the files older than a number of days.
6. **The default of `ended_since`** in `list-tasks`: 7 days.
