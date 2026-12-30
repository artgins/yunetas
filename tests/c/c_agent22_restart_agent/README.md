# c_agent22_restart_agent test

Runs the real agent22 (`yunos/c/yuno_agent22/build/yuneta_agent22`) in a
sandbox, linked to the control center of `c_agent22_write_tty`
(`control_center.py`), and asks its `restart-agent` (7.34.21+).

The sandbox is the one of `c_agent22_write_tty`: namespaces of its own
(`unshare -rmn --pid --fork --mount-proc`), a tmpfs on `/yuneta`, a
`/etc/passwd` where uid 0 is `yuneta`, and a loopback nobody else sees. Two
stubs are mounted over the files of the machine, in the sandbox only:

- `/usr/bin/sudo` runs its command.
- `/usr/bin/systemctl` answers `show -p MainPID --value` with the pid in
  `/yuneta/store/fake-systemctl/mainpid` (0 without the file), writes each
  `restart` down in `/yuneta/store/fake-systemctl/calls`, and exits with the
  code in `/yuneta/store/fake-systemctl/restart-rc` (0 without the file).

`/yuneta/agent/yuneta_agent` is the real main agent binary
(`yunos/c/yuno_agent/build/yuneta_agent`): its `--print-role` says its role
and version. The lines `SH` of the control center change the node between
two commands. The test builds nothing. It is skipped (exit 77, with the
reason) when a binary is missing, the machine does not allow unprivileged
namespaces, or there is no `openssl`, `ip`, `flock`, `/usr/bin/sudo` or
`/usr/bin/systemctl`.

## What it pins

1. `help` lists `restart-agent`. agent22 has no `authzs`: case 8 pins the
   permission.
2. The unit runs the main agent (`MainPID` 1): one `restart --no-block
   yuneta_agent.service`. The answer gives `unit`, the `version` that the
   binary on disk says, and `was_running` true.
3. Nothing runs the main agent (`MainPID` 0, no pid file): the restart is
   queued, because it starts the unit. `was_running` is false. The same when
   `/yuneta/realms/agent/yuneta_agent.pid` names a process that is not a
   main agent.
4. `MainPID` 0, and the pid file names a process whose argv[0] is
   `yuneta_agent`: refused, `outside-unit`, and no restart. A start of the
   unit meets that agent and fails.
5. A process holds the lock of `build-package`
   (`/yuneta/agent/build-package/lock`, with `flock`): refused, `busy`, no
   restart. With the lock free again, the restart is queued.
6. The binary on disk is agent22's binary, and then no file: refused,
   `not-agent`, no restart.
7. `systemctl` exits 1: refused, `restart-failed`.
8. An operator whose role is `agent22-install-package`: refused,
   `no-permission`. One whose role is `agent22-restart-agent`: the restart
   is queued.

9. `set-leaf` (7.34.40+). An operator whose role is
   `agent22-install-package`: refused, `no-permission`. One whose role is
   `agent22-set-leaf` closes the node: the json of the main agent then has
   `"yuno": {"enable_command_authz": true}` and the users given in the
   users of its `Authz.initial_load`. A user that was there stays. A user
   given that was there keeps its links and its other keys, and gets the
   roles given that it did not have (7.34.41+). A new user is appended. The
   rest of the file is as it was, the copy `yuneta_agent.json.pre-set-leaf` holds
   the old file, and the restart is queued. A user linked to `root` is
   refused, `bad-seeds`, and so are a user linked to `agent-console` (7.44.6+:
   a console is a shell of the node), a user given with a key other than
   `id` and `roles` (7.34.41+) and a role given with the id `root`. A role
   `leaf-test` (`command-yuno`, scoped) with a user linked to it is done. A json with a comment of the
   loader (`#^^`) is refused, `bad-json`, and one that writes
   `authz.initial_load` in another case, `initial-load-case`.

Eight restarts reach `systemctl`, and nothing else does. Then agent22 is
stopped in order. Its log must have no *"system memory not free"*, three
*"main agent: restart queued"*, two *"main agent: start queued"* and one
*"sudo -n systemctl restart FAILED"*.

Up to 7.34.20 agent22 restarted the main agent only inside `upgrade-agent`,
which uploads a binary. A node whose main agent on disk was already the one
it must run had no command to restart it.
