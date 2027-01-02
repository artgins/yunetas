(yuno-yuneta_agent22)=
# `yuneta_agent22`

A minimal **second agent** — a redundant remote entry point for the control
center. Every node runs it next to the primary [`yuneta_agent`](yuneta_agent.md).
The init scripts deliberately leave `agent22` alive when stopping the node, so
a remote operator is never stranded if the primary agent is down or being
upgraded (the two agents upgrade each other, never both at once).

It runs in its own systemd unit, `yuneta_agent22.service`: `sudo systemctl
restart yuneta_agent22` (or `sudo service yuneta_agent22 restart`) restarts it
alone. How the two units are started, stopped and deployed is in
[`yuneta_agent`: starting and stopping it](#yuneta-agent-systemd).

## Control-center link

Like the primary agent, `agent22` dials the control center when the node has an
owner, but on its **own** endpoint — `__output_url__` defaults to
`yunetacontrol.ovh:1989` (port **1989**, vs the primary agent's `…com:1988`):

```
tcps://<machine>.<node_owner>.yunetacontrol.ovh:1989
```

When `node_owner` is empty or is not in the configuration, `agent22` says it
with an ERROR, takes `none` and goes on with no link, as the primary agent does.
Up to 7.44.5 it ended, and the node had no second agent.

It trusts only the control center's own certificate, as the primary agent does
(see [`controlcenter`](controlcenter.md)). Up to 7.30.3 the port was **1995**.

(agent22-runtime-from)=
### The origin of the runtime of the node

`agent22` looks at the disk of the node to know the origin of its runtime.
The runtime is the libraries, the agents and the yunos that the node runs.
The node is of one of two kinds:

| The node | The test | What upgrades its agent |
|---|---|---|
| builds from source | `/yuneta/development/yunetas` holds `kernel/` and `.git`. This is the test of the preinst of the package. | [`upgrade-agent`](#agent22-upgrade-agent) |
| runs what its package installed | the same directory has no `kernel/` or no `.git`. | [`install-package`](#agent22-install-package) |

`agent22` does the test at each command that depends on it, whoever sends
the command. So `install-package` and `install-stored-package` refuse a node
that builds from source, and `upgrade-agent`, `list-built-packages`,
`read-built-package`, `build-package` and `build-package-status` refuse a
package node. `build-projects`, `list-built-yunos`, `read-built-yuno`,
`test-sdk` and their status commands refuse it too. `check-projects` takes
both kinds (see
[Reasons of a refusal](#agent22-refusal-reasons)).

The package database does not show the difference. Each node that runs the
agents has the package installed, and a node that builds from source has it
too (see [A source node keeps its package](#source-node-keeps-package)).

The identity card of `agent22` does not say the kind of the node (7.34.39+).
The deploy center keeps the kind of each node in its own treedb: root (it
builds from source), leaf (it runs packages) or development machine. From
7.32.6 to 7.34.38 the card said it too, in the keys `runtime_from` and
`development_machine`. The control center shows the card with
`list-agents expand=1`:

```bash
ycommand --url=wss://<control center>:1997 <login options> -c 'list-agents expand=1'
```

This is a part of the card of a node:

```json
{
    "id": "16b087c8-46c2-8d38-8928-ea7a11521ec6",
    "yuno_role": "yuneta_agent22",
    "os": {
        "id": "debian",
        "version_id": "13",
        "pretty_name": "Debian GNU/Linux 13 (trixie)"
    }
}
```

(agent22-development-machine)=
### A development machine

A development machine is the computer of a developer. It builds from source,
but it gives no packages to a deploy center (7.32.10+): its tree and its
system change while the developer works. Mark it in the json file of
`agent22`, `/yuneta/agent/yuneta_agent22.json`, and then start `agent22`
again:

```json
"global": {
    "Agent22.development_machine": true
}
```

The `yunetas` CLI 1.7.1+ writes that key, and `yunetas node-marks show`
says whether the node has it:

```bash
yunetas node-marks set development-machine     # then: yunetas restart-agents
yunetas node-marks reset development-machine
```

The card of the node does not say it (7.34.39+). From 7.32.10 to 7.34.38 it
had the key `development_machine`. The deploy center marks a development
machine in its own treedb and leaves it out of its sources of packages. On a
development machine, `list-built-packages`,
`read-built-package`, `build-package`, `build-package-status`,
`check-projects`, `check-projects-status`, `build-projects`,
`build-projects-status`, `list-built-yunos`, `read-built-yuno`, `test-sdk`,
`test-sdk-status` and the two `-stop` commands refuse, with the reason
`development-machine` (see
[Reasons of a refusal](#agent22-refusal-reasons)). The default is false.

## Commands

These are the commands of a deploy center. The ones of the consoles are in the next section, and `help` lists all of
them. Who can run each one is in [Permissions](#agent22-permissions).

| Command | Parameters | Description |
|---------|------------|-------------|
| `upgrade-agent` | `content64` | Replace the binary of the main agent and restart it ([Upgrading the main agent](#agent22-upgrade-agent)) |
| `restart-agent` | — | Restart the main agent with the binary that is on the disk ([Restarting the main agent](#agent22-restart-agent)) |
| `set-leaf` | `command_authz`, `users`, `roles` | Close or open the node for a deploy center ([Closing a leaf](#agent22-set-leaf)) |
| `install-package` | `url`, `sha256` | Install a `yuneta-agent` package on a package node ([Installing a package](#agent22-install-package)) |
| `install-package-status` | `lines` | How the last `install-package` or `install-stored-package` went |
| `list-stored-packages` | — | The packages of the store of the node ([The store of packages](#agent22-stored-packages)) |
| `upload-package` | `file`, `size`, `sha256`, `offset`, `content64` | Upload a package into the store, chunk by chunk |
| `install-stored-package` | `file`, `sha256` | Install a package of the store |
| `list-built-packages` | — | The packages that `yunetas package` made on a source node ([Taking a package of a source node](#agent22-built-packages)) |
| `read-built-package` | `file`, `offset`, `length` | A chunk of one of them, in base64 |
| `build-package` | `tag`, `jobs` | Build the package of a source node at a tag ([Building a package on a source node](#agent22-build-package)) |
| `build-package-status` | `lines` | How the last `build-package` goes |
| `check-projects` | — | Ask each registered project what it has against its remote ([The registered projects of a node](#agent22-check-projects)) |
| `check-projects-status` | — | The projects of the last `check-projects` |
| `build-projects` | `projects`, `pull`, `jobs` | Update and build the registered projects of a source node, and keep a copy of their yunos ([The yunos of the registered projects](#agent22-build-projects)) |
| `build-projects-status` | `lines` | How the last `build-projects` goes |
| `build-projects-stop` | — | Stop the `build-projects` job that runs (7.43.1+) |
| `list-built-yunos` | `project` | The yunos of those copies |
| `read-built-yuno` | `project`, `role`, `offset`, `length`, `sha256` | A chunk of one of them, in base64 |
| `test-sdk` | `jobs`, `serial` | Run the test suite of the SDK of a source node ([The tests of the SDK](#agent22-test-sdk)) |
| `test-sdk-status` | `lines`, `test` | How the last `test-sdk` goes |
| `test-sdk-stop` | — | Stop the `test-sdk` job that runs (7.43.1+) |
| `list-directory` | `path` | The entries of a directory of the node ([The files of the node](#agent22-read-files)) |
| `read-file-chunk` | `path`, `offset`, `length` | A chunk of a file of the node, in base64 |

## Remote consoles (PTY)

`agent22`'s distinctive feature is a remote **console** facility built on a PTY
([`C_PTY`](#gclass-c-pty), `forkpty`). The control center can open an interactive console on the
node and stream keystrokes/output to it:

| Command | Parameters | Description |
|---------|------------|-------------|
| `open-console` | `name`, … | Open a PTY console |
| `write-tty` | `name`, `content64` | Write (base64) data to a console's tty |
| `list-consoles` | — | List open consoles |
| `close-console` | `name` | Close a console |

A `write-tty` that cannot be written is refused, and the link to the control
center stays up:

- A `name` that is no open console (a key typed right after the console
  closed), or a service that is not a console (`__yuno__`, `agent22`), logs
  one WARNING (*"console not found"*, *"not a console"*). The requester gets
  `EV_TTY_CLOSE` with that `name`, so its terminal can close.
- A `write-tty` without `content64` logs one WARNING (*"content64 required"*)
  and is dropped.
- A `write-tty` of an operator without the permission `open-console`
  (7.32.5+) logs one WARNING (*"write-tty refused: no permission to
  open-console"*, with the `username`). The requester gets `EV_TTY_CLOSE`
  with that `name`, and the console goes on for its other routes. See
  [Permissions](#agent22-permissions).

```text
write-tty name=nosuch content64=YQ==      -> EV_TTY_CLOSE {"name": "nosuch"}
write-tty name=__yuno__ content64=YQ==    -> EV_TTY_CLOSE {"name": "__yuno__"}
```

Up to 7.30.26 a console not found and a missing `content64` were an ERROR and
an `EV_DROP` of the whole link to the control center. A service that is no
console was sent the write: `__yuno__` answered *"Event NOT DEFINED in
state"* with a stack, and `agent22` wrote to itself. The primary agent does
the same since this version (see [`yuneta_agent`](yuneta_agent.md)).

### A control center that does not read

A console has **flow control**, as the primary agent's (see
[`yuneta_agent`](yuneta_agent.md), *Consoles*). When the link to the control
center has `console_pause_tx_queue` messages or more waiting (default `256`,
and a message carries up to 1 KB of output, about 2 KB on the wire), or
`console_pause_tx_bytes` bytes or more (default `1048576`, the link's
`cur_tx_bytes`), the console stops reading its terminal: its process waits on its write, and nothing is lost. It reads
again when the link has sent everything, or when the link drops its
connection (what it had waiting goes with it). The link is the only route of
`agent22`'s consoles, and the one that opened them, so it freezes nobody
else: a console waits for it as long as the control center is away, with no
deadline.

`console_max_tx_queue` (default `8192`) and `console_max_tx_bytes` (default
`33554432`, 32 MB) stay as a hard bound whatever paused the console (they
matter only with flow control off): over either the console is closed, with
ONE WARNING *"console output not taken by its session, console closed for
it"* (with `tx_queue` and `tx_bytes`). `0` turns any of the four attributes
off:

```json
{
    "global": {
        "agent22.console_pause_tx_queue": 256,
        "agent22.console_pause_tx_bytes": 1048576,
        "agent22.console_max_tx_queue": 8192,
        "agent22.console_max_tx_bytes": 33554432
    }
}
```

The route of a console keeps only what routes its events back of the
request that opened it: the stack of its hops (`ievent_gate_stack`) and its
`__msg_type__`. Any other key of the request's `__md_iev__` (a marker of the
control center) does not return with the console's events. Before the fix
the whole `__md_iev__` was kept and copied into every chunk of output, and
the bounds counted messages only: a request padded with 1 MB made every
chunk of 1 KB a message of 1 MB, and 256 of them took `agent22` from 11 to
264 MB.

Up to 7.30.26 there was neither: a control center that did not read its link
grew `agent22` with all the output of its consoles (some 50 MB/s with `yes`)
until it aborted. Test: `tests/c/c_agent22_write_tty` (8 s of `yes` with the
link not read: `agent22` stays flat, and the console goes on when the link is
read again. The same with the request padded with 1 MB: under +25 MB, and
frames of output of 2 KB when the padding is not in a hop).

```{danger}
`write-tty` / consoles are a real backdoor (an interactive shell on the node).
Use Yuneta only on private networks, or over encrypted **and** authenticated
public links.
```

(agent22-upgrade-agent)=
## Upgrading the main agent

`agent22` replaces the binary of the main agent and restarts it (7.31.27+).
Send the command through the control center to the `agent22` of the node:

```bash
ycommand --url=wss://<control center>:1997 <login options> -w 120 \
  -c 'command-agent agent_id=<node> cmd2agent="upgrade-agent content64=$$(/yuneta/agent/yuneta_agent)"'
```

`ycommand` reads the file and sends it in base64. Give `-w` enough seconds
for the binary to arrive, or the answer is lost. A 36 MB binary takes some
20 seconds.

| Parameter | Type | Description |
|-----------|------|-------------|
| `content64` | string | The new `yuneta_agent` binary in base64. |

The command does these steps:

1. It writes the binary as `/yuneta/agent/upgrade/yuneta_agent`.
2. It runs the binary with `--print-role`. If the role is not
   `yuneta_agent`, it deletes the binary and refuses the command. The
   binary has `timeout_print_role` milliseconds to answer (default 10000,
   0 for no limit: `"agent22.timeout_print_role": 30000` in the `global` of
   the config). Over it the binary is killed, the log gets an ERROR
   *"Command killed: it did not end in its time"*, and the command is
   refused as for a binary of another role. Up to 7.33.0 `agent22` waited
   for the binary as long as it ran, and answered nobody meanwhile. The
   binary that runs (step 3) is asked its version with the same limit.
3. It copies the binary that runs from `/proc/<MainPID>/exe` of
   `yuneta_agent.service` to `/yuneta/agent/upgrade/running/yuneta_agent`.
   It reads the old version from that copy (7.31.28+).
4. It keeps that copy as `/yuneta/agent/backups/yuneta_agent`. There is
   one copy, and the next upgrade replaces it. The copy keeps the name of
   its role, because a yuno runs only under that name. When the version
   that runs is the new version, the copy holds the release before it and
   stays as it is. A development machine (`Agent22.development_machine`)
   keeps no copy. Up to 7.34.15 the copy was
   `yuneta_agent.bak-pre-<new version>`, beside the agents, one more at each
   upgrade.
5. It renames the new binary over `/yuneta/agent/yuneta_agent`.
6. It restarts `yuneta_agent.service` with `sudo -n systemctl restart
   --no-block`.

The answer comes before the main agent is back:

```text
yuneta_agent22^node1: yuneta_agent 7.31.26 -> 7.31.27, the one that
runs kept as /yuneta/agent/backups/yuneta_agent; restart of
yuneta_agent.service queued
```

The data of the answer has `old_version`, `old_from` (`running` or `disk`),
`new_version`, `backup`, `backup_was_there` and `restart`. On a development
machine `backup` is empty. `backup_was_there` is true when the copy of the
release before stayed as it was.

A build on the node replaces `/yuneta/agent/yuneta_agent` while the agent
runs. So the file on disk can be the new binary already, and only
`/proc/<MainPID>/exe` is the binary that runs. Up to 7.31.27 the command
kept the file on disk and read the old version from it. After a build, the
backup was the new binary, and the answer said `7.31.27 -> 7.31.27`.

If the main agent runs outside its unit, or the copy fails, the command
keeps the file on disk as before (a hard link). It logs a WARNING, and the
answer says `the one on disk (NOT the one that runs: see the log)`.

The yunos of the node do not restart. The unit stops only the main agent.

Each step has a reason:

- A yuno does not run under a name that is not its role. So the new binary
  keeps the name `yuneta_agent`, in its own directory. That directory is on
  the same file system as `/yuneta/agent`, so the `rename()` is atomic. At no
  time is the node without a binary.
- A binary that runs cannot be written to (`ETXTBSY`), but it can be
  renamed over. The running agent keeps its old binary until the restart.
- The package installs `/etc/sudoers.d/90-yuneta`, so `sudo -n` works for
  the user `yuneta`. The restart stays inside the unit, so systemd and the
  next boot see the agent.
- If the main agent runs outside its unit, `agent22` does not restart it.
  The answer says so, and the binary on disk is the new one.

The command refuses a node that runs from a package. It uses the test of the
preinst of the package: `/yuneta/development/yunetas` has `kernel/` and
`.git`. On a package node, the agent comes in the package. Then the package
database tells the truth about the node.

The permission is `upgrade-agent`. The role `root` has every permission,
and the role `agent22-upgrade-agent` has only this one (see
[Permissions](#agent22-permissions)).

Before 7.31.27, the answer to a large `content64` did not arrive. Each
answer carried the whole command line back, and the control center dropped
the client (see [`msg_iev_stack_command_line()`](#msg_iev_stack_command_line)).

The build of a source node also puts the new `agent22` on disk, and
`upgrade-agent` does not restart it. When the main agent answers again,
send `restart-agent22` to the main agent (7.34.19+, see
[`yuneta_agent`](#yuneta-agent-restart-agent22)). Up to 7.34.18 no command
restarted `agent22` there, and it kept its old version.

(agent22-restart-agent)=
## Restarting the main agent (`restart-agent`)

`restart-agent` restarts the main agent in its unit with the binary on
disk, or starts the main agent when it does not run (7.34.21+). It uploads
nothing. Send the command through the control center to the `agent22` of
the node:

```bash
ycommand --url=wss://<control center>:1997 <login options> \
  -c 'command-agent agent_id=<node> cmd2agent="restart-agent"'
#   yuneta_agent22^node1: restart of yuneta_agent.service queued: it starts yuneta_agent 7.34.21
#   data: {"unit": "yuneta_agent.service", "version": "7.34.21", "was_running": true}
```

Send it only while the main agent is not the agent that carries your
session. Never restart the two agents at the same time.

Use it on a node whose binary on disk is already the one that the main
agent must run. For example:

- The json file of the main agent changed.
- The user `yuneta` got a new group. A process keeps the groups that it
  started with, so the agent and the yunos that it starts get the group only
  after a restart. On 2026-12-14 `yuneta` got the group `adm` on a node, so
  that `webstats` reads `fail2ban.log`, and nothing restarted the agent.
- The main agent runs an older binary than the one on disk. The build of a
  source node puts both agents on disk and restarts neither of them.

`upgrade-agent` also restarts the main agent, but it uploads a binary
first. Up to 7.34.20 that was the only command of `agent22` that restarted
the main agent. The main agent restarts `agent22` with `restart-agent22`
(see [`yuneta_agent`](#yuneta-agent-restart-agent22)).

The command takes no parameters. It does these steps:

1. It refuses the command while a `build-package` job runs. The job holds
   `/yuneta/agent/build-package/lock`, and it replaces the agents on disk.
2. It runs `/yuneta/agent/yuneta_agent --print-role`, with the limit
   `timeout_print_role`. If the binary does not say the role
   `yuneta_agent`, the command refuses. The version that the binary says is
   the `version` of the answer.
3. It reads the main process of `yuneta_agent.service` (`systemctl show -p
   MainPID`). If the unit does not run the main agent, but a main agent
   runs, the command refuses. `agent22` knows that a main agent runs from
   the pid that the agent writes at its start, in
   `/yuneta/realms/agent/yuneta_agent.pid`, and from the command line of
   that pid.
4. It runs `sudo -n systemctl restart --no-block yuneta_agent.service`. A
   restart starts a unit that does not run.

The answer comes before the main agent is back. The yunos keep running,
because the unit stops only the agent (`KillMode=process`). `was_running`
is false when the unit did not run the main agent: then the comment says
*"the main agent did not run: start of yuneta_agent.service queued"*.

A refusal has the result -1 and a `reason` in its data:

| `reason` | When | What to do |
|----------|------|------------|
| `no-permission` | The operator does not have the permission `restart-agent`. | Link the user to the role `agent22-restart-agent` (see [Permissions](#agent22-permissions)). |
| `busy` | A `build-package` job runs. | Ask again when `build-package-status` says that the job ended. |
| `build-lock-error` | `agent22` cannot read the lock of `build-package`. | Read the log of `agent22`. |
| `not-agent` | `/yuneta/agent/yuneta_agent` is not there, or it does not say the role `yuneta_agent`. | Put a main agent binary there. |
| `outside-unit` | A main agent runs, and its unit does not run it: somebody started it with `--start` in a shell. A start of the unit meets that agent and fails. | Stop it with `--stop`, then start the unit. |
| `restart-failed` | `sudo -n systemctl restart` failed: `yuneta` cannot use `sudo`, or the node has no unit. | Read the log of `agent22`. |

The command refuses no kind of node: a package node and a source node take
it alike. The test `test_c_agent22_restart_agent` pins each case.

(agent22-set-leaf)=
## Closing a leaf (`set-leaf`)

A deploy center closes a leaf with `set-leaf` (7.34.40+). The command turns
on the gate of the commands of the main agent and links the users that
command it, with no hand edit and no SSH (see
[A closed leaf](#yuneta-agent-closed-leaf)):

```bash
ycommand --url=wss://<control center>:1997 <login options> -w 20 -c \
    "command-agent agent_id=<node> cmd2agent='set-leaf command_authz=true users=[{\"id\":\"deployer@example.com\",\"roles\":[\"roles^agent-deploy^users\",\"roles^agent-read^users\"]}]'"
```

The control center gets this line:

```text
command-agent agent_id=<node> cmd2agent='set-leaf command_authz=true users=[{"id":"deployer@example.com","roles":["roles^agent-deploy^users","roles^agent-read^users"]}]'
```

The command parser reads a value in quotes up to the next quote of the
same kind, and it has no escapes. So put the value of `cmd2agent` in single
quotes, and write the json in it with no single quote and no blank. In the
shell line above, `\"` is the escape of the shell: it gives the control
center a plain `"`. `-w 20` waits for the answer of agent22. Without it,
`ycommand` ends after the control center sends the command, and the answer
is lost.

What it does, in this order:

1. It reads `/yuneta/agent/yuneta_agent.json` as plain json.
2. It sets `"yuno": {"enable_command_authz": true}` (or `false`), and adds
   the `users` and the `roles` given to the `Authz.initial_load` of
   `"global"`. The users and roles that are not given stay. A user given
   that the json has already keeps its entry: the roles given are added to
   its roles, and its other links stay (7.34.41+). A role given replaces
   the role of the same id.
3. It writes the file in one step: the old file stays as
   `yuneta_agent.json.pre-set-leaf` (a hard link to it), and a new temporary
   file is renamed over the json. Neither follows a symbolic link left at its
   name. The links and the gate go in the same write, so the users given can
   command the node when the gate takes effect.
4. It restarts the main agent as `restart-agent` does. The yunos go on, and
   the main agent takes the file at its start.

For example, the json declares a deployer with a role of `agent22`:

```json
{"id": "deployer@example.com", "roles": ["roles^agent22-set-leaf^users"]}
```

After `set-leaf` gives it `roles^agent-deploy^users`, the json declares:

```json
{"id": "deployer@example.com", "roles": ["roles^agent22-set-leaf^users", "roles^agent-deploy^users"]}
```

Up to 7.34.40, a user given replaced the whole entry. The json then lost
the other links of that user, for example the `root` of an administrator,
and `set-leaf` cannot give them back, because it links only the roles of a
leaf. The links stayed in the store, but they were not seeds any more. So a
command was able to cut them, and a new store did not have them.

`set-leaf command_authz=false` opens the node again. A seed link stays: the
store does not let anyone cut it while the json declares it.

If you deploy the json of the agents from a repository, copy the json of
the node into the repository after `set-leaf`. If you do not, the next
deploy writes the old json over it, and the gate opens again with no error.

A role that the store of the agent has already is not written again at a
restart: the seeds create what is missing and never rewrite a record. To
change the scope of a role, give it a new id, and link the users to the new
one. The exception is what the roles of a leaf grant (7.34.46+): the
main agent writes it from its binary at each start (see
[A closed leaf](#yuneta-agent-closed-leaf)).

It links users to the roles of a leaf and nothing more, so it cannot make
anybody root. It refuses, and changes nothing, when:

- The operator has no permission `set-leaf` (`no-permission`).
- A user given has a key other than `id` and `roles` (7.34.41+), so
  `set-leaf` writes no credentials (`bad-seeds`).
- A user given is linked to another role than `agent-deploy`,
  `agent-deploy-configs` (7.45.0+), `agent-operate`, `agent-read`,
  `agent-test` or a role given in the same call (`agent-console` is refused:
  a console is a shell, so it can do what root can), or a role given grants more than `command-yuno` of the service
  `agent`, with a scope and no parent, or its id does not start with
  `leaf-` (`bad-seeds`). No seeded role starts with `leaf-`. A seed never
  rewrites a role of the store, so a role given with the id of a seeded
  role, `root` for example, links its users to the seeded one.
- The json is not plain json (`bad-json`): a configuration with comments of
  the loader (`#^^`) must lose them by hand first, because a rewrite loses
  them.
- The json writes `authz.initial_load` in another case
  (`initial-load-case`). That key replaces the seeds of the main agent
  instead of adding to them, and then a closed node loses the roles of a
  leaf.
- A `build-package` job runs (`busy`), or the main agent runs outside its
  unit (`outside-unit`).

(agent22-install-package)=
## Installing a package

On a package node, the agent comes in the `yuneta-agent` package.
`agent22` downloads the package and installs it (7.31.27+). Send the
commands through the control center to the `agent22` of the node:

```bash
# 1. Read the sha256 of the package from the SHA256SUMS of its release:
#    the line of that file name (a release can hold -1 and -2 of a package).
curl -fsSL https://github.com/artgins/yunetas/releases/download/7.31.27/SHA256SUMS \
  | awk -v f=yuneta-agent-7.31.27-1-amd64.deb '$2 == f {print $1}'

# 2. Start the install.
ycommand --url=wss://<control center>:1997 <login options> -w 20 \
  -c 'command-agent agent_id=<node> cmd2agent="install-package url=https://github.com/artgins/yunetas/releases/download/7.31.27/yuneta-agent-7.31.27-1-amd64.deb sha256=<sha256>"'

# 3. When agent22 is back in list-agents, read the result.
ycommand --url=wss://<control center>:1997 <login options> -w 20 \
  -c 'command-agent agent_id=<node> cmd2agent="install-package-status"'
```

A node on Rocky or Red Hat takes the `.rpm` asset of the same release, and
the line of `SHA256SUMS` for that `.rpm` file. Take the line by its whole
file name, not by its end: after a repackage, the release has a `-1` and a
`-2` of each package, and `SHA256SUMS` has a line for each. Each release from 7.31.27 on
has `SHA256SUMS`. For an older release, download the package and run
`sha256sum` on it.

| Parameter | Type | Description |
|-----------|------|-------------|
| `url` | string | The `https://` URL of the `.deb` or `.rpm` of `yuneta-agent`. |
| `sha256` | string | The sha256 of the package, 64 hex digits. |
| `lines` | integer | `install-package-status` only: the lines of the journal to show (default 40). |

The answer of `install-package` comes at once, with the name of the unit
that installs the package:

```text
yuneta_agent22^<node>: installing yuneta-agent-7.31.27-1-amd64.deb in the unit
yuneta-install-package-20261120211600. Its postinst restarts the main agent
and then this one: ask install-package-status when this agent is back
```

`install-package-status` gives four things:

- `result`: the end of the last install. It is one of these lines:
    - `done <rc>`: the package manager ran and ended with `<rc>`. `done 0`
      is a success.
    - `download-failed <rc>`: the download ended without the whole package,
      and `<rc>` is the exit code of the last `curl`. For example, `63` is a
      file larger than 1 GiB, `22` is an HTTP error such as a 404, and `18` or
      `56` is a transfer that the network cut. After a cut, the download
      continues several times before this result
      ([How a download continues](#agent22-download-continues)).
    - `sha256-mismatch`: the download does not have the sha256 given.
    - `not-yuneta-agent <file>`: the download is a package, but not
      `yuneta-agent`.
    - `refused <why>`: the unit found no valid data, or no `curl`.
    - `copy-failed <rc>` and `refused too-big`: an install from the store
      ([The store of packages](#agent22-stored-packages)).

  It is empty while the install runs.
- `installed`: the version of `yuneta-agent` that the package database has.
- `units`: the units `yuneta-install-package-*` that systemd knows.
- `journal`: the end of the journal of those units, with the output of
  `apt-get` or `dnf`.

The programs that read the last three (`dpkg-query` or `rpm`, `systemctl` and
`journalctl`) have `timeout_shell_command` milliseconds each (default 20000,
0 for no limit: `"agent22.timeout_shell_command": 60000` in the `global` of
the config). A program that does not end in its time is killed, its part of
the answer is empty, and the log has an ERROR *"Command killed: it did not end
in its time"*. Up to 7.34.57 `agent22` waited for it, and answered nobody
meanwhile.

By default, `install-package` takes the URL of any host. To accept some hosts
only, name them in the json file of `agent22` (7.37.2+):

```json
"global": {
    "Agent22.install_package_hosts": ["github.com", "packages.example.com"]
}
```

A URL of another host is then refused, with the reason `host-not-allowed` in
`data.reason`. The list is a second barrier: it helps when an attacker
controls the deploy center that gives the URL and the sha256. The rules are:

- The host must be one of the names, in any case. The port does not count.
- A redirect of an accepted host is followed. The packages of a GitHub release
  need it: `github.com` sends `curl` to another host.
- No command changes the list. `agent22` reads it at its start.
- It does not apply to `install-stored-package`, which downloads nothing.

The root part of the install is a program of the package,
`/usr/libexec/yuneta/install-package`. Root owns it, so `yuneta` cannot
change it. The install has these steps:

1. `agent22` writes the URL and the sha256 in
   `/yuneta/agent/install-package/`. It writes only data.
2. `agent22` runs `sudo -n /usr/libexec/yuneta/install-package start`.
3. The program checks the data again. It refuses a file that is a link. It
   copies the data to `/var/lib/yuneta/install-package/`, a directory of
   root, and starts the transient unit `yuneta-install-package-<UTC time>`
   with `systemd-run`. It tells `agent22` the name of the unit.
4. The unit runs `/usr/libexec/yuneta/install-package run`. It downloads
   the package into `/var/lib/yuneta/install-package/download.<random>/`
   with `curl`, `https` only, also on each redirect. The download stops at
   1 GiB. If the transfer is cut, or if the server sends less than 1 KB/s
   for 2 minutes, the download continues from the byte where it stopped
   ([How a download continues](#agent22-download-continues)).
   The user agent is `yuneta-<version of the installed package>`, for
   example `yuneta-7.34.54` (7.34.55+). So `webstats` knows the request as
   ours on the node that serves the package.
5. If the sha256 of the download is not the one given, the unit deletes
   the download and stops. Nothing is installed.
6. If the download is not the package `yuneta-agent` (`dpkg-deb -f` or
   `rpm -qp`), the unit deletes it and stops.
7. On Debian, the unit runs `apt-get update`. Then it installs the package
   with `apt-get install -y` (and `--force-confold`, so the configurations
   of the node stay). On Red Hat, it runs `dnf install -y`. Then it deletes
   the download and writes `result` in `/var/lib/yuneta/install-package/`.
8. The postinst of the package restarts the main agent. It restarts
   `agent22` only when the main agent answers `*list-realms` on its local
   url, in 60 seconds or less.

Each step has a reason:

- `yuneta` writes only data, and root checks it. Up to 7.31.29, `agent22`
  wrote the script that root ran into `/yuneta`, which `yuneta` owns. Root
  also downloaded the package there and wrote the result there. So `yuneta`
  was able to put a link in place of a file that root wrote. Now root writes only
  in its own directory. `yuneta` can read `result` there, but it cannot
  create or replace a file there.
- The install runs in its own unit, out of the cgroup of `agent22`. So the
  postinst can restart `agent22`, and the install goes on.
- A successful `systemctl restart` does not prove that the main agent works.
  The units are `Type=forking`, so the restart succeeds when the process
  forks. A main agent that starts and then stops, or never answers, leaves
  `agent22` on its old binary. The node keeps a way in, and the next
  `install-package` brings the fix. An `agent22` that does not run is
  started even then, because it has no old binary to keep. Up to 7.34.15,
  the postinst restarted `agent22` when `systemctl restart` of the main
  agent succeeded. The service helper (`install-yuneta-service.sh`) and the
  SysV script with the units wait the same way.
- systemd expands `%` and `$` in the command line of a unit, and a URL can
  contain both. The option that stops it (`--expand-environment=no`) is in
  systemd 254 and later, and Rocky 9 has 252. So the URL goes in a file, and
  the command lines have only fixed words.
- The download uses `curl` only. The `--https-only` option of `wget` applies
  only to recursive downloads, so `wget` follows a redirect to `http`. A node
  without `curl` is refused. `curl` is in the base system of every supported
  distribution, and `install.sh` needs it too.
- A `curl` older than 8.4 checks `--max-filesize` only against the size that
  the server announces. So the unit also limits the size of the files that
  `curl` writes (`ulimit -f`).
- `apt-get update` comes first because an old index asks the mirror for a
  version that the mirror no longer has, and a new dependency then fails. If
  the update fails, the install goes on with the index of the node, as
  `install.sh` does. A missing dependency then stops `apt-get install` with
  an error.
- `agent22` restarts during the install, and it forgets the install. So
  `install-package-status` reads the result from a file and from the journal.

(agent22-download-continues)=
### How a download continues

A package has about 350 MB, and a bad link can cut the transfer many times.
From 7.37.1 on, the unit then runs `curl` again on the same file, and asks only
for the bytes that are missing. The journal has one line for each cut:

```text
install-package: download https://example.com/yuneta-agent-7.37.1-1-riscv64.deb
install-package: download cut at 171048960 bytes, rc=18 http=206: it continues in 5 s
install-package: download cut at 268435456 bytes, rc=56 http=206: it continues in 5 s
install-package: sha256 ok, installing yuneta-agent-7.37.1-1-riscv64.deb
```

`install-package-status` shows these lines, so you can follow a slow download
from the control center.

- The download goes on while the file grows. The pause before an attempt is 5
  seconds.
- After an attempt with no new byte, the pause is 10, 20, 30 and then 40
  seconds. The fifth attempt in a row with no new byte ends the download.
- After 2 hours, the next cut ends the download. A transfer that is not cut
  goes on.
- A failure that cannot pass ends the download at once. Examples are a 404, a
  certificate that is not valid, a disk with no space and a package larger than
  1 GiB.
- If the server does not accept to continue (`rc=33`), the download starts
  again from the first byte. The nginx of a node and GitHub accept it.
- The sha256 of the whole file decides at the end. A file that was joined
  badly is not installed.

The option `--retry` of `curl` does not do this. It does not repeat a transfer
that is cut, and each retry starts at the byte where that `curl` started. Up to
7.37.0, `install-package` used it, and a node whose link cut every few minutes
never got a package.

A node downloads with the `install-package` that it has. So a node with 7.37.0
or before downloads the next release in the old way. If its link cuts, copy the
package to the node with `rsync --partial`, which continues too, and use
[`install-stored-package`](#agent22-stored-packages).

### What install-package refuses

`install-package` refuses these cases. Nothing is written and nothing is
started:

- A node that builds from source. The preinst of the package refuses it
  too. Use [`upgrade-agent`](#agent22-upgrade-agent) there.
- A package with no `/usr/libexec/yuneta/install-package`, for example 7.31.29
  or before. The answer says to upgrade the package by hand once. An
  `agent22` of 7.31.29 or before has its own script, and it can install a
  newer package. So this case comes only when `agent22` is newer than its
  package.
- A URL that does not start with `https://`, has a blank, a quote, a
  backslash, one of `[ ] { }`, or a control or non-ASCII character, or does
  not end in the name of a `.deb` or a `.rpm`. `curl` reads `[ ]` and
  `{ }` as a pattern and makes one download for each match, so
  `https://example.com/[1-1000000000]/yuneta-agent-7.31.29-1-amd64.deb` is
  refused. A host given by its IPv6 address (`https://[::1]/`) is refused
  too: use its name.
- A `.deb` on a node with no `apt-get` and `dpkg-deb`, or a `.rpm` on a node
  with no `dnf` and `rpm`.
- A node with no `curl`.
- A second install while one runs.

The permission of both commands is `install-package`. It is equivalent to
root: the package is the one of the URL and the sha256 that the operator
gives, and the scripts of the package run as root. The permission
`upgrade-agent` is equivalent to root too, where `yuneta` has `sudo`.

(agent22-stored-packages)=
## The store of packages

Each node keeps the `yuneta-agent` packages that it can install in a store,
`/yuneta/agent/packages` (7.34.18+). A deploy center uploads a package there
through the control center. On a source node, `yunetas package` copies there
the package that it makes. `install-stored-package` installs a package of
the store, in the same way as `install-package` installs a download. Send
the commands through the control center to the `agent22` of the node:

```bash
# 1. Upload the package, one chunk a request, 8 MiB at most a chunk.
#    Offset 0 starts the upload. After each answer, send the next chunk at
#    the offset of "received". A client sends content64 in the kw.
ycommand --url=wss://<control center>:1997 <login options> -w 20 \
  -c 'command-agent agent_id=<node> cmd2agent="upload-package file=yuneta-agent-7.34.18-1-amd64.deb size=<bytes> sha256=<sha256> offset=0 content64=<base64 of the chunk>"'

# 2. The packages of the store, and which one is installed.
ycommand --url=wss://<control center>:1997 <login options> -w 20 \
  -c 'command-agent agent_id=<node> cmd2agent="list-stored-packages"'

# 3. Install one of them.
ycommand --url=wss://<control center>:1997 <login options> -w 20 \
  -c 'command-agent agent_id=<node> cmd2agent="install-stored-package file=yuneta-agent-7.34.18-1-amd64.deb sha256=<sha256>"'

# 4. When agent22 is back in list-agents, read the result.
ycommand --url=wss://<control center>:1997 <login options> -w 20 \
  -c 'command-agent agent_id=<node> cmd2agent="install-package-status"'
```

On the node itself, the `yunetas` CLI (1.7.0+) lists the store and installs
from it, as the user that owns the agents:

```bash
yunetas list-stored-packages
yunetas install-stored-package yuneta-agent-7.34.18-1-amd64.deb
# a .deb or .rpm that is not in the store goes there first
yunetas install-stored-package /tmp/yuneta-agent-7.34.18-1-amd64.deb
```

| Parameter | Command | Description |
|-----------|---------|-------------|
| `file` | `upload-package`, `install-stored-package` | The name of the package in the store: `yuneta-agent-<...>.deb` or `.rpm`, of `[A-Za-z0-9._+~-]`, with no path. |
| `size` | `upload-package` | The bytes of the whole package, 1 GiB at most. |
| `sha256` | `upload-package`, `install-stored-package` | The sha256 of the whole package, 64 hex digits. |
| `offset` | `upload-package` | Where the chunk goes: 0 starts the upload, then the bytes received so far. |
| `content64` | `upload-package` | The chunk, in base64, 8 MiB at most. |

Each answer of `upload-package` has `file`, `size`, `received` and
`complete`. The answer to the last chunk also has `sha256`,
`already_stored` and `removed`, the packages that the store removed:

```json
{"file": "yuneta-agent-7.34.18-1-amd64.deb", "size": 405866096, "received": 405866096,
 "complete": true, "already_stored": false, "sha256": "<sha256>",
 "removed": ["yuneta-agent-7.34.16-1-amd64.deb"]}
```

`list-stored-packages` gives one item for each package, newest first:

```json
[{"file": "yuneta-agent-7.34.18-1-amd64.deb", "size": 405866096, "mtime": 1765573200,
  "sha256": "<sha256>", "version": "7.34.18-1", "installed": false},
 {"file": "yuneta-agent-7.34.17-1-amd64.deb", "size": 405866096, "mtime": 1765566000,
  "sha256": "<sha256>", "version": "7.34.17-1", "installed": true}]
```

### What the store keeps

When a package comes in, the store keeps that package and the package of the
version installed, and removes the others with their `.sha256`. There is no
downgrade: a package older than the one installed is never installed again,
and each package is about 350 MB. The version of a file is what `dpkg-deb`
or `rpm` reads in it. The version installed is what `dpkg-query` or `rpm`
says. A link, or another file with the name of a package, stays. `agent22`
does this after each upload, and the CLI after each copy into the store.

Each package has its `<name>.sha256` beside it, the line of `sha256sum`. A
package with no such line is not listed, and it is not installed.

### The upload

`agent22` keeps one upload at a time, in memory. Offset 0 starts it, and
another offset 0 replaces it. The bytes go to `.upload` in the store, and
`agent22` computes the sha256 as the chunks come. A chunk must go at the
offset where the last chunk ended. With the last chunk, `agent22` compares
the sha256 with the one given. Then the upload takes its name, and its
`.sha256` is written. At offset 0, a package that the store has with the
same size and sha256 is not uploaded again: the answer says
`already_stored`. A restart of `agent22` loses an upload. The uploader then
starts again at offset 0.

An upload is refused when the file system of the store has less free space
than the size of the package and 64 MiB more.

Each refusal has its reason in `data.reason`:

| Reason | When |
|--------|------|
| `no-permission` | The operator does not have the permission `upload-packages`. |
| `bad-file` | `file` is not the name of a package of the store. |
| `bad-size` | `size` is not 1 to 1 GiB. |
| `bad-sha256` | `sha256` is not 64 hex digits. |
| `bad-chunk` | `content64` is empty, is not base64, holds more than 8 MiB, or holds more bytes than are left. |
| `no-space` | The store has not enough free space. |
| `no-upload` | An offset that is not 0, and no upload in progress (it ended, or `agent22` restarted). |
| `other-upload` | An offset that is not 0, for another file, size or sha256 than the upload in progress. |
| `bad-offset` | The chunk is not at the offset where the last one ended. `data.expected_offset` gives that offset. |
| `sha256-mismatch` | The bytes of the whole package have another sha256. The upload is dropped. |
| `write-failed` | The store cannot be written. The upload is dropped. |

### The install from the store

`install-stored-package` writes `file` and `sha256` in
`/yuneta/agent/install-package/`, in place of `url` and `sha256`, and runs
the root program of [Installing a package](#agent22-install-package). The
program copies the package from the store into
`/var/lib/yuneta/install-package/download.<random>/`. It reads the package
as `yuneta`, with `runuser`, so root opens nothing in a directory that
`yuneta` writes. A link to a file of root then reads as `yuneta`, and fails.
Then the steps are those of a download: the sha256 of the copy, the name of
the package, the install, and the restart of the agents. Two results are
only for the store:

- `copy-failed <rc>`: the copy from the store failed with the exit code
  `<rc>`.
- `refused too-big`: the package has more than 1 GiB.

`install-stored-package` refuses these cases, with their reason. Nothing is
written and nothing is started:

- `source-node`: a node that builds from source. The preinst of the package
  refuses it too.
- `not-stored`: the package is not in the store, or has no `.sha256`.
- `sha256-mismatch`: the `.sha256` of the store has another sha256 than the
  one given.
- `no-program`: the package of the node has no
  `/usr/libexec/yuneta/install-package`.
- `not-started`: the program did not start the unit, for example because
  another install runs. `data.output` has what it said.

The permission of `upload-package` and `list-stored-packages` is
`upload-packages`. It writes packages in the store and removes the old ones,
and nothing else. The permission of `install-stored-package` is
`install-package`, which is equivalent to root.

(agent22-built-packages)=
## Taking a package of a source node

A node that builds from source makes its own package with
[`yunetas package`](#cli-package). Two commands of `agent22` (7.32.9+) give
that package to a deploy center through the control center. The node needs
no inbound port, so a node behind a router works too.

```bash
# 1. The packages of the node, newest first.
ycommand --url=wss://<control center>:1997 <login options> \
  -c 'command-agent agent_id=<node> cmd2agent="list-built-packages"'

# 2. One chunk of one of them, from offset 0: 8 MiB at most, in base64.
#    Ask for the next chunk at offset + length, after this answer.
ycommand --url=wss://<control center>:1997 <login options> \
  -c 'command-agent agent_id=<node> cmd2agent="read-built-package file=yuneta-agent-7.32.9-1-amd64-debian-13.deb offset=0"'
```

Send one request at a time. The control center drops a client that has 32
MB of answers waiting (`client_max_tx_bytes`), and a chunk of 8 MiB is
about 11 MB of base64. A package of 350 MB is about 44 chunks.

`agent22` holds this rule too. While the link to the control center holds
8 MiB or more of answers not sent (the `cur_tx_bytes` of its transport), a
`read-built-package` is refused with the reason `busy`, before `agent22`
reads the file. Send the request again after the answer of the last one:

```json
{
    "result": -1,
    "comment": "yuneta_agent22^node1: busy, the link still holds 11184982 bytes of an answer to send: ask for one chunk at a time, the next one after its answer",
    "data": {"reason": "busy"}
}
```

The log of `agent22` says the refusals with one WARNING a minute,
*"read-built-package refused (busy)"*, with the count of the refusals since
the last one. Up to 7.32.13 `agent22` answered each read. The control center
relays each request at once, so a reader that sent them faster than the link
took the answers (the WAN of a board) made `agent22` hold some 12 MB for
each answer, with no limit.

| Parameter | Type | Description |
|-----------|------|-------------|
| `file` | string | `read-built-package` only: a name that `list-built-packages` gives. A name, not a path. |
| `offset` | integer | `read-built-package` only: the first byte to read (default 0). |
| `length` | integer | `read-built-package` only: the number of bytes to read, from 1 to 8388608 (default 8388608, 8 MiB). |

`list-built-packages` gives a list. Each item has the name of the package,
its size in bytes, its mtime in seconds since the epoch, and the sha256 of
its `.sha256` file:

```json
[
    {
        "file": "yuneta-agent-7.32.9-1-amd64-debian-13.deb",
        "size": 413724232,
        "mtime": 1796036520,
        "sha256": "5e533e18a001ac4ac9c7ddb28b4f3df64366116622ab6486cc04e393b3a4144f"
    }
]
```

`read-built-package` gives one chunk, with the size, the mtime and the
sha256 of the whole file. `eof` is true on the last chunk:

```json
{
    "file": "yuneta-agent-7.32.9-1-amd64-debian-13.deb",
    "offset": 411041792,
    "length": 2682440,
    "size": 413724232,
    "mtime": 1796036520,
    "sha256": "5e533e18a001ac4ac9c7ddb28b4f3df64366116622ab6486cc04e393b3a4144f",
    "eof": true,
    "content64": "..."
}
```

`list-built-packages` lists a file when all of these are true:

1. It is in `/yuneta/development/yunetas/packages/deb/dist/` (a `.deb`) or
   in `packages/rpm/dist/` (a `.rpm`). `yunetas package` puts it there.
2. Its name is `yuneta-agent-<...>-<ID>-<VERSION_ID>.deb` or `.rpm`.
   `<ID>-<VERSION_ID>` is the target of this node, from its os-release.
   Examples: `yuneta-agent-7.32.9-1-amd64-debian-13.deb`,
   `yuneta-agent-7.32.9-1.el9.x86_64-rocky-9.6.rpm`.
3. It is a regular file, not a link.
4. `<name>.sha256` is beside it, and holds the line of `sha256sum`: the
   sha256, two blanks and the name.

So the list does not show a package that the builder script made by hand
(`AMD64.sh` gives no target in the name and writes no `.sha256`), a package
of another target, or a link. The comment of the answer says when such
files are there. `read-built-package` refuses the same files, and any name
with a `/`.

Each chunk carries the size and the mtime of the file. If one of them
changes between two chunks, `yunetas package` made the package again: start
again from offset 0. At the end, compare the sha256 of the bytes with the
`sha256` of the answer. The node wrote the `.sha256` itself, so this
check finds a transfer that went wrong. It does not prove what the node
built.

Both commands refuse a node that runs from a package, and a
[development machine](#agent22-development-machine) (7.32.10+). Their
permission is `read-built-packages`. It reads these files only, and it
changes nothing on the node.

(agent22-build-package)=
## Building a package on a source node

`build-package` (7.32.10+) has a node that builds from source make its
package at a tag. Then a deploy center takes the package with
`list-built-packages` and `read-built-package`. The node needs no console
and no SSH.

```bash
# 1. Start the job. The answer comes at once, with the job_id and the pid.
ycommand --url=wss://<control center>:1997 <login options> \
  -c 'command-agent agent_id=<node> cmd2agent="build-package tag=7.32.10"'

# 2. Ask how it goes, when a person wants to know.
ycommand --url=wss://<control center>:1997 <login options> \
  -c 'command-agent agent_id=<node> cmd2agent="build-package-status"'
```

The job takes minutes: about 10 on an amd64 server, 40 to 80 on a riscv64
board, and more when the tag changes the external libraries. Ask for the
status when a person opens or refreshes a view, not in a loop on a timer.

| Parameter | Type | Description |
|-----------|------|-------------|
| `tag` | string | `build-package` only: the tag to build. Digits and dots, as `7.32.10`. It is the version of `agent22` or a newer one (see below). |
| `jobs` | integer | `build-package` only: the jobs of `make`, 1 to 256, in each step that compiles, the external libraries too. 0 or no value: `build_jobs` of the json file of `agent22` (below), or the default of `yunetas` (the cores). The job never runs more jobs than `build_jobs`, or than the cores when `build_jobs` is 0: a bigger value is cut to it, and the answer says so. |
| `lines` | integer | `build-package-status` only: the lines of the end of the log, 1 to 1000 (default 40). The answer gives 16 KB of log at most. |

The job runs these steps in `/yuneta/development/yunetas`. A failure ends the
job, with a reason:

| Step | Name | What it does | Reason of a failure |
|------|------|--------------|---------------------|
| 1 | `check` | Makes sure that the tree is clean: no file of the tree or of a submodule changed. A submodule that only points at another commit is not a change, because step 2 moves it to the commit of the tag. | `dirty-tree` |
| 2 | `git` | Runs `git fetch --tags`, checks out the tag (a detached HEAD) and updates the submodules to it. The fetch and the update of the submodules each last `build_net_timeout` seconds at most. Then it runs `pipx upgrade yunetas` as the owner of the agents, because steps 5 and 6 run the CLI. A failure of pipx, and a CLI older than the `__version__` of `utils/python/tui_yunetas` at the tag, are a WARNING in the log, and the job goes on. | `unknown-tag`, `step-failed` |
| 3 | `config` | Makes sure that `.config` is the release configuration, with `yunetas config diff` (CLI 1.4.0 or newer). Up to 7.34.10 the job ran the `alldefconfig` script. The job never changes `.config`. | `config-not-release`, `step-failed` |
| 4 | `ext-libs` | Runs `./extrae.sh && ./configure-libs.sh` when the installed external libraries are not those of the tag. `./extrae.sh` clones the libraries, and lasts `build_net_timeout` seconds at most. `./configure-libs.sh` compiles them with `jobs` jobs. It also uses the network, with the limits below. | `step-failed` |
| 5 | `package` | Runs `yunetas package -y`. It builds the SDK from scratch and makes the package and its `.sha256` in `packages/<deb|rpm>/dist/`. | `step-failed` |
| 6 | `projects` | Runs `yunetas build <project>` for each registered project, in the order of the registry. The step before made `outputs/` again without their yunos. A project that does not build does not end the job: see `projects_failed` below. | `step-failed` (the registry cannot be read) |

The job has umask 002, so the group `yuneta` can write in what the job makes
below `/yuneta`. A second user of the group can then build in the same tree.
Two things stay closed to the group: the CLI that `pipx` installs, and the
log directory of nginx (`/yuneta/bin/nginx/logs`). `logrotate` skips the logs of
nginx if the group can write in their directory. Up to 7.36.1 the job had the
umask of the agents, 022.

The job builds a tag of the repository, whatever `main` is at. It leaves
the tree at the tag, with a detached HEAD. To work on the node again, run
`git checkout main && git pull --recurse-submodules` there. Up to 7.32.11
the job pulled `main`, and `main` had to be exactly at the tag. So any
later commit, a documentation one too, stopped the job with
`main-not-at-tag`.

A job that stops in step 2 after the checkout can leave a submodule at its
old commit. Step 1 of the next job does not count that as a change, and its
step 2 moves the submodule to the commit of its tag. A changed or new file
inside a submodule is a change: the job stops with `dirty-tree`, and its log
gives the line of `git status --porcelain=v2` after the path of the
submodule. For example, `sub: ? stray` is a new file `stray` in the
submodule `sub`. Up to 7.32.13 a submodule at another commit stopped every
next job with `dirty-tree`, until a person came to the node.

A stash is not a change. When the git configuration of the node sets
`status.showStash`, `git status --porcelain=v2` writes a header line for the
stash, and step 1 does not count it. For example, with this setting and one
stash in the tree, `git status --porcelain=v2` writes `# stash 1`, and the
job goes on to step 2:

```bash
git config --global status.showStash true
```

The tag that the job builds is the version that the node runs after its
next restart. The build writes the agents in `/yuneta/agent`, and the
external libraries of the tag install their web server (nginx) in
`/yuneta/bin`. So `build-package` refuses a tag older than the version of
the `agent22` that answers, with the reason `older-tag`, before the job
starts. A tag equal to that version, or newer, builds:

```bash
ycommand --url=wss://<control center>:1997 <login options> \
  -c 'command-agent agent_id=<node> cmd2agent="build-package tag=7.32.9"'
```

```json
{
    "result": -1,
    "comment": "yuneta_agent22^node1: tag 7.32.9 is older than this agent22 (7.32.13): build-package takes the node to the version of agent22 or a newer one, never back",
    "data": {"reason": "older-tag", "tag": "7.32.9", "running_version": "7.32.13"}
}
```

The versions are compared number by number: `7.32.10` is newer than
`7.32.9`. Up to 7.32.13 the job built any tag, an older one too, and the
node went back to the agents and the web server of that tag at its next
restart.

`build-package-status` gives the last job. This is a job that ended well:

```json
{
    "job_id": "20261202T082018Z",
    "pid": 4182,
    "tag": "7.32.10",
    "jobs": 4,
    "state": "done",
    "step": 6,
    "step_name": "projects",
    "reason": "",
    "exit_code": 0,
    "started_at": "2026-12-02T08:20:18Z",
    "ended_at": "2026-12-02T08:31:02Z",
    "package": "yuneta-agent-7.32.10-1-amd64-debian-13.deb",
    "cli_version": "1.1.2",
    "tag_cli_version": "1.1.2",
    "projects_failed": [],
    "file": "yuneta-agent-7.32.10-1-amd64-debian-13.deb",
    "size": 413730112,
    "mtime": 1796206262,
    "sha256": "89e04e8c23063be97d004be10f46e151f0ca0283d9311d297964bb3e42165f52",
    "log": [
        "=== step 6: projects (2026-12-02T08:30:41Z)",
        "...",
        "=== done at step 6: projects (2026-12-02T08:31:02Z)"
    ]
}
```

`state` is `idle` (no job ran on the node), `running`, `done` or `failed`.
`cli_version` is the version of the `yunetas` CLI after the upgrade of step
2, and `tag_cli_version` the one of the tag. Both are empty until step 2
ends, and `tag_cli_version` is empty for a tag that names none. Up to
7.34.2 the job did not upgrade the CLI, and a node built with the CLI that
it had.
When the job is `done`, `file`, `size`, `mtime` and `sha256` are the values
that `list-built-packages` gives for the package. A job that a reboot or a
`kill -9` stopped says `failed`, with the reason `job-lost`. A job that got
a signal says `failed`, with the reason `stopped`.

A job that failed with the reason `step-failed` says two more things (after
7.44.5). `error_line` is the first line of the log of that step that says an
error, or what the job says when the log has none. `failed_part` tells the two
halves of step 5: `compile` (the build of the SDK) or `package` (the script that
makes the `.deb` or the `.rpm`). It is empty in the other steps, and also when
the `yunetas` CLI of the node is 1.8.2 or older, which does not tell. For example:

```json
"state": "failed",
"step": 5,
"step_name": "package",
"reason": "step-failed",
"exit_code": 3,
"failed_part": "compile",
"error_line": "src/c_tcp.c:812:5: error: 'xx' undeclared (first use in this function)"
```

`projects_failed` (7.37.2+) names the registered projects that did not
build. The package has no part of a project, so the job builds the other
projects and ends `done`, with its package. The log has a WARNING for each
one. For example:

```json
"state": "done",
"projects_failed": [
    {"name": "myapp", "reason": "build-failed"},
    {"name": "oldapp", "reason": "no-directory"}
]
```

| Reason | Why |
|--------|-----|
| `build-failed` | `yunetas build <project>` ended with an error. The log has its output. |
| `no-directory` | The path of the registry is not a directory. |

`outputs/` has no yunos of a project that failed. Correct the project and
run `yunetas build <project>` on the node. Up to 7.37.1 the first project
that failed ended the job, `failed` with `step-failed`: the projects after it
were not built, and the answer did not give the package that was made.

The job runs as the owner of the agents, in a process of its own (a daemon
of `agent22`), with a niceness of 10 so that the yunos of the node go first.
Its `oom_score_adj` is 1000, the highest: when the memory of the node runs
out, the kernel ends a process of the build first, never a yuno. It needs no
`sudo`. A restart of the agents does not stop it: their units
stop the agent only (`KillMode=process`), and the yunos of the agent live on
in the same way. The build writes the new agents on disk, but it does not
restart them. To run them, use `upgrade-agent` for the main agent, or
[`yunetas restart-agents`](#cli-restart-agents) on the node.

`agent22` keeps the files of the job in `/yuneta/agent/build-package/`:
`job.sh` (the script, which `agent22` carries in its binary), `request`,
`status`, `pid`, `lock` and `job.log`. A new job writes over them.

To give a node its own default number of jobs, put `build_jobs` in the json
file of `agent22`. Fit it to the memory of the node: a board with 4 GB
builds with 4 jobs. It is also the most jobs that a command can ask for.
Up to 7.32.13 `jobs=256` went past it.

The jobs apply to the external libraries too. `./configure-libs.sh`
compiles with `MAKEFLAGS=-j$(nproc)`, and the job sets the variable
`OMP_NUM_THREADS` to the jobs, so `nproc` gives the jobs. With `jobs` 0
and `build_jobs` 0, the job does not set it, and `nproc` gives the cores.
Up to 7.32.13 step 4 used every core of the node.

The job puts a limit on the network in two ways:

- `git fetch --tags` and `git submodule update` (step 2), and
  `./extrae.sh` (step 4, it clones the external libraries), each last
  `build_net_timeout` seconds at most: 7200 (2 hours) by default, 0 for no
  limit. When a step goes past it, the job stops the step and fails with
  `step-failed`, and its log says *"git fetch --tags did not end in 7200 s
  (build_net_timeout of agent22)"*.
- `./configure-libs.sh` (step 4) also uses the network: `git submodule
  update` for some libraries, and `pip install`. That script also
  compiles, for an hour or more on a board, so `build_net_timeout` does
  not apply to it. A transfer that stalls ends instead, in each step:
  git stops a transfer over HTTP or HTTPS that moves less than 1000 bytes
  per second for 120 seconds (the job sets the variables
  `GIT_HTTP_LOW_SPEED_LIMIT` and `GIT_HTTP_LOW_SPEED_TIME`). pip keeps its
  own limit: it stops a read that waits more than 15 seconds.
  `./configure-libs.sh` tries a git step four times, with waits of 30, 90
  and 180 seconds between them. Then the script fails, and the job fails
  with `step-failed`.

So a network that is down ends the job, and `build-package` and
`upgrade-agent` are free again. Up to 7.32.13 a step that hung kept the job
running with no end, and both answered `busy`. In `./configure-libs.sh`, a
transfer that moves 1000 bytes per second or more has no limit of time. A
board on a slow network can need more time for `./extrae.sh`:

```json
"global": {
    "Agent22.build_jobs": 4,
    "Agent22.build_net_timeout": 14400
}
```

`build-package` refuses before the job starts, with these reasons:
`development-machine`, `package-node`, `bad-tag` (a tag that is not digits
and dots), `older-tag` (a tag older than `agent22`), `bad-parameter` (`jobs`
out of range), and `busy` (a job runs).
While a job runs, `upgrade-agent` refuses with `busy` too: both write the
main agent on disk.

(agent22-check-projects)=
### The registered projects of a node

Step 6 of `build-package` builds the registered projects as they are on the
disk of the node. The job does not update them. `check-projects` (7.37.2+)
says, for each one, what it has against its remote: the commits that nobody
pulled, the commits that nobody pushed, and the changes that nobody
committed. A registered project is one of `yunetas register-project`.

```bash
# 1. Start the job. The answer comes at once, with the job_id and the pid.
ycommand --url=wss://<control center>:1997 <login options> \
  -c 'command-agent agent_id=<node> cmd2agent="check-projects"'

# 2. Read the projects.
ycommand --url=wss://<control center>:1997 <login options> \
  -c 'command-agent agent_id=<node> cmd2agent="check-projects-status"'
```

This is a job that ended. `myapp` is two commits behind its remote and has a
changed file. The network of the remote of `oldapp` did not answer:

```json
{
    "job_id": "20261225T091500Z",
    "pid": 5120,
    "state": "done",
    "reason": "",
    "detail": "",
    "started_at": "2026-12-25T09:15:00Z",
    "ended_at": "2026-12-25T09:15:04Z",
    "projects": [
        {
            "name": "myapp",
            "path": "/yuneta/development/projects/myapp",
            "branch": "main",
            "commit": "4d1f0c6b8f0c1c2f7a90b7c5a0a5b8a3f6f6c001",
            "remote_commit": "9a7be2f51d0f4a3f8d6c2b1e0f9a8b7c6d5e4f30",
            "ahead": 0,
            "behind": 2,
            "dirty": true,
            "error": "",
            "error_detail": ""
        },
        {
            "name": "oldapp",
            "path": "/yuneta/development/projects/oldapp",
            "branch": "main",
            "commit": "0b5c3a1e2d4f60718293a4b5c6d7e8f901234567",
            "remote_commit": "0b5c3a1e2d4f60718293a4b5c6d7e8f901234567",
            "ahead": 0,
            "behind": 0,
            "dirty": false,
            "error": "fetch-failed",
            "error_detail": "fatal: unable to access 'https://git.example.com/oldapp.git/': Could not resolve host: git.example.com"
        }
    ]
}
```

| Field | Meaning |
|-------|---------|
| `branch`, `commit` | The branch that is checked out, and its commit. |
| `remote_commit` | The commit of its upstream, the branch of the remote that it follows. |
| `ahead`, `behind` | The commits that only the node has, and the commits that only the remote has. |
| `dirty` | The work tree has changes: a changed file, a submodule at another commit, or a new file that `.gitignore` does not name. |
| `error`, `error_detail` | Why the project cannot be checked: a word for a program, and a text for a person. The text has no user and no password of a URL. |

A value that the job cannot know is `null`, or `""` when it is a text.

| `error` | Why |
|---------|-----|
| `no-directory` | The path of the registry is not a directory. |
| `not-a-repository` | The directory has no `.git`. |
| `git-failed` | A git command failed: for example, a repository with no commit, or one of another user. |
| `detached-head` | No branch is checked out, so there is nothing to compare with. |
| `no-upstream` | The branch follows no branch of a remote. |
| `fetch-failed`, `fetch-timeout` | `git fetch` failed, or did not end in `build_net_timeout` seconds. `remote_commit`, `ahead` and `behind` are those of the last fetch that worked. |

A project with an error does not stop the job, which goes on with the next
one. `state` is `idle` (no job ran), `running`, `done` or `failed`. While it is
`running`, `projects` has the projects checked so far. The reasons of a job
that `failed` are `bad-registry` (`~/.yuneta/projects.json` cannot be read),
`stopped` (it got a signal), `job-lost` (a reboot or a `kill -9`) and
`job-error`. `detail` has the text.

The job runs `git fetch` in each project, and changes nothing else: no file, no
branch and no index. It runs as the owner of the agents, with a niceness of 10
and the umask 002. Nobody is there to type a password, so git asks for none: a
project with a private remote needs a credential that the user of the agents
can use alone. `build_net_timeout` is the limit of each fetch, one after
the other. A transfer over HTTP or HTTPS that stalls ends in 120 seconds.

The commands work on a package node too, because such a node can build its
projects against its SDK. They refuse a
[development machine](#agent22-development-machine). Their permission is
`build-packages`. `agent22` keeps the files of the job in
`/yuneta/agent/check-projects/`.

(agent22-build-projects)=
### The yunos of the registered projects

No package has the yunos of the projects of a node. `build-projects` (7.43.0+)
updates and builds the registered projects of a source node, and keeps a copy
of the yunos of each one. A deploy center then takes them, as it takes a
package. It installs no yuno and restarts none.

```bash
CC="ycommand --url=wss://<control center>:1997 <login options>"

# 1. Start the job. The answer comes at once.
$CC -c 'command-agent agent_id=<node> cmd2agent="build-projects projects=myapp,otherapp"'

# 2. Ask how it goes, until "state" is done or failed.
$CC -c 'command-agent agent_id=<node> cmd2agent="build-projects-status lines=40"'

# 3. List the yunos.
$CC -c 'command-agent agent_id=<node> cmd2agent="list-built-yunos project=myapp"'

# 4. Take one, chunk by chunk, until "eof" is true.
$CC -c 'command-agent agent_id=<node> cmd2agent="read-built-yuno project=myapp role=db_history offset=0 sha256=<its sha256>"'
```

With no `projects`, the job takes all of them. With `pull=0`, it builds what is on the disk.

For each project, in the order of the registry, the job runs `yunetas pull`, `yunetas init` (only when the project has no
`yunos/build`), `yunetas build`, and copies the yunos. A project that fails does not stop the next ones, and it keeps its last
copy. So a job that is `done` can have projects that failed: read the `state` and the `reason` of each project.

| `reason` of a project | Why |
|--------|-----|
| `no-directory`, `not-a-repository` | The path of the registry has no directory, or no git repository with a commit. |
| `bad-name` | The name is not made of letters, digits and `._+-`. |
| `pull-failed` | The project has changes, a detached HEAD or no upstream, or the network failed. `detail` says which one. |
| `pull-timeout` | The pull did not end in `build_net_timeout` seconds. |
| `init-failed`, `build-failed` | The command failed. `log` has its last 40 lines. |
| `no-yunos` | The project installs no yuno in `outputs/yunos`. |
| `copy-failed` | The job cannot copy a yuno: for example, the disk is full. |
| `stopped` | The job got a signal while it was with this project. |

`list-built-yunos` gives the commit, the version of the SDK, the machine and the target of each build. Of each yuno it gives its
size, its sha256 and what its `--print-role` says. A static yuno runs in any Linux of the same `machine`.

To stop the job (7.43.1+), send `build-projects-stop`. The project that was running is `failed`, `stopped`, and keeps its last copy. The
ones after it stay `waiting`:

```bash
$CC -c 'command-agent agent_id=<node> cmd2agent="build-projects-stop"'
```

Give `sha256` in each `read-built-yuno`. When a new build replaces the copy between two chunks, the read is refused with
`changed`, so the file never mixes two copies.

The job runs as the owner of the agents, with a niceness of 10 and an `oom_score_adj` of 1000. Its files are in
`/yuneta/agent/build-projects/`, and each static yuno takes 30 to 40 MB there. While it runs, `build-package`,
`check-projects` and `test-sdk` are refused with `busy`. The design file has [each field and each reason of the
contract](https://github.com/artgins/yunetas/blob/7.43.0/yunos/c/yuno_agent22/DESIGN-build-projects.md).

(agent22-test-sdk)=
### The tests of the SDK

`test-sdk` (7.43.0+) runs the test suite of the SDK in a source node (`yunetas test`).

```bash
# 1. Start the job. The answer comes at once.
$CC -c 'command-agent agent_id=<node> cmd2agent="test-sdk jobs=4"'

# 2. Ask how it goes. The counts grow while the tests run.
$CC -c 'command-agent agent_id=<node> cmd2agent="test-sdk-status lines=40"'

# 3. Read the output of a test that failed.
$CC -c 'command-agent agent_id=<node> cmd2agent="test-sdk-status test=timeranger2/test_compress lines=200"'
```

This is a job that ended with one test that failed:

```json
{
    "job_id": "20261228T120000Z",
    "pid": 5120,
    "state": "done",
    "reason": "",
    "detail": "606 passed, 1 failed, 1 skipped of 608",
    "started_at": "2026-12-28T12:00:00Z",
    "ended_at": "2026-12-28T12:21:07Z",
    "jobs": 4,
    "serial": false,
    "sdk_version": "7.43.0",
    "sdk_commit": "4d1f0c6b8f0c1c2f7a90b7c5a0a5b8a3f6f6c001",
    "step": "test",
    "build": "done",
    "total": 608,
    "passed": 606,
    "failed": 1,
    "skipped": 1,
    "failed_tests": [{"name": "timeranger2/test_compress", "result": "failed", "seconds": 1.25}],
    "log": ["..."]
}
```

A job with tests that failed is `done`. A job is `failed` when it cannot test:

| `reason` of the job | Why |
|--------|-----|
| `dirty-tree` | The tree of the SDK has changes. |
| `other-sdk` | The tree is at another commit than the two agents on disk. Run `build-package` first. |
| `build-failed` | The SDK or its tests do not build. |
| `no-tests` | `ctest` found no test. |
| `stopped`, `job-lost`, `job-error` | As in the other jobs. The counts stay. |

`yunetas test` installs the SDK of the tree before the tests. That is why the job looks at the commits first: a node must not get
another SDK from its tests. Until the tests start, `upgrade-agent`, `restart-agent` and `set-leaf` are refused with `busy`. While
the job runs, `build-package`, `build-projects` and `check-projects` are refused.

To stop the job (7.43.1+), send `test-sdk-stop`. The answer comes at once, and the job ends in 25 seconds at most, with all that it
launched. Its status is then `failed`, `stopped`, with the counts that it had. The two agents on disk stay whole, also when the stop comes
in the middle of the build:

```bash
$CC -c 'command-agent agent_id=<node> cmd2agent="test-sdk-stop"'
```

If the job is killed in the middle of the build, or the machine stops, an agent on disk can be not whole. The next
`test-sdk` first puts back the one that the job kept (7.45.0+). If the machine started again and that agent does not
run, nobody can send `test-sdk` to it. Then put it back by hand in the node, and start its unit:

```bash
/yuneta/agent/yuneta_agent --print-role                                             # no answer: it is not whole
mv /yuneta/agent/test-sdk/before/yuneta_agent /yuneta/agent/yuneta_agent            # the one that the job kept
sudo systemctl restart yuneta_agent
```

The job gives way to the yunos: a niceness of 10, and an `oom_score_adj` of 1000. By default it runs `build_jobs` jobs, or half
of the cores when `build_jobs` is 0. A test with a limit of time can fail (`"result": "timeout"`) only because the machine has a
high load. Run it again alone before you look for a defect. The tests use fixed ports of `127.0.0.1`. In a source node,
`python3 scripts/check_test_ports.py --list` gives them: a yuno that listens on one of them makes a test fail.

(agent22-refusal-reasons)=
### Reasons of a refusal

The commands of the packages (`list-built-packages`, `read-built-package`,
`build-package`, `build-package-status`), the two of the projects
(`check-projects`, `check-projects-status`), the ones of
[`build-projects`](#agent22-build-projects) and [`test-sdk`](#agent22-test-sdk),
and `upgrade-agent` give a reason with a refusal (7.32.10+). The comment is for a person, and its words can
change. A program reads `data.reason`:

```json
{
    "result": -1,
    "comment": "yuneta_agent22^node1: this node is a development machine (development_machine of agent22): it gives no packages",
    "data": {"reason": "development-machine"}
}
```

| Reason | Commands | Why |
|--------|----------|-----|
| `no-permission` | all | The operator has no permission for the command. |
| `development-machine` | the four of the packages, the two of the projects, `build-projects`, `list-built-yunos`, `read-built-yuno`, `test-sdk` and their status | The node is a [development machine](#agent22-development-machine). |
| `package-node` | the four of the packages, `upgrade-agent`, `build-projects`, `list-built-yunos`, `read-built-yuno`, `test-sdk` and their status | The node runs from a package. |
| `no-target` | `list-built-packages`, `read-built-package` | The os-release of the node gives no `ID` and `VERSION_ID`. |
| `bad-parameter` | `read-built-package`, `read-built-yuno`, `build-package`, `build-projects`, `test-sdk` and their status | A value is out of range: `length`, `offset`, `jobs` or `lines`. Or `sha256` is not 64 hex digits. |
| `not-a-package` | `read-built-package` | The file is not one that `list-built-packages` gives. |
| `read-failed` | `read-built-package`, `read-built-yuno` | The node cannot read the file. The log of `agent22` says why. |
| `bad-tag` | `build-package` | The tag is not digits and dots. |
| `older-tag` | `build-package` | The tag is older than the version of `agent22`. The data also has `tag` and `running_version`. |
| `bad-registry` | `build-projects` | `~/.yuneta/projects.json` of the user of the agents cannot be read. |
| `no-projects` | `build-projects` | No project is registered. |
| `unknown-project` | `build-projects` | A name is not registered. The data has `unknown` and `registered`, two lists of names. |
| `not-a-yuno` | `read-built-yuno` | `list-built-yunos` does not give that project and role. |
| `changed` | `read-built-yuno` | The copy has another sha256 than the one asked. List again, and start at 0. |
| `not-running` | `build-projects-stop`, `test-sdk-stop` | No job of that command runs. |
| `starting` | `build-projects-stop`, `test-sdk-stop` | The job started an instant ago, and it cannot take the stop yet. Send it again. |
| `stop-failed` | `build-projects-stop`, `test-sdk-stop` | The signal cannot be sent. The log of `agent22` says why. |
| `unknown-test` | `test-sdk-status` | The name is not in `failed_tests`. |
| `busy` | `build-package`, `upgrade-agent` | A `build-package` job runs. |
| `busy` | `check-projects` | A `check-projects` job runs. |
| `busy` | `build-package`, `check-projects`, `build-projects`, `test-sdk` | A `build-projects` or a `test-sdk` job runs. These two are also refused while a `build-package` or a `check-projects` job runs. The data has `job`, the command of the job that runs (7.43.0+). |
| `busy` | `upgrade-agent`, `restart-agent`, `set-leaf` | A `test-sdk` job builds. The data has `job`. |
| `busy` | `read-built-package`, `read-built-yuno` | The link to the control center holds an answer that is not sent yet (8 MiB or more). |
| `launch-failed` | `build-package`, `check-projects`, `build-projects`, `test-sdk` | `agent22` cannot write the job or start it. The log of `agent22` says why. |

The steps of a job that failed have reasons of their own, in the table of
the steps above, and `job-lost` and `stopped`.

(agent22-read-files)=
## Browsing the files of the node

Two commands of `agent22` (7.34.4+) list the directories of the node and
read its files, through the control center. They read any directory and
any file that the user of the agents can read, on the whole disk. They
write nothing. The Files workspace of `gui_agent` (1.7.0+, on the
control center of the `agent22`s) uses them.

```bash
# 1. The entries of one directory, not of its subdirectories.
ycommand --url=wss://<control center>:1997 <login options> \
  -c 'command-agent agent_id=<node> cmd2agent="list-directory path=/yuneta/agent"'

# 2. One chunk of a file, from offset 0: 8 MiB at most, in base64.
#    Ask for the next chunk at offset + length, after this answer.
ycommand --url=wss://<control center>:1997 <login options> \
  -c 'command-agent agent_id=<node> cmd2agent="read-file-chunk path=/etc/os-release offset=0"'
```

Give the permission `read-files` only to an operator who can see the
secrets of the node. The user of the agents can read the private key of
the agent, its TLS keys, its ssh keys and the
[keys of the encrypted stores](#yuneta-agent-store-keys), and so can the
operator.

Send one request at a time, as with `read-built-package`. While the link
to the control center holds 8 MiB or more of answers not sent, both
commands are refused with the reason `busy`: `read-file-chunk`, and
`list-directory` since 7.34.5 (an answer of 10000 entries can be some
MB). Send the request again after the answer of the last one. The log says
the refusals with one WARNING a minute, for example *"read-file-chunk
refused (busy)"*. These commands and `read-built-package` share that
minute and its count.

| Parameter | Type | Description |
|-----------|------|-------------|
| `path` | string | Both: an absolute path. A link in it is followed. |
| `offset` | integer | `read-file-chunk` only: the first byte to read (default 0). |
| `length` | integer | `read-file-chunk` only: the number of bytes to read, from 1 to 8388608 (default 8388608, 8 MiB). |

A path with a blank goes in the kw of the command, not in its line.

`list-directory` gives the entries of the directory, sorted by name. The
`path` of the answer is the realpath of the path asked, with its links
and its `..` resolved:

```json
{
    "path": "/yuneta/agent",
    "entries": [
        {
            "name": "certs",
            "type": "directory",
            "size": 4096,
            "mtime": 1796793727,
            "mode": "2775",
            "uid": 1000,
            "gid": 1000,
            "owner": "yuneta",
            "group": "yuneta"
        },
        {
            "name": "yuneta_agent22",
            "type": "file",
            "size": 36305280,
            "mtime": 1796802300,
            "mode": "0775",
            "uid": 1000,
            "gid": 1000,
            "owner": "yuneta",
            "group": "yuneta"
        }
    ],
    "total": 2,
    "truncated": false
}
```

Each entry has these fields:

- `type` is `directory`, `file`, `link`, `fifo`, `socket`, `char-device`
  or `block-device`.
- `size` and `mtime` (seconds since the epoch) are those of the entry
  itself. The size of a directory is that of its entry (4096 on most
  filesystems), not the size of what it holds.
- `mode` is the octal mode, with the bits setuid, setgid and sticky.
- `owner` and `group` are the names of `uid` and `gid`, or `""` when the
  node has no name for them.
- A link has also its `target`, and the `type` of that target as
  `target_type`. A link that points to nothing has `target_type`
  `broken`.

For example, the entry of `/etc/localtime` names the time zone of the
node:

```json
{
    "name": "localtime",
    "type": "link",
    "size": 33,
    "mtime": 1790502120,
    "mode": "0777",
    "uid": 0,
    "gid": 0,
    "owner": "root",
    "group": "root",
    "target": "/usr/share/zoneinfo/Europe/Madrid",
    "target_type": "file"
}
```

An entry that cannot be read has the type `unknown` and the reason as
`error`, for example `{"name": "x", "type": "unknown", "error": "Permission
denied"}`. A name is bytes, and a json string is UTF-8. So a name that is
not UTF-8 comes with each byte over 0x7f as `?`, and `name_not_utf8` is
true. No command can address the file by that name.

`list-directory` gives 10000 entries at most: the first 10000 that the
directory gives, sorted. `total` counts all the entries, and `truncated`
is true when there are more.

`read-file-chunk` gives one chunk, with the size and the mtime of the
whole file. `eof` is true on the last chunk:

```json
{
    "path": "/etc/os-release",
    "offset": 0,
    "length": 267,
    "size": 267,
    "mtime": 1785312000,
    "eof": true,
    "content64": "..."
}
```

Only a regular file is read, and a link to one. `read-file-chunk` refuses
a directory, a fifo, a socket and a device before it opens them for
reading. A device can act when it is opened (`/dev/watchdog` starts the
watchdog). A read of a fifo with no writer never ends, and `agent22` has
no threads: it then answers nothing more.

Each chunk carries the size and the mtime of the file. If one of them
changes between two chunks, the file changed: start again from offset 0.
A file that gets shorter while a chunk is read is refused with the reason
`changed`. There is no sha256: the node has none for a file that it did not
make.

The node sets two limits:

- A file of `/proc` or `/sys` gives a size of 0 or 4096, whatever it
  holds, and is read as that size.
- `agent22` reads the entries in its own process. A directory on a
  filesystem that does not answer (a network mount that is down) holds
  `agent22` until the filesystem answers.

The main agent has `read-file` and the `dir-*` commands too. They read
only under `/yuneta`.

These are the reasons of a refusal. A program reads `data.reason`, as in
[Reasons of a refusal](#agent22-refusal-reasons):

| Reason | Commands | Why |
|--------|----------|-----|
| `no-permission` | both | The operator has no permission `read-files`. |
| `bad-parameter` | both | The path is not absolute, has too many links or is too long. Or `offset` or `length` is out of range. |
| `not-found` | both | Nothing is at the path. A link that points to nothing gives it too. |
| `no-access` | both | The user of the agents cannot read the path. |
| `not-a-directory` | both | `list-directory` of a file, or a path that goes through a file. |
| `not-a-regular-file` | `read-file-chunk` | The path is a directory, a fifo, a socket or a device. |
| `busy` | both (`list-directory` since 7.34.5) | The link to the control center holds an answer that is not sent yet (8 MiB or more). Send the request again after that answer. |
| `changed` | `read-file-chunk` | The file got shorter while it was read. Start again from offset 0. |
| `failed` | both | Another error, for example an I/O error. The log of `agent22` has a WARNING with the path and the error. |

Both commands run on every node: a package node, a node that builds from
source, and a [development machine](#agent22-development-machine).

(agent22-permissions)=
## Permissions

`agent22` has no users or roles of its own. It opens the store of the main
agent as a read-only replica (`Authz.master` false, `authz_service`
`agent`), and its own `Authz.initial_load` is not applied. So a permission
of `agent22` goes in the configuration of the main agent: its json file
(`yuneta_agent.json`), or its `main.c`.

From 7.34.57 on, `agent22` follows that store while it runs. If the main agent
gives a role, takes it away, or disables a user, `agent22` obeys at its next
command. It also takes the roles and the users that the main agent adds from
its json at its start, for example after `set-leaf`. You do not restart
`agent22`:

```bash
# In the main agent: the user can run restart-agent of agent22 from now on
ycommand -c 'command-agent service=treedb_authzs command=link-nodes parent_ref=roles^agent22-restart-agent^users child_ref=users^deployer@example.com'
```

Up to 7.34.56 `agent22` knew only the users and the roles that it read at its
start. After a change in the main agent, a restart of `agent22` was necessary.

| Command | Permission |
|---------|------------|
| `open-console`, `write-tty` | `open-console` |
| `close-console` | `close-console` |
| `list-consoles` | `list-consoles` |
| `install-package`, `install-stored-package`, `install-package-status` | `install-package` |
| `upload-package`, `list-stored-packages` | `upload-packages` |
| `upgrade-agent` | `upgrade-agent` |
| `restart-agent` | `restart-agent` |
| `set-leaf` | `set-leaf` |
| `list-built-packages`, `read-built-package`, `list-built-yunos`, `read-built-yuno` | `read-built-packages` |
| `build-package`, `check-projects`, `build-projects`, `test-sdk`, the `-status` of each one, `build-projects-stop` and `test-sdk-stop` | `build-packages` |
| `list-directory`, `read-file-chunk` | `read-files` |
| `help` | none |

The three permissions of a console are in the role `agent-console-agent22`
(7.45.0+), a child of `agent-console` of the main agent. A user linked to
`agent-console` has them in both agents (see
[Who can open a console](#agent-console)):

```json
{"id": "repair@example.com", "roles": ["roles^agent-console^users"]}
```

The `main.c` of the main agent seeds seven more roles. Each role grants one
permission of `agent22` and nothing else. They are for the account that
deploys the nodes:

| Role | Permission | Since |
|------|------------|-------|
| `agent22-install-package` | `install-package` (`install-package`, `install-stored-package` and `install-package-status`) | 7.32.5 |
| `agent22-upload-packages` | `upload-packages` (`upload-package` and `list-stored-packages`) | 7.34.18 |
| `agent22-upgrade-agent` | `upgrade-agent` | 7.32.5 |
| `agent22-read-built-packages` | `read-built-packages` (`list-built-packages` and `read-built-package`, and `list-built-yunos` and `read-built-yuno` since 7.43.0) | 7.32.9 |
| `agent22-build-packages` | `build-packages` (`build-package` and `build-package-status`, and `check-projects` and `check-projects-status` since 7.37.2, and `build-projects`, `test-sdk` and their status since 7.43.0). The tag that it builds is the version of the node after its next restart, so it grants as much as `upgrade-agent`. | 7.32.10 |
| `agent22-restart-agent` | `restart-agent` | 7.34.21 |
| `agent22-set-leaf` | `set-leaf`. It says who commands the main agent, so it grants as much as root over it. | 7.34.40 |

A role grants nothing until a user is linked to it. The user belongs to the
node, so the json file of the main agent names it:

```json
"global": {
    "Authz.initial_load": {
        "users": [
            {
                "id": "deployer@example.com",
                "roles": [
                    "roles^agent22-install-package^users",
                    "roles^agent22-upload-packages^users",
                    "roles^agent22-upgrade-agent^users",
                    "roles^agent22-read-built-packages^users",
                    "roles^agent22-build-packages^users",
                    "roles^agent22-restart-agent^users"
                ]
            }
        ]
    }
}
```

Link a role only when the main agent that runs has it. A seed that names a
role that the store does not have is an ERROR at every start. To link
`agent22-restart-agent` on a node with a main agent older than 7.34.21, put
the role itself in the json file too, as it is in the `main.c`:

```json
"roles": [
    {
        "id": "agent22-restart-agent",
        "disabled": false,
        "description": "restart-agent of agent22, nothing else: the main agent restarts with the binary on disk",
        "realm_id": "*",
        "parent_role_id": "",
        "service": "agent22",
        "permission": "restart-agent"
    }
]
```

The `main.c` also seeds `agent-restart-agent22` (7.34.19). It is a role of
the main agent, not of `agent22`: its service is `agent`, and it grants
`restart-agent22`, the command of the main agent that restarts `agent22`.
The deploy center needs it on a node that builds from source (see
[`yuneta_agent`](#yuneta-agent-restart-agent22)). Link it in the same
list: `"roles^agent-restart-agent22^users"`.

No role of the `main.c` grants `read-files` (7.34.4+): it is for a person
who looks at the node, not for the account that deploys it. The role `root`
grants it, because its service and its permission are `*`. To give it to
another operator, put a role in the json file of the main agent, and link
the user to it:

```json
"global": {
    "Authz.initial_load": {
        "roles": [
            {
                "id": "agent22-read-files",
                "disabled": false,
                "description": "list-directory and read-file-chunk of agent22, nothing else",
                "realm_id": "*",
                "parent_role_id": "",
                "service": "agent22",
                "permission": "read-files"
            }
        ],
        "users": [
            {
                "id": "operator@example.com",
                "roles": [
                    "roles^agent22-read-files^users"
                ]
            }
        ]
    }
}
```

Link the user to a role only when the agent that runs has that role. A seed
that names a role that the store does not have is an ERROR at every start.
For example, `agent22-read-built-packages` comes with the main agent of
7.32.9, `agent22-build-packages` with the main agent of 7.32.10, and
`agent22-upload-packages` with the main agent of 7.34.18. To link
one on a node with an older agent, put the role itself in the json file
too, as it is in the `main.c`.

Write the key as `Authz.initial_load`, with the case of the `main.c`. A
service name matches a key in any case, so `authz.initial_load` reaches the
same service, but it is another key of the json. It does not join the
`main.c`: the service gets one of the two keys whole, the one of the file.
Then the roles are not seeded. Make sure that the merge gives one key:

```bash
yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json --print-config | grep -i '"authz.initial_load"'
#   one line: "Authz.initial_load": {
```

The lists of the json file are added to the lists of the `main.c`, as a
set, so the file does not repeat the roles. A seed is protected in two
ways only: nobody can delete these roles, and nobody can cut a link that a
seed declares. A command can change the other fields of a role: an
`update-node` of the store of users (`treedb_authzs`) changes its
`permission` too. The change stays after a restart, because the agent
creates a seed that is not in the store, and never writes again a seed that
is there. So when you need to know that a role is as the seed made it, read
it on the node. The store is the service `treedb_authzs` of the main agent.
Give the service with `-S`:

```bash
ycommand -S treedb_authzs -c 'get-node topic_name=roles node_id=agent22-build-packages'
#   "service": "agent22", "permission": "build-packages"
```

A `service=` inside `-c` does not choose the service. The command goes to
the main agent itself, and it answers *"command not available:
'get-node'"*. The section *Addressing a command* of
[IPC](../../../yunos/c/yuno_agent/IPC.md) tells how a command finds its
service.

Each command refuses the node that it is not for: `install-package` and
`install-stored-package` refuse a node that
builds from source, and `upgrade-agent`, `list-built-packages`,
`read-built-package` and `build-package` refuse a node of packages. The
commands of the packages refuse a development machine too. So you can link
the roles of the packages on every node.

The `id` is the operator that the control center asserts: the `sub` of the
operator assertion (see [`controlcenter`](controlcenter.md)), which is the
verified email of the login of that user at the control center. A token with
no email is refused there, for example the token of a client credentials
grant.

On the control center that `agent22` connects to (see *Control-center link*
above), the user also needs the permissions
`list-agents` and `command-agent` of the service `controlcenter`.
`command-agent` has no parameters that restrict it: the user can send any
command to every `agent22` of that control center. The roles above decide
which commands of `agent22` run. The commands of `__yuno__` ask the
per-command authorization of the yuno (`enable_command_authz`), which is off
by default, so they run for that user too.

## Variant

The same sources also build **`yuneta_agent44`** ([`main44.c`](https://github.com/artgins/yunetas/blob/7.48.1/yunos/c/yuno_agent22/src/main44.c)), a second flavour
of the minimal agent.
