# Design: a live replica of a store, in another machine

Status: **DESIGN** (2026-12-26). Nothing of it is implemented. It answers the entry
*"A replica that is live, in another machine"* of `TODO.md` §5. The copy of a store
(`DESIGN-store-copy.md`) stays as it is, and a replica does not replace it (§2).

## 1. The problem

Since 7.41.0 the copies of a store go to another machine. A copy is made one time each day, or some
times. If the machine of the store dies, everything after the last copy is lost, and a restore
takes the time of copying the whole store.

A replica is a second store, in another machine, that follows the first one. It is some seconds
behind. When the machine of the first store dies, the second one takes its place in a moment.

A follower of today (`master` false) does not do it. It reads hard links of its master and
hears it with inotify, so the two need the same filesystem.

## 2. What the replica promises

- **The replica is always the store at one instant**, between two events of its yuno. This is true
  for all its topics and keys together, also after a crash or a power cut of the machine of the replica. It
  is never a mix of two instants.
- **It is behind by the time of one round**, 1 second by default, plus the network. What the store
  wrote after the last round that arrived is lost if its machine dies.
- **The yuno of the store never waits for the replica.** A replica that is slow, stopped or gone
  costs the yuno nothing. The replica catches up later.
- The flags of a record can be newer than the instant of the replica, as in a copy.
- A wipe of sensitive data (`zero_payload`) reaches the replica. It does not reach the copies.
- The replica of an encrypted store is encrypted with the same keys. **It has no key.** To open it as a
  store, its new machine needs the file of keys.
- **A replica is not a copy.** It does what the store does: a key that somebody deletes by mistake goes from the
  replica one second later. Keep the copies too.

What it does not do:

- It does not decide alone that the first store is dead. A person promotes the replica (§8).
- One store has one master. Two machines never write the same store.
- The yunos of the machine of the replica do not hear its new records, in the first version (§12).

## 3. The idea

**The store is a set of files that only grow.** The few exceptions are known, and the
store already says each one, because the copy needs it (`tr2_copy_note()`). So the state of a store at one
instant is a list of names with the size of each one. Two instants differ in some
names and some sizes.

The yuno of the store writes a **journal**: which files changed, and from which size to which size. The journal has no
data. The data is in the files of the store, and nobody writes it two times. Another yuno, `archive_sender`,
reads the journal, takes the bytes from the files of the store, and sends them.

```
 yuno of the store                archive_sender                 archive_keeper
 ─────────────────                ──────────────                 ──────────────
 C_TRANGER ──► journal ──(file)─► C_REPLICA_SENDER ══ TLS ══►  C_REPLICA_KEEPER
     │                                 ▲                              │
     └──────► files of the store ──────┘                       log ──► replica
```

- **A round** is what changed between two instants. Its end is an instant between two events of the
  yuno, so the store is coherent there.
- **Rounds can be joined.** Rounds 5, 6 and 7 are the same as one round that goes from the
  end of 4 to the end of 7. So a replica that is behind takes one large round, and a file
  that changed 1000 times goes one time.
- **The base** is a list of all the files. A replica that knows nothing compares its files with the
  list, and asks for the ones that it does not have. After it, only rounds go.

## 4. The journal, in the yuno of the store

```
<journal_directory>/<database>/
    store.json              which store owns this directory
    <epoch>/
        epoch.json          where it comes from (§4.4)
        files.jsonl         the base: all the files
        000001.rounds       the rounds, in segments
        000002.rounds
<journal_directory>/.ready/<database>    made again with each round, for the sender
```

### 4.1 A segment

One json for each line. A file has a number in the segment, the order of its line `file`, so its path
goes only one time:

```json
{"file": "raw_tracks/keys/dev1/2026-12-26.json", "ino": 5242911, "born": 1798243200123456789}
{"file": "raw_tracks/keys/dev1/2026-12-26.md2", "ino": 5242912, "born": 1798243200123501234}
[1, 3512018, 3512250, 1798246812003456789]
[2, 288000, 288032, 1798246812003461234]
{"write": 2, "offset": 64000, "size": 32}
{"round": 812, "t": 1798246812004, "lines": 5}
```

