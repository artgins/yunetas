(util-yshutdown)=
# `yshutdown`

`yshutdown` stops Yuneta processes on the **local** machine, including the
agent. Selective modes let you bounce only part of the stack.

## Usage

```bash
yshutdown                     # stop everything (yunos + agent): SIGKILL by their pid files
yshutdown --kill-only-agent   # only the agent (-a)
yshutdown --no-kill-agent     # stop the yunos, leave the agent running (-n)
yshutdown --no-kill-system    # leave logcenter running too (-s)
```

Each yuno is killed with SIGKILL, by the pid of its `yuno.pid`. Before that,
its watcher gets a SIGQUIT: the parent of that pid, when the parent is the
same program. The watcher then does not relaunch the yuno. Since 7.34.22 a
watcher relaunches a child that SIGKILL ended, because the OOM killer sends
SIGKILL. A `yuno.pid` that holds no pid above 1 is said and skipped: up to
7.34.21 a pid of 0 went to `kill()`, which sends the signal to the whole
process group of `yshutdown`.

A `yuno.pid` can be older than the last boot, and another program can have its
pid now. `yshutdown` reads the program of the pid in `/proc/<pid>/exe`. A
program of the system (`/usr`, `/bin`, `/sbin`, `/lib`, `/snap`) or of
`/yuneta/bin` is never a yuno. It gets no signal, nor does its parent, and
`yshutdown` removes the pid file. `/usr/local` is not a directory of the
system here, because a link of `/yuneta/repos` can point to it:

```text
Pid 4711 of '/yuneta/realms/demo/app.example.com/gate^1/bin/yuno.pid' is not a yuno but '/usr/bin/bash': not killed
```

When `yshutdown` cannot read the program, or the program is in another place,
it kills the pid. Up to 7.34.57 it killed the program of the system too.

`yuneta_agent22` is never stopped: it writes no `yuno.pid`, and the agent
is looked for by its exact name. On a node with the agents' systemd units,
`yshutdown` followed by `yuneta_agent --start` starts the agent OUTSIDE its
unit: restart it with `/yuneta/bin/restart-yuneta` (or `sudo systemctl
restart yuneta_agent`), which does `yshutdown --no-kill-agent` and restarts
the unit.

Run `yshutdown --help` for the full flag list (verbose logging and more.).

```{note}
For a controlled redeploy of a single yuno, prefer the agent flow
(`kill-yuno` / `run-yuno` via [`ycommand`](ycommand.md)) over a blanket
`yshutdown`. The two-agent design also means a node normally keeps
`yuneta_agent22` alive as an escape hatch — see
[`yuneta_agent22`](../yunos/yuneta_agent22.md).
```

## See also

- [`utils/c/yshutdown/README.md`](https://github.com/artgins/yunetas/blob/7.34.57/utils/c/yshutdown/README.md).
