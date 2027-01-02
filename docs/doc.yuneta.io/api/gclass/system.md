# System GClasses

Core runtime, file-system watcher, pseudo-terminal, OTA updates, and
miscellaneous system services.

**Source:** `kernel/c/root-linux/src/c_yuno.c`, `c_fs.c`, `c_pty.c`,
`c_ota.c`, `c_gss_udp_s.c`

---

(gclass-c-yuno)=
## C_YUNO

Main yuno GClass — the root grandmother of every yuno application.
Manages services, configuration, logging, tracing, IP filtering, and
system-wide commands.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |

### Stats

What `stats-yuno` answers for `__yuno__`, and what a `watch-yuno-stats`
pushes as its `cpu` kind, read once a second (`timeout_stats`):

| Stat | Meaning |
|------|---------|
| `cpu` | Percent of one core the process used. |
| `loop_longest_delay_ms` | The most that a tick of the yuno came late. While something keeps the event loop, no tick comes. So a value of 800 says that something kept the loop for 800 ms or more. To see what it is, build with `CONFIG_DEBUG_PRINT_YEV_LOOP_TIMES`. `stats=__reset__` puts it back to 0. Since 7.38.0. |
| `publications` | How many `publish-stats` the yuno is sending (see [below](#c_yuno_publish_stats)). Since 7.28.11. |
| `uptime`, `start_date` | Seconds since the yuno started, and when. |
| `mem_rss_kb` | Resident memory of the process, KB (`VmRSS`). |
| `mem_node_total_mb`, `mem_node_available_percent` | Memory of the node, and the percent of it still available (`MemAvailable`). A ramdisk takes its size from here. |
| `busy`, `busy_why`, `busy_detail`, `busy_since` | The yuno does a work that a stop loses (see [below](#c_yuno_status)). Since 7.38.0. |
| `health`, `health_why`, `health_detail`, `health_since` | `ok` or `degraded` (see [below](#c_yuno_status)). Since 7.38.0. |
| `alerts` | What somebody has to look at in a yuno that works: a list of `{gobj, why, id, detail, since}` (see [below](#c_yuno_alerts)). Since 7.38.0. |
| `disk_size_in_gigas`, `disk_free_percent` | Size and free percent of `/yuneta`. |
| `disk_min_free_percent`, `disk_min_free_path`, `disk_min_free_size_gigas` | The FULLEST filesystem the yuno writes to: `/yuneta` and the store of each of its `C_TRANGER`s (a queue on a ramdisk, a store on another disk). Its free percent, a path of the yuno on it, its size. Since 7.28.4. |

The filesystems are looked for once a minute (a yuno can have thousands of
stores, on a handful of devices), and each is measured at every reading.
Before 7.28.4 a yuno told only of `/yuneta`: the queues of a simulator filled
a ramdisk (`/mnt/ramdisk`) while `/yuneta` had room, and each simulator died on
a message it failed to save. Example, from `stats-yuno`:

```json
{"cpu": 12, "uptime": 86400, "mem_rss_kb": 5324,
 "mem_node_total_mb": 31885, "mem_node_available_percent": 35,
 "disk_size_in_gigas": 1832, "disk_free_percent": 73,
 "disk_min_free_percent": 4, "disk_min_free_path": "/mnt/ramdisk/queues",
 "disk_min_free_size_gigas": 26}
```

Test: `tests/c/c_yuno_stats`.

(c_yuno_status)=
### What a yuno says of itself: busy and health

Since 7.38.0 a yuno can say two things that nobody sees from outside:

- **Busy**: a stop now loses its work. The agent then refuses to
  stop it (see [A busy yuno is not stopped](#yuneta-agent-busy)).
- **Degraded**: it runs, and it does not do all its work. The agent says it in
  the verdict of [`check-yunos`](#yuneta-agent-check-yunos).

Any gobj of the yuno says it, with an event to the yuno:

```c
gobj_send_event(gobj_yuno(), EV_YUNO_BUSY, json_pack("{s:b, s:s, s:s}",
    "busy", 1,
    "why", "job",                       // a short code, for a program
    "detail", "building the package"    // a text, for a person
), gobj);
/* ... the job ends */
gobj_send_event(gobj_yuno(), EV_YUNO_BUSY, json_pack("{s:b}", "busy", 0), gobj);

gobj_send_event(gobj_yuno(), EV_YUNO_HEALTH, json_pack("{s:s, s:s, s:s}",
    "health", "degraded",
    "why", "db_down",
    "detail", "no answer of the database"
), gobj);
/* ... the database answers again */
gobj_send_event(gobj_yuno(), EV_YUNO_HEALTH, json_pack("{s:s}", "health", "ok"), gobj);
```

Say it when it starts and when it is over, not in each turn. The yuno keeps
one work and one fault of each gobj. It is busy while one gobj is busy, and the
attributes show the one that was said first. When a gobj ends without saying
that its work or its fault is over, the yuno forgets it in the next second,
with a WARNING. Do not put a secret in the texts: the agent keeps them and
shows them.

These gclasses of the SDK say their faults (`why`):

| GClass | `why` | The fault |
|--------|-------|-----------|
| `C_TCP_S` | `not_listening` | Its listen failed (with `exitOnError` 0). |
| `C_TCP_S` | `no_tls_context` | Its certificate or its key cannot be loaded (with `exitOnError` 0). |
| `C_TCP_S` | `not_accepting` | An accept failed: no more files, or no memory. |
| `C_UDP_S` | `not_listening` | Its listen failed (with `exitOnError` false), or its read stopped. |
| `C_QIOGATE` | `queue_not_open` | Its queue cannot be opened (with `exitOnError` 0). |
| `C_QIOGATE` | `queue_refuses_messages` | Its queue does not take messages, for example because its disk is full. |
| `C_YUNO` | `default_service_not_playing` | Its default service did not start, or did not play (7.42.4+, see below). |

The yuno `emailsender` says `account_not_complete` (see
[An account that is not complete](#emailsender-account)).

A yuno plays when its default service plays (7.42.4+). When that service does
not start (a required attribute is empty) or its `mt_play` answers -1, the yuno
logs a WARNING (*"Yuno NOT playing: its default service does not play"*), and
the play is refused. The yuno runs and does not play, and it is `degraded`. The
ERROR that the service logged before has the cause. After you correct it, play
the yuno again:

```bash
ycommand -c 'list-yunos id=<id>'        # yuno_running true, yuno_playing false
ycommand -c 'check-yunos'               # "not playing", health_why "default_service_not_playing"
ycommand -c 'command-yuno id=<id> service=__yuno__ command=write-attr gobj_name=<service> attribute=<attribute> value=<value>'
ycommand -c 'play-yuno id=<id>'
```

When the service does not play this time either, `play-yuno` answers an error
(`-1`) at once: *"0 to preplay, 1 to play (1 raised, 1 reached), 1 NOT playing:
check-yunos says why"*.

Up to 7.42.3 such a yuno was playing and `ok` for the agent, and it did nothing.

The yuno tells its agent only when something changes (`EV_YUNO_STATUS`, on the
link that it has with the agent), and also each time that link opens. So an
agent that starts again knows it when the yuno connects. An agent
older than 7.38.0 gets nothing.

(c_yuno_alerts)=
### Alerts of a yuno: what somebody has to look at

An alert (7.38.0+) says that the yuno does its work, and that a person has to
look at something before it is a fault. For example, a disk has little room.
The agent [lists the alerts of its node and sends an email](#yuneta-agent-alerts)
when each one starts and when it is over.

Any gobj of the yuno says it, with an event to the yuno:

```c
gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:s}",
    "alert", 1,
    "why", "node_lost",                 // a short code, for a program
    "id", node_id,                      // what it is about, "" when `why` is sufficient
    "detail", "the agent of the node 'web-01' is not connected"
), gobj);
/* ... the node connects again */
gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s}",
    "alert", 0,
    "why", "node_lost",
    "id", node_id
), gobj);
```

A gobj has one alert for each pair of `why` and `id`. The yuno logs a WARNING
when an alert starts and an INFO when it is over. When a gobj ends with an
alert, the yuno forgets the alert in the next second. The agent knows a change
of the alerts in the next second too, and all the changes of that second go in one
message. Yunos with the same
`why` and the same `detail` share a line of the email. So do not write in
`detail` a figure that changes.

These are the alerts of the SDK:

| Who | `why` | `id` | The alert |
|-----|-------|------|-----------|
| `C_YUNO` | `disk_low` | | The fullest filesystem of the yuno has less than `disk_alert_percent` of free room (default 10, `0` for no alert). It is over 2 points above that limit. |
| `C_YUNO` | `certificate_expires` | The listener | A certificate expires in `cert_warn_days` days or less (default 7). It is over when `reload-certs` loads the renewed one. |
| `C_LOGCENTER` | `mem_low` | | The available memory of the node is below `mem_alert_percent` (default 5, `0` for no alert, 7.45.0+). It is over 2 points above that limit. |
| `C_TRANGER` | `store_copy_failed` | The database | [A copy of the store](#c-tranger-copy-directory) failed (7.39.0+). It is over when a copy is good. |
| `C_TRANGER` | `store_retention_failed` | The database | [The retention](#c-tranger-keep-days) did not take the old files of some keys (7.40.0+). It is over when a pass is good. |
| `C_IEVENT_CLI` | `link_lost` | The service of the link | [The link](#ievent-link-lost) has no session with the other yuno for `timeout_link_lost` (7.40.0+, off by default). It is over when the session opens. |
| `C_AGENT` | `stats_history_not_open` | | The store of [the history of the statistics](#yuneta-agent-stats-history) does not open (7.40.0+). It is over when it opens. The agent tries again by itself. |
| `C_AGENT` | `restart_not_confirmed` | | Nobody [confirmed a restart](#yuneta-agent-confirm-restart) in its time (7.44.5+). The node went back to the snap, or it cannot, and the detail says which. It is over at the next restart of the node that somebody asks for. |
| `C_AGENT` | `store_key_without_copy` | The name of the keys | The keys of an encrypted store have [no safe copy](#yuneta-agent-key-copies) in another node (7.46.0+). It is over when they have one. |
| `C_COPY_SENDER` | `copy_not_shipped` | The store or the directory, and its path when its name is of another one | [The keeper](#archive-sender-copies) does not have the newest copy, and it waits for more than `copy_alert_after` (7.41.0+). It is over when the keeper has it. |
| `C_COPY_KEEPER` | `copy_late` | `<node>/<name>` | [No copy came](#archive-keeper-copies) in the hours of `expected_copies` (7.41.0+). It is over when a new one is whole. |
| `C_COPY_KEEPER` | `copy_damaged` | `<node>/<name>/<copy_id>` | The check of a kept copy found damaged files (7.41.0+). It is over when that copy goes away. |
| `C_COPY_KEEPER` | `restore_failed` | `<node>/<name>` | The last [restore test](#archive-keeper-restore-test) of the source found a copy that cannot be restored (7.45.0+). It is over with a good test. |
| `C_COPY_KEEPER` | `restore_late` | `<node>/<name>` | The last restore test was not done, and the source had no good one in the last `restore_test_days` and one day more (7.45.0+). It is over with a good test. |
| `C_COPY_KEEPER` | `copies_disk_low` | `<node>/<name>` | A copy was refused, because the disk of the keeper has no room for it (7.41.0+). It is over when a copy of that source is whole, or when none was refused for that in 3 hours. |
| `C_TRANGER` | `journal_failed` | The database | [The journal of the store](#c-tranger-journal-directory) cannot be written, so its replica does not have what is written now (7.42.0+). It is over when another journal begins. The `C_TRANGER` tries again each 10 minutes. |
| `C_REPLICA_SENDER` | `replica_behind` | The store | [The keeper](#archive-sender-replicas) does not have what the store wrote in the last `replica_alert_after` seconds (7.42.0+). It is over when the keeper has it. |
| `C_REPLICA_SENDER` | `replica_promoted` | The store | The replica of the store [has its place](#archive-keeper-promotion) in another machine (7.42.0+). What this node writes goes nowhere. It is over when the keeper forgets the promotion. |
| `C_REPLICA_KEEPER` | `replica_late` | `<node>/<name>` | [The replica](#archive-keeper-replicas) is older than the seconds of `expected_replicas`, or it never came (7.42.0+). It is over when it has what the store wrote. |
| `C_REPLICA_KEEPER` | `replica_failed` | `<node>/<name>` | The replica is not good for 5 minutes, and a new base did not repair it (7.42.0+). It is over when it is good again. |
| `C_REPLICA_KEEPER` | `replica_differs` | `<node>/<name>` | [The check of its bytes](#archive-keeper-check-replica) found files that are not as the ones of the store (7.42.0+). It is over when another check finds nothing. |
| `C_CONTROLCENTER` | `node_lost` | The uuid of the node | The agent of an accepted node is not connected for `timeout_node_lost` seconds (default 600). |
| `C_CONTROLCENTER` | `node_alert` | The uuid of the node and the alert | [An alert that a node tells](#controlcenter-node-alerts), because it has no `emailsender` (7.45.0+). It is over when the node says so. |

```bash
ycommand -c 'command-yuno id=7601 service=__yuno__ command=write-attr gobj_name=one attribute=disk_alert_percent value=5'
```

(c_yuno_min_sdk)=
### The oldest SDK that can open its stores (`min_sdk_version`)

A store with encrypted records or with compressed files needs an SDK of 7.36.0
or later. Each `C_TRANGER` tells the yuno (7.38.0+) when it opens its store, and
each time that the version goes up: with the first keys, with the first
compressed file, and when it reads a file that an SDK 7.36 or 7.37 compressed. The attribute
`min_sdk_version` of the yuno has the highest one, and it is empty when any SDK
can open the stores. The yuno tells its agent, and the agent then
[refuses a snap](#yuneta-agent-min-sdk) with an older binary.

```bash
ycommand -c 'command-yuno id=7601 service=__yuno__ command=view-attrs gobj_name=one attribute=min_sdk_version'
```

A gclass that writes files of its own in a new format says it in the same way:

```c
gobj_send_event(gobj_yuno(), EV_YUNO_MIN_SDK, json_pack("{s:s}",
    "min_sdk_version", "7.38.0"
), gobj);
```

(c_yuno_stores)=
### The stores that it has (`stores`)

The yuno knows each store of timeranger2 that its process opened as its master (7.41.0+),
also one that no `C_TRANGER` opened. The attribute `stores` has them by their directory:

```bash
ycommand -c 'command-yuno id=7601 service=__yuno__ command=view-attrs gobj_name=one attribute=stores'
```

```json
{
    "/yuneta/store/app/tr_tracks": {
        "database": "tr_tracks",
        "gobj": "tracks",
        "copy_directory": "/yuneta/copies",
        "copy_at": "03:30",
        "copies_kept": 2,
        "journal_directory": "",
        "last_try": "ok",
        "last_try_cause": "",
        "last_try_t": 1798201046,
        "keys_file": "/yuneta/agent/keys/tracks.keys",
        "groups_keys_dir": "",
        "keys_fingerprint": "8b914eeac3cfa7c16539a5e3c2ca5b2a"
    }
}
```

`gobj` is the `C_TRANGER` that has the store, and the three fields of the copies are of
its configuration. So is `journal_directory` (7.42.0+), where the store writes [its journal](#c-tranger-journal-directory) for a
live replica. `last_try` says how the last work of [a copy](#c-tranger-copy-directory) ended since the
yuno started. `keys_file` and `groups_keys_dir` (7.46.0+) are the ones of its configuration, and
`keys_fingerprint` is the fingerprint of the keys that the store has in memory. It is never a key, and it is empty for a store with no
keys. The yuno tells all this to its agent. There,
[`list-stores`](#yuneta-agent-list-stores) has the stores of all the node, and [`encryption-status`](#encryption) has their keys.

You do not have to write code for it. timeranger2 says each store that opens
([](#tranger2_set_store_opened_callback)), and `C_TRANGER` says each copy
(`EV_YUNO_STORE`).

(c_yuno_saved_secrets)=
### The secrets that it saved (`saved_secrets`)

A yuno saves some secrets in a file, for example the password that `set-email-user` gives to the `emailsender`. The attribute `saved_secrets` (7.46.0+) says which
ones, by service, and the state of each one. It never has a secret:

```bash
ycommand -c 'command-yuno id=14 service=__yuno__ command=view-attrs gobj_name=main attribute=saved_secrets'
# -> {"C_YUNO^main": {"emailsender": {"password": "encrypted"}}}
```

The state is `plain` (in clear in the file), `encrypted`, or `locked` (encrypted, and the keys of the yuno do not open it).

`persistent_attrs_keys_file` is the path of the file with the keys that encrypt them. It is empty by default, and then they are in clear. It goes in the
section `yuno` of the configuration:

```json
"yuno": {
    "persistent_attrs_keys_file": "/yuneta/agent/keys/secrets.keys"
}
```

The steps, and what to do when the keys are lost, are in [The secrets that a yuno saves](#encryption-secrets). The yuno tells its agent the two attributes, and
[`encryption-status`](#encryption) shows them for all the node.

You do not have to write code for it. An attribute with the flags `SDF_PERSIST` and `SDF_SECRET` is one of them, and the functions that
[load and save the persistent attributes](#db_save_persistent_attrs) tell the yuno (`EV_YUNO_SECRETS`).

(c_yuno_publish_stats)=
### Publishing its stats (`publish-stats`)

Since 7.28.11 a yuno can SEND the stats of one of its services to whoever asks,
every period, from its own periodic timer, instead of being asked for them
again and again. It is what the agent's `watch-yuno-stats` asks of its yunos.

```bash
# the yuno's own stats (the `cpu` reading of a watch), every 2 s, for 60 s
publish-stats stats_service=__yuno__ period=2000 ttl=60000
# a service's stats; no ttl: the attribute publish_stats_ttl (60000 ms)
publish-stats stats_service=db_events period=5000
# never ending on its own: until stop=1 or the requester goes
publish-stats stats_service=__yuno__ period=2000 ttl=-1
publish-stats stats_service=__yuno__ stop=1
```

Each publication is the answer of a stats request (`EV_MT_STATS_ANSWER`, the
stats in `data`), sent with the routing of the `publish-stats` request
reversed, so it reaches the requester the way its own answers do, with
whatever it put in `__md_iev__`. One publication per requester and service: a
new call replaces it and renews it. It ends -- with an INFO *"publish-stats
ended"* and its reason -- when its `ttl` passes without a new call (`0` or
`-1`: never), when the requester is no more, when the requester's link (a
`C_IEVENT_CLI`) leaves its session, when the service is gone, or when the
service is itself a link (a `C_IEVENT_CLI` or `C_IEVENT_SRV`) out of its
session, which otherwise answers every period with -1 *"not in session"* and a
WARNING. `stop=1` ends it at once. The requester must be a service (it is found again by name
at each publication). `period` is never under `timeout_periodic`, and a yuno
keeps at most 64 publications. Refused: a service that does not exist
(*"Service not found"*), a requester that is not a service, a `stats_service`
longer than `NAME_MAX` (no service is named so, and the answer is *"stats_service too long"*,
with `stop=1` too).

| Parameter | Meaning |
|-----------|---------|
| `stats_service` | The service whose stats are sent: `__yuno__` for the yuno's own, empty for the default service. |
| `stats` | Which stats, as in a stats request (empty: all). |
| `period` | Milliseconds between two (default `2000`). |
| `ttl` | Milliseconds it lives unless asked again. `0` or `-1`: no automatic end. Absent: the attribute `publish_stats_ttl` (`60000`, writable). |
| `stop` | End this requester's publication of that service. |

Test: `tests/c/c_yuno_publish_stats`.

### Commands (selection)

| Command | Description |
|---------|-------------|
| `view-gclass-register` | List all registered GClasses. |
| `view-services` / `view-top-services` | List services. |
| `view-gobj` / `view-gobj-tree` | Inspect the gobj tree. |
| `enable-gobj` / `disable-gobj` | Enable or disable a gobj. |
| `write-attr` / `view-attrs` / `attrs-schema` | Read/write gobj attributes. `write-attr gobj_name=<g> attribute=<a> value=<text>`: the value is TEXT, read as the type of the attribute exactly as the parser reads a parameter of that type ([`command_parameter_from_text()`](<#command_parameter_from_text>)): a boolean as `true`/`false`, `yes`/`no`, `on`/`off` or an integer, an integer or a real of the JSON grammar with nothing before or after it and in its range (`value=007`, `+5` and `.5` are refused since 7.27.0), a dict or a list as its json (`value={"a":1}`, `value=[1,2]`), a json as its json or else the text itself (`value=word` is the string `"word"`). A text that does not read as one is refused and nothing is written: `-1` *"\<gobj>: attr 'debug' takes a boolean (true/false, yes/no, on/off, or an integer), not a text that does not read as one"*. No refusal of write-attr repeats the value, because it can be a secret's. A value with blanks is written quoted (`value='correct horse battery'`): unquoted, the words after the first are extra text, which the command parser refuses, and it does not repeat them when the line carries a secret (`attribute=password value=correct horse battery` answers *"... extra parameters: '<...>'"*. Up to 7.26.9, it answered `'horse battery'`), see [`command_mask_secret_line()`](<#command_mask_secret_line>). A pointer attr is refused (*"is a pointer: no command writes it"*). Before 7.27.0, `atoi()` and `strtoll()` wrote `value=yes` as FALSE, `abc` as 0 and `12abc` as 12. A json attr refused a bare word and echoed the value it refused, a secret's too. A dict or a list answered *"Can't write attr"*. |
| `set-global-trace` / `set-gclass-trace` / `set-gobj-trace` | Configure trace levels. `level` is the name of a level (or its bitmask in digits). `set` takes `1`/`true`/`set`/`yes`/`on` to set and `0`/`false`/`reset`/`no`/`off` to reset, as text (a number written as a JSON integer: `set=+1` and `set=01` are refused) or as json: `command-yuno id=<id> service=__yuno__ command=set-gclass-trace gclass=C_TCP level=traffic set=1`, or `{"gclass": "C_TCP", "level": "traffic", "set": true}` from a GUI. Anything else answers `-1` *"\<role^name>: bitmask set or re-set?"* (since 7.27.0: it was read as text by `atoi()`, so `set=yes` was a RESET, and a GUI's `set: 1` was refused as no text). The same `set` in `set-global-no-trace`, `set-gclass-no-trace`, `set-gobj-no-trace` and `set-trace-filter`. |
| `set-trace-filter` / `get-trace-filter` | The traces of a gclass, only from the gobjs with one value in one attribute: `command-yuno id=<id> service=__yuno__ command=set-trace-filter gclass=C_TCP attr=url value=tcp://127.0.0.1:1991 set=1`. The attribute must be of type string: another one is refused (7.45.0+, see [`gobj_add_trace_filter()`](<#gobj_add_trace_filter>)). The filter is persistent. To remove it: `set-trace-filter gclass=C_TCP all=1 set=0`. |
| `reset-all-traces` / `set-deep-trace` | Trace management. The `set` of `set-deep-trace` and `set-machine-format` is a number, the level or the format (`set` / `true` are `1`, `reset` / `false` are `0`). |
| `info-global-trace` | Show trace configuration. |
| `view-config` | Show yuno configuration. |
| `info-mem` | Memory usage info. |
| `publish-stats` | Send the stats of a service to the requester every period, see [above](#c_yuno_publish_stats). |
| `info-cpus` / `info-ifs` / `info-os` | System information. `info-ifs` gives each interface its `mac`, and `up` / `running` / `loopback` (7.31.21+). `info-os` adds `os`, the distribution ([`get_os_info()`](<#get_os_info>)). |
| `info-machine` | The machine at once (7.31.21+): `os`, `cpu` (`model`, `logical_cpus`), `memory` (`total`, `available`, `swap_total`, `swap_free`), `disks` (each block device at the first place it is mounted: `device`, `mountpoint`, `fstype`, `size`, `used`, `available`, `use_percent`, with squashfs left out), `ifs` (as `info-ifs`) and `uptime` (`seconds`, `boot_date`). Sizes in bytes. A part that cannot be read is null, and logged. If the hostname or the `node_uuid` is not UTF-8, the answer is `-1` with an ERROR (up to 7.31.29 it was `0` with no data and no log). Of a node, through its control center: `command-agent agent_id=<node> agent_service=__yuno__ cmd2agent=info-machine`. |
| `info-uptime` | Uptime and boot date of the machine, and uptime and start date of this yuno. |
| `info-inotify` | inotify limits (`/proc/sys/fs/inotify/*`) plus this yuno's own usage (instances + watches). |
| `list-allowed-ips` / `add-allowed-ip` | IP access control. |
| `truncate-log-file` | Truncate the log file. |
| `view-log-counters` | Show log event counters. |
| `add-log-handler` / `del-log-handler` / `list-log-handlers` | Log handler management. |
| `shutdown` | Stop this yuno, orderly. |

:::{note}
`shutdown` answers first and dies after: the response travels over the very
event loop the shutdown stops, so the handler only arms a timer and the
periodic action does the dying (up to one `timeout_periodic`, 1 s by default).

It exits with code **0**, so the ydaemon watcher does **not** relaunch the
yuno. The caller asked for a shutdown, not for a restart. To
start it again, use the agent (`run-yuno`).

Like every `SDF_AUTHZ_X` command, its per-command authz check only runs where
`enable_command_authz` is on, and that is **off by default** (see
[`YUNO_AUTH.md`](../../../../yunos/c/yuno_agent/YUNO_AUTH.md) §4.5). That is
not a new exposure — whoever can send commands to a yuno can already
`disable-gobj` its whole tree — but do not read the flag as a lock that is
already closed.

This is not a replacement for [`kill-yuno`](../../deploying-yunos.md), which
is the deploy path: `kill-yuno` is asked of the **agent**, which knows the
yuno and deregisters it. `shutdown` is asked of the **yuno itself**, which is
what you have when the yuno answers and the agent does not, or when the yuno
runs under no agent at all.
:::

### Open files

`limit_open_files` (default `0`) is the soft limit of open files the yuno
asks for at its start. With `0` it raises its soft limit to its hard one: a
yuno started from a desktop session gets the soft 1024 of `systemd --user`,
and a timeranger2 follower holds a descriptor per key directory of each feed
(`FS_FLAG_DIR_FDS`), so 1024 ran out (up to 7.25.21, `0` left the limit as it
came). A positive value sets both limits to it when the soft one is lower.
What it got is in `limit_open_files_done`.

Before that, a hard limit above `fs.nr_open` is lowered to `fs.nr_open`, with
one INFO, *"Hard limit of open files above fs.nr_open: lowered to it"* (`was`,
`nr_open`). Linux refuses with `EPERM` every `setrlimit(RLIMIT_NOFILE)` of a
process with such a limit, also the one that only lowers the soft limit, and
the children of the process inherit it: the yunos of an agent, and the shells
of its consoles, where `ulimit -Sn 1024` failed with *"Operation not
permitted"*. An agent gets that limit from its unit: `LimitNOFILE=infinity`
is the limit of systemd itself, the `fs.nr_open` it raised at boot
(2147483584), not the one the package's sysctl sets afterwards (4000000).
Nothing is lost: the kernel gives no descriptor from `fs.nr_open` on. Up to
7.33.0 the limit stayed, and `limit_open_files_done` said 2147483584.

```bash
cat /proc/sys/fs/nr_open                    # 4000000 with the package's sysctl
grep 'open files' /proc/<pid>/limits        # soft and hard of the yuno: the same number
```

```json
{
    "yuno": {
        "limit_open_files": 200000
    }
}
```

### Uptime

The `uptime` stat is the **yuno's**: seconds since its `mt_create`, on the
monotonic clock (a change of the wall clock does not move it). The
**machine's** is answered by `info-uptime`, from `CLOCK_BOOTTIME` (which, like
`/proc/uptime`, counts the time the machine was suspended), with the boot
time it gives:

```bash
ycommand -c 'command-yuno id=<id> service=__yuno__ command=info-uptime'
# "data": {"machine_uptime": 3142, "machine_boot_time": 1790924758,
#          "machine_boot_date": "2026-10-02T09:05:58.0+0200",
#          "yuno_uptime": 2803, "yuno_start_time": 1790925097,
#          "yuno_start_date": "2026-10-02T09:11:37.123456789+0200"}
```

Up to 7.25.21 the `uptime` stat was the machine's uptime in jiffies
(`/proc/uptime` × HZ), under a description that said it was the yuno's.

See also the [Yuno API](../runtime/yuno.md) for C helper functions.

---

(gclass-c-fs)=
## C_FS

File-system watcher — monitors directory changes using the
[fs_watcher](../timeranger2/fs_watcher.md) engine.

| Property | Value |
|----------|-------|
| **States** | `ST_IDLE` |
| **Output events** | `EV_FS_CHANGED`, `EV_FS_RENAMED`, both with `{"path", "filename"}` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `path` | `string` | Directory to watch. |
| `recursive` | `bool` | `1`: watch the whole tree under `path`, the subdirectories created later included. `0` (default): only the entries of `path` itself. |
| `info` | `bool` | Log the watched directory on startup. |
| `subscriber` | `pointer` | Who gets its events. Default: its parent (the CHILD subscription model). |
| `size_dl_watch` | `int` (stats) | `1` while the path is watched, `0` if not. One watcher, whether recursive or not (the name is older than that). |

A watch that cannot be armed fails the start of `C_FS` (logged), and a watch
whose read fails later (`FS_WATCHER_GONE_TYPE`) is logged and gone:
`size_dl_watch` reads `0`, and nothing more is published.

### What it publishes

One event per change the watcher reports, `path` being the directory and
`filename` the entry that changed:

| Change (fs_watcher type) | Event |
|---|---|
| directory created / deleted (`FS_SUBDIR_CREATED_TYPE`, `FS_SUBDIR_DELETED_TYPE`) | `EV_FS_CHANGED` |
| file created / deleted / modified (`FS_FILE_CREATED_TYPE`, `FS_FILE_DELETED_TYPE`, `FS_FILE_MODIFIED_TYPE`) | `EV_FS_CHANGED` |
| rename (`FS_FILE_RENAME_TYPE`, not reported by the watcher today) | `EV_FS_RENAMED` |
| events lost (`FS_OVERFLOW_TYPE`) | `EV_FS_CHANGED` once, for the watched root (`filename` empty). The rescan pass that follows publishes nothing |

A host creates it as its child and declares both events in its FSM: a
`C_FS` subscribes its parent (or the gobj in `subscriber`) by itself, the
CHILD subscription model:

```C
priv->gobj_fs = gobj_create("", C_FS, json_pack("{s:s, s:b}",
    "path", "/yuneta/development/docs",
    "recursive", 1
), gobj);
gobj_start(priv->gobj_fs);
```

Up to 7.25.20 it subscribed nobody, and every host subscribed by hand
(`gobj_subscribe_event(priv->gobj_fs, NULL, 0, gobj)`). A host that still
does subscribes twice, and the second subscription replaces the first with
a warning (*"subscription(s) REPEATED, will be deleted and override"*): drop
the call.

Up to 7.25.20 the types were read as bits: a deleted directory published
nothing (and leaked the kw built for it), and the other changes were
published only because the value of "file modified" (5) shared bits with
theirs.

`recursive` is one watcher, whichever its value: with `1` it recurses by
itself (`FS_FLAG_RECURSIVE_PATHS`). Up to 7.25.20 a recursive `C_FS` also
added a recursive watcher for each subdirectory it found at start, each with
its own inotify fd, so a change N levels down was published N+1 times (a file
created in `a/b/` three times). Also, every watcher recursed, so `recursive: 0`
reported the subdirectories too. With `"recursive", 0`:

```C
priv->gobj_fs = gobj_create("", C_FS, json_pack("{s:s, s:b}",
    "path", "/yuneta/development/docs",
    "recursive", 0      // docs/x.md is published, docs/api/y.md is not
), gobj);
```

---

(gclass-c-pty)=
## C_PTY

Pseudo-terminal — spawns a shell or process in a PTY and provides
bidirectional I/O.

| Property | Value |
|----------|-------|
| **States** | `ST_IDLE`, `ST_WAIT_STOPPED`, `ST_STOPPED` |
| **Input events** | `EV_WRITE_TTY` (`{"gbuffer": <the bytes to type>}`) |
| **Output events** | `EV_TTY_OPEN`, `EV_TTY_DATA` (`content64`: what the terminal printed, base64), `EV_TTY_CLOSE`, `EV_STOPPED` (when it is not volatile) |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `process` | `string` | Command to execute (default `bash`), no arguments. |
| `rows` | `integer` | Terminal rows. |
| `cols` | `integer` | Terminal columns. |
| `cwd` | `string` | Working directory. |
| `max_tx_queue` | `integer` | Maximum transmit queue size. |
| `rx_paused` | `boolean` | Flow control of the host (writable, default `FALSE`). |

### Flow control: `rx_paused`

`C_PTY` reads its terminal as fast as the process writes, and publishes each
read as an `EV_TTY_DATA`. A host that sends that output on (the agent sends
it to the sessions of a console) can stop the reading while it has too much
to send, with the same contract as `C_TCP`'s `rx_paused`:

- Written `TRUE`: no more reads are started. The read in flight still ends
  and publishes its data (written inside an `EV_TTY_DATA`, nothing more
  comes). The terminal's buffer then fills and the process blocks on its
  write, as behind an ssh that does not read: nothing is lost.
- Written `FALSE`: the read held by the pause starts again. A resume while a
  read is still in flight starts nothing.
- A stop while paused ends at once (`EV_TTY_CLOSE`, the process killed).
- A stop inside its `EV_TTY_DATA` ends after that event: `EV_TTY_CLOSE` and
  `EV_STOPPED` come later, and a volatile one destroys itself then. So a host
  can stop its terminal when it reads some text. Up to 7.44.5 it ended at once,
  and a volatile one read freed memory.
- Created with `rx_paused` `TRUE`, it reads nothing until it is resumed.

```c
gobj_write_bool_attr(pty, "rx_paused", TRUE);   // the output has nowhere to go now
...
gobj_write_bool_attr(pty, "rx_paused", FALSE);  // it drained: read again
```

Up to 7.30.26 there was no way to stop the reading, and a host that was not able to
send the output on as fast had to keep it all. A `C_PTY` that is not volatile
published `EV_STOPPED` at its stop without declaring it (an ERROR *"event NOT
in output event list"*). Test: `tests/c/c_pty_flow_control`.

`process` is remote-settable (the agent's authz-gated `open-console` command),
so since 7.6.0 it is resolved against a **fixed trusted-dir allowlist**, never
the inherited `$PATH`: an absolute path is accepted only if executable, a bare
name is resolved against `/bin`, `/usr/bin`, `/sbin`, `/usr/sbin`,
`/usr/local/bin` (in order), a relative-with-slash name is rejected, and
anything else fails closed (no exec). The spawn uses `execv`, not `execvp`, so a
planted `$PATH` entry cannot hijack a bare process name.

---

(gclass-c-ota)=
## C_OTA

Over-the-air update manager — downloads and applies firmware updates.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE`, `ST_WAIT_RESPONSE` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `url_ota` | `string` | OTA server URL (read-only). Only the command `download-firmware` writes it. |
| `allow_http` | `bool` | Take a firmware from a url that is not `https` (default `false`). Set in the creation only. |
| `cert_pem` | `string` | TLS certificate (PEM). |
| `ota_state` | `string` | Current OTA state (read-only). |
| `force` | `bool` | Force update even if role differs. |
| `timeout_validate` | `integer` | Validation timeout in seconds. |

### Commands

| Command | Description |
|---------|-------------|
| `download-firmware` | Start firmware download. |

---

(gclass-c-gss-udp-s)=
## C_GSS_UDP_S

Gossamer UDP server — manages multiple virtual channels over a single
UDP socket. It is what logcenter listens with: a
[`C_UDP_S`](#gclass-c-udp-s) child, one CHANNEL per peer, and the frames of
each channel joined until a NUL (the log handler of a yuno sends a log line
longer than one datagram in pieces, the NUL after the last one).

| Property | Value |
|----------|-------|
| **States** | `ST_IDLE` |
| **Input events** | `EV_SEND_MESSAGE` (a gbuffer to send: to its address, or, with none, to the known peer its label names -- see *Answer a peer*), and from its `C_UDP_S`: `EV_RX_DATA`, `EV_TX_READY`, `EV_STOPPED`. Also `EV_TIMEOUT_PERIODIC` from its timer, and `EV_TIMEOUT` from its restart timer |
| **Output events** | `EV_ON_OPEN` (a new channel), `EV_ON_MESSAGE` (a whole frame, its gbuffer in the kw, without the NUL, and the gbuffer carries its peer as label and address), `EV_ON_CLOSE` (a channel with no datagram for `seconds_inactivity`) |

A channel is keyed by the PEER of the datagram, the label `C_UDP_S` writes in
the gbuffer (`"ip:port"`). So the pieces of the frames of two peers never mix,
however they interleave:

```text
peer A "a1"   peer B "b1"   peer A "a2\0"   peer B "b2\0"
-> EV_ON_OPEN, EV_ON_OPEN, EV_ON_MESSAGE "a1a2", EV_ON_MESSAGE "b1b2"
```

Up to 7.25.4 `C_UDP_S` wrote that label only when tracing, every peer was the
channel `""`, and the same datagrams came out as `"a1b1a2"` and `"b2"` -- on
logcenter, corrupt log records whenever two yunos sent long lines at the same
time. `tests/c/c_udp_s_rx`.

```C
json_t *kw_gss = json_pack("{s:s, s:I}",
    "url", "udp://127.0.0.1:1992",
    "seconds_inactivity", (json_int_t)300
);
hgobj gss = gobj_create("logs", C_GSS_UDP_S, kw_gss, gobj);    // gobj hears EV_ON_*
```

`exitOnError` (default `true`) is passed to its `C_UDP_S`: a listen that
fails, at the start or at a restart, exits the yuno with code 0 (logcenter:
hearing the logs is its role), after `listen_retry_msec` of tries (5 s by default) when the address is in
use. A yuno for which the UDP listener is
secondary sets it `false`, and the `C_UDP_S` degrades instead (see
[`C_UDP_S`](#gclass-c-udp-s), *A listen that fails*):

```C
json_t *kw_gss = json_pack("{s:s, s:b}",
    "url", "udp://127.0.0.1:1992",
    "exitOnError", 0        // the yuno goes on without its UDP listener
);
```

### Answer a peer

The gbuffer of an `EV_ON_MESSAGE` carries its peer twice: as its LABEL
(`gbuffer_getlabel()`, `"ip:port"`, the name of its channel) and as its
ADDRESS (`gbuffer_getaddr()`). `EV_SEND_MESSAGE` takes either:

- A gbuffer with an address (`gbuffer_setaddr()`) goes to that address,
  whatever its label.
- A gbuffer with NO address goes to the known peer its label names: a
  channel that is open, whose address is taken.
- With neither, it is refused: an ERROR, *"EV_SEND_MESSAGE without a peer: no
  address, and its label names no known peer; dropped"*, and the event answers
  -1.

```C
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    gbuffer_t *frame = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);

    gbuffer_t *answer = gbuffer_create(64, 64);
    gbuffer_append_string(answer, "ack");
    gbuffer_setlabel(answer, gbuffer_getlabel(frame));  // or gbuffer_setaddr() with its address
    gobj_send_event(gss, EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)answer),   // the kw owns it
        gobj
    );

    KW_DECREF(kw)
    return 0;
}
```

Up to 7.25.4 a frame carried neither its peer's label nor its address, so no
host was able to answer the peer of a frame. Also, `EV_SEND_MESSAGE` looked the
channel up by the label and did not use it: a send by address (the documented
way) logged *"UDP channel NOT FOUND"* for every datagram, and a send by label
had no address: the kernel refused the datagram (`EINVAL`), and `C_UDP_S` took
that for a disconnection and stopped, reading too.
The label contract is the original one (the pre-v7 `C_UDP_S` sent to the
`"ip:port"` of the label). The address is how `C_UDP_S` sends since v7.
`tests/c/c_udp_s_rx`, case 5.

### When its C_UDP_S stops by itself

`C_UDP_S` stops by itself when its read fails or cannot be started again (no
memory for the next read, a socket error): it logs the cause as an ERROR and
publishes `EV_STOPPED` -- while it still RUNS, which is how `C_GSS_UDP_S`
tells it from a stop made from outside. `C_GSS_UDP_S` then:

- Says it once: *"UDP server stopped by itself, it is started again after a
  backoff"*, WARNING, with `backoff_ms`.
- Starts the `C_UDP_S` again after that backoff, and says *"UDP server
  started again"*, INFO, with `tx_dropped`, the sends refused meanwhile --
  only when it LISTENS (its `listening` attr). A start whose listen fails (its
  port held by another socket for more than 5 s) exits the yuno with code 0
  (`exitOnError`, the default). With `exitOnError` false, it is said and tried again by the
  `C_UDP_S` (*"yev_create_accept_event() FAILED"*, ERROR, then *"UDP
  listening ..."* when it listens). Up to 7.30.18, *"UDP server started
  again"* came too, for a server that did not listen. The
  backoff is `timeout_base` first, and DOUBLES (up to 5 minutes) each time
  the `C_UDP_S` stops again, or cannot start (*"UDP server cannot start
  again, it is tried again after a backoff"*), within a minute of the last
  try. A restart that holds a minute sets it back to `timeout_base`. A
  failure that persists is said a few times an hour, not at every tick. A
  `C_UDP_S` that cannot start at the first start of the `C_GSS_UDP_S` takes
  the same path (*"UDP server cannot start, it is tried again after a
  backoff"*).

A send is refused whenever the `C_UDP_S` is not in `ST_IDLE`: stopped, or
still stopping (`ST_WAIT_STOPPED`, while a send of its own is in flight, the
window before its `EV_STOPPED`). The event answers -1, and ONE warning is
logged per stop, *"EV_SEND_MESSAGE while the UDP server is stopped,
dropped"*, with `udp_state`. The count comes with the restart, or, if the
`C_GSS_UDP_S` is stopped first, with its stop (*"UDP server stops with sends
refused while it was stopped"*, `tx_dropped`). After a restart whose listen
failed (`exitOnError` false), the sends are refused until the `C_UDP_S`
listens by itself, and the count comes with the first send it takes then:

```json
{"msg": "EV_SEND_MESSAGE while the UDP server is stopped, dropped", "udp_state": "ST_STOPPED"}
{"msg": "yev_create_accept_event() FAILED"}
{"msg": "Listening again after a failed listen"}
{"msg": "UDP server listening again, sends refused while it was not",
 "url": "udp://127.0.0.1:24296", "tx_dropped": 2}
```

Up to 7.30.19 that count was said by nobody: it went into the count of the
next restart or stop, and the next refused send wrote no warning.

A `C_UDP_S` stopped from OUTSIDE (a `gobj_stop()` of it alone: it no longer
runs when its `EV_STOPPED` comes) is not started again -- that stop was
somebody's decision. It is said once, INFO, *"UDP server stopped from
outside, it is not started again"*, and the sends are refused as above.

Its own stop (`gobj_stop()` of the `C_GSS_UDP_S`) stops the `C_UDP_S` too, and
that `EV_STOPPED` is its end, not a restart. A start that comes while that stop still
waits (a stop and a start in the same turn, the read of the `C_UDP_S` still
being canceled) starts the `C_UDP_S` when its `EV_STOPPED` comes, on the next
cycle of the loop (`EV_START_UDP_SERVER`). Otherwise, a start at once finds it
still holding its socket.

If it is used, a `timeout_base` of 0 or less arms no timer at all: no peer forgotten
after `seconds_inactivity`, and no base for the backoff. It is refused at the
create with a WARNING (*"timeout_base <= 0 would arm no timer ..."*), and the
default `5000` is used (and written back to the attribute):

```C
json_t *kw_gss = json_pack("{s:s, s:i}",
    "url", "udp://127.0.0.1:1992",
    "timeout_base", 2000        // inactivity check, and first restart delay
);
hgobj gss = gobj_create("logs", C_GSS_UDP_S, kw_gss, gobj);
```

Up to 7.25.20 the `EV_STOPPED` was taken with no action: the service was not able
to receive again, and every send reached a stopped `C_UDP_S` and logged
*"Event NOT DEFINED in state"*. `tests/c/c_gss_udp_s_self_stop`.

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `url` | `string` | UDP listening URL. |
| `timeout_base` | `integer` | Period of the inactivity check, and first delay of a restart of the `C_UDP_S`, in milliseconds (default `5000`, and `<= 0` is refused with a warning and the default used). |
| `seconds_inactivity` | `integer` | Seconds without a datagram before a channel is closed (default `300`). |
| `disable_end_of_frame` | `bool` | Publish every datagram as it comes (`EV_ON_MESSAGE` with the `EV_RX_DATA` kw), without joining until a NUL. |
| `max_channels` | `integer` | Peers held at once (default `1024`, `0` no limit). A datagram of a new peer beyond it is dropped. |
| `max_frame_size` | `integer` | Bytes of one frame (default `1048576`). A frame with no NUL within it is delivered cut at this size. |
| `max_pending_bytes` | `integer` | Bytes of all the unfinished frames together (default `8388608`, `0` no limit). Beyond it the datagram is dropped, with the unfinished frame of its peer. |

### What a peer can hold

A frame costs this yuno memory before it is a frame, and the peer decides how
much: every source port of a host is a peer, and each keeps its unfinished
frame for `seconds_inactivity`. So three caps bound it:

| Cap | When it is reached | Logged |
|-----|--------------------|--------|
| `max_channels` | the datagrams of a NEW peer are dropped, but the peers held go on | once, *"Too many peers, datagrams of new peers dropped"*, and again only after a peer has gone |
| `max_frame_size` | what came is delivered cut, and a new frame begins | *"Frame without end within max_frame_size, delivered cut"*, at most once per 10 s, with the count |
| `max_pending_bytes` | the datagram is dropped, with the unfinished frame of its peer | *"Too many bytes in unfinished frames, ..."*, at most once per 10 s, with the count |

The buffer of a frame starts at 4 KB and doubles as bytes come, up to
`max_frame_size`. If each peer got a buffer of 1 MB from its first byte, with no
cap on the peers, a sender of one-byte datagrams from many source
ports can take logcenter to its memory ceiling. (Up to 7.25.4 every peer shared
one channel, and the corrupt joins above were the price.) `tests/c/c_udp_s_rx`,
case 4.

The defaults fit logcenter, which creates its `C_GSS_UDP_S` with only the
`url`: one peer per yuno of the node. A host that expects more peers, or
longer frames, passes the caps when it creates it:

```C
json_t *kw_gss = json_pack("{s:s, s:i, s:i}",
    "url", "udp://127.0.0.1:1992",
    "max_channels", 4096,
    "max_pending_bytes", 32*1024*1024
);
hgobj gss = gobj_create("logs", C_GSS_UDP_S, kw_gss, gobj);
```
