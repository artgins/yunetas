# c_logcenter_refused_records test

Tests `C_LOGCENTER` (`yunos/c/logcenter/src/c_logcenter.c`, compiled into
this test) with the records of a peer that it refuses: a frame under 17
bytes, a first byte that is not `'0'`..`'9'`, a body that starts with `{`
and is not json, and a field of another type than its own. Any process that
reaches the UDP port sends as many as it wants, so each cause is said with
ONE WARNING (`msgset` `Protocol`, no stack), then at most one per minute
with the count.

The yuno has two services: `logcenter` (`C_LOGCENTER` on
`udp://127.0.0.1:24303`, no log file, no summary by email) and the driver
`C_TEST_REFUSED_RECORDS`, the default one. From a plain UDP socket the driver
sends, in this order (a record is in the sender's format,
`kernel/c/gobj-c/src/log_udp_handler.c`, a NUL after it):

| What is sent                                   | What logcenter does                                    |
|------------------------------------------------|--------------------------------------------------------|
| `'6'`, `record before`                         | filed (INFO): the test captures it                     |
| 5 NUL bytes in ONE datagram: five empty frames | the WARNING *too short*, `len` 0, `priority_byte` -1, `records` 1 |
| `6ABC`                                         | nothing said (too short, inside the minute)            |
| `0x20`, `{"msgset":"Test","msg":"bad cut`      | the WARNING *invalid priority*, `priority_byte` 32, and nothing about its json |
| `'7'`, `{"msgset":"Test","msg":"debug cut`     | filed (DEBUG); nothing said: DEBUG is not in the summary, so it is not parsed |
| `'2'`, `{"msgset":"Test","msg":"cut 1`         | filed (CRITICAL); the WARNING *not json*, `priority_byte` 50, `records` 1 |
| `'2'`, `{"msgset":"Test","msg":"cut 2`         | filed (CRITICAL); nothing said                         |
| `'4'`, `{"msgset":1,"msg":"typed 1"}`          | filed (WARNING); the WARNING *field of the wrong type*, `priority_byte` 52, `records` 1 |
| `'4'`, `{"msgset":"Test","msg":"path NOT FOUND typed 2","path":7}` | filed (WARNING); nothing said      |
| `'4'`, `{"msgset":"Queue","msg":"typed 3","queue_size":"big"}` | filed (WARNING); nothing said          |
| `'6'`, `record after`                          | filed (INFO)                                           |

The order is part of the test. The record with the bad priority and the
DEBUG one go BEFORE the first record that is parsed and is not json: a parse
of either would be the first *not json* and would be said, with its own
`priority_byte` (32 or 55) in place of 50.

The records that are not json and are parsed go as CRITICAL, a priority the
capture of the test leaves out (`main.c`): a record that is not json is
something it cannot match.

Then it asks logcenter's stats every 50 ms until `Info` is 2 (the records are
processed in order, so the others are done by then), at most 5 s, and checks
that `Critical` is 2, `Warning` 7 and `Debug` 1 (a record refused by its json
or by a field is still counted by its priority) and the other four are 0. The 7
warnings are 3 records and the 4 that logcenter itself writes.

The captured log must be, in this order: `record before`, *"Log record too
short, not written"*, *"Log record with an invalid priority, not written"*,
*"Log record is not json, not in the summary"*, `typed 1`, *"Log record with
a field of the wrong type"*, `path NOT FOUND typed 2`, `typed 3`, `record
after`, and the driver's verdict.

Up to 7.33.0 each frame under 17 bytes was an ERROR *"gbuffer too small"*
(six here), each record that is not json a WARNING *"frame is not json"*
with a dump of its bytes (four here, the DEBUG one and the one with the bad
priority too), and each field of another type an ERROR *"path MUST BE a json
str"* (or *integer*) with a stack (three here): this test is red there. The
warning of each cause after the minute is not covered.

## Run

```bash
ctest -R test_logcenter_refused_records --output-on-failure --test-dir build
```
