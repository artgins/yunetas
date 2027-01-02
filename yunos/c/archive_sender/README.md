# archive_sender

`archive_sender` ships the batches of a timeranger2 archive to a backup, and
then removes them. An archive is a directory where retention keeps the files
that it purges. With SDK 7.41.0 and later, it also sends the copies of the
stores of the node, and other directories, to another machine: see
[The copies of the stores](#archive-sender-copies) below. With SDK 7.42.0 and later, it also keeps a
second store in another machine some seconds behind the first one: see
[The live replicas](#archive-sender-replicas) below.

To use it:

1. Give the retention of the store an archive directory on the filesystem of
   the store (see Configuration below).
2. Run one `archive_sender` for each archive directory. Set `archive_directory`
   and `transport` in its configuration.
3. To see what waits, run `list-pending`, or read the stats `bytes_pending`
   and `oldest_pending_t`.

Retention can keep what it purges. `tranger2_archive_key_files()` does the same
purge as `tranger2_delete_key_files()`, and it leaves the purged files in a batch
of an archive directory (design: `kernel/c/timeranger2/DESIGN-retention.md`
§12). What happens to the batches is not the job of the store. It is the job of
this yuno.

```
store ──retention──> archive_directory ──archive_sender──> backup
        (tranger2_archive_key_files)        native ──> archive_keeper (another machine)
                                            rsync  ──> rsync destination
```

The node opens the connection to the backup. Nothing connects to the node, so
a sealed node can also ship.

## The archive it reads

```
<archive_directory>/
    .ready/<mark>                                   one empty file per batch
    <database>/<topic>/<key>/<upto>@<t>/            one batch per purge of a key
        <file_id>.json  <file_id>.md2  ...          the files the purge took
        topic_desc.json  topic_cols.json            the schema of the topic
        manifest.json                               what the batch holds
```

- A name that starts with `.` is not a batch. It is half built (`.new-*`), or
  it is one of the files of this yuno (`.ready/`, `.rsync.out`).
- The ready mark: when a batch is whole and its purge happened, the SDK
  writes an empty file in `.ready/`. Its name is the path of the batch, with
  `%` written `%25` and `/` written `%2F`, for example
  `events%2Fraw_events%2FDEV42%2F2026-10-01@1793164943`. The yuno watches that
  ONE directory (`C_FS`). It does not watch the tree, for two reasons: a
  `rename()` gives no fs event, and one watch for each key does not scale.
- The tree is the truth, and the mark is only a hint. When the yuno plays, it
  scans the whole tree. The scan finds a batch with no mark (a crash before the
  mark, or a mark that the SDK failed to write). The scan also runs when the
  watch lost events, and with the command `rescan`. The yuno removes a mark of
  a batch that is not there. A batch that comes while the scan runs is pending
  too (7.45.0+).
- Order: the oldest batch first (the `<t>` of its name). A batch that
  failed goes to the back of the queue. It waits `retry_period` seconds, and two times longer
  after each failure, up to one hour (7.45.0+). Thus a batch that the keeper always refuses does
  not go whole each minute. The wait ends when the link opens, and with `rescan`.
  It also ends when another batch is shipped, because then the backup takes batches. This
  occurs once for each batch: if the batch fails again, it waits its whole time.
- A configuration that is refused at the start (for example, `rsync` with no
  `rsync_destination`) gives an ERROR, and the yuno does not play. It ships nothing, and it
  does not remove a batch that is over `max_archive_bytes` (7.45.0+). The start is not
  tried again, also when the cause goes away (for example, the `output_service` was not in the configuration).
  Correct the cause, and then start the yuno again: `play-yuno` is not enough.

  ```bash
  ycommand -c 'kill-yuno id=<id>'
  ycommand -c 'run-yuno id=<id>'
  ```

- If `archive_directory` is not there, the yuno makes it, and a WARNING says it. At the first start this is correct. Later, it
  says that the disk of the archive is not mounted: the yuno starts with an empty archive in the mount point, and it ships
  nothing. Mount the disk, and start the yuno again. Up to 7.48.1 there was no log.

  ```text
  "msg": "archive_directory was not there, and now it is there and empty. If this is not the first start, is its disk mounted?"
  ```

## The two transports

`transport` selects one of them. They are equal in one point: the yuno removes
a batch here only when the backup has all of it.

### native: to an archive_keeper

The batches go to an `archive_keeper` (`yunos/c/archive_keeper/`) over the
`C_IOGATE` that `output_service` names:
`C_CHANNEL` → `C_PROT_TCP4H` → `C_TCP`, with TLS when the url is `tcps://`.
Use `tcps://` in production. With `tcp://` the sender cannot know who answers `stored`, and it
removes a batch when it gets that answer.
There is one batch in flight. Its data goes in frames of `chunk_size` bytes,
with at most `window` frames not yet acknowledged. Thus the yuno never holds a
whole file in memory.

The link is mutual TLS. The node shows its client certificate, and the keeper
takes a batch only when its `node` is the name of that certificate.

A frame is a compact json. A `data` frame adds a NUL byte and then the bytes of
the file.

| Frame | From | Fields | Answer |
|---|---|---|---|
| `begin` | sender | `node`, `batch` (`<database>/<topic>/<key>/<batch>`), `files` (`[{name, size}]`, `manifest.json` last) | `begin-ack`, or `refused` |
| `data` | sender | `batch`, `file` (index in `files`), `offset`, then NUL and the bytes. The files go in their order, each one whole before the next | `data-ack` (`offset` = the end of the bytes), or `refused` |
| `end` | sender | `batch`, `sha256` (one per file of `files`, in its order: 64 lowercase hex characters) | `stored`, when every file is whole, has its sha256, and is fsync'ed, or when the keeper already has this batch with this content. Else `refused` |
| `refused` | keeper | `batch`, `msg` | the batch fails here. The sender tries it again after `retry_period` |

```json
{"cmd": "begin", "node": "node-b", "batch": "events/raw_events/DEV42/2026-10-01@1793164943",
 "files": [{"name": "2026-10-01.json", "size": 3512018}, {"name": "2026-10-01.md2", "size": 288000},
           {"name": "topic_cols.json", "size": 612}, {"name": "topic_desc.json", "size": 455},
           {"name": "manifest.json", "size": 301}]}
{"cmd": "end", "batch": "events/raw_events/DEV42/2026-10-01@1793164943",
 "sha256": ["9f2c...", "41d0...", "e7a5...", "0b3e...", "c8f1..."]}
```

(The sha256 are 64 hex characters each, cut here.) The sender hashes each file
while it reads the file for its `data` frames (`sha256_update()` of gobj-c).
Thus the sha256 cost no additional read, but they are known only at the end.
That is why they go in the `end` and not in the `begin`.

A link that closes while a batch is in flight is not a failure of the batch.
When the link opens, the sender ships the batch again, whole. The keeper
removes what it got of it.

### rsync

`rsync_path` runs two times for each batch:

```
rsync -a --mkpath --protect-args --timeout=<rsync_timeout> <rsync_options...> --exclude=/manifest.json <batch>/ <dest>/<node>/<database>/<topic>/<key>/<batch>/
rsync -a --mkpath --protect-args --timeout=<rsync_timeout> <rsync_options...> <batch>/manifest.json   <dest>/<node>/<database>/<topic>/<key>/<batch>/
```

- `--protect-args`: the names of a batch are data (for example, a key is a
  device id). An old rsync (before 3.2.4) gives the remote path to the remote
  shell. With this flag, no shell sees the names.

- On the backup, a batch is whole when its `manifest.json` is there. rsync
  writes each file under a temporary name and renames it, and the manifest goes
  last. A reader of the backup must ignore a batch with no manifest.
- If the second run exits with 0, the yuno removes the batch here. Any other
  exit is a failure: a WARNING with the last 1 KB of the output of rsync
  (rsync writes it to `<archive_directory>/.rsync.out`).
- `rsync_destination` is any destination that rsync accepts: `user@host:dir` (ssh),
  `rsync://host/module/dir` (an rsync daemon), or a local directory.
- `--mkpath` needs rsync 3.2.3 or later at both ends (Debian 12 has 3.2.7,
  Rocky 9 has 3.2.3).
- rsync does not flush the files to the disk of the backup. If the backup loses its power some
  seconds after the second run, the batch can have damaged files there, and it is not here any
  more. With rsync 3.2.4 or later at both ends, put `"--fsync"` in `rsync_options`. It is not
  the default because an older rsync refuses it, and then nothing is shipped. The native
  transport always flushes: the keeper answers `stored` after its `fsync()`.
- The event loop polls a pidfd to watch the process. Nothing blocks, and the
  yuno continues its other work while rsync runs. A pause or a stop kills the
  rsync that is running. The yuno ships the batch again later.
- rsync over ssh needs a key, and the backup must accept it. For a node that
  is sealed, or that will be sealed, prefer `native` or an rsync daemon.

## When the backup is not there

A batch takes the disk space that its files took in the store, because they
are hard links and the store link is gone. Thus an archive that is never
shipped is a store that is never purged.

CAUTION: `archive_directory` must have only the archive. Up to 7.48.0, each directory that was four levels down was a
batch for the yuno. With a store below `archive_directory` by mistake, and `max_archive_bytes`, the yuno deleted the keys of
that store.

From 7.48.1, a directory with no `manifest.json` is not a batch: the yuno does not send it and does not delete it.
Its bytes do not count for `max_archive_bytes`, so no limit holds what is below it.
An ERROR says how many there are, and the first one. It comes again only when their number changes:

```text
"msg": "The archive has directories with no manifest.json: they are not batches, and they stay. Is there a store below archive_directory?",
"archive_directory": "/yuneta/store/archive", "directories": 312, "first": "myapp/tracks/keys/dev-17"
```

`max_archive_bytes` (0: no limit) is the limit. Above it, the yuno removes the
oldest batches WITHOUT shipping them, but never the one in flight. Each one
gets a WARNING (*"Batch removed WITHOUT being shipped: the archive is over
max_archive_bytes"*). The node stays alive, and the backup loses its oldest
part, not the newest. The stats `bytes_pending` and `oldest_pending_t` show
it before it happens.

## Configuration

| Attribute | Default | Meaning |
|---|---|---|
| `archive_directory` | — | Absolute. The `archive_directory` given to `tranger2_archive_key_files()`, with nothing else in it. The yuno makes it if it is not there. Empty, in a yuno that has a `C_COPY_SENDER` or a `C_REPLICA_SENDER`: the yuno sends no batches |
| `transport` | `native` | `native` or `rsync` |
| `node_name` | the host name | The first directory of the batches of this node in the backup. native: the `cn` (or a DNS name) of the client certificate of the node |
| `output_service` | `__output_side__` | native: the `C_IOGATE` to the keeper |
| `chunk_size` | 262144 | native: bytes of a file in one frame |
| `window` | 4 | native: data frames not yet acknowledged |
| `rsync_path` | `/usr/bin/rsync` | rsync: the program |
| `rsync_destination` | — | rsync: where the batches go |
| `rsync_options` | `[]` | rsync: more arguments, before the paths, each one a string. For example `["--fsync"]`. One that is not a string is left out, with an ERROR at the start |
| `rsync_timeout` | 300 | rsync: `--timeout`, seconds with no I/O |
| `max_archive_bytes` | 0 | Pending bytes above which the yuno drops the oldest batches. 0: no limit. Writable |
| `retry_period` | 60 | Seconds with no new try after a batch failed. The batch that failed waits two times longer after each failure, up to one hour, and the others go. Writable |

Native, in the batch configuration of the node:

```json
{
    "global": {
        "archive_sender.archive_directory": "/yuneta/store/archive",
        "archive_sender.node_name": "node-b",
        "archive_sender.max_archive_bytes": 200000000000,
        "__output_side__.__json_config_variables__": {
            "__output_url__": "tcps://backup.example.com:1999"
        }
    },
    "services": [
        {
            "name": "__output_side__",
            "gclass": "C_IOGATE",
            "autostart": false,
            "autoplay": false,
            "children": [
                {
                    "name": "output",
                    "gclass": "C_CHANNEL",
                    "children": [
                        {
                            "name": "output",
                            "gclass": "C_PROT_TCP4H",
                            "children": [
                                {
                                    "name": "output",
                                    "gclass": "C_TCP",
                                    "kw": {
                                        "url": "(^^__output_url__^^)",
                                        "crypto": {
                                            "library": "(^^__tls_library__^^)",
                                            "ssl_verify_mode": "required",
                                            "ssl_use_system_ca": true,
                                            "ssl_certificate": "/yuneta/store/certs/node-b.crt",
                                            "ssl_certificate_key": "/yuneta/store/certs/private/node-b.key"
                                        }
                                    }
                                }
                            ]
                        }
                    ]
                }
            ]
        }
    ]
}
```

The `ssl_certificate` of the `C_TCP` is the client certificate of the node,
from the CA of the nodes that the keeper trusts. Its `cn` must be the
`node_name`, because the keeper refuses the batches of another name. To make
one, see the README of archive_keeper.

rsync over ssh:

```json
{
    "global": {
        "archive_sender.archive_directory": "/yuneta/store/archive",
        "archive_sender.transport": "rsync",
        "archive_sender.rsync_destination": "backup@backup.example.com:/backups",
        "archive_sender.rsync_options": ["-e", "ssh -i /yuneta/store/certs/private/backup_key"]
    }
}
```

The archive directory must be on the filesystem of the store (the batches are
hard links). The retention of the owner of the store names the same directory. In a
store of `C_TRANGER`, it is the [`archive_directory`](#c-tranger-keep-days) of its service:

```json
"global": {
    "tranger.keep_days": {"raw_events": 90},
    "tranger.archive_directory": "/yuneta/store/archive"
}
```

## Crash safety

| Crash | What happens |
|---|---|
| Before the batch is whole (`.new-*`) | Not a batch: the next archive of the key removes it. Its purge did not happen |
| After the batch, before its mark | The scan finds it when the yuno plays |
| While shipping (native) | The keeper removes what it got when the channel closes. The sender ships the batch again |
| While shipping (rsync) | The next rsync completes the copy. A batch with no manifest at the destination is not whole |
| After the keeper said `stored`, before the removal here | The sender ships the batch again, whole. The keeper compares it with the one that it has, and answers `stored` at its `end` |
| Between the batch and the base of the store (SDK) | The purge did not happen, and retention archives the files again later. Thus the backup gets them two times. Until that purge, the first batch holds hard links to live files. A late append, a user flag, or a deleted instance changes them after the manifest of the batch. Thus the two copies can differ. Take a file id (`manifest.json`, `files`) from the batch with the latest `@<t>` |

## Commands

| Command | Does |
|---|---|
| `list-pending limit=100` | The batches waiting, the oldest first, with `t`, `bytes`, `failures`, and `next_try_s`: the seconds until its next try, 0 if it can go now |
| `rescan` | Scan the archive tree again, and ship what it finds. A batch that waits after a failure can go now, and the queue does not wait `retry_period` |

With `enable_command_authz` in the yuno, the two commands need the permission `__execute_command__`.
They did not ask for it before 7.46.0.

## Stats

`batches_pending`, `bytes_pending`, `oldest_pending_t`, `batches_shipped`,
`bytes_shipped`, `batches_failed`, `batches_dropped`, `bytes_dropped`.

## Traces

The trace levels are `batches` (found, shipped, failed, dropped, each rsync run)
and `frames` (each frame to and from the keeper):

```bash
ycommand -c 'command-yuno id=<id> service=__yuno__ command=set-gclass-trace gclass=C_ARCHIVE_SENDER set=1 level=batches'
```

(archive-sender-copies)=
## The copies of the stores

A `C_TRANGER` with a `copy_directory` makes copies of its store on the disk of
the store. `C_COPY_SENDER` sends the newest copy of each store to an
`archive_keeper` on another machine (7.41.0+). It is a second service of this
yuno, and it has its own link to the keeper.

To use it:

1. Give each store of the node a `copy_directory` and a `copy_at`. Run
   `ycommand -c 'list-stores no_copy=1'` to see the stores that have no copy.
2. On the other machine, set `copies_directory` in the `archive_keeper` (see its
   README).
3. Add the services `copy_sender` and `__copy_side__` to the configuration of
   this yuno.
4. Run `list-sources` to see what the keeper has, and what is still to go.

```json
{
    "services": [
        {
            "name": "copy_sender",
            "gclass": "C_COPY_SENDER",
            "autostart": true,
            "autoplay": true,
            "kw": {
                "node_name": "node-b",
                "copy_directories": ["/yuneta/store/copies"],
                "stores": [
                    {"name": "tr_readings", "after": "treedb_myapp"}
                ],
                "directories": [
                    {"name": "binaries", "path": "/yuneta/store/myapp/binaries",
                     "after": "treedb_myapp", "exclude": ["*.part"]},
                    {"name": "reports", "path": "/yuneta/store/myapp/reports", "at": "04:30"}
                ]
            }
        },
        {
            "name": "__copy_side__",
            "gclass": "C_IOGATE",
            "autostart": false,
            "autoplay": false,
            "children": [
                {
                    "name": "copy_output",
                    "gclass": "C_CHANNEL",
                    "children": [
                        {
                            "name": "copy_output",
                            "gclass": "C_PROT_TCP4H",
                            "children": [
                                {
                                    "name": "copy_output",
                                    "gclass": "C_TCP",
                                    "kw": {
                                        "url": "tcps://backup.example.com:1999",
                                        "crypto": {
                                            "ssl_verify_mode": "required",
                                            "ssl_use_system_ca": true,
                                            "ssl_certificate": "/yuneta/store/certs/node-b.crt",
                                            "ssl_certificate_key": "/yuneta/store/certs/private/node-b.key"
                                        }
                                    }
                                }
                            ]
                        }
                    ]
                }
            ]
        }
    ]
}
```

A yuno that has no archive leaves `archive_sender.archive_directory` empty. It
then sends only the copies.

### What it sends

- **Each store that has copies in `copy_directories`.** The sender finds them. You
  do not write their names in the configuration. A directory in there is one of a store if it has
  `store.json`, the file that `C_TRANGER` leaves with the first copy, or if it has a copy that is whole.
  The sender ignores the other ones, and it does not look inside them. If a directory of
  copies has another one inside, write the two of them in `copy_directories`.
- **Each directory of `directories`.** A directory that is not a store, for
  example the binaries that a node keeps. The keeper has versions of it.
- Only the newest copy goes, one source at a time. The keeper asks for the files
  that it does not have. A store with 10 GB that changed 5 MB sends those 5 MB.
- The sender does not remove or change a copy of the node.
- The files of keys of an encrypted store do not go. The copy has the records as
  they are on the disk of the node, encrypted. Keep the keys in another place (`export-store-key` of
  the agent): nobody can read the copy without them.

The yuno remembers nothing on the disk of what the keeper has. When it starts, it
offers the newest copy of each source, and a keeper that has it says so.

### Two stores with the same name

The keeper has one directory for each name of a node. If two directories of copies have a store
with the same name, for example `events`, only the first one goes. The second one has an ERROR
and the alert `copy_not_shipped`, whose id is the name and the directory, for example
`events (/yuneta/store/other_copies/events)`. Two `directories` with the same `name` are the same case.

Give a `prefix` to a directory of copies, and the names of its stores in the keeper begin with it:

```json
"copy_directories": [
    "/yuneta/store/copies",
    {"path": "/disk2/copies", "prefix": "disk2"}
]
```

The store `events` of the second directory is `disk2.events` in the keeper. Use that name in `stores`,
in the `after` of `directories`, and in the `expected_copies` of the keeper. If you change the prefix of a
directory that sent copies, the keeper has a new source with no copies, and the sender sends all
the files again. The copies with the old name stay until you delete them.

### When a copy goes

| Source | A copy goes |
|---|---|
| A store | When its `C_TRANGER` ends a copy. The yuno watches `<copy_directory>/.ready/` |
| A directory with `after` | When the keeper has a new copy of that store |
| A directory with `at` | Each day at that local time |

A source that failed goes again after `retry_period` seconds. The time is two times
longer after each failure, up to one hour. The other sources go on.

A link that closes is not a failure. What arrived stays in the keeper, and the rest
goes when the link opens. After a cut, the sender repeats at most some megabytes
(`window`).

If the newest copy of the node is older than the one that the keeper has, nothing goes. It occurs
when somebody deletes the last copy of the node with `delete-copy`.

### The order between two sources

The records of a store can name things that are in another place. Then a
restore needs both, and the order of the two copies is important:

- **The records name files of a directory.** Give the directory `after` with the name
  of the store. The sender makes the list of the directory only when the keeper has
  the copy of the store. Thus each file that the copy names is in the keeper too.
- **The records name records of another store.** The store that is named needs the
  later copy. Set its `copy_at` some minutes after the other one, and write the two
  names in `stores`. The sender gives a WARNING when the order is not that one. It
  sends the copy all the same.

### A plain directory

- `exclude` has patterns of names, for example `*.part`. A pattern applies to the name
  of a file or of a directory, not to its path.
- The sender does not follow symbolic links, and it does not send them. It gives a
  WARNING with their number.
- If a file changes while it goes, the sender makes a new list and starts a new
  version. The files that arrived are not sent again.
- The lists are in `<lists_directory>/<name>/`, by default the directory
  `copy_lists` of the realm of the yuno.

### When something fails

The alert `copy_not_shipped` starts when a source has a copy that waits for more than
`copy_alert_after` seconds (one day by default). It is over when the keeper has the
newest copy. `list-alerts` of the agent shows it, and the agent sends an email if it
has `alert_to`.

After a start, the yuno does not know what the keeper has. With the link closed for 10 minutes, the
sources with an old copy have the alert. With the link open, they wait for their turn. If the link closes
later, the 10 minutes start at that moment.

You can change `copy_alert_after` and `answer_timeout` while the yuno runs, and they apply at once. With
`copy_alert_after` 0, the alerts that there are end.

**A keeper that does not answer.** If the keeper says nothing for `answer_timeout` seconds (30 minutes by
default) while a copy goes, the sender leaves that copy, with the cause *"the keeper does not
answer"*. The other sources go, and the sender tries that one again later. Each try has a number, `try`, and
the sender ignores the answers of a try that is over. A keeper of an SDK before 7.41 does not know the copies
(before 7.42, the replicas). The cause then is *"the archive_keeper is of an SDK that does not take copies: update it"*,
with no wait.

A directory of `copy_directories` that is not there has an ERROR at the start. The sender takes it
when it appears.

### `list-sources`

```bash
ycommand -c 'command-yuno id=<id> service=copy_sender command=list-sources'
```

It gives one row for each source:

| Field | |
|---|---|
| `name`, `kind`, `origin`, `after` | The source, `store` or `directory`, its path, and the store that goes before |
| `state` | `stored`: the keeper has the newest copy. `sending`. `waiting`: for the link, for its turn, or for the store of `after`. `failed`: see `cause`. `no-copy`: there is no copy |
| `newest_copy_id`, `newest_t` | The newest copy in this node |
| `stored_copy_id`, `stored_t` | The last copy that the keeper said that it has, since the yuno started |
| `sending_copy_id`, `sending_since_t` | The copy that goes now, and since when |
| `files`, `bytes` | The size of the copy that goes now |
| `files_left`, `bytes_left` | The part of it that the keeper does not have |
| `since_t` | Since when a copy waits. 0: no copy waits |
| `cause` | Why the newest copy is not in the keeper |

The times are seconds of UTC, and 0 is no value. `rescan` looks for new copies, and
sends now the ones that failed.

With `enable_command_authz` in the yuno, the two commands need the permission
`__execute_command__`.

### The attributes of `C_COPY_SENDER`

| Attribute | Default | Meaning |
|---|---|---|
| `copy_directories` | `[]` | The `copy_directory` of the `C_TRANGER` of the node, absolute and of 255 bytes at most. Each one is a path, or `{"path", "prefix"}` |
| `stores` | `[]` | Only for a store that another store names: `[{"name", "after"}]` |
| `directories` | `[]` | `[{"name", "path", "after" or "at", "exclude"}]`. `after` is the name of a store, and not of another directory |
| `lists_directory` | `copy_lists` of the realm | Where the lists of `directories` are |
| `node_name` | the host name | As in `C_ARCHIVE_SENDER`: a name of the client certificate |
| `output_service` | `__copy_side__` | The `C_IOGATE` to the keeper. Not the one of the batches |
| `chunk_size` | 262144 | Bytes of a file in one frame |
| `window` | 8388608 | Bytes sent and not yet acknowledged. With 0 or less, the yuno uses 8388608 |
| `answer_timeout` | 1800 | Seconds that the keeper can be silent while a copy goes. 0: no limit. Writable |
| `retry_period` | 60 | Seconds before the first new try. Writable |
| `copy_alert_after` | 86400 | Seconds that a copy waits before the alert. 0: no alert. Writable |

Its stats are `sources`, `sources_waiting`, `copies_stored`, `copies_failed` and
`bytes_sent`. Its trace levels are `copies` and `frames`.

**Why a link of its own.** The first copy of a store can take hours. If the batches of
an archive wait behind it, `max_archive_bytes` removes the oldest ones.

The design, with the frames, is `kernel/c/timeranger2/DESIGN-store-copy.md` §7.

(archive-sender-replicas)=
## The live replicas

A replica is a second store in another machine, that follows the first one (7.42.0+). It is one or two
seconds behind. Each round of changes that arrives is one instant of the whole store, so the replica is always
a good store.

**A replica is not a copy.** If somebody deletes a key by mistake, the replica loses it two seconds later. Keep
the [copies](#archive-sender-copies) too.

To use it:

1. Give each store a `journal_directory`. Its `C_TRANGER` then writes there which files changed, each
   second (`journal_period`). The directory must exist, and it must be out of the store:

    ```json
    "global": {
        "tranger.journal_directory": "/yuneta/store/journals",
        "tranger_treedb_myapp.journal_directory": "/yuneta/store/journals"
    }
    ```

2. On the other machine, set `replicas_directory` in the `archive_keeper` (see its README).
3. Add the services `replica_sender` and `__replica_side__` to the configuration of this yuno. The second one
   is the same as `__copy_side__` above, with other names.
4. Run `list-replicated` to see how far the keeper is.

```json
{
    "name": "replica_sender",
    "gclass": "C_REPLICA_SENDER",
    "autostart": true,
    "autoplay": true,
    "kw": {
        "node_name": "node-b",
        "journal_directories": ["/yuneta/store/journals"]
    }
}
```

### How it goes

- The sender finds the stores in `journal_directories`. You do not write their names in the configuration.
- The first time, it sends all the files of the store (the base). After that, it sends only the bytes that
  changed.
- When the yuno of the store starts, its journal begins again with a new list of the files. The keeper
  compares its files with the list, and asks only for the ones that are different.
- The yuno of the store never waits. If the link is closed for a day, the sender later joins the changes of that
  day: a file that changed 1000 times goes one time.
- All the stores go by one link, and each one has its turn. A large base does not stop the changes of the other ones.
- The sender remembers nothing on the disk. The keeper says what it has.
- If the machine of the store dies, the replica does not have the writes of its last one or two seconds.
- The files of keys of an encrypted store do not go. The replica has the records encrypted. Keep the keys in another place
  (`export-store-key` of the agent).

If you change the files of a store with a program that is not its yuno, stop the yuno first. The sender waits 60 seconds
for the journal to explain a file that changed, and then it fails and says the name of the file.

**Two stores with the same name.** The keeper has one directory for each name of a node. The second store with
the same name has an ERROR and no replica. Give a `prefix` to one of the directories, as in the copies:

```json
"journal_directories": [
    "/yuneta/store/journals",
    {"path": "/disk2/journals", "prefix": "disk2"}
]
```

The store `events` of the second directory is `disk2.events` in the keeper.

### `list-replicated`

```bash
ycommand -c 'command-yuno id=<id> service=replica_sender command=list-replicated'
```

It gives one row for each store:

| Field | |
|---|---|
| `name`, `journal`, `origin` | The name in the keeper, the directory of its journal, and the directory of the store |
| `state` | `following`: only the changes go. `base`: all its files go. `waiting`: for the link, or for the journal. `failed`: see `cause`. `promoted`: another machine has the place of the store. `no-journal` |
| `epoch`, `round`, `t` | The last changes that the sender read. An epoch is one list of the files, and the rounds after it |
| `stored_epoch`, `stored_round`, `stored_t` | The last ones that the keeper has on its disk |
| `files_left`, `bytes_left` | What is between the two |
| `since_t` | Since when the keeper does not have all. 0: it has all |
| `cause` | Why it does not have all |

The times are seconds of UTC, and 0 is no value. `rescan` looks for new journals, and tries now the ones that failed.
With `enable_command_authz` in the yuno, the two commands need the permission `__execute_command__`.

### When something fails

| Alert | It starts when |
|---|---|
| `replica_behind` | The keeper does not have what the store wrote in the last `replica_alert_after` seconds. Its text has the cause |
| `replica_promoted` | The keeper says that another machine has the place of this store. What this node writes goes nowhere. Stop the yuno of the store, and read [the way back](#archive-keeper-way-back) in the README of archive_keeper |

The `C_TRANGER` of the store has another one, `journal_failed`, when it cannot write its journal.

A replica that failed is tried again after `retry_period` seconds. The time is two times longer after each
failure, up to 10 minutes. The other ones go on.

### The attributes of `C_REPLICA_SENDER`

| Attribute | Default | Meaning |
|---|---|---|
| `journal_directories` | `[]` | The `journal_directory` of the `C_TRANGER` of the node, absolute and of 255 bytes at most. Each one is a path, or `{"path", "prefix"}` |
| `node_name` | the host name | As in `C_ARCHIVE_SENDER`: a name of the client certificate |
| `output_service` | `__replica_side__` | The `C_IOGATE` to the keeper. It must be only for the replicas |
| `chunk_size` | 262144 | Bytes in one frame |
| `window` | 2097152 | Bytes sent and not yet acknowledged |
| `round_bytes` | 67108864 | Bytes after which the changes that wait go in several parts |
| `answer_timeout` | 1800 | Seconds that the keeper can be silent when it has to answer. 0: no limit. Writable |
| `retry_period` | 10 | Seconds before the first new try. Writable |
| `replica_alert_after` | 600 | Seconds before the alert `replica_behind`. 0: no alert. Writable |

Its stats are `replicas`, `replicas_even` (the ones where the keeper has all), `replicas_failed` and `bytes_sent`. Its trace
levels are `replicas` and `frames`.

The design is `kernel/c/timeranger2/DESIGN-live-replica.md`.

## Tests

`tests/c/archive_shipping/` runs both transports in one process: a native
sender and a keeper over `tcp://127.0.0.1:7755`, and an rsync sender to a local
directory. It tests these cases:

- The batches that the scan finds, and one that its mark tells.
- A batch that the keeper already has.
- A batch of the same name, planted in the backup first, with the same files
  and sizes but other bytes. The keeper refuses it (the sha256 differ) and
  keeps the planted one. The sender keeps its own.
- A batch dropped over `max_archive_bytes`.
- What arrives is whole, and nothing is left in the archives.

`test3` runs `C_COPY_SENDER` and an `archive_keeper` in one process, with a store and a
directory that goes after it:

- The first copies, with cuts of the link, and a new copy of the store that removes the
  one that goes.
- A new copy sends only what changed, and a yuno that starts again sends nothing.
- A file damaged in the keeper comes again with the next copy.
- The alerts of the two sides.
- Frames written by hand, that a real sender never sends.

`test4` runs each of the two gclasses against the other side written by hand, with no link:

- A keeper that says nothing, that answers late, and that refuses a copy with a long text.
- A bad configuration, a prefix, and two stores with the same name.
- The alerts after a start, and a list with a time that has not come.
- A keeper with more sources than its limit, with a clock that was wrong, and with no room.

`test5` runs `C_REPLICA_SENDER` and an `archive_keeper` in one process, with three stores that write. Two of them have
the same name, in two directories of journals. It compares the stores with `diff -r`:

- The first bases, with cuts of the link.
- The sender stops, and the keeper stops, while the stores write.
- A replica that cannot be written, and one with damaged files.
- The alerts of the two sides, and a sender with a bad configuration.
- Frames written by hand, that a real sender never sends.
