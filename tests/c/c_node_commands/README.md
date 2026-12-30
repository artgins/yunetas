# c_node_commands test

What the read commands of `C_NODE` ANSWER (their permissions are tested in
`tests/c/c_node_authz`). It uses a small treedb: departments in a tree (the self
hook `departments`), users under departments (`users`), items with a pkey2
(`version`). On it, the test asks:

- `treedb-info`: the treedb name, `master: true`, `schema_version` 1 and the
  topics.
- `node`: a node with its links (`department_id` names `top`, the `users`
  hook holds `ana`). A node that is not there answers `-1`, *"Node not
  found"*, `data` null.
- `nodes` with a filter by a fkey or a hook column whose list holds a number, a
  null or a dict: that element matches nothing. Up to 7.44.5 it was read as a
  text in a fkey column, and it matched every node in a hook column.
- `instances` (both versions of `item1`, `v1` and `v2`) and `pkey2s`
  (`["version"]`).
- `jtree` of `top` by `departments` with `rename_hook: "data"`: the children
  whole in `data`, each with its `__path__` (`` top`dev ``), the hook itself
  gone. And without `rename_hook`: the children whole in the hook itself,
  each ONCE (up to 7.25.22 after the refs the hook held: `dev ops dev ops`).
- `parents` of `dev` (`top`, `["top"]` with `options: {only_id: 1}`, `[]` for
  the root) and `children` (`dev ops` of `top`, `ana` by the `users` hook of
  `dev`, nothing by `users` of `top`, not recursive). With no `options`:
  up to 7.25.22 both logged an ERROR with a stack for every option they
  looked for (*"kw must be list or dict"*: six for `parents`, one for
  `children`), because the options were read off a NULL. Now they are an
  empty dict, as `nodes` already did.
- `hooks` of `departments` (`departments`, `users`) and `links` of `users`
  (`departments`) and of `departments` (`department_id`).
- `print-tranger` with `path: "topics"`: the subtree, `departments` in it.
- A kw that carries a gbuffer through `treedbs`, `links`, `hooks` and
  `node`: each keeps its reference to the kw with `kw_incref()`, which takes
  one of the gbuffer too (red with `json_incref()`, as up to 7.25.4: eight
  *"BAD gbuf_decref()"*). And through `snaps`, whose kw is a FILTER,
  released with `JSON_DECREF`: it goes in with `json_incref()`. Up to 7.30.17
  it went with `kw_incref()` and the gbuffer of every call leaked (the leak
  check of `main.c` fails).
- The node API where the method is not reached (a NULL gobj, or a topic that
  is not there for `delete_node`), each kw carrying a gbuffer: it is
  released as the method releases it. `get_node` releases it with `KW_DECREF`, and
  `list_snaps`, `topic_jtree`, `node_tree` and `delete_node` (all the
  refusals of `mt_delete_node` too) with `JSON_DECREF`. Up to 7.30.17 each
  of these paths released it the other way: a leak, or *"BAD
  gbuf_decref()"*.
- The snaps, on the data: `shoot-snap s1`, the node changed and saved.
  `activate-snap s1` marks it active (`snaps` says so) and the treedb opened
  again (C_NODE stopped and started, as the agent's `restart_nodes()` does)
  shows the node as it was (INFO *"loading snap_tag 1"*). After `deactivate-snap`
  and opened again, the node is as it is.

- `export-db` (`filename: roundtrip`, written as `roundtrip.trdb.json`
  under the realm's `temp/`) and `import-db` of that file, with `dev`
  renamed meanwhile, in each mode of `if-resource-exists`: `skip` (nothing
  overwritten, every node ignored, `dev` keeps its new name), `overwrite`
  (every node overwritten, none added, `dev` back to what was exported) and
  the default, abort (`-1`, *ABORTED*). Each node that exists is tried
  first: one WARNING *"Node already exists"* each. An `export-db` whose
  `filename` does not fit in a file name with its `.trdb.json` (254 bytes)
  is refused, *"Filename too long"*, and writes no file (it wrote one under
  the name cut at 254 bytes, with no extension).
- `export-db` over an export that is there. The file is written aside
  (`.export-db.<yuno>.<treedb>.new`) and takes the name when it is whole. A directory
  with the name of the file aside makes the write fail: the answer is `-1`,
  and the old export stays with its inode and its size.
- `treedb-info` and `topics` with the `treedb_name` of a treedb of another
  tranger, which has its own `C_NODE` service: its `schema_version` (7) and
  its topic.
- `children` with `options: {"only_id": {}, "refs": []}`: the children as with
  no options, and one WARNING for the command.
  The file is `0660`, because the nodes can hold credentials. Up to 7.34.57 it
  was `0666`.

What a command names, and the record it hands over, is the peer's data,
refused with a WARNING that `main.c` lists in order: among them a record whose
`id` is not a string, and one with a NUL in a string, in its id or down it
(the id `"dx\u0000evil"` took the key `dx`, and an update
of `top` with the id `"top\u0000x"` saved that id under `top`). The answer is
`Wrong record: <why>`.

Set `C_NODE_COMMANDS_PROBE=1` to print every answer.

## Run

```bash
ctest -R test_c_node_commands --output-on-failure --test-dir build
```
