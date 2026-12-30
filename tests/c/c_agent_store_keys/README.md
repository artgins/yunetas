# test_c_agent_store_keys

The real `yuneta_agent`, in a sandbox, as the keeper of the keys of the
encrypted stores of its node (`kernel/c/timeranger2/DESIGN-encryption-at-rest.md`
§14 and §15). A peer of its 1991 (`client.py`) drives its commands:

- `list-store-keys` with no directory answers an empty list.
- `create-store-key` refuses a name that is not a file name (empty, `../x`,
  `.hidden`, `a/b`, `a b`) and makes nothing. A good name makes
  `/yuneta/agent/keys/<name>.keys`, mode `0600`, in a directory of mode
  `0700`, with one key of 64 hex digits. A name that exists is refused and
  its keys do not change.
- `rotate-store-key` adds the version 2 and names it as the current one. The
  key 1 stays. No other file is left in the directory.
- `list-store-keys` answers a row for each file: its path, its versions and
  the current one. A file that does not load has an `error`, and
  `rotate-store-key` leaves it as it was.
- With `group=<group>` the commands work on the keys of a group of the
  store, `/yuneta/agent/keys/<name>.groups/<group>.keys`: the directory of
  the groups is made with mode `0700`, a bad group name is refused,
  `rotate-store-key` adds a version to the group and leaves the keys of the
  store, and `list-store-keys name=<name>` lists the groups of the store.
  A group is named as the store names it (`tranger2_group_name_ok()`): with
  the group `"{key}"` of a topic the store makes `<key>.keys` by itself, so
  `AA:BB:CC:01`, `user@example.com` and `tenant 1` are created, rotated,
  listed and deleted too. The name of a store stays of `[A-Za-z0-9._-]`.
  The answers of `rotate-store-key` and `delete-store-key` of a group name
  the group (*"...keys of the group dev1 of mydb..."*).
- `node-wrap-key` makes the wrap key of the node at its first call (a
  private file `0600` in `.wrap`, mode `0700`) and always answers the same
  public key, with its fingerprint (32 hex digits). `export-store-key`
  wraps the keys for a public key: it refuses no recipient, a bad public
  key and no keys, and its answer has no key in clear. It needs
  `fingerprint=`: with none, with the fingerprint of another key, and with
  the wrong one in the parameter and the right one inside the recipient, it
  wraps nothing. The fingerprint in capitals is the same one. The wrap says
  who it is for (`recipient_fingerprint`) and the fingerprint of its keys
  (`keys_fingerprint`), which is the one that `list-store-keys` answers.
  `import-store-key` refuses a changed wrap, a name that exists, and a node
  with no wrap key; with a good wrap it makes the same keys in a file
  `0600`, and it answers their fingerprint.
- `delete-store-key` is refused without `force=1`, for the keys of a store
  and for those of a group. Its answer says that a yuno that has the keys
  in memory goes on WRITING with them, and how to end that: stop the yuno
  (the keys of a store), or `reload-keys` (the keys of a group).
  It leaves the mark `<group>.gone` beside the file, with the last version,
  the fingerprints and no key. `list-store-keys` does not list it, and `create-store-key` of
  the same group makes the version after it.
- `delete-store-key` of a store with two groups says that the keys of the two
  are still there, and `list-store-keys` lists the store with `groups` 2 and an
  `error`, until they are deleted too.
- `read-file`, `read-json` and `read-binary-file` refuse a file of keys, by its
  path, by a path with `..` and through a link of another directory. They
  answer another file of the agent.
- `rotate-store-key` and `delete-store-key` refuse a name that is a symbolic
  link.
- A temporary file of keys whose process died is deleted at the next write.
  The one of a process that lives stays. A group with a name of 247 bytes, the
  longest one, is created, rotated and deleted.

No answer has a key, nor a piece of 32 characters of a key: a log can cut a
long text. After the agent stops in order, `run_test.sh` checks that its log
and the audit of its commands have no piece of a key either. It checks that
the log says that the keys were rotated, that `create-store-key` is in the
audit, and that the agent left no memory. The keys are those of the stores
and of the groups, and the secret parts of the private key of the node.

It is skipped (exit 77) on a machine with no unprivileged namespaces, no
`ip` command or no `websockets` module of python3.

```bash
ctest -R test_c_agent_store_keys --output-on-failure --test-dir build
```
