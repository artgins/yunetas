# c_logcenter_bad_priority test

Tests `C_LOGCENTER` (`yunos/c/logcenter/src/c_logcenter.c`, compiled into
this test) with log records whose priority, the first byte of the frame, is
not `'0'`..`'9'` (`LOG_EMERG`..`LOG_MONITOR`).

The yuno has two services: `logcenter` (`C_LOGCENTER` on
`udp://127.0.0.1:24302`, no log file, no summary by email) and the driver
`C_TEST_BAD_PRIORITY`, the default one. From a plain UDP socket the driver
sends six records in the sender's format
(`kernel/c/gobj-c/src/log_udp_handler.c`: priority, sequence in 8 hex, body,
crc in 8 hex), a NUL after each:

| First byte | Body's `msg`    | What logcenter does                                 |
|------------|-----------------|-----------------------------------------------------|
| `'6'`      | `record before` | filed (INFO): the test captures it                  |
| `0x20`     | `bad 1`         | the WARNING, `priority_byte` 32, `records` 1        |
| `'/'`      | `bad 2`         | nothing said (inside the minute)                    |
| `':'`      | `bad 3`         | nothing said                                        |
| `0xFF`     | `bad 4`         | nothing said                                        |
| `'6'`      | `record after`  | filed (INFO)                                        |

Then it asks logcenter's stats every 50 ms until `Info` is 2 (the records are
processed in order, so the four bad ones are done by then), at most 5 s, and
checks that `Warning` is 1 (the one of logcenter itself) and the other six
(`Alert`, `Critical`, `Error`, `Debug`, `Audit`, `Monitor`) are 0.

The captured log must be, in this order: the two INFO records around ONE
WARNING *"Log record with an invalid priority, not written"*, and the
driver's verdict.

Up to 7.33.0 nothing was said for a bad priority: this test is red there
because the WARNING is missing. The bytes `0x20` and `'/'` also added 1 to a
word BEFORE `priority_counter[]` (indices -16 and -1): that write is not seen
from outside in general, only by a sanitised build of this test (the recipe
is in `docs/doc.yuneta.io/test_suite.md`). The warning said again after the
minute is not covered.

That write was seen once, by chance: in the binary of this test built with
gcc in RelWithDebInfo, the word 128 bytes before `priority_counter[]` is the
`result` of `main.c`, so on 7.33.0 the record `0x20` turned the -1 of the
failed log check into 0 and the test PASSED. That is why `cleaning()` assigns
the result of the log check instead of adding it, and why `main()` refuses a
`result` above 0. The layout belongs to the compiler: do not count on it to
detect the write.

## Run

```bash
ctest -R test_logcenter_bad_priority --output-on-failure --test-dir build
```
