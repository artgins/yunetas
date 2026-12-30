# c_agent22_source_node test

Runs the real `agent22` (`yunos/c/yuno_agent22/build/yuneta_agent22`) in a
sandbox, with the control center of
[`c_agent22_write_tty`](../c_agent22_write_tty/README.md)
(`control_center.py`). The test sends the commands of
[`DESIGN-build-projects.md`](../../../yunos/c/yuno_agent22/DESIGN-build-projects.md):
`build-projects`, `list-built-yunos`, `read-built-yuno`, `test-sdk`, and the
`-status` and `-stop` commands. A deploy center uses them on a node that builds from source.

```bash
ctest --test-dir build -R test_c_agent22_source_node --output-on-failure
```

`sandbox.sh` makes the node of the sandbox, in user, mount, network and pid
namespaces of its own:

- A git repository with one commit as the SDK, and an `outputs/` that says that
  commit.
- Nine registered projects, one for each case. Most of them are clones of one
  bare repository.
- A fake `yunetas` (written by `run_test.sh`). Its `pull` is a real `git pull`.
  Its `build` "installs" small scripts that answer `--print-role`. Its `test`
  writes what `ctest` writes.

A file `/yuneta/hold-build` or `/yuneta/hold-test` holds the job at that point,
so that the test can send commands while a job runs.

Six phases run at the same time: `projects`, `read`, `again`, `suite`, `stop` and
`development`. In `stop`, a `test-sdk` job is killed with a SIGKILL in its build, and
the next one puts the main agent back. The control center waits 2 seconds for each command, and with
one phase the test takes more than two minutes. The header of `run_test.sh` says
what each phase makes sure of.

The test ends with 77 (skipped) when the machine does not allow namespaces
without privileges, or when a tool is missing. It says which one.
