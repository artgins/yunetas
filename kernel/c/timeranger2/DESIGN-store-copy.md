# Design: a coherent copy of a live store, and its restore

Status: **IMPLEMENTED** (2026-12-25), off by default: `copy_directory` of `C_TRANGER`, or
`tranger2_open_copy()`. The shipping of §7 is **IMPLEMENTED** too: `tr2_ship.h`, `C_COPY_SENDER` of
`archive_sender` and `C_COPY_KEEPER` of `archive_keeper`. The live replica of the entry
*"A replica that is live, in another machine"* of `TODO.md` §5 is not here.

## 1. The problem

Before this, the live data of a store had no copy out of its disk.

- `archive_sender` ships only the files that a purge took out of the store.
- `export-db` gives the state of a treedb, not its history.
- `cp -a` or `rsync` of a store that works is not a copy. It takes minutes, and the
  master writes meanwhile. The copy has the user of the end and not the department of
  the beginning, or a row of the index with no content.

The only good copy was the one of a yuno that did not run.

## 2. What the copy promises

The copy is the store at one instant, `T1`, between two events of the yuno.

- Every record appended before `T1` is there, and no record appended after `T1`.
  This is true for all the topics and keys together, so a treedb has no link to a
  node that is not in the copy.
- A key, a topic or a file that the store removed before `T1` is not there.
- **The flags of a record can be newer than `T1`.** `tranger2_write_user_flag()` and
  `tranger2_delete_instance()` write in a row that exists. The copy shares its files
  with the store (§3), so it shows them until somebody ships or restores it.
- **A wipe of sensitive data (`zero_payload`) does not reach the copies.** A copy has what
  the store had, also a file that the store compressed, expanded or removed later. In
  some cases the wiped file is the same in the two, but nobody can count on it. After a wipe,
  delete the copies that are older than it (`delete-copy`), in each machine that has them. Begin with the
  machine of the store: a copy that is there can go again to the others.
- The copy of an encrypted store is encrypted with the same keys. **It has no key.**
  The manifest says `encrypted`, and who restores needs the file of keys
  (`export-store-key` of the agent).
- The yuno never stops. It works in slices of some milliseconds. The last round
  is one slice, and its end is `T1`.

## 3. The copy on disk

```
<copy_directory>/<database>/
    store.json              which store owns this directory
    <copy_id>/
        store/              the tree of the store: hard links of its files
        files.jsonl         one line for each file and directory
        manifest.json
```

`files.jsonl` has the path from the store, the size and the `mtime` in nanoseconds. The
path of a directory ends in `/`:

```json
["raw_tracks/keys/dev1/",0,0]
["raw_tracks/keys/dev1/2026-12-25.md2",288000,1798201046123456789]
["raw_tracks/keys/dev1/2026-12-25.json",3512018,1798201046123456789]
```

`manifest.json`:

```json
{
    "database": "tr_tracks",
    "t": 1798201046,
    "directory": "/yuneta/store/tracks/tr_tracks",
    "encrypted": false,
    "min_read_version": "",
    "sdk": "7.39.0",
    "copy_id": "1798201046",
    "files": 41233,
    "bytes": 18230112344
}
```

- **Hard links, and a size for each file.** A file of the store only grows, or another
  file replaces it. So the copy of a file is its first `size` bytes, and nobody has to copy
  the bytes. A reader of the copy takes `size` bytes of each file and never more.
- **One kind of file gets shorter**: the `.md2` of a key that a crash or a power cut left with a
  part of a row, or with rows whose content never reached the disk. The master cuts it when
  it opens the topic, or later, when it loads the key. So the copy looks at the last row of each
  `.md2`. If the file can get shorter, the copy has its bytes and not a link
  (`tr2_md2_can_be_cut()`).
- **`copy_id`** is the time of `T1` in seconds, or the `copy_id` of the last copy plus one
  if that is not greater. So two copies in one second, or a clock that somebody set back, do not
  put a new copy before an old one. A name that starts with `.` is not a copy.
- **`sdk`** is the SDK of the yuno that made the copy. It is only information.
  **`min_read_version`** says who can read it. When it is empty, any SDK 7 can.
- **Only a directory with a manifest of its own name is a copy.** Something else in the
  directory of the copies, also with a name of digits, is not counted and never removed.
