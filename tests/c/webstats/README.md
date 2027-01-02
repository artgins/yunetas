# webstats test

Tests of the `webstats` yuno's gclasses (`yunos/c/webstats/src/c_webstats.c`
and `c_log_reader.c`, compiled into the test). The pure helpers of webstats
(`ip_literals.c`, `local_day.c`) are tested in `tests/c/helpers`.

## report_ready

The report a run publishes (`EV_REPORT_READY`) is the report of the day.

1. The access log holds 24 requests of 2026-09-01: `report-day` stores the day
   and publishes it (24 requests, all of them at 10h). `top_n` is 4. Four
   requests get a piece of the page (a script, a style): from a browser, from
   a headless Chromium, from a Firefox driven by Playwright (its user agent
   ends with the mark `Playwright`), and from a browser at an address of
   `internal_networks`. A program and an address of ours are no person: one
   of the four is a visitor. Up to 7.32.13 all four were visitors. The day
   has 10 clients. Two yunos at public addresses (user agent
   `yuneta-<version>`) and a browser at a private, a loopback and a link-local
   address are ours with no entry in `internal_networks`: no client and no
   visitor. `own_yunos` and the mail count the requests of the two yunos. Up to
   7.34.53 all five were clients. What a visitor writes must be bounded:
   - Three requests ask for a path of 606 bytes. The top paths, the top 404
     and `server_errors` keep it as a key of at most 512 bytes, cut between
     two characters and ended with `…`. `cut_keys` counts 3, 2 and 1 cuts.
     Up to 7.32.13 a key kept 4095 bytes.
   - The requests name seven vhosts, and `max_vhosts` is 5. The run keeps
     five names, and the requests of the other two add to `other_vhosts`
     (`past_cap` 2, and `truncated` says `by_vhost`, 2). `by_vhost` keeps the
     busiest 4, and `other_vhosts` adds up the fifth name too: 3 requests.
     All the vhosts add up to the 24 requests. Up to 7.32.13 a run kept up
     to 200000 names, and the record kept every name.
   - Two more browsers fetch a script, and `max_visitors` is 2. The day
     keeps 2 visitors, and the fetch of the third adds to
     `visitors.past_cap` (1): `truncated` says `visitors`, 1, and the mail
     says *"at least 2 visitors"*. The second visitor also fetches a script
     of `a.example`: the third pair of a vhost and a visitor, past the same
     cap (`visitors_by_vhost`, 1). `-` has 2 visitors and `a.example` 0. Up
     to 7.32.13 a run kept 200000 visitors, a fingerprint of each in the
     record, and up to 200000 visitors in the map of each vhost.
   - The top paths are in the order of their counts, 4 rows at most.

   What a visitor writes must not take a line out of the report:
   - Two probes of a scanner that sent a Basic user with a `[` (`[` and
     `[31/Aug/2026`, as nginx writes them). The stamp is the field before the
     request, so both are of the day: 2 probes. Up to 7.32.13 they were of no
     day.
   - A probe whose user agent is padded to 120 KB is read: 3 probes from 2
     clients. Up to 7.32.13 the reader of webstats skipped a line longer than
     64 KB, and the scanner was out of the probes.
   - Two access lines of 300000 bytes are skipped (`too_long` 2), and the
     line after them is read. An error line that is not UTF-8 (an overlong
     `/%C0%AE`) is repaired (`not_utf8` 1, its signature holds U+FFFD). The
     run logs ONE warning for both, *"Log lines skipped as too long, or
     repaired as not UTF-8"*. Up to 7.32.13 a long line overflowed the buffer
     of the reader (three ERRORs), the lines after it in its chunk were lost,
     and the error line was dropped with no word.

   The error log holds the notice of a reload and the warning of the `user`
   directive (no errors), and six errors that must
   each have their signature in the day (`top_n` rows, each with its sample), and the mail of the
   day must build (`preview-report`). nginx writes the error log with no
   escaping, so two of the errors carry text as a visitor asked for it:
   - A long path of three-byte characters. Its signature (511 bytes) and its
     sample (512 bytes) end inside a character. Up to 7.32.13 the day lost
     the signature, the run wrote to the freed signature (the log said
     *"json refcount 0"*), and the sample stayed empty.
   - A path of 330 quotes and three-byte characters. Escaped for the mail,
     its signature reaches the end of the cell inside a character. Up to
     7.32.13 the mail was not valid UTF-8, was not sent, and
     `preview-report` answered success with no body.
   - A path with a newline (`%0A`), which splits its error line in two. The
     visitor writes the second line: the date of the day, then three-byte
     characters where the time goes. The line is an error with no time, and
     it has its signature: 6 errors, 6 signatures. Up to 7.32.13 the time
     was taken from byte 11, inside a character, the signature was not
     built, and the run logged an ERROR with 512 bytes of the line.