| Line | |
|---|---|
| `{"file", "ino", "born"}` | A file, with its inode and the time when the inode was made. With another inode, the same path is another file, with another number |
| `[file, from, to, mtime]` | It had `from` bytes at the last round, and has `to` now |
| `[file, from, to, mtime, 1]` | The same, and the file is new: it takes the place of the one with that path. `from` is not 0 when the file begins with a hole (the content after a compressed one) |
| `{"write", "offset", "size"}` | Bytes that were written again in their place: a flag of a record, or a wipe |
| `{"directory"}` | A new directory |
| `{"removed"}` | A file, or a directory with all that it has |
| `{"renamed", "to"}` | A directory with another name (the backup of a topic) |
| `{"round", "t", "lines"}` | The end of the round, and its instant in milliseconds. Lines with no end of round are not read |

The names (`directory`, `removed`, `renamed`) go before the sizes in a round, in the order in which they happened.
The sizes are the ones of the end of the round, so a path that was renamed has its new name.

### 4.2 A round

- The first thing that the store writes after a round starts a timer of `journal_period` (1000 ms). **A
  store that nobody writes makes no rounds.**
- The end of a round does this in one go: it closes the files open to write, looks at each path that was noted
  (`stat()`), writes its lines with one `write()`, and makes the mark again. The next write of each file opens
  it, and that notes it for the next round. The copy and `sync_period` do the same.
- **An append has no new step.** The note is at the open of the file. The open to append notes the size of the
  file, and that is the `from` of the line. All the other notes mean "the whole file".
- The writes in place note their range: `rewrite_md_to_file()` (the flags) and the wipe. Ranges that touch are
  joined. With more than 64 in one file, they become the one range that has them all.
- The cost is one open, one `stat()` and one close for each file and round. It must be measured: 5000 keys that
  receive one record each second are 10,000 files in each round (§11).
- A store with a journal that cannot be written (a full disk) goes on. It says it with an ERROR
  and the alert `journal_failed`, one time, and begins a new epoch when it can write again.

### 4.3 The base

At the start of an epoch, the store walks its tree in slices, and writes the path, the size, the `mtime`, the inode
and its time of each file. The rounds go on meanwhile, from the first moment.

So the list is not one instant. It does not have to be. A file that changed after the walk saw it is in a round. Who takes
the base applies all the rounds up to the one where the walk ended (`base_round` in `epoch.json`), and there it has the
store of that round. If a directory is renamed during the walk, the walk starts again.

### 4.4 An epoch

An epoch is a base and the rounds after it. A new one begins:

- **When the yuno starts.** Nobody knows what another program, or an older SDK, wrote in the store when no
  journal was there, or what a crash left after the last round.
- **When the segments are more than `journal_max_bytes`** (256 MB). The epoch of before stays until the next change, because the sender
  can have its last round still to read. So the disk of a journal has a limit, two times that number, also when nobody reads it.

In the second case nothing was lost between the two, so `epoch.json` says `"after": {"epoch", "round"}`. **A
replica that is up to date goes on with the new epoch and does not look at the base.** Only one that was behind
compares its files with the list.

## 5. The sender

`C_REPLICA_SENDER` is a third service of `archive_sender`, with a link of its own: a round cannot wait
behind a copy that takes four days.

1. It asks the keeper where the replica is: `epoch` and `round`.
2. It reads the rounds after that one, all the ones that are written, and joins them in memory. One entry for each file, so
   the memory is the number of files that changed and not the time that the replica was away.
3. It opens each file from the directory of the store, with no symbolic link in the path (`openat2()`), and looks
   at the inode and its time.
4. It sends the list of the round and then the bytes, one after another, as one stream.
5. When the keeper says that it has the round, the next one goes. What was written meanwhile is joined.

