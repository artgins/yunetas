# Design: timeranger2 writing to disk once a second

Status: **STUDY / PROPOSAL** (2026-12-23). Nothing here is implemented, and no
figure is measured: §6 says what to measure first. It answers the question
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
