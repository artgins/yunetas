# Design: timeranger2 writing to disk once a second

Status: **MEASURED, §4.1 and §4.3 IMPLEMENTED** (2026-12-23). §9 has the
measure, what was implemented (the batch append, §4.1, and the sync, §4.3) and
why the buffer (§4.2) was not. The sections before it are the study as it was
written. It answers the question
*"could timeranger2 write to disk every second, to go faster, and would that
cost reliability?"*. The short answer is in §1. Line numbers are those of
`timeranger2.c` at `43033e5b7` (after 7.34.57).

## 1. The answer

Yes, it would cost reliability, and of a kind that the store does not lose
today.

`tranger2_append_record()` **already does not wait for the disk**. It calls
`write()` and never `fsync()` (`YUNO_TREEDB.md` §2.10 and §4.6): the bytes go
to the page cache of the kernel, and the kernel writes them to the disk when
it wants, within some seconds. So today:

| Event | What is lost today | With a buffer of one second in the yuno |
|---|---|---|
| The yuno crashes, is killed (`kill -9`, `deactivate-snap`), or exits on a critical error | **nothing**: the kernel has the bytes | **up to one second of records that the yuno already acknowledged** |
| The machine loses power or the kernel panics | what the kernel had not written yet, some seconds | the same, plus up to one second |

The buffer moves the records from the memory of the kernel, which survives the
process, to the memory of the process, which does not. That is the whole
price, and it falls on the case that happens most: a yuno that dies.

What the buffer saves is not disk time, because no append waits for the disk.
It saves **system calls**.

## 2. What an append costs today

One append of a known key, with its files open, is three system calls
(`append_content()`, l. 4833):

```
lseek(content_fd, 0, SEEK_END)      where the record goes
write(content_fd, json, size)       the content
write(md2_fd, row, 32)              its row of the index
```

plus the json dump, the bookkeeping in memory and, when a follower or a live
list is open, their part. The whole is 2.3 µs (433 860 appends per second in
7.34.57, `perf_timeranger2`). The three calls are a large part of it, perhaps
half: that is the most a buffer could save, and it must be measured (§6).

In a real path the append is one piece among others. A TCP round trip with one
append per message runs at 47 884 per second against 64 181 without it
(`performance.md`): the append is about 5 µs of 21. Halving the append would
give that path 10 to 15 % more, not twice.

## 3. What a buffer breaks

These are contracts of the store or of the gclasses on it. Each one needs an
answer before a buffer exists.

1. **The acknowledgement of a queue.** `C_QIOGATE` answers its peer after the
   append, and a gate sends the PUBACK of an MQTT message after it. "At least
   once" means that an acknowledged message is not lost. With a buffer, a yuno
   that dies loses messages that the sender already deleted. After 7.34.57 a
   gate does not even acknowledge a message that its queue refused: a buffer
   would undo that.
2. **A treedb.** A node is saved and then its event is published. Other yunos
   act on that event. If the yuno dies before its buffer goes out, the others
   keep a state that the store does not have after the restart.
3. **Every reader reads the disk.** An iterator, a page, a follower by
   `rt_disk` and the utilities read the files with `pread()`. A record that is
   still in the buffer does not exist for them. Either every read of a key
   flushes it first, or the read looks in the buffer too.
4. **The followers.** The master tells a follower of a new record with a hard
   link in `disks/<rt_id>/`. The signal cannot go before the bytes.
5. **The order of the two files.** The content goes before its md2 row, so
   that a crash leaves at worst a content without a row, which the cache build
   cuts (l. 16185). A flush must keep that order: all the contents of a file,
   then their rows.
6. **A failed write.** Today a short write is known at the append, the content
   is cut back (`cut_back_content()`) and the caller gets -1. With a buffer
   the failure comes a second later, when the caller has already answered.
7. **The orderly stop.** `mt_stop`, a SIGTERM and `gobj_end()` must flush. A
   SIGKILL cannot.

## 4. Three ways, from the safest

### 4.1 A batch append: several records, one call

The largest bursts of appends do not come one by one. They come in one
message: a queue batch (`__trq_batch__`), a message of a controller with 500
variables, a load of nodes. The caller has all the records in hand and today
calls `tranger2_append_record()` 500 times: 1 500 system calls.

