# Design: encryption at rest for timeranger2 and treedb

Status: **L1, L2 AND L3 IMPLEMENTED** (2026-12-23). What stays a proposal is
said at the end of §13, §14, §15 and §16. §13 says what is in the code of phase 1, the decisions it took,
its measured cost and what it does not do. §14 is phase 2: the agent as keeper
of the keys. §15 is L2: the key of a group, and the post-quantum wrap. §16 is
L3: the key of the end user. §17 is the safe copy of the keys and the list of what a node has (2026-12-31).
The sections before §13 are the study as it was written, before the code. It
answers the question *"what does Yuneta lack so that the data in a treedb or
a timeranger2 store is kept encrypted, post-quantum, with a key of the end
user that only its owner can open, or with a key of a higher level (system,
group)?"*. Every figure of cost is an estimate, not a measure: §10 says what
must be measured before a line is written. Line numbers are those of
`timeranger2.c` at `43033e5b7` (after 7.34.57).

## 1. What exists today

A record is written to disk as it is: the text of a json value and one NUL
(`append_content()`, l. 4833). What protects it is around the store, not in it:

| Protection | What it covers | What it does not cover |
|---|---|---|
| File modes (`rpermission`, no file for others after 7.34.57) | another local user of the node | `root`, a copy of the disk, a backup, an archive batch on another machine |
| The sealed node (`NODE_SEALING.md`, proposal) | a person with no console | the disk itself |
| The `hidden` column flag of a treedb (7.34.x) | a peer with `read` and without `update` | the file |
| `tranger2_delete_instance(..., zero_payload)` | one record that must go | every other record |
| A full-disk or a directory encryption of the OS (LUKS, fscrypt) | a stolen or a returned disk, with no code of ours | everything else: see §12 |

**The store already has the place for this, and it was never wired.** The
`system_flag` of a topic has two bits that the original design declared and
that both the writer and the reader carry as a `// TODO`:

```c
/*  timeranger2.h  */
sf_zip_record           = 0x0010,
sf_cipher_record        = 0x0020,
```

```c
/*  timeranger2.c l. 4994, in append_content(): the writer  */
/*
 *  Saving: first compress, second encrypt (sure this order?)
 */
// TODO       if(system_flag & sf_zip_record) { ... topic->compress_callback ... }
//        if(system_flag & sf_cipher_record) { ... topic->encrypt_callback ... }

/*  l. 21395, in the read of a record: the reader  */
/*
 *  Restoring: first decrypt, second decompress
 */
// TODO   if(system_flag & sf_cipher_record) { ... topic->decrypt_callback ... }
```

Three facts about those stubs decide most of this design:

- **The two bits are in the inherited band** (`0x0FFF`, see
  `NOT_INHERITED_MASK`): each md2 row carries them. So the flag is **per
  record**, not per topic. A topic can hold plain records and encrypted records
  at once, and a store is migrated by writing new records encrypted, with no
  rewrite of the old ones.
- **The order asked in the comment is right**: compress first, encrypt second.
  A ciphertext does not compress. The compression that was implemented later
  works on whole old files and not on one record, in that same order
  ([`DESIGN-compression.md`](DESIGN-compression.md) §7).
- **The check of a whole content must learn the new shape.** Its header says so
  (l. 16185): *"sf_zip_record and sf_cipher_record are not implemented: an
  append writes no other content. If they are implemented, this check must know
  their content too."* The cache build uses that check to cut a content that a
  crash left without its row.

So the rule *"restore, don't redesign"* applies: the question is which wiring
is missing, and the answer is the rest of this page.

## 2. Who the adversary is

A design of encryption that does not name its adversary protects nothing in
particular. Four cases, from the cheapest to the hardest:

| # | Adversary | Example | Level that answers it |
|---|---|---|---|
| A | Somebody with the disk and not the running node | a disk returned to the provider, a backup, an archive batch sent to another machine, a snapshot of a VM | L1, the key of the system |
| B | An operator of the platform who must not read the data of one customer | a node shared by several realms or tenants; a group of devices of one owner | L2, the key of a group |
| C | The platform itself, its administrators and its `root` | the end user wants that nobody but them reads a field | L3, the key of the end user |
| D | Somebody who records the ciphertext today and has a quantum computer in 15 years | "harvest now, decrypt later" | the post-quantum part of every level (§3) |

What no level covers, and the page must say it: a yuno that runs has the keys
of L1 and L2 in its memory, and the plain records in its treedb. Encryption at
rest does not protect from a yuno that is compromised, from its traces
(`ev_kw`, `messages`), nor from what the store leaves in clear on purpose (§4).

## 3. What "post-quantum" asks for here

It asks for less than the word suggests, and the page should not oversell it.

- **The cipher of the records is symmetric, and a symmetric cipher with a key
  of 256 bits is already post-quantum.** Grover's algorithm halves the
  strength: AES-256-GCM or ChaCha20-Poly1305 keep 128 bits against a quantum
  computer. Nothing changes in the record cipher.
- **A key derived from a passphrase is symmetric too** (Argon2id in L3;
  `C_AUTHZ` uses PBKDF2 for the passwords): post-quantum as it is.
- **The post-quantum question is only where a key is wrapped for a PUBLIC
  key**: a data key given to a group of people, a record that a user shares
  with another, a node that receives its key from the control center. RSA and
  elliptic curves fall to Shor's algorithm. There the wrap uses **ML-KEM**
  (FIPS 203, the standard that came from Kyber), and the prudent form is the
  **hybrid**: X25519 and ML-KEM-768 together, so that the wrap holds while
  either of the two holds (the construction of X-Wing and of the hybrid groups
  of TLS 1.3).
- **A signature is not needed for confidentiality.** The AEAD tag gives the
  integrity of each record. ML-DSA (FIPS 204) would enter only to sign who
  wrote a record, which is another feature.

What the SDK links today:

| Primitive | OpenSSL 3.6.5 (the default backend) | mbedTLS 4.3.0 (off by default, the small build) |
|---|---|---|
| AES-256-GCM, ChaCha20-Poly1305, HKDF | yes | yes (PSA) |
| X25519 | yes | yes |
| ML-KEM-512/768/1024 | yes, since 3.5 | **to be verified**: not in the PSA API that I know of |
| Argon2id | yes, since 3.2 | no (PBKDF2 only) |

So L1 works on both backends. The public-key wrap of L2 and L3 needs OpenSSL,
or a small vendored ML-KEM (the reference `mlkem-native`) for the mbedTLS
build. That is decision 6 of §11.

## 4. What the store can encrypt, and what it cannot

This is the hard part, and it comes from what timeranger2 is: a key-value
store over flat files where **the index is the file system**.

| Piece | On disk | Can it be encrypted? |
|---|---|---|
| The content of a record | `keys/<key>/<file>.json`, `__size__` bytes at `__offset__` | **Yes.** It is the whole of this design |
| The md2 row | 32 bytes: `__t__`, `__tm__`, `__offset__`, `__size__`, flags | **No.** It is the index: a range of time, a page, the `g_rowid` are computed from it without reading a record. It leaks when a record was written and how long it is |
| The key | the NAME of the directory `keys/<key>/` | **Not without losing the store.** A keyed hash in its place breaks `list-keys`, the `rkey` filters, a human who reads the directory, and in a treedb every `id` and every fkey reference |
| `topic_desc.json`, `topic_cols.json`, `topic_var.json` | json | No: the names of the columns are the schema |
| The files of a treedb (`.blobs`, the bytes of its `file` columns) | `.blobs/ab/cd/<sha256>.<ext>` | **Yes**, since 7.46.0 (§13): `<sha256>.<ext>.enc`. The sha256, the type and the size stay in clear |
| The schema files of a treedb and `saved_schemas/` | files beside the topics | No: they are the schema |
| The `disks/<rt_id>/` hard links | links to the same files | Nothing to do: a follower reads the same bytes, so it needs the same key (§7) |

For a **treedb** there is one more constraint. A treedb loads every node into
memory at its open and rebuilds the hooks from the fkeys of the children
(`YUNO_TREEDB.md` §4.10). So:

- With a key that **the yuno holds** (L1, L2) the whole record can be
  encrypted: the yuno decrypts each one as it loads it, and nothing above
  `tranger2_append_record()` changes.
- With a key that **the yuno does not hold** (L3) the record cannot be
  encrypted whole: the engine needs `id`, the `pkey2s` and every `fkey` in
  clear to build the graph. Only **some columns** can be opaque, and the server
  can then do nothing with them: no filter, no sort, no alarm, no `inherit`,
  no validation of their type.

That is why the three levels are not one mechanism with three keys. L1 and L2
are the wiring of `sf_cipher_record` in timeranger2. L3 is a column flag of
treedb and code in the client.

## 5. The three levels

```
L1  system    one key per store (or per node)      the yuno holds it       whole records
L2  group     one key per group (realm, tenant,    the yuno holds it       whole records of the
              device group, treedb group)          while the group is       keys of that group
                                                   unlocked
L3  end user  one key per user, made in the        the yuno NEVER has it   chosen columns
              client                                                        of chosen topics
```

All three are **envelope encryption**: a record is encrypted with a data key
(DEK), and the DEK is what the level protects. Changing who can read is
wrapping a DEK again, never encrypting the data again.

### 5.1 L1, the key of the system

- One **store key** of 256 bits per tranger. The data key of each file is
  derived from it, never stored:
  `DEK = HKDF-SHA256(store_key, "tr2|" topic "|" key "|" file_id)`. No new file
  beside the `.md2`, no new inode, and the hard links of the followers are not
  touched. The files are cut by day (`filename_mask`), so a DEK protects one
  day of one key.
- **Where the store key lives is the real decision** (decision 2 of §11), and
  it is a trade between protection and autonomy:

  | Where | Protects from | Cost |
  |---|---|---|
  | A file `0600` of `yuneta` on the same disk | a backup or an archive batch that leaves the node; not a stolen disk | none: the node starts alone |
  | Sealed to the TPM of the machine | a disk taken out of its machine | needs a TPM; a new motherboard needs the recovery key |
  | Given by the control center at each start, kept only in memory | a stolen disk, a returned VM | **a node cannot start its yunos without its control center**: against the rule that a node survives alone |
  | A passphrase typed by an operator at each start | the same | a node does not come back from a reboot by itself |

  The agent is the natural keeper: it already starts every yuno and gives it
  its configuration. A yuno would get its store key from the agent at start,
  by a file descriptor or by the first command, never in its command line nor
  in a batch (the rule of the repo: no credential in a config).
- **Rotation without rewriting**: the frame of a record names the version of
  the store key (§6). A new version encrypts the new files; the old versions
  stay in the keyring to read the old files, until retention takes them.

### 5.2 L2, the key of a group

