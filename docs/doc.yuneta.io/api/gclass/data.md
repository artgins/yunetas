# Data GClasses

Time-series, graph database, and resource persistence.

**Source:** `kernel/c/root-linux/src/c_tranger.c`, `c_treedb.c`,
`c_node.c`, `c_resource2.c`

---

(gclass-c-tranger)=
## C_TRANGER

Time-range database manager — wraps **timeranger2** for CRUD operations
on time-series topics.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |

**`master` answers what the tranger IS.** It is configured (`SDF_RD`) and read
at create, but read afterwards it answers the tranger's own flag: a master that
lost its lock while stopped (another process took the store) is a replica, and
`gobj_read_bool_attr(gobj_tranger, "master")` says `FALSE` (new after 7.25.4, and
7.25.4 answered the configuration). `open-rt` and `open-list` follow it: a
replica's feed is an `rt_disk`, which the other master's appends reach through
the disk.
The flag moves when the tranger REVIVES, which happens at the first write or the
first topic open after `tranger2_stop()`. Between the stop and that moment it
still says what it was, so an `open-list` on a topic that is already open can
still get an `rt_mem` feed. Read `master` again after the restart has opened its
topics.

**`archive_directory`** (`string`, `SDF_RD`, default empty) is where
`archive-key-files` keeps the old files it takes out of a topic, a batch per
key and purge ([`tranger2_archive_key_files()`](#tranger2_archive_key_files)):
an absolute path of a directory that exists, on the filesystem of the store,
neither inside the tranger's directory nor holding it. It is configuration, and
never a parameter of the command: a peer that chose it can have the files of
the store linked wherever the yuno can write. A yuno that archives sets it in
its config of the service:

```json
"kw": {
    "path": "/yuneta/store/raw_events/myapp",
    "archive_directory": "/yuneta/store/archive"
}
```

(c-tranger-max-command-records)=
**`max_command_records`** (`integer`, `SDF_RD`, default `0`, no limit) is the
maximum of records that ONE command of a peer makes the tranger read. A
command runs whole inside the loop of the yuno, and every record it reads is
a json held until the answer is sent. Measured on 7.33.0, records of 170
bytes in 10 keys, one command of a peer with `read`:

| Records | `open-list return_data=1` | `get-page limit=<all>` | live `open-list` |
|---|---|---|---|
| 10,000 | 0.04 s, 22 MB | 0.05 s, 24 MB | 0.04 s, 22 MB kept |
| 100,000 | 0.37 s, 222 MB | 0.43 s, 248 MB | 0.39 s, 222 MB kept |
| 1,000,000 | 4.2 s, 2.2 GB | 4.8 s, 2.5 GB | 4.0 s, 2.2 GB kept |

For that time the yuno answers nobody, and the memory of a live list is kept
until it is closed. With the maximum set, a command of a peer (a kw with
`__username__`: a session of `C_IEVENT_SRV`, or a `command-yuno` relayed by
the agent) is bounded:

| Command | Above the maximum |
|---|---|
| `get-page` | A `limit` above it is refused, before anything is counted or read: `-1` *"limit 6 is above max_command_records (5): ask for pages of at most that many records"*, and a WARNING, *"page of more records than max_command_records, refused"*. It is not cut down to the maximum: a client that computes its next `from_rowid` with the limit it asked skips the rows that were not sent. The default `limit` (100) is a limit too. |
| `open-list`, one-shot (`return_data=1`) | Refused when MORE records match: `-1` *"list '\<id>' matches more than max_command_records (5) records of topic '\<topic>': narrow it (key, from_rowid/to_rowid, from_t/to_t), or page it with open-iterator and get-page"*, with no data, and a WARNING, *"list of more records than max_command_records, refused"*. The read stops one record past the maximum, and no other key is opened. A list is whole or it is not answered. |
| `open-list`, live | The same for its history: the list is closed again and refused. Then, when its APPENDS take it to the maximum, it stops keeping records and drops the ones it kept, with ONE WARNING, *"live list past max_command_records: its records are no longer kept, its appends are still published"*. `get-list-data` answers `-1` *"list '\<id>' keeps no records: its appends took it past max_command_records (5). ..."* from then on, and every `EV_TRANGER_RECORD_ADDED` is still published. |

A command of C code of the yuno (no `__username__`) is not bounded.
**Nothing changes until a deployment sets it**: with the default, `0`, a
peer reads without bound, as in every release up to 7.33.0. A yuno whose
tranger a SPA or an operator reads sets it in the config of the service:

```json
"kw": {
    "path": "/yuneta/store/raw_events/myapp",
    "max_command_records": 10000
}
```

10000 is 20 times the largest page `gui_treedb` asks for (its page sizes are
50, 100, 200 and 500 records, and its one `open-list return_data=1` reads the
`__snaps__` of a treedb), and by the table above about 0.05 s and 25 MB a
command for records of that size: the memory grows with the size of the
records, so a store of big records wants a lower one.

```bash
# max_command_records 5; topic 'pp' holds 13 records in the keys A (4), B (4) and C (5)
command-yuno id=<id> service=<tranger> command=open-iterator iterator_id=it1 topic_name=pp rkey=.*
command-yuno id=<id> service=<tranger> command=get-page iterator_id=it1 from_rowid=1 limit=6
# -> -1 <role^name>: limit 6 is above max_command_records (5): ask for pages of at most that many records
command-yuno id=<id> service=<tranger> command=get-page iterator_id=it1 from_rowid=1 limit=5
# -> 0 {"total_rows": 13, "pages": 3, "data": [5 records]}    (then from_rowid=6, from_rowid=11)
command-yuno id=<id> service=<tranger> command=open-list list_id=x topic_name=pp return_data=1
# -> -1 <role^name>: list 'x' matches more than max_command_records (5) records of topic 'pp': narrow it (key, from_rowid/to_rowid, from_t/to_t), or page it with open-iterator and get-page
command-yuno id=<id> service=<tranger> command=open-list list_id=x topic_name=pp key=C return_data=1
# -> 0 <role^name>: List loaded: 'x', 5 records
```

What it does not bound: `list-keys` with `limit=0` answers every key of the
topic (a row per key, no record is read), and a filtered `open-iterator`
indexes its key at the open (measured: 0.06 s and 4 MB for a million rows).

(c-tranger-max-owner-handles)=
**`max_owner_handles`** (`integer`, `SDF_RD`, default `0`, no limit) is the
maximum of handles that ONE owner holds open at a time through the commands
of a peer: live lists, iterators and realtime feeds, counted together. A
handle is not free. An iterator keeps its row index (4 MB for a million
rows), a live list every record it collects, a feed is asked at every append
of its topic, and on a replica a feed is a directory of the store and an
inotify instance of the yuno's user (`fs.inotify.max_user_instances`, for
all its processes). And the handles of a command relayed by the agent are
closed by nobody when the operator's session ends (see
[*A handle is its opener's*](#c-tranger-handle-owner)): they stay until
somebody closes them or the yuno stops.

The owner is the one a handle is refused to the others by: the channel the
command came by and its user (`__username__`). With the maximum set, an
`open-list` (live), an `open-iterator` or an `open-rt` of an owner that
already holds that many is refused before anything is opened: `-1`
*"\<role^name>: cannot open iterator 'it4': you hold 3 handles open (lists,
iterators and realtime feeds) and max_owner_handles is 3: close one first
(close-list, close-iterator, close-rt)"*, and a WARNING, *"owner with
max_owner_handles handles open, one more refused"* (with the `src`, the
`user` and `held`). Only the handles that are alive count: one that went
with its topic does not. A one-shot `open-list` (`return_data=1`) leaves
nothing open and is not counted. A command of C code of the yuno (no
`__username__`) is not bounded.

**Nothing changes until a deployment sets it**: with the default, `0`, a
peer with `read` opens as many handles as it wants, as in every release up
to 7.33.0. It bounds ONE owner, not the yuno: the sessions of a yuno are
bounded by the channels of its server.

```json
"kw": {
    "path": "/yuneta/store/raw_events/myapp",
    "max_owner_handles": 100
}
```

A card of `gui_treedb` holds one handle (a Rows card an iterator, a Live card
a feed), so 100 is far above what a person opens, and through the agent's
relay, where every session of a user is one owner, it is what that user can
leave behind.

```bash
# max_owner_handles 3; user alice holds it1, rt1 and a live list
command-yuno id=<id> service=<tranger> command=open-iterator iterator_id=it4 topic_name=pp key=1
# -> -1 <role^name>: cannot open iterator 'it4': you hold 3 handles open (lists, iterators and realtime feeds) and max_owner_handles is 3: close one first (close-list, close-iterator, close-rt)
command-yuno id=<id> service=<tranger> command=close-iterator iterator_id=it1
command-yuno id=<id> service=<tranger> command=open-iterator iterator_id=it4 topic_name=pp key=1
# -> 0 <role^name>: Iterator opened: 'it4'
```

(c-tranger-keys-file)=
**`keys_file`** (`string`, `SDF_RD`, default `""`) is the path of the file
with the keys of the store. With it, the store writes each new record
encrypted (AES-256-GCM). The md2 files, the names of the keys and the topic
files stay in clear. The file is json and only its owner reads it (mode
`0600`):

```json
{
    "keys": {
        "1": "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
    }
}
```

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "database": "mydb",
    "master": true,
    "keys_file": "/yuneta/agent/keys/mydb.keys"
}
```

The agent makes this file with `create-store-key name=mydb`
([its commands](#yuneta-agent-store-keys)). The steps from a plain store to an
encrypted one are in [the guide](#guide-encrypt-store). Put the path in the
config, never the key. A path inside the directory of the store is refused,
because each copy of the store carries what is in it: *"The keys of a store
cannot be inside the directory of the store, its copies would carry them:
refused"*. The same goes for `groups_keys_dir`. Every yuno that reads the store needs the file: the master and each
replica. A utility reads the store with `--key-file=<path>`, and the records
of its groups with `--groups-dir=<directory>` too:

```bash
tr2list /yuneta/store/myapp/mydb/tracks --key-file=/yuneta/agent/keys/mydb.keys --groups-dir=/yuneta/agent/keys/mydb.groups
```

A store that encrypted keeps a marker. If it is opened with no keys, it
refuses every append, with the ERROR *"Cannot append record, it must be
encrypted and it cannot be: nothing written"*. A `keys_file` that does not
load is a CRITICAL at `on_critical_error`, and the store refuses its appends
too. A store with the marker and a config with no `keys_file` says it once
at the start of the yuno: a master with the CRITICAL *"The store is
encrypted and this yuno has no keys_file: its encrypted records are not read
and its appends are refused"* (at `on_critical_error`), a replica with the
same ERROR for its reads. **A lost key is lost data.** The command
`cipher-info` says what the store does:

```bash
command-yuno id=<id> service=<tranger> command=cipher-info
# -> {"keys": true, "encrypt": true, "required": true, "current": 1, "versions": [1],
#     "not_read": {"no_key": 0, "bad_tag": 0},
#     "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}
```

The `fingerprint` is the one that `list-store-keys` of the agent says for the
same keys. A store remembers the keys it was written with. The file of keys of
another store, or a lost file that was made again, does not load: *"These are
not the keys of this store: ..."*. It is then a `keys_file` that does not load.

The agent of the node makes the file and rotates its key: see
[its page](#yuneta-agent-store-keys). After a rotation, the yuno that writes the
store reads the file again with `reload-keys`. A replica does it by itself
([A store with replicas](#encryption-replica)):

```bash
command-yuno id=<master> service=<tranger> command=reload-keys
# -> 0 <role^name>: keys of the store '<tranger>' read again
```

A file that does not load changes nothing: the store keeps the keys it had.
The way back to a plain store and the cost are in
`kernel/c/timeranger2/DESIGN-encryption-at-rest.md` §13.

(c-tranger-groups)=
**`groups_keys_dir`** (`string`, `SDF_RD`, default `""`),
**`groups_autocreate`** (`boolean`, default `false`) and **`topic_groups`**
(`dict`, default `{}`) give some keys of the store a keyring of their own: a
group. A group is a set of primary keys, for example the keys of a device or
of a tenant. Its records are encrypted with the keys of the group,
`<groups_keys_dir>/<group>.keys`, and the keys of the store do not open
them. The store needs its own `keys_file` too.

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "database": "mydb",
    "master": true,
    "keys_file": "/yuneta/agent/keys/mydb.keys",
    "groups_keys_dir": "/yuneta/agent/keys/mydb.groups",
    "groups_autocreate": true,
    "topic_groups": {
        "tracks": "{key}",
        "invoices": "tenant1"
    }
}
```

`topic_groups` names the group of the keys of each topic. The group
`"{key}"` is the group named as the key itself: a keyring for each key. A
topic that is not named is of the store. With `groups_autocreate` the master
makes the file of a new group at its first record. Without it the agent makes
each one (`create-store-key name=mydb group=<group>`).

`topic_groups` needs `groups_keys_dir`. A record of a group is never written
with the key of the store, so this configuration is a critical error
(`on_critical_error`), and the store refuses its appends:

```json
"kw": {
    "keys_file": "/yuneta/agent/keys/mydb.keys",
    "topic_groups": {
        "tracks": "{key}"
    }
}
```

The same happens when the group of a topic is not a name (a string that is
not empty). A group is named as its file: no `/`, not starting with `.`. With
`"{key}"` the names are those of the keys of the topic: `AA:BB:CC:01`,
`user@example.com`.

With a `keys_file` that says `"encrypt": false` (the way back to a plain
store) the groups only read: their old records are read, and the new records
of their keys are plain, as every new record of the store.

A group with no file of keys is locked: its records are not read, and its
appends are refused. Delete the keys of a group
(`delete-store-key name=mydb group=<group> force=1`, then `reload-keys`), and
its whole history is unreadable, in the store and in each copy of it, when no
copy of the file of keys is left (the safe copy, a backup of the node, another
node that has the keys). No other group is touched. Until that `reload-keys` the yuno reads and writes
the records of the group with the keys it has in memory. A group in use
holds about 2.4 KB of memory.

The store knows which groups it used. If the directory of the groups is
another one, or a file of it was deleted by hand, those groups are locked, with
`groups_autocreate` too. The cause of the ERROR is *"the store used the keys
of its group, and their file is not in the directory of the groups..."*. Bring
the file back. Other keys under a version that the group used are refused:
*"These are not the keys of this group..."*.

A group whose keys were deleted with `delete-store-key` stays locked, with
`groups_autocreate` too. To use its name again, take the old records of its
keys away first, because a list with records that nobody can open is refused:

```bash
command-yuno id=<id> service=<tranger> command=delete-key topic_name=tracks key=dev-17 force=1
create-store-key name=mydb group=dev-17
command-yuno id=<id> service=<tranger> command=reload-keys
```

`reload-keys` sets the groups of the configuration again too. After a fault at
the start (no file of keys, a directory of groups that was refused), correct it
and send `reload-keys`: no restart is needed. When the groups cannot be set it
answers -1, and a store that never had them goes on refusing its appends.

The directory is of its owner alone (mode `0700`). A directory that is
refused is a CRITICAL at `on_critical_error`, and the store refuses its
appends. Do not give groups to a topic of a treedb: a treedb loads every node
at its open, and a locked group there is a treedb that does not load.
`cipher-info` names the groups in memory:

```bash
command-yuno id=<id> service=<tranger> command=cipher-info
# -> {..., "groups_dir": "/yuneta/agent/keys/mydb.groups", "groups": [{"group": "dev-17", "current": 1}],
#     "topic_groups": [{"topic": "tracks", "group": "{key}", "open": true}]}
```

Look at `topic_groups` after each change of the configuration. A topic with
`"open": false` is not open, or its name has a typing error. In that case the
records of the topic that you meant go with the keys of the store.

(c-tranger-sync-ms)=
**`sync_ms`** (`integer`, `SDF_RD`, default `0`) is for a power cut. An
append does not wait for the disk: the kernel has the bytes and writes them
some seconds later. So a yuno that dies loses nothing, and a machine that
loses power loses those seconds. With `sync_ms` a master writes to the disk
what the store wrote, every `sync_ms` milliseconds and at its stop. It makes
the store safer, not faster. With 0 there is no timer.