- **`store.json`** has the directory of the store. Two stores can have a database of the same
  name. The second one is refused, because its copies are not to be mixed with the ones of the first. If `store.json` is lost or
  damaged, the store that makes the next copy takes the directory. If it is there and cannot be read, the copy is refused.
  In any case `copies_kept` counts and removes only the copies whose manifest has the directory of this store.
- The list is on the disk and not in `manifest.json`, because a store can have a
  million files, and the yuno must not have them all in memory.
- **Do not open `store/`.** It goes on growing with the store. `tranger2_startup()` refuses a
  master there, because its writes go in the files of the store that the copy came from.

What is not in the copy: `disks/` of each topic (the signals to the followers), and the
names of a work that did not finish (`*.new`, `*.tmp`, `.deleted_key.*`, `.deleted_topic.*`).

## 4. How it is made

The job has states. Each one works by units (an entry, a path, a line), and a slice ends
after its time.

1. **Clean.** Remove the `.new-*` of a job that died, and the copies that were deleted (`.old-*`).
2. **Walk.** Make `.new-<t0>`, and close the files that are open to write. From here on, the store
   notes each path that it opens to write, makes, renames or removes (`tr2_copy_note()`). For each
   directory of the store: make it in the copy. For each file: link it, and write its line.
3. **Rounds.** Take what the store noted, start an empty set, and close the files open to
   write. For each path, look at the file again: link the inode that it has now, or remove it
   from the copy. Each round has what the store wrote during the one before, so it is smaller.
4. **The last round** has `COPY_LAST_FILES` (200) paths or fewer, or is the number
   `COPY_MAX_ROUNDS` (10). It is done in one go. Nothing can write between its first
   path and its last one, because a yuno has one thread. Its end is `T1`. One path can be a
   topic that was renamed, with all its files. When a round finds more than 200 files in
   such directories, it goes on in slices, and is not the last one.
5. **List.** Write `files.jsonl`: the lines of the walk, with the changes of the rounds.
6. **Sync.** Write `manifest.json`, and wait until the disk has it, the list, and each file of
   the copy that the store wrote in the last 72 seconds. The kernel already wrote the older ones: it waits
   35 seconds (`vm.dirty_expire_centisecs` and `vm.dirty_writeback_centisecs`), and the job takes twice
   that time from the numbers of the machine.
   The directories inside the copy have no sync of their own. ext4 and XFS write the changes of names
   in their order, so the disk has all of them when it has the manifest, that is the last one.
   The event loop of the yuno does it (`tr2_sync.h`), so the job has nothing to do meanwhile.
   ext2, ext3 and an ext4 made with no journal say that they are ext4, and the first and the last one keep no order
   of names: a power cut there can leave a copy with files missing. Do not put the copies in them.
   In any other filesystem (btrfs), or if the kernel writes nothing by itself
   (`vm.dirty_writeback_centisecs` is 0), the job makes one `syncfs()`, that blocks the yuno.
7. **End.** `rename()` `.new-<t0>` to `<copy_id>`, and wait until the disk has the name.
   Only then the copies that are more than `copies_kept` go to `.old-*`, and *Clean* removes them.
   So a power cut always leaves one good copy.

**The path of an append has no new step.** The store notes a path when it OPENS the
file, and it opens a file only one time while no round closes it. `tranger2_start_sync()`
has used the same calls since 7.35.

**A path that is replaced or removed.** The new inode of a path needs a new link, and a
directory that is gone takes everything under it. So each place that removes or replaces a name
says so with `tr2_copy_note_replaced()`: a key or a topic deleted, a backup of a topic, a purge, a
compression, the marker of the keys, and a blob of a treedb. A program that writes a file of its own
in the store says it with `tranger2_file_replaced()`. `C_TREEDB` does it with the schemas that it puts in use.

**Memory.** The sets have the paths that the store writes while the copy is made. The walk
has one open directory for each level.

**The pause.** The report has `last_round_us`, the time of the last round. On the development
machine, the copy of a store of 5000 keys and 100,000 files is approximately 1 second of work, in
slices of 5 ms, and its last round is less than 1 ms. The longest slices are the ones that close the
files open to write, approximately 1 µs for each one: 10 to 20 ms with 10,000 open files.

## 5. When something fails

