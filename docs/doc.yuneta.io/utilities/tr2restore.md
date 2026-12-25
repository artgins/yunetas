(util-tr2restore)=
# `tr2restore`

Restore a copy of a timeranger2 store, one that `copy-store` or `copy_at` of
[`C_TRANGER`](#c-tranger-copy-directory) made.

## Usage

```bash
tr2restore COPY DIRECTORY
tr2restore --check COPY
```

`COPY` is `<copy_directory>/<database>/<copy_id>`. `DIRECTORY` is the new store,
and it must not exist.

| Option | What it does |
|--------|--------------|
| `--check` / `-c` | Only make sure that every file of the copy is there, and that none is shorter than its list says. It writes nothing. |

The exit code is 0 for done, and 1 for error. The manifest of the copy goes to
stdout as one JSON document. The messages and the logs go to stderr.

## Example

Go back to the copy of a store:

```bash
ycommand -c 'kill-yuno id=<id>'
mv /yuneta/store/myapp/myapp /yuneta/store/myapp/myapp.old
tr2restore /yuneta/copies/myapp/myapp/1798201046 /yuneta/store/myapp/myapp
ycommand -c 'run-yuno id=<id>'
```

```text
tr2restore: a good copy of the store 'myapp' as it was at 2026-12-25T13:57:26Z: 41233 files, 18230112344 bytes
tr2restore: restored in '/yuneta/store/myapp/myapp'
```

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
