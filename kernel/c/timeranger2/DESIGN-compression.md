# Design: compressed files in timeranger2

Status: **IMPLEMENTED** (2026-12-23), and off by default. The master of a store
compresses the content of the old files of a topic, in blocks. A program that
reads the store sees no difference. It is the companion of
[`DESIGN-encryption-at-rest.md`](DESIGN-encryption-at-rest.md): the two
features work together, with compression first and encryption second.

## 1. Use it

In a yuno, name the topics and the days in the configuration of its
`C_TRANGER`:

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "master": true,
    "compress_after_days": {"tracks": 7}
}
```

By hand, with a command. The work goes on in the background, and
`compress-info` says how it goes:

```bash
ycommand -c 'command-yuno id=<id> service=<tranger> command=compress-key-files topic_name=tracks before=2026-12-01'
ycommand -c 'command-yuno id=<id> service=<tranger> command=compress-info'
ycommand -c 'command-yuno id=<id> service=<tranger> command=expand-key-files topic_name=tracks'
```

From C, with `tranger2_open_compress()`:

```c
tranger2_compress_t *job = tranger2_open_compress(
    tranger, "tracks", "", time_in_seconds() - 7*24*60*60, TRANGER2_COMPRESS
);
while(tranger2_compress_step(job, 5) > 0) {     // 5 milliseconds
    // let the yuno work: come back in the next turn of the loop
}
tranger2_close_compress(job);
```

**Before you compress a store, read this:**

- **Update first every program that reads the store.** An SDK of 7.35 or
  before does not know the compressed files. It reads the rows of the md2 and
  does not find their content. Since 7.38.0
  [the store says which SDK can open it](DESIGN-encryption-at-rest.md#a-store-says-which-sdk-can-open-it),
  and the agent refuses a snap with an older one.
- **Before you go back to such an SDK, expand the store** with
  `expand-key-files`. Take the topic out of `compress_after_days` first. If you
  do not, the next pass compresses it again.
- **Do not copy a live store with `cp`.** A file can disappear while the copy
  is on, because its compressed file took its place. Use the archive of
  `tranger2_archive_key_files()`, or stop the yuno.

## 2. What was measured

Four real stores of this machine, 12 MB of each one, zstd at level 1. The
figure is how many times smaller the content becomes:

| Store | One record alone | One record, with a dictionary of 32 KB | Blocks of 20 records | Blocks of 100 records | Blocks of 64 KB |
|---|---|---|---|---|---|
| Telemetry A | 1.5 | 3.6 | 4.9 | 5.7 | 5.8 |
| Telemetry B | 1.5 | 6.4 | 14.0 | 21.4 | 21.5 |
| Telemetry C | 1.5 | 5.9 | 11.4 | 16.5 | 16.7 |
| Queue | 1.8 | 14.7 | 23.0 | 63.7 | 58.3 |

A block of 64 KB costs 0.24 to 0.82 microseconds per record to compress, and
0.14 to 0.30 to expand. The md2 files are 4 to 6 % of these stores, and they
are not compressed.

**Level 1 is the level.** On nine files of real stores, levels 2 and 3 won 4 %
of size at most, and lost up to 8 % in other files. Level 6 won up to 19 % in
four files and lost up to 8 % in the other five, and it was two to nine times
slower.

`perf_timeranger2 compress` measures the feature: 200 000 records of a device
in one key and ten files, with positions made at random.

| | Plain | Compressed |
|---|---|---|
| Size of the content | 39.1 MB | 4.4 MB |
| Load of the key in order, per record | 2.75 µs | 2.61 µs |
| One record here and one there | 7.3 µs | 40 µs |
| Open of the topic | 116 µs | 284 µs |

To compress them costs 1.2 microseconds per record, one time, with the write to
the disk. To expand them costs 1.3. In a run of this phase alone, with a disk
that has nothing else to write, they cost 0.5 and 0.7. The figures are of the
study of 7.36.0 (`performance/reports/7.36.0.json`).

A store that compresses nothing pays nothing. An append makes the same
instructions as before the change. The time of an append in 100 keys moves by
4 % with the place of the code in the binary, in the two versions. With the
functions of the two aligned in the same way, the new one is 1.5 % faster. The
reads are between -1.7 % and +1.1 %. A binary grows by 1 MB (0.4 MB of code).

## 3. Why blocks of closed files

Three shapes were studied:

1. **Record by record.** The records are small, and one small record gives a
   compressor almost nothing to learn from: 1.5 times smaller. A dictionary
   for each topic helps, but blocks are better in the four stores. It also
   costs each append, and somebody must train the dictionary.
2. **Closed files, in blocks.** The appends do not change, because the file of
   today is plain. It has the best ratio of the three. This is the one that is
   implemented.
3. **Outside the store.** A file system that compresses, or the compression of
   the archive batches by the process that sends them. Both need no code, and
   both are still possible.

`sf_zip_record`, the bit of the md2 row for a record compressed alone, is
still not implemented. Do not declare it in a topic.

## 4. The file

`<file_id>.zjson` takes the place of `<file_id>.json`. The md2 file does not
change, not one byte. So the offsets, the pages, the times, the flags and the
`g_rowid` of each record are the same.

```text
header    16   magic "TR2ZJSON", version, codec, flags
blocks         one after another
table          one entry of 24 bytes per block, packed as a block
trailer   32   offset of the table, its size, number of blocks,
               size of the content, magic "NOSJZ2RT"
