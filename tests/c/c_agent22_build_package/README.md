# c_agent22_build_package test

Runs the real agent22 (`yunos/c/yuno_agent22/build/yuneta_agent22`) in a
sandbox, with the control center of
[`c_agent22_write_tty`](../c_agent22_write_tty/README.md)
(`control_center.py`). The test sends `build-package` and
`build-package-status`. A deploy center uses these two commands to have a
node that builds from source make its package at a tag. Then it takes the
package with `list-built-packages` and `read-built-package`. The test also
sends `check-projects` and `check-projects-status`, which say what the
registered projects of the node have against their remotes.

`sandbox.sh` makes the node of the sandbox. It runs in user, mount, network
and pid namespaces of its own:

- A tmpfs on `/yuneta`, and the passwd, group, hosts and os-release of the
  test (`ID=testos`, `VERSION_ID="1.0"`).
- A real git repository. `origin` is a bare repository with three tags,
  made from the version of the `agent22` under test (`--version`, say
  7.32.13): `TAG_BASE` is that version, `TAG_OLD` (`1.0.0`) is older, and
  `TAG_NEXT` (7.32.14) is newer. `TAG_OLD` and `TAG_BASE` are on the first
  commit, and the sources are a clone of it at `TAG_BASE`. `TAG_NEXT`
  changes the `VERSION` of `configure-libs.sh` from 1.0 to 1.1. The
  repository has a submodule, `sub`: `TAG_BASE` has its commit `one`, and
  `TAG_NEXT` its commit `two`.
- A fake `configure-libs.sh`. Like the real one, it sets
  `MAKEFLAGS=-j$(nproc)`. It writes `MAKEFLAGS` and the bounds of the
  network that it gets from the job in the log.
- A fake `yunetas`. Its `package` makes a package of the target
  `testos-1.0` with its `.sha256`, and writes the command line of the job
  that runs it. Its `build` builds nothing. Its `config diff` answers 0
  when `.config` is the release configuration, and 1 when it is not.

- Nine registered projects, `proj1` to `proj9`, one for each case of
  `check-projects`. Most of them are real git repositories with a remote of
  their own.

The test runs two phases at the same time, each in its sandbox. In the first phase the node builds from source.
The json of agent22 sets `"Agent22.build_jobs": 3` and
`"Agent22.build_net_timeout": 3`. In the second phase the
node is a development machine (`"Agent22.development_machine": true`).

## What it pins

1. Before any job, `build-package-status` says `idle`. These lines are
   refused with the reason `bad-tag`: no tag, `tag=7..32`,
   `tag=v7.32.10`. These lines are refused with `bad-parameter`:
   `jobs=300`, and `lines=0` of the status.
2. `build-package tag=TAG_NEXT` starts the job as a daemon and answers at
   once, with its `job_id` and its `pid`. The command line of the job is
   `/bin/bash /yuneta/agent/build-package/job.sh`: nothing that the
   operator gave. While the job runs:
   - `build-package` and `upgrade-agent` are refused with `busy`.
   - `build-package-status` says `running` at step 5, `package`.

   Then the job is `done` at step 6, `projects`. It checked out the tag
   (a detached HEAD), built the external libraries (1.1), and ran
   `yunetas package -y -j 3`, `yunetas build proj1 -j 3` and
   `yunetas build proj2 -j 3`. The status gives the
   package with the size, mtime and sha256 that `list-built-packages`
   gives.
   In step 2 the job ran `pipx upgrade yunetas` (a fake `pipx`: it moves
   the fake CLI from 1.0.0 to 1.0.1). The status gives `cli_version` 1.0.1
   and `tag_cli_version` 1.0.2, the `__version__` of
   `utils/python/tui_yunetas` at `TAG_NEXT`. The log has the WARNING that
   the CLI is older than the one of the tag. A job with a `pipx` that fails
   ends `done`, with the WARNING *"pipx upgrade yunetas failed (exit 1)"*
   in its log. `TAG_BASE` names no CLI: its `tag_cli_version` is empty.
   A registered project that does not build does not end the job. The job ends
   `done`, with its package and the other project built, and `projects_failed`
   names the project: `build-failed`, or `no-directory` when its directory is
   not there. Up to 7.37.1 the job ended `failed` with `step-failed`.

   `check-projects` answers at once, and a second one is refused with `busy`
   while its job runs. `check-projects-status` says `idle` before any job.
   Then it gives the projects in the order of the registry:

   | Project | What the status says |
   |---------|----------------------|
   | `proj1` | 1 commit ahead, 1 behind, and `dirty` |
   | `proj2` | the same commit as its remote |
   | `proj3` | `no-directory` |
   | `proj4` | `not-a-repository` |
   | `proj5` | `detached-head` |
   | `proj6` | `no-upstream` |
   | `proj7` | `fetch-failed`, with no password of the URL |
   | `proj8`, `proj9` | `fetch-timeout`, in the 3 s of `build_net_timeout` |

   The job changes nothing in the work tree of `proj1`. A registry that is not
   JSON ends the job `failed` with `bad-registry`, and a job that died is
   `job-lost`.