The timer does not block the yuno: only the files that changed are synced, by
the event loop
([`tranger2_start_sync()`](<#tranger2_start_sync>)). Two calls do block, one
`syncfs()` each: the one at the start of the service, before it serves, and
the one at its stop.

With any value, the start after a power cut can find rows whose content never
reached the disk. The master cuts them and says how many, with the ERROR
*"Records lost in a power cut, ..."* (see
[`tranger2_open_iterator()`](#tranger2_open_iterator)).

The timer is a `C_TIMER`, and it is checked at each periodic time of the
yuno (`timeout_periodic` of `C_YUNO`, 1 second by default). So the store is
not synced more often than that: `"sync_ms": 100` syncs once a second, and a
power cut can lose up to that second.

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "master": true,
    "sync_ms": 1000
}
```

(c-tranger-synced)=
**When is a record in the disk?** `add-record`, `EV_TRANGER_ADD_RECORD` and
`tranger2_append_record()` answer when the kernel has the record, not the
disk. Code of the yuno that must not say "saved" before the disk has it sends
`EV_TRANGER_SYNC` to the `C_TRANGER`, and hears `EV_TRANGER_SYNCED`
`{"gen": 1234, "result": 0}` in another turn of the loop. It works with any
`sync_ms`, 0 too. Many records may wait for one answer:

```C
/*  A record is saved: its sender waits for the disk  */
tranger2_append_record(tranger, "tracks", 0, 0, &md, jn_track);
priv->wait_gen = tranger2_write_gen();
gobj_send_event(priv->gobj_tranger, EV_TRANGER_SYNC, json_object(), gobj);

/*  The action of EV_TRANGER_SYNCED (subscribe to it)  */
json_int_t gen = kw_get_int(gobj, kw, "gen", 0, KW_REQUIRED);
int result = (int)kw_get_int(gobj, kw, "result", -1, KW_REQUIRED);
if(priv->wait_gen && (result < 0 || gen >= priv->wait_gen)) {
    priv->wait_gen = 0;     // answered once, also when it is lost
    answer_to_the_sender(gobj, result);
}
KW_DECREF(kw)
return 0;
```

With a `result` of -1 (logged) the records up to `gen` may never reach the
disk. Answer that they were not saved, so their sender sends them again. Do
not wait for the next event: its `result` can be 0, and it says nothing about
the records that the disk refused. `gen` is then the one of the end of the
sync, so it has also what was appended while the sync was on. The event is
published only when somebody asked for it, and it is not for a remote peer.

(c-tranger-compress-after-days)=
**`compress_after_days`** (`dict`, `SDF_RD`, default `{}`) compresses the
content of the old files of the topics that it names: `{"<topic>": <days>}`.
The files of today and of the `<days>` days before it stay as they are. The
older ones are compressed in blocks. The content of the telemetry stores that
were measured became 6 to 21 times smaller. A program that reads the store
sees no difference: the records, their
`g_rowid`, the lists, the iterators and the pages are the same. With a
[`keys_file`](#c-tranger-keys-file) the compressed files are encrypted.

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "master": true,
    "compress_after_days": {"tracks": 7, "alarms": 30}
}
```

A master makes a pass 10 seconds after its start, and then one each hour. It
works in slices of about 5 milliseconds with a rest of 20, so the yuno goes on
with its work. A topic that is not open is looked for again each minute, four
times. If it is still not open, a WARNING says it one time, and each hourly
pass looks for it. `not_open` has these topics, with the number of passes that
did not find them open. A topic whose file ids do not sort as time (a queue) is
refused with an ERROR. To see the work, and to do it by hand:

```bash
command-yuno id=<id> service=<tranger> command=compress-info
# -> {"compress_after_days": {"tracks": 7}, "not_open": {}, "working": null, "waiting": 0,
#     "last": {"tracks": {"topic_name": "tracks", "finished": true, "failed": false,
#              "keys": 312, "files": 1204, "rows": 24310022, "bytes_before": 4861230112,
#              "bytes_after": 412200310, "files_left": 0, "left": [], "t": 1798066800}}}
command-yuno id=<id> service=<tranger> command=compress-key-files topic_name=tracks before=2026-12-01
# -> 0 <role^name>: compress-key-files of topic 'tracks' started: follow it with compress-info
command-yuno id=<id> service=<tranger> command=expand-key-files topic_name=tracks
```

The two commands are refused when the service is stopped. `files_left` counts
the files that were left as they are, and `left` names the first 20 with the
cause, for example one that was written in the last 10 seconds.

**Update every program that reads the store before you set it**: the
replicas, `tr2list` and the other tools. An SDK of 7.35 or before does not
find the content of a compressed file. Before you go back to such an SDK, take
the topic out of `compress_after_days`, restart the yuno and run
`expand-key-files`. Then make sure that `files_left` is 0. If it is not, wait 10
seconds and run the command again. The cost and the limits are in
`kernel/c/timeranger2/DESIGN-compression.md`.

(c-tranger-keep-days)=
**`keep_days`** (`dict`, `SDF_RD`, default `{}`) deletes the old files of the
topics that it names: `{"<topic>": <days>}`. With no `keep_days`, a history
grows until somebody purges it. The days are an integer from 0 to 36500. Another value is an
ERROR at the start, and the files of that topic stay.

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "master": true,
    "keep_days": {"tracks": 90, "alarms": 365}
}
```

- **What stays**: the records of the last `<days>` days, and one or two files
  more of each key. `0` keeps everything.
- **The last file of a key always stays**, however old it is. A device that is
  silent for longer than the period keeps its last records, so it does not look like
  one that never spoke.
- **The file before the first one that stays** stays too, when more than `<days>` days are
  between the two. The next point says why.
- **The days are of the clock of the machine.** If the clock goes ahead by more than
  `<days>`, a pass deletes files that are not old. But the last file that the key wrote with
  the correct clock stays, while the files of the wrong clock are of the last `<days>` days
  of that clock. When the clock is correct again, the key goes on writing there.
- **Correct a clock that is ahead before `<days>` days.** After that time the first files of
  the wrong clock are old too, and the last correct file is deleted with them. When the clock
  is correct again, the records of the key are refused with an ERROR, until the correct time
  passes the period that was deleted. Few days in `keep_days` leave little time.
- **No `g_rowid` changes.** The purge is the one of
  [`tranger2_delete_key_files()`](#tranger2_delete_key_files).
- **A record that comes late is refused**, if its time is in a period that is
  gone. Give more days than the longest delay of your devices.
- **With an `archive_directory`** the files are archived and not deleted. An
  `archive_sender` can then take the batches to another machine. The archive is on the disk of
  the store, so the disk has more room only when the `archive_sender` removes what it sent:

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "master": true,
    "keep_days": {"tracks": 90},
    "archive_directory": "/yuneta/store/archive"
}
```

A master makes a pass one minute after its start, and then one each hour. It
works in slices, as `compress_after_days` does. A purge writes the base of the key to
the disk, so it blocks the yuno some tens of milliseconds for each key that has old
files. One purge takes at most 500 files of a key, and the next slice takes the rest.

A topic that is not open is looked for again each minute, four times. If it is still not
open, a WARNING says it one time, and each hourly pass looks for it. A queue is refused
with an ERROR, because the ids of its files do not sort as time. So is a topic of a
treedb or a msg2db, because its keys are its nodes. The one exception is a topic of
a treedb whose schema says that it is a
[history](#treedb-history-topic) (7.45.0+). To see the work:

```bash
command-yuno id=<id> service=<tranger> command=retention-info
# -> {"keep_days": {"tracks": 90}, "keep_periods": {}, "archive_directory": "",
#     "not_open": {}, "refused": {}, "working": null, "waiting": 0,
#     "last": {"tracks": {"topic_name": "tracks", "days": 90, "periods": 0, "filename_mask": "%Y-%m-%d", "before": 1790426800,
#              "keys": 312, "keys_seen": 312, "keys_purged": 298, "rows": 214002,
#              "keys_failed": 0, "stopped": "", "t": 1798202800}}}
```

If a key fails, its files stay, an ERROR gives the cause, and the work goes on with the
next key. After three keys that fail with none purged in between, the work on that topic
stops. An archive directory that does not exist makes every key fail, for example. The
next pass starts at the key that follows. A pass that fails raises the
[alert](#c_yuno_alerts) `store_retention_failed`, and a pass that does not fail ends it.

(c-tranger-keep-periods)=
**`keep_periods`** (`dict`, `SDF_RD`, default `{}`, 7.45.0+) is the same retention, counted
in periods of the files: `{"<topic>": <periods>}`. The period is the last field of the
`filename_mask` of the topic: a year with `%Y`, a month with `%Y-%m`, a day with
`%Y-%m-%d`. A topic with no mask of its own has the one of the store, as in this example. The files of the last `<periods>` periods stay, and the file of the current one.

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "master": true,
    "filename_mask": "%Y",
    "keep_periods": {"invoices": 5}
}
```

CAUTION: look at the mask of the store before you write `keep_periods` in a store that exists. The mask is
written in the store when it is made, and the `filename_mask` of the configuration does not change it after
that. A store made with the default mask, `%Y-%m-%d`, has files of one day, and there `keep_periods` 5 is five
**days**. Up to 7.48.0 such a store kept five days also with `"filename_mask": "%Y"` in its configuration, it deleted the rest one
minute after the start, and nothing said it.

```bash
cat /yuneta/store/myapp/myapp/__timeranger2__.json     # "filename_mask": "%Y" is files of one year
ls /yuneta/store/myapp/myapp/invoices/keys/*/ | head   # 2026.json, and not 2026-12-30.json
```

From 7.48.1, when the files of the store are of a shorter period than the `filename_mask` of the configuration, **no
file goes**. An ERROR says the two masks, and `retention-info` has the cause in `refused`:

```text
"msg": "keep_periods names a topic whose old files cannot be taken: they stay", "topic": "invoices",
"filename_mask": "%Y-%m-%d", "asked_mask": "%Y"
```

A configuration with no `filename_mask` asks for `%Y-%m-%d`. So in a store with files of one hour, write its mask in the
configuration, or `keep_periods` is refused:

```json
"filename_mask": "%Y-%m-%d-%H",
"keep_periods": {"samples": 48}
```

If the configuration asks for a shorter period than the one of the files, nothing is lost: more stays than it asks. A topic that
was created with a mask of its own is not compared, because the configuration does not name that mask: its periods are the ones of
its files. The report of each topic in `retention-info` has the `filename_mask` of its files. Look at it before you count.

In a store with files of one day, count the days: `keep_days`, or `keep_periods` with the days that you want. To
be sure, set an `archive_directory` first. The files then go there, and nothing is deleted.

With the mask `%Y`, on 2026-12-30 the files of 2021 to 2026 stay, and the ones of 2020 and before are
deleted. This is what a rule such as "keep five years" asks. Days do not say it: 1825
days leave four whole years and part of another one on the last day of a year.

- **Periods of time, not a number of files.** A key that was silent for two years has no
  files of them, and those two years count.
- **The periods are in UTC**, as the names of the files.
- `0` keeps everything. A number that is not an integer from 0 to 1000000 is an ERROR at the
  start, and the files of that topic stay.
- **A topic goes in one of the two**, `keep_days` or `keep_periods`. A topic in both is an
  ERROR at the start, and its files stay.
- All the rest is as in [`keep_days`](#c-tranger-keep-days): the last file of a key always
  stays, and so does the file before a silence longer than the periods. The pass is each hour, `archive_directory` archives, and `retention-info` shows
  the work.

**A history of a treedb.** The two attributes take a topic of a treedb if its schema
says `'history': true` ([how to write it](#treedb-history-topic)). They are attributes of the
tranger of the treedb. In a treedb that `C_TREEDB` opens, it is the service `tranger_<treedb>`:

```json
"global": {
    "tranger_treedb_myapp.keep_periods": {"logins": 5}
}
```

Two things are different there:

- **A file with a record that a snapshot holds stays**, and so do the files after it.
  When you remove the snapshot (`remove-snap`), the next pass takes them.
- **The last record of a key is the node**, and its file always stays. So every node is
  there after a pass, also after a restart. After a clock that went back for a while, that
  file can be an old one.

If the treedb of a topic is closed and its tranger goes on, no file of the topic goes, with
the mark or without it. `retention-info` has the cause in `refused`.

The first history of the SDK is the logins, `users_accesses`, in the store of `C_AUTHZ`. See
[how to bound them](#authz-keep-periods).

(c-tranger-copy-directory)=
**`copy_directory`** (`string`, `SDF_RD`, default `""`), **`copies_kept`**
(`integer`, default `1`) and **`copy_at`** (`string`, default `""`) make a copy
of the whole store while the yuno works. The copy has the records that the
store had at one instant, in all its topics together, and none of later. Since
7.39.0.

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "database": "myapp",
    "master": true,
    "copy_directory": "/yuneta/copies/myapp",
    "copies_kept": 2,
    "copy_at": "03:30"
}
```

`copy_directory` is an absolute path that exists. It must be on the filesystem of
the store, because the files of a copy are hard links. It must not be inside
the store, or hold it. Each copy goes in
`<copy_directory>/<database>/<copy_id>/`. If two stores have a database of the
same name, give each one a `copy_directory`: the second one is refused, and its
commands do not see the copies of the first one. When a
new copy is whole, the oldest ones that are more than `copies_kept` are
removed. With `0` none is removed. Only a directory with the manifest of a copy counts:
other files of that directory are never removed.

With `copy_at` the yuno makes a copy each day at that local time. If the yuno did
not run then, it makes the copy 10 seconds after its start. A copy that fails
raises the [alert](#c_yuno_alerts) `store_copy_failed` with the cause, and the
yuno tries again each hour. The first good copy ends the alert. A `copy_at` that is
not `HH:MM` is an ERROR, and there is no copy each day.

```bash
command-yuno id=<id> service=<tranger> command=copy-store
# -> 0 <role^name>: copy of the store started: follow it with list-copies
command-yuno id=<id> service=<tranger> command=list-copies
# -> {"copies": [{"copy_id": "1798201046", "database": "myapp", "t": 1798201046,
#                 "directory": "/yuneta/store/myapp/myapp", "files": 41233, "bytes": 18230112344,
#                 "encrypted": false, "min_read_version": "", "sdk": "7.39.0",
#                 "path": "/yuneta/copies/myapp/myapp/1798201046"}],
#     "working": null,
#     "last": {"copy_id": "1798201046", "step": "done", "finished": true, "failed": false,
#              "comment": "", "files": 41233, "bytes": 18230112344, "rounds": 3,
#              "last_round_us": 1840, "t": 1798201049, "ms": 11874},
#     "copy_directory": "/yuneta/copies/myapp", "copies_kept": 2, "copy_at": "03:30",
#     "next_t": 1798252200}
```

The copy works in slices of about 5 milliseconds with a rest of 5. Only the last
round goes on to its end, and `last_round_us` says how long it was. A copy takes
no disk when it is made. It keeps the files that the store purges, compresses
or deletes later, until the copy is removed.

**A copy keeps what the store deletes later.** That includes a record that somebody
wiped (`zero_payload` of [`tranger2_delete_instance()`](#tranger2_delete_instance)).
If the record must not be in any place, delete the copies that are older than the wipe.

**It is a copy on the same disk.** It protects from a mistake (a key that
somebody deleted, a new release that wrote bad records), not from a disk that
dies. For that, send the copies to another machine with the yunos
[`archive_sender`](#archive-sender-copies) and [`archive_keeper`](#archive-keeper-copies)
(7.41.0+).

(c-tranger-journal-directory)=
**`journal_directory`** (`string`, `SDF_RD`, default `""`), **`journal_period`**
(`integer`, default `1000`) and **`journal_max_bytes`** (`integer`, default
`268435456`) make the store write its journal: which files changed, and from which size to
which size. The journal has no data. It is what another yuno needs to keep a second store
equal to this one, some seconds behind. Since 7.42.0.

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "database": "myapp",
    "master": true,
    "journal_directory": "/yuneta/store/journals"
}
```

`journal_directory` is an absolute path that exists. It must not be inside the store, or hold it. The
journal goes in `<journal_directory>/<database>/`. If two stores have a database of the same
name, give each one a `journal_directory`: the second one is refused.

The changes go in rounds. The first write after a round starts a timer of `journal_period`
milliseconds, 100 at least, and the round ends with it. A store that nobody writes has no timer. When
the rounds take more than `journal_max_bytes`, 1 MB at least, the journal begins again with a new list of the files.

The store of a treedb takes them from `global`, with the name of its service:

```json
"global": {
    "tranger_treedb_myapp.journal_directory": "/yuneta/store/journals"
}
```

```bash
command-yuno id=<id> service=<tranger> command=journal-info
# -> {"journal_directory": "/yuneta/store/journals", "journal_period": 1000, "journal_max_bytes": 268435456,
#     "journal": {"epoch": 1798243200, "round": 812, "t": 1798246811004, "base_round": 3,
#                 "files": 41233, "bytes": 18230112344, "rounds_bytes": 918221,
#                 "round_files": 24, "round_us": 310, "failed": false, "comment": ""}}
```

`base_round` is `-1` until the list of the files is whole. A journal that cannot be written, for example with
a full disk, raises the [alert](#c_yuno_alerts) `journal_failed`. The store goes on, and
tries to begin another journal each 10 minutes. `last_failure` of `journal-info` has the report
of the one that failed, also when it did not begin.

A store with a symbolic link has the same alert, and no journal. The store works with the link, but a
second store does not get what is behind it. Put the real file or directory in the store.

The cost is one open and one close more for each file and round. A store with 1000 files that change
in each second pays 2 or 3 milliseconds for each round. With 10,000 files it pays 30 to 45, so give that
store a longer `journal_period`.

**To restore a copy**, stop the yuno, move the store away, and use
[`tr2restore`](#util-tr2restore):

```bash
ycommand -c 'kill-yuno id=<id>'
mv /yuneta/store/myapp/myapp /yuneta/store/myapp/myapp.old
tr2restore /yuneta/copies/myapp/myapp/1798201046 /yuneta/store/myapp/myapp
ycommand -c 'run-yuno id=<id>'
```

The copy of a store with a [`keys_file`](#c-tranger-keys-file) is encrypted, and
the keys are not in it. Keep them in another place: with no keys the copy
is not read. Do not open the `store/` directory of a copy: its files are the ones of
the live store. What a copy promises and what it does not is in
`kernel/c/timeranger2/DESIGN-store-copy.md`.

(c-tranger-watch-rt-disks)=
**`watch_rt_disks`** (`boolean`, `SDF_RD`, default `true`) says whether a
master watches the `disks/` directory of each topic it opens. The watch is
how a master learns of the realtime readers of OTHER processes (`rt_by_disk`
followers: a replica yuno, `tr2list --follow`), to feed them at every append.
It costs one inotify instance (and its descriptor) per open topic, held until
the topic is closed, and the instances are counted per USER
(`fs.inotify.max_user_instances`, 4096 with the package, 128 by default in
Linux), for all the processes of `yuneta` together. A store of many topics
spends them: at the limit every new watcher of every yuno of the node fails
with the CRITICAL *"inotify_init1() FAILED"* (errno 24), and what it was
to watch is not heard.

With `false` a master's tranger is started with no loop: it watches no
topic and holds no instance. The lists, iterators and realtime feeds of the
yuno itself, the ones of its commands included, are fed from memory and do
not change. A reader of another process still opens the topic and reads
what is on disk at its open. It gets no record after that, and no error is
said on either side. Set it only for a store nobody follows from outside.
A tranger with `master` false ignores it: its own feeds need the loop.

```json
"kw": {
    "path": "/yuneta/store/queues/myapp",
    "master": true,
    "watch_rt_disks": false
}
```

A tranger that a gclass creates for itself is set by its service name in
`global`. The queues of the MQTT broker (two topics per session, see
[its page](#mqtt-broker-queue-watchers)):

```json
"global": {
    "tranger_queues.watch_rt_disks": false
}
```

```bash
# inotify instances of a yuno
ls -l /proc/<pid>/fd | grep -c inotify
```

### Commands

| Command | Description |
|---------|-------------|
| `topics` | List all topics: their names, or with `expanded=1` a desc each (`{topic_name, system_flag, pkey, tkey, topic_version}`). `system_flag` is what tells whether the topic's `t`/`tm` are seconds or **milliseconds** (`sf_t_ms` / `sf_tm_ms`). |
| `create-topic` | Create a topic, or answer the one that is there (the command is idempotent): `topic_name`, `pkey` (default `id`), `tkey` (default `tm`), `system_flag` (default `sf_string_key`, names joined by `\|`), `jn_cols` and `jn_var` (json objects, and `null` is none). Permission `create`. A NEW topic is created by the master only: a replica answers `-1` *"\<role^name>: tranger '\<name>' is READ-ONLY, this yuno is not its master: create-topic of a new topic runs on the master"*. A `jn_var` with a higher `topic_version` changes the version of a topic that is there: the tranger writes its `topic_cols.json` from `jn_cols` and its `topic_var.json` again. That change is refused for a system topic, for a topic of a treedb or a msg2db open on the tranger (its schema is theirs: `save-schema` + `apply-schema`), and without `jn_cols`. A topic with no columns by design sends `jn_cols={}`: `command-yuno id=<id> service=<tranger> command=create-topic topic_name=pp jn_cols='{"id":"","tm":0}' jn_var='{"topic_version":2}'`. What is refused, and what only a peer is refused, is in [*What a command is handed*](#c-tranger-peer-data). |
| `open-topic` | Open an existing topic. A topic that is not there answers `-1` *"\<role^name>: Topic not found: '\<topic>'"*. Its `data` is the description of the topic, what `desc` answers, and so is `create-topic`'s: `command-yuno id=<id> service=<tranger> command=open-topic topic_name=pp` answers `{"topic_name": "pp", "pkey": "id", "tkey": "tm", "system_flag": "sf_string_key", "topic_version": 1, "cols": {...}}`. Up to 7.33.0 both answered the topic the tranger works with: its `cache` of every key and file, its open files, and its `lists`, `disks` and `iterators` with their pointers and the ids every session gave them, to any peer with `read`. And to a C caller a json that is not its own. |
| `delete-topic` | Delete a topic. **Irrecoverable and master-only**: a replica answers `-1` *"\<role^name>: tranger '\<name>' is READ-ONLY, this yuno is not its master: delete-topic runs on the master"*, with no log (up to 7.26.9 an ERROR *"Only master can delete"*). A topic that still holds records needs `force=1`, and the refusal says so: `command-yuno id=<id> service=<tranger> command=delete-topic topic_name=frames force=1`. So does a topic with a key that was not readable at the open, whose records are in no count (7.45.0+). The delete is one step: a stop in the middle leaves the topic whole, or deleted (7.45.0+, see [`tranger2_delete_topic()`](#tranger2_delete_topic)). Before 7.21.0 the guard never fired and a topic with records was deleted on the first call. A system topic is refused (`force` does not lift it), and so is, from a peer, a topic of a treedb or a msg2db open on the tranger (see [*What a command is handed*](#c-tranger-peer-data)). |
| `delete-key` | Delete a whole key (primary key) of a topic and every record it holds. **Irrecoverable and master-only** (a replica answers `-1` *"... READ-ONLY ... delete-key runs on the master"*, with no log, and up to 7.26.9 an ERROR). The delete propagates to the in-process subscribers and to the `rt_by_disk` followers. A key that still holds records needs `force=1`. The refusal names the record count. A key with files that were not readable at the open needs it too: its records are in no count (7.45.0+). A key that is not there is an error, not a silent success. From a peer, a key of a topic of a treedb or a msg2db open on the tranger is refused: delete the node through the treedb (`delete-node`). |
| `delete-key-files` | Retention by hand: delete the OLD FILES of a key, the ones whose records were all appended before `before`, and keep every `g_rowid` where it was ([`tranger2_delete_key_files()`](#tranger2_delete_key_files)). `before` is an integer in the topic's unit of `t`, or a text read as a time bound is ([`tranger2_time_of_text()`](<#tranger2_time_of_text>): the text of a JSON integer is that integer, another text a date). Without `key` every key of the topic is purged, in this one call (about 1-2 ms per key). It answers `{rows, keys_purged, keys, keys_failed}`: `command-yuno id=<id> service=<tranger> command=delete-key-files topic_name=raw_events key=dev1 before=2026-09-21T00:00:00` and `... command=delete-key-files topic_name=raw_events before=1790035200` (every key). **Irrecoverable and master-only**, permission `delete`, like `delete-key`. The followers hear it. Refused before the tranger (see [*What a command is handed*](#c-tranger-peer-data)): a `before` that is not in the past, or a text that is no date (if it is read as now, it cuts everything before today), a topic whose `filename_mask` gives ids that do not sort as time (a queue, `%d-%m-%Y`, `%Y-%b`), and a topic of a treedb or a msg2db, from ANY caller (its keys are its nodes). A key not there answers `-1` *"\<role^name>: Key not found in topic '\<topic>': '\<key>'"* with no log, as `delete-key` does: it is no data of a wrong shape. After it, `list-keys` gives the key its `purged`. The pages of an open iterator keep their positions across a purge (the ones of the rows purged are returned empty). A multi-key iterator with a FILTERED part whose key was purged since its open is closed at its next `get-page`, which answers `-1` *"iterator 'it1' closed, old rows of its key 'K' were purged since it opened: open it again"*. On a REPLICA that did not count some rows of the files purged (a md2 file it was not able to read), the purge moves its numbering of the key to the master's (the WARNING *"The numbering of the key moved to the master's"*, and `renumbered` in [`tranger2_topic_key_range()`](#tranger2_topic_key_range)): an iterator with absolute rowid bounds pages the SAME rows after it, under their new g_rowids -- one opened with `from_rowid=3 to_rowid=4` over `Qc1:3 Qc2:4` pages `Qc1:5 Qc2:6`, a multi-key one too (its parts are opened with the bounds moved. Before this fix they paged `Qb1:3 Qb2:4`, other rows, with no error). A negative bound is counted from the end of the key at each open of a part. |
| `archive-key-files` | As `delete-key-files` (the same parameters, cut, refusals, permission `delete`, master-only, and the same answer `{rows, keys_purged, keys, keys_failed}`), and the files taken out of the topic are KEPT: each purge of a key hard-links them into a batch `<archive_directory>/<database>/<topic>/<key>/<upto>@<t>/` with the schema of the topic and a `manifest.json`, for another process to send or read and then remove ([`tranger2_archive_key_files()`](#tranger2_archive_key_files)). The directory is the `archive_directory` attribute: with it empty the command answers `-1` *"\<role^name>: tranger '\<name>' has no archive_directory configured: archive-key-files keeps the files there"*, with no log. `command-yuno id=<id> service=<tranger> command=archive-key-files topic_name=raw_events key=dev1 before=2026-09-21T00:00:00` answers `0` *"\<role^name>: topic 'raw_events': 1440 rows archived from 1 keys of 1"*. About three times the cost of a delete per key. The archive frees no disk until its reader removes a batch. |
| `compress-key-files` | Compress the content of the old files of a key, or of every key without `key`. No record is lost, and the records are read as always. `before` is as in `delete-key-files`, and without it every file but the one of now is taken. The answer does not wait: the work goes on in the background. Permission `write`, master-only. See [`compress_after_days`](#c-tranger-compress-after-days). Example: `command-yuno id=<id> service=<tranger> command=compress-key-files topic_name=tracks before=2026-12-01` |
| `expand-key-files` | The way back of `compress-key-files`, with the same parameters. Use it before a program of SDK 7.35 or before reads the store. Example: `command-yuno id=<id> service=<tranger> command=expand-key-files topic_name=tracks` |
| `compress-info` | The compression of the store: `{compress_after_days, not_open, working, waiting, last}`. `not_open` has the topics of the configuration that are not open, with the number of passes that did not find them. `working` is the report of the work that is on, `null` with none. `waiting` counts the works that did not start. `last` has the last report of each topic. Permission `read`. Example: `command-yuno id=<id> service=<tranger> command=compress-info` |
| `retention-info` | The retention of the store ([`keep_days`](#c-tranger-keep-days), [`keep_periods`](#c-tranger-keep-periods)): `{keep_days, keep_periods, archive_directory, not_open, refused, working, waiting, last}`. `refused` has the topics whose files cannot be taken, with the cause. `working` is the report of the work that is on, `null` with none. `last` has the last report of each topic. In it, `stopped` says why the work did not see all the keys, and it is empty when it did. Permission `read`. Example: `command-yuno id=<id> service=<tranger> command=retention-info` |
| `journal-info` | The journal of the store ([`journal_directory`](#c-tranger-journal-directory)): `{journal_directory, journal_period, journal_max_bytes, journal, last_failure}`. `journal` is the report of [`tranger2_journal_report()`](#tranger2_journal_report), `null` with none. `last_failure` is the report of the last journal that failed, and it is not there with none. Permission `read`. Example: `command-yuno id=<id> service=<tranger> command=journal-info` |
| `copy-store` | Start a coherent copy of the whole store in the [`copy_directory`](#c-tranger-copy-directory) attribute. The answer does not wait: the work goes on in the background. A second one while a copy is on is refused, and so is one with no `copy_directory`. Permission `write`, master-only. Example: `command-yuno id=<id> service=<tranger> command=copy-store` |
| `list-copies` | The copies of the store, the oldest first, and how they go: `{copies, working, last, copy_directory, copies_kept, copy_at, next_t}`. `working` is the report of the copy that is on, `null` with none. `last` is the report of the last one that this yuno made. `next_t` is the next time of `copy_at`, `0` with none. The copies of another store in the same directory are not in the list, and the comment of the answer says how many they are (7.45.0+). Permission `read`. Example: `command-yuno id=<id> service=<tranger> command=list-copies` |
| `delete-copy` | Delete a copy, with its `copy_id`. It is out of the list at once, and its files are removed in the background. Permission `delete`, master-only. Example: `command-yuno id=<id> service=<tranger> command=delete-copy copy_id=1798201046` |
| `open-list` / `close-list` | Open or close a record list (one-shot snapshot with `return_data=1`, else a live list collecting realtime appends). A live list opened by a remote session is that session's, like its iterators: it is closed when the session closes, and survives the session closing its last Live card. A **keyless** list accepts `rkey` (PCRE2 regex over the keys), and it governs both the disk load **and** the realtime feed. A list with no realtime feed (`to_rowid` set) is not its topic's, so it outlives it: `close-list` frees it after its topic closed, and a `delete-topic` frees the ones of that topic (after 7.25.3 they leaked, 10 KB each). The time bounds `from_t`, `to_t`, `from_tm` and `to_tm` are `DTP_JSON` (they were `DTP_STRING`, and an integer from a kw was refused): an integer in the topic's unit (negative: from the last record), or a string read by [`tranger2_time_of_text()`](<#tranger2_time_of_text>) -- the text of a JSON integer is that number, `""` no bound, a text written as another number (`"007"`, `"+5"`, `"1,5"`) refused, any other a date. A text that is json is a number before it gets there (the parser reads a `DTP_JSON`: `from_t=" 5"` is 5). `open-list list_id=l1 topic_name=pp return_data=1 from_t=2026-01-01T00:00:00` (a date) and `... from_t=1767225600` (a number) are both taken. Any other type answers `-1` *"\<role^name>: from_t must be an integer or a date string"*. A string that is no date, `from_t=garbage`, or a number refused, `from_t=007`, is refused by the tranger with the WARNING *"match_cond refused: a time bound is no date"*, and the list is not opened (up to 7.29.3 it was no bound. A text with a `T` that was no date was NOW, and a date with no `T`, `2026-01-01 00:00:00`, was the number 2026). The iterators of a one-shot list are opened under a creator of their own (`<service>^oneshot`): a `list_id` that is the name of the service no longer collides with an iterator open on that key (*"Iterator already exists"*, and the key was left out of the answer). |
| `get-list-data` | Retrieve an open list's data. |
| `list-keys` | List a topic's keys with their record counts **and their time span on both axes**: `[{key, records, fr_t, to_t, fr_tm, to_tm}]`, plus `purged` (the rows `delete-key-files` took, and the key's `g_rowid`s start after them) for a key that has it. Lets a client bound a time picker to what the key really holds without reading a record. Filters, sorts and pages **in the server**: `rkey` (PCRE2 regex), `order=key\|records` + `desc`, and `from`/`limit` (with `limit>0` the answer is a page `{total_rows, pages, data}`, and `limit=0` keeps the plain full list). **`key` asks for exact keys, with no regex**: one key, or a list of keys (at most 10000). The answer lists the keys of that list that the topic has, in the order asked, each key once, in the same shape and with the same paging: `list-keys topic_name=tracks key=dev1` and `list-keys topic_name=tracks key='["dev1","dev7","gone"]'` (the second answers `dev1` and `dev7` when `gone` is not a key). An empty text is no `key`. The text of `key` is read as json, on a command line and in a kw: a key that reads as an integer or as `true`/`false` is that text (`key=861234567890123` asks the key `861234567890123`). A key that reads as a number with decimals is written in quotes: `key='"1.5"'`, or `key='["1.5"]'`. `key=null` is refused. `key` and `rkey` together are refused, and so are more than 10000 keys, an item that is a null, a real, a dict or a list, and a key with a NUL. One key given as text (on the command line, or as a string in the kw) is read as JSON first: `-0` asks the key `0`, blanks around it are dropped, and the key `null` is asked as `key='["null"]'`. A GUI that restores what it showed asks with `key`. `rkey` is for an operator's patterns (`tr2keys`, `tr2list --rkey`). |
| `open-iterator` / `close-iterator` | Open/close a stateful per-key iterator (row index only, no upfront load) for cursor pagination. The handles a remote session opens are stamped with it and reaped when the session closes, whether or not it subscribed to anything (the service watches the session's `EV_ON_CLOSE`, once per session). The handles of a command relayed by the agent (`command-yuno`) are not reaped: they stay until closed (see *A handle is its opener's* below). Takes the match conditions below. A filtered iterator indexes the matching rows at open, so `total_rows` and the pages count only those. Give `key` for one key, or `rkey` (PCRE2 regex) for several keys: see *Several keys in one iterator* below. |
| `get-page` | Get a page `{total_rows, pages, data}` from an open iterator (`limit`, optional `backward`). `from_rowid` is 1-based and, on a **filtered** iterator, is a position among the MATCHING rows (a global rowid only when the iterator does not filter). **`backward` counts from the END and returns the newest rows first**, for every kind of iterator (one key filtered or not, several keys): `get-page iterator_id=it1 from_rowid=1 limit=100 backward=1` is the newest 100. A `get-page` that does not say takes the direction the iterator was OPENED with (`open-iterator … backward=1`). Before 7.25.0 an unfiltered one-key iterator kept the window counted from the start and only reversed it, and `open-iterator backward=1` did nothing. An iterator whose key was deleted since it opened (by `delete-key`, or by a treedb sharing the tranger) is closed at its next `get-page`, which answers `-1` with *"iterator 'it1' closed, its key 'D' was deleted: open it again"*. Asked again, it is *"Iterator not found"*. A multi-key iterator closes when ANY of its keys goes. |
| `open-rt` / `close-rt` | Open/close a realtime feed on a topic key (no history load). New appends are published as `EV_TRANGER_RECORD_ADDED` to subscribers. An `rt_id` longer than `NAME_MAX` (255 bytes) is refused with `-1` (a replica names a directory after it), and so is any feed the tranger cannot open: `open-rt` answers `-1` and names the feed, it never answers "opened" for a feed that does not deliver. |
| `add-record` | Append a record to a topic: `tranger2_append_record()`. **Master-only** (a replica answers `-1` *"... is READ-ONLY, this yuno is not its master"* before the library is called). Permission `write`. `record` is a dict with the topic's `pkey` (and its `tkey`, when the topic has one), or its json text. `__t__` is the time of the record in the topic's unit (`0`: now), `user_flag` its user flag (`0`). Both are `DTP_INTEGER`: the text of `__t__=1758772800` is read as a number by the command parser (since 7.27.0), and a value of another shape (`{"__t__": {}}`) is refused before the handler, `-1` *"\<gobj>: command 'add-record', parameter '__t__' must be an integer, not an object"* (see [`command_parser()`](#command_parser)). `command-yuno id=<id> service=<tranger> command=add-record topic_name=pp record='{"id":"1","tm":1700000000}'` answers `0: <role^name>: record added to topic 'pp', rowid 4`, with `data: {"topic_name": "pp", "rowid": 4, "t": 1758772800, "tm": 1700000000}` (`rowid` is the rowid of the key, the one `get-page` counts). A topic that is not there answers `-1` *"\<role^name>: Topic not found: '\<topic>'"*, and an append that fails `-1` *"\<role^name>: cannot add the record to topic 'pp' (see the log)"*. A record that is not a dict, nor the json text of one, `add-record topic_name=pp record='[1]'`, answers `-1` *"\<role^name>: What record? It must be a dict with the pkey of topic 'pp'"*, and is logged too: the WARNING *"record of a wrong shape, refused"* with `why` *"the record is not a json object"*. Up to 7.25.4 it was a stub that always answered `-1` *"Pending to review"* and logged an ERROR with a stack trace. The record is checked before the append: its pkey is what the key type of the topic takes, and `__t__` and the time of its tkey fit the 44 bits of an md2 row ([`TRANGER2_MAX_TIME`](#timeranger2-max-time)). The time of the tkey is the one the append keeps, asked with [`tranger2_record_tkey_time()`](<#tranger2_record_tkey_time>): an integer as it is, a string read by [`tranger2_time_of_text()`](<#tranger2_time_of_text>) (the text of a JSON integer as that integer, and a date times 1000 on an `sf_tm_ms` topic), so the date `"@99999999999999 +0000"` in the tkey is refused like the integer `17592186044416` there: `add-record topic_name=pp record='{"id":"1","tm":"@99999999999999 +0000"}'` answers `-1` *"\<role^name>: record refused by topic 'pp': a time in its tkey that a record cannot keep (negative, or past 44 bits)"*. A text in the tkey that is no date, `add-record topic_name=pp record='{"id":"1","tm":"garbage"}'`, answers `-1` *"\<role^name>: record refused by topic 'pp': a text in its tkey that is no date"* (up to 7.29.3 it was appended with the time NOW). The same past the 44 bits in `__t__`, `add-record topic_name=pp __t__=17592186044416 record='{"id":"1","tm":1700000000}'`, answers `-1` *"\<role^name>: record refused by topic 'pp': a __t__ larger than the time a record keeps (44 bits)"*. A pkey that is not one directory component, `add-record topic_name=pp record='{"id":"../x","tm":1700000000}'`, answers `-1` *"\<role^name>: record refused by topic 'pp': a pkey with a '/' or a leading '.'"*. A record whose `__t__` falls in a purged period of its key ([`tranger2_record_in_purged_period()`](#tranger2_record_in_purged_period): its old files were deleted by `delete-key-files`), `add-record topic_name=raw_events __t__=1790035200 record='{"id":"dev1","tm":1790035200}'`, answers `-1` *"\<role^name>: record refused by topic 'raw_events': a __t__ in a purged period of its key: its old files were deleted"*, with the WARNING *"record of a purged period of its key, refused"* (an ERROR from C code). Up to 7.27.6 the tranger refused it with an ERROR and the peer read *"see the log"*. A key flagged `unlisted` (its `.purged` was not readable when the topic opened) is asked from the base on disk, as the append reads it. Every other refusal of the record, the *"What record?"* one included, logs the WARNING *"record of a wrong shape, refused"* with its `why` (an ERROR from C code). From a peer a topic of a treedb or a msg2db open on the tranger is refused: write it through the treedb (`create-node`, `update-node`). See [*What a command is handed*](#c-tranger-peer-data). |
| `print-tranger` | Dump tranger state as bounded JSON ([`tranger2_view_json()`](#tranger2_view_json), with the hidden columns of the nodes of its treedbs as `null`: [`treedb_view_tranger_json()`](#treedb_view_tranger_json), shared with `C_NODE`). Not `expanded` (the default) it answers the keys of the value, and each dict or list under them collapsed: `print-tranger path=topics` answers `{"tracks": {"__collapsed__": {"path": "tracks", "size": 14}}}`, and a list as `[{"__collapsed__": {...}}]` (up to 7.31.29 the whole value came, and with no `path` the whole tranger). `expanded=1` collapses the containers bigger than `lists_limit` and `dicts_limit` (100 by default, and `0` and `0` is all of it): `print-tranger path=topics expanded=1 lists_limit=100 dicts_limit=100`. A dict or a list that is already above it on the walk answers collapsed (a dict that holds itself: a cycle of two hooks of a treedb), and so does one 64 levels down (up to 7.31.29 the walk did not end, and the yuno died). A list in a list is collapsed with `lists_limit` too (up to 7.31.29 it came whole). Only the part shown is copied: the path is walked on the tranger itself. `path` (a string, declared since 7.27.0: a number was an ERROR) drills into one subtree, segments joined by `` ` ``, a list indexed by number. A value that is not a dict or a list at the end of the path is answered as it is: `print-tranger path=directory` answers `data: "/yuneta/store/..."` (up to 7.26.9 an ERROR of `kw_collapse()`). A path that names nothing answers `-1` *"\<role^name>: path not found: '\<path>'"*, and logs nothing: a key that is not there, a segment under a value that is not a dict or a list (`` path=directory`x ``), whatever its length or its number of segments ([`kw_find_path()`](<#kw_find_path>) walks it in a loop. Up to 7.26.9 a segment longer than 255 bytes or more than 64 segments were refused with a WARNING *"print-tranger path refused"*). Permission `read`. An address of the process (the callback, the gobj and the matcher of a live list, a watcher) shows as `"<pointer>"`, at the end of a path too (`print-tranger path=yev_loop` answers `"<pointer>"`). Up to 7.31.29 any caller with `read` got the addresses. |
| `cipher-info` | Encryption at rest of the store: `data` is `{"keys", "encrypt", "required", "current", "versions"}`, never a key. `versions_lacking` is there when the store was written with versions that its keys have not: the records of those versions are not read. See [`keys_file`](#c-tranger-keys-file). Permission `read`. Example: `command-yuno id=<id> service=<tranger> command=cipher-info` |
| `reload-keys` | Read the file of keys again ([`keys_file`](#c-tranger-keys-file)), after a rotation of its key. `data` is what `cipher-info` answers. A file that does not load answers `-1` and changes nothing. A file that lacks a version the store was written with (an old copy) is taken, and the answer says the versions. Permission `write`. Example: `command-yuno id=<id> service=<tranger> command=reload-keys` |
| `check-json` | Check the refcounts of the tranger's json, and ANSWER what it finds ([`json_refcounts_report()`](<#json_refcounts_report>)): `data` holds the counts -- `jsons` walked, `corrupted`, `over_max`, `truncated` -- and the first 20 with their path, and the answer is `0` *"\<role^name>: check refcounts of tranger: 0 corrupted"*, or `-1` for a FAULT: a corrupted json, or a walk that stopped short with no memory left (`truncated`, and the comment says so). The jsons held more than `max_refcount` times are the answer to what was asked, a `0` (up to 7.26.9 they answered `-1`, so a sound treedb asked with `max_refcount=1` read as an error). By default (`max_refcount=0`) it looks only for CORRUPTED jsons (a refcount of 0), which are also logged, an ERROR (our own invariant is broken). `max_refcount=N` also reports the jsons held more than N times, in the answer only. Permission `read`, as `print-tranger`. A tranger with treedbs holds each node in more than one place (its indexes, its parents' hooks), so ask with the count it is expected to have: `command-yuno id=<id> service=<tranger> command=check-json max_refcount=2`. Up to 7.26.9 it asked no permission, its default was `1`, and every json held more often was an ERROR in the log, with a trace -- every node of a treedb, for any peer. |
| `desc` | Describe topic schema. A topic that is not there answers `-1` *"\<role^name>: Topic not found: '\<topic>'"*. |

**The names of the handles are of the service, not of the session.** Two sessions that open an iterator
with the same `iterator_id` (or a list, or a feed) ask for the same handle, and the second one gets
`-1` *"Iterator is already open"*. With no `iterator_id` the name is the `key`. So give a name of your own,
with something of your session in it:

```bash
command-yuno id=1911 service=tranger command=open-iterator iterator_id=ana-7f3c topic_name=pp key=1
```

**Who gets the realtime feed.** `EV_TRANGER_RECORD_ADDED` is published to
every subscriber: a remote one keeps to its own feed with a `__filter__` on its
`rt_id`. The appends a LIVE list pushes (`open-list` without `return_data`)
carry the `list_id` as their `rt_id`, the same way: `__filter__: {rt_id:
"pepe"}` takes the pushes of list `pepe`. Up to 7.25.4 they carried no
`rt_id`: a filtered subscriber never got them, and an unfiltered one got every
append once per live list of the topic. Since 7.25.5 the event is `EVF_AUTHZ_SUBSCRIBE`, and `read` carries the
`__subscribe_event__` alias. So when the yuno sets `enable_subscription_authz`,
a remote subscription to the feed needs `read` on the tranger's service, the
permission that `open-rt` asks. Up to 7.25.4 a user without `read` was not able to
open a feed, but was able to subscribe to the event with no filter and get every
record of the feeds that other users opened. See
[`YUNO_AUTH.md`](../../../../yunos/c/yuno_agent/YUNO_AUTH.md) §4.6.

```bash
# the feed, and the subscription of the same session to its own records
command-yuno id=1911 service=tranger command=open-rt rt_id=rt1 topic_name=pp key=1
```

```js
gobj_subscribe_event(gobj_remote_tranger, "EV_TRANGER_RECORD_ADDED", {
    __filter__: {rt_id: "rt1"}
}, gobj);
```

(c-tranger-peer-feed-ids)=
**The id a peer gives a feed is not the name of its directory.** A replica
(`master` false) follows the appends through the disk: each feed is a
directory of the store, `<topic>/disks/<id>/`, beside the feeds of every
other process that follows the store -- the ones of a treedb among them,
whose ids are made of its names (`treedb-<role>^<name>-<gclass>-<gobj>-...`).
The `rt_id` of `open-rt` and the `list_id` of a live `open-list` that a PEER
gives (a kw with `__username__`) go behind a prefix that the peer does not
choose, `tranger-<role>^<name>-<service>-` (`tranger-<role>-<service>-` for
a yuno with no name), so they name no feed but the ones of this service's
peers:

```bash
# yuno gate^edge, service 'tranger', a replica
command-yuno id=<id> service=tranger command=open-rt rt_id=rt1 topic_name=pp key=1
# -> 0 <role^name>: Realtime feed opened: 'rt1'
#    its directory: <store>/pp/disks/tranger-gate^edge-tranger-rt1/
```

The peer sees only its own id: in the answers, in `close-rt`, `close-list`
and `get-list-data`, and in the `rt_id` of `EV_TRANGER_RECORD_ADDED`
(`__filter__: {rt_id: "rt1"}` goes on working). `print-tranger` shows the
feed under the whole name. The whole name is one directory entry: an id
that does not fit behind the prefix is refused, `-1` *"rt_id too long: with
the prefix of this service it is longer than 255 bytes"* (`list_id too long:
...` for a list), with a WARNING, *"feed id of a peer too long behind the
prefix of the service, refused"*. The rule is the same on a master, whose
feeds have no directory. The id that C code of the yuno gives is used as it
is.

Up to 7.33.0 the peer's id WAS the name of the directory. A peer with `read`
on a replica that opened a feed with the id of the feed of ANOTHER process
took its directory, and that process heard nothing more, with no log
(timeranger2 refuses that for every caller now, see *One id, one feed* in
[its rule of names](#timeranger2-topic-name-rule)). And with the id of a feed that was not open
yet (a yuno that was restarting), the peer's feed held the name and its owner
was not able to open it.

(c-tranger-handle-owner)=
**A handle is its opener's: the channel it was opened by, and the user.** The
feeds, iterators and live lists that a remote session opens are that
session's. `close-rt`, `close-iterator`, `close-list`, `get-page` and
`get-list-data` from ANOTHER session answer `-403` *"\<role^name>: iterator
'it1' is not yours: another session opened it"*, and log a warning, *"Handle of
another session, refused"* (with the `src` and the `user`). The handle is left
as it was. A gobj of the yuno itself (a local caller) is not refused. In
7.25.4 any session was able to close or read any handle by its id, and
`print-tranger` shows the ids to every `read` user.

What "session" means depends on how the command arrives:

| The command comes | It comes by | The owner is |
|---|---|---|
| from a client connected to the yuno itself (a GUI, `ycommand` on the yuno's own port) | its own `C_IEVENT_SRV`, one per connection | that connection (and its user) |
| relayed by the agent (`command-yuno`) | the yuno's ONE link to the agent, a `C_IEVENT_CLI`, whoever the operator is | the user the agent stamped in the command (`__username__`) |

So through the agent another USER is refused, and a relayed command of no user
is refused a handle that a user opened. Two sessions of the SAME user through
the agent are one owner, and each can close what the other opened, because the
channel cannot tell them apart. The handles of a relayed command are not
reaped when the operator's session closes (only a direct session is watched,
see `open-iterator`): close them.

```bash
# user alice, through the agent
ycommand -c 'command-yuno id=1911 service=tranger command=open-iterator iterator_id=it1 topic_name=pp key=1'
# user bob, through the agent, the same id
ycommand -c 'command-yuno id=1911 service=tranger command=close-iterator iterator_id=it1'
# -> -403: <role^name>: iterator 'it1' is not yours: another session opened it
```

The same holds, per connection, for two clients connected to the yuno
directly: a GUI that opened `it1` keeps it from another GUI, even one of the
same user.

**`open-iterator` match conditions** (all optional, and `0` or empty means unset):
`from_t`/`to_t`, `from_tm`/`to_tm`, `from_rowid`/`to_rowid`, `backward`, and the
user_flag conditions (`user_flag`, `not_user_flag`, `user_flag_mask_set`,
`user_flag_mask_notset`). They are ANDed, and every one is honored **per
record**.

**Several keys in one iterator.** Give `rkey` instead of `key`. The iterator
lays the matching keys end to end, sorted by key, in the same order `tr2list`
prints a topic. `get-page` positions are positions in that concatenation. Each
record gives its key in `__md_tranger__.key`, because one page can hold more
than one key. The order is **not** a time order: a rowid counts inside one key
only. To see the records by time, sort the page on the client. The match
conditions apply to each key separately. `key` and `rkey` together is an
error.

```
command-yuno id=<id> service=<tranger> command=open-iterator iterator_id=all1 topic_name=binaries rkey=.*
command-yuno id=<id> service=<tranger> command=get-page iterator_id=all1 from_rowid=1 limit=100
command-yuno id=<id> service=<tranger> command=close-iterator iterator_id=all1
```

The answer of `open-iterator` also gives `keys`, the number of keys it found.

**A key deleted under it is a deleted key, born again or not.** A multi-key
iterator holds no tranger2 iterator between pages, so it keeps one realtime
feed over the topic (`only_md`, fed to nobody) for its `key_deleted` callback:
the next `get-page` after a `delete-key` of one of its keys answers -1 *"was
deleted"* and closes the iterator, like a one-key iterator does, even when the
key was created again in between. Open it again to page the reborn key.
**Only in the process that deleted the key** (the master): the callback fires
in the delete itself, so a REPLICA's feed never hears it. There the next
`get-page` reads files that are gone: it fails on the read, logs *"Key gone
from disk while its iterator was open: deleted (by the master?)"*, and the
iterator stays open. Close it and open it again.

**An id is free again the moment its handle is gone.** A handle goes with its
topic (a close and reopen, `delete-topic` + `create-topic`, a stop/start of the
service): the entry is dropped at the stop, after the `delete-topic`, when a
`get-page` answers *"closed with its topic"*, or when `open-iterator` /
`open-rt` / `open-list` meet the id again — so the same id opens a new handle,
with data, instead of *"already open"* and no data.

**The keys watch is not a client's feed.** It is named
`<iterator_id>^__keys__` and opened under a creator of its own, so a client's
`open-rt rt_id=all1^__keys__` is another feed: until after 7.25.3 the two
collided, `open-iterator` answered `-1`, and a `get-page` of a dead iterator
closed the client's feed. It records only the deletes of the keys its iterator
pages.

**What it costs.** The open counts the rows of each key once (for a filtered
iterator that is building and dropping each key's index) and keeps only a
number per key. A `get-page` opens the keys its page touches, reads, and closes
them. Until after 7.24.1 it kept one tranger2 iterator per key for its whole
life: 1000 keys with 60 daily files was +147 MB for one card. A key the
iterator does not filter is counted LIVE at every `get-page`, like a one-key
iterator: a backward page (newest first) shows the rows appended since the open.
A filtered key keeps the count of the rows its filter matched at open (after
7.25.3. Before, every key kept the count of the open, so the whole-topic card
never showed a new row): a row appended to it after the open is never paged,
although each page indexes the key again. To count it, each page must index
every filtered key. A key CREATED after the open is not in the
iterator: open it again to see it.

**Positions move under appends.** Because an unfiltered key is counted live, a
row appended to a key moves the positions after it by one. Paging forward after
an append to an EARLIER key (or backward after an append to a LATER key), the
next page repeats the last row of the page before. An append never makes a page
skip a row. Every record carries its key and rowid, so a client that must not
show a row twice drops a repeated `(key, rowid)`. For example, with key `I`
holding 3 rows and key `J` 2:

```
command-yuno id=<id> service=<tranger> command=open-iterator iterator_id=ij topic_name=t rkey=^[IJ]$
command-yuno id=<id> service=<tranger> command=get-page iterator_id=ij from_rowid=1 limit=4
#   I#1 I#2 I#3 J#1
#   (a row is appended to I)
command-yuno id=<id> service=<tranger> command=get-page iterator_id=ij from_rowid=5 limit=4
#   J#1 J#2         <- J#1 again
```

Bound the reading of a large topic anyway: a negative `from_rowid` reads the last
N records of EACH key, and is what gui_treedb's whole-topic card starts with:

```
command-yuno id=<id> service=<tranger> command=open-iterator iterator_id=all1 topic_name=binaries rkey=.* from_rowid=-100
```

A tranger record carries **two independent timestamps**, and a browser of raw
records needs both:

| Axis | Meaning |
|------|---------|
| `t`  | **Persistence** time — when the record was appended to the topic. |
| `tm` | **Message** time — when the event it carries happened (the record's `tkey` field, set by the producer). |

They diverge whenever data is backfilled or a device uploads a buffered batch
late. Both are expressed in the **topic's** unit — seconds, unless its
`system_flag` sets `sf_t_ms` / `sf_tm_ms` (ask `topics expanded=1`).

(c-tranger-hidden-cols)=
### A column flagged `hidden` is never answered

The tranger of a treedb is a service of the yuno too: `tranger_authz` for the
store of [`C_AUTHZ`](#gclass-c-authz), `tranger_<treedb>` for each treedb of
[`C_TREEDB`](#gclass-c-treedb). Its topics are the nodes of the treedb as they
are stored, with the columns the schema flags `hidden` (the `credentials` of a
user), which [`C_NODE`](#gclass-c-node) answers `null` to who has only `read`.
`C_TRANGER` answers them `null` to everybody:

| Command | Answer |
|---|---|
| `open-list` with `return_data`, `get-list-data` | each record with its hidden columns as `null`. `fields` picks from that record: the `null`, and nothing for a path into the column |
| `get-page` | the same, in each record of the page |
| `open-rt`, and a live `open-list` | the `record` of each `EV_TRANGER_RECORD_ADDED` with its hidden columns as `null` |
| `print-tranger` | the hidden columns as `null` in every node of a treedb it shows ([`treedb_view_tranger_json()`](#treedb_view_tranger_json), as `C_NODE`'s). A path that ends in one answers `null`. A path below one, *"path not found"* |

```bash
command-yuno id=<yuno> service=tranger_authz command=open-list list_id=x topic_name=users return_data=1
# -> [{"id": "alice", ..., "credentials": null, "__md_tranger__": {...}}]
command-yuno id=<yuno> service=tranger_authz command=open-list list_id=x topic_name=users return_data=1 fields=id,credentials
# -> [{"id": "alice", "credentials": null}]
command-yuno id=<yuno> service=tranger_authz command=print-tranger path=treedbs`treedb_authzs`users`id`alice`credentials
# -> null
```

The columns are those of the TOPIC (its `cols`, what `desc` answers), so a
topic with a `hidden` column is masked with or without a treedb open on the
tranger, and a topic with no columns is answered as it is. The mask is a copy
([`treedb_mask_hidden_cols()`](#treedb_mask_hidden_cols)): the record on disk
and the node of the treedb keep the value. `print-tranger` shows the tranger
json, not records of a topic, and there it knows a node of a treedb by its
`__md_treedb__`: a message of a msg2db
(`` print-tranger path=msg2dbs`<db>`<topic> ``), or a record other code keeps
in the tranger json, is shown as stored. It is for every caller, with any
permission, and for C code that uses the commands or subscribes to the feed.
The value is read through the treedb (`node` with
`options={"show_hidden":true}`, which asks `update`) or, in C, with the
tranger. Up to 7.33.0 `C_TRANGER` knew no column, and `read` on this service
(or on service `*`) read what `read` on the treedb does not answer. Test:
`tests/c/c_tranger_hidden`.

(c-tranger-peer-data)=
### What a command is handed is the caller's data

**Every answer starts with the yuno that answers** (`<role^name>: `), a
`-403` too: `-403` *"\<role^name>: No permission to 'read' in service
'tranger'"* (new after 7.26.9: before, *"What topic_name?"*, *"What list_id?"* and the
`-403`s named nobody).

**The data a command is handed is checked BEFORE the tranger**, which logs an
ERROR with a stack for it (a CRITICAL for a topic name longer than `NAME_MAX`:
its `mkdir` failed, and the default `on_critical_error` EXITS the yuno). A
refusal answers `-1` with the cause, and its log depends on who sent the
command, as in [`command_parser()`](#command_parser):

| The kw | Who | The refusal is logged as |
|---|---|---|
| carries a `__username__` (`C_IEVENT_SRV` puts it there, and the agent stamps the operator in a `command-yuno`) | a peer: the mistake is the peer's | a WARNING, `msgset: MSGSET_PARAMETER`, no stack |
| carries none | C code of the yuno: a broken contract | an ERROR with a stack |

The authz refusal *"Handle of another session, refused"* stays a WARNING for
both. A name an answer repeats is capped at 64 bytes, never in the middle of
a character.

| The command is handed | Commands | Logged | Answer |
|---|---|---|---|
| a topic that is not there (not open, and no directory with a `topic_desc.json`), or a name that breaks the topic rule ([`tranger2_name_is_identifier()`](<#tranger2_name_is_identifier>)) or is longer than `NAME_MAX` | `desc`, `open-topic`, `delete-topic`, `delete-key`, `delete-key-files`, `archive-key-files`, `compress-key-files`, `expand-key-files`, `open-list`, `list-keys`, `open-iterator`, `open-rt`, `add-record` | *"topic not found, refused"* | `Topic not found: '<topic>'` |
| a `key` that is not ONE directory component: a `/`, a leading `.`, or longer than `NAME_MAX` (`../../<topic>/keys/<k>` read another topic's records under the permission asked for this one) | `open-list`, `open-iterator`, `open-rt`, `delete-key-files`, `archive-key-files`, `compress-key-files`, `expand-key-files` | *"key that is not one directory component, refused"* | `key '<key>' is not one directory component` |
| a time bound that is neither an integer nor a string | `open-list` | *"time bound of a wrong type, refused"* | `from_t must be an integer or a date string` |
| a `before` that is not a time in the past: none, in the future, or a text that [`tranger2_time_of_json_text()`](<#tranger2_time_of_json_text>) refuses (no date, a number written as no JSON integer, or a text with a NUL inside: `"007"` was the 7th of this month up to 7.29.3, `before=1,5`, which the parser leaves as text, was May 1 up to 7.29.3, and `"<a date>\u0000garbage"` that date) | `delete-key-files`, `archive-key-files`, `compress-key-files`, `expand-key-files` | *"before that is no time in the past, refused"* | `What before? A time in the past: an integer in the unit of t of topic '<topic>', or a date` |
| a topic whose `filename_mask` gives ids that do not sort as time ([`tranger2_mask_sorts_as_time()`](#tranger2_mask_sorts_as_time): `queue`, `%d-%m-%Y`, `%Y-%b`) | `delete-key-files`, `archive-key-files`, `compress-key-files`, `expand-key-files` | *"topic whose files do not sort as time, refused"* | `the files of topic '<topic>' do not sort as time (filename_mask '<mask>'): its old files cannot be told apart` |
| a topic of a treedb or a msg2db open on the tranger, from ANY caller | `delete-key-files`, `archive-key-files` | *"purge of a topic of a treedb or a msg2db, refused"* | `'<topic>' is a topic of a treedb: it is written through it, not by delete-key-files` |
| an `rkey` that PCRE2 does not compile | `list-keys`, `open-iterator`, and a one-shot `open-list` (`return_data=1`, no `key`) | *"Bad rkey regex"* | `Bad rkey regex '<rkey>' at <offset>: <error>` |
| an `rkey` longer than 4096 bytes, or whose compiled form passes 1 KB when a peer sends it, 64 KB when C code of the yuno does (an alternation of 10 uuids compiles to 916 bytes). A peer is a command that came with a peer's kw (`C_IEVENT_SRV` stamps `__username__` in it), the same test as for the WARNING. A live `open-list` of a peer gets the 1 KB too: C_TRANGER puts `rkey_compiled_max` in its `match_cond` | the same, and a live `open-list` | *"Bad rkey regex"* | `Bad rkey regex '<rkey>' at 0: compiled pattern would be longer than the limit set by the application` |
| an `rkey` with a form that the judgement position by position answers otherwise than one search: `(*COMMIT)`, `(*SKIP)`, `\G` or `(*NOTEMPTY_ATSTART)`, wherever it is written (in a class or escaped once too), a newline other than LF (`(*CRLF)`, `(*ANY)`), and Unicode properties (`(*UCP)`: a key is bytes). `(*PRUNE)` and `(*THEN)` give the verdict of one search, and are accepted | the same, and a live `open-list` | *"Bad rkey regex"* | `Bad rkey regex '<rkey>': (*COMMIT) is refused in an rkey` |
| an `rkey` too costly to match. A key is judged first with 8 frames for each start position, with no clock. When that is not enough, it is judged position by position, with 1000 frames, a depth of 1000 and 1 MB of heap for each. The clock is read before each position, and the positions have 2 ms (RKEY_KEY_BUDGET_US). A pattern that can start only at the start of the key or after a `\n` (`^` in multiline mode, a leading `.*`) is tried only there, as one search tries it. The keys of the topic have 2 s in all, read before each key. Anything else the pattern causes refuses too, as too costly, a WARNING: a recursion loop that pcre2 refuses (`(*NO_JIT)((?2)+)((?1))`), a `\K` that a lookaround sets past the end (`(?(DEFINE)(?<s>b\K))a(?=(?&s))`). Only no memory and an internal error of pcre2 are ERRORs. Up to 7.31.29 a key took up to ten million frames at each position, and the answer left it out as if it did not match. **The cost of one key has no bound of its own but the compiled code.** For a peer's `rkey` (1 KB of code), the worst measured is 2.6 ms for the first append of a new key of 255 bytes with its live list open (`(?:[\s\S]?){9}(?:~?~?~?~?~?~?~?~?){32}(?!)\|$`, the key out of its time). The first key that a NEW list judges costs more: 5.7 ms on average and 9.0 ms the longest, with back-references (`(*NO_JIT)()(?:[\s\S]?){10}(?:[\s\S]?\|[\s\S]?)(?:\1\1\1\1\1\1\1\1){30}(?!)\|$`), because the matcher of the list grows the memory of its backtracking then (up to 1 MB). A list judges its first key at its load, or at the first append of a key when its topic had no key. For C code (64 KB) it is 146 ms: a first search with 7 frames at each of its 256 positions, which reads no clock (`(*NO_JIT)(?:h?\|i?\|j?\|k?\|l?\|m?\|n?)(?:~?~?~?~?~?~?~?~?){2048}(?!)` over keys with none of those letters), and 129 ms for one position (`(*NO_JIT)()(?:[\s\S]?){10}(?:[\s\S]?\|[\s\S]?)(?:\1\1\1\1\1\1\1\1){2048}(?!)\|$`). These are measured figures, not a bound | `list-keys`, `open-iterator`, and a one-shot `open-list` | *"rkey regex too costly, refused"* | `rkey regex too costly: it reached <the limit>` |
| an `rkey` too costly for one key, in a LIVE `open-list`: timeranger2 judges each key in the same way, at the load and at the first append of a key. The verdict of each key is kept in the list (16384 keys, and past that the keys that took the position-by-position road), so a key is judged once | `open-list` | *"rkey regex too costly for a key, the key is not given to the list"*, once for each list, with its topic, id, creator and `rkey` | none: the list opens without those keys, and its answer says `List opened: '<list_id>', <N> keys not judged: its rkey could not judge them (too costly)` (up to 7.31.29 nothing was said). `get-list-data` says `<N> keys not in the list: its rkey could not judge them (too costly)` |
| the load of a LIVE `open-list` that passes 2 s judging the keys of the topic. Every key is judged first, and the clock is read before each key and before each position of a key judged position by position. Then the history of the keys chosen is read, and its time does not count: a cheap `rkey` over a big topic loads. So the refusal comes before a record is read: at 2 s and the longest key, worst measured 2.001 s for a peer's list and 2.12 s for one of C code | `open-list` | *"rkey regex too costly, refused"* (timeranger2), with the keys judged and the keys of the topic | `cannot open list '<list_id>' on topic '<topic>': rkey regex too costly: it reached the time of the load (RKEY_LOAD_BUDGET_MS)` |
| an `rkey` that PCRE2 does not compile, in a LIVE `open-list` (no `return_data`): timeranger2 compiles it when it opens the list | `open-list` | *"Bad rkey regex"*, by timeranger2: a WARNING for every caller, C code too | `cannot open list '<list_id>' on topic '<topic>': Bad rkey regex '<rkey>' at <offset>: <error>` |
| an `rt_id` longer than `NAME_MAX` | `open-rt` | *"rt_id too long"* | `rt_id longer than 255 bytes` |
| FROM A PEER ONLY: an `rt_id`, or the `list_id` of a live list, that does not fit in a directory entry behind the prefix of the service ([above](#c-tranger-peer-feed-ids)) | `open-rt`, `open-list` | *"feed id of a peer too long behind the prefix of the service, refused"* | `rt_id too long: with the prefix of this service it is longer than 255 bytes` |
| a system topic | `delete-topic` | *"system topic, delete refused"* | `'<topic>' is a system topic, it cannot be deleted` |
| a topic of a wrong shape (below) | `create-topic` | *"topic of a wrong shape, create refused"*, with `why` | `cannot create topic '<topic>': <why>` |
| a record that is not a json object (or its json text) | `add-record` | *"record of a wrong shape, refused"* | `What record? It must be a dict with the pkey of topic '<topic>'` |
| a record of a wrong shape (below) | `add-record` | *"record of a wrong shape, refused"*, with `why` | `record refused by topic '<topic>': <why>` |
| a record whose `__t__` falls in a purged period of its key ([`tranger2_record_in_purged_period()`](#tranger2_record_in_purged_period): its old files were deleted by `delete-key-files`) | `add-record` | *"record of a purged period of its key, refused"*, with `why` | `record refused by topic '<topic>': a __t__ in a purged period of its key: its old files were deleted` |
| FROM A PEER ONLY: a write into a topic of a treedb or a msg2db open on the tranger, or closed while the tranger goes on (7.45.0+) | `add-record`, `delete-key`, `delete-topic` | *"write of a topic of a treedb or a msg2db, refused"* | `'<topic>' is a topic of a treedb or a msg2db: it is written through it, not by <command>` |

A peer writes a treedb's topics through the treedb, never through its
tranger: `C_NODE` validates the record, keeps the immutable seeds and asks its
own permissions. A raw record appended to `users` WAS that node at the next
load (the newest record of a key wins), a `delete-key` took a node behind the
treedb's back, and a `delete-topic` took a topic of a running treedb. A C
caller is its own owner, and its writes are taken. The gui_treedb tranger
view's *delete key* button is refused on a treedb's own topics for this
reason.

```bash
command-yuno id=<id> service=tranger_treedb_x command=add-record topic_name=users record='{"id":"raw"}'
# -> -1 <role^name>: 'users' is a topic of a treedb or a msg2db: it is written through it, not by add-record
command-yuno id=<id> service=tranger command=open-iterator iterator_id=it1 topic_name=pp key=../../other/keys/K
# -> -1 <role^name>: key '../../other/keys/K' is not one directory component
```

**A topic of a wrong shape** (`create-topic`). The `why` of the answer:

| Refused | `why` |
|---|---|
| a name that breaks the topic rule, or is longer than `NAME_MAX` | `` the topic name breaks the name rule (empty, '.', '..', '/' or '`') ``, *"a topic name longer than NAME_MAX"* |
| `jn_cols` or `jn_var` that is not a json object (`null` is none) | *"jn_cols is not a json object"*, *"jn_var is not a json object"* |
| a `topic_version` of `jn_var` that is a dict or a list | *"the topic_version of jn_var is not a number"* |
| a `system_flag` name the tranger does not know (up to 7.26.9 an ERROR, and the topic was created without it) | *"an unknown system_flag name"* |
| a FILE of the database with that name (`__timeranger2__.json`): its `mkdir` was a CRITICAL | *"a file of the database has that name, it cannot be a topic"* |
| more than one key type (`sf_string_key\|sf_int_key`): such a topic refused every append | *"more than one key type in system_flag"* |
| a new topic with no `pkey` that is not keyed by rowid | *"no pkey for a topic that is not keyed by rowid"* |
| a directory that is there and is not a topic (no `topic_desc.json`: `saved_schemas/` under `__system__`) | *"a directory of the database that is not a topic"* |
| a new `topic_version` of a system topic (it took the mark that protects it from `delete-topic`) | *"a system topic: its topic_version cannot be changed"* |
| a new `topic_version` of a topic of a treedb or a msg2db open on the tranger: written here, it lost its columns and pkey2s, and nothing wrote them back | *"a topic of a treedb: its schema is the treedb's, changed by save-schema + apply-schema, not by create-topic"* (or *"a topic of a msg2db: ..."*) |
| a new `topic_version` of a topic that is there, without `jn_cols` | *"a new topic_version of a topic that exists needs its jn_cols (an empty dict for a topic with no columns)"* |
| a new `topic_version` of a topic WITH columns, with an empty `jn_cols`: its columns were written empty | *"a new topic_version of a topic that exists needs its jn_cols: without them its columns were written empty"* |
| FROM A PEER ONLY: a `jn_var` that [`tranger2_topic_var_fault()`](<#tranger2_topic_var_fault>) refuses: a field the tranger keeps itself, `system_topic`, a `topic_version` that is not an integer from 0 to 2147483647, a `last_rowid_id` that is not an integer, 0 or more | its cause, for example *"jn_var marks a system topic, which nothing deletes"* |
| FROM A PEER ONLY: a NEW topic named as what a store keeps ([`tranger2_reserved_name_fault()`](<#tranger2_reserved_name_fault>)): a leading `.` or `__`, a `.json` or `.bak` suffix | its cause, for example *"a name starting with '__' is of the system"* |
| FROM A PEER ONLY: a NEW topic in the store of a treedb or a msg2db open on the tranger (beside its topics the store keeps `saved_schemas/`, `.blobs`): the treedb makes its topics (`C_TREEDB` `create-topic`) | *"a new topic in the store of a treedb or a msg2db: its topics are made by it"* |

```bash
command-yuno id=<id> service=tranger command=create-topic topic_name=__x jn_cols='{"id":"","tm":0}'
# -> -1 <role^name>: cannot create topic '__x': a name starting with '__' is of the system
command-yuno id=<id> service=tranger command=create-topic topic_name=pp system_flag='sf_string_key|sf_int_key'
# -> -1 <role^name>: cannot create topic 'pp': more than one key type in system_flag
command-yuno id=<id> service=tranger command=create-topic topic_name=pp jn_var='{"topic_version":3}'
# -> -1 <role^name>: cannot create topic 'pp': a new topic_version of a topic that exists needs its jn_cols (an empty dict for a topic with no columns)
command-yuno id=<id> service=tranger command=create-topic topic_name=events jn_cols='{}' jn_var='{"topic_version":3}'
# -> 0 <role^name>: Topic created: 'events'    (a topic with no columns by design)
```

**A record of a wrong shape** (`add-record`). The `why` of the answer:

| Refused | `why` |
|---|---|
| a NUL in a string of the record, at any depth (an ievent frame is decoded with `JSON_ALLOW_NUL`, and C reads a string up to its NUL: the pkey `"K\u0000evil"` was appended under the key `K` up to 7.26.9). A record given as its json text with a NUL in the text is refused as *"What record?"*, with the `why` *"the json text of the record holds a NUL"* (it was parsed up to the NUL) | *"a string with a NUL in it"*, *"a key with a NUL in it"*, *"a json nested deeper than a parser builds"* ([`json_nul_fault()`](#json_nul_fault)) |
| a topic keyed by string (`sf_string_key`): no pkey, a pkey that is not a string, longer than `NAME_MAX`, or with a `/` or a leading `.` (a key is a directory) | *"no pkey, or a pkey that is not a string"*, *"a pkey longer than NAME_MAX"*, *"a pkey with a '/' or a leading '.'"* |
| a topic keyed by integer (`sf_int_key`): a pkey that is not an integer (up to 7.26.9 appended in silence under the key 0) | *"no pkey, or a pkey that is not an integer"* |
| a negative `__t__` (up to 7.26.9 appended in silence) | *"a negative __t__"* |
| a `__t__` above [`TRANGER2_MAX_TIME`](#timeranger2-max-time): the md2 row keeps 44 bits, and the flags were written over the rest (up to 7.26.9, and a `__t__` too large for a date, `9223372036854775807`, was an ERROR *"gmtime() FAILED"*). Every `__t__` of 44 bits is a date (the last is in the year 559444), so this is the only check of the date | *"a __t__ larger than the time a record keeps (44 bits)"* |
| a `__t__` that falls in a purged period of its key: its file is at or before the `upto` of the key's base (`delete-key-files`). The log says *"record of a purged period of its key, refused"*, not *"record of a wrong shape"* (up to 7.27.6 the tranger refused it with an ERROR, and the peer read *"see the log"*) | *"a __t__ in a purged period of its key: its old files were deleted"* |
| a time in its tkey that the md2 row cannot keep (it is the `__tm__` of the row): an integer that is negative or above `TRANGER2_MAX_TIME`, or a string whose date is past it -- read by `approxidate_careful()`, and times 1000 on an `sf_tm_ms` topic, as the append reads it ([`tranger2_record_tkey_time()`](<#tranger2_record_tkey_time>)). A date has no year limit: `"@99999999999999 +0000"` is any number of seconds (up to 7.26.9 appended with its time cut, without a word) | *"a time in its tkey that a record cannot keep (negative, or past 44 bits)"* |
| a text in its tkey that [`tranger2_time_of_text()`](<#tranger2_time_of_text>) refuses: one that is no date (`"garbage"`), or one written as a number that is not the text of a JSON integer (`" 5"`, `"5 "`, `"10.5"`, `"007"`, `"1,5"`, and `approxidate()` read `"1,5"` as May 1 up to 7.29.3). Up to 7.29.3 `approxidate()` read a text that is no date as NOW and the record was appended with that time. An unreleased development version read `" 5"` as the 5th and `"10.5"` as May 10. The text of a JSON integer is that integer, in the unit of `tm`: `"1761000000000"` is taken on an `sf_tm_ms` topic (an unreleased development version refused it) | *"a text in its tkey that is no date"* |

```bash
command-yuno id=<id> service=tranger command=add-record topic_name=pp record='{"id":"../x","tm":1}'
# -> -1 <role^name>: record refused by topic 'pp': a pkey with a '/' or a leading '.'
command-yuno id=<id> service=tranger command=add-record topic_name=pp record='{"id":"1","tm":1}' __t__=17592186044416
# -> -1 <role^name>: record refused by topic 'pp': a __t__ larger than the time a record keeps (44 bits)
command-yuno id=<id> service=tranger command=add-record topic_name=pp record='{"id":"1","tm":"@99999999999999 +0000"}'
# -> -1 <role^name>: record refused by topic 'pp': a time in its tkey that a record cannot keep (negative, or past 44 bits)
command-yuno id=<id> service=tranger command=add-record topic_name=pp record='{"id":"1","tm":"garbage"}'
# -> -1 <role^name>: record refused by topic 'pp': a text in its tkey that is no date
command-yuno id=<id> service=tranger command=add-record topic_name=pp record='{"id":"1","tm":"10.5"}'
# -> the same refusal: a number that is not the text of a JSON integer is no date either
command-yuno id=<id> service=tranger command=add-record topic_name=pp_ms record='{"id":"1","tm":"1761000000000"}'
# -> 0 <role^name>: record added to topic 'pp_ms', rowid 1 (its tm is 1761000000000)
command-yuno id=<id> service=tranger command=add-record topic_name=pp_ms record='{"id":"1","tm":"@20000000000 +0000"}'
# -> the same refusal: pp_ms is sf_tm_ms, and 2e10 seconds are 2e13 milliseconds, past 44 bits
command-yuno id=<id> service=tranger command=add-record topic_name=pp_ms record='{"id":"1","tm":"@1700000000 +0000"}'
# -> 0 <role^name>: record added to topic 'pp_ms', rowid 1
```

A NUL reaches a record only in the kw of a frame, which is decoded with
`JSON_ALLOW_NUL`, and the json reader of the command line refuses a `\u0000`. The
kw of an `add-record` of a peer, and its answer:

```json
{"topic_name": "pp", "record": {"id": "K\u0000evil", "tm": 1}}
```

```text
-1 <role^name>: record refused by topic 'pp': a string with a NUL in it
```

**A replica answers READ-ONLY to the master-only commands**: `add-record`,
`delete-key`, `delete-key-files`, `archive-key-files`, `compress-key-files`, `expand-key-files`,
`copy-store`, `delete-copy`, `delete-topic`, and the `create-topic` of a NEW topic (no
directory of that name). Each one asks at its own place, and the READ-ONLY
answer logs nothing (*"\<role^name>: tranger 'tranger' is READ-ONLY, this yuno
is not its master: delete-key runs on the master"*):

| Command | What it asks before it asks the master |
|---|---|
| `add-record` | nothing: it asks the master first, before anything is read |
| `delete-key`, `delete-topic` | the topic name (a topic that is not there answers `Topic not found`, with its WARNING, an ERROR from C code), a peer's write into a topic of a treedb or a msg2db (refused, logged), and the open of the topic |
| `create-topic` | the shape of the topic (the table above, logged), then it asks the master only for a topic that is not there |
| `delete-key-files`, `archive-key-files`, `compress-key-files`, `expand-key-files` | as `delete-key`, and the key (one directory component) before the topic is opened. The last two take a topic of a treedb too, because no record changes. `archive-key-files` asks for its `archive_directory` first, right after the permission |
| `copy-store`, `delete-copy` | that the service runs. They ask for the `copy_directory` after the master |

Up to 7.26.9 the tranger refused them with an ERROR (*"Only master can
delete"*, *"Not found and no master"*).

```bash
# on a replica
command-yuno id=<id> service=tranger command=delete-key topic_name=pp key=K force=1
# -> -1 <role^name>: tranger 'tranger' is READ-ONLY, this yuno is not its master: delete-key runs on the master   (no log)
command-yuno id=<id> service=tranger command=delete-key topic_name=nosuch key=K force=1
# -> -1 <role^name>: Topic not found: 'nosuch'   (a WARNING "topic not found, refused")
```

---

(gclass-c-treedb)=
## C_TREEDB

Hierarchical tree database manager — manages **TreeDB** instances on top
of timeranger with JSON schema support.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `path` | `string` | Storage path. |
| `filename_mask` | `string` | Filename pattern. |
| `master` | `bool` | `TRUE` for master, `FALSE` for read-only replica. |
| `exit_on_error` | `integer` | Log options for a critical error of a treedb, handed to its tranger as `on_critical_error`. Default `"2"` = `LOG_OPT_EXIT_ZERO`: a critical error EXITS the yuno. |
| `with_link_events` | `bool` | `SDF_RD`, default `1` since 7.26.0 (`0` up to 7.25.22). Copied to the `C_NODE` of every treedb it opens (and of `__system__`): a link/unlink publishes `EV_TREEDB_NODE_LINKED` / `UNLINKED`. With `0` it publishes the parent's `EV_TREEDB_NODE_UPDATED`, what a v1 SPA reads. A yuno served by a v1 SPA creates it with `"with_link_events", 0` (see [TreeDB crash course](../../../../yunos/c/yuno_agent/YUNO_TREEDB.md) §4.13). |
| `impose_c_schema` | `bool` | `SDF_RD`, default `1`, **not persistent**. Open every treedb with its schema from C, over a newer schema file on disk. `0`: open from the schema FILE, which `apply-schema` replaces. A literal is installed only when its `schema_version` is higher than the file's, and then WHOLE. It replaces the whole file, as in 7.25.4. `__system__` is projected from it whole, and that half is NEW after 7.25.4: a topic or column the literal does not declare is DELETED from `__system__` (7.25.4 only created and updated, so a removed topic stayed there and the next `save-schema` published it again). A delete that a **snapshot** of `__system__` holds is refused (*"cannot delete node, a snapshot still holds it"*). A write that fails (a create, an update or a link, with an ERROR) is the same case. The projection is then UNFINISHED and says so: a WARNING *"Schema projected into `__system__` only in part: its version is not recorded, and every open of the treedb retries it"* (`not_removed`, `not_written`, `how`), `c_schema_version` 0, and a RECORD, `saved_schemas/<treedb>.unfinished.json` under the `__system__` tranger, for example `{"schema_version": 3, "not_removed": ["treedb_x.departments"], "not_written": [], "leftovers": ["treedb_x.departments", "treedb_x.departments.id", "treedb_x.departments.name"], "draft_kinds": {}, "replaced_kinds": {}, "leftover_nodes": {"treedb_x.departments.name": {"value": "name", "order": 1, "header": "Name", "type": "string", "__parents__": ["treedb_x.departments"], ...}, ...}, "system_schema_version": 20}` (`draft_kinds`: the kind of each operator's draft the projection cannot replace, for example `{"departments": "saved"}`. `replaced_kinds`: always written, `{}` when empty: the drafts a projection that DIED half way was replacing, carried forward by a retry that fails too, so the open that completes the projection reports them once, for example `{"users": "saved"}`. `leftover_nodes`: what the projection left at each leftover id, only the attributes a projection writes -- for a topic `value`, `order`, `pkey`, `pkey2s`, `system_flag`, `tkey`, `topic_version`, `system_topic`, `main_topic`, and for a column `value`, `order` and the attributes of the column descriptor -- and its place, `__parents__` (the ids of the parents it hangs from, sorted), `null` where it left nothing, and nothing for an id in `not_written`: its write failed, and it is taken as left. `system_schema_version`: the meta-schema those nodes were kept under). The record is written whole (a `.new` file created `O_EXCL\|O_NOFOLLOW`, flushed, renamed over the old one). The numbers of the treedb's node are written LAST, on full success only: the node of a new treedb is created with `schema_version` and `c_schema_version` 0 and stamped at the end, so a process that dies half way leaves no projection that says it is complete. And a projection RECORDS what it is about to write BEFORE its first write: the same record, with `"in_progress": true`, `planned` (every id it will write, link, unlink or delete), `target_nodes` (what it writes at each, `null` for a delete or an unlink) and `replaced_kinds` (the drafts it will replace). The projection that completes removes it after its WARNING. One that fails writes over it what it was not able to do. So a process that dies between two writes always leaves a record, and the next open knows what was under way: a node that is as it was or as the projection writes it is the projection's, never reported. Only a node that is NEITHER can be the operator's work. That open completes the projection and reports `replaced_kinds` once, whether the dead process had replaced those drafts already or not. For example, killed after `treedb_x.users.email` is created and before it is linked, the next open links it, completes and answers `withdrawn_at_open: {}`. The record, not `c_schema_version` 0, says that the projection is unfinished (a projection seeded from a dynamic file has `c_schema_version` 0 too, and it is complete). While it is there: every open retries the projection -- from what runs when no newer literal is installed (INFO *"Completing the projection into __system__, left unfinished by an earlier open"*, `source` `schema from C` or `schema file in use`), from the literal when one is installed or imposed (*"Updating TreeDB schema in __system__"*). The ids in `leftovers` are nobody's draft on any path (not in `draft_changed`, never in `withdrawn_at_open`) as long as they stay as the projection left them (`leftover_nodes`), and such a leftover stays one at every retry. `unfinished_projection` in `treedbs` and `saved-schema` lists `not_removed` and `not_written` (and `planned` after a process died half way), and `save-schema` refuses. A projection that succeeds removes the record. An operator's draft is reported ONCE, by the open that REPLACES it in `__system__`, made before the failure or after it: a part of a draft that a projection cannot replace (a refused delete, a failed write) is not a leftover, it stays a draft (`draft_changed` shows it), its topic is not reported at that open, and the record keeps its kind in `draft_kinds`: the open that replaces it reports that kind, so a SAVED draft is `"saved"` although the first open already withdrew the saved schema (that open reports `saved_schema_version` and no topic). For example, with `departments.budget` added by the operator, a literal that drops `departments` and a snapshot that holds it: the open answers `draft_changed: {"departments": true}` and `withdrawn_at_open: {}`, the record's `leftovers` name `departments`, `.id` and `.name` but not `.budget`, and the open after the snapshot is deleted reports `"topics": {"departments": "unsaved"}`. An EDIT of a leftover IS a draft: a node at a leftover id that is not what `leftover_nodes` kept (an attribute a projection writes changed, its place changed -- a column moved to another topic, linked to one more, or left in no topic --, the node deleted, or created where the projection left nothing) is the operator's work, wherever the node is now. A change of `_geometry` or of the metadata is not. A MOVE is a draft of both topics: the leftover column `treedb_x.departments.name` moved to `users` answers `draft_changed: {"departments": true, "users": true}`, and the open that removes `departments` reports `{"topics": {"departments": "unsaved", "users": "unsaved"}}`. `saved-schema` shows it in `draft_changed`, a retry that cannot finish keeps it a draft (not a leftover in the new record, its kind in `draft_kinds`), and the open that replaces it reports it (the WARNING and `withdrawn_at_open`, `"unsaved"`, or `"saved"` when a pending save carries it). For example, with `departments` a leftover, a new header `"Operator name"` on `treedb_x.departments.name` answers `draft_changed: {"departments": true}`, and the open that removes `departments` reports `{"topics": {"departments": "unsaved"}}`. The same holds for an attribute of the topic itself (`main_topic`), and for `treedb_x.departments.name` unlinked from `departments` (the open that removes the topic removes the column too). A record without `leftover_nodes` takes every leftover as left, and so does a record whose `system_schema_version` is not the running meta-schema, with a WARNING (*"Leftovers of an unfinished projection were kept under another meta-schema: every leftover is taken as left, an edit of one made meanwhile is not told apart"*). Which treedb a node of `__system__` belongs to is read from the node -- a topic's id is its treedb's name and its `value`, a column's id is its topic's id and its `value` -- never from the start of its id: the treedbs `m2` and `m2.b` never touch each other's nodes (`m2.b.c` is the topic `c` of `m2.b`, not a topic `b.c` of `m2`), and `delete-treedb` deletes only the nodes of its treedb. A column whose topic node is gone and that more than one treedb can own is owned by the one that SAYS it (the record of its unfinished projection names the id, or else its literal, schema file or saved schema declares the topic and the column), and by the treedb projected now when none says it. Only the treedb that takes it logs, ONE WARNING per node, *"Node of __system__ that no tree reaches and more than one treedb could own: taken by this treedb"* (`how`: `record`, `schema` or `none says it`, and `candidates`). The others say nothing. An open reads of `__system__` only the treedb nodes and the topics and columns whose id starts with the name of the treedb and a dot (a node of another treedb that it needs, for example a column the operator moved into one of its topics, is read when it is needed): the cost of an open does not grow with the other treedbs of the store (with 40 treedbs of 200 columns, the open of one reads its 220 topics and columns, not 8 800). **A schema whose elements get one id is refused**: a name with a dot can give two elements the same qualified id (the column `x.y` of the topic `u` and the column `y` of the topic `u.x` are both `<treedb>.u.x.y`, and the topic `b.c` of `m2` and the topic `c` of `m2.b` are both `m2.b.c`), and such a treedb does not open (`-1` *"cannot open treedb '\<name>': no valid treedb_schema (see the log)"*), a draft that collides is not saved and a saved schema that collides is not applied, each with ONE ERROR naming both, for example `{"msg": "Schema refused: two elements have the same qualified id in __system__ (a name with a dot), rename one of them", "id": "m2.b.c", "first": "topic 'c' of treedb 'm2.b'", "second": "a topic of treedb 'm2', a node of __system__"}` (in 7.25.4 the two were one node with no error, or the second treedb opened and logged *"Node already exists"* for its columns). No id changes, and no schema of the SDK or the projects has a dot in a name. What the operator linked differently is replaced in ONE open: a node the schema declares that is linked elsewhere (a column moved to another topic) is taken where the schema declares it, never created again (*"Node already exists"*), and a column linked to a topic that does not declare it is only UNLINKED from it when the schema declares it elsewhere or it belongs to another treedb (a topic of another treedb linked here is unlinked too, INFO *"Topic of another treedb, not declared by the schema from C: unlinked from the treedb in __system__"*). For example, a column `departments.name` the operator moved to `users` is reported as `{"topics": {"departments": "unsaved", "users": "unsaved"}}`. A topic whose write or link fails leaves what it holds untouched: its columns are not written under a topic no tree reaches, and nodes the operator left for it are not deleted. A topic or column of the treedb that no tree reaches (unlinked by the operator, or by a link of a projection that failed) never blocks a projection: one the schema declares is TAKEN (written as the schema says and linked again), the rest is removed (INFO *"Node of the treedb that its tree does not reach: removed from __system__"*). When it is the operator's work its topic is reported as `"unsaved"` (no save carries a node in no topic), for example `{"topics": {"users": "unsaved"}}` for a column `treedb_x.users.email` the operator created and linked to nothing, taken by a literal that declares `users.email`. A record that cannot be WRITTEN (the disk refuses `saved_schemas/`) does not make the projection read as complete: the record is kept in memory and written again at every open (INFO *"Record of an unfinished projection written, the disk refused it before"*), and the node says it, `c_schema_version: -1`. After a restart the record is LOST, and says so, ONE WARNING at every read (*"Record of an unfinished projection is lost ..."*), `unfinished_projection: ["<treedb>"]`, `save-schema` refuses, the open retries, and what `__system__` holds over the file is taken for a draft (reported, never deleted in silence). A record that cannot be READ still means unfinished: ONE WARNING at every read (*"Record of an unfinished projection cannot be read: ..."*, the cause in `error`) and no other line, `unfinished_projection: ["<treedb>"]`, `save-schema` refuses, the next open retries and writes it again. Its leftovers are unknown, so what `__system__` holds over the file is taken for a draft and reported by the open that replaces it, as `"unsaved"` (the kinds it kept are lost with it). A projection that was never STAMPED -- the treedb's node at `schema_version` 0, no record, a file in use at `schema_version` 1 or more -- is a seed that died half way: the next open completes it on every path. When the file runs, the INFO is *"Completing the projection into __system__, left unfinished by an earlier open"* with `why`, for example `{"treedb_name": "treedb_x", "why": "never stamped (schema_version 0), no record", "source": "schema from C", "schema_version": 1, "stored_version": 0}`. When a newer literal is installed or the literal is imposed, the INFO is *"Updating TreeDB schema in __system__"*, with no `why`, for example `{"treedb_name": "treedb_x", "schema_version": 2, "stored_version": 0, "in_use_version": 1}`. Nothing in it is a draft and nothing is reported. A node that says the literal (`schema_version` and `c_schema_version` equal to it) while `__system__` differs from the literal, with no file or a file behind it, with `impose_c_schema` or without it, is a projection STAMPED FIRST by 7.25.4 or earlier (which wrote the numbers, then each topic, then its columns) and a crash: the open completes it (INFO *"Completing the projection into __system__: it says it is of the schema from C, and part of it is not ..."*), and only a NODE (a topic or a column, never a topic with all its columns) that differs from both the old file and the literal is a draft: with the headers of `users.username` and `users.email` changed by the literal 2 and the process dead between the two writes, nothing is reported (before: `{"users": "unsaved"}`). A node that no tree reaches is the dead projection's when it is what the literal writes there and the old file does not declare it (a create whose link never happened: before, `{"roles": "unsaved"}`). An open that completes it and dies too keeps that literal in its record (`stamped_base`), and the open after it compares with both again. With no file, only a missing topic or column, or a topic whose `topic_version` is behind, counts: nothing then tells a draft from a gap (in 7.25.4 it was taken as done at every open). A store keyed by rowid (an older meta-schema) moves to qualified ids in a way that can die at any write: the next open completes the move (in 7.25.4 a qualified copy left half way failed the next move, *"Node already exists"*). Delete the snapshot (`delete-node` of its row in `__snaps__` of `treedb_system_schema`), or fix the cause of the ERROR, and open again. A literal that is not higher is not installed: the file runs and `__system__` keeps what it holds. With `impose_c_schema` on, a literal at the file's `schema_version` is not installed either (`treedb_open_db()` keeps the file at a tie): the FILE runs, another content is said at every open with the WARNING of the tie (*"Schema from C has the schema_version of the dynamic schema in use but another content: NOT applied, raise its schema_version to publish it"*, `"imposed": 1`, the `diff`), and `__system__` is projected (seeded) from the file, not from the literal that does not run. In 7.25.4 and before, an imposed tie was silent, and a seed took the literal, whose difference read as the operator's draft. A topic the store runs at a `topic_version` ABOVE the file's (a literal installed whole over a topic an apply had raised: tranger2 keeps its own, and only `topic_cols.json` says what runs) is said at every open that runs the file, per topic: WARNING *"Schema file in use declares other columns than the store runs, at a topic_version behind the store's ... __system__ holds the file's columns, so save-schema has nothing to save until the topic is edited there: to keep what runs, edit the topic in __system__ to those columns, then save-schema and apply-schema; to run the file's, raise its topic_version above running_version (and the schema_version) in the schema from C"*, for example `{"topic_name": "users", "topic_version": 1, "running_version": 2, "path": ".../treedb_x/users"}` (`path`: the directory of the `topic_cols.json` that says what runs). `__system__` is projected from the file, so a save with no edit has nothing to save (see `save-schema`, `store_ahead`). To keep what runs, edit `users` in `__system__` to those columns (add `email` back), then save and apply: the save publishes it past what runs. To run the file's, raise it in the literal, for example `'schema_version': '4'` (above the file's 3) and `users` at `'topic_version': '3'` (above the running 2). **The first open of a treedb by this release** writes a record of the upgrade, `saved_schemas/<treedb>.upgrade.json` (`{"release": "7.25.5", "left_by_older_release": ["treedb_x.departments", "treedb_x.departments.name"], "leftover_nodes": {...}, "topics": {"treedb_x.departments": "departments", ...}, "system_schema_version": 20}`). Until it exists, `__system__` is read as an older release left it. A node stamped with the version of the file in use can be a FIRST projection 7.23.0-7.25.4 stamped first and did not finish (every imposed treedb got its first projection so, over a file already at the literal's version, and so did every treedb from before 7.13.0): when the file runs and IS the literal, what `__system__` misses of it is written from the literal and linked, ONE WARNING *"Restored from the schema from C: ..."* with `restored` (the ids) and `failed`, and nothing is reported as the operator's. When a newer literal is installed, what it misses of the old file is no deletion of the operator's (INFO, with the ids). After that first open a stamped projection is a complete one (this release stamps last), and a topic the operator deletes is a draft, never restored. And 7.25.4 and before never deleted from `__system__`: a node OF the treedb that neither the file in use nor a pending saved schema declares, and no record of an unfinished projection names, is LEFT BY AN OLDER RELEASE. While it stays as that first open found it, it is no draft (`draft_changed` does not name it). The open that removes it reports it apart, `withdrawn_at_open` `{"topics": {"departments": "left_by_older_release"}}` (never `"unsaved"`), with ONE WARNING *"Removed from __system__ what an older release left there: ..."* (`topics`, `ids`). An edit of it after the upgrade makes it the operator's, and a save then publishes it. As it was found, `save-schema` leaves it out of what it compares and writes (`data.left_by_older_release`). `delete-treedb` removes the record of the upgrade. Either way `__system__` is not read at open: it is where a schema is edited, and the MASTER projects into it what runs. A replica writes nothing and reads what the master wrote. With it on, `__system__` is re-made from the literal (whole) only when it has no projection of that treedb or a lower `schema_version`. It is configuration and the DEFAULT of every treedb: set it in the yuno's `main.c` (`'global': {'treedbs.impose_c_schema': false}`) or in its config file. `dynamic_schema_treedbs` names the treedbs that open from their file whatever it says. No command changes it: it is read when a treedb opens, and a treedb opens when its yuno starts. See [TreeDB crash course](../../../../yunos/c/yuno_agent/YUNO_TREEDB.md) §3.11. |
| `dynamic_schema_treedbs` | `list` | `SDF_RD`, default `[]`, **not persistent**. The treedbs that open from their schema FILE whatever `impose_c_schema` says, so their schema can change dynamically (`save-schema` + `apply-schema`). Configuration: `'global': {'treedbs.dynamic_schema_treedbs': ['treedb_myapp']}` in the yuno's `main.c`. The yuno's code still wins (`open-treedb impose_c_schema=1`). |
| `keys_file` | `string` | `SDF_RD`, default `""`: plain stores. Encryption at rest: the [`keys_file`](#c-tranger-keys-file) of every tranger that this service creates, `__system__` and one for each treedb. See [*The stores of a C_TREEDB, encrypted*](#c-treedb-keys-file). |
| `sync_ms` | `integer` | `SDF_RD`, default `0`: never. The [`sync_ms`](#c-tranger-sync-ms) of every tranger that this service creates, for a power cut. Example: `'kw': {'sync_ms': 1000}`. |

### Commands

| Command | Description |
|---------|-------------|
| `open-treedb` / `close-treedb` | Open or close a treedb instance. Parameters of `open-treedb`: `treedb_name`, `filename_mask` (default `%Y-%m-%d`), `treedb_schema` (a json object), `initial_load`, `exit_on_error`, `impose_c_schema`, `import_root`, `files_max_size`, `files_content_types`. An `open-treedb` from OUTSIDE (a peer's, its kw carries `__username__`) is checked BEFORE anything is made, and the code's settings are refused to it. An open by the yuno's C code goes as it always went: see [*What a peer hands C_TREEDB*](#c-treedb-peer-data). Among those checks, a peer never opens a treedb the yuno's code opened, nor a name whose two services (`<name>` and `tranger_<name>`) have the names of that treedb's, in any case and also while that treedb is closed (new after 7.26.9): with the code's `treedb_y` closed, `command-yuno id=<id> service=treedbs command=open-treedb treedb_name=tranger_treedb_y treedb_schema='{...}'` answers `-1` *"\<role^name>: cannot open treedb 'tranger_treedb_y': its services would take the names of treedb 'treedb_y', which the code of the yuno opens, and a peer cannot take them even while it is closed; nothing was changed"*. `open-treedb impose_c_schema=1`, passed by the yuno's code, imposes the schema from C whatever the attribute says. `open-treedb` of a treedb that is already open here is refused BEFORE anything is touched: `-1` *"\<role^name>: treedb '\<name>' is already open here: close-treedb first, nothing was changed"* (new after 7.25.4, and 7.25.4 reconciled `__system__` first, with creates and updates only, and then failed with *"Internal error, tranger client NULL"*). A name whose `<name>` or `tranger_<name>` service exists already, and is not a treedb open here, answers `-1` with no log: with the broker's treedb open, `command-yuno id=<broker> service=treedbs command=open-treedb treedb_name=tranger_treedb_mqtt_broker treedb_schema='{...}'` answers *"\<role^name>: cannot open treedb 'tranger_treedb_mqtt_broker': a service named 'tranger_treedb_mqtt_broker' exists already, nothing was changed"*. Every answer of `open-treedb`, `close-treedb` and `delete-treedb` names the yuno, the refusals of their parameters too (*"\<role^name>: what treedb_name?"*, *"\<role^name>: what filename_mask?"*, and in 7.25.4 *"What treedb_name?"*, *"Treedb closed!"*, *"Treedb_name not found: '\<name>'"*). `open-treedb` answers `0` *"\<role^name>: treedb opened: '\<name>'"*. It answers `-1` *"\<role^name>: treedb '\<name>' did not open, its schema was refused (see the log): close-treedb it before opening it again"* when `treedb_open_db()` refuses it (7.25.4 answered `0` *"Treedb opened!"*). It answers `-1` *"\<role^name>: cannot open treedb '\<name>': no valid treedb_schema (see the log)"* when the schema is refused before (7.25.4: *"treedb_schema not found"*), and `-1` *"\<role^name>: cannot open treedb '\<name>': its tranger could not be created (see the log)"* (7.25.4: *"Internal error, tranger client NULL"*). A treedb whose store, `<path>/<treedb_name>`, does not fit in `PATH_MAX` is refused before anything is made: `-1` *"\<role^name>: cannot open treedb '\<name>': the path of its store is too long, nothing was changed"*, with the ERROR of `build_path()` (new after 7.29.3: the path was cut to `<path>`, and the treedb's tranger opened a store there, over the directory of every treedb). After an open that did not open, its services stay until `close-treedb` (from outside: while the yuno plays, by the user who sent that `open-treedb`, with `force=1`, and while it is paused, by any user with `open-close`. An open of the yuno's code is closed by its code), the next `open-treedb` answers `-1` *"\<role^name>: treedb '\<name>' did not open at its last open-treedb, its schema was refused (see the log): close-treedb it before opening it again, nothing was changed"*, and its `treedbs` row says `"opened": false`. The failed open logs its cause once (a schema file with no topics: ERROR *"No topics found"*), and the `close-treedb` that follows logs nothing: `C_NODE` neither sets the callback of a treedb that did not open nor closes it (7.25.4 logged *"TreeDB not found"* at the open and twice at the close, with stacks). `close-treedb` answers `0` *"\<role^name>: treedb closed: '\<name>'"*. A yuno that treats a `-1` of `open-treedb` as fatal stops there now: the agent logs it with `LOG_OPT_EXIT_ZERO`, exits `0`, and its `ydaemon` watcher does not relaunch it (7.25.4 answered `0` and the agent ran without its treedb). The treedb's tranger is created before the schema is decided: when another process holds its store, the treedb opens as a replica, runs its schema file, and `__system__` is not reconciled (INFO *"The store of the treedb is not written here..."*). `close-treedb` acts only on a treedb that THIS service opened, never on its own `__system__` treedb, whatever `force` says. **From outside it never closes a treedb that the yuno's code opened** (the agent's, a `db_history`'s, the broker's `treedb_mqtt_broker`), whether the yuno plays or is paused, with `force` or without (new after 7.26.9. Up to 7.26.9 anyone with `open-close` closed it with `force=1`, and while the yuno did not play with no `force`). That code holds pointers to the treedb's `C_NODE` and tranger, and to what else it opened on that tranger (the msg2db `alarms` of the broker and of the `db_history` yunos), and the close freed what they point at: a crash of the yuno at its next write. `mqtt_broker` keeps its `treedbs` service and its treedb through a pause, so a close of a PAUSED broker was a crash at its next `play-yuno` or stop. The refusal is `-1` *"\<role^name>: cannot close treedb 'treedb_x': the code of the yuno opened it and holds its handles, playing or paused; the yuno's own lifecycle closes it (pause-yuno + play-yuno, or a restart of the yuno)"*, with a WARNING *"close-treedb from outside of a treedb the code of the yuno opened, refused"*. Such a treedb is closed only by the yuno's own lifecycle: a yuno whose code opens it at play closes it at pause (`pause-yuno` + `play-yuno` closes it and opens it again, and while it is paused its `treedbs` service is not there). `mqtt_broker` opens it at its start and closes it at its stop, so only a restart does (`kill-yuno` + `run-yuno`). **Any other close needs `force=1` while the yuno plays, and while it plays `force` from outside is taken only for a treedb that the SAME user opened with `open-treedb`**: another user gets `-1` *"\<role^name>: cannot force the close of treedb 'treedb_x' while the yuno plays: this user did not open it, and whoever did may hold its handles. Use pause-yuno + play-yuno"*, with a WARNING *"close-treedb force of a treedb this peer did not open, refused"*, and a close with no `force` while the yuno plays answers `-1` *"\<role^name>: cannot close a treedb while the yuno plays. Use pause-yuno + play-yuno, which reopens it through the yuno's own lifecycle (force=1 only if nothing cached its handles)"*, with no log. **Both rules ask whether the yuno PLAYS** (`gobj_is_playing()`). While it is PAUSED, any user with `open-close` closes a treedb that a PEER opened, with `force` or without, whoever opened it: in a yuno that keeps its `C_TREEDB` through a pause (as `mqtt_broker` does), bob's `command-yuno id=<id> service=treedbs command=close-treedb treedb_name=treedb_foo` of the treedb alice opened answers `0` *"\<role^name>: treedb closed: 'treedb_foo'"*. A treedb the yuno's code opened stays refused while paused too (above). The C code of the yuno keeps its `force`, and closes the treedbs it opened. So a peer closes the treedb it opened with `command-yuno id=<id> service=treedbs command=close-treedb treedb_name=<name> force=1`, and no command from outside closes a treedb the yuno's code opened. **A failed open keeps the saved schema.** An open that installs a newer literal withdraws the treedb's saved schema (WARNING *"Schema from C withdrew work on the schema at open"*, `saved_schema_version`), but the file is removed only when the open OPENS. An open that does not open keeps it, the operator's work: INFO *"Saved schema kept: the open that installs the schema from C did not open; the next one that installs a schema from C and opens withdraws it"* (`saved_schema_version`, `path`), and `withdrawn_at_open` answers `saved_schema_version` 0. `treedb_open_db()` writes the literal over the file before it checks the rest, so after a literal it refused the save is `stale` (below that file). With the good file put back and the literal rolled back, it is pending again and `apply-schema` installs it. For example, a save of `users` (saved schema 2 over the file 1) and a literal 3 with no `topics`: the open answers `-1` *"... did not open, its schema was refused ..."*, and `saved-schema` answers `"saved": false, "stale": true`, `"withdrawn_at_open": {"schema_version": 3, "saved_schema_version": 0, "topics": {"users": "saved"}}`. With the file 1 back and the literal 1, `"saved": true, "saved_schema_version": 2, "can_apply": true`. |
| `delete-treedb` | Delete a treedb's SCHEMA: its projection in `__system__`, EVERY `treedbs` / `topics` / `cols` node OF that treedb -- a column the operator moved to another of its topics and a node of it that no tree reaches included (in 7.25.4 a node that no tree reaches stayed) -- while a node of another treedb that somebody linked into it is only unlinked. It never touches the treedb's own store on disk. `force=1` is required and means "yes, delete the schema". It refuses the system schema by name, and it refuses a treedb that is OPEN, and `force` does not lift that: an open treedb keeps answering from the copy in memory while its schema no longer exists anywhere, and the next `open-treedb` dies on the C_TRANGER service still alive under its name. Close it first: a treedb a peer opened is closed by that peer, `close-treedb force=1` while the yuno plays, or by any user with `open-close` while it is paused (see `close-treedb` above). Then `command-yuno id=<id> service=treedbs command=delete-treedb treedb_name=<name> force=1`. **From outside, a treedb the yuno's code opened is refused, open or closed, its name in any case** (new after 7.26.9: before, a peer's `delete-treedb` of it, while it was closed in a `C_TREEDB` that lived on, deleted what the code's next open reads, its projection in `__system__` and its files in `saved_schemas/`): `command-yuno id=<broker> service=treedbs command=delete-treedb treedb_name=TREEDB_MQTT_BROKER force=1` answers `-1` *"\<role^name>: cannot delete the schema of treedb 'treedb_mqtt_broker': the code of the yuno opened it, and its schema is the code's, open or closed"*, with a WARNING *"delete-treedb from outside of a treedb the code of the yuno opened, refused"*. The answer names an open treedb as it was opened, and a closed one as the peer wrote it. It is asked after `force` and the system schema, and before the OPEN check, so an open code treedb gets this answer too. The C code of the yuno deletes it as before. From outside, the name passes the name rule of `open-treedb` first: `x/../treedb_y` reached the files of the OPEN treedb `treedb_y` in `saved_schemas/` (up to 7.26.9 it removed its saved schema). A treedb whose last `open-treedb` did not open it is refused the same way, with `-1` *"\<role^name>: cannot delete the schema of '\<name>': its last open-treedb did not open it, and its services are still there. close-treedb it first, then delete-treedb"* (7.25.4 said *"while it is OPEN"*). It writes `__system__`, so it asks what `__system__`'s tranger IS: a master that lost its lock answers *"READ-ONLY"* (new after 7.25.4, and 7.25.4 asked the `master` attribute and went on). It removes the treedb's saved schema from `saved_schemas/` too (new after 7.25.4, and in 7.25.4 it stayed, and a treedb created again under the name found it), and the record of an apply not opened yet (`<treedb>.applied.json`), the record of an unfinished projection (`<treedb>.unfinished.json`) and the record of the upgrade (`<treedb>.upgrade.json`, see `impose_c_schema` above). It deletes the columns first, then their topics, then the nodes of the treedb that no tree reaches, and the `treedbs` node LAST, so a `delete-treedb` cut half way is finished by the next one: it answers `0` *"\<role^name>: schema of '\<name>' deleted, 5 nodes of __system__"* with the ids in `data.deleted`, for example `{"treedb_name": "treedb_foo", "deleted": ["treedb_foo.users.id", "treedb_foo.users", "treedb_foo"]}`. When the `treedbs` node is already gone (7.25.4 deleted it FIRST, and a delete cut after that answered `-1` *"not projected in __system__"* at every run), the nodes left in no tree are still the treedb's, read from the nodes, and they go. Nothing left answers `0` *"\<role^name>: nothing of the schema of '\<name>' was in __system__"*. A node that refuses the delete answers `-1`, keeps the `treedbs` node, and lists in `data.deleted` what went. |
| `create-topic` / `delete-topic` | Manage topics within a treedb that THIS service opened (not `__system__`): `command-yuno id=<id> service=treedbs command=delete-topic treedb_name=<name> topic_name=<topic>`. The answers name the yuno, the topic and the treedb: `0` *"\<role^name>: topic 'frames' created in treedb 'treedb_x'"*, `0` *"\<role^name>: topic 'frames' deleted from treedb 'treedb_x'"*, `-1` *"\<role^name>: cannot create topic 'frames' in treedb 'treedb_x' (see the log)"*, and `-1` *"\<role^name>: treedb 'treedb_x' not found"* (7.25.4: *"Topic created!"*, *"Topic deleted!"*, *"Treedb_name not found: 'treedb_x'"*). Parameters of `create-topic`: `treedb_name`, `topic_name`, `topic_version` (default `1`), `topic_tkey`, `pkey2s`, `cols`. A topic the treedb has is answered as it is (the create is idempotent). **From outside** (a peer's command), a NEW topic is checked first, as a topic of a peer's schema is (see [*What a peer hands C_TREEDB*](#c-treedb-peer-data)), with a WARNING, and refused with `-1` *"\<role^name>: cannot create topic '\<topic>' in treedb 'treedb_x': \<why>"*. An empty `topic_name` answers *"\<role^name>: what topic_name?"* with no log. **From the yuno's C code** the command goes as it always went: [`treedb_create_topic()`](<#treedb_create_topic>) judges the topic and logs what it refuses as an ERROR (an empty `topic_name` is *"topic_name empty"*), and the answer is *"cannot create topic '\<topic>' in treedb 'treedb_x' (see the log)"*. `delete-topic` refuses an empty `topic_name` (*"what topic_name?"*, no log), a topic the treedb does not have and a system topic: `-1` *"\<role^name>: Topic not found in treedb 'treedb_x': 'nosuch'"*, `-1` *"\<role^name>: '\_\_snaps\_\_' is a system topic of treedb 'treedb_x', it cannot be deleted"*. A topic with records is deleted only with `force=1`, for every caller (7.45.0+): `-1` *"\<role^name>: topic 'frames' of treedb 'treedb_x' holds 12 records, you must force to delete"*, and `command=delete-topic treedb_name=treedb_x topic_name=frames force=1` deletes it with all its records. A topic with a key that was not readable at the open needs it too, because its records are in no count. From outside it refuses too a topic of the treedb that ANOTHER database of the store holds as well (a C caller's `create-topic` can adopt one) -- a msg2db or another treedb open on the treedb's tranger, or one whose schema file in the store names the topic, open or not (see [*A topic of another database*](#c-treedb-foreign-topic)): `-1` *"\<role^name>: cannot delete topic 'alarms' of treedb 'treedb_x': the msg2db 'msg2db_alarms' holds it too"*, with a WARNING *"delete of a topic that a msg2db or another treedb holds too, refused"* (new after 7.26.9: `delete-topic` takes the directory and every record, and the msg2db's next write failed). A C caller's delete goes on, as it always went. |
| `diff-schema` | What the `__system__` projection of a treedb says that its schema from C does not. A stored `order` that says nothing about the node's place -- absent, or the default 9999 that a node written before `order` existed (before 7.14.0) is loaded with -- is no difference: `command-yuno id=<id> service=treedbs command=diff-schema treedb_name=treedb_x` over such a projection answers no `order` row, and neither `draft_changed` nor what a newer literal withdraws names its topics for it (the diff compares `order` since 7.25.5, and 7.25.4 did not compare it). |
| (every write) | Asks what the tranger it writes IS, not the `master` attribute. A replica, or a master that lost its lock, answers `-1` *"\<role^name>: treedb '\<name>' is READ-ONLY, this yuno is not the master of its tranger"*. Between a stop of the service and its next start the tranger holds no lock, and the answer is `-1` *"\<role^name>: treedb '\<name>' is STOPPED: its tranger holds no lock until its service starts again"* (new after 7.25.4, and in 7.25.4 `save-schema` and `delete-treedb` read the stale `master` of the stop and went on to a `__system__` whose treedb was closed, and `save-schema` answered *"nothing to save"*). Applies to `save-schema`, `delete-treedb`, `create-topic`, `delete-topic` and `apply-schema`. |
| (every command) | Asks a permission, except `help` and `authzs`: `open-close` (`open-treedb`, `close-treedb`, `delete-treedb`), `create-delete` (`create-topic`, `delete-topic`, `apply-schema`), `write` (`save-schema`, `reload-keys`), `read` (`diff-schema`, `treedbs`, `saved-schema`). The test walks C_TREEDB's command table (`tests/c/c_treedb_system_schema`), so a command added without one fails it. On a replica every write answers *"READ-ONLY"*. Every answer of every command starts with the yuno, a refused permission too: `-403` *"\<role^name>: No permission to 'read' in service 'treedbs'"* (7.25.4 had no yuno in `create-topic`, `delete-topic`, `treedbs`, `save-schema`, `saved-schema`, `apply-schema` and `diff-schema`). From outside, every command that takes a `treedb_name` asks it the name rule of `open-treedb` after the permission (see [*What a peer hands C_TREEDB*](#c-treedb-peer-data)): `-1` *"\<role^name>: treedb 'x/../treedb_y' refused: its name breaks the name rule (empty, '.', '..', '/', '\`' or '^')"*. `save-schema`, `saved-schema` and `apply-schema` of a treedb that this service has not opened (`treedb_system_schema` included) answer `-1` *"\<role^name>: treedb 'treedb_y' is not open here"*, with a WARNING *"treedb not open here, refused"* (an ERROR with a stack from C code, and up to 7.26.9 an ERROR *"Treedb not open here"* for everyone). |
| `treedbs` | The treedbs this service opened (`treedb_system_schema` first), one row each: `opened` (`false` when the last `open-treedb` created its services but `treedb_open_db()` refused the schema: `close-treedb` it), `impose_c_schema` as it applies to that treedb, `decided_by` (`code`, `dynamic_schema_treedbs`, `impose_c_schema` or `system`), the `c_schema_version`, `in_use_schema_version` and `saved_schema_version`, and `master`: whether that treedb's tranger can write NOW (new after 7.25.4: a master that lost its lock reads `false`), and `stopped`: whether that tranger is stopped (new after 7.25.4), and `withdrawn_at_open`: what the last open of that treedb withdrew (`{}` when nothing, see `saved-schema`), and `unfinished_projection`: the ids of `__system__` that the projection failed to remove or write, as its record says, and every id it was writing when its process died half way (`[]` when the projection is complete, see `impose_c_schema`). A STOPPED tranger -- the service was stopped and has not started again -- gave its lock back at the stop and holds none: it reads `master: false, stopped: true`, although its json still says the `master` it was until the next start revives it. Needs `read`. Example row: `{"treedb_name": "treedb_authzs", "opened": true, "impose_c_schema": true, "decided_by": "impose_c_schema", "c_schema_version": 19, "in_use_schema_version": 19, "saved_schema_version": 0, "master": true, "stopped": false, "withdrawn_at_open": {}, "unfinished_projection": []}`. |
| `save-schema` | Publish the draft of a schema edited in `__system__`: every topic that differs from the schema file IN USE gets its `topic_version` + 1, the treedb its `schema_version` + 1, and the schema is written to `saved_schemas/<treedb>.treedb_schema.json` under the `__system__` tranger, never over the file in use. `dry_run=1` answers it and writes nothing. Master only, permission `write`. `command-yuno id=<id> service=treedbs command=save-schema treedb_name=<name>`. A topic is raised past what RUNS, not only past the file: with the file at `users` 1 and the store running `users` 2 (see `impose_c_schema`), an edit of `users` saves `"topic_versions": {"users": 3}`, so the apply installs it (7.25.4 saved 2, and the apply reached nothing). With NO edit the draft is the file (`__system__` is projected from it), so there is nothing to save, and the answer names the topic: `0: <role^name>: nothing to save, the draft of 'treedb_x' is the schema in use; the store runs 'users' ahead of it with other columns, which the draft cannot say: to keep what runs, edit the topic in __system__ to those columns and save again; to run the file's, raise its topic_version and its schema_version in the schema from C`, with `"store_ahead": {"users": {"topic_version": 1, "running_version": 2, "path": ".../treedb_x/users"}}` (`{}` when the store runs no topic ahead of the file). The ORDER of the saved schema is the draft's: a node with a real `order` goes there, and one whose `order` says nothing (absent, or the default 9999: a projection from before 7.14.0, a column made by hand) goes where the file in use declares it, then where C declares it, then last. A projection from 7.13.1 whose file says `id, username, zeta, alpha` saves `id, username, zeta, alpha` (in 7.25.4 9999 was read as a position, and it saved `alpha, id, username, zeta`: a reorder nobody made). And the save writes into `__system__` the place each topic and column has in what it saved, where its node says another `order`: a column the operator added with `order` 99, third in `users`, is saved third, its node says 2, and `saved-schema` answers `draft_changed: {}` right after the save and after the apply. Each node is found by NAME, as the diff finds it, and written under its own id: a column the operator moved from `departments` to `users` keeps the id `treedb_x.departments.name` and gets its place in `users`, so `users` reads as saved after the save (the composed id `treedb_x.users.name` is no node). A topic of another treedb linked here keeps the id of its own treedb, and the `topic_version` a save raises is written under that id too. **A save publishes what its places imply**: a node placed in front of its siblings shifts them, and a sibling whose saved place is not the file's is published by the same save, with an `order` row in `changes` (`"stored"`: the place saved, `"from_c"`: the file's). For example, `order` 5 written on `treedb_x.users` saves `departments, users` and answers `"topic_versions": {"users": 2, "departments": 2}`. A second save answers the same, and after the apply there is nothing to save. `saved-schema` says it before the save: `draft_changed` is `{"users": true, "departments": true}`. **A node of more than one parent gets no place of its own.** The fkeys of the meta-schema are lists, so a column the operator links to a second topic too, or a topic of another treedb linked here that stays in its own, hangs from two parents, and one `order` cannot say its place in each. The save writes its `order` as 9999 (says nothing), the draft places it where the file in use declares it, then where the schema from C declares it, then last, and the comparison of drafts does not look at it. The answer says so: `0: <role^name>: saved 'treedb_x', schema_version 2; apply-schema puts it in use; 1 node(s) hang from more than one parent and get no place of their own (one `order` cannot say a place in each): see places_not_written`, with `"places_not_written": ["treedb_x.departments.name"]` (`[]` when there is none). If it was written from each parent's save, the place in one parent reads as a move in the other: the saves flip between saved and unsaved forever, and raise topics nobody edited. And a node that STOPS being shared goes where the file of the parent that remains put it: move `treedb_y.extra` into `treedb_x` by linking it there, save and apply `treedb_x`, then unlink it from `treedb_y`, and `treedb_x` answers `draft_changed: {}` and nothing to save. If it was kept, its `order` is its place in its first parent (`treedb_y`), read as a real place in `treedb_x`: `draft_changed: {"extra": true, "departments": true}`, and a save that publishes a reorder of both. With no `treedb_name` (this and the next two) it acts on every treedb opened there and lists the answers. The file in use is read whatever shape its `topics` have, a list or a dict keyed by name (what a node opened with `impose_c_schema` off wrote before 7.25.0): the same schema gives the same diff and publishes the same versions. It writes `__system__`, so it asks whether `__system__` is the master's (it asked the treedb's tranger). A column's `default: {}` is not written, on any column: it is the meta-schema's placeholder for "no default", and kept on a `required` column it filled the field, so `required` never refused a record (as in 7.25.4). The trade-off: a `required` column whose literal really declares `'default': {}` loses it through save + apply, and a record created without that field is refused with *"Field required: '\<col>'"*. **A draft that is the file in use again withdraws the saved schema**: after "edit, save, undo the edit", a saved schema newer than the file in use is removed (logged *"Saved schema withdrawn, the draft is the schema in use"*), so `saved-schema` answers `can_apply: false` and Apply cannot install what was taken back (new after 7.25.4, and in 7.25.4 the save answered "nothing to save" and left it). **What an older release left in `__system__` is left out** (see `saved-schema`): as the first open after the upgrade found it, it is neither compared nor written, and every answer names its ids in `data.left_by_older_release`. With nothing else changed: `0: <role^name>: nothing to save, the draft of 'treedb_x' is the schema in use` with `"left_by_older_release": ["treedb_x.departments", "treedb_x.departments.id", "treedb_x.departments.name", "treedb_x.users.email"]`. An edit of one of them makes it the operator's, and then it is saved: a left TOPIC that holds a column the operator added or edited is published WHOLE, with its left columns, `id` included (new after 7.26.9, and up to 7.26.9 its left columns stayed out, and the save published a topic with no `id` column, which the treedb refuses at its next open). For example, `departments` left by an older release and its `name` given the header `"Operator name"`: the save publishes `departments` with `id` and `name`, and `data.left_by_older_release` no longer names them. (In 7.25.4 a save wrote the whole tree: it published what an older release left, and the next `apply-schema` put it back in the treedb.) The saved schema is written WHOLE, through `<treedb>.treedb_schema.json.new` and a rename, as the records beside it: a save that dies or finds the disk full leaves the pending save as it was (it was truncated and rewritten in place). Both "nothing to save" answers carry `data: {treedb_name, withdrawn, schema_version, path, changes, left_by_older_release, store_ahead}`, for example `0: <role^name>: the draft of 'treedb_x' is the schema in use: the saved schema_version 13 is withdrawn` with `withdrawn: true`. `dry_run=1` says "would be withdrawn" and removes nothing. **Refused while the projection is unfinished** (`unfinished_projection` not empty): `-1` *"\<role^name>: the projection of 'treedb_x' into __system__ is not complete, 2 node(s) could not be removed or written (see the log): a save would publish them"*, with `data: {"treedb_name": "treedb_x", "unfinished_projection": ["treedb_x.departments", "treedb_x.users.departments"]}`. **Refused for a draft whose elements get one id** in `__system__` (a name with a dot, see `impose_c_schema`): ONE ERROR naming both and `-1` *"\<role^name>: cannot save the schema of 'treedb_x': topic 'u.x' of treedb 'treedb_x' and column 'x' of topic 'u' of treedb 'treedb_x' get the same id 'treedb_x.u.x' in __system__, rename one of them"*, with `data: {treedb_name, changes, collision}`. **Refused for two siblings with one name**: two topics of the treedb (a topic of another treedb linked here, under a name the treedb has), or two columns of one topic. A schema keeps one per name, so the rebuild kept the last and the diff found the first. ONE ERROR *"Schema refused: two topics of the treedb in __system__ have the same name, unlink or rename one of them"* and `-1` *"\<role^name>: cannot save the schema of 'treedb_x': the topics 'treedb_x.users' and 'treedb_y.users' have the same name 'users', and a schema keeps one per name: unlink or rename one of them"*, with `data: {"treedb_name": "treedb_x", "twins": {"what": "topics", "treedb_name": "treedb_x", "topic_name": "", "name": "users", "first": "treedb_x.users", "second": "treedb_y.users"}}`. The LINK of such a topic is refused already (*"Treedb already has a topic with this name"*, see `treedb_link_nodes()`), but an autolink update, or a store written before, can hold one. (In 7.25.4 the save published the other treedb's `users`, at a `topic_version` it did not raise, and said nothing.) **Refused for a draft with no topics** (a treedb without topics does not open): a WARNING *"Draft of a treedb schema with no topics: not saved, a treedb without topics does not open"* and `-1` *"\<role^name>: cannot save the schema of 'treedb_x': its draft in __system__ has no topics, and a treedb without topics does not open"*. **Refused for a topic that the treedb refuses at its next open** (new after 7.26.9, and up to 7.26.9 such a draft was saved, and refused only by `apply-schema`): each topic of the draft is checked as `apply-schema` checks it -- what the treedb refuses of a NEW topic ([`treedb_check_new_topic()`](<#treedb_check_new_topic>)), its directory in the store, the ids of its lists and of its nodes in `__system__` -- with its WARNING (an ERROR from C code), and from outside also what only a peer's schema is asked (one name per topic, the types of its values and versions, a name the store keeps, a topic of another database of the store, one `main_topic` on a topic hooked to itself: see [*What a peer hands C_TREEDB*](#c-treedb-peer-data)), and `-1` *"\<role^name>: cannot save the schema of 'treedb_x': topic 'users' of its draft: a pkey2 cannot be the pkey 'id', the treedb would refuse it at its next open"*, with `data: {treedb_name, changes}` -- for example a pkey2 `id` edited into `users` in `__system__`. **From outside, refused for a version past 2147483647** (new after 7.26.9): a save raises the `schema_version` and the `topic_version` of each changed topic by one, and one raised past [`TRANGER2_VERSION_MAX`](#timeranger2-version-max) was refused by the next `apply-schema` and by every later save, a peer locked out of its own treedb. Nothing is written: a WARNING *"save-schema would raise a version past 2147483647, refused"* (`version_of`: `schema_version` or the topic) and `-1` *"\<role^name>: cannot save the schema of 'treedb_x': the version 'schema_version' would pass 2147483647, the largest version a command can publish"* (for a topic: *"... the topic_version of topic 'users' would pass 2147483647, ..."*), with `data: {treedb_name, changes}`. The limit has a cost to know: a peer can open a treedb AT 2147483647 (the largest version it can hand), and then no edit of it can be saved again -- with the `schema_version` at the maximum, no edit at all, and with a `topic_version` there, no edit of that topic. Give a peer's schema versions far below it. The C code of the yuno keeps its 64-bit versions. A `treedb_name` of another type than a string (`{"treedb_name": 5}`) is refused by the command parser: up to 7.26.9 it read as no treedb named, and saved EVERY treedb open there. |
| `saved-schema` | What `save-schema` wrote, what it changes against the file in use (`diff`: `added` / `removed` / `changed`, one row per `json2flat` leaf, the topics and columns keyed by name. Their ORDER is a leaf of its own, `__topics_order__` and `topics`\<topic>`__cols_order__`, the names joined by `, `, so a moved column reads `"topics`users`__cols_order__": {"from": "id, username, email, departments", "to": "id, username, departments, email"}` -- new after 7.25.4, and in 7.25.4 a save that only moved a column showed its versions raised and nothing else. An order leaf is a difference only when the names both sides declare come in another order, so an added or removed column is an `added` / `removed` leaf and not a moved one), `impose_c_schema` for that treedb (the code's force included) and `can_apply`. `saved` is `true` only for a save still PENDING (newer than the file in use). A saved file that is not newer answers `stale: true`, no `diff` and `can_apply: false` (new after 7.25.4, and 7.25.4 answered `saved: true` with the diff of a schema already in use), for example `{"saved": false, "stale": true, "can_apply": false, "in_use_schema_version": 14, "saved_schema_version": 13, "diff": {}}`. A saved file that cannot be READ answers `broken: true` (not `stale`), `can_apply: false`, and a comment *"the saved schema of '\<treedb>' cannot be read (see the log): it is left out of apply-schema, save again to replace it"* (7.25.4 answered `saved: false`, with nothing to say why). A saved schema is withdrawn when an open writes the literal over the file it was saved against (no file in use, a newer literal, or an imposed one). **`withdrawn_at_open`** says what the last open of the treedb withdrew (new after 7.25.4, and in 7.25.4 the log only): `{"schema_version": 22, "saved_schema_version": 21, "topics": {"users": "saved", "departments": "unsaved"}}` -- the literal that did it, the saved schema it withdrew (`0`: none), and each topic of the operator's work the literal replaced or removed: `"applied"` (an apply that never ran, as `apply-schema` recorded it), `"in_use"` (an apply that an open DID read: the dynamic schema the treedb was running, new after 7.25.4), `"saved"` or `"unsaved"` (a draft in `__system__`, a topic the operator DELETED from `__system__` included: `"saved"` when the pending saved schema does not declare it either, for example `{"topics": {"departments": "unsaved"}}` when a newer literal re-creates a topic the operator deleted and never saved. A topic the operator ADDED is `"saved"` only when the pending saved schema declares it, so `groups` added after a save of `users` is `{"users": "saved", "groups": "unsaved"}`), or `"left_by_older_release"` -- no operator's work: a topic, or a column of it, that 7.25.4 or before left in `__system__` and no schema declares, removed now (see `impose_c_schema`, for example `{"topics": {"departments": "left_by_older_release"}}`, and any other kind of the same topic replaces it), or `{}` when nothing. Only the topics an apply changed are `"applied"` / `"in_use"`: a topic that only the developer changed is nobody's work. What an unfinished projection left (its record's `leftovers`), as it left it, is not a draft either, and is never withdrawn, on any path: it is in `unfinished_projection`. An edit of it is a draft (see `impose_c_schema`). The same open logs ONE warning with the same content, *"Schema from C withdrew work on the schema at open"* (`treedb_name`, `schema_version`, `in_use_version`, `saved_schema_version`, `topics`). A save taken back replaces nothing. Permission `read`. `draft_changed` names the topics whose draft in `__system__` is NOT SAVED: it is diffed against the saved schema when there is one newer than the file in use, and against the file in use otherwise, without what an unfinished projection left -- what the schema editor marks as unsaved, rebuilt from it after a reload. It names too a topic whose PLACE the draft shifts, which a save publishes (see `save-schema`): `order` 5 written on `users` answers `{"users": true, "departments": true}`. Until 7.25.3 it was always the file in use, so a topic saved a moment ago read as unsaved until an Apply. Example after a save: `{"draft_changed": {}, "can_apply": true}`. A pending saved schema with no topics answers `can_apply: false` and the comment *"the saved schema of '\<treedb>' has no topics: apply-schema refuses it, a treedb without topics does not open"*. |
| `apply-schema` | Put the saved schema in place of the file in use: master only, only when C does not impose that treedb's schema, and only a saved `schema_version` higher than the one in use. It takes effect at the next open of the treedb (restart its yuno). Permission `create-delete`, like `create-topic` and `delete-topic`: it replaces the schema of a treedb whole (`save-schema` asks `write`, and in 7.25.3 the two were the other way round). `command-yuno id=<id> service=treedbs command=apply-schema treedb_name=<name>`. The answer carries `data: {treedb_name, applied, saved_schema_version, in_use_schema_version}`. `applied` is `true` only when the file in use was replaced, and it is what says to restart. The file is written to a flushed temporary and renamed over the one in use (mode `rpermission`, 0660), never truncated in place. With no `treedb_name` it is **all or none up to the renames**: every treedb with something to apply is checked and written to its temporary first, and one that fails there leaves every file in use as it was (`-1`, every row `applied: false`). The renames that follow are one by one, and a rename that fails fails alone: its row `applied: false`, the others `true`, the answer `-1` with *"N of M treedb(s) applied, see each one"* -- read the rows, not the result. Each row is `{treedb_name, result, comment, data}` with that same `data`, and an apply with nothing to apply answers `0` and no row. A treedb whose saved file cannot be READ is not part of the all or none: it is left out, the others are applied, its row goes last with `applied: false, broken: true`, and the answer is `-1` with *"...; left out, their saved schema cannot be read: \<treedb>"* (new after 7.25.4, and 7.25.4 refused every treedb). The file is written without the derived `fkey` marks of `parse_schema()` (new after 7.25.4, and in 7.25.4 it carried them). Once in place the saved schema is removed from `saved_schemas/`: it IS the file in use (new after 7.25.4, and in 7.25.4 it stayed and read as saved). **A newer literal withdraws an apply that never ran, and says so.** `apply-schema` then `upgrade-yunos` with a literal whose `schema_version` is higher than the applied file: the literal is written over the whole file, as any newer literal is, and every applied topic it says otherwise (or removes) is reported as `"applied"` in `withdrawn_at_open` and in the warning (until 7.25.4 it was lost with no word). A saved schema whose elements get one id in `__system__` (a name with a dot) is refused like one that does not parse: ONE ERROR naming both, and `-1` *"\<role^name>: the saved schema of 'treedb_x' is refused: ... get the same id '\<id>' in __system__, rename one of them"*, the file in use unchanged. The apply records what it put in use in `saved_schemas/<treedb>.applied.json` (`{"schema_version": 13, "topics": {"users": "applied"}}`: the topics whose `topic_version` it raised), written WHOLE (a `.new` file created `O_EXCL\|O_NOFOLLOW`, flushed, renamed over the old one), BEFORE the file is renamed in place: a record that cannot be written refuses the apply with the file in use unchanged, and a rename that fails puts the previous record back. The record lives while that file is in use: the open that reads the apply marks its topics `"in_use"`, and a newer literal reports them and removes it -- both only once the open has OPENED (an open that fails leaves the record as it was). An applied topic is never guessed from the store: a topic whose store directory is gone is no apply. A saved schema with no topics is refused, like one that does not parse: a WARNING *"Saved treedb schema with no topics: not applied, a treedb without topics does not open"* and `-1` *"\<role^name>: the saved schema of 'treedb_x' has no topics: a treedb without topics does not open"*, the file in use unchanged. A saved schema whose topic the treedb refuses at its next open -- a pkey2 `id` or the tkey, a column the treedb does not take, and from outside what only a peer's schema is asked (see `save-schema`), a topic of another database of the store among them -- is refused the same way, with its WARNING (an ERROR from C code), and `-1` *"\<role^name>: the saved schema of 'treedb_x' is refused: topic 'users': a pkey2 cannot be the pkey 'id'"*, the file in use unchanged (new after 7.26.9: it was applied, and the next open lost that topic with the CRITICAL *"Cannot create topic of the schema"*, an exit of the yuno). To keep the operator's change, take it into the literal. See [TreeDB crash course](../../../../yunos/c/yuno_agent/YUNO_TREEDB.md) §3.11. |
| `reload-keys` | Every store of the service reads its [`keys_file`](#c-treedb-keys-file) again, after a rotation of its key: `__system__` and each treedb that is open. `data` has a row for each store: `{"store", "result", "comment", "keys"}`. The answer is `-1` when a store keeps the keys it had, and when the service has no `keys_file`. Permission `write`, in this service and in each tranger. Example: `command-yuno id=<id> service=treedbs command=reload-keys`. |

(c-treedb-keys-file)=
**The stores of a C_TREEDB, encrypted.** With `keys_file` the records of
every treedb of the service are encrypted: the nodes, and the schemas in
`__system__`. The agent makes the file
([its commands](#yuneta-agent-store-keys)). In the `main.c` of the yuno:

```json
"global": {
    "treedbs.keys_file": "/yuneta/agent/keys/mydb.keys",
    "treedbs.sync_ms": 1000
}
```

After `rotate-store-key`, one command gives the new key to all the stores:

```bash
command-yuno id=<id> service=treedbs command=reload-keys
# -> 0 <role^name>: keys of the 2 stores of 'treedbs' read again
```

- These stay in clear: the schema files, and the names of the keys (the `id` of
  each node).
- The files of the `file` columns (the `.blobs` directory) are encrypted too
  (7.46.0+). See [the files of a treedb](#encryption-files).
- A store that has plain records keeps them. Only the new records are
  encrypted.
- `open-treedb` has no parameter for the keys: the configuration decides.
- There are no groups here. A treedb loads every node at its open, so a
  treedb with a locked group does not load.

**Events.** `EV_OPEN_TREEDB` and `EV_CLOSE_TREEDB` are public events of
`C_TREEDB`, and they are NOT implemented: each one answers `-1` and logs an
WARNING, *"EV_OPEN_TREEDB is not implemented: nothing opened, use the command
open-treedb"* (and the same for `EV_CLOSE_TREEDB`), with `src` and
`treedb_name`. In 7.25.4 the open did nothing and answered `0`, and neither
said anything. Open and close a treedb with the commands, which
ask their permission. From outside, `close-treedb` closes only a treedb
that a peer opened. While the yuno plays, it needs `force=1`, and only the
user whose `open-treedb` opened it gets that `force`. While the yuno is
paused, any user with `open-close` closes it, with `force` or without (see
`close-treedb` above). A treedb that the
yuno's code opened is never closed from outside, playing or paused: its code
closes it through the yuno's own lifecycle (`pause-yuno` + `play-yuno` for a
yuno that opens its treedbs at play, and a restart for `mqtt_broker`, which opens
its treedb at its start).

**The case of the name** (new after 7.26.9). The service registry finds a
service by its name in any case, and a closed treedb is a directory, whose
name is case-sensitive. So `C_TREEDB` reads a name in three ways:

- The name of an OPEN treedb is taken in any case. Every command then acts
  under the name the treedb was opened with, and the answer names that name:
  `TREEDB_FOO` closes `treedb_foo`, and the answer says `'treedb_foo'`. An
  `open-treedb` of `TREEDB_FOO` answers *"\<role^name>: treedb 'TREEDB_FOO'
  is already open here: close-treedb first, nothing was changed"*, with the
  name as it was written.
- The name of a treedb the yuno's CODE opened is refused to a peer in any
  case, also while that treedb is closed: `close-treedb`, `open-treedb` and
  `delete-treedb` of `TREEDB_MQTT_BROKER` are refused as for
  `treedb_mqtt_broker`. While it is closed, the answer names it as the peer
  wrote it. A name whose services are that treedb's (`tranger_<it>`, or
  `<x>` when the code opened `tranger_<x>`), in any case, does not open
  either: while the treedb is open, its services exist and the answer is
  *"a service named ... exists already"* (see `open-treedb` above). While it
  is closed, the peer gets its own refusal (see
  [*What a peer hands C_TREEDB*](#c-treedb-peer-data)).
- Any other name of a closed treedb is taken as it is written: `TREEDB_FOO`
  and `treedb_foo` are two stores, two directories of `path`. Only one of
  them can be open at a time, because they share their service names: with
  `TREEDB_FOO` open, `open-treedb treedb_name=treedb_foo` answers
  *"\<role^name>: treedb 'treedb_foo' is already open here: close-treedb
  first, nothing was changed"*.

For example, on a `mqtt_broker` `<broker>` where alice opened `treedb_foo`
and `treedb_bar` with `open-treedb`:

```
# the broker plays; bob, another user, forces the close of alice's treedb_foo: refused
command-yuno id=<broker> service=treedbs command=close-treedb treedb_name=treedb_foo force=1
# -> -1 <role^name>: cannot force the close of treedb 'treedb_foo' while the yuno plays: this user did not open it, and whoever did may hold its handles. Use pause-yuno + play-yuno

# alice forces it, with the name in another case: closed, and the answer names it as it was opened
command-yuno id=<broker> service=treedbs command=close-treedb treedb_name=TREEDB_FOO force=1
# -> 0 <role^name>: treedb closed: 'treedb_foo'

# the broker paused: the treedb its code opened is refused, with force or without
pause-yuno id=<broker>
command-yuno id=<broker> service=treedbs command=close-treedb treedb_name=treedb_mqtt_broker
# -> -1 <role^name>: cannot close treedb 'treedb_mqtt_broker': the code of the yuno opened it and holds its handles, playing or paused; the yuno's own lifecycle closes it (pause-yuno + play-yuno, or a restart of the yuno)
# the same treedb named in another case: refused the same way, and the answer names it as it was opened
command-yuno id=<broker> service=treedbs command=close-treedb treedb_name=TREEDB_MQTT_BROKER force=1
# -> -1 <role^name>: cannot close treedb 'treedb_mqtt_broker': the code of the yuno opened it and holds its handles, playing or paused; the yuno's own lifecycle closes it (pause-yuno + play-yuno, or a restart of the yuno)
# alice's treedb_bar, closed by bob while the broker is paused: no force needed
command-yuno id=<broker> service=treedbs command=close-treedb treedb_name=treedb_bar
# -> 0 <role^name>: treedb closed: 'treedb_bar'
play-yuno id=<broker>

# a db_history yuno: its code closes its treedbs at pause and opens them at play
pause-yuno id=<db_history>
play-yuno id=<db_history>
```

(c-treedb-peer-data)=
### What a peer hands C_TREEDB

A command whose kw carries a `__username__` came from OUTSIDE: `C_IEVENT_SRV`
puts it there, and the agent stamps the operator in a `command-yuno`. What
such a command hands is the peer's data, and a mistake in it is the peer's:
`C_TREEDB` refuses it with a WARNING (`msgset: MSGSET_PARAMETER`, no stack)
and `-1` that says why. A command without one is from C code of the yuno,
and the same refusal is a broken contract: an ERROR with a stack. Every value
is read AFTER the permission check, in every command (new after 7.26.9 for
`open-treedb`, `close-treedb`, `delete-treedb`, `create-topic`,
`delete-topic` and `diff-schema`): a peer without the permission makes the
log write nothing of its values.

**An `open-treedb` from outside is checked before anything is made**, in this
order, and before the `C_TRANGER` of the treedb is created: a refused open
leaves no store directory and no service (up to 7.26.9 a bad name or a
missing schema left the directory and the `C_TRANGER` / `C_NODE` services
behind, a name longer than `NAME_MAX` was a CRITICAL of the tranger, and the
CRITICAL *"Cannot create topic of the schema"* EXITED the yuno with the
`exit_on_error` the peer passed). The answer is `-1`, in one of these forms:

| Answer | For |
|---|---|
| *"\<role^name>: cannot open treedb '\<name>': \<why>, nothing was changed"* | the name, the settings of the code, a `treedb_schema` that is not an object, the attributes and the seeds, the store |
| *"\<role^name>: cannot open treedb '\<name>': filename_mask '\<mask>' has \<why>, nothing was changed"* | the `filename_mask` |
| *"\<role^name>: cannot open treedb '\<name>': topic '\<topic>' of its schema: \<why>, nothing was changed"* | a topic of the schema, and its `main_topic` mark |
| *"\<role^name>: cannot open treedb '\<name>': its schema: \<why>, nothing was changed"* | the schema as a whole: no `topics`, its `schema_version`, two `file` columns of one `__assets__` hook, a schema that does not parse, two elements of one id in `__system__` |
| *"\<role^name>: cannot open treedb '\<name>': it is opened by the code of the yuno, and a peer cannot open it, nor its store, even while it is closed; nothing was changed"* | a treedb the yuno's code opened (below) |
| *"\<role^name>: cannot open treedb '\<name>': its services would take the names of treedb '\<code treedb>', which the code of the yuno opens, and a peer cannot take them even while it is closed; nothing was changed"* | a name whose services are those of a treedb the yuno's code opened (below) |

What is refused, in the order it is asked:

| What is refused | `why` (examples) |
|---|---|
| A `treedb_name` that breaks the topic rule, or holds a `^` (a gobj name cannot hold it: its `C_TRANGER` was not created, a CRITICAL) | `` its name breaks the name rule (empty, '.', '..', '/', '`' or '^') `` |
| A name that starts with `__`, the namespace of the system (`__system__` is the store of the schemas, and its lock was a CRITICAL), or any other name of a store ([`tranger2_reserved_name_fault()`](<#tranger2_reserved_name_fault>)): a leading `.`, a `.json` or `.bak` suffix. The name is the id of the treedb's node in the `treedbs` topic of `__system__`, which cannot start with a `.`: a treedb `.x` was opened, its projection was refused with an ERROR outside the window of the peer, it ran with no projection, and its `save-schema` answered *"projection ... is not complete"* (new after 7.26.9). The rule is a peer's: the yuno's CODE can still open a `.x` treedb (the code is trusted with its names), and it runs as it always ran -- with no projection in `__system__`, an ERROR at its open | *"a name starting with '__' is of the system"*, *"a name starting with '.' is a hidden file of the store"*, *"a name ending in '.json' is a file of the store"* |
| A name with `.treedb_schema.json` in it (the treedb cuts the name there, and registered it under another name than its `C_NODE`'s) | *"a name with '.treedb_schema.json' in it is cut there by the treedb"* |
| A name too long for the names made from it. Each one must fit `NAME_MAX`: the file `.<name>.treedb_schema.json.tmp` of `apply-schema`, and the id of the list of the `__assets__` index, `treedb-<yuno>-C_TRANGER-tranger_<name>-<name>-__assets__-`. `<yuno>` is the yuno that opens it, `<role>^<name>` (only `<role>` for a yuno with no name). The id is 38 bytes + the yuno and its `-` + 2 times the name: in `db_history^7301` (16 bytes with its `-`), the name is 100 bytes at most. Before the yuno was in the id (up to 7.27.10), the limit was 108 bytes | *"its name is too long for the names of the files and lists made from it"* |
| A `filename_mask` that is not ONE file name. It names the files of the records (`strftime()` of their time), so it is made of letters, digits, `-`, `_` and the conversions that write only digits and `-`: `%Y %y %C %G %g %m %d %j %H %I %M %S %U %W %V %u %w %s %F` (the names of months and days depend on the locale). Each conversion counts as 20 bytes, and the expansion with `.json` must fit `NAME_MAX`. `../../tmp/evil` wrote the records out of the store, and `%Y/%m` made a CRITICAL of every append | *"a path separator"*, *"a '.' (a leading '.' or '..')"*, *"a conversion that may write more than digits and '-'"*, *"an expansion that may not fit a file name"* |
| `exit_on_error` other than `0`, `import_root` not empty, `impose_c_schema` true: the yuno's code sets them, never a command (a CRITICAL exits with `exit_on_error`, and `import_root` is where `import-assets` reads files from) | *"exit_on_error is set by the yuno's code, not by a command"* |
| A `treedb_schema` that is not a json object | *"treedb_schema must be a json object"* |
| A schema whose `id` is not the `treedb_name`: it is the schema of another treedb, and, if accepted, it is saved as `<treedb_name>.treedb_schema.json` with that other name in it. A schema with no `id` is taken. Logged as *"open-treedb with the schema of another treedb, refused"* (new after 7.26.9) | *"the id of its schema is not its name"* |
| A schema with no `topics` (a list, or a dict keyed by name), or a `schema_version` that is not an integer from 0 to [2147483647](#timeranger2-version-max) (or its decimal string, as the literals write it: `'26'`) | *"a schema without topics (a list or a dict of them)"*, *"a schema_version that is not an integer from 0 to 2147483647"* |
| A topic that is not a json object, or with no name. **One name per topic**: in a list a topic is named by its `id`, a string, and in a dict by its key. A `topic_name` (or, in a dict, an `id`) that says another name is refused: the readers of the schema took one or the other, so one name was checked and another one opened | *"a topic whose topic_name is not its id: the readers of the schema take one or the other"* |
| A topic whose `pkey` is not `id`, whose `system_flag` is not `sf_string_key`, whose `tkey` is not a string, whose `topic_version` is not an integer from 0 to 2147483647 (or its decimal string), or whose `system_topic` or `main_topic` is not a boolean | *"a topic whose pkey is not 'id'"*, *"a topic whose topic_version is not an integer from 0 to 2147483647"*, *"a topic whose main_topic is not a boolean"* |
| A topic the treedb refuses as a NEW topic, asked by the treedb itself inside the window of a peer's data ([`treedb_check_new_topic()`](<#treedb_check_new_topic>)): its columns, its `id` column, its `file` columns, a column both `hook` and `fkey`, a `hook` column not of type `dict`, `object`, `list` or `array` (an `fkey` one not of these or `string`), its pkey2s | the treedb's cause, for example *"a pkey2 cannot be the pkey 'id'"* |
| A topic named as what a store keeps ([`tranger2_reserved_name_fault()`](<#tranger2_reserved_name_fault>)): a leading `.` or `__`, a `.json` or `.bak` suffix | for example *"a name ending in '.json' is a file of the store"* |
| A topic whose directory in the store is a file, or a directory that is not a topic (no `topic_desc.json`: `.blobs`, where the files of the treedb live) | *"a file of the database has that name, it cannot be a topic"*, *"a directory of the database that is not a topic (no topic_desc.json)"* |
| A topic that ANOTHER database of the store says is its own: a msg2db or another treedb open on the store holds it, or a schema file of another database in the store names it, open or not (see [*A topic of another database*](#c-treedb-foreign-topic)). Logged as *"topic of the store that is not this treedb's, refused"* | *"a topic of a msg2db open on the store of the treedb: it is the msg2db's"*, *"a topic the schema file of a msg2db in the store of the treedb names: it is the msg2db's"* (and the same of *"another treedb"*) |
| A topic whose names do not fit: the list id of its `id` index and of each pkey2 (`NAME_MAX`), its id in `__system__`, `<treedb>.<topic>`, and each `<treedb>.<topic>.<col>` (255 bytes) | *"the names of the treedb, the topic and its tkey are too long for the list of its index"*, *"a column id too long for the id of the column in __system__"* |
| More than one topic marked `main_topic`, or the mark on a topic that is not hooked to itself (no `hook` column whose map names its own topic). The open kept the first mark and ignored the others, and each fault was an ERROR at every open, outside the window of a peer's data. Logged as *"schema with a wrong main_topic, refused"* | *"more than one topic marked main_topic"*, *"a topic marked main_topic that is not hooked to itself"* |
| Two `file` columns that derive one `__assets__` hook, `as_<topic>_<col>` ([`treedb_check_file_hooks()`](<#treedb_check_file_hooks>)) | *"two 'file' columns derive the same __assets__ hook (as_<topic>_<col>): rename one of them"* |
| A schema that [`parse_schema()`](<#parse_schema>) refuses (its faults are WARNINGs: it runs inside the window of a peer's data) | *"it does not parse (see the log)"* |
| Two elements that get one id in `__system__` (a name with a dot, see `impose_c_schema`), said in ONE WARNING that names both | *"two of its elements get the same id in __system__ (a name with a dot)"* |
| `files_max_size` that is not an integer (a real `1.5` included), `files_content_types` that is not a list of strings, `import_root` that is not a string | *"files_max_size must be an integer"* |
| `initial_load` that is not `{"<topic>": [<record>, ...]}`, a record that is not a json object, or a seed without its `id`, a string | *"a seed of initial_load without its id, a string"* |
| A treedb that the yuno's code opened in this `C_TREEDB`, while it is closed (a `C_TREEDB` that lives on after its code closed the treedb), its name in any case. Opened by a peer, its schema replaced the code's file in use, and the code's next open answered *"already open"* and went on without its treedb. In another case it is another directory but the same services, and the code's next open answered *"already open"* for the peer's `C_NODE`. Logged as *"open-treedb from outside of a treedb the code of the yuno opens, refused"* | (its own answer, in the table above) |
| A name whose services are those of a treedb the yuno's code opened, while it is closed, in any case. An open registers two services, `<name>` (its `C_NODE`) and `tranger_<name>` (its `C_TRANGER`): a peer's `tranger_<code treedb>` takes the name of the code's tranger, and for a code treedb named `tranger_<x>` a peer's `<x>` takes it with its own tranger. The code's next open answered *"a service named ... exists already"* (new after 7.26.9). Logged as *"open-treedb from outside with the service names of a treedb the code of the yuno opens, refused"*, with `code_treedb` | (its own answer, in the table above) |
| Then, as for any caller, a treedb already open here | (the answer of `open-treedb` above) |
| A treedb with no store, in a `C_TREEDB` that is not the master: a replica makes no store. Up to 7.44.5 it logged an ERROR and a CRITICAL | *"cannot open treedb '...': there is no store of that treedb, and a replica makes none, nothing was changed"* |
| Then the store `<path>/<treedb_name>`, when it exists, must be THAT treedb's and free: not a file, a directory without `<treedb_name>.treedb_schema.json` (the directory of `C_TREEDB` holds other stores: `C_AUTHZ`'s `authzs`, stores of a `C_TRANGER`), a store that a `C_TRANGER` of this process has open (compared by real path: a replica holds no lock), and, when this service opens masters, a store whose lock is held (an exclusive `flock()` of its `__timeranger2__.json`, taken and given back at once). Up to 7.26.9 such a name opened that store as a treedb with the peer's schema, or met its lock: a CRITICAL | *"a directory there is not the store of that treedb (no schema file of it)"*, *"its store is held by a master already, in this process or another"* |

```bash
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=__mine treedb_schema='{"id":"__mine","schema_version":1,"topics":[]}'
# -> -1 <role^name>: cannot open treedb '__mine': a name starting with '__' is of the system, nothing was changed
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=treedb_x filename_mask=%Y/%m treedb_schema='{...}'
# -> -1 <role^name>: cannot open treedb 'treedb_x': filename_mask '%Y/%m' has a path separator, nothing was changed
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=treedb_x exit_on_error=2 treedb_schema='{...}'
# -> -1 <role^name>: cannot open treedb 'treedb_x': exit_on_error is set by the yuno's code, not by a command, nothing was changed
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=treedb_x treedb_schema='{"id":"treedb_x","schema_version":1,"topics":[{"id":"users","topic_name":"people","pkey":"id","system_flag":"sf_string_key","topic_version":1,"cols":{"id":{"header":"Id","type":"string","flag":["persistent"]}}}]}'
# -> -1 <role^name>: cannot open treedb 'treedb_x': topic 'users' of its schema: a topic whose topic_name is not its id: the readers of the schema take one or the other, nothing was changed
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=treedb_x treedb_schema='{...}' initial_load='{"users":[{"name":"x"}]}'
# -> -1 <role^name>: cannot open treedb 'treedb_x': a seed of initial_load without its id, a string, nothing was changed
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=treedb_x treedb_schema='{"id":"treedb_x","schema_version":1,"topics":[{"id":"a","pkey":"id","system_flag":"sf_string_key","topic_version":1,"main_topic":true,"cols":{"id":{"header":"Id","type":"string","flag":["persistent"]}}}]}'
# -> -1 <role^name>: cannot open treedb 'treedb_x': topic 'a' of its schema: a topic marked main_topic that is not hooked to itself, nothing was changed
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=treedb_x treedb_schema='{"id":"treedb_x","schema_version":1}'
# -> -1 <role^name>: cannot open treedb 'treedb_x': its schema: a schema without topics (a list or a dict of them), nothing was changed
# treedb_y: the yuno's code opened it in this C_TREEDB, and closed it
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=treedb_y treedb_schema='{...}'
# -> -1 <role^name>: cannot open treedb 'treedb_y': it is opened by the code of the yuno, and a peer cannot open it, nor its store, even while it is closed; nothing was changed
# the same, named in another case: the answer names it as it was written
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=TREEDB_Y treedb_schema='{...}'
# -> -1 <role^name>: cannot open treedb 'TREEDB_Y': it is opened by the code of the yuno, and a peer cannot open it, nor its store, even while it is closed; nothing was changed
# a name whose C_NODE would take the service name of treedb_y's tranger
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=tranger_treedb_y treedb_schema='{...}'
# -> -1 <role^name>: cannot open treedb 'tranger_treedb_y': its services would take the names of treedb 'treedb_y', which the code of the yuno opens, and a peer cannot take them even while it is closed; nothing was changed
# the other way: the code opened a treedb named tranger_logs, and closed it; a peer's Logs would take its name with its own tranger
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=Logs treedb_schema='{...}'
# -> -1 <role^name>: cannot open treedb 'Logs': its services would take the names of treedb 'tranger_logs', which the code of the yuno opens, and a peer cannot take them even while it is closed; nothing was changed
```

The topic of a peer's schema, written so that it opens:

```json
{
    "id": "treedb_x",
    "schema_version": 1,
    "topics": [
        {
            "id": "users",
            "pkey": "id",
            "system_flag": "sf_string_key",
            "topic_version": 1,
            "pkey2s": "email",
            "cols": {
                "id":    {"header": "Id",    "type": "string", "flag": ["persistent", "required"]},
                "email": {"header": "Email", "type": "string", "flag": ["persistent"]}
            }
        }
    ]
}
```

A `main_topic` mark, written so that it opens: ONE topic of the schema, and
hooked to itself -- a `hook` column whose map names its own topic (here
`children`, filled through the `parent_id` fkey of the child):

```json
{
    "id": "departments",
    "pkey": "id",
    "system_flag": "sf_string_key",
    "topic_version": 1,
    "main_topic": true,
    "cols": {
        "id":        {"header": "Id",       "type": "string", "flag": ["persistent"]},
        "parent_id": {"header": "Parent",   "type": "string", "flag": ["fkey"]},
        "children":  {"header": "Children", "type": "array",  "flag": ["hook"], "hook": {"departments": "parent_id"}}
    }
}
```

**An `open-treedb` from the yuno's C code goes as it always went** (the
agent, the controlcenter, a `db_history`, the MQTT broker): none of the checks
above is asked of it, and the name rule neither. What the treedb refuses of
its schema is logged and left out: the treedb logs its cause (an ERROR, for
example *"Topic refused: bad columns"*), then the CRITICAL *"Cannot create
topic of the schema"*, logged with the tranger's `on_critical_error` -- the
`exit_on_error` of the open. With `LOG_OPT_EXIT_ZERO` (`"exit_on_error": 2`)
that CRITICAL EXITS the yuno. With `0`, the default of the command, the
treedb opens without that topic. An `open-treedb` that answers `-1`
is the caller's to judge: the agent EXITS, and the yunos of the projects go
on with no treedb. A topic that is already ON DISK keeps the pkey2s and the
list ids it ran with, each fault an ERROR (see
[`treedb_create_topic()`](<#treedb_create_topic>)). A C caller can open a
treedb named `__x`, and close it.

```C
/*  the open of the yuno's code: no __username__ in the kw  */
json_t *jn_resp = gobj_command(gobj_treedbs, "open-treedb",
    json_pack("{s:s, s:s, s:i, s:o}",
        "treedb_name", "treedb_x",
        "filename_mask", "%Y-%m-%d",
        "exit_on_error", 0,             // a refused topic is left out, the yuno goes on
        "treedb_schema", jn_schema      // owned
    ),
    gobj
);
```

**The seeds of a peer are its data at every start.** For an external open,
`C_TREEDB` creates the `C_NODE` with `peer_initial_load` set, and what the
seeds get wrong (a topic the treedb has not, a parent ref that names no
parent, a hook that does not take the seed's topic) is a WARNING at the
open, and again at every later start of that `C_NODE` (the seeds run in its
`mt_start`: a stop and a start of the service applies them again). A
`pause-yuno` + `play-yuno` does not start it again: the yunos of today
destroy their `C_TREEDB` at pause, the treedbs a peer opened with it, or
(`mqtt_broker`) keep it running. The seeds of a C caller keep their ERRORs.
The store and the schema are opened OUTSIDE that window: a store that does
not open is an ERROR whoever opens it.

For example, a peer's seeds with a topic the treedb has not (`nope`) and a
ref through a hook that `groups` does not have (`nohook`), in a schema where
`items` has the fkey `group_id`:

```bash
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=treedb_seeded treedb_schema='{...}' initial_load='{"nope":[{"id":"x"}],"groups":[{"id":"g1"}],"items":[{"id":"i2","group_id":"groups^g1^nohook"}]}'
# -> 0 <role^name>: treedb opened: 'treedb_seeded'
#    WARNING "initial_load: topic not found in treedb"   (topic_name: nope)
#    WARNING "initial_load: bad parent ref"              (why: its hook is not a hook of that topic that links the seed's topic)
# a stop and a start of the service treedb_seeded: the same two WARNINGs again
# the same initial_load in an open-treedb of the yuno's C code: the same two lines as ERRORs, with a stack
```

**`create-topic` from outside** checks a NEW topic as a topic of a peer's
schema is (the treedb's own checks, a name the store keeps, the store, a
topic of another database of the store, the names that must fit, a
`topic_version` past 2147483647), and its `file` columns against the hooks
that the `__assets__` of the open treedb already has. A topic the treedb
has is answered as it is, before any of these. **From the yuno's C code
none of them runs**: the command goes as it went before 7.27.0, straight to
[`treedb_create_topic()`](<#treedb_create_topic>), which judges the topic
and logs what it refuses as an ERROR. A name longer than `NAME_MAX` is one of
them: the ERROR *"Topic refused: bad name"*, and the tranger is never reached.
Only a NEW topic is refused there for its pkey2s and
the length of its list ids (see `treedb_create_topic()`).

```bash
command-yuno id=<id> service=treedbs command=create-topic treedb_name=treedb_x topic_name=.blobs cols='{"id":{"header":"Id","type":"string","flag":["persistent"]}}'
# -> -1 <role^name>: cannot create topic '.blobs' in treedb 'treedb_x': a name starting with '.' is a hidden file of the store
command-yuno id=<id> service=treedbs command=create-topic treedb_name=treedb_x topic_name=notes pkey2s=id cols='{"id":{"header":"Id","type":"string","flag":["persistent"]}}'
# -> -1 <role^name>: cannot create topic 'notes' in treedb 'treedb_x': a pkey2 cannot be the pkey 'id'
command-yuno id=<id> service=treedbs command=create-topic treedb_name=treedb_x topic_name=notes topic_version=2147483648 cols='{"id":{"header":"Id","type":"string","flag":["persistent"]}}'
# -> -1 <role^name>: cannot create topic 'notes' in treedb 'treedb_x': a topic_version that is not an integer from 0 to 2147483647
```

```C
/*  the yuno's code: no __username__, treedb_create_topic() judges it  */
json_t *jn_resp = gobj_command(gobj_treedbs, "create-topic",
    json_pack("{s:s, s:s, s:{s:{s:s, s:s, s:[s]}}}",
        "treedb_name", "treedb_x",
        "topic_name", "notes",
        "cols", "id", "header", "Id", "type", "string", "flag", "persistent"
    ),
    gobj
);
/*  the same with a topic_name of 300 bytes: the ERROR "Topic refused: bad
 *  name" (why: "the topic name breaks the name rule (empty, '.', '..', '/',
 *  '`', or longer than NAME_MAX)"), nothing on disk, and jn_resp is
 *  -1 "<role^name>: cannot create topic '<name>' in treedb 'treedb_x' (see the log)"  */
```

(c-treedb-foreign-topic)=
**A topic of another database.** The store of a treedb is the tranger of
other databases too: the `db_history` yunos and the MQTT broker open a msg2db
`msg2db_alarms` on the tranger of their treedb, so the store
`treedb_myapp/` holds the topic `alarms/` and the file
`msg2db_alarms.msg2db_schema.json` beside the topics of the treedb. Adopted
by the treedb, such a topic was the treedb's: its records were loaded as
nodes and written by `C_NODE`, a higher `topic_version` rewrote its
`topic_cols.json` and `topic_var.json` under the msg2db (which never wrote
them back: its own version is lower), and a `delete-topic` took the
directory and every record. So a PEER's new topic is refused when ANOTHER
database of the store says, positively, that the topic is its own (new after
7.26.9):

| Evidence | `why` |
|---|---|
| a msg2db open on the treedb's tranger holds the topic | *"a topic of a msg2db open on the store of the treedb: it is the msg2db's"* |
| another treedb open on the same tranger holds it | *"a topic of another treedb open on the store of the treedb: it is that treedb's"* |
| a `<msg2db>.msg2db_schema.json` in the store names it (written by `msg2db_open_db()`, the msg2db closed too, and whether its directory is there or not) | *"a topic the schema file of a msg2db in the store of the treedb names: it is the msg2db's"* |
| another treedb's `<treedb>.treedb_schema.json`, or a one-topic `<treedb>-<topic>.treedb_schema.json`, names it | *"a topic the schema file of another treedb in the store of the treedb names: it is that treedb's"* |

It is asked of a peer's `create-topic`, of each topic of a peer's
`open-treedb` schema, and of each topic of a draft that a peer's
`save-schema` or `apply-schema` publishes. A peer's `delete-topic` asks the
same evidence (see `delete-topic` above). A topic the treedb holds now is
its own. A directory that no other database names is taken as it always was:
a topic the treedb had and DROPPED returns with its records (nothing
keeps the name of a dropped topic), a topic a `create-topic` made and nobody
published, a plain topic of a `C_TRANGER`. A schema file left behind by a
msg2db that is gone still names its topics: only a C caller, or removing
the file, gets past it. A C caller is asked none of this, as before.

```bash
# db_history: the msg2db `msg2db_alarms` is open on the tranger of treedb_myapp
command-yuno id=<db_history> service=treedbs command=create-topic treedb_name=treedb_myapp topic_name=alarms topic_version=2 cols='{"id":{"header":"Id","type":"string","flag":["persistent"]}}'
# -> -1 <role^name>: cannot create topic 'alarms' in treedb 'treedb_myapp': a topic of a msg2db open on the store of the treedb: it is the msg2db's

# a peer's own treedb: opened with the topics items and x, closed (force=1),
# opened with items only, closed; opened again with items and x:
command-yuno id=<id> service=treedbs command=open-treedb treedb_name=treedb_p treedb_schema='{"id":"treedb_p","schema_version":3,"topics":[<items>,<x>]}'
# -> 0 <role^name>: treedb opened: 'treedb_p'      (x is back, with the records it had)
```

**The MQTT broker opens its treedb as C code.** It held the yuno's
`__username__` in the kw of its own `open-treedb` and `close-treedb`, which
made them a peer's (its `impose_c_schema` was refused). It holds it as an
attribute now, as the agent and the controlcenter do, and its permission is
asked with it (see [`mqtt_broker`](#mqtt-broker-treedb-user)).

---

(gclass-c-node)=
## C_NODE

Node resource interface for TreeDB — full CRUD and graph operations on
tree nodes with linking, snapshots, and import/export.

Over a tranger that is not the master, `C_NODE` is a read-only replica. From
7.34.57 on, it follows the master while it runs, and publishes the same
events for each change that it hears. See
[A replica follows its master](#treedb-replica-follows).

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `tranger` | `pointer` | The tranger the treedb lives on. Set by the host. |
| `treedb_name` | `string` | Treedb name. |
| `treedb_schema` | `json` | The schema from C (the literal), handed to `treedb_open_db()`. It is installed over the schema FILE on disk only when it is newer (with `impose_c_schema`, whenever its version differs). Otherwise the treedb runs its file. It is never opened from `__system__`: `__system__` is where `C_TREEDB` projects the schema to be EDITED, and an edit reaches the file only through `save-schema` + `apply-schema`. `export-db` names its file with this schema's `schema_version`. |
| `initial_load` | `json` | Seed records, created if missing and marked immutable: `{"<topic>": [<record>, ...]}`, each record with its `id`, a string, and the parent refs (`topic^id^hook`) of the links it declares. What a seed gets wrong -- a topic the treedb has not, seeds of a topic that are not a list, a record without its string `id`, a parent ref that is not three parts, names a topic that is not of the treedb or a hook that does not take the seed's topic, a parent that is not there -- is logged by `C_NODE` and the seed (or the link) is left out: an ERROR with a stack, and a WARNING inside the window of a peer's data ([`treedb_set_peer_data()`](<#treedb_set_peer_data>)), which is open around the seeds of an external `open-treedb` (see `peer_initial_load`). Up to 7.26.9 every such fault was an ERROR, and a ref was handed to `decode_parent_ref()`, `treedb_get_node()` and `treedb_link_nodes()` before it was asked, each one an ERROR of its own. Example: `{"departments": [{"id": "direction", "name": "Direction"}], "users": [{"id": "admin", "departments": ["departments^direction^users"]}]}`. |
| `peer_initial_load` | `bool` | `SDF_RD`, default `0`: `initial_load` is a peer's data. Set by `C_TREEDB` for an `open-treedb` from outside (its kw carries `__username__`). A yuno does not set it. `C_NODE` applies the seeds at every start of the service (its `mt_start`: the start of the open, and any later `gobj_stop()` + `gobj_start()` of it, and a `pause-yuno` + `play-yuno` is one only when the yuno's lifecycle stops and starts the service), and with it on it applies them inside the window of a peer's data, so what they get wrong is a WARNING at every start, not only at the open (new after 7.26.9). The treedb itself is opened outside that window: a store that does not open is an ERROR. |
| `with_link_events` | `bool` | Default `1` since 7.26.0 (`0` up to 7.25.22). A link/unlink publishes `EV_TREEDB_NODE_LINKED` / `UNLINKED` instead of the parent's `EV_TREEDB_NODE_UPDATED`, which collapses the whole parent (every child id) on every link. A gobj subscribed to EVERY event of the service, or the parent of a pure-child `C_NODE`, receives the two and must declare them. Set by `C_TREEDB` (or `C_AUTHZ`) at open, and changed at run time with `set-link-events`. Written while the treedb is not open (before its open, or after an open that failed), it changes nothing then and logs nothing: the open reads it. |
| `impose_c_schema` | `bool` | Open with `treedb_schema` over a newer schema on disk too (`treedb_open_db()` option `"impose"`). Set by `C_TREEDB`. |
| `files_max_size` | `integer` | Largest file a `file` column accepts. Default 128 MB. A **memory** limit as much as a policy one — see *File columns* below. |
| `files_content_types` | `json` | Mime types a `file` column can hold, checked on the **bytes**. The default carries images, PDF, video and audio. `image/svg+xml` is **not** in it on purpose (an SVG served from the app's own origin runs script). A column narrows the list, never widens it. |
| `import_root` | `string` | Root that `import-assets` is confined to. Empty: `import-assets` is refused. |

### Commands

| Command | Description |
|---------|-------------|
| `create-node` / `update-node` / `delete-node` | CRUD operations on nodes. A record with `file` columns carries its bytes **beside** the record, in `__files__` — see below. `delete-node` takes two options that are NOT the same thing: `force` unlinks the children (each child is saved, then the node is deleted: after a stop in the middle the node is still there with fewer children, and the same command finishes the work), and `ignore_snaps` deletes a node a snapshot still holds (and so breaks that snap's rollback). Since after 7.24.1 `force` no longer implies `ignore_snaps`. `ignore_snaps` erases records a snapshot froze, so it asks `create` (what `shoot-snap` asks) besides `delete` (after 7.25.3). In a topic with `pkey2s`, a record that has the value of a secondary key deletes that instance only, but the value of the primary instance deletes the node with all of them. When there is no instance with that value, nothing is deleted and the answer is `-1` (7.45.0+). Before, the node was deleted with all its instances. Example: `ycommand -c 'command-yuno id=<id> service=<treedb> command=delete-node topic_name=items record={"id":"item1"} options={"force":1}'`. The comments name the yuno (new after 7.25.4): `<role^name>: Node update! 'item1' of topic 'items'`, `<role^name>: Node deleted, 'item1' of topic 'items'`. |
| `import-assets` | Turn a directory already on this node into N assets of `__assets__`: one command, no bytes on the wire. Confined to `import_root`. It creates index nodes, links nothing, and **answers the map `path -> id`** so the loader can link what it imported. `dry_run=1` says what a real run takes. The confinement is resolved, not only spelled: a `source_dir` with `..`, or one that resolves out of `import_root` through a symlink, is refused. |
| `gc-assets` | Delete the assets that **no live node and no snapshot** links: row and bytes. Never automatic: `delete-node force=1` unlinks children rather than deleting them, so an unlinked asset is a normal intermediate state of a bulk operation. `dry_run=1` lists what a real run takes. It sweeps too the blobs of the store that NO row names (what an interrupted write leaves). **Its `data` is the report of `treedb_gc_files2()`** (new after 7.25.4, and BREAKING: 7.25.4 answered the list of ids taken): `{"dry_run": false, "assets": ["<id>", ...], "blobs": ["<id>", ...]}`, answered `0` with *"\<role^name>: deleted 1 orphan asset(s) and 0 blob(s) no row names"*. **A refused gc still says what it swept**: while a snap is active in any treedb of the tranger (the nodes in memory are the snap's photo, not the live links), or when what the snapshots hold cannot be read whole, or when a topic that links assets (or `__assets__`) did not load whole, or when a topic of the store with a `file` column is open in no treedb (7.45.0+), the asset rows are left untouched and the blobs no row names are swept all the same (no link nor snapshot can lead to them). The answer is `-1`, `data.refused` carries the reason, `data.assets` is `[]`, `data.blobs` lists what was taken: *"\<role^name>: gc refused: a snap is active, the nodes in memory are its photo and not the live links (deactivate it first); the asset rows are untouched, deleted 1 blob(s) no row names"*. When the blobs cannot be swept either, `data.blobs_refused` says why. `command-yuno id=<id> service=<treedb> command=gc-assets dry_run=1` |
| `node` / `nodes` | Retrieve one node / list a topic's nodes (with filters). |
| `instances` | List node instances. |
| `link-nodes` / `unlink-nodes` | Manage parent-child relationships: `command-yuno id=<id> service=<treedb> command=link-nodes parent_ref=items^item00^children child_ref=items^item01` answers `0: <role^name>: Nodes linked, 'items^item01' to 'items^item00^children'`, and a refused one `-1: <role^name>: cannot link 'items^item01' to 'items^item00^children' (see the log)`. **The child ref is split at its FIRST `^`**: the topic is before it (a topic name has no `^`), the id is ALL the rest, up to `RECORD_KEY_VALUE_MAX - 1` (255) bytes. A child id is never written into a ref (only the child's fkey is, naming its parent), so a topic without hooks can hold an id with `^` or of 255 bytes -- an MQTT client id -- and the treedb lists it as it is: `child_ref=users^client^7` links the user `client^7` (new after 7.25.4: the child ref had to have exactly one `^` and an id shorter than 255 bytes, so it was possible to list such a child, but never to link or unlink it by name). The parent ref stays `parent_topic_name^parent_id^hook_name`, exactly three parts: a parent's id is written into its children's fkeys and cannot hold `^`. A child ref with no `^`, or an empty topic or id, answers `-1: <role^name>: Wrong child ref` and logs *"Wrong child reference: must be \"child_topic_name^child_id\"..."*. On a REPLICA both answer `-1` READ-ONLY, **also for a pair that is already linked** (new after 7.25.4, and in 7.25.4 the treedb found the pair linked, wrote nothing and answered `0`): on a replica every write is refused, one that has nothing to change included, because whether it has anything to change is read from the replica's memory, which lags the master's disk. A C caller of `gobj_link_nodes()` / `gobj_unlink_nodes()` on a replica gets `-1` and the log line *"Cannot link nodes on a READ-ONLY replica"*. |
| `parents` / `children` | Navigate the graph. |
| `hooks` / `links` | Inspect hook and fkey relationships. |
| `jtree` | Get a node's full subtree as JSON, by a hook (a self hook makes a tree): each child whole, with its `__path__`, in the `hook` -- or in `rename_hook` (`data` for Webix), the hook then left out. Each child appears once (up to 7.25.22, without `rename_hook`, after the refs the hook already held: twice). Example: `ycommand -c 'command-yuno id=<id> service=<treedb> command=jtree topic_name=departments node_id=top hook=departments'`. The tree holds 1000 levels of nodes below its root: a node at that level stays a leaf, with one WARNING for the whole tree, *"Tree too deep, cut: the nodes of its last level stay leaves"* (`hook`, `topic_name`, `node`). A level of nodes is two levels of json and no json deeper than 2048 can be written, so a deeper tree was one no answer carried. And up to 7.33.0 the walk was a recursion with no limit, which ended the yuno on a chain of some 12000 nodes (a SIGSEGV), as `children` with `recursive` did at some 15000. `children` with `recursive` answers a flat list and has no limit of depth: it is a loop now. |
| `shoot-snap` / `activate-snap` / `deactivate-snap` | Snapshot management. `shoot-snap` answers `-1` when a record cannot take the tag of the snap, and that snap does not exist (7.45.0+, see [`treedb_shoot_snap()`](#treedb_shoot_snap)). `deactivate-snap` answers `-1` when the save of the active snap fails: the snap is still ACTIVE on disk and the next start loads it (after 7.25.3, and before it answered *"Snap deactivated"*). Its success is `<role^name>: Snap deactivated, treedb '<treedb>'`. `activate-snap` answers a snap that does not exist itself, `-1 <role^name>: snap not found: 's9'`, and any other failure as `cannot activate snap 's9' (see the log)` (new after 7.25.4, and 7.25.4 quoted the process-wide last error message, whoever wrote it). When the new snap cannot be saved active, the old one is saved active again (*"Cannot activate snap, the one active before is active again"*). |
| `snaps` / `snap-content` | Inspect snapshots. `snap-content name=<tag>` (or `id=<n>`) says WHICH records the snap tags, one row per record with its `key`, its `instance` (the values of the pkey2s of its topic, joined with `^`) and its metadata, not its content. `with_file=1` adds the path of the file of each record, where `offset` and `size` are. `snap-content name=<tag> topic_name=users` gives the content of one topic. Only the topics of ITS treedb: a topic of the tranger that is not a topic of the treedb (another treedb's, or a plain topic) is refused, `-1` *"\<role^name>: Topic not found in treedb 'treedb_x': 'other_topic'"*, and the overview does not count it (a snap id is the treedb's: another treedb tags its records with the same numbers). In 7.25.4 and before it read any topic of the tranger. See [YUNO_LIFECYCLE.md](../../../../yunos/c/yuno_agent/YUNO_LIFECYCLE.md) §6.7. |
| `remove-snap` | `remove-snap name=<tag>` removes a snap: it cannot be activated any more, and what it held can be deleted. Its records stay on disk with their tag, which nothing honours, and no disk is freed. A snap id is never reused. Refused while the snap is active or the treedb is loaded from it. |
| `import-db` / `export-db` | Bulk import/export. `import-db content64=<base64 of {"topic": [record, ...], ...}> if-resource-exists=abort\|skip\|overwrite` creates each record, then links them all (`update-node` with `autolink`). Its `data` counts what happened: `{"added": 1, "ignored": 2, "overwrite": 0, "failure": 0, "abort": 0, "link failure": 0, "errores": {"node exists": 2}}`. **`errores` counts the refused creates by their cause** (new after 7.25.4): `"node exists"`, or `"cannot create the node (see the log)"`. A create refused for another cause than an existing node is a `failure` in every mode, and stops the import in `abort` mode. 7.25.4 keyed `errores` on the process-wide last error message, which names the id (one key per record) or an older, unrelated error. **A link it cannot make is a `link failure`**: the record names a parent that does not exist, the record is saved without that link, and the treedb logs the cause (*"fkey reference: parent node not found"*). In 7.25.4 the update answered the node and it was counted a success. **An import that aborts, or has a `failure` or a `link failure`, answers `-1`**: `-1 <role^name>: import-db incomplete: 1 added, 0 overwritten, 0 ignored, 0 failed, 1 link failure(s) (see the log)`, or `import-db ABORTED: ...`. A clean one answers `0 <role^name>: import-db: 1 added, 0 overwritten, 2 ignored` (`ignored` records, in `skip` mode, are no failure). In 7.25.4 every import answered `0` with no comment. **A `content64` that is not json** is the peer's doing: `-1` *"\<role^name>: Bad json in content64"*, and ONE WARNING that names the peer the command came from, with the parser's error and at most 256 bytes of it, for example `{"msgset": "Protocol", "msg": "frame is not json", "peername": "10.0.0.7:52144", "error": "unexpected token near end of file", "position": 18, "len": 18}` (in 7.25.4 and before an ERROR with a stack trace and a dump of the whole buffer, naming no peer). The export is written in a file of its own (`.export-db.<pid>.new`), which takes the name when it is whole: when the write fails, or a topic cannot be listed, the answer is `-1` and the export that was there stays (up to 7.44.5 `overwrite=1` wrote over it, and left out with no error a topic that it did not list). `export-db` with no `filename` writes `<treedb>-<schema_version>-<YYYY-MM-DD>.trdb.json` under the realm's `temp/`, for example `treedb_x-3-2026-09-24.trdb.json` (the version is read as a number, and read as a string an integer `schema_version` logged an ERROR and was left out of the name), and answers `-1` when the file cannot be written (it answered `0`). A `filename` gets `.trdb.json` after it, and one that does not fit in a file name with it (245 bytes or more) is refused, `-1` *"\<role^name>: Filename too long: with '.trdb.json' it is longer than 254 bytes"*: up to 7.33.0 the name was cut at 254 bytes and the file written under it. `export-db filename=backup1` writes `backup1.trdb.json`. The file has no value of a column flagged `hidden`, and the answer names them in `hidden_columns` ([a null in a hidden column](<#c-node-hidden-null>)). |
| `treedbs` / `topics` | List the treedbs of the tranger / the topics of a treedb. |
| `treedb-info` | The name of the treedb, its `schema_version`, if it is `master`, and its topics. With `treedb_name=<other>` it answers for another treedb of the yuno, as `topics` does: the service with that name answers when the treedb is of another tranger (up to 7.44.5: version `0`, no topics and an ERROR). Example: `ycommand -c 'command-yuno id=<id> service=<treedb> command=treedb-info'`. |
| `desc` / `descs` | Describe one topic's schema / every topic's. |
| `set-link-events` | Show (no `set`) or change (`set=1` / `set=0`, and `set` is `DTP_JSON` since 7.27.0, a parameter the handler reads in more than one shape: a number, a boolean or their text -- `set=1`, `set=true`, `{"set": "0"}` from a SPA -- and `""` or no `set` shows) which events a link and an unlink publish, on the open treedb and at once: `1` publishes `EV_TREEDB_NODE_LINKED` / `UNLINKED` with the relationship (`hook_name`, `parent_topic_name`, `parent_id`, `child_topic_name`, `child_id`), `0` the parent's `EV_TREEDB_NODE_UPDATED` (what the v1 SPAs read). Either/or for every subscriber of the treedb. Needs the permission `update`. Not persistent: the next start takes the configured `with_link_events` again. Example: `ycommand -c 'command-yuno id=<id> service=<treedb> command=set-link-events set=1'`. |
| `print-tranger` | Dump the tranger the treedb lives on as bounded JSON, as `C_TRANGER`'s `print-tranger` does ([`tranger2_view_json()`](#tranger2_view_json)). Not `expanded`, it answers the keys of the value with each dict or list under them collapsed. With `expanded=1`, the containers bigger than `lists_limit` and `dicts_limit` are collapsed. A cycle of two hooks (`a.subteams` holds `b`, `b.leads` holds `a`: the treedb accepts it) answers collapsed where it comes again under itself: `` print-tranger path=treedbs`treedb_x`teams expanded=1 `` answers, where up to 7.31.29 the yuno died. Pass `path=` (backtick-delimited, `kw_find_path` style, arrays by numeric index) to lazily drill into one subtree. This is what feeds the gui_treedb "Raw JSON" viewer. The path is walked as `C_TRANGER`'s `print-tranger` walks it ([`kw_find_path()`](<#kw_find_path>), a loop): a value that is not a dict or a list at its end is answered as it is (`path=directory` answers the directory, a string, and up to 7.26.9 an ERROR of `kw_collapse()`), and a path that names nothing -- whatever its length, or a segment under a value that is not a dict or a list (`` path=directory`x ``) -- answers `-1` *"\<role^name>: path not found: '\<path>'"* and logs nothing (up to 7.26.9 ERRORs of `kw_find_path()`: *"buffer too small"*, *"kw must be list or dict"*). An address of the process shows as `"<pointer>"`, as in `C_TRANGER`'s. |

**An option is a boolean** (or a number, or its text). One that is a dict or a
list is left out, with one WARNING for the command, *"An option of a command is
a dict or a list: left out"*. Up to 7.44.5 each node of the answer logged an
ERROR with a stack for it:

```bash
nodes topic_name=users options={"only_id":true}     # the ids
nodes topic_name=users options={"only_id":{}}       # as with no option, and the WARNING
```

**Every comment starts with the yuno that answers** (`<role^name>: `), and a
failure says its own cause and points at the log: `create-node` answers
`<role^name>: Node created, 'item01' of topic 'items'` or `<role^name>: cannot
create the node of topic 'items' (see the log)`. `shoot-snap`, `snap-content`,
`nodes`, `instances`, `parents`, `children`, `jtree`, `desc`, `links`, `hooks`,
`topics` and `import-assets` the same (new after 7.25.4). In 7.25.4 they
answered `gobj_log_last_message()`, the process-global buffer of the last ERROR
of anybody -- a stale or unrelated cause -- and most answers carried no yuno.
The exception is the refusal of a permission, *"No permission to '\<perm>' in
service '\<treedb>'"*, which names its service. `instances` answers `-1` when it
cannot list (it answered `0`). The test walks C_NODE's command table
(`tests/c/c_node_authz`), so a command added with a bare comment fails it.
The log says its own cause too: an update of a node that does not exist, with
`create` and a create the library refuses, logs the library's error and then
*"Cannot update node: it does not exist and it cannot be created (see the
previous log)"* (new after 7.25.4, and 7.25.4 logged the last message again as its
own).