**A file that is not there any more**, or that is another one: it was removed or replaced after that round. The store
noted it, so a later round says it. The sender leaves the round that it was sending, joins the later rounds, and
sends it again. The instant of the replica is then the later one.

**In the base**, a file that is not there is only skipped. A round after it says what happened.

The sender keeps nothing on the disk. It removes nothing from the journal, and one journal can have several
readers.

## 6. The frames

They are as the ones of a copy: a compact json, and with bytes a NUL and the bytes after it. Each one has `replica` (the name) and
`try` (the number of the try, that the keeper gives back).

| Frame | From | Fields | Answer |
|---|---|---|---|
| `replica-begin` | sender | `node`, `node_uuid`, `manifest`, `epoch`, `after` | `replica-at` or `replica-refused` |
| `replica-at` | keeper | `epoch`, `round`, or `epoch` 0: it has nothing | `replica-round` or `replica-base` |
| `replica-base` | sender | `epoch`, `list_size`, `list_sha256`, `base_round` | `replica-want` |
| `replica-want` | keeper | As `copy-want` | `replica-data` |
| `replica-data` | sender | As `copy-data` | |
| `replica-round` | sender | `epoch`, `from_round`, `round`, `t`, `list_size`, `bytes` | |
| `replica-bytes` | sender | `offset`, then NUL and the bytes: first the list, then the data. The last one has the `sha256` of the whole round | `replica-ack` |
| `replica-ack` | keeper | `epoch`, `round`: it is in the disk. `bytes`: what came of the next one, for the window | |
| `replica-refused` | keeper | `msg` | tried again after `retry_period` |

The files of a round have no frame of their own. A round of 10,000 files with 200 bytes more each is 2 MB in 40
frames, and not 10,000 frames.

## 7. The keeper

`C_REPLICA_KEEPER` is a child of `C_ARCHIVE_KEEPER`, as the one of the copies. The node and its certificate are
looked at before, in the same place.

```
<replicas_directory>/<node>/<database>/
    replica.json        where it is: epoch, round, t, and its origin
    store/              the replica
    log/                the rounds that arrived since the last checkpoint
    stage/              the files of a base, until it has them all
```

### 7.1 A round

1. The bytes go to a file of `log/`. When the round is whole and its `sha256` is good: `fsync()` of that one file.
2. `replica-ack`. From here on the round is not lost.
3. It is applied to `store/`, in one go: the names, then the bytes, each one at its offset, then the sizes and
   the `mtime`. **Before it applies anything, it looks at the size that each file has: it must be `from`.** If one is not, the
   replica is not what the journal thinks. It stops there, says it, and compares its files with the base.
4. **A checkpoint**, each 60 seconds with rounds or each 64 MB: `fsync()` of the files that were touched, through the event loop,
   then `replica.json`, then the log begins again.

**After a crash** the rounds of the log are applied again, from the last checkpoint. To write the same bytes in the same place two times
changes nothing. A rename is not so, because the second time it takes another directory. So a round with a rename has a checkpoint
before it, and it writes how far it got after each name.

**Why a log, and not only the files.** With no log, a power cut in the machine of the replica leaves some files with their last
round and others without it. If the first machine is lost at the same time, that is all there is. And one
`fsync()` of one file for each round is cheap. One for each file of the round is not.

### 7.2 A base

It works as the arrival of a copy (`tr2_ship.h`). The keeper reads the list. A file with the same path, size and `mtime` as the one of the
replica is good. For the others it asks: the whole file, or only its tail when the replica has the first part, with the hash of that
part.

- The files go to `stage/`, and the replica stays at its old instant. So there is always a good replica, also in the hours
  that a base can take.
- When all are there, and the rounds up to `base_round` too, everything is applied: a mark in the disk first, then the new files are
  renamed into `store/`, the tails are added, and what is not in the list is removed. A crash there applies it again.
- **The first base** is the same with an empty replica. All its files are renamed, so it needs the disk of one store and not of two.
- The next base after a start of the yuno of the store costs its list (some MB for 100,000 files), and the bytes that
  changed.
