# c_agent22_authz_replica test

agent22 opens the store of users and roles of the main agent as a read-only
replica. This test runs both real agents and makes sure that agent22 obeys what
the main agent writes, with no restart of agent22.

The sandbox is the one of `c_agent22_write_tty`: namespaces of its own
(`unshare -rmn --pid --fork --mount-proc`), a tmpfs on `/yuneta`, a
`/etc/passwd` where uid 0 is `yuneta`, and a loopback nobody else sees. The
control center of that test (`control_center.py`) asks agent22 for
`list-stored-packages` with an operator assertion. Between two requests,
`ycommand` writes the user in the main agent.

The test builds nothing. It uses the binaries of the build dirs of
`yunos/c/yuno_agent22`, `yunos/c/yuno_agent` and `utils/c/ycommand`. It is
skipped (exit 77, with the reason) when a binary is missing, the machine does
not allow unprivileged namespaces, or there is no `openssl` or `ip`.

## What it pins

1. A user that does not exist: `no-permission`.
2. The user created with the role: allowed.
3. The role taken away with `unlink-nodes`: `no-permission`.
4. The role given again with `link-nodes`: allowed.
5. The user disabled: the operator is refused. Enabled: allowed.
6. The user deleted: `no-permission`.
7. The main agent restarted with a new user in the `initial_load` of its json,
   as after `set-leaf`: allowed.
8. Both agents end in order, with no memory left, and agent22 logs no ERROR.

## Run

```bash
ctest -R test_c_agent22_authz_replica --output-on-failure --test-dir build
```