### Permissions

Every command that reads or writes the treedb asks for a permission, inside
the command, with or without the global `enable_command_authz` gate. It
matters only in a yuno with an authz checker (`C_AUTHZ`).

| Permission | Commands |
|---|---|
| `read` | `nodes`, `node`, `instances`, `pkey2s`, `parents`, `children`, `jtree`, `hooks`, `links`, `snaps`, `snap-content`, `print-tranger`, `treedbs`, `treedb-info`, `topics`, `desc`, `descs`, `system-schema`, `schema-file`, `set-link-events` (shown, no `set`) |
| `create` | `create-node`, `import-assets`, `shoot-snap` |
| `update` | `update-node`, `link-nodes`, `unlink-nodes`, `set-link-events` (changed), `trace`, `activate-snap`, `deactivate-snap` |
| `delete` | `delete-node`, `gc-assets` |
| `read` and `create` | `export-db` (it writes a file on the node) |
| `create` and `update` | `import-db` |
| `delete` and `create` | `delete-node` with `options.ignore_snaps=1`, `delete-node` on `__snaps__`, `remove-snap` |

`delete-node` with `force` unlinks the children of the node, and saves each one. It asks only
for `delete` on the node, and not for `update` on the children: who can delete a node can
take it out of its links.

**A column flagged `hidden` is not read with `read`.** A view answers
`null` for it (the `credentials` of a user of `treedb_authzs`), and the
commands keep it so:

| What a caller sends | Answer |
|---|---|
| `show_hidden` in the `options` of `node`, `nodes`, `instances`, `children`, `jtree` or `create-node`, without `update` | `-403` *"No permission to 'update' in service '\<service>': the option 'show_hidden' asks for it"*. With `update`, the hidden columns come with their values |
| a `filter` that reads a hidden column, in `nodes`, `instances`, `children` or `jtree`: its name, a path into it, in a list of filters or in a `__filter__` | `-1` *"\<role^name>: The filter reads a hidden column of topic '\<topic>': '\<key>'"*, and the WARNING *"filter on a hidden column, refused"*. To everybody: a filter matches by equality, so it tells what the view masks. In `children` and `jtree` the filter is matched as paths on each child, hooks included (`` hook`<id>`column `` reads another node), so any segment of a key and any nested key that names a hidden column of any topic of the treedb refuses it |
| `snap-content topic_name=<topic>` | the hidden columns of each record as `null` |
| `print-tranger` | the hidden columns as `null` in every node it shows, of any treedb of the tranger. A path that ends in one answers `null`. A path below one, *"path not found"* |

```bash
nodes topic_name=users options={"show_hidden":true}     # asks `update`; with `read` only: -403
nodes topic_name=users filter={"credentials":"x"}       # -1, to everybody
children topic_name=roles node_id=root hook=roles filter={"users`alice`credentials`0`type":"password"}   # -1 too
print-tranger path=treedbs`treedb_authzs`users`id`alice`credentials     # null
```

Up to 7.33.0 the option was handed to the view as it came, the filter
matched, and `snap-content` and `print-tranger` answered the columns as
stored: `read` read every hidden column. C code is not asked
(`gobj_get_node()` with `show_hidden` answers them). `export-db` and the
`EV_TREEDB_NODE_*` events carry views: hidden columns are `null` there.
Test: `tests/c/c_node_hidden`.

(c-node-hidden-null)=
**A `null` in a hidden column is no value (7.45.0+).** A client that reads a
record gets `null` in its hidden columns. If it sends the whole record back, the
`null` changes nothing: the column keeps its value. This is true for
`update-node`, with and without `autolink`, and for `import-db` with
`if-resource-exists=overwrite`. In a create the `null` is as an absent field.
Up to 7.44.5 the `null` was saved: an export of `treedb_authzs` imported over
the same store left its users with no password. To empty a hidden column, send
an empty value of its type:

```bash
update-node topic_name=users record={"id":"alice","credentials":null}   # keeps the credentials
update-node topic_name=users record={"id":"alice","credentials":{}}     # removes them
```

An export is not a full copy of a treedb with hidden columns. `export-db`
answers which values its file does not have:

```json
{
    "comment": "db_accounts^main: Treedb exported ok, without the values of its hidden columns (see hidden_columns)",
    "data": {"hidden_columns": {"accounts": ["secret", "payload"]}}
}
```

An import of that file in an empty store creates the records with no value in
those columns.

(c-node-yuno-columns)=
**A column that only the yuno writes (7.45.0+).** Some columns are neither
saved nor for a client to write: their flags have no `persistent`, `writable`,
`required`, `hook`, `fkey`, `file` nor `rowid`. The yuno keeps in them what it
knows of the node now, for example the `yuno_running` of a yuno of the agent or
the `__sessions` of a user of `treedb_authzs`. What a client says of such a
column in `create-node`, `update-node` (its option `volatil` too) or `import-db`
is left out, with no error. C code writes it with
[`gobj_update_node()`](<#gobj_update_node>). Up to 7.44.5 the client's value
was taken. If a client must write a column that is not saved, flag it
`writable`:

```c
'live': {                       /*  only the yuno writes it  */
    'header': 'Live',
    'type': 'integer',
    'flag': []
},
'note': {                       /*  in memory only, a client writes it  */
    'header': 'Note',
    'type': 'string',
    'flag': ['writable']
}
```

**`__snaps__` is written by the snap commands only.** A row of `__snaps__`
is the state of the treedb, not data: its `id` is the tag of the records
the snap froze (16 bits of each record), and its `active` says which records
the next open loads. So the node commands refuse it, to every caller and
after the permission:

| What a caller sends | Answer |
|---|---|
| `create-node` or `update-node` with `topic_name=__snaps__` | `-1` *"\<role^name>: Topic '__snaps__' is written by the snap commands only (shoot-snap, activate-snap, deactivate-snap, remove-snap)"*, and the WARNING *"__snaps__ is written by the snap commands only, refused"* |
| `import-db` with a `__snaps__` key in its content | that topic is refused with the same WARNING and counted in `errores` (`"__snaps__ is written by the snap commands only": 1`). In the default mode the import stops there. `export-db` does not write the topic |
| `delete-node` with `topic_name=__snaps__` | it removes the snap by its id, as `remove-snap` does by its name: it asks `create` besides `delete`, and it is refused while the snap is active or the treedb is loaded from it, `-1` *"\<role^name>: cannot delete snap '\<name>': it is active, deactivate it first"* |

```bash
create-node topic_name=__snaps__ record={"id":"4242","name":"x","date":"x","active":true}   # -1, to everybody
update-node topic_name=__snaps__ record={"id":"1","active":true}                            # -1: use activate-snap name=<tag>
delete-node topic_name=__snaps__ record={"id":"1"}      # asks `delete` and `create`; -1 while the snap is active
remove-snap name=<tag>                                  # the same delete, by name
```

Up to 7.33.0 the three writes went through with `create` or `update` alone:
an `active` row whose tag no record carries left every topic empty at the
next start, a numeric id past 65534 made every later `shoot-snap` a critical
error (*"rowid for tag too big"*), and `delete-node` erased the active snap
with `delete` alone. C code is not asked (`gobj_delete_node()` on
`__snaps__` works as before). `__graphs__` and `__icons__` are written by
the GUIs with these commands, and stay so. Test: `tests/c/c_node_snaps`.

Only `help` and `authzs` ask nothing. `system-schema`, `trace` and the
`set-link-events` display answered anyone until after 7.24.1. The test walks
C_NODE's command table (`tests/c/c_node_authz`), so a command added without a
permission fails it.

`read` also guards the treedb's feed: the five `EV_TREEDB_NODE_*` events are
`EVF_AUTHZ_SUBSCRIBE`, and `read` carries the `__subscribe_event__` alias, so
in a yuno that sets `enable_subscription_authz` a peer needs `read` on the
treedb service to subscribe to them (new after 7.25.4, and in 7.25.4 any
authenticated user got the feed). The gate is off by default, and it goes in
the yuno's config:

```json
{
    "yuno": {
        "enable_subscription_authz": true
    }
}
```

A peer without `read` is refused and the channel stays open: ERROR *"No
permission to subscribe event"*, with `service`, `event`, `permission: read`
and `username`. See [`YUNO_AUTH.md`](../../../../yunos/c/yuno_agent/YUNO_AUTH.md) §4.6
and the test `tests/c/c_subscription_authz`, which subscribes to a real
`C_NODE`.

`update-node` with `options.create=1` also asks for `create` when the node
does not exist yet. A refusal answers `-403`, and nothing is written.

`options.create_only=1` makes a NEW node and refuses one that exists
(*"Node already exists"*). `options.create=1` alone is an upsert, and a taken
id there is an update of the existing record. A table's +New sends
`create_only` (gobj-ui 7.23.194). Both ask for `create` when the node does
not exist: `create_only` alone used to create under `update`.

```
command-yuno id=<id> service=<treedb> command=update-node topic_name=users record='{"id":"bob","username":"Bob"}' options='{"create_only":1}'
```

An `update-node` with `autolink` whose record names a link that cannot be
made saves the record and answers **-1**: *"\<role^name>: node 'x' saved, but
some of its links were NOT changed: a link it names cannot be made, and that
column was left as it was (see the log)"*. The fkey column keeps the links it had (see
`treedb_replace_links()`), and it used to answer *"Node update!"*. The answer is
the update's own, even when a subscriber of its events updates the same service
before it answers (until 7.25.3 the nested update reset it to a success).

```
ycommand -c 'command-yuno id=<id> service=<treedb> command=delete-node topic_name=items record={"id":"item1"} options={"ignore_snaps":1}'
# -403 No permission to 'create' in service '<treedb>'   (a role with 'delete' only)
```

**A replica writes nothing, whoever asks.** The commands answer *"READ-ONLY"*
before anything is read. From C, every write method refuses before it moves
anything: `gobj_update_node()` returns `NULL` for every update but a `volatil`
one (memory only) -- the door C_AUTHZ uses for a user created from an event,
which no command guards. `gobj_link_nodes()`, `gobj_unlink_nodes()` and
`gobj_delete_node()` return `-1` and log *"Cannot link nodes / unlink nodes /
delete a node on a READ-ONLY replica"* (new after 7.25.4, and 7.25.4 moved the
links in memory first and met the refused save last). `gobj_create_node()` is
refused by `treedb_create_node()`, and shooting or activating a snap is refused by the
treedb (*"Only master can ..."*).

```C
/*  On a replica: -1, nothing moved  */
int ret = gobj_delete_node(gobj_node, "items",
    json_pack("{s:s}", "id", "item00"), json_pack("{s:b}", "force", 1), src);