- **The store can be shorter than its replica.** After a power cut, the store can lose its last records, and the replica has
  them. The store is right: the replica cuts them. The keeper says it with a WARNING, with the number of files and of bytes.

### 7.3 What a peer can do

The rules of a copy (`DESIGN-store-copy.md` §7.5) are the ones of a replica: the node of its certificate, plain names,
paths inside the tree, no symbolic links, the room in the disk, and a limit of replicas for each node.

**A node that somebody controls can ruin its own replica**, because the replica does what the store says. The copies are for that. It
cannot touch the replica of another node, nor its copies.

## 8. The promotion

```bash
ycommand -c 'command-yuno id=<keeper> service=archive_keeper command=promote-replica replica_node=node-b replica_name=tr_tracks'
```

1. The keeper takes no more rounds of that store. It applies what the log has, and makes a checkpoint.
2. `store/` goes, with one `rename()`, to the directory that the configuration of the keeper says. Never one of the command: who gives the
   command must not choose where files go.

    ```json
    {"promoted_directories": {"node-b": {"tr_tracks": "/yuneta/store/tracks/tr_tracks"}}}
    ```

3. The answer has the directory and the instant of the store (`t`). The operator starts the yuno there.

**Until the promotion, nobody opens `store/` to write.** `tranger2_startup()` refuses a master there, as in the tree of a copy.

**The first machine can start again.** Its yuno starts too, and there are two stores that go on alone. Nobody in this design can stop
a machine that nobody reaches. What the design does:

- The keeper refuses the rounds of a store that was promoted. The sender of the first machine raises the alert `replica_promoted`:
  *"another machine has the place of this store"*.
- To go back, the old store is moved away, and its machine becomes the replica of the new one, with the same configuration in
  the other direction.
- Who sends the clients to one machine or to the other (the DNS, the address of a gate) is out of the store. It must be done after the first
  yuno is stopped, or its machine is off.

An automatic promotion needs a third machine that decides. With two machines, a network that is cut looks the same as a machine that is
dead, and both write. It is not done.

## 9. What can be asked

`list-replicas` of `archive_keeper`, one row for each replica, and one for each one that is expected and never came:

| Field | |
|---|---|
| `node`, `node_uuid`, `name`, `origin` | As in `list-copies`: the directory of the store at its node joins the lists |
| `state` | `base`: its files are on their way. `following`. `cut`: its link is closed. `failed`. `promoted`. `missing` |
| `t` | The instant that the replica has, in seconds of UTC |
| `seen_t` | When the node last said something. A store that nobody writes has an old `t` and a new `seen_t` |
| `epoch`, `round` | Where it is |
| `files_left`, `bytes_left` | With `base`, what does not have yet |
| `path`, `promoted_path` | The directory of the replica, and the one of its promotion |
| `encrypted`, `min_read_version` | As in the manifest of a copy |
| `expected`, `late` | It is in `expected_replicas`, and it is later than its time |
| `cut_files`, `cut_bytes`, `cut_t` | The last time that the store was shorter than its replica (§7.2) |
| `cause` | Why it is not `following` |

`list-replicated` of `C_REPLICA_SENDER`, one row for each store with a journal:

| Field | |
|---|---|
| `name`, `origin` | |
| `state` | `following`, `base`, `waiting` (for the link), `failed`, `promoted` or `no-journal` |
| `round`, `t` | The last one that the journal has |
| `stored_round`, `stored_t` | The last one that the keeper has |
| `files_left`, `bytes_left` | Between the two |
| `since_t`, `cause` | Since when it is behind, and why |

`list-stores` of the agent has a new field, `replica`: `""`, or the directory of the journal of the store. So the list says which stores
have neither a copy nor a replica.

| Alert | Of | When |
|---|---|---|
| `journal_failed` | the yuno of the store | The journal cannot be written |
| `replica_behind` | the sender | The keeper does not have the rounds of the last `replica_alert_after` seconds (600) |
| `replica_promoted` | the sender | The keeper has promoted that store |
| `replica_late` | the keeper | A replica of `expected_replicas` had no news of its node for its seconds |
| `replica_failed` | the keeper | A round does not match and the base does not repair it, or its disk is full |

