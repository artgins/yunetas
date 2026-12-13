# c_agent_restart_agent22 test

Runs the real agent (`yunos/c/yuno_agent/build/yuneta_agent`) in a sandbox
and asks its `restart-agent22` (7.34.19+) as a peer of its `1991`, with
frames written by hand (`client.py`).

The sandbox is the one of `c_agent_sandbox`: namespaces of its own (`unshare
-rmn --pid --fork --mount-proc`), a tmpfs on `/yuneta`, a `/etc/passwd` where
uid 0 is `yuneta`, and a loopback nobody else sees. Two stubs are mounted
over the files of the machine, in the sandbox only:

- `/usr/bin/sudo` runs its command.
- `/usr/bin/systemctl` answers `show -p MainPID --value` with the pid in
  `/yuneta/store/fake-systemctl/mainpid` (0 without the file), writes each
  `restart` down in `/yuneta/store/fake-systemctl/calls`, and exits with the
  code in `/yuneta/store/fake-systemctl/restart-rc` (0 without the file).

`/yuneta/agent/yuneta_agent22` is the real agent22 binary
(`yunos/c/yuno_agent22/build/yuneta_agent22`): its `--print-role` says its
role and version. The test builds nothing. It is skipped (exit 77, with the
reason) when a binary is missing, the machine does not allow unprivileged
namespaces, `python3` has no `websockets`, or there is no `/usr/bin/sudo`
or `/usr/bin/systemctl` to put a stub on.

## What it pins

1. `help` and `authzs` list `restart-agent22`, the command and its
   permission.
2. The unit runs agent22 (`MainPID` 5555): one `restart --no-block
   yuneta_agent22.service`. The answer gives `unit`, the `version` that the
   binary on disk says, and `was_running` true.
3. Nothing runs agent22 (`MainPID` 0, no pid file of agent22): the restart
   is queued, because it starts the unit. `was_running` is false.
4. `MainPID` 0, and `/yuneta/realms/agent/yuneta_agent22.pid` names a
   process whose argv[0] is `yuneta_agent22`: refused, `outside-unit`, and
   no restart. A start of the unit meets that agent22 and fails.
5. The pid file names a process that is not an agent22: agent22 does not
   run, so the restart is queued.
6. The peer holds the lock of `build-package`
   (`/yuneta/agent/build-package/lock`, with `flock`): refused, `busy`, no
   restart. With the lock free again, the restart is queued.
7. The binary on disk is the main agent's binary, and then no file:
   refused, `not-agent22`, no restart.
8. `systemctl` exits 1: refused, `restart-failed`, result -1.

Then the agent is stopped in order. Its log must have no *"system memory
not free"*, two *"agent22: restart queued"*, two *"agent22: start queued"*
and one *"sudo -n systemctl restart FAILED"*.

The refusal for a user without the permission `restart-agent22` is not run:
the local peer is the user `yuneta`, with the role `root`. It is the same
check as the other commands with a permission (`open-console`).

Up to 7.34.18 the main agent had no command that restarted agent22. On a
node that builds from source, the build put the new agent22 on disk and
nothing restarted it.
