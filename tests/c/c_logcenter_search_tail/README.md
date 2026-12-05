# c_logcenter_search_tail test

Tests what the commands `search` and `tail` of `C_LOGCENTER`
(`yunos/c/logcenter/src/c_logcenter.c`, compiled into this test) answer from
its log file.

The yuno has two services: `logcenter` (`C_LOGCENTER` on
`udp://127.0.0.1:24304`, no summary by email, its log file
`/tmp/c_logcenter_search_tail/test/logs/logcenter.log`, removed at the start
of each run) and the driver `C_TEST_SEARCH_TAIL`, the default one. From a
plain UDP socket the driver sends records in the sender's format
(`kernel/c/gobj-c/src/log_udp_handler.c`: priority, sequence in 8 hex, body,
crc in 8 hex), a NUL after each:

| Priority | Body's `msg`             | Note                                              |
|----------|--------------------------|---------------------------------------------------|
| INFO     | `zq-alpha one`           |                                                   |
| INFO     | `zq-beta "quoted" two`   | written with escapes in the file                  |
| WARNING  | `zq-alpha three`         |                                                   |
| INFO     | `zq-alpha four`          | ONE datagram holds this record, the next one      |
| INFO     | `five`                   | and the first half of the third; `five` has the   |
| INFO     | `zq-alpha six`           | text in a key and in a nested value only          |
| INFO     | `zq-gamma seven`         |                                                   |
| DEBUG    | `zq-alpha cut`, 20 times | cut in the middle of the string: not json         |
| INFO     | `zq-gamma eight`         |                                                   |
| INFO     | `zq-alpha nine`          |                                                   |

The datagram with two records and a half, and the one with the other half,
also check that `C_GSS_UDP_S` cuts the frames of a datagram at each NUL and
joins a frame that comes in two datagrams.

Then it asks logcenter's stats every 50 ms until `Info` is 8, at most 5 s
(`Warning` must be 1 and `Debug` 20), flushes the log file, and checks the
`msg` of the records each command answers, in order:

| Command                          | Answer                         |
|----------------------------------|--------------------------------|
| `search text=zq-alpha`           | one, three, four, six, nine    |
| `search text=zq-alpha maxcount=2`| one, three                     |
| `search text="quoted"`           | two                            |
| `search text=zq-alpha-key`       | nothing: the text is in a key  |
| `search text="zq-alpha nested"`  | nothing: a nested value        |
| `search text=zq-nothing`         | nothing                        |
| `tail lines=1`                   | nine                           |
| `tail lines=2`                   | eight, nine                    |
| `tail lines=3`                   | seven, eight, nine             |

A search reads the string values of the first level of each record. The cut
records are in the file and no command answers them; `tail lines=3` has to go
back over the twenty of them.

The test pins what the commands answer. It is green before and after the
change that made them parse only the records they can answer (after 7.33.0:
a search skips a record whose text has neither the text searched nor a
backslash, a tail parses the last records only).

Then the driver removes the log file and asks again: `search text=zq-alpha`
and `tail` must each answer `result` -1, no `data`, and a `comment` that
starts with the yuno (`gobj_yuno_role_plus_name()`) and names the file; each
one logs an ERROR, *"Cannot open log file"*. The file is removed before each
command: that ERROR goes to the same log file, and the handler makes it
again. Up to 7.33.0 both answered `result` 0 and an empty list, as a search
that matches nothing: this part is red there.

## Run

```bash
ctest -R test_logcenter_search_tail --output-on-failure --test-dir build
```
