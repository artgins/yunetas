(yunetas-cli)=
# The `yunetas` CLI

`yunetas` is the **management and build front-end** for the whole project. One
command drives the SDK build, the external-project workflow, and node
deployment — what used to be a handful of ad-hoc scripts and manual `cmake` /
`make` invocations. As the project has grown it has become the single entry
point an operator or developer reaches for first.

It is a Python tool, distributed on PyPI and installed with `pipx`:

```bash
pipx install yunetas            # first install
pipx install --force yunetas    # upgrade to the latest release
yunetas version                 # print the installed CLI version
```

> ℹ️ The PyPI package `yunetas` is the **management/build CLI**, *not* the C
> framework runtime. The runtime is the `.deb`, the `.rpm`, or a source build. The
> CLI drives that build and talks to the local agent. The two version
> independently. Source for the CLI lives in
> [`utils/python/tui_yunetas`](https://github.com/artgins/yunetas/tree/7.48.1/utils/python/tui_yunetas)
> (a git submodule). For development you can install it editable instead of
> from PyPI.

Most commands assume the build environment is sourced first — see
[Installation](installation.md) for the one-time setup (`yunetas menuconfig`,
`yunetas-env.sh`, building the external libraries):

```bash
source yunetas-env.sh
```

## Command map

| Area | Commands |
|------|----------|
| Build | `clone-sdk`, `pull`, `menuconfig`, `config`, `init`, `build`, `clean`, `test`, `package` |
| Projects | `clone-project`, `register-project`, `unregister-project`, `list-projects` |
| Deploy targets | `register-node`, `unregister-node`, `list-nodes` |
| Deploy | `sync`, `sync-binaries`, `sync-configs`, `upgrade-yunos`, `set-start-priorities` |
| Web pages | `publish-gui`, `rollback-gui`, `list-guis`, `delete-gui` ([Publishing a SPA](#yuneta-agent-gui)) |
| This node | `restart-agents`, `list-stored-packages`, `install-stored-package`, `node-marks` |
| Misc | `version` |

`yunetas --help` documents every command and option in full (since CLI 0.18.0).
A bare `yunetas` prints just the list, and `yunetas <command> --help` the detail
of one.

(cli-clone)=
## The sources of a package node

```bash
yunetas clone-sdk                         # the tag of the installed version
yunetas clone-sdk --main                  # origin/main, a node that follows the development
yunetas clone-sdk --url <url>             # another repository of the SDK (default: GitHub)
yunetas clone-project <url>...            # projects beside the SDK, registered
yunetas clone-project <url> --name myapp2 --projects-dir /srv/projects
```

The `.deb` and the `.rpm` make `/yuneta/development/yunetas` for their sparse
SDK, so `git clone` into it fails. `clone-sdk` (CLI 1.5.0+) puts the repository
into it: `git init`, the remote, `git fetch --tags`, `git checkout -f` of the tag
that `outputs/include/yuneta_version.h` names (or of `origin/main`), and the
submodules. `outputs/`, `outputs_ext/` and `.config` stay. When the fetch or the
checkout fails, the command removes the `.git` that it made, so it can run
again. When only the update of the submodules fails, the tree stays checked
out: run `git submodule update --init --recursive` again in the SDK.

The package gives that directory to the user `yuneta`, and git refuses a
directory of another user (*"detected dubious ownership"*). When you run the
command with your own user, it first adds the directory to `safe.directory` of
your git configuration (`git config --global`), and says so (CLI 1.8.2+). git then obeys
the `.git/config` of that directory when you use it, and `yuneta` can write that file.
If other people can log in as `yuneta`, run the command as `yuneta`.

After the checkout, `clone-sdk` lists the files of the package that the tag
does not have or that differ from it (`git status --short`). When the tag is
the version of the package, the list is empty. With a tag, HEAD is detached,
and `yunetas pull` refuses a detached HEAD: run `git checkout main` before the
first pull.

A checkout is skipped and left as it is. A directory that holds files and is
not a sparse SDK is refused. The command exits with `1` when it refuses or
fails. It builds nothing, and ends with what to run:

```text
Next, as the user that owns the SDK:
    cd /yuneta/development/yunetas
    ./install-dependencies.sh    # without sudo: it calls sudo for dnf or apt
    source yunetas-env.sh && ./set_compiler.sh
    (cd kernel/c/linux-ext-libs && ./extrae.sh && ./configure-libs.sh)
    yunetas init && yunetas build
    yunetas restart-agents
```

The full recipe is in
[Turn a package node into a source node](installation.md#package-to-source).

`clone-project` clones each url into `/yuneta/development/projects/<name>`,
with its submodules, and registers it. `--projects-dir` changes the directory,
and `--name` the name (one url only). A directory that is already a clone of
that url is registered as it is, and a directory of another repository is
refused. A repository without `yunos/CMakeLists.txt` is cloned but not
registered, because the CLI cannot build it. The command ends with
`yunetas init <names>` and `yunetas build <names>`. It exits with `1` when a
url was not cloned or not registered, and it still clones and registers the
other urls. git does not ask for a password: give the node the credentials of
a private repository first (an ssh key, or `gh auth setup-git`).

## Update the sources

```bash
yunetas pull                  # the SDK and every registered project
yunetas pull myproject        # only that registered project (SDK skipped)
yunetas pull --sdk-only       # only the SDK
```

`pull` updates each repository from its upstream. It runs
`git pull --ff-only --recurse-submodules`, then
`git submodule update --init --recursive`. The second step is the one that a
bare `git pull` leaves undone: the pointers of the submodules move, and their
trees stay on the old commits. A pull never merges. It refuses a repository,
and changes nothing in it, in these cases:

- A tracked file has changes, in the repository or in a submodule.
- HEAD is detached. A node where `build-package` ran is at a tag: run
  `git checkout main` first.
- The branch has no upstream.
- A submodule is ahead of the commit that the repository records. A submodule
  that is behind is brought forward.

A directory that is not a git checkout is skipped. That is the case of the
sparse SDK of a node installed from the `.deb` or the `.rpm`, where only the
registered projects have sources. The command exits with `1` when it refused
or failed a repository.

`pull` builds nothing. It ends with what to run, in order: `./extrae.sh &&
./configure-libs.sh` when the external libraries are stale, `yunetas init` when
`YUNETA_VERSION` changed, then `yunetas build`. An example of its end:

```text
yunetas: updated: 3 commits, 244080a96..fc5b849de
myproject: up to date (b7ef6f6d0)

Next:
    yunetas init    # YUNETA_VERSION moved
    yunetas build
```

## Configure

```bash
yunetas menuconfig              # the menus of the Kconfig of the SDK, on its .config
yunetas menuconfig --defaults   # every option at its default, as the release packages
```

`menuconfig` runs from any directory: it opens the `Kconfig` and the `.config`
of `YUNETAS_BASE`. The menus are those of kconfiglib, a dependency of the CLI
since 1.3.0. Before, `menuconfig` was a separate `pipx install kconfiglib`, and
it had to run in the root of the SDK. `--defaults` writes what `alldefconfig`
writes, keeps the old file as `.config.old`, and needs no terminal. When the
`.config` changes, the command names each option that changed and says to run
`yunetas init`.

`init` gives cmake the compiler and the build type of the `.config`. It keeps a
copy of the `.config` it used in `kernel/c/gobj-c/build/yunetas-init.config`.
`build` and `test` compare the `.config` with that copy. When they differ, a
warning names each option, for example:

```text
WARNING: the .config changed after the last init:
    CONFIG_BUILD_TYPE_DEBUG: y now, n at the init
    CONFIG_BUILD_TYPE_RELWITHDEBINFO: n now, y at the init
The build directories still have the configuration of that init. Run 'yunetas init', then build again.
```

The warning starts after the first `init` with CLI 1.3.0 or newer. A
runtime-only node has no `Kconfig`, so `menuconfig` refuses to run there.

### With no menus (`yunetas config`)

For scripts and nodes, `yunetas config` (CLI 1.4.0+) does what the menus do,
one option at a time:

```bash
yunetas config show                         # the options away from their default
yunetas config show --all                   # every option
yunetas config set BUILD_TYPE_DEBUG=y DEBUG_TRACK_MEMORY=y
yunetas config defaults                     # every option at its default (.config.old kept)
yunetas config defaults -o /tmp/release.config   # the same, in another file
yunetas config diff                         # the .config against the release configuration
yunetas config diff --init                  # the .config against the one of the last init
```

`set` goes through kconfiglib, so the rules of the `Kconfig` apply: an option
of a choice selects it, and an option whose dependencies are off stays off. It
writes nothing when one option is refused or does not take its value, and it
names the reason:

```text
CONFIG_USE_COMPILER_GCC stays y, not n: it is one of a choice, set the one you want to y
Nothing was written.
```

`diff` names each option that differs and exits with `0` when the files are
the same, `1` when they differ, and `2` when it cannot tell. The
`build-package` job of agent22 uses it to make sure that `.config` is the
release configuration. The release workflow makes its `.config` with
`yunetas config defaults`.

## Build

```bash
yunetas init      # create build dirs; read compiler/build-type from .config
yunetas build     # make install: SDK + every registered project, in dep order
yunetas test      # build the SDK and the root build/, then ctest
yunetas clean     # make clean in the build dirs
```

`init` regenerates `yuneta_version.h` / `yuneta_config.h` and runs `cmake` in
each module's `build/`. `build` runs `make install` in dependency order.

`build` and `test` run `make -j<N>`, where `N` is the number of cores that the
process can use. `test` runs `ctest -j<N>` too, and writes the log of each run
to `build/<date>.j<N>.txt`. Compare the times of two runs only when they have
the same `N`:

```bash
yunetas build -j 4            # make -j4
yunetas test -j 4             # make -j4, then ctest -j4
yunetas test --serial         # ctest runs one test after the other
yunetas test --clean          # make clean in the root build/ first
```

On an SDK older than 7.26.3, `test` runs ctest serially, because the suite of
that SDK does not pass in parallel.

**Re-run `init`:**

- the first time after cloning, and
- any time `.config` changes (compiler, build type, enabled modules).

By default these act on the **SDK plus every registered project**. Narrow the
scope with positional names or `--sdk-only`:

```bash
yunetas build myproject       # only that registered project (SDK skipped)
yunetas build --sdk-only      # only the SDK
```

## External projects

You can register projects, for example an app repo, so that the SDK build is immediately
followed by theirs. The registry is machine-local user state
(`~/.yuneta/projects.json`), kept outside the source tree.

```bash
yunetas register-project /path/to/project   # must contain yunos/CMakeLists.txt
yunetas list-projects
yunetas unregister-project <name>
```

Once registered, `init` / `build` / `clean` / `pull` process the SDK first,
then each project. Pass names to restrict to specific projects, or `--sdk-only`
to skip them. To clone a project and register it in one step, use
[`yunetas clone-project`](#cli-clone).

## Deploy

Deploy is **two steps: push the artifacts, then promote them.** The deploy
subcommands run the agent tools that ship inside the CLI package
(`yunetas.agent_tools`). They talk to the local agent over `ycommand`, or to a
[registered node](#cli-deploy-targets) with `--node`.

Each deploy command exits with `1` when a push failed, or when a restart that
the command did failed. A script can use that exit code.

> 📘 **New to deploying?** Read
> [Deploying yunos step by step](deploying-yunos.md) first — a scenario-driven
> guide (hot-patch, version bump, config-only, new yuno, rollback) with the
> exact commands for each case. This section is the command reference.

```bash
# 1. Push binaries AND configs together (recommended)
yunetas sync -n               # = sync-binaries + sync-configs, dry-run
yunetas sync                  # for real

# 2. Promote the freshly pushed releases to primary and restart
yunetas upgrade-yunos -n      # preview the agent commands
yunetas upgrade-yunos         # snapshot -> find-new-yunos -> deactivate-snap
```

Push both artifact kinds with **`sync`**, not one at a time: a binary bump must
never ship without its matching config bump. A new fail-closed runtime (TLS
verify-by-default) against a stale no-CA config is exactly what breaks OIDC
login. `sync` couples the steps so neither is forgotten, and aborts before the
configs pass if the binaries push fails (no half-deploy). Shared arguments
(`-n` dry-run, `-a` all, OAuth2 options…) are forwarded to both underlying
tools. For a tool-specific flag, use the individual command:

```bash
yunetas sync-binaries -n      # outputs/yunos vs the local agent
yunetas sync-binaries -n --role gate_x       # only that role (repeatable)
yunetas sync-configs -n       # each project's yunos/batches/<host>/, auto-matched to local realms
yunetas sync-configs -n --host my.host.com   # or target one batches dir explicitly
```

Give `--role` when you changed one yuno: without it, `sync-binaries` also
proposes every other binary that differs by a few bytes from the node's,
because your SDK is newer than the node's (since CLI 0.23.0). A role you
name that has no local build is an error (exit 2), not "Everything is up to
date" (since CLI 0.23.3).

`sync-configs` (and the configs pass of `sync`) walks the registered projects.
Without `--host` it queries the local agent (`*list-realms`) and syncs every
`batches/<host>/` whose name is a realm_id the agent manages — a node running
several realms deploys all the relevant ones in one pass (a batches dir is
named after its realm_id, the deploy FQDN). If the agent cannot be reached it
uses a single hostname match instead.

A node that only has the package of the SDK often has no registered project.
There, `sync` says first that it pushes no configs. Then it pushes only the
binaries (CLI 1.8.0+). Up to CLI 1.7.9 it exited with `1` and pushed nothing. To
push both, give the directory of the configs:

```bash
yunetas sync                                  # no project: only the binaries
yunetas sync --batches-dir /path/to/ops-repo  # the binaries, then its configs
```

`sync-configs` with no registered project and no `--batches-dir` is an error,
and so is `sync --host <host>`. Both ask for configs that are not there.

`upgrade-yunos` takes an optional rollback snapshot (idempotent by name,
default `pre-upgrade-<YYYYMMDD>`, `--no-snap` to skip. If a snap is already
active it reuses that one instead of shooting another), lists the new yuno rows
`find-new-yunos` creates and asks for confirmation (`--yes` to skip),
registers them (`find-new-yunos create=1`), then runs `deactivate-snap` — which
triggers the agent's `restart_nodes()`. It promotes the newest release of every yuno, and restarts only the
yunos whose launch changed (since 7.28.11). The other ones go on running.

With `--check-after N` (CLI 1.7.3, SDK 7.34.40), it then waits `N` seconds and
asks the agent whether the deploy went well (see
[Checking that a deploy went well](#yuneta-agent-check-yunos)). Each yuno that
is not ok is printed with its verdict, and the exit code is 1:

```bash
yunetas upgrade-yunos -y --check-after 30
```

From SDK 7.44.0 the agent also knows how a yuno ended. A yuno that is
`not running` or `restarted` has a second line, with its end and its last
ERROR (CLI 1.8.1):

```text
   7 gate^one (example.com): not running, release - (expected 1.2.0-7.44.0), restarts 0
      exited with code 0. Its last error: TLS server without its TLS context: exiting
```

The errors before it are in `end_errors` of `check-yunos`
([Why a yuno does not run](#yuneta-agent-yuno-end)). A yuno built with an older
SDK has no second line.

An agent of SDK 7.38.0 also says whether its restart goes on. The CLI (1.7.9)
waits for its end, 15 minutes at most, and then counts the `N` seconds.

From SDK 7.38.0 the agent refuses the promotion when a yuno that it has to
restart says that it is busy
([A busy yuno is not stopped](#yuneta-agent-busy)). It then restarts nothing, and the exit code is 1.
The new rows stay registered. Run the command again when the yuno ends its work.
To restart it now, and lose its work (CLI 1.7.9):

```bash
yunetas upgrade-yunos -y --ignore-busy
```

The exit code is 1 too when the CLI cannot make the check: `ycommand` got no
answer, or the agent refused the command. The CLI says so. Up to CLI 1.7.7 the
exit code was 0 there. An agent older than SDK 7.34.40 has no `check-yunos`.
The CLI says so, and the exit code is 0.

### Resuming a half-applied upgrade

The deploy is **idempotent**: re-running `sync` then `upgrade-yunos` after a run
that pushed the artifacts but never promoted them, for example when `deactivate-snap` was
not reached) finishes the job instead of failing. When the binaries, configs and
yuno rows from the prior run are already on the agent, its create commands answer
`... already exists` — and that is treated as a benign already-present state, not
an error (since CLI 0.11.1):

- `sync-binaries` / `sync-configs` report such a row as `ALREADY PRESENT`
  (yellow) and count it as ok, not a red `FAILED`.
- `upgrade-yunos` does **not** abort when `find-new-yunos create=1` answers
  "already exists" — it falls through to `deactivate-snap`, the step that
  promotes the new releases. (Before 0.11.1 it aborted *before* the
  restart, and the operator had to run `deactivate-snap` by hand.)
- Since SDK 7.25.5 the agent itself tells these rows apart: `find-new-yunos`
  lists a registered-but-not-promoted row as
  `already registered, pending promotion (deactivate-snap): create-yuno id=...`,
  and `find-new-yunos create=1` skips it instead of answering "already
  exists". The preview is still not empty, so `upgrade-yunos` still goes on
  to `deactivate-snap`.
- Since CLI 0.19.4 `upgrade-yunos` lists those rows apart from the new ones,
  prints `N created, M already registered` after `create=1`, and skips
  `create=1` when every row is already registered (0.19.3 counted every row
  of the preview as created). For example, `1 created, 1 already registered.`
  Get it with `pipx upgrade yunetas`.

A genuine (non-idempotent) error still fails closed, and the agent's comments are
printed so a mixed result stays visible. So the safe recovery from any
interrupted upgrade is to run `yunetas sync && yunetas upgrade-yunos` again.

For a same-version **hot-patch** (no `APP_VERSION` bump) you can skip
`upgrade-yunos`: `sync-binaries` stops each rebuilt yuno, overwrites its
binary and starts it again (`--no-restart` to skip that).

A config is applied in one of two ways:

- **Same version, new content** (`UPDATE`): the yuno reads the config when it
  starts. `sync-configs -r` restarts the yunos that use it.
- **New version** (`BUMP`): a yuno runs the config version of its own row, and
  only `find-new-yunos create=1` + `deactivate-snap` change that row. A restart
  does not apply a `BUMP`, so `-r` does not restart these yunos. Run
  `yunetas upgrade-yunos` (since CLI 0.22.0. Before, `-r` restarted the yuno
  on the old version).

### Start priorities

`set-start-priorities` sets the `start_priority` of each yuno (its launch tier,
`0..9`) from its role. The agent starts the yunos in ascending order and stops
them in descending order. Run it once per node: a version bump keeps the tier
of each yuno.

```bash
yunetas set-start-priorities -n                         # show the plan, write nothing
yunetas set-start-priorities -a                         # apply without asking
yunetas set-start-priorities --rule 'scheduler_app=8'    # add a rule for an app role
yunetas set-start-priorities -n --node prod             # a registered node
```

The deploy tools are documented under [Tools](tools.md):
[`sync_binaries.py`](tools/sync_binaries.md),
[`sync_configs.py`](tools/sync_configs.md),
[`set_start_priorities.py`](tools/set_start_priorities.md).

(cli-restart-agents)=
## The agents of this node

`restart-agents` restarts `yuneta_agent` and `yuneta_agent22` of the node on
which it runs, for any reason, and starts an agent that does not run (since
CLI 1.6.0):

```bash
yunetas restart-agents -n     # show the state of both agents and the plan
yunetas restart-agents        # ask, then restart
```

```text
  yuneta_agent     main   runs the binary on disk  in its systemd unit
  yuneta_agent22   spare  NOT RUNNING: it will be started  has a systemd unit
== yuneta_agent22 ==
>> sudo -n systemctl start yuneta_agent22
== yuneta_agent ==
>> sudo -n systemctl restart yuneta_agent
```

There are two usual reasons to restart the agents:

- A build from source installed new binaries in `/yuneta/agent`, while the old
  processes go on running the old binary. `yunetas build` then ends with a
  warning, and `-n` shows `STALE: a restart gives <version>`.
- You changed the configuration of an agent (`/yuneta/agent/yuneta_agent.json`,
  `yuneta_agent22.json`). An agent reads it only when it starts.

The command does these steps, in this order:

1. If the spare does not run, it starts the spare first. The spare is the way
   into a node whose main agent does not come up.
2. It restarts the main agent, or starts it if it does not run. Then it checks
   that the main agent runs the binary on disk and answers a command.
3. Only then does it restart the spare, unless step 1 started it. If step 2
   failed, the spare stays as it is.

If a build replaced the binary that runs, the command first keeps that binary
as `/yuneta/agent/backups/<agent>`. After the restart, that binary exists
nowhere else. There is one copy for each agent, and the next restart replaces
it. A development machine (`"Agent22.development_machine": true` in the json
of agent22) keeps no copy. An agent that runs the binary on disk gets no copy.
Up to CLI 1.6.1 the copy was `/yuneta/agent/<agent>.bak-running-<date>`,
beside the agents, one more at each restart.

If the spare does not start, the command does not touch the main agent and
exits 1. With no spare, a main agent that does not come up leaves the node
with no agent at all. To accept that risk, restart the main agent alone:

```bash
yunetas restart-agents --without-spare   # the main agent although the spare does not start
```

The command still exits 1 then, because the spare does not run.

An agent that runs in its systemd unit is restarted with `sudo -n systemctl
restart <unit>`. An agent that runs outside its unit (as on a development
machine) is restarted with `--stop` and its own command line again: a
`systemctl restart` there starts a second agent, which exits "already
running" and leaves the old one. An agent that does not run is started with
`sudo -n systemctl start <unit>`. On a node with no unit, it is started with
`--start` and `/yuneta/agent/<agent>.json`.

Run the command as the user of the agents, or as your own user when both
agents run in their systemd units (CLI 1.8.2+). A developer builds with their
own user, and the units of the package run the agents as `yuneta`. The command
then uses `sudo`, which asks for your password on a terminal, to read which
binary each agent runs, to keep a copy of it and to restart the unit. The
agents run as `yuneta` again. An agent that runs outside its unit is restarted
only by its own user, because it runs as the user that starts it. For the same
reason, a start with `--start` is refused to root.

When the user `yuneta` runs the command, `sudo` must let it restart the units. If the
administrator permits only these commands, nothing asks for a password (CLI 1.8.3+). Example of
`/etc/sudoers.d/yuneta-agents`:

```text
yuneta ALL=(root) NOPASSWD: /usr/bin/systemctl restart yuneta_agent, \
    /usr/bin/systemctl restart yuneta_agent22, \
    /usr/bin/systemctl start yuneta_agent, \
    /usr/bin/systemctl start yuneta_agent22
```

An agent restarted or started outside its unit does not inherit the
credentials of the operator (`YUNETA_OAUTH_PASSW`,
`YUNETA_OAUTH_CLIENT_SECRET`, `YUNETA_OAUTH_JWT`). Otherwise they stay in the
agent and in every yuno that it launches.

The restart is never automatic after a build. The release suite builds on a
node in a worktree of its own, and an automatic restart then loads that build
into the node's agents.

Up to CLI 1.5.1 the command restarted only an agent that ran a replaced
binary, and said "Nothing to do" for the others. It also exited 1 when the
main agent did not run, and refused to restart the main agent while the spare
did not run.

(cli-package)=
## The package of this machine

`yunetas package` makes the `.deb` or the `.rpm` of the machine on which it
runs (since CLI 1.0.9). Run it as `yuneta`, on a machine that builds the SDK
from source, with the environment of `yunetas-env.sh`:

```bash
cd /yuneta/development/yunetas
git checkout 7.32.6 && git submodule update --init --recursive
yunetas package -n      # check the tree and show the plan, build nothing
yunetas package         # ask, build the SDK from scratch, make the package
```

The package goes to `packages/deb/dist/` (or `packages/rpm/dist/`), with
its `.sha256` beside it:

```text
yuneta-agent-7.32.6-1-amd64-debian-12.deb
yuneta-agent-7.32.6-1-amd64-debian-12.deb.sha256
```

A deploy center takes the package from the node through the control center,
with the commands `list-built-packages` and `read-built-package` of
`agent22` (7.32.9+). See
[Taking a package of a source node](#agent22-built-packages). The deploy
center can also have the node run this command at a tag, with
`build-package` of `agent22` (7.32.10+). See
[Building a package on a source node](#agent22-build-package).

:::{warning}
Do not upload a package of this command to a GitHub release for a target
that the release workflow builds (Debian 13 for the `.deb`, Rocky 9 for the
`.rpm`). `install.sh` takes the package of its own target first, so on that
target it installs your package and not the one of the workflow.
:::

### The checks

A version and release (`7.32.6-1`) does not identify a build. Between two
tags the numbers do not change, but the code does. Also, the `.config` of
the machine goes into the package, and a development `.config` has
`CONFIG_DEBUG_TRACK_MEMORY` on. So the command refuses to start, and builds
nothing, in these cases:

- `HEAD` is not the tag of `YUNETA_VERSION`.
- `git status --porcelain` shows a change or a file that git does not track.
- `.config` is not the release configuration. The release configuration
  gives each symbol its default value, as `alldefconfig` does in the release
  workflow.
- The external libraries are not those of `configure-libs.sh`.
- The disk does not have about two times the size of the payload: the
  staging tree of the builder, then the package.

It shows each problem, for example:

```text
Not packaged:
  - .config is not the release configuration (alldefconfig):
        CONFIG_DEBUG_TRACK_MEMORY: y here, n in the release
      To use the release configuration, in /yuneta/development/yunetas: cp .config ~/yunetas.config.mine && yunetas menuconfig --defaults (keep the copy out of the tree: a file there makes the tree not clean, and the package is refused)
```

Since CLI 1.3.0 the command makes the release configuration in its own
process, with the kconfiglib that comes with the CLI. It does not look for the
`alldefconfig` script in the PATH.

### What it does

1. It does what `yunetas init --sdk-only` and `yunetas build --sdk-only` do.
   `outputs/` and each build directory of the SDK are made again.
2. It runs the builder of `packages/` for the arch of the machine:
   `AMD64.sh`, `RISCV64.sh` or `ARMhf.sh` for the `.deb`, `x86_64.sh`,
   `aarch64.sh` or `riscv64.sh` for the `.rpm`.
3. It adds the target to the name of the package, and writes the
   `.sha256` in the format of `sha256sum`, with no directory.
4. It removes the staging trees of the builder for that arch. Each one is
   hundreds of MB.
5. It keeps the newest `--keep` packages of the target in `dist/` (2 by
   default), each with its `.sha256`, and removes the older ones.
6. It copies the package, with its `.sha256`, to the store of packages of
   the node, `/yuneta/agent/packages` (CLI 1.7.0+). The store keeps it and
   the package of the version installed. A development machine
   (`Agent22.development_machine`) gets no copy.

The target is the `ID` and `VERSION_ID` of `/etc/os-release`. The identity
card of `agent22` carries the same two values, in `os`. The packages of the
release workflow have the plain name (`yuneta-agent-7.32.6-1-amd64.deb`).
So a package of this command and a package of the workflow do not replace
each other on a GitHub release. `install.sh` looks for the package of the
target of its machine first, then for the plain name.

When `dist/` already has a package of the same version and release, the
command makes nothing and exits 0. Two packages of one version and release
have different bytes, and a sha256 that an operator copied matches only one
of them. When `dist/` has a
package of that version and release with the builder's own name (one made
by hand with `AMD64.sh`), the command refuses. Keep that package, or move it
out of `dist/` to make a new one.

The exit code says what failed (since the CLI 1.8.3):

| Exit code | What failed |
|---|---|
| 0 | Nothing. |
| 1 | A check, the name of the package, or its copy to the store. |
| 3 | The build of the SDK. |
| 4 | The builder of the package. |

After the command:
- `outputs/` holds the SDK only. Build the registered projects again
  (`yunetas build <project>`) before you push their yunos from this machine.
- The build installed the agents in `/yuneta/agent`.
  [`yunetas restart-agents`](#cli-restart-agents) starts them.

(cli-stored-packages)=
## The store of packages of this node

Each node keeps the `yuneta-agent` packages that it can install in
`/yuneta/agent/packages` (CLI 1.7.0+). A deploy center uploads them there
through `agent22`, and `yunetas package` copies there the package that it
makes. Run these commands on the node, as the user that owns the agents:

```bash
yunetas list-stored-packages                                    # the store, newest first
yunetas install-stored-package yuneta-agent-7.34.18-1-amd64.deb  # install one of them
yunetas install-stored-package /tmp/yuneta-agent-7.34.18-1-amd64.deb   # store a file, then install it
yunetas install-stored-package -n <name>                        # show what it would install
```

`install-stored-package` writes the name and the sha256 of the package in
`/yuneta/agent/install-package/` and runs `sudo -n
/usr/libexec/yuneta/install-package start`, as the command of `agent22` does.
The program of the package copies the package from the store, checks its
sha256 and installs it in a transient systemd unit. Its postinst restarts the
main agent, and then `agent22`. The command prints the unit. Follow it with
`sudo journalctl -u <unit> -f`. The result is in
`/var/lib/yuneta/install-package/result`.

With a path, the command shows the version and the sha256 of the file and
asks first. It puts the file in the store only after a "yes". A "no" leaves
the store as it was. Up to CLI 1.7.7 the file was already in the store, and
the old packages were gone.

When a package comes in, the store keeps it and the package of the version
installed, and removes the others. On a node that builds from source the
command refuses, as the preinst of the package does, unless the node has
the mark `allow-package-over-source` ([The marks of this node](#cli-node-marks)). The page
[`yuneta_agent22`](yunos/yuneta_agent22.md#agent22-stored-packages) gives the
commands of `agent22` and the depth.

(cli-node-marks)=
## The marks of this node

A mark changes what the packages, the agents and the CLI do on one node, and
you set it by hand. `yunetas node-marks` (CLI 1.7.1+) shows them, sets them
and resets them:

```bash
yunetas node-marks show                                  # each mark, its state, where it lives
yunetas node-marks set allow-package-over-source         # asks first (-y asks nothing)
yunetas node-marks reset development-machine -n          # say what changes, change nothing
```

| Mark | Where it lives | What it changes |
|------|----------------|-----------------|
| `allow-package-over-source` | `/etc/yuneta/allow-package-over-source`, a file of root. The CLI writes it and removes it with `sudo -n`. | The package installs on a node that builds from source: its preinst and `install-stored-package` refuse it without the mark. Then rebuild everything, the external libraries first ([installation guide](installation.md)). |
| `development-machine` | `"Agent22.development_machine": true` in the `"global"` of `/yuneta/agent/yuneta_agent22.json`, the key in any case. | `agent22` gives no packages, `upgrade-agent` and `restart-agents` keep no copy of an old agent, and `yunetas package` copies nothing into the store. `agent22` reads it when it starts: run `yunetas restart-agents` after a change. |

Without `sudo`, `set allow-package-over-source` says the command to run as
root. A mark that is already in the state asked changes nothing.

(cli-deploy-targets)=
## Deploy targets

A **node** is a registered deploy target, so a remote push is `--node <name>`
instead of a url plus four OAuth2 flags:

```bash
yunetas register-node prod --url wss://myhost:1993 \
    --issuer https://auth.example.com/realms/r --client-id myhost --user-id me
yunetas register-node prod --ssh yuneta@myhost   # or: tunnel to its local agent
yunetas list-nodes
yunetas sync --node prod
```

The registry (`~/.yuneta/nodes.json`, mode 600) stores **where** a node is and
**which identity** you present — never a credential. Pass the secret at call
time via `$YUNETA_OAUTH_PASSW`, `$YUNETA_OAUTH_CLIENT_SECRET` or
`$YUNETA_OAUTH_JWT`:

```bash
export YUNETA_OAUTH_PASSW="$(secret-tool lookup service yunetacontrol user me@example.com)"
yunetas sync -n --node prod
yunetas upgrade-yunos --node prod
```

The CLI never puts the password or the client secret on a command line, where
every local user can read them with `ps` (since CLI 0.22.0). The deploy tools
read them from the environment and log in once. The `ycommand` calls of the
CLI itself, for example in `upgrade-yunos`, also log in once and send only the
token.

A token lives some minutes (5 by default in Keycloak), and a command can take
longer, for example `publish-gui` on a slow line. From CLI 1.7.8 the CLI and
the tools log in again before a call when the token has less than 30 seconds
left. If that login fails, they say so and go on with the token that they
have. They do not renew a `$YUNETA_OAUTH_JWT`, because only its owner can.

The issuer must be an `https://` url, because the password goes to it. The CLI
refuses an `http://` url, also when the discovery document or a redirect gives
it. It takes `http://` only for an IdP on this machine:

```bash
yunetas register-node lab --url wss://lab:1993 \
    --issuer http://localhost:8080/realms/test --client-id lab --user-id me
```

### A node reached over SSH

A node registered with `--ssh` needs no OAuth2. The agent listens on the
loopback of the node (`ws://127.0.0.1:1991`) and takes whoever connects there
for the local user `yuneta`, so the SSH login is the credential. The CLI
forwards a local port to it for the time of the command:

```bash
yunetas register-node edge --ssh yuneta@myhost    # --agent-port N if it is not 1991
yunetas sync -n --node edge
# Tunnelling yuneta@myhost:1991 -> 127.0.0.1:41873
#   (ssh -N -L 127.0.0.1:41873:127.0.0.1:1991 -- yuneta@myhost)

# A node registered with --url AND --ssh uses the url; --tunnel forces the SSH way:
yunetas upgrade-yunos --node prod --tunnel
```

The target is `host` or `user@host` (a `Host` of your `ssh_config` works). One
that starts with `-`, or has a blank or a control character, is refused, at
`register-node` and each time the tunnel opens (since CLI 1.1.1. Before, `ssh`
read such a target as an option). The forward names `127.0.0.1` as its bind
address, so `GatewayPorts` of your `ssh_config` cannot open it to the network.

:::{warning}
Use `--ssh` only on a machine that is yours alone. The tunnel brings the
loopback of the node to a TCP port of your machine, with no credential on it.
While a command runs:

- any local account of your machine can connect to that port (it shows in
  `ps`) and command the agent of the node as `yuneta`.
- the port is chosen and released before `ssh` binds it, so another local
  account can bind it first and receive the configs and binaries the CLI
  sends.

On a workstation shared with other accounts, register the node with
`--url wss://...` and log in with OAuth2.
:::

A credential that a yuno needs, such as the SMTP password of an emailsender,
goes in its config file like any other value, and `sync-configs` pushes the file
as it is. (CLI 0.16.0-0.19.x kept such values out of the file, as
`"__SECRET__"` placeholders filled from `~/.yuneta/secrets/<node>/`. 0.20.0
removed that: a push from anything but `sync-configs` registered the
placeholder itself.)

```json
{
    "__version__": "3",
    "__description__": "v3: the SMTP password is back in the file",
    "global": {
        "Emailsender.url": "smtps://smtp.example.com:465",
        "Emailsender.username": "no-reply@example.com",
        "Emailsender.password": "the-password",
        "Emailsender.from": "no-reply@example.com"
    }
}
```

## Misc

```bash
yunetas version               # installed CLI version; on stderr, the checkout's and PyPI's
```

At the end of a command, the CLI says on stderr when a newer `yunetas` exists:

```text
yunetas 1.2.1 is on PyPI (installed 1.2.0): pipx upgrade yunetas
```

It compares the installed version with the CLI of the SDK checkout
(`utils/python/tui_yunetas`) and with the last release on PyPI. It asks PyPI at
most once a day, with a timeout of 3 s for the whole question (the DNS too), and
keeps the answer in `~/.yuneta/cli-version-check.json`. When it cannot write
that file, it does not ask at the end of a command. When PyPI does not answer,
the notice says nothing. The CLI never upgrades itself. Set `YUNETAS_NO_VERSION_CHECK=1` to
turn the notice off. `yunetas version` prints only the version on stdout. Then
it asks PyPI and says on stderr what each place has, or why PyPI did not
answer.

## See also

- [Installation](installation.md) — prerequisites and the one-time build setup.
- [Activate the environment](#activate-environment) — `yunetas-env.sh`, in every shell.
- [Tools](tools.md) — the agent tools that the deploy commands run.
- [`ycommand`](utilities/ycommand.md) — the control-plane client used to talk
  to a running yuno.