- The unit of a group in timeranger2 is **the key** (`keys/<key>/`): a device,
  a user, a tenant. A group key is the store key of a set of keys:
  `DEK = HKDF(group_key, ...)` for the keys of that group, and the map
  *key → group* is data of the application (in a treedb it is already there:
  `device_groups`, the realm, the owner of a node).
- The group key is wrapped, once for each member that can open it, for the
  **public key of that member**: this is where the hybrid X25519 + ML-KEM-768
  of §3 is used. Adding a member wraps the group key once more. Removing one
  makes a new group key for the new files.
- **Crypto-shredding** comes free and is worth the level by itself: deleting
  the group key (or the key of one device or one user) makes its whole history
  unreadable at once, in the store, in every backup and in every archive batch
  already sent. That is true when every copy of the key is deleted, not only
  the one of the live node (§15). Today the only erase is `tranger2_delete_key()` on the live
  store, which no backup hears.
- The yuno holds the group keys it has unlocked, in memory. A group that
  nobody unlocked is ciphertext for the yuno too: it can store its records
  (with the public key of the group) and cannot read them back. That is a
  useful shape for a gate: **write-only ingestion**.

### 5.3 L3, the key of the end user

- A new column flag of treedb, `e2e` (the name is decision 4): the value of the
  column is a string made by the client, `"e2e:1:<key id>:<nonce>:<ciphertext>"`,
  and the treedb stores it as it stores any string. Example of the declaration:

  ```c
  'notes': {
      'header': 'Private notes',
      'fillspace': 30,
      'type': 'string',
      'flag': ['persistent', 'writable', 'e2e']
  }
  ```

- The key is made **in the client** (gobj-js in the browser), from a passphrase
  (Argon2id) or kept in the device, and never leaves it in clear. The server
  keeps, per user, the public key and the private key wrapped by the
  passphrase, so that a second device of the same user can open the data.
- A user **shares** a value by wrapping its data key for the public key of the
  other user (hybrid, as in L2). The server only carries the wraps.
- What the flag forbids, checked by `parse_schema()`: `e2e` together with
  `hook`, `fkey`, `inherit`, `enum`, `required` with a default, on `id` or on a
  `pkey2s` column. The engine never looks inside the value.
- **A lost passphrase is lost data.** There is no recovery by the platform,
  which is the point of the level. An organisation that wants one keeps a
  recovery key of L2 over the same columns, and then it is not L3 any more.
  This must be said to whoever asks for the feature (decision 5).
- The browser side is the least certain part. WebCrypto has AES-GCM, HKDF and
  X25519; ML-KEM and Argon2id need a library in JavaScript or WASM, vendored
  and pinned like the other dependencies of gobj-ui. To be verified when the
  work starts.

## 6. The frame of an encrypted record

Today a content is `<json text> NUL`. With `sf_cipher_record` in its md2 row
it is a binary frame, and `__size__` is its exact length:

```
offset  size  field
0       1     frame version (1)
1       1     suite: 1 = AES-256-GCM, 2 = ChaCha20-Poly1305
2       2     key version (which store or group key, see the keyring)
4       12    nonce
16      n     ciphertext of the content (compressed first, if sf_zip_record)
16+n    16    tag
```

- **Associated data** (authenticated, not stored in the frame): the topic
  name, the key, the file id, and `__offset__`, `__t__` and `__tm__` of the
  md2 row (8 bytes each, big-endian; of each time, the 44 bits that a row
  keeps). A record copied to another key, another file or another place of its
  file does not verify, nor does one whose row says another time. Example: who
  adds one hour to the `__t__` of a row on the disk gets a record that is
  refused, *"its tag does not verify: another key, a record moved, or its
  bytes or its time changed"*.
- **What of the md2 row is not authenticated.** The flags, because they change
  in place after the append (`tranger2_write_user_flag()`,
  `tranger2_delete_instance()`): who writes the files can mark a message of a
  queue as delivered. And the row is only checked when its record is read: a
  list of metadata only (`only_md`), and a filter by time that leaves a record
  out, believe the row. Nor is a row that was taken away seen.
- **The nonce is random**, 96 bits. A counter made from `__offset__` looks
  free and is wrong: `cut_back_content()` gives an offset back after a failed
  append, and the next record would reuse the nonce with another content,
  which breaks GCM. With one DEK per file and per day, the 2^32 records that
  bound a random nonce are far away.
- 32 bytes more per record: 16 of header and nonce, 16 of tag. A record of
  200 bytes grows 16 %.
- `tranger2_delete_instance(zero_payload)` works as it is: the row is flagged
  deleted and its bytes are zeros.
- The check of a whole content (§1) becomes: the frame is inside the file, its
  version and suite are known, and **its tag verifies**. That is a stronger
  check than the json parse of today, and it needs the key: a master always
  has it.

## 7. Who must have the key

Every reader of the files, which today read them with nothing:

| Reader | How it reads today | With L1 |
|---|---|---|
| The master yuno | its own files | gets the key at start |
| A replica yuno, `rt_disk` follower | the same files, by hard link | needs the same key: the agent gives it to the yunos of the realm that declare the store |
| `C_TRANGER` commands, `gui_treedb` | through the yuno | nothing: the yuno answers plain records, over TLS |
| `tr2list`, `tr2search`, `tr2keys`, `treedb_list`, `list_queue_msgs2` | open the store read-only from a shell | a `--key-file`, or the key asked to the agent; without it they print the md2 and say that the content is encrypted |
| `tr2check` | checks contents | a `--key-file` (and `--groups-dir`); without them the topic could not be checked: exit 2, not a FAIL |
| `tr2migrate` | rewrites a store | the tool that encrypts an old store, and that changes a key for good |
| `archive_sender`, a backup | copies files | nothing, and that is the gain: what leaves the node is ciphertext |
| `export-db`, `print-tranger` | write plain json | must say so, or keep the frames: a plain export of an encrypted store is the leak (decision 7) |

## 8. What changes in the code

Kept small on purpose. The API of `tranger2_append_record()` and of the reads
does not change.

- `timeranger2.c`: the two stubs (writer l. 4994, reader l. 21395), the check
  of a whole content (l. 16185), `tranger2_append_record_text()` (the same
  write half), and the keyring of a tranger (`tranger2_set_keys()`, a new call:
  the store never reads a key file by itself).
- A new file of gobj-c or ytls with the five primitives behind the two
  backends, as `c_authz.c` already does for PBKDF2: AEAD seal and open, HKDF,
  random, and the hybrid wrap.
- `tr_treedb.c`: nothing for L1 and L2. For L3, the flag `e2e` in the
  vocabulary of `treedb_system_schema.c` and its checks in `parse_schema()`.
- `tr_queue.c`, `tr_msg2db.c`: nothing; they go through the same append.
- `c_tranger.c`: `system_flag` already lists `sf_cipher_record` as *future*
  (l. 531); `create-topic` takes it, and a command shows the key versions in
  use.
- The agent: keeps the keys of the node and gives them to the yunos (§5.1).
  New commands, existing ones unchanged.
- The utilities of §7.
- gobj-js and gobj-ui, only for L3.

## 9. Cost, estimated

Not measured. To be measured with `perf_timeranger2` before and after, as
every change of this store is.

- AES-256-GCM with AES-NI runs at 1 to 4 GB/s. A record of 200 bytes is well
  under 0.5 µs with a context kept per open file; an append takes 2.3 µs today
  (433 860 per second in 7.34.57). **Guess: 10 to 20 % fewer appends per
  second, and the same on a read.**
- HKDF once per file opened, kept with its descriptor.
- The ML-KEM operations (tens of µs) happen when a key is unlocked, never per
  record.
- A treedb pays once, at its load: every node decrypted. 100 000 nodes, some
  tens of ms more.
- On disk, 32 bytes per record.
- The mbedTLS build is slower, and an ESP32 has its AES in hardware; neither
  is studied here.

## 10. Phases

| Phase | What | Depends on |
|---|---|---|
| 0 | Say in the docs what protects a store today, and that the encryption of the OS (LUKS, or fscrypt on `/yuneta/store`) answers adversary A with no code | nothing |
| 1 | L1: the frame, the two stubs, the whole-content check, the keyring call, the primitives, a key in a file, `tr2migrate`, the utilities. Tests: the differential ones of the store with the flag on, a crash in the middle of an append, a wrong key, a record moved | decisions 1, 2, 3 |
| 2 | The agent as keeper, key versions and rotation, the replica yunos | phase 1 |
| 3 | L2: group keys, the hybrid wrap, crypto-shredding | decision 6 |
| 4 | L3: the `e2e` flag and the client | decisions 4, 5 |

Phase 1 is the one with a clear size: some hundreds of lines in the store and
its tests. Phases 3 and 4 are products, not patches: they need a model of who
belongs to a group and of what a user does when a passphrase is lost.

## 11. Decisions for the user

1. **Is adversary A enough for now?** If the need is "a stolen disk or a
   backup", phase 0 (the OS) or phase 1 answers it, and the rest can wait for a
   customer that asks for it.
2. **Where the key of the system lives**: on the node (it starts alone), in a
   TPM, or given by the control center (a stolen disk is useless, and a node
   does not start without its control center). The rule that a node survives
   alone points to the first two.
3. **Per-record flag, as the bits allow, or a whole topic at once.** Per
   record lets a store migrate by itself; a whole topic is simpler to reason
   about ("this topic is encrypted").
4. **The name and the exact rules of the L3 column flag.**
5. **L3 with no recovery at all, or with a recovery key of the organisation.**
6. **ML-KEM from OpenSSL only** (L2 and L3 need the OpenSSL backend), or a
   vendored ML-KEM so that the mbedTLS build has them too.
7. **What `export-db` and the traces do with an encrypted store.**

## 12. Alternatives looked at

- **Only the encryption of the OS** (LUKS on the volume, fscrypt on a
  directory). It covers adversary A completely, it is post-quantum as it is
  (symmetric, with a passphrase or a TPM), it costs no code and it loses no
  performance that the store can see. It does not cover a backup or an archive
  that leaves the node in clear, a tenant, a user, nor crypto-shredding. It is
  the right phase 0, and for many nodes it may be all that is needed.
- **Encrypting the whole data file as a stream.** It breaks the random read of
  a record by `__offset__` and the append, and a follower could not read a
  record without the ones before it. Refused.
- **A DEK per file, stored wrapped beside the md2.** One more file per data
  file (a store of 20 000 md2 files gets 20 000 more) and one more thing for
  the followers and the retention to carry. Deriving the DEK with HKDF gives
  the same separation with no file.
- **Encrypting the key names.** See §4: it costs the store its index.

## 13. What is implemented (phase 1, L1)

