(yuno-logcenter)=
# `logcenter`

Centralized log collector for a node. Every yuno ships its log records to
`logcenter` over UDP (the peer of the kernel's `to_udp` log handler, default
`udp://127.0.0.1:1992`). `logcenter` counts them by priority, writes them to
size/disk-guarded rotatory files, aggregates a summary report, watches free
disk/memory, and can e-mail the report or even restart the node on a queue
alarm.

## Architecture

```
C_LOGCENTER            <- counting, rotation, summary, monitoring, self-heal
    > C_GSS_UDP_S      <- UDP server (udp://127.0.0.1:1992), receives log records
    > C_TIMER          <- periodic disk/memory monitor
```

Summary e-mails are sent by publishing `EV_SEND_EMAIL` to the `emailsender`
service (see [`emailsender`](emailsender.md)).

### Wire format

Each UDP datagram from the `to_udp` handler is:

```
<priority:1 char><sequence:8 hex><message bytes...><crc:8 hex>
```

`logcenter` computes the trailing CRC and tracks the sequence (a mismatch or
a gap is only logged under the `debug` trace; the record is filed all the
same), strips both, then files the message. If the message body is JSON
(`{...}`) it is also folded into the summary tree.

The priority is one character, `'0'` to `'9'` (`LOG_EMERG` to `LOG_MONITOR`),
the sequence is 8 hex digits in upper case, and the CRC is the sum of every
byte before it (priority, sequence and message), in 8 hex digits too. An INFO
record (priority `6`) with sequence 161:

```
6000000A1{"msgset":"Info","msg":"hello"}00000BEA
```

A record whose first byte is anything else is counted in no stat and written
to no log, and `logcenter` says it with the WARNING *"Log record with an
invalid priority, not written"* (`peername`, `priority_byte`, `len`,
`records`): the first one, then at most one per minute with the records
since. A yuno whose `to_udp` handler is not in the Yuneta output format
shows up this way. Up to 7.33.0 nothing was said, and a first byte below
`'0'` added 1 to a word of memory before the counters of the priorities.

Three more refusals are said the same way, each with its own minute (any
process that reaches the UDP port sends as many as it wants):

| Record | WARNING | What happens to it |
|---|---|---|
| under 17 bytes (priority, sequence and crc), an empty frame included | *"Log record too short, not written"* | counted in no stat, written to no log |
| first byte not `'0'`..`'9'` | *"Log record with an invalid priority, not written"* | the same, and its body is not parsed |
| priority of the summary, body starts with `{` and is not json | *"Log record is not json, not in the summary"* | written and counted by its priority, left out of the summary |
| `msgset`, `msg`, `path`, `attr`, `event` or `queue_size` of another type than its own | *"Log record with a field of the wrong type"* | written and counted by its priority; in the summary without that field, out of it when the field is `msgset` or `msg` |

Only the records of the summary are parsed: alert, critical, error, warning
and info. The others (debug, audit, monitor, emergency, notice) are written
as they come, json or not. `priority_byte` is the first byte of the frame
(-1 for an empty one), for example:

```json
{"msgset": "Protocol", "msg": "Log record too short, not written", "peername": "127.0.0.1:40112", "priority_byte": -1, "len": 0, "records": 1400, "next_warning_in_ms": 60000}
```

and a record that gets the last warning (`msgset` must be a string):

```json
{"msgset": 1, "msg": "Queue full"}
```

Up to 7.33.0 each short frame was an ERROR *"gbuffer too small"* -- one per
NUL byte of a datagram --, each record that is not json a WARNING *"frame is
not json"* with a dump of its bytes, whatever its priority, and each field
of another type an ERROR *"path MUST BE a json str"* with a stack.