| What | Then |
|---|---|
| The yuno dies or stops during the job | A `.new-*` stays, and the next job removes it. The store has nothing to undo |
| A power cut | The copies that have a name are in the disk. The restore looks at the size of each file all the same, and refuses a copy with a shorter one |
| The disk does not confirm the files | The job ends with an ERROR, as when the disk is full |
| The disk does not confirm the name | An ERROR. The copy stays, and no older copy is removed |
| The disk is full, or a link fails | The job ends with an ERROR and removes its `.new-*`. The copies of before stay |
| `copy_directory` is not absolute, does not exist, is on another filesystem, is inside the store, or holds it | Refused at the start |
| The tranger is a replica, or lost its lock | Refused. A job that is on ends |
| A second copy with one on | Refused |

**The disk.** A copy takes no space when it is made. It keeps the files that the store
purges, compresses or deletes after `T1`, until somebody removes the copy.

## 6. Restore

`tranger2_restore_copy()`, and the program `tr2restore`:

```bash
tr2restore --check /yuneta/copies/tr_tracks/1798201046
tr2restore /yuneta/copies/tr_tracks/1798201046 /yuneta/store/tracks/tr_tracks
```

- It copies bytes and never links. With links, the first append of the restored store
  goes into the copy, and into the store that the copy came from.
- The directory must not exist. The restore writes `<directory>.new`, syncs it and
  renames it. To go back to a copy, stop the yuno, move the old store away and
  restore.
- A file that is missing, or shorter than its size, ends the restore with an ERROR that
  names it. A list that is not the one of the manifest does too, and so does a path out of the
  tree. Then there is no new directory.
- It keeps the mode, the `mtime` and the holes of each file. When root restores, it
  keeps the owner too, so the yuno can open its store.
- Root reads the copy of another user, restores in a directory of that user, and the user can change
  the two meanwhile. So the new directories are only of who restores until the last file is written,
  and each path is opened from the descriptor of the copy or of the new store, with no link in it.
  Then nobody can put a link inside the copy, or inside the new store, that takes root to another place.
- The two paths that you give are followed as they are, because `/yuneta` itself can be a link to
  another disk. If another user can change a directory above one of them, look at where it goes
  before you restore as root.

## 7. Shipping it

The copy of §3 is in the disk of the store. This section takes it to another machine.
`archive_sender` and `archive_keeper` do it, over the same frames (`C_PROT_TCP4H`, mutual TLS) as
the batches of an archive. A copy is not a batch: it can have a million files, and most of them are
the same as in the last copy.

### 7.1 Who does what

- **`C_COPY_SENDER`**, a second service of `archive_sender`, with a link of its own
  (`output_service`). The first copy of a store can take hours. A batch cannot wait behind it on
  the same link: `max_archive_bytes` removes the oldest ones that wait.
- **`C_COPY_KEEPER`**, a child of `C_ARCHIVE_KEEPER`, with all the copies. The keeper looks
  at the node and at its certificate, as for a batch, and gives the frames of the copies to its child.
  Each copy that arrives has a slice of the work in each turn of the loop.
- The layout and its rules (the list, the links, the names) stay in `timeranger2`, in
  `tr2_ship.h`. The two gclasses have the frames, the timers and the answers.
- A yuno can do one of the two works alone: an empty `archive_directory` in the sender, or an empty
  `backup_directory` in the keeper, leave only the copies.
- **One `archive_sender` for a node.** Its `C_COPY_SENDER` has a list of sources: the directories of
  copies, each one with one store or more, and the plain directories (§7.6). They go one after
  another by the same link. A directory of copies can have a `prefix`: then its stores are
  `<prefix>.<database>` in the keeper, and two stores of a node with the same database can go. `stores` is
  only for a store that names another one (§7.7):

```json
{"name": "copy_sender", "gclass": "C_COPY_SENDER", "kw": {
    "output_service": "__copy_side__",
    "copy_directories": ["/yuneta/store/copies"],
    "stores": [
        {"name": "tr_readings", "after": "treedb_myapp"}
    ],
    "directories": [
        {"name": "binaries", "path": "/yuneta/store/myapp/binaries",
         "after": "treedb_myapp", "exclude": ["*.part"]},
        {"name": "builds", "path": "/yuneta/store/myapp/builds", "after": "treedb_myapp"}
    ]
}}
```

### 7.2 How the sender knows that a copy is new

The last step of a copy makes the file `<copy_directory>/.ready/<database>` again (it removes the old
one, so it is another file each time). The sender
watches that one directory (`C_FS`), as it does with the archive. A mark says only "look": the
sender then reads the names of `<copy_directory>/<database>/` and takes the newest copy. It also
looks when it plays, and when its link opens.

