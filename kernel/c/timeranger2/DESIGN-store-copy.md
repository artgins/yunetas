# Design: a coherent copy of a live store, and its restore

Status: **IMPLEMENTED** (2026-12-25), off by default: `copy_directory` of `C_TRANGER`, or
`tranger2_open_copy()`. The shipping of §7 is **not written yet**. The live replica of the entry
*"A copy of a live store"* of `TODO.md` §5 is not here.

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
  delete the copies that are older than it (`delete-copy`), in each machine that has them.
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
  name. The second one is refused, because `copies_kept` removes the oldest copies of the directory.
- The list is on the disk and not in `manifest.json`, because a store can have a
  million files, and the yuno must not have them all in memory.
- **Do not open `store/`.** It goes on growing with the store. `tranger2_startup()` refuses a
  master there, because its writes go in the files of the store that the copy came from.

What is not in the copy: `disks/` of each topic (the signals to the followers), and the
names of a work that did not finish (`*.new`, `*.tmp`, `.deleted_key.*`).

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
   the copy that the store wrote in the last minute. The kernel already wrote the older ones.
   The event loop of the yuno does it (`tr2_sync.h`), so the job has nothing to do meanwhile.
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

## 7. Shipping it (not written yet)

`archive_sender` ships the batches of an archive. A copy is a tree of many files, and
most of them are the same as in the last copy. So `archive_sender` and `archive_keeper` learn a
second kind of batch, in the `native` transport:

1. The sender sends the list.
2. The keeper compares it with the list of its last copy of that store. It links
   from its last copy each file with the same path, size and time, and asks for the others.
3. The sender sends them, `size` bytes of each one, with their sha256. The keeper
   makes the copy whole, as it does with a batch, and says `stored`.

A daily copy then costs the files of the day. The first one costs the whole store.

What the contract has to say before it is written:

- **How the sender knows that a copy is new.** A mark, as the `.ready/` of the archive.
- **A plain directory is a batch too**: a directory of files that is not a store, for example
  the binaries that a node keeps. It has the same protocol, and the sender makes its list. Its
  files are not linked in a copy, so a file that changes while the sender reads it is sent again.
- **The order.** When the records of a store name files of such a directory, the directory is
  sent AFTER the copy of the store. Then each file that the copy names is in the keeper, or was
  removed later.
- **The keeper has its own number of copies**, different from `copies_kept` of the store.
- **The way back.** The keeper has the copy with the layout of §3, so `tr2restore` reads it
  there. To restore in a new machine: send the directory of the copy to it (`rsync -a`), and run
  `tr2restore` there.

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