The key of the system, with the key in a file of the node. The code is
`src/tr2_cipher.c` (the keyring, the frame, the primitives on OpenSSL and on
mbedTLS) and the wiring in `src/timeranger2.c`. The test is
`tests/c/timeranger2/test_cipher_records.c`, and the measure is the phase
`cipher` of `perf_timeranger2`.

### How to use it

The file of keys, mode `0600`, of the user that runs the yuno. It is never
inside the directory of the store, because each copy of the store carries what
is in it: a master refuses such a path, for its keys and for the ones of its groups:

```json
{
    "keys": {
        "1": "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
    }
}
```

Make a key with `openssl rand -hex 32`. Then give the path to the tranger of
the yuno, in its configuration:

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "database": "mydb",
    "master": true,
    "keys_file": "/yuneta/agent/keys/mydb.keys"
}
```

From C, with no file:

```c
tranger2_set_keys(tranger, json_pack("{s:{s:s}}", "keys", "1", hex_key));
```

A utility reads an encrypted store with `--key-file`:

```bash
tr2list /yuneta/store/myapp/mydb/mytopic --key-file=/yuneta/agent/keys/mydb.keys
```

`tr2list`, `tr2search`, `tr2keys`, `treedb_list`, `msg2db_list` and
`list_queue_msgs2` take it. A store with groups (§15) needs the directory of
their keys too, with `--groups-dir`. Without it the records of the groups
are not read, and the utility says so for each one:

```bash
tr2list /yuneta/store/myapp/mydb/tracks \
    --key-file=/yuneta/agent/keys/mydb.keys \
    --groups-dir=/yuneta/agent/keys/mydb.groups