```

**An autolink write that fails at its save changes nothing it wrote.**
`update-node` (or `gobj_update_node()`) with `autolink` writes the fields, the
links and the save as ONE write
([`treedb_update_node_and_links()`](#treedb_update_node_and_links)). When the
append fails (a full disk, a store gone), it answers `NULL` / `-1`. The fields
and the links go back in memory to what the disk has, and none of the events
of the write is told (`EV_TREEDB_NODE_LINKED`, `EV_TREEDB_NODE_UPDATED`):

- **create + autolink**: the create is on disk, with its ordinary fkeys EMPTY
  (a create stores none: only its `file` columns, which it links itself, and,
  for a secondary instance, the links it inherits from the primary). Its links
  are taken back, so memory and disk both have the node without them. The
  create was told (`EV_TREEDB_NODE_CREATED`), and an ERROR says what is left:
  *"Node created, but its links cannot be saved (autolink): the node stays
  without them"*.
- **update + autolink**: the node, its fields and its links are as the disk
  has them, in memory and on disk. One exception: the bytes of a `file`
  column of the record are stored BEFORE the write opens, as a write of their
  own. The blob and its `__assets__` node stay on disk, and their
  `EV_TREEDB_NODE_CREATED` (or `EV_TREEDB_NODE_UPDATED`, for a new name of
  bytes already stored) is told. The node does not link them.

In 7.25.4 this write was three calls, and a failed save took nothing back:
memory kept the fields and the links until the next reload, and
`EV_TREEDB_NODE_LINKED` was already told. Write it again once the cause is fixed:
the same `update-node` with `autolink` converges.

```C
/*  the store of `users` cannot be written (a full disk)  */
json_t *node = gobj_update_node(gobj_node, "users",
    json_pack("{s:s, s:s, s:[s]}",
        "id", "alice",
        "username", "ALICE-NEW",
        "departments", "departments^direction^users"
    ),
    json_pack("{s:b}", "autolink", 1),
    src
);
/*  node == NULL; alice keeps her old username and links, in memory as on
 *  disk; direction does not hook her; no event was published            */
