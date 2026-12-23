(util-treedb_list)=
# `treedb_list`

List the nodes of a **TreeDB** graph database (stored on timeranger2), walking
topics and their hook/fkey links, including each node's `__md_treedb__`
metadata.

## Usage

```bash
treedb_list PATH [options]
```

## Options

| Option | Purpose |
|--------|---------|
| `--database` / `-b` | TreeDB database (auto-resolved from `PATH` if omitted) |
| `--topic` / `-c` | Topic to list |
| `--ids` / `-i` | Comma-separated node ids |
| `--fields` / `-f` | Select output fields |
| `--mode form\|table` | Output layout |
| `--recursive` / `-r` | Walk subtopics |
| `--print-tranger` / `--print-treedb` | Raw JSON dumps of the underlying tranger / treedb |
| `--follow` / `-F` | Live CREATE/UPDATE/DELETE (not with `-r` or `--print-*`) |
| `--dry-run` / `-n` | Resolve and print the plan only |
| `--key-file=FILE` | The file of keys of an encrypted store (`keys_file` of [`C_TRANGER`](#gclass-c-tranger)). Without it the encrypted records are not read |
| `--groups-dir=DIR` | The directory of the keys of the groups of the store (`groups_keys_dir`). It needs `--key-file`. Without it the records of the groups are not read |

## An encrypted store

A store with [encryption at rest](#c-tranger-keys-file) is read with its
file of keys, and the records of its groups with the directory of their
keys too. Both are files of the user `yuneta`:

```bash
treedb_list /yuneta/store/myapp/treedb_myapp --key-file=/yuneta/agent/keys/mydb.keys
treedb_list /yuneta/store/myapp/treedb_myapp --key-file=/yuneta/agent/keys/mydb.keys --groups-dir=/yuneta/agent/keys/mydb.groups
```

A record that cannot be decrypted is not shown, and the log says *"Cannot
read the record, it is encrypted and it cannot be decrypted"*: the key file
is missing, it is not the one of the store, or the record is of a group and
`--groups-dir` is missing. `--groups-dir` with no `--key-file` is refused:
*"Can't use the keys of the groups of DIR (it needs --key-file too)"*.

## See also

- [TreeDB graph model](../../../yunos/c/yuno_agent/YUNO_TREEDB.md).
- [`utils/c/treedb_list/README.md`](https://github.com/artgins/yunetas/blob/7.34.57/utils/c/treedb_list/README.md).