```

The command `cipher-info` of `C_TRANGER` says whether the store has keys,
whether it encrypts, and its key versions:

```bash
ycommand -c 'command-yuno id=<id> service=<tranger service> command=cipher-info'
```

To rotate the key, add a version and name it as the current one. The old
files stay readable while their version is in the file:

```json
{
    "current": 2,
    "keys": {
        "1": "<the old key>",
        "2": "<the new key>"
    }
}
```

To go back to a plain store, give the keys with `"encrypt": false`. The old
records are read, the new ones are plain, and the marker (below) is removed.
In a store with groups (§15) the directory of the groups stays: their old
records are read with it, and the new records of their keys are plain too.
A topic created with `sf_cipher_record` encrypts by itself, so its new
records are still encrypted.

A version is written as its decimal digits. `"02"`, `"+2"` or `" 2"` would be
other names of the version 2, so a keyring with one of them is refused, and
so is a file with a version written twice:

```json
{
    "keys": {
        "1": "<a key>",
        "01": "<another key>"
    }
}
```

### Decisions taken

| Decision of §11 | Taken |
|---|---|
| 1. The adversary | A: the disk, a backup, an archive batch. Only L1 |
| 2. Where the key lives | In a file of the node (`keys_file`), so that the node starts alone. The call `tranger2_set_keys()` takes the keys from any other keeper later (the agent, phase 2) |
| 3. Per record or per topic | Per record, as the bits allow. But the switch is the STORE: a store with keys writes every new record of every topic encrypted. A treedb fixes the `system_flag` of its topics, so a per-topic switch could not encrypt a treedb. A topic created with `sf_cipher_record` encrypts by itself too |
| 7. `export-db`, the traces | Not changed: they write plain json, as a read by a peer does. The encryption is of the files |

### What differs from the study

- **A store that encrypts cannot write plain records by accident.** The master
  leaves a marker in the store, the file `__timeranger2__.encrypted`. A
  master that opens a store with the marker and has no keys refuses every
  append. The marker is written before the first keys are taken: if it cannot
  be written, the store has no keys and refuses its appends. `C_TRANGER` does
  the same when its `keys_file` does not load, and
  that is a critical error (`on_critical_error`). So a lost key file or a
  config without `keys_file` stops the writes. It never downgrades the store.
- **A store knows its keys.** The marker holds the fingerprint of each key
  version that the store was opened with. The fingerprint says nothing of the
  key:

  ```json
  {
      "fingerprints": {
          "1": "0f6c2b1d9a7e4c35b8d2f1a06e7c9b44"
      }
  }
  ```

  Keys with another key under one of those versions are refused, in a master
  and in a replica: *"These are not the keys of this store: a version of them
  is another key than the one it was written with. Refused"*. The tranger
  keeps the keys that it had. If it had none, it refuses its appends. Without
  this check, the file of another store, or a lost file that was made again,
  wrote records that nobody can read with the good keys. The load of a key
  stops at the first of those records, so the good records after it did not
  load either. A rotation adds a version, and the master adds its fingerprint.
- **How to go on when the keys are lost for good.** The old records are lost.
  Move the store away and start a new one. If you must keep the same
  directory, stop its yunos and delete the marker by hand. Then the next
  master takes the keys it is given. The old records stay on the disk and do
  not load:

  ```bash
  rm /yuneta/store/myapp/mydb/__timeranger2__.encrypted
  ```

  If the store has the file `__timeranger2__.known_keys` (below), delete it
  too.

- **A store whose keys say `"encrypt": false` still knows its keys.** It has no
  marker, and it has encrypted records: the ones of before, and the ones of a
  topic created with `sf_cipher_record`. Its fingerprints are in the file
  `__timeranger2__.known_keys`, with the format of the marker. The file is
  written before the marker is removed. If it cannot be written, the marker
  stays and the store goes on encrypting. This file does not make a store
  refuse its appends. It is only for the check of the keys, which looks at the
  two files. It stays when the store encrypts again.
- **Keys that lack a version are taken, and said.** An old copy of the file
  opens the store, and the records of the version that it lacks are not read.
  The log has the WARNING *"The keys of this store lack versions it was
  written with..."*, `cipher-info` has them in `versions_lacking`, and the
  answer of `reload-keys` says it too.
- **The store knows the keys of its groups too.** It keeps the fingerprint of
  each version that a group used in a small file for each group,
  `<store>/.timeranger2.groups/<id of the group>.json`. The file has no key,
  and the id in the place of the name, which can be the one of a person. With
  another directory (a wrong path, a disk that is not mounted, an old copy), a
  group that the store used is locked. `groups_autocreate` does not make its
  keys again. Other keys under a version that the group used are refused.
- **A record that cannot be decrypted stops the load of its key**, as a record
  that is not json does today: one CRITICAL, and the list goes on with the
  next key.
- **The content of an encrypted record has no NUL at its end.** A frame is
  `content_len + 32` bytes; a plain content is `content_len + 1`.
- **The topic of a frame is the `topic_name` of its `topic_desc.json`**, not
  the name of its directory nor the name it was opened with. The append, the
  read and the check of the torn tail take it from there. So a topic whose
  directory was renamed (`tranger2_backup_topic()` does it, and its
  `topic_desc.json` keeps the name) is still read, and what is appended to
  it is read too.
- **A zeroed payload** is read as the empty record only when its row is a
  deleted instance.
- **The check of a whole content** (the torn tail of a md2 file) verifies the
  tag of the frame. Without the key it cannot tell, so the md2 file is not
  cut and is flagged: open the store with its keys to repair it.
- **The data key of a file is kept** in a cache, so a record does not derive
  it. The cache has one cell for each file in use,
  in sets of 4. It starts with one set and doubles as the files in use ask
  for, up to 32 768 cells. In a full set the cell used the longest ago gives
  its place. A file that is not in the cache costs a derivation, about a
  microsecond. The first cache had 64 cells and one cell for
  each hash: a store that wrote to more than some tens of keys in turn made
  its cipher again at almost every record (see *Cost, measured*). The nonces
  come from a pool of random bytes, 128 at a time.
- **The process has one cipher context for each suite and direction**, and a
  record sets its key and its nonce in it. Up to that change each cell of the
  cache had two contexts of its own, with the key already set. They held a
  copy of each data key in the heap, where a core dump finds it (§14, *The
  core dumps*).
- **A cell does not outlive its file by long.** A cell holds a data key and
  the names of its file, about 200 bytes, and the file of yesterday is not
  written again. A cell that was not used in a whole minute is released the
  next time a file is not in the cache (the clock is read only then). A cell
  that was not used in the last `4 * cells + 32` uses of the keyring gives
  its place before the cache grows: this measure works when the clock does
  not move, as in a load of many days in a second. Measured, one key that
  writes a new file each day, 400 days, when a cell still had its two
  contexts (1.4 KB): without the two measures its keyring held 579 KB at the
  end; with them, 2.4 KB (24 records a day or more). A load of 400 days in one
  second with 2 records a day keeps its 400 cells until a minute passes:
  neither measure tells it from 400 files written in turn.
- **Only a binary that gives keys to a store links the TLS libraries**
  (`${OPENSSL_LIBS} ${MBEDTLS_LIBS}`). `timeranger2.c` reaches the cipher
  through a table of functions that `tranger2_set_keys()` hands to it, so it
  has no reference to `tr2_cipher.c`. A binary that calls
  `tranger2_set_keys()` or `tranger2_set_keys_from_file()`, or that has
  `C_TRANGER`, links them: the yunos already did, and the six utilities with
  `--key-file` now do. Every other binary links as before.

### The classes that make their own store (2026-12-31)

Up to 7.45.0, six classes made a `C_TRANGER` of their own and gave it no keys: `C_AUTHZ`, `C_TASK_MANAGER`, the MQTT broker,
`emailsender`, `webstats` and `program_runner`. Now each one has `keys_file`, empty by default, and gives it to
its tranger. The broker gives the same file to its `C_TREEDB` and to the tranger of its queues. They have no groups: nobody
asked for them there.

What a class does when its store is encrypted and its keys are not all there is a decision of each class:

- **`C_AUTHZ`, `C_TASK_MANAGER` and the broker do not work with a store that their keys do not read whole**, also when the file of keys has some
  versions and lacks others. A treedb reads each key from its last record back, and stops at the first one that it cannot read. So a node
  whose last record needs the version that is lacking is not in memory, and its id cannot be created again. A role, a client or a group that is not there denies
  nothing. A task that is not read is a task that does not exist. `C_AUTHZ` goes to the local access only mode, `C_TASK_MANAGER` takes no task, and
  the broker does not play.
- **The question has one answer, `reads_all` of `tranger2_keys_info()`.** It is false with a version that is lacking. With no keys, it is false when
  the store has the marker, and also when it has the file `__timeranger2__.known_keys`. The three classes first asked for the marker and the versions
  themselves. A store that writes plain again has no marker, so with an empty `keys_file` they opened it without its old records. To go on
  without the old records, delete that file by hand. The keys of the groups are not looked at: these classes have none.
- **A client of the broker whose group is not there is not free.** The ACL allows everything to a client whose groups have no patterns. A group that was
  lost counted as one with no patterns, so its clients had every topic. Now only a pattern of another group allows a topic to them.
- **`emailsender` with no keys keeps its queues closed** and says that it is `degraded`. With a version that is lacking it goes on: an
  email that it cannot read stays in the queue, and the next ones go.
- **`webstats` and `program_runner`** do what their `C_TRANGER` does: with no keys the yuno exits with
  code 0, and with a version that is lacking they go on with a WARNING. The broker with no keys exits too, in its `C_TREEDB`.

Tests: `tests/c/c_stores_keys_file` and `tests/c/c_mqtt` (`acl`).

### Cost, measured

`perf_timeranger2 cipher`, 200 000 records of about 60 bytes in one key,
AES-256-GCM on OpenSSL 3.6.5, on the machine of the study of 7.36.0
(`performance/reports/7.36.0.json`):

| Case | Plain | Encrypted | |
|---|---|---|---|
| An append | 2.08 µs | 2.65 µs | +27 % |
| An append over 500 keys in turn | 3.11 µs | 3.79 µs | +22 % |
| The load of a record | 1.26 µs | 1.73 µs | +38 % |
| On disk, per record | | 31 bytes more | |

A store with no keys pays nothing: the test is one bit of the `system_flag`
that the append already has.

The figures above are of ONE key. A store of devices writes to many keys in
turn, and each key has its file and its data key. `perf_timeranger2 cipher`
measures that too (`cipher_appends_keys_*`: 200 000 appends over 500 keys in
turn). The review measured the same appends with the first cache (64 cells)
and with this one, as instructions for each append (`valgrind
--tool=callgrind`, the difference of two runs of 2 000 and 12 000 records):
a count that does not change with the load of the machine. The count is from
before the cipher contexts were taken out of the cache (*The core dumps*, below),
which adds about 0.15 microseconds to each record.

| Keys written in turn | Plain | Encrypted, cache of 64 | Encrypted, this cache |
|---|---|---|---|
| 1 | 16 966 | 20 149 (+18 %) | 20 186 (+18 %) |
| 64 | 17 022 | 30 950 (+81 %) | 20 182 (+18 %) |
| 256 | 16 999 | 40 551 (+138 %) | 20 220 (+18 %) |
| 1 000 | 17 055 | 40 538 (+137 %) | 20 209 (+18 %) |

So the cost of an append does not depend on the number of keys. With the
first cache, from some tens of keys on, each append derived its data key and
made its cipher again: twice the work of the append itself. In time, on a
quiet virtual machine, the same appends cost 16 to 20 % more with this cache
from 1 key to 2 000, and 48 to 72 % more with the first one from 64 keys on.
`cipher_appends_keys_encrypted` is the case to watch in a later change of
the cache.

### The files of a treedb (2026-12-31)

Up to 7.45.0 an encrypted treedb had its records encrypted and the bytes of
its `file` columns (`.blobs`) in clear, which was a surprise for who reads "the
treedb is encrypted". Now the keys of the store encrypt them too, with no
setting of their own.

- **A file is one frame** (§6), sealed as a record of its asset: the topic is
  `__assets__` and the key is the id of the asset. So a rotation, a group of
  the topic `__assets__` and the delete of the keys of that group work as in
  the records. The place in the associated data is the text `.blobs`, offset 0
  and time 0: no record has it. A file in the place of another one does not
  open.
- **The decision is the one of the records of `__assets__`**: the file is
  encrypted when a new record of that topic is. When it must be and it cannot
  be, the file is refused and nothing is written, not even in clear.
- **It has another name, `<id>.<ext>.enc`.** The store tells the two kinds by
  the name, with no look inside, and a web server in front of the directory
  answers "not found" and not bytes that say nothing.
- **The files of before stay in clear**, as the records do. When the same bytes
  arrive again, a good file is not written again. A damaged one is, and it comes
  back as a new file: encrypted. If the file that is there cannot be read, nobody
  knows if it is good, and the upload is refused. An encrypted file is good when it
  opens, not when it has its size: with its key deleted, the bytes that arrive
  again are written again.
- **A web server cannot decrypt**, so `C_ASSETS` answers inline for an
  encrypted file. The alternative was a key for the web server, and then the
  web server is one more place with the keys.
- **`program_runner` gives the archive to `tar` from memory** (`memfd_create()`),
  because a clear copy on the disk stays there after a crash. The unpacked tool
  is in clear on the disk, as before: a program is run from there.
- **No new mark of the least SDK (below).** An SDK of 7.36.0 to 7.45.0 opens the store,
  answers that the asset has no bytes on disk, and damages nothing: its gc
  takes the id from the start of the name, so it keeps the file of an asset
  that has a row.
- What stays in clear is the name: the sha256 of the bytes and the type. Who
  has a copy of a document can tell that it is in the store.
- The cost is one pass of the cipher over the file, and the memory of the file
  two times during a read or a write.

### An SDK of before the encryption writes plain records

**Do not run the master of an encrypted store with an SDK of 7.35.0 or
before.** It does not know the marker nor the keys. It writes each new record
in clear, and it says nothing about it. It cannot read the encrypted records
either. So the rollback of the binary of a yuno that has a `keys_file` is a
downgrade of its store. Go forward to a corrected release instead.

If it happened, the new SDK reads both kinds of record. The plain ones stay plain
until retention takes them.

### A store says which SDK can open it

Since 7.38.0 the master writes two versions in the store, in the file
`__timeranger2__.min_sdk`:

```json
{"min_read_version": "7.36.0", "min_write_version": "7.36.0"}
```

`min_read_version` is the oldest SDK that can read the store.
`min_write_version` is the oldest SDK that can write it. A store with no such
file is of any SDK. The master writes the file when it gets keys, also keys
that only read (`"encrypt": false`), and before the first
compressed file takes its place. A store that 7.36 or 7.37 encrypted gets the
file at its next start with keys. A store that they compressed gets it when the
master reads a compressed file. `C_TRANGER` tells its yuno each time that the
versions go up (`tranger2_set_min_sdk_callback()`), and the yuno tells the agent.

`tranger2_startup()` compares them with its own SDK, and it refuses a store
that needs a later one, with a CRITICAL at `on_critical_error`: *"This SDK is
too old for this store: not opened"*. A master needs the two versions. A replica needs
only `min_read_version`.

- **An SDK older than 7.38.0 does not look at the file.** It opens the store
  and does the damage above. So the agent looks before:
  [`activate-snap` refuses](https://doc.yuneta.io/yuneta-agent#yuneta-agent-min-sdk)
  a snap with such a binary.
- The versions only go up. `expand-key-files` does not lower them. If you
  expanded the whole store and it never had keys, stop its yunos and delete the
  file by hand.
- A file that cannot be read is an ERROR, and the store opens. The next use of
  the format writes it again.
- A replica looks at the file when it opens. It does not see a version that the
  master writes later.
- **A later format uses the same file.** The code that writes the format calls
  `store_needs_sdk()` first, with the version of the SDK that has it.

### What it does not do

- The md2 rows, the names of the keys and the topic files stay in clear (§4).
- The schema files of a treedb and `saved_schemas/` stay in clear.
- The log does not show a record that an encrypted store refuses to append,
  nor the node or the message that causes an error of a treedb or a msg2db:
  it says the topic and the id (`tranger2_trace_record()`). It can still show
  one VALUE: the one that a column refuses. And the trace levels that an
  operator sets show whole records. The log is not encrypted: treat it as
  the store.
- **It hides the records. It does not protect them from who can WRITE the
  disk.** The md2 row of a record is in clear and has no tag, and the row
  says whether its record is encrypted. So who writes the files of a store
  can take records away, change the flags of the rows, or put a plain record
  in the place of an encrypted one, and the store reads the result as its
  own. The tag of a frame tells a frame that was damaged, cut, moved to
  another place, or whose row says another time (§13): that one is not read.
  It does not tell that a record was
  replaced by a plain one, because a store holds plain and encrypted records
  together (an old store needs no migration). The adversary of §2 reads a
  disk, a backup or an archive batch. An adversary that writes the disk of a
  running node is not this one: against it, the files need a signature that
  the node cannot make, and that is not here.
- The key in a file on the same disk does not protect from a stolen disk. It
  protects a backup or an archive batch that leaves the node without the key
  file. Keep the key file out of the backup of the store.
- **A lost key is lost data.** The store has no other copy.
- Phase 2 is in §14, L2 in §15 and L3 in §16.
- `tr2migrate` does not encrypt the old records of a store. They stay plain
  until retention takes them.
- The two backends read the same stores: a store with the records of both is
  read whole by each one, with both suites. On an SDK built with mbedTLS 4.3.0
  alone, the tests of the encryption pass (the records, the groups, the core
  dumps, the `e2e` columns, the keys of the agent), and the ones of the wrap
  are skipped (§15). On mbedTLS a record imports its key again, so it is
  slower than the figures above.
- `mqtt_tui` keeps its queues in clear: it has no `keys_file`.
- The ESP32 port is not touched.

## 14. Phase 2: the agent keeps the keys

The agent of a node makes the files of keys, rotates them and lists them. The
operator does not write a key by hand: a typing error in a key is lost data.
The test is `tests/c/c_agent_store_keys` (the real agent in a sandbox).

### The commands of the agent

| Command | What it does |
|---|---|
| `create-store-key name=<name>` | Makes `/yuneta/agent/keys/<name>.keys`, mode `0600`, with one random key. A name that exists is refused |
| `rotate-store-key name=<name>` | Adds a key version to the file, the new current one. The old versions stay |
| `list-store-keys` | For each file: its name, its path, its versions, the current one, its fingerprint, and `groups`, how many groups of the store have keys (§15) |
| `delete-store-key name=<name> force=1` | Deletes the file, and leaves the mark `<name>.gone` beside it. Every record encrypted with its keys is lost for good. The keys of the groups of the store stay, and the answer says how many |

No answer, log or audit record has a key. The commands of the agent that
answer a file (`read-file`, `read-json`, `read-binary-file`) refuse what is
under `store_keys_dir`, also through a link, and in any other directory a file
with the name of keys: `*.keys`, `.keys.tmp.*` and `node.private`. A file is
written whole or not at
all: a file beside it (`.keys.tmp.<pid>`), synced, then put under its name. If
the process dies before the end, the next write in that directory deletes what
it left. If the pid is of another process by then, it is deleted when it is
older than one minute.

`rotate-store-key` and `delete-store-key` refuse a name that is a symbolic
link. They act on the name, so a delete of a link takes the link away and
leaves the keys.

Each answer that describes keys has their **fingerprint**: 32 hex digits
that are the same for two files with the same keys under the same versions,
and that say nothing of the keys. It changes at each rotation. Use it to
check that a copy in the safe place, or the keys of a replica node, are the
keys of the master:

```bash
ycommand -c 'list-store-keys'
# -> [{"name": "mydb", "path": "/yuneta/agent/keys/mydb.keys", "current": 2,
#      "versions": [1, 2], "encrypt": true, "suite": "aes-256-gcm",
#      "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35", "groups": 0}]
```

`cipher-info` of `C_TRANGER` says the fingerprint of the keys that a yuno has
in memory, so you can compare the two.

### A new encrypted store

```bash
ycommand -c 'create-store-key name=mydb'
# -> ... keys mydb created. Its path is the keys_file of the tranger, or the persistent_attrs_keys_file of a yuno ...
#    {"name": "mydb", "path": "/yuneta/agent/keys/mydb.keys", "current": 1, "versions": [1], ...}
```

Put the path in the configuration of the tranger of the yuno, and of each
replica yuno of the same store:

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "database": "mydb",
    "master": true,
    "keys_file": "/yuneta/agent/keys/mydb.keys"
}
```