**The sender remembers nothing on the disk.** It offers its newest copy, and a keeper that has it
says `stored` at once. So a restart of the sender costs one frame for each store.

Only the newest copy travels. When a newer one appears while one is on its way, the sender goes on
with the old one as long as its files are there. When `copies_kept` of the store removes them,
the sender leaves it and offers the new one. What the keeper received is not lost (§7.4).

**A copy that is on its way has no lock**, so a `copies_kept` or a `delete-copy` can take it out.
The change to the newer copy costs little: the keeper links from the `.part-` that it has, and asks only
for the files that are not there. So a first shipping that takes four days, with a copy each day,
ends. Each day it has to bring what changed in that day, and no more. A lock is worse: with a
sender that died, no copy goes out and the disk of the store fills.

### 7.3 The frames

A frame is a compact json, and `copy-data` adds a NUL byte and the bytes, as `data` does.

Each try of the sender has a number, `try`, in its `copy-begin` and in each `copy-data`. The keeper puts it in all
its answers, and the sender ignores an answer with the number of another try. **Why:** a copy that is offered
again has the same name, so an answer that comes late is as one of now.

| Frame | From | Fields | Answer |
|---|---|---|---|
| `copy-begin` | sender | `node`, `node_uuid`, `copy` (`<name>/<copy_id>`), `try`, `manifest`, `list_size`, `list_sha256` | `copy-stored`, `copy-want`, or `copy-refused` |
| `copy-want` | keeper | `copy`, `lines`: ranges of lines of `files.jsonl`, `[[from, to], ...]`, ascending. Line 0 is `files.jsonl` itself | the `copy-data` of each line, in that order |
| `copy-want` | keeper | `copy`, `line`, `have`, `have_sha256`: one file that grew (§7.4), the bytes of it that the keeper has, and their hash | the `copy-data` of that line, from `offset` `have` if the hash is the same, or from 0 |
| `copy-data` | sender | `copy`, `line`, `offset`, then NUL and the bytes. The last frame of a file has its `sha256` | `copy-ack`, or `copy-refused` |
| `copy-ack` | keeper | `copy`, `bytes` and `frames`: what came since the `copy-begin`. `files_here`, `bytes_here`: what is there of the copy, with the links | |
| `copy-stored` | keeper | `copy` | |
| `copy-refused` | keeper | `copy`, `msg` | tried again after `retry_period` |

```json
{"cmd": "copy-begin", "node": "node-b", "node_uuid": "...", "copy": "tr_tracks/1798201046", "list_size": 3512018,
 "list_sha256": "9f2c...", "manifest": {"database": "tr_tracks", "copy_id": "1798201046", "files": 41233}}
{"cmd": "copy-want", "copy": "tr_tracks/1798201046", "lines": [[0, 0]]}
{"cmd": "copy-want", "copy": "tr_tracks/1798201046", "lines": [[17, 17], [230, 233]]}
{"cmd": "copy-ack", "copy": "tr_tracks/1798201046", "bytes": 7812034, "frames": 912, "files_here": 38011, "bytes_here": 918273645}
```

- **The keeper asks, the sender obeys.** So neither has the list in memory: the keeper reads its
  file of the list while it works, and the sender reads its own one forward.
- **The window is in bytes** (`window`, 8 MB), not in frames. Most of the files of a store are small. With few
  frames in flight, the copy waits for the network and not for the disk. There are 1000 frames at most.
- While the keeper only links, no frame goes to it. It sends a `copy-ack` each second, so the sender can say
  what is left.
- **Several `copy-want` can be waiting**, so the sender always has work.
- **A keeper that is silent** for `answer_timeout` seconds (30 minutes) loses its turn: the sender leaves the copy,
  and the next source goes. The link stays. A `fsync()` of a slow disk can take minutes, so the time is long.

### 7.4 What the keeper does

```
<copies_directory>/<node>/<database>/
    store.json
    .part-<copy_id>/        the one that arrives, with arriving.json: its manifest, for the list
    <copy_id>/              store/, files.jsonl, manifest.json, as in §3
        arrival.json        when it was whole here, and what came by the network
        check.json          the result of its last check
<copies_directory>/.sources.json    since when each source is known, and when it was checked
```

