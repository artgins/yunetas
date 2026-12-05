# c_logcenter_file_mode test

Tests the mode of the log file of `C_LOGCENTER`
(`yunos/c/logcenter/src/c_logcenter.c`, compiled into this test).

The file holds the records of every yuno of the node, so it is made for the
user and the group of the yuno, as the log files of each yuno
(`tests/c/c_yuno_log_file_mode`): `0660`, the `rpermission` of the
environment (`0664`) without the bits of the other users. The attribute
`rpermission` of logcenter says another mode.

The yuno has two services: `logcenter` (`C_LOGCENTER` on
`udp://127.0.0.1:24330`, no summary by email, its log file
`/tmp/c_logcenter_file_mode/test/logs/logcenter.log`) and the driver
`C_TEST_FILE_MODE`, the default one.

1. The file is there before the yuno starts, with `0664`, as a version up to
   7.33.0 made it: the open narrowed it to `0660`.
2. The driver pauses logcenter (its file is closed), removes the file and
   plays logcenter again: the new file is `0660`.
3. The same with `rpermission` 436 (`0664`) written in logcenter: the new
   file is `0664`.

Up to 7.33.0 the file was `0664` in the three (there was no attribute): 1
and 2 are red there.

## Run

```bash
ctest -R test_logcenter_file_mode --output-on-failure --test-dir build
```
