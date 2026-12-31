# c_agent_leaf_gate test

Runs the real agent (`yunos/c/yuno_agent/build/yuneta_agent`) in the sandbox
of `c_agent_sandbox` (namespaces of its own: a tmpfs on `/yuneta`, a
`/etc/passwd` where uid 0 is `yuneta`, a loopback nobody else sees), with
the gate of the commands on: a closed leaf of a deploy center (7.34.40+). Its
`agent.json` turns the gate on (`"yuno": {"enable_command_authz": true}`) and
seeds twelve users in `Authz.initial_load`, with a capital `A`, so that its
lists are added to the roles that the agent seeds:

| User | Roles |
|---|---|
| `reader` | `agent-read` |
| `deployer` | `agent-deploy` |
| `center` | `agent-deploy` and `agent-read`, as the user of a deploy center |
| `promoter` | `test-promote`, with its child role `test-promote-store` |
| `configs` | `agent-deploy-configs`, with its child role `agent-deploy-configs-store` |
| `console` | `agent-console` |
| `operator` | `agent-operate`, and `test-command-yuno` (the permission `command-yuno` for the inner command `get-global-trace` only) |
| `guarded` | `agent-operate`, `agent-read`, and `test-not-those-services` (`command-yuno`, with a deny by `service`: `__yuno__`, `logcenter`, `Emailer`) |
| `scoped` | `agent-operate`, `agent-read`, and `test-one-service` (`command-yuno` by `service`: `logcenter`) |
| `cleaner` | `agent-reset-log-counters` |
| `counter` | `agent-read`, and `test-reset-one-service` (the permission `reset-yuno-stats` by `service`: `logcenter`) |
| `nobody` | none |

`client.py` speaks to the agent's `1991`, as `yuneta` (a peer of the
loopback, root) and as each user with a password.

## What it pins

1. Root runs everything with the gate on, and sets the passwords of the
   users (`set-user-pwd` of the service `authz` through `command-agent`).
2. `reader` runs the reads (`help`, `list-yunos`, `list-binaries`,
   `check-yunos`, `snaps`, `list-store-keys`, and `get-global-trace` of
   `__yuno__`). It gets -403 for `install-binary`, `read-file` (a read of
   configurations), `node-wrap-key` (its first call makes the private key of
   the node), `run-yuno`, `set-global-trace` of `__yuno__`, `remove-snap`,
   `command-agent` and `stats-agent` (they can send on the link of the agent
   to its control center, so on a leaf they are for root only).
   Its child role `agent-read-copies` lets it send `command-yuno` for
   `list-copies` and `list-sources`. It gets -403 for `check-copy`, `delete-copy` and
   `view-config`.
3. `deployer` passes the gate with `install-binary` (a bad binary: -1, not
   -403), runs `node-wrap-key`, `kill-yuno` and `run-yuno` (7.42.3+), shoots a
   snap and removes it (the child role `agent-deploy-store` gives `create` and
   `delete` in the treedb of the agent), passes the gate with `confirm-restart`, and gets -403 for `list-yunos` (no
   `agent-read`), `disable-yuno` and `command-yuno`.
   `promoter` runs the three commands of a promotion (`shoot-snap`,
   `find-new-yunos create=1`, `deactivate-snap`), and gets -403 for
   `install-binary`, `activate-snap`, `remove-snap` and `list-yunos`. It
   gets -403 for `deactivate-snap` with `back_to` too, because that activates a snap.
   `configs` (7.45.0+) creates a realm and a configuration, shoots a snap
   and runs `deactivate-snap`, and passes the gate with `create-yuno`. It gets
   -403 for `install-binary`, `run-yuno`, `delete-config`, `activate-snap`,
   `open-console` and `list-yunos`.
   `console` (7.45.0+) opens a console, types in it and gets the answer of
   the console, lists it and closes it. It gets -403 for `list-yunos`,
   `install-binary`, `run-yuno` and `command-yuno`. `center` gets -403 for
   `open-console`: a console is a shell, and only the role `agent-console`
   gives it.
   `can-execute` (7.42.3+) says what `reader` and `center` can run of five
   commands, and then each one runs its command: the gate does what
   `can-execute` said. It says `known: false` for a command that the agent
   has not, it takes a name in capitals, and with no name it answers for all
   the commands. Root can run everything. `deployer`, with no `agent-read`,
   gets -403.
4. `operator` runs `run-yuno` (it passes the gate) and `command-yuno` of
   `get-global-trace` (it passes the permission `command-yuno`: no yuno
   runs). It gets -403 for `command-yuno` of `set-global-trace`, with the
   inner command named in the answer, for `command-yuno` of
   `GET-global-trace` (not a plain name), and for `install-binary`.
5. `nobody` cannot open a session: *"User has not authz in service"*.
6. A `logcenter^x` runs in the sandbox. `guarded` sends `command-yuno` to a
   service that is not denied, and the yuno answers. It gets -403 for each
   name of a denied service: `logcenter`, `LogCenter`, `__yuno__`,
   `__YUNO__`, `__root__`, `__Root__`, the name of the yuno (`x`, `X`),
   `__default_service__`, no service (the default service of the yuno is
   `logcenter`), and `Emailer`, as the role writes it. Up to 7.34.57 eight
   of them passed. `scoped` reaches `logcenter`, and gets -403 for
   `__yuno__`, `x` and no service.
7. `reader` and `counter` read the statistics of that yuno (`stats-yuno`).
   `reader` gets -403 for `stats=__reset__`, with no service and with each
   name of one. `counter` resets the ones of `logcenter`, by its name or with
   no service, and gets -403 for `LogCenter`, `__yuno__`, `x` and
   `__default_service__`. Root resets them. Up to 7.44.3 `reader` was able
   to reset them all.
8. The summary of the errors of `logcenter`. `reader` reads it
   (`display-summary`, by its child role `agent-read-log-summary`), and gets
   -403 for `reset-counters`, for `tail`, for the same command of another
   service, and with no service. `cleaner` runs `reset-counters`, and gets
   -403 for the rest, `list-yunos` too.
9. `can-execute` with `inner_commands` and with `stats=__reset__` (7.44.5+):
   in 6 and 7, `guarded`, `scoped`, `reader` and `counter` ask it before each
   command and for each name of the service, and the command does what
   `can-execute` said. In 8 it answers for three inner commands at the same
   time, and a name that is not plain is a no. It says the same when the yuno
   does not run, and a no when nothing says the yuno nor the service.
10. `center` stops that yuno with `kill-yuno` and starts it again with
    `run-yuno`, when its process is gone.

At the end the agent is stopped in order (SIGINT), and its log must have no
*"BAD gbuf_decref()"*, no *"system memory not free"*, 34 ERRORs *"No
permission to execute command"* (the refusals of the gate: `can-execute` adds
none), 24 *"No
permission to command-yuno of the command"*, 10 *"No permission to reset the
statistics of a yuno"* and one *"... of a command that is not a plain name"*.

Skipped (77) without the agent binary, the `logcenter` binary, `ip`, python
`websockets` or unprivileged namespaces.

## Run

```bash
ctest -R test_c_agent_leaf_gate --output-on-failure --test-dir build
```