A record longer than one datagram (1500 bytes) is sent in PIECES, a NUL after
the last one. [`C_GSS_UDP_S`](#gclass-c-gss-udp-s) joins the pieces per PEER,
`"ip:port"` of the sending yuno, so the long records of two yunos that arrive
interleaved come out whole. Up to 7.25.4 every peer shared one channel, and
such records were joined into one corrupt record -- one real cause of
*"json_load_callback() FAILED"* on logcenter, written off until then as UDP
noise.

`pause-yuno` and `play-yuno` of `logcenter` stop and start its UDP server,
which opens a new socket and a new read on it. Up to 7.25.4 the read went on
with the number of the socket the pause had closed -- the log file opened by
the play just before sometimes got that number -- and `logcenter` stopped receiving with
nothing logged. See [`C_UDP_S`](#gclass-c-udp-s) (*Stop and start again*).

## What it does with each record

```{figure} ../_static/logcenter_pipeline.svg
:alt: A UDP datagram (priority, sequence, message, crc) arrives at C_GSS_UDP_S; logcenter verifies the CRC and sequence, strips the framing, then fans out — counts by priority, writes a disk-guarded rotatory file, and if the body is JSON folds it into a summary tree; the summary is e-mailed and can restart the node on a queue alarm.
:width: 100%

One datagram fans out three ways; only JSON bodies reach the summary tree.
```

1. **Counts** it by syslog priority — Alert, Critical, Error, Warning, Info,
   Debug, Audit, Monitor.
2. **Writes** it to a rotatory log file under the yuno's `logs/` directory,
   named from `log_filename` (mask `DD/MM/CCYY-W-ZZZ`). Rotation is bounded by
   `max_rotatoryfile_size` and pauses when free disk drops below
   `min_free_disk`. Each NEW file (a new day, or a size rotation) sends the
   summary e-mail and then resets the counters and the summary trees. With
   `send_summary_disabled` it does neither: no e-mail, and the counters go on
   adding up until `reset-counters` or a restart (they are not persistent).
   The same file opened again after a write that failed (a quota, no inodes,
   `EIO`) or after an `rm` is not a new file: no e-mail. When the new file of
   a day cannot be opened at once, its e-mail goes at the first open that
   works, once. A `log_filename` with no date letter (`logcenter.log`) is
   one file for ever: it is appended to at every start, never emptied by a
   date. See [rotatory](#rotatory-file-names).
3. **Aggregates** JSON records into a summary grouped by `msgset` → `msg` →
   count (separately for errors, warnings, infos).

## Configuration

Inspect the effective config at runtime with
`ycommand command-yuno id=<id> service=__yuno__ command=view-config`.

| Attribute | Default | Purpose |
|-----------|---------|---------|
| `url` | `udp://127.0.0.1:1992` | UDP server to receive log records |
| `from` | *(required)* | From address for the summary e-mail |
| `to` | *(required)* | Recipient(s) of the summary e-mail (`,`/`;` separated) |
| `subject` | `Log Center Summary` | Summary e-mail subject |
| `log_filename` | `W.log` | Rotatory file name (mask `DD/MM/CCYY-W-ZZZ`) |
| `max_rotatoryfile_size` | `600` | Max log file size (MB) before rotating |
| `rotatory_bf_size` | `10` | Rotatory write buffer (MB) |
| `min_free_disk` | `20` | Stop writing / warn below this % free disk |
| `min_free_mem` | `20` | Warn below this % free RAM |
| `send_summary_disabled` | `false` | Suppress summary e-mails |
| `restart_on_alarm` | `false` | Run `restart_yuneta_command` on a queue alarm |
| `restart_yuneta_command` | `/yuneta/bin/restart-yuneta -s` (where it exists, or else `yshutdown -s; … yuneta_agent --start …`) | Command run on alarm, with `sh -c` (with no signal blocked: up to 7.29.3 it ran with `system()`, which gave it the signals the yuno keeps blocked for its signalfd). `restart-yuneta` stops the yunos but logcenter and restarts the agent IN its systemd unit (`sudo -n systemctl restart yuneta_agent.service`). Up to 7.25.22, the default started the agent with `--start`, outside its unit, where systemd did not see it and the next boot did not start it. Config only: up to 7.25.21, `write-attr` was able to set it and persist it (`"global": {"logcenter.restart_yuneta_command": "..."}`) |
| `queue_restart_limit` | `0` | Only restart if reported `queue_size` ≥ this (cmd enforces ≥ 10000) |
| `timeout_restart_yuneta` | `3600` | Min seconds between restarts (must be ≥ 3600) |
| `timeout` | `1000` | Monitor tick (ms) |

## Commands

| Command | Parameters | Description |
|---------|------------|-------------|
| `display-summary` | — | Return the summary report (includes internal errors) |
| `send-summary` | — | E-mail the summary report now (via `emailsender`) |
| `enable-send-summary` / `disable-send-summary` | — | Toggle `send_summary_disabled` |
| `reset-counters` | — | Zero the priority counters and summary trees |
| `search` | `text`, `maxcount` | Search the stored log records |
| `tail` | `lines` | Output the last `lines` log records (default 100) |
| `restart-yuneta-on-queue-alarm` | `enable`, `queue_restart_limit`, `timeout_restart_yuneta` | Configure the queue-alarm self-heal |
| `help` | `cmd`, `level` | Command help |

The summary report (from `display-summary` / `send-summary`) looks like:

```json
{
    "Global Counters": { "Alert": 0, "Critical": 0, "Error": 2, "Warning": 39, "Info": 1185, "Debug": 1937, "Audit": 0, "Monitor": 0 },
    "Node Owner": "artgins",
    "Global Errors":   { "App": { "email NOT sent": 1 }, "Liburing": { "getaddrinfo() FAILED": 1 } },
    "Global Warnings": { "Info": { "No authz db, authz only to local access": 1 } },
    "Global Infos":    { "Connect Disconnect": { "Connected": 295, "Disconnected": 386 } }
}
```

## Monitoring & self-heal

- **Resource watch:** on its timer `logcenter` checks free disk and free RAM
  (each re-armed for 24 h after a check). When either falls to/below
  `min_free_disk` / `min_free_mem` it logs a warning and e-mails a report.
- **Queue-alarm restart:** when a record carries a `queue_size` field and
  `restart_on_alarm` is set with `queue_size ≥ queue_restart_limit`, it runs
  `restart_yuneta_command` with `sh -c`, throttled so a new restart cannot
  fire until `timeout_restart_yuneta` has elapsed. This is a last-resort
  watchdog for a node whose queues are runaway. It is off by default.

## Debugging

| GClass | Level | Shows |
|--------|-------|-------|
| `C_LOGCENTER` | `debug` | CRC/sequence mismatches on incoming datagrams |

Enable with
`ycommand command-yuno id=<id> service=__yuno__ command=set-gclass-trace gclass=C_LOGCENTER set=1 level=debug`.