## 10. Configuration

In the yuno of the store:

```json
{"name": "tranger", "gclass": "C_TRANGER", "kw": {
    "path": "/yuneta/store/tracks", "database": "tr_tracks", "master": true,
    "journal_directory": "/yuneta/store/journals"
}}
```

| Attribute of `C_TRANGER` | Default | |
|---|---|---|
| `journal_directory` | `""` | Absolute, out of the store. Empty: no journal. Configuration, never a parameter |
| `journal_period` | `1000` | Milliseconds from the first write to the end of the round |
| `journal_max_bytes` | `268435456` | Of the segments of one epoch |

In `archive_sender` and in `archive_keeper`:

```json
{"name": "replica_sender", "gclass": "C_REPLICA_SENDER", "kw": {
    "output_service": "__replica_side__",
    "journal_directories": ["/yuneta/store/journals"]
}}
{"name": "archive_keeper", "gclass": "C_ARCHIVE_KEEPER", "kw": {
    "replicas_directory": "/yuneta/store/replicas",
    "expected_replicas": {"node-b": {"tr_tracks": 600}},
    "promoted_directories": {"node-b": {"tr_tracks": "/yuneta/store/tracks/tr_tracks"}}
}}
```

A treedb is a store as any other one. `C_TREEDB` gives the three attributes to its `C_TRANGER`, as it does with the ones of the copy.

## 11. The steps, and what each one proves

1. **The journal** (`tr2_journal.h`), with a test as the one of the copy: random operations of a store, and rounds between
   them. A simple program applies the rounds to a second tree. After each round, the two are the same byte by byte. The control: the
   same with one kind of note dropped, and there the test sees a difference.
2. **Its cost**: the appends of `perf_timeranger2` and of `perf_qiogate` with a journal and with none, and with 5000 keys. With no
   journal the figures must not move. If a round of 10,000 files stops the yuno more than 50 ms, the rounds are cut by time.
3. **The two sides with no network** (`tr2_replica.h`): random operations, random cuts, and a stop of the keeper at any step, followed by
   its start. After each start, the replica is the store at the instant that `replica.json` says.
4. **The two gclasses**, the lists and the alerts, with a real link that is cut.
5. **The promotion**, with a yuno that starts on the promoted store and goes on writing.
6. The documentation, the review, the study of performance.

## 12. What comes later

- **Readers in the machine of the replica.** A program can open the replica with `master` false and read what is there. It does not
  hear the new records, because the signals to the followers are made by the append of the master. After each round, the keeper can make
  the same signals (`disks/<rt_id>/`).
- **To go on after an orderly stop** with no comparison with the base. It needs a proof that nobody wrote in the store while the journal was
  closed.

## 13. What was looked at and is not done

- **The newest copy as the base**, with the rounds after it. The copies and their shipping exist, so it looks shorter. But a journal needs a
  base each time that the yuno starts. Then a day with five starts makes five copies, and `copies_kept` removes the ones of the last days. And
  a store with a replica needs then the configuration of the copies, in the two machines.
- **To send records and not bytes** (`get-page` and `open-rt` of `C_TRANGER`). It needs one operation for each kind of write: the
  flags, the deletes, the purges, the backups of a topic, the schemas, the blobs, the compression. It needs the keys of an encrypted
  store in the machine of the replica. And the `rowid` of each record must be the same in the two.
- **To send the bytes from the yuno of the store.** Then a slow link takes the memory of that yuno, and each
  yuno with a store needs a certificate and a link.
- **Hard links of each round**, as in the last round of a copy. Then no file is missing when the sender reads it. But 10,000 links
  each second, and their removal, are too much for a yuno that works.
- **The replication of the filesystem or of the disk** (ZFS, DRBD). It works, and it is of the administrator of the machine. Yuneta must not
  depend on it.
