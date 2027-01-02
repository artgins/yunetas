# test_c_agent_key_copies

The safe copies of the files of keys of a node ([Encryption](../../../docs/doc.yuneta.io/encryption.md)), with three real
programs in one sandbox: the agent of a node with keys, the agent of its holder, and their control center. The keys go from
one agent to the other through the control center, so a test with one real side does not see a message that the other side
does not take. The first runs of this test found two of those: the agent did not learn that the control center carries the copies,
and the control center sent its answers to the wrong gobj.

Each agent has its own `/yuneta`, host name, ports and certificate. The control center knows a node by the key of its
certificate, so two agents with the same certificate are one node.

## What it pins

1. A configuration names the file of keys before it is made, by a path with `//`: `to_do` says that the keys are not here, and
   later `used_by` has who names them. `add-key-holder` refuses the node itself, a missing or wrong fingerprint, a recipient with no `node_id`, a bad name and a
   holder that exists. The copy is not made while `keep_store_keys` of the holder is off: `encryption-status`, `list-key-holders`
   and the alert `store_key_without_copy` say why. When it is on, the copy goes with no command and the alert ends.
2. The holder has one file for the keys, mode `0600`, and `list-held-keys` says whose they are.
3. After `rotate-store-key` the copy is of the new keys, and the holder keeps the old ones too. When the holder stops keeping keys, the
   new ones have no safe copy, and the node still says that the holder has the old ones. A file of keys that appears in
   the directory by hand, a group made by command, and a group whose file its yuno makes get their copies by themselves.
4. `confirm-store-key-copy` notes a copy made by hand. After a rotation it is not a copy any more. When the system has no more
   watches, `to_do` says which directory is not watched, and the copies are made all the same. After a restart it is watched.
5. After a restart the node knows its copies. With no control center there is no copy, and the status and the alert say why.
   When it is back, the copy is made. When the holder is gone, a copy that it confirmed 2.9 days ago is safe, and the status says that
   it does not answer. One of 3.1 days ago is not safe, and it has its alert.
6. The file of keys is lost: the log has an ERROR and the status has the copies. `export-held-key` in the holder and
   `import-store-key` in the node bring back the same keys. A file whose name no command takes has no copy, and `to_do` says it.
   When the directory of the keys cannot be read, `to_do` says it and the keys stay as they were. The holder, that is not a closed
   node, says that every user can take the keys that it keeps.
7. `delete-store-key` says where the copies are. `delete-held-key` and `confirm-store-key-copy gone=1` end with them.
8. The holder does not take a copy that a peer sends, only the ones of its control center. After `delete-key-holder` no copy is safe,
   and another node with the name of the old holder does not make them safe, nor the same node with another wrap key. `delete-held-key` with `groups=1` deletes the copies of a
   store with its groups, and with `whole_node=1` all the ones of a node, with their directories.

At the end, no log has a key, nothing in the holder or in the records of the copies has a key in clear, no yuno has *"system memory
not free"*, and the only ERRORs are of the node: the wrong fingerprint of the step 1, the watch of the step 4, and the lost file, the
bad name and the directory that cannot be read of the step 6.

[`key_copies`](../key_copies/README.md) tests the records of the copies with no agent: what does not depend on the three programs.

It takes some 35 seconds. Skipped (exit 77) without the two binaries, `openssl`, `ip` or unprivileged namespaces, and with an
agent built with mbedTLS alone: the wrap of the keys needs OpenSSL.

## Run

```bash
ctest -R test_c_agent_key_copies --output-on-failure --test-dir build
KEEP_LOGS=/tmp/logs bash tests/c/c_agent_key_copies/run_test.sh \
    yunos/c/yuno_agent/build/yuneta_agent yunos/c/controlcenter/build/controlcenter   # keeps the three logs
```
