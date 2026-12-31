# Auth GClasses

Authentication, authorization, and OAuth 2.

**Source:** `kernel/c/root-linux/src/c_authz.c`, `c_auth_bff.c`,
`c_idp_keycloak.c`, `c_task_authenticate.c`

---

(gclass-c-authz)=
## C_AUTHZ

Authorization manager. It maintains a JSON Web Key Set (JWKS), verifies
JWT tokens, and manages users and their access rules.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |

### Commands

| Command | Description |
|---------|-------------|
| `list-jwk` / `add-jwk` / `remove-jwk` | Manage JSON Web Keys: list the running set, or change it until the yuno restarts. The persistent set is the config's (`Authz.jwks`). |
| `users` / `create-user` / `update-user` / `enable-user` / `disable-user` / `delete-user` | User management. A `role` given to `create-user` / `update-user` is a ref `roles^<role id>^users` to a role that exists. Anything else is refused before the user is written (*"Role does not exist"*, *"Bad role ref, expected roles^ROLE^users"*), and the user keeps the roles it had. A `role` given to `update-user` REPLACES all the roles of the user. To add one and keep the others, use `link-nodes` of `treedb_authzs`: `parent_ref=roles^<role id>^users child_ref=users^<username>`. Example: `ycommand -c 'command-yuno id=<id> service=authz command=update-user username=ana@example.com role=roles^operator^users'`. On a replica every write is refused (*"READ-ONLY replica"*), the commands AND the events: `EV_ADD_USER` and `EV_IDP_USER_CREATED` return `-1` and log *"READ-ONLY replica, the users store cannot be written here"* (after 7.25.3). |
| `enable-user` / `disable-user` / `set-max-sessions` | Write ONE column of the user -- `disabled`, or `max_sessions` -- and nothing else. `disable-user` also drops the user's live sessions, and `set-max-sessions` without `username` sets the service default `max_sessions_per_user`. Until 7.25.4 they wrote back the whole view they had read, whose hidden `credentials` is a `null` mask, and so ERASED the user's local password. Example: `ycommand -c 'command-yuno id=<id> service=authz command=set-max-sessions username=ana@example.com max_sessions=3'`. |
| `accesses` | List access rules. A `filter` that reads a column flagged `hidden` (`jwt_payload` here, `credentials` in `users`) is refused, `-1` *"\<role^name>: The filter reads a hidden column of topic 'users_accesses': 'jwt_payload'"*, with the WARNING *"filter on a hidden column, refused"*: `accesses filter={"jwt_payload":{"email":"alice@example.com"}}`. It matched by equality what the list masks. The same in `users` and `roles`. |

**Every command from a peer asks a permission of the users treedb**
(`treedb_authzs`), whatever `enable_command_authz` says: `read` to list,
`create` / `update` / `delete` to manage users (`create-user` with a `role`
asks `update` too, as `link-nodes` does), `update` for the JWKs,
`set-max-sessions` and `check-user-pwd`. Without it the answer is `-403`. Up
to 7.25.21 they were `SDF_AUTHZ_X` only, which does nothing while the gate is
off: any user the entry gate let in managed users and the trusted signing keys.
`tests/c/command_delete_user`, case 12.

**Every comment starts with the yuno that answers** (new after 7.25.4. In
7.25.4 "User enabled: x", "Set max_sessions: ..." and "User not found" did not):
`command-yuno id=<id> service=authz command=enable-user username=pepe@example.com`
answers `0: <role^name>: User enabled: pepe@example.com`, and an unknown user
`-1: <role^name>: User not found: 'nobody@example.com'`. A failure says its
own cause and points at the log, for example `<role^name>: cannot hash the password of
user 'pepe@example.com' (see the log)`: `create-user`, `update-user` and
`set-user-pwd` answered `gobj_log_last_message()`, the process-global buffer of
the last ERROR of anybody. The test walks C_AUTHZ's command table
(`tests/c/command_delete_user`, case 11).

**The `hashIterations` of a password are 1 to 2000000**, and 0 is the
default (the attribute `hashIterations`, 27500). `create-user`,
`update-user` and `set-user-pwd` refuse another number, and so does a login
against a stored credential that holds one:

```text
ycommand> command-yuno id=<id> service=authz command=set-user-pwd username=pepe@example.com password=... hashIterations=-1
-1: <role^name>: cannot hash the password of user 'pepe@example.com' (see the log)
```

with the ERROR *"PBKDF2 iterations out of range"*, and the user keeps the
password he had. Up to 7.33.0 the OpenSSL build answered `0` and saved a
hash that nobody was able to match (the failure of the PBKDF2 was overwritten), the
mbedTLS build ran 4294967295 rounds, and a number over 2147483647 was cut
(4294967297 gave a hash of ONE round). `tests/c/authz_login`, case 17.

The maximum is there because the rounds run inside the loop of the yuno,
which does nothing else meanwhile (about 0.4 s per million rounds of sha512
on a desktop core): 2000000 is above what is recommended for any digest
(OWASP: 210000 for sha512, 600000 for sha256, 1300000 for sha1). Up to
7.33.0 the maximum was 2147483647: a credential stored with it (by
`set-user-pwd`, or written in `treedb_authzs`) kept the yuno busy for
minutes at each login of that user.

```text
ycommand> command-yuno id=<id> service=authz command=set-user-pwd username=pepe@example.com password=... hashIterations=600000
0: ...
ycommand> command-yuno id=<id> service=authz command=set-user-pwd username=pepe@example.com password=... hashIterations=2000001
-1: <role^name>: cannot hash the password of user 'pepe@example.com' (see the log)
```

A credential imported with more than 2000000 rounds no longer logs in
(ERROR *"PBKDF2 iterations out of range"*, with `iterations` and `max`):
set the password again. `tests/c/authz_login`, case 18.

When a command gives no `hashIterations` or no `algorithm`, it takes the
attribute of the service. An empty attribute `algorithm` is `sha512`. Up to
7.44.5 a command always took 27500 and `sha256`:

```json
"global": {
    "Authz.hashIterations": 210000,
    "Authz.algorithm": "sha512"
}
```

A login checks at most four `credentials` of a user (7.45.0+). Each one
costs a hash, and the commands write only one. If a user has more, the login
checks the first four and logs an ERROR. A stored credential that is not
base64 matches no password and logs an ERROR.

Two limits of the passwords are known and stay as they are:

- A login of a user that does not exist answers sooner than a login with a bad
  password, because no hash is computed. A peer can use the difference to learn
  if a name exists. To hash for unknown names too lets a peer with no user spend
  the time of the yuno. The brake on failed logins limits both.
- A change of password does not close the open sessions of the user. To close
  them, run `disable-user` and then `enable-user`.

**`master` is configuration, default `false`, never set by the service.** With
an empty `tranger_path` the path is built from `authz_service` (or the yuno
role), the realm and `authz_tenant`. Only a master creates the directory. A
yuno that owns its users says so -- the agent, in its `main.c`:

```
'global': {
    'Authz.master': true,
    'Authz.authz_service': 'agent'
}
```

Without it, a store that does not exist gives *"No authz db, authz only to
local access"* and no treedb, and a store another yuno owns is opened as a
READ-ONLY replica.

`with_link_events` (`SDF_RD`, default `1`, new in 7.26.0) is copied to the
`C_NODE` of `treedb_authzs`: a link of a user to a role publishes
`EV_TREEDB_NODE_LINKED`, not the role's `EV_TREEDB_NODE_UPDATED`. A yuno
whose **v1** SPA edits `treedb_authzs` turns it off in its config:

```json
{"name": "authz", "gclass": "C_AUTHZ", "kw": {"with_link_events": false}}
```

(authz-jwks)=
### The login keys (`jwks`)

`jwks` holds the public keys (JWK) that verify login tokens. The `kid` of each
key is the **issuer** of its tokens: a token verifies only with a key whose
`kid` is the token's `iss`. Set `jwks` in the config only (`SDF_RD`).
`add-jwk` and `remove-jwk` change the running set until the yuno restarts.

Example: the key of a Keycloak realm. The `kid` is the realm's issuer URL,
not the `kid` that Keycloak gives the key. `n` is the RSA modulus (base64url).
[`keycloak_pkey_to_jwks`](../../utilities/keycloak_pkey_to_jwks.md) writes
the entry from the realm's public key.

```json
"global": {
    "Authz.jwks": [
        {
            "kid": "https://auth.example.com/realms/example",
            "kty": "RSA",
            "alg": "RS256",
            "use": "sig",
            "e": "AQAB",
            "n": "<base64url modulus of the realm's public key>"
        }
    ]
}
```

**A `kid` of `*` is refused** (new in 7.30.18). In 7.0.0 `*` was a
wildcard for any issuer. Since 7.2.0 a token must have `iss` equal to the
`kid`, so a `*` key verified no token, and nothing said so. Now:

- a `*` key in the config is not loaded. `C_AUTHZ` logs ONE ERROR, *"A jwks
  key with kid '*' is not allowed: its kid must be the issuer (iss) of the
  tokens it validates"*. The other keys load.
