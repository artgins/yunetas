(encryption)=
# Encryption: where everything is set

This page has all the settings of the encryption of an installation: what each
one does, where it goes, who sets it, and an example. It also has the steps for a
new installation, from the first node to the safe copies of the keys.

The encryption is off by default. The one exception is
[`doccenter`](#yuno-doccenter), a yuno for private documents: it encrypts by
default, and its page shows the code that a yuno needs. No node, no control
center and no name is special for Yuneta. Each installation decides which stores it encrypts, and which
node keeps the copies of the keys. The copies of the keys and
`encryption-status` need SDK 7.46.0 or later in the agents and in the control
center. The encrypted stores need 7.36.1 or later, and 7.46.0 or later if they have
[files of a treedb](#encryption-files). The ones of the
[classes with a store of their own](#encryption-own-store), and
[the secrets that a yuno saves](#encryption-secrets), need 7.46.0 or later.

The examples use these names. Replace them with yours:

| Name | What it is |
|---|---|
| `mydb` | The name that you give to the keys of a store |
| `vault` | The name that you give to the node that keeps the copies of the keys, its **holder** |
| `<id>` | The id of a yuno, as `list-yunos` says it |

These words are used in all the page:

| Word | What it means |
|---|---|
| Keys, a file of keys | The file that opens a store. It has every version of its key |
| Fingerprint | A short number that names some keys, or a public key. It is not a secret, and two different keys never have the same one |
| Wrap | To encrypt the keys for one node. Only the private key of that node opens them |
| Master, replica | The yuno that writes a store, and another yuno of the same node that only reads it |
| Safe | The last version of some keys has a copy outside this node, and that copy is confirmed. The command says `"safe": true` |
| Group of keys | A part of a store with a file of keys of its own: one device or one customer ([groups](#c-tranger-groups)) |

## See what a node has

One command shows everything about the encryption of a node. It never shows a
key.

```bash
ycommand -c 'encryption-status'
```

```json
{
    "node": {"node_id": "22091d80-ee3b-4b20-8f41-ddda3cea6294", "hostname": "node-a", "can_wrap": true,
             "wrap_fingerprint": "", "keeps_store_keys": false, "controlcenter": true,
             "store_keys_dir": "/yuneta/agent/keys"},
    "holders": [
        {"name": "vault", "node_id": "ef9af2be-bef3-4203-96e5-fe4bf6fff4f4", "hostname": "node-v",
         "fingerprint": "c8cf71d90a59de7b66b77da59c5b6d77", "added_t": 1798705873, "copies": 1, "missing": 0, "why": ""}
    ],
    "keys": [
        {"name": "mydb", "fingerprint": "8b914eeac3cfa7c16539a5e3c2ca5b2a", "current": 1, "versions": 1,
         "created_t": 1798705868, "changed_t": 1798705868, "groups": 0, "not_safe": 0, "used_by": ["myapp^main"], "safe": true,
         "copies": [{"where": "vault", "by_hand": false, "holder": true, "current": true, "confirmed": true,
                     "node_id": "ef9af2be-bef3-4203-96e5-fe4bf6fff4f4", "hostname": "node-v", "t": 1798705874}],
         "error": ""}
    ],
    "deleted_keys": [],
    "stores": [
        {"path": "/yuneta/store/myapp/mydb", "yuno": "myapp^main", "yuno_id": "12", "state": "encrypted",
         "keys_file": "/yuneta/agent/keys/mydb.keys", "groups_keys_dir": "", "keys": "current", "why": "", "running": true}
    ],
    "secrets": [
        {"yuno": "emailsender^main", "yuno_id": "14", "service": "emailsender", "attribute": "password",
         "state": "plain", "keys_file": "", "running": true}
    ],
    "secrets_not_said": [],
    "held": [],
    "to_do": []
}
```

Read `to_do` first. It says in words what is left to do, and an empty list means
that nothing is. For example:

```json
"to_do": [
    "keys with no safe copy (1): mydb. Why: this node does not keep keys of other nodes (its keep_store_keys is off)",
    "myapp^main does not write with the keys that its file has now: reload-keys in its C_TRANGER. It refuses the file when it is not of that store, and then the file is what is wrong. Store: /yuneta/store/myapp/mydb"
]
```

| Part | What it says |
|---|---|
| `node` | Who this node is, whether it can wrap keys (`can_wrap`, it needs OpenSSL), whether it keeps keys of other nodes, and whether it has a session with its control center |
| `holders` | The nodes that keep the copies of the keys of this node: how many files of keys have their copy there (`copies`), how many do not (`missing`), and `why` |
| `keys` | A row for each file of keys: when somebody made it and changed it, the yunos that use it, its copies, and `safe` |
| `deleted_keys` | The keys that are not in this node any more and that have a copy yet. Who opens that copy reads their old records. With `lost` true, nobody deleted them with `delete-store-key`: their file is lost, or its disk is not mounted |
| `stores` | A row for each store: its `state`, its file of keys, and `keys`: whether its yuno has the last ones in memory |
| `secrets` | A row for each [secret that a yuno saved](#encryption-secrets), for example a password. It says where the secret is and its `state`, never the secret |
| `secrets_not_said` | The yunos that do not say their secrets: their SDK is older than 7.46.0, or they did not run since the agent has this version |
| `held` | The nodes whose keys this node keeps, when it is a holder |
| `to_do` | What is left to do |

The `state` of a store is `encrypted`, `plain`, `cannot` (its class takes no keys) or `unknown` (its
yuno does not say its stores). `keys` is `current`, `changed` (the file changed after the yuno loaded it: send
`reload-keys`), `none` (its records are not read), `not said` or `not known`. When
the word is not enough, `why` has the cause.

The `state` of a secret is `encrypted`, `plain`, or `locked`: it is encrypted, and the yuno goes on without it, because its keys did not
open it. For example, a password whose file of keys is lost, and a yuno with an older SDK:

```json
"secrets": [
    {"yuno": "emailsender^main", "yuno_id": "14", "service": "emailsender", "attribute": "password",
     "state": "locked", "keys_file": "/yuneta/agent/keys/secrets.keys", "running": true}
],
"secrets_not_said": ["myapp^main"]
```

`to_do` also says what the agent cannot see or cannot copy:

| `to_do` | What to do |
|---|---|
| *"the keys mydb are not here, and myapp^main needs them to open its store or its saved secrets"* | When nothing is encrypted yet, make them (`create-store-key`). When there is encrypted data, [bring them back](#encryption-lost-node) |
| *"2 files of keys of mydb are not there, and nobody deleted them with delete-store-key"* | Mount the disk of the keys, or [bring them back](#encryption-lost-node). Do not delete their copies: they are what is left of the keys |
| *"deleted keys of mydb have copies yet"* | Somebody deleted them with `delete-store-key`. [Delete their copies too](#encryption-delete-keys), or keep them when you want to read the old records |
| *"no configuration of this node names the keys mydb, and no yuno said that it uses them"* | Put their path in the `keys_file` of their store, or in the `persistent_attrs_keys_file` of their yuno. Do not delete them until you are sure that no store needs them |
| *"emailsender^main has the secret password of its service emailsender saved and encrypted, and its keys do not open it"* | The keys of the secret are lost, or they are other ones. [Bring them back, or give the secret again](#encryption-secrets) |
| *"emailsender^main has the secret password of its service emailsender in clear, and it has a file of keys"* | The yuno did not encrypt it at its start. The log of the yuno says why |
| *"keys out of the directory of the keys, nobody makes a copy of them"* | Move the file to `/yuneta/agent/keys`, and change its path in the configuration |
| *"my keys.keys has a name that no command takes, and nobody makes a copy of it"* | Rename the file, and its path in the configuration |
| *"the directory of the keys cannot be read, and what is said here of its keys is of before"* | Look at the owner and the permissions of the path that the text ends with. The agent makes no copy until it can read it, and it looks again each 5 minutes |
| *"the directory ... is not watched, and a new file of keys is seen some minutes later"* | The system has no more watches. Raise `fs.inotify.max_user_watches`. The copies are made all the same, some minutes later |

With `name=mydb` the answer has only those keys, and a list `groups` with a row for each group of keys. The stores and the secrets are all
there too.

## Every setting

### In the configuration of a yuno: what is encrypted

A store is encrypted when its class has the path of a file of keys. The secrets that a yuno saves are encrypted when the yuno has
one. The path goes in the
configuration of the yuno (`yunetas sync-configs`, or `create-config`). The key
never goes in a configuration.

| Setting | Class | What it does |
|---|---|---|
| `keys_file` | [`C_TRANGER`](#c-tranger-keys-file) | Encrypts the store of the tranger |
| `keys_file` | [`C_TREEDB`](#c-treedb-keys-file) | Encrypts all the treedbs of the service |
| `keys_file` | [`C_QIOGATE`](#c-qiogate-keys-file) | Encrypts the messages that wait in the queue |
| `keys_file` | `C_AUTHZ`, `C_TASK_MANAGER`, the MQTT broker, `emailsender`, `webstats`, `program_runner`, `doccenter` | Encrypts [the store of that class](#encryption-own-store) |
| `groups_keys_dir` | `C_TRANGER`, `C_QIOGATE` | The directory of the keys of the [groups](#c-tranger-groups): one device or one customer with its own key |
| `topic_groups` | `C_TRANGER`, `C_QIOGATE` | Which group each topic belongs to |
| `groups_autocreate` | `C_TRANGER`, `C_QIOGATE` | The yuno makes the keys of a new group by itself |
| `persistent_attrs_keys_file` | The yuno (`C_YUNO`) | Encrypts [the secrets that the yuno saves](#encryption-secrets) |

```json
"global": {
    "tranger.keys_file": "/yuneta/agent/keys/mydb.keys",
    "treedbs.keys_file": "/yuneta/agent/keys/mydb.keys"
}
```

Here `tranger` and `treedbs` are the names of the services of the yuno. Each replica
of the store needs the same setting and the same keys.

#### Nothing makes the file by itself

`keys_file` is empty by default, and then the store is plain. When it has a path, the file must be
there before the yuno starts: `create-store-key` makes it. No yuno makes the file, and no yuno accepts an empty one. If it did, a path with a
mistake gives the store new keys that open none of its old records, and nobody has a copy of them.

A file that is not there, or that does not load, is a CRITICAL error (*"The keys of the store do not load: ..."*). What the yuno does then
depends on the class:

| Class | By default | How to change it |
|---|---|---|
| `C_TRANGER` | The yuno stops at its start (`on_critical_error` is `2`) | With `on_critical_error` `0` the yuno goes on, and the store refuses to write |
| `C_TREEDB` | The yuno stops at its start (`exit_on_error` is `2`. It has no `on_critical_error`) | With `"treedbs.exit_on_error": 0` the yuno goes on, and the store refuses to write. The code of a yuno can give another `exit_on_error` to a treedb that it opens |
| `C_QIOGATE` | The yuno stops at its start, and its watcher starts it again until the keys are there (`exitOnError` is `-1`) | With `exitOnError` `0` the yuno goes on, and the gate refuses each message until the keys are there |

No class writes a plain record in the place of an encrypted one.

The keys of the groups are the one exception. With `groups_autocreate`, off by default, the yuno makes the file of each new group.

(encryption-own-store)=
#### The classes with a store of their own

These classes make their store themselves. Each one has its own `keys_file` (7.46.0+), empty by default. In `doccenter` (7.48.0+) it has a path by default:

| Class | What it encrypts | The setting, in `global` | `reload-keys` goes to the service |
|---|---|---|---|
| [`C_AUTHZ`](#authz-keys-file) | The users, their roles and the login history | `"Authz.keys_file"` | `tranger_authz` |
| [`C_TASK_MANAGER`](#gclass-c-task-manager) | The tasks, with their data | `"<manager>.keys_file"` | `tranger_<manager>` |
| [The MQTT broker](#mqtt-broker-keys-file) | The clients, the sessions, the retained messages and the queues | `"mqtt_broker.keys_file"` | `treedbs` and `tranger_queues` |
| [`emailsender`](#emailsender-keys-file) | The emails that wait, and the failed ones | `"C_EMAILSENDER.keys_file"` | `gobj_tranger_emailsender` |
| [`webstats`](#webstats-keys-file) | The daily reports | `"webstats.keys_file"` | `tranger_webstats` |
| [`program_runner`](#program-runner-keys-file) | The records and the archives of the tools | `"program_runner.keys_file"` | `tranger_program_runner` |
| [`doccenter`](#doccenter-encryption) | The documents | `"doccenter.keys_file"` | `treedbs` |

`<manager>` is the name of the service of the class `C_TASK_MANAGER` in its yuno.

For example, a yuno that keeps its users encrypted:

```json
"global": {
    "Authz.master": true,
    "Authz.keys_file": "/yuneta/agent/keys/users.keys"
}
```

```bash
ycommand -c 'create-store-key name=users'
ycommand -c 'command-yuno id=<id> service=tranger_authz command=cipher-info'
```

The line of each of the other classes, in the `global` of its yuno. The name of the service `tasks` is an example:

```json
"global": {
    "tasks.keys_file": "/yuneta/agent/keys/tasks.keys",
    "mqtt_broker.keys_file": "/yuneta/agent/keys/mqtt.keys",
    "C_EMAILSENDER.keys_file": "/yuneta/agent/keys/emails.keys",
    "webstats.keys_file": "/yuneta/agent/keys/webstats.keys",
    "program_runner.keys_file": "/yuneta/agent/keys/tools.keys"
}
```

What each one does when its store is encrypted and its keys are not there:

| Class | By default | With `on_critical_error` 0 |
|---|---|---|
| `C_AUTHZ` | The yuno stops at its start | Only [local access](#authz-local-access): nobody enters with a token |
| `C_TASK_MANAGER` | The yuno stops at its start | It takes no task (`tasks_ready` is `false`) |
| `emailsender` | It goes on (its `on_critical_error` is 0): it takes no email, it sends none, and the yuno is `degraded` | |
| The MQTT broker | The yuno stops at its start | With no file of keys, the yuno stops too. With an old copy of it, the yuno goes on and the broker does not play |
| `webstats`, `program_runner`, `doccenter` | The yuno stops at its start | They do not have that setting for their store |

`C_AUTHZ`, `C_TASK_MANAGER`, the MQTT broker and `doccenter` do the same when the file of keys is an old copy that does not have all the versions of
the key. A user, a client or a task whose last record is not read is not there, and nobody knows what it was denied. The other classes go on
with a WARNING, and read the records that they can.

The four do it too when `keys_file` is empty and the store has encrypted records of before, for example after
[the way back to a plain store](#guide-encrypt-store). Keep the setting while the store has such records.

(encryption-secrets)=
#### The secrets that a yuno saves

Some secrets are given to a yuno with a command, and the yuno saves them to have them at its next start. They are not in a store. They are in a file of
the yuno, in the directory of its realm. Only the user `yuneta` can read the file, and the secrets are in clear in it by default. These are the ones of the SDK:

| Secret | Class | The command that gives it |
|---|---|---|
| `password`, of the account of the SMTP server | [`emailsender`](#emailsender-account) | `set-email-user` |
| `kc_admin_client_secret`, of the administration of Keycloak | [`C_IDP_KEYCLOAK`](#gclass-c-idp-keycloak) | `set-kc-config` |

An application can have others: each attribute with the flags [`SDF_SECRET`](#SDF_SECRET) and `SDF_PERSIST`. The attribute `jwt` of
`C_IEVENT_CLI` has the two flags too, but the SDK never saves it.

With `persistent_attrs_keys_file` (7.46.0+) the yuno encrypts all of them in that file. It is one setting for each yuno, and it goes in the section
`yuno` of its configuration, not in `global`:

```json
"yuno": {
    "persistent_attrs_keys_file": "/yuneta/agent/keys/secrets.keys"
}
```

The steps, for example with the `emailsender`:

1. Make the keys, and wait until their copy is safe:

   ```bash
   ycommand -c 'create-store-key name=secrets'
   ycommand -c 'encryption-status name=secrets'       # "safe": true
   ```

2. Put the path in the configuration of the yuno, as above, and restart the yuno. It encrypts the secrets that it had in clear. Its log says
   *"Secrets of the persistent attrs encrypted in their file"*.

3. Look at the result:

   ```bash
   ycommand -c 'encryption-status'
   # "secrets": [{"yuno": "emailsender^main", "yuno_id": "14", "service": "emailsender", "attribute": "password",
   #              "state": "encrypted", "keys_file": "/yuneta/agent/keys/secrets.keys", "running": true}]
   ```

4. Change the password in its server, and give the new one to the yuno. The old one was in clear in the disk, and it can be in a backup:

   ```bash
   ycommand -c 'command-yuno id=<id> service=emailsender command=set-email-user username=no-reply@example.com password=<password>'
   ```

How it works:

- With this setting the yuno never writes in clear a secret that it saves. If it cannot encrypt one, it does not save it. The command that gives the
  secret answers `-1` then, and says that the secret is in use but is not saved:

  ```json
  {"result": -1, "comment": "emailsender^main: email username set: no-reply@example.com. It is in use, and it is NOT saved (see the log): the next start does not have it"}
  ```

- A save of all the attributes of a service saves nothing when it cannot encrypt one of its secrets. A save that names other attributes works.
- A secret that was in clear in the file before this setting, and that the yuno cannot encrypt, stays in clear until it can. Its
  `state` is `plain`, and `to_do` says it.
- A file that another user owns (for example, made by `root`) is not written again at the start. Its secrets are encrypted the next time that the
  yuno saves something.
- All the yunos of a node can use the same file of keys, or each one its own. Use one file for the secrets and another one for the
  stores, as in the examples of this page: `secrets.keys` and `mydb.keys`. If the keys of the secrets are lost, you make new ones with the same name and give
  the secrets again. A store does not take new keys in the place of its own.
- After `rotate-store-key` there is no `reload-keys` to send: the yuno reads the file of keys each time that it needs it. At its next start it
  encrypts the secrets again with the new key.
- An encrypted secret opens only in its place: the same class, the same service and the same attribute. It also opens only with its keys.
- The field [`encrypt`](#encryption-keys-file-fields) of the file of keys is of the stores. It does not change what this setting does.
- A secret that is written in a configuration stays in clear there. Leave it blank in the configuration, and give it with its command.

If the keys are lost, or their file is not there, the yuno starts and goes on without the secret, with an ERROR in its log: *"Encrypted secret of the
persistent attrs NOT loaded"*. Its `state` is `locked`. The `emailsender` without its password takes the emails, keeps them in its queue, sends
none, and is [`degraded`](#emailsender-account). The encrypted secret stays in the file until one of these two things:

- Bring the keys back ([from the holder](#encryption-lost-node), or [from the copy by hand](#encryption-by-hand)), and start the yuno again. A yuno that
  runs does not take the secret when its keys are back: it takes it at its next start.
- Make new keys with the same name, and give the secret again with its command. The other secret is not necessary any more, and nobody can read it.

If the secret is `locked` because somebody took the setting away, put the setting back and start the yuno. A new secret is not saved while the
encrypted one is there and the yuno has no file of keys.

To go back to secrets in clear, remove the setting and restart the yuno. Then delete the encrypted secret and give it again:

```bash
ycommand -c 'command-yuno id=<id> service=__yuno__ command=remove-persistent-attrs gobj_name=emailsender attribute=password'
ycommand -c 'command-yuno id=<id> service=emailsender command=set-email-user username=no-reply@example.com password=<password>'
```

While the encrypted secret is in the file, the yuno does not replace it with one in clear, also with no setting.

(encryption-keys-file-fields)=
### In the file of keys

The agent makes the file, and nobody writes a key by hand. One field is yours:

| Field | Default | What it does |
|---|---|---|
| `encrypt` | `true` | With `false`, the new records are plain and the old ones are still read ([Go back to a plain store](#guide-encrypt-store)) |

### In the agent of each node: the keys and their copies

| Setting | How it is set | Default | What it does |
|---|---|---|---|
| The keys | `create-store-key`, `rotate-store-key`, `import-store-key`, `delete-store-key` | none | The files `<name>.keys` of the node ([the commands](#yuneta-agent-store-keys)) |
| `key_holders` | `add-key-holder`, `delete-key-holder` | none | Which nodes keep a copy of the keys of this node |
| `keep_store_keys` | `write-attr` or configuration | off | This node is a holder: it keeps the copies of other nodes |
| `alert_key_without_copy` | `write-attr` or configuration | 10 minutes | How long some keys can have no safe copy before the [alert](#yuneta-agent-alerts) `store_key_without_copy`. `0`: no alert |
| `key_copies_retry` | configuration | 1 minute | The first wait before a copy that was not made is tried again. It doubles each time, up to one hour |
| `store_keys_dir` | configuration | `/yuneta/agent/keys` | The directory of the files of keys |

`write-attr` sets a value in an agent that runs, and the value stays:

```bash
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=keep_store_keys value=1'
```

The configuration of the agent is `/yuneta/agent/yuneta_agent.json`. Times are in
milliseconds:

```json
"global": {
    "agent.keep_store_keys": true,
    "agent.alert_key_without_copy": 600000
}
```

### In the control center: nothing

The control center carries the copies from a node to its holder, and keeps nothing
of them. It has no setting for the encryption. It asks for two things:

- The node and its holder are connected to the same control center.
- The control center [accepted the two by their key](#controlcenter-node-keys). It
  does not carry the keys of a node accepted without key.

### In the schema of a treedb: a value that only its end user reads

A column with the flag `e2e` holds a text that the browser encrypted. The server
has no key for it ([End-to-End Encrypted Values](api/js/e2e.md)):

```c
    'secret': {                                     \n\
        'header': 'Private note',                   \n\
        'type': 'string',                           \n\
        'flag': ['persistent', 'writable', 'e2e']   \n\
    }                                               \n\
```

(encryption-new-installation)=
## A new installation, step by step

CAUTION: a lost key is lost data. Do steps 1 to 5 before a yuno writes its first encrypted
record (step 6).

CAUTION: a holder can open the keys of all the nodes that it keeps. Choose a node that few
people enter.

CAUTION: an SDK before 7.36.0 writes plain records in an encrypted store, and says nothing. Do step 0 in every node
that opens the store.

0. Update the control center and the agents to 7.46.0 or later. Update every yuno and every tool that opens
   the store to 7.36.1 or later, the replicas too. If the store is a treedb with a `file` column, update them to 7.46.0 or
   later, because an older one [writes its files in clear](#encryption-files). Then look at the two things that the copies need:

   - The node with the data and its holder are [accepted by their key](#controlcenter-node-keys) in the same control center.
   - In the two nodes, `encryption-status` answers `"can_wrap": true` and `"controlcenter": true`. If `can_wrap` is
     `false`, the agent has no OpenSSL.

1. Choose the holder. It must be a node of the installation that is not the one with the
   data, connected to the same control center. [Close it](#yuneta-agent-closed-leaf), so that only `root` takes
   the keys that it keeps. Then let it keep the keys of other nodes:

   ```bash
   ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=keep_store_keys value=1'
   ```

   In a closed node, `write-attr` needs the role `agent-deploy`.

2. On the holder, read its public key:

   ```bash
   ycommand -c 'node-wrap-key'
   # -> {
   #     "alg": "X25519MLKEM768",
   #     "public": "aOe1mkHOAilOUZCkzZFNT6FU...",
   #     "fingerprint": "c8cf71d90a59de7b66b77da59c5b6d77",
   #     "node_id": "ef9af2be-bef3-4203-96e5-fe4bf6fff4f4",
   #     "hostname": "node-v"
   # }
   ```

3. On each node with data, say who its holder is. Put the whole answer of step 2 in `RECIPIENT`, in one line. Read the
   `fingerprint` on the console of the holder, not in the message that brought you the answer:

   ```bash
   RECIPIENT='{"alg": "X25519MLKEM768", "public": "aOe1mkHOAilOUZCkzZFNT6FU...", "fingerprint": "c8cf71d90a59de7b66b77da59c5b6d77", "node_id": "ef9af2be-bef3-4203-96e5-fe4bf6fff4f4", "hostname": "node-v"}'
   ycommand -c "add-key-holder name=vault fingerprint=c8cf71d90a59de7b66b77da59c5b6d77 recipient='$RECIPIENT'"
   ```

4. Give the holder a holder of its own, if it has encrypted stores too. It must be another node,
   because a copy beside its keys is lost with them. Do steps 1 to 3 again with the other node
   as the holder. When there is no other node, make the copy by hand
   ([below](#encryption-by-hand)).

5. On each node with data, make the keys of its stores. The master and the replicas of a store are in one node and use one file. Wait
   until the copy of the keys is safe:

   ```bash
   ycommand -c 'create-store-key name=mydb'
   ycommand -c 'encryption-status name=mydb'       # "safe": true
   ```

   The copy takes some seconds. If `safe` stays `false`, `to_do` says why.

6. Put the path of the keys in the configuration of the yuno, and restart it, as in
   [Encrypt a store](#guide-encrypt-store).

7. Run `encryption-status` in the node again. The store must be `encrypted`, its `keys` must be
   `current`, and `to_do` must be empty.

8. Send the alerts of the node to a person ([`alert_to`](#yuneta-agent-alerts), or
   [`alerts_to_controlcenter`](#yuneta-agent-alerts-to-controlcenter)). A copy that
   cannot be made is an alert.

For more safety, give each node two holders. A second `add-key-holder` with another `name` does it.

## When something changes

### The keys change

After `rotate-store-key` the node sends the copy again by itself, and so does it when a yuno makes
the keys of a new group. Wait for `safe` before the yunos use the new key:

```bash
ycommand -c 'rotate-store-key name=mydb'
ycommand -c 'encryption-status name=mydb'       # "safe": true
ycommand -c 'command-yuno id=<master> service=tranger command=reload-keys'
```

Only the yuno that writes the store needs `reload-keys`. The [saved secrets](#encryption-secrets) do not need it: they take the new key at the next start
of their yuno.

(encryption-replica)=
### A store with replicas

A replica is another yuno of the same node that only reads the store of its master, for example an agent22
that reads the users of the main agent. It needs the same file of keys, and the same directory of the
keys of the groups:

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "database": "mydb",
    "master": false,
    "keys_file": "/yuneta/agent/keys/mydb.keys"
}
```

- **From SDK 7.46.0 a replica takes a rotation by itself.** It looks at the file at each write of its master, and at each record
  whose key it does not have. It reads the file again when it changed, and says *"The file of keys changed: the replica of the store
  reads it again"*.
- With an older SDK in the replica, send `reload-keys` to the replica first and to the master last. A
  record that the replica cannot read is lost for it until it starts again.
- If a replica of `C_AUTHZ` cannot read a change of its master, it closes its sessions and loads the store again
  ([`C_AUTHZ`](#authz-replica-keys)). So a permission that the master took away does not stay in the replica. If the store does not
  open, the replica tries again by itself. A record of the login history that it cannot read closes nothing: it gives no permission.
- A copy of a store in another node (`archive_sender`) is not a replica of this type. It is of bytes, and it needs no
  keys. To read it there, take the keys to that node with [`export-store-key`](#yuneta-agent-export-store-key).

(encryption-lost-node)=
### A node is lost

The holder gives the keys back to the node that replaces it. They travel wrapped for the new
node, and only the new node opens them.

1. On the new node, run `node-wrap-key`.
2. On the holder, look for the lost node and its keys:

   ```bash
   ycommand -c 'list-held-keys'
   # -> [{"node_id": "22091d80-ee3b-4b20-8f41-ddda3cea6294", "hostname": "node-a", "keys": 1, "groups": 0, "copies": 2, "last_t": 1798705874}]
   ycommand -c 'list-held-keys node_id=22091d80-ee3b-4b20-8f41-ddda3cea6294'
   # -> [{"name": "mydb", "group": "", "keys_fingerprint": "8b914eeac3cfa7c16539a5e3c2ca5b2a", "last": true, "groups": 0, ...}, ...]
   ```

3. On the holder, wrap the keys for the new node. The `recipient` is the answer of step 1, and the
   `fingerprint` is the one that you read on the console of the new node:

   ```bash
   ycommand -c "export-held-key node_id=22091d80-ee3b-4b20-8f41-ddda3cea6294 name=mydb fingerprint=<fingerprint> recipient='{ ... }'"
   ```

4. On the new node, import the answer of step 3. Then compare the `fingerprint` with
   the `keys_fingerprint` of step 2:

   ```bash
   ycommand -c "import-store-key name=mydb wrapped='{ ... }'"
   ```

5. Restore the store from its copy, and run `add-key-holder` in the new node: it is another
   node, with no holder yet.

6. When the store is read again and the new node says `"safe": true`, delete the copies of the lost node
   in each holder ([below](#encryption-retire-node)).

Each group of keys is one export and one import, with `group=<group>`. In the answer of step 2, `groups` says how many
groups each store has. `list-held-keys node_id=<node_id> name=mydb` lists them. With no
`keys_fingerprint` the holder gives the last keys that the node sent. The older ones are there
too, each with its fingerprint. So a node that sends wrong keys does not replace the good ones.

### The holder is lost or changes

The nodes have their keys yet, so nothing is lost. In each node:

1. Run `add-key-holder` with the new holder and another name, for example `vault2`. The copies go by themselves.
2. Wait until `encryption-status` says that `vault2` has them all: its `missing` is `0`.
3. Run `delete-key-holder name=vault`.

With this order the node has a holder at each moment. With another name for the new holder, the node still says which copies
the old one has, when you delete some keys.

If a node and its only holder are lost at the same time, the keys of that node are lost. A second holder
prevents it.

(encryption-retire-node)=
### A node is retired

The holder keeps the copies of a node that is no more until somebody deletes them. While they are there, who opens them
reads the backups of that node.

CAUTION: do this when nobody needs the data of that node. Nobody reads them with no keys.

```bash
ycommand -c 'list-held-keys'                                                    # its node_id
ycommand -c 'delete-held-key node_id=22091d80-ee3b-4b20-8f41-ddda3cea6294 whole_node=1 force=1'
```

If the node is alive yet, run `delete-key-holder` in it before. If you do not, it sends its copies again.

(encryption-delete-keys)=
### The keys must disappear

A key that somebody deletes to erase data must disappear from the holders too:

1. In the node, stop the yunos of the store with `kill-yuno`, and then run `delete-store-key name=mydb force=1`. A yuno that
   runs has the keys in its memory: it goes on writing with them, and those records are lost when it stops. The answer names
   the places that have a copy yet.
2. In each holder, run `delete-held-key node_id=<node_id> name=mydb force=1`.
3. In the node, say it: `confirm-store-key-copy name=mydb where=vault gone=1`.

Until step 3, `encryption-status` has the keys in `deleted_keys` and in `to_do`.

These three commands do not touch the groups of the store. With `group=<group>` they erase one device or
one customer. To erase a store with all its groups:

1. In the node, run `delete-store-key` without a group, and then one time for each group. `list-store-keys name=mydb` lists them.
2. In each holder, add `groups=1` to `delete-held-key`.
3. In the node, add `groups=1` to `confirm-store-key-copy`.

(encryption-by-hand)=
## With no holder: copies by hand

A node with no control center, or an agent with no OpenSSL, has no holder. After each change, copy these files to a
safe place outside the node, as the user `yuneta`:

- `/yuneta/agent/keys/mydb.keys`, the keys of the store.
- `/yuneta/agent/keys/mydb.groups/`, the directory with the keys of its groups, when it has groups.

Then say it to the agent:

```bash
ycommand -c 'confirm-store-key-copy name=mydb where=safe-usb-1 groups=1'
```

`where` is a name for the place. `groups=1` says that the copy has the keys of all the groups too.
The keys are `safe` until they change. After a rotation, make another copy and confirm it again. The agent cannot
look at that copy, so it believes you. If the agent cannot read one of the files now, or cannot save what you say, it does not note a copy
of that file. The answer is then an error that says how many it noted and how many it did not. Correct the cause and run the command again.

The agent keeps what you say in `/yuneta/agent/keys/.copies/`, next to the keys. Do not delete that directory.

If the keys are lost, put each file back in its place before the yuno starts, as the user `yuneta`. Only its owner can have access to it. The agent sees it
by itself. If the node still has a file with that name, do not replace it: the copy can be older. Compare the two first, as in
[Recover from a fault](#encrypt-store-recover):

```bash
install -m 0600 /media/usb/mydb.keys /yuneta/agent/keys/mydb.keys
ycommand -c 'list-store-keys'                   # the same fingerprint as before
```

When the store has groups, put their files back too:

```bash
install -d -m 0700 /yuneta/agent/keys/mydb.groups
install -m 0600 /media/usb/mydb.groups/*.keys /yuneta/agent/keys/mydb.groups/
ycommand -c 'list-store-keys name=mydb'         # a row for each group
```

## What is encrypted and what is not

In an encrypted store, the content of each new record is encrypted, in all its topics. You do not choose the
topics of a treedb: `keys_file` encrypts all of them, and the files of its `file` columns too
([below](#encryption-files)). For one value that not even the server
reads, there is the `e2e` column.

These stay in clear:

- The `id` of each node of a treedb, and the key of each record.
- The date and the size of each record.
- The names of the topics and of the columns.
- The size, the type and the sha256 of each file of a `file` column. They are the name and the length of its file on the disk.
- The records and the files that were written before the store had keys.
- The unpacked tools of `program_runner`, and the output of its runs.
- The persistent attributes of a yuno, which are in files of its realm. The secret ones have [a setting of their own](#encryption-secrets), and the others
  are always in clear.
- The queues of [`mqtt_tui`](utilities/mqtt_tui.md), which takes no keys.
- The logs and the configurations.

The keys protect what leaves the node: a disk, a backup, an archive. They do not protect the
store from who has a shell of the user `yuneta` in that node, because that user reads the files
of keys. The traffic between nodes has its own protection, [TLS](guide/guide_tls.md).

(encryption-files)=
### The files of a treedb

A photo or a document of a `file` column is a file in the directory `.blobs` of the store. In a store with keys, each new
file is encrypted (7.46.0+), with the keys of its store, and its name ends in `.enc`. There is nothing to configure.

- The files of before stay in clear, and the yuno reads the two. This command lists the ones in clear. The path is the one of the store in
  `encryption-status`. A name that ends in `.tmp` is a file that a stop left half written, and the yuno deletes it:

  ```bash
  find /yuneta/store/myapp/mydb/.blobs -type f ! -name '*.enc' ! -name '*.tmp'
  ```

- To encrypt one of them, delete its asset and upload the file again. The same bytes over a good file do not write it again.
- The yuno does not give a file whose bytes changed in the disk, encrypted or in clear (7.46.0+). A web server that reads a file in clear by
  itself does not see it. The log says *"The bytes of the file are not the ones of
  its asset"*, or that it cannot be decrypted. Upload the same file again to repair it. The good file has the name of a new one, so
  the repair of a file in clear is encrypted. A client that looks for the asset first, and sends no bytes because it is there, repairs nothing.
- If the yuno cannot read the file that is there (an error of the disk, too many open files), it refuses the upload and changes nothing.
- A web server cannot decrypt a file. So [`get-asset`](#gclass-c-assets) answers the bytes of an encrypted file, also when
  `public_url` and `sign_secret` are set. A large file then takes memory in the yuno, and it is slower than an URL.
- The time that it takes: in a machine of 2021, a file of 32 MB is written in 127 ms encrypted and in 111 ms in clear. It is read in 25 ms encrypted
  and in 36 ms in clear, because the yuno looks at the sha256 of a file in clear. While it does it, the yuno does nothing else.
- The name of a file is the sha256 of its bytes. Who has a copy of a document can see that it is in the store.
- An SDK older than 7.46.0 answers that an encrypted file has no bytes on disk. An SDK from 7.36.0 to 7.45.x writes its new files in
  clear in a store with keys, and does not say it. So update every yuno that writes the store before you put the keys. If one wrote files in
  clear, the command above lists them.

Two things must stay out of the backups: `/yuneta/agent/keys` of a node, in the backup of its stores, and
`/yuneta/agent/keys` of a holder, in any place where the backups of the nodes go. Who has the two opens
everything.

## Who can do each thing

On a [closed leaf](#yuneta-agent-closed-leaf), each command asks for a role:

| Role | Commands |
|---|---|
| `agent-read` | `encryption-status`, `list-store-keys`, `list-key-holders`, `list-held-keys` |
| `agent-deploy` | The commands that make, change, delete, export and import the keys of the node, `node-wrap-key`, `add-key-holder`, `delete-key-holder` and `confirm-store-key-copy` |
| `root` only | `export-held-key` and `delete-held-key`, because they act on the keys of other nodes |

In an agent that is not closed there are no roles, and every user that enters it can run all of them. That is why
`to_do` says it in a holder.

Each change, export and import leaves a line in the log of the agent, with the name of the keys and never a key. The line
of an export has the fingerprint of its receiver too. An export or a delete of the keys of another node is a WARNING.

## How the copies work

- The node sends each file of keys when it is made, when it changes, and once a day. The holder opens the copy
  that it has each time, and says so. A copy that its holder did not confirm in the last three days is not `safe`,
  and the alert starts. In the meantime `why` of the holder and `to_do` say that it does not answer.
- A copy travels encrypted for the holder, with a method that resists a quantum computer (X25519 and ML-KEM-768
  together, then AES-256-GCM). The control center cannot open it.
- The holder writes the copies as they come, wrapped, in `/yuneta/agent/keys/.held/<node_id>/`. The key that
  opens them is `/yuneta/agent/keys/.wrap/node.private`. If that file is lost, its copies cannot be opened. Then run
  `node-wrap-key` in the holder, and `delete-key-holder` and `add-key-holder` in each node, with the new public key.
- The holder knows which node sends a copy because the control center knows the node by its key. A node cannot write in the
  copies of another one.
- `safe` means that the last keys have a copy that a holder of now confirmed in the last three days, or a copy
  in a place that a person confirmed. A copy in a node that is not a holder any more is in the list, but does not
  count. Another node with the name of the old holder does not make it count again.
- The copies go one at a time, and the agent works as always during that time. On a development machine, with the three programs in it, the
  first copies of 3000 groups took 43 seconds. A slow node or a slow link takes longer.
- The agent reads each file of keys one time, and then only the ones that change. On the same machine, 30000 files took 2.4 seconds at the start
  of the agent, 0.2 seconds in each look after it, and 93 MB of memory.
- The agent watches the directory of the keys. If it cannot, it looks at the directory each 5 minutes.
- A file of keys that the agent cannot read now (a link to a disk that is not mounted, a permission) stays as it was in the list: it is not
  a file that was deleted. No copy of it goes until the agent reads it. The copies of the other files go as always. The log says it one time, *"Cannot read files of keys of
  the stores: no copy of them goes until they are read"*, with the first path and how many they are. `to_do` says it too.
- If the directory of the keys is where a disk is mounted, and the disk is not mounted, the agent sees an empty directory. It lists the keys
  in `deleted_keys` with `lost` true, and `to_do` says that nobody deleted them. Mount the disk. With the files back, the agent
  takes the keys as before. An agent that starts before the disk is mounted reads what it knows of the copies when the disk is there.
  After you mount the disk, run `encryption-status`: nothing tells the agent of a mount, and this command looks at the directory. The log
  says *"The directory of the keys of the stores is another one"*. The agent does not know then what you confirmed while the disk was not there. In a holder with its disk not
  mounted, the copies that come are written under it, and the node sends them again in the next day.
- A file of keys that changed and that the agent cannot read has an empty `fingerprint` in `encryption-status`, and it is not `safe`: nobody
  knows which keys it has now.
- The holder keeps the copies of every node that its control center accepted, 20000 for each node at most. Each rotation of a
  key adds one. A copy of a few versions of a key takes some 2 KB of disk, and none takes more than 64 KB.
- The name of the keys of a store is of `[A-Za-z0-9._-]`, 100 characters at most, and it does not start with a dot. A file with another name has no
  copy, because no command can give it back. `to_do` says it, also for the name of a group.
- `used_by` has the yunos that name the file in their configuration, and the ones that said that they use it. Two paths of the same
  file are the same keys, for example through a link.

## What it does not do

- `encryption-status` shows the stores that a yuno opens to write. A replica, which only reads, is not in
  the list.
- The node believes the answer of its control center. A control center in the wrong hands cannot open
  the keys, but it can say that a copy is there when it is not. To be sure, look at `list-held-keys` in the holder.
- The agent does not send `reload-keys` to the yunos after a rotation. `to_do` says which ones need it.
- The last keys go to the holder some seconds after somebody makes them. If the disk of the node is lost in
  those seconds, the records written with them are lost too.
- `export-held-key` gives one file of keys each time.
