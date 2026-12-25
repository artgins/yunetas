# Design: a coherent copy of a live store, and its restore

Status: **DESIGN** (2026-12-25). Nothing is written yet. It answers the entry
*"A copy of a live store"* of `TODO.md` §5. The live replica of that entry is not here.

## 1. The problem

The live data of a store has no copy out of its disk.

- `archive_sender` ships only the files that a purge took out of the store.
- `export-db` gives the state of a treedb, not its history.
- `cp -a` or `rsync` of a store that works is not a copy. It takes minutes, and the
  master writes meanwhile. The copy has the user of the end and not the department of
  the beginning, or a row of the index with no content.

Today the only good copy is the one of a yuno that does not run.

## 2. What the copy promises

The copy is the store at one instant, `T1`, between two events of the yuno.

- Every record appended before `T1` is there, and no record appended after `T1`.
  This is true for all the topics and keys together, so a treedb has no link to a
  node that is not in the copy.
- A key, a topic or a file that the store removed before `T1` is not there.
- **The flags of a record can be newer than `T1`.** `tranger2_write_user_flag()` and
  `tranger2_delete_instance()` write in a row that exists. The copy shares its files
  with the store (§3), so it shows them until somebody ships or restores it. A wipe
  of sensitive data (`zero_payload`) reaches the copy too, and that is good.
- The copy of an encrypted store is encrypted with the same keys. It has no key.
  The manifest says `encrypted`, and who restores needs the file of keys
  (`export-store-key` of the agent).
- The yuno never stops. It works in slices of some milliseconds. The last slice
  is the one that takes `T1`.

## 3. The copy on disk

```
<copy_directory>/<database>/<t>/
    store/              the tree of the store: hard links of its files
    files.jsonl         one line for each file: its path, size and time
    changes.jsonl       the lines that replace a line of files.jsonl
    manifest.json
<copy_directory>/.ready/<database>%2F<t>
```

```json
["raw_tracks/keys/dev1/2026-12-25.md2", 288000, 1798201046123456789]
["raw_tracks/keys/dev1/2026-12-25.json", 3512018, 1798201046123456789]
["raw_tracks/keys/dev7/2026-12-01.json", -1, 0]
```

```json
{
    "database": "tr_tracks",
    "t": 1798201046,
    "files": 41233,
    "bytes": 18230112344,
    "encrypted": false,
    "min_read_version": "",
    "sdk": "7.39.0"
}
```

- **Hard links, and a size for each file.** A file of the store only grows. So the
  copy of a file is its first `size` bytes, and nobody has to copy the bytes. A
  reader of the copy takes `size` bytes of each file and never more.
- A size of `-1` in `changes.jsonl` says that the file is not in the copy: the store
  removed it while the copy was made.
- The time is the `mtime` in nanoseconds. Who has the last copy uses it, with the
  size, to know which files did not change (§7).
- The list is on the disk and not in `manifest.json`, because a store can have a
  million files, and the yuno must not have them all in memory.
- `<t>` is the time of `T1` in seconds. A name that starts with `.` is not a copy:
  the job builds it as `.new-<t0>`.
- `__timeranger2__.json` is linked too. It is the file of the lock, so an SDK that
  opens `store/` as master gets the refusal of a second master. Do not open `store/`:
  it goes on growing with the store. Restore the copy (§6).

What is not in the copy: `disks/` of each topic (the signals to the followers), and the
names of a work that did not finish (`*.new`, `*.tmp`, `.new-*`, `.deleted_key.*`).

## 4. How it is made

The store already remembers each file and directory that it touches, for
`tranger2_start_sync()` (`tr2_sync.h`). It touches a path when it OPENS the file to
write, not in each append, and a sync closes the files that are open to write. The copy
uses the same calls, so **the path of an append has no new step**.

1. **Start.** Remove the `.new-*` of a job that died. Make `.new-<t0>`. Close the files open to write.
   From here on, `tr2_touch_path()` notes each path in a set of the job.
2. **Walk**, in slices. For each directory of the store: make it in the copy. For
   each file: link it, and write its line.
3. **Catch up**, in slices. Take the set and start an empty one, and close the files
   open to write. For each path of the set, look at the file again: link the inode that it
   has now, and write its line in `changes.jsonl`. Repeat while the set is large. Each
   round takes less than the one before, because it is what the yuno wrote in the
   time of the last one.
4. **`T1`.** When the set is small (`COPY_LAST_FILES`), or after `COPY_MAX_ROUNDS`
   rounds, do it whole in one slice. Nothing can write between its first file and
   its last one: a yuno has one thread.