1. It asks for the list, and compares it with `list_sha256`.
2. It reads the list, in slices. A directory: it makes it. A file: it looks for the same path, size
   and `mtime` in `.part-<copy_id>`, in the newest copy, and in a `.part-` of another copy. The first one
   that has it, with its `user.sha256` (§7.10), gives a link. If none has it, the keeper asks for it. It asks for no file of 0 bytes.
3. A file that arrives whole, with its `sha256`: `fsync()`, and only then its `mtime`. **The `mtime`
   is the mark of a file that is whole and in the disk.** So a link that closes, or a power cut, loses the
   files that were on their way and no other one.
4. No line is left: `fsync()` of the directories, the manifest, `rename()` to `<copy_id>`,
   `fsync()` of its directory. Then the copies over `copies_kept` go (the ones of the last days do not
   count, §7.5), and `copy-stored`.

- `fsync()` goes through the event loop (`yev_create_fsync_event()`), some at a time, so a disk that is
  slow does not stop the other channels.
- **A copy with the name of one that is whole here** is `copy-stored` with no transfer, if its list has the same
  sha256, or if the one here has no `user.sha256` in its list. That is a copy put there by hand, or one whose list a check found damaged. Its
  alert `copy_damaged` stays until the next copy. With another list it is refused: they are two copies of the same second (a clock that was set back). The
  next copy has another name.
- **A `.part-` stays when its channel closes**, not as the one of a batch. The next copy
  of the store that is whole removes it. There are 3 of them at most, besides the one that arrives: a node
  that begins copies and does not end them must not fill the disk. `delete-copy` of the keeper reaches it too: a wipe of sensitive
  data at the origin (§2) ends only when no copy has them, and one that did not finish is a copy.
- **A file that grew sends only its tail.** A content file of a store only grows, or is replaced. So
  when the keeper has the same path with a smaller size, it asks with `have` and `have_sha256`, the hash
  that it keeps with the file. The sender reads its first `have` bytes, in slices, and compares. The
  same: the keeper copies what it has (`FICLONE`, or a plain copy when the filesystem has no
  clones), adds the tail and checks the hash of the whole file. Another one, as in a `.md2` with
  flags that changed: the file is sent whole. **Why:** a history with a file for each year had
  1.1 GB in it, and 0.1 MB more each day. The disk of the keeper has a whole file for each
  copy, if the filesystem has no clones: then keep few copies.
- The flags of a record that changed after `T1` (§2) change the `mtime` of the file at the
  sender, not the one in the list. The next copy has the new `mtime`, so it brings the file again.
  One case is out: the `mtime` moves in steps of some milliseconds, the ticks of the kernel. A flag that is written in the
  same tick as the `T1` and as the last append of its file leaves the file as the list says it. The next copies take the old flag, until
  somebody writes in that file again.

### 7.5 What a peer can do

The list and the manifest are bytes of a peer. The keeper takes only: a node of its certificate, a
database that is one plain name, a `copy_id` of digits, and paths inside the tree
(`path_is_inside()`). It makes only directories and plain files. Two stores of a
node with a database of the same name: the second one is refused (`store.json`), as in §3. A path with more
than 30 directories is refused too: the removal of a copy walks 32, so nobody can remove that one. The
list of a copy that is refused for what the list says does not stay in the disk. A node can have
`max_sources_per_node` names (200): each one is a directory that the keeper makes, and that each look at the copies reads.

**A node must not empty its own history.** Who controls a node can send bad copies, and `copies_kept` of
them are enough to remove the good ones. So a copy that arrived in the last `min_kept_days` (2 by default), by
the clock of the keeper, stays and does not count for `copies_kept`. The good ones are there for those days, and
the operator has them to see that something is wrong. Those days have a limit too, or a node fills the disk with
copies that stay: at most 50 copies of a source in one day, and the next one is refused. And a `copy_id` that is more than one hour after that clock is
refused. If the keeper takes it, it is the newest one, and never `late`, until that time comes.

A copy that leaves less than `min_free_percent` of the disk of the keeper, or of its inodes, is refused, and the
keeper has the alert `copies_disk_low`. **Until the list is linked, the limit is half of that percent.** The list is
small, and the links take no disk. So a copy that did not end gives the files that it has to the next one, in a disk
that is a little low, and only then it goes. Before a refusal, the copies that did not end go. The alert is over with a whole
copy of that source, or 3 hours after the last refusal: a node that has no more copies does not leave it on for ever. It looks at the room before it asks for the list, when it ends the list (it knows
the bytes to ask for, before the first file), and with each part that arrives, because others write in that
disk meanwhile.