```

`EV_TREEDB_UPDATE_NODE` is an input event for gobjs of the SAME yuno
(`gobj_send_event()`), with no permission asked. It is not a public event since
after 7.25.3: `C_IEVENT_CLI` delivered a public event from its peer to the
local service the event names, so the other end of an outbound session was able to
write the treedb.

Example: a user whose only role on `treedb_devices` has `"permission": "read"`
gets `nodes` and `node`, and is refused `link-nodes`:

```bash
ycommand -c 'command-yuno id=<yuno> service=treedb_devices command=link-nodes parent_ref=places^p1^devices child_ref=devices^d1'
# -403 No permission to 'update' in service 'treedb_devices'
```

(c-node-peer-data)=
### What a command names is the peer's data

A topic, a hook, a link, a parent ref or a record that a command names comes
from the peer, and a mistake in it is the peer's, not a broken contract of the
yuno. `C_NODE` refuses it **after** the permission check (a peer without the
permission learns nothing about which topics exist) with a WARNING
(`msgset: MSGSET_PARAMETER`, and a name that is not yet known to be valid is
capped at 64 bytes, never in the middle of a character) and answers `-1`.
The `gobj_*_node()` methods and the treedb keep their ERROR for the same
mistakes when the caller is C code -- including a subscriber that writes from
its `EV_TREEDB_NODE_*` handler during the command, or from the callback of an
rt list of the topic (`C_TRANGER`'s `open-rt`): the treedb publishes and
appends outside the peer's window -- because for a C caller it is a broken
contract.

| The command names | WARNING | Answer |
|---|---|---|
| a topic the treedb does not have, or one that breaks the name rule ([`tranger2_name_is_identifier()`](<#tranger2_name_is_identifier>)) | *"topic not found, refused"* | `Topic not found: '<topic>'` (`link-nodes` / `unlink-nodes`: `Topic not found`, without the name) |
| a hook / link that is not a column of the topic with that flag | *"not a column of the topic with that flag, refused"* | `link-nodes` / `unlink-nodes`: `Hook not found: '<hook>'`. `parents`, `children`, `jtree`: `cannot list the ... (see the log)` |
| a hook whose map does not take the child's topic (`link-nodes`, `unlink-nodes`) | *"the hook does not link that topic, refused"* | `Hook '<hook>' does not link topic '<topic>'` |
| a column name that breaks the rule ([`treedb_col_name_is_identifier()`](<#treedb_col_name_is_identifier>)) | `` column name breaks the name rule (empty or '`'), refused `` | as the row above |
| a parent ref that is not `topic^id^hook` | *"parent ref must be topic^id^hook, with names of the name rule; refused"* (with a `why`) | `Wrong parent ref (see the log)` |
| a record that is not a json object, whose `id` is not a string, or with a NUL in a string at any depth (`create-node`, `update-node`, `delete-node`, `import-db`, and also a `content64` that decodes to something else). A `null` id is absent: the treedb makes one (uuid, rowid, qualified) or says it is required. A frame is decoded with `JSON_ALLOW_NUL`, and C reads a string up to its NUL: up to 7.26.9 the id `"dx\u0000evil"` took the key `dx` (a create of `dx` then answered *"Node already exists"*), and an update of `g1` with the id `"g1\u0000x"` saved that id under the key `g1`, kept after a reload, with no log | *"record of a wrong shape, refused"* (with a `why`: *"the record is not a json object"*, *"the record id is not a string"*, *"a string with a NUL in it"*, ...) | `Wrong record: <why>` (up to 7.26.9: `Wrong record: a json object, with a string id`) |
| an `update-node` of a node that does not exist, without `create` | *"node not found, update refused (no 'create' option)"* | `Node not found: '<id>' of topic '<topic>'` |
| an `update-node` with `create_only` of a node that exists | *"node already exists, create_only refused"* | `Node already exists: '<id>' of topic '<topic>'` |
| `instances` by a `pkey2` that is not a secondary index of the topic (`id` names the primary one) | *"not a pkey2 of the topic, refused"* | `Not a pkey2 of topic '<topic>': '<pkey2>'` |
| a `filter` that reads a column flagged `hidden` (`nodes`, `instances`, and `children` and `jtree` by any segment of a path) | *"filter on a hidden column, refused"* | `The filter reads a hidden column of topic '<topic>': '<key>'` |
| `import-db` of a topic the treedb does not have, records that are not a list, or a record of a wrong shape | the same WARNINGs, one per topic or record | `-1` in every mode: in abort mode the import stops there (`import-db ABORTED: ...`). In `skip` and `overwrite` it goes on with the rest and answers `import-db incomplete: ...`. Each one is counted in `data.failure` and `data.errores` (`topic not found`, `wrong record: ...`) |

