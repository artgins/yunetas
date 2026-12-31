# Design: a live replica of a store, in another machine

Status: **IN PROGRESS** (2026-12-26). The journal (§4), the two sides and their gclasses (§5 to §7), the promotion (§8), the lists and the alerts (§9)
are made. It answers the entry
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
{"segment": 1, "round": 811}
{"file": "raw_tracks/keys/dev1/2026-12-26.json", "ino": 5242911, "born": 1798243200123456789}
{"file": "raw_tracks/keys/dev1/2026-12-26.md2", "ino": 5242912, "born": 1798243200123501234}
[1, 3512018, 3512250, 1798246812003456789]
[2, 288000, 288032, 1798246812003461234]
{"write": 2, "offset": 64000, "size": 32}
{"round": 812, "t": 1798246812004, "lines": 5}
```

| Line | |
|---|---|
| `{"segment", "round"}` | The first line: the number of the segment, and the last round before it |
| `{"file", "ino", "born"}` | A file, with its inode and the time when the inode was made. With another inode, the same path is another file, with another number |
| `[file, from, to, mtime]` | It had `from` bytes at the last round, and has `to` now |
| `[file, from, to, mtime, 1]` | The same, and the file is new: it takes the place of the one with that path. `from` is not 0 when the file begins with a hole (the content after a compressed one) |
| `{"write", "offset", "size"}` | Bytes that were written again in their place: a flag of a record, or a wipe |
| `{"directory"}` | A new directory |
| `{"removed"}` | A file, or a directory with all that it has |
| `{"renamed", "to"}` | A directory with another name (the backup of a topic) |
| `{"round", "t", "lines"}` | The end of the round, and its instant in milliseconds. Lines with no end of round are not read |

In a round, `removed` and `renamed` go before the rest, in the order in which they happened. The other lines
say what there is at the end of the round, so a path that was renamed has its new name. Two rules for the reader:

- It makes the directories that a file or a `directory` needs. The store does not say all of them.
- The directory of a `renamed` can be missing in the replica. It was made and renamed in the same round, and then all its files are new.

### 4.2 A round

- The first thing that the store writes after a round starts a timer of `journal_period` (1000 ms). **A
  store that nobody writes makes no rounds.**
- The end of a round does this in one go: it closes the files open to write, looks at each path that was noted
  (`stat()`), writes its lines, and makes the mark again. One `write()` has 64 KB of lines at most, so a round of thousands
  of files is several of them. The last line of a round says that it is whole, and nobody reads a round without it. The next write of each file opens
  it, and that notes it for the next round. The copy and `sync_period` do the same.
- **An append has no new step.** The note is at the open of the file. The open to append notes the size of the
  file, and that is the `from` of the line. All the other notes mean "the whole file".
- The writes in place note their range: `rewrite_md_to_file()` (the flags) and the wipe. Ranges that touch are
  joined. With more than 64 in one file, they become the one range that has them all.
- The cost is one open, one `stat()` and one close for each file and round. The worst case is a store with 5000 keys that
  receive one record each second. That is 10,000 files in each round:

  | Milliseconds of the yuno, each second | Core i7-11370H | Xeon E5-1620 v2 |
  |---|---|---|
  | 5000 appends with no journal | 26 | 46 |
  | The same with a journal, that opens each file again | 52 | 106 |
  | The end of the round, in one go | 32 | 44 |
  | The end of the first round of a segment, with all the names | 42 | 67 |

  With 500 keys, the end of a round is 1.4 ms and 2.9 ms. A store with thousands of keys can have a longer
  `journal_period`.
- A store with a journal that cannot be written (a full disk) goes on. It says it with an ERROR
  and the alert `journal_failed`, and begins a new epoch when it can write again. It tries it each 10 minutes.
- A symbolic link in the store, or anything that is neither a file nor a directory, is the same failure. The store works with it, but its
  replica does not get what is behind it.

### 4.3 The base

At the start of an epoch, the store walks its tree in slices, and writes the path, the size, the `mtime`, the inode
and its time of each file. A directory ends in `/`:

```json
["raw_tracks/keys/dev1/", 0, 1798243200123456789, 5242900, 1798243200123400000]
["raw_tracks/keys/dev1/2026-12-26.json", 3512018, 1798246811001234567, 5242911, 1798243200123456789]
```

The rounds go on meanwhile, from the first moment. So the list is not one instant. It does not have to be. A file that
changed after the walk saw it is in a round. Who takes the base applies the rounds after `walk_round`, where the walk began, up
to `base_round`, where it ended. The two are in `epoch.json`. There it has the store of `base_round`.

If a directory is renamed during the walk, the walk starts again, and `walk_round` is the round of that rename. The rounds
before it are not for this base, because the list has the new names already.

### 4.4 An epoch

An epoch is a base and the rounds after it. A new one begins:

- **When the yuno starts.** Nobody knows what another program, or an older SDK, wrote in the store when no
  journal was there, or what a crash left after the last round.
- **When the segments are more than `journal_max_bytes`** (256 MB, in 16 segments). The epoch of before stays until the next change, because the sender
  can have its last round still to read. So the rounds of a journal have a limit in the disk, two times that number, also when nobody reads it.
  Two things are not in that number: the list of files of each epoch (some 100 MB for each million of files), and the rounds that are written while the store walks its tree.
  `journal_max_bytes` is 1 MB at least. With less, a store with many keys lists all its files again in each round.

In the second case nothing was lost between the two, so `epoch.json` says `"after": {"epoch", "round"}`. **A
replica that is up to date goes on with the new epoch and does not look at the base.** Only one that was behind
compares its files with the list.

`epoch.json` says also if the store is encrypted, and which SDK can read it. A store can begin to encrypt or to compress its files in the
middle of an epoch. The round that has it writes `epoch.json` again (SDK later than 7.44.5).

The journal removes an old epoch with its `epoch.json` first. A sender that is still in that epoch finds that a round or a segment is
missing. It then looks for that file. With no `epoch.json` the epoch is an old one, and the replica gets a base. With it, the journal is damaged,
and the log has an ERROR. A file that nobody can read says nothing about the journal: the sender stops with its cause, and tries again later.

## 5. The sender

`C_REPLICA_SENDER` is a third service of `archive_sender`, with a link of its own: a round cannot wait
behind a copy that takes four days. Its work with no link and no timer is in `tr2_replica_sender.c`.

1. It asks the keeper where the replica is: `epoch` and `round`.
2. It reads the rounds after that one and joins them in memory. One entry for each file, so
   the memory is the number of files that changed and not the time that the replica was away. It stops at `round_bytes`: a
   replica that is far behind gets several rounds, and not one of 100 GB.
3. It opens each file from the directory of the store, with no symbolic link in the path (`openat2()`), and looks
   at the inode and at its time of birth. They are in the journal.
4. It sends the bytes of all the files, one after another, as one stream. **The list goes after the bytes.** Only then the
   sender knows which files were still there.
5. When the keeper says that it has the round, the next one goes. What was written meanwhile is joined.

**A file that is not there any more**, or that is another one: it was removed, renamed or replaced after that round. The store
noted it, so a later round says it. The sender reads the journal until it finds that round. A file with another name
is read with that name. A file that is gone is left out of the list, and the round says `until`: *"this is not an instant until
the round 1234 comes"*. The keeper gives no instant between the two.

**In the base** it is the same: a file that is gone is said (`gone`), and the first rounds after the base go up to `until`.

**A file that no round explains** was removed by a person, or by a program that is not the yuno of the store. The sender waits 60 seconds for a
round, and then it fails and says the file. While the window is full it does not fail, also after that time: the sender waits for its keeper then. The program must call `tranger2_file_replaced()` for each file that it changes by itself.

**A journal that is damaged** in one line cannot be read after it. A line longer than any that the journal writes is damaged too. The sender says it, and waits for the next epoch. A start of the yuno of the store
makes one. The first line of a segment, and the `after` of an epoch, say which round goes before. If the sender reads that round nowhere, the journal is damaged
too. It looks two times, because the yuno can write a round and a segment between two reads.

**A file of the journal that is there and cannot be read** (its permissions, a disk with errors) is not a journal that ended. The sender fails with
the cause, and tries it again later. It does not say to the keeper that it has all.

**Where the replica goes on.** The epoch of the replica must be the newest one, or the one before it that `after` names. With any other epoch the sender goes to
the base at once, because the rounds between the two can be gone.

Each call of the sender ends in its time, also when a round has 100,000 files that are gone. The names are in a tree of directories, so a
rename of a directory with thousands of files looks only at them.

The sender keeps nothing on the disk. It removes nothing from the journal, and one journal can have several
readers.

## 6. The frames

They are as the ones of a copy: a compact json, and with bytes a NUL and the bytes after it. Each one has `replica` (the name) and
`try` (the number of the try, that the keeper gives back). A frame of another try is of a link that ended, and nobody reads it.

| Frame | From | Fields | Answer |
|---|---|---|---|
| `replica-begin` | sender | `manifest`: `database`, `directory`, `encrypted`, `min_read_version`, `sdk` | `replica-at` or `replica-refused` |
| `replica-at` | keeper | `epoch`, `round`: what it has in the disk, `epoch` 0 for nothing. `until`: `[epoch, round]`. `stored`: `[epoch, round, t]`, its last instant. `acks_base`: it says what it takes of a base (SDK later than 7.44.5) | `replica-round` or `replica-base` |
| `replica-base` | sender | `copy`, `list_size`, `list_sha256` as `copy-begin`. `epoch`, `round`: the round of the base | `replica-want` |
| `replica-want` | keeper | As `copy-want` | `replica-data` |
| `replica-data` | sender | As `copy-data`. `gone`: the file is not there any more | `replica-ack` with `bytes` |
| `replica-whole` | keeper | It has all the files of the base | `replica-round` with `base` |
| `replica-round` | sender | `from_epoch`, `from_round`, `epoch`, `round`, `t`, `files`, `bytes`, `base`. `renames`: how many renamed names its list has. `encrypted`, `min_read_version`: as in `replica-begin`, because a store can begin to encrypt or to compress with the link open (SDK later than 7.44.5) | |
| `replica-bytes` | sender | `offset`, then NUL and the bytes. The last one has `end`: `size`, `list` (where the list begins), `sha256`, `until`, `even` | `replica-ack` |
| `replica-even` | sender | The journal has nothing more | |
| `replica-ack` | keeper | `epoch`, `round`: it is in the disk. `bytes`: what came of this round, or of this base, for the window. One each 256 KB. Less than the one before is a failure of the link | |
| `replica-refused` | keeper | `msg`, `promoted` | tried again after `retry_period` |
| `replica-check` | keeper | `number`, `files`: `[path, size]` of each one (§7.4) | `replica-checked` |
| `replica-checked` | sender | `number`, `epoch`, `round`: the last round that it read. `files`: `[path, size, text, ctime]` of each one, in the same order | |

The files of a round have no frame of their own. A round of 10,000 files with 200 bytes more each is 2 MB in 40
frames, and not 10,000 frames.

One line of the list for each name and each file, in this order:

```
["removed","tracks/keys/K017"]
["renamed","alarms","alarms.bak"]
["directory","alarms/keys"]
["file","tracks/keys/K001/2026-12-26.md2",512,544,1798246267509783725,0,507,[[96,32]]]
```

A file has its size before and after, its `mtime`, a 1 when it is a new one, where its bytes begin in the stream, and the ranges that were written in
place before the old size. First go the bytes of the ranges, and then the ones from the old size to the new one.

## 7. The keeper

`C_REPLICA_KEEPER` is a child of `C_ARCHIVE_KEEPER`, as the one of the copies. The node and its certificate are
looked at before, in the same place. Its work with no link and no timer is in `tr2_replica_keeper.c`.

```
<replicas_directory>/<node>/<database>/
    store.json          whose replica it is: the directory of the store at its node
    replica.json        which tree is the replica, its instant (epoch, round, t), and the tree that was the replica before it
    tree-3/store/       the replica
    log/00000068.log    the rounds that arrived and are not in the tree yet
    .part-1798246267/   the files of a base, until it has them all
    .old-.../           what is being removed, some files each time