3. Each failure ends the job with its reason and step:

   | Case | Reason | Step |
   |------|--------|------|
   | `tag=999.9.9` | `unknown-tag` | 2 |
   | an untracked file in the tree | `dirty-tree` | 1 |
   | a `.config` that is not the release one | `config-not-release` | 3 |
   | `yunetas package` fails when it compiles (exits 3) | `step-failed`, `exit_code` 3 | 5 |
   | `yunetas package` fails in the builder of the package (exits 4) | `step-failed`, `exit_code` 4 | 5 |
   | a `yunetas package` that does not tell (exits 1, CLI up to 1.8.2) | `step-failed`, `exit_code` 1 | 5 |
   | a status that says `running`, with no lock and no process | `job-lost` | 2 |

   `failed_part` is `compile`, `package` or empty in the three cases of step 5,
   and `error_line` is the first error of the log of the step: the one of the
   compiler and not the one of `make` after it, with its quotes in ASCII. With
   `package` it is the first error of the builder, not a line of the build before it. When
   the log has none, it is what the job says. A job that ends well has both
   empty.

   A commit on main after the tag does not stop a job: `tag=TAG_NEXT` ends
   `done`, at the tag. A tag older than `agent22` is refused before any job
   starts: `tag=TAG_OLD` answers -1 with the reason `older-tag` and the
   `running_version` of `agent22`. The tag of its own version builds:
   `tag=TAG_BASE` ends `done`, with the tree at `TAG_BASE` and its external
   libraries (1.0) built again. Up to 7.32.13 an older tag built too, and
   the node went back to the agents and the web server of that tag at its
   next restart.

   `jobs=6` runs with 3 jobs (`build_jobs`), and `jobs=2` with 2. Up to
   7.32.13 a command was able to ask for more than `build_jobs`. The fake
   `configure-libs.sh` compiles with `MAKEFLAGS=-j3`: the job sets
   `OMP_NUM_THREADS` to the jobs, and `nproc` gives it. It gets
   `GIT_HTTP_LOW_SPEED_LIMIT=1000` and `GIT_HTTP_LOW_SPEED_TIME=120`. pip
   keeps its own limit of 15 s for each read. Up to 7.32.13
   `configure-libs.sh` used every core, and its git had no bound. The agents
   of the test have umask 022, as in a node. The fake `yunetas` and
   `configure-libs.sh` say the umask that they get, 002, and the fake `pipx`
   says 022. The group can write in the directory of the packages, and cannot
   write in the log directory of nginx. Up to 7.36.1 the job had 022. The fake
   `yunetas` reads its own `oom_score_adj`: 1000, the value that the job
   takes. A `git fetch` that hangs (the test points `origin` at an `ext::`
   transport that sleeps 60 s) ends the job in 3 s, `failed` at step 2 with
   `step-failed`, and its log says *"git fetch --tags did not end in 3 s
   (build_net_timeout of agent22)"*. Up to 7.32.13 the job waited for the
   fetch with no limit.

   The test puts `sub` at its old commit, as a job that stopped in step 2
   after the checkout leaves it. The next job ends `done`, and `sub` is at
   the commit of the tag. Up to 7.32.13 that job stopped with `dirty-tree`.
   A changed file in `sub` stops the job with `dirty-tree` at step 1, and
   so does a new file (`sub: ? stray` in the log). A stash in the tree and
   in `sub`, with `status.showStash` in the git configuration of the job,
   is no change: `git status --porcelain=v2` writes `# stash 1`, and the
   job ends `done`.

4. The refusals of `read-built-package` carry their reason:
   `not-a-package` for a file that is not there, and `bad-parameter` for
   `length=0`. An operator whose role is `agent22-read-built-packages`
   gets `no-permission` for `build-package` and `check-projects`. An operator
   whose role is `agent22-build-packages` runs `build-package-status` and
   `check-projects-status`, and gets
   `no-permission` for `list-built-packages`.
5. After `rm -rf kernel/`, the node runs from a package.
   `build-package`, `build-package-status` and `upgrade-agent` are refused
   with `package-node`. `check-projects` runs there too.
6. On a development machine, the card does not say it (7.34.39+). From
   7.32.10 to 7.34.38 it said `development_machine true`.
   `list-built-packages`, `read-built-package`, `build-package`,
   `build-package-status`, `check-projects` and `check-projects-status` are
   refused with `development-machine`.

In both phases the agent then ends in order (exit 0), with no *"system
memory not free"* and no ERROR in its log.

Run it by hand:

```bash
bash tests/c/c_agent22_build_package/run_test.sh yunos/c/yuno_agent22/build/yuneta_agent22
```

It takes about 2 minutes and 15 seconds. It exits 77 (skipped) when the machine cannot run it,
and says why.
