# c_tranger test

Tests the commands of the `C_TRANGER` GClass, the service that wraps a
timeranger2 store for the control plane. The test creates a `C_TRANGER` as
a master yuno, fills a topic through its own tranger handle, and drives every
command through `gobj_command()`, the path a `command-yuno` takes.

What it checks:

- Reading: `topics` (names, or a desc each with `expanded=1`),
  `list-keys` (the record count and the time span of each key on both axes),
  `open-iterator` and `get-page` by `t` and by `tm` (two independent axes that
  combine), several keys in one iterator (`rkey`), a backward page that
  counts from the live end, and the frozen counts of a filtered multi-key
  iterator. A peer's `rkey` that is too costly to match (`^(a+)+$` against a
  key of 30 `a` and a `!`) is refused with a WARNING. A live list with that
  `rkey` loads 51 costly keys in less than 1 s, and `get-list-data` names them.
  An unanchored `rkey` under the limits at every position, over keys of 255
  bytes, is timed in `list-keys`, in the load of a live list and in the first
  append of a new key (less the first append with no list open: the disk
  work of a new key). The load of a live list out of its 2 s is refused, and
  says why. What else a peer's `rkey` causes is a WARNING: a `\K` past the
  end, `(*COMMIT)`, `(*SKIP)`, `\G`, `(*NOTEMPTY_ATSTART)`, `(*CRLF)`,
  `(*UCP)`. `list-keys` by exact keys (`key`: one, or a list), and its
  refusals. `print-tranger` shows no address of the process.
- Handles: a handle of a topic that was closed is dropped, not
  dereferenced. A key deleted under an iterator. A keys watch that is not a
  client's feed. A `no_rt` list freed with its topic. A handle of one session
  refused to another (`-403`), and through the agent's one link a handle of
  one user refused to another user.