A new call, `tranger2_append_records()`, would take the list, and write the
contents of each file with one `writev()` and their rows with another. Two
calls per file touched, instead of three per record.

- **It loses nothing.** When the call returns, every record is where an append
  of today leaves it, and the caller acknowledges after it, as today.
- It breaks none of the seven points of §3.
- It helps exactly where the load is: in a store that takes messages of 500
  variables, the measure of an application found that the append, not the
  validation of each variable, is what the time goes to.

This is the recommendation, and it is not what was asked: it gets most of the
gain of a buffer without the second of risk.

### 4.2 A buffer per topic, by choice

For a topic where losing a second is acceptable, and only there:

```json
"topic_ext": { "write_behind_ms": 1000 }   /* the name is to be decided */
```

(`0`, the default, is the store of today.) The records of that topic wait in
memory and go out with one `writev()` per file when the first of these comes:
the time, a size (say 64 KB), a read of that key, the close of the topic or
the stop of the yuno.

- Good for a history of telemetry that a device sends again, or that nobody
  acknowledges.
- **Refused by the store** for a queue topic (`tr_queue`) and for a treedb,
  because of points 1 and 2 of §3.
- The timer is a real time, one per tranger, not a poll.
- A reader of the same yuno flushes before it reads (point 3). A follower sees
  the records up to one second late.
- What the documentation of the topic must say in one line: *a yuno that dies
  loses up to `write_behind_ms` of this topic*.

### 4.3 The other direction: a sync each second

If the worry is the power cut and not the speed, the cheap change is the
opposite one: a timer that calls `fdatasync()` once a second on the files
written since the last one. The appends cost the same, and the window of a
power cut goes from "what the kernel decides" to one second. It can be an
option of the tranger (`sync_ms`) with the default of today (never).

## 5. With io_uring

The event loop already runs on io_uring (`yev_loop`). The writes of an append
could be queued in the ring and sent with the loop's own submit, at the end of
each turn, instead of one system call each. The window of loss would be one
turn of the loop, microseconds, not a second.

It looks like the best of both and it has a hard point: the acknowledgement of
a message is sent in the same turn, so the store would have to make sure that
its writes are in the kernel before the network write of the acknowledgement
is. It is worth a study of its own after §4.1, not before.

## 6. What to measure before choosing

1. Where the 2.3 µs of an append go: `perf` on `perf_timeranger2`, and
   `strace -c` for the count of calls. If the three system calls are less than
   a third of the time, none of this is worth its risk.
2. The same for a real ingest: a gate with its `db_tracks`, and a queue with
   its acks.
3. A prototype of §4.1 on the `vars` path, which is the case with the most
   records per message.

## 7. Decisions for the user

1. **Speed against a dead yuno, or durability against a power cut?** They
   pull in opposite directions (§4.2 against §4.3), and the question was asked
   as if they were one.
2. **Is §4.1 enough?** It is the only way that costs no reliability.
3. If §4.2 is wanted: **which topics** may lose a second. The store should
   refuse the rest.

## 8. Recommendation

Measure (§6), then do §4.1. Offer §4.3 as an option, because it is small and
it makes the store safer, not faster. Keep §4.2 for the day a topic is found
whose owner accepts the loss in writing.

## 9. The measure, and what was done

### The measure (§6.1)

`perf_timeranger2 tm`, 600 000 appends to one key, in a virtual machine:

| | |
|---|---|
| System calls per append (`strace -c`) | 4, not 3: an `lseek` and a `write` for the content, an `lseek` and a `write` for the md2 row |
| Time of the process | 1.12 s: 0.81 s in user mode, 0.31 s in the kernel |
| Share of the system calls | about 27 % of an append |

§6.1 put the bar at a third: *"if the three system calls are less than a third
of the time, none of this is worth its risk"*. The measure is below it.

### The batch append (§4.1): implemented

The measure of above looked at a message of a controller with 500 variables. It
is 500 keys, so 500 files, and a batch saves nothing there. **A queue is the
other case**: all its messages have one key (`__rowid__`), so a batch of them
goes to one file.

