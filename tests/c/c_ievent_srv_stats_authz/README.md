# c_ievent_srv_stats_authz test

Tests the authorization of the stats requests of a peer (`EV_MT_STATS`),
checked by `C_IEVENT_SRV` (`kernel/c/root-linux/src/c_ievent_srv.c`) when the
yuno sets `enable_stats_authz`.

One yuno holds both sides: a `C_IEVENT_SRV` gate on `ws://127.0.0.1:7961`,
the default service `tester` with one resettable stat (`hits`, `SDF_RSTATS`),
and three `C_IEVENT_CLI` authenticated as `nobody`, `reader` and `admin` by
the test's authentication parser. The test's authz checker gives `reader`
the global `__read_stats__` and `admin` `__read_stats__` and
`__reset_stats__`. `hits` is written to 5 before each request, and each
client asks with `gobj_stats()` on its link:

| # | Gate | Who | Asks | Answer | `hits` after |
|---|------|-----|------|--------|--------------|
| 0 | off | `nobody` | `__reset__` | 0 | 0 |
| 1 | on | `nobody` | read | -403 | 5 |
| 2 | on | `nobody` | `__reset__` | -403 | 5 |
| 3 | on | `reader` | read | 0, its data says `hits` 5 | 5 |
| 4 | on | `reader` | `__reset__` | -403 | 5 |
| 5 | on | `admin` | `__reset__` | 0 | 0 |

A refusal carries the comment *"No permission to read stats"* (or *"... to
reset stats"*) and no data. The refusals are WARNINGs (`MSGSET_AUTH`), one
per channel and 10 s: the one of step 1 and the one of step 4 are written,
the one of step 2 (the channel of step 1) is counted. The checker is asked
only with the gate on: `__read_stats__` five times and `__reset_stats__`
twice (a reset asks the read first), each time with the `stats` name the
permission declares.

Up to 7.33.0 nothing asked the two permissions: against the unpatched
sources steps 1, 2 and 4 are answered 0 and the checker is never asked.

Mutants killed:

- The gate read from `enable_command_authz` (step 1 is answered 0: the test
  never sets that one).
- A reset asked `__read_stats__` only (step 4 resets).
- The check without the gate (step 0 is refused).
- The permission asked and its refusal not applied (steps 1, 2 and 4 are
  answered 0).

## Run

```bash
ctest -R test_c_ievent_srv_stats_authz --output-on-failure --test-dir build
```
