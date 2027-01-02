# Yuno lifecycle under the agent

This document describes what the Yuneta agent (`yuno_agent`) does when you
create, start, pause, kill, update or delete a yuno on a host. It gives the
picture on disk, in memory and on the wire, not the marketing picture.

> **Yuno = binary + configuration.** Those two halves are stored independently,
> versioned independently, and linked by the yuno record. Understanding that is
> the prerequisite to understanding everything else here.

The agent's authoritative source is
[`src/c_agent.c`](src/c_agent.c) (~11k lines) and its treedb schema
[`src/treedb_schema_yuneta_agent.c`](src/treedb_schema_yuneta_agent.c). Every
claim below cites its source file and line.

---

## 1. Mental model

```
                         ┌───────────────────────┐
                         │       yuno_agent      │
                         │   (one per host)      │
                         └───────────┬───────────┘
                                     │ owns
                                     ▼
                         ┌───────────────────────┐
                         │  treedb (timeranger2) │
                         └───┬───────┬───────┬───┘
                             │       │       │
              ┌──────────────┘       │       └───────────────┐
              ▼                      ▼                       ▼
       ┌─────────────┐       ┌─────────────────┐      ┌─────────────┐
       │  binaries   │       │ configurations  │      │    yunos    │
       │  (per role  │       │ (per role+name  │      │ (registered │
       │  + version) │       │   + version,    │      │  instances) │
       │             │       │  blob zcontent) │      │             │
       └──────┬──────┘       └────────┬────────┘      └──────┬──────┘
              │                       │                      │
   resolves   │            materialised at start             │  references:
   yuno_role  │            into JSON files inside            │   role+role_version
   + role_    │            <realm>/<yuno>/bin/                │   role+name+name_version
   version    │                                              │
              ▼                                              ▼
   /yuneta/repos/<tags>/                          /yuneta/realms/<owner>/
   <role>/<version>/<role>                        <realm>/<yuno>/{bin,data,logs}
```

The agent is the **only** thing that must touch those directories. Manual
edits create a drift with treedb, and you see it only when the next start
fails.

---

## 2. Data model

### 2.1 The `binaries` topic

Defined in [`treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c). Composite key:

| Column     | Role                                                    |
|------------|---------------------------------------------------------|
| `id`       | pkey, equals the yuno **role** (for example `mqtt_broker`)     |
| `version`  | pkey2, semver string extracted from the binary itself   |
| `size`     | file size, computed at install time                     |
| `date`     | timestamp                                               |
| `binary`   | absolute filesystem path                                |
| `sha256`   | sha256 of the bytes that `install-binary` or `update-binary` got (7.34.40+). Empty for a binary installed before. |
| `yunos`    | fkey → which `yunos` rows currently use this binary     |
| `tags`     | classification (used in the on-disk path)               |

Multiple versions per role coexist. The yuno record decides which version is
used (see §2.3).

**On-disk path**, built by [`yuneta_repos_yuno_dir()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L20824) ([c_agent.c:7313](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L7313)) and
[`yuneta_repos_yuno_file()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L20864) ([c_agent.c:7342](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L7342)):

```
<yuneta_root_dir>/repos/<tags>/<role>/<version>/<role>
```

The file inside is the executable, and the filename is the role again.

### 2.2 The `configurations` topic

Defined in [`treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c). Composite key:

| Column      | Role                                                                |
|-------------|---------------------------------------------------------------------|
| `id`        | pkey, format `<role>.<name>` (for example `mqtt_broker.broker_01`)         |
| `version`   | pkey2                                                               |
| `zcontent`  | compressed JSON payload — the actual config                         |

The blob lives in treedb. At start time the agent **materialises** it to a
`.json` file under the yuno's `bin/` directory and hands that path to the binary
via `--config-file='[<paths>]'` when it launches the process. Both steps run
inside [`run_yuno()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L24175):
it writes the config through
[`build_yuno_running_script()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L21847),
then exec's the binary with the materialised paths.

A materialised config holds the yuno's secrets (a `client_secret`, a
password), so every file of `bin/` that the agent writes for it is mode
**`0640`**. The owner is the user the agent runs as (the yuno runs as the
same user). The group is the group of `bin/` when `bin/` is setgid, else the
agent's primary group. `bin/` is setgid only when the directory above it is:
`mkdir()` drops the setgid bit from the mode it is given (the `02775` the
agent asks for), and a new directory takes it only from a setgid parent. On
nodes whose `bin/` directories are `drwxrwxr-x yuneta:yuneta`, without the
setgid bit, the group is `yuneta` either way. At every launch the agent writes
each file again: to a temporary file in `bin/` (`.config.XXXXXX`. Up to
7.25.21, it was `.<n>-<role>^<name>.json.XXXXXX`, eight bytes longer than the file,
so a name a few bytes under `NAME_MAX` was not writable), created with
that mode, then renamed over the old one. So the new file is the
agent's own whoever owned the old one (for example a file of another user
that the agent can write only through the group), a symbolic link at that
name is replaced and never followed, and a failed write leaves the old file
whole. If a file cannot be written, the yuno is not run (*"A configuration
file of the yuno cannot be written, not run"*). `bin/` must be writable by
the agent, as it is when the agent creates it. Up to 7.25.20 they were
`0664`, readable by every user of the node.

The number of files changes with the yuno (a user configuration, required
services). So an earlier launch can leave `4-<role>^<name>.json` where
this one writes only three. The launch script does not name it and the yuno
never reads it, but its secrets are still in it. At every launch the agent
narrows each such file (a number over the ones it wrote now) to `0640`. It
never widens a mode, never removes a file, and leaves a symbolic link as it
is (with a warning). The one exception is a temporary file that a write left
because the agent died before its rename (`.config.XXXXXX`, or the
`.<n>-<role>^<name>.json.XXXXXX` of 7.25.21): it is removed, with the warning
*"A temporary configuration file of a yuno, left by an interrupted write,
removed"*, if it is a regular file. The agent also removes them for every
yuno when it starts (only its own death leaves one), so a yuno that is not
launched again keeps none: up to 7.25.21 only its next launch did. A file it cannot narrow is logged, and the yuno still
runs: that file is not part of its configuration.

(yuno-lifecycle-one-configuration)=
### 2.3 The `yunos` topic

Defined in [`treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c). Per-yuno record. Important
columns:

| Column            | Meaning                                                            |
|-------------------|--------------------------------------------------------------------|
| `id`              | pkey, the yuno's unique id                                         |
| `realm_id`        | fkey → the realm this yuno belongs to                              |
| `yuno_role`       | which binary (joins to `binaries.id`)                              |
| `role_version`    | which version of that binary                                       |
| `yuno_name`       | which configuration (joins to `configurations.id = role.name`)     |
| `name_version`    | which version of that configuration                                |
| `yuno_release`    | pkey2, `<role_version>-<name_version>`: one row per release        |
| `yuno_disabled`   | bool — disabled yunos are skipped at boot                          |
| `yuno_running`    | bool — true while the agent holds an open channel to the yuno      |
| `yuno_playing`    | bool — true after a successful `EV_PLAY_YUNO_ACK`                  |
| `yuno_pid`        | last known pid (0 when not running)                                |
| `must_play`       | bool — auto-play after `EV_ON_OPEN` handshake                      |
| `start_priority`  | int 0..9 (default 5) — node-local launch order. See §4.8.          |
| `sched_priority`  | int (default 20) — injected as the yuno's `sched_priority` attr. See §4.8.|
| `cpu_core`        | int (default 0) — injected as the yuno's `cpu_core` attr. See §4.8. |
| `configurations`  | hook to the configuration that `create-yuno` links (one, see below) |

A yuno runs one configuration. At each launch the agent writes the files of
`--config-file`: the environment and the variables of the yuno, the client of
the agent, the configuration `<role>.<name>` at the `name_version` of the yuno
([`get_yuno_config()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L21584)),
and the clients of its required services. Only the configuration is a
versioned row, so `yuno_release` names the two versions that a release
changes: the binary and the configuration. The agent makes the other files
from the realm, from its own configuration and from the public services of
other yunos, and a change in them makes no new release. The launch signature of §6.5 holds the realm, so a
change of the realm restarts the yuno at the next restart of the node.

A yuno record without a matching `binaries` row or `configurations` row fails at
create time, not at start time:
[`cmd_create_yuno()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L7616)
rejects the request as soon as one of the two lookups returns empty.

`start_priority`, `sched_priority` and `cpu_core` are node placement
decisions. They live with the agent, which is this node. They do not live in
the binary or in its config, because those travel across nodes. They arrived
with `topic_version` 19→20 and `schema_version` 22→23. The bump only
refreshes the col schema and does **not** touch record data. Existing yunos
therefore keep their data and read the defaults until you set them with
`update-node`.

### 2.4 Realm and per-yuno layout

Built by [`build_yuno_private_domain()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L21110) ([c_agent.c:7368](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L7368)):

```
<yuneta_root_dir>/realms/<realm_owner>/<realm_name>.<realm_role>.<realm_env>/<yuno_role>^<yuno_id>/
  ├── bin/        ← N-<role>^<name>.json (materialised configs), <role>^<name>.sh,
  │                 <role>^<name>.launch.json (what it was launched with, §6.5 Caveats)
  │                 <role>^<name>.end.json (how it ended, ENTRY_POINT.md §4.3.2)
  ├── data/       ← <GClass>-<name>-persistent-attrs.json (only once a service saves one)
  └── logs/       ← N.log files
```

The `bin/` directory is **not** the binary. It is the working dir the yuno gets
config files from. The actual binary lives in `/yuneta/repos/` (see §2.1).

