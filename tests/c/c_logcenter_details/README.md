# c_logcenter_details test

Tests what `C_LOGCENTER` (`yunos/c/logcenter/src/c_logcenter.c`, compiled into
this test) says of the errors that it receives: who, when and an example.

`logcenter` listens on `udp://127.0.0.1:24338`. Its log file is
`/tmp/c_logcenter_details/test/logs/logcenter.log`, with a maximum size of 1 MB. The
driver subscribes to its `EV_LOG_ERRORS`.

1. **The details.** A plain socket sends five records of three yunos, and the test
   logs a warning of its own. `display-summary details=1` must have one row for each
   warning or error. The row has its yunos, and its field `path` as `detail`. It has no example: only
   `display-summary-examples` gives the first record. The own warning is counted. Without `details` there are no rows.
   `previous=1` answers `-1`, because there is no previous file.
2. **The event.** One `EV_LOG_ERRORS` has the same rows, one for each yuno. It has the
   alert `mem_low` too, because the test sets `mem_alert_percent` 101.
3. **The filters.** `search` and `tail` by level, yuno, `msgset` and time. They
   refuse a level that is not a level, a date that is not a date, and a search with
   nothing to look for. A search that stops at its `maxcount` says it.
4. **Only errors.** With `log_errors_level` `error`, a warning is not in the event.
5. **A new file.** The test makes the log file longer than its maximum, so the next
   record begins a new file. `previous=1` has the counters and the details of the
   file before, with the examples in their own command, and the summary has only the new record.
6. **The reset.** `reset-counters keep_file=1` keeps the log file. `reset-counters`
   empties it.

## Run

```bash
ctest -R test_logcenter_details --output-on-failure --test-dir build
```