The sender reads each file from the directory of its tree, open, and follows no symbolic link in the path
(`openat2()`). It looks at its type, its size and its `mtime` before it sends the first byte. So nobody that
can write in a plain directory (§7.6) can make it send a file from another place.

### 7.6 A plain directory

A directory of files that is not a store, for example the binaries that a node keeps. The
sender makes its list, in a directory of its own, and from there it is a copy, with `"kind": "directory"`
in its manifest.

- **The keeper has versions of it, and not a mirror.** They are copies as the ones of a store, linked
  between them, `copies_kept` of them. A file that somebody removes at the origin by mistake is in the
  older ones. A version costs the files that are new in it.
- `exclude` has patterns of names (`fnmatch()`). A file that is written with another name and then
  renamed is excluded with the first one: `*.part`.
- Its files are not linked at the origin. The sender looks at each file after it read it. If its size or its
  `mtime` are not the ones of the list, the sender makes a new list and offers a new copy. The files
  that arrived are linked in it.
- **It goes after a store**: `"after": "<name of the store>"`. When the records of a store name
  files of the directory, the directory is listed only when the keeper has the copy of the store. So each
  file that the copy names is in the keeper, or somebody removed it later. Several directories can go
  after the same store. One directory cannot go after another one.
- A symbolic link is not sent, nor a pipe, a socket or a device, nor a file whose name is not UTF-8. The
  sender says how many there are, with a WARNING, when it makes the list.
- `name` is a name of its own in the node: the keeper has one directory for each name, and a store with that
  database is another one.
- **With no `after`, it has `"at": "HH:MM"`**, the local time of a version each day, as `copy_at` of a store.
- The lists are in `<lists_directory>/<name>/<copy_id>/`, the last one of each directory. So the sender
  that starts again looks there, and does not make another version of what the keeper has: with an `after`,
  the manifest says the copy of the store that the list went after. Without it, the time of the
  list says if one of `at` is missing.
- A list with a time that has not come (a clock that was wrong) does not go: the sender makes another one.
- A directory whose files change all the time never ends. After 3 lists one behind another, the sender
  waits for `retry_period`, and says it.

### 7.7 The order between two stores

The records of a store can name records of another one: a treedb with the runs, and a store with the
readings of each run. What counts there is the time of the copies, and not the order of the
shipping. **The store that is named has its copy later than the store that names it.** Then each name
of the first copy is in the second one. Two times of `copy_at` do it, one in the `kw` of each store:

```json
"kw": {"path": "/yuneta/store/myapp/treedb_myapp", "copy_at": "03:00"}
"kw": {"path": "/yuneta/store/myapp/tr_readings", "copy_at": "03:20"}
```

Two times are not a promise. A yuno that did not run at those times makes both copies 10 seconds after its
start, and a copy that failed is tried again an hour later. Then the copy of the store that is named
can be the earlier one. So the restore looks at the times, and not at the days: take a copy of the
first store, and the oldest copy of the second one with a later `copy_id` (it is the time of the
copy). If there is none, take the previous copy of the first store. **It needs two copies of each
store in the keeper**, at least. The sender says it with a WARNING, when it has the names of the two
stores: `"after"` in `stores` (§7.1). It sends the copy all the same, because each copy is good by
itself.

### 7.8 When it does not work

A copy that does not arrive is the failure that nobody sees until the day of the restore. Each
side has its alert:

- **The sender**: `copy_not_shipped`, when the newest copy of a source waits more than
  `copy_alert_after` seconds, with the cause. It is over when the keeper says `copy-stored`. After a start the
  sender does not know what the keeper has, so it waits: 10 minutes with the link closed, from the start or from
  the moment that the link closed, and `copy_alert_after` with the link open.
- **The keeper**: `copy_late`, when the newest copy that it has of a source is older than its hours.
  If the machine of the origin dies, only the keeper is there to say it. The configuration names the
  sources, so one that never arrived has its alert too:

```json
{"expected_copies": {"node-b": {"treedb_myapp": 30, "binaries": 30}}}
```

  The age is the one of the `copy_id`, the time of the copy at the origin. The timer of the keeper is
  set for the first source that will be late.

### 7.9 The way back

The copy in the keeper has the layout of §3, so `tr2restore` reads it there. To restore in a new
machine: send the directory of the copy to it (`rsync -a`), and run `tr2restore` there. The files have the
owner and the mode of the keeper, so change the owner if the store is of another user.