5. **End.** Write `manifest.json`, `fsync()` the three files and the directory, `rename()`
   `.new-<t0>` to `<t>`, and create the mark in `.ready/`. Remove the copies that are more than
   `copies_kept`, in slices.

**A path that is gone.** Today the store touches the parent of a file that it removes.
A look at a whole `keys/` directory with 100,000 keys has no place in the last slice. So
each place that removes a name says the name: `tr2_touch_gone(tranger, path)`. They are
eight: a key deleted, a topic deleted or renamed by a backup, a file purged, the
base of a purge that did not happen, the file that a compression replaced, the marker of the
keys, and a blob of a treedb (two).

**Memory.** The set has the paths that the yuno writes during one round. The walk
has one open directory for each level.

## 5. When something fails

| What | Then |
|---|---|
| The yuno dies during the job | a `.new-*`, that the next job removes. The store has nothing to undo |
| A power cut after the end | the links or the sizes can be less than the list says. Who reads the copy sees it (a file shorter than its size) and refuses the copy |
| The disk is full, a link that fails | the job ends with an ERROR and removes its `.new-*` |
| `copy_directory` on another filesystem, inside the store, or holding it | refused at the start, as `archive_directory` (`DESIGN-retention.md` §12.4) |
| The tranger is a replica, or lost its lock | refused. A job that is on ends |
| A second `copy-store` with one on | refused |

**The disk.** A copy takes no space when it is made. It takes the files that the store
purges, compresses or deletes after `T1`, until somebody removes the copy.

## 6. Restore

`tranger2_restore_copy(copy, directory)`, and the utility `tr2restore`:

```bash
tr2restore --list /yuneta/copies/tr_tracks/1798201046
tr2restore /yuneta/copies/tr_tracks/1798201046 /yuneta/store/tracks/tr_tracks
```

- It copies bytes and never links. With links, the first append of the restored store
  goes into the copy, and into the store that the copy came from.
- The directory must not exist. The utility writes `<directory>.new`, syncs it and
  renames it. To go back to a copy, stop the yuno, move the old store away and
  restore.
- A file that is missing, or shorter than its size, ends the restore with an ERROR that
  names it. Nothing stays with the final name.
- It keeps the holes of a file: a content that goes on after its compressed part starts
  with one.

## 7. Shipping it

`archive_sender` ships the batches of an archive. A copy is a tree of many files, and
most of them are the same as in the last copy. So the two yunos learn a second kind of
batch, in the `native` transport:

1. The sender sends the list.
2. The keeper compares it with the list of its last copy of that store. It links
   from its last copy each file with the same path, size and time, and asks for the rest.
3. The sender sends them, `size` bytes of each one, with their sha256. The keeper
   makes the copy whole, as it does with a batch, and says `stored`.

A daily copy then costs the files of the day. The first one costs the whole store.
This section is a contract to complete before it is written. It goes in the release after
the one of §4 and §6.

## 8. `C_TRANGER`

| Attribute | Default | |
|---|---|---|
| `copy_directory` | `""` | Absolute, on the filesystem of the store and out of it. Empty: `copy-store` is refused. Configuration, never a parameter: a peer must not choose where the files of the store go |
| `copies_kept` | `1` | A new copy that is whole removes the older ones. `0`: it removes none |

| Command | Permission | |
|---|---|---|
| `copy-store` | `write` | Starts the job and answers at once |
| `list-copies` | `read` | The copies, the job that is on, and the end of the last one |
| `delete-copy copy_id=<t>` | `delete` | |

```bash
ycommand -c 'command-yuno id=<id> service=tranger command=copy-store'
ycommand -c 'command-yuno id=<id> service=tranger command=list-copies'
```

```json
{
    "copies": [{"copy_id": "1798201046", "files": 41233, "bytes": 18230112344}],
    "working": null,
    "last": {"copy_id": "1798201046", "result": 0, "comment": "", "seconds": 12, "rounds": 3, "last_slice_ms": 4}
}
```

Nothing starts a copy by itself: who wants one each night asks for it.

## 9. Tests

- A store with every kind of file (compressed, purged, encrypted, blobs, a topic
  backup). A copy, a restore, and the two stores read the same.
- Between each two slices of the job, a random operation of the store: append, late append,
  batch, new key, key deleted, topic created and deleted, purge, compression. At `T1` the test
  notes what the store has. The restore must have the same, and nothing of what
  comes later. With a fixed list of seeds.
- The same without `tr2_touch_gone()`: the test must fail.
- A file cut, or missing: `tr2restore` refuses.
- `perf_timeranger2`: an append with no job, and one with a job on.