- `add-jwk kid=*` answers `-1` with the same text, and adds nothing.
- `remove-jwk kid=*` answers `-1`, *"... it was never loaded, nothing to
  remove"*, and logs nothing (up to 7.30.18 it answered `0` "deleted" and
  logged three ERRORs, one with a stack).

Give one key for each issuer, with the issuer as its `kid`.
`assertion_jwks` refuses `*` too. `tests/c/authz_login` (cases 11 to 13).

**A rotation keeps two keys of one issuer**: two entries with the same
`kid`, each verifying the tokens signed with it. `remove-jwk` of that `kid`
removes ALL of them, answers `0` with *"... deleted (2 keys) ..."*, and its
`data` is the list of the records removed (one record, as before, when the
kid had one key). Up to 7.30.18 only the first went, and the other key went
on validating tokens until the yuno restarted. `tests/c/authz_login` (case
14).

```bash
ycommand -c 'command-yuno id=<id> service=authz command=remove-jwk kid=https://auth.example.com/realms/example'
```

(authz-keep-periods)=
### Bound the login history (`keep_periods`)

A master `C_AUTHZ` writes a record of each login with a token and of each logout in
`users_accesses`, in files of one year. By default it keeps them for ever. In a yuno with
many clients, that topic is the biggest one of its store. `keep_periods` (7.45.0+) keeps the
last years and the current one:

```json
"global": {
    "Authz.master": true,
    "Authz.keep_periods": {"users_accesses": 5}
}
```

On 2026-12-30 the logins of 2021 to 2026 stay, and the older ones are deleted. With
`"Authz.archive_directory": "/yuneta/store/archive"` they are archived there and not deleted.

- The last year with logins of each user always stays, also for a user that left.
- The logins that a snapshot of the treedb holds stay, until you remove the snapshot.
- No other topic of the store can be named: the others are not a history.
- Only the configuration can set the two attributes, and only the master of the store
  works. A replica hears it.