Copy the file to a safe place that is not the backup of the store.

### The rotation of a key

```bash
# 1. A new key version in the file
ycommand -c 'rotate-store-key name=mydb'

# 2. The master reads the file again: it writes with the new key from then on
ycommand -c 'command-yuno id=<master> service=<tranger> command=reload-keys'

# 3. Check
ycommand -c 'command-yuno id=<master> service=<tranger> command=cipher-info'
# -> {"keys": true, "encrypt": true, "required": true, "current": 2, "versions": [1, 2],
#     "not_read": {"no_key": 0, "bad_tag": 0},
#     "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}
```

A replica takes the new key by itself (7.46.0+). At each notice of its master,
before it reads the new records, it looks at the file of keys and at the directory
of the keys of the groups (`replica_looks_at_keys()`), with one `stat()` of each.
A replica with no feed (it reads with lists and iterators) has no notices. It looks
when it reads a record whose key it does not have, and then reads the record again.
The key is in the file before the master writes with it, so the replica has it in
time. A file that does not load is said once, and the replica goes on with the keys
that it has. With an older SDK the order matters: `reload-keys` in each replica
first, and in the master last.

If the record is not read even so, the feed is not given it, now or later. What
the replica has in memory is then not what the master has.
`tranger2_set_lost_record_callback()` tells the owner of the tranger, whatever the
cause is: a key that is not there, a damaged record, or a read of the disk that
fails, in an encrypted store and in a plain one. `C_AUTHZ` drops its sessions and
loads the store again, because the lost record can be a permission that the master
took away. If the store does not open, the replica tries again later.

A record that is damaged in the two bytes of its version says a version that never
existed, and it counts as one that is lacking. A class that needs all its records
does not open its store then. The way out is in the page of `C_AUTHZ` (*How to open
a store that is closed*). To guess which version is a true one was not done: a guess
that is wrong opens the store without a record that denies.

A yuno that starts reads the file, so a restart does the same as `reload-keys`. Copy
the rotated file to the safe place again: it has a key that the old copy has not.

A rotation does not encrypt the old records again. They stay readable with
their version, which stays in the file.

### Decisions taken

- **The yuno reads its keys from a file, the agent does not hand them at
  start.** §5.1 proposed a file descriptor or a first command. Two facts are
  against it. A yuno that dies is started again by its watcher (`ydaemon`),
  with no agent in between, and it would come back with no key. And the agent
  and the yunos run as the same user, so a key in the memory of the agent is
  no safer from that user than a file of mode `0600`.
- **The keys are in `/yuneta/agent/keys`, not in `/yuneta/store`.** A backup
  of the stores then does not carry their keys. The directory is the
  attribute `store_keys_dir` of the agent, made with mode `0700`.
- **The roles of a closed leaf.** `list-store-keys` is in `agent-read`. The
  other three are in `agent-deploy`.
- **`delete-store-key` is the crypto-shredding of §5.2 for the records of a
  store that have no group.** It needs `force=1`. The records of a group have
  the keys of the group, which stay. To shred the whole store, delete the keys
  of each group too:

  ```bash
  ycommand -c 'delete-store-key name=mydb force=1'
  # -> ... THE KEYS OF 2 GROUPS OF IT ARE STILL HERE, and they open the records of those groups...
  ycommand -c 'list-store-keys name=mydb'
  ycommand -c 'delete-store-key name=mydb group=dev-17 force=1'
  ```

  Until then `list-store-keys` lists the store, with `groups` and an `error`.
  The delete is an `unlink()`: the disk can keep the bytes of the file until
  it uses that block again. The command deletes the file, not the keys in the
  memory of a yuno that runs: that yuno goes on reading AND WRITING with
  them, and every record it writes from then on is lost when it stops. The
  answer of the command says so. For the keys of a store, stop the yuno:
  `reload-keys` keeps the keys it had when their file does not load. For the
  keys of a group, `reload-keys` is enough: it forgets the keys of the
  groups, and the group is locked at its next record.
- **A delete leaves a mark**, `<name>.gone` beside the file (for a group,
  `<group>.gone`), mode `0600`, with the last version of the deleted keys,
  the fingerprint of each one, and no key:

  ```json
  {"last_version": 2, "fingerprints": {"1": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35", "2": "8f3a1c9e4b7d2a605e1f8c3b9d4a7e12"}}
  ```

  It tells a deleted group from a new one (§15), and `create-store-key` makes
  the next keys of that name with the version after it (3 here). So an old
  record says that its key is not here, and never that its bytes changed.
  `import-store-key` compares the fingerprints: it takes a copy of the deleted
  keys, and refuses other keys with a deleted version. `rotate-store-key` of
  that copy makes the version after the last deleted one.
- **`reload-keys` sets the groups again too**, as the start does
  (`groups_keys_dir`, `topic_groups`). A store that started with no file of
  keys, or whose directory of groups was refused, gets its groups when the
  fault is over. When the groups cannot be set, the answer is -1. The appends
  of a store that never had its groups stay refused: they would be written
  with the key of the store. A store that had them keeps them.

### The core dumps

A yuno that crashes leaves a copy of its memory in `/var/crash`, and that file
is often taken to another machine to look at the crash. A key in it would open
the store. So **a core dump carries no key**: not the keys of the stores or of
the groups, not the data keys of the files, not the text of a file of keys.

| Where a key was | What is done |
|---|---|
| The keys of a keyring, and the data keys of its files | They live in pages of their own that the kernel does not dump (`madvise(MADV_DONTDUMP)`). See `tr2_secret.c` |
| The cipher contexts of OpenSSL, in the heap | One for each suite and direction in the process. A record sets its key in the context and takes it away when it is done |
| The text of a file of keys, while it is read | It is read into those pages, and not with `fopen()`, which frees its buffer with the text in it |
| The buffers of jansson, when the text is parsed or written | Zeroed before they are freed, and the stack that jansson used too |
| The stack that the cipher of a record used | Zeroed after each record, 4 KB of it (`tr2_secret_wipe_cipher_stack()`, 7.36.1) |
| The random generator of OpenSSL, in the process that makes a key | It is asked for 32 bytes more, which take the place of the last ones that it kept (7.36.1) |

The last two depend on the processor, because OpenSSL has other code for each
one. In a processor with no AVX-512, its ChaCha20 keeps the key on the stack.
In a processor with no instructions for AES (a riscv64), its random generator
keeps in the heap the last 16 bytes that it gave. 7.36.0 cleared neither: with
ChaCha20-Poly1305 a dump had the data keys of the files in use, and the
process that made a key had half of it. A test on one machine does not see
this. So the test runs once for each of five processors: it hides instructions
from OpenSSL with the variable `OPENSSL_ia32cap`. The cipher of the wrap of the
keys (`export-store-key`) was looked at too, and it leaves none.

This is what you can check in a dump of your own. The program looks for the
key of a store in it, as the store holds it:

```bash
python3 - /var/crash/core.myapp /yuneta/agent/keys/mydb.keys <<'EOF'
import hashlib, hmac, json, sys
core = open(sys.argv[1], 'rb').read()
for version, text in json.load(open(sys.argv[2]))['keys'].items():
    raw = bytes.fromhex(text)
    held = hmac.new(bytes(32), raw, hashlib.sha256).digest()
    print(version, 'found' if raw in core or held in core or text.encode() in core else 'not found')
EOF
# -> 1 not found
#    2 not found
```

What a core dump still has:

- **The records that the yuno had in memory**, in clear: the nodes of a
  treedb, the messages in hand. It is the memory of a process that works with
  them. Treat a core dump of an encrypted store as the data of that store.
- What is not of the stores: the private key of a certificate, a password of
  a configuration, a token. That is as it was.
- The half of X25519 of the private key of a node, in the process that made
  it with `node-wrap-key` and until its block is used again. OpenSSL (3.6.5)
  frees it with no wipe. The half of ML-KEM is cleared, and a wrap does not
  open without the two.

A key is taken out of the pages of the process when it is released, and the
pages are not locked in memory: a machine with swap can write them to its swap
device. A machine that keeps encrypted stores needs an encrypted swap, or
none.

The cost is about 0.15 microseconds for each record that is written or read:
an append of an encrypted record went from 2.47 to 2.64, and its load from
1.77 to 1.94 (the median of six runs, old and new in turns, on a noisy virtual
machine). The wipe of the stack of 7.36.1 adds 0.03 microseconds more
(`performance/reports/7.36.1.json`). In exchange a group in use takes less memory (§15). The test
is `test_cipher_core_dump`: it reads its own memory as the kernel does to
write a core, and looks for the keys in it.

### What it does not do

- The agent does not send `reload-keys` to the master of a store: the operator
  does.
- A node does not send its keys to another node, and the control center does
  not keep them.
- The keys are not sealed to a TPM (§5.1): a file on the same disk does not
  protect from a stolen disk.
- **The keys are not hidden from the operators of the node.** The agent and
  the yunos run as the user `yuneta`, and the files of keys are of that
  user. So who has a shell of `yuneta` on the node reads every key of its
  stores and of their groups. So does who has the permission `read-files` of
  `agent22` (`read-file-chunk`), which reads every file of that user. And who
  has the role `agent-deploy` can wrap them for a key of its own
  (`export-store-key`). L1 and L2 protect what
  leaves the node: a disk, a backup, an archive batch, a copy on another
  node that has not the keys. Against the people who run the node, only L3
  (§16) holds, because its key never reaches the node.

## 15. L2: the key of a group, and the wrap

Two things, both on top of L1. A **group** is a set of keys of a store with a
keyring of its own. A **wrap** takes a file of keys to another holder,
encrypted for its public key. The tests are `test_cipher_groups` and
`test_c_agent_store_keys`.

### A group

A group is a set of primary keys of the store: the keys of a device, of a
user, of a tenant. Its records are encrypted with the keys of the group, in
the file `<groups_keys_dir>/<group>.keys`. The keys of the store do not open
them.

