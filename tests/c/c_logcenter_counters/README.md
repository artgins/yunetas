# c_logcenter_counters test

Tests what the counters of `C_LOGCENTER`
(`yunos/c/logcenter/src/c_logcenter.c`, compiled into this test) count: the
records that never arrived, and the records of one log file.

`logcenter` listens on `udp://127.0.0.1:24337`, with
`send_summary_disabled`. Its log file is
`/tmp/c_logcenter_counters/test/logs/logcenter.log`, with a maximum size of
1 MB.

1. The driver sends INFO records with the sequence of each one:

   | Records | What `logcenter` does |
   |---|---|
   | Three with each of two udp handlers of the process (`udpc_open()`), in turns | Each handler numbers its own records: none is lost |
   | 5, 6 from a plain socket | The first record of a sender loses nothing |
   | 9 | Two records are lost: the WARNING *"Log records lost on their way to logcenter"*, `records` 2 |
   | 8 | It was late, not lost |
   | 12 | Two more are lost, inside the minute of the WARNING: not said |
   | 0, 1 | Another process with the same port |
   | 2000002 | A jump of more than a million: another process, not a loss |
   | 7 | Far behind the last one: another process, and its first records did not arrive |
   | 7 | The same datagram again. This process lost nothing, so the count stays |
   | 9 | One record is lost |

   The stats and `display-summary` must say `Lost` 4, `Info` 17, and `Warning` 1.
   The warning is the one that logcenter itself writes for the lost records.
2. The test makes the log file longer than its maximum, so the next record begins
   a new file. The counters begin with it: `Info` 1, `Lost` 0, and the summary has
   only that record.

Up to 7.44.5 a lost record was not counted, and the sequence was one for the whole
process, so two handlers left gaps to each other. With `send_summary_disabled`, a
new file did not reset the counters. With the summary enabled, the record that
begins a file was counted in the file before.

## Run

```bash
ctest -R test_logcenter_counters --output-on-failure --test-dir build
```
