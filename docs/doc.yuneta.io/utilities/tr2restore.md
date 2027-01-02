(util-tr2restore)=
# `tr2restore`

Restore a copy of a timeranger2 store, one that `copy-store` or `copy_at` of
[`C_TRANGER`](#c-tranger-copy-directory) made.

## Usage

```bash
tr2restore COPY DIRECTORY
tr2restore --check COPY
tr2restore --test=DIRECTORY COPY
```

`COPY` is `<copy_directory>/<database>/<copy_id>`. `DIRECTORY` is the new store,
and it must not exist.

| Option | What it does |
|--------|--------------|
| `--check` / `-c` | Only make sure that every file of the copy is there, and that none is shorter than its list says. It writes nothing. |
| `--test=DIRECTORY` / `-t` | Test that the copy can be restored. See [A test of a copy](#tr2restore-test) below. |
| `--free-percent=N` | With `--test`: the percent of the disk that must stay free with the copy restored (10 by default). |

The exit code is 0 for done, 1 for error, and 64 for a command line that is not
right. With `--test` it is also 2: the test was not done. The manifest of the copy goes to
stdout as one JSON document. The messages and the logs go to stderr.

## Example

Go back to the copy of a store:

CAUTION: what the store wrote after the copy is only in `myapp.old`. If an `archive_keeper` has a
[replica](#archive-sender-replicas) of this store, it does not keep those records for you: when the yuno starts, the
replica becomes equal to the restored store. Remove `myapp.old` only when you have from it all that you need.

CAUTION: the next copy of the store can remove the copy that you restored, because `copies_kept` is 1 by
default. If you can need that copy again, put it in another place before you start the yuno. The `cp` of the
example does it.

```bash
ycommand -c 'kill-yuno id=<id>'
mv /yuneta/store/myapp/myapp /yuneta/store/myapp/myapp.old
tr2restore /yuneta/copies/myapp/myapp/1798201046 /yuneta/store/myapp/myapp
cp -a /yuneta/copies/myapp/myapp/1798201046 /yuneta/copy_1798201046
ycommand -c 'run-yuno id=<id>'
```

```text
tr2restore: a good copy of the store 'myapp' as it was at 2026-12-25T13:57:26Z: 41233 files, 18230112344 bytes
tr2restore: restored in '/yuneta/store/myapp/myapp'
```

(tr2restore-test)=
## A test of a copy

`--test` restores the copy in a directory apart, and leaves nothing there. It is new in 7.45.0. `DIRECTORY` must exist, and its disk needs room for the whole copy.

```bash
tr2restore --test=/yuneta/restore_test /yuneta/copies/myapp/myapp/1798201046
```

```text
{
    "result": "good",
    "error": "",
    "copy": "/yuneta/copies/myapp/myapp/1798201046",
    "kind": "store",
    "files": 41233,
    "bytes": 18230112344,
    "topics": 12,
    "keys": 3400,
    "records": 50233411,
    "seconds": 412
}
```

It restores the copy in `<DIRECTORY>/.restore-test`, and compares each file with the one of the copy. If the copy is of a store, it opens the store and reads all
its records. Then it removes `.restore-test`. It runs with a low priority of processor and disk. A test
writes 1000 lines of log at most.

| `result` | Exit code | |
|---|---|---|
| `good` | 0 | The copy can be restored, and all its records can be read |
| `encrypted` | 0 | The files are good. The store is encrypted, so the test did not read its records. If a file of the store is damaged, the result is `bad` |
| `bad` | 1 | The copy cannot be restored, or a record cannot be read. `error` says why |
| `not_done` | 2 | The test says nothing about the copy: there is no room, another test runs in `DIRECTORY`, `DIRECTORY` is inside the copy, the copy is inside `<DIRECTORY>/.restore-test`, the copy needs a later SDK, `DIRECTORY` is not there or cannot be written, what another test left cannot be removed, or this machine cannot write or read the restored files. `error` says why |

Only one test can run in a `DIRECTORY`. If something cuts a test, the next one removes what it left. With no `COPY`, it only does that:

```bash
tr2restore --test=/yuneta/restore_test
```

The `archive_keeper` does this test alone, with `restore_test_days`.

## What it does

`tr2restore` reads the whole copy first. If the copy is not good, it writes
nothing. Then it copies the bytes in `<DIRECTORY>.new`, syncs them to the disk, and
gives the directory its name. So a `DIRECTORY` that exists is a whole store. The new
store shares no file with the copy, and you can restore the same copy again.

It keeps the mode, the times and the holes of each file. When root runs it, it keeps the
owner of the files too. If another user runs it, the files are of that user:
run it as the user of the yuno.

It opens no link that is inside the copy. The two paths that you give are followed as they
are, and one of their directories can be a link. If another user can change those
directories, look at where they go before you run it as root.

If the machine stops in the middle, `<DIRECTORY>.new` stays. Remove it, and run the
command again.

The copy of an encrypted store is encrypted, and its keys are not in the copy.
The restored store needs the file of keys of the original one.

If `tr2restore` says *"only a yuno of the SDK 7.36.0 or of a later one can read
it"*, a yuno with an SDK older than that does not read the store that you restore.