A version of a plain directory needs no program. Its files are in `<copy_id>/store/`, and a copy
of them (`cp -a`) is the restore. Never a link: the keeper has the same file in several versions.

### 7.10 What can be asked

A copy that nobody can list is a copy that nobody trusts. Three commands answer the three
questions, and each one gives rows with the same fields always. A text field with no value is `""`, and a
time with no value is 0. The times are numbers, seconds of UTC. **The directory of the store at its node
joins the three lists**: `path` in the first one, `origin` in the other two, with `node_uuid`. The lists have no
pages: the limits of §7.5 and `copies_kept` bound their rows.

**Which stores does this node have, and which one has no copy?** `list-stores` of the agent
(role `agent-read`), one row for each store that a yuno of the node opened to write:

| Field | |
|---|---|
| `yuno_id`, `yuno_role`, `yuno_name` | The yuno. The stores of the agent have `yuno_id` `""` |
| `yuneta_version` | The SDK of its binary |
| `running`, `open` | The yuno runs. It opened the store since it started |
| `state` | `copied`: it has a copy. `no-copy`: it can have one, and there is none. `cannot`: nothing can copy it. `unknown`: the yuno does not say its stores |
| `why` | Why it is not `copied`, in words |
| `path`, `database` | The directory of the store, and its name in a copy |
| `gobj` | The service `C_TRANGER` that has it. `""`: the program opened it with no `C_TRANGER`, so its `state` is `cannot` |
| `encrypted` | It encrypts its records |
| `copy_directory`, `copy_at`, `copies_kept` | As in §8. An empty `copy_directory`: it has no copy |
| `last_copy_id`, `last_copy_t`, `last_copy_files`, `last_copy_bytes` | The newest copy |
| `last_try_t`, `last_try`, `last_try_cause` | When the last work of a copy ended, `ok` or `failed`, and the cause |
| `seen_t` | When the yuno last said it |

```bash
ycommand -c 'list-stores'
ycommand -c 'list-stores no_copy=1'
```

- **The yuno says its stores to the agent**, in the status that it sends when it connects and when
  something changes, and the agent keeps them (`yunos_stores`, as `yunos_min_sdk`). So the stores of a
  yuno that does not run are in the list.
- The agent reads the newest copy in the disk when somebody asks. So that part is of now, also for a yuno that
  does not run.
- A store leaves the list when its directory does not exist, or when its yuno is deleted. One that the yuno
  does not open any more stays, with `open` false: its data is still in the disk.
- **A yuno built with an SDK before 7.41.0 does not say its stores, and it has a row**, with `state` `unknown`
  and an empty `path`. "It has no copy" and "nobody knows" are two answers.
- The size of the store is not in the list: to know it, somebody has to walk the tree. `last_copy_bytes`
  costs nothing.

**What does the keeper have?** `list-copies` of `archive_keeper`, one row for each copy, and one for each
source of `expected_copies` that has none:

| Field | |
|---|---|
| `node`, `node_uuid` | The node of the certificate, and the uuid that the sender says |
| `name`, `kind`, `origin` | The database or the name of the directory, `store` or `directory`, and its directory at the node |
| `copy_id`, `t` | The copy, and its time at the origin |
| `state` | `whole`, `arriving`, or `missing`: it is expected, and it never came |
| `files`, `bytes` | The ones of the manifest. With `arriving`, what it has to have |
| `bytes_new` | What came by the network for it. The rest are links to the files of other copies, so the sum of `bytes` is not the disk that they take |
| `files_here`, `bytes_here` | With `arriving`, what is already in the disk |
| `arrived_t` | When it was whole here |
| `path` | Its directory in the keeper |
| `encrypted`, `min_read_version` | As in the manifest |
| `expected_hours`, `late` | The hours of `expected_copies`, 0 if it is not there, and if the newest copy of the source is older |
| `check`, `checked_t` | `""`: never read again. `checking`, `ok` or `damaged`, and when |
| `damaged_files`, `damaged` | How many files, and the paths of the first 20 |

```bash
ycommand -c 'command-yuno yuno_role=archive_keeper service=archive_keeper command=list-copies'
ycommand -c 'command-yuno yuno_role=archive_keeper service=archive_keeper command=list-copies copy_node=node-b copy_name=tr_tracks'
ycommand -c 'command-yuno yuno_role=archive_keeper service=archive_keeper command=check-copy copy_node=node-b copy_name=tr_tracks'
```

