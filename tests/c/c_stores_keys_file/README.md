# c_stores_keys_file test

Tests `keys_file` in the classes that make a store of their own: `C_AUTHZ`,
`C_TASK_MANAGER`, `C_EMAILSENDER`, `C_MQTT_BROKER`, `C_WEBSTATS` and
`C_PROGRAM_RUNNER`. Each class is one test of ctest, with its name as the
argument of the program: `authz`, `tasks`, `emailsender`, `mqtt_broker`,
`webstats` and `program_runner`. With no argument the program tests all of them.

A test is a series of yunos, one process each, over the same work directory. Each
one has the service of the class. A text goes to the store by the usual way of the class: a
role, the parameters of a task, the subject of an email, a group of clients, a
day of statistics, or the description of a tool.

| Run | The keys | What must happen |
|---|---|---|
| 1 | New ones | The class works. The text is read, and it is in no file in clear. Each store has the mark of an encrypted one |
| 2 | After a rotation | The text is read, and a second record is written with the new version |
| 3 | The old copy of the file, with no second version | `C_AUTHZ` and `C_TASK_MANAGER` do not open their store, and the broker does not play. The others go on with a WARNING |
| 3, again | The same, and the store does not say which versions it has (`authz`, `tasks`, `mqtt_broker`) | The class finds it when it reads the records, and does not use the store |
| 4 | None, with `on_critical_error` 0 (`authz`, `tasks`, `emailsender`) | The yuno is up and does not use the store |
| 5 | None, with the default of the class | The yuno exits with code 0 at its start |
| 6 | All of them again | The text is read: the runs with no keys damaged nothing |
| 7 | Keys that only read (`"encrypt": false`), then their old copy, and then none (`authz`, `tasks`, `mqtt_broker`) | The store has no mark of an encrypted one. With the old copy and with none the class does not use it, because the encrypted records of before are there |

In each run the ERRORs of the log are the expected ones, and no more. The memory
is checked at the end of each run.

The work directories are `/tmp/test_stores_keys_file.<pid>.<n>`. A test that
passes deletes its own.

## Run

```bash
ctest -R c_stores_keys_file --output-on-failure --test-dir build
```