- Writes: `add-record` asks `write`, answers `-403` on a refusal, and
  appends a dict or its json text. The json text of a peer loses its
  `"gbuffer"` key (the name of a kw's binary field), read back from the
  record (up to 7.30.16 it was stored as it came). `delete-key` with `force`.
  `delete-key-files` by date, by an integer and of every key, its `purged` in
  `list-keys`, and its refusals. It refuses a `before` in the future, no date, `"007"`
  (the 7th of this month up to 7.29.3, and it purged), `"1,5"` and
  `"10,5"` (May 1 and May 10 up to 7.29.3), a date with a NUL inside
  (that date up to 7.29.3), and none. A
  key not there is answered with no log, and a key that is a path is answered as the
  other commands answer it. It refuses a topic of a treedb and a mask whose ids do not
  sort as time, from C code too. An `add-record` whose `__t__` falls in a
  purged period is refused BEFORE the tranger with the cause in the answer
  (`tranger2_record_in_purged_period()`), also for a key flagged `unlisted`
  (its `.purged` unreadable when the topic opened, not as root). A multi-key
  page across a purge
  keeps its positions, and a filtered multi-key iterator purged since its open
  is closed, saying so.
- A peer's data (phases *"a peer's data is refused"* and *"more of a
  peer's data is refused"*). Each case is sent with a `__username__` in the
  kw, as `C_IEVENT_SRV` delivers a peer's command, and each refusal is
  asserted as a WARNING (`__priority__`), with the side effects checked (the
  system topic is still there, no topic was made, no record was appended):
  - An unknown topic, a name with `/` or `..`, a system topic to delete.
  - `create-topic` of a wrong shape: an unknown `system_flag`, two key types,
    no `pkey`, `jn_cols` that is not a dict, a name longer than `NAME_MAX`, a
    topic named as a FILE of the database, a new `topic_version` over a
    system topic, over a topic of a treedb, or without `jn_cols` (its
    columns were written empty). A plain topic with its `jn_cols` still takes
    a new version, and a topic with no columns by design takes one with
    `jn_cols={}`.
  - A NEW topic named as what a store keeps (`.hidden`, `__x`, `x.json`,
    `x.bak`) and a `jn_var` of what the tranger keeps or types
    (`system_topic`, `last_rowid_id` `"x"`, `directory`, `topic_version`
    `"2"`).
  - A peer's write into a topic of a treedb (`add-record`, `delete-key`,
    `delete-topic`) and a new topic in its store, while a C caller's
    `add-record` there is taken.
  - `add-record` of a record that is not a dict, without its pkey, with a
    pkey that is a path, with a NUL in its pkey, down it or in its json text
    (the pkey `"K\u0000evil"` was appended under `K`), a `__t__` of `9223372036854775807` and of
    `TRANGER2_MAX_TIME + 1` (both refused as larger than the 44 bits of an
    md2 row: every `__t__` of 44 bits is a date), and an integer tkey time of
    more than 44 bits.
  - `add-record` of a tkey that is a DATE past the 44 bits: `"@99999999999999
    +0000"` on the plain topic, and `"@20000000000 +0000"` on a new
    `sf_tm_ms` topic (2e10 seconds are 2e13 milliseconds), both refused with
    nothing appended. A date that topic keeps (`"@1700000000 +0000"`) is
    appended. The check is the append's own computation,
    `tranger2_record_tkey_time()`.
  - `add-record` of a tkey that is a text the tranger refuses
    (`tranger2_time_of_text()`): `"garbage"`, and `" 5"`, `"10.5"`,
    `"1,5"` and `"10,5"` (written as numbers that are not the text of a
    JSON integer: an unreleased development version appended them as dates). A text
    with a NUL inside is refused as any string of a record with one. `"1761000000000"`, the text of a JSON integer,
    is appended with that `tm` (an unreleased development version refused it).
  - A key that is a path (`open-iterator`, `open-list`, `open-rt`), a time
    bound that is a dict (and an integer one, taken).
  - A `print-tranger` path that is not there (a segment of 300 bytes, a
    segment under a string), answered `-1` with no log (`kw_find_path()`
    walks any path in a loop. They were refused with a WARNING, where it
    logged an ERROR), and a string at the end of a path, answered as it is.
  - A one-shot `open-list` whose `list_id` is the name of the service reads
    a key that has an iterator open.
  - `check-json` asks `read`, and a `-403` names the yuno first. It ANSWERS
    what it finds (`json_refcounts_report()`: the jsons walked, none
    corrupted. With `max_refcount=1` a `0`, the walk whole, at most 20
    shown. `-1` is a corrupted json or a walk cut short) and logs nothing.
  - The same refusal from C code (no `__username__`) is an ERROR.
- A replica: a master that lost its lock reads as a replica, and
  `delete-key`, `delete-topic` and the `create-topic` of a new topic answer
  READ-ONLY with no ERROR.

`test_c_tranger_replica` is a `C_TRANGER` that IS a replica (`master=0`) of
a store a master in the same process purges, with no loop (it hears no
signal, and finds each purge before its next read):

