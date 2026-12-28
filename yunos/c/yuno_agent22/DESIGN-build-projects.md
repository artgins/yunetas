# Design: the yunos of the projects of a source node

Status: **a proposal, not started** (2026-12-28). It is the contract between `agent22` and a
deploy center.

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

`build-package` does not change. The SDK and the projects go up apart, so that the cause of a failure
is clear. Nothing here installs or restarts a yuno.

Each refusal is a result of -1 with its cause in `data.reason`, as in the other commands of
`agent22`. The four commands refuse with `no-permission`, `development-machine` and `package-node`.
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
| `busy` | Another job runs. `data.job` is `build-projects`, `build-package` or `check-projects` |
| `launch-failed` | The job did not start |

While this job runs, `build-package` and `check-projects` are refused with `busy`. `upgrade-agent` is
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
| `reason` | Empty, `no-directory`, `not-a-repository`, `bad-name`, `pull-failed`, `pull-timeout`, `init-failed`, `build-failed`, `no-yunos`, `copy-failed` |
| `detail` | The text of it, for a person |
| `log` | Of a project that failed: the last 40 lines of the command that failed. Empty list if not |

`pull-failed` covers a tree with changes, a detached HEAD, a branch with no upstream and a failure of
the network: `detail` says which one. `check-projects` tells them apart before.

No project declares the SDK that it needs. With an SDK that is too old, the project fails with
`build-failed`, and `log` has the error of the compiler.

## 3. `list-built-yunos`

`project` (string, empty by default: all) is the only parameter. A project with no copy is not an error: the
list is empty. It gives a list with the `manifest.json` of each project:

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
  example has only a part of its fields. It does not have the name of the project.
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

## 5. Why it is so

- **A copy for each project, and `project` in the commands.** The SDK and all the projects install in one directory,
  `outputs/yunos`. Two projects with a role in common overwrite each other there (`yunetas build` warns of it), and
  the last one built stays. The job copies the yunos of a project just after its build, so the copy is of that project.
- **A list and a read do not wait for a job.** `build-package` makes `outputs/` again from nothing. The copies are in
  `/yuneta/agent/build-projects/yunos/`, and it does not touch them.
- **The disk.** A static yuno has 30 to 40 MB. There is one copy for each project, and the job removes the ones of
  the projects that are not registered now.
- **The permissions are the ones that exist**, so no role of a node changes. But who has them can do more than
  before: `build-packages` brings and builds the last commit of a project, and `read-built-packages` reads its
  yunos, that can be of a closed project. The CHANGELOG must say it.

## 6. Tests

- The job, against a false `yunetas` and two repositories in a temporary directory: a pull that brings commits, one that is
  refused, a build that fails with a last copy that stays, two projects with a role in common, a project with no
  `yunos/build`, and a job that dies.
- The commands: each cause of refusal, `busy` in both directions, a copy that changes between two chunks, a role with
  `/` or `..`, and a link in the copy.
