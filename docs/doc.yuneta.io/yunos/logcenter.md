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

Summary e-mails go in an event `EV_SEND_EMAIL` to the `emailsender` service
(see [`emailsender`](emailsender.md) and [The summary e-mail](#logcenter-summary-email)).

### Wire format

Each UDP datagram from the `to_udp` handler is:

```
<priority:1 char><sequence:8 hex><message bytes...><crc:8 hex>
```

`logcenter` computes the trailing CRC (a mismatch is only logged under the
`debug` trace, and the record is filed all the same) and follows the sequence
([The lost records](#logcenter-lost-records)), strips both, then files the
message. If the message body is JSON (`{...}`) it is also folded into the
summary tree.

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
| `msgset`, `msg`, `path`, `attr`, `event` or `queue_size` of another type than its own | *"Log record with a field of the wrong type"* | written and counted by its priority. In the summary without that field, out of it when the field is `msgset` or `msg` |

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

(logcenter-lost-records)=
### The lost records

UDP loses a datagram with no error on either side. The usual cause is a burst that
fills the queue of the socket of `logcenter`. Each udp handler numbers its records
from 0, so a jump in the sequence of a sender says how many records are missing.
`logcenter` counts them in `Lost`, next to the counters of the priorities, in the
stats and in the summary:

```
$ ycommand -c 'stats-yuno yuno_role=logcenter'
```

```json
{ "Alert": 0, "Critical": 0, "Error": 2, "Warning": 39, "Info": 1185, "Debug": 1937, "Audit": 0, "Monitor": 0, "Lost": 3 }
```

The first loss is a WARNING. After it there is at most one WARNING per minute, with
the records lost since the one before (`records`):

```json
{"msgset": "Protocol", "msg": "Log records lost on their way to logcenter", "peername": "127.0.0.1:40112", "sequence": 9, "last_sequence": 6, "records": 2, "next_warning_in_ms": 60000}
```

- A record that arrives late is taken out of the count of its sender.
- The sequence 0 is a new process with the same port, not a loss. The same goes for
  a sequence more than 100 behind the last one, and for a jump of more than a million.
- A yuno that cannot send a record keeps its port when there is no room to send. With
  another error it opens a new socket, so for `logcenter` it is a new sender, and the
  records lost there are not counted.
- `logcenter` does not know the records that a sender lost before the first one
  that arrived. So it does not count the records sent while `logcenter` was
  stopped. It counts the ones sent while it was paused.
- It follows 1000 senders. For one more, it forgets the first one.
- A yuno up to 7.44.5 with two udp handlers has one sequence for both. `logcenter`
  counts as lost the records that went to the other handler.

Up to 7.44.5 there was one last sequence for all the senders, so nobody knew that a
record was lost.

`pause-yuno` and `play-yuno` of `logcenter` stop and start its UDP server,
which opens a new socket and a new read on it. Up to 7.25.4 the read went on
with the number of the socket the pause had closed -- the log file opened by
the play just before sometimes got that number -- and `logcenter` stopped receiving with
nothing logged. See [`C_UDP_S`](#gclass-c-udp-s) (*Stop and start again*).

(logcenter-send-records)=
## How a yuno sends its records

A yuno sends its log to `logcenter` with a log handler of the type `udp`, in
`environment.daemon_log_handlers` of its configuration
(`environment.console_log_handlers` when it does not run as a daemon). The
templates of `yuno-skeleton` write it in the `main.c`:

```json
"environment": {
    "daemon_log_handlers": {
        "to_udp": {
            "handler_type": "udp",
            "url": "udp://127.0.0.1:1992",
            "handler_options": 255
        }
    }
}
```

| Key | Default | Purpose |
|---|---|---|
| `url` | *(required)* | The `url` of `logcenter`. The host is an IPv4 address, not a name |
| `handler_options` | `63` | The priorities that the handler sends, see below |
| `bindip` | *(none)* | Local address of the socket |
| `bf_size` | `0` | Longest record, in bytes. `0`: 256 KB. A longer record is not sent, and syslog says it |
| `udp_frame_size` | `0` | Longest datagram, in bytes. `0`: 1500. A longer record goes in pieces |
| `output_format` | `0` | `0`: the format of Yuneta. `logcenter` takes only this one |

`handler_options` is a sum of bits. Each handler has its own, so a yuno can write
everything in its own file and send only the errors:

| Bit | Priority or option |
|---|---|
| `1` | Alert |
| `2` | Critical |
| `4` | Error |
| `8` | Warning |
| `16` | Info |
| `32` | Debug: the traces |
| `64` | Audit: written with no header |
| `128` | Monitor |
| `256` | The record does not say its gobj (gclass, name, state). Alert and critical records say it all the same |
| `512` | The record has no `timestamp` |
| `1024` | An error, critical or alert record has its stack |
| `2048` | The json is indented |

| Value | What the handler sends |
|---|---|
| `7` | Alert, critical and error |
| `15` | The same and warning |
| `31` | The same and info |
| `63` | The same and debug |
| `255` | All |

For example, all the records in the file of the yuno, and the ones of priority
warning and above in `logcenter`:

```json
"daemon_log_handlers": {
    "to_file": {
        "handler_type": "file",
        "filename_mask": "mqtt_broker-W.log",
        "handler_options": 255
    },
    "to_udp": {
        "handler_type": "udp",
        "url": "udp://127.0.0.1:1992",
        "handler_options": 15
    }
}
```

`list-log-handlers` says the handlers of a yuno that runs. `add-log-handler` and
`delete-log-handler` change them until the yuno stops. In `add-log-handler`, no
`options` is `255`:

```bash
ycommand -c 'command-yuno id=<id> service=__yuno__ command=list-log-handlers'
ycommand -c 'command-yuno id=<id> service=__yuno__ command=add-log-handler name=errors type=udp url=udp://127.0.0.1:1992 options=7'
ycommand -c 'command-yuno id=<id> service=__yuno__ command=delete-log-handler name=errors'
```

### Send the records to another machine

`logcenter` writes each record with the log handlers of its own yuno. So a `udp`
handler in `logcenter` sends the records of the whole node, not only its own:

```bash
ycommand -c 'command-yuno yuno_role=logcenter service=__yuno__ command=add-log-handler name=to_center type=udp url=udp://10.0.0.5:1992 options=15'
```

The log handlers of `logcenter` are in the fixed part of its configuration, so the
handler is there until `logcenter` stops, and the command is necessary at each
start. The `logcenter` of the other machine must listen on an address that the node
can connect to:

```json
"kw": {
    "url": "udp://10.0.0.5:1992"
}
```

:::{warning}
Do not send records through a public network. The datagrams have no encryption and no
authentication: any machine on the way reads the records, and any machine that can
reach the port writes records. Use a private network or a tunnel, and set
`restart_on_alarm` only in a `logcenter` that listens on the loopback.
:::

Do not give a `logcenter` a handler with its own `url`. Each record that it writes
goes to it again, with no end.

## What it does with each record

```{figure} ../_static/logcenter_pipeline.svg
:alt: A UDP datagram (priority, sequence, message, crc) arrives at C_GSS_UDP_S; logcenter verifies the CRC and sequence, strips the framing, then fans out — counts by priority, writes a disk-guarded rotatory file, and if the body is JSON folds it into a summary tree; the summary is e-mailed and can restart the node on a queue alarm.
:width: 100%

One datagram fans out three ways; only JSON bodies reach the summary tree.
```

1. **Counts** it by syslog priority — Alert, Critical, Error, Warning, Info,
   Debug, Audit, Monitor -- and the ones that never arrived, Lost.
2. **Writes** it to a rotatory log file under the yuno's `logs/` directory,
   named from `log_filename` (mask `DD/MM/CCYY-W-ZZZ`). Rotation is bounded by
   `max_rotatoryfile_size`. While the free disk is below `min_free_disk`, the
   records are not written: they are counted, and they are lost for the file.
   The syslog says when the writing stops, when it begins again, and how many
   records were lost. Each NEW file (a new day, or a size rotation) sends the
   summary e-mail and then resets the counters and the summary trees: they are
   the ones of one file. With `send_summary_disabled` there is no summary e-mail, and the
   counters are reset all the same (up to 7.44.5 they went on adding up until
   `reset-counters` or a restart). The record that begins a file is counted in
   that file. The counters are not persistent. The summary of the file before stays in memory, see
   [The summary of the previous file](#logcenter-previous-summary).
   The same file opened again after a write that failed (a quota, no inodes,
   `EIO`) or after an `rm` is not a new file: no e-mail. When the new file of
   a day cannot be opened at once, its e-mail goes at the first open that
   works, once. A `log_filename` with no date letter (`logcenter.log`) is
   one file for ever: it is appended to at every start, never emptied by a
   date. See [rotatory](#rotatory-file-names).
3. **Aggregates** JSON records into a summary grouped by `msgset` → `msg` →
   count (separately for errors, warnings, infos). It also keeps
   [the details](#logcenter-summary-details) of the warnings and errors.

`logcenter` writes its own records to the same file. Its own warnings and errors are in the counters and in the summary
too (7.45.0+). Before, they were only in the file.

## Configuration

Inspect the effective config at runtime with
`ycommand command-yuno id=<id> service=__yuno__ command=view-config`.

| Attribute | Default | Purpose |
|-----------|---------|---------|
| `url` | `udp://127.0.0.1:1992` | UDP server to receive log records |
| `from` | *(required)* | From address for the summary e-mail. Empty: the service does not start, and the yuno [does not play](#c_yuno_status) |
| `to` | *(required)* | Recipient(s) of the summary e-mail (`,`/`;` separated). Empty: as with `from` |
| `subject` | `Log Center Summary` | The subject of the e-mails, after the name of the node: `<hostname>: <subject>`. Up to 7.48.1 it was not used |
| `log_filename` | `W.log` | Rotatory file name (mask `DD/MM/CCYY-W-ZZZ`) |
| `rpermission` | `0` | Mode of the log file, set in the config only. `0`: `0660`, the `rpermission` of the environment without the bits of the other users. Another mode as a decimal number: `436` is `0664`. See [The mode of the log file](#logcenter-file-mode) |
| `max_rotatoryfile_size` | `600` | Max log file size (MB) before rotating |
| `rotatory_bf_size` | `10` | Rotatory write buffer (MB) |
| `min_free_disk` | `20` | Stop writing / warn below this % free disk |
| `min_free_mem` | `20` | Warn below this % free RAM |
| `send_summary_disabled` | `false` | Suppress the summary e-mail of each day. The e-mail of low disk or memory goes all the same. It is persistent. See [the e-mail with no summary](#logcenter-no-email) |
| `max_summary_keys` | `5000` | Entries (a msgset, a msg, a detail of a msg) that the summary takes between two resets of the counters. `0`: no bound. See [The bound of the summary](#logcenter-summary-bound) |
| `summary_details` | five messages | The messages that have one entry for each value of a field: `{beginning of the msg: field}`. See [The details](#logcenter-summary-details) |
| `log_errors_level` | `warning` | What `EV_LOG_ERRORS` tells: `warning` (warnings and worse) or `error` (errors and worse). See [The errors when they happen](#logcenter-log-errors) |
| `log_errors_period` | `10000` | Milliseconds between two `EV_LOG_ERRORS`, `1000` at least |
| `mem_alert_percent` | `5` | The [alert](#c_yuno_alerts) `mem_low` starts when the available memory of the node is below this percentage. `0`: no alert |
| `restart_on_alarm` | `false` | Run `restart_yuneta_command` on a queue alarm |
| `restart_yuneta_command` | `/yuneta/bin/restart-yuneta -s` (where it exists, or else `yshutdown -s; … yuneta_agent --start …`) | Command run on alarm, with `sh -c` (with no signal blocked: up to 7.29.3 it ran with `system()`, which gave it the signals the yuno keeps blocked for its signalfd). `restart-yuneta` stops the yunos but logcenter and restarts the agent IN its systemd unit (`sudo -n systemctl restart yuneta_agent.service`). Up to 7.25.22, the default started the agent with `--start`, outside its unit, where systemd did not see it and the next boot did not start it. Config only: up to 7.25.21, `write-attr` was able to set it and persist it (`"global": {"logcenter.restart_yuneta_command": "..."}`) |
| `queue_restart_limit` | `0` | Only restart if reported `queue_size` ≥ this. With `0`, nothing restarts, also with `restart_on_alarm`. Below `10000`, `10000` is used, with a WARNING |
| `timeout_restart_yuneta` | `3600` | Min seconds between restarts. Below `3600`, `3600` is used, with a WARNING. With `0`, nothing restarts |
| `timeout` | `1000` | Monitor tick (ms) |

(logcenter-file-mode)=
### The mode of the log file

The file holds the records of every yuno of the node (peers, users,
commands, the kw of the events a yuno traces), so it is made for the user
and the group of the yuno: mode `0660`, as the log files of each yuno. A
file that is already there with a wider mode is narrowed when logcenter
opens it (at its play, and at each new file). No bit is ever added. Up to
7.33.0 it was `0664`: every account of the machine read it.

An account that is not in group `yuneta` and reads the file (a log shipper
of its own) no longer does: add it to the group, or give logcenter another
mode in its config, a decimal number (json has no octal):

```json
"global": {
    "Logcenter.rpermission": 436
}
```

`436` is `0664`, `416` is `0640`. The `logs` directory keeps the
`xpermission` of the environment (`02775`). `search` and `tail` are not
affected: logcenter reads its own file.

## Commands

| Command | Parameters | Description |
|---------|------------|-------------|
| `display-summary` | `details`, `previous` | Return the summary report (includes internal errors). `details=1` adds [who and when](#logcenter-summary-details) of each error. `previous=1` is [the summary of the previous file](#logcenter-previous-summary) |
| `display-summary-examples` | `previous` | The rows of `details=1`, each with [an example](#logcenter-summary-examples): its first record |
| `send-summary` | — | E-mail the summary report now (via `emailsender`). The answer is `-1` if `emailsender` does not take it, see [The summary e-mail](#logcenter-summary-email) |
| `enable-send-summary` / `disable-send-summary` | — | Toggle `send_summary_disabled`, and save it: it stays after a restart. The e-mail of low disk or memory goes all the same. See [the e-mail with no summary](#logcenter-no-email) |
| `reset-counters` | `keep_file` | Zero the priority counters and summary trees, and empty the current log file. With `keep_file=1` the log file stays (7.45.0+). `stats-yuno stats=__reset__` also empties the log file, and it has no `keep_file` ([who can do it](#reset-yuno-stats)) |
| `search` | `text`, `maxcount`, and the filters | [Search the stored log records](#logcenter-search), 1000 at most by default |
| `tail` | `lines`, and the filters | Output the last `lines` log records (default 100) |
| `restart-yuneta-on-queue-alarm` | `enable`, `queue_restart_limit`, `timeout_restart_yuneta` | Configure the queue-alarm self-heal. See [the example](#logcenter-queue-restart) |
| `help` | `cmd`, `level` | Command help |

(logcenter-search)=
### Search the log file

`search` and `tail` take these filters (7.45.0+). A record must agree with all of them:

| Parameter | The record |
|---|---|
| `text` | has the text in one of its strings. Only `search` takes it |
| `log_level` | has this level: `EMERG`, `ALERT`, `CRITICAL`, `ERROR`, `WARNING`, `NOTICE`, `INFO`, `DEBUG` or `MONITOR`. Another one is refused. So is `AUDIT`, because an audit record is in the file with no level |
| `log_yuno` | is of this yuno: `gate^one`, or `gate` for all the yunos of that role |
| `log_msgset` | has this `msgset` |
| `since`, `until` | is of this time or later, and of this time or earlier: `2026-12-30T10:00:00`, `2 hours ago` |

```bash
# the errors of one yuno in the last two hours
ycommand -c "command-yuno yuno_role=logcenter service=logcenter command=search log_level=ERROR log_yuno=gate^one since='2 hours ago'"
# its last 20 warnings
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=tail lines=20 log_level=WARNING log_yuno=gate^one'
```

- `search` needs a `text` or a filter. It reads the file from its beginning, and answers 1000 records at most.
  When it stops there, its `comment` says it. `maxcount` changes that number, and `maxcount=-1` answers all of them.
  Up to 7.44.5 there was no limit. For example, the first 5000 records of a text:
  `command=search text=Disconnected maxcount=5000`.
- The answer has the records up to this moment. Up to 7.44.5 it did not have
  those of the last two seconds.
- `tail` reads the last 16 MB of the file. It answers fewer records when that part has no more.
- The two commands run in `logcenter`, which receives no records meanwhile. A search in a file of hundreds of MB takes
  seconds, so use the filters.

`search` and `tail` read the log file (`log_filename`). When it cannot be
read they answer `result` -1 and the cause in `comment`, and log an ERROR
(*"Cannot open log file"*, with `path` and `serrno`). With no log file at all
(`log_filename` empty) the comment is *"No log file"*. Up to 7.33.0 they
answered `result` 0 and an empty list, the same as a search that matches
nothing:

```
$ ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=search text=Queue'
ERROR -1: logcenter^mynode: Cannot open log file '/yuneta/realms/.../logs/logcenter.log': No such file or directory
```

The summary report (from `display-summary` / `send-summary`) looks like:

```json
{
    "Global Counters": { "Alert": 0, "Critical": 0, "Error": 1, "Warning": 2, "Info": 1185, "Debug": 1937, "Audit": 0, "Monitor": 0, "Lost": 0 },
    "Since": "2026-12-30T00:00:01.0+0100",
    "Node Owner": "artgins",
    "Global Errors":   { "App": { "email NOT sent": 1 } },
    "Global Warnings": { "Info": { "No authz db, authz only to local access": 1 }, "Connect Disconnect": { "Cannot resolve the host to connect": 1 } },
    "Global Infos":    { "Connect Disconnect": { "Connected": 295, "Disconnected": 386, "The host to connect resolves now": 1 } }
}
```

`Since` is the time of the first count: the start of the log file, or the last `reset-counters`.

A `logcenter` of 7.44.5 or earlier does not know `details` and `previous`. It ignores them, and answers the current summary
with `result` 0. So a program looks at the answer: a summary with no `Since` is of an old `logcenter`, and an answer to
`previous=1` with no `Until` is not the previous summary.

(logcenter-summary-details)=
### Who and when (`details=1`)

The summary says how many times each error came. With `details=1` it also has `Details`: a list with one row for each
warning, error, critical and alert, the worst level first (7.45.0+):

```bash
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=display-summary details=1'
```

```json
"Details": [
    {
        "level": "WARNING",
        "msgset": "Parameter",
        "msg": "path NOT FOUND, default value returned",
        "detail": "device`id",
        "count": 3,
        "first": "2026-12-30T09:12:40.0+0100",
        "last": "2026-12-30T11:02:05.0+0100",
        "yunos": { "gate^one": 2, "gate^two": 1 }
    }
]
```

- `first` and `last` are the times at which `logcenter` received the first and the last record.
- `yunos` names 20 yunos at most. The others are in `(others)`.
- The list has 2000 rows at most. The counters of the summary have the rest.
- INFO records have no details.

`detail` tells apart the records that have the same `msg`. The attribute `summary_details` says which field of the
record it is: `{beginning of the msg: name of the field}`. These are the default ones:

```json
"kw": {
    "summary_details": {
        "path NOT FOUND": "path",
        "path MUST BE": "path",
        "GClass Attribute NOT FOUND": "attr",
        "Publish event WITHOUT subscribers": "event",
        "Web report needs attention": "reason"
    }
}
```

The last one is of [`webstats`](#webstats-attention) (7.48.1+). A value in the configuration of the yuno replaces all of them, so write the default ones too. Example, one entry for
each table of the errors of a database:

```json
"global": {
    "logcenter.summary_details": {
        "path NOT FOUND": "path",
        "path MUST BE": "path",
        "GClass Attribute NOT FOUND": "attr",
        "Publish event WITHOUT subscribers": "event",
        "Web report needs attention": "reason",
        "Cannot write in the table": "table"
    }
}
```

(logcenter-summary-examples)=
### An example of each error (`display-summary-examples`)

The command answers the same rows in `Details`. Each one has the field `example`, its first record (7.45.0+):

```bash
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=display-summary-examples'
```

```json
"example": { "timestamp": "2026-12-30T09:12:40.120000000+0100", "process": "gate^one", "msg": "..." }
```

- If the record has more than 1 KB, `example` is its first KB, as a string.
- With `previous=1`, the rows are of the previous file.
- It is a command apart because a record can have data that not everybody can see. A role of the agent that has only
  `display-summary`, for example `agent-read-log-summary`, does not get the examples. Whoever can use `search` and `tail` can use it.

(logcenter-previous-summary)=
### The summary of the previous file (`previous=1`)

The counters begin again with each log file. A person or a program that reads the summary every few hours does not see
what came between its last look and the new file. For that, `logcenter` keeps the last summary of the previous file
(7.45.0+):

```bash
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=display-summary previous=1 details=1'
```

It has the times `Since` and `Until`. It is in memory, so after a restart of `logcenter` the command answers `-1` until
the next new file:

```
ERROR -1: logcenter^mynode: No previous summary: the log file did not change since logcenter started
```

(logcenter-log-errors)=
### The errors when they happen (`EV_LOG_ERRORS`)

`logcenter` publishes `EV_LOG_ERRORS` with the warnings and errors that it receives (7.45.0+). The first one goes at
once. The ones that come after it go together, one `log_errors_period` later:

```json
{
    "errors": [
        {
            "yuno": "gate^one",
            "level": "ERROR",
            "msgset": "App",
            "msg": "email NOT sent",
            "detail": "",
            "count": 14,
            "first_t": 1798624360,
            "last_t": 1798624369
        }
    ],
    "more": 0
}
```

- Each row is of one yuno, one level and one message. `first_t` and `last_t` are seconds from 1970.
- An event has 100 rows at most. `more` says how many records are not in a row.
- With `log_errors_level` `error`, the warnings do not go.
- Nobody keeps the events. A client that was not connected asks `display-summary details=1`, and `previous=1`.

The agent of the node takes the event and, if you say so, sends it to the control center. See
[The errors of the nodes](#controlcenter-node-errors).

(logcenter-summary-email)=
### The summary e-mail

`logcenter` gives each summary to the `emailsender` service. If the link to
`emailsender` is down, the summary of a new log file, or of low disk or memory,
waits in memory and goes when the link opens. The log says the two moments:

| Level | Message |
|---|---|
| WARNING | *"The emailsender does not take the summary email: it waits for its link"* |
| INFO | *"Summary emails that waited for the emailsender, sent"* |

Each summary has the counters of its own day, so all of them wait, and they go in
order. Up to 10 wait. If there are more, `logcenter` drops the oldest and logs the
WARNING *"Too many summary emails wait for the emailsender: the oldest are lost"*.
The counters and the summaries that wait are not on disk. If `logcenter` pauses or
stops with summaries waiting, they are lost, and the WARNING *"Pausing with summary
emails not sent: they are lost"* says how many.

`send-summary` does not wait, because a person reads its answer:

```
$ ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=send-summary'
logcenter^mynode: Summary report given to the emailsender, to ops@example.com
```

(logcenter-no-email)=
`disable-send-summary` stops the summary of each day. It is saved, so it stays after a restart of `logcenter`, until somebody
runs `enable-send-summary`. `send-summary` still works. The e-mail that tells that the disk or the memory is low goes all the
same, if `to` has an address. Up to 7.48.1 the command stopped it too.

CAUTION: that e-mail looks at the disk once a day. Before you disable the summary, give an address to
[the alerts of the agent](#yuneta-agent-alerts), which tell the low disk and the low memory sooner (`disk_low`, `mem_low`):

```bash
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=alert_to value=ops@example.com'
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=disable-send-summary'
```

The e-mail has the first 100 rows of [the details](#logcenter-summary-details), without their examples, because a
record can hold data that is not for an e-mail. `Details not shown` says how many rows are not there.

With the link down:

```
$ ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=send-summary'
ERROR -1: logcenter^mynode: Summary report NOT sent: the emailsender does not take it. Is it connected?
```

The first answer says that `emailsender` took the summary, not that the e-mail
arrived. The log and the queues of `emailsender` say that.

Up to 7.42.4 `logcenter` did not look at the answer of `emailsender`. A summary sent
with the link down was lost, and `send-summary` said *"Summary report sent by email"*.

## Monitoring & self-heal

- **Resource watch:** on its timer `logcenter` checks free disk and free RAM
  10 seconds after its start, and then one time each 24 h. So a disk that fills between two checks is seen hours later. When either is at or below
  `min_free_disk` / `min_free_mem`, it counts an Alert, which is in the summary and not in the log file, and e-mails a report, also with
  [`send_summary_disabled`](#logcenter-no-email).
- **Alert of little memory:** once a minute `logcenter` reads the available memory of the node. Below
  `mem_alert_percent` it says the [alert](#c_yuno_alerts) `mem_low`, which `list-alerts` of the agent shows
  (7.45.0+). The alert is over 2 points above that limit. The disk has its own alert in each yuno, `disk_low`.
- **Queue-alarm restart:** when a record of the msgset `Queue` carries a
  `queue_size` field and
  `restart_on_alarm` is set with `queue_size ≥ queue_restart_limit`, it runs
  `restart_yuneta_command` with `sh -c`, throttled so a new restart cannot
  fire until `timeout_restart_yuneta` has elapsed. This is a last-resort
  watchdog for a node whose queues are runaway. It is off by default. To enable it,
  see [the example](#logcenter-queue-restart).
  A record with no `queue_size`, or with one that is not a number, restarts
  nothing. Up to 7.33.0 such a record counted as 10000, the lowest
  `queue_restart_limit` that the command takes: with that limit every record
  of the msgset restarted the node, the INFO *"Queue opened: the gate accepts
  messages"* of a gate that starts too.
  **The records are not authenticated.** Any process that reaches the UDP
  port can send a record with a `queue_size`, and so run the restart command
  once per `timeout_restart_yuneta`. Keep `url` on the loopback when
  `restart_on_alarm` is set.

(logcenter-queue-restart)=
To enable the restart by a queue alarm, give its limit too. `enable=1` alone restarts nothing, because
`queue_restart_limit` is `0` by default:

```bash
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=restart-yuneta-on-queue-alarm enable=1 queue_restart_limit=50000 timeout_restart_yuneta=7200'
```

```
logcenter^mynode: Enable restart_yuneta_on_queue_alarm: YES, timeout_restart_yuneta: 7200 seconds, queue_restart_limit: 50000
```

Without `enable` the command changes nothing: it answers `-1`, and its comment has the values of now. `enable=0` disables it. The three values are persistent.

(logcenter-summary-bound)=
### The bound of the summary

The summary has one entry per `msgset`, per `msg` and per detail of a msg
([`summary_details`](#logcenter-summary-details)). The records give
the names, and any process that reaches the UDP port sends records. With no bound, a sender that puts a new `msg` in each record makes the
summary grow until the memory of the yuno ends. The summary is emptied with
each new log file and with `reset-counters`.

CAUTION: `reset-counters` also empties the log file of now. To empty only the summary and the counters, add
`keep_file=1` (7.45.0+):

```bash
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=reset-counters keep_file=1'
```

`max_summary_keys` bounds it. When the summary holds that many entries, a
record with a new msgset, msg or detail is counted under `(others)`, in
place of an entry of its own, and logcenter logs one WARNING (*"Summary
full: the records of a new msgset, msg or detail are counted under
(others)"*) until the counters are reset. The records of the entries that
the summary already has are counted as always, and every record is still
written to the log file and counted by its priority.

It is `5000` by default. A node logs a few hundred different entries a day, so this bound
changes nothing for it. Up to 7.44.5 the default was `0`, no bound. To change it:

```json
"kw": {
    "max_summary_keys": 20000
}
```

```bash
ycommand -c 'command-yuno id=<id> service=__yuno__ command=write-attr gobj_name=logcenter attribute=max_summary_keys value=20000'
```

With a bound of 5, and six WARNING records (`Flood`/`m1`, `Flood`/`m2`,
`Flood`/`m3`, `Other`/`m4`, `Flood`/`m1` after one `Queue` record):

```json
"Global Warnings": {
    "Queue": { "Queue opened: the gate accepts messages": 1 },
    "Flood": { "m1": 2, "m2": 1, "(others)": 1 },
    "(others)": { "(others)": 1 }
}
```

## Debugging

| GClass | Level | Shows |
|--------|-------|-------|
| `C_LOGCENTER` | `debug` | CRC mismatches on incoming datagrams |

Enable with
`ycommand command-yuno id=<id> service=__yuno__ command=set-gclass-trace gclass=C_LOGCENTER set=1 level=debug`.