- A filtered multi-key iterator whose key was purged after its open: the
  replica applies the purge inside the open of the part, and the page closes
  that part before it answers that the iterator was closed (a part left open
  stayed in the topic's iterators).
- An unfiltered multi-key iterator over a key the replica numbered short (a
  md2 that it was unable to read when it built the key's cache, not as root): the
  purge renumbers the key (`renumbered` 2), and the positions of the page do
  not move with it.
- `delete-key-files` on a replica answers READ-ONLY.
- Iterators with ABSOLUTE rowid bounds (`from_rowid=3, to_rowid=4`) on a
  second topic, keys Q and R of four days, across a renumber that closes no
  part: the master purges only the day of Q that the replica was unable to read (rows
  it never counted, `renumbered` 2). The one-key iterator and the multi-key
  one page the same rows, Q's under their new g_rowids (`Qc1:5 Qc2:6 Rb1:3
  Rb2:4`). Before, the parts of the multi-key one were opened again with the
  bounds of the open and paged `Qb1:3 Qb2:4`, other rows. A `from_rowid=-2`
  one gives the last two rows of each key before and after. Not as root
  (nothing is renumbered there): skipped.

The commands and their answers are documented in
[`docs/doc.yuneta.io/api/gclass/data.md`](../../../docs/doc.yuneta.io/api/gclass/data.md)
(`C_TRANGER`, *What a command is handed is the caller's data*).

`test_c_tranger_two_yunos` is a store with its master in one yuno and its follower in another one, in two processes, as in a node.
`timeranger2/test_fd_cache_limit` has the same with the library alone, in one process:

- The master writes 400 keys, and then a record more of 10 of them each 100 ms. The follower has a limit of 512 open files, not enough for
  two descriptors of each key.
- The live list of the follower gives the records of before and then the ones that the master writes. The ones of each key come as 1, 2,
  3..., with no gap and none twice.
- The follower loads every key two times more while the master writes. At each record the test counts the descriptors. They are never more
  than half of the limit, and the eighth of that between two counts, and three for each key of the feed.
- The feed goes on after it. The two yunos end in order, with no error in their logs and no memory left.
- The follower opens in a later second than the last write. What was written in the second of its open is given to its feed, with three
  descriptors for each key and no ceiling (`DECISIONS.md`).

`test_c_tranger_command_records` is a `C_TRANGER` with
`max_command_records=5`, over a topic of 13 records in three keys (4, 4, 5):

- `get-page` of a peer with `limit=6` (and with no `limit`, 100) is refused
  before anything is read, with a WARNING; `limit=5` is a page, and the total
  and the pages it answers page the rest. A page of C code is not bounded.
- A one-shot `open-list` of a peer that matches 4 or 5 records is answered;
  one that matches more (the whole topic, two keys with `only_md`) is refused
  with no data and a WARNING, and leaves no iterator open; narrowed
  (`from_rowid=-2`) it is answered.
- The history of a live list of a peer is bounded the same way, and a refused
  list leaves no feed in the topic.
- A live list that reaches the maximum with its appends keeps no records
  from then on, said ONCE; an answer already given keeps its records;
  `get-list-data` is refused, and every append is still published.
- The same lists of C code hold every record.

`test_c_tranger_feed_ids` is the id of a PEER's feed, on a replica (a
`C_TRANGER` service of the same store, `master=0`, no loop) and on the
master (the yuno):

- A peer's `open-rt`, and its live `open-list`, are the tranger's behind the
  prefix of the service (`tranger-<service>-<id>` here, with no yuno role),
  and not under the id the peer gave. A feed that C code opens afterwards
  with that very id (the id of a treedb's feed) is opened: before, the
  peer's held it.
- The peer reads and closes its handles by its own id, the same id twice is
  *"already open"*, and the `rt_id` of `EV_TRANGER_RECORD_ADDED` is the id
  it gave, for a feed and for a live list.
- A peer's id of `NAME_MAX` bytes does not fit behind the prefix: refused
  with a WARNING, nothing opened; one that just fits is opened. The same id
  from C code is used as it is.

`test_c_tranger_owner_handles` is a `C_TRANGER` with `max_owner_handles=3`
and two users of one channel (the owner of a handle is the channel its
command came by and its user):

- alice opens an iterator, a feed and a live list. Her fourth -- an
  iterator, a feed, a live list -- is refused (`-1`, the comment names the
  attribute) with a WARNING each, and nothing of it is left in the topic.
- Her one-shot list (`return_data`) is answered: it leaves nothing open.
- bob, another owner, opens his own.
- alice closes one handle and opens another, and no more.
- Only the handles that are alive count: bob holds three, two of them on a
  second topic; the topic is closed (its handles go with it) and bob opens
  two more.
- C code of the yuno (no `__username__`) opens twice the maximum.

And in `test_c_tranger`: `open-topic` and `create-topic` of a topic that is
there answer its description (what `desc` answers), not the topic the
tranger works with (no `cache`, `lists`, `disks`, `iterators`, `wr_fd_files`
or `directory` in the data; up to 7.33.0, all of them).

## Run

```bash
ctest -R test_c_tranger --output-on-failure --test-dir build
```

`test_c_tranger_cipher` is a `C_TRANGER` with a `keys_file`, and a second one
whose `keys_file` does not load:

- `cipher-info` answers `keys`, `encrypt` and `required` true, the current
  key version, and no key.
- A record added by command is not in clear in the content file, and a
  one-shot list reads it back in clear.
- The file of keys is rotated: the store has the version 1 until
  `reload-keys`, then the version 2, and it reads the records of both. The
  answer of `reload-keys` has neither of the two keys.
- The second `C_TRANGER` logs a CRITICAL (*"The keys of the store do not
  load..."*), and its `add-record` is refused with nothing written.
- A store that encrypted (it has the marker), opened by a `C_TRANGER` whose
  config names no `keys_file`: a master logs once, at its start, the
  CRITICAL *"The store is encrypted and this yuno has no keys_file..."*,
  and its `add-record` is refused; a replica logs it as an ERROR.
- A third `C_TRANGER` has `groups_keys_dir`, `groups_autocreate` and
  `topic_groups` with `"{key}"`: the file of keys of a group is made at its
  first record, `cipher-info` names the group, and it says that the topic of
  the other entry of `topic_groups`, a name with a typing error, is not open.
  After the file is
  deleted and `reload-keys` the records of the group are not read and its
  appends are refused: no new keys are made.
- A fourth `C_TRANGER` has `topic_groups` and no `groups_keys_dir`, and a
  fifth has a group of a topic that is not a name: each one logs a CRITICAL
  (*"The groups of the store cannot be set: its appends are refused"*), and
  its `add-record` is refused with nothing written. A record of a group is
  never written with the key of the store: `reload-keys` of the fourth one
  answers -1, and its appends stay refused.
- A `C_QIOGATE` whose `topic_groups` names its topic makes its store. With
  another name the queue is not opened and no store is made.
- Two faults of the start that `reload-keys` ends, with no restart: a
  `keys_file` that is not there, and a directory of groups that others can
  read. When the fault is over, `reload-keys` answers 0 and the next record is
  written with the keys of its group.

`test_c_tranger_sync` is a `C_TRANGER` with `sync_ms`, and one without it. It
counts each `syncfs()` and each fsync of the loop:

- The start and the stop make one `syncfs()` each. The timer makes none: it
  syncs the two files of the append by the loop.
- `EV_TRANGER_SYNC` is answered with one `EV_TRANGER_SYNCED`, never inside the
  event, whose `gen` is the one of the append. It is answered also with
  nothing to write. Four requests, two before an append and two after it, get
  two answers. With nobody asking, nothing is published.
- A sync that fails answers -1. An append made while that sync was on, whose
  sender asked too, hears the -1 with its own generation before the answer of
  the next sync. It is the same when the sync that failed was the one of the
  timer. A replica refuses the request.
- With no `sync_ms` nothing is synced, unless somebody asks.

`test_c_tranger_compress` is a `C_TRANGER` with `compress_after_days`, and one
without it. What a compressed file is has its own test,
`tests/c/timeranger2/test_compress.c`:

- With no `compress_after_days` there is no timer, and nothing is compressed.
- With it, a pass compresses the old files of its topic, a slice in each turn.
  A topic that is not open waits, and a WARNING says it one time at the fifth
  pass. Days that are not a number are an ERROR, and the other topics go on.
- `expand-key-files` and `compress-key-files` answer before the work is done,
  and `compress-info` says how it goes. They do not put the next pass off. They are refused with no topic, with a
  key that is not there, with a time in the future, on a queue, on a replica
  and in a service that is stopped.
- A stop in the middle of a file leaves the store as it was. So does a topic
  closed in the middle, and the work does not open it again.

`test_c_tranger_copy` is a `C_TRANGER` with the attributes of the copies. That a
copy is coherent has its own test, `tests/c/timeranger2/test_store_copy.c`:

- With no `copy_directory` there is no timer, and `copy-store` is refused.
- `copy-store` answers at once, and the appends go on. `list-copies` says the end,
  and the restore of the copy has the records. A second `copy-store` meanwhile is
  refused. `copies_kept` removes the oldest one, and `delete-copy` any of them.
- With `copy_at`, the copy of a time that passed is made after the start, and
  another start does not make it again. A time that is not one is an ERROR.
- A copy that fails raises the alert `store_copy_failed` one time. The next good
  one ends it.
- A replica and a stopped service refuse the commands. A stop in the middle
  leaves no copy, and the next one removes what was left.
- A store given by its `path` alone, with no `database`, as the one of every treedb:
  `copy_at` makes one copy and no other, `list-copies` and `delete-copy` find it, and the
  alert has the name of the store. In 7.39.0 one copy followed another with no end.
- Two stores with a database of the same name and the same `copy_directory`: the second one does not
  list the copy of the first one, and cannot delete it.

`test_c_tranger_journal` is a `C_TRANGER` with the attributes of the journal. That a replica
made with the journal is the store has its own test,
`tests/c/timeranger2/test_store_journal.c`:

- With no `journal_directory` there is no timer, and no journal.
- The list of the files is made in slices, and the rounds go on meanwhile. Then a store that
  nobody writes sets no timer, and all that is written in a period is one round.
- A journal that cannot begin raises the alert `journal_failed` one time, with the cause.
  The next try ends the alert. The same with a journal that fails when it works, and the
  appends go on. `journal-info` has the cause of the two.
- A stop ends the last round, and the next start has another epoch. An epoch with too many
  bytes is followed by another one. `journal_max_bytes` is 1 MB at least.
- A replica writes no journal. A store given by its `path` alone has one.

`test_c_tranger_history` is a `C_TRANGER` with `keep_periods`, on a treedb with a topic
that is a history (`'history': true` in its schema), in files of a year:

- `tranger2_period_start()` with each mask: year, month, ISO week, day, hour, minute.
- The mark goes in the description of the topic. A topic with `pkey2s` does not take it.
- A pass with 2 periods leaves the last 2 years and the current one. The last file of a
  key stays. A topic with no mark, one in `keep_days` too, and one with a number that is
  not good keep their files.
- A file with a record of a snapshot stays, with the ones after it, until the snapshot is
  removed. If the snapshots did not load whole, nothing is deleted.
- A cut that takes every file of a node is refused.
- With the treedb closed and its topics open, nothing of them is deleted, and a client
  writes and deletes nothing in them.
- A replica of the store has each node, and so does the next open.
- A store that was made with files of days, and a configuration with `"filename_mask": "%Y"`: nothing is
  deleted, with one ERROR. A topic with a mask of its own counts by it.

`test_c_tranger_retention` is a `C_TRANGER` with `keep_days`, and one without it. What a
purge is has its own test, `tests/c/timeranger2/test_delete_key_files.c`:

- With no `keep_days` there is no timer, and nothing is deleted.
- With it, a pass deletes the files older than the days, one purge in each slice. The
  last file of a key stays, and the numbers of the rows do not change. A key with
  1200 old files goes in purges of 500.
- `0` keeps everything. Days that are not a number, a queue, a topic of a treedb and a
  topic that is not open keep their files, and each one is said one time.
- With an `archive_directory`, the files go to a batch.
- When that directory is gone, the work stops after three keys that fail. The next
  pass starts at the key that follows. The alert `store_retention_failed` is on until a
  pass is good.
- A topic closed in the middle ends the work, and the work does not open it again. A stop
  in the middle ends it too, and the next start does the rest.
- A replica has no timer.
