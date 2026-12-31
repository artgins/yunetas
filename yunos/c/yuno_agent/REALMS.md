# Realms

This document explains what a **realm** is in Yuneta, how the agent stores
and manages them, how they partition the on-disk layout, and what is *not*
scoped per realm (which surprises people).

Sibling to [`YUNO_LIFECYCLE.md`](YUNO_LIFECYCLE.md), [`DEBUGGING.md`](DEBUGGING.md),
[`IPC.md`](IPC.md). Those documents cover the unit of deployment, which is
the yuno. This document covers the unit of *tenancy*, which is the realm.

---

## 1. Mental model

A realm is a **logical partition** of a Yuneta host:

```
                  ┌─────────────────────────────────┐
                  │           Yuneta host           │
                  │     (one yuno_agent process)    │
                  └────────────────┬────────────────┘
                                   │ owns
                                   ▼
        ┌──────────────────────────────────────────────────┐
        │                  realms topic                    │
        │  id = "<name>.<role>.<env>"  (the composed URL)  │
        │  realm_owner  │  realm_role  │  realm_name  │ env│
        └──────────────────────────────────────────────────┘
                ▲                                     │
                │  parent_realm_id                    │  hook: yunos
                │  (self-fkey, hierarchical)          ▼
        ┌──────────────────────────────────────────────────┐
        │                   yunos topic                    │
        │  realm_id  ───►  (the realm above)               │
        └──────────────────────────────────────────────────┘
```

Three things live inside a realm: yunos, their working directories, and a
`bind_ip`. Three things look per-realm but **are not**: the port pool, the
cert sync directory, and most authzs. Section 7 has the full list.

The classic deployment pattern: one realm per project/customer (`app1`,
`app2`…), all sharing the same agent on a
host.

---

## 2. Data model — the `realms` topic