2. Between the two runs, the memory of the first one is freed: what is left
   (the store's, 31 KB) is less than half of what the run held when it
   published (143 KB). Up to 7.32.13 the maps of a run stayed until the next
   run, a day later. This check runs only in a build with
   `CONFIG_DEBUG_TRACK_MEMORY`, the only one where gbmem counts the memory
   (`get_cur_system_memory()` is 0 in the others, as on the nodes).
3. The access log is emptied, as when the day rotated away, and
   `report-day` runs again: it reads nothing, keeps the stored day (the
   warning *"Read nothing for a day already stored with data, keeping the
   stored one"*) and must publish THAT one, 19 requests. Up to 7.25.20 the run
   mailed the stored report and published the empty one it read.
   Between the two runs the day is stored again with a top-level `"gbuffer"`
   key, as a foreign or tampered record has it: the second run drops
   the key with the warning *"A stored report with a 'gbuffer' key, a binary
   field name: dropped"* and publishes the day. Up to 7.30.17 the publish
   took the integer for a gbuffer (`kw_incref()`, SIGSEGV).
4. The live access log is set three hours older than its `.1`, as when the
   web server never followed a rotation. Webstats logs the WARNING of the
   stalled rotation, and `list-sources` answers -1 with a comment in English
   that names both files and the gap. Up to 7.32.13 the comment was in
   Spanish.

No mail is sent (`send_email: false`, `send=0`), no registry is asked
(`whois_enabled: false`). The logs and the store live under
`/tmp/test_webstats_report_ready`, rebuilt at each run.

After those runs, `send-today` runs with one request of today in the access
log. The driver is the email service of webstats, so it receives the mail,
with `send_email` off. The subject and the mail must say that the day is not
over, and `get-report` must find no report of today.

## `schedule_slot`

The day a scheduled run reports is the day before its slot, the
`report_hour:report_minute` the schedule timer was armed for, not the day
before the moment the timer fires. The driver (`C_TEST_SCHEDULE_SLOT`) sets
the schedule to one minute ago, so the slot is tomorrow and its day is today,
and delivers `EV_TIMEOUT` to webstats at once: the timer firing before its
slot, as one a second early across midnight does with a `report_hour` of 0.
The run must report today. Up to 7.25.20 `ac_schedule()` took the day before
`time(NULL)` and reported yesterday. And when the run ends, the schedule
(`next_run`) must be the slot it served plus one calendar day: fired before
its slot and over before it too, the run found that slot still ahead and, up
to 7.25.20, armed it again. The day ran, and was mailed, twice. The logs are
empty, so the run also logs that nothing was read for the day. Logs and store
live under `/tmp/test_webstats_schedule_slot`.

## `missing_logs`

Which missing log files webstats reports. No path of the logs is configured,
so webstats takes the files of the nginx tree. The driver
(`C_TEST_MISSING_LOGS`) runs three checks:

1. The default files. `list-sources` must give the four files of the nginx
   tree (`access.log`, `error.log` and the `.1` of each), each one with
   `missing_ok: false`, and no file of another tree. Up to 7.34.0 the
   default was two trees, and `/etc/yuneta/webserver` named the one that
   must be there.
2. The reader. The driver makes a `C_LOG_READER` of a file that does not
   exist, first with `missing_ok` and then without it. Both publish
   `EV_LOG_ERROR`. With `missing_ok` the reader logs nothing. Without it, the
   reader logs the WARNING *"Cannot open log file"*.
3. The reader of a symbolic link, of a fifo and of a directory, with
   `missing_ok`. Each one publishes `EV_LOG_ERROR` and logs a WARNING. Up to
   7.46.0 the reader read the file that the link names, and the open of the
   fifo stopped the yuno.

`rotation_stall_minutes` is 0, so the test does not look at the logs of the
web server of the machine. The store lives under
`/tmp/test_webstats_missing_logs`, rebuilt at each run.

## `failed_bans`

A ban that fail2ban counted and did not apply. The driver
(`C_TEST_FAILED_BANS`) writes a `fail2ban.log` of two days, with the lines as
fail2ban 1.1.0 writes them, and asks `report-day` for each day:

1. The first day has four bans of three clients, and three actions failed: two
   of `sshd` with `nftables`, and one of the web jail. The record counts them by
   jail and action (`fail2ban.failed_by_jail`), the row of the scanner has
   `failed: 1`, and the mail has the line in "Needs attention". The errors of
   the command, an unban that failed and a ban that failed the day before do not
   count.
2. The second day has one ban, and it did not fail. The counters are 0, and the
   mail says nothing of failed bans.

Up to 7.42.4 webstats dropped the lines of the failures, and it reported those
clients as banned. The logs and the store live under
`/tmp/test_webstats_failed_bans`, rebuilt at each run.

## `attention`

What needs attention in the report goes to the log, one ERROR for each thing.
The driver (`C_TEST_ATTENTION`) writes the logs of three days, the two days
before today and today, and asks four reports:

1. `report-day` of the day before yesterday, which has one status 5xx. It logs
   nothing, because a rebuild tells nothing.
2. `analyze-now`. Yesterday has two statuses 5xx, one error that the day before
   had too, and 25 new ones. That is 26 things: 19 records, and a last one for
   the other 7 (`reason` is `(others)`). The `text` of a record is the line of
   the mail with no markup. One of the paths has a tag, an ampersand, a quote
   and a letter of two bytes. The mail (`preview-report`) has the 26 lines.
3. The log of yesterday has no fault now, and `analyze-now` runs again. It logs
   nothing.
4. `send-today`, and today has a status 5xx. It logs nothing of it, because the
   day is not over.

The days are the ones of the clock (`test_days.h`), because the run that tells
is the run of yesterday. The records are in the list of expected logs of
`main_attention.c`. The logs and the store live under
`/tmp/test_webstats_attention`, rebuilt at each run.

## `email_waits`

The reports wait when the email service does not take them. The `emailsender` of
the yuno is a real `C_IEVENT_CLI`. The server of that link is a raw websocket
gate on `ws://127.0.0.1:7918`, with no `C_IEVENT_SRV`. The access log has 14
days, and the day `n` has `n` requests, so the subject of each mail says its day.

1. The link is down. The reports of the days 1 and 2 wait. A WARNING says each.
2. The report of the day 3 looks up its client in a registry that never answers
   (`127.0.0.1:7919`). So webstats is in `ST_LOOKING_UP`, where its own lookup
   client publishes `EV_ON_OPEN` too.
3. The server refuses the first identity card. The reports wait.
4. The server accepts the second card. The mails of the days 1 and 2 arrive in
   order, with webstats still in `ST_LOOKING_UP`. The lookup ends by its timeout
   (3 seconds), and the mail of the day 3 arrives.
5. The server drops the session, and the reports of the days 4 to 14 wait. The
   one of the day 4 is lost, and a WARNING says it. The test pauses webstats with
   the other ten waiting: a WARNING says that they are lost.
6. The session opens again. No other mail arrives.

The server fails the test for a frame that is not an identity card nor a mail.
So the subscription of webstats to the `EV_ON_OPEN` of the link must not reach
the remote yuno (up to 7.44.5 `C_IEVENT_CLI` sent it). Up to 7.42.4 webstats did not look at the answer of the
`emailsender`, and the mails of the days 1 and 2 were lost.

The logs and the store live under `/tmp/test_webstats_email_waits`, rebuilt at
each run.
