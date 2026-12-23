# Design: compressed records in timeranger2

Status: **STUDY / PROPOSAL** (2026-12-23). **Not implemented, on purpose**: §9
says why, after the encryption of the companion page was implemented. No
figure is measured: §6 says what to measure first. It is the companion of
[`DESIGN-encryption-at-rest.md`](DESIGN-encryption-at-rest.md): the two
features share their place in the code and their order (compress first,
encrypt second). Line numbers are those of `timeranger2.c` at `43033e5b7`.

## 1. What exists today

A record is the text of a json value and one NUL, written as it is. The store
has the bit for a compressed record since its first design, and never wired it:

```c
/*  timeranger2.h  */
sf_zip_record           = 0x0010,

/*  timeranger2.c l. 4994, the writer, and l. 21395, the reader  */
// TODO       if(system_flag & sf_zip_record) { ... topic->compress_callback ... }
```

The bit is in the inherited band (`0x0FFF`), so **each md2 row carries it**: a
topic can hold plain and compressed records at once, and the reader decides
record by record.

**The SDK links no compression library today.** zlib was added to
`linux-ext-libs` and taken out again (`configure-libs.sh`, entries 26 and 54).
Whatever is chosen is a new external library, with its `TAG_`, its `COMMIT_`,
a new `VERSION` of the scripts and a rebuild of every binary.

## 2. Why the obvious way gains little

The records of Yuneta are small: a telemetry frame, a node of a treedb, a
message of a queue are 100 to 500 bytes of json. A general compressor needs
some text to learn from, and one small record gives it almost none:

| Way | What a record of ~200 bytes of json becomes (typical, to be measured) |
|---|---|
| deflate or zstd, record by record, no dictionary | 10 to 30 % smaller; a very short one can grow |
| zstd, record by record, **with a dictionary trained on the topic** | 3 to 5 times smaller: the keys of the json, which repeat in every record, are in the dictionary |
| a whole file of a day, compressed as one stream | 5 to 10 times smaller, and no record can be read without the ones before it |

So "set `sf_zip_record` and call a compressor" is the wiring that the stub
asks for, and by itself it disappoints. The gain is in the dictionary, or in
the files that are no longer written.

## 3. Three shapes, and what each one costs

### 3.1 Record by record, with a dictionary of the topic

- The frame of a compressed record: one byte of version, two bytes with the id
  of the dictionary, the compressed bytes. `__size__` is its exact length; the
  md2 row does not change, so `__offset__`, the pages, the time ranges and the
  `g_rowid` work as today, and a follower reads a record alone.
- The dictionary is a file of the topic, `dict.<id>`, written once and never
  changed: a record names the one it was written with. A new dictionary (the
  shape of the records changed) is a new id; the old ones stay while a record
  names them, and retention takes them with the last file that uses them.
- **Who trains it** is the open point: the master, from the first N records of
  the topic or of each key, or an operator with a command
  (`train-dictionary`), from a sample. A topic with no dictionary yet writes
  plain records, which the per-record bit allows.
- Cost per record: zstd at a low level compresses a small record in about a
  microsecond and expands it in a fraction of one. An append takes 2.3 µs
  today, so **the appends per second would drop by a quarter or more, for a
  store 3 to 5 times smaller**. Whether that is a good trade depends on the
  topic: yes for a history that is written once and kept for years, no for a
  queue whose records live seconds.

### 3.2 Closed files, compressed in blocks

- The files are cut by day. A file whose day is over is never written again
  (but for a late record, which the `.unordered` marker already handles). It
  can be rewritten once as a sequence of independent blocks of some tens of
  KB, with a table that says in which block each `__offset__` falls.
- A read of one record expands one block. A scan of the file, which is the
  common read of a history, expands each block once: about as fast as today,
  with less disk read.
- The write path does not change at all: the file of today is plain. **No
  loss of appends per second.**
