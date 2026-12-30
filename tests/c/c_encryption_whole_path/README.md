# test_c_encryption_whole_path

The encryption of a store, from the hands of the end user to the disk of
another node. The parts have their own tests (`tests/c/tr_treedb_e2e`,
`tests/c/c_store_hosts`, `tests/c/c_agent_store_keys`, `tests/e2e.test.js` of
gobj-js). This test puts them together.

Two nodes run one after the other, each one in namespaces of its own with a
`/yuneta` of its own. In each node run the real agent and a small yuno,
`notes` (`src/`). The yuno has a treedb with a file of keys (`keys_file`) and
a column flagged `e2e`. The client (`client.mjs`) is JavaScript. It encrypts
with `src/e2e.js` of gobj-js and writes to the yuno by websocket, as a browser
does.

1. Node 2 answers its public key (`node-wrap-key`).
2. Node 1 makes the keys of the store (`create-store-key`), and its yuno
   starts with them.
3. The user makes a key from a passphrase. Its descriptor is kept in the
   treedb. A private text in clear is refused, and an encrypted one is taken.
4. A second device of the user has the passphrase alone. It reads the
   descriptor and the note from the treedb, and it changes the text.
5. The key of the store is rotated (`rotate-store-key`, `reload-keys`), and
   another note is written.
6. `export-store-key` wraps the two versions for node 2. The files of the
   store are copied to node 2, without the keys.
7. In node 2 the yuno runs as a replica (`master` false) with no keys. It
   answers no note, and its log says that it has no file of keys.
8. `import-store-key` brings the keys, and the yuno starts again. It reads the
   notes of the two versions. Their private text is still encrypted for it,
   and the user reads it with the passphrase. A write is refused.

Then `run_test.sh` looks for four things where they must not be:

- the private texts and the passphrase, in the two nodes and in all the logs
- the title of a note, a column that is not `e2e`, in the files of the stores
- the encrypted text of the user, in the files of the stores
- a key of the store, in the stores, the logs, the audit of the agents and
  the exported wrap

The yunos and the agents are stopped in order, and their memory is checked.

The test is skipped (77) with no Node.js of version 22 or later, with no
`node_modules` in `kernel/js/gobj-js`, with an SDK that has no OpenSSL, and
where unprivileged namespaces are not allowed.

```bash
ctest -R test_c_encryption_whole_path --output-on-failure --test-dir build
```