```

A block holds whole records, up to 64 KB of the content. A larger record has a
block of its own. Each block has a checksum. To read a record, the reader looks
for its offset in the table and expands one block. The last eight blocks stay
in memory, so a read in order expands each block one time.

The file is written with another name (`<file_id>.zjson.new`), synced to the
disk and renamed. Nothing changes it after that. The format is in
`src/tr2_zip.h`.

## 5. What happens to a compressed file

| What | What the store does |
|---|---|
| A late record (its time is of an old day) | A new `<file_id>.json` holds it. The file starts with a hole of the size of the compressed content, so the offsets go on, and the hole takes no disk. When its records pass 64 KB, the next pass joins the two files. |
| `tranger2_delete_instance()` with `zero_payload` | The record is wiped: the file is written again without it, and the other blocks are copied as they are. The mark of its row reaches the disk first, so a power cut leaves no live record with nothing in it. The call returns when the new file is on the disk. That is 1 to 2 ms for each MB of the compressed file, 85 ms for one of 57 MB. It needs room for that copy. When it fails (a full disk), it answers -1 with a CRITICAL, the content stays, and the same call can be done again. |
| `tranger2_delete_key_files()`, `tranger2_archive_key_files()` | They take the `.zjson` file as the others. A batch of the archive holds it compressed. |
| A follower (another process) with the old file open | It reads the records it knows from the old file. When a row is not there, it opens the path again. The old file stays on the disk until the follower closes it, with the content of a record that was wiped after that (below). |
| `tranger2_expand_key_files()` | The `.json` has the same bytes as before the compression. In a store with keys each record is encrypted again. |

A crash loses nothing. At each step the store has the content whole in one
file, or in two:

| The process ends | What is on the disk | Who cleans it |
|---|---|---|
| While the file is written | The `.json`, and a `.zjson.new` with no end | The next open of the topic by a master removes the `.new` |
| After the rename, before the `.json` is removed | The content in the two files | The next pass, also when a late record went after it. The reads are good meanwhile |
| While the file of a late record is made | The `.zjson`, and a `.json.new` | The next open of the topic by a master |

**Two kinds of files are not compressed because there is nothing to gain**: one
of 4096 bytes or less, and a file of late records of less than 64 KB. The
report does not count them.

**A file is left as it is, and the report counts it in `files_left`,** in these
cases. The report names the first 20 with the cause:

- It was written in the last 10 seconds, or while the job was on.
- It does not get smaller.
- A check of its rows, its content or its keys fails.
- It has records of two groups of keys (§7).
- It has plain records whose rows say `sf_cipher_record`. Only a topic that was
  created with that flag up to 7.35.0 has them, when the flag did nothing.
- Another job has it in hand.

After an `expand-key-files`, read `files_left` before you go back to an SDK of
7.35 or before. If it is not 0, wait 10 seconds and expand the topic again. Then
stop the yuno and delete `__timeranger2__.min_sdk` of the store, or
`activate-snap` needs `ignore_min_sdk=1`.

Each block is decrypted, decompressed and compared with the content before it
is written. The `fsync()` of the file says if the disk took it. Then the old
files are looked at again: if somebody wrote in them meanwhile, the new file is
dropped and the next pass tries again.

**The old bytes stay in free blocks of the disk.** To compress, to expand and
to wipe a record of a compressed file, the store writes a new file and removes
the old one. Nothing writes over the blocks of the old one, and a tool that
reads the raw disk can find them until the disk uses them again. The wipe of a
record in a plain file writes zeros in its place. If you must erase a person's
data also from the raw disk, use a group of keys for that person and delete its
keys, or an encrypted disk.

**A follower can hold a content that was wiped.** Its iterators and its pages
skip the record at once, because the row says that it is deleted. But the old
file is open there, so its bytes are on the disk. And
`tranger2_read_record_content()`, which does not look at the mark, gives the
content to a program that kept the row of before. The follower closes the file
when it closes the topic, or when it stops. After you wipe the data of a person
in a compressed file, restart the yunos that follow the store:

```bash
ycommand -c 'kill-yuno id=<id of the follower>'
ycommand -c 'run-yuno id=<id of the follower>'
```

It is so also for a file that the follower opened before the compression. In a
plain file that nobody compressed, the zeros are in the same file, and each
reader sees them.

**A damaged block loses its records, and only them.** Each record of the block
that is read gives a CRITICAL in the log. The records of the other blocks are
read as always. If the whole `.zjson` file is lost and the `.json` of its late
records is there, the late records are read. Each one of the others gives a
CRITICAL.

## 6. The job

The master does it, in its own loop. There is no thread. A slice works about 5
milliseconds and leaves 20 to the yuno. One unit of work is 64 KB of content,
or the sync of a file that is finished, so a slow disk can make a slice longer.
No lock is held between two slices.

The store can change between two slices, and then the job leaves the file that
it has in hand and begins it again. It does that in these cases:

- A record of the file is wiped, or a late record makes its new `.json`.
- The keys of the store or of a group change (`reload-keys`).
- The topic is closed. If it is open again in the next slice, the job goes on.
  If it is not, the job ends, and the report has `failed` true.

`C_TRANGER` makes a pass 10 seconds after its start, and then one each hour.
A work asked by command does not put the pass off. Only the topics of
`compress_after_days` that are open are looked at. A pass does not look again
at a file that the same process looked at before, compressed or left as it is.
It looks at it again in these cases:

- A late record goes to the file, or a record of it is wiped.
- The files of keys are read again (`reload-keys`).
- The file was left for a cause that goes away: another job had it, somebody
  wrote it, no memory, no free descriptors, a read that failed.
- The keys of its records are not here. They can come back with no notice, for
  example with a disk that is mounted late. So each pass looks for them, and a
  WARNING says it one time. It costs some 30 microseconds for each file.

If you say the group of a key, no file is looked at again. The keyring of a
file comes from its records, not from the group of today.

If a
topic is not open, `C_TRANGER` looks for it again each minute, four times. If it
is still not open, a WARNING says it one time, and each hourly pass looks for
it. `compress-info` lists these topics in `not_open`.

Only a topic whose file ids sort as time has old files
(`tranger2_mask_sorts_as_time()`). The queues have a fixed file name, so they
are not compressed: their records live a short time.

## 7. With encryption

In a store that encrypts, each block is encrypted after it is compressed. The
table is encrypted too. The rows of the md2 do not change.

Six things to know:

- **A compressed file keeps the keys of its records.** If they were written
  with the keys of a group, the file is encrypted with the keys of that group,
  also when the key belongs to another group today. So when you delete the keys
  of a group, its compressed files are lost with the others, and no other file
  is. A file with records of two groups (the day that you changed the group) is
  left as it is. Its cause is "its records are of two groups of keys, and a
  compressed file is of one".
- **A file of plain records is encrypted with the key of the store**, also when
  its key has a group today: no record of it was written for that group. If the
  file has plain records and encrypted ones, all of them go with the keys of
  the encrypted ones.
- **A store with `"encrypt": false` has its keys only to read.** A file with
  plain records is compressed plain, and it is read with no keys. A file with
  one encrypted record or more is encrypted whole, so nothing that was
  encrypted goes plain to the disk.
- **A file that was compressed before the store had keys stays plain.** Expand
  it and compress it again, and it is encrypted. A late record that is joined
  to it does the same.
- **To wipe a record, the store needs the key of the file**, because the block
  is written again. In a group whose key is gone there is nothing to wipe: no
  record of the group can be read.
- **The size of a block says something of its content.** Text that repeats
  itself gives a smaller block. For data at rest that is a known and accepted
  cost.

## 8. The library

zstd v1.6.0 (BSD), static, in `linux-ext-libs`. It is built with no threads,
with no legacy formats, and with the fast compressor alone. zlib was the other
candidate: it is slower, and it gives less.
