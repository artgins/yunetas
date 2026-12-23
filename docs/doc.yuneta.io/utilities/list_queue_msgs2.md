(util-list_queue_msgs2)=
# `list_queue_msgs2`

List the messages of a **msg2db queue** (a queue persisted on timeranger2 — the
same queue API the MQTT broker and emailsender use). By default it shows only
*pending* messages.

## Usage

```bash
list_queue_msgs2 PATH [options]
```

| Option | Purpose |
|--------|---------|
| `--all` / `-a` | Include non-pending messages (default: pending only) |
| `--print-local-time` / `-t` | Local timestamps |
| `--verbose` / `-l` | Verbosity level |
| `--key-file=FILE` | The file of keys of an encrypted store (`keys_file` of [`C_TRANGER`](#gclass-c-tranger)). Without it the encrypted records are not read |
| `--groups-dir=DIR` | The directory of the keys of the groups of the store (`groups_keys_dir`). It needs `--key-file`. Without it the records of the groups are not read |

## An encrypted store

A store with [encryption at rest](#c-tranger-keys-file) is read with its
file of keys, and the records of its groups with the directory of their
keys too. Both are files of the user `yuneta`:

```bash
list_queue_msgs2 /yuneta/store/queues/myapp --key-file=/yuneta/agent/keys/mydb.keys
list_queue_msgs2 /yuneta/store/queues/myapp --key-file=/yuneta/agent/keys/mydb.keys --groups-dir=/yuneta/agent/keys/mydb.groups
```

A record that cannot be decrypted is not shown, and the log says *"Cannot
read the record, it is encrypted and it cannot be decrypted"*: the key file
is missing, it is not the one of the store, or the record is of a group and
`--groups-dir` is missing. `--groups-dir` with no `--key-file` is refused:
*"Can't use the keys of the groups of DIR (it needs --key-file too)"*.

## See also

- [`msg2db_list`](msg2db_list.md) — msg2db topic listing.
- [`utils/c/list_queue_msgs2/README.md`](https://github.com/artgins/yunetas/blob/7.34.57/utils/c/list_queue_msgs2/README.md).