`tranger2_append_records()` takes a list of records. The first record of each
run of the same key and file goes by `append_content()`, with all its checks:
the torn row, the flagged file, the purged period, the content cut from outside.
The records after it go together, one `writev()` of contents and one `write()`
of rows. A record that is out of the usual (another key, another file, a time
lower than the last one) ends the run and goes by the usual append. If a write
of the run fails, the two files are cut back and its records go one by one. So
no rule of the append has two copies.

| Records in each call | Time per record, one key, 300 bytes |
|---|---|
| 1 (`tranger2_append_record()`) | 2.35 µs |
| 5 | 1.52 µs |
| 20 | 1.20 µs |
| 100 | 1.03 µs |

`C_QIOGATE` uses it with its attribute `save_batch_msgs`, 1 by default, which is
the gate of always. The whole path of a message, saved, sent and acked
(`perf_qiogate`), goes from 15.1 µs to 12.8 with 20 messages in each save, and to
11.9 with 100. It is off by default because it changes what the return of a send
says: the message is taken, not saved. The API page of `C_QIOGATE`, *Saves in
batches*, has the contract.

**The acks are the other half, and are not done.** Each ack reads its md2 row
and writes it, two more system calls and a seek. A frame of acks
(`__trq_acks__`) names rows that go one after the other, so one read and one
write can clear them all. That is about 1.2 µs of the 15, and only for a gate
whose peer acks in batches (`TODO.md`).

### The buffer (§4.2): not implemented

It loses acknowledged records when a yuno dies. No owner of a topic asked
for that.

### The sync (§4.3): implemented

Two calls, `tranger2_start_sync()` and `tranger2_sync()`, and the attribute
`sync_ms` of `C_TRANGER`:

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "database": "mydb",
    "master": true,
    "sync_ms": 1000
}
```

- Every `sync_ms` milliseconds the master asks the kernel to write to the
  disk what the store wrote, and it syncs once more at its stop. With the
  default, 0, nothing changes: there is no timer and no call.
- The timer calls `tranger2_start_sync()`: an `fdatasync()` for each file
  that changed since the last sync, and an `fsync()` for each directory where
  a name changed, asked to the kernel by io_uring, 32 at once
  (`yev_create_fsync_event()`). **The yuno is not blocked.** The first version
  was one `syncfs()`. It is one call, but it blocks the yuno while the disk
  writes everything the FILESYSTEM holds, also what other processes wrote:
  70 ms with a neighbour writing 150 MB, against 0.1 ms now (the table is in
  the API page of `tranger2_start_sync()`).
- The store knows the files by its cache of files open to write. At the start
  of a sync the cache is emptied, so the next write of a file opens it again,
  and that open notes its path. An append costs the same: only the first one
  of each file after each sync opens it. Everything else that writes (a new
  topic, a marker, a json file, a backup, a purge, the files of a treedb)
  notes its path by hand. The test `test_start_sync` does each of them, and
  compares what changed in the disk with what was synced. **Code that writes
  a file of the store in a new place must note it** (`tr2_touch_path()`,
  `tr2_touch_file()`), and must be added to that test.
- `tranger2_sync()` is still one `syncfs()` that blocks. It is for the stop of
  the store. The first sync of a store is one too: the store does not know
  what changed before it.
- The feeds in `disks/` are not synced: they are links for the followers of
  the moment, made again at each start.
- A period with no write makes no system call.
- `C_TRANGER` tells when a record is in the disk: `EV_TRANGER_SYNC` asks and
  `EV_TRANGER_SYNCED` answers. `C_QIOGATE` uses it for the senders that wait
  for the disk (`EV_QUEUE_SYNCED`), and `C_PROT_MQTT2` can hold the PUBACK of a
  device until then (`ack_by_upper_level`).

### The order of the two files in a power cut

An append writes the content and then its md2 row, and for the processes of the
node that is the order. **For the disk there is no order**: they are two files,
and the kernel can write the page of the row before the page of the content, or
the inode of one before the other's. The size and the bytes of one file are two
writes too: ext4 can leave a file with its new size and zeros at its end. So a
power cut can leave rows with no content, or rows of zeros, and `sync_ms` makes that window smaller but does not close it. The
master repairs it at its open: it cuts the last rows whose content is not there,
and says how many (*Rows whose content never reached the disk*, in the API page
of `tranger2_open_iterator()`). The test is
`tests/c/timeranger2/test_rows_without_content.c`.
