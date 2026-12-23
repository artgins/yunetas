(util-msg2db_list)=
# `msg2db_list`

List the messages of a **msg2db** store (a dict-style message store on
timeranger2), via its pkey / pkey2 indices (the active message plus its
instances), including each record's `__md_msg2db__` metadata.

## Usage

```bash
msg2db_list PATH [options]
```

`PATH` is a positional argument: the tranger root, the database, or even a
topic directory — `msg2db_list` resolves the database and topic from it when
`--database` / `--topic` are omitted.

## Options

| Option | Purpose |
|--------|---------|
| `--database` / `-b` | msg2db database (auto-resolved from `PATH` if omitted) |
| `--topic` / `-c` | Topic to list |
| `--ids` / `-i` | Comma-separated message ids |
| `--fields` / `-f` | Select output fields (implies table mode) |
| `--mode form\|table` | Output layout |
| `--recursive` / `-r` | Walk subtopics |
| `--print-tranger` / `--print-msg2db` | Raw JSON dumps of the underlying tranger / msg2db |
| `--dry-run` / `-n` | Resolve and print the plan only |
| `--key-file=FILE` | The file of keys of an encrypted store (`keys_file` of [`C_TRANGER`](#gclass-c-tranger)). Without it the encrypted records are not read |
| `--groups-dir=DIR` | The directory of the keys of the groups of the store (`groups_keys_dir`). It needs `--key-file`. Without it the records of the groups are not read |

## An encrypted store

A store with [encryption at rest](#c-tranger-keys-file) is read with its
file of keys, and the records of its groups with the directory of their
keys too. Both are files of the user `yuneta`:

```bash
msg2db_list /yuneta/store/myapp/msg2db_myapp --key-file=/yuneta/agent/keys/mydb.keys
msg2db_list /yuneta/store/myapp/msg2db_myapp --key-file=/yuneta/agent/keys/mydb.keys --groups-dir=/yuneta/agent/keys/mydb.groups
```

A record that cannot be decrypted is not shown, and the log says *"Cannot
read the record, it is encrypted and it cannot be decrypted"*: the key file
is missing, it is not the one of the store, or the record is of a group and
`--groups-dir` is missing. `--groups-dir` with no `--key-file` is refused:
*"Can't use the keys of the groups of DIR (it needs --key-file too)"*.

## See also

- [`list_queue_msgs2`](list_queue_msgs2.md) — msg2db **queue** listing.
- [`treedb_list`](treedb_list.md) — sibling tool for **TreeDB** graph databases.
- [`utils/c/msg2db_list/README.md`](https://github.com/artgins/yunetas/blob/7.34.57/utils/c/msg2db_list/README.md).