- What it touches is more delicate than §3.1: the hard links of the followers
  (a follower that holds the old file must hear that it was replaced), the
  retention and the archive (which hard-link files into batches), and the
  check of a whole content. It is a job of the master on closed files, with
  the same care as `tranger2_delete_key_files()` (`DESIGN-retention.md`).

### 3.3 Outside the store

- **A file system that compresses** (btrfs or ZFS with zstd) gives much of
  §3.2 with no code, on the nodes where the file system can be chosen.
- **The archive.** `tranger2_archive_key_files()` hands the old files to
  another process as a batch. Compressing a batch whole before it is sent is
  the cheapest gain of all, and it is outside the store: a whole file of json
  compresses 5 to 10 times.

## 4. What does not compress

The md2 files (32 bytes per record, already binary), the directory of each
key, and the json of the topic. In a topic of very small records the md2 is a
real part of the disk: a record of 60 bytes has an index of half its size.
Compression does nothing for it.

## 5. With encryption

Compress first, encrypt second, as the comment of the stub asks. The frame of
[`DESIGN-encryption-at-rest.md`](DESIGN-encryption-at-rest.md) §6 wraps the
compressed bytes, and the two bits of the row say what to undo and in which
order. One thing to know: a store that is compressed and encrypted leaks, by
the size of each record, something of its content. For data at rest that is
an accepted cost; it is said here so that nobody finds it later.

The blocks of §3.2 and encryption do not fit together as easily: a block would
be encrypted as a block, and its tag checked when any of its records is read.

## 6. What to measure before choosing

1. Take three real stores (a history of telemetry, a treedb, a queue) and
   measure, with a script outside the SDK, the size with: zstd per record with
   no dictionary, zstd per record with a dictionary trained on 10 000 records,
   blocks of 64 KB, and the whole file. That table decides between §3.1 and
   §3.2, and it costs an afternoon.
2. The md2 share of each store (§4).
3. `perf_timeranger2` with a compressor in the write half, to turn the guess
   of §3.1 into a figure.

## 7. Decisions for the user

1. **Is the disk the problem, or the transfer?** If it is what the archive
   sends, §3.3 answers it first.
2. **§3.1 or §3.2.** A cost on every append and a simple format, or no cost on
   the append and a job on closed files.
3. **Which library**: zstd (BSD, fast, dictionaries: the one this page
   assumes) or zlib (smaller, slower, weak on small records).
4. **Who trains a dictionary, and when**, if §3.1 is chosen.

## 8. Recommendation

Measure first (§6). With the sizes of today's records, the likely order is:
compress the archive batches (outside the store), then §3.2 for the histories
that are kept for years, and §3.1 only if a topic is found whose appends can
pay for it. Wiring the stub alone, with no dictionary, is the one thing not
to do: it costs every append and saves little.

## 9. Why it is not implemented

The encryption of the companion page is in the code (its §13). Compression is
not, and it stays a proposal, for three reasons:

1. **§8 says what not to do, and it is the only thing that could be done
   without a measure**: wiring `sf_zip_record` to a compressor per record,
   with no dictionary. It costs every append and saves 10 to 30 %.
2. **The choice between §3.1 and §3.2 needs the table of §6**, made on real
   stores: a history of telemetry, a treedb, a queue. No such store was at
   hand when the encryption was written.
3. **It adds an external library to every binary** (zstd): a new `TAG_` and
   `COMMIT_` in `linux-ext-libs`, a new `VERSION` of its scripts, and a
   rebuild of the SDK on every node that builds from source. That is a
   decision of §7, not a detail of the code.

What the encryption leaves ready for it: the two bits are independent, the
reader decides row by row, and the frame of an encrypted record wraps
whatever bytes it is given. A compressed record would be compressed first
and then put in the frame, with no change to the frame.

Until then, the two ways of §3.3 need no code: a file system that
compresses, where it can be chosen, and the compression of the archive
batches by the process that ships them.