Which group a key is of, in this order:

| Who says it | Example |
|---|---|
| For one key | `tranger2_set_key_group(tranger, "tracks", "dev-17", "tenant1")` |
| For every key of a topic | `tranger2_set_topic_group(tranger, "tracks", "tenant1")` |
| A keyring for each key | `tranger2_set_topic_group(tranger, "tracks", "{key}")` |
| A function of the application | `tranger2_set_group_resolver(tranger, resolver, user_data)` |

A key that nobody names is of the store. A group is named as the file of its
keys: no `/`, not starting with `.`, 247 bytes at most
(`tranger2_group_name_ok()`). With `"{key}"` the names are those of the keys
of the topic: `AA:BB:CC:01`, `user@example.com`.

**A key with a group needs the directory of the groups.** In a tranger where
a group was said and no directory was given, the appends of that key are
refused, with the ERROR of an append that cannot be encrypted. They are never
written with the key of the store:

```c
tranger2_set_keys(tranger, jn_keys);
tranger2_set_topic_group(tranger, "tracks", "{key}");   // and no tranger2_set_groups_dir()
tranger2_append_record(tranger, "tracks", 0, 0, &md, jn_record);
// -> -1, "Cannot append record, it must be encrypted and it cannot be: nothing written"
//    cause: "its key is of a group, and the store has no directory of the keys of the groups..."
```

In a yuno, `topic_groups` with no `groups_keys_dir` is a critical error of
`C_TRANGER` (`on_critical_error`), and the store refuses its appends.

**A topic with a typing error in `topic_groups` has no group.** Its records go
with the keys of the store. `C_TRANGER` cannot refuse the name, because a topic
can be created later. After each change, look at `topic_groups` in
`cipher-info`. A topic with `"open": false` is not open, or its name is wrong:

```bash
ycommand -c 'command-yuno id=<id> service=<tranger> command=cipher-info'
# -> {..., "topic_groups": [{"topic": "tracks", "group": "{key}", "open": true},
#                           {"topic": "trakcs2", "group": "tenant1", "open": false}]}
```

`C_QIOGATE` has one topic, so it does refuse another name: the queue is not
opened.

In a yuno, with the configuration of its tranger:

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "database": "mydb",
    "master": true,
    "keys_file": "/yuneta/agent/keys/mydb.keys",
    "groups_keys_dir": "/yuneta/agent/keys/mydb.groups",
    "groups_autocreate": true,
    "topic_groups": {
        "tracks": "{key}"
    }
}
```

With `groups_autocreate` the master makes the file of keys of a NEW group at
its first record. A group whose keys were deleted is not made again, nor is a
group that the store used and whose file is not there (below).
Without it, the keeper makes each one:

```bash
ycommand -c 'create-store-key name=mydb group=dev-17'
ycommand -c 'list-store-keys name=mydb'
ycommand -c 'rotate-store-key name=mydb group=dev-17'
```

The agent names every group that the store can make, also those that the
master made by itself from a key (`group=AA:BB:CC:01`,
`group=user@example.com`). The name of the store (`name=`) is of
`[A-Za-z0-9._-]`.

What a group gives:

- **Crypto-shredding.** Delete the keys of a group, and its whole history is
  unreadable at once, in the store, in each backup and in each archive batch
  already sent. No other group is touched. It is the same for the compressed
  files: each one keeps the keys that its records were written with
  (`DESIGN-compression.md` §7).

  ```bash
  ycommand -c 'delete-store-key name=mydb group=dev-17 force=1'
  ycommand -c 'command-yuno id=<id> service=<tranger> command=reload-keys'
  ```

  **This is as true as the copies of the keys are few.** `delete-store-key`
  deletes the file of this node. These copies still open the history:

  | Copy | How it is deleted |
  |---|---|
  | The safe copy that §13 asks for | by its keeper |
  | A backup of the node or of `/yuneta/agent` that has the file | when that backup expires |
  | Another node that got the keys (`export-store-key`) | `delete-store-key` there too, and `reload-keys` |
  | A yuno that has the keys in memory | `reload-keys`, or a restart |
  | The swap device of a node | An encrypted swap, or none (§14, *The core dumps*) |

  Nobody can prove that a copy does not exist. So an application that promises
  the erase of a user (a right to be forgotten) must keep a list of the places
  its keys go to, and delete each one.

- **A locked group.** A group with no file of keys is locked: its records are
  not read, and its appends are refused with the ERROR of an append that
  cannot be encrypted. They are never written with the key of the store.
- **A deleted group stays locked, with `groups_autocreate` too.** The list of
  a key loads all its records or is refused. New keys made by themselves would
  take each new record of the key with an answer 0, behind old records that
  nobody can open: no list would load them. So only the keeper makes the group
  again. To use the name again, take the old records of its keys away first:

  ```bash
  ycommand -c 'command-yuno id=<id> service=<tranger> command=delete-key topic_name=tracks key=dev-17 force=1'
  ycommand -c 'create-store-key name=mydb group=dev-17'
  ycommand -c 'command-yuno id=<id> service=<tranger> command=reload-keys'
  ```

  The mark is made by `delete-store-key` (`tranger2_keys_file_delete()`). A
  file taken away by hand (`rm`), or a directory of groups that was lost,
  leaves no mark. The group is locked too, because the store knows that it
  used its keys. Bring the file back.
- **Keys that are lost for good.** With no mark, `create-store-key` makes the
  version 1 again, and the store refuses it: *"These are not the keys of this
  group..."*. To use the name again, take the old records of its keys away
  (`delete-key`). Then delete the file of the store that the ERROR names in
  `known_by`, and send `reload-keys`:

  ```bash
  rm /yuneta/store/myapp/mydb/.timeranger2.groups/9f2c41d07be35a68.json
  ```

  Delete the keys of a group with the agent, and this is not necessary.
- **A read does not depend on what is said now.** A record of a group is a
  frame with the id of its group (the first 8 bytes of
  HMAC-SHA256("tr2-group", name)). The store finds the file of keys by that
  id. So the map of the groups can change, and the old records are still
  read.

The frame of a record of a group has 8 bytes more than a frame of the store:

```
offset  size  field
0       1     frame version (2)
1       1     suite
2       2     key version of the group
4       8     group id
12      12    nonce
24      n     ciphertext
24+n    16    tag
```

Its data key is derived from the keys of the group with another label and
the id, so it is never the data key of the same file under the store. The
first 12 bytes of the frame are authenticated.

### The wrap

A file of keys goes to another holder encrypted for the public key of that
holder: another node (a replica of the store there), or a safe copy. Only
the private key of the holder opens it. This is where the post-quantum
question of §3 is. The wrap uses the hybrid KEM **X25519MLKEM768** of OpenSSL
(X25519 and ML-KEM-768 together: it holds while either of the two holds),
and then AES-256-GCM with a key derived from its shared secret.

```bash
# On the node that will get the keys: its public key (not a secret), and its fingerprint
ycommand -c 'node-wrap-key'
# -> {"alg": "X25519MLKEM768", "public": "<base64>",
#     "fingerprint": "8f3a1c9e4b7d2a605e1f8c3b9d4a7e12"}

# On the node that has the keys: wrap them for that public key
ycommand -c 'export-store-key name=mydb fingerprint=8f3a1c9e4b7d2a605e1f8c3b9d4a7e12 recipient={"alg":"X25519MLKEM768","public":"<base64>"}'
# -> {"wrap": 1, "alg": "X25519MLKEM768+AES-256-GCM", "kem": "...", "nonce": "...", "data": "...",
#     "recipient_fingerprint": "8f3a1c9e4b7d2a605e1f8c3b9d4a7e12",
#     "keys_fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}

