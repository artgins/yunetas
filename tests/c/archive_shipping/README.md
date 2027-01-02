# archive_shipping tests

Tests the yunos `archive_sender` and `archive_keeper`, which ship the archive of
`tranger2_archive_key_files()` to a backup, the copies of the stores (`test3`), and their live replicas (`test5` to `test7`).

## test1: the two yunos, end to end

The two gclasses are compiled into one test yuno (`main_test1.c` + `c_test1.c`),
with two stores. Each store is archived into its own archive under
`$HOME/tests_yuneta/archive_shipping/`.

- **native**: `archive_sender` ships to `archive_keeper` over
  `tcps://127.0.0.1:7755` (`C_PROT_TCP4H`, chunks of 100 bytes, a window of 2,
  so every file takes several frames), with mutual TLS: the test makes a CA, the
  keeper's certificate and two client certificates of the CA (`test_node`,
  `other_node`) with the openssl command, in `/tmp/test_archive_shipping_pki`.
  The keeper asks a certificate in mode `"optional"`, so that a sender without
  one reaches the keeper's own check:
  - two batches are in the archive before the sender plays: its scan finds
    them.
  - a third is archived while it runs: its ready mark tells it.
  - a fourth is a batch the keeper already has (copied back into the archive
    with a mark): it is shipped again, and the keeper answers `stored` at its
    `end`, the content being the same (`batches_already` 1). Its copy aside
    is not left in the backup.
- **rsync**: `archive_sender_rsync` ships to a local directory with
  `max_archive_bytes` of one batch, and two are waiting. The oldest is removed
  without being shipped (WARNING *"Batch removed WITHOUT being shipped"*), and
  the other arrives with its manifest.
- **what is not a batch**: the directory of a key of a store is four levels below the archive, with no manifest. The
  sender says it, and does not send it or remove it, also over `max_archive_bytes`. Up to 7.48.0 it was the first one to go.
- **poisoning**: a batch of the name of one the sender will ship, planted in
  the backup first with the same files and sizes and other bytes. The keeper
  does not answer `stored` (the sha256 of the `end` are not of the batch it
  has), and keeps the planted batch untouched. The sender keeps its batch (it
  failed, and is tried again later). With a check of the names and sizes only,
  this case fails: the sender removes its real batch.
