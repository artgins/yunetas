# archive_keeper

`archive_keeper` keeps the batches of timeranger2 archives that
`archive_sender`s (`yunos/c/archive_sender/`) ship with the `native`
transport. It runs on the backup machine. Each channel is one sender, and each
sender has at most one batch in flight. The README of archive_sender describes
the frames. With SDK 7.41.0 and later, it also keeps the copies of the stores of
other nodes: see [The copies of the stores](#archive-keeper-copies) below. With SDK 7.42.0 and later, it
also keeps [live replicas](#archive-keeper-replicas) of them, that are some seconds behind.

To run it, give it a `backup_directory`, the `allowed_nodes`, and a TLS
listener that asks the senders for a certificate of the CA of the nodes. The
section "Configuration" below has a full example.

## Where the batches go

```
<backup_directory>/<node>/<database>/<topic>/<key>/<batch>/
<backup_directory>/<node>/<database>/<topic>/<key>/.part-<batch>/     one in flight
```

- The keeper writes a batch aside, in `.part-<batch>`, and hashes it as it
  arrives (the files in their order, each one whole before the next). It gives
  the batch its name only when every file has the size of the `begin` and the
  sha256 of the `end`. It also does an fsync of the files, of the directory,
  and, after the rename, of every directory above it up to `backup_directory`.
  The reason is that the `begin` can have created the levels of the node, the
  database, the topic and the key. Only then does the keeper answer `stored`,
  and only that answer removes the batch at the sender.
- A batch is in flight on one channel at a time, so only one session writes a
  `.part-`. The keeper refuses a `begin` of a batch that another channel
  receives (*"the batch is in flight on another channel"*). Two senders that
  claim the same node, or a sender that reconnected, try again later. Until
  7.29.1, the second `begin` removed the `.part-` of the first channel and made
  its own. Then it was possible that the keeper answered `stored` to the first channel for files
  that it did not write. Its writes went to the removed files, and the `end`
  compared the sha256 that it computed in memory. The exception is a channel
  that sent no frame for `stale_session_timeout`. Without it, a sender that
  hangs with its connection open will hold its batch for ever. The TCP
  keepalive closes the connection of a machine that died, some 70 seconds after
  its last byte. It does not close the one of a process that hangs, because its
  kernel answers. The new `begin` takes over its batch, the keeper removes
  its `.part-` and drops the channel (WARNING *"A batch in flight on a channel
  without frames for stale_session_timeout is taken over by another
  channel"*).
- If no other `begin` comes, a timer of the keeper drops that channel, one to three
  seconds after its time (7.45.0+). A channel with no batch and no copy on its way
  is silent too, because its sender has nothing to send. The keeper does not drop it.
- A name without the `.` is a whole batch. A reader of the backup (a tape
  job, an offsite copy) takes only those.
- If a batch is already there, the keeper answers `stored` when its `end`
  comes, if the batch has the files, the sizes and the content of what
  arrived. The keeper hashes each of its files again and compares it with the
  sha256 of the `end`. It does it a little at a time, and the other channels go on. A sender that crashed between the answer and its
  removal ships the batch again, whole (the sender knows the sha256 only at
  the end). The keeper then removes the copy aside, so nothing is written
  twice in the backup. If a batch of the same name has other content, the
  keeper keeps it as it is and refuses the one that arrived (WARNING *"A batch
  of this name is here with other content"*). So a peer that wrote a batch of
  that name first cannot make the real sender remove its own, even with the
  same names and sizes. The sender keeps the batch and tries again later, so
  an operator sees it in its `list-pending`.
- A channel that closes takes its `.part-` with it. If the `.part-` of a batch
  is there when its `begin` comes, a crash left it and no channel receives it.
  The `begin` removes it first.
- If that batch never comes again (for example, the disk of the node was lost), its `.part-` stays. A
  reader ignores it, but it takes disk space. This command removes the ones with no change in 7 days:

  CAUTION: do not run it if `copies_directory` or `replicas_directory` is inside `backup_directory`. It also removes
  the `.part-` directories of the copies and of the replicas. They have files that the next copy or base uses.

  ```bash
  find <backup_directory> -depth -type d -name '.part-*' -mtime +7 -exec rm -r {} +
  ```
- The files of a `begin` must fit in the free space of the filesystem of
  `backup_directory`, together with what the other batches in flight still
  must write. The keeper reserves those bytes. It refuses a batch that does
  not fit at its `begin`, not when the disk is full.
- Every `begin` drops every channel that sent nothing for
  `stale_session_timeout`, whatever its batch. The space that its batch
  reserved is free again (WARNING *"A channel without frames for
  stale_session_timeout is dropped"*, with the node, the batch and the bytes
  that it still had to write). Up to 7.29.2, only a `begin` of the same batch
  dropped it. So a half-open channel whose batch nobody began again (removed
  at the sender, or of a retired node) reserved its bytes for ever. Also, a
  peer that declared the whole free space and sent nothing made every `begin`
  of every node *"does not fit"*.
- A channel that keeps sending, however slowly, keeps its batch and its
  reservation. A whole batch has no deadline, because a slow link can need
  hours for a big one. Such a channel is an allowed sender (with a
  certificate, of its own node only). That sender can fill the backup with
  real batches too.

## What it refuses

The peer writes everything in a frame. The keeper refuses the items below
with a WARNING, the answer `refused`, and the removal of the batch aside:

- A `node` or a name of the batch that is not one plain name (empty, starts
  with `.`, has a `/`, is longer than `NAME_MAX`).
- A batch that is not four such names, `<database>/<topic>/<key>/<batch>`.
- A node that is not in `allowed_nodes`.
- With `require_client_certificate` (the default): a channel without a
  verified client certificate, or a node that is not the `cn` nor a DNS name
  of that certificate (WARNING *"A sender names a node that is not the name
  of its client certificate"*, with the `cn` and the `subject`).
- More files than `max_files` (the answer gives the count and the limit), a
  file name repeated, a size that is not an integer of 0 or more.
- A batch in flight on another channel (above), or a batch that does not fit
  in the free space.
- Data of a batch not begun, data out of its place (not at the end of what is
  written), data of a file before the files before it are whole, data beyond
  the declared size.
- An `end` with a file not whole, without a `sha256` for each file, or with
  one (64 lowercase hex characters) that is not the sha256 of what arrived.

The keeper refuses a batch once. It also answers `refused` to the frames of
the batch that the sender already sent (its window), but it does not log or
count them again.

A frame whose header is not a json object drops the channel.

## Configuration

| Attribute | Default | Meaning |
|---|---|---|
| `backup_directory` | — | Absolute. Created if it is not there, with a WARNING. Empty, with a `copies_directory`: the keeper takes no batch |
| `copies_directory` | — | Absolute. Where the [copies of the stores](#archive-keeper-copies) go. Empty: the keeper takes no copy |
| `replicas_directory` | — | Absolute. Where the [live replicas](#archive-keeper-replicas) go. Empty: the keeper takes no replica |
| `allowed_nodes` | `[]` | The node names whose batches the keeper takes. `["*"]` takes any node. Required: if it is empty, the yuno does not start (ERROR) |
| `input_service` | `__input_side__` | The `C_IOGATE` whose channels are the senders |
| `max_files` | 100000 | The most files that a batch can declare. The first archive of an hourly topic holds two files per hour (`.json` and `.md2`): 100000 is more than five years. Each file in flight costs the keeper some hundreds of bytes of memory |
| `stale_session_timeout` | 60000 | Milliseconds in which no byte arrives. After them, the keeper drops a channel with a batch or a copy on its way, and the space that it reserved is free again. The next `begin` of any channel does it, or a timer. If the `begin` is of the same batch, it takes over the batch. `0`: never |
| `require_client_certificate` | `true` | The node of a batch must be the `cn` or a DNS name of the verified client certificate of its channel (mutual TLS). `false`: the node is the claim of the sender, said on purpose |

```json
{
    "global": {
        "archive_keeper.backup_directory": "/backups/yuneta",
        "archive_keeper.allowed_nodes": ["node-b", "node-a"],
        "__input_side__.__json_config_variables__": {
            "__input_url__": "tcps://0.0.0.0:1999",
            "__ssl_certificate__": "/yuneta/store/certs/backup.example.com.crt",
            "__ssl_certificate_key__": "/yuneta/store/certs/private/backup.example.com.key",
            "__nodes_ca__": "/yuneta/store/certs/nodes_ca.pem"
        }
    },
    "services": [
        {
            "name": "__input_side__",
            "gclass": "C_IOGATE",
            "autostart": false,
            "autoplay": false,
            "children": [
                {
                    "name": "input_server",
                    "gclass": "C_TCP_S",
                    "kw": {
                        "url": "(^^__input_url__^^)",
                        "crypto": {
                            "library": "(^^__tls_library__^^)",
                            "ssl_certificate": "(^^__ssl_certificate__^^)",
                            "ssl_certificate_key": "(^^__ssl_certificate_key__^^)",
                            "ssl_trusted_certificate": "(^^__nodes_ca__^^)",
                            "ssl_verify_mode": "required"
                        },
                        "child_tree_filter": {
                            "kw": {
                                "__gclass_name__": "C_CHANNEL",
                                "__disabled__": false,
                                "connected": false
                            }
                        }
                    }
                }
            ],
            "[^^children^^]": {
                "__range__": 20,
                "__vars__": {},
                "__content__": {
                    "name": "input-(^^__range__^^)",
                    "gclass": "C_CHANNEL",
                    "children": [
                        {
                            "name": "input-(^^__range__^^)",
                            "gclass": "C_PROT_TCP4H",
                            "children": [
                                {
                                    "name": "input-(^^__range__^^)",
                                    "gclass": "C_TCP"
                                }
                            ]
                        }
                    ]
                }
            }
        }
    ]
}
```

`__range__` is the number of senders that can be connected at one time.

Security: the node of a batch is bound to the client certificate of its
channel (mutual TLS):

- The `C_TCP_S` asks every sender for a certificate of `ssl_trusted_certificate`
  (the CA of the nodes), and `"ssl_verify_mode": "required"` refuses a sender
  without one in the handshake.
- `C_TCP` gives the certificate in its `EV_CONNECTED` (`peer_cert`), and it
  reaches the keeper with the `EV_ON_OPEN` of the channel. The `node` of each
  `begin` must be its `cn`, or one of its DNS names (`subjectAltName`),
  exactly. So a node cannot write, or make fail, the batches of another.
- `require_client_certificate` makes the keeper test it too. The keeper
  refuses every batch of a channel without a verified certificate (a
  `C_TCP_S` left in `"optional"`, or without a CA).
- `allowed_nodes` stays. It tells which nodes this backup takes, among those
  that the CA certifies. You must set it (fail closed: `["*"]` says "any node"
  on purpose).

The CA of the nodes is a private one. A public CA does not certify a node
name, and Let's Encrypt no longer issues certificates for client
authentication. Each node gets a certificate with its `node_name` as `cn`,
and `extendedKeyUsage=clientAuth`. For example, with the openssl command:

```bash
# Once, on the backup machine: the CA of the nodes
openssl req -x509 -newkey rsa:3072 -nodes -sha256 -days 3650 \
    -keyout nodes_ca.key -out nodes_ca.pem -subj '/CN=Yuneta nodes CA' \
    -addext 'basicConstraints=critical,CA:TRUE' \
    -addext 'keyUsage=critical,keyCertSign,cRLSign'

# For each node (here "node-b"): its key, and its certificate
openssl req -newkey rsa:3072 -nodes -sha256 -keyout node-b.key -out node-b.csr -subj '/CN=node-b'
printf 'basicConstraints=CA:FALSE\nextendedKeyUsage=clientAuth\n' > client.ext
openssl x509 -req -in node-b.csr -CA nodes_ca.pem -CAkey nodes_ca.key -CAcreateserial \
    -days 825 -sha256 -extfile client.ext -out node-b.crt
```

Even so, put the port of the keeper where only the nodes can reach it.

(archive-keeper-copies)=
## The copies of the stores

A `C_COPY_SENDER` of another node (see the README of archive_sender) sends the copies
of its stores, and of other directories. The keeper takes them when it has a
`copies_directory` (7.41.0+). The senders connect to the same port, with the same
certificates, and `allowed_nodes` applies to them too.

```json
{
    "global": {
        "archive_keeper.copies_directory": "/backups/copies",
        "archive_keeper.allowed_nodes": ["node-b"],
        "archive_keeper.expected_copies": {
            "node-b": {"treedb_myapp": 30, "tr_readings": 30, "binaries": 30}
        }
    }
}
```

A keeper that takes only copies leaves `backup_directory` empty. If it takes more than one thing, its directories (`backup_directory`,
`copies_directory` and `replicas_directory`) must be different ones, and not one inside another. If not, the
keeper gives an ERROR at its start and receives nothing. Up to 7.48.1 it took one inside another:

```text
"msg": "The directories of the batches, of the copies and of the replicas cannot be one inside another: NOTHING received",
"directory": "/yuneta/backups/copies", "is_inside": "/yuneta/backups"
```

CAUTION: if you change the directories of a keeper that has data, move its data too.

If one of its directories is not there, the keeper makes it, and a WARNING says it. At the first start this is correct. Later, it
says that the disk of the backup is not mounted: stop the yuno, mount the disk, and start the yuno again. If not, the backup goes to
the disk of the system:

```text
"msg": "A directory of this keeper was not there, and now it is there and empty. If this is not the first start, is its disk mounted?"
```

### Where the copies go

```
<copies_directory>/<node>/<name>/
    store.json              the store, or the directory, that this is the copy of
    <copy_id>/              one copy, whole
        store/              the files
        files.jsonl         their list
        manifest.json
        arrival.json        when it arrived
        check.json          the result of its last check
    .part-<copy_id>/        one that arrives
```

- `<copy_id>` is the time of the copy in its node, in seconds of UTC.
- **Each copy is complete.** A file that did not change is a hard link to the one of the
  copy before. Thus three copies of a store of 10 GB can take little more than 10 GB.
- **Never write in a file of a copy.** The same file is in several copies.
- A name with no `.` is a whole copy. The keeper gives the name only when all the files
  arrived with their sha256, and are on the disk.
- A copy that did not end stays, and the next copy uses the files that it has.
- After a new copy is whole, the keeper removes the oldest ones over `copies_kept`. A copy that
  arrived in the last `min_kept_days` stays, and it does not count. So with one copy each day, 3
  `copies_kept` and 2 `min_kept_days`, there are 5 copies.
- The reason of `min_kept_days`: if somebody else controls a node, the node can send many bad
  copies in an hour. The good ones stay for those days. If you want more days to see that a node is
  bad, make the number larger.
- In one day the keeper takes 50 copies of a source at most, and it refuses the next one. If somebody else
  controls a node, that is the limit of the copies that stay for `min_kept_days`.
- Until the keeper knows what a copy has to bring, it needs only half of `min_free_percent`. Thus, in a
  disk that is a little low, the files that arrived for a copy that did not end are used by the next one.
- The keeper refuses a copy with a time that is more than one hour after its own clock.
- A node can have `max_sources_per_node` names here. The keeper refuses the first copy of one more. If
  somebody else controls a node, that is the limit of the directories that the node can make.

If the clock of a node was wrong and its stores have copies of a time that has not come, delete those
copies in the node: `delete-copy` of its `C_TRANGER`. Until then the keeper refuses them. The sender
makes the lists of the plain directories again by itself.

### `list-copies`

```bash
ycommand -c 'command-yuno id=<id> service=archive_keeper command=list-copies'
ycommand -c 'command-yuno id=<id> service=archive_keeper command=list-copies copy_node=node-b copy_name=treedb_myapp'
ycommand -c 'command-yuno id=<id> service=archive_keeper command=list-copies newest=1'
```

It gives one row for each copy, and one row for each source of `expected_copies` that
never came:

| Field | |
|---|---|
| `node`, `node_uuid` | The node, and its uuid |
| `name`, `kind`, `origin` | The database (with its prefix, if the sender has one) or the name of the directory, `store` or `directory`, and its path in the node |
| `copy_id`, `t` | The copy, and its time in the node |
| `state` | `whole`, `arriving`, or `missing`: it is expected and it never came |
| `files`, `bytes` | The size of the copy |
| `bytes_new` | The bytes that came by the network for it. The other ones are links |
| `files_here`, `bytes_here` | With `arriving`: what is here now |
| `arrived_t`, `path` | When it was whole, and its directory |
| `encrypted`, `min_read_version` | The store has encrypted records, and the oldest SDK that can read it |
| `expected_hours`, `late` | The hours of `expected_copies`, and if the newest copy is older than them |
| `check`, `checked_t` | `""`: never read again. `checking`, `ok` or `damaged`, and when |
| `damaged_files`, `damaged` | How many files are damaged, and the paths of the first 20 |
| `restore_state` | The result of the last [restore test](#archive-keeper-restore-test) of the source: `ok`, `failed`, `encrypted`, `not_done`, `testing`, or empty (none yet) |
| `restore_error` | Why the last test failed, or was not done |
| `restore_tested_t`, `restore_tested_copy_id` | When the last test ended, and its copy |
| `restored_t`, `restored_copy_id` | The last test with a good result, and its copy. 0 and empty: none |
| `restore_test_days` | The days between two tests of the source. 0: the keeper does no test alone, or it has no good `restore_test_directory` |
| `restore_late` | The keeper does tests, and the source had no good result in the last `restore_test_days` and one day more. If the source never had a good result, the time counts from the first time that the keeper was going to test it |
| `copies`, `damaged_copies` | Only with `newest=1`: how many whole copies the source has here, and how many of them are damaged. 0 with `missing` |
| `arriving_copy_id` | Only with `newest=1`: the copy of the source that arrives now, or empty |

With `newest=1` there is one row for each source: the one of its newest whole copy. If the source has no whole
copy, the row is the one of the copy that arrives, or the one with `missing`. The comment of the answer counts all the copies,
with `newest=1` too. Use it to look at many nodes at one time:

```text
[
    {"node": "node-b", "name": "treedb_myapp", "copy_id": "1798201046", "state": "whole", "copies": 5, "damaged_copies": 0, "arriving_copy_id": "1798287446", ...},
    {"node": "node-b", "name": "tr_readings", "copy_id": "1798201050", "state": "whole", "copies": 5, "damaged_copies": 1, "arriving_copy_id": "", ...}
]
```

If the copies of a node cannot be read (a directory with other permissions, a disk with errors), the node has no rows. The
comment says how many nodes are not there, and the log says which path and why. The alerts of that node stay as they are until it can
be read. If no node can be read, the command fails. The keeper does not look at a directory with the name `lost+found`.

### `check-copy` and `delete-copy`

When the copies of the node cannot be read, both answer -1 with *"the copies of the node '...' cannot be read, see the log"*.

```bash
ycommand -c 'command-yuno id=<id> service=archive_keeper command=check-copy copy_node=node-b copy_name=treedb_myapp'
ycommand -c 'command-yuno id=<id> service=archive_keeper command=delete-copy copy_node=node-b copy_name=treedb_myapp copy_id=1798201046'
```

- `check-copy` reads all the files of a copy again, in the background, and compares each
  one with the sha256 that it had when it arrived. With no `copy_id`, it takes the newest
  copy. The result is in `list-copies`.
- The keeper does this check alone each `check_days` for the newest copy of each source.
  The reason is that the copies share their files: a file that the disk damaged is damaged
  in all of them. Your `check-copy` of an older copy does not delay the next check of the newest one.
- The keeper removes the files of the deleted copies before it goes on with a check, because a check of a large
  copy takes hours.
- A damaged copy that is read again stays damaged, with its alert, until the check ends.
- The next copy brings a damaged file again.
- If the list of the copy (`files.jsonl`) is damaged or is not there, `damaged` has only `files.jsonl`. The
  check reads nothing more, because the list says what the files must be.
- A check that this machine cannot do, for example with too many open files, has an ERROR and
  no result. The keeper tries it again.
- `delete-copy` removes one copy, also one that arrives. The other copies keep their
  files. If the node still has that copy as its newest one, the copy comes again: when its yuno
  starts, or some minutes later if it was arriving. So after a wipe of sensitive data, delete the copy
  in the node first, and then here.

(archive-keeper-restore-test)=
### `test-restore`: can the copy be restored?

`check-copy` says that the files are the ones that arrived. A restore test says more: that the store of the copy opens, and that
all its records can be read. Since 7.45.0 the keeper can do it alone.

```json
{
    "global": {
        "archive_keeper.restore_test_days": 30,
        "archive_keeper.restore_test_directory": "/backups/restore_test"
    }
}
```

With this configuration, the keeper tests the newest copy of each source every 30 days, one copy at a time. To test one now:

```bash
ycommand -c 'command-yuno id=<id> service=archive_keeper command=test-restore copy_node=node-b copy_name=treedb_myapp'
```

The answer says only that the test will begin. `restore_state` is `testing` from that moment, also while the copy waits for the test of another
source. The result is in the fields `restore_*` of `list-copies`. The keeper publishes no event for it: read the row of the source again.

```bash
ycommand -c 'command-yuno id=<id> service=archive_keeper command=list-copies copy_node=node-b copy_name=treedb_myapp newest=1'
```

If the source is in a test already, the command answers 0 and starts no other test. It answers -1 if the keeper has no good
`restore_test_directory`, if it is not playing, or if there is no whole copy of the source.

- The keeper restores the copy in `restore_test_directory`, with [`tr2restore --test`](#util-tr2restore). It compares each file with the one of the copy. If the copy is
  of a store, it opens the store and reads all its records. Then it removes what it restored.
- The test runs in another process with a low priority, so the keeper goes on with its work.
- The disk of `restore_test_directory` needs room for the largest copy, and `min_free_percent` of it must stay free. If there is no room, `restore_state` is `not_done`.
- `restore_test_directory` must not be inside `copies_directory`, `backup_directory` or `replicas_directory`. The keeper has an ERROR then,
  and it tests no copy. The same is true if one of these three directories is `<restore_test_directory>/.restore-test`, or is inside it, because each test removes that directory.
- A test that takes more than `restore_test_timeout` seconds is killed, and `restore_state` is `not_done`. The keeper has the ERROR
  *"A test of a copy takes too long: it is killed"*. A disk that does not answer can hold a killed program. The keeper then has another ERROR
  each hour, and it tests no other copy until the program ends.
- The result is of the source, and all its rows have it. The copy that the test used can go away before the next test.
- A new copy, or `delete-copy`, can remove a copy in the middle of its test, for example with `copies_kept` 1. That result does not count: `restore_state`
  goes back to what it was, and the keeper tests the newest copy. The log has the INFO *"A copy is not there at the end of its test: the result does not count"*.
  If the source had no good test in the last `restore_test_days` and one day more, `restore_state` is `not_done` and the alert `restore_late` starts. Then give the
  tests more time: a larger `copies_kept`, or fewer copies for each day.
- An encrypted store has `encrypted`. Its files are the ones of the copy, but the keeper has no keys to read its records. So a record that was
  already damaged in the store when the copy was made is not seen. A store with records of before its encryption has `encrypted` too, and
  the damage of those records is not always seen.
- After a test with `failed` or `not_done`, the keeper tries it again the next day.
- A source with `failed` keeps it, with its alert, until a test is good. A later test that was not done does not change it, and the
  log says why it was not done.
- If a stop of the keeper, or the time limit, cuts a test, `.restore-test` stays in `restore_test_directory`. The next test removes it, and
  so does the next start of the keeper. If you change `restore_test_directory` before that, remove it by hand.

With `enable_command_authz` in the yuno, these commands need the permission `__execute_command__`.

### The alerts

| `why` | `id` | The alert |
|---|---|---|
| `copy_late` | `<node>/<name>` | The newest copy is older than the hours of `expected_copies`, or none came. If the machine of the node dies, only the keeper can say it |
| `copy_damaged` | `<node>/<name>/<copy_id>` | A check found damaged files. It is over when the copy goes away |
| `restore_failed` | `<node>/<name>` | The last [restore test](#archive-keeper-restore-test) of the source found a copy that cannot be restored. It is over with a good test |
| `restore_late` | `<node>/<name>` | The last restore test of the source was not done, and the source had no good one in the last `restore_test_days` and one day more. For example, the disk of `restore_test_directory` has no room for the copy, or each copy is removed before its test ends. It is over with a good test |
| `copies_disk_low` | `<node>/<name>` | The keeper refused a copy, because it leaves less than `min_free_percent` of the disk, or of its inodes, free, or because the disk is full. It is over when a copy of that source is whole, or when the keeper refused none for that in 3 hours |

### How to restore

The directory of a copy is the one that `tr2restore` reads:

```bash
tr2restore --check /backups/copies/node-b/treedb_myapp/1798201046
tr2restore /backups/copies/node-b/treedb_myapp/1798201046 /yuneta/store/myapp/treedb_myapp
```

To restore on another machine, send the directory of the copy there with `rsync -a`, and
run `tr2restore` there. For a plain directory, copy the files of `<copy_id>/store/` with
`cp -a`. Do not link them and do not move them.

If `list-copies` says that the copy is `encrypted`, the yuno needs the file of keys of
the store to read it. The keeper does not have that file: bring it from the place where you keep
it, and put its path in `keys_file`.

### The attributes of the copies

| Attribute | Default | Meaning |
|---|---|---|
| `copies_directory` | — | Absolute. Created if it is not there. Empty: the keeper takes no copy |
| `copies_kept` | 3 | The copies that it keeps of each source, and the ones of `min_kept_days`. 0: all of them. Use 2 or more when a store names records of another one |
| `min_kept_days` | 2 | The days, since a copy arrived, that it stays and does not count for `copies_kept`. 0: each copy counts |
| `min_free_percent` | 10 | The percent of the disk, and of its inodes, that must be free after a copy |
| `max_sources_per_node` | 200 | The stores and directories that a node can have here. 0: no limit |
| `expected_copies` | `{}` | `{"<node>": {"<name>": <hours>}}`. The alert `copy_late` needs it |
| `check_days` | 30 | The days between two checks of the newest copy of each source. 0: never |
| `restore_test_days` | 0 | The days between two [restore tests](#archive-keeper-restore-test) of each source. 0: only with `test-restore` |
| `restore_test_directory` | — | Absolute. Where a test restores a copy. Created if it is not there. Empty: the keeper tests no copy |
| `restore_test_timeout` | 86400 | The seconds that a test can take. 0: no limit |
| `tr2restore_path` | `/yuneta/bin/tr2restore` | The program that does the test |

`stale_session_timeout` applies to the copies too. If two channels bring the same source,
the keeper refuses the second one, unless the first one sent nothing for that time.

(archive-keeper-replicas)=
## The live replicas

A `C_REPLICA_SENDER` of another node (see the README of archive_sender) sends what changes in its stores, each
second. The keeper makes the same changes in a second store. It does it when it has a `replicas_directory`
(7.42.0+). The port, the certificates and `allowed_nodes` are the ones of the batches and of the copies.

```json
{
    "global": {
        "archive_keeper.replicas_directory": "/yuneta/store/replicas",
        "archive_keeper.allowed_nodes": ["node-b"],
        "archive_keeper.expected_replicas": {
            "node-b": {"treedb_myapp": 600, "tr_readings": 600}
        }
    }
}
```

`replicas_directory` must not be the directory of the batches or of the copies. The keeper makes the three directories if they are not there. If two
of them are the same one, also by another path, the keeper does not start its work. It does not refuse one that is inside another
one, so do not do it. The three examples of this page are good: `/backups/yuneta`, `/backups/copies` and `/yuneta/store/replicas`.

### Where the replicas go

```
<replicas_directory>/<node>/<name>/
    store.json          the store that this is the replica of
    replica.json        which tree is the replica, and its instant
    tree-1/store/       the replica
    log/                the changes that arrived and are not in the tree yet
    .part-<epoch>/      the files of a new base, until all of them are here
```

- The changes go first to the log, with one `fsync()`, and only then the keeper says that it has them. Some seconds later they
  go to the tree. After a power cut the keeper applies the log again, so the replica is always one instant of the store.
- **A store can lose its last records in a power cut of its machine, and the replica has them.** The store is
  right: the replica takes what the store has now. The keeper has the WARNING *"The replica of a store had more than its store has now: it
  goes too"*, and the row of `list-replicas` keeps the numbers until the next time. It is the same after
  [a promotion](#archive-keeper-promotion), when the store of before becomes the replica of the new one.
- **Never write in the tree of a replica.** The keeper compares the size of each file before it writes there. If the
  file is not the one that the store had, the keeper has an ERROR and asks for all the files that are different.
- **Do not open the tree of a replica as a master.** The SDK refuses it.
- While a new base arrives, the replica of before stays. The two share the files that are the same.
- A node can have `max_sources_per_node` replicas here, and each base must leave `min_free_percent` of the disk free.
  There is no limit of bytes for each node: one node can fill the shared disk down to that limit, and then the
  others have no room.
- If two channels bring the same replica, the keeper refuses the second one, unless the first one sent nothing
  for `stale_session_timeout`. A second machine that says the name of a node that is connected is always refused.

### `list-replicas`

```bash
ycommand -c 'command-yuno id=<id> service=archive_keeper command=list-replicas'
ycommand -c 'command-yuno id=<id> service=archive_keeper command=list-replicas replica_node=node-b'
```

It gives one row for each replica, and one row for each one of `expected_replicas` that never came:

| Field | |
|---|---|
| `node`, `node_uuid` | The node, and its uuid |
| `name`, `origin` | The database (with its prefix, if the sender has one), and the directory of the store in its node |
| `state` | `following`: it has the changes as they come. `base`: its files are on their way. `no-link`: its node is not connected. `failed`: see `cause`. `missing`: it is expected and it never came. `promoting` and `promoted`: see [the promotion](#archive-keeper-promotion) |
| `behind_s` | **The seconds of writes that can be missing, at most.** 0: it has all the changes that its node has sent. Add to it the `journal_period` of the store (1 second) and the time of the link |
| `t` | The instant that the replica has. A store that nobody writes has an old `t`, and 0 in `behind_s` |
| `seen_t` | When the node was last connected. Now, if it is |
| `epoch`, `round` | The last changes that it has |
| `files_left`, `bytes_left` | With `base`: what is not here yet |
| `path` | The directory of the replica |
| `encrypted`, `min_read_version` | The store has encrypted records, and the oldest SDK that can read it |
| `expected_seconds`, `late` | The seconds of `expected_replicas`, and if `behind_s` is more than them |
| `cause` | Why it is not `following` |
| `cause_code` | The same cause in one word, for a program (7.45.0+). See the table below |
| `check`, `checked_t` | [The check of its bytes](#archive-keeper-check-replica): `ok`, `differs`, `checking`, `waits` or empty (none yet), and when the last one ended |
| `different_files`, `different` | What the last check found: how many files and directories, and the first 20 names |
| `changing_files` | The files that changed each time that the last check looked at them. They have no result |
| `undone_files`, `undone_records`, `undone_bytes`, `undone_t` | The records that the store lost in a power cut and the replica had: in how many files, how many, their size, and when. A key that is not in the store at all does not count. `undone_t` is 0 if it never happened |
| `promoted_path`, `promoted_t` | With `promoted`: the directory of its store, and when it went there |
| `promotion_cause` | Why the last promotion that somebody asked for was not done |

| `cause_code` | The cause |
|---|---|
| empty | There is none: the `state` is `following`, `promoting` or `promoted` |
| `never_came` | The replica is expected, and its node never sent it |
| `not_connected` | Its node is not connected |
| `base` | Its files are on their way, and nothing is wrong |
| `broken` | Something was wrong with the replica, and a new base repairs it. `cause` says what |
| `no_space` | The disk of the replicas has no room for it |
| `failed` | The replica cannot be written. `cause` says why |

For example, a program shows its own text for `"cause_code": "no_space"`, and does not read `cause`, that is for a person and can change:

```text
{"node": "node-b", "name": "tr_readings", "state": "failed", "cause_code": "no_space", "cause": "...", ...}
```

With `enable_command_authz` in the yuno, the command needs the permission `__execute_command__`.

(archive-keeper-check-replica)=
### `check-replica`: are the bytes the same?

```bash
ycommand -c 'command-yuno id=<id> service=archive_keeper command=check-replica replica_node=node-b replica_name=tr_readings'
```

A disk can be damaged and say nothing. The size and the time of the file are the same, but its bytes are not. The check reads all the files of the
replica, and the node reads the same ones of its store. The keeper compares the sums. The store and the replica go on, and `list-replicas`
has the result.

- The keeper does this check alone, `check_days` after the last one. It checks one replica at a time.
- If the node is not connected, the check waits for it.
- When something is different, the keeper looks at it again after one minute. A file that somebody wrote in that minute is not a difference.
- If the node is connected and the check cannot go on for 30 minutes, the check ends with no result. The node does not answer, or it does
  not end what it sends. The keeper tries the check again later.

**The keeper does not repair what is different, because the damaged disk can be the one of the store.** If the alert `replica_differs` comes:

1. Read the names in `different` of `list-replicas`. A name with `/` at the end is a directory with more or less files than the one of the store.
2. Look for errors of the disk in the two machines: `dmesg -T | grep -iE 'i/o error|medium error'` and `smartctl -a /dev/<disk>`.
3. If the disk of the replica is the damaged one, repair the replica. The different files come again from the store, and another check comes after it:

    ```bash
    ycommand -c 'command-yuno id=<id> service=archive_keeper command=check-replica replica_node=node-b replica_name=tr_readings repair=1'
    ```

    You cannot promote the replica between the repair and the end of its new base. If the node is not connected, the last `check-replica` counts: without `repair=1`,
    it takes back a repair that waits.
4. If the disk of the store is the damaged one, do not use `repair`. It puts the damaged file in the replica. The replica and
   the copies have the good one. [Promote the replica](#archive-keeper-promotion), or stop the yuno of the store and put the file back.

(archive-keeper-promotion)=
### `promote-replica`: the replica takes the place of its store

When the machine of a store is lost, its replica can be the store. Prepare it before that day. Write in the configuration of the
keeper to which directory each store goes:

```json
{
    "global": {
        "archive_keeper.promoted_directories": {
            "node-b": {
                "treedb_myapp": "/yuneta/store/myapp/treedb_myapp",
                "tr_readings": "/yuneta/store/myapp/tr_readings"
            }
        }
    }
}
```

1. Stop the yuno of the stores in the first machine, or make sure that the machine is off. Do not stop its `archive_sender`
   there: it sends the last writes.
2. If the first machine is still connected, run `list-replicas` until `behind_s` is 0 and `round` does not change for some seconds. The last
   writes of the yuno arrive one or two seconds after its stop.
3. Ask if the replicas can be promoted. Nothing changes with `dry=1`.
4. Promote them.
5. Run `list-replicas` until their `state` is `promoted`.
6. Start the yuno in this machine, and send its clients here.

```bash
ycommand -c 'command-yuno id=<id> service=archive_keeper command=promote-replica replica_node=node-b replica_names=treedb_myapp,tr_readings dry=1'
ycommand -c 'command-yuno id=<id> service=archive_keeper command=promote-replica replica_node=node-b replica_names=treedb_myapp,tr_readings'
ycommand -c 'command-yuno id=<id> service=archive_keeper command=list-replicas replica_node=node-b'
```

**Do not promote the replica of a yuno that goes on writing.** What it writes after that goes to no other machine, and nobody can join the
two stores later. The answer has a `warning` when the node is connected.

`replica_names` has the names with commas or blanks, or `*` for all the ones of the node that are not promoted yet. If a name has a blank or a
comma in it, give it alone. **Give all the stores of a yuno in one
command.** The records of one store name the records of another. The keeper promotes all of them, or none.

The answer has one row for each name:

| Field | |
|---|---|
| `name`, `path` | The replica, and where it is now |
| `promoted_path` | Where its store goes, from `promoted_directories` |
| `t`, `behind_s` | The instant that it has, and the seconds of writes that can be missing |
| `encrypted` | The store needs its file of keys in this machine |
| `cause` | Why it cannot be promoted. Empty: it can |
| `warning` | Its node is connected, or the store is encrypted |

A replica cannot be promoted in these cases:

- It is not whole: its first base did not end, or it is damaged.
- The configuration has no directory for it.
- There is something in that directory, or it is on another filesystem than `replicas_directory`.
- That directory is inside `replicas_directory`, or inside another store.
- The SDK of the keeper is older than the `min_read_version` of the store.

The answer says that the promotion begins, not that it ended. First the keeper puts in the tree what the log has. In that time the `state` is
`promoting`, and the keeper takes nothing more from the node. If something fails, the keeper puts back what it moved. Then each replica goes on as
before, `promotion_cause` has the cause, and the log has an ERROR.

A stop of the keeper or a power cut in the middle leaves no store between two places. If it comes before the first rename, nothing changed, and
you must ask again. If it comes later, the keeper ends the promotion when it starts.

If the disk fails so badly that the keeper cannot put a store back, the promotion stays in the middle. The `state` of the replicas of that node
is `failed`, and `cause` says that the promotion cannot go on, and why. Correct the cause. The keeper tries it again by itself, every 10
minutes at most. To try it at once, run the same `promote-replica` again. The promotion ends, or it is undone:

- If the `state` is `promoted`, and the log has no WARNING about the files of that replica, start the yuno. When `promote-replica` ends the promotion itself, it answers *"the replicas are promoted. A
  promotion that was cut in the middle ended now, see list-replicas"*.
- If `promotion_cause` has a cause, the replicas go on as before. Correct the cause and promote them again.

Do not use `delete-replica` to try it again. It ends the promotion too, and then it forgets that the replica was promoted.

If the `cause` says that *"a store is in the directory of its replica again"*, somebody moved a store back while its promotion was in the middle.
The keeper removes nothing of that replica. Move the store to the directory that the `cause` names, and the promotion ends.

The log can have the WARNING *"The directory of a promoted replica has more than its marks: it stays, and it can be the store"*. The promotion
ended, and `entry` is the first file or directory that is left. If somebody moved the store back before that, it can be the store. Look at
the directory before you start the yuno, and before you use `delete-replica`, that needs `force=1` then.

Do not start the yuno before the `state` is `promoted`. While the promotion is in the middle, the keeper promotes and deletes no other replica of that node.

If the `cause` says that the list of the renames is damaged, the keeper cannot end the promotion alone. The list is
`<replicas_directory>/<node>/.promotion.json`, or `.promotion.moved` when all the stores were in their places. Look where each store of the promotion is:

- If no store moved, remove the list. The replicas go on as before.
- If all the stores are in their `promoted_directories`, rename `promoted.new` to `promoted.json` in the directory of each replica, and then remove the list.
- If only some of them moved, move the other ones too, and then do the same.

From then on the keeper refuses the changes of the first machine for that store. If the first machine starts again, its sender raises the alert
`replica_promoted`.

A store is only one part of a yuno. The second machine also needs the binary of the yuno, its configuration, its certificates, the file
of keys of an encrypted store, and the directories of files that its records name.

(archive-keeper-way-back)=
#### The way back to the first machine

The first store can have writes that never went out. **The promoted store is the good one.** Nobody can join the two.

1. In the first machine, stop the yuno and move its store away. Look at what it has, and bring by hand what is missing.
2. Make the replica in the other direction: an `archive_keeper` in the first machine, with `replicas_directory` and
   `promoted_directories`, and a `journal_directory` and an `archive_sender` in the second one.
3. If nothing of the old store is missing in the good one, you can save most of the first base. Before the sender starts, move the old store to
   `<replicas_directory>/<node>/<name>/tree-1/store` in the first machine. `<node>` is the `node_name` of the `archive_sender` of the
   second machine, which now sends the store, and `<name>` is the name of the store. The keeper asks only for the files that are different.
   **It removes what the good store does not have.**
4. When `behind_s` is 0, stop the yuno of the second machine, but not its `archive_sender`. Wait until `behind_s` is 0 again and `round` does not change for some seconds. Then
   promote the replica in the first machine. Nothing is lost.
5. In the second machine, move the store of the first promotion to a directory with the date. If it stays in its place, the next promotion there is refused.
6. In the keeper of the second machine, run `delete-replica` for each store. It forgets the first promotion, and takes the replicas of the
   first machine again.

### `delete-replica`

```bash
ycommand -c 'command-yuno id=<id> service=archive_keeper command=delete-replica replica_node=node-b replica_name=tr_readings'
```

It removes a replica. If its node is connected and still sends it, the replica begins again with a base. If the replica was promoted,
the command forgets the promotion, and the store that was promoted stays. It does not delete a replica in the middle of its promotion.

A promotion leaves only `store.json` and `promoted.json` in the directory of the replica. **If the directory has more files, they can be the
store**, because somebody moved it back. The command refuses then to delete the replica, and says so. Look at the files, and move the store away if it is
there. To delete what is left, add `force=1`.

**If the replica has no link with its node, it can be the only good data of its store.** The command refuses it then, and says so. To
delete it, add `force=1`.

If a promotion of replicas of the node did not end, the command ends it before. When it cannot, it deletes nothing, also with `force=1`.

### The alerts of the replicas

| `why` | `id` | The alert |
|---|---|---|
| `replica_late` | `<node>/<name>` | `behind_s` is more than the seconds of `expected_replicas`, or the replica never came. If the machine of the node dies, only the keeper can say it. With no link, the time counts from the last moment that the node was connected, by the clock of the keeper |
| `replica_failed` | `<node>/<name>` | The replica is not good for 5 minutes: its disk cannot be written, or a new base did not repair it. The text has the cause |
| `replica_differs` | `<node>/<name>` | The last [check](#archive-keeper-check-replica) found files that are not as the ones of the store. It is over when another check finds nothing |

A replica that cannot be written is closed, and the keeper opens it again after one minute, or when its sender begins again. The time is
two times longer after each failure, up to 10 minutes. The other ones go on.

### The attributes of the replicas

| Attribute | Default | Meaning |
|---|---|---|
| `replicas_directory` | — | Absolute. Created if it is not there. Empty: the keeper takes no replica |
| `expected_replicas` | `{}` | `{"<node>": {"<name>": <seconds>}}`. The alert `replica_late` needs it |
| `promoted_directories` | `{}` | `{"<node>": {"<name>": "<absolute path>"}}`. Where a store goes with [`promote-replica`](#archive-keeper-promotion) |
| `check_days` | 30 | The days between two [checks](#archive-keeper-check-replica) of a replica. 0: never. The copies have the same attribute |

`min_free_percent`, `max_sources_per_node` and `stale_session_timeout` apply to the replicas too.

## Commands and stats

| Command | Does |
|---|---|
| `list-sessions` | The batches that the keeper receives, one per channel, with what each file has |
| `list-copies` | [The copies of the stores](#archive-keeper-copies) |
| `check-copy` | Read a copy again |
| `test-restore` | [Restore the newest copy of a source in a test](#archive-keeper-restore-test) |
| `delete-copy` | Remove a copy |
| `list-replicas` | [The live replicas](#archive-keeper-replicas) |
| `check-replica` | [Compare the bytes of a replica with the ones of its store](#archive-keeper-check-replica) |
| `promote-replica` | [A replica takes the place of its store](#archive-keeper-promotion) |
| `delete-replica` | Remove a replica, or forget its promotion |

With `enable_command_authz` in the yuno, each of these commands needs the permission `__execute_command__`.
`list-sessions` did not ask for it before 7.46.0.

Stats: `batches_stored`, `bytes_stored`, `batches_already` (offered and already
here), `batches_refused` (batches, not frames: once per batch refused). For the
copies: `copies_stored`, `copies_refused` and `copies_bytes_received`. For the replicas:
`replicas_refused` and `replicas_bytes_received`.

Traces: `batches` and `frames`, as in archive_sender. The trace level `copies` is of the
gclass `C_COPY_KEEPER`, `tests` is of `C_COPY_TESTER`, and `replicas` is of `C_REPLICA_KEEPER`.

## Tests

`tests/c/archive_shipping/` has seven tests:

- `test1` runs the two yunos end to end (see the README of archive_sender).
- `test2` runs the keeper against a fake sender that writes the frames by
  hand. It sends a forged sha256, too few of them, sha256s that are not
  lowercase hex, data out of the order of the files (with a frame of it
  already on its way, which the keeper does not refuse twice), an empty batch,
  and a batch of a kept name with other bytes. The keeper refuses each one,
  and nothing of it stays in the backup. Over two links, the keeper refuses to
  the second link a batch in flight on the first, and stores it with the
  bytes of the first. If a link goes silent, the other link takes over its
  batch. If nobody begins another batch, the timer of the keeper drops the silent link.
- `test3` runs the keeper with a `C_COPY_SENDER` (see the README of archive_sender),
  and with frames of copies that it writes by hand.
- `test4` runs the keeper with no link, for its limits and its alerts, and the `C_COPY_SENDER`
  with a keeper that fails.
- `test5` runs the keeper with a `C_REPLICA_SENDER` (see the README of archive_sender),
  and with frames of replicas that it writes by hand.
- `test6` promotes the replicas of two stores, writes in the promoted stores, and does the way back. It also has
  promotions that cannot be done, a pause in the middle of one, and one that a stop cut.
- `test7` checks the bytes of two replicas: with a file that changed, with a link that is cut, with `repair`, and after 30 days.