What only the treedb can judge -- a field required or of the wrong type, an
fkey that cannot be linked, a link that, if made, closes a cycle or links a node
to itself, an unlink of a child that does not hang from that parent, a create
of an id that exists or holds a path metacharacter, a value not in its enum,
a delete of a node a snapshot holds, a seed link that the command, if run, cuts, a
time in the topic's tkey that the md2 row of the record cannot keep -- is
logged by the
treedb (or by the method) with its own message, as a WARNING without a stack:
the command marks the record as a peer's around the call
([`treedb_set_peer_data()`](<#treedb_set_peer_data>), since SDK 7.27.0), and
answers `-1` with *"cannot ... (see the log)"*.

```
# `users` links users, not departments (SDK 7.27.0+; before it an ERROR of the treedb)
command-yuno id=<id> service=<treedb> command=link-nodes parent_ref=departments^top^users child_ref=departments^dev
# -> -1 <role^name>: Hook 'users' does not link topic 'departments'

# an update of a node that is not there: add options='{"create":1}' to make it
command-yuno id=<id> service=<treedb> command=update-node topic_name=departments record='{"id":"nosuch","name":"Nobody"}'
# -> -1 <role^name>: Node not found: 'nosuch' of topic 'departments'

# a link that closes a cycle: dev hangs from top (a WARNING of the treedb, no stack)
command-yuno id=<id> service=<treedb> command=link-nodes parent_ref=departments^dev^departments child_ref=departments^top
# -> -1 <role^name>: cannot link 'departments^top' to 'departments^dev^departments' (see the log)
```

**The time of the tkey must fit the record.** The tkey of a topic is the
`__tm__` of each record's md2 row, which keeps 44 bits
([`TRANGER2_MAX_TIME`](#timeranger2-max-time)). A topic made by a peer
(`create-topic ... topic_tkey=when`) can have a string tkey, read as a date,
and a date has no year limit: `"@99999999999999 +0000"` was a node whose
`__tm__` was not its date, cut without a word. `create-node` and
`update-node` refuse it before anything is written (new after 7.26.9), with
*"Node refused: the time of its tkey does not fit a record (negative, or past
44 bits)"* (a WARNING from a peer, and the same `gobj_create_node()` /
`gobj_update_node()` of C code is an ERROR with a stack, and is refused too).
An update that does not write the tkey keeps the time the node had, and a
link, an unlink or a snapshot of a node that already holds such a time is
not refused (see [`treedb_create_node()`](<#treedb_create_node>)). For
example, with the string tkey `when`:

```
# events: topic_tkey=when, a string column
command-yuno id=<id> service=<treedb> command=create-node topic_name=events record='{"id":"e1","when":"@99999999999999 +0000"}'
# -> -1 <role^name>: cannot create the node of topic 'events' (see the log)
command-yuno id=<id> service=<treedb> command=create-node topic_name=events record='{"id":"e2","when":"@1760000000 +0000"}'
# -> 0 <role^name>: Node created, 'e2' of topic 'events'
command-yuno id=<id> service=<treedb> command=update-node topic_name=events record='{"id":"e2","when":"@99999999999999 +0000"}'
# -> -1 <role^name>: cannot update the node of topic 'events' (see the log)
```

**A tkey the clock writes always fits.** The clock overwrites a column on
every create and every update only when it is of type `integer` and flagged
`now`: it stamps the time in seconds, and the value the caller sends is
ignored. So such a tkey is never refused. Not every topic has one: a topic
can have no tkey (`'tkey': ''`, the default of `create-topic`), and a `now`
on a column of another type stamps nothing (a `string` tkey flagged `now`
keeps the caller's text, and is checked as above). An `integer` column
flagged `time` without `now` is not one either: it gets the clock only at a
create that sends no value for it and whose column has no `default`, an
update that does not send it leaves it as it is, and a value that is sent is
kept and checked as above. A topic whose tkey the clock writes, in the form
of a C schema literal (as `users_accesses` of `treedb_authzs`):

```C
{
    'id': 'accesses',
    'pkey': 'id',
    'tkey': 'tm',
    'system_flag': 'sf_string_key',
    'topic_version': '1',
    'cols': {
        'id': {'header': 'User', 'type': 'string',  'flag': ['persistent', 'required']},
        'tm': {'header': 'Time', 'type': 'integer', 'flag': ['time', 'now', 'persistent']}
    }
}
```

```
# accesses: tm is stamped by the clock; the value sent is ignored, so it is never refused
command-yuno id=<id> service=<treedb> command=create-node topic_name=accesses record='{"id":"a1","tm":17592186044416}'
# -> 0 <role^name>: Node created, 'a1' of topic 'accesses'
```

A tkey flagged `time` without `now`, as `'born': {'header': 'Born', 'type':
'integer', 'flag': ['time', 'persistent']}` of a topic `births` with `'tkey':
'born'`, gets the clock only when the create sends nothing:

```
command-yuno id=<id> service=<treedb> command=create-node topic_name=births record='{"id":"b1"}'
# -> 0 <role^name>: Node created, 'b1' of topic 'births'      (born: the time of the create)
command-yuno id=<id> service=<treedb> command=create-node topic_name=births record='{"id":"b2","born":17592186044416}'
# -> -1 <role^name>: cannot create the node of topic 'births' (see the log)
```

With a `default` on that column, `'born': {'header': 'Born', 'type':
'integer', 'flag': ['time', 'persistent'], 'default': 0}`, the create of
`b1` stores `0`, not the clock: the default is the value the create did not
send.

(treedb-file-columns)=
### File columns: `__assets__`

A treedb node often owns something that is not JSON: a photo, a plan, a
signed pdf. Those bytes cannot go *in* the treedb: it is held in memory and
timeranger2 rewrites the whole record on every update, so if a 40 KB photo is in the treedb, it is
rewritten every time its node changes state and rides along in every
page of `nodes`. An example: 10 000 photos of 30 KB are 300 MB on disk, and
in the treedb they are ~400 MB of RAM for the life of the yuno (base64 is a third larger).

So **you mark a column `file`, and treedb gives you a pseudo-filesystem**: you
hand it a file, you get it back. The *index* lives in memory and the *content*
on disk. Design note:
[`DESIGN-treedb-files.md`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/timeranger2/DESIGN-treedb-files.md).

```
'image': {'header': 'Image', 'type': 'string', 'flag': ['fkey', 'file']}
```

- **The column is an fkey into `__assets__`**, a system topic every treedb
  creates at open next to `__snaps__` and `__graphs__` (shown in system mode
  only). Its rows are the index entries: `id` (the **sha256 of the content**),
  `content_type`, `size`, `t`, `original_name` (the only writable one),
  `uploaded_by`. Its **hooks are derived**: for every column `C` of topic `T`
  flagged `file`, `__assets__` gains `as_<T>_<C> -> {T: C}` in memory, never
  written to `topic_cols.json`. The host declares nothing but the column, and
  nothing about `__assets__` is ever versioned. The derivation **follows the
  schema at run time**: `create-topic` and `delete-topic` are live commands,
  so a topic added while the yuno runs gets its hook, and one deleted takes
  its hook — and the children it held — away with it.
- **The bytes live under the treedb**, at `<treedb dir>/.blobs/ab/cd/<sha256>.<ext>`,
  so a `cp -a` of the treedb directory carries the nodes **and** their bytes.
- **In a store with keys, a new file is encrypted** (7.46.0+), and its name is
  `<sha256>.<ext>.enc`. The files of before stay in clear, and both are read.
  When the file must be encrypted and it cannot be, for example with no keys,
  the write is refused and nothing goes to the disk. See
  [the files of a treedb](#encryption-files).
- **The bytes ride beside the record**, never inside the column, in a
  `__files__` manifest keyed by column, consumed at the door. A browser sends
  `content64`. A C caller (command or `EV_TREEDB_UPDATE_NODE` alike) puts a
  real `gbuffer` in the kw and the manifest says
  which slice is whose (`offset`, `size`). A kw holds ONE binary field, so one
  buffer carries every file of the record:

```json
{"topic_name": "items",
 "record": {"id": "item-0041",
            "image": "",
            "__files__": {"image": {"content64": "...", "original_name": "item-0041.jpg",
                                    "content_type": "image/jpeg"}}},
 "options": {"create": 1, "autolink": 1}}
```

- **Treedb re-hashes what arrives.** A client can put the sha256 in the column
  up front, ask `node` whether that asset exists and skip the bytes if it does
  (a reload of a whole inventory then sends ~0 instead of 300 MB), but the id is a claim,
  never an authority: a wrong id with good bytes is refused, and a bare id of
  an asset nobody stored is refused. A bare id of an existing asset links it.
  A column can also arrive holding the **full** reference, and then it must be
  exactly `__assets__^<id>^as_<T>_<C>` of that very column: the link is made
  by the hook the value names, so without this rule one naming another `file` column's hook
  stores the file into that other column.
- **Size and type are checked at the door, on the bytes.** The size is checked
  on the base64 before decoding. The type is *sniffed* from the first bytes
  and the declared one must agree: a png called `image/jpeg` is refused, and
  an svg called `image/png` is refused, which is the case the allowlist exists
  for. Two levels: the treedb's ceiling (`files_max_size`,
  `files_content_types`) and the column's policy, in its `properties`
  (`{'max_size': 4096, 'content_types': ['application/pdf']}`), which narrows
  the ceiling and never raises it. The ceiling itself sits **behind** the
  transport's: the message was accepted whole and parsed before treedb saw it,
  so keep `files_max_size` under the transport's `max_pkt_size`.
- **Three writes, in order**: the blob, the `__assets__` node, the host record
  with its link. Interrupted early it leaves an orphan blob or an orphan index
  node, which `gc-assets` takes, but never a link to nothing. A `create-node`
  whose `file` column cannot be linked is **undone**, so the answer never
  says yes over a record with an empty column.
- **The write path links the `file` column itself, `autolink` or not.** An
  ordinary fkey moves only through `link-nodes` or an `autolink`. A `file`
  column is edited by handing over a file, and the link is part of it:
  `create-node` and `update-node` link what the column names, `""` unlinks,
  and a column the record does not carry is left alone. The `autolink` in
  the example above is for the OTHER fkeys of the record, not for `image`.
- **A second arrival of the same bytes is an update of the asset node**, so
  the history of `__assets__` says every name a file arrived under (a manifest
  that carries no `original_name`, or the name already stored, says nothing
  new about the file and appends nothing). The blob
  is written once, and the **first** arrival names it for ever: the extension
  is part of the served path and the URL is cached for ever, so a later
  arrival that declares another member of the same container (`audio/mp4`
  for what was stored as `video/mp4`) keeps the stored `content_type` and
  says so in the log.
- **A row can come before its bytes** (an `import-db`, a `create-node` of
  `__assets__`), and then the bytes decide. When they arrive, the
  `content_type` of the row stays only if it agrees with what they are and the
  column accepts it. If not, the declared one, which passed the same
  checks, is written over it, with the size and the user, and a WARNING says it
  (7.45.0+).
- **`gc-assets` reads the snapshots, exactly.** `shoot-snap` skips every `__`
  topic, so an asset node never carries a tag and the tag guard never protects
  it: the collector walks the instances on disk of every topic with a `file`
  column and keeps what an ACTIVATION loads: per key, the newest
  instance under each existing snap's tag, and only that one (a save is
  untagged since 7.24.0, so that instance is the record the snap SHOT, and a
  node that moves on after the shot does not drag the snap's hold along). A snapshot holds bytes alive. **Deleting the snap frees them**, and
  the delete is `remove-snap name=<tag>`, or `delete-node` on its `__snaps__`
  row (the same delete, by id: `delete` and `create`, refused while the snap
  is active). A treedb with no snapshot does not walk. It also takes the
  **bytes with no row** — what an interrupted write leaves, and the `.tmp` of
  one that never reached its rename — because every other reader of the store
  goes through the rows. `.blobs` is the tranger's, so what counts as named is
  the union of every treedb's `__assets__`.
- **Deleting an asset node deletes its bytes.** Refused while a node links it,
  like any parent with children — and refused, `force` included, while a
  **snapshot** links it: `delete-node` on an `__assets__` row runs the same
  walk `gc-assets` does, because the ordinary tag guard never fires for an
  asset. `force` means "unlink the children", never "ignore what a snapshot
  needs", and no key of `options` skips the walk: the gc skips it through a
  private entry, not through anything the wire can spell. On a tranger that
  hosts more than one treedb, `__assets__` and its bytes are shared: both
  `gc-assets` and `delete-node` read every treedb's links, and an asset
  another treedb of the tranger links is refused, `force` or not. While a
  topic of the store with a `file` column is open in no treedb, its links are
  not known, and both commands refuse (7.45.0+). Open its treedb. If the topic is
  gone for good, delete it from the store. Both refuse too while a snap is
  active.
- **A `file` column must be `['fkey','file']` on a `string`**, and that is
  checked in three places: at open (fatal), by `create-topic` with the yuno
  running (the topic is refused, the answer says why), and by the write path
  (the write is refused). Without the check, a column that is `file` and not `fkey` stores
  its bytes into a column nothing links, and `gc-assets` takes them.

- ⚠️ **A non-master replica gets the index and not the bytes.** The watcher
  replicates a topic's files, so a replica has every row of `__assets__` and
  none of the `.blobs` behind them: `get-asset` answers *"asset has no bytes
  on disk"* there unless a web server in front is serving a copy of the blob
  directory. Getting the bytes to a replica is not solved — plan for it, or
  serve the assets from the master. The same holds for `export-db` /
  `import-db`: they carry the rows of `__assets__` and not the `.blobs`. A
  second upload of the same file puts the bytes in their place.

Serving the bytes to a browser is [`C_ASSETS`](#gclass-c-assets)' job.

---

(gclass-c-resource2)=
## C_RESOURCE2

Simple resource persistence — stores each resource as a flat JSON file.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `strict` | `bool` | Enable schema validation. |
| `json_desc` | `json` | Resource schema descriptor. |
| `persistent` | `bool` | Persist to disk. |
| `service` | `string` | Service name. |
| `database` | `string` | Database name. |

### Resource names

A resource of a persistent store is the file `<name>.json` of
`store/resources/<service>/<yuno role^name>/<database>/`, and its name is
usually a peer's: an MQTT gate keeps its clients by client id. A name is taken
only when it is ONE file name: no `/`, no leading `.`, no `..` anywhere in it
(`a..b` is refused too), and `<name>.json` within `NAME_MAX`. Each other name is refused with one WARNING
(*"Resource name refused: not one file name (a '/', a leading '.', '..', too
long)"*), and [`gobj_create_resource()`](#gobj_create_resource) answers NULL.
Up to 7.30.16 such a resource was made in memory, every save of it logged an
ERROR (three per connect of an MQTT client with such an id), and `.hidden`
was taken and wrote `.hidden.json`. A store of MQTT clients named by their
client id, for example:

```C
json_t *client = gobj_create_resource(gobj_mqtt_clients, "dev-0042", kw_client, 0);  // dev-0042.json
json_t *none = gobj_create_resource(gobj_mqtt_clients, ".hidden", kw_other, 0);       // NULL, a WARNING
```

At its start a persistent store loads every file at the top of its directory
that ENDS in `.json`, under its name less that last `.json`. A file of a
subdirectory is no resource (a name has no `/`, so none is saved there). A
name can hold `.json` itself, and it returns as it was saved:

```C
gobj_create_resource(gobj_mqtt_clients, "x.jsonz", kw_x, 0);         // x.jsonz.json -> "x.jsonz"
gobj_create_resource(gobj_mqtt_clients, "victim.json", kw_v, 0);     // victim.json.json -> "victim.json"
// "x.json.bak" in the directory is no resource: it is not loaded
// nor is "sub/only.json"
```

A record is a json, saved as it is less its private keys (one leading `_`, at
every depth, with `ignore_private`): a top-level `"gbuffer"` in it is data.

Up to 7.30.17 the name was cut at its FIRST `.json` and any file holding
`.json` was loaded: after a restart `x.jsonz` came back as `x`, over the
record of `x`, and `victim.json` and `victim` competed for one name by the
order of the directory. A `.json` of a subdirectory was loaded under its bare
name, and the save of a record with a top-level `"gbuffer"` took the integer
for a gbuffer (SIGSEGV).

### Resources in memory only (`volatil`)

A resource created with the option `volatil` is never written, also in a
persistent store: it lives in memory until it is deleted. Delete it with the
same option, so that the store does not look for a file it never wrote (a
`volatil` delete removes no file). A protocol keeps that way the record of a
client without a session, and deletes it when the client disconnects.

```C
json_t *rec = gobj_create_resource(store, "tmp-1", kw, json_pack("{s:b}", "volatil", 1));      // no file
gobj_delete_resource(store, "tmp-1", json_incref(rec), json_pack("{s:b}", "volatil", 1));    // no unlink
```

[`gobj_delete_resource()`](#gobj_delete_resource) takes the record it is
given (owned) and releases it. Up to 7.30.21 `C_RESOURCE2` released it only
on its error paths: a delete that succeeded leaked the reference.

---

(gclass-c-assets)=
## C_ASSETS

The way **out** of the bytes a treedb keeps for its `file` columns: a signed
URL a web server checks by itself, or the bytes inline when there is no web
server in front. Storing is treedb's ([File columns](#treedb-file-columns)):
`file` columns, `__assets__`, and the `import-assets` / `gc-assets` commands
of `C_NODE`. This gclass only publishes what is stored, and is one command.

The asset id is the **sha256 of its content**, so a served URL means the
same bytes for ever and can be cached for ever. `get-asset` takes the asset
id and nothing else, not a node plus a column. With a key by node, the same URL
can mean different bytes the moment the node is relinked.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `treedb` | `pointer` | The `C_NODE` that owns the treedb. Set by the host. It takes precedence over `treedb_service`. |
| `treedb_service` | `string` | Its service name, when the host did not build it itself. |
| `public_url` | `string` | URL prefix a web server serves the blobs from. Empty: `get-asset` answers inline. |
| `sign_secret` | `string` | Shared secret of the web server's `secure_link_md5`. Empty: `get-asset` answers inline. |
| `url_ttl` | `integer` | Seconds a signed URL stays valid. Default `900`. |

### Commands

| Command | Description |
|---------|-------------|
| `get-asset` | Return a signed URL, or the bytes inline. See below. Takes `asset_id`, **not** `id`. |

Gated by the `read` authz of the service.

**`get-asset` takes `asset_id`, not `id`.** `command-yuno` hands its whole kw
to `gobj_list_nodes()` as the filter that picks the yuno, so a parameter named
like a field of the yuno record becomes a filter on that field: an `id` of a
sha256 matches no yuno and the answer is *"Yuno not found"* — which names the
yuno and never the parameter. The bare `id` still works for a caller that
never crosses the agent.

### Two ways out to a browser, and the service picks

`get-asset` answers in one of two shapes:

```json
{"mode": "url",    "url": "/media/ab/cd/<id>.jpg?e=<expires>&s=<token>"}
{"mode": "inline", "content_type": "image/jpeg", "content64": "..."}
```

It signs a URL when `public_url` **and** `sign_secret` are both configured,
and answers inline when they are not. So the caller has **one** code path,
and a node with no web server in front of it still shows its images instead
of showing nothing.

It also answers inline for an encrypted file (7.46.0+), whatever is
configured, because a web server cannot decrypt it. The file goes whole in one
message, a third larger. So in a store with keys, keep `files_max_size` under
three quarters of `MEM_MAX_BLOCK`. When the file cannot be decrypted, the
answer is `-1` with *"asset '...' is encrypted and cannot be read"*, and the log
says the cause.

An inline answer has the bytes that the asset had when it came: the yuno
computes their sha256 again at each read, and gives nothing if it is another one
(7.46.0+). A URL has no such check, because the web server reads the file by
itself. A client that must be sure computes the sha256 of what it gets. It is
the `id` of the asset.

The signed form reproduces, byte for byte, what this nginx block hashes.
**Do not use `/assets/`**: a Vite SPA on the same vhost already owns that
prefix for its content-hashed bundles, and if you use it, the two locations fight
over it. The `alias` is the treedb's own blob directory.

```nginx
location /media/ {
    secure_link      $arg_s,$arg_e;
    secure_link_md5  "$secure_link_expires$uri <sign_secret>";
    if ($secure_link = "")  { return 403; }   # bad signature
    if ($secure_link = "0") { return 410; }   # expired
    alias <store>/<realm>/treedb_<name>/.blobs/;
    expires max;    # the name IS the hash: it can never go stale
    access_log off;
}
```

The client address is deliberately **not** in the signature: with the address there, the signature ties the
URL to one IP and breaks every phone that changes network mid-session. The
short lifetime is what limits a leaked URL.

`secure_link` needs nginx built `--with-http_secure_link_module`. Yuneta's
nginx is, but a node still running an older build must serve inline until its
web server is replaced.

`tests/c/c_assets` covers the whole round trip: a record with its bytes
beside it through `update-node`, both doors (`content64` and a `gbuffer` of
two slices), `get-asset` inline and signed, `import-assets` with hostile
paths (`..`, absolute, a symlink out of the root), `gc-assets`, and an
encrypted file with a web server configured.
