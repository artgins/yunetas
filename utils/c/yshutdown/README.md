# yshutdown

`yshutdown` stops all Yuneta processes on the local machine, and the agent too. It has modes that stop only part of them: only the agent, all but the system yunos, or all but the agent. It also has a verbose log mode.

## Usage

```bash
yshutdown                    # stop everything
yshutdown --kill-only-agent  # only the agent (-a)
yshutdown --no-kill-agent    # stop yunos, leave agent running (-n)
yshutdown --no-kill-system   # do not stop the system yunos, e.g. logcenter (-s)
yshutdown --verbose          # verbose log (-l)
```

Run `yshutdown --help` for the full list of flags.

## How it stops a yuno

`yshutdown` kills each yuno with SIGKILL, by the pid in its `yuno.pid`. Before
that, it sends a SIGQUIT to the watcher of the yuno, the parent of that pid
when the parent is the same program. The watcher then does not relaunch the
yuno. Since 7.34.22 a watcher relaunches a child that SIGKILL ended, because
the OOM killer sends SIGKILL.

A `yuno.pid` that holds no pid above 1 is said and skipped. Up to 7.34.21 a
pid of 0 went to `kill()`, which sends the signal to the whole process group
of `yshutdown`.