- **the node bound to the certificate**: a sender with the certificate of
  `other_node`, then one without a certificate, both naming `test_node`. The
  keeper refuses the batch of each (WARNING *"A sender names a node that is not
  the name of its client certificate"*, then *"no verified client
  certificate"*), and each keeps it. Nothing of it is in the backup. Without
  the check, this case fails.
- **a batch that is always refused**: `rsync_path` is a script that fails with
  one batch. The batch waits 1, 2 and 4 seconds after its failures
  (`retry_period` 1). Another batch goes meanwhile, and `rescan` ends the wait. A batch that is
  shipped ends the wait too, but one time only.
- **the queue waits**: `retry_period` is 600 and `rsync_path` is `/bin/false`. With a good `rsync_path`
  again, `rescan` ships the batch at once. Another batch comes while `rescan` runs, when it reads the marks (`--wrap=opendir`). It is
  shipped too.
- **a pause with an rsync that runs**: the service pauses and plays while its rsync runs. The batch
  goes again after the loop is done with the killed rsync, and its descriptor is not lost.
- **a configuration that is refused**: a sender with `rsync` and no `rsync_destination` starts with an ERROR,
  and its play is refused. It removes no batch.
- **an option that is not a string**: a number in `rsync_options` gives an ERROR, and rsync runs
  without it.

At the end:

- every batch is whole in the backup, with a manifest that names its key and
  its first day, and the content of the day.
- no batch and no ready mark is left in the two archives.
- the dropped batch is not at the destination.

The driver (`C_TEST1`) watches the stats of the three services with a timer,
and every step must end within 10 seconds.

## test2: the keeper against a fake sender

`main_test2.c` + `c_test2.c`: the driver (`C_TEST2`) IS the sender. It writes
the frames of the native transport by hand to an `archive_keeper` over
`tcp://127.0.0.1:7758` (`require_client_certificate` FALSE: plain tcp, while test1
runs the mutual TLS), and checks every answer of the keeper, in order. The
cases are the frames a real sender never writes and a peer can:

1. an `end` whose sha256 is not of the bytes that arrived -- refused, *"a file
   is not the content that its sha256 says"*.
2. an `end` with fewer sha256 than files -- *"the end does not carry a sha256
   for each file"*.
3. a sha256 that is not 64 lowercase hex characters -- refused as 1.
4. data of a file before the files before it are whole -- *"data of a file
   before the files before it are whole"*. Then a data frame of that batch
   that a sender still had on its way -- answered `refused`, and neither
   logged nor counted again. Then a `begin` with an empty batch -- *"the batch
   is not <database>/<topic>/<key>/<batch> of plain names"*.
5. a good batch -- `stored`, whole in the backup (the frames of the driver are
   right).
6. the same batch again -- `stored`, `batches_already` 1, its copy aside
   removed.
7. a batch of that name with the same files and sizes and other bytes, with
   THEIR right sha256 -- refused, *"a different batch of this name is here"*,
   the batch kept untouched.

Then a second link (`__output_side2__`), two senders of one node. The keeper
runs with `stale_session_timeout` 1000:

8. link 1 begins a batch and sends its first file.
9. link 2 begins the same batch -- refused, *"the batch is in flight on another
   channel"*.
10. link 1 ends it -- `stored`, and the backup has link 1's bytes. Up to
    7.29.1 the `begin` of link 2 removed link 1's copy aside, and link 1 was
    answered `stored` with its data file EMPTY in the backup.
11. link 1 begins another batch, sends a file, and goes silent for 2.5 s.
12. link 2 begins that batch -- taken over (WARNING *"A batch in flight on a
    channel without frames for stale_session_timeout is taken over"*, link 1
    dropped), and `stored` with link 2's bytes.
13. link 2 begins a batch that declares 3/4 of the free space of the backup,
    sends nothing, and goes silent for 2.5 s.
14. link 1, connected again, begins another batch that declares half of the
    free space -- acked: link 2 is dropped (WARNING *"A channel without frames
    for stale_session_timeout is dropped"*) and the space it reserved is free
    again. Its copy aside is not left in the backup. Up to 7.29.2 a silent
    session kept its declared bytes reserved for ever, and this `begin` was
    refused, *"does not fit"*. The batch of 14 is left in flight: the pause of
    the keeper discards it.

A refused batch leaves nothing in the backup, neither the batch nor its copy
aside. At the end the keeper counts 7 refused, 3 stored, 1 already here.
Without the check of the sha256 in the `end`, this test fails.

## test3: the copies of the stores

`main_test3.c` + `c_test3.c`: a store (`C_TRANGER` with a `copy_directory`), a plain
directory, a `C_COPY_SENDER` and an `archive_keeper` in one yuno, over
`tcp://127.0.0.1:7785`. The driver (`C_TEST3`) compares each copy that arrives with
the one of the node.

- The first copy of the store, with cuts of the link. A new copy with `copies_kept` 1 removes
  the one that goes, and the new one goes.
- The restore tests: the keeper does them alone and with `test-restore`. A copy that cannot be restored has the alert `restore_failed`
  until a good test. A test that does not end is killed. A copy that is removed in the middle of its test is not bad: no alert, and no warning (up to 7.46.0 the log said
  *"A copy was restored in a test, and it is NOT good"*, seen on a slow node in step 1). A source whose last tests were not done has the alert `restore_late`.
  So has one whose last good test is old, when its copy is removed before its test ends (up to 7.46.0 nobody got the alert).
  A keeper whose directories are not good for the tests does none.
- The plain directory goes after the copy of its store.
- A sender that starts again sends nothing, because the keeper has the newest copies.
- A file damaged by hand in the keeper: `check-copy` finds it, the alert starts, and the next
  copy brings the file again.
- A source that is expected and never came has the alert `copy_late`.
- `delete-copy`, also of a copy that arrives.
- A directory with a time of the day (`at`). The test moves the clock of the yuno to 4 seconds
  before that time (`--wrap=time_in_seconds`), and a new version goes with no command.
- A keeper with no room: it refuses the copy, nothing of it stays, and the two sides have
  their alert.
- An `archive_sender` with no `archive_directory` runs, and sends only copies. Each of its commands asks for a permission, except
  `help` and `authzs`.
- Two raw links to the port 7786, with frames written by hand: a node that is not
  allowed, names that are not good, data that nobody asked for, a second channel with the same source,
  and a silent channel that loses it.

## test4: each side, with the other one written by hand

`main_test4.c` + `c_test4.c`: there is no link. The gclass `C_HAND_GATE` takes the place of the
`C_IOGATE` of each side. The driver (`C_TEST4`) opens it and closes it, reads what goes to it, and writes
what it gives.

`C_COPY_SENDER`, with a keeper that fails:

- A bad configuration: a path that is not absolute, one longer than 255 bytes, a prefix that is not one plain
  name, and a directory after another directory. A name that is not UTF-8, and directories that have no copies of a store.
- Two plain directories with the same name: the second one has a row and an alert.
- Two stores with the same name: the second one has an alert with its directory, and it goes when the first one
  is not there any more. A directory of copies with a prefix.
- A directory of copies that appears later, and its marks.
- The alert `copy_not_shipped` does not start at the start, and starts 10 minutes later if the link did not
  open (`--wrap=time_in_milliseconds_monotonic`). It does not start when a link that was open for a long time
  closes. It ends when somebody writes 0 in `copy_alert_after`.
- A keeper that does not answer (`answer_timeout`), and answers when the next copy goes. That answer counts for
  nothing.
- A link that closes inside the send of a `copy-begin` and of a `copy-data`.
- A keeper of an old SDK, that does not know the copies: the cause says it, with no wait.
- A keeper that refuses with a text that is longer than the limit, with the limit in the middle of a letter.
- The newest copy of a store is deleted in the node. A copy that the keeper refused is not there now, and its cause
  goes with it.
- A sender that stops with its link open, and starts again with the link closed.
- A new `answer_timeout` while a copy goes.
- The list of a directory with a time that has not come: it does not go, and there is another list.

`archive_keeper`, with a node that fails:

- Two of its directories are the same one, written in two ways, also when it is not there yet. A directory that is not absolute.
- A name that is too long, and a part of a copy with no name.
- One source more than `max_sources_per_node`.
- A directory of the copies that cannot be read (`--wrap=opendir`): `list-copies` answers with an error, and no
  alert starts or ends. `check-copy` and `delete-copy` say that the copies cannot be read, and not that there is no copy.
- A copy with the name of one that is whole here: with the same list it is stored with no transfer, and with
  another list it is refused.
- The number `try` of the node, in what the keeper asks for and in what it refuses.
- `.sources.json` with times that have not come.
- Every command of the keeper asks for a permission, except `help` and `authzs`.
- The alert `copies_disk_low` is over after some hours with no refusal (`--wrap=start_msectimer`). A disk that is
  full when the copy begins (`--wrap=mkdir`) starts it too.
- A damaged copy that is read again is damaged until the check ends. The check of an older copy is not the one of the
  newest.

## test5: the live replicas

`main_test5.c` + `c_test5.c`: three stores (`C_TRANGER` with a `journal_directory`), a `C_REPLICA_SENDER` and
an `archive_keeper` in one yuno, over `tcp://127.0.0.1:7787`. Two of the stores have the same name, in two
directories of journals, and the second one has a prefix. The driver (`C_TEST5`) writes in the stores and
compares each replica with its store (`diff -r`).

- The first bases, with five cuts of the link while the stores write.
- A replica that is expected and never came has the alert `replica_late`. The one of a store that writes with its sender
  stopped has it too, when the clock of the yuno goes forward (`--wrap=time_in_seconds`).
- The sender starts again, and the keeper starts again, while the stores write.
- A directory of the log that cannot be written: that replica fails, the other ones go on, and it is good
  again when the directory is.
- A damaged file in a replica: another base brings only that file.
- Two raw links, with frames written by hand: a node that is not allowed, names that are not good, a replica that
  another link brings, a second machine with the name of a node that is connected, and a silent link that loses its replica.
- A keeper written by hand (port 7910) that does not answer (`answer_timeout`), and later says that the store was promoted.
- A keeper of an old SDK, that does not know the replicas: the cause says it, with no wait.
- A bad configuration of the sender: two stores with the same name, a path that is not absolute, one longer
  than 255 bytes, a name that is not UTF-8, and a directory that appears later.
- An `archive_sender` with live replicas and no `archive_directory`.
- The directory of the marks (`.ready`) is deleted while the sender runs, and then a watch of it that does not run: the
  rounds go to the keeper again, the second time with `rescan`.

## test6: the promotion of the replicas

`main_test6.c` + `c_test6.c`: three stores with their replicas, an `archive_keeper` with `promoted_directories`, and two
`C_REPLICA_SENDER` (one for each machine) in one yuno, over `tcp://127.0.0.1:7914`.

- What `promote-replica` answers with `dry`, and when a replica cannot be promoted. A directory that comes after the
  answer: the promotion is not done, and the replicas go on.
- A pause in the middle of a promotion: nothing changed.
- Two replicas are promoted together, with records that only the log has. The third one goes on. The keeper refuses
  the first stores, also after it starts again, and the sender has the alert `replica_promoted`.
- A `C_TRANGER` is the master of each promoted store, with a journal, and writes in it.
- The way back: the old stores are moved away, one of them to where its replica goes, so only what is different comes. The new
  replicas are promoted to the first directories, and `delete-replica` forgets the first promotion.
- A list of renames that a stop left: with a damaged one the replicas of that node fail, with their alert, and none of them is
  promoted or deleted. With a good one, `delete-replica` ends the promotion before it deletes, and `promote-replica` says which ones
  are promoted now. With one that cannot be done, the promotion is undone and `promotion_cause` says why. With one that cannot be removed
  (`--wrap=unlink`), the closed replicas of the node are not opened again each second.
- A replica whose directory nobody can read is in the list, with its cause.
- The machine of the keeper stopped before it wrote when it saw the node: the replica is not late from 1970.
- The second rename of a promotion fails, and the first store cannot go back (`--wrap=rename`). The promotion goes on by itself. The mark of
  a promoted replica cannot be made for some time: the keeper takes no rounds of that store until it is.
- `delete-replica` with the node not connected, or of a promoted replica with its store in its directory again: only with `force=1`.
- The clock of the first node is one hour ahead when its link ends. The alert `replica_late` starts all the same.
- A replica with a blank in its name, and a node with a `node_uuid` that is too long.

## test7: the check of the replicas

`main_test7.c` + `c_test7.c`: two stores with their replicas, over `tcp://127.0.0.1:7915`. A byte of a file of a replica changes, and the file
keeps its size and its times.

- Two checks that are asked for at once: one waits for the other.
- `check-replica` with no link waits for it, and the last one that is asked for counts. It finds the file, and `list-replicas` and the alert `replica_differs` say it, also after the
  keeper starts again. With `repair` the file comes again, and another check says that it is good.
- 31 days later the keeper checks the two replicas, and nobody asked for it.
- The link is cut while a check is on. A new base in the middle of a check: it begins again. A bad answer of the node ends the check, and it is tried again later.
- A replica that is deleted has no alert, and one that is promoted has no check.

## Run

```bash
ctest -R '^archive_shipping/' --output-on-failure --test-dir build   # the seven tests
```

The rsync part needs `/usr/bin/rsync` 3.2.3 or later (for `--mkpath`), and the
certificates the `openssl` command.
