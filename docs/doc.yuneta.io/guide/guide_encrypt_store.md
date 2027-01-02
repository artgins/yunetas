(guide-encrypt-store)=
# Encrypting and compressing a store

This guide takes a store of timeranger2 from plain files to encrypted files,
and then to compressed files. The encryption needs SDK 7.36.1 or later, and the
compression needs 7.36.0 or later. A treedb with a `file` column needs 7.46.0 or
later. Both features are off by default, and you can
use one without the other.

The page [Three keys of a store](https://doc.yuneta.io/store-encryption) shows
who can open each record at each level of encryption. The page
[Encryption: where everything is set](#encryption) has all the settings, and the
steps for a new installation: which node keeps the copies of the keys, and how to
see the state of each node.

The examples use these names. Replace them with yours:

| Name | What it is |
|---|---|
| `mydb` | The name that you give to the keys |
| `<id>` | The id of the yuno, as `list-yunos` says it |
| `tranger` | The service of the yuno that has the class [`C_TRANGER`](#gclass-c-tranger) |
| `tracks` | A topic of the store |

## Encrypt a store

CAUTION: a lost key is lost data. Copy the file of keys to a safe place before
the yuno writes its first encrypted record (step 3).

CAUTION: do not run an encrypted store with SDK 7.35.0 or before. That SDK
writes each new record in clear and says nothing. Since 7.38.0 the agent
[refuses a snap](#yuneta-agent-min-sdk) that has such a binary for the yuno.

CAUTION: if the store is a treedb with a `file` column, do not use an SDK before
7.46.0 in any yuno that opens it. That SDK encrypts the records, but it writes each
photo or document in clear and says nothing. It cannot read the
[encrypted files](#encryption-files) either.

Run the commands on the node of the yuno.

1. Update the agent, and every yuno and every tool that opens the store, to SDK
   7.36.1 or later, or to 7.46.0 or later for a treedb with a `file` column. Include the replicas. SDK 7.36.0 encrypts the same files, but
   in some processors its core dump can have a key of the store.

2. Make the keys:

   ```bash
   ycommand -c 'create-store-key name=mydb'
   # -> {"name": "mydb", "path": "/yuneta/agent/keys/mydb.keys", "current": 1, "versions": [1],
   #     "encrypt": true, "suite": "aes-256-gcm", "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}
   ```

3. Make sure that the keys have a safe copy. When the node has a
   [holder](#encryption) (7.46.0+), the copy goes there by itself, and
   `encryption-status name=mydb` says `"safe": true`. When it has none, copy
   `/yuneta/agent/keys/mydb.keys` to a safe place outside the node, as the user
   `yuneta`, and say it to the agent with `confirm-store-key-copy`. Keep the copy
   apart from the backup of the store. Write down the `fingerprint` too.

4. Put the path of the file in the configuration of the yuno. Do the same in
   each replica yuno of the store:

   ```json
   "global": {
       "tranger.keys_file": "/yuneta/agent/keys/mydb.keys"
   }
   ```

5. Load the configuration and restart the yuno, as in
   [Recipe C](#dy-recipe-config). Start the replicas first and the master last. If the
   master starts first, it writes encrypted records that a replica with no keys cannot read.

6. Make sure that the store encrypts:

   ```bash
   ycommand -c 'command-yuno id=<id> service=tranger command=cipher-info'
   # -> {"keys": true, "encrypt": true, "required": true, "current": 1, "versions": [1],
   #     "not_read": {"no_key": 0, "bad_tag": 0},
   #     "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}
   ```

   `keys` and `encrypt` must be `true`. The `fingerprint` must be the one of
   step 2. The two counters of `not_read` must be 0.

7. Read the store with a tool, which now needs the file of keys:

   ```bash
   tr2list /yuneta/store/myapp/mydb/tracks --key-file=/yuneta/agent/keys/mydb.keys -l3
   ```

### Other classes with a store

Step 4 changes with the class that opens the store:

| Class | The configuration | `reload-keys` goes to |
|---|---|---|
| [`C_TRANGER`](#c-tranger-keys-file) | `"tranger.keys_file"` | The service of the tranger |
| [`C_TREEDB`](#c-treedb-keys-file) | `"treedbs.keys_file"`, one file for all its treedbs. With `file` columns, SDK 7.46.0 or later | `service=treedbs` |
| [`C_QIOGATE`](#c-qiogate-keys-file) | `keys_file` in the `kw` of the gate | `service=gobj_tranger_<name of the gate>` |

`C_AUTHZ`, `C_TASK_MANAGER`, the MQTT broker, `emailsender`, `webstats` and `program_runner` make their store themselves. The setting and the
service of each one are in [The classes with a store of their own](#encryption-own-store) (7.46.0+).

### What changes in the store

Only the new records are encrypted. The old ones stay plain until the retention
of the topic deletes them, and the store reads both kinds together. There is no
migration.

These parts stay in clear, because the store uses them as its index:

- The names of the keys. In a treedb they are the `id` of each node.
- The times and the size of each record.
- The names of the topics and their columns.
- The size, the type and the sha256 of each file of a `file` column. The bytes of the file
  [are encrypted](#encryption-files) (7.46.0+).

The keys protect what leaves the node: a disk, a backup, or an archive. They do
not protect the store from the people who run the node, because the file of keys
belongs to the user `yuneta`. A backup of all `/yuneta` carries
`/yuneta/agent/keys`, so it carries the keys. Leave that directory out of it.
[A copy of a store](#c-tranger-copy-directory) (7.39.0+) does not have the keys. Who
restores it needs the file of keys.

If a value must be secret for the people who run the node too, encrypt it in the
browser. See [End-to-End Encrypted Values](../api/js/e2e.md).

## Rotate the key

Rotate the key when a copy of the file was in the wrong hands, or when the rules
of your organization ask for it.

CAUTION: if a replica of the store has an SDK older than 7.46.0, send `reload-keys`
to it before the master. A replica without the new key cannot read what the master
writes with it. From 7.46.0 on, a replica takes the new key by itself.

1. Add a new key to the file:

   ```bash
   ycommand -c 'rotate-store-key name=mydb'
   # -> {"name": "mydb", "path": "/yuneta/agent/keys/mydb.keys", "current": 2, "versions": [1, 2],
   #     "encrypt": true, "suite": "aes-256-gcm", "fingerprint": "c41f0e7d2b9835aa60d7e1f4938c25be"}
   ```

2. Make sure that the new key has a safe copy: `encryption-status name=mydb` says
   `"safe": true`. A holder gets it by itself. With no holder, copy the file to the safe
   place again and confirm it, because the old copy does not have the new key.

3. Give the new key to the yuno that writes the store:

   ```bash
   ycommand -c 'command-yuno id=<master> service=tranger command=reload-keys'
   ```

4. Run `cipher-info` on that yuno. `current` must be the new version, and the
   `fingerprint` must be the one that `list-store-keys` answers.

A rotation does not encrypt the old records again. They keep their old key,
which stays in the file. So a person with the old file still reads the old
records, and does not read the new ones.

## Give each device or customer its own key

A group is a set of keys of the store with a file of keys of its own. If you
delete the file of a group, the history of that group becomes unreadable and no
other group changes. Use it to erase the data of one device or one customer.

The store needs its own `keys_file` too. Add the groups to the configuration of
the yuno, and restart it:

```json
"global": {
    "tranger.keys_file": "/yuneta/agent/keys/mydb.keys",
    "tranger.groups_keys_dir": "/yuneta/agent/keys/mydb.groups",
    "tranger.groups_autocreate": true,
    "tranger.topic_groups": {"tracks": "{key}"}
}
```

`"{key}"` makes one group for each key of the topic. A fixed name, such as
`"tenant1"`, puts the whole topic in one group. With `groups_autocreate` the
master makes the file of a new group at its first record.

After the restart, run `cipher-info` and read `topic_groups`. Each topic must
have `"open": true`. If it has `false`, the topic is not open or its name is
wrong. The records of a topic with a wrong name go with the key of the store.

CAUTION: with `groups_autocreate`, new files of keys appear at any time. A
[holder](#encryption) gets each one some seconds later. With no holder, copy the directory
`mydb.groups` to the safe place regularly.

### Erase the history of a group

CAUTION: this cannot be undone. The records of the group are lost when no copy
of its file of keys is left.

```bash
ycommand -c 'delete-store-key name=mydb group=dev-17 force=1'
ycommand -c 'command-yuno id=<id> service=tranger command=reload-keys'
```

Then delete the copies of that file: the one of each holder
([`delete-held-key`](#encryption)), the safe copy, the backups of the node, and the other
nodes that have it. Each copy still opens the history.

Without `reload-keys` the yuno continues to read and write the group with the
keys in its memory. Do not delete the file with `rm`. It leaves no mark of the
last version, so the store refuses the next keys that you make for that group.

A treedb cannot have groups. It loads every node when it opens, so one locked
group stops the whole treedb. The details are in
[the groups of `C_TRANGER`](#c-tranger-groups).

## Move the keys to another node

A copy of the store on another node needs the same keys. Three commands move them wrapped,
which means encrypted for one receiver: `node-wrap-key` on the receiver,
`export-store-key` on the node that has the keys, and `import-store-key` on the
receiver. No key travels in clear.

The steps are in
[Keys for another node](#yuneta-agent-store-keys). Read the fingerprint of the
receiver on its own console. A fingerprint that comes in the same message as the
public key proves nothing.

(encrypt-store-recover)=
## Recover from a fault

| What you see | Cause | What to do |
|---|---|---|
| CRITICAL *"The store is encrypted and this yuno has no keys_file..."* | The configuration lost its `keys_file` | Put the path back and restart the yuno |
| ERROR *"Cannot append record, it must be encrypted and it cannot be: nothing written"* | The store has no keys, or the group of the record is locked | Read the `cause` of the ERROR. Bring back the file of keys that it names |
| *"These are not the keys of this store..."* | The file belongs to another store, or somebody made it again | Bring back the file from the safe copy |
| `not_read.no_key` is not 0 | A key version or a group is not here | Bring back the newest copy of the file |
| `not_read.bad_tag` is not 0 | The bytes of a record changed on the disk, or its key is another one | Look for the records in the log of the yuno. Restore the damaged files from a backup |

CAUTION: never put an older copy over the file of the node. After a rotation the file has a key
that the older copy does not have. The store takes the older copy with only a WARNING, and the records
of that key are not read any more.

1. If the node has a file with that name, compare its versions with the ones of the copy. The
   command shows the numbers of the keys, never a key:

   ```bash
   jq -c '{current, versions: (.keys | keys)}' /yuneta/agent/keys/mydb.keys /path/of/the/safe/copy/mydb.keys
   # -> {"current":2,"versions":["1","2"]}     the file of the node
   # -> {"current":3,"versions":["1","2","3"]} the copy: it has all of them, and one more
   ```

   If the file of the node has a version that the copy does not have, stop. The copy is older. Look for a
   newer one.

2. Put the copy in its place, as the user `yuneta`. Keep the file that was there until the store is read:

   ```bash
   cd /yuneta/agent/keys
   cp -p mydb.keys mydb.keys.before            # only if the node has the file
   install -m 0600 /path/of/the/safe/copy/mydb.keys mydb.keys
   ycommand -c 'list-store-keys name=mydb'
   ```

3. When the store is read, delete `mydb.keys.before`. It has keys too.

If the node has a holder, `export-held-key` in the holder and `import-store-key` in
the node bring the file back ([the steps](#encryption)). `import-store-key` never replaces a file. If the node
has a file that is not good, move it first:

```bash
mv /yuneta/agent/keys/mydb.keys /yuneta/agent/keys/mydb.keys.before
```

CAUTION: do not use `delete-store-key` for that. It leaves a mark with the versions of the keys that it deleted. If the
good keys have one of those versions with another key, `import-store-key` refuses them.

Compare the `fingerprint` with the one that you wrote down. If the yuno runs,
send it `reload-keys`. If it answers `-1`, it did not take the file, and it goes on with the keys that it had: look at
the log for the cause. If the yuno stopped, start it with `run-yuno id=<id>`. A yuno
whose file of keys does not load stops at its start by default, because
`on_critical_error` is 2.

If no copy of the file is left, the records are lost. Do not make a new file
with the same name to repair it: the store refuses keys that are not its own. To go on, begin a new store with new keys:

1. Stop the yuno, and move the directory of the store away. Do not delete it. Its records from before the
   encryption are in clear, `tr2list` reads them, and a copy of the keys can appear:

   ```bash
   ycommand -c 'kill-yuno id=<id>'
   mv /yuneta/store/myapp/mydb /yuneta/store/myapp/mydb.nokeys
   ```

2. Make keys with another name, with `create-store-key name=mydb2`, and put their path in `keys_file`, as in
   [Encrypt a store](#guide-encrypt-store). When the yuno starts, it makes an empty store.

## Go back to a plain store

Do not remove `keys_file` from the configuration: the store refuses to write
without it. Add `"encrypt": false` to the file of keys instead, as the user `yuneta`.

CAUTION: do not write the file by hand. A key with a mistake, or a version that is not there any more, is lost
data. These commands change only that field, and keep a copy of the file:

```bash
cd /yuneta/agent/keys
cp -p mydb.keys mydb.keys.before
(umask 077 && jq '.encrypt = false' mydb.keys.before > mydb.keys.new) && mv mydb.keys.new mydb.keys
ycommand -c 'list-store-keys name=mydb'     # "encrypt": false, and the same "versions" as before
```

Then send `reload-keys` to the yuno, and delete `mydb.keys.before`. The new records are plain, and the old ones
are still read with the keys. Keep the file while the store has encrypted
records. The store still knows its keys: another key under the version 1 is
refused.

## Compress the old files

Compression makes the old files of a topic smaller. In the telemetry stores
that were measured, the content became 6 to 21 times smaller. It works on plain
stores and on encrypted ones.

CAUTION: an SDK of 7.35 or before does not find the content of a compressed
file. Update every program that reads the store first, the tools included.

1. Name the topics in the configuration of the master, with the days to keep as
   they are:

   ```json
   "global": {
       "tranger.compress_after_days": {"tracks": 7}
   }
   ```

2. Restart the yuno. It compresses the old files in the background: 10 seconds
   after its start, and then each hour.

3. Read how it goes:

   ```bash
   ycommand -c 'command-yuno id=<id> service=tranger command=compress-info'
   ```

   `last` compares `bytes_before` and `bytes_after` for each topic. `left` names
   the files that stayed as they were, with the cause. If `not_open` has your
   topic, the topic is not open or its name is wrong.

A read in time order costs the same as before. One record read alone goes from 7
to 41 microseconds, so do not compress a topic whose old records are read one by
one. A queue cannot be compressed.

CAUTION: do not copy a live store with `cp`. The copy is not coherent, and a file
can disappear during the copy, because its compressed file replaces it. Use
[`copy-store`](#c-tranger-copy-directory) (7.39.0+), or stop the yuno first.

To undo it, for example before you go back to an older SDK, take the topic out
of `compress_after_days`, restart the yuno and run:

```bash
ycommand -c 'command-yuno id=<id> service=tranger command=expand-key-files topic_name=tracks'
ycommand -c 'command-yuno id=<id> service=tranger command=compress-info'
```

The work is done when `files_left` is 0. If it is not 0, wait 10 seconds and run
the first command again. Then an older SDK can read the store, but
`activate-snap` still refuses it, because the store keeps
[the oldest SDK that it needed](#tranger2_min_sdk_version). Use
`ignore_min_sdk=1` for that snap.

## What it costs

| Work | Plain | Key of the store | Key of a group |
|---|---|---|---|
| Append a record | 2.08 µs | 2.65 µs | 2.93 µs |
| Load a record | 1.26 µs | 1.73 µs | 1.79 µs |
| Disk, for each record | | 31 bytes more | 39 bytes more |

The records of this measure have about 60 bytes, which is the worst case. More
figures are in [Performance](../performance.md).

## The reference

- Every setting, in one page: [Encryption](#encryption).
- The attributes: [`C_TRANGER`](#c-tranger-keys-file).
- The commands of the keys: [the agent](#yuneta-agent-store-keys).
- The design and its limits:
  [`DESIGN-encryption-at-rest.md`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/DESIGN-encryption-at-rest.md)
  and
  [`DESIGN-compression.md`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/DESIGN-compression.md).
