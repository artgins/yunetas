# c_logcenter_summary_bound test

Tests `C_LOGCENTER` (`yunos/c/logcenter/src/c_logcenter.c`, compiled into
this test) with what any process that reaches its UDP port can do to it with
records that are well formed: make the summary grow with a new name in each
record, and restart the node with a record of the msgset `Queue`.

The yuno has two services: `logcenter` (`C_LOGCENTER` on
`udp://127.0.0.1:24305`, no log file, no summary by email,
`max_summary_keys` 5, `restart_on_alarm` with `queue_restart_limit` 10000,
and `exit 3` as its `restart_yuneta_command`) and the driver
`C_TEST_SUMMARY_BOUND`, the default one. From a plain UDP socket the driver
sends, in this order (WARNING records but the last):

| Record (`msgset` / `msg`)                          | What logcenter does                                   |
|----------------------------------------------------|-------------------------------------------------------|
| `Queue` / `Queue opened: the gate accepts messages`, no `queue_size` | NO restart. Entries 1 and 2 of the summary |
| `Flood` / `m1`                                     | entries 3 and 4                                       |
| `Flood` / `m2`                                     | entry 5: the summary is full                          |
| `Flood` / `m3`                                     | the WARNING *"Summary full"*, once. Counted as `Flood` / `(others)` |
| `Other` / `m4`                                     | counted as `(others)` / `(others)`                    |
| `Flood` / `m1`                                     | an entry the summary has: counted there (2)           |
| `Flood` / `path NOT FOUND x`, `path` `p1`          | `Flood` / `(others)` becomes a dict of details: `""` 1 (the `m3`), `(others)` 1 |
| `Queue` / `alarm`, `queue_size` 20000              | the restart command runs: its exit 3 is the ERROR *"The restart yuneta command failed"*. Counted as `Queue` / `(others)` |
| INFO `Test` / `record after`                       | counted as `(others)` / `(others)` of the infos       |

When logcenter's stats say `Info` 1 (the records are processed in order),
`display-summary` must give exactly this. The second record of `(others)` /
`(others)` is the WARNING *"Summary full"* of logcenter itself:

```json
"Global Warnings": {
    "Queue": {"Queue opened: the gate accepts messages": 1, "(others)": 1},
    "Flood": {"m1": 2, "m2": 1, "(others)": {"": 1, "(others)": 1}},
    "(others)": {"(others)": 2}
},
"Global Infos": {"(others)": {"(others)": 1}}
```

Then `reset-counters`, and two records more (`New` / `n1` as WARNING, `Test`
/ `record after the reset` as INFO): the summary takes entries again, and
holds those two alone.

The captured log must be, in order: the eight records up to `alarm` with
the WARNING *"Summary full"* after `m3`, the ERROR of the restart command
after `alarm` (and nowhere else), `record after`, the driver's verdict, the
two records after the reset, and the driver's second verdict.

Up to 7.33.0 there was no bound (every name got its entry), and the first
record ran the restart command: a record of the msgset `Queue` with no
`queue_size` counted as 10000. This test is red there.

## Run

```bash
ctest -R test_logcenter_summary_bound --output-on-failure --test-dir build
```