```

### 7.1 A round

1. The bytes go to the log. When the round is whole, the keeper looks at its `sha256` and at each line of its list. Then it writes the header
   of the round, with the `encrypted` and `min_read_version` of its frame, and one `fsync()` takes the log to the disk.
2. `replica-ack`. From here on the round is not lost.
3. After `checkpoint_ms` or `checkpoint_bytes`, the log is closed and another one begins. A log is closed only at an instant: never
   before the `until` of its rounds.
4. The closed log goes to the tree: the names, then the bytes, each one at its offset, then the size and
   the `mtime`. **Before it writes a file, it looks at its size: it must be the one that the store had.**
5. **A checkpoint**: the files that were written go to the disk through the event loop, then `replica.json` gets the new instant with a
   `rename()`, and then the log is removed.

The rounds that arrive meanwhile go to the other log, so a slow disk stops nothing.

**After a crash** the log is applied again from its beginning. To write the same bytes in the same place two times
changes nothing. A rename is not so, because the second time it takes another directory. So `replica.json` says also how far the log
got, before each rename and after it.

In that first log the size of a file can be another one, because a part of the log is already in the tree. A file with more bytes
than expected is good. A file that is shorter, or that is not there, is a doubt: a later line of the log must remove it, rename it or make it again.
The keeper does not write it. With a hole in it, it has its good size, and nobody sees the error any more. A doubt that is left at the end
of the log is an error.

**A replica that is not what the journal says is broken.** The keeper says it with an ERROR, forgets its instant, and asks for a base. The tree stays: its files are
compared with the list, and only the bad ones come again. The same is done with a log that is damaged, a `replica.json` that is damaged, and
a tree with no `replica.json`. A `replica.json` that is there and cannot be read (a disk with errors) is another thing: the replica does not open, and
the keeper tries it again later. Nothing is forgotten.

**A round that no disk has.** The sender says how many bytes a round has, before they come. With more than the whole disk of the keeper, the round is refused.

**Why a log, and not only the files.** With no log, a power cut in the machine of the replica leaves some files with their last
round and others without it. If the first machine is lost at the same time, that is all there is. And one
`fsync()` of one file for each round is cheap. One for each file of the round is not.

### 7.2 A base

It is the arrival of a copy (`tr2_ship.h`), beside the replica. The keeper reads the list. A file with the same path, size and `mtime` as the one of the
replica is good, and gets a second name in the new tree (`link()`). For the others it asks: the whole file, or only its tail when the replica has the
first part, with the hash of that part.

- First the replica of before takes the rounds that it has, up to its last instant. It stays there until the base is whole. So there is always a good
  replica, also in the hours that a base can take.
- When all the files are there, the first rounds come: the ones up to `until`. Then the new tree is an instant.
- `replica.json` says then that the new tree is the replica, with one `rename()`. A crash before it leaves the old one, and after it the new
  one. Only after it the last of those rounds has its `replica-ack`. Then the old tree is removed, some files each time.
- **The disk of one store is enough**, plus the files that changed: the two trees share the others.
- The next base after a start of the yuno of the store costs its list (some MB for 100,000 files), and the bytes that
  changed.
- **A base that did not end does not stop the rounds.** The link can be cut in the middle of a base, and then the journal can still have the
  rounds after the replica of before. The sender goes on from there, and what came of the base is removed when the replica takes a round.
- **The store can be shorter than its replica.** After a power cut, the store can lose its last records, and the replica has
  them. The store is right: the replica takes what it has. The keeper says what goes with a WARNING, with the number of files, of records and
  of bytes. It compares the rows of each `.md2` of the old tree with the ones of the new tree before it removes the old one. So
  it counts them too when the store wrote other records after the cut. `replica.json` names the old tree until they are counted, so a stop of the keeper
  loses no number. When the power cut took the whole last file of a key, its records count. A key that is not in the store at all does not
  count: nobody can know if the power cut took it, or somebody deleted it.

### 7.3 What a peer can do

The rules of a copy (`DESIGN-store-copy.md` §7.5) are the ones of a replica: the node of its certificate, plain names,
paths inside the tree, no symbolic links, the room in the disk, and a limit of replicas for each node.

**A node that somebody controls can ruin its own replica**, because the replica does what the store says. The copies are for that. It
cannot touch the replica of another node, nor its copies.

### 7.4 The check

A comparison of the list looks at the size and the `mtime`, and not at the bytes. A disk that is damaged changes neither. So each
`check_days` (30, as in the copies), or with `check-replica`, the keeper compares the bytes (`tr2_compare.c`):

- It walks the tree of the replica in slices, and rests between two of them. The rounds go first. It asks the sender for the same paths
  (`replica-check`, at most 100 of them and 64 MB in a frame), and each side reads its own disk. The sender takes a frame of up to 1000 paths
  and 640 MB, for a keeper of another SDK. The last file of a frame can be larger. It refuses more than that, and it says nothing of a path that no replica has (`disks/`, a `.new`).
- Of a file, each side says the `sha256` of its first bytes, up to the size that it has in the replica. Of a directory, it says how many
  files and directories it has. So a file that is missing in the replica is found too, because its directory has another number.
- **What is different one time is not a difference.** The store goes on while the two sides read. The keeper looks at that path again, after
  one minute and when the replica has the rounds that the store had written in the first look. It is a difference when each side says two times
  the same, and nobody wrote the bytes that were compared between the two looks. Keys that come and go can leave the same number of them in a directory, so
  each side says the time of its last change too (`ctime`, because timeranger2 gives its files the `mtime` that it wants). A file or a directory that changes in each look, 5 times, goes to `changing_files` and has no result.
- **A file that cannot be read is a difference**, also when the two sides give the same error. So is a path of the replica that
  no copy can have (more than 30 directories, for example), because no frame can ask for it.
- **A difference is not repaired alone.** Nobody knows which of the two disks is the damaged one, and to bring the file of the store can remove the only
  good one. The alert `replica_differs` says it, and `list-replicas` has the first 20 names. `check-replica repair=1` brings them again from
  the store, with a base that asks only for them. Another check comes after it.
- A link that is cut does not end a check. A new base ends it, because its tree is another one, and it begins again later. The keeper checks one replica
  at a time.
- A check that cannot go on for 30 minutes with a node that is connected ends, with a cause. The node does not answer, or it leaves a round or a base
  in the middle. An answer that nobody asked for does not count. The keeper tries the check again later. So one node does not stop the checks of the other ones.
- While a base is coming, no check begins.

Its limit: if the journal of the store is more than one minute late, the keeper does not know it. A file that somebody wrote in that minute can be said to be
different. The next check says that it is good.

## 8. The promotion

```bash
ycommand -c 'command-yuno id=<keeper> service=archive_keeper command=promote-replica replica_node=node-b replica_names=treedb_myapp,tr_readings dry=1'
ycommand -c 'command-yuno id=<keeper> service=archive_keeper command=promote-replica replica_node=node-b replica_names=treedb_myapp,tr_readings'
```

**The replicas of a yuno are promoted together.** A yuno can have several stores, and the records of one name the
records of another. With some of them new and the others empty, the yuno is worse than stopped. So the command takes the names of all
of them (`*`: all the ones of the node), and does all or nothing:

1. It looks at everything that can fail, for all the names, before it changes anything: the replica is whole, its directory of destination is in
   the configuration, is free, is on the same filesystem and is not inside another store, this SDK can read the store (`min_read_version`). An encrypted store has a warning
   in the answer: *"it needs its file of keys"*. So has a node that is connected: *"its yuno must be stopped"*. **`dry=1` ends here**, and says
   the result for each name. Use it when the replica is new, and not the day of the disaster.
2. The answer has, for each name, the directory where it goes and the instant of the store (`t`). Each store is at its own instant. They are less than a
   round apart when all of them were up to date. **The answer says that the promotion begins.** To apply a log can take minutes, and the keeper
   does it in slices of its loop. `list-replicas` says the end: `state` is `promoting`, and then `promoted`.
3. The keeper takes no more rounds of those stores. It applies what the logs have, and makes a checkpoint. It looks again at everything of step 1.
4. It writes the list of the renames in the disk (`<node>/.promotion.json`), and does them. After a crash there, the keeper goes on with the list
   before it opens any replica of the node. A rename that fails takes the other ones back, also the ones of an older try. When all the stores are in
   their places, the list gets another name (`<node>/.promotion.moved`). From then on no store moves again, because its yuno can be using it. Only
   the marks are left.
5. If something fails before the first rename, or all of them went back, the replicas go on as before, and `promotion_cause` of `list-replicas` has the
   cause. The log has an ERROR.
6. If one of them cannot go back, the list stays, and the promotion is cut in the middle. The replicas of the node are `failed`, with the
   cause, and the keeper goes on with the list by itself: each time that it opens one of them, 10 minutes later at most, and at its start. Then the promotion
   ends, or it is undone as in step 5. The same is done with a mark that cannot be made when all the stores are in their places.
   The list has the names of the files that the keeper had beside each store: its logs, and its files in the tree. After the promotion only those files are
   removed. What appears later in the directory of the replica stays there, with a WARNING, because it can be the store that somebody moved back. No
   look at the place of the store can replace this rule: a directory can be there with the same inode and have no store. If the store is
   again exactly where the replica had it, and its place has nothing or is an empty directory, the promotion waits, and its cause says what to
   do. If its place has something, the promotion ends, and the store of the replica stays where it is.
7. While a list is in the disk, the keeper promotes and deletes no other replica of the node. Another promotion writes its list over the first one, and
   the stores of the first one stay in the middle. The two commands go on with the list before anything else.

What needs room in the disk is written before the first rename: the list, and the mark of each replica (`promoted.new`). Then a full disk cannot stop a
promotion in the middle.

A promoted replica keeps only `store.json` and `promoted.json`, that says where its store went and at which instant. With it the keeper refuses the rounds of
that store, also after it starts again. **`delete-replica`** forgets it, and the store of the promotion stays. If the directory of the replica has
something more than the two files, that can be the store, and the command needs `force=1`. The same command removes a
replica that nobody wants. If a replica has no link with its node, it can be all that is left of its store: then the command needs `force=1`.

The directory of destination is of the configuration of the keeper, never of the command: who gives the command must not choose where
files go.

```json
{"promoted_directories": {"node-b": {
    "treedb_myapp": "/yuneta/store/myapp/treedb_myapp",
    "tr_readings": "/yuneta/store/myapp/tr_readings"
}}}
```

**Until the promotion, nobody opens the tree of a replica to write.** `tranger2_startup()` refuses a master there, as in the tree of a copy.

**The store is only one part of a yuno.** To take the place of the first machine, the second one needs also the binary of the yuno, its
configuration, its certificates, the file of keys of an encrypted store, the directories of files that its records name, and the clients must go to it (the
DNS, the address of a gate). Prepare them before, and prove them.

### 8.1 The first machine starts again

Its yuno starts too, and there are two stores that go on alone. Nobody in this design can stop a machine that nobody reaches. What the design does:

- The keeper refuses the rounds of a store that was promoted. The sender of the first machine raises the alert `replica_promoted`:
  *"another machine has the place of the store 'treedb_myapp': what is written here goes nowhere"*.
- The clients must go to the second machine only after the first yuno is stopped, or its machine is off.

### 8.2 The way back

The first machine has writes that never went out: the ones of its last second, and all the ones that it made alone if it went on. **Nobody can join two stores
that went on alone.** One of the two is the good one, and it is the promoted one. So:

1. Stop the yuno of the first machine.
2. Move its store away, to a directory with the date. Nothing removes it: a person looks at what it has, and brings by hand what is missing.
3. Configure the replica in the other direction: the journal in the second machine, and the keeper in the first one. The first base brings the whole
   store. To save it, when nothing of the store that was moved away is missing, move it to `<replicas_directory>/<node>/<database>/tree-1/store`, with no
   `replica.json`. The comparison with the base asks only for what is different. **What is not in the good store is removed then.**
4. At an hour that you choose, stop the yuno of the second machine, wait until its last round is in the replica, and promote it with the same
   command. Then nothing is lost.
5. In the second machine, move its store away, and give `delete-replica` to its keeper for each store. Then it takes the replicas of the first machine again, and
   can promote them.

An automatic promotion needs a third machine that decides. With two machines, a network that is cut looks the same as a machine that is
dead, and both write. It is not done.

## 9. What can be asked

`list-replicas` of `archive_keeper`, one row for each replica, and one for each one that is expected and never came:

| Field | |
|---|---|
| `node`, `node_uuid`, `name`, `origin` | As in `list-copies`: the directory of the store at its node joins the lists |
| `state` | `base`: its files are on their way. `following`. `no-link`: its node is not connected. `failed`. `promoting`. `promoted`. `missing` |
| `t` | The instant that the replica has, in seconds of UTC: the end of its last round |
| `behind_s` | **How many seconds of writes can be missing, at most.** 0: the link is open and there is no round after the one that it has. So a store that nobody writes has an old `t` and 0 here |
| `seen_t` | When the node last was connected: now, if it is |
| `epoch`, `round` | Where it is |
| `files_left`, `bytes_left` | With `base`, what does not have yet |
| `check`, `checked_t`, `different_files`, `different` | The last comparison of its bytes with the ones of the store (§7.4) |
| `path` | The directory of the replica |
| `promoted_path`, `promoted_t` | The directory of its store after the promotion, and when |
| `promotion_cause` | Why the last promotion that was asked for was not done |
| `encrypted`, `min_read_version` | As in the manifest of a copy |
| `expected_seconds`, `late` | Its seconds in `expected_replicas`, and if `behind_s` is more than them |
| `undone_files`, `undone_records`, `undone_bytes`, `undone_t` | The last time that a power cut took records from the store, and its replica had them (§7.2) |
| `cause` | Why it is not `following` |

`list-replicated` of `C_REPLICA_SENDER`, one row for each store with a journal:

| Field | |
|---|---|
| `name`, `journal`, `origin` | |
| `state` | `following`, `base`, `waiting` (for the link), `failed`, `promoted` or `no-journal` |
| `epoch`, `round`, `t` | The last one that the sender read in the journal |
| `stored_epoch`, `stored_round`, `stored_t` | The last one that the keeper has |
| `files_left`, `bytes_left` | Between the two |
| `since_t`, `cause` | Since when it is behind, and why |

`list-stores` of the agent has a new field, `journal_directory`: the one of the configuration of the store, or `""`. So the list says which stores
have neither a copy nor a replica.

| Alert | Of | When |
|---|---|---|
| `journal_failed` | the yuno of the store | The journal cannot be written |
| `replica_behind` | the sender | The keeper does not have the rounds of the last `replica_alert_after` seconds (600) |
| `replica_promoted` | the sender | The keeper has promoted that store. It ends when the keeper takes that store again |
| `replica_late` | the keeper | The `behind_s` of a replica of `expected_replicas` is more than its seconds, or it never came. When the node is not connected, the time counts from the last moment that it was, by the clock of the keeper: the one of the node can be ahead |
| `replica_differs` | the keeper | The check found a file with other bytes (§7.4) |
| `replica_failed` | the keeper | It is not good for 5 minutes: a round does not match and the base does not repair it, or its disk is full |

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

A treedb is a store as any other one. The `C_TRANGER` of a treedb that `C_TREEDB` opens has the name `tranger_<treedb>`, and takes its
attributes from `global`:

```json
"global": {"tranger_treedb_myapp.journal_directory": "/yuneta/store/journals"}
```

`journal-info` of `C_TRANGER` says the epoch, the last round and its instant, and the last failure.

## 11. The steps, and what each one proves

1. **The journal** (`tr2_journal.h`, made), with a test as the one of the copy: random operations of a store, and rounds between
   them. A simple program applies the rounds to a second tree. After each round, the two are the same byte by byte. The control: the
   same with one kind of note dropped, and there the test sees a difference.
2. **Its cost** (measured, §4.2): 5000 keys with a journal and with none. The limit was 50 ms for a
   round of 10,000 files, and with more the rounds had to be cut by time. It is 44 ms in the older machine, so they are not cut. With no journal, the figures of
   `perf_timeranger2` and of `perf_qiogate` must not move: that is of the study of the release.
3. **The two sides with no network** (`tr2_replica.h`, made): random operations, random cuts, and a stop of the keeper at any step, followed by
   its start, also when the disk lost what no `fsync()` took to it. At each instant that `replica.json` says, the replica is the store, byte by
   byte. The controls are the ones of the journal.
4. **The two gclasses**, the lists and the alerts, with a real link that is cut.
5. **The promotion** of several stores, with a crash between two renames, and a yuno that starts on them and goes on writing. The check. The way back.
6. The documentation, the review, the study of performance.
7. **The whole, with the load of a real installation** (measured, `performance/c/perf_replica/`): 10,000 devices that say where they are one
   time each second. That is 10,000 keys, 10,000 records each second and 20,000 files in each round. The store, its
   sender and the keeper are three processes in one machine (Core i7-11370H), joined by TCP, for 60 seconds:

   | | Store with no journal | Store | Sender | Keeper |
   |---|---|---|---|---|
   | CPU (100 is one core) | 20 % | 32 % | 16 % | 27 % |
   | Memory | 55 MB | 75 MB | 76 MB | 21 MB |
   | The longest that its event loop was busy | 1 ms | 106 ms | | |

   The replica holds that load. The keeper has a round in its disk 0.4 seconds after its instant, as a mean, so the replica is
   1.3 seconds behind at most. In a checkpoint of the keeper (each 10 seconds) it is up to 3.7 seconds behind. At the end the replica is the
   store, byte by byte. The cost for the yuno of the store is the pause of 0.1 seconds in each round. If that is too long for it, give it a
   longer `journal_period`: the same pause, less times.

## 12. What comes later

- **Readers in the machine of the replica.** A program can open the replica with `master` false and read what is there. It does not
  hear the new records, because the signals to the followers are made by the append of the master. After each round, the keeper can make
  the same signals (`disks/<rt_id>/`).
- **The daily copy, made from the replica.** The keeper has the replica in its disk, so it can make the copies of each day there, with
  hard links, as the yuno does with its store. Then the data goes one time by the network, and not two.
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
