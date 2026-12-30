# Design: the yunos of the projects of a source node, and the tests of its SDK

Status: **for SDK 7.43.0** (2026-12-28). It is the contract between `agent22` and a deploy center.

A deploy center can build and take the package of a source node (`build-package`,
`read-built-package`). It cannot do it with the yunos of the projects that are registered in that
node, and no package has them. Four commands of `agent22` add it:

| Command | What it does | Permission |
|---|---|---|
| `build-projects` | Starts a job: pulls and builds the projects, and keeps a copy of their yunos | `build-packages` |
| `build-projects-status` | How that job goes | `build-packages` |
| `list-built-yunos` | The yunos of the copies | `read-built-packages` |
| `read-built-yuno` | A chunk of one of them | `read-built-packages` |

```bash
build-projects projects=myapp,otherapp pull=1
build-projects-status lines=40
list-built-yunos project=myapp
read-built-yuno project=myapp role=db_history offset=0
```

Two more run the tests of the SDK in a source node: `test-sdk` and `test-sdk-status`, in
[section 5](#5-test-sdk-and-test-sdk-status).

`build-package` does not change. The SDK and the projects go up apart, so that the cause of a failure
is clear. Nothing here installs or restarts a yuno.

Each refusal is a result of -1 with its cause in `data.reason`, as in the other commands of
`agent22`. The six commands refuse with `no-permission`, `development-machine` and `package-node`.
The tables below give the other causes.

## 1. `build-projects`

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| `projects` | string | empty | Names of the registry (`yunetas list-projects`), with commas and no blanks. Empty: all of them |
| `pull` | boolean | 1 | 0: build what is on the disk |
| `jobs` | integer | 0 | As in `build-package`: never more than `build_jobs` of the `agent22` |

It answers at once:

```json
{"job_id": "20261228T101500Z", "pid": 12345, "state": "running",
 "projects": ["myapp", "otherapp"], "pull": true, "jobs": 8}
```

| `reason` | When |
|---|---|
| `bad-parameter` | `jobs` is not 0 to 256 |
| `bad-registry` | `~/.yuneta/projects.json` cannot be read |
| `no-projects` | No project is registered |
| `unknown-project` | A name is not registered. `data.unknown` has those names, and `data.registered` the ones of the registry. Nothing starts |
| `busy` | Another job runs. `data.job` is `build-projects`, `build-package`, `check-projects` or `test-sdk` |
| `launch-failed` | The job did not start |

While this job runs, `build-package`, `check-projects` and `test-sdk` are refused with `busy`. `upgrade-agent` is
not: the job does not touch the agents.

For each project, in the order of the registry:

1. `pull`: `yunetas pull <project>` (`--ff-only`). If it fails, the project ends here: it is not built.
2. `init`: `yunetas init <project>`, only if the project has no `yunos/build` directory.
3. `build`: `yunetas build <project>`.
4. `copy`: the yunos that the project installs go to its copy, with their `manifest.json`. The new
   copy replaces the old one whole.

A project that fails keeps its last copy, and the next ones go on.

## 2. `build-projects-status`

`lines` (integer, 40 by default, 1 to 1000) is how many lines of the end of the log it gives. It has no cause
of refusal of its own but `bad-parameter`.

| Field | Values |
|---|---|
| `state` | `idle` (no job ran), `running`, `done`, `failed` |
| `reason` | Empty, or why the JOB failed: `bad-registry`, `stopped`, `job-lost`, `job-error` |
| `detail` | The text of it, for a person |
| `job_id`, `pid`, `started_at`, `ended_at` | As in `build-package-status` |
| `pull`, `jobs` | What was asked |
| `sdk_version`, `sdk_commit` | The SDK that the projects build with, `"7.42.4"` and its commit |
| `projects` | One dict for each project of the job, also the ones that wait |
| `log` | The last lines of the log of the job, a list of strings |

A job is `done` also when a project failed. Read `state` of each project:

| Field of a project | Values |
|---|---|
| `name`, `path` | Of the registry |
| `state` | `waiting`, `running`, `done`, `failed` |
| `step` | Empty, `pull`, `init`, `build`, `copy`: where it is, or where it failed |
| `pull` | Empty (not yet), `not_asked`, `updated`, `up_to_date`, `failed` |
| `build` | Empty (not yet), `done`, `failed`, `not_done` |
| `branch` | The branch, empty with a detached HEAD |
| `commit_before`, `commit_after` | Commits of HEAD, whole. The same one if nothing came |
| `commits` | How many commits came, or `null` if it is not known |
| `yunos` | How many yunos the copy has, 0 until it is made |
| `reason` | Empty, `no-directory`, `not-a-repository`, `bad-name`, `pull-failed`, `pull-timeout`, `init-failed`, `build-failed`, `no-yunos`, `copy-failed`, `stopped` |
| `detail` | The text of it, for a person |
| `log` | Of a project that failed: the last 40 lines of the command that failed. Empty list if not |

`pull-failed` covers a tree with changes, a detached HEAD, a branch with no upstream and a failure of
the network: `detail` says which one. `check-projects` tells them apart before.

A project that was running when the job got a signal is `failed`, `stopped`. The ones after it stay `waiting`. When the job dies with
no signal that it can take (`job-lost`: a reboot, a `kill -9`), its project stays `running`: read `state` of the job first.

No project declares the SDK that it needs. With an SDK that is too old, the project fails with
`build-failed`, and `log` has the error of the compiler.

## 3. `list-built-yunos`

`project` (string, empty by default: all) is the only parameter. A project with no copy is not an error: the
list is empty. It gives a list with the `manifest.json` of each project, sorted by name:

```json
[{
    "project": "myapp",
    "job_id": "20261228T101500Z",
    "built_at": "2026-12-28T10:19:40Z",
    "branch": "main",
    "commit": "a07a7989d85324cef64764c7bced128a70d0e29f",
    "dirty": false,
    "sdk_version": "7.42.4",
    "sdk_commit": "199279a387f382909cf34df1fa66e7131831c36b",
    "machine": "x86_64",
    "target": "debian-12",
    "yunos": [{
        "role": "db_history",
        "size": 38215680,
        "mtime": 1798453180,
        "sha256": "<64 hex digits>",
        "print_role": {
            "role": "db_history",
            "version": "2.4.1-7.42.4",
            "yuneta_version": "7.42.4",
            "description": "...",
            "tags": [],
            "required_services": [],
            "public_services": [],
            "build": {
                "static": true,
                "project_commit": "a07a7989d85324cef64764c7bced128a70d0e29f",
                "project_dirty": false
            }
        }
    }]
}]
```

- `role` is the name of the file. `print_role` is all that `<yuno> --print-role` writes, with no change: the
  example has only a part of its fields. It is `null` for a file that does not answer with a json. It does not have the name of the project.
- `commit` and `dirty` are of the tree of the project when its build ended. `print_role.build` has the ones
  that the link wrote in that yuno. They can be older, because `make` does not link again a yuno with no
  change. For the same reason a yuno linked with changes not committed says `project_dirty: true` also after
  the commit of those changes. To link it again: `yunetas clean <project>` in the node, and `build-projects`.
- `machine` is the one of `uname -m`, and `target` is `<ID>-<VERSION_ID>` of the os-release. **A static yuno runs in any
  Linux of the same `machine`**, whatever its `target` is. Only a yuno that is not static needs the same `target`.
- Only regular files that the project installs in `outputs/yunos` are here.
- The job writes the manifest. `agent22` runs no yuno and computes no sha256 to answer.

## 4. `read-built-yuno`

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| `project`, `role` | string | | As `list-built-yunos` gives them. Names, not paths |
| `offset` | integer | 0 | The first byte |
| `length` | integer | 8388608 | 8 MiB at most |
| `sha256` | string | empty | The one of the manifest. With it, a copy that changed is refused |

```json
{"project": "myapp", "role": "db_history", "offset": 0, "length": 8388608,
 "size": 38215680, "mtime": 1798453180, "sha256": "<64 hex digits>", "eof": false,
 "content64": "..."}
```

| `reason` | When |
|---|---|
| `bad-parameter` | A bad `offset`, `length` or `sha256` |
| `not-a-yuno` | `list-built-yunos` does not give that project and role |
| `changed` | The copy has another sha256 than the one asked. List again, and start at 0 |
| `busy` | The link still holds 8 MiB or more to send: ask for a chunk after the answer of the one before |
| `read-failed` | The file cannot be read |

Give `sha256` in each chunk. Then a file never mixes two copies, and there is nothing to compare between
chunks. Compute the sha256 of the whole file at the end, as with a package.

## 5. `test-sdk` and `test-sdk-status`

`test-sdk` runs `yunetas test` in a source node: it builds the tests, and runs them. Its permission is
`build-packages`.

```bash
test-sdk jobs=4
test-sdk-status lines=40
test-sdk-status test=timeranger2/test_compress lines=200
```

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| `jobs` | integer | 0 | Jobs of make and of ctest, never more than `build_jobs` of the `agent22`. 0: `build_jobs`, and when that is 0 too, half of the cores |
| `serial` | boolean | 0 | 1: one test after another. `jobs` stays for make |

It answers at once `{"job_id", "pid", "state": "running", "jobs", "serial"}`, or it refuses with `bad-parameter`,
`busy` (`data.job`) or `launch-failed`. While it runs, `build-package`, `build-projects` and `check-projects` are
refused with `busy`. `upgrade-agent`, `restart-agent` and `set-leaf` are refused too, but only until the tests start.

**The job tests the SDK that the node has, and installs no other one.** `yunetas test` installs the SDK of the tree before
the tests, the agents on disk too. So the job compares first: the tree must have no changes, and its commit must be the one of
the two agents on disk (`sdk_commit` of their `--print-role`). If not, the job fails with `dirty-tree` or `other-sdk`, and
nothing changes. That is the case of a tree where a person did a `git pull` after the last `build-package`.

`test-sdk-status` gives:

| Field | Values |
|---|---|
| `state` | `idle`, `running`, `done`, `failed`. **`done` with `failed` over 0 is a job that ended, with tests that failed** |
| `reason` | Empty, or why the JOB failed: `dirty-tree`, `other-sdk`, `build-failed`, `no-tests`, `stopped`, `job-lost`, `job-error` |
| `detail` | The text of it, for a person. Of a job that is `done`, its counts in one line |
| `job_id`, `pid`, `started_at`, `ended_at`, `jobs`, `serial` | As in the other jobs |
| `sdk_version`, `sdk_commit` | The SDK under test |
| `step` | Empty, `check`, `build`, `test` |
| `build` | Empty (not yet), `done`, `failed` |
| `total`, `passed`, `failed`, `skipped` | Counts of tests. They grow while the tests run. `total` is 0 until the first one ends |
| `failed_tests` | A list of `{"name": "timeranger2/test_compress", "result": "failed", "seconds": 1.25}`. `result` is `failed`, `timeout` or `not-run` |
| `log` | The last `lines` lines of the log of the job. With `test`, the last lines of the output of that test |

`test` is a name of `failed_tests`. Another name is refused with `unknown-test`.

A job that ends in the middle of the tests (`stopped`, `job-lost`) keeps the counts and the `failed_tests` that it had. Then
`passed`, `failed` and `skipped` add up to less than `total`.

What it does to a node that works:

- The job runs with a niceness of 10 and an `oom_score_adj` of 1000, as `build-package`. The yunos go first, and when the memory
  ends the kernel ends the tests.
- The tests listen on fixed ports, nearly all of `127.0.0.1`. Two benchmarks listen for some seconds on every address (2222 and
  2223). `python3 scripts/check_test_ports.py --list` gives the ports. If a yuno of the node listens on one of them, a test fails,
  and a test can connect to that yuno. On 2026-12-28 no yuno of the source nodes had one of them. Look at it again when a realm
  gets new ports: `ss -ltn`.
- The tests of the agent run in network, mount and process namespaces of their own.
- The tests write in the home of the user of the agents and in `/tmp`, not in the stores of the yunos. They need some GB of disk.
- A test with a time limit can fail in a machine with a high load. Run it again alone before you look for a defect.

## 6. `build-projects-stop` and `test-sdk-stop` (7.43.1+)

Each one stops the job of its command. It has no parameters, and its permission is `build-packages`.

```bash
build-projects-stop
test-sdk-stop
```

It answers at once `{"job_id", "pid", "state": "running"}`: the job is asked to stop, and it did not end yet. Ask with the `-status`
command until `state` is `failed` and `reason` is `stopped`. It is `done` if the job ended first. That takes 25 seconds at most. A second stop meanwhile does no harm. Until
the job ends, the other jobs are refused with `busy`.

| `reason` | When |
|---|---|
| `not-running` | No job of that command runs: none ran, or the last one ended |
| `starting` | The job started an instant ago, and it cannot take the stop yet. Send it again |
| `stop-failed` | The signal cannot be sent. The log of `agent22` says why |

What a stop leaves:

- **Nothing of the job goes on.** The job sends a SIGTERM to all the processes that it launched, also the ones that left its session, and
  a SIGKILL to the ones that live after 10 seconds. A test that gets the SIGKILL can leave its files in `/tmp`.
- `build-projects`: the project that was running is `failed`, `stopped`, and it keeps its last copy. The ones before it have their new
  copy, and the ones after it stay `waiting`.
- `test-sdk`: the counts and the `failed_tests` that it had. **The two agents on disk stay whole.** While the job builds, it keeps the ones
  that it found. If an agent on disk is not the one of the tree when the build ends before its time (a stop, a failure, a full disk), it
  puts the one that it kept in its place. A job that somebody kills (SIGKILL, a power cut) puts nothing back: the next `test-sdk`
  does it when it starts, only for an agent that does not answer to `--print-role`. After a power cut nobody does it before that.
  It is a limit: it needs a cut in the seconds of the install, in a node that builds from source, and such a node has SSH. The rest of the SDK can be half installed: the next `yunetas build`, `build-package` or `test-sdk`
  installs it again.

`build-package` has no stop: it makes `outputs/` again from nothing, and a node with a half of it can build no project.

## 7. Why it is so

- **A copy for each project, and `project` in the commands.** The SDK and all the projects install in one directory,
  `outputs/yunos`. Two projects with a role in common overwrite each other there (`yunetas build` warns of it), and
  the last one built stays. The job copies the yunos of a project just after its build, so the copy is of that project.
- **A list and a read do not wait for a job.** `build-package` makes `outputs/` again from nothing. The copies are in
  `/yuneta/agent/build-projects/yunos/`, and it does not touch them.
- **The disk.** A static yuno has 30 to 40 MB. There is one copy for each project, and the job removes the ones of
  the projects that are not registered now.
- **The permissions are the ones that exist**, so no role of a node changes. But who has them can do more than
  before: `build-packages` brings and builds the last commit of a project, and `read-built-packages` reads its
  yunos, that can be of a closed project. The CHANGELOG says it.
- **One job for the two commands.** `src/source_node_job.py` is the job of `build-projects` and of `test-sdk`. `agent22` carries it
  in its binary and writes it in the directory of the job, as it does with the one of `check-projects`.
- **Half of the cores for the tests.** A suite takes the machine for many minutes, and the yunos of the node work meanwhile.

## 8. Tests

`tests/c/c_agent22_source_node` runs the real `agent22` in a sandbox, with real git repositories and a false `yunetas`. Its
`run_test.sh` says what it makes sure of.