# On the node that gets them: open the answer with its private key
ycommand -c 'import-store-key name=mydb wrapped={"wrap":1,"alg":"X25519MLKEM768+AES-256-GCM","kem":"...","nonce":"...","data":"...","recipient_fingerprint":"...","keys_fingerprint":"..."}'
# -> {"current": 2, "versions": [1, 2], ..., "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}
```

The wrapped keys have no secret in clear: they can go by any channel and stay
in any backup. With `group=<group>` the two commands work on the keys of a
group. The private key of a node is in
`/yuneta/agent/keys/.wrap/node.private`, mode `0600`, and never leaves the
node. From C: `tranger2_wrap_keypair_create()`, `tranger2_keys_file_wrap()`
and `tranger2_keys_file_unwrap()`.

Wrapped keys that are for another private key, or whose bytes changed, do
not open, and nothing is written. An import never replaces keys that exist.

**The two fingerprints are what makes the exchange safe, and a person
compares them.** A public key is not a secret, and it is not authentic
either. It goes from one node to the other by a channel, and who controls
that channel can put a public key of its own in its place: the keys would
then be wrapped for it. So `export-store-key` needs `fingerprint=`, and it
wraps only for the public key of that fingerprint. Read the fingerprint ON
THE NODE OF THE RECIPIENT (the answer of `node-wrap-key` on its console),
and take it to the other node by a way you trust that is not the channel of
the public key: read it aloud, or look at both consoles. The command has no
way to know that you did. A fingerprint copied from the same message as the
public key proves nothing.

The other direction has the same question. Anybody that has the public key
of a node can wrap keys for it, so a wrap that opens is not a wrap that came
from the right node. `export-store-key` answers the fingerprint of the keys
it wrapped (`keys_fingerprint`), and `import-store-key` answers the
fingerprint of the keys it made. They must be the same one, and the same
that `list-store-keys` says on the node of the master.

The fingerprint is 16 bytes of HMAC-SHA256, written as 32 hex digits. The
wrap is bound to its exchange: the bytes of the KEM and the public key of
the recipient are authenticated with the keys. A wrap made before this
(with no `recipient_fingerprint`) does not open: export the keys again.

### Cost, measured

`perf_timeranger2 cipher`, on the machine of the study of 7.36.0:

| Case | Plain | Key of the store | Key of a group |
|---|---|---|---|
| An append | 2.08 µs | 2.65 µs | 2.93 µs |
| The load of a record | 1.26 µs | 1.73 µs | 1.79 µs |
| On disk, per record | | 31 bytes more | 39 bytes more |

A group in use holds its keyring in memory, about 2.3 KB (measured: 1 000
groups of one key each, just written, the heap of the process with them and
without them; it was 3.8 KB when each data key had its cipher contexts).
A topic with `"{key}"` and 10 000 keys in use holds 23 MB. Most of it is the
pool of nonces of the keyring, 1.5 KB. The first cache of the data keys had
64 cells in each keyring, and a group then held about 7 KB. A group is read
from its file the first time a record of it is written or read.

### What differs from §5.2

- **The wrap is of a file of keys for a holder, not of a group key for each
  member of a list.** The store keeps no list of members. Who can open a
  group is who holds its file of keys, and a holder gets it with a wrap. A
  model of members (people, roles, who added whom) is of the application.
- **Removing a holder is a rotation.** `rotate-store-key` makes a new key
  version. A holder that does not get the new file reads the old records and
  not the new ones.
- **The groups need the keys of the store.** A store with groups and no keys
  of its own is refused: a key with no group would be written plain. Keys
  that say `"encrypt": false` are enough to read: on the way back to a plain
  store the groups stay, and only read.

### What it does not do

- **Write-only ingestion** (§5.2: a yuno that writes for a group it cannot
  read). It needs a wrapped data key beside each file, which §12 refused for
  L1 because of what the followers and the retention must then carry.
- **A treedb.** A treedb loads every node at its open, so a locked group
  there is a treedb that does not load. Use groups in the topics of
  timeranger2: histories, queues. So `C_TREEDB` has `keys_file` and no
  groups, and `C_QIOGATE` has both.
- The wrap needs the OpenSSL backend, 3.5 or later. With mbedTLS alone the
  groups work and the wrap does not: the commands of the agent answer it.
- The groups in memory are not dropped by themselves: `reload-keys`, or
  `tranger2_forget_group()`, drops them.
- A utility reads the records of the groups only with `--groups-dir` (§13).
- The keys of a group are not hidden from the operators of the node (§14).

## 16. L3: the key of the end user

A value that the platform cannot read **from what it stores**: not its yunos,
not its operators, not `root` of the node of the store. The client encrypts
it, and the server keeps a text. Three pieces: a column flag of the treedb, a
module of gobj-js, and one line in the schema editor of gobj-ui.

**The limit: who serves the SPA can read it.** The code that asks for the
passphrase and encrypts is JavaScript, and the browser gets it from the web
server of the platform at each load. Who can change that bundle (an operator
with `upload-gui`, `root` of the web server, a dependency of the build with
bad code) can serve one that sends the passphrase, and the user sees nothing
strange. Encryption in the browser does not remove that trust. What it does is
to make a copy of the store useless alone: the attacker must change the SPA
too, and wait for the user to type the passphrase.

| Who | Reads the value? |
|---|---|
| A thief of the disk, of a backup or of an archive batch | no |
| An operator or a yuno that reads the treedb | no |
| Who has the descriptor and guesses the passphrase | yes: see the passphrase below |
| Who changes the JavaScript that the user loads | yes, from the next load |

To take that trust out, the code must come from somebody else: an application
that is installed (a signed package, a browser extension), or a bundle served
by another party. No function of gobj-js can do it. Say this limit to who asks
for the level.

### The column

```c
'secret': {
    'header': 'Private notes',
    'fillspace': 30,
    'type': 'string',
    'flag': ['persistent', 'writable', 'e2e']
}
```

- The value is `e2e:1:<key id>:<nonce>:<ciphertext>`, or empty. The treedb
  keeps it as any string.
- **A plain value is refused**, at the create and at the update, with
  *"Value of an 'e2e' column is not encrypted by the client..."*. A client
  with a fault never leaves in clear what its owner wanted encrypted. The
  server checks the shape of the value and nothing else: it has no key.
- The column is a plain `string` that the engine never reads. With `hook`,
  `fkey`, `enum`, `file`, `time`, `now`, `rowid`, `template` or `inherit`,
  on the `id`, or with a `default` (which is a plain value), the topic is
  refused: *"An 'e2e' column is a plain string that the engine never
  reads"*.
- **It is not a secondary key nor the `tkey`.** A topic that names an `e2e`
  column in its `pkey2s` or in its `tkey` is refused: *"Topic refused: its tkey
  or a pkey2 is an 'e2e' column"*. The engine reads both. A secondary key
  indexes the instances of a node, and the client writes another text at each
  update of the same value (a new nonce), so each update is a new
  instance. The `tkey` is the time of the record.

  ```c
  'pkey2s': 'secret',     /* refused: 'secret' has the flag 'e2e' */
  'tkey': 'secret',       /* refused too */
  ```

  The save of a schema in `__system__` refuses it too: *"Schema refused: the
  tkey or a pkey2 is an 'e2e' column"*.
- **Only a treedb has it.** A msg2db does not look at the values, so
  `msg2db_open_db()` leaves out a topic with an `e2e` column, with an ERROR.
- **The flag encrypts nothing by itself.** On a column that already has
  values, they stay in clear until the client writes them encrypted. Each open
  of the treedb says it with one WARNING for each column, with the number of
  nodes: *"An 'e2e' column has values in clear, written before it got the
  flag..."*. An application that adds the flag reads each value, encrypts it
  and updates its node. The old records of the node keep the plain value: the
  store only adds.
- The server can do nothing with the value: no filter, no sort, no alarm, no
  check of its content.
- The flag is in the vocabulary of `treedb_system_schema.c`
  (`schema_version` 20, `topic_version` 13 of `cols`).

### The client (`e2e.js` of gobj-js)

```javascript
// Once for a user: a random data key, wrapped by the passphrase
const {descriptor, key} = await e2e_create_key("correct horse battery staple");
// descriptor: plain JSON with no secret in clear. Store it (the node of the user).

// On any device
const key2 = await e2e_open_key(descriptor, "correct horse battery staple");

// A value of the column
const value = await e2e_encrypt(key, "my private note", "notes^n1^secret");
const text = await e2e_decrypt(key, value, "notes^n1^secret");

// A new passphrase: no value is encrypted again
const descriptor2 = await e2e_change_passphrase(
    descriptor, "correct horse battery staple", "another long passphrase"
);
```

- **Envelope, as the other levels.** A value is encrypted with a random data
  key of 256 bits (AES-256-GCM, a random nonce for each value). The data key
  is wrapped by a key derived from the passphrase (Argon2id, RFC 9106) in a
  **descriptor** with no secret in clear:

  ```json
  {
      "e2e": 1,
      "kdf": "Argon2id",
      "memory_kib": 65536,
      "passes": 3,
      "lanes": 4,
      "salt": "<base64>",
      "key_id": "<8 hex digits>",
      "wrapped_key": "<base64 nonce>:<base64 ciphertext>"
  }
  ```

  The application stores the descriptor where it wants. The server never
  sees the passphrase nor the data key.
- **A second device** opens the same descriptor with the same passphrase.
- **A new passphrase** wraps the same data key again. No value changes.
- **A value is bound to its context**, a string that names where it lives
  (`<topic>^<id>^<column>`). It is authenticated and not stored, so a value
  that the server moves to another node does not decrypt. The context is
  not optional: `e2e_encrypt()` and `e2e_decrypt()` refuse an empty one. A
  value with no context could be put in any other place of the same user. Put
  in it all that names the place: the value of the `pkey2` in a topic that has
  one, and the name of the treedb when a user has the same key in two.
- **A value is not bound to its time.** The server keeps every version of a
  node, and it can give back an old value of the same place: it decrypts,
  because it is a value of that place. An application that must know the
  newest one puts a counter or a date INSIDE the plain text.
- **The descriptor is all that an offline attack needs.** Who has it tries
  passphrases at its own speed, with no server in between: the platform has
  it, and so has every backup of it. Argon2id makes each try fill 64 MiB
  of memory three times, so a graphics card tries few at once. That does not
  save a passphrase that is in a list. So a NEW passphrase
  must have 12 characters at least (`e2e_create_key()`,
  `e2e_change_passphrase()`), and the application should ask for several
  words. `e2e_open_key()` takes the passphrase that the descriptor was made
  with, of any length.
- **The passphrase is hashed in its Unicode form NFC.** The same letters typed
  on two devices can be other code points (an `é` is one, or an `e` and an
  accent), and without this the second device answers *"wrong passphrase"*.
- **A new passphrase does not lock the old one out.** `e2e_change_passphrase()`
  wraps the same data key again. Who has the old passphrase and an old copy of
  the descriptor (a backup, an old record of its node) opens the key. If the
  passphrase leaked, make a new key and encrypt the values again. The README
  of gobj-js has the steps.
- **Post-quantum as it is**: only symmetric keys of 256 bits (§3).
- The key in memory is a `CryptoKey` that cannot be exported.

### Sharing with another user

A value that several users read is encrypted with a **shared key**, a data
key as the one of a user that can be given to others. It is given wrapped
for the public key of each reader, and the server carries the wraps and
opens none.

```javascript
// Once for each user: its key pair
const {public_key, private_key, identity} = await e2e_create_identity(key);
// public_key: plain JSON to publish. private_key: an e2e value of the user.

// Alice shares with Bob
const shared = await e2e_create_shared_key();
const wrap_alice = await e2e_share_key(shared, alice_public_key);
const wrap_bob = await e2e_share_key(shared, bob_public_key);
const value = await e2e_encrypt(shared, "for alice and bob", "rooms^r1^text");