- **`check-copy`** reads the files of a copy again and compares each one with the `sha256` that it had when
  it arrived (`user.sha256`, an extended attribute: it goes with the file, so the links have it too). With no
  `copy_id` it takes the newest copy. It answers at once and works in the background, one copy at a time and in
  slices. The result is in `list-copies`.
- **`check_days`** does it alone: the newest copy of each source is read again when the last check of the source is
  older than those days (30 by default, 0 never). The time is of the source and not of the copy, because a copy
  with its check does not stay as long as those days. **Why:** with hard links, a file that the disk damaged is
  damaged in all the copies, and nobody sees it until the restore.
- The list has its `user.sha256` too, and the check reads it first. With a damaged list nobody knows what the files
  must be, so the check ends there and says that `files.jsonl` is damaged.
- A damaged file raises the alert `copy_damaged`, and loses its `user.sha256`. So the next copy does
  not link it: it asks for the file again. The result stays in `check.json`, next to the manifest.
- **`delete-copy copy_node=<node> copy_name=<name> copy_id=<id>`** takes a copy out, also one that is
  arriving (§7.4). If it is the newest one of its origin, it comes again: one that was arriving, about a minute
  later, and a whole one when the sender starts again. So after a wipe (§2), delete it first in the machine of the
  store, and then here.
- The names of the parameters have `copy_` because `command-yuno` takes a parameter with the name of a field
  of the yuno as a filter.

**What is still to go?** `list-sources` of `C_COPY_SENDER`, one row for each source:

| Field | |
|---|---|
| `name`, `kind`, `origin`, `after` | The source, `store` or `directory`, where it is, and the one that goes before |
| `state` | `stored`, `sending`, `waiting` (for the link, for its turn, or a directory for its store), `failed`, or `no-copy` |
| `newest_copy_id`, `newest_t` | The newest copy in this node |
| `stored_copy_id`, `stored_t` | The last copy that the keeper said that it has, since this yuno started |
| `sending_copy_id`, `sending_since_t` | The copy that is on its way, and since when |
| `files`, `bytes`, `files_left`, `bytes_left` | The ones of its manifest, and the part that the keeper does not have |
| `since_t` | Since when the newest copy waits. 0: it does not |
| `cause` | Why it is not in the keeper: the last refusal, or the link that is closed |

### 7.11 What comes later

- **The way back with no SSH.** A sealed node has none. The keeper sends a copy to a node, with the
  same frames in the other direction.
- **The certificates.** Mutual TLS needs a client certificate for each node, and today somebody makes it by
  hand. The identity of the agent of the node can sign one.

## 8. `C_TRANGER`

| Attribute | Default | |
|---|---|---|
| `copy_directory` | `""` | Absolute, on the filesystem of the store and out of it. Empty: `copy-store` is refused. Configuration, never a parameter: a peer must not choose where the files of the store go |
| `copies_kept` | `1` | A new copy that is whole removes the oldest ones. `0`: it removes none |
| `copy_at` | `""` | A copy each day at this local time, `"HH:MM"` |

| Command | Permission | |
|---|---|---|
| `copy-store` | `write` | Starts the job and answers at once |
| `list-copies` | `read` | The copies, the job that is on, the end of the last one, and the time of the next one |
| `delete-copy copy_id=<id>` | `delete` | Takes a copy out of the list. Its files go in the background |

- **Slices.** 5 ms of work and 5 ms of rest, on a `C_TIMER0` that is made at the first copy. The
  rest is shorter than the one of the compression, because a store that is written all the
  time has to be caught up.
- **`copy_at` looks at the copies, not at a memory of its own.** If the newest copy is
  older than the last time of `copy_at`, a copy is missing. So a yuno that did not run at that time
  makes the copy 10 seconds after its start, and a restart does not make a second one.
- **A copy that fails** raises the alert `store_copy_failed` with the cause. With `copy_at`, the yuno
  tries again each hour. The first good copy ends the alert.

## 9. Tests

- `tests/c/timeranger2/test_store_copy.c`. Between each two units of the job, a random
  operation of the store. The restore is, byte by byte, the store of `T1`. The control: the
  same with the notes of the removals dropped, and there the test sees a difference. A disk that
  does not confirm, and the job closed while the loop writes, have a case too.
- `tests/c/c_tranger/test_c_tranger_copy.c`. The attributes, the commands and the alert.
