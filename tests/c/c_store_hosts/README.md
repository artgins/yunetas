# c_store_hosts test

Tests the gclasses that create a `C_TRANGER` of their own: `C_TREEDB` (one for
`__system__` and one for each treedb) and `C_QIOGATE` (the one of its queue).
The attributes of `C_TRANGER` for the encryption at rest (`keys_file`, the
groups) and for a power cut (`sync_ms`) are attributes of theirs too, and
must reach the store.

- A `C_TREEDB` with a `keys_file`: no node is in clear in its store. The file
  of keys is rotated, and one `reload-keys` of the `C_TREEDB` gives the new
  version to its two stores. With no user it is refused (`-403`). The treedb
  is closed and opened: the nodes of both versions are read.
- A `C_TREEDB` with no `keys_file`: the node is in clear, as always, and
  `reload-keys` answers `-1`.
- A `C_QIOGATE` with a `keys_file` and the group `tenant1` for its topic: the
  message is not in clear, `tenant1.keys` is made, and the gate, stopped and
  started, sends the message.
- A `C_QIOGATE` whose file of keys is not there: `queue_ready` is false and
  the gate refuses messages. The file is made, and the next try opens the
  queue.

The stores and the files of keys are under `/tmp/test_c_store_hosts`. No port
is used. Three log lines are expected, those of the queue with no file of
keys. The memory is checked at the end.

## Run

```bash
ctest -R test_c_store_hosts --output-on-failure --test-dir build
```