// Bob
const shared_of_bob = await e2e_open_shared_key(wrap_bob, bob_identity);
const text = await e2e_decrypt(shared_of_bob, value, "rooms^r1^text");
```

- This is the one place of L3 with a public key, so here the wrap is
  post-quantum (§3): **X25519 and ML-KEM-768 together**. The two shared
  secrets go through HKDF-SHA256, bound to everything public of the
  exchange, and the result wraps the shared key with AES-256-GCM. The wrap
  holds while either of the two holds.
- X25519 is of WebCrypto. ML-KEM-768 is not: it comes from the library
  `@noble/post-quantum` 0.8.1 (MIT), pinned and built into the bundle of
  gobj-js. With Argon2id, the bundle grows 18.6 kB gzipped.
- The private key of a user is stored as an e2e value of that user. The key
  of a user itself is never given to another: only a shared key is wrapped.
- The wrap is of the browser, and the wrap of §15 is of the agent. Both use
  the same pair of algorithms. Their formats are not the same, and one does
  not open the other: a key of an end user never goes to a node.
- **The platform carries the public keys, so it can change them.** This is
  the limit of L3 with sharing, and the same question as the wrap of §15. A
  server that gives Alice a public key of its own in the place of Bob's gets
  the shared key. A server that wraps a key of its own for the public key of
  Bob makes Bob read and write with a key the server has. The module cannot
  stop either: it does not know who Bob is. It gives the means to see it:

  ```javascript
  // What each user reads to the other, by a channel that is not the platform
  const fp = await e2e_public_key_fingerprint(bob_public_key);
  // -> "3f9a 02c4 7e1b 55d0 9a6c e2f1 0b48 d7a3"
  ```

  An application that shares must show the fingerprint of a public key
  before it wraps for it, and say that a share is as sure as that check.
  Without it, sharing protects from who reads the store, and not from the
  platform. The key of a user alone (no sharing) has not this limit. It has
  the other one, of who serves the SPA (above).
- `e2e_open_identity()` checks that the private key it opens is the one of
  the public key given with it. A public key of another user is refused, so
  an application cannot publish a public key that its user cannot open.

### Decisions taken

| Decision of §11 | Taken |
|---|---|
| 4. The name and the rules of the flag | `e2e`, with the rules above. A `required` column is allowed: the server checks that a value is there, not what it says |
| 5. Recovery | **None by default: a lost passphrase is lost data.** An organisation that wants a recovery keeps a second descriptor of the same data key, made with `e2e_change_passphrase()` and another passphrase. Then the holder of that passphrase reads the values, and it is not L3 for them any more. The application must say which of the two it does to its users |

- **Argon2id and not PBKDF2** (user, 2026-12-23). The descriptor is attacked
  offline, so what counts is the price of one try for the attacker. PBKDF2
  costs only computing, and a graphics card has thousands of cores for it.
  Argon2id also needs 64 MiB of memory for each try, and a card of 24 GiB has
  room for some 380 at once. The cost is the second recommended option of
  RFC 9106 §4: 64 MiB, 3 passes, 4 lanes, a salt of 128 bits.
- **Argon2id is JavaScript, not WASM.** WebCrypto has no Argon2id.
  `@noble/hashes` was already in the bundle, under `@noble/post-quantum`, and
  it needs no change in the `Content-Security-Policy` of an application, as
  WASM would. The price is speed: some 0.5 s in a computer and 2 to 3 s in a
  slow phone, where native code takes 0.1 s on one core. It is paid once for
  a session, and never for a value.
- **The derivation goes behind the page.** It runs as a background task
  (`scheduler.postTask()`). With the normal priority the library gave its turn
  only to itself in Chrome: no timer and no message of the websocket ran
  until it ended.
- **A descriptor cannot ask for any cost.** The client refuses less than 19
  MiB and 2 passes (the minimum of OWASP), and more than 256 MiB, 10 passes
  or 16 lanes: a descriptor that the server changed cannot take all the memory
  of a phone.
- **`C_AUTHZ` keeps PBKDF2** for the passwords of its users. It is another
  problem: the check runs inside the loop of the yuno, where 64 MiB and 0.1 s
  for each login are not free, and the mbedTLS build has no Argon2id.

### What it does not do

- **The views of gobj-ui do not encrypt nor decrypt.** They have no key of
  the end user. The table of `C_YUI_TREEDB_TOPIC_WITH_FORM` draws a mask for
  an `e2e` column that holds a value, with no filter, no sort and no editor,
  and its form does not have the field. The CSV of the table and the popover
  of a node in the graph have the mask too, and the search box does not look
  at the column. An application reads and writes
  such a column in its own view.
- **Nobody is taken out of a shared key.** A user that got a shared key
  keeps what it read. To take one out, the application makes a new shared
  key and writes the new values with it.
- **The generic form does not create a node whose `e2e` column is
  `required`.** The form of `C_YUI_TREEDB_TOPIC_WITH_FORM` has no field for
  the column, so the server refuses the create for the missing value. Such
  a topic is created by the view of the application, which has the key.
- **Where the application keeps the descriptor, and when it asks for the
  passphrase**, are of the application.
- A yuno in C has no function to make or read these values: the level is of
  the end user, in the client.
- The metadata stays: who wrote a node, when, and the length of the value.

## 17. The safe copies of the keys, and what a node has

Written on 2026-12-31, for 7.46.0. A lost file of keys is lost data, and up to 7.45.0 the only copy was the one that
a person made by hand after each change. With `groups_autocreate`, a yuno makes files of keys at any time, so
nobody can make those copies by hand. And no command said which stores of a node are encrypted, with which keys and who uses
them. How to use it is in `docs/doc.yuneta.io/encryption.md`. The tests are `test_c_agent_key_copies`,
`test_key_copies`, `test_c_agent_list_stores` (section K), `test_c_controlcenter` (case 64) and `test_cipher_groups`.

### The path of a copy

```
agent of the node                      control center              agent of the holder
  looks at its files of keys
  wraps one for the holder
  EV_STORE_KEY_COPY  ------------->  who is it? (its session)
  {holder_id, name, group,           is the holder here?
   wrapped}                          EV_STORE_KEY_COPY  --------->  opens it, compares, keeps it wrapped
                                     {node_id, hostname, ...}
  notes the copy  <---------------  EV_STORE_KEY_KEPT  <----------  EV_STORE_KEY_KEPT
  sends the next one                 (to the node that waits)       {keys_fingerprint,
                                                                     recipient_fingerprint,
                                                                     result, comment}
```

### Decisions taken

- **Nothing is tied to an installation.** The holder is a node that each node names (`add-key-holder`), and a node is a holder
  when somebody says it there (`keep_store_keys`). The control center has no setting.
- **The node pushes its copies.** The node knows when a key changes: it watches the directory of the keys (`C_FS`), because a
  yuno makes keys too. A holder that asks each node is a poll, and it needs a permission in each node.
- **The control center carries them and keeps nothing.** It is the only link that a leaf node has. It says to the holder who the
  node is, because it knows the node by the key of its certificate. The keys go wrapped for the holder (§15).
- **The files are the truth, not a topic.** The files of `store_keys_dir` give the list of the keys, and a small record of each
  one (`.copies/`, with no key) says its copies. A topic of a treedb with the same data can say something else than the disk, and
  the keys must work when the treedb of the agent does not open.
- **A holder keeps every version of a file, each under its fingerprint.** A node that is attacked, or that makes a new file with an
  old name, sends keys that open nothing. They do not replace the good ones.
- **A copy is of the public key that it was wrapped for**, not of the holder's name. The node notes that key when it sends the copy, because the holder can
  change its key, or be deleted by a person, before the answer comes.
- **Who uses some keys is said by the file, not by the text of its path.** A path with `//` or `..`, or one through a link, names the same file. The answer
  joins two sources: the configurations of the node, and the stores that each yuno said when it ran.
- **What cannot be read or watched is said once, and looked at again.** An unreadable directory of keys changes nothing in the records: a file that is
  not seen is not a file that went. No copy goes until it is read. The same is true of one file that cannot be read, for example a link to a disk that
  is not mounted: only its copy waits. A directory with no watch (the system has no more) is looked at each 5 minutes.
- **The holder opens the copy before it says that it has it**, and again each day. A copy that nobody opened is not a copy. One
  that was not confirmed in three days is not safe, so a holder that is gone is seen. Three days let a holder be off for a
  weekend. A copy counts only in the node, and for the public key, of the holder of now, not for its name.
- **One copy at a time for each node**, and a wait that doubles after a refusal, for each holder. The copy that was refused goes to
  the end of the queue, so one bad file does not stop the others.
- **The records are written with no `fsync`.** A record that a power cut takes is made again from its file of keys, and its copies
  are asked for again. With two `fsync` for each record, the agent did not answer for 38 seconds when it saw 3000 new
  groups. What a person says of one file, and a copy that a holder keeps, are synced. On the development machine, 3001 copies
  took 43 seconds and 3 seconds of CPU, and the agent answered in less than 0.1 seconds all that time. A look at 30000 files took 2.4 seconds
  the first time, 0.2 seconds each time after it, and 93 MB of memory.
- **The holder gives the keys back wrapped for another public key** (`tranger2_wrapped_keys_rewrap()`). They are never in clear in its
  disk, nor in an answer.
- **A copy by hand is a word of a person.** It counts until the keys change.
- **A yuno says the keys that it has in memory** by their fingerprint (`stores` of `C_YUNO`), so a yuno that did not get
  `reload-keys` after a rotation is seen.

### What it does not do

- The keys of the holder are the weak point: who has its `.wrap/node.private` opens the copies of all its nodes.
- A control center in the wrong hands can say that a holder has a copy when it has not. An answer signed by the holder
  closes it.
- The agent does not send `reload-keys` after a rotation, and `export-held-key` gives one file each time.
- A replica is not in the list: a yuno says only the stores that it opens to write.

## 18. The secrets that a yuno saves

Written on 2026-12-31, for 7.46.0. The persistent attributes of a yuno are not records: they are in a json file of its realm (`dbsimple.c`), of mode
`0600`. Up to 7.45.0 the ones with `SDF_SECRET` were in clear there, for example the password of the SMTP account of `emailsender`. A backup of the
realms carried them. How to use it is in `docs/doc.yuneta.io/encryption.md`. The tests are `test_encrypted_attrs`, `test_key_copies` (steps 11 and 12) and
`test_c_agent_list_stores` (section S).

```json
{
    "username": "no-reply@example.com",
    "password": {"__sealed__": "<base64 of the frame>"}
}
```

### Decisions taken

- **Only the secrets are encrypted, not the file.** The other attributes stay readable, for a person who looks at the file of a yuno. The flag
  `SDF_SECRET` says already which ones are secret, so there is no list to write.
- **One file of keys for each yuno, in its configuration** (`persistent_attrs_keys_file` of `C_YUNO`). It is a file like the ones of the stores. So the
  agent makes it, rotates it, and sends its safe copy to the holder, with no new command.
- **The frame is the one of a record** (§6), with the class and the service as its place, and the attribute as its name. A value that is moved
  to another attribute does not open. The text is filled with blanks to a multiple of 64 bytes, because the length of a password says something of it.
- **The service encrypts what it finds in clear, at its load.** No command and no migration. A rotation works in the same way: a value with an old key
  is encrypted with the new one at the next load.
- **A secret that is given or saved is never written in clear when a file of keys is configured, or when the file has it encrypted.** A path with a mistake does not take the
  password back to clear. The save fails, and the command that gave the secret says it. One that was in clear before stays in clear until it can be
  encrypted, also when a save of another attribute writes the file again: `encryption-status` says it.
- **A secret that does not open does not stop the yuno.** The yuno goes on without it, says it (an ERROR, and `locked` in `encryption-status`), and
  leaves the value in the file, because its keys can be there again later. A person can also give the secret again. A store is different: a new record
  does not replace the lost ones.
- **A secret that did not open at the start stays `locked` until the next one.** Its attribute has another value, the one of the configuration or none.
  If the keys are there again while the yuno runs, a save of every attribute must not put that other value over the secret. So such a save
  does not touch it, and only a save that names it does.
- **An encrypted value in an attribute that is not a secret is not loaded.** The attribute was one in another version of its class. As a text, the
  value goes to a server as if it were the password.
- **No key stays in memory.** The file is read for each value. There are few of them, and only at a start or at a command.

### What it does not do

- The bytes that the file had in clear can be in free blocks of the disk, and in the backups of before. Change the secret after the first encryption.
- A secret in a configuration, in the agent or in the script that starts a yuno, stays in clear.
- The user of the yuno reads the file of keys, so who has a shell of that user reads the secrets.
- The ESP32 port is not touched.