They are the attributes of the same name of its
[`C_TRANGER`](#c-tranger-keep-periods). To see the work:

```bash
ycommand -c 'command-yuno id=<id> service=tranger_authz command=retention-info'
```

(authz-keys-file)=
### Encrypt the users and the logins (`keys_file`)

With `keys_file` (7.46.0+) the records of the authzs store are encrypted: the users, the roles and the
login history. It is the [`keys_file`](#c-tranger-keys-file) of its `C_TRANGER`. The default is empty, a plain store.
Make the file first, with the agent:

```bash
ycommand -c 'create-store-key name=users'
```

```json
"global": {
    "Authz.master": true,
    "Authz.keys_file": "/yuneta/agent/keys/users.keys"
}
```

- Every yuno that opens the same store needs the setting: the master, and each yuno that only reads it (`Authz.master` `false`). Update
  them all to 7.46.0 or later first. Then restart the ones that only read, and the master last.
- After `rotate-store-key`, send `reload-keys` to the service `tranger_authz` of the master. Each yuno that only reads takes the new key
  by itself:

  ```bash
  ycommand -c 'command-yuno id=<master> service=tranger_authz command=reload-keys'
  ```
- When the file is not there, or it is an old copy that does not have all the versions of the key, the store does not open. A user or a role whose last record is not
  read is not there, and nobody knows what it was denied. The same happens with an empty `keys_file` when the store has encrypted records of before. By default the yuno exits with code 0. With
  `on_critical_error` `0` it goes on in [the local access only mode](#authz-local-access). The ERROR is
  *"The authz db cannot be opened, authz only to local access"*, with the `cause` *"it is encrypted, and its keys do not read
  all of it (keys_file)"*. See [how to open it again](#authz-store-closed).
- The `id` of each user (its name or its email) stays in clear, because it is the key of its record.

`tests/c/c_stores_keys_file` (`authz`).

(authz-replica-keys)=
#### A yuno that only reads, and cannot read a change

A yuno with `Authz.master` `false` follows the store of its master. If it cannot read a change, its memory is not what the master has. The
record can be damaged, a read of the disk can fail, or its file of keys does not have the version of that record. The store can be plain or
encrypted. That change can be a permission taken away, or a user disabled. So the yuno does this:

1. It logs the ERROR *"A change of the master of the authz db cannot be read: its sessions are dropped and the db is loaded again"*, with the
   `topic_name` and the `key`.
2. It drops all its sessions.
3. It loads the store again, as at its start. A user whose last record is not read is not there, and cannot log in.
4. If the keys still do not read all of the store, or [the last record of a role is not read](#authz-role-not-read), it does what
   `on_critical_error` says. The yuno exits, or it goes on in [the local access only mode](#authz-local-access).
5. In that mode it tries to open the store again after 5 seconds. Each wait is twice the last one, up to one hour. The log says each cause one
   time, not at each try. When the store opens, it logs the INFO *"The authz db is open again: the users of the master can log in"*.

It tries again also when the directory of the store is not there any more, for example with a disk that is not mounted. A yuno whose directory was
never there has no store, and does not look for it.

The login history (`users_accesses`) gives no permission. If a record of it cannot be read, the ERROR of the record is in the log and nobody is
dropped.

A yuno with `Authz.master` `true` whose store another process has open gets it only to read, with the WARNING *"Open as not master,
__timeranger2__.json locked"*. Then it does all of this too, until its next start. A master does not try again. When its store is good, start the
yuno again.

For example, an agent22 with another file of keys than its main agent goes on with the commands of `yuneta` only. Give it the
good file. It opens the store by itself, or at once with a restart:

```bash
ycommand -c 'command-agent service=tranger_authz command=cipher-info'      # "fingerprint" of the main agent
sudo systemctl restart yuneta_agent22
```

Up to 7.45.0 such a yuno did not say more than the CRITICAL of the record, and the user kept its sessions and its roles in it.

`tests/c/authz_sessions` (`test_authz_replica`, `test_authz_replica_keys`, `test_authz_replica_taken`).

(authz-role-not-read)=
#### A role that cannot be read

A role can deny permissions, with a `deny` in its record. If the last record of a role is damaged, the yuno does not know what
the role denies. It does not know who has it as a child of another role either. So the store does not open (7.46.0+), in a master and in a
yuno that only reads. The ERROR is *"The authz db cannot be opened, authz only to local access"*, with the `cause` *"the last record of a role
is not read, and what it denies is not known"*. Up to 7.45.0 the role was not there, and its users had what it denied.

A user whose last record is damaged does not close the store. That user is not there, and cannot log in.

`tests/c/authz_sessions` (`test_authz_master_role`, `test_authz_master_role_deleted`).

(authz-store-closed)=
#### How to open a store that is closed

1. Look at the log. The CRITICAL before the ERROR names the `topic` and the `key` of the record, and the `cause`.
2. If the `cause` is a key that is lacking, put back the file of `keys_file`. `cipher-info` says which versions of the key the store needs
   and has not, in `versions_lacking`.
3. If the record is damaged, stop the yuno. Then take the directory of that key out of the store, or put the one of a backup in its place. The
   store is the `path` of the ERROR. This example is for the role `operator` of the main agent:

   ```bash
   sudo systemctl stop yuneta_agent
   mv /yuneta/store/yuneta_agent/agent/agent.example.com/authzs/roles/keys/operator /yuneta/operator.damaged
   sudo systemctl start yuneta_agent
   ```

4. With the directory out, the role does not exist. Make it again with its permissions, and give it to its users again.

A record that is damaged in the number of its key looks like one of a version that is lacking. If the version in `versions_lacking` never
existed, use step 3.

(authz-store-full)=
### A store that refuses the login history (`on_critical_error`)

A master `C_AUTHZ` writes a record of each login with a token and of each
logout in its store (`users_accesses`). `on_critical_error` is the
`on_critical_error` of that store (its `C_TRANGER`):

| Value | A write the store refuses (a full disk, an I/O error) |
|---|---|
| `2` (`LOG_OPT_EXIT_ZERO`, the default) | The yuno exits with code 0 (its watcher does not launch it again), as always. A yuno whose store is its role ends on a full disk. A second master of the same store also stays down. |
| `0` | The yuno goes on. Its users and keys are in memory, so logins go on. The login history is best-effort. ONE ERROR when the store refuses a record, *"Login history cannot be saved: logins go on without it, tried again from 1 s up to each 60 s"*. The records in between are not written (each refused write is a CRITICAL of timeranger2). One INFO when a record is saved again, *"Login history saved again"* (with `not_saved`). |

The agent sets `0` (its login history is secondary for it, and a dead agent is
reachable only over SSH). Set it in the config only:

```json
"global": {
    "Authz.master": true,
    "Authz.on_critical_error": 0
}
```

Up to 7.30.18 it was `LOG_OPT_EXIT_ZERO`, fixed: a login with a token on a
full disk exited every yuno where `C_AUTHZ` is master, the agent included.
`tests/c/authz_login` (`test_authz_store_full`, and `_exit` for the
default).

The same value decides what happens when the store is there and does not
open at start up: its `__timeranger2__.json` corrupt, or empty or missing in
a replica (`master` false, because only a master makes one again).

| Value | The store does not open at start up |
|---|---|
| `2` (the default) | The yuno exits with code 0, as always. A corrupt or empty `__timeranger2__.json` exits in timeranger2 (*"Cannot load json file, bad json"*). A missing one in a replica exits with the line of `C_AUTHZ`, *"The authz db cannot be opened, authz only to local access"*, its `"exiting"` field `"0"`. |
| `0` | The yuno goes on in [the local access only mode](#authz-local-access), as a `C_AUTHZ` without its store directory: ONE ERROR, *"The authz db cannot be opened, authz only to local access"*. |

For example, the agent, with its store's `__timeranger2__.json` corrupt:

```json
"global": {
    "Authz.master": true,
    "Authz.authz_service": "agent",
    "Authz.on_critical_error": 0
}
```

stays up: it opens its own treedb, listens on its ports, and `ycommand` from
the node (`yuneta` from `127.0.0.1`) runs every command. An agent22 that
replicates that store (`"Authz.master": false`, the same `authz_service`)
stays up too, and runs the commands its controlcenter forwards (it verifies
their operator assertions with `assertion_jwks`), except the ones that ask a
permission (a console, a treedb operation) for an operator that is not
`yuneta`: those are refused, as in [the local access only
mode](#authz-local-access). Up to 7.30.19 `C_AUTHZ` gave
its `C_NODE` a fixed `exit_on_error` of `LOG_OPT_EXIT_ZERO`, so the yuno
exited with code 0 (*"tranger NULL"*) whatever `on_critical_error` said. In
7.30.20 `C_AUTHZ` stayed up, but the agent exited at its own `open-treedb`
(*"No permission to 'open-close' in service 'treedbs'"*), and agent22
refused every forwarded command (*"The assertion of the operator is refused:
No OAuth2 Issuer found"*). `tests/c/authz_login`
(`test_authz_store_corrupt`, `test_authz_store_empty_replica`,
`test_authz_store_missing_replica`, and `_exit` for the default of each).

(authz-local-access)=
### Local access only

A `C_AUTHZ` without its users treedb runs in the *local access only* mode.
It has no treedb in four cases:

- its store directory does not exist: ONE WARNING, *"No authz db, authz only
  to local access"*. For example `emailsender`: it creates a `C_AUTHZ`, is
  not the master of a store, and no store of its role is on the node.
- its store is there and does not open, with `on_critical_error` `0` (see
  above).
- its store is encrypted and its keys do not read all of it, with
  `on_critical_error` `0` (see [`keys_file`](#authz-keys-file)).
- the last record of a role cannot be read, with `on_critical_error` `0`
  (see [A role that cannot be read](#authz-role-not-read)).

A yuno that only reads the store (`Authz.master` `false`) tries to open it
again, in the last three cases, after 5 seconds and up to each hour (7.46.0+). A
master does not: restart it.

What the mode does:

| Question | Answer |
|---|---|
| A login of `yuneta` with no token, from `127.0.0.*` (or `allowed_ips`) | In. |
| A login with a token | Refused, *"Authentication failed: Invalid token"*. No `jwks` key is loaded: the mode validates no login token. |
| An operator assertion (`verify_jwt` with an audience, from a controlcenter's request) | Verified with the keys of `assertion_jwks`, as with the store. They are config keys: loaded whether the store opens or not (7.30.21+). |
| A permission (`gobj_user_has_authz()`) of `yuneta` | Every permission (7.30.21+). |
| A permission of the yuno itself: an internal call, no `__username__` nor `__md_iev__` in its kw, from a gobj with no user of its own | Every permission (7.30.21+). The agent's own `open-treedb` at start up is asked as `yuneta` (the `__username__` of the agent's gobj), and opens. |
| A permission of any other user (an operator of an assertion, a `service_principal`), or of a peer's event with no user | Refused, with ONE WARNING for each question: *"Authz only to local access: only yuneta has permissions"* (with `username`, `service` and `authz`). An assertion whose `sub` is `yuneta` (an operator who entered the controlcenter from the local IP of its host) is `yuneta`: every permission. |
| The user commands (`users`, `create-user`, `add-jwk`, ...) | *"no users treedb in this yuno"*. |

The user asked about is the `__username__` of the kw, else the one of the
gobj that asks (`src`), as with the store.

A yuno that creates no `C_AUTHZ` (`logcenter`, `auth_bff`, `sgateway`) is
not in this mode: it has no authz at all. A permission question there is
refused, to `yuneta` too, with one WARNING that says who asked for what:

```text
WARNING: {..., "msgset": "Auth", "msg": "No gclass authz found: this yuno has no C_AUTHZ, permission denied", "username": "pepe@example.com", "service": "C_YUNO^webstats", "authz": "read"}
```

For example, the question a `C_TREEDB` command asks, from inside the yuno and
from a peer:

```c
/*  the yuno itself: allowed  */
gobj_user_has_authz(gobj_treedbs, "open-close", json_object(), gobj);

/*  a peer's command, its user set by the entry gate: allowed for yuneta only  */
gobj_user_has_authz(gobj_treedbs, "open-close",
    json_pack("{s:s}", "__username__", "yuneta"), gobj);
```

Up to 7.30.20 every permission was asked to the treedb that was not there:
each one was refused, with an ERROR with a stack (*"hgobj NULL or
DESTROYED"*) and a WARNING *"User not found"*, and the assertion keys were
loaded only with the store open. `tests/c/authz_login`
(`test_authz_store_no_directory` and the three stores above: cases 4 to 8).

(authz-trust-peer-ip)=
### A login by the peer's address, and a proxy (`trust_peer_ip`)

A peer with no token and no password logs in by its **address** alone:

- from `127.0.0.*`, as the local user `yuneta`, with its real roles. The
  seed of every yuno gives `yuneta` the `root` role, so this is a superuser
  that reaches every service of the yuno, `__yuno__` included. This is how
  `ycommand` logs in to the agent of its own node.
- from an address of the yuno's `allowed_ips` (`add-allowed-ip`), as the
  user it names (`yuneta`, unless `allow_anonymous_in_localhost`).

**The trap: a proxy on the same host.** nginx (or any proxy) on the host of
a yuno, in front of its `C_IEVENT_SRV`, connects from `127.0.0.1`. Every
browser behind it then reaches the yuno from `127.0.0.1`, and one that sends
an identity card with no token and the user `yuneta` is `yuneta`, root, with
no login at all. A firewall does not help (the peer IS the local host), nor
does a denied address (it cuts the users with a token too), nor does deleting
`yuneta` (a seed record cannot be deleted).

A yuno behind such a proxy sets `trust_peer_ip` to `false`:

| Attribute | Default | Meaning |
|-----------|---------|---------|
| `trust_peer_ip` | `true` | A peer with no token and no password logs in by its address (`127.0.0.*`, `allowed_ips`). `false`: never. A token or a password is the only way in. Set in the config only (`SDF_RD`). |

```json
"global": {
    "Authz.trust_peer_ip": false
}
```

With it `false`, such a card is refused with a WARNING *"Without JWT/passw
the peer address is not trusted"* (`username`, `peername`), and the client
gets that comment. A token (the BFF cookie, or the `jwt` of the card) and a
password log in as before. The default stays `true`: the agents need it, and
so does any yuno that the CLI of its node reaches without a token. The
setting is per yuno, not per listener: all the logins of a yuno go through
its one `C_AUTHZ`. So a yuno behind a proxy whose local clients log in
without a token must give them one (or a password) before it turns the
setting off. Until then, a stopgap only: make the proxy connect from an
address out of `127.0.0.*`, nginx `proxy_bind 127.0.1.1;` in each `location`
it proxies to the yuno -- and keep that address out of `allowed_ips`.

`tests/c/authz_login` (`_no_peer_ip` with it `false`).

(authz-foreign-page)=
### A login by the peer's address, and the pages of a browser (`foreign_page`)

A browser is a program of the local host too. A page of any web can open a
websocket to `ws://127.0.0.1:1991` from the machine that shows it, and the
yuno sees the address `127.0.0.1`. So the address of a browser says nothing
about who wrote the page.

A browser always sends the `Origin` of the page in the upgrade.
`C_IEVENT_SRV` reads it, and writes the result in its attribute
`foreign_page`. When it is true, `C_AUTHZ` refuses a card with no token and
no password, from `127.0.0.*` and from an address of `allowed_ips`. The
refusal is a WARNING *"Without JWT/passw the page of a browser is not trusted
by its address"* with the `origin` and the `host`, and the client gets that
comment. A token (the `jwt` of the card, or the cookie) and a password log in
as before.

| `Origin` of the upgrade | `allowed_origins` | `foreign_page` |
|---|---|---|
| None, or one with no scheme (a yuno, `ycommand`) | Any | `false` |
| One of the list | A list | `false` |
| Not in the list | A list | `true` |
| `http://localhost:5174`, to `ws://localhost:1991` | Empty | `false` |
| `https://www.example.com`, to `ws://127.0.0.1:1991` | Empty | `true` |
| `null` | Any | `true` |

With no list, only a page of the same machine logs in by its address: the
`Host` of the upgrade is `localhost`, `127.0.0.*` or `[::1]`, and the page has
that same host. An `Origin` equal to the `Host` is not enough. A
page can make its own name resolve to `127.0.0.1` (DNS rebinding), and then
both are equal.

To let the page of another host log in by its address, name its origin in the
configuration of the yuno:

```json
"yuno": {
    "allowed_origins": ["https://console.example.com"]
}
```

:::{warning}
One list gives two permissions. A page of a listed origin can use the cookie
of its upgrade, and it can also log in as `yuneta` with no token from the
machine that shows it. So a script injected in that SPA gets both. If the
yuno needs the list only for the cookie, set `"Authz.trust_peer_ip": false`.
Then no address logs in without a token. Do not set it in an agent: its local
tools log in by the address.
:::

Up to 7.34.57 a page of any web logged in as `yuneta`, `root`, in the agent of
the machine that showed it. Firefox opened that websocket. Chromium stopped it.

`tests/c/authz_login` (case 19) and `tests/c/c_ievent_srv_cookie_origin`.

**What a refused login writes.** A token that does not verify gives the
WARNING *"Authentication failed: Invalid token"* with its `status`, and the
token only as `jwt_sha256` (the first 16 hex characters of its sha256) and
`jwt_length`: never the token itself. Up to 7.30.14 the whole token was in
the line, so a token good elsewhere that reached the wrong port ended in the
log. A token with no `email` or no `email_verified` is refused with a
WARNING (*"Username must be an email address"*, *"Email not verified"*).
Up to 7.30.14 the reader logged an ERROR first. So is a token with no `iss`:
the key checks the `iss` claim, and the `status` is *"Invalid 'iss' claim"*.
The claims of a token whose `exp`, `nbf`, `iss`, `sub` or `aud` fails are not
traced either: libjwt traced them all, unverified, before the signature was
checked. It traces which claims failed (`failed_claims=0x...`) now. When more
than one fails, the `status` names them, never their values:

```text
"msg": "Authentication failed: Invalid token", "status": "Failed claims: exp, nbf",
"jwt_sha256": "3f2a9c0e1b7d4a55", "jwt_length": 412
```

Up to 7.30.14 that `status` was *"What JWT_CLAIM_???"*.

---


### The sessions of a user (`__sessions`)

Every login that `C_AUTHZ` lets in (with a users store) is one **session**:
an entry of the `__sessions` of its user, kept in memory only. A session is
one CONNECTION. Its id is a uuid made at the login, written in the
`__session_id__` of the channel that logged in (`C_IEVENT_SRV`,
`C_PROT_MQTT2`), answered as `session_id`, and published in the `session` of
`EV_AUTHZ_USER_LOGIN`:

```json
"__sessions": {
    "48d81f30-ead2-4368-9834-cef82bf60bc0": {
        "id": "48d81f30-ead2-4368-9834-cef82bf60bc0",
        "channel_gobj": 343148672,
        "sid": "aa4fb7ce-2c11-4e7f-8f4e-0d1c6f3b9a55"
    }
}
```

`sid` is the session of the identity provider, the `sid` of the login token
(`session_state` when the token has no `sid`). A login with a token that has
neither has an empty `sid`, and a login without a token has no `sid`. Two
tabs of a browser, a reconnection or a copied token are several entries with
one `sid`.

`disable-user`, `delete-user` and `EV_REJECT_USER` walk these entries, and
each one names a channel: every connection of the user is dropped.

`max_sessions` (of the user, else `max_sessions_per_user`) counts sessions of
the identity provider, not connections. The entries with one `sid` are one
session (the tabs of a browser, the agents that share one token), the
entries with an empty `sid` are one session, and a login by password is a
session of its own. A new login does not count its own session. When the
user holds `max_sessions` other sessions, the oldest one goes with every
connection it holds: a WARNING, *"Drop session, max sessions reached"*,
and an `EV_DROP` for each of its connections. With `max_sessions` 2, three
tabs of one token stay connected, and the login of a third token drops the
connections of the first one.

```bash
ycommand -c 'command-yuno id=<yuno> service=authz command=set-max-sessions username=alice@example.com max_sessions=2'
ycommand -c 'command-yuno id=<yuno> service=authz command=disable-user username=alice@example.com'
```

Up to 7.33.0 the `sid` of the token was the id of the session, so the
connections of one token shared one entry: the close of any of them removed
it, and the others stayed in session where `disable-user`, `delete-user`
and `EV_REJECT_USER` did not reach them.

Each yuno holds its own sessions, also when it shares the store of users of
another yuno (`"Authz.master": false`). From 7.34.57 on, such a yuno follows
the store: when the master disables or deletes a user, the yuno drops the
sessions that it holds of that user, and it checks each request with the roles
of the moment. See
[A replica follows its master](#treedb-replica-follows).

### The brake of the password logins (`max_password_failures`)

A login by password (an identity card or an MQTT CONNECT with `username` and
`password`) is checked with a PBKDF2 inside the loop of the yuno: some 4.5 ms
of a 2.1 GHz core for the 27500 rounds of a password set with the defaults.
`C_AUTHZ` counts the failed ones of each **user from each address**, and
makes the next ones wait:

| Attribute | Default | Meaning |
|-----------|---------|---------|
| `max_password_failures` | `5` | Failed password logins of one user from one address that are checked with no wait between them. `0`: nothing is counted. |
| `password_failure_wait` | `1000` | Milliseconds of the wait the failure number `max_password_failures` starts. Each failure after it starts a wait twice as long. |
| `password_failure_max_wait` | `60000` | Milliseconds of the longest wait. The failures of a pair are forgotten ten times this after the last one. |
| `max_password_failure_records` | `10000` | Pairs (user, address) kept in memory, some 900 bytes each (9 MB when full). `0`: no limit. A full table forgets the pair whose last failure is the oldest. |

All four are set in the config only:

```json
"global": {
    "Authz.max_password_failures": 5,
    "Authz.password_failure_wait": 1000,
    "Authz.password_failure_max_wait": 60000,
    "Authz.max_password_failure_records": 10000
}
```

- Until a wait ends, a password login of that user from that address is
  refused and **not checked**, the right password too: `result` -1,
  *"Too many failed logins, try again later."* When the wait is over ONE
  login is checked. If it fails, the next wait starts.
- With the defaults a pair gets 5 checks, then one after 1, 2, 4, 8, 16 and
  32 s, then one a minute: some 70 in the first hour and 1440 a day.
- A login that passes forgets the failures of its pair.
- A name that is no user is counted as a user is.
- The address is the peer's without its port. An ipv6 is its /64.
- A login with a token, and the login by the peer's address
  (`trust_peer_ip`), are neither counted nor refused.

It is by user AND address so that who fails from one address does not keep
the user out from another one. Behind a proxy on the same host every peer has
the address of the proxy: there the failures of anybody make that user wait,
`password_failure_max_wait` at most after the last one.

Each wait is said once, and so is the first login refused in it (`Auth`,
WARNING):

```text
"msg": "Too many failed password logins of a user from an address: its next one is not checked until a wait ends",
"username": "DVES_USER", "peername": "203.0.113.7:51234", "failures": 5, "wait_ms": 1000, "not_checked": 0

"msg": "Password login refused and not checked: too many failed logins of this user from this address",
"username": "DVES_USER", "peername": "203.0.113.7:51240", "failures": 5, "wait_ms": 1000
```

`not_checked` is how many logins of the pair were refused in the wait before.
A device with a wrong password ends at one check a minute: after
`set-user-pwd`, it can take that long to log in. A full table is said at most
once a minute, *"Table of failed password logins full: the oldest failures
are forgotten"*.

What it does not stop: guesses of one user from many addresses, and the first
checks of many users. A name that is no user is answered without a PBKDF2, so
the time of the answer still tells it from a user with a password. And
`C_IEVENT_SRV` takes [one identity card per connection](#ievent-one-card).

(authz-deny-wins)=
### A deny against a grant (`deny_wins`)

A role grants its `permission` and the entries of its `permissions` list,
and an entry (or the role) with `"deny": true` denies instead. A `permission`
of `*` is every permission of the role's service. The grants
and the denies of ALL the roles of a user are weighed into one table, in
the order the roles are read, and by default the ORDER decides:

- for one permission the last entry weighed stays, so a grant after a deny
  lifts it (in one list, or in a role read later).
- between `*` and the permission asked, the first one weighed answers, so a
  role `*` with a deny of one permission still grants it.

| Attribute | Default | Meaning |
|-----------|---------|---------|
| `deny_wins` | `false` | `true`: a deny in whose scope the check falls, of the permission asked or of `*`, refuses it, whatever grant the user's roles hold and wherever it is. `false`: the order above, as up to 7.33.0. |

```json
"global": {
    "Authz.deny_wins": true
}
```

With it, this role is "everything but `delete`" (without it, it grants
`delete` too):

```json
{
    "id": "all-but-delete",
    "realm_id": "*",
    "service": "treedb_myapp",
    "permission": "*",
    "permissions": [
        {"permission": "delete", "deny": true}
    ]
}
```

With `deny_wins` false a check that is allowed over such a deny says it
(`Auth`, WARNING), at most once a minute, with the count of the ones not
written:

```text
"msg": "A deny of the user's roles is not applied: a grant weighed before or after it wins (see deny_wins)",
"username": "pepe@example.com", "service": "C_NODE^treedb_myapp", "authz": "delete", "suppressed": 0
```

Before setting it, read that WARNING in the logs: a user who holds a role
that denies and another that grants loses the permission with `deny_wins`.
A scoped deny (`parameters`) applies as before: unless the kw of the check
carries a key of its scope with a value out of it.
`tests/c/authz_scoped_permissions`.

### The client of a login token (`accepted_clients`)

New in 7.45.0. All the clients of a realm get tokens with the same issuer.
So the token that a user gave to one application of the realm also logs in to
the yunos of the others. The roles of the user in each yuno decide what that
session can do. `accepted_clients` decides which applications can bring the
user.

| Attribute | Default | Meaning |
|-----------|---------|---------|
| `accepted_clients` | `[]` | Clients of the identity provider whose login tokens open a session: a list, or a text for only one. The client of a token is its `azp`. Empty: any client of an issuer of `jwks`. |

Example: the SPA, and the client that `ycommand` uses (`-Z`):

```json
"global": {
    "Authz.accepted_clients": ["app.example.com", "cli.example.com"]
}
```

What the list does:

- A token of another client is refused. So is a token with no `azp`. The `aud`
  of the token is not asked: it says who the token is for, not who asked for
  it.
- A refusal is a WARNING *"Authentication failed: token of a client not
  accepted here"*, with the `azp` and the user, never the token. The client
  gets the comment *"The token is of a client not accepted here"* or *"The
  token does not say its client (azp)"*.
- The local method `verify_jwt` without an `audience` (a login token) refuses
  the same tokens, without a log.
- Only the login is checked. A login by password or by the address has no
  token, so the list does not apply to it.
- A value that is not a list or a text (a number, a dict) refuses every login
  token. The start of the yuno logs the ERROR *"accepted_clients is not a list
  of clients: no login token opens a session"*, and the client gets the comment
  *"The accepted clients are not well configured here"*.

Before you set it, find every client that logs in to the yuno: the SPA, the
CLI tools, and other yunos with a token. If you forget one, its users cannot
log in, and the WARNING says its `azp`.

### The age of a login token (`max_token_age`, 7.30.14+)

The identity provider decides how long its tokens live. A Keycloak access
token can live 20 days. `max_token_age` is Yuneta's own limit, whatever the
identity provider gives: a login token opens a session only if it was issued
(its `iat`) no more than `max_token_age` seconds ago.

| Attribute | Default | Meaning |
|-----------|---------|---------|
| `max_token_age` | `0` | Seconds a login token can have lived (`now - iat`) to open a session. `0`: no limit. With a limit, a token with no `iat` is refused. |
| `token_age_exempt_users` | `[]` | Users (the `email` of the token) whose token is not checked. Use it only for a token that cannot be renewed. |

Example: one hour, and the shared token of the agents of before 7.30.10,
which cannot be renewed (see the
[controlcenter](../../yunos/controlcenter.md)):

```json
"global": {
    "Authz.max_token_age": 3600,
    "Authz.token_age_exempt_users": ["agent@example.com"]
}
```

What the limit does:

- Only the login is checked. A session that is open stays open when its
  token gets older.
- A refusal is a WARNING *"Authentication failed: token too old"*, with
  `token_age`, `max_token_age` and the user, never the token. The client gets
  the comment *"The token is too old"* or *"The token has no iat"*.
- The local method `verify_jwt` without an `audience` (a login token) refuses
  the same tokens, without a log.
- The age is this yuno's clock against the identity provider's `iat`. Give
  the limit some minutes more than the time a client needs.

A client must get a new token before it logs in again. `ycommand` and the
other CLI tools log in with a new token on each run. A SPA behind
[`C_AUTH_BFF`](#gclass-c-auth-bff) that reconnects with an old cookie gets a
refused identity card. The agent console then refreshes its token
(`/auth/refresh`) and connects again.

### Operator assertions (`assertion_jwks`, 7.30.9+)

An **operator assertion** is a short token that a control center signs for
**one node**. It says which operator asks a command that the control center
forwards to that node's agent. `C_AUTHZ` keeps the public keys of its signers
in a set of their own, `assertion_jwks`. Only the local method `verify_jwt`
reads this set, and only when it is asked with an `audience`. A login never
reads it, so an assertion cannot open a session.

| Attribute | Default | Meaning |
|-----------|---------|---------|
| `assertion_jwks` | `[]` | Public keys (JWK) of the signers. The `kid` is the issuer (`iss`) of their assertions. |
| `max_assertion_lifetime` | `300` | Seconds an assertion can live (`exp - iat`). A longer one is refused, as is one with no `iat` or `exp`. |
| `assertion_time_leeway` | `0` | Seconds this yuno's clock can be off the signer's when `exp` and `nbf` are checked. |

Example: the agents' `main.c` holds the control center's public key (EC
P-256, ES256) and one day of leeway. A box with no NTP must still take its
control center's commands. What binds an assertion is its audience, not its
time.

```json
"global": {
    "Authz.assertion_time_leeway": 86400,
    "Authz.assertion_jwks": [
        {
            "kid": "controlcenter",
            "kty": "EC",
            "crv": "P-256",
            "alg": "ES256",
            "use": "sig",
            "x": "SspwtJ3T9WdgfLbM9tN3gfgVkViDJsy_024aFjU6sZY",
            "y": "ljmIEBKbbX9ZSbbfmUYqc2DfQhSyyYNhkykkDUY3MFM"
        }
    ]
}
```

The local method `verify_jwt` takes `{"jwt": "<token>", "audience": "<node
uuid>"}` and answers `{"result": 0, "username": "<sub>"}`, or `{"result": -1,
"comment": "<why>"}`:

```c
json_t *jn_resp = gobj_local_method(gobj_authz, "verify_jwt",
    json_pack("{s:s, s:s}", "jwt", token, "audience", node_uuid()),
    gobj
);
```

A good assertion has these properties:

- a key of `assertion_jwks` signed it.
- it is valid now, give or take `assertion_time_leeway`.
- its `aud` is the audience.
- its `iat` and `exp` are no more than `max_assertion_lifetime` apart.
- its `sub` names the operator. The `sub` can be an email or a local user of
  the signer, such as `yuneta`.

A user of this yuno that is disabled is refused. Without an `audience`,
`verify_jwt` checks a login token instead: a token of an issuer of `jwks`,
for a verified email, of a client of `accepted_clients`, not older than `max_token_age`. The client side is
[`C_IEVENT_CLI`'s `verify_operator`](#gclass-c-ievent-cli). The signer is the
[controlcenter](../../yunos/controlcenter.md).

(gclass-c-auth-bff)=
## C_AUTH_BFF

Backend-For-Frontend OAuth 2 server. It mediates between browser SPAs and the
IdP (OIDC, Keycloak in production), storing the tokens in httpOnly cookies.
The guide is [OAuth2 + PKCE with a BFF](../../guide/guide_oauth2_pkce_bff.md).

| Property | Value |
|----------|-------|
| **States** | `ST_IDLE` (one state: each request goes through a `C_TASK` to the IdP) |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `issuer` | `string` | OIDC issuer URL. The endpoints are read from its `/.well-known/openid-configuration`. Ignored when `issuers` is set. |
| `issuers` | `list` | Issuer URLs of the SAME realm on different IdPs, in order of preference (at most 4): the failover between them (see below). Not with `token_endpoint`. |
| `token_endpoint` | `string` | Explicit token endpoint. With `end_session_endpoint`, skips discovery. |
| `end_session_endpoint` | `string` | Explicit end-session (logout) endpoint. |
| `client_id` | `string` | OAuth 2 client ID. |
| `client_secret` | `string` | OAuth 2 client secret (empty for a public client). |
| `cookie_domain` | `string` | `Domain` of the cookies, written only when the request `Host` is that domain or a subdomain. Each answer that writes a cookie also expires its other variants first (no `Domain`, `Domain=<host>`), so a change of this attribute leaves no stale token in the browser. |
| `allowed_origin` | `string` | The SPA's origin: the CORS origin and the only `Origin` served for login, callback, refresh, logout and token (else `403 origin_not_allowed`). It is what pins the scheme. Empty: the `Origin` must be the BFF's own (`https://` and the `Host`, or `http://` and it on a connection that is not TLS), and `/auth/token` is refused. Example: `"allowed_origin": "https://app.example.com"`. |
| `allowed_redirect_uri` | `string` | The `redirect_uri` a `/auth/callback` can have: exactly it, or, ending with `/` after a scheme and a host, a path under it (no `.`, `..` or empty segment but the last, no `\`, no `#`). Example: `"allowed_redirect_uri": "https://app.example.com/app/"`. |
| `expose_access_token` | `boolean` | Opt-in `POST /auth/token` (default `false`). |
| `crypto` | `dict` | TLS configuration of the IdP calls (verifying by default). |
| `pending_queue_size` | `integer` | Requests queued per channel (default 16). |
| `idp_timeout_ms` | `integer` | Round-trip limit of an IdP call (default 30000, and 0 or less is that default, a round-trip is always bounded). |
| `idp_connect_timeout_ms` | `integer` | Connect limit of an IdP call (default 30000). |
| `idp_failover_connect_ms` | `integer` | With `issuers`: how long a login waits for an IdP to connect before it passes to the next one (default 4000). The last IdP it tries waits `idp_connect_timeout_ms`. The OIDC discovery of the first IdP at the start also waits this time, because a login that arrives meanwhile waits for that discovery. |
| `idp_failover_response_ms` | `integer` | With `issuers`: how long a login waits for the answer of an IdP, once sent, before it passes to the next one (default 5000). Only when the next IdP is up: a login to an IdP whose others are down, and the last IdP it tries, wait `idp_timeout_ms`. 0 or less: `idp_timeout_ms`. The OIDC discovery that a login waits for also waits this time for its answer, and so does the discovery of the first IdP at the start. |
| `idp_down_retry_ms` | `integer` | With `issuers`: how long the logins skip an IdP that failed one (default 60000). The next login after it tries it again. An IdP that was not reached is back as soon as its connection opens. |
| `idp_logout_timeout_ms` | `integer` | Limit of a whole logout, the wait for the discovery and the connection and the resend included (default 10000, or 0: only the two above). A logout answers within it, cookies cleared, so the answer reaches a SPA that waits 15 s. |
| `browser_max_body_size` | `integer` | Largest body of a browser's request, in bytes (default 16384, and 0 or less is that default). A longer one is answered `413`. See *The limits of the browser side* below. |
| `browser_timeout_request` | `integer` | Milliseconds a browser's request has to arrive whole, the first one from the open of its connection (default 10000, and 0 or less is that default). A late one is answered `408`. |
| `browser_timeout_inactivity` | `integer` | SECONDS a browser's connection stays open with nothing received (default 75, and 0 or less is that default). Keep it over `idp_connect_timeout_ms` plus `idp_timeout_ms`. |
| `max_login_failures` | `integer` | The brake of `/auth/login` (default 0: none). Over 0: logins of one user from one address that did not pass, taken with no wait between them. The one that reaches it starts a wait, and until it ends a login of that pair is answered `429 auth_rate_limited` and the IdP is not asked. See *The brake of /auth/login* below. |
| `login_failure_wait` | `integer` | Milliseconds of the first wait (default 1000). Each login after it waits twice the one before. |
| `login_failure_max_wait` | `integer` | Milliseconds of the longest wait (default 60000). A pair is forgotten when the IdP accepts one of its logins, or 10 times this after its last one. |
| `max_login_failure_records` | `integer` | Pairs (user, address) kept in memory, for all the `C_AUTH_BFF` of the process (default 10000, 0 no limit). A full table forgets the oldest. |
| `idp_forward_client_address` | `boolean` | The requests to the IdP carry `X-Forwarded-For` with the address of the browser (default false). |
| `client_address_header` | `string` | Behind a proxy: the header in which the proxy writes the address of the browser (`X-Real-IP`, `X-Forwarded-For`). Read only from a peer of `trusted_proxies`. Its last address is taken. Empty (the default): the address of the browser is the peer's. |
| `trusted_proxies` | `list` | Addresses of the proxies whose `client_address_header` is read (default `["127.0.0.1", "::1"]`). |

### Endpoints

| Endpoint | Description |
|----------|-------------|
| `POST /auth/login` | Password grant. Writes the cookies. |
| `POST /auth/callback` | PKCE code exchange. Writes the cookies. |
| `POST /auth/refresh` | Refresh with the `refresh_token` cookie. Answers the identity too. |
| `POST /auth/logout` | Ends the session at the IdP and clears the cookies. With no `refresh_token` cookie, no IdP call: it only clears them, for a request with the `access_token` cookie. With no cookie, `200` and no `Set-Cookie`. A logout served (a cookie, and the SPA's `Origin`) clears the cookies with every answer, its `400`, `500`, `502`, `503` and `504` too, within `idp_logout_timeout_ms`. A cut connection sends the end-session once more. |
| `POST /auth/token` | Opt-in (`expose_access_token`): the access token for another backend host. |

Every endpoint but `OPTIONS` that reads or changes the session (login, callback,
refresh, a logout with a cookie, token) is served only to the `Origin` of the
SPA (see `allowed_origin`), else `403 origin_not_allowed` with no IdP call.

### The limits of the browser side

The browser side of a BFF is open to anybody, before any login, and its
channels are a pool (25 in the batches of `auth_bff`): a connection that is
held is a channel nobody else logs in by, and with every channel taken a new
connection is closed at once. So the BFF bounds what a browser can make it
hold. At its start it writes three limits into the
[`C_PROT_HTTP_SR`](#gclass-c-prot-http-sr) below it, whatever the `kw` of that
gobj says, so every configuration has them:

| Attribute of the BFF | Written to `C_PROT_HTTP_SR` | Default | What a browser gets |
|---|---|---|---|
| `browser_max_body_size` | `max_body_size` | 16384 bytes | `413 Content Too Large` for a longer body, which never reaches the BFF |
| `browser_timeout_request` | `timeout_request` | 10000 ms | `408 Request Timeout` for a request that began and did not arrive whole. A connection that sends no request is dropped with no answer |
| `browser_timeout_inactivity` | `timeout_inactivity` | 75 s | the connection is closed after that silence, between requests or while it waits for an answer |

The reason of each default: the longest body of an endpoint is that of
`/auth/callback` (a code, of up to about 4 KB in some IdPs, a `code_verifier`
of at most 128 bytes and a `redirect_uri`), and 16 KB is four times the
largest cookie. A request takes one or two segments, and 10 s is what the
TLS handshake before it has (`timeout_tls_handshake` of `C_TCP`). The
inactivity also runs while the browser waits for its answer, so it is over
the longest wait for an IdP, `idp_connect_timeout_ms` plus `idp_timeout_ms`
(60 s with their defaults).

```json
"gclass": "C_AUTH_BFF",
"kw": {
    "issuer": "https://auth.example.com/realms/foo/",
    "client_id": "app.example.com",
    "allowed_origin": "https://app.example.com",
    "browser_max_body_size": 16384,
    "browser_timeout_request": 10000,
    "browser_timeout_inactivity": 75
}
```

Up to 7.33.0 the BFF set none of them, and the `C_PROT_HTTP_SR` of the
batches has an empty `kw`: a body was held up to half the largest memory
block of the yuno (100 MB in `auth_bff`), and parsed when json, before the
BFF saw the request, and a connection was kept for as long as one byte came
every 300 s. A `max_body_size`, `timeout_request` or `timeout_inactivity` in
the `kw` of the `C_PROT_HTTP_SR` under a `C_AUTH_BFF` is now replaced: set the
attribute of the BFF. With no `C_PROT_HTTP_SR` below it the BFF logs an ERROR
at its start (*"BFF with no C_PROT_HTTP_SR below it: the limits of the browser
side are not set"*).

### The brake of /auth/login (`max_login_failures`)

A login is a password grant at the IdP, sent from the address of the BFF: to
the IdP, and to any limit per address in front of it, every browser is one
client. By default the BFF sends every login it gets. Two opt-in answers:

```json
"gclass": "C_AUTH_BFF",
"kw": {
    "issuer": "https://auth.example.com/realms/foo/",
    "client_id": "app.example.com",
    "max_login_failures": 5,
    "idp_forward_client_address": true,
    "client_address_header": "X-Real-IP"
}
```

- `max_login_failures` 5: five logins of one user from one address go to the
  IdP with no wait. Unless the IdP accepted one, the sixth goes only 1 s
  (`login_failure_wait`) after the fifth, the seventh 2 s after the sixth, up
  to `login_failure_max_wait`. A login in a wait gets `429 auth_rate_limited`
  with `Retry-After: <seconds of the wait>` and the IdP is not asked. The
  table is one for all the channels, in memory. The count is by user (in
  lower case) AND address (an ipv6 by its /64). A login is counted when it
  is taken, so the ones in flight count. A login that the IdP did not judge
  (`502 auth_service_unavailable`, `503` or `504`) comes off the count. Up to 7.34.57 it
  stayed counted.
- `idp_forward_client_address`: each request to the IdP carries
  `X-Forwarded-For: 198.51.100.7`, the one address the BFF found. Keycloak
  reads it with `--proxy-headers xforwarded`. Set its
  `--proxy-trusted-addresses` to the BFF, or it takes the header from anybody.
- `client_address_header`: only for a BFF behind a proxy, whose peers all
  have the address of the proxy. The proxy must write the header (nginx:
  `proxy_set_header X-Real-IP $remote_addr;`). A header that the proxy only
  passes on is the browser's. It is read only when the peer is one of
  `trusted_proxies`, and its last address is taken.

It does not stop one password tried over many users, nor many addresses. The
whole of it, with the side of the proxy and of Keycloak, is in
`yunos/c/yuno_agent/YUNO_AUTH.md` §2.8. Test:
`tests/c/c_auth_bff/test37_login_brake`.

These limits do not make the pool larger. A peer that opens connections as
fast as the BFF drops them still takes its channels: size `__range__` of the
batch for the browsers the BFF serves (a browser keeps up to six connections
to a host), and put a limit of connections per address in front of a BFF
open to the Internet. Test: `tests/c/c_auth_bff_browser_limits`.

### Failover between IdPs (`issuers`)

Two IdPs can serve the same realm: one imported from the other, with its
keys. Their tokens differ only in `iss`, and every `C_AUTHZ` of the yunos
must accept both issuers. But each IdP keeps its own sessions. A refresh
token can be used only at the IdP that issued it: the other IdP answers
`invalid_grant`, "Invalid token issuer". So the BFF sends each request to
the IdP that can serve it:

| Request | IdP | Passes to the next IdP when |
|---------|-----|-----------------------------|
| `/auth/login` | The first IdP of `issuers` that is up. | The IdP does not connect within `idp_failover_connect_ms`, its OIDC discovery fails, or it answers `502`, `503` or `504` (a proxy whose Keycloak is down). In these three cases the IdP did not take the login. Also when the IdP does not answer within `idp_failover_response_ms` and another IdP is up (see below). Any other login that reached an IdP is never sent to another one: a `401` is the answer, and so is a connection cut after the login was sent. |
| `/auth/refresh`, `/auth/logout` | The IdP that issued the session: the `iss` of the refresh token. The BFF reads this JWT claim only to choose the IdP and does not check the signature (the IdP checks it). | Never. When this IdP is down, the request fails as it does with one IdP. A token that is not a JWT, or whose issuer is not in `issuers`, goes to the first IdP (one WARNING per process). |
| `/auth/callback` | The first IdP. | Never. |

A BFF of the realm `artgins` served by two IdPs:

```json
"kw": {
    "issuers": [
        "https://auth.artgins.com/realms/artgins/",
        "https://auth.artgins.es/realms/artgins/"
    ],
    "client_id": "app.example.com",
    "allowed_origin": "https://app.example.com",
    "idp_failover_connect_ms": 4000,
    "idp_failover_response_ms": 5000,
    "idp_down_retry_ms": 60000
}
```

**An IdP that dies with the connection open.** The BFF keeps its connection
to an IdP open between requests (keep-alive). A host that dies closes
nothing, so the next request goes on that connection and gets no answer. A
login waits `idp_failover_response_ms` for the answer, then passes to the
next IdP: without this limit it waits `idp_timeout_ms` (30 s) and the SPA
gives up at 15 s. An IdP that was only slow keeps a session that nobody
uses. This limit applies only when another IdP is up. When the other IdPs
are down, every login goes to this IdP, and that is when it is slow: the
login waits `idp_timeout_ms`. A refresh and a logout always wait
`idp_timeout_ms`, because no other IdP can take them.

Each IdP has its own outbound connection (`<bff>-idp`, `<bff>-idp2`, …).
At start, the BFF discovers only the first IdP. It discovers each of the
other IdPs the first time a request needs it.

An IdP that fails a login is marked **down**:
- The logins skip it for `idp_down_retry_ms`. The first login after that
  time tries it again. There is no timer and no polling.
- An IdP marked down because it did not connect is up again as soon as its
  connection opens. An IdP marked down because it did not answer a login
  stays down until it answers or `idp_down_retry_ms` passes.
- An IdP that answers (any answer except a 5xx) is up again.

The BFF logs each change of state once: a WARNING *"IdP down, the logins go
to the next IdP"* and an INFO *"IdP up again"*. With one IdP it logs
neither. `view-status` lists each IdP with its state (`idps`), and the
`idp_failovers` stat counts the logins that went to the next IdP.

A session opened at an IdP that is now down cannot move to another IdP, so
its user must log in again. The SPAs (gui_agent, gui_treedb and the
applications) keep such a session while its access token lives. Then they
end it at the third answer `auth_service_unavailable` or `auth_timeout` of
the BFF, and show the login form, whose login goes to an IdP that answers.

A token lifetime of 0 from the IdP is a token with no expiry (Keycloak's
offline token, `"refresh_expires_in": 0`). Its cookie has no `Max-Age`:

```
Set-Cookie: refresh_token=<jwt>; Path=/; HttpOnly; Secure; SameSite=Strict
```

---

(gclass-c-idp-keycloak)=
## C_IDP_KEYCLOAK

Manages the ACCOUNTS of a Keycloak identity provider through its admin REST
API: create, list, read, change, delete, and email the user the link to set
the password. It is not part of `C_AUTHZ`, which answers one question (does
this user hold this permission). Managing an external provider is another
responsibility, with other credentials, another transport and other failure
modes. Instantiated as the service **`idp`**, with neutral command names
(`list-idp-users`, not `list-kc-users`): if a second provider is added, it is a
sibling gclass serving the same commands, chosen in configuration.

**The seam is an event.** When it creates an account it publishes
`EV_IDP_USER_CREATED` (`username`, `first_name`, `last_name`, `role`,
`idp_user_id`), and each plane provisions itself -- `C_AUTHZ` writes the
authorization node. `delete-idp-user` does NOT touch the local authz record.

**One request at a time.** Every command enters one queue and one volatile
`C_TASK` drives it through the shared HTTP client. The admin token is job 0
and is skipped while the cached one is fresh: for its `expires_in` less 30 s,
timed on the monotonic clock (up to 7.30.15 on the wall clock, so a clock set
back took an expired token as good, until the IdP answered `401`). The queue holds 32: a caller
beyond that is refused, never left waiting.

**What goes again.** `C_TASK` runs its job again each time the connection
opens. What only reads (the admin token, a list, a read) goes up to 3 times
when the connection is cut before its answer: a restart of the IdP costs
nothing. What changes something (create, update, delete, actions, the
invitation email) goes once, and a cut answers `kc_unavailable` (the invitation:
registered, with the warning `email_send_failed`). An IdP that always cuts
ends in `kc_unavailable` too, with a WARNING, not in a queue held for ever. A
token longer than the 8191 bytes the gclass keeps is `kc_unavailable` with a
WARNING, not a token cut. Tests: `c_task_authenticate/test18_idp_keycloak`.

**The answer goes to the connection that asked, or to nobody** (7.32.3+).
Each command answers later, to the channel named in the iev stack of its
request. The channels of a gate are a pool. A client that leaves before the
answer, for example a page that reloads, leaves its channel closed, and the
next client that comes takes the channel and its name. So the request keeps
the number of the connection that the channel held (the `connection`
attribute of `C_CHANNEL`). The answer is dropped when the channel is closed
or holds another connection, with the WARNING *"Requester is gone, answer
dropped"* and the reason in `detail`. Up to 7.32.2 the answer went to the
channel by its name: to a closed channel, with the ERROR *"Event NOT
DEFINED in state"*, or to the client that took the channel after, with the
accounts of the IdP. Tests: `c_task_authenticate/test18_idp_keycloak`,
steps 15 and 16.

| Property | Value |
|----------|-------|
| **Service** | `idp` |
| **Output event** | `EV_IDP_USER_CREATED` (optional subscribers) |
| **Trace levels** | `messages` -- the requests and answers of the admin API |

### Attributes

The connection is configured at run time with `set-kc-config`, which saves
it (persistent attributes): the values are per deployment and the secret
never goes into code or committed configuration.

| Attribute | Type | Description |
|-----------|------|-------------|
| `kc_base_url` | `string` | Keycloak base URL (persistent). |
| `kc_realm` | `string` | Realm where the accounts live (persistent). |
| `kc_admin_client_id` | `string` | Confidential admin client, `client_credentials`, role `manage-users` of `realm-management`, and the client scope `kc-admin-api` (Keycloak 26.8.2+, see below) (persistent). |
| `kc_admin_client_secret` | `string` | Its secret (persistent, and `view-kc-config` masks it). It is in clear in the file of the persistent attributes, or encrypted with [`persistent_attrs_keys_file`](#encryption-secrets) (7.46.0+). |
| `kc_redirect_uri` | `string` | `redirect_uri` of the set-password email (persistent). |
| `kc_email_client_id` | `string` | Client the email links to: the SPA's (persistent). |
| `kc_crypto` | `json` | TLS of the calls to Keycloak. Verifies by default against the system CA. A private CA is `{"ssl_trusted_certificate": "/path/ca.pem"}`. mbedTLS has no system store: set `ssl_trusted_certificate` there. |
| `kc_timeout_ms` | `integer` | Watchdog of one round trip, default `30000`. |

### Commands

| Command | Permission | Description |
|---------|------------|-------------|
| `set-kc-config` | `configure-kc` | Set and save the connection. Only the parameters passed change. If they cannot be saved, it answers `-1` and says that they are in use but not saved (7.46.0+, before it answered `0`). |
| `view-kc-config` | `configure-kc` | Show it, secret masked. |
| `register-idp-user` | `register-idp-user` | Create an account (`email` required, used as username, and `firstName`, `lastName`). The user gets the email to set the password. Publishes `EV_IDP_USER_CREATED`. If the email has a disabled record here, the record stays disabled (up to 7.44.5 the command enabled it). `role` is legacy: roles belong to the authorization plane, which applies its `default_role`. A `role` given by a peer needs, besides `register-idp-user`, the `update` of `treedb_authzs` that `create-user` asks to link one (else `-403`). |
| `list-idp-users` | `manage-idp-users` | List the accounts: `search` (username, names, email), paging `first` / `max` (default 50, ceiling 500), `brief=0` for the full representation. |
| `get-idp-user` | `manage-idp-users` | One account, by `user_id` (the uuid Keycloak gives, not the email). |
| `update-idp-user` | `manage-idp-users` | Change `firstName`, `lastName`, `enabled`, `emailVerified`, `requiredActions`. An absent parameter is left unchanged. |
| `delete-idp-user` | `manage-idp-users` | Delete the account in the IdP. The local authz record is not touched. |
| `send-idp-user-actions` | `manage-idp-users` | Email the user the link to run `actions` (default `["UPDATE_PASSWORD"]`, or for example `VERIFY_EMAIL`). If Keycloak cannot send the email, the `error_code` is `email_send_failed`. |

`user_id` also answers to `id`, which is unusable through `command-yuno`
(the agent reads `id` as the yuno to address).

`brief`, `enabled`, `emailVerified`, `requiredActions` and `actions` are
`DTP_JSON` (since SDK 7.27.0, and before that `DTP_STRING`, which the command
parser now holds to a string): a boolean is taken as `true`/`false`, `1`/`0`
or its text, a list as a json list, its text, or one bare word.

```bash
ycommand -c 'command-yuno id=<yuno> service=idp command=update-idp-user user_id=<uuid> enabled=0 requiredActions=VERIFY_EMAIL'
ycommand -c 'command-yuno id=<yuno> service=idp command=send-idp-user-actions user_id=<uuid> actions=VERIFY_EMAIL'
```

```js
// from a SPA: the json shapes
gobj_command(gobj_remote_idp, "update-idp-user",
    {user_id: uuid, enabled: false, requiredActions: []}, gobj);
```

**Example**

The service in a yuno's `main.c`, and its first configuration:

```c
{                                                               \n\
    'name': 'idp',                                              \n\
    'gclass': 'C_IDP_KEYCLOAK',                                 \n\
    'autostart': true                                           \n\
},                                                              \n\
```

```bash
ycommand -c "command-yuno id=7301 service=idp command=set-kc-config \
    kc_base_url=https://auth.example.com kc_realm=example \
    kc_admin_client_id=yuneta-admin kc_admin_client_secret=<secret> \
    kc_redirect_uri=https://app.example.com/ kc_email_client_id=app"
ycommand -c "command-yuno id=7301 service=idp command=register-idp-user email=ana@example.com firstName=Ana"
ycommand -c "command-yuno id=7301 service=idp command=list-idp-users search=ana"
```

The admin client in Keycloak, from 26.8.2 on, needs the client scope
**`kc-admin-api`** assigned (Client → Client scopes → Add client scope →
`kc-admin-api` → Default). Keycloak 26.8.2 accepts on its Admin REST API only
tokens that carry that scope and its audience (the realm's
`<base url>/admin/realms/<realm>`). The upgrade assigns it to Keycloak's own
clients (`admin-cli`, `security-admin-console`) and to none of yours. Without
it the token is issued as before, the Admin API answers `401`, and every
command answers *"Keycloak rejected the admin token"*. Check the token: its
`scope` must contain `kc-admin-api`.

```bash
kcadm.sh update clients/<id of the admin client>/default-client-scopes/<id of kc-admin-api> -r example
```

Details of the provisioning flow: [`YUNO_AUTH.md`](../../../../yunos/c/yuno_agent/YUNO_AUTH.md).

---

(gclass-c-task-authenticate)=
## C_TASK_AUTHENTICATE

OAuth 2 login of a program with no browser (`ycommand`, `ycli`, `ystats`, ...):
a `C_TASK` that runs the OIDC discovery (when only `issuer` is given), a password
grant and an end-session over its own `C_PROT_HTTP_CL`, and publishes the token
in `EV_ON_TOKEN` (`result`, `comment`, `jwt`). Each `gobj_start()` is a run: it
creates its client, and retires it at its end.

| Property | Value |
|----------|-------|
| **States** | `ST_IDLE` |
| **Output event** | `EV_ON_TOKEN`: `result` 0 and `jwt`, or -1 and `comment` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `issuer` | `string` | OIDC issuer: its `/.well-known/openid-configuration` gives the endpoints. |
| `token_endpoint`, `end_session_endpoint` | `string` | Both given: no discovery. |
| `client_id`, `user_id`, `user_passw` | `string` | The client and the credentials of the password grant. |
| `offline_access` | `boolean` | Ask for an offline token. |
| `crypto` | `dict` | TLS configuration of the calls to the IdP. |

```json
{
    "token_endpoint":       "https://auth.example.com/realms/foo/protocol/openid-connect/token",
    "end_session_endpoint": "https://auth.example.com/realms/foo/protocol/openid-connect/logout",
    "client_id":  "cli",
    "user_id":    "user@example.com",
    "user_passw": "secret"
}
```

**Every failure reaches the caller** as `EV_ON_TOKEN` with `result` -1: a caller
waits for that event and for nothing else. Only the tokens are read of an
answer of the IdP. The rest of the envelope is the IdP's to send or not. A
peer's bad answer is a WARNING, a status other than 200 the `comment`.

**Every run ends**, with the same wait at both places, the `timeout` of
`C_TASK` (10 s by default). Each ends in a log and in `EV_ON_TOKEN` with `result`
-1. A run with no IdP configured (no `issuer`, and only one of `token_endpoint`
and `end_session_endpoint`) does not start: `gobj_start()` answers -1, after
the same `EV_ON_TOKEN`, so subscribe before starting it:

| The IdP | `comment` | Log |
|---------|-----------|-----|
| is not configured | `No IdP configured` | ERROR `task_authenticate: no IdP configured: set 'issuer' or 'token_endpoint'+'end_session_endpoint'` |
| does not accept the connection, or nothing answers at its address | `The IdP cannot be reached` | WARNING `task_authenticate: the IdP cannot be reached` |
| takes a request and does not answer it | `The IdP did not answer` | WARNING `task_authenticate: the IdP did not answer` |

So a caller needs no timer of its own. With nobody at the IdP's address,
`ycommand` gives up after 10 s, exit code 255, and prints the `comment` and
`Abort.`: on stdout when it is verbose (`-l`) or interactive (`-i`), else on
stderr, so the stdout of a script is only ever its answer (up to 7.30.14 it
printed nothing without `-l` or `-i`):

```bash
$ ycommand -l 1 -I https://auth.example.com/realms/foo/ -Z cli -x user -X secret \
    -u wss://node.example.com:1991 -c 'help'

The IdP cannot be reached
Abort.

$ ycommand -I https://auth.example.com/realms/foo/ -Z cli -x user -X secret \
    -u wss://node.example.com:1991 -c 'help' 2>/dev/null; echo $?
255
```

The wait covers the first connection only. An IdP that starts within it is
used. One that starts later is not, and the caller starts another run. A
token already published ends the wait for good: an end-session with no answer
ends the run with nothing more to the caller, and one WARNING, *"task_authenticate:
the IdP did not answer the end-session"* (up to 7.30.14 it ended with no log).

**The answer of the end-session.** Any `2xx` ends the session (Keycloak answers
`204`, others `200`). A `4xx` or `5xx` is the IdP's answer, not a fault of the
program: one WARNING, *"task_authenticate: the IdP did not end the session"*,
with `status_code` and the `error` of the IdP's body, for example

```
WARNING task_authenticate: the IdP did not end the session  status_code=400 error=invalid_grant
```

Up to 7.30.14 every status but `204` was an ERROR *"Logout has failed"*, with
the whole answer dumped after it.

**What goes again.** `C_TASK` runs its job again each time the connection opens.
The password grant goes once: a cut is `result` -1 and a WARNING. The discovery
(a GET) and the end-session (idempotent, and not sending it leaves the session
open at the IdP) go twice at most, the second with a WARNING.