Defined in [`treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c). Required fields (all
strings unless noted):

| Field            | Notes                                                            |
|------------------|------------------------------------------------------------------|
| `id`             | **pkey**. Format: `<realm_name>.<realm_role>.<realm_env>` — composed at create time, never edited. |
| `realm_owner`    | Tenant identifier. Used in the on-disk path. Immutable.          |
| `realm_role`     | Logical "role" of the realm (for example `prod`, `api`). Immutable.     |
| `realm_name`     | Human-readable name. Immutable.                                  |
| `realm_env`      | Environment label (for example `prod`, `staging`, `dev`). Immutable.    |

Optional fields:

| Field                | Notes                                                          |
|----------------------|----------------------------------------------------------------|
| `bind_ip`            | IP the realm's yunos listen on. Default `"127.0.0.1"`.         |
| `realm_disabled`     | Boolean, persistent. Currently advisory — see §10.5.           |
| `parent_realm_id`    | fkey → another realm. Enables hierarchical realms.             |

Two fields kept in the schema for historical reasons but flagged
**deprecated** (treedb_schema_yuneta_agent.c around the realms topic):

- `range_ports`
- `last_port`

These now live on the **agent**, not on the realm — see §7.

Hooks (relations to other topics):

| Hook         | Joined topic | Inverse fkey on the other side                |
|--------------|--------------|-----------------------------------------------|
| `realms`     | realms       | `parent_realm_id` (parent → children)         |
| `yunos`      | yunos        | `realm_id` (realm → its yunos, 1:N)           |

---

## 3. The composed URL is the identity

The `id` is **more than a label**. By convention it is

```
<realm_name>.<realm_role>.<realm_env>
```

You write it in `create-realm id=`: the agent does not compose it, and does not
compare it with the names. The agent composes the same text from the names, as the
URL of the realm. You see it in these places:

- [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c) — builds the URL when computing a yuno's working
  directory:

  ```c
  snprintf(url, sizeof(url), "%s.%s.%s", realm_name, realm_role, realm_env);
  ```

- On disk: the URL is the middle segment of the path (see §4).
- In ievent stack entries: `dst_yuno` carries the yuno name, but the realm
  is implied by which `yuno_agent` the request reached.

Because the four parts (`name`, [`role`](https://github.com/artgins/yunetas/blob/7.46.0/utils/c/yuno-skeleton/make_skeleton.c#L205), `env`, plus `owner`) are
immutable and effectively make up the identity, **the only mutable field
on a realm is `bind_ip`** (see §5).

---

## 4. On-disk layout

Built by [`build_yuno_private_domain()`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c#L20942) at [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c):

```
/yuneta/realms/<realm_owner>/<realm_name>.<realm_role>.<realm_env>/<yuno_role>_<yuno_name>/
  ├── bin/     ← materialised configuration JSON files (see YUNO_LIFECYCLE.md §2.2)
  └── logs/    ← per-yuno log files (see DEBUGGING.md §5.1)
```

The realm owns the middle segment. Each yuno gets its own
`<yuno_role>_<yuno_name>/` subdirectory.

**Important nuance**: `create-realm` does **not** create
`/yuneta/realms/<owner>/<url>/`. It only writes the treedb record. The
directory is materialised by [`mkrdir()`](#mkrdir) inside
`build_yuno_private_domain()` the first time a yuno of that realm is
started. Empty realms therefore leave no on-disk trace.

The binary repository at `/yuneta/repos/<tags>/<role>/<version>/<role>`
(see [`YUNO_LIFECYCLE.md`](YUNO_LIFECYCLE.md) §2.1) is **realm-agnostic**. A binary
is shared across all realms on the host.

---

## 5. CRUD commands

Registered in the agent's command table at [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c). Same
patterns as the other agent commands (`pm_<name>` permission schemas,
[`gobj_create_node`](#gobj_create_node) / [`gobj_update_node`](#gobj_update_node) / [`gobj_delete_node`](#gobj_delete_node) against the
treedb).

### 5.1 `create-realm`

Handler at [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c). Schema `pm_create_realm`.

Required: `id`, `realm_owner`, `realm_role`, `realm_name`, `realm_env`.
Optional: `bind_ip` (default `127.0.0.1`), and `range_ports`, the ports
that the agent gives to the public services of the realm (7.34.45+, §7.7).

Flow:

1. Validate that none of the four `realm_*` fields is empty, that each one
   and the `id` are one file name, and that a `range_ports` given is a range
   of ports.
2. Check if a row with the same four fields already exists. If
   yes, return *"Realm already exists"*.
3. `gobj_create_node()` — write the row. It refuses an `id` that is empty, or
   that another realm has.

No on-disk directory is created. No bootstrap of a "default" realm exists
(see §10.4).

(realm-names)=
**The names build directories (7.45.0+).** The four fields of a realm, and the
`id` and the `yuno_name` of a yuno, are parts of the paths that the agent
writes. So each one is one file name: not `.` nor `..`, with no `/`, `\`,
quotes, `` ` ``, `$` nor control characters. `create-realm` and `create-yuno`
refuse any other:

```bash
ycommand -c 'create-realm id=x.prod.test realm_owner=../x realm_role=prod realm_name=x realm_env=test'
# -> -1 yuneta_agent^<host>: wrong realm_owner '../x': it names a directory or a file, so no '/', ...
```

Up to 7.44.5 they took it, and the files of the yuno were written outside the
directory of the realm. If a record of an older agent has such a name, its
yunos do not start, and the log of the agent has the ERROR *"A name of a realm
is not a directory name"*.

### 5.2 `update-realm`

Handler at [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c). Schema `pm_update_realm`.

**The mutable fields are `bind_ip` and `range_ports`** (7.34.45+, §7.7;
`range_ports=[]` gives the realm the agent's range again). The four pkey
components are not in the param schema, so do not send them. A name that is
not one file name is refused, as in `create-realm`. To "rename" a realm,
you must delete it and create it again. That is difficult, because the
yunos refer to it by `realm_id`, the immutable composed URL.

**The `id` is required.** Up to 7.34.57, the command with no `id` wrote the
`bind_ip` and the `range_ports` into every realm of the node. To change all of
them, send one command for each realm of `list-realms`.

```bash
ycommand -c 'update-realm id=stress.example.com bind_ip=10.0.0.5'
ycommand -c 'update-realm id=stress.example.com range_ports=[[12100,12199]]'
```

In 7.34.45, on a node whose store existed before 7.34.45, `range_ports` is
kept in memory only. That release did not raise the `schema_version` of the
agent's treedb, so the store kept its old schema, where the column is not
`persistent` (the agent logged the WARNING *"Schema from C has the
schema_version of the dynamic schema in use but another content"*). After
the next reload or restart, the realm had no range again. With 7.34.46 the
store takes the new schema. Give the range again to a realm that lost it.

### 5.3 `delete-realm`

Handler at [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c).

**Refusal conditions**:

- If no `id` is given. Without it the filter is empty and selects every
  realm: up to 7.29.3 `delete-realm` with no id deleted every realm that
  had no yunos.

  ```bash
  ycommand -c 'delete-realm id=stress.example.com'   # one realm
  ycommand -c 'delete-realm'                                   # refused: no id
  ```
- If the realm has any child yunos in its `yunos` hook (iterate the
  hook and bail if `json_array_size > 0`). The check is
  *existence*, not *running* — you must `delete-yuno` every yuno first.

On success, the command removes the treedb row (`gobj_delete_node()`) and then
the directory `/yuneta/realms/<owner>/<url>/` (7.42.4+). The directory has what
the deleted yunos of the realm left there: saved attributes, configurations and
logs. **The delete cannot be undone.** `record_only=1` keeps the directory:

```bash
ycommand -c 'delete-realm id=stress.example.com'                 # the realm and its directory
ycommand -c 'delete-realm id=stress.example.com record_only=1'   # the record only
```

The stores of the yunos (`/yuneta/store`) stay. A realm whose owner or names are
not directory names (`..`, or with a `/`) keeps its directory, with a WARNING,
and the answer is `-1`. The same when the agent cannot remove it. A directory
that another realm has too (their names join in the same way) stays, and the
answer says it. Up to 7.42.3
the directory always stayed.

---

## 6. Realm ↔ yunos

The link is the `yunos.realm_id` fkey
([`treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c)). One realm has N yunos
(`realms.yunos` hook), and one yuno belongs to exactly one realm.

At `run-yuno` time the agent reads the realm record to compute the
working directory ([`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)):

```c
json_t *realm   = get_yuno_realm(gobj, yuno);
realm_owner    = kw_get_str(gobj, realm, "realm_owner", …);
realm_role     = kw_get_str(gobj, realm, "realm_role",  …);
realm_name     = kw_get_str(gobj, realm, "realm_name",  …);
realm_env      = kw_get_str(gobj, realm, "realm_env",   …);
snprintf(url, …, "%s.%s.%s", realm_name, realm_role, realm_env);
build_path(bf, bfsize, "realms", realm_owner, url, role_plus_id, NULL);
```

Implication: `update-realm` cannot change the working-dir path because
the four contributing fields are immutable. The path is stable for the
realm's lifetime.

---

## 7. What is **not** scoped per realm

This is where production gotchas live. The fact that some things look
realm-scoped but is not, is the most common cause of surprises.

### 7.1 Port pool (`range_ports` / `last_port`)

Agent-level attributes ([`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)):

```
range_ports = "[[11100,11199]]"   ← default range
last_port   = 0
```

Allocation in [`get_new_service_port()`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c#L25281) at [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c) reads the
agent's `range_ports`, advances `last_port` globally, and hands out the
next port. **All realms on the host share the same pool.** Two realms
asking for an automatic port get adjacent ports from the same range,
period.

The deprecated `range_ports`/`last_port` columns still listed in the
realms schema (see §2) are vestigial, and the runtime ignores them. Do not
write code that reads them.

### 7.2 Cert sync directory

Agent-level ([`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)): a single
`cert_sync_store_dir` (default `/yuneta/store/certs`) is watched.
Changes broadcast a `reload-certs` event to **every** yuno on the host,
regardless of realm.

If two realms need disjoint cert sets, you cannot get that from the
agent's cert-sync mechanism — you have to ship the certs directly into
each yuno's config and skip cert-sync.

### 7.3 `__username__` / authzs

The agent has one `__username__` attribute ([`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)) with
"permission for all" semantics. Per-command `pm_<name>` schemas gate
access, but the gating is against the *caller's* user, not against the
realm. The agent itself has no built-in *"user X can read realm R but not
realm S"* predicate. If you need that, enforce it in the `auth_bff` yuno
(see the upcoming YUNO_AUTH.md).

### 7.4 The binary repository

`/yuneta/repos/<tags>/<role>/<version>/<role>` is host-global. A binary
uploaded for one realm is visible to (and runnable by) yunos in every
realm. The `binaries` topic does not have a realm fkey.

### 7.5 Audit log

`use_audit_command_file`, `max_megas_audit_file` and `audit_keep_days`
are agent-level attributes: one audit directory per host, not per realm.
`audit_keep_days` (default `7`) is its retention. See
[the agent's audit files](#agent-audit-files).

(realms-node-wide-keys)=
### 7.6 Yuno ids and configurations

The keys of the `yunos` topic and of the `configurations` topic do not
contain the realm. So each key is unique on the node, for all of its realms.

- The key of a yuno is its `id`. Two realms on one node cannot use the same
  `id`. `create-yuno` refuses an `id` that a yuno of another realm, role or
  name holds, and its answer names that yuno. Up to 7.34.38 it took such an
  `id` when the release was another one, as a new release of that yuno. A
  new release of the same yuno (the same `id`, realm, role and name) is
  accepted. A tool that plans the yunos of a node keeps each `id` unique on
  the node, so that its plan does not meet this refusal.
- The key of a configuration is `<role>.<name>`, and its version is the
  second key. A yuno runs the configuration of its own role and `yuno_name`
  ([Yuno lifecycle §2.3](#yuno-lifecycle-one-configuration)). If two realms on
  one node run the same role with the same `yuno_name`, they use the same
  configuration rows. To give them different configurations, give them
  different names.

Example: two tenants of `mqtt_broker` on one node, each in its own realm.
Each one has its own `id` and its own `yuno_name`, so each one has its own
configuration (`mqtt_broker.tenant_a` and `mqtt_broker.tenant_b`):

```bash
ycommand -c 'create-yuno id=broker_a realm_id=<realm A> yuno_role=mqtt_broker yuno_name=tenant_a'
ycommand -c 'create-yuno id=broker_b realm_id=<realm B> yuno_role=mqtt_broker yuno_name=tenant_b'
```

(realms-ports-two-realms-one-node)=
### 7.7 Ports, and two realms on one node

Two realms can run on one node when their yunos have no `id`, no
`<role>.<name>` and no port in common. The agent refuses an `id` of another
yuno (§7.6). Two yunos with the same role and name share their configuration
rows (§7.6), and nothing says it. The agent keeps the ports that it gives
unique on the node (below), but a port written by hand in a configuration is
not checked: a yuno whose port is in use does not listen, and tries again. So
a tool that plans the yunos of a node checks all three, and
`list-listening-ports` (below) shows what the node really listens on.

**The `id` of a yuno is not its port.** An `id` that is the main port of the
yuno (an `auth_bff` with the id `1804`) is a convention of the projects. The
agent does not read a port from it. The agent asks one thing of an `id`: that
it is unique on the node. Without an `id`, `create-yuno` gives the next
number of the topic (`1`, `2`, ...).

**The ports that the SDK uses on every node:**

| Port | Who | Use |
|---|---|---|
| `1991/tcp` on `127.0.0.1` | `yuneta_agent` | the local control plane (`ycommand` with no `-u`) |
| `1993/tcp` on `0.0.0.0` | `yuneta_agent` | the secure control plane (TLS and OAuth2) |
| `1992/udp` on `127.0.0.1` | `logcenter` | the logs of every yuno (the `to_udp` log handler) |
| `11100` to `11199/tcp` | the agent | the ports that the agent gives to public services of a realm with no range of its own (below): its attribute `range_ports` |

`yuneta_agent22` listens on no port. Both agents connect out to a control
center: the main agent to port 1988, agent22 to port 1989.

**The agent gives the ports of the public services.** A binary declares its
public services, and how a client connects to each one (`public_services` and
`service_descriptor` in its `main.c`, shown by `--print-role`). For each one,
`create-yuno` makes a row of the topic `public_services`. The port of a new
row is the first port of the range of the realm that no public service of the
node has, of any realm, and that no process of the node listens on. A realm
with no range uses the agent's `range_ports`. The `ip` is `127.0.0.1`, or the
`bind_ip` of the realm when the yuno is created with `global=1`. The url is
`<schema>://<ip>:<port>`. A new release of the yuno keeps the port of its
row. The delete of the yuno deletes the row and frees the port (7.45.0+, see
[`delete-yuno`](#yuno-lifecycle-delete-yuno)). A range with no free port refuses the `create-yuno` (*"no free port for
a public service in the range [[12100,12199]] of realm 'a.prod.example'"*),
and no row gets port 0:

```bash
ycommand -c 'create-realm id=a.prod.example realm_owner=a realm_role=prod realm_name=a realm_env=example range_ports=[[12100,12199]]'
ycommand -c 'update-realm id=a.prod.example range_ports=[]'      # the agent's range again
ycommand -c 'list-realms id=a.prod.example'                      # its range_ports
ycommand -c 'list-public-services'
# id  service      realm_id               yuno_role    yuno_name  ip         port   url
# 1   emailsender  utilities.example.com  emailsender  main       127.0.0.1  11100  ws://127.0.0.1:11100
```

A range is a list of ports and of `[first, last]` pairs, from 1 to 65535:
`[[12100,12199]]`, `[12100, [12200,12210]]`. `create-realm` and
`update-realm` refuse another one, with the reason. Two realms can have
ranges that overlap: the ports stay unique on the node. Up to 7.34.44 the
agent took the port after the highest port of the topic, in its own range,
and the range of a realm was not kept.

The yuno that offers the service reads its url from variables. At the
launch, the agent writes into the `global` of the yuno one entry for each of
its public services, `<service>.__json_config_variables__`, with `__url__`,
`__port__`, `__ip__`, `__realm_id__`, `__yuno_role__`, `__yuno_name__` and
`__yuno_service__`. So `emailsender` listens on its port, and no port is
written in its configuration:

```json
{"name": "emailsender", "gclass": "C_TCP_S", "kw": {"url": "(^^__url__^^)"}}
```

**A client names the service, not its port.** A yuno lists the services it
uses in `required_services`: in its binary, or in its configuration as
`yuno.required_services`. A name is `<service>`, or `<service>.<yuno_name>`
when more than one yuno offers that service. At the launch, the agent writes
one more configuration file for the client: the `connector` of each service
that it requires, with the same variables replaced. So the client connects to
the url of the service:

```json
{
    "__version__": "4",
    "yuno": {"required_services": ["__top_side__.2046"]}
}
```

The search for a required service takes the public service of the client's
own realm first, with that name, or with that name and that `yuno_name`.
When the client's realm has none, it takes one of any realm of the node, so
a link to another realm still works. So two realms on one node with the same
service and `yuno_name` each get their own. Up to 7.34.44 it was the first
one of the node, of whatever realm. A service that is not found is an ERROR
(*"required service NOT FOUND"*), and the yuno starts without its connector.

To give a public service a port by hand, change its row. Give the port and
the url together: the url is computed again only by the next `create-yuno` of
the yuno, from the port of the row. A new row never takes that port. Up to
7.34.44 a port outside the range made the next allocation fail (*"integer
not in list"*), and the new row got port 0:

```bash
ycommand -c 'update-public-service id=1 port=11150 url=ws://127.0.0.1:11150'
```

**What the node really listens on.** `list-listening-ports` gives one row
for each socket that a running yuno listens on, read from `/proc`: a tcp
socket in LISTEN, or a udp socket bound to a port below the ephemeral range
(`ip_local_port_range`), so the ephemeral ports of the clients are left out.
`service` names the public service whose port it is, or is empty (a port
written by hand). With `all=1`, it also gives the listening sockets of the
node that no yuno holds, such as the agent's own and nginx's, with `pid` 0
when their owner is another user. The filters `id`, `realm_id`, `yuno_role`
and `yuno_name` are optional. It is a command of the role `agent-read`. In
7.34.45 a closed leaf refuses it when its store had that role from an
earlier release, because the stored role does not have the new command.
From 7.34.46 the agent writes the grant of its leaf roles from its binary at
each start:

```bash
ycommand -c 'list-listening-ports'
# yuno_id  realm_id               yuno_role    yuno_name  pid      process      proto  ip         port   service
# 1        utilities.example.com  emailsender  main       1228631  emailsender  tcp    127.0.0.1  11100  emailsender
# 2        utilities.example.com  logcenter    main       1228634  logcenter    udp    127.0.0.1  1992
ycommand -c 'list-listening-ports all=1'           # also the agent's 1991, nginx's 80 and 443, ...
```

A yuno that runs but does not play has not opened its listeners yet.

**Variables in a configuration.** A string of a configuration can hold a
variable, `(^^name^^)`. Three rules decide whether it is replaced:

1. Where the variable is defined. A `__json_config_variables__` at the top
   level of a json text is replaced in that text alone, when the text is
   loaded, before the texts are merged. A
   `<service>.__json_config_variables__` in `global` is replaced after the
   merge, when that service is created, in the whole tree of the service.
   The variables of `gobj_global_variables()` go with it (`__yuno_id__`,
   `__realm_name__`, `__bind_ip__`, `__hostname__`, and the others that the
   command `global-variables` of a yuno shows).
2. The value must be a string. A variable whose value is a number is not
   replaced: `{"port": 5000}` leaves `(^^port^^)` in the text. Write
   `{"port": "5000"}`.
3. A variable with no value stays as it is, and nothing is logged. A url that
   still holds a `(^^...^^)` does not open.

The texts of a yuno are merged in this order, and a later one wins: the
`fixed_config` and the `variable_config` of its `main.c`, then the files
that the agent writes at the launch:

1. `global`, `environment` and `yuno`: the variables of the public services
   of the yuno, and the `node_variables` of the agent (an attribute of the
   agent's json, the same for every yuno of the node),
2. the link of the yuno to its agent,
3. the configuration of the yuno: ONE row, `<role>.<name>` at its
   `name_version` (no configuration of a realm is added to it),
4. the connectors of its `required_services`.

So a value for every yuno of a realm goes into the configuration of each
yuno, or into the public services. The agents use rule 1 for their link to
the control center: a node gives its agent another control center with this
in the agent's json file:

```json
"global": {
    "controlcenter.__json_config_variables__": {
        "__output_url__": "yunetacontrol.com:1988"
    }
}
```

---

## 8. `bind_ip` — the realm's listen address

The one truly per-realm operational knob. Default `127.0.0.1`
(loopback only). On production hosts you almost always want this changed
to the public IP or the internal IP where the realm must listen.

`bind_ip` is the IP **for the yunos in this realm to bind their
listening sockets to**, not a routing rule. The agent writes it into the
`yuno` section of the yuno at the launch, and a configuration reads it with
the variable `__bind_ip__` (§7.7): `"url": "tcp://(^^__bind_ip__^^):5000"`.
It is also the `ip` of a public service of a yuno created with `global=1`.

Set at create time, mutable via `update-realm`:

```bash
ycommand -c 'update-realm id=<name>.<role>.<env> bind_ip=10.0.0.5'
ycommand -c 'kill-yuno yuno_role=<role>'   # for each affected yuno
ycommand -c 'run-yuno'                     # pick up the new bind_ip
```

A change to `bind_ip` does **not** restart anything automatically.

---

## 9. Hierarchical realms (`parent_realm_id`)

The `realms` topic has a self-fkey `parent_realm_id` and a hook back to
the same topic. This permits a tree of realms (a parent realm with child
realms). Current runtime usage is limited — the field is mainly
informational (`controlcenter` displays the tree). Nothing in
`build_yuno_private_domain` walks the parent chain when it computes paths.
The working dir uses only the four immutable fields of the realm itself.

Treat it as metadata. Do not build infrastructure on the assumption that a
child realm inherits anything operational from its parent.

---

## 10. Sharp edges

### 10.1 The four pkey components are immutable

`realm_owner`, `realm_role`, `realm_name`, `realm_env`. There is no
rename. If you got one wrong, you must delete the realm (after deleting
its yunos) and re-create it.

### 10.2 `delete-realm` only refuses on *existence* of yunos, not on
*running* state

It iterates the `yunos` hook and bails if any rows exist. If you
`disable-yuno` everything and forget to `delete-yuno` first,
`delete-realm` still refuses. The error message tells you, but it can
be confusing the first time.

### 10.3 The on-disk realm directory can survive the realm

`delete-realm` removes the directory `/yuneta/realms/<owner>/<url>/` from
7.42.4. It survives a `delete-realm` of an older agent, one with
`record_only=1`, and a host migration. If you use the same realm coordinates
again, the new realm takes the old content. To see it, list the directory:

```bash
ycommand -c 'dir-realms'
```

### 10.4 No default realm bootstrap

The agent does not create a realm on first run. A brand-new agent with
no realm cannot run any yuno (the yuno create requires `realm_id`).
First action on a new host is always `create-realm`.

### 10.5 `realm_disabled` is advisory

The field exists in the schema and you can set it via the treedb tools.
Nothing in [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)'s start path checks it before running yunos of a
disabled realm. Do not trust it as a kill switch. It is information for
operators, not enforcement.

### 10.6 The deprecated `range_ports` and `last_port` on realms are *traps*

They are still in the schema. Code that "reads the port range of the realm"
reads stale data. The runtime ignores those fields. The real port pool is on
the agent ([`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)). If you find code that reads
`realm.range_ports`, that code has a bug. Correct it to read the pool of the
agent.

### 10.7 One agent per host means one port pool per host

If you need disjoint port pools for security or for audit, you need
**two agents** on the host, or two hosts. Realms alone cannot give you this.

### 10.8 The cert sync `reload-certs` event goes to all yunos

The agent does not filter a cert change by realm. Every yuno receives the
reload event and decides what to do with it. A yuno without TLS ignores the
event. A yuno with TLS reloads. To scope a cert change to one realm, you must
partition the yunos in another way, for example with cert paths in the
per-yuno config, which does not use cert sync.

---

## 11. Recipes

### 11.1 Create a realm for a new project

```bash
# 1. create the realm
ycommand -c 'create-realm id=widgets.prod.production realm_owner=acme realm_role=prod realm_name=widgets realm_env=production bind_ip=10.0.0.7'

# 2. list to confirm
ycommand -c 'list-realms'

# 3. … now you can create yunos against it
ycommand -c 'create-yuno realm_id=widgets.prod.production yuno_role=my_service yuno_name=instance_01'
```

### 11.2 Move all yunos out of a realm before deleting it

```bash
REALM_ID=widgets.prod.production

# disable each yuno
# (a leading `*` in the command makes ycommand print the answer's data as raw
#  JSON instead of a table; ycommand has no JSON option, `-j` is the jwt)
for y in $(ycommand -c "*list-yunos realm_id=$REALM_ID" | jq -r '.[].id'); do
    ycommand -c "kill-yuno    id=$y"
    ycommand -c "disable-yuno id=$y"
    ycommand -c "delete-yuno  id=$y whole=1"
done

# now the realm is empty: delete it, with its directory
ycommand -c "delete-realm id=$REALM_ID"
```

### 11.3 Change the bind_ip of a realm

```bash
REALM_ID=widgets.prod.production
ycommand -c "update-realm id=$REALM_ID bind_ip=10.0.0.99"

# update takes effect on next yuno start
for y in $(ycommand -c "*list-yunos realm_id=$REALM_ID" | jq -r '.[].id'); do
    ycommand -c "kill-yuno id=$y"
done
ycommand -c "run-yuno"
```

### 11.4 List which yunos belong to which realm

```bash
ycommand -c 'list-realms'                                 # all realms
ycommand -c 'list-yunos realm_id=widgets.prod.production' # one realm
ycommand -c 'list-yunos'                                  # all yunos with their realm_id
```

---

## 12. Code pointers

| What                                              | Where                                                              |
|---------------------------------------------------|--------------------------------------------------------------------|
| `realms` topic schema                             | [`treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c)                             |
| `create-realm` handler                            | [`yunos/c/yuno_agent/src/c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)                       |
| `update-realm` handler                            | [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)                                              |
| `delete-realm` handler                            | [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)                                              |
| Realm URL composition (`<name>.<role>.<env>`)     | [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)                                              |
| Yuno working-dir from realm                       | [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c) (`build_yuno_private_domain`)                |
| Agent's port pool                                 | [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)                                     |
| Agent's cert sync attrs                           | [`c_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/c_agent.c)                                                |
| `bind_ip` default                                 | [`treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c) (realms topic, `bind_ip` field)     |
| `parent_realm_id` self-fkey                       | [`treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c)                                 |
| `realms.yunos` hook                               | [`treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.46.0/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c)                                 |