The `data/` directory holds the [**persistent attributes**](#persistent_attrs)
of the yuno's services — `SDF_PERSIST` attrs that a service changed and saved at run-time,
one `<GClass>-<name>-persistent-attrs.json` per service
([`db_save_persistent_attrs()`](#db_save_persistent_attrs)). It is created
**lazily**: it does not exist until the framework saves the first attr. A load
never creates it ([`db_load_persistent_attrs()`](#db_load_persistent_attrs)
reports "nothing saved" when the file is absent). At startup the framework
seeds each service from its merged config, and **then** it writes these saved
values on top. So **a persisted attr has precedence over the same key in any
configuration file**. Only services and `__root__` load them. Pure children do
not.

---

## 3. Command inventory

Registered in the agent's command table. Yuno + binary + config commands only
(admin, realm, certs and console commands omitted):

### Binaries

| Command           | Effect                                                                  |
|-------------------|-------------------------------------------------------------------------|
| `install-binary`  | Decode `content64`, introspect role+version, refuse if `(role, version)` already exists, write file, create treedb row. The `id`, the role and version the binary prints, and every tag are **safe names**: only `[A-Za-z0-9._-]`, not empty, not starting with `.`, no `..` (they name `/yuneta/repos/<tags>/<role>/<version>`, and `build_path()` drops a `.` segment, so a version `.` named the role's own directory). `update-binary` and `delete-binary` apply the same rule. |
| `update-binary`   | Same as install but **overwrites** the row and file of the `(role, version)` the binary declares, which must be installed. A version that is not, or a binary of another role, is refused (use `install-binary`). Up to 7.28.9 it overwrote the PRIMARY row, whatever version it was sent. Description literally says *"WARNING: Don't use in production!"*. |
| `delete-binary`   | `id=` is **required**: without it the filter is empty and selects every binary (up to 7.29.3, `delete-binary force=1` with no id deleted them all, those in use too). Pass `version=` to durably prune one installed version (per-instance delete). **Without it, or with the version of the primary, it deletes EVERY version of the id**: the delete of the primary takes the whole key. Refuses if a yuno on **that** version still references it -- on any version of the id, when it takes them all: the guard then reads the `yunos` of every version it takes, because each version has its own list (a yuno is linked to the version it was created on), and counts a yuno once. The lists can overlap: a version installed later starts with a copy of the primary's list at its install (the treedb's new instance inherits the fkeys of the primary), so the delete of ONE version counts only the yunos whose `role_version` is that version. Up to 7.29.3, only the list of the record given was read, so a yuno on an older version did not block the delete of the primary -- (validated per-yuno via [`gobj_get_node`](#gobj_get_node), so stale hook refs do not block) **or a snap tags it** (`__md_treedb__.tag`, and every version it takes is checked). `force=1` overrides these two guards, and only these. Then [`gobj_delete_node`](#gobj_delete_node) + [`rmrdir`](#rmrdir) of `/yuneta/repos/<tags>/<role>/<version>`, of each version it takes, and the answer counts them all. Up to 7.29.3 the record of every version went and only the primary's directory: the others stayed in `/yuneta/repos`, named by no record, and the answer said *"1 binaries deleted"*. And with the primary's `version=` only the yunos and the snap of that version were checked. The `data` of the answer has one item per version taken: `{"id", "version", "files", "removed"}`, where `files` is the version's directory (or, for a name that is not safe, the `binary` of the record, or `""` when it names none) and `removed` says whether the agent removed it: `false` when [`rmrdir`](#rmrdir) fails (logged), or when the agent cannot look at the directory (`access()` fails with other than `ENOENT` or `ENOTDIR`, logged: it can be there. Up to 7.29.3, it was skipped and not named. `ENOTDIR`, a part of the path that is not a directory, means no directory can be there), and then the answer is `-1`, still counts the records deleted, and names the directories to remove by hand (up to 7.29.3 a failed removal was not looked at). A delete the treedb refuses is answered `-1` with its id, version and cause, and what was deleted before it (count, directories left, files kept). Up to 7.29.3, the answer was the cause alone. `record_only=1` deletes the record and leaves the files, of any record. A record with a name that is not a safe name (one installed by 7.29.3 or older: a `^`, `@`, a space, an empty version) is refused, record and files, unless `record_only=1`: then its **record** is deleted, a WARNING is logged, and no directory is removed (none is exactly its version's): remove its files by hand. The WARNING (`files`), the comment and the `data` of the answer say where they are: the version's directory, or for a name that is not safe the `binary` that the record says it installed. `force=1` does not delete such a record, and `record_only=1` does not pass the guards: a record that a yuno uses needs both. See the example below the table. |
| `list-binaries`   | `gobj_list_nodes("binaries", filter)`, returns one node per role — the binary **in use** (primary per `id`). |
| `list-binaries-instances` | `gobj_list_instances("binaries", "", filter)`, returns one row per installed `(role, version)` so every version is visible. |
| `check-binaries`  | Hash the installed binaries again (filters `id=` and `version=`) and compare each with its `sha256`, in a job (7.34.40+). It answers at once: `check-binaries-status` gives the progress and the results. See [The bytes of a binary](#yuneta-agent-check-binaries). |

After an `install-binary` of a version lower than the highest of the role,
or an `update-binary` of a version that is not the highest, the agent writes
the record of the highest version again, so that a reload keeps it as the
primary (7.34.43+, [The highest version stays on top](#yuneta-agent-highest-version-on-top)).

Clean up a binary record with a name that is not a safe name. Such a record
cannot be updated, and `delete-binary` without `record_only=1` refuses it:

```bash
ycommand -c 'list-binaries-instances'                       # find the record
ycommand -c 'delete-binary id=my_role version=1.0.0^old record_only=1'
# -> "yuneta_agent^<node>: 1 binaries deleted, 1 of them the record only
#    (record_only=1): remove its files by hand:
#    ["/yuneta/repos/yuneta/utils/my_role/1.0.0^old/my_role"]"
rm -r '/yuneta/repos/yuneta/utils/my_role/1.0.0^old'        # then remove them
```

A record with an **empty** version has no row in the version index, so
`version=` cannot select it. Select it with `id=` alone: it is the primary of
its id. If a yuno uses the record, or a snap tags it, the command still
refuses: add `force=1` too (the yuno then has no binary to run).

### Configurations

| Command         | Effect                                                          |
|-----------------|-----------------------------------------------------------------|
| `create-config` (alias `install-config`) | Decode `content64`, read `version` from the `__version__` field **inside** it, refuse if `(id, version)` already exists, create the row in `configurations`. The `install-config` alias mirrors `install-binary`. The content is json with its `#^^` comments removed. A `content64` that decodes to nothing or is not json answers `-1` *"<role^name>: Bad json in content64"*, with ONE WARNING and no dump of the content, for example `{"msgset": "Parameter", "msg": "content64 of a config is not json, refused", "command": "create-config", "error": "'}' expected", "line": 1, "column": 122, "len": 122}` (*"content64 of a config is empty, refused"* for nothing). Up to 7.30.26 these were ERRORs with a stack (*"len is ZERO"*, *"json_loads() FAILED"*) and a dump of the whole config, a private key among it. |
| `update-config` | **Overwrite** the `zcontent` of an EXISTING `(id, version)` row (version again read from `__version__`). Fails *"Configuration not found"* if the row does not exist — it does **not** create. A `content64` that is empty or not json: as `create-config`. |
| `delete-config` | `id=` is **required** (without it the filter selects every configuration. Up to 7.29.3, `delete-config force=1` with no id deleted them all). Pass `version=` to durably prune one config version (per-instance delete). **Without it, or with the version of the primary, it deletes EVERY version of the id**: the delete of the primary takes the whole key. Fails if a yuno on **that** version references it -- on any version of the id, when it takes them all, read from the `yunos` of every version it takes (each version has its own list, which starts as a copy of the primary's at its create, so the delete of ONE version counts only the yunos whose `name_version` is that version. Up to 7.29.3, only the list of the record given was read) -- (validated per-yuno via `gobj_get_node`, so an unused version prunes even while another is in use, and stale hook refs do not block). A snap that holds a version it takes refuses it too (the treedb). `force=1` overrides. A configuration has no files. The answer counts every version taken. Up to 7.29.3 it said *"1 configurations deleted"*, and with the primary's `version=` it checked only the yunos of that version. |
| `list-configs`  | `gobj_list_nodes("configurations", filter)`, one node per `id` (the primary version). |
| `list-configs-instances` | `gobj_list_instances(...)`, one row per `(id, version)` so every version is visible. |
| `view-config`   | A ycommand console helper, not an agent command. It reads the **stored** zcontent for a given `(id, version)`. Does not return the merged effective config that the running yuno sees. For that, ask the yuno itself with `command-yuno service=__yuno__ command=view-config`. |

After a `create-config` of a version lower than the highest of the id, or an
`update-config` of a version that is not the highest, the agent writes the
record of the highest version again, as for a binary
([The highest version stays on top](#yuneta-agent-highest-version-on-top)).

Prune a configuration version that no yuno uses any more, then the primary of
an id that nothing references:

```bash
ycommand -c 'list-configs-instances id=emailsender'      # every version of the id
ycommand -c 'delete-config id=emailsender version=3'     # one version
ycommand -c 'delete-config id=old_gate'                  # the primary of the id
ycommand -c 'delete-config version=3'                    # refused: no id
```

### Public services

| Command | Effect |
|---------|--------|
| `list-public-services` | `gobj_list_nodes("public_services", filter)`: the services that the yunos of the node publish, each with its `ip`, `port` and `url`. The `id` is a number given at creation. |
| `update-public-service` | Update `ip`, `port`, `url` of one service. `id=` is **required** (up to 7.34.57, with no id it updated every public service). |
| `delete-public-service` | `id=` is **required** (up to 7.29.3, with no id it deleted every public service). `force=1` passes the snap guard. |

```bash
ycommand -c 'list-public-services'                 # find the id: 3
ycommand -c 'delete-public-service id=3'           # one public service
ycommand -c 'delete-public-service'                # refused: no id
```

### Yunos

| Command            | Effect                                                                      |
|--------------------|-----------------------------------------------------------------------------|
| `create-yuno`      | Create a row in `yunos`. Validates realm + binary + config existence.       |
| `delete-yuno`      | `id=` is **required** (without it, up to 7.29.3, `whole=1` deleted every yuno that was not running, and `yuno_release=` alone deleted that release of every yuno: a release is `<binary version>-<config version>`, shared by many). Pass `yuno_release=` to durably prune one release instance (for example a superseded or higher release), or `whole=1` for the yuno and all its releases. The bare form is **refused**, and so are both together (up to 7.29.3 `whole=1` with a release other than the primary's deleted that release only). The release of the **primary** is not one release (its delete takes every release of the yuno), so with other releases behind it, it is refused without `whole=1`. Up to 7.29.3, it deleted them all. It refuses if `yuno_running=true` (checked against the **primary**, since instance rows carry a stale flag) or if `tagged`, unless `force=1`. Then it deletes the row. When the delete takes the whole yuno (`whole=1`, or since 7.30.24 `yuno_release=` of its only release) it also removes the yuno's `<domain_dir>/data/C_YUNO-<yuno_name>-persistent-attrs.json` (its saved trace levels and `__yuno__` attrs), so a yuno created again with the same id starts without them. This does not apply to a yuno whose binary fixes its `domain_dir` (`logcenter`, `webstats`: reset their trace with `trace-off-yuno` while they run, before `kill-yuno`). Up to 7.30.22 the file stayed. |
| `enable-yuno`      | `yuno_disabled := false`.                                                 |
| `disable-yuno`     | Pauses the yuno if it plays, stops it if it runs (SIGKILL, or an orderly stop with `timeout_orderly_stop`: §4.5), then `yuno_disabled := true`. See §5.6. |
| `run-yuno`         | Spawn matching `(disabled=false, running=false)` yunos. See §4.            |
| `kill-yuno`        | Orderly shutdown of matching running yunos. Sends `signal2kill` (SIGQUIT by default). See §4. Refused while one of them says that it is busy, without `ignore_busy=1` (7.38.0+), and so are `disable-yuno`, `activate-snap` and `deactivate-snap`. |
| `play-yuno`        | Send `EV_PLAY_YUNO` event over the yuno's channel. Flip `must_play=true`. |
| `pause-yuno`       | Send `EV_PAUSE_YUNO` event over the yuno's channel. Flip `must_play=false`. |
| `command-yuno`     | Wildcard: forward an arbitrary command to a running yuno's service.       |
| `list-yunos`       | All `yunos` rows with current pid + state.                                |
| `check-yunos`      | Whether a deploy went well (7.34.40+): per yuno that is not disabled, the expected release against the running one, running and playing against `must_play`, and the restarts by its watcher after `since`. A verdict per yuno and a summary. It also says [how a yuno ended](#yuneta-agent-yuno-end) (7.44.0+). See [Checking that a deploy went well](#yuneta-agent-check-yunos). |
| `view-yuno-config` | The stored configs attached to a yuno (still not the effective merged one). |
| `stats-yuno`       | Forward a stats request to the running yuno.                              |
| `watch-yuno-stats` | Send the stats of some yunos to the requester every period (`EV_YUNO_STATS`), until `stop=1` or its connection closes. |

Permission gating is per-command via `pm_<name>` schemas.

(agent-bulk-commands)=
### Bulk when unfiltered

These commands act on **every** record they select, and with no filter they
select every record of their topic. This is by design: it is their bulk form,
and none of them deletes anything. The filter is any column of the topic that
the command takes (`id`, `realm_id`, `yuno_role`, `yuno_name`,
`yuno_release`, `yuno_tag`, …). Name the yuno when you mean one.

| Command | With no filter |
|---------|----------------|
| `run-yuno` | starts every stopped yuno that is not disabled, of every realm |
| `kill-yuno` | stops every running yuno (`app=1`: only those with an id of 1000 or more) |
| `play-yuno`, `pause-yuno` | plays, or pauses, every running yuno that is not disabled |
| `enable-yuno`, `disable-yuno` | enables every disabled yuno, or disables every enabled one (`disable-yuno` also pauses and kills them) |
| `trace-on-yuno level=<levels>`, `trace-off-yuno` | sets the global trace levels given (comma separated) in every yuno, one `set-global-trace level=<l> set=1` each to its root (`__root__`). `trace-off-yuno` resets every global level of every yuno. Each marks the yuno `traced` (true / false), only the yunos it reached: a yuno not connected (stopped, starting, stopping) gets nothing, keeps its saved levels and its `traced`, and the answer names it (`-1` when none was reached. Up to 7.30.22, `trace-off-yuno` answered 0 and set `traced` false for it, and the yuno came back traced). `trace-on-yuno` without `level`, or with one that is not global, is refused and does nothing. The yuno answers the agent, which logs a WARNING *"a command of the agent to a yuno failed"* when it refuses. Up to 7.30.21 the pair set the user levels of the root gobj, which has none, and only for a yuno not traced (or traced). Up to 7.30.18, it named no gobj and every yuno answered *"gobj not found: ''"* |
| `command-yuno` | sends the command to every running yuno that is not disabled |
| `stats-yuno`, `authzs-yuno` | asks every running yuno that is not disabled (read-only) |
| `set-tag`, `set-multiple` | writes the tag, or `yuno_multiple`, into every yuno |

```bash
ycommand -c 'kill-yuno id=7601'                    # one yuno
ycommand -c 'kill-yuno yuno_role=gate_b'         # every yuno of a role
ycommand -c 'kill-yuno'                            # EVERY yuno of the node
ycommand -c 'command-yuno id=7601 service=__yuno__ command=view-config'
```

**`command-yuno` with no filter is kept, on purpose.** Its broadcast is a real
use: the certificate hook that the `.deb` and the `.rpm` install runs, after a
renewal,

```bash
ycommand -c 'command-yuno command=reload-certs service=__yuno__'
```

so that every running yuno loads the new certificate. An explicit `all=1`, if required,
breaks that hook on every node until the package is upgraded. When
the hook fails, it runs `restart-yuneta` instead, which restarts every yuno.
`command-yuno` forwards its whole kw to the yunos, so a flag like `all=1`, if added,
also reaches the command itself. The commands that **delete** need an
`id` instead, and so do `update-realm` and `update-public-service`. See [`delete-yuno`](#yuno-lifecycle-delete-yuno) and the
`delete-*` rows above.

---

## 4. Lifecycle, step by step

### 4.1 State machine of a single yuno (as the agent sees it)

![Yuno lifecycle state machine: create-yuno registers a STOPPED yuno. run-yuno forks it to STARTING. EV_ON_OPEN reaches RUNNING (paused). play-yuno and pause-yuno change between paused and playing. kill-yuno (SIGQUIT) returns it to STOPPED. delete-yuno, only if stopped, reaches DELETED.](../../../docs/doc.yuneta.io/_static/yuno_lifecycle_fsm.svg)

The same machine in text (the precise transitions the agent drives on the
per-yuno record fields):

```
                                  delete-yuno
                              ┌─────────────────────┐
                              │  (only if stopped)  │
                              ▼                     │
                          ┌────────┐               ┌┴────────────┐
   create-yuno  ─────────►│ STOPPED│◄──────────────┤  DELETED    │
                          └────┬───┘  EV_ON_CLOSE  └─────────────┘
                               │                        ▲
                               │                        │
                  run-yuno     │                        │ kill-yuno
                  (fork+exec   │                        │ (SIGQUIT)
                   + handshake)│                        │
                               ▼                        │
                          ┌────────┐                    │
                          │STARTING│                    │
                          │(pid    │                    │
                          │ alive, │                    │
                          │ no chan│                    │
                          │ yet)   │                    │
                          └────┬───┘                    │
                               │  EV_ON_OPEN            │
                               │  (yuno reports pid +   │
                               │   watcher_pid)         │
                               ▼                        │
                          ┌────────┐    EV_PAUSE_YUNO   │
                          │RUNNING ├────────────────┐   │
                          │playing │                │   │
                          │=true   │◄──────┐        │   │
                          └───┬────┘       │ ACK    ▼   │
                              │            │   ┌────────┴┐
                              └────────────┘   │ RUNNING │
                                               │ paused  │
                       EV_PLAY_YUNO_ACK        │ =true   │
                                               └─────────┘
```

Note: the agent itself stays in `ST_IDLE` always. The diagram above is **not**
the agent's own FSM — it is the lifecycle of a *managed yuno* as the agent tracks
it through the per-yuno record fields (`yuno_running`, `yuno_playing`,
`yuno_pid`), driven by the event types it receives over each yuno's channel.

### 4.2 Registration: `create-yuno`

Requires realm + binary `(yuno_role, role_version)` + config
`(yuno_role.yuno_name, name_version)` to already exist. Defaults missing
versions to *latest*. Writes the row with `yuno_running=false`,
`yuno_disabled=false`, `yuno_pid=0`.

### 4.3 Start: `run-yuno`

Driven by [`run_yuno()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L24175):

1. Select yunos: `disabled=false ∧ running=false`.
2. Resolve the binary via [`get_yuno_binary()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L21530):
   prefer the active snapshot ([`gobj_list_snaps()`](#gobj_list_snaps)), falling back to a direct
   `(role, role_version)` lookup.
3. Materialise each `configurations.zcontent` blob to a JSON file under the
   yuno's `bin/` directory ([`build_yuno_running_script()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L21847)).
4. Build a launcher shell script that runs the binary with:
   ```
   <binary> --config-file='["bin/1-role_name.json", "bin/2-role_name.json", …]' "$@"
   ```
5. [`run_process2_timeout()`](#run_process2_timeout) — `posix_spawn()` of the
   binary, and a wait for the `--start` that daemonises it. That start ends in
   milliseconds, and it has `timeout_run_yuno` to end (default 30000, `0` is no
   limit). Over it the agent kills it, and takes the yuno as not launched:
   `run-yuno` answers `-1`, and `check-yunos` says `not launched` with
   `end_exit_code` `-1`. A start that hangs after its fork can leave the yuno
   running: it connects to the agent as any other. Up to 7.44.5 a start that did not end (a binary that
   hangs, a disk that does not answer) held the agent for as long as it ran.
6. The yuno opens a channel back to the agent and emits **`EV_ON_OPEN`**
   carrying its `pid` and `watcher_pid` (handler
   [`ac_on_open()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L28646)).
   Only after this handshake does the agent set `yuno_running` to `true` and
   store `yuno_pid` / `watcher_pid`.
7. If `must_play=true`, the agent fires `play-yuno` automatically right after
   the open (`ac_on_open()`), **unless** the command was issued with `play=0`
   (see below).

**Implication**: a yuno that forks fine but never opens the channel never
becomes `running` from the agent's point of view, even if `ps` shows the
process alive. See §5 *Stale pid*.

**Who is a yuno.** A yuno of the node logs in as the user `yuneta`, by its
local address. The agent takes a session of any other user as a client,
whatever role and `yuno_id` its card says. The record of that yuno does not
change, and the orders for it do not go to that session. Up to 7.44.5 only
the role of the card decided it.

**A card the agent refuses.** `ac_on_open()` refuses the card of a yuno it
does not know, or with no `yuno_id` (*"yuno NOT FOUND"*), of a second instance of a yuno that is
alive (*"yuno ALREADY living, killing new yuno"*), and of a yuno whose role,
name, release or realm do not match its record. Then it sends SIGKILL to the
`pid` of the card, but only when that pid is one of the processes of that
yuno: `argv[0]` is its role and its configuration is in its `bin/`, the test
`find_living_yuno_pids()` makes. The pid of a card is the peer's word, and
any session of the agent can write one. Any other pid, a pid of 1 or less,
or a yuno with no record, gets one WARNING and no signal:

```text
WARNING ... "msg": "identity card refused: its pid is not a process of that yuno, not killed", "yuno_id": "4242", "pid": 31337
```

Up to 7.30.17 every pid that a refused card gave got the SIGKILL, so a
session was able to kill any process of the user. With `"pid": -1` that was every
process of the user, `yuneta_agent22` included.

Before the SIGKILL, the parent of that pid gets a SIGQUIT, when the parent is
a process of that yuno too: its watcher. The watcher then does not relaunch
the yuno. Since 7.34.22 a watcher relaunches a child that SIGKILL ended,
because the OOM killer sends SIGKILL. Without the SIGQUIT, a refused yuno
is relaunched 2 s later and is refused again.

**A card the agent accepts.** The `pid` and `watcher_pid` of an accepted card
are recorded as `yuno_pid` and `watcher_pid` only when they pass the same
test. Any other value is recorded as 0, with one WARNING:

```text
WARNING ... "msg": "identity card accepted: its pid is not a process of that yuno, not recorded", "yuno_id": "2", "pid": -1, "watcher_pid": -1
```

A `kill-yuno` of that yuno then answers *"yuno PID NULL"*. Up to 7.30.17 the
pids of the card were recorded as they came. A session that sent the
identity of a registered yuno that was not running, with `"pid": -1`, made
the next `kill-yuno` send SIGQUIT to every process of the user.
`tests/c/c_agent_sandbox` runs the real agent and sends these cards.

**Two sessions with the same card.** The last one that the agent accepted is
the channel of the yuno. When the other one closes, the yuno goes on
running, and one WARNING says it. Up to 7.44.5 the agent took it as the end
of the yuno. Test: `tests/c/c_agent_peer_close`.

#### Command response: one answer per command, and the `play=0` knob

`run-yuno` returns a **single** command answer once all launched yunos have
connected back — like `kill-yuno`/`pause-yuno`/`play-yuno`. It aggregates the
per-yuno `EV_ON_OPEN` ACKs into one [`C_COUNTER`](#gclass-c-counter) (`max_count=total`) created
after the launch loop, exactly mirroring the other three commands.

The implicit auto-play of step 7, however, is inherently per-yuno and async
(each yuno connects at its own time), so in the default `play=1` mode the
caller also sees one extra `play-yuno` answer per `must_play` yuno. Scripts
that need exactly one answer per command must split the two phases:

```bash
ycommand -c 'run-yuno play=0'   # launch only → 1 answer ("N yunos found to run")
ycommand -c 'play-yuno'         # play already-running yunos → 1 aggregated answer
```

**Where that answer goes.** It is sent when the counter completes, long after
the command returned, so it is not carried back by the call: `ac_final_count()`
resolves the requester by NAME and sends it an `EV_MT_COMMAND_ANSWER`. A local
`ycommand` is a child of `__input_side__` and is found there. A client behind a
**controlcenter** is not: its command arrived through the agent's *outbound*
`controlcenter` `C_IEVENT_CLI`, a top-level service. Up to 7.12.x the
lookup missed and the answer was dropped with *"requester channel child not
found"* in the agent's log: the yuno was killed, or launched, and the caller
waited forever. A node with an older agent still behaves that way, which
matters to anything that chains these commands on their answers.

`play=0` (default `1`, backward-compatible) suppresses the auto-play for that
launch only. The agent records the `launch_id` in an in-memory set
(`priv->no_play_launches`). `ac_on_open()` consumes it by matching the
connecting yuno's `identity_card`launch_id` and deletes it on first connect.
It is not a treedb column and does not touch `must_play`, so a watcher crash
relaunch (which reuses the same `launch_id`, now absent) still reconciles
`must_play` per §4.6.

### 4.4 Pause / Play

These are **not** process signals. They are gobj events delivered through the
yuno's open channel:

- `play-yuno` → `EV_PLAY_YUNO` → yuno does whatever "playing" means for it →
  `EV_PLAY_YUNO_ACK` → agent sets `yuno_playing=true`. When the default
  service of the yuno does not start or does not play, the yuno refuses the
  play (7.42.4+). Then the agent sets `yuno_playing=false`, with the WARNING
  *"The yuno refused to play"*, and `play-yuno` answers `-1` at once
  (*"1 to play (1 raised, 1 reached), 1 NOT playing: check-yunos says why"*).
- `pause-yuno` → `EV_PAUSE_YUNO` → … → `EV_PAUSE_YUNO_ACK` → agent sets
  `yuno_playing=false`.

Most yunos use the play and paused gate to enable or disable the I/O
processing without an exit. The process never stops. Only its inputs are
gated.

### 4.5 Stop: `kill-yuno`

An **orderly shutdown**, not a SIGKILL, performed by
[`kill_yuno()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L24363):

1. Read the `signal2kill` attribute (default `SIGQUIT`).
2. `kill(yuno_pid, signal2kill)`, only when `yuno_pid` is one of the
   processes of that yuno (`find_living_yuno_pids()`, the test of a refused
   card above). A pid that has ended, or a zombie, is a yuno already gone. A
   pid that is alive and is not a process of the yuno is not signalled: an
   ERROR, and kill-yuno answers -1:

   ```text
   ERROR ... "msg": "The pid of the yuno is not a process of that yuno: not signalled", "yuno_id": "1", "pid": 4242
   ```

   That is a pid that ended and was given to another process. Up to 7.30.17
   it was also a pid taken from a card: see the next paragraph.
3. If the chosen signal is `SIGKILL`, the watcher gets a SIGQUIT before the
   yuno gets its SIGKILL, when both are processes of the yuno. The watcher
   then does not relaunch the yuno: since 7.34.22 a watcher relaunches a
   child that SIGKILL ended, the signal of the OOM killer. A watcher that
   cannot get the SIGQUIT is a WARNING (*"Cannot stop the watcher of the
   yuno: it can relaunch the yuno"*).
   If the yuno got its SIGKILL (or was already
   gone), the watcher is killed too, when it is a process of the yuno. A watcher that cannot be signalled is a
   WARNING and not a failure of the kill: a watcher whose child ends leaves
   by itself. The WARNING says which case it is (*"Cannot kill the watcher
   of the yuno: the yuno got its SIGKILL"*, or *"... the yuno was already
   gone"*). A yuno that cannot be signalled is an ERROR, and its watcher is
   left alone.
   A yuno that cannot be killed does not stop the command: the yunos killed
   before it are waited for, the ones after it are killed, and the answer is
   `-1` and names the ones that failed with their cause: the error of
   `kill()` (*"Can't kill 1 yuno(s): 7601 (Cannot kill yuno pid
   4242: Operation not permitted (errno 1))"* when none was killed, or
   *"... 1 could not be killed: 7601 (Cannot kill yuno pid 4242: Operation
   not permitted (errno 1))"* at the end of the wait), or *"yuno PID NULL"*
   for a record with no pid. The answer names the first 50 failures and
   counts the rest: *"Can't kill 1200 yuno(s): 7601 (...), ..., 7650 (...)
   ... and 1150 more (see the log)"*. Each failure has its ERROR in the log:
   *"Cannot kill yuno"*, with its `yuno_id`, `pid` and error, or *"yuno PID
   NULL"*, with its `yuno_id` and no error, for a record with no pid.
   A yuno that is already gone (`kill()` answers `ESRCH`) is no failure: it
   counts as killed, and its `EV_ON_CLOSE` is waited for like the others.
   A process closes its sockets when it exits, before it can be reaped, so
   the end of its channel is already queued at the agent and arrives on a
   next turn of the loop. That close sets `yuno_running=false` (step 5), so
   a `run-yuno` sent after the answer launches the yuno again.
4. **No escalation by default**. The agent trusts the signal handler
   of the yuno to shut it down. If the handler does not shut it down, the
   record of the agent keeps the yuno as "running" forever (see §5). With
   `timeout_orderly_stop`, the agent goes on to SIGKILL after that time (see
   below).
5. When the channel closes, [`ac_on_close()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L29022)
   flips `yuno_running=false`, `yuno_playing=false`, `yuno_pid=0`.

A yuno that matches and is alive but **not connected** (it lost its channel,
or outlived a restart of the agent: §4.6) is reached too. It is found in
`/proc` as the sweeps find it, and its processes -- watcher and child -- get
the same signal: `signal2kill`, or SIGKILL with `force=1`. The watcher
notes a SIGQUIT (it does not relaunch the child) and ends with its child's
exit. With SIGKILL, both processes get a SIGQUIT first, so the watcher does
not relaunch the child that the SIGKILL ends. Nothing will say it closed, so it is not waited for: the answer says
it at once, with its pids -- and says that a `run-yuno` sent before they are
gone does not launch them again (it finds them alive) --, and the answer of
the connected ones adds how many were signalled.

(yuneta-agent-orderly-stop)=
#### A time to end, and then SIGKILL (`timeout_orderly_stop`)

`timeout_orderly_stop` is an attribute of the agent (7.38.0+): the
milliseconds that a yuno has to end by itself when the agent stops it. Its
default is `0`.

| Command | `0` | More than `0` |
|---|---|---|
| `activate-snap`, `deactivate-snap`, `disable-yuno` | SIGKILL at once. | SIGQUIT, and SIGKILL to what lives after that time. |
| `kill-yuno` | SIGQUIT, and nothing more. | SIGQUIT, and SIGKILL to what lives after that time. |
| `kill-yuno force=1` | SIGKILL at once. | SIGKILL at once. |

To give each yuno 20 seconds, write the attribute. It is persistent, and the
next stop uses it:

```bash
ycommand -S __yuno__ -c 'write-attr gobj=agent attribute=timeout_orderly_stop value=20000'
```

Or set it in the `global` section of `/yuneta/agent/yuneta_agent.json`:

```json
{
    "global": {
        "agent.timeout_orderly_stop": 20000
    }
}
```

The SIGQUIT goes to the watcher and to the yuno. The watcher then does not
launch the yuno again, also when the yuno crashes while it stops. The command
does not wait: the agent goes on with its work, and a timer gives the SIGKILL.
The timer counts in seconds, so the SIGKILL can come up to one second late.
Each yuno that did not end in its time gives a WARNING:

```text
WARNING ... "msg": "yuno did not end in the time of its orderly stop: killed", "yuno_id": "7601", "yuno_role": "gate", "yuno_name": "one", "timeout": 20000, "pids": [4242, 4241]
```

If the agent itself stops during that time, the yunos have their SIGQUIT and
nothing gives them the SIGKILL.

```bash
ycommand -c 'kill-yuno id=7501 force=1'
# yuneta_agent^node: 1 yuno(s) alive but not connected to the agent: signalled (9), not waited for: a run-yuno before they are gone does not launch them again
# data: [{"id": "7501", "yuno_role": "db_events", "pids": [6933, 6934]}]
```

Up to 7.25.21 `kill-yuno` selected only the yunos the agent saw running, and
answered *"Yuno not found or already not running"* for one that lived
unconnected.

A process that cannot be signalled (an ERROR *"Cannot signal a yuno not
connected to the agent"* with its `errno`) is not in `pids`, and the answer
says it: *"...; 1 process(es) alive but not connected could not be signalled
(see the log)"*, or, when nothing else was signalled, result -1 and *"1
process(es) of yunos alive but not connected to the agent could not be
signalled (see the log)"*. In 7.30.18 such a process was answered as
*"signalled"*.

### 4.6 Crash detection and reconciliation

**From the agent's point of view**, a crash is indistinguishable from a
clean kill: `EV_ON_CLOSE` fires, `ac_on_close()` runs, the treedb row
flips `yuno_running=false`. The agent has no `SIGCHLD` handler and does
not poll pids. It does not know "exited normally" from "segfaulted".

**The restart, however, does not depend on the agent.** Every yuno
started with `--start` runs under a per-yuno watcher process (the
first-fork survivor in [`ydaemon.c`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/root-linux/src/ydaemon.c)). When the yuno child dies abnormally
(any signal, `SIGKILL` included, or any non-zero exit code), the watcher
waits and re-execs the same binary: 2 s the first time, doubling up to 60 s
while each new child ends within 60 s of its start. During that wait the
watcher is alive, so the agent sees the yuno as alive but not connected and
does not launch it again. `kill-yuno` ends the watcher at once. It does this **whether the agent runs
or not**. A yuno is an autonomous machine, and the watcher is what makes that
concrete. See
[`ENTRY_POINT.md`](ENTRY_POINT.md#entry-point-watcher) §4
for the full decision matrix.

What the agent contributes on top:

  - It logs the closed channel and clears `yuno_pid` and `yuno_playing`. A
  new `run-yuno` is **not** necessary. The watcher already forked a new
  child with a new pid, and that child connects to the agent on its own
  through the normal `EV_ON_OPEN` handshake.
- At agent boot the timer `ac_timeout()` ([c_agent.c:11393](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L11393)) runs:
    1. [`run_util_yunos()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L25162) ([c_agent.c:25162](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L25162)) — yunos tagged `util`,
       ignoring `disabled`.
    2. [`run_enabled_yunos()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L25077) ([c_agent.c:25077](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L25077)) — every row with
       `disabled=false ∧ running=false`.

   This reconciliation matters only for yunos that have **no** live
   watcher. Two examples: someone killed the agent itself and started it
   again, or the watchers of some yunos died too.

   **The agent launches a yuno once, and there its responsibility ends.**
   `ac_on_open()` sets `running`. So between the two sweeps a yuno is
   launched but not yet registered. `run_yuno()` marks it as launching, both
   sweeps skip a marked yuno, and `ac_on_open()` clears the mark. Without
   that mark, the agent launched a second time anything that opened slower
   than `timerStBoot`, for example a yuno that loads a treedb on the cold
   machine of a real boot. The `run-yuno` command honors the same mark, so an
   operator cannot start a second instance on a yuno that is still starting.
   The agent must not try a yuno again after it died before it opened. An
   abnormal death is the work of the watcher, and a clean `exit 0` is the
   decision of the yuno to stay down.

   The mark carries its launch time and **expires after `timeout_expiration`**
   (30s). A yuno that dies before it opens never clears its mark, and the
   agent watches no pids. Without the expiry, one failed launch blocks
   `run-yuno` for that yuno until the agent restarts.

   **A yuno alive that the agent does not know running is not launched
   again.** `yuno_running` and `yuno_pid` say only what the agent saw on the
   yuno's channel, and they are not persistent: a yuno that lost its
   channel, or that outlived a restart of the agent, is "not running" there
   while it lives -- typically one still busy at start (loading a big queue
   or treedb) when the agent starts again. Before a launch, the two sweeps and
   `run-yuno` look in `/proc` for a process of that yuno: `argv[0]` is its
   role and its command line names its configuration files in its `bin/`
   (so a release change does not hide it, nor does a launch by hand with
   its `.sh`), and it runs as the agent's user (the owner of
   `/proc/<pid>`): a look-alike of another user is not taken (in 7.30.18
   any local user was able to keep a yuno from being launched with one). If one
   lives, the yuno is skipped with a WARNING that names its pids:

   ```
   "msg": "yuno alive but not connected to the agent: not launched again",
   "yuno_id": "7501", "yuno_role": "db_events", "pids": [6933, 6934]
   ```

   It returns on its own when it reaches the agent. A `run-yuno` that
   finds only such yunos answers *"N yuno(s) alive but not connected to the
   agent: not launched again"*. `yuno.pid` is not used for this: a yuno
   writes it where its own config says (logcenter's is under
   `realms/agent/`), not in the `bin/` the agent made. Up to 7.25.21 the
   agent launched a second instance: it opened the persistent queues of the
   living one "as not master" and aborted (*"Message NOT SAVED in the
   queue"*), and when the first one reconnected `ac_on_open()` killed it as
   the intruder. A node bounce (`restart_nodes()`, `deactivate-snap`) kills
   such a yuno too (SIGKILL, with a WARNING) before it runs them all again,
   and `kill-yuno` signals it (§4.5).

Forensics: a crashed yuno also dumps a core at `/var/crash/core.<role>`
(sysctl + PAM limits configured by the `.deb`, see
[`ENTRY_POINT.md`](ENTRY_POINT.md#entry-point-crash-forensics) §8).
The watcher emits a `Daemon relaunched` log line on every relaunch
(`MSGSET_SYSTEM`) — grep for it to spot silent crash loops.

(yuno-lifecycle-delete-yuno)=
### 4.7 Deletion: `delete-yuno`

Refuses if `yuno_running=true`. Optionally refuses on tagged yunos unless
`force=1`. It removes the treedb row, and the treedb cascade cleans the
`bin/` directory on disk.

**You must say WHICH of the two deletions you mean.** The command refuses the
bare form:

```
delete-yuno id=<id>                      # refused
delete-yuno id=<id> yuno_release=<rel>   # one release
delete-yuno id=<id> yuno_release=<primary's release>   # refused when there are others
delete-yuno id=<id> whole=1              # the yuno and every release behind it
delete-yuno id=<id> yuno_release=<rel> whole=1   # refused: one or the other
delete-yuno whole=1                      # refused: no id
delete-yuno out_of_snap=<snap>           # every yuno created after the snap, each one whole (7.45.0+)
```

The release of the primary cannot be deleted alone: c_node's delete of the
primary's own `yuno_release` reaches `treedb_delete_node()`, which takes every
release of the yuno. So, when the yuno has other releases, the command
refuses it (*"cannot delete release '<rel>' of yuno '<id>' alone: it is the
primary, and its delete takes every release of the yuno (2). Use whole=1
without yuno_release to delete the yuno and all of its releases."*). A yuno
with one release loses it, which is the release named. Up to 7.29.3 the
primary's release passed as one release and deleted every release.

`yuno_release=` and `whole=1` together are refused, whatever the release
(*"…: delete-yuno takes yuno_release=<release> (one release) or whole=1 (the
yuno and all of its releases), not both"*): they are two deletes, and the
command does not guess which one was meant. Up to 7.29.3 the pair deleted
that release only when it was not the primary's, and every release when it
was.

The `id` is required, as in `delete-binary`, `delete-config`, `delete-realm`
and `delete-public-service`: with no id the filter is empty and selects every
record of the topic. Up to 7.29.3 `delete-yuno whole=1` deleted every yuno
that was not running, and `yuno_release=<rel>` alone deleted that release of
every yuno (a release is `<binary version>-<config version>`, shared by many).

**The public services go with the yuno** (7.45.0+). When no release of the
yuno is left, `delete-yuno` deletes its rows of the topic `public_services`,
and their ports are free for another service of the realm. The answer counts
them. A row that a snap holds stays, unless `force=1`, and the answer says it:

```
delete-yuno id=7601 whole=1
# 1 yunos deleted, and 1 public services
# 1 yunos deleted, and 0 public services. 1 public services stay, with their ports: <the cause>
```

A yuno created again with the same id gets a new row, with the first free
port of the range. A freed port can go at once to another service. The yunos
that run with the url of the deleted service keep it until their next launch,
so launch them again.

What the agent knew of the yuno goes too: its alerts, its stores, the SDK
that they need and its last openings.

Up to 7.44.5 the rows stayed, and each one kept its port. To free those ports,
delete the rows whose yuno is gone:

```bash
ycommand -c 'list-public-services'            # the column yuno_id; compare it with list-yunos
ycommand -c 'delete-public-service id=3'
```

Deleting the whole yuno used to be what you got by *omitting* `yuno_release`,
so the destructive reading was the one you reached by typing less. It cost a
realm its `auth_bff` once. `force=1` does **not** stand in for `whole=1`: it
bypasses the snap-tag guard, a different question.

**Pruning one release instance.** With `yuno_release=<rel>` the command durably
prunes that one instance — useful to drop a superseded or mistakenly-created
**higher** release without a snap rollback. This rides the treedb per-instance
delete ([`treedb_delete_instance`](#treedb_delete_instance)), which tombstones **every** md2 row of the
`(id, yuno_release)` — a treedb instance spans several rows (create + each
link/save re-appends one). With a partial tombstone, an earlier row therefore
restores the release on reload. The running-guard consults the primary (the
per-instance row carries a stale `yuno_running`). `delete-config`/`delete-binary`
gained the symmetric `version=` form for config/binary versions.

### 4.8 Start order and CPU placement

Three planes share the word "priority" — keep them apart:

| Plane | Where | What it controls |
|-------|-------|------------------|
| OS scheduling | yuno attr `sched_priority` + `cpu_core` ([`c_yuno.c`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/root-linux/src/c_yuno.c), [`boost_process_performance`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/root-linux/src/c_yuno.c#L5578)) | `sched_setscheduler` + CPU affinity of the process |
| Intra-yuno | each service's `priority` 0..9 ([`manage_services.c`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/root-linux/src/manage_services.c)) | order services start **within** a yuno |
| Inter-yuno | agent col `start_priority` 0..9 (this section) | order yunos start **on this node** |

**Launch order.** [`cmd_run_yuno`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L8354) sorts the matched yunos by `start_priority`
**ascending** before spawning ([`sort_yunos_by_start_priority`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L22180), c_agent.c). Lower
goes first: utilities (logcenter, emailsender, auth_bff) → gates → dba. Use a
low number for infrastructure that a node needs. The same ascending sort
is applied by `run_enabled_yunos`, so a node bounce ([`restart_nodes`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L25697) /
`deactivate-snap`) and the at-startup relaunch honour the tiers too. (The
SIGKILL pass inside `restart_nodes` is left unordered on purpose: SIGKILL has no
graceful drain to sequence. With `timeout_orderly_stop` it sorts
**descending**, as `kill-yuno` does.)

**Shutdown order.** `kill-yuno` and `pause-yuno` sort **descending**, so the
utilities die **last**. For example, logcenter stays alive long enough to
capture the shutdown logs of all the others. Within one priority, the treedb
order is preserved (stable). Single-target commands, by `id`, do not change.

**Default on creation.** `create-yuno` seeds `start_priority = 1` for a yuno
carrying the `util` tag — the same set `run_util_yunos` starts first — so
framework utilities are born at the top tier without operator action. A
genuinely new yuno otherwise takes the column default (5). No app role names are
hard-coded in the agent. Assign the app tiers per node with
[`yunetas set-start-priorities`](https://doc.yuneta.io/set-start-priorities).

**Inherited across version bumps.** A version-bump deploy (`find-new-yunos
create=1`) does NOT reset placement: [`cmd_find_new_yunos`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L7532) copies
`start_priority` / `sched_priority` / `cpu_core` from the prior primary row of
the same id into the emitted `create-yuno`, so the operator-set tiers survive the
bump. [`yunetas set-start-priorities`](https://doc.yuneta.io/set-start-priorities) is therefore a first-time-only step per node, not
a per-deploy chore. (Same-version `update-binary` hot-patches keep the existing
row and were never affected.)

**CPU placement.** `sched_priority` and `cpu_core` are injected into the
agent-built config file #1 as the yuno's `sched_priority` / `cpu_core` attrs
(`build_yuno_running_script`). They are **defaults only**: the user config file
is merged after #1, so an explicit value in the yuno's own config still wins
(precedence stays with the deployer). `cpu_core=0` (the default) means no
affinity boost, that is, unchanged behavior. So CPU 0 itself cannot be a pin.

What a pinned yuno gets (`boost_process_performance()` in `c_yuno.c`):

- **The pin**: `sched_setaffinity` to that cpu alone, always.
- **A real-time priority** (`SCHED_RR` at `sched_priority`), only if the
  process has `CAP_SYS_NICE` in its **effective** set.
- **Its memory locked** (`mlockall`), only if it has `CAP_IPC_LOCK` in its
  effective set.

A yuno run by a plain user, the normal case, gets the pin only. It logs one
INFO, *"Yuno pinned to a cpu"*, with what was applied:

```json
{"msg": "Yuno pinned to a cpu", "cpu_core": 1,
 "realtime": "not applied: no CAP_SYS_NICE", "sched_priority": 20,
 "memory_lock": "not applied: no CAP_IPC_LOCK"}
```

A `cpu_core` that is not a cpu of the machine is an ERROR (*"cpu_core is not
a cpu of this machine: the yuno is NOT pinned"*), and nothing is pinned. Up to
7.27.9 the capabilities were looked for in the BOUNDING set, which holds
almost all of them. So every pinned yuno tried `sched_setscheduler`, failed
with EPERM and logged an ERROR at each start. It also ran `mlockall` with no
capability at all, and that worked wherever memlock is unlimited. A cpu past
the last one was silent.

Pin the yunos of a node by their logical cpus (`lscpu -e`: two threads of a
core share it), one record per yuno:

```bash
printf '{"id":"7501","cpu_core":1}' > /tmp/rec.json
ycommand -c "command-agent service=treedb_yuneta_agent command=update-node topic_name=yunos content64=\$\$(/tmp/rec.json)"
ycommand -c "kill-yuno id=7501"; ycommand -c "run-yuno id=7501"   # taken at its next start
grep Cpus_allowed_list /proc/<pid>/status
```

Set any of the three live, no redeploy. The `record=` inline form is NOT
coerced from text by the ycommand CLI ("What record?"), so pass the node as a
**strict-JSON** file via `content64=$$(<file>)` (single quotes / unquoted keys
fail to decode):

```bash
printf '{"id":"<yuno_id>","start_priority":1,"cpu_core":2,"sched_priority":10}' > /tmp/rec.json
ycommand -c "command-agent service=treedb_yuneta_agent command=update-node topic_name=yunos content64=\$\$(/tmp/rec.json)"
```

(Over the websocket and the JSON API the `record` field is a real dict and works
directly. Only the text CLI needs the file form.)

---

## 5. Sharp edges (read these before touching production)

### 5.1 `update-binary` fails while the yuno is running (text-file-busy)

`update-binary` base64-decodes `content64` to
`/yuneta/realms/agent/agent/temp/<role>`, then copies it over
`/yuneta/repos/<tags>/<role>/<version>/<role>`. The agent **execs running
yunos directly from that repos path**, so if a process is running that exact
file the copy is refused by the kernel (`ETXTBSY`) and the command returns:

```
ERROR -1: Cannot copy '/yuneta/realms/agent/agent/temp/<role>'
          to '/yuneta/repos/.../<version>/<role>'
```

It does **not** corrupt the live process. Linux does not let you overwrite
a busy executable. The command's description still says *"WARNING: Don't use in
production!"*.

**So the same-version hot-patch order is mandatory: `kill-yuno <role>` FIRST,
then `update-binary`, then `run-yuno`.** (`$$(<role>)` in ycommand reads the
freshly-built binary from `$YUNETAS_YUNOS` = `outputs/yunos/<role>`, so a plain
`make install` is enough to stage the new build.) For a real release, prefer
`install-binary` with a bumped version.

> **Note — `list-binaries` shows the binary IN USE (the primary node per role).**
> A runtime `update-binary` (same version) mutates the node of that version in
> place, so when it is the primary the new size/date appear immediately. An `install-binary` of a NEW version does
> **not** change what `list-binaries` shows until `deactivate-snap` promotes and
> reloads it — which is correct: the new binary is not in use until then. To see
> every installed `(role, version)` from the moment it lands, use
> `list-binaries-instances` ([`gobj_list_instances`](#gobj_list_instances), the pkey2 iterator refreshed
> at runtime by dbf532ec9).
> The reload takes the newest RECORD of each role. Since 7.34.43 the agent
> keeps the highest version as the newest record, also after an
> `update-binary` of an older version
> ([The highest version stays on top](#yuneta-agent-highest-version-on-top)),
> so after the reload `list-binaries` shows the highest version. The binary
> that a yuno runs is the version in its own row (`role_version`), not the
> primary, and `find-new-yunos` reads every instance
> ([which instance is the primary](#treedb_get_node)).

### 5.2 Stale `yuno_running=true` after a hard crash

If the yuno dies in a way that leaves the channel open (rare, but
`SIGKILL`-from-outside is one of them) `ac_on_close()` is never invoked. The
record keeps `yuno_running=true` and `yuno_pid=<old-pid>`.

On the next `run-yuno`, `ac_on_open()` checks `getpgid(_pid) >= 0`.
If another process took the old pid, the agent **kills that new process**.
This is the worst form of flapping. If you suspect a stale pid, clear
`yuno_running` and `yuno_pid` in treedb by hand before you try again.

### 5.3 No SIGKILL escalation, and the watcher gotcha

By default `kill-yuno` sends one signal and waits. There is no "after 30
seconds, try SIGKILL", unless `timeout_orderly_stop` gives that time
([§4.5](#yuneta-agent-orderly-stop)). A yuno that discards `SIGQUIT`, or whose signalfd handler is
blocked, stays alive, and the record of the agent stays at `running`.

A `kill -9 <yuno_pid>` from the shell does not end the yuno: the watcher
relaunches it 2 s later, as after any signal. SIGKILL is the signal of the
OOM killer, and a yuno that it ends must run again. Up to 7.34.21 the watcher
took a SIGKILL on its child as a decision and exited, and the yuno stayed
down. To stop a yuno from the shell, send its watcher a SIGQUIT
(`kill -QUIT <watcher_pid>`). `kill-yuno force=1` and `set-quick-kill` send
the watcher a SIGQUIT, then SIGKILL to both pids. That is the only way for the
agent to stop a yuno that does not cooperate
([`c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c), and [`ENTRY_POINT.md §7`](ENTRY_POINT.md#entry-point-kill-yuno)).

### 5.4 `pause` ≠ `SIGSTOP`, `play` ≠ `SIGCONT`

Pause and Play are channel events. The kernel never freezes the process. If
you want the process suspended, for example for `gdb attach`,
the agent gives you nothing — use the shell.

### 5.5 `update-config` does not hot-reload

c_agent.c updates the treedb blob. The launcher script is rebuilt only
at `run-yuno`. So **changes take effect on next start**. There is no
re-materialisation of the JSON files on disk for a running yuno. A
`deactivate-snap` (or `activate-snap`, `yunetas upgrade-yunos`) restarts the
yunos the change reaches, because it compares with what each yuno was
launched with (§6.5, *Caveats*). Up to 7.29.1, it kept them.

### 5.6 `disable-yuno` stops a running yuno

`cmd_disable_yuno` pauses the yuno if it plays, stops it if it runs (a
SIGKILL, or an orderly stop with `timeout_orderly_stop`), and then sets `disabled=true`, which also keeps the next `run-yuno` from picking
it up. (This section said, until 7.28.11, that the flag alone was flipped and
the yuno kept running. The code kills it.) `enable-yuno` clears the flag and
does not launch it: `run-yuno` does.

### 5.7 `install-binary` vs `update-binary`

| Same `(role, version)` exists?    | `install-binary`  | `update-binary`        |
|-----------------------------------|-------------------|------------------------|
| Yes                               | refuses           | overwrites file + row  |
| No                                | creates           | refuses                |

Pick `install-binary` for new versions. Pick `update-binary` only when you
truly want to overwrite — and then only if no yuno is running that version.

---

## 6. Operational recipes

All examples assume [`ycommand`](#util-ycommand) is talking to the local agent.

> **Bulk reconciliation.** To compare every binary the agent has installed
> against the freshly built ones in `outputs/yunos` and push the differences in
> one pass, use [`yunetas sync-binaries`](https://doc.yuneta.io/sync-binaries). It drives from the agent's
> installed set. It proposes `install-binary` for version bumps, and
> `update-binary` for same-version rebuilds. `-n` does a dry run. For a
> same-version rebuild it also runs the per-role hot-patch cycle below (kill →
> poll → update → restore run and play state, scoped by `yuno_role`).
> `--no-restart` keeps it print-only.
> The recipes below are the manual, per-yuno equivalents.

### 6.1 Onboard a brand-new yuno

```bash
# 1. install the binary (new role or new version)
ycommand -c 'install-binary content64=$$(my_role)'

# 2. install its configuration (create-config — the row does not exist yet;
#    version is read from the __version__ field inside the file)
ycommand -c 'create-config id=my_role.my_name content64=$$(my_role_my_name.json)'

# 3. create the yuno record (links binary + config to a realm)
ycommand -c 'create-yuno realm_id=<realm> yuno_role=my_role yuno_name=my_name'

# 4. enable, launch, then play (two steps = one response each)
ycommand -c 'enable-yuno id=<yuno_id>'
ycommand -c 'run-yuno play=0 id=<yuno_id>'
ycommand -c 'play-yuno id=<yuno_id>'

# 5. verify
ycommand -c 'list-yunos'
```

### 6.2 Hot-patch the binary at the same version (`update-binary`)

Use this when the version number in `main.c` (`APP_VERSION`) is
**unchanged**, for example a `RelWithDebInfo` rebuild for a quick fix
during a debug session. `update-binary` overwrites the existing
`{role}/{version}/` slot in `/yuneta/repos/...` and the matching
treedb row. There is no rollback path, and the previous bytes are gone.

Always do an **orderly shutdown first**. Never `update-binary` over a live
mmap. The command itself does NOT refuse if a yuno using the binary
is running (see §5.1).

```bash
# 1. build (APP_VERSION unchanged in main.c)
cd /yuneta/development/yunetas/yunos/c/<yuno>/build && make clean && make install

# 2. orderly shutdown via the agent (NOT a manual kill)
ycommand -c 'kill-yuno yuno_role=<role>'

# 3. wait until it really left
ycommand -c 'list-yunos'    # expect yuno_running=false

# 4. overwrite the same-version slot in the agent repo
ycommand -c 'update-binary id=<role> content64=$$(<role>)'
ycommand -c 'list-binaries' # verify size/date

# 5. launch back, then play (two steps = one response each)
ycommand -c 'run-yuno play=0'
ycommand -c 'play-yuno'
```

For a real version bump (`1.3.1.0` → `1.3.1.1`, `7.3.4` → `7.4.0`,
…) use the upgrade flow in §6.5 instead — `update-binary` is the
wrong tool, and the `WARNING: Don't use in production!` description
in `command-yuno` help applies precisely to that misuse.

### 6.3 Change a yuno's configuration

`update-config` does not hot-reload, so you must restart the yuno. It
overwrites an existing config, and the `__version__` field in the file gives
the version. To install a NEW version, use `create-config` instead (alias
`install-config`).

```bash
ycommand -c 'update-config id=<role>.<name> content64=$$(<file>.json)'
ycommand -c 'kill-yuno id=<yuno_id>'
ycommand -c 'run-yuno  play=0 id=<yuno_id>'
ycommand -c 'play-yuno id=<yuno_id>'

# verify the EFFECTIVE merged config (not the stored one)
ycommand -c 'command-yuno id=<yuno_id> service=__yuno__ command=view-config'
```

### 6.4 Retire a yuno

```bash
ycommand -c 'kill-yuno    id=<yuno_id>'    # orderly shutdown
ycommand -c 'list-yunos'                   # confirm running=false
ycommand -c 'disable-yuno id=<yuno_id>'    # belt and braces
ycommand -c 'delete-yuno  id=<yuno_id> whole=1'   # refuses if running
# binary stays in /yuneta/repos until you delete-binary it
```

### 6.5 Upgrade a yuno to a new release (version bump)

When `APP_VERSION` in `main.c` changes (`1.3.1-7.27.11` → `1.3.2-7.27.11`,
or a yunetas-side bump like `7.3.4` → `7.4.0`), the canonical flow is
**not** `kill-yuno` + `run-yuno`. Both the old and the new
yuno-instance rows exist after registration, and the agent's
in-memory primary index for the `yunos` topic still points at the
old `pkey2` (`yuno_release`). Plain `run-yuno` will re-launch the
older release.

```bash
# 1. Build the new version
cd /yuneta/development/yunetas/yunos/c/<yuno>/build && make clean && make install

# 2. Push the new binary to the agent
#    install-binary creates a new <role>/<version>/ slot; refuses if
#    (role, version) already exists — that is the safety vs update-binary.
ycommand -c 'install-binary id=<role> content64=$$(<role>)'

# 3. Register a yuno-instance row at the new role_version
#    create=1 actually persists; without it, find-new-yunos just lists
#    the commands it would run. Both pkey2 rows now coexist:
#       <id> <realm> <role>  <yuno_release=OLD>
#       <id> <realm> <role>  <yuno_release=NEW>
#    Visible via `list-yunos-instances`; `list-yunos` still shows OLD
#    as primary. Until step 4 promotes it, a new `find-new-yunos` lists
#    the row as "already registered, pending promotion (deactivate-snap):
#    create-yuno id=<id> ..." and create=1 skips it (7.25.4 and before
#    listed it as a row to create, and create=1 failed with
#    "Yuno already exists").
ycommand -c 'find-new-yunos create=1'

# 4. Force the agent to promote the newest release to primary and restart
#    deactivate-snap (no args, no active snap) is the only command that
#    triggers `restart_nodes()`: the launch of every running yuno is
#    noted, then — BEFORE the reload — `promote_highest_release_yunos()` re-appends the
#    highest non-disabled `yuno_release` per id so it becomes the highest
#    rowid. (The treedb primary is the highest-ROWID record, not the
#    highest version; lifecycle/snap writes can leave an older release on
#    top, which is why a plain reload alone is not enough — the old
#    "force volatil" TODO.) gobj_stop/start then rebuilds the primary
#    index from disk with the promoted release on top. Since 7.28.11
#    only the yunos whose launch changed are SIGKILLed and launched
#    again (here: the upgraded one); the rest keep running. `all=1`
#    restarts every yuno, the behaviour up to 7.28.10.
ycommand -c 'deactivate-snap'

# 5. Verify
ycommand -c 'list-yunos yuno_role=<role> yuno_running=true'
# release column should now read the new version. The OLD pkey2 row
# stays in treedb for rollback (see §6.6 below).
```

### Versions only ever move forward

Both steps above rest on one assumption — that a release compares **newer**
than the one it replaces — and until 7.12.0 that comparison was the *only*
thing enforcing it. When it was wrong, nothing else noticed.

It was wrong. `get_n_v()` weighed each segment by 1000 into an `int`, so
`1.9.0.0-2` needed 10¹², overflowed, and came out **negative** — older than
`1.7.1.0-2`. `find-new-yunos` therefore picked the *older* binary as "a
greater role version", and `promote_highest_release_yunos()` re-appended the
*older* release as the primary. Not a failure to promote: an **active
demotion**, repeated at every restart for eleven days on a client node, while
every log line read like routine progress.

Two things changed, and both matter when reading this chapter:

- The comparison is [`version_cmp()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/gobj-c/src/helpers.c#L4148)
  in the SDK, comparing **segment by segment** with nothing accumulated into a
  number — the same shape the JS and Python sides always used. It is covered
  by `tests/c/helpers` against the real version chain of the node that hit
  this.
- The **direction is now checked on its own and logged either way**.
  `find-new-yunos` writes an info line naming `from` → `to` when a release
  moves forward, a **warning** when it does not, and it refuses to take a
  release that does not move forward unless you pass `force=1`:

  ```bash
  ycommand -c 'find-new-yunos create=1 force=1'   # deliberate downgrade
  ```

  A promotion that goes backwards is an **error**, not a silent write.

So a downgrade is still possible. It has to be asked for, and it leaves
a trace. If you are chasing "the new binary is installed but the old one keeps
running", grep the agent log for `does NOT move forward` before anything else.

> **CLI shortcut.** Steps 3–4 (plus an optional rollback snapshot before them)
> are bundled by `yunetas upgrade-yunos` (`tui_yunetas` ≥ 0.10.0): it shoots a
> rollback snap (idempotent by name, default `pre-upgrade-<YYYYMMDD>`,
> `--no-snap` to skip), runs `find-new-yunos` as a preview and asks before
> `create=1`, then `deactivate-snap`. Steps 1–2 (build + `install-binary`, or a
> `yunetas sync-binaries` push) still run first. `--dry-run` prints the agent
> commands and does not run them. The raw `ycommand` sequence above remains the
> manual equivalent.

#### Caveats

  - **Only the yunos whose launch changed are restarted** (since 7.28.11.
  `all=1` restarts every one, as up to 7.28.10). When `run_yuno()` launches a
  yuno, the agent writes its launch signature beside the configuration
  files it launches it with, `bin/<role>^<name>.launch.json`
  (`restart_plan.c`: the saved
  columns of its row, of the binary it runs, of its configuration, its realm
  and its public services -- no runtime, no hook, no `_geometry`, and none
  of the saved columns that are no input of a launch: `must_play`,
  `traced`, `start_priority`, the `yunos` fkeys of the binary and the
  configuration, and the `build` of the binary). For each running yuno, `restart_nodes()` keeps its runtime
  (running, pids, channel, launch) before the reload of the treedb, and
  after the reload it compares the signature of a launch made NOW against the
  noted one. The same one gets its runtime back and lives on. A changed one
  is SIGKILLed and launched again. One that is gone or disabled is killed
  and not launched (a disabled yuno does not run, see §5.6). The file
  lives with what it describes: the watcher, or the `.sh` by hand, launches
  the yuno again with the files of `bin/`, and the yuno outlives a restart
  of the agent. Only `run_yuno()` writes it. `running-keys` and
  `running-bin` also rewrite the `N-<role>^<name>.json` files, from the
  treedb as it is NOW, and leave the launch file as it is. If the watcher
  launches the yuno again after one of them, the yuno runs those files
  while the launch file still names its previous launch, and the next
  restart of the node decides on that previous launch. Usually this costs
  one restart more (after an `update-config` of the version in use, the
  yuno is restarted although it already runs the new configuration). If
  the configuration went back to the noted version in between, the yuno is
  kept on the files those commands wrote. A `kill-yuno` + `run-yuno` writes
  the launch file again. The file holds the signature exactly as it is:
  every real with the digits that read back the same value, and the whole
  of it, whatever its size.
  Up to 7.29.2 it was written at `json2str()`'s 12 digits, into a buffer of
  256 KB: a yuno whose configuration has a real of more digits (a
  coordinate, `40.416775123456`) or is larger than 256 KB was restarted at
  every restart of the node. The configuration files of the yuno were
  written the same way, so the yuno itself received such a real cut to 12
  digits, and a configuration over 256 KB cut. A running yuno with no such
  file -- launched by an agent up to 7.29.1 -- is launched again too: what it runs is not known. So the first
  restart of the node after the agent is upgraded past 7.29.1 relaunches the
  yunos it did not launch, once. The agent logs *"Node restart: only the yunos whose launch
  changed"* with `kept`, `restarted`, `stopped`, `launch_not_known` (the
  restarted ones with no launch noted) and `changed` (7.39.0+): what is
  different in each one, for example `{"7601": ["binary.version"]}`. Up to 7.28.10 every yuno was killed:
  the reload loses what the agent keeps in memory of a running yuno, and
  without the kill the agent can launch it again beside itself.

    The comparison is against the LAUNCH after 7.29.1. In 7.28.11-7.29.1 the
    signature of before was read from the treedb when the restart began, so
    a change made to the treedb that waits for the next launch -- an
    `update-config` of the version in use (§5.5) -- was on both sides: the
    yuno was kept on its old configuration, with no log. And `must_play`,
    `traced` and `start_priority` (a `trace-on-yuno`, a new start order) or
    a new release linked to the same binary restarted yunos whose launch had
    not changed.

    The launch can be noted by an agent of another SDK, whose schema had other
    columns. A column that only one of the two signatures has counts as a
    change only when it has a value (7.39.0+). In 7.38.0 and 7.38.1 the new
    column `build` of the binaries was in the signature, so the first
    `activate-snap` or `deactivate-snap` after the upgrade of the agent
    restarted every yuno, one time.

    The yunos it does kill are SIGKILLed (or stopped in order, with
    [`timeout_orderly_stop`](#yuneta-agent-orderly-stop)). It relaunches them
  once every process it killed is gone, looked at every 100 ms for 10 s: a
  SIGKILL is delivered, not done, and up to 7.25.21 the relaunch ran at once
  -- a new instance sometimes met the old one's exclusive resources, or found it
  alive and did not launch. In 7.25.22 the ones still alive at 10 s were
  relaunched anyway: a yuno stuck in a disk wait got a second instance.

  Now the ones still alive at 10 s are **spared**: the rest are launched,
  the agent says *"yunos killed for the restart still alive after 10 s:
  each one launched when it is gone"* with `{yuno_id: [[pid, start_time], ...]}`, and for 5
  minutes it looks at them every second. A spared yuno is launched when it
  is gone -- every pid killed gone AND no process running the yuno (its role
  and configuration). A pid is gone when it does not exist, is a zombie, or
  runs with another start time than the one recorded at the kill (a pid
  reused by another process). A task in D state is alive, with or without
  its command line, and so is one whose `/proc/<pid>/stat` cannot be read
  (logged once). A pid already gone when the restart records it is not
  waited for. With `timeout_orderly_stop`, those 10 s are counted from the
  time of the SIGKILL. `check-yunos` says `"restarting": true` until the last
  yuno is launched, or the window closes. The window closes with *"yunos spared by the restart:
  none left to wait for"*, or, at 5 minutes, says the ones still alive:
  *"still alive after 5 minutes: not launched, run-yuno once they are
  gone"*.

  The operator outranks the restart. A yuno stopped with `kill-yuno`,
  disabled, or launched (`run-yuno`) while it runs is not launched by it: in
  the first 10 s it is held apart (its pids are still waited for), in the
  window it leaves it. In the first 10 s, `enable-yuno` takes back a
  disable: the yuno is the restart's again unless it was also stopped or
  launched. In the window, it gives nothing back: run it with `run-yuno`
  once it is gone.

  ```bash
  ycommand -c 'deactivate-snap all=1'    # node bounce; one yuno stuck in a disk wait
  # agent log: "... still alive after 10 s: each one launched when it is gone"
  ycommand -c 'kill-yuno id=7601'        # the operator: leave it down
  # 7601's old process dies: the window does not launch it
  ycommand -c 'run-yuno id=7601'         # when wanted again
  ```

  With `all=1` the whole node goes, which on a realm with many citizen
  yunos is worth telling the team about before a busy window. (The
  version-promotion half of the old "force volatil" TODO is now handled by
  [`promote_highest_release_yunos()`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c#L24994). The bounce per yuno instead
  of node-wide came in 7.28.11.)

- **No orderly shutdown by default.** The SIGKILL means yunos do NOT run
  their `mt_stop` / FSM stop callbacks. For protocols that flush state on
  exit (mqtt close packets, treedb final saves), give the yunos a time to end
  with [`timeout_orderly_stop`](#yuneta-agent-orderly-stop) (7.38.0+). Up to
  7.37.2, `kill-yuno` each role before `deactivate-snap`.

- **`find-new-yunos create=1` without an actual binary will not
  break anything**, but the row it creates will have no
  corresponding binary file and `run-yuno` will then fail with
  *"The binary of a yuno is not installed"* once `deactivate-snap` promotes it.
  Always do step 2 first.

(yuno-lifecycle-rollback)=
### 6.6 Rollback after an upgrade

The OLD `pkey2` row stays in `yunos`, and the OLD binary stays in
`/yuneta/repos/<role>/<old_version>/`. To revert:

```bash
# Take a snap of the current state first (optional but recommended)
ycommand -c 'shoot-snap name=<rollback-tag> description="pre-upgrade"'

# … later, if the new release misbehaves, activate the snap
ycommand -c 'activate-snap name=<rollback-tag>'
# This calls the same restart_nodes() cycle, but with the snap
# active get_yuno_binary refuses to fall back to list_instances
# and primary-only lookup is enforced — the OLD row wins again.
# Every topic comes back as it was when the snap was shot: rows
# created since are absent, rows updated since show their shot
# content (a save is never written into a snap, since 7.24.0).
```

The agent can activate it by itself when nobody confirms the restart in time (7.44.5+):
`deactivate-snap back_to=<rollback-tag> confirm_within=300`, and then `confirm-restart` to stay on the
new release. See [A restart that goes back by itself](#yuneta-agent-confirm-restart).

Removing the pin is `deactivate-snap`, and it does NOT keep you where you
are. Before its reload it runs `promote_highest_release_yunos()`, which puts
the **highest** non-disabled release of every yuno back on top. While the bad
release is still installed, that is the bad release. So the way out depends
on where you want to be:

```bash
# Forward, to a corrected release: install it, then deactivate
# (upgrade-yunos does both, and reuses the active snap as its rollback point).
yunetas sync-binaries ...
yunetas upgrade-yunos

# Stay on the old release: remove the bad one FIRST, while the snap is
# active (it is not running, and no snap holds it), then deactivate.
ycommand -c 'list-yunos-instances yuno_role=<role>'
ycommand -c 'delete-yuno id=<yuno_id> yuno_release=<bad_release>'
ycommand -c 'delete-binary id=<role> version=<bad_version>'
ycommand -c 'deactivate-snap'
```

The binary goes too. A bad binary left installed is registered again by the
next `find-new-yunos create=1`, and started again by the next
`deactivate-snap`.

> **Snaps pin the binaries they reference — `delete-binary` respects that.**
> `shoot-snap` stamps the snap's id on every topic's current-primary record
> (its md2 `user_flag`, surfaced as `__md_treedb__.tag`), `binaries` included.
> A binary the snap tagged must survive for `activate-snap` to roll back to it —
> otherwise the treedb pointer is restored but the file is gone and `run-yuno`
> fails with *"The binary of a yuno is not installed"*. So `delete-binary` refuses to remove
> a snap-tagged binary. The kernel enforces this in `treedb_delete_node`, and
> the agent reports it clearly and never reaches the `rmrdir`. `force=1`
> deletes it, and that **breaks** the rollback that the snap protected.
>
> The tag is on the newest version of each role. If a yuno ran an older one when the snap was shot (two realms
> that share a role), the snap starts it with that one (7.48.1+), but that binary has no tag. `delete-binary`
> deletes it when no yuno uses it, so keep it while you can need that snap.

> **Working on a node while the snap is active ignores what came after it.**
> An activation is a filtered load, not a restore. What you edit from inside
> the snap is saved as the SHOT content plus your change, so the record
> written between the shot and the rollback stops being the current one. It
> stays on disk and in the secondary index, but nothing reads it any more.
> It is per key: a yuno, a binary or a config you never touch is restored as
> it was when you deactivate. And one operation is not reversible there: a
> **delete** of something born after the shot is held by no snap, so it goes
> through, and `deactivate-snap` does not bring it back. Full account in
> [`YUNO_TREEDB.md`](YUNO_TREEDB.md) §3.9, *Working from a snap*.

### 6.7 Inspecting a snap (`snaps` / `snap-content`)

A snap is a point-in-time tag (a numeric `user_flag`, `1..65534`) applied
to the treedb records that were current when it was shot. `snaps` lists
them. `snap-content` shows what a snap captured, which lets you see what a
rollback snap (§6.6) restores *before* you `activate-snap` it.

```bash
# List the snaps (id, name, date, active, description)
ycommand -c 'snaps'

# WHICH records the snap tags: one row per record of every topic, with its
# key, its instance (pkey2) and its metadata, not its content. Select the snap
# by name, id, or the legacy snap_id.
ycommand -c 'snap-content name=<tag>'
#   topic_name  key   instance          g_rowid i_rowid t          ... user_flag
#   realms      artgins.utilities.all   ""      17      17 ...         17
#   yunos       1620  2.22.6-7.29.1-12  ...
#   "snap 17 spans 5 of 9 topic(s), 44 record(s); add topic_name=<topic> to see their content"

# The same rows with the path of the file of each record, a column "file":
# offset and size are in that file
ycommand -c 'snap-content name=<tag> with_file=1'

# The content of one topic, as a table
ycommand -c 'snap-content name=<tag> topic_name=yunos'
```

`snap-content` selects the snap by any of:

- `name=<tag>` — the friendly name, resolved against `__snaps__`,
- `id=<n>` / `snap_id=<n>` — the numeric id shown by `snaps` (`snap_id` is
  the legacy form, kept for backward compatibility).

`topic_name` is optional: omit it for which records, or pass
`topic_name=<topic>` for the content of one topic. With neither a valid snap nor a
name it answers `What snap? give snap_id/id (1..65534) or name`.

Both read only the topics of the treedb the command is sent to. A tranger
can hold other treedbs and plain topics, and a snap id belongs to one
treedb: every treedb counts its snaps from 1, so the same number tags the
records of another. A topic that is not of the treedb is refused:

```bash
ycommand -c 'snap-content name=<tag> topic_name=not_a_topic_of_it'
#   → -1 "<role^name>: Topic not found in treedb 'treedb_yuneta_agent': 'not_a_topic_of_it'"
```

(In 7.25.4 and before the command did not ask, and read a topic of the tranger that
was not of its treedb. The overview counted every topic of the tranger.)

(yuno-lifecycle-out-of-snap)=
#### The yunos created after a snap

`activate-snap` stops the yunos that were created after the snap, and does
not delete them. A later `deactivate-snap` starts them again. To go back for
good, list them, stop them and delete them (7.45.0+):

```bash
ycommand -c 'list-yunos-out-of-snap name=before-new-gates'
#   → "<role^name>: 2 yunos out of the snap 'before-new-gates', which has 14"
#     and one row for each yuno, as in list-yunos
ycommand -c 'kill-yuno id=gate_7'
ycommand -c 'kill-yuno id=gate_8'
ycommand -c 'delete-yuno out_of_snap=before-new-gates'
#   → "<role^name>: 2 yunos deleted, and 2 public services"
```

`delete-yuno out_of_snap=<snap>` deletes each of those yunos whole, with
all of its releases. No other selector can go with it: with `id=`,
`realm_id=` or another one, the command is refused. It deletes nothing in
these cases:

- One of the yunos runs (*"Cannot delete yuno 'gate_7', it's running"*), or
  it has a process that is not connected with the agent. Every `delete-yuno`
  refuses these two.
- A snap is active. The agent then has only the yunos of that snap, and it
  lists the others but cannot delete them. Do `deactivate-snap` first.
- The snap has no yuno. Then every yuno of the node is out of it.

A yuno that a later snap holds stays, unless `force=1`. The answer says how
many stay, with the cause, and its rows are those yunos:

```bash
ycommand -c 'delete-yuno out_of_snap=before-new-gates'
#   → -1 "<role^name>: 1 yunos deleted, and 1 public services (0 stay, with
#     their ports). 1 yunos not deleted: <the cause>"
```

The ports of a deleted yuno are free. If you create the yuno again, each of
its public services gets the first free port of its range. That port can be a
different one.

### 6.8 Removing a snap (`remove-snap`)

```bash
ycommand -c 'remove-snap name=<tag>'
#   → "<role^name>: Snap '<tag>' removed, its records stay on disk"
```

A snap protects what it tagged: `delete-binary` and `delete-config` refuse a
record it holds. `remove-snap` removes the snap, so those deletes work without
`force=1`, and its rollback point is gone: it cannot be activated any more. No
yuno is restarted.

- It frees no disk. The records it tagged stay in the store with their tag,
  and nothing honours it. To reclaim the space of a binary, delete the binary.
- A snap id is never reused, so a later snap does not inherit those records.
- It is refused while the snap is active (*"it is active, deactivate it
  first"*) and on a replica.
- `delete-node topic_name=__snaps__ record={"id":"<snap id>"}` is the same
  remove by the id of the snap, with the same permissions (`delete` and
  `create`) and the same refusal (after 7.33.0. Before, it asked `delete`
  alone and erased the active snap too). No other node command writes
  `__snaps__`: `create-node`, `update-node` and `import-db` on it are
  refused.

---

## 7. Code pointers (one-pager)

| What                                  | Where                                                                 |
|---------------------------------------|-----------------------------------------------------------------------|
| Agent gclass                          | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c)                                                       |
| Treedb schema (yunos / binaries / configurations) | [`src/treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c)                          |
| Command table                         | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c)                                               |
| Agent attributes                      | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c)                                               |
| FSM (`ST_IDLE`, event types)          | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c)                                           |
| Subscription model (SERVICE)          | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c)                                             |
| Per-yuno on-disk path                 | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c) (`build_yuno_private_domain`)                    |
| Repos binary path                     | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c)                                             |
| Binary resolution at start            | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c) (`get_yuno_binary`)                         |
| Launcher script + `--config-file`     | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c)                                             |
| `EV_ON_OPEN` handshake                | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c) (`ac_on_open`)                                  |
| `EV_ON_CLOSE` (death detection)       | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c) (`ac_on_close`)                                 |
| Boot-time reconciliation              | [`src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/c_agent.c) (`run_enabled_yunos`, `ac_timeout`)  |
