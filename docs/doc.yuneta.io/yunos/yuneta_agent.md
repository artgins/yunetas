(yuno-yuneta_agent)=
# `yuneta_agent`

The primary agent — the supervisor of a Yuneta node. It manages the lifecycle
of every other yuno (create / run / kill / update / delete), owns the realms
and their on-disk layout, exposes the control plane, and coordinates inter-yuno
communication. [`ycommand`](#util-ycommand), [`ystats`](#util-ystats), [`ylist`](#util-ylist) and [`ybatch`](#util-ybatch) talk to this yuno by
default.

(yuneta-agent-systemd)=
## Starting and stopping it: systemd

Since 7.25.22 the two agents run as native systemd units,
`yuneta_agent.service` and `yuneta_agent22.service`, independent of each
other. systemd starts them at boot and supervises the process that matters:
the agent's own watcher (which relaunches the agent if it crashes) is the
unit's main process, through `--pid-file`. The packages install and enable
both units.

```bash
systemctl status yuneta_agent            # state, main pid, last lines of its log
sudo systemctl restart yuneta_agent      # the main agent alone
sudo systemctl restart yuneta_agent22    # agent22 alone
journalctl -u yuneta_agent -n 50         # what systemd saw (start, stop, failures)
```

`service yuneta_agent ...` and `service yuneta_agent22 ...` reach the same
units. The SysV script is still installed, and under systemd it drives the
PAIR of units, as it always treated the two agents:

| `sudo /etc/init.d/yuneta_agent ...` | What it does |
|-------------------------------------|--------------|
| `start` | Starts the main agent's unit, then agent22's, once the main one is up (a broken binary never takes both down). |
| `stop` | Stops the main agent alone. agent22, the escape hatch, keeps running. |
| `restart` | Restarts the main agent, and starts agent22 if it was not running. |
| `status` | Reports both. |

What to know before touching them:

- **Starting a unit needs root**, as the SysV script always did (it ran
  `su - yuneta`). **Stopping does not**: `--stop` run as `yuneta` ends the
  agent in order, and its unit goes `inactive`.

  ```bash
  /yuneta/agent/yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json --stop
  ```

- **An agent started by hand runs OUTSIDE its unit.** `yuneta_agent --start`
  launched from a shell is a process of that shell: systemd does not see it,
  `systemctl status` says `inactive`, and the next boot is the unit's, not
  yours. To put it back, `sudo /etc/init.d/yuneta_agent start` (it stops the
  agent found outside and starts the unit) or `sudo systemctl restart
  yuneta_agent`.
- **A new agent binary is deployed with the unit**: move the binary into place
  and restart that unit, one agent at a time, never both.

  ```bash
  cp yuneta_agent /yuneta/agent/yuneta_agent.new
  mv /yuneta/agent/yuneta_agent.new /yuneta/agent/yuneta_agent
  sudo restorecon /yuneta/agent/yuneta_agent    # only on SELinux (RHEL / Rocky)
  sudo systemctl restart yuneta_agent
  ```

  On RHEL and Rocky, systemd cannot exec a file labelled `default_t`, and
  everything under `/yuneta` is: the package writes a `bin_t` rule for both
  agents into the policy (`semanage fcontext`, which requires
  `policycoreutils-python-utils` where `selinux-policy` is installed), and
  `restorecon` gives a file moved in by hand that label back -- a `mv` keeps
  the label of the source. Without it the
  unit dies with `203/EXEC` (*"Failed to locate executable ... Permission
  denied"*).
- **The yunos outlive a restart of their agent.** They are in the unit's
  cgroup, but a stop takes only the agent (`KillMode=process`). The journal
  says *"Found left-over process"* for them at the next start, which is that
  rule working.
- **A node built from source** (no package) gets the units by hand, from the
  repo's templates:

  ```bash
  sudo install -m 0644 packages/templates/yuneta_agent.service \
                       packages/templates/yuneta_agent22.service /usr/lib/systemd/system/
  sudo systemctl daemon-reload
  sudo systemctl enable yuneta_agent yuneta_agent22
  /yuneta/agent/yuneta_agent22 --config-file=/yuneta/agent/yuneta_agent22.json --stop
  sudo systemctl restart yuneta_agent22                      # agent22 first, then:
  /yuneta/agent/yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json --stop
  sudo systemctl restart yuneta_agent
  ```

  A development machine where the agents run as the developer adds a drop-in,
  `/etc/systemd/system/yuneta_agent.service.d/override.conf` (and the same for
  agent22), with `[Service]`, `User=<you>`, `Group=<you>`.

Why each line of the units is there (`Type=forking`, `KillMode=process`,
`Restart=no`, `ExecStop`, `ExecStopPost`) is in
[Entry point §4.7](#entry-point-systemd) and in the comments of the units themselves.

## Control plane ports

| URL | Purpose |
|-----|---------|
| `ws://127.0.0.1:1991` | Local, plaintext control plane (default for `ycommand`) |
| `wss://0.0.0.0:1993` | Secure control plane (TLS + OAuth2) |

## Connecting out to a control center

When the node has an owner (`node_owner` ≠ `"none"`), the agent starts an
outbound [`C_IEVENT_CLI`](#gclass-c-ievent-cli) client service named `controlcenter` and dials the
control center. The remote URL is assembled from config variables:

```
tcps://(^^__sys_machine__^^).(^^__node_owner__^^).(^^__output_url__^^)
```

that is, `tcps://<machine>.<node_owner>.<output_url>`, where `__output_url__`
defaults to `yunetacontrol.com:1988` (1994 up to 7.30.3), and the link trusts
only `/yuneta/agent/certs/controlcenter.crt`. With an empty/`none` owner the
agent does not dial out.

The package installs `/yuneta/agent/yuneta_agent.json` with the owner and
nothing else (7.44.1+), so a new node connects to no control center:

```json
{
    "environment": {
        "node_owner": "none"
    }
}
```

To connect the node, write your owner there, in this file and in
`yuneta_agent22.json`, and restart the two agents. An install with
`YUNETA_OWNER=mycompany` writes it for you.

A node points its agent at another control center from the same file
(7.30.5+), with the same key the agent's `main.c` uses for the default:

```json
"global": {
    "controlcenter.__json_config_variables__": {
        "__output_url__": "yunetacontrol.com:1988"
    }
}
```

A top-level `__json_config_variables__` in that file changes nothing: its scope
is the file itself, and the agent's urls are in `main.c`. The input urls
(`ws://127.0.0.1:1991`, `wss://0.0.0.0:1993`) cannot be changed from the file.

**The agent shows who it is with its own key** (7.30.10+). On the link to the
control center the agent presents its own pair,
`/yuneta/agent/certs/yuneta_agent.{crt,key}`, as the client certificate. Each
node makes that pair for itself (see *The agent's own certificate* in the
installation guide). The control center pins the node's uuid to the key once an
operator accepts it ([`controlcenter`](controlcenter.md), "Each node's key"). A
node with no pair cannot open that link: the connection fails and says so in
the log, and the agent's unit makes the pair again at its next start. Since
7.30.11 the accepted key is also the agent's login: the agent needs no token
(`controlcenter.jwt`) in its json, and the package's template carries none. A
new node connects with its key, and appears in the control center's
`list-nodes` as `knocking` until an operator accepts it with the key the node
gives: its install prints it, and so does `yuneta-agent-cert key` on the node.

**The agent verifies who asks** (7.30.9+). The control center forwards an
operator's command with an **operator assertion**: a short token that the
control center signs for this node (`aud` is the node uuid), and that names
the operator (`sub`). The agent verifies the assertion with the control
center's public key (`Authz.assertion_jwks` in its `main.c`). Then it takes
the `sub` as the operator, and ignores the `__username__` that the control
center wrote.

- A command with no assertion is of the principal `controlcenter`. Examples
  are a control center with no key, or a request with no user.
- A bad assertion is refused: another key, another node, or expired by more
  than the day of leeway (`Authz.assertion_time_leeway`).

The agent accepts the day of leeway because a box whose clock drifts must
still take its control center's commands. To take the control center's word
again, put this in the json file:

```json
"global": {
    "controlcenter.verify_operator": false
}
```

See [`C_IEVENT_CLI`](#gclass-c-ievent-cli) and
[`C_AUTHZ`](#gclass-c-authz). See [`controlcenter`](controlcenter.md) for the
signing side.

The users and roles of the agent are also those of `agent22`: `agent22`
reads the store of the agent. The roles that the agent seeds for
`agent22`, and how a node links a user to them, are in [`yuneta_agent22`:
Permissions](#agent22-permissions).

## Audit files

The agent writes every command that it runs to a daily audit file in
`/yuneta/realms/agent/agent/audit/` (`use_audit_command_file`, on by default).
**An agent whose commands cannot be audited at start does not run.** If the
agent cannot make the `audit` directory, or cannot create or open the file in
it, at start, it stops, as a yuno whose file log cannot open. The cause goes to
stdout and syslog, and the watcher relaunches the agent until the cause is
fixed: 2 s after the first stop, then at a growing interval, up to one
relaunch a minute ([Entry point §4.3](#entry-point-watcher)).
The causes are a disk with no space left (`ENOSPC`: the
`min_free_disk_percentage` threshold is not checked at start), a read-only
file system, the permissions or the owner of `/yuneta/realms/agent/agent/` or
of `audit/`, or a file with the name `audit` in place of the directory:

```text
rotatory_open(): Cannot create '/yuneta/realms/agent/agent/audit' directory, Read-only file system
rotatory_open(): Cannot create '/yuneta/realms/agent/agent/audit/302-29_10_2026.log' file, Permission denied
```

Up to 7.29.3 an `audit` directory that the agent failed to make gave the agent no
path, and the agent ran with no audit of commands. The only trace was
*"path EMPTY"* in syslog. The path itself is always built: its root
(`/yuneta`) and domain (`realms/agent/agent`) are in the fixed configuration
of the agent. If it cannot be built, the agent logs one ERROR, *"Command
audit: the path of the audit file cannot be built, the agent does not run"*,
with the parts of the path (`root_dir`, `domain_dir`, `subdir`, `filename`),
and stops the same way.

**Once the agent runs, a failure of the audit does not stop it**: the
commands go on running, without their records.

- When the free space of the disk goes below `min_free_disk_percentage`
  (default 20 %), the audit stops writing and drops the records. Syslog has
  one line when it stops and one when it writes again, with the number of
  records dropped. The free space is checked again every few records.
- When the file of a new day (or of a size rotation) cannot be made or
  opened, syslog has one line, and each next record tries again. Syslog has
  one more line when the file is open again.

To run the agent with no audit, set `agent.use_audit_command_file` to
`false` in the `global` of `/yuneta/agent/yuneta_agent.json`, and restart the
agent. If the file has a `global`, write the key inside it. Do not add a second
`global`: a JSON object keeps only one of two keys with the same name, so the
other keys are lost. With the packaged file:

```json
{
    "global": {
        "agent.use_audit_command_file": false
    },

    "environment": {
        "node_owner": "none"
    }
}
```

- A read-only command (`list-*`, `view-*`, `stats`, `nodes`, `help`, …) is
  recorded with the command, the date and the user only. A command with a
  `__reset__` value (`stats-yuno stats=__reset__`) is not read-only.
- Any other command also gets its `source` (the console purpose and each
  inter-yuno hop: role, yuno, service, user, host) and its parameters.
- A `content64` (a binary, a config) is never written: only its size and the
  sha256 of the decoded content.
- A secret (a parameter named like `password`, `pwd`, `secret`, `token`, `jwt`,
  `api_key`, `cookie`, `authorization`, `private_key`, …) is never written:
  its value is `<redacted>`, whatever else the name holds: `api_key_max`,
  `token_mode` and `token_endpoint` are redacted here, while the traces show
  them (a name ABOUT a credential: `is_secret_name_any()`. Up to 7.25.21 the
  record wrote them in clear). So is whatever `mask_secrets_inline()` masks in
  a string, by the same rules and the same function (`mark_secrets_inline()`):
  a JWT or a JWE (two parts or more), the credential after `Bearer` or
  `Basic`, a `name: value` of a secret's name (`X-Auth-Token: x` is
  `X-Auth-Token: <redacted>`), every word of a password written with blanks,
  and, stricter than the SDK, the word after `Bearer ` whatever it is. Up to
  7.26.9 the record's JWT was three parts exactly, and a JWE was written in
  clear. Wherever they are: also in the `user`, the hops of
  `source`, the console purpose and the console name, which a peer sends
  (a field of those longer than 1024 bytes is written as its size and
  sha256 only). For example a hop whose user is a JWT and whose host has
  4095 bytes is written `"user":"<redacted>"`,
  `"host":"<4095 bytes, not scanned, sha256:HEX>"`.
- The command word is taken as the command parser takes it (any case,
  quotes, aliases): `WRITE-TTY` and `EV_WRITE_TTY` are `write-tty`.
- The scan of a command is one pass in linear time, and one record scans at
  most 128 MB: a longer string is written as its size and sha256 only.
- Every record is flushed to the file before the command runs.
- A console keystroke (`write-tty`) keeps only the fact: who, when, which
  console, how many writes and bytes. Nothing of what was typed, not even a
  hash. The writes of one user into one console make one burst of up to 60
  seconds: its first write is recorded at once, the rest in one record when
  the burst ends.

```json
{"command":"list-yunos","date":"2026-09-24T10:00:00.000000000+0200","user":"operator@example.com"}
{"command":"install-binary id=auth_bff content64='<33554432 bytes sha256:401b36b9…>'","date":"…","user":"yuneta","kw":{}}
{"command":"set-user-pwd username=bob password=<redacted>","date":"…","user":"yuneta","kw":{}}
{"command":"write-tty","date":"…","user":"operator@example.com","console":"console-1","writes":1,"bytes":1}
{"command":"write-tty","date":"…","user":"operator@example.com","console":"console-1","writes":212,"bytes":230,"until":"…"}
```

Up to 7.25.4 an `install-binary` of a 32 MB yuno wrote 134 MB (the base64 three
times). Now it writes about 500 bytes.

A day that crosses `max_megas_audit_file` (500 MB) continues in `.OLD.1`,
`.OLD.2` and so on. No piece of a day is removed. The attribute `audit_keep_days`
(default `7`, `0` = keep all) is the retention: at start, and when a new audit
file begins (inside the write of its first record, also while the disk is
below `min_free_disk_percentage`), the agent removes the
audit files older than that and logs one INFO line with their names. Only
files with the name shape of the audit mask are removed. A clock set back
across midnight empties no audit file. For example, to keep 30 days, put this in
`/yuneta/agent/yuneta_agent.json` and restart the agent:

```json
{
    "global": {
        "agent.audit_keep_days": 30
    }
}
```

An old `audit/` directory from 7.25.4 or earlier needs no manual cleaning: the
first start removes what is older than `audit_keep_days`. Details and the full
list of read-only commands in [the agent's audit files](#agent-audit-files).

## Listing the node's directories

The `dir-*` commands list a directory tree of the node: `dir-yuneta`,
`dir-realms`, `dir-repos`, `dir-store` (`subdirectory=` below `/yuneta`,
`/yuneta/realms`, `/yuneta/repos`, `/yuneta/store`, and `match=` a regular
expression of the names), `dir-logs` and `dir-local-data` (`id=` of a yuno).
The data is the list of full paths, sorted:

```bash
ycommand -c 'dir-store subdirectory=mqtt_broker match=.*\.json'
```

A tree that cannot be listed -- the directory does not exist, cannot be
opened or cannot be read, a `match` that is not a regular expression, no
memory for an entry -- answers `-1`, and says which directory. The cause is
in the agent's log:

```text
-1: yuneta_agent^agent: cannot list '/yuneta/store/nope', see the log
```

Up to 7.25.4 each of them answered an EMPTY list with result `0`, which reads
as "the directory is empty". A SUBdirectory the agent cannot open is skipped,
as before. (`tests/c/helpers/test_dir_listing`.)

## Deleting records: the `delete-*` commands

Five commands delete records of the agent's treedb, and **each one needs an
`id=`**. Without it the filter is empty and selects every record of the
topic, so the command refuses (*"delete-config needs an id: without one it
selects every configuration"*). Up to 7.29.3 they ran: `delete-binary force=1`
with no id deleted every binary, those in use too.

| Command | Deletes | Also |
|---|---|---|
| `delete-binary` | a binary record and its directory `/yuneta/repos/<tags>/<role>/<version>`, or, without `version=` or with the primary's, **every version** of the id | `version=`, `force=1`, `record_only=1` |
| `delete-config` | a configuration, or, without `version=` or with the primary's, **every version** of the id | `version=`, `force=1` |
| `delete-yuno` | a release of a yuno, or the yuno. It deletes the release of the primary, when there are others, only with `whole=1`. With the last release go the public services of the yuno, and their ports are free (7.45.0+) | `yuno_release=` or `whole=1` (one of them, not both), or [`out_of_snap=<snap>`](#yuno-lifecycle-out-of-snap) with no `id`, `force=1` |
| `delete-realm` | a realm with no yunos, and its directory `/yuneta/realms/<owner>/<realm>` (7.42.4+, see [below](#yuneta-agent-delete-realm)) | `force=1`, `record_only=1` |
| `delete-public-service` | a public service | `force=1` |

```bash
ycommand -c 'delete-binary id=emailsender version=7.29.2'
ycommand -c 'delete-config id=emailsender version=3'
ycommand -c 'delete-yuno id=7601 whole=1'
ycommand -c 'delete-yuno out_of_snap=before-new-gates'   # the yunos created after that snap (7.45.0+)
ycommand -c 'delete-realm id=stress.example.com'
ycommand -c 'list-public-services'            # the id of a public service is a number
ycommand -c 'delete-public-service id=3'
ycommand -c 'delete-config version=3'         # refused: no id
```

`delete-binary` and `delete-config` without `version=` delete the record of
**every** version of the id, not only the primary's: the delete of the primary
takes the whole key, and so does `version=` with the primary's own version.
Then every version taken is checked by the guards, `delete-binary` removes the
directory of each, and the answer counts them all. Up to 7.29.3 the directories
of the versions that were not the primary stayed in `/yuneta/repos`. To remove
one version and keep the others, name a version that is not the primary
(`list-binaries-instances`, `list-configs-instances`).

The "in use" guard reads the `yunos` of **every** version taken. Each version
has its own list: a yuno is linked to the version it was created on
(`create-yuno … role_version=1.0`). The lists can overlap: a version installed
later starts with a copy of the list of the primary at its install (a new
version of a record takes the links of the primary), so it can name yunos that
use another version. A yuno that two lists name counts once. Up to 7.29.3 only
the list of the record given was read, so a yuno that used an older version
did not stop the delete of the primary, which took that version too:

```bash
ycommand -c 'delete-binary id=my_role'
# my_role 1.0 is used by a yuno, 2.0 (the primary) by none: refused
# "…: cannot delete binary 'my_role': the delete of its primary takes its 2 versions, and 1 yunos use it (use force=1 to override)"
```

The delete of ONE version (not the primary) counts only the yunos that use
THAT version (`role_version` for a binary, `name_version` for a
configuration). So a version whose list it took from the primary, and that no
yuno uses, is deleted:

```bash
# my_role 1.0 is used by yuno y9; 2.0 was installed after y9 was created, so
# its list names y9 too; 3.0 is the primary
ycommand -c 'delete-binary id=my_role version=2.0'   # deleted: y9 uses 1.0
ycommand -c 'delete-binary id=my_role version=1.0'   # refused: y9 uses it
```

`delete-yuno yuno_release=` with the release of the **primary** is not one
release: the delete of the primary takes every release of the yuno. When the
yuno has other releases, the command refuses it and asks for `whole=1`. Up to
7.29.3 it deleted every release. `yuno_release=` and `whole=1` together are
refused, whatever the release: the command does not guess which delete was
meant. Up to 7.29.3 `whole=1` with a release other than the primary's deleted
that release only:

```bash
ycommand -c 'delete-yuno id=7601 yuno_release=1.1.0-2'   # a release behind the primary: deleted
ycommand -c 'delete-yuno id=7601 yuno_release=1.2.0-2'   # the primary's, with others: refused
ycommand -c 'delete-yuno id=7601 whole=1'                 # the yuno and every release
ycommand -c 'delete-yuno id=7601 yuno_release=1.1.0-2 whole=1'   # refused: one or the other
```

A record that a snap holds is not deleted without `force=1`, because its
delete breaks the rollback to that snap. The command answers `-1` with the cause, and
the agent logs a WARNING without a stack. Up to 7.34.43 the treedb logged it
as an ERROR with a stack. A cleanup of old releases on a node logged one ERROR
for each release that a snap kept:

```bash
ycommand -c 'delete-config id=gate.main'
# -> "…: configuration 'gate.main' version '2' NOT deleted: Cannot delete 'gate.main'
#     of topic 'configurations': a snapshot still holds it; before it, 0 configurations deleted"
ycommand -c 'delete-config id=gate.main force=1'          # deleted: the snap loses it
```

`delete-binary` first checks the tag of each version in memory, and answers
*"referenced by snap N (rollback)"*. A version saved after the shot carries no
tag in memory, so the treedb refuses it, as above.

A snap tags the newest version of each binary and of each configuration, and a yuno of the snap can run with an older one. So
the two commands also look at the yunos of each snap. They refuse the version that one of them runs with:

```bash
ycommand -c 'delete-binary id=gate version=1.0'
# -> "…: cannot delete binary 'gate' 1.0: the yuno gate^main of the snap 'pre-2.0' runs with it (rollback).
#     Use force=1 to delete anyway (that snap does not start the yuno then)"
```

Up to 7.48.1 that version was deleted, and that snap did not start the yuno. When you do not need the snap any more, `remove-snap`
releases what it holds.

While a snap is active, what was made after the shot is deleted or refused, and it depends on its `id`:

- **A new version of a yuno, a binary or a configuration that the snap has** is deleted. This is how you end
  [the way back of a deploy](#dy-recipe-rollback): with the snap active, delete the bad version, and only then run
  `deactivate-snap`. In the other order, `deactivate-snap` starts the bad version again.
- **An `id` that the snap does not have** is refused, because the agent has only the records of the snap. For a yuno
  there is [`delete-yuno out_of_snap=<snap>`](#yuno-lifecycle-out-of-snap). For a binary or a configuration, deactivate the
  snap first, when nothing bad waits for a promotion. Up to 7.44.5 the answer was *"node not found"*, and the agent logged
  two ERRORs.

```bash
ycommand -c 'delete-config id=gate.main version=3'        # a new version of an id of the snap: deleted
ycommand -c 'delete-config id=gate.new version=1'         # an id that the snap does not have: refused
# -> "…: cannot delete configuration 'gate.new': the active snap does not have it.
#     Deactivate the snap first (deactivate-snap)"
ycommand -c 'deactivate-snap'                             # it starts the yunos of the node again
ycommand -c 'delete-config id=gate.new version=1'         # deleted
```

A delete that takes the whole yuno also removes the attributes the yuno saved
of its own. That is `delete-yuno whole=1`, and `delete-yuno yuno_release=`
with the yuno's only release (since 7.30.24, and up to 7.30.23 only `whole=1`
removed them). The attributes are the file of the persistent attrs of its
`C_YUNO`, `<domain_dir>/data/C_YUNO-<yuno_name>-persistent-attrs.json` (its trace
levels, and what was written to its `__yuno__` with persistence). An INFO
*"Saved attrs of a yuno deleted whole removed"* names the path. The rest of
its data stays. Up to 7.30.22 the file survived the delete, and a yuno created
again with the same id started with the old trace on and `traced` false:

```bash
ycommand -c 'trace-on-yuno id=7601 level=machine'
ycommand -c 'kill-yuno id=7601'
ycommand -c 'delete-yuno id=7601 whole=1'
# removed: /yuneta/realms/<owner>/<realm>/<role>^7601/data/C_YUNO-<name>-persistent-attrs.json
ycommand -c 'create-yuno id=7601 realm_id=<realm> yuno_role=<role> yuno_name=<name>'
ycommand -c 'run-yuno id=7601'      # starts with no trace
```

The same with the yuno's only release (`list-yunos id=7601` shows one row):

```bash
ycommand -c 'kill-yuno id=7601'
ycommand -c 'delete-yuno id=7601 yuno_release=1.2.0-2'   # its only release: the yuno is gone
# removed: /yuneta/realms/<owner>/<realm>/<role>^7601/data/C_YUNO-<name>-persistent-attrs.json
```

The agent knows the `domain_dir` it gives a yuno, not one fixed in the yuno's
binary: `logcenter` and `webstats` save in `realms/agent/<role>` whatever
their id, so their file is not removed. Reset their trace with
`trace-off-yuno` while the yuno runs, before `kill-yuno`. `delete-yuno`
refuses a running yuno, and `trace-off-yuno` of a stopped yuno changes
nothing (it answers -1, *"not connected to the agent"*):

```bash
ycommand -c 'trace-off-yuno id=7602'     # 0: the yuno runs, its saved trace is reset
ycommand -c 'kill-yuno id=7602'
ycommand -c 'delete-yuno id=7602 whole=1'
```

The `data` of a `delete-binary` answer has one item per version taken, with
its files and whether the agent removed them:

```json
[{"id": "emailsender", "version": "7.29.2", "files": "/yuneta/repos/yuneta/utils/emailsender/7.29.2", "removed": true}]
```

A directory the agent cannot remove has `"removed": false`, and so has one it
cannot look at (it cannot tell whether the directory is there, for example
without permission on a parent directory). A directory that is not there is
`"removed": true`: its path does not exist, or a part of it is not a
directory (`ENOTDIR`: then no directory can be at that path). The error is in the log, the record is deleted all the same, and the answer is an error
(`-1`) that counts the records deleted and names the directories to remove by
hand: *"…: 1 binaries deleted, 1 of them with files the agent could not remove
(see the log): remove them by hand: ["/yuneta/repos/yuneta/utils/emailsender/7.29.2"]"*.
Up to 7.29.3 a failed removal was not looked at, and the answer said only
*"1 binaries deleted"*. A directory that the agent failed to look at was not
removed and was not named.

(yuneta-agent-delete-realm)=
From 7.42.4, `delete-realm` removes the directory of the realm too. It has what
the deleted yunos of the realm left there: their saved attributes, their
configurations and their logs. **The delete cannot be undone.** Before it, make
sure that nothing there is necessary, for example the account of an
`emailsender`. To keep the directory, use `record_only=1`:

```bash
ycommand -c 'delete-realm id=stress.example.com'
# -> 1 realms deleted, and the directory: ["/yuneta/realms/example/stress.example.com"]
ycommand -c 'delete-realm id=stress.example.com record_only=1'
# -> 1 realms deleted, the record only (record_only=1), the directory stays: ["/yuneta/realms/example/stress.example.com"]
```

The command does not touch the stores of the yunos (`/yuneta/store`), nor what
`logcenter` and `webstats` keep in `/yuneta/realms/agent`. A symbolic link in the
directory is removed, and what it names stays. When the agent cannot remove the
directory, the realm is deleted all the same, and the answer is an error (`-1`)
that names what to remove by hand. A delete that is refused removes nothing.

Two realms of one owner can have the same directory, because it joins the names
with dots: `a.b`, `c`, `d` and `a`, `b.c`, `d`. While the other realm exists, the
directory stays, and the answer says it.

Up to 7.42.3 the directory stayed, and a realm created again with the same names
took its old content.

A delete that the treedb refuses stops there, and the answer names it, with
its cause and what was deleted before it, which is in the `data`:
*"…: binary 'emailsender' version '7.29.2' NOT deleted: <cause>; before it,
0 binaries deleted"*. `delete-config`, `delete-realm` and
`delete-public-service` answer the same way, and their `data` lists only
what was deleted. Up to 7.29.3 the answer was the cause alone, the `data` of
`delete-realm` and `delete-public-service` named the record that failed as
if deleted, and `delete-config` lost its `data` (a leak in the agent).

The `<cause>` is what the delete logged as an ERROR. When it logged none,
the cause is *"(see the log)"*: the treedb refuses a record that still has
links with a WARNING (*"has down links"*, *"has up links"*), and the
WARNING is in the log. For example
*"…: realm 'r2' NOT deleted: (see the log); before it, 0 realms deleted"*.
Up to 7.29.3 that cause was empty, or the cause of an older, unrelated
failure. `delete-yuno` gives the same cause, and so do the creates and
updates that answer one: `create-realm`, `update-realm`,
`update-public-service`, `install-binary`, `update-binary`,
`create-config`, `update-config` and `create-yuno` (for example
*"…: Cannot create realm: (see the log)"*). Up to 7.29.3 those named an
empty cause, or the cause of an older failure, when the treedb refused
with a WARNING.

`delete-binary record_only=1` deletes the record and leaves its files, and
says where they are, in the comment and in the `data` (`"removed": false`):
*"… remove its files by hand: ["/yuneta/repos/yuneta/utils/emailsender/7.29.2"]"*. The guards of each
command (in use, tagged by a snap, running) are in
[the yuno lifecycle](../../../yunos/c/yuno_agent/YUNO_LIFECYCLE.md).

Other commands act on EVERY record when they have no filter, by design:
`kill-yuno`, `run-yuno`, `command-yuno` and the rest of the list in
[bulk when unfiltered](#agent-bulk-commands).

## A `content64` that is not what it must be

A `create-config` or `update-config` whose `content64` decodes to nothing,
or to text that is not json (its `#^^` comments removed), answers `-1`
*"…: Bad json in content64"*. The log gets ONE WARNING with the position of
the error and the length, and nothing of the content: a config holds keys
under names that no mask knows.

```text
create-config id=x content64=aGVsbG8=
-1 "yuneta_agent^node: Bad json in content64"
WARNING {"msgset": "Parameter", "msg": "content64 of a config is not json, refused",
         "command": "create-config", "error": "'[' or '{' expected", "line": 1, "column": 5, "len": 5}
```

Up to 7.30.26 these were ERRORs with a stack (*"len is ZERO"*, *"json_loads()
FAILED"*), and a dump of the whole config.

The comments of a config (`#^^` to the end of the line) are cut and the lines
joined before it is read. A config that is json as it is, but not once its
comments are cut, has a `#^^` inside a string: the WARNING says so, with the
place of that mark (up to 7.30.26 it said *"not json"*, with an empty error
and no position).

```text
create-config id=x content64=<base64 of {"__version__": "1", "pw": "ab#^^cd"}>
-1 "yuneta_agent^node: Bad json in content64"
WARNING {"msgset": "Parameter",
         "msg": "content64 of a config is not json once its comments are removed, refused",
         "command": "create-config", "comment_mark": "#^^", "line": 1, "column": 31, "len": 37}
```

A config must be a json object, and its `__version__` and `__description__`
strings. Another shape answers the same `-1`, with ONE WARNING (*"content64 of
a config is not a json object, refused"*, or *"content64 of a config with a
key of its own that is not a string, refused"* and the `key`). Up to 7.30.26
it was *"path MUST BE a json str"*, an ERROR with a stack, up to two per
order.

```text
create-config id=x content64=<base64 of [1, 2]>
create-config id=x content64=<base64 of {"__version__": 5}>
```

A `gbuffer` key (the name of the binary field of a kw) is dropped from the
config, with one WARNING, wherever it is, and also when the comment cut makes
it: `"gbu` and `ffer"` on two lines, or `"gbu#^^ a comment` and `ffer"`.
Up to 7.30.26 only the key written whole was dropped, and those two were
stored.

A `write-tty` to a `name` that is no open console, or to a service that is
not a console (`__yuno__`, `agent`), logs one WARNING (*"console not found"*,
*"not a console"*) and answers `EV_TTY_CLOSE` with that `name`. One without
`content64` logs one WARNING (*"content64 required"*) and is dropped. Up to
7.30.26 `name=__yuno__` gave *"Event NOT DEFINED in state"* with a stack,
`name=agent` made the agent send the write to itself, and a missing
`content64` was an ERROR.

## A binary that does not answer, a file that is not a file, a command that is not there

`install-binary` and `update-binary` run the uploaded binary once, as
`<binary> --print-role`, to read its role and version. The agent waits for
that answer and does nothing else meanwhile, so the binary has
`timeout_print_role` milliseconds to give it (default 10000, 0 is no limit,
as up to 7.33.0, when a binary that did not end held the agent for as long
as it ran). Over it the binary is killed with everything it started (its
process group), the command answers `-1`, and the log says why:

```text
install-binary id=mqtt_broker content64=<the binary in base64>
-1 "yuneta_agent^node: It seems a wrong yuno binary"
ERROR {"function": "run_command_timeout", "msgset": "OS",
       "msg": "Command killed: it did not end in its time",
       "command": "'/yuneta/realms/agent/agent/temp/mqtt_broker' --print-role",
       "pid": 4711, "timeout_ms": 10000}
```

A healthy yuno answers `--print-role` in milliseconds. On a node so loaded
that 10 s is short, raise it in the agent's config:

```json
{
    "global": {
        "agent.timeout_print_role": 30000
    }
}
```

The commands of the certificates, of nginx and of the SPAs run programs
too: `node-certs`, `nginx`, `systemctl`, `cp`, `rm` and `tar`. The agent also
runs the start of each yuno, the copy of the certificates and its
`startup_command`. The agent waits for them in the same way. These attributes
give the milliseconds that they have, and 0 is no limit:

| Attribute | Default | The programs |
|---|---|---|
| `timeout_shell_command` | 20000 | One program of a command: `node-certs`, `nginx -t`, `systemctl`, the copy of a configuration, an `rm`. |
| `timeout_unpack_gui` | 120000 | `upload-gui`, when it measures a bundle and when it unpacks it. |
| `timeout_run_yuno` | 30000 | The start of a yuno: `run-yuno`, and each yuno that the agent launches by itself. A yuno goes to the background in milliseconds. |
| `cert_sync_copy_timeout` | 60000 | `cert_sync_copy_cmd`, the copy of the certificates every 15 minutes. |
| `timeout_startup_command` | 0 | `startup_command`, when the agent starts. |

```json
{
    "global": {
        "agent.timeout_shell_command": 60000,
        "agent.timeout_unpack_gui": 300000
    }
}
```

When a program does not end in its time, the agent kills it, the log has the
same ERROR, and the command says it:

```text
list-certbot-certs
-1 "yuneta_agent^node: node-certs list failed: it did not run, or did not end in its time (see the log)"
```

A yuno whose start does not end is taken as not launched. `run-yuno` says it, and
the row of the yuno in `check-yunos` has the cause:

```text
run-yuno id=7601
-1 "yuneta_agent^node: 1 yuno(s) not launched: their start FAILED (check-yunos says why)"

check-yunos
"id": "7601",
"end": "not launched",
"end_exit_code": -1,
"end_last_error": "It did not start: it was not run, a signal ended it, or its start did not end in timeout_run_yuno (the log of the agent says which)"
```

Each program has its own time, and the agent waits for one after the other. With
a disk that does not answer, a `run-yuno` of 10 yunos holds the agent for 10
times `timeout_run_yuno`, 5 minutes. After 60 seconds the watcher of the agent
writes *"The event loop of the yuno is blocked"* in the log. It does not restart
the agent, unless you set `restart_loop_blocked`.

Up to 7.44.5 the start of a yuno, the copy of the certificates and the
`startup_command` had no limit. If one of them did not end, the agent waited for
it and did nothing else: no answer to a command, and no link to the control
center. And a `run-yuno` whose yuno failed to start answered *"Yuno not found to
run"*.

The agent cannot kill a program of root (what `sudo` runs). It stops waiting
for it, and the program ends by itself. Up to 7.34.57 these programs had no
limit: one that did not end held the agent.

`read-file`, `read-json` and `read-binary-file` read **regular files** only.
A FIFO, a socket, a device or a directory under `/yuneta` answers a negative
result that says *"not a regular file"*, at once. Up to 7.33.0 the agent
opened whatever the path was: a FIFO with no writer held it in `open()`
until somebody wrote to it.

```text
read-file filename=/yuneta/store/queue.fifo
-1 "yuneta_agent^node: cannot read '/yuneta/store/queue.fifo': it is not a regular file"
read-binary-file filename=/yuneta/store/queue.fifo
-202 "yuneta_agent^node: Cannot open '/yuneta/store/queue.fifo', not a regular file"
```

`replicate-node`, `upgrade-node` and `replicate-binaries` are in the command
table and **are not implemented in v7** (their code is the v6 one, commented
out). They answer `-1` *"…: replicate-node is not implemented"*. Up to 7.33.0
they answered nothing, and the requester waited for its own timeout. To move
binaries and configurations between nodes use `yunetas sync-binaries` and
`yunetas sync-configs`.

## Consoles

`open-console` opens a console (a pseudo terminal running `process`) and
routes it to who asked: a session of the agent, or the control center's link.
Another `open-console` of the same `name` adds a route, and every route gets
the console's `EV_TTY_OPEN`, its output (`EV_TTY_DATA`) and its
`EV_TTY_CLOSE`:

```bash
ycommand -c 'open-console name=c1 process=bash cwd=/yuneta'   # this session gets c1
ycommand -c 'open-console name=c1'                            # another session joins it
ycommand -c 'write-tty name=c1 content64=bHMK'                # both get the output of `ls`
ycommand -c 'close-console name=c1'                           # both get EV_TTY_CLOSE
```

A `write-tty` asks its operator for the permission `open-console`
(7.32.5+): who can open a console can type in one. A key that is refused
logs one WARNING (*"write-tty refused: no permission to open-console"*, with
the `username`) and answers `EV_TTY_CLOSE` with that `name`. The console goes
on for its other routes. Up to 7.32.4 `write-tty` asked no permission: a
user with any role of the agent typed in the console of an operator with
`root` if the user knew the name of the console.

Deploy the control center before the agents. Through the control center,
the operator of a `write-tty` is the `sub` of its operator assertion, and a
control center of 7.32.5 or later sends one with `write-tty`. An older one
sends none. Then the agent takes the key as of the principal
`controlcenter`, which is no user of the node, and refuses every key.

The agent sends them as it sends its answers: an inter-event, with
`EV_SEND_IEV`, to the channel of the session or to the link, while it is
listening. Up to 7.30.26 a console opened by a session never reached it: the
agent sent the events to the session's channel, which takes no such event (an
ERROR *"Event NOT DEFINED in state"* with a stack per frame).

### Whose console it is

A console belongs to the route that **opened** it. The routes that join it
come and go:

- A session that only **joined** the console leaves: its route goes off the
  console, and the console goes on for the others.
- The session that **opened** the console leaves: the console is closed (its
  process is killed), and every session still joined gets its
  `EV_TTY_CLOSE`.
- Through the control center, the link is one route for all its operators,
  and it stays while the link comes and goes: a console opened through the
  control center lives until `close-console`, or until its process ends.

```bash
# session A
ycommand -c 'open-console name=j1 process=bash cwd=/yuneta'
# session B joins, and leaves: j1 goes on for A
ycommand -c 'open-console name=j1'
# A leaves: B (if it is still joined) gets EV_TTY_CLOSE of j1
```

A route is tied to the **session**, not to the name of its channel: the
channels of the agent are a pool, and the next session of a channel never
gets the console of the last one, whatever card that session presented (a
session that presented the card of a yuno too). Up to 7.30.26 a session that
only joined a console closed it for everybody when it left, without telling
them, and the console of a session that presented the card of a yuno outlived
it and wrote to the next session of its channel. A route that is not
listening (the link to the control center out of session) is said once, an
INFO *"requester gone before its answer, answer dropped"*, not once per
chunk of output as up to 7.30.26.

### A session that reads slowly, or not at all

A console has **flow control**. When a route of it (a session, or the link to
the control center) has `console_pause_tx_queue` messages or more waiting in
its transport (default `256`, and a message carries up to 1 KB of output, about
2 KB on the wire), or `console_pause_tx_bytes` bytes or more (default
`1048576`, measured as the transport's `cur_tx_bytes`), the console stops reading its
terminal: the process behind it waits on its write,
as behind an ssh that does not read, and nothing is lost. The console reads
again when that transport has sent everything (its `EV_TX_READY`). So a
session that reads slowly gets ALL the output, at its pace. While one route
holds the console paused, the other routes wait too.

A route that holds the console paused for `console_pause_timeout` (default
`30000` ms) with its transport taking nothing in that period, **while it
stops another route of the console**, is taken off the console: it gets the
console's `EV_TTY_CLOSE` after what it has waiting, the agent logs ONE
WARNING, and the console goes on for the other routes. When that route is the
one that opened the console, the console is closed for everybody. Who stops
whom:

- A route that only **joined** the console always stops the one that opened
  it: a spectator that does not read is taken off at its deadline.
- The route that **opened** the console stops the others only when another
  route of it holds no pause and takes its events (it is ready to read). Alone on
  its console, or with joined routes that hold a pause too, or that take
  nothing now (the link to the control center while it is down), it freezes
  only itself: the console stays paused and its process waits, for as long
  as the reader is away. A session that leaves takes its console with it.
  Through the control center the link (the route of all its operators) keeps
  its consoles while the control center is away or does not read, and they
  go on when it reads again.
- A route is judged only for a **whole period in which it stopped another
  route**. When it starts to stop one (a session joins the console of a
  reader that waits alone, another route releases its pause, the link to the
  control center returns), its period starts again then. So a session
  that joins the console of a reader that is away gives that reader a whole
  `console_pause_timeout` from the join: if the reader still takes nothing,
  it is taken off then (and the console closed, as it opened it), never at
  the deadline it had before the join. Before the fix the join closed the
  console, and killed its process, at that deadline: anywhere from at once
  to `console_pause_timeout` after the join.

```text
t=0     A opens `top` and stops reading: the console pauses (A waits alone)
t=28s   B joins: A stops B from now on, its period starts again
t=58s   A took nothing since the join: A is taken off, the console closed,
        B gets EV_TTY_CLOSE
        (before the fix: at t=30s, 2 s after the join)
```

A transport that took something in the period gets another period, so a
reader that is merely slow keeps the console. What the agent measures is the
transport's `txBytes`, the bytes its socket took, counted on every write in
clear and over TLS. A write ends as the socket's send buffer drains, and the
kernel wakes it only when a good part of that buffer (it grows up to 4 MB) is
free again: a reader must take that much per period. With the default 30 s
that is some tens of KB/s or more. Raise `console_pause_timeout` for slower
links.

When the transport of a route **drops its connection** (the link to the
control center goes down), what it had waiting goes with it, and no drain of
it will come: the pause of that route is released at once (`EV_DISCONNECTED`
of the transport). The console runs again. Its output for the link is
dropped while the link is down (ONE INFO *"requester gone before its answer,
answer dropped"*), and it goes up the next connection.

Before the fix the progress was the transport's `txMsgs`, which `C_TCP` did
not count over TLS: a reader over `wss` or the link to the control center
was taken off at its first deadline, and a console opened through the
control center was closed (its process killed) when the control center was
away some 30 s, or when its link stayed down that long.

```text
"msg": "console output not taken by its session, console closed for it",
"console": "j1", "route": "__input_side__.input-2", "peername": "10.0.0.7:51234",
"opener": "no", "detail": "it held the console paused and took nothing",
"console_pause_timeout": 30000, "tx_queue": 257
```

`console_max_tx_queue` (default `8192`) and `console_max_tx_bytes` (default
`33554432`, 32 MB) stay as a hard bound, whatever paused the console: a route
over either is taken off the same way (same WARNING, with `tx_queue` and
`tx_bytes`). With flow control a route never gets near them. They are there
for a route with no flow control (a transport that is not a `C_TCP`). `0`
turns any bound off. Set them in the agent's config, under `global`:

```json
{
    "global": {
        "agent.console_pause_tx_queue": 256,
        "agent.console_pause_tx_bytes": 1048576,
        "agent.console_pause_timeout": 30000,
        "agent.console_max_tx_queue": 8192,
        "agent.console_max_tx_bytes": 33554432
    }
}
```

A route keeps only what routes the console's events back of the request
that opened or joined the console: the stack of its hops
(`ievent_gate_stack`, where the control center stamps its client's
connection) and its `__msg_type__`. Any other key of the request's
`__md_iev__` (a marker of a client) does not return with the console's
events. The answer of `open-console` itself still echoes it. Before the fix
the whole `__md_iev__` was kept and copied into every chunk of output, and
both bounds counted messages only: a session whose request was padded with
1 MB made every chunk of 1 KB a message of 1 MB, and held 256 of them (the
agent grew 120 MB or more) while it did not read. A hop padded with 1 MB
still makes each message 1 MB: the bound in bytes pauses the console after
one of them.

Up to 7.30.26 there was neither: a session that flooded its console and did
not read grew the agent some 50 MB/s until it aborted (*"REACHED
MAX_SYSTEM_MEMORY"*), and so did a control center that did not read its link.
Tests: `tests/c/c_agent_consoles` (a session at 1 MB/s with a small receive
window gets all of 11 MB. A session alone on its console that does not read
keeps it, paused. A joined session that does not read is taken off, and so is
an opener that does not read while a joined session does. A session that
joins 2.5 s before the deadline of a reader away gets a whole period from the
join. A request padded with 1 MB keeps the agent under +25 MB),
`tests/c/c_agent_controlcenter_link` (the control center away 9 s
keeps its console. A slow TLS link at 30 KB/s keeps it for four deadlines. A
console paused when the link drops is released and lives. The console of a
session that does not read, joined by the control center just before its
link drops, lives the 10 s the link is down).

### Watches

A `watch-yuno-stats` is tied to the session that asked it, as a console
route: it goes with the session whatever card it presented, and the next
session of its channel never gets its readings. Up to 7.30.26 the watch of a
session that presented the card of a yuno outlived it.

## A yuno that runs but is not connected

`command-yuno`, `stats-yuno` and `authzs-yuno` go to every yuno that matches
and is running, through the channel the yuno opened to the agent. A yuno that
runs but has no channel -- starting, not yet connected, or going -- used to
get nothing and answer nothing, so the requester waited for ever (a control
center running a scenario, its step's whole deadline). Since 7.25.16 the
command is answered at once when it reached none of them,

```text
yuneta_agent^node-a: set-interval: yuno gen1 runs but is not connected to the agent (starting or stopping): nothing sent
```

and when it reached only some, the others are named in a warning of the
agent's log (*"yuno running but not connected to the agent, nothing sent to
it"*): the ones that got it answer on their own.

## Answers that come to the agent

The agent sends orders on and takes their answers back: `command-yuno`,
`stats-yuno` and `authzs-yuno` to its yunos, `command-agent` and
`stats-agent service=controlcenter` up its link to the control center, and
its own readings of a watch (`watch-yuno-stats`) and `publish-stats` to the
yunos. An answer is an `EV_MT_COMMAND_ANSWER` or `EV_MT_STATS_ANSWER` that
any session of the agent can also send, so the agent takes one only from
where it sent the order:

- **To an operator through the link.** `command-agent` and `stats-agent`
  to `service=controlcenter` go up with the operator's channel in
  `__md_iev__.agent_requester`, which the control center's answer echoes.
  The agent takes `agent_requester` only from an answer that came from the
  link, and it names only a channel of the agent. Up to 7.30.26 a session
  with a role for the service `agent` only was able to send an answer to `agent`
  naming the link (`agent_requester: controlcenter`), and the agent sent it
  to the control center with its own identity.
- **To the agent itself.** A reading of a watch (`__md_iev__.agent_watch`)
  and the answer to a `publish-stats` (`__md_iev__.agent_publish`) are taken
  only from the channel of the yuno they name: not from a session, and not
  from the link of another yuno. Up to 7.30.26 any session was able to send the
  watchers a reading of a yuno, or to make the agent take a yuno as refusing to
  publish its stats.
- **The acks of play and pause.** An `EV_PLAY_YUNO_ACK` or
  `EV_PAUSE_YUNO_ACK` is taken only from the channel of a yuno: the yuno it
  acks is the one of that channel. Any session can send one, and so can the
  control center, whose link has no channel. Up to 7.30.26 the agent read
  such an ack as a yuno's, with up to four ERRORs with a stack per ack
  (*"path NOT FOUND"*, *"gobj NULL"*, *"hs_yuno NULL"*).
- **Back the way the order came.** The answer goes back by the hop under the
  agent's own in `__md_iev__.ievent_gate_stack`, the one of the requester.
  An answer with no such hop (a session sends one with a single hop, to its
  own channel), or with a hop that is not a route (`src_yuno`, `src_role`,
  `src_service` not strings), is dropped. Up to 7.30.26 it was sent on with
  no route, after a WARNING and six ERRORs per answer.
- **To the session that asked.** The channels of the agent are a pool: a
  session takes the first one free, so the next session takes the one that
  the last one left, and its name (`input-2`). Each session of a channel
  gets an id when it opens, and an order the agent sends on carries the id of
  its requester in `__md_iev__.agent_session`. An answer for a session that
  left is dropped, as one for a requester that closed: *"requester gone
  before its answer, answer dropped"* (INFO, `"detail": "its channel is
  another session's now"`). Up to 7.30.26 the next session on that channel
  got it.
- **The play of a `run-yuno`, once.** A `run-yuno` that plays (`play=1`,
  the default) keeps its requester, with its session and the launch it
  made, for the answer of the play of that launch. It is taken out at the
  first open of the yuno, whatever comes next: the play of that open
  answers it, if the session that asked still holds its channel. A yuno
  that does not play by itself (`must_play` false) just drops it. No later
  play answers it: a `play-yuno`, then a relaunch by the watcher after a
  crash, answer nobody but the `play-yuno`'s requester. Up to 7.30.26 a
  yuno with `must_play` false kept it, and the next relaunch answered that
  `run-yuno` again to whoever held the channel then: the same session,
  another one, or the yuno itself, whose link to the agent was cut by it.
  The answer needs no deadline: it cannot outlive the first open.

  ```bash
  ycommand -c 'run-yuno id=7601'    # answered when it opens (must_play false: no play)
  ycommand -c 'play-yuno id=7601'   # answered; must_play is true now
  # the yuno crashes, its watcher relaunches it and the agent plays it:
  # nobody is answered (up to 7.30.26 the session of the run-yuno, or
  # whoever had its channel, got that run-yuno's answer again)
  ```

What goes nowhere is a peer's doing: a WARNING (`MSGSET_PROTOCOL`, no stack)
with a brake, ONE of each kind per 10 s, with `dropped`, the answers of that
kind since the last one:

```text
WARNING {"msgset": "Protocol", "msg": "answer naming a requester of a link, not from a link: dropped",
         "event": "EV_MT_COMMAND_ANSWER", "requester": "controlcenter", "channel": "C_CHANNEL^input-1", "dropped": 1}
WARNING {"msgset": "Protocol", "msg": "answer for the agent, not from the yuno it names: dropped",
         "event": "EV_MT_STATS_ANSWER", "yuno_id": "1", "channel": "C_CHANNEL^input-3", "dropped": 1}
WARNING {"msgset": "Protocol", "msg": "requester of the answer not found: dropped",
         "event": "EV_MT_COMMAND_ANSWER", "requester": "nosuch", "channel": "C_CHANNEL^input-1", "dropped": 1}
WARNING {"msgset": "Protocol", "msg": "answer with no route back to its requester: dropped",
         "event": "EV_MT_COMMAND_ANSWER", "requester": "input-1", "channel": "C_CHANNEL^input-1", "dropped": 1}
WARNING {"msgset": "Protocol", "msg": "ack not from a yuno: dropped",
         "event": "EV_PLAY_YUNO_ACK", "yuno_id": "", "channel": "C_CHANNEL^input-2", "dropped": 1}
WARNING {"msgset": "Protocol", "msg": "console event not from a console: dropped",
         "event": "EV_TTY_DATA", "src": "__input_side__", "channel": "C_CHANNEL^input-2", "dropped": 20}
WARNING {"msgset": "Protocol", "msg": "request of the agent not by its command: dropped",
         "event": "EV_READ_FILE", "src": "__input_side__", "channel": "C_CHANNEL^input-2", "dropped": 2}
```

Two more kinds are events, not answers, under the same brake:

- **The events of a console** (`EV_TTY_OPEN`, `EV_TTY_DATA`,
  `EV_TTY_CLOSE`) are taken only from a console of the agent (a `C_PTY`).
  The names are public, so a session can send them too. Up to 7.30.26
  each such frame was an ERROR *"named dict not found"*.
- **The agent's own requests** (`EV_EDIT_CONFIG`, `EV_VIEW_CONFIG`,
  `EV_EDIT_YUNO_CONFIG`, `EV_VIEW_YUNO_CONFIG`, `EV_READ_JSON`,
  `EV_READ_FILE`, `EV_READ_BINARY_FILE`, `EV_READ_RUNNING_KEYS`,
  `EV_READ_RUNNING_BIN`) come by their commands (`edit-config`,
  `read-file`, ...), which are not changed. Sent as events by a session,
  they are dropped. Up to 7.30.26 the agent answered them to the gate of
  its channels, which takes no such event: an ERROR *"Event NOT DEFINED in
  state"* with a stack per frame.

The *"requester of the answer not found"* is an answer whose requester is
no channel of the agent and no link (a `dst_service` or an
`agent_requester` that names nothing, an empty `dst_service`, or a service
of the agent that is not a link: `authz`). Up to 7.30.26 it was *"child not
found"*, an ERROR (`MSGSET_INTERNAL`) for each answer (*"name NULL"*, with
a stack, for an empty `dst_service`), and an answer to a service that is no
link was sent to it. An ack from the control center's link names the
link as its channel: `"channel": "C_IEVENT_CLI^controlcenter"`.

A frame cannot choose what the agent reads as its own: `__temp__` (where
`C_IOGATE` writes the channel a message came in by, a pointer of the
process) is dropped from every inter-event from outside. Up to
7.30.26 a session or the control center that sent `"__temp__": [1094795585]`
in one of the answers or acks above made the agent read that number as a
gobj, and it died with SIGSEGV.

### Orders while the agent stops

On a stop the agent pauses first: it closes its treedbs, and the loop goes
on running until it stops. The pause stops whatever brings an order before
it closes them: the operators' side and the link to the control center (a
play after a pause starts the link again). Up to 7.30.26 the link stayed in
session, and an order of the control center in that window (`list-yunos`)
read the treedb just freed: the agent died with SIGSEGV instead of ending in
order.

Only a stop pauses the agent. The control center cannot play or pause it:
its link is a `C_IEVENT_CLI` configured to reach `controlcenter`, and only a
link configured to reach a `yuneta_agent` plays or pauses its yuno (see
[`C_IEVENT_CLI`](#gclass-c-ievent-cli)). An `EV_PLAY_YUNO` or
`EV_PAUSE_YUNO` that comes on that link is answered with result -1, and the
agent goes on as it was:

```json
{"event": "EV_PAUSE_YUNO_ACK", "kw": {"result": -1,
 "comment": "yuneta_agent^node-a: only the link to the yuno's agent plays or pauses the yuno"}}
```

The link logs ONE WARNING per session, *"play/pause of the yuno refused:
only the link to its agent plays or pauses it"*. Up to 7.30.26 the pause
reached the agent and stopped that same link inside its own action: the
agent died with SIGSEGV when more bytes came in the same read, or it lived
with its `1991` and its link closed, and nobody was able to reach it until it was
restarted on the node.

## Tracing a yuno (`trace-on-yuno`, `trace-off-yuno`)

`trace-on-yuno` sets GLOBAL trace levels in the yunos that match, and marks
them `traced` in `list-yunos`. `trace-off-yuno` resets every global level of
the yunos that match and marks them not traced. The levels are those of
`set-global-trace`, the same in every yuno (see
[Debugging](../../../yunos/c/yuno_agent/DEBUGGING.md)), and the agent sends
one `set-global-trace level=<level> set=1` to the yuno per level asked.

```bash
# trace the FSM of yuno 3 and the kw of each of its events
ycommand -c 'trace-on-yuno id=3 level=machine,ev_kw'

# what the yuno traces now
ycommand -c 'command-yuno id=3 service=__yuno__ command=get-global-trace'

# done: every global level of yuno 3 off, `traced` false
ycommand -c 'trace-off-yuno id=3'
```

- `trace-on-yuno` with no `level`, or with a name that is not a global level,
  answers `-1` (*"what global trace level? …"*), sets nothing, and its `data`
  lists the global levels.
- A yuno already traced takes more levels: `trace-on-yuno id=3 level=commands`
  adds `commands` to `machine` and `ev_kw`.
- `trace-off-yuno` resets ALL the global levels of the yuno, also ones set by
  hand with `set-global-trace`.
- The yuno saves its global levels (`__global_trace__`), and `traced` is a
  persistent column: both survive a restart of the yuno, until `trace-off-yuno`.
- With no filter (`id`, `yuno_role`, `realm_id`, ...) they act on every yuno.
- They reach only a yuno connected to the agent. A yuno that is stopped,
  starting or stopping gets nothing: its saved levels and its `traced` stay as
  they are, and the answer names it. When no yuno is reached the answer is
  `-1`. When some are, it is `0`, with the rows of those reached. The agent
  logs a WARNING *"yuno not connected to the agent, its trace not changed"*.

```bash
ycommand -c 'kill-yuno id=3'
ycommand -c 'trace-off-yuno id=3'
# -1: "…: trace-off-yuno: yuno 3 not connected to the agent (stopped,
#      starting or stopping): its trace not changed"   (traced stays true)
ycommand -c 'run-yuno id=3'          # it starts with its saved levels again
ycommand -c 'trace-off-yuno id=3'    # 0: now they are reset, traced false
```

**BREAKING in 7.30.23:** up to 7.30.22 `trace-off-yuno` of a yuno not
connected answered `0` and set `traced` false, but nothing reached the yuno:
it kept its saved levels and had them again at its next start, with `traced`
false. `trace-on-yuno` set `traced` true for a yuno it did not reach.

**BREAKING in 7.30.22:** up to 7.30.21 `trace-on-yuno` took no level and set
the user levels of the yuno's root gobj (`C_YUNO`), which has none: nothing
was traced, only `traced` changed. It also skipped a yuno already traced
(*"Yuno not found or already tracing"*), and `trace-off-yuno` one not traced.

(yuneta-agent-watch-yuno-stats)=
## Stats pushed to a watcher (`watch-yuno-stats`)

Since 7.25.13 a client can ask the agent to SEND it the stats of some yunos
every period, instead of asking `stats-yuno` again and again. It is what the
Monitor workspace of gui_agent uses when it talks to an agent directly.

```bash
# every 2 s: the state, the cpu and the stats of each yuno's service
watch-yuno-stats ids=gen1,7601,7501 period=2000
# `id:service` reads another service than the one named as the role
watch-yuno-stats ids=7501:db_events,2 period=5000
# end it (closing the connection ends it too)
watch-yuno-stats stop=1
```

These lines show the parameters. A watch is accepted only from a client that
also says, in the kw of the command, that it takes the pushed event
(`"__relays__": ["EV_YUNO_STATS"]`, see below). `stop=1` needs no marker. So
typed in `ycommand`, which cannot take `EV_YUNO_STATS`, a watch is refused, and
that is the point: ask `stats-yuno` there.

The answer says what is watched:

```text
yuneta_agent^node-a: watching 3 yunos every 2000 ms
```

and from then on the agent sends `EV_YUNO_STATS` along the route the
request came from -- the way the Terminal's PTY mirror sends `EV_TTY_DATA`
-- three kinds per yuno and period, the event's `data` being:

```json
{"yuno_id": "7601", "kind": "state", "missing": false,
 "yuno_running": true, "yuno_playing": true, "yuno_disabled": false}
{"yuno_id": "7601", "kind": "cpu", "service": "", "result": 0, "comment": "",
 "data": {"cpu": 15, "start_date": "...", "uptime": 86400, "mem_rss_kb": 5324,
          "mem_node_available_percent": 35, "disk_min_free_percent": 73, "...": "..."}}
{"yuno_id": "7601", "kind": "app", "service": "", "result": 0, "comment": "",
 "data": {"txMsgs": 3966, "rxMsgs": 3966, "rxMsgsec": 500, "...": "..."}}
```

A yuno that does not run gets only its `state`. One watch per requester --
its connection AND the client at the far end of the route, because every web
client of a control center shares that control center's connection: a new
call replaces the previous one. The client is told by the hop the agent can
trust: directly connected, the hop of the agent's own input channel, and through
a control center, the hop stamped by the control center -- the channel the
client came in by there (`input_channel`, since 7.25.15: before, two tabs of
one browser were one requester and shared a watch) and its connection
(`cc_connection`). Hops deeper in the stack are written by the client as it
likes and are never read: up to 7.25.20 the agent took the LAST one, so a
client was able to add a hop naming another user's watch, and to stop or replace it. One yuno can be named with several services
(`ids=7501,7501:db_events`), and an id that is not a yuno of this agent no
longer refuses the whole watch: it is watched, its `state` says `missing`, and
the answer names it (`data.missing`,
*"watching 3 yunos every 2000 ms, 1 of them not found here"*). A watch lives `watch_ttl` (60000 ms) unless it
is asked again: behind a control center the agent never sees a browser leave,
so the requester renews it (the answer carries the `ttl`, and gui_agent renews
every third of it), and one not renewed goes with *"watch-yuno-stats not
renewed, expired"* in the agent's log. The readings come ONCE per yuno and
service however many requesters watch it, at the shortest period asked. Since
7.28.11 the agent asks each watched yuno to send them itself
([`publish-stats`](#c_yuno_publish_stats),
one per service, with `watch_ttl` as its ttl, renewed at half of it, and
stopped when nobody watches that service any more), and only reads them on
loopback (`stats-yuno` to its own yunos) for the first readings of a new watch
and for a yuno that refuses it -- one built before 7.28.11 (*"publish-stats
refused, the agent asks for these stats"*, INFO, once per process). `period` is never
under the attribute `watch_min_period` (1000 ms), `max_watches` (30)
bounds the requesters, and `max_watch_ids` (256) the names in one `ids`
(*"too many yuno ids: 300, max_watch_ids is 256"*). A `max_watch_ids` under 1
is a configuration error: every watch is refused (*"max_watch_ids is 0, it
must be 1 or more: no watch taken"*) and the agent logs it, once per bad
value. The answer goes first:
the first readings of a new or renewed watch follow it, to that requester
only (up to 7.25.20 they went out before it, and every renewal read every
watch of every requester again). It is not a subscription on purpose: a subscription
travels only from a client to a server, and the agent is the server of its
yunos.

A client that asks for a watch must know `EV_YUNO_STATS`, and SAY it: a C
client that receives an event it does not know drops the connection, or logs
*"Event NOT DEFINED in state"* on every one (`ycommand`, until the watch
expired). So a watch is accepted only if its kw carries `__relays__` with the
event -- written by a control center in between (see
[the control center](controlcenter.md): it removes the web client's own, and
writes it only when the web client's request named the event), or by a client
connected directly:

```json
{"ids": "7601,7501", "period": 2000, "__relays__": ["EV_YUNO_STATS"]}
```

Otherwise it is refused (*"this client does not say it takes EV_YUNO_STATS
(__relays__), ask stats-yuno instead"*, or through a control center *"the
client, or the control center in between, does not say it takes EV_YUNO_STATS
(__relays__), ask stats-yuno instead"*) and the requester polls.

When the agent stops, every watch ends with it. The pause of the stop ends
the watches first, so each yuno that publishes gets its `publish-stats` with
`stop` while its channel is still open:

```json
{"service": "__yuno__", "stats_service": "__yuno__", "period": 0, "ttl": 60000, "stop": true}
```

Up to 7.30.26 the stop ended the watches after the pause had closed the
treedb: the yunos were told nothing, and the log held an ERROR *"hgobj NULL
or DESTROYED"* with a stack.

(yuneta-agent-watch-node)=
### The machine and the process of each yuno (`node=1`)

Since 7.34.29 a watch with `node=1` also gets the figures of the machine,
and of the process of each watched yuno that runs. A load test reads in them
where its CPU, its memory and its disk go. The agent reads them itself in
`/proc` and `/sys`, once each period, and asks no yuno:

```json
{"ids": "5120,2120", "period": 2000, "node": true, "__relays__": ["EV_YUNO_STATS"]}
```

Each period brings one reading of the kind `node`, with an empty `yuno_id`.
It also brings one reading of the kind `proc` for each watched yuno that
runs. The `data` of the event:

```json
{"yuno_id": "", "kind": "node", "service": "", "result": 0,
 "data": {"cpus": 8, "cpu_percent": 38.5, "cpu_threads": 3.1,
          "mem_total_mb": 31890, "mem_available_mb": 20512,
          "disks": {"sda": {"busy_percent": 93.0, "read_kbs": 120.0, "write_kbs": 66800.0}},
          "store": {"path": "/yuneta/store", "disk": "sda",
                    "size_gb": 111, "free_gb": 67, "free_percent": 60}}}
{"yuno_id": "5120", "kind": "proc", "service": "", "result": 0,
 "data": {"pid": 4242, "threads": 3, "cpu_percent": 45.2,
          "rss_kb": 2048000, "pss_kb": 1990000,
          "read_bytes": 1024, "write_bytes": 68000000000,
          "read_kbs": 0.0, "write_kbs": 66500.0}}
```

| Figure | Meaning |
|---|---|
| `cpu_percent` of `node` | The busy time of the machine, in % of all its threads. A wait for I/O counts as idle, because the kernel counts the waits of io_uring as iowait. |
| `cpu_threads` | The same busy time in threads: `cpus` × `cpu_percent` / 100. |
| `busy_percent` | The time that the disk had I/O in flight, from `/proc/diskstats`. |
| `read_kbs`, `write_kbs` of a disk | What the disk read and wrote, in KB/s. |
| `store` | The filesystem of `/yuneta/store`, and the disk that holds it. `disk` is empty when the filesystem is no block device (a tmpfs). |
| `cpu_percent` of `proc` | The CPU of the process, in % of ONE thread. |
| `rss_kb`, `pss_kb` | The resident memory of the process, and its proportional memory (`/proc/<pid>/smaps_rollup`). `pss_kb` is null when it cannot be read. |
| `read_bytes`, `write_bytes` | What the process made the storage read and write since it started (`/proc/<pid>/io`). A write that the kernel canceled before it reached the disk is not counted. |
| `read_kbs`, `write_kbs` of `proc` | The same, in KB/s. |

A rate is the difference between two readings. So the first reading of the
node, and the first one of a new process, has `null` in its rates, never 0.
When a watch starts or is renewed while the agent already takes these
readings, it gets the last ones at once. The agent takes no reading for it.
Up to 7.34.57 it took one, and the next rate of every watch was measured from
that moment: over a few milliseconds, the CPU of a process was 0 % or 200 %.
For the same reason, two readings are at least 500 ms apart.

The kernel walks all the memory of a process to give its `pss_kb`: about
10 ms for each GB, and the agent waits. So the agent reads the `pss_kb` of a
process with more than 256 MB of `rss_kb` once each 10 seconds, and gives the
same figure in between.

The disks are the block devices with I/O since boot, with no partition, loop
or ramdisk. When the agent cannot read a file, the reading has no figures
from that file. The log says it once, until the file can be read again (*"a
file of the node readings cannot be read: its figures are left out"*, a
WARNING). A watch without
`node=1` gets none of these readings, so a client that does not know the
kinds `node` and `proc` sees no change.

(yuneta-agent-stats-history)=
## The history of the statistics (`stats_history_period`, `stats-history`)

The agent can keep the history of the statistics of its node (7.40.0+): the machine, and
each enabled yuno. It is off by default. To set it on, with a reading each 10 seconds:

```bash
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=stats_history_period value=10000'
```

Then read it:

```bash
# who has a history, and the variables and the times of one
ycommand -c 'list-stats-history'
ycommand -c 'list-stats-history id=7601'
# the machine, the last day, a point for each minute
ycommand -c 'stats-history variables=cpu_percent,mem_available_mb'
# a yuno: the highest memory of each day of the last month
ycommand -c 'stats-history id=7601 variables=proc.rss_kb metric=hours from=-30d step=86400 compute=max'
# was it running in the last 24 hours? For each hour, 1 is all the time and 0.5 is half of it
ycommand -c 'stats-history id=7601 variables=state.yuno_running metric=hours from=-24h'
```

The answer has a point for each unit of time that has values:

```json
{
    "metric": "hours", "units": "HOUR", "group": "7601", "compute": "max", "step": 86400,
    "points": [
        {"t": 1798156800, "t2": "2026-12-25T00:00:00.0+0000", "values": {"proc.rss_kb": 48120}}
    ],
    "truncated": false,
    "next_t": 0,
    "load_failed": false
}
```

The parameters of `stats-history`:

| Parameter | Default | Description |
|---|---|---|
| `id` | the machine | The id of a yuno, or `__node__`. |
| `variables` | all | Names, comma separated. One that ends in `*` is every name that begins so: `proc.*`. |
| `metric` | `minutes` | `minutes` or `hours`. |
| `from`, `to` | the last 1440 units | A date (`2026-12-25T10:00`, `-6h`, `yesterday`) or seconds. A date with no hour is that day at the present hour, and `yesterday` is 24 hours ago. `from=0` is the first record. |
| `compute` | `average` | `average`, `min`, `max`, `sum` or `last`. |
| `step` | the unit | Seconds of each point. The days of `step=86400` are in UTC. |
| `max_points` | 1500 | Most points of the answer, up to 10000. With more, the first ones come and `truncated` is true. |

The agent does nothing else while it reads the history. So it reads for about one second at
most: it looks at the time after each day of minutes and after each month of hours. An answer has 100000 values at most (points × variables). If the time, the values or
`max_points` cut the answer, `truncated` is true and `next_t` has the `from` of the next
request. An answer with no points can have a `next_t` too: there are none before it. For a long time, `metric=hours` reads 60 times less than `minutes`.

### What is kept

The variables have the names of the readings of `watch-yuno-stats`:

| Name | What it is |
|---|---|
| `state.yuno_running`, `state.yuno_playing` | 1 or 0. The average is the part of the time that the yuno was so. |
| `proc.*` | The process of the yuno: CPU, memory, threads, disk. |
| `app.*` | The statistics of the service of the yuno that has the name of its role, as `stats-yuno id=<id>` gives them. |
| `cpu_percent`, `mem_available_mb`, `disks.sda.busy_percent`, `store.free_percent`, ... | The machine (`__node__`). |

A statistic that only grows, such as `app.txMsgs`, is read with `compute=max`. Two points
that follow give what it grew.

A minute, and an hour, is one record for each yuno. For each variable the record keeps the
count, the minimum, the maximum, the sum and the last value of its readings. The agent
writes the record when the minute ends. A crash of the agent loses only the minute and
the hour that go on.

The attribute `stats_history_keep_days` is the time that they stay. Only the configuration
file of the agent changes it, and the agent reads it at its start:

```json
"global": {
    "agent.stats_history_period": 10000,
    "agent.stats_history_keep_days": {"minutes": 15, "hours": 400}
}
```

These values of the days are the defaults. A file older than a day is compressed.

### What it costs

The readings are the ones of a `watch-yuno-stats` with `node=1` of all the enabled yunos.
One watch and the history share them: each yuno is read once, at the shortest period of all.
The history takes one reading for each period of its own. So the minutes that somebody
watches do not weigh more in an average.
Each yuno sends its own statistics, and the agent asks for nothing. A period under 1000 ms
becomes 1000. A period over 20000 ms, or over a third of `watch_ttl`, becomes that value.

The store is `stats_history`, in the directory of the store of the agent. When it does not
open, the agent works with no history, and tries again after 5 seconds. The wait doubles up to
10 minutes. Each try that fails writes its cause in the log. When the store opens, an INFO says
it. In the meantime,
`list-alerts` has the alert `stats_history_not_open`, and `stats-history` answers *"the store
of the history of the statistics did not open, see the log. The agent tries again"*. To read the store
in the node, also with the agent stopped, use [`stats_list`](#util-stats_list). A program
reads and writes such a store with [`tr2_stats`](../api/timeranger2/tr2_stats.md).

(yuneta-agent-closed-leaf)=
## A closed leaf: the gate of the commands (`enable_command_authz`)

On a leaf of a deploy center, only the deploy center can change the node
(7.34.40+). The agent closes the node with the gate of the commands of the
framework, `enable_command_authz` (see
[The command authz check](#yuno-auth-command-authz-check)). The gate is off by
default, and then nothing changes. With the gate on, each command of the
agent asks the permission `__execute_command__`, with the name of the command
as its scope. A user runs only the commands that its roles name.

Turn the gate on in the json file of the agent, and link each user to its
roles. On a node, `set-leaf` of agent22 writes both and restarts the agent
(see [Closing a leaf](#agent22-set-leaf)). By hand, write the key with a
capital `A`, `Authz.initial_load`: then its lists are added to the ones of
the agent. A restart of the agent applies both:

```json
{
    "global": {
        "Authz.initial_load": {
            "users": [
                {"id": "deployer@example.com", "roles": ["roles^agent-deploy^users", "roles^agent-read^users"]},
                {"id": "viewer@example.com", "roles": ["roles^agent-read^users"]}
            ]
        }
    },
    "yuno": {
        "enable_command_authz": true
    }
}
```

The agent seeds these roles for a leaf. Each one names its commands in the
scope of `__execute_command__`, for the agent and for its `__yuno__` service:

| Role | The commands |
|---|---|
| `agent-deploy` | The commands that change the node: realms, binaries, configurations, yunos, public services and snaps (`install-binary`, `create-yuno`, `deactivate-snap`, `confirm-restart` and the rest). Since 7.42.3 also `run-yuno` and `kill-yuno`: a yuno must be stopped before it is deleted, and it starts again if the delete is refused. Also the reads that show configurations, because a configuration holds secrets: `read-file`, `read-binary-file`, `read-json`, `view-config`, `view-yuno-config`, `running-keys` and `running-bin`. Its child role `agent-deploy-store` gives `create`, `update` and `delete` in the treedb of the agent, which the snaps ask. |
| `agent-deploy-configs` | (7.45.0+) `create-realm`, `create-config`, `create-yuno`, `shoot-snap` and `deactivate-snap`: a node that takes its configurations from a deploy center, and never a binary ([below](#agent-deploy-configs)). A configuration can make a yuno run a command of the system, so give it only to a deploy center that you trust. Its child role `agent-deploy-configs-store` gives what the snaps ask in the treedb of the agent. |
| `agent-console` | (7.45.0+) `open-console`, `write-tty`, `list-consoles` and `close-console`, and nothing else. A console is a shell: who has this role can do everything in the node ([below](#agent-console)). Its child role `agent-console-agent22` gives the same in agent22. |
| `agent-operate` | `run-yuno`, `kill-yuno`, `play-yuno`, `pause-yuno`, `enable-yuno`, `disable-yuno`, the traces, `set-graceful-kill`, `set-quick-kill`, `cert-sync-now`, `test-webserver`, `reload-webserver`, and `command-yuno` (see below). No command that destroys data. |
| `agent-read` | The commands that read the node: the `list-`, `dir-` and `check-` commands, `stats-yuno`, `watch-yuno-stats`, `list-stats-history`, `stats-history`, `snaps`, `cert-sync-status`, `info-certs`, `list-store-keys`, `encryption-status`, `list-key-holders`, `list-held-keys`, `list-stores`, `webserver-status`, `certbot-status`, `certs-job-status`, `can-execute` ([below](#yuneta-agent-can-execute)), `help` and the reads of `__yuno__`. Not the reads of configurations. Its child role `agent-read-store` gives `read` in the treedb of the agent. Its child role `agent-read-copies` (7.41.0+) gives `command-yuno` for `list-copies` and `list-sources`, [the lists of the copies](#agent-read-copies), and for no other command. Its child role `agent-read-log-summary` (7.44.4+) gives it for [the summary of the errors](#agent-read-log-summary). It cannot set the statistics of a yuno to zero ([below](#reset-yuno-stats)). |
| `agent-reset-log-counters` | (7.44.4+) `command-yuno` for `reset-counters` of the yuno `logcenter`, and nothing else ([below](#agent-read-log-summary)). |
| `agent-test` | `crash-yuno`, `check-store`, `check-store-status` and `delete-store`, with their own permissions, for the tests of a deploy center. |

What these roles, `agent-read-copies`, `agent-read-log-summary`, `agent-deploy-configs-store` and `agent-console-agent22` grant follows the binary (7.34.46+). The seeds of
`Authz.initial_load` create a role that is missing and never rewrite a role
that the store has. So at each start the agent compares the fields of the
grant of each of these roles (`permission`, `permissions` and
`parameters`, the ones that its seed names) with the stored role. If they
differ, the agent writes the fields of its binary over them, and logs an
INFO. It changes nothing else of the role: not its description, not
`disabled` and not its links. A field that the seed does not name stays too:
a list `permissions` that you wrote in `agent-read` still gives what it says.
To give more, it is better to write a role with a name of your own. Up to 7.34.45 a command added to one of these
roles did not reach a node whose store had the role. `list-listening-ports`
of `agent-read` was refused on a closed leaf for that reason.

The INFO, and the read of the stored role (as root, the local user
`yuneta`):

```text
INFO: {..., "function": "refresh_leaf_roles", "msg": "The grant of a role of a leaf written from the binary", "role_id": "agent-read", "fields": ["parameters"]}
```

```bash
ycommand -c "command-agent service=treedb_authzs command=get-node topic_name=roles node_id=agent-read"
```

(agent-console)=
### Who can open a console: `agent-console`

A console is a shell of the user that runs the agents. In that shell a person
can do everything in the node, and the gate of the commands does not see it.
So no other role of a leaf gives a console, and the user of a deploy center
does not have it. The agent asks the permission of a console with the gate
off too. Up to 7.44.5 only `root` was able to open one on a closed
leaf.

Link the role `agent-console` (7.45.0+) only to a person who repairs the node
when nothing else can. Such a person then needs no `root` in the agent. The
agent links nobody to this role, and `set-leaf` refuses it. Write the link in
the json file of the agent:

```json
{"id": "repair@example.com", "roles": ["roles^agent-console^users"]}
```

Or give it while the agent runs, and take it away after the work:

```bash
ycommand -c 'command-agent service=treedb_authzs command=link-nodes parent_ref=roles^agent-console^users child_ref=users^repair@example.com'
ycommand -c 'command-agent service=treedb_authzs command=unlink-nodes parent_ref=roles^agent-console^users child_ref=users^repair@example.com'
```

A console that is open when you take the role away stays open, but the agent
refuses each key of that user from then on.

(agent-deploy-configs)=
### A node that takes only configurations: `agent-deploy-configs`

Some nodes build their own binaries, a development machine for example, and
take only their configurations from a deploy center. Link the user of the
deploy center to `agent-deploy-configs` (7.45.0+) and to `agent-read`, not to
`agent-deploy`:

```json
{"id": "deployer@example.com", "roles": ["roles^agent-deploy-configs^users", "roles^agent-read^users"]}
```

That user creates realms, configurations and the records of the yunos, and
promotes them with `shoot-snap` and `deactivate-snap`. It gets -403 for
`install-binary`, `run-yuno`, `kill-yuno` and all the deletes. A new record
of a yuno uses a binary that the node has already. `set-leaf` can link this
role.

`find-new-yunos` and `update-config` answer -403 too. So this user cannot run
`yunetas upgrade-yunos`, and `yunetas sync-configs` can create a new version of
a configuration but not change one with the same version. Change the
`__version__` of the configuration, and create the record of the yuno with it:

```bash
ycommand -c 'shoot-snap name=before-config-7'
ycommand -c 'create-config id=<role>.<name> content64=$$(<role>.<name>.json)'
ycommand -c 'create-yuno realm_id=<realm> yuno_role=<role> yuno_name=<name>'
ycommand -c 'deactivate-snap'
```

`deactivate-snap` restarts the yunos whose record changed. With `all=1` it
restarts all of them, and with `ignore_busy=1` the busy ones too. Always use
the command of the agent. The command with the same name in the service
`treedb_yuneta_agent` changes only the records, and restarts nothing.

Link this role only to a deploy center that you trust with the node. The role
keeps the binaries of the node as they are. It does not protect the node from
the user that has it: a configuration says which services a yuno starts, and
a service can run a command of the system as the user of the agents
(`C_PTY`, for example, runs a process).

`command-yuno` passes the gate with `agent-operate`. On a leaf the agent then
asks the permission `command-yuno`, with two keys that it builds itself: the
`service` and the name of the inner `command` (the first word of its line).
So a role gives `command-yuno` only for the inner commands that it lists.
`set-leaf` of agent22 seeds such a role when its id starts with `leaf-`.
The inner command must start with a plain name (`[a-z0-9-]`, then a blank or
the end): a capital, a quote or a blank before it is refused, because the
parser of the yuno reads it in another way. The agent asks it only while
the gate is on:

```json
{
    "id": "leaf-scenarios-yunos",
    "service": "agent",
    "permission": "command-yuno",
    "parameters": {
        "command": ["pause-generation", "set-params"]
    }
}
```

(agent-read-copies)=
Who has `agent-read` can also see the copies of the stores of a leaf (7.41.0+), on the machine
that sends them and on the one that keeps them:

```bash
ycommand -c 'command-yuno yuno_role=archive_sender service=copy_sender command=list-sources'
ycommand -c 'command-yuno yuno_role=archive_keeper service=archive_keeper command=list-copies'
ycommand -c 'command-yuno yuno_role=archive_keeper service=archive_keeper command=check-copy copy_node=node-b copy_name=events'   # -403
```

A user who must see only that, and no more of the node, has the role
`agent-read-copies` and not `agent-read`.

(agent-read-log-summary)=
Who has `agent-read` can also see the summary of the errors of a leaf
(7.44.4+), which its yuno `logcenter` keeps: each message, and how many times it came.
To set that summary to zero is a role of its own, `agent-reset-log-counters`.
It is not a child of another role, because `reset-counters` also empties the
current file of the log. Name the service:

```bash
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=display-summary'   # agent-read
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=reset-counters'    # agent-reset-log-counters
```

A user who does both has the two roles in the json file of the agent:

```json
{"id": "viewer@example.com", "roles": ["roles^agent-read^users", "roles^agent-reset-log-counters^users"]}
```

(reset-yuno-stats)=
`stats-yuno` with `stats=__reset__` sets to zero the statistics of a yuno, and
`logcenter` then empties the current file of its log. While the gate is on, the
agent asks for it the permission `reset-yuno-stats` (7.44.4+). No role of the agent has
it, except root. Up to 7.44.3 any user with `stats-yuno` was able to do it, so also one
with only `agent-read`. To give it, write a role of your own. `service` is optional,
and it is the service whose statistics the user can set to zero:

```json
{
    "id": "reset-gate-stats",
    "service": "agent",
    "permission": "reset-yuno-stats",
    "parameters": {"service": ["gate_mqtts"]}
}
```

```bash
ycommand -c 'stats-yuno id=7 stats=__reset__'                    # runs, if the role of yuno 7 is gate_mqtts
ycommand -c 'stats-yuno id=7 service=__yuno__ stats=__reset__'   # -403
```

With no `service`, `stats-yuno` asks the service that has the name of the
role of the yuno, and the agent asks the permission for that name. The user
needs `agent-read` too, for `stats-yuno` itself.

A role can also give or deny `command-yuno` by `service`. Write the name in
lower case, and write `__yuno__` for the yuno itself. A yuno takes other
names for the same service, so the agent compares one name: `AUTHZ` is
`authz`, and `__root__` or the name of the yuno is `__yuno__`. When the
command names no service (or `__default_service__`), the agent does not know
which service gets it. Then a deny by service applies and a grant by service
does not. The answer says to name the service. This role gives every inner
command, except to the service `authz` and to the yuno itself:

```json
{
    "id": "operator-yunos",
    "service": "agent",
    "permissions": [
        {"permission": "command-yuno"},
        {
            "permission": "command-yuno",
            "deny": true,
            "parameters": {"service": ["authz", "__yuno__"]}
        }
    ]
}
```

```bash
ycommand -c "command-yuno id=db service=AUTHZ command=users"      # -403
ycommand -c "command-yuno id=db command=users"                    # -403: name the service
ycommand -c "command-yuno id=db service=db_app command=topics"    # runs
```

Up to 7.34.57 the agent compared the service as the command wrote it. So
`service=AUTHZ`, `service=__root__` and a command with no service passed
that deny.

What else to know:

- A user with no role in the agent cannot log in to the ports of the agent
  (*"User has not authz in service"*). That is the login of a session, with
  the gate on or off, as before 7.34.40. An operator of a control center
  opens no session on the agent: each command comes on the link of the
  agent with the operator's assertion. With the gate on, a command of an
  operator with no role is answered with -403.
- Root (`roles^root^users`) runs everything. The local user `yuneta`, a peer
  of `127.0.0.*`, is root. The seal of the node closes that door, not the
  gate.
- A command that the control center sends with no operator assertion is of
  the user `controlcenter` (its `service_principal`), which has no role
  unless the json file links one.
- `command-agent` and `stats-agent` are in no role: on a closed leaf only
  root runs them. With `service=controlcenter` they send on the link of the
  agent to its control center, with the identity of the agent.
- The card of the agent says `command_authz`, `true` or `false`, so a deploy
  center sees which leaves are closed.
- A refusal is answered with `-403` and logged as an ERROR (*"No permission
  to execute command"*, *"No permission to command-yuno of the
  command"*, or *"No permission to reset the statistics of a yuno"*).

(yuneta-agent-can-execute)=
### What can I run here? (`can-execute`)

`can-execute` says which commands of the agent the gate lets the user run
(7.42.3+). It executes nothing, and a "no" is an answer: it leaves no ERROR
in the log. A deploy center asks it before a plan of several steps, so the
plan does not stop in the middle:

```bash
ycommand -c 'can-execute commands=kill-yuno,delete-yuno,disable-yuno'
ycommand -c 'can-execute'       # every command of the agent
```

For a user with `agent-deploy` and `agent-read`, on a closed leaf:

```json
{
    "username": "deployer@example.com",
    "command_authz": true,
    "commands": [
        {"command": "kill-yuno", "can_execute": true, "known": true},
        {"command": "delete-yuno", "can_execute": true, "known": true},
        {"command": "disable-yuno", "can_execute": false, "known": true}
    ]
}
```

| Field | What it says |
|---|---|
| `username` | The user that asks. The answer is for that user only: the command has no parameter to ask for another one. |
| `command_authz` | `true` when the gate is on. With the gate off, `can_execute` is `true` for every command that the agent has, for every user. |
| `can_execute` | `true` when the gate lets the user run the command. |
| `known` | `false` when this agent has no command with that name, for example because the agent is older. |

`can_execute` is about the gate only. Two commands ask a permission of their
own when they run, and `can-execute` answers for them too, when you ask it
(7.44.5+):

```bash
# Can I send these commands to the service logcenter of that yuno?
ycommand -c 'can-execute commands=command-yuno inner_commands=display-summary,reset-counters yuno_role=logcenter service=logcenter'

# Can I set its statistics to zero?
ycommand -c 'can-execute commands=stats-yuno stats=__reset__ yuno_role=logcenter service=logcenter'
```

For a user with `agent-read`, the row of each command has one field more:

```json
{
    "command": "command-yuno", "can_execute": true, "known": true,
    "inner_commands": [
        {"command": "display-summary", "can_execute": true},
        {"command": "reset-counters", "can_execute": false}
    ]
}
```

```json
{"command": "stats-yuno", "can_execute": true, "known": true, "can_reset_stats": false}
```

Give `can-execute` the same `service` and the same yuno (`id`, `realm_id`,
`yuno_role`, `yuno_name`, `yuno_release`, `yuno_tag`) that you give to
`command-yuno` or to `stats-yuno`. The answer depends on them, because a role
can name a service, and the name of a yuno is also a name of its service
`__yuno__`. A yuno that does not run counts too. Write them in the line of the
command, as in the examples: a `service` in the kw of the message is the
service of the agent that gets the command. An agent before 7.44.5 refuses the
new parameters with *"command has no option"* and executes nothing.

A name that you write two times is in the answer one time. Each of the two
lists takes 500 names at most. With more, the command answers *"too many
names"* and nothing else.

The snaps are not in the answer: `shoot-snap`, `activate-snap`,
`deactivate-snap` and `remove-snap` ask `create`, `update` or `delete` in the
treedb of the agent.

A `true` is also not a promise that the command does its work: `delete-yuno`
refuses a yuno that runs. An agent before 7.42.3 answers *"command not
available"*, and a user without `agent-read` gets -403.

(yuneta-agent-promote-role)=
### A role that only promotes

`shoot-snap`, `find-new-yunos create=1` and `deactivate-snap` promote what is
already installed on the node. No role that the agent seeds gives only these
three commands: `agent-deploy` gives them with all the others. Write two roles
in the json file of the agent, the second one a child of the first, and link
the user to the first:

```json
{
    "global": {
        "Authz.initial_load": {
            "roles": [
                {
                    "id": "promote",
                    "disabled": false,
                    "description": "The three commands of a promotion",
                    "realm_id": "*",
                    "parent_role_id": "",
                    "service": "agent",
                    "permission": "__execute_command__",
                    "parameters": {
                        "command": ["shoot-snap", "find-new-yunos", "deactivate-snap"]
                    }
                },
                {
                    "id": "promote-store",
                    "disabled": false,
                    "description": "What the snaps ask in the treedb of the agent",
                    "realm_id": "*",
                    "parent_role_id": "roles^promote^roles",
                    "service": "treedb_yuneta_agent",
                    "permissions": [
                        {"permission": "create"},
                        {"permission": "update"},
                        {"permission": "__execute_command__", "parameters": {"command": ["shoot-snap", "deactivate-snap"]}}
                    ]
                }
            ],
            "users": [
                {"id": "promoter@example.com", "roles": ["roles^promote^users"]}
            ]
        }
    }
}
```

The agent sends the snaps to its treedb, and the treedb asks its own
permissions, with the gate on or off:

| Command | Permission in `treedb_yuneta_agent` |
|---|---|
| `shoot-snap` | `create` |
| `activate-snap`, `deactivate-snap` | `update` |
| `remove-snap` | `delete` and `create` |
| `find-new-yunos create=1` | none |
| `confirm-restart` | none |

So on a node with the gate off, a user that has a session with the agent and
no role in its treedb can run `find-new-yunos create=1`, and `shoot-snap` is
refused. With the gate on, `__execute_command__` is asked twice for a snap: in
the agent and in its treedb. For that reason the second role has it too.
`deactivate-snap` with [`back_to`](#yuneta-agent-confirm-restart) activates a snap later. So with the
gate on, the user also needs the permission to run `activate-snap`.

(yuneta-agent-info-certs)=
## The certificates of the node (`info-certs`)

`info-certs` lists the certificates of the node, one row each (7.34.47+).
It is a command of the role `agent-read`:

```bash
ycommand -c 'info-certs'
ycommand -c 'info-certs warn_days=30'
# From the control center, for a node:
ycommand -w 10 -c 'info-certs agent_id=box-b'
```

```text
store   name            status    days_remaining expires    cn              key   chain certs_in_file used_by
"node"  "example.com"   "valid"   62             2027-02-21 "example.com"   match true  2             ["auth_bff^1801"]
"node"  "old.example"   "expired" -90            2026-09-22 "old.example"   match true  2             []
"agent" "controlcenter" "valid"   36534          2126-12-31 "controlcenter" none  false 1             ["agent"]
"agent" "yuneta_agent"  "valid"   36534          2126-12-31 "yuneta_agent…" match false 1             ["agent"]
```

The comment of the answer counts what needs a look:
`43 certificates: 2 expired, 1 expiring (fewer than 21 days), 0 to look at`.

When the agent cannot read a directory of certificates or a file of nginx,
the comment names it (`Not read: [...]`), because the users that the file
names are not in `used_by`.

The agent reads two directories:

| `store` | Directory | Key of `<name>.crt` | What is there |
|---|---|---|---|
| `node` | `cert_sync_store_dir`, `/yuneta/store/certs` | `private/<name>.key` | The copies of the Let's Encrypt certificates that the yunos serve. `copy-certs.sh` writes them. |
| `agent` | `agent_certs_dir`, `/yuneta/agent/certs` | `<name>.key` | The pair that the agents serve on port 1993, and `controlcenter.crt`, the certificate of the control center that the agents trust. |

Each `*.crt` file of the directory is a row. The agent skips the
subdirectories, the hidden files, and the backups such as
`yuneta_agent.crt.replaced-<date>`. The agent does not read
`/etc/letsencrypt`, because that directory is of root with mode 0700. Its
certificates are in the store as copies (see
[cert management](#cert_management)).

The columns of a row:

| Column | Meaning |
|---|---|
| `status` | `valid`, `expiring` (fewer days left than `warn_days`, 21 by default), `expired`, `not-yet-valid`, `unreadable` (the agent cannot read the file), `invalid` (the file holds no certificate) or `missing` (a configuration names the file, and it is not on disk, 7.34.48+). |
| `days_remaining`, `expires` | The whole days to `not_after` (negative when it is expired), and `not_after` as a UTC date. |
| `key` | `match` (the key is the key of the certificate), `mismatch`, `none` (no key file) or `unreadable` (no permission, or an encrypted key). Empty when the certificate is not read. |
| `chain` | The store has `<name>.chain`. |
| `certs_in_file` | The certificates in the file. A fullchain of Let's Encrypt has 2 or more. |
| `used_by` | `agent` when the configuration of this agent names the certificate, its key or its chain. `<role>^<name>` for each enabled yuno whose configuration names one of the three, also as the value of a variable of `__json_config_variables__`. `webserver` when a vhost of nginx names one of the three, or names `/etc/letsencrypt/live/<name>/`, whose copy is `<name>` in the store (7.34.48+). |

The row has more keys than the table shows: `path`, `key_path`,
`chain_path`, `dns_names`, `subject`, `issuer`, `self_signed`,
`not_before`, `not_after`, `serial`, `spki_sha256`, `mtime` and `error`
(why the certificate or its key is not read). The agent reads the files
with [`ytls_read_cert_file()`](#ytls_read_cert_file) and
[`ytls_read_key_file()`](#ytls_read_key_file), which log a WARNING for a
file that holds no certificate and for a key that they cannot read.

Two limits:

- `used_by` does not name `agent22`. It uses the pair of the agent too, but
  its configuration is not in the main agent.
- `expiring` on a copy of Let's Encrypt means that the renewal of certbot,
  or the copy to the store, failed. certbot renews 30 days before the end.
  Read `cert-sync-status` next.

The control center's `info-certs agent_id=<uuid or hostname>` sends
`info-certs` to the agent of that node, with the permission `list-agents`,
as its `info-machine` does. It passes `warn_days`.

(yuneta-agent-certbot)=
## Making and deleting certificates (`issue-cert`, `delete-cert`, `install-cert`)

On a sealed node, the agent asks certbot for certificates, and deletes them
(7.34.48+). certbot runs as root, and the agent never runs it. The agent
writes the data of a request in `/yuneta/agent/node-certs/request`. Then
`sudo -n /usr/libexec/yuneta/node-certs start`, a program of root in the
package, checks each value again and runs certbot in a transient unit,
`yuneta-node-certs-<time>`. The answer comes at once, and
`certs-job-status` says how the job went:

```bash
# Once on each node: the account, and the credentials of the DNS challenge
ycommand -c 'set-certbot-account email=sysop@example.com'
ycommand -c "set-certbot-credentials plugin=dns-ovh content64=\$\$(ovh.ini)"
ycommand -c 'certbot-status'

# A certificate, by DNS (wildcards too) or by the webroot of a vhost
ycommand -c 'issue-cert cert_name=example.com domains=example.com,*.example.com'
ycommand -c 'issue-cert cert_name=app.example.com domains=app.example.com challenge=webroot'
ycommand -c 'certs-job-status'

ycommand -c 'list-certbot-certs'
ycommand -c 'renew-certs dry_run=1'
ycommand -c 'renew-certs cert_name=example.com dry_run=1'
ycommand -c 'delete-cert name=old.example.com'

# A certificate of another CA, with its key
ycommand -c "install-cert name=internal crt64=\$\$(internal.crt) key64=\$\$(internal.key) chain64=\$\$(ca.pem)"
```

Run `issue-cert dry_run=1` (or `staging=1`) before a real certificate.
Let's Encrypt limits the certificates of a domain in a week.

What each command does:

| Command | What it does | Role of a leaf |
|---|---|---|
| `issue-cert` | `certbot certonly` with the DNS plugin and its credentials, or `--webroot` with `/var/lib/yuneta/acme-webroot` (below). After a real certificate, `node-certs` adds the name to `certs.list` when that file has a line (without it, every certificate is copied), and runs the certbot hook of the package. So the store has the copy at once, and nginx and the yunos reload. | `agent-deploy` |
| `renew-certs` | `certbot renew`, of one certificate or of all that are due. `dry_run=1` tests every renewal and saves nothing. The renewal starts at once (7.34.53+): `node-certs` gives `--no-random-sleep-on-renew`, so certbot does not first wait up to 8 minutes, as it does in its own timer. With a DNS plugin, a renewal takes about 3 minutes, because the plugin waits for the record to spread. | `agent-deploy` |
| `delete-cert` | Refused while the certificate has a user, or when its users are not known (see [below](#yuneta-agent-delete-cert)), unless `force=1`. For a certificate of certbot, the job deletes its lineage, its copies in the store and its name in `certs.list` (that whole name only: `www.example.com` stays when `example.com` goes). For a certificate that only the store has, the agent moves its files to `/yuneta/store/certs/.deleted/<name>@<time>/`. | `agent-deploy` |
| `install-cert` | Puts in the store `<name>.crt`, `private/<name>.key` (0600) and, when given, `<name>.chain`. The agent first checks that each is what it says and that the key is the key of the certificate. Then it moves them in place, the key first and the `.crt` last, and reloads the yunos and nginx. A name that certbot has is refused (the next sync writes over it). When `node-certs` cannot say which names certbot has, the certificate is installed and the answer says that. A name that the store has needs `replace=1`. | `agent-deploy` |
| `set-certbot-account` | The email of the account of certbot, in `/etc/yuneta/node-certs.conf`. | `agent-deploy` |
| `set-certbot-credentials` | The credentials of the DNS plugin, in `/etc/yuneta/certbot/<plugin>.ini` (root, 0600). Each lineage that reads the credentials of that plugin from another file reads them from there afterwards, and `node-certs` keeps a copy of each changed conf (`<name>.conf.bak-<time>`). A copy of the same credentials in `/yuneta/store/certs/` goes. | `agent-deploy` |
| `list-certbot-certs` | The lineages of certbot: name, challenge, days left, domains, and `store_copy` (`same`, `differs` or `none`). A certificate that the agent cannot read has null in `days_remaining` and `not_after`, `unknown` in `store_copy`, and the reason in `error`. When `node-certs` fails, the command answers -1 with what it said. | `agent-read` |
| `certbot-status`, `certs-job-status` | certbot and its configuration. The result and the journal of the last job. | `agent-read` |

(yuneta-agent-delete-cert)=
### When `delete-cert` refuses

`delete-cert` deletes nothing in these cases, and `force=1` deletes it anyway:

- The certificate has a user: this agent, an enabled yuno, or a vhost of
  nginx. A vhost that names `/etc/letsencrypt/live/<name>/` is a user of the
  certificate `<name>` of certbot, with or without a copy in the store.
- The agent cannot read a file of nginx, so its users are not known.
- `node-certs` is on the node and fails, so the agent does not know if the
  certificate is of certbot. This is always so on a node where `yuneta` cannot
  use `sudo`. The agent looks at the users of the certificate first, so this
  answer also says that nobody uses it. With `force=1` the agent then deletes
  only the files of the store.

```text
delete-cert name=app.example.com
-1 "yuneta_agent^node: app.example.com is used by ["webserver"]: change them first, or force=1"
delete-cert name=app.example.com
-1 "yuneta_agent^node: files of the web server not read, so who uses app.example.com is not known:
    ["/yuneta/bin/nginx/conf/conf.d/app.conf (line 3: the block 'server' is not closed)"]. force=1 to delete it anyway"
delete-cert name=app.example.com
-1 "yuneta_agent^node: nobody uses app.example.com, but is it of certbot? Not known, nothing deleted:
    node-certs list failed: sudo: a password is required. force=1 to delete it from the store"
```

Up to 7.34.57 the three cases did not stop it. `delete-cert` started the job
that deletes a lineage that nginx reads, when the store had no copy of it. A
file of nginx that was not read counted as a file with no certificates. And
`list-certbot-certs` answered `0 certificates of certbot` when `node-certs`
failed, and `0` days left for a certificate that it did not read.

### The webroot challenge, and the credentials

The webroot challenge always uses `/var/lib/yuneta/acme-webroot`, a
directory of root. certbot writes the challenge there as root, so never in a
directory of `yuneta`, where a link can lead it anywhere. Each vhost that
takes a certificate by webroot serves that directory:

```nginx
location ^~ /.well-known/acme-challenge/ {
    root /var/lib/yuneta/acme-webroot;
}
```

Only one job runs at a time. The plugins of the DNS challenge are
`dns-ovh`, `dns-cloudflare`, `dns-route53`, `dns-digitalocean`,
`dns-google` and `dns-rfc2136`, when certbot has the plugin installed. The
credentials are never a path that the operator gives, because root does not
read a file that the operator chose. Up to 7.34.47 the credentials of the
nodes of artgins were in `/yuneta/store/certs/ovh.artgins.ini`, a file of
`yuneta`. So `read-file` of the agent read them, and with them anybody can
change the DNS of every domain of the account. `set-certbot-credentials`
moves them to root.

(yuneta-agent-store-keys)=
## The keys of the encrypted stores (`create-store-key`, `rotate-store-key`, `list-store-keys`)

A store of timeranger2 writes its records encrypted when its tranger has a
[`keys_file`](#c-tranger-keys-file). The agent makes that file and rotates
its key, so nobody writes a key by hand. The files are in
`/yuneta/agent/keys` (the attribute `store_keys_dir`), a directory of mode
`0700`, and each file has the mode `0600`. No answer, log or audit record of
these commands has a key.

This section is the reference of the commands. Where each setting of the encryption goes,
and the steps for a new installation, are in [Encryption](#encryption).

```bash
ycommand -c 'create-store-key name=mydb'
ycommand -c 'list-store-keys'
ycommand -c 'rotate-store-key name=mydb'
ycommand -c 'delete-store-key name=mydb force=1'
```

| Command | What it does |
|---|---|
| `create-store-key name=<name>` | Makes `<name>.keys` with one random key, version 1. The name is of `[A-Za-z0-9._-]`. A name that exists is refused: `-1` *"\<role^name>: the keys mydb exist (rotate-store-key adds a key to them)"* |
| `rotate-store-key name=<name>` | Adds a key version to the file and makes it the current one. The old versions stay, to read the old records |
| `list-store-keys` | A row for each file: `name`, `path`, `current`, `versions`, `encrypt`, `suite`, `fingerprint` and `groups` (how many groups of the store have keys). Since 7.46.0 also `created_t`, `changed_t`, `used_by` (the yunos whose configuration names the file), `safe` and `copies` ([the safe copies](#yuneta-agent-key-copies)). A file that does not load has an `error`. So has a store whose keys were deleted and whose groups have keys |
| `delete-store-key name=<name> force=1` | Deletes the file. Without `force=1` it is refused. The keys of the groups of the store stay, and the answer says how many: delete each one with `group=`. It is refused while a yuno that runs uses the keys: see the note below |

`rotate-store-key` and `delete-store-key` refuse a name that is a symbolic
link: give the name of the file itself. `read-file`, `read-json` and
`read-binary-file` refuse what is under `store_keys_dir`: *"File '...' not
found or not allowed"*. The keys leave the node only with `export-store-key`,
wrapped for a public key.

`create-store-key` answers the path to put in the configuration of the
tranger:

```json
{"name": "mydb", "path": "/yuneta/agent/keys/mydb.keys", "current": 1, "versions": [1], "encrypt": true, "suite": "aes-256-gcm", "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}
```

The `fingerprint` is 32 hex digits that are the same for two files with the
same keys under the same versions. It says nothing of the keys, and it
changes at each rotation. Compare it to know that the copy in the safe
place, or the keys of a replica node, are the keys of the master.

```json
"kw": {
    "path": "/yuneta/store/myapp",
    "database": "mydb",
    "master": true,
    "keys_file": "/yuneta/agent/keys/mydb.keys"
}
```

After `rotate-store-key`, send `reload-keys` to the yuno that writes the store. It
writes with the new key from then on:

```bash
ycommand -c 'rotate-store-key name=mydb'
ycommand -c 'command-yuno id=<master> service=<tranger> command=reload-keys'
```

A replica reads the file again by itself (7.46.0+). If its SDK is older, send
`reload-keys` to it before the master ([A store with replicas](#encryption-replica)).

A yuno whose treedbs are encrypted takes one command for all their stores:
`service=treedbs command=reload-keys` (see
[`C_TREEDB`](#c-treedb-keys-file)). An encrypted queue is in
[`C_QIOGATE`](#c-qiogate-keys-file).

:::{important}
**A lost file of keys is lost data.** The store has no other copy of its
keys. Copy the file to a safe place after `create-store-key` and after each
`rotate-store-key`. Do not keep that copy with the backup of the store: the
keys are outside `/yuneta/store` for that reason. `delete-store-key` makes
every record that was encrypted with the file unreadable, in the store and
in each copy of it, **when no copy of the file of keys is left**. A copy in
the safe place, in a backup of the node or in another node
(`import-store-key`) still opens them. To destroy the records for good,
delete those copies too.
:::

:::{warning}
**`delete-store-key` deletes the file, not the keys in the memory of a yuno
that runs.** That yuno goes on reading AND WRITING its store with them, and
every record it writes from then on is lost when it stops. So stop the yuno of
the store first. While a yuno of this agent runs with the keys, the command is
refused, also when that yuno is not connected with the agent now:

```bash
ycommand -c 'delete-store-key name=mydb force=1'
# ERROR -1: agent^...: keys mydb not deleted: a yuno that runs uses them (myapp^main), and every record that it
# writes after the delete is lost for good. Stop it first (kill-yuno)
ycommand -c 'kill-yuno id=<id>'
ycommand -c 'delete-store-key name=mydb force=1'
```

Up to 7.48.1 the keys were deleted, and only the answer said it. The agent knows who uses them as `used_by` of
`list-store-keys` says it. A program that is not a yuno of this agent is not there: stop it too. If the agent itself uses the
keys, take them out of its configuration, and restart it. Then the command deletes them.

The keys of a group are deleted with the yuno running. Then run `reload-keys` in its tranger: it forgets
the keys of the groups, and the group is locked at its next record. For the keys of a store
`reload-keys` does not help, because a file that does not load leaves the yuno with the keys it had.
:::

**The files of keys are of the user `yuneta`**, as the agent and the yunos.
Who has a shell of that user on the node reads them, and who has the role
`agent-deploy` can wrap them for a key of its own. These keys protect what
leaves the node (a disk, a backup, an archive batch), not the store from the
people who run the node.

### The keys of a group

A store can give some of its keys a keyring of their own, a
[group](#c-tranger-groups): a device, a user, a tenant. With `group=<group>`
the same commands work on the keys of a group of the store `<name>`, in
`/yuneta/agent/keys/<name>.groups/<group>.keys`:

```bash
ycommand -c 'create-store-key name=mydb group=dev-17'
ycommand -c 'rotate-store-key name=mydb group=dev-17'
ycommand -c 'list-store-keys name=mydb'
ycommand -c 'delete-store-key name=mydb group=dev-17 force=1'
```

`create-store-key` answers the `groups_keys_dir` to put in the configuration
of the tranger. `list-store-keys name=<name>` lists the groups of that store;
with no name it lists the stores. `delete-store-key` of a group makes the
history of that group unreadable on this node and touches no other group.
Who has a copy of the file of keys of the group still reads it. After it, or
after a rotation, send `reload-keys` to the tranger of the yuno: until then
the yuno reads and writes the records of the group with the keys it has in
memory. The answers of the commands name the group (*"keys of the group
dev-17 of mydb have the version 2..."*).

The delete leaves a mark beside the file, `dev-17.gone`, with the last version
of the deleted keys, the fingerprint of each one, and no key. While it is there the group stays locked, with
`groups_autocreate` too, until `create-store-key` makes its keys again (their
version goes on from the last one). Before that, take the old records of the
keys of the group away with the `delete-key` command of the tranger: a list
with records that nobody can open is refused. Do not delete a file of keys
with `rm`: it leaves no mark, and `create-store-key` then makes a version 1
that the store refuses.

`import-store-key` reads the mark. A copy of the deleted keys is taken, and
their records are read again. Other keys with a deleted version are refused,
because with them the old records of that version look changed. After an import,
`rotate-store-key` makes the version after the last deleted one.

A group is named as the store names it: the name of a file, with no `/` and
not starting with `.`. The name of the store (`name=`) is of
`[A-Za-z0-9._-]`; the name of a group is not. With the group `"{key}"` of a
topic the master makes the keys of each key by itself (`groups_autocreate`),
so a group can be a MAC or an email, and the agent rotates and deletes it
with the same commands:

```bash
ycommand -c 'list-store-keys name=mydb'
# -> [{"group": "AA:BB:CC:01", "name": "mydb", "path": "/yuneta/agent/keys/mydb.groups/AA:BB:CC:01.keys", "current": 1, "versions": [1], ...}]
ycommand -c 'rotate-store-key name=mydb group=AA:BB:CC:01'
ycommand -c 'delete-store-key name=mydb group=AA:BB:CC:01 force=1'
```

(yuneta-agent-export-store-key)=
### Keys for another node (`node-wrap-key`, `export-store-key`, `import-store-key`)

The keys of a store go to another node wrapped for the public key of that
node. Only its private key opens them. The wrap is post-quantum: the hybrid
KEM X25519MLKEM768 (X25519 and ML-KEM-768 together), then AES-256-GCM. It
needs an agent built with OpenSSL.

```bash
# 1. On the node that will get the keys
ycommand -c 'node-wrap-key'
# -> {"alg": "X25519MLKEM768", "public": "<base64>",
#     "fingerprint": "8f3a1c9e4b7d2a605e1f8c3b9d4a7e12",
#     "node_id": "ef9af2be-bef3-4203-96e5-fe4bf6fff4f4", "hostname": "node-b"}

# 2. On the node that has the keys, with that public key AND its fingerprint
ycommand -c 'export-store-key name=mydb fingerprint=8f3a1c9e4b7d2a605e1f8c3b9d4a7e12 recipient={"alg":"X25519MLKEM768","public":"<base64>"}'
# -> {"wrap": 1, "alg": "X25519MLKEM768+AES-256-GCM", "kem": "...", "nonce": "...", "data": "...",
#     "recipient_fingerprint": "8f3a1c9e4b7d2a605e1f8c3b9d4a7e12",
#     "keys_fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}

# 3. On the node that gets them, with that answer
ycommand -c 'import-store-key name=mydb wrapped={"wrap":1,"alg":"X25519MLKEM768+AES-256-GCM","kem":"...","nonce":"...","data":"...","recipient_fingerprint":"...","keys_fingerprint":"..."}'
# -> {"name": "mydb", "current": 2, "versions": [1, 2], ..., "fingerprint": "5d0c7a1e94b2f3a86c1d2e0f7b9a4c35"}
```

| Command | What it does |
|---|---|
| `node-wrap-key` | Answers the public key of the node and its `fingerprint` (since 7.46.0 also its `node_id` and `hostname`), and makes its key pair at the first call. The private key is `/yuneta/agent/keys/.wrap/node.private`, mode `0600`, and never leaves the node. The public key is not a secret |
| `export-store-key name=<name> recipient=<public key> fingerprint=<fingerprint>` | Wraps the keys for the public key, only when it is the one of the fingerprint. Its answer has no key in clear, so it can go by any channel. It says who the wrap is for (`recipient_fingerprint`) and the fingerprint of the keys (`keys_fingerprint`). With `group=<group>`, the keys of a group |
| `import-store-key name=<name> wrapped=<wrap>` | Opens a wrap that was made for THIS node and makes the keys `<name>`. It answers the `fingerprint` of the keys it made. A name that exists is refused: keys are never replaced. A wrap for another node, or with changed bytes, is refused and nothing is made |

:::{important}
**Compare the two fingerprints yourself, by a way that is not the channel of
the keys.** A public key is not a secret, and it is not authentic either:
who controls the channel it goes by can put a public key of its own in its
place, and the keys would be wrapped for it.

1. **Before the export**, read the `fingerprint` of `node-wrap-key` on the
   console of the node that will get the keys, and give that one to
   `export-store-key`. It wraps only for the public key of that fingerprint.
   A fingerprint copied from the message that brought the public key proves
   nothing. With another one the answer is `-1` *"...the keys mydb are not
   wrapped: the recipient is not a public key of a wrap, or it is not the
   one of the fingerprint (see the log)"*.
2. **After the import**, the `fingerprint` that `import-store-key` answers
   must be the `keys_fingerprint` that `export-store-key` answered, and the
   one that `list-store-keys` says on the node of the master. Anybody with
   the public key of a node can wrap keys for it, so a wrap that opens is
   not a wrap that came from the right node.
:::

Use it to read a copy of the store on another node. For a safe copy, a
[holder](#yuneta-agent-key-copies) gets the keys by itself.

An answer goes in the next command as it is, between single quotes:
`recipient='{ ... }'`, `wrapped='{ ... }'`.

The three commands need an SDK built with OpenSSL. An agent built with mbedTLS
alone refuses them: *"the wrap of the keys needs OpenSSL, and this agent is
built with mbedTLS alone"*. The encrypted stores work with both.

On a closed leaf, `list-store-keys` is in the role `agent-read`. The other
commands are in `agent-deploy`, `node-wrap-key` too: its first call makes the
private key of the node.

(yuneta-agent-key-copies)=
### The safe copies of the keys (`add-key-holder`, `encryption-status`)

A node sends a copy of its files of keys to another node, its **holder**, through their control center
(7.46.0+). The copy is wrapped for the public key of the holder, so only the holder opens it. The node sends it
when a file is made or changes, and once a day. The steps, with an example of each answer, are in
[Encryption](#encryption).

```bash
# On the holder: keep the keys of other nodes, and its public key
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=keep_store_keys value=1'
ycommand -c 'node-wrap-key'

# On the node with the keys: its holder, with that answer and the fingerprint read on the holder
ycommand -c "add-key-holder name=vault fingerprint=c8cf71d90a59de7b66b77da59c5b6d77 recipient='{ ... }'"
ycommand -c 'encryption-status'
```

| Command | What it does |
|---|---|
| `encryption-status [name=<name>]` | Everything about the encryption of the node: its holders, its keys, its stores, [the secrets that its yunos saved](#encryption-secrets) (never one of them), the copies that it keeps for others, and `to_do`, what is left to do in words. With `name`, only those keys, and their groups |
| `list-key-holders` | The holders of this node: how many files of keys have their copy there (`copies`), how many do not (`missing`), and `why` |
| `add-key-holder name=<holder> recipient=<answer of node-wrap-key> fingerprint=<fingerprint>` | Adds a holder. It refuses this node itself, a fingerprint that is not the one of the public key, and a node that is a holder already |
| `delete-key-holder name=<holder>` | Sends no more copies there. The ones that the holder has stay in it |
| `confirm-store-key-copy name=<name> where=<place> [group=<group>\|groups=1] [gone=1]` | Notes a copy that a person made by hand. It is safe until the keys change. With `gone=1`, that the copy in that place is no more |
| `list-held-keys [node_id=<node_id>] [name=<name>]` | On the holder: the nodes whose keys it keeps. With `node_id`, each copy: its keys, their fingerprint, when it came (`t`), the last time that the node asked for it (`last_t`), and how many groups of its store have copies (`groups`). With `name` too, the copies of those groups |
| `export-held-key node_id=<node_id> name=<name> recipient=<public key> fingerprint=<fingerprint> [group=<group>] [keys_fingerprint=<fingerprint>]` | On the holder: wraps the keys of a node for the node that gets them back. `import-store-key` opens the answer there |
| `delete-held-key node_id=<node_id> name=<name> force=1 [group=<group>\|groups=1] [keys_fingerprint=<fingerprint>]` | On the holder: deletes the copies of those keys. With `groups=1`, the ones of all the groups of the store too |
| `delete-held-key node_id=<node_id> whole_node=1 force=1` | On the holder: deletes every copy of a node that is no more |

These attributes of the service `agent` control it:

| Attribute | Default | Use |
|---|---|---|
| `keep_store_keys` | `false` | This node is a holder. `write-attr`, or `"agent.keep_store_keys"` in `global` of the configuration |
| `key_holders` | `{}` | The holders of this node. Only `add-key-holder` and `delete-key-holder` write it |
| `alert_key_without_copy` | `600000` | Milliseconds that some keys can have no safe copy before the [alert](#yuneta-agent-alerts) `store_key_without_copy`. `0`: no alert |
| `key_copies_retry` | `60000` | Milliseconds before a copy that was not made is tried again. It doubles each time, up to one hour. Only in the configuration |

When a copy is not made, the agent logs one WARNING with the cause, and tries again until the holder takes it. A new session
with the control center tries at once. The cause is in `why` of `list-key-holders` and in `to_do` of `encryption-status`:

| `why` | What to do |
|---|---|
| *"this node does not keep keys of other nodes (its keep_store_keys is off)"* | Set `keep_store_keys` in the holder |
| *"the holder is not connected to the control center of this node"* | Look at the link of the holder. The two nodes must have the same control center |
| *"this node is not accepted with its key in the control center"* | [Accept it by its key](#controlcenter-node-keys) |
| *"it is wrapped for another key than the one of this node: ..."* | The holder has a new wrap key. Run `node-wrap-key` there, then `delete-key-holder` and `add-key-holder` here |
| *"the holder takes no copies of keys: its agent is older than 7.46.0, or it has no OpenSSL"* | Update the agent of the holder |
| *"the control center does not carry the copies, it is older than 7.46.0"* | Update the control center |

If a file of keys disappears and nobody used `delete-store-key`, the agent logs an ERROR, because the data of its store
is lost with it. `deleted_keys` of `encryption-status` says who has a copy.

On a closed leaf, `encryption-status`, `list-key-holders` and `list-held-keys` are in the role `agent-read`.
`add-key-holder`, `delete-key-holder` and `confirm-store-key-copy` are in `agent-deploy`. No role has `export-held-key`
and `delete-held-key`, which act on the keys of other nodes: only `root` runs them.

(yuneta-agent-gui)=
## Publishing a SPA (`upload-gui`, `rollback-gui`, `list-guis`)

The bundle of a SPA goes to `/yuneta/gui/<fqdn>/` through the agent, with
no `rsync` and no SSH (7.34.48+). The `yunetas` CLI (1.7.4+) does it in one
command, on the local agent or on a registered node:

```bash
yunetas publish-gui dist --fqdn app.example.com --exclude '*.map' --node prod
yunetas list-guis --node prod
yunetas rollback-gui --fqdn app.example.com --node prod
yunetas delete-gui --fqdn old.example.com --node prod
```

`publish-gui` refuses a symbolic link or a special file in `dist/`, and a
bundle over 512 MiB, before it sends anything. From CLI 1.7.8 it also refuses
a hidden name (`.env`, `.git/`), but not the `.well-known/` at the top:
`--hidden` publishes the hidden names too. It leaves out what
`--exclude` matches (CLI 1.7.5), makes the tar.gz and its sha256, asks for
confirmation (`-y` asks nothing, `-n` sends nothing), and sends the bundle
in parts of 8 MiB (`--part-size`). The same commands with `ycommand`:

```bash
cd dist && tar -czf ../bundle.tgz . && cd ..
ycommand -c "upload-gui fqdn=app.example.com sha256=$(sha256sum bundle.tgz | cut -d' ' -f1) size=$(stat -c %s bundle.tgz) offset=0 content64=\$\$(bundle.tgz)"
ycommand -c 'rollback-gui fqdn=app.example.com'
ycommand -c 'list-guis'
ycommand -c 'delete-gui fqdn=old.example.com'
```

A large bundle goes in parts: each part gives the `offset` where it goes,
`0` for the first and the bytes sent so far for the next. The agent appends
each part to `/yuneta/gui/.upload-<fqdn>.tar.gz`, and refuses a part whose
`offset` is not the size it has. A part at `offset=0` starts over. The agent
refuses the first part when the disk has no room for `size` bytes. It always
keeps 5 % of the disk free. With the first part it also removes the uploads
of other SPAs that got no part for an hour. When the last part arrives, the
agent does these steps:

1. It checks the `sha256` of the whole file. Another `sha256` removes the
   file, and nothing changes.
2. It counts what the bundle takes unpacked. The most that a bundle can have
   is 2 GiB, and 20000 files and directories. Each file takes a block of the
   disk (4 KB) and an inode, so many small files take more than their bytes.
   When the bundle is over a limit, or over the room of the disk, the file is
   removed and nothing changes.
3. It unpacks the file into `/yuneta/gui/.<fqdn>.new-<time>/` (`tar`, with
   no owner and no mode of the archive). A bundle with a symbolic link is
   refused, and nothing changes.
   The directories get the mode `2775` and the files `664`: `yuneta` and its
   group write, the others only read. Up to 7.35.0 the group did not write.
4. It exchanges that directory with `/yuneta/gui/<fqdn>/` in one step
   (`renameat2(RENAME_EXCHANGE)`). So nginx never serves half a bundle.
5. It keeps the old version as `/yuneta/gui/.<fqdn>.prev-<time>/`, the
   last 3.

When the agent cannot remove a directory of this work (a bundle not taken,
an old version), its log has an ERROR with the path.

The answer says what does not fit:

```text
upload-gui app.example.com: no room for 104857600 bytes in /yuneta/gui: 63762432 can be used (5% of the disk stays free)
upload-gui app.example.com: the bundle is not taken, nothing changed: unpacked, it is over 60 MB: the room of the disk
upload-gui app.example.com: the bundle is not taken, nothing changed: it has over 20000 files and directories: the most that a bundle can have
upload-gui app.example.com: the bundle is not taken, nothing changed: it has 8000 files and directories, and the disk has room for 7493 more (inodes)
```

Up to 7.34.57 the agent did not look at the disk, and a bundle filled the disk of
the node. The agent reads the file a chunk at a time for its `sha256`. Up to
7.34.57 it read the whole file, so a bundle of 200 MB took 200 MB of memory.

`rollback-gui` exchanges the SPA with its newest previous version. What was
in place becomes the newest previous version, so a second `rollback-gui`
goes forward again. `list-guis` gives each SPA with its previous versions
and an upload in progress. Since 7.34.50 a row also has `served_by`: the
files of the web server whose `root` or `alias` is the directory or is in
it, each as `{"name", "root"}`. An empty `served_by` is a directory that no
vhost serves:

```json
{"fqdn": "app.example.com", "mtime": 1797866300, "previous": 1,
 "previous_versions": [".app.example.com.prev-20261221T151820.061Z"], "uploading": 0,
 "served_by": [{"name": "conf.d/app.conf", "root": "/yuneta/gui/app.example.com"}]}
```

`delete-gui` (7.34.50+) deletes a SPA: `/yuneta/gui/<fqdn>/`, its previous
versions, an upload in progress, and what an unpack or a delete that did
not end left. There is no way back: to have the SPA again, publish it again.
The agent refuses while a file of the web server serves the directory, with
the files in the answer:

```text
delete-gui app.example.com: the web server serves it: [{"name":"conf.d/app.conf","root":"/yuneta/gui/app.example.com"}].
Delete its vhost first (delete-webserver-conf), or force=1
```

The agent reads the files as `list-webserver-confs` does. A relative root is
taken from the directory of nginx, and a root with a variable counts when it
can lead to the directory (`root /yuneta/gui/$host;`). A file that the agent
cannot read also stops the delete, because what it serves is not known.
`force=1` deletes it anyway, and the vhost then serves nothing. The agent
first renames the directory to `/yuneta/gui/.<fqdn>.deleting-<time>/`, so
nginx stops serving it in one step, then removes each entry. When an entry
is not removed, the answer names it, and a second `delete-gui` removes the
rest.

A `fqdn` is `[a-z0-9.-]`, 200 bytes at most. The attribute `gui_dir`
(`/yuneta/gui`, configuration only) names the directory. `upload-gui`,
`rollback-gui` and `delete-gui` are in the role `agent-deploy`, and
`list-guis` in `agent-read`.

(yuneta-agent-webserver)=
## The web server of the node (`webserver-status`, `list-webserver-confs`)

Two commands read the web server of the node, nginx, with no SSH
(7.34.48+). Both are in the role `agent-read`, and neither changes
anything:

```bash
ycommand -c 'webserver-status'
# -> nginx 1.31.11 runs as yuneta-web (pid 2448, 8 workers), unit active
ycommand -c 'list-webserver-confs'
```

`webserver-status` gives the version of nginx, the state of the unit
`yuneta-webserver`, the pid file, and the master process: its `pid`, the
`user` it runs as (`runs_as`), its start time and the number of workers. The
agent reads the master from its pid file and from `/proc`. The pid file is
the `pid` of `nginx.conf`, or `logs/nginx.pid`. When nginx runs as
`yuneta-web`, that user can write the file, so the agent asks systemd for the
pid (7.47.0+). When no nginx process has that pid, `pid` is 0 and the comment
says that the web server does not run.

`list-webserver-confs` gives one row for `nginx.conf` and one for each
`conf.d/<name>.conf`. A row has the `size`, the `mtime` and the `sha256` of
the file, and what an operator looks for in it: `server_names`, `listens`,
`ssl_certificates`, `ssl_certificate_keys`, `ssl_trusted_certificates`,
`roots` (with `alias`), `includes` and `pid`. The agent reads the syntax of
nginx (words, quoted strings, comments and blocks). It does not run nginx. A
file that it cannot read, a link, or a file that is not well formed has the
reason in `error`, for example `line 3: the block 'server' is not closed`.

The attribute `webserver_dir` (`/yuneta/bin/nginx`, configuration only)
names the directory of nginx: `sbin/nginx`, `conf/` and `logs/`.

(yuneta-agent-webserver-write)=
### Changing the configuration of the web server

Read a file with its `sha256`, write it back with that `sha256`, and
confirm the change when nginx is on your way into the node (7.34.48+):

```bash
ycommand -c 'read-webserver-conf name=conf.d/app.example.com.conf'
# -> data: {"sha256": "a90d...", "content64": "..."}
ycommand -c "write-webserver-conf name=conf.d/app.example.com.conf sha256=a90d... content64=\$\$(app.example.com.conf)"
ycommand -c "write-webserver-conf name=conf.d/new.example.com.conf sha256='' content64=\$\$(new.example.com.conf)"
ycommand -c "write-webserver-conf name=nginx.conf sha256=... confirm_within=120 content64=\$\$(nginx.conf)"
ycommand -c 'confirm-webserver-conf'
ycommand -c 'list-webserver-backups name=nginx.conf'
ycommand -c 'restore-webserver-conf name=nginx.conf backup=nginx.conf@20261221T093934.765Z sha256=...'
ycommand -c 'delete-webserver-conf name=conf.d/new.example.com.conf sha256=...'
ycommand -c 'test-webserver'
ycommand -c 'reload-webserver'
```

The agent changes the configuration only of a nginx that runs as `yuneta-web`
(7.47.0+) or as the user of the agents. While nginx runs as root, the agent
refuses it, because a configuration of a root nginx is root (see
[the user of the web server](#files-outside-yuneta-webserver-user)). Move
the vhosts to the store first.

A write, a delete and a restore follow the same steps:

1. The name is `nginx.conf` or `conf.d/<name>.conf`, with a name of
   `[A-Za-z0-9._-]`. A link is refused, and `nginx.conf` is not deleted.
2. `sha256` is required: the `sha256` of the file as you read it, or `''`
   for a file that is not there. When the file changed since then, the
   agent refuses the change and gives the `sha256` that the file has now.
3. The agent copies `conf/` to `<webserver_dir>/.candidate-<time>/`, makes
   the change in the copy, and tests the copy with `nginx -t`. The test runs
   as the user of the web server, through
   `sudo -n /usr/libexec/yuneta/yuneta-webserver test-conf`, which gives it
   only the capability to bind the ports. When the web server runs as
   `yuneta-web`, the program first opens to it the keys of the store that the
   new configuration names. A failed test changes nothing, and the answer
   has the output of nginx. The copy is removed in every case.
4. The agent keeps the old file in `<webserver_dir>/conf-backups/`, as
   `<name>@<UTC time>` (a `/` written as `+`), the last 10 of each file.
   Then it puts the new file in place in one step, and reloads nginx:
   `sudo -n /usr/libexec/yuneta/yuneta-webserver reload` for a nginx of
   `yuneta-web`, and `SIGHUP` to its master for a nginx of its own user. If
   the reload fails, the answer says that nginx continues with the
   configuration it had, and the log has the reason.
5. With `confirm_within=<seconds>`, the agent puts the old file back and
   reloads, unless `confirm-webserver-conf` comes in time. It logs a
   WARNING *"A change of the web server put back"*. Only one change waits
   for its confirmation, and the agent refuses another change until then. A
   restart of the agent in that window forgets the change: it stays.

`test-webserver` and `reload-webserver` are in the role `agent-operate`.
`reload-webserver` tests first, and reloads only a nginx of `yuneta-web` or of
the user of the agents (a root nginx is reloaded by its unit and by the
certbot hook).
`list-webserver-backups` is in `agent-read`. The others are in
`agent-deploy`.

(yuneta-agent-binary-build)=
## How a binary was built (`build`)

`install-binary` and `update-binary` keep in the column `build` of the binary
what it says of its own build (7.38.0+). The fields are the ones of
[`yuneta_build_facts()`](#yuneta_build_facts):

```bash
ycommand -c 'list-binaries-instances id=logcenter'
```

```json
"build": {
    "compiler": "gcc 14.2.0",
    "build_type": "RelWithDebInfo",
    "glibc": "2.41",
    "tls": ["openssl"],
    "debug": ["CONFIG_DEBUG_WITH_BACKTRACE"],
    "sdk_commit": "c2e9907844d974de2f7512150c2aac6fe678e442",
    "sdk_dirty": false,
    "project_commit": "c2e9907844d974de2f7512150c2aac6fe678e442",
    "project_dirty": false,
    "static": true
}
```

The object is empty in a binary made with an SDK before 7.38.0. The binaries of the
packages of 7.38.0 have it with no commit. To ask a yuno that runs, use its command
`print-role`:

```bash
ycommand -c 'command-yuno id=<id> service=__yuno__ command=print-role'
```

(yuneta-agent-check-binaries)=
## The bytes of a binary (`sha256`, `check-binaries`)

`install-binary` and `update-binary` record the sha256 of the bytes they got,
in the column `sha256` of the binary (7.34.40+). A binary installed before
has an empty `sha256`. A tool that sent the bytes compares the record with
the sha256 it knows, with no hashing on the node:

```bash
ycommand -c 'list-binaries-instances id=logcenter'
```

`check-binaries` reads the files of the installed binaries again and compares
each one with its record. It hashes in a job of the agent, 4 MB at a time, so
the agent goes on answering, and it answers at once. Its filters `id` and
`version` are optional. `check-binaries-status` gives the progress, and the
results when the job ends:

```bash
ycommand -c 'check-binaries id=logcenter'
ycommand -c 'check-binaries-status'
```

```json
{
    "state": "done",
    "started_at": "2026-12-19T13:59:02.120384617+0100",
    "ended_at": "2026-12-19T13:59:02.191207739+0100",
    "total": 1,
    "done": 1,
    "bytes": 31457280,
    "all_equal": false,
    "counts": {"equal": 0, "differ": 1, "not recorded": 0, "errors": 0},
    "results": [
        {
            "id": "logcenter",
            "version": "7.34.40",
            "binary": "/yuneta/repos/yuneta/utils/logcenter/7.34.40/logcenter",
            "recorded_sha256": "def31b3c1d9e4c63e5c0a8b60e416417e7afe6ffdae72d1e43266170a59e9706",
            "disk_sha256": "0c4e9a37a3e0b4f4b1a2b2f0b6e8e1c9d2a5f7e3c1b0a9d8e7f6a5b4c3d2e1f0",
            "equal": false,
            "note": ""
        }
    ]
}
```

A binary is `equal` when its file has the sha256 of its record. Otherwise the
`note` says why it is not equal: `not recorded` (a binary installed before
7.34.40), or `cannot open` and `cannot read` with the cause (also logged as an
ERROR). An empty note and `equal` false is a file that changed after its
install. One job runs at a time: a `check-binaries` while one runs is
refused. The agent keeps the last job until the next one, and loses it when
it restarts.

(yuneta-agent-highest-version-on-top)=
## The highest version stays on top (`install-binary`, `update-binary`, `create-config`, `update-config`)

The treedb of the agent keeps every version of a binary and of a
configuration. One version of each id is its primary: `list-binaries` and
`list-configs` show it, and a snap keeps it. A reload of the treedb
(`deactivate-snap`, a restart of the agent) makes the newest record of each
id its primary, whatever its version
([which instance is the primary](#treedb_get_node)).

So these four commands keep the highest version of the id as its newest
record (7.34.43+). When they write a version that is lower than the highest
one, they write the record of the highest version again, after their own
write. The answer says it:

```bash
ycommand -c 'create-config id=gate.main content64=$$(/path/to/gate.main.v2.json)'   # __version__ "2"
ycommand -c 'create-config id=gate.main content64=$$(/path/to/gate.main.v1.json)'   # __version__ "1"
# -> "yuneta_agent^node1: version: 1. Version 2 written again, so that a reload keeps it as the primary"
ycommand -c 'deactivate-snap'
ycommand -c 'list-configs id=gate.main'                                    # version 2
```

The highest version is written again after an `install-binary` or a
`create-config` of a version lower than the highest of its id. It is also
written again after an `update-binary` or an `update-config` of a version
that is not the highest.

Nothing is refused, and the version given is written as before. If the
second write fails, the answer is still `0`: its comment says *"could NOT be
written again"* and an ERROR is logged, because the next reload can make the
version given the primary. A version that does not compare in order is not
compared, and nothing is written again. For a binary, that is a version that
`install-binary` warns of. For a configuration, it is a `__version__` that is
not numbers separated by `.` or `-`.

Up to 7.34.42 the version written last was the primary after a reload.
`list-binaries` and `list-configs` then showed an older version as the one in
use. A snap shot after the reload kept that older version, and under that
snap the agent did not start a yuno that runs the highest version
(*"primary binary not found"*, *"primary configuration not found"*). From 7.48.1, the agent
looks for the version that the row of the yuno names, also with a snap active.

(yuneta-agent-check-yunos)=
## Checking that a deploy went well (`check-yunos`)

After a deploy (`deactivate-snap`, or `yunetas upgrade-yunos`), wait for a
time of your choice, then ask the agent whether every yuno came up well
(7.34.40+):

```bash
ycommand -c 'check-yunos realm_id=utilities.example.com since=1797684145'
```

The command reads only. Its two parameters are optional:

- `realm_id`: check only the yunos of that realm. There is no parameter `id`. To see one yuno, look for
  its row in `yunos`.
- `since`: a time (epoch, in seconds). The command counts the opens and the
  restarts of each yuno after that time. Give the time when your deploy
  started. With `0` or no `since`, it counts them after the last launch of
  each yuno by the agent.

A `realm_id` with a mistake is an error:

```bash
ycommand -c 'check-yunos realm_id=utility.example.com'      # the realm is utilities.example.com
# ERROR -1: yuneta_agent^node1: realm not found: 'utility.example.com', nothing checked
```

CAUTION: up to 7.48.1 it was not an error. The answer was *"0 yunos checked, all ok"*, with `all_ok` true. A realm that
exists and has no yunos has that answer today too. So a script must read `checked`, and not only `all_ok`.

The agent checks each yuno that is not disabled, and gives it one verdict.
The first rule that applies gives the verdict:

| Verdict | The yuno |
|---|---|
| `not running` | is not connected to the agent. |
| `wrong release` | runs another release than its primary row: a promotion that did not take, with an old process that still runs. |
| `not playing` | must play (`must_play`), and it does not play. From 7.42.4, also when [its default service does not play](#c_yuno_status): `health_why` is `default_service_not_playing`. |
| `restarted` | was launched again by its watcher in the window (a new pid of the same launch: it crashed). |
| `degraded` | says that it does not do all its work (`health`, 7.38.0+). |
| `ok` | none of the above. |

The answer gives a summary and a row for each yuno:

```json
{
    "all_ok": false,
    "restarting": false,
    "restart_confirm": {},
    "checked": 2,
    "counts": {"ok": 1, "not running": 0, "wrong release": 0, "not playing": 0, "restarted": 1, "degraded": 0},
    "yunos": [
        {
            "id": "2",
            "realm_id": "utilities.example.com",
            "yuno_role": "logcenter",
            "yuno_name": "example",
            "expected_release": "7.34.40-1",
            "running_release": "7.34.40-1",
            "yuno_running": true,
            "yuno_playing": true,
            "must_play": true,
            "yuno_disabled": false,
            "pid": 21,
            "yuno_startdate": "2026-12-19T13:42:30.988933637+0100",
            "started_at": 1797684150,
            "opens": 2,
            "restarts": 1,
            "min_sdk_version": "",
            "busy": false,
            "busy_why": "",
            "busy_detail": "",
            "busy_since": 0,
            "health": "ok",
            "health_why": "",
            "health_detail": "",
            "health_since": 0,
            "alerts": [],
            "launched_at": 1797684148,
            "end": "killed",
            "end_at": 1797684148,
            "end_exit_code": 0,
            "end_signal": 11,
            "end_relaunch": true,
            "end_relaunches": 0,
            "end_last_error": "",
            "end_errors": [],
            "verdict": "restarted"
        }
    ]
}
```

`restarting` (7.38.0+) says that an `activate-snap` or a `deactivate-snap`
goes on: a yuno that it stopped is not gone, or is not launched again. It is
true from the answer of that command until the last yuno is launched. While it
is true, a yuno can be `not running` for that reason only, so wait until it is
false before you read the verdicts. The agent stops to wait for a yuno that
does not end 5 minutes after its SIGKILL, and `restarting` is false then.

`restart_confirm` (7.44.5+) is the last restart [that somebody must confirm](#yuneta-agent-confirm-restart).
It is empty when the last restart had nothing to confirm.

How the agent counts. It notes each open of a yuno in memory: the time, the
pid and the `launch_id` of its identity card. Each launch by the agent has a
new `launch_id`, and the watcher of a yuno launches it again with the same
one. So an open is a launch (a new `launch_id`), a restart by the watcher (the
same `launch_id` and a new pid), or the same process on a link that opened
again (the same pid). Only the restarts make the verdict `restarted`. The
agent keeps the last 16 opens of each yuno. After a restart of the agent, it
counts again from that restart, because the notes are in memory.

The fields `busy*` and `health*` (7.38.0+) are what the yuno says of itself
([how a yuno says it](#c_yuno_status)). `health` is empty when nobody said it:
the yuno does not run, or it was built with an SDK older than 7.38.0. Such a
yuno is never busy for the agent. The two times are epoch, in whole seconds, and
0 when there is no work or no fault. `alerts` (7.38.0+) has the
[alerts of the yuno](#c_yuno_alerts). They do not change the verdict.

The wait and the logs are not facts of the agent. The caller waits as long as
its deploy needs, and asks the logcenter for the errors of that time.

(yuneta-agent-yuno-end)=
### Why a yuno does not run (`end`, `end_last_error`)

A yuno can end by itself at its start, with exit code 0, and then nobody
launches it again. Its verdict is `not running`. From 7.44.0, its row also says
how its last process ended, and the last ERRORs that it logged:

```bash
ycommand -c 'check-yunos'
```

```json
{
    "id": "7",
    "yuno_role": "gate",
    "yuno_name": "one",
    "launched_at": 1798466532,
    "end": "exited",
    "end_at": 1798466532,
    "end_exit_code": 0,
    "end_signal": 0,
    "end_relaunch": false,
    "end_relaunches": 0,
    "end_last_error": "TLS server without its TLS context: exiting",
    "end_errors": [
        {
            "timestamp": "2026-12-28T15:02:12.504685263+0100",
            "gclass": "C_TCP_S",
            "msg": "SSL_CTX_use_certificate_chain_file() FAILED",
            "cert": "/yuneta/store/certs/none.crt"
        },
        {
            "timestamp": "2026-12-28T15:02:12.504710024+0100",
            "gclass": "C_TCP_S",
            "msg": "TLS server without its TLS context: exiting",
            "url": "tcps://127.0.0.1:18443"
        }
    ],
    "verdict": "not running"
}
```

The example has only some fields of the row and of each error. Here, the yuno
did not start because its certificate is not in the node.

| Field | Meaning |
|---|---|
| `launched_at` | When the agent launched the yuno for the last time. `0`: not known. |
| `end` | How it ended (the next table). Empty: its end is not known. |
| `end_at` | When it ended. |
| `end_exit_code` | Its exit code. With `not launched`, `-1` when the system did not run the binary, when a signal ended it, and when the agent killed it because its start did not end in `timeout_run_yuno`. |
| `end_signal` | The signal that ended it, for example `11` (SIGSEGV), or `0`. |
| `end_relaunch` | Its watcher launches it again. If the yuno does not run, it is in the wait before the next launch, of 60 seconds at most. |
| `end_relaunches` | How many times its watcher had launched it again before this end. |
| `end_last_error` | The message of the last ERROR in `end_errors`. |
| `end_errors` | Its last ERRORs before the end, three at most, the oldest first. |

The times are epoch, in whole seconds.

| `end` | The yuno |
|---|---|
| `exited` | ended by itself. With exit code 0 nobody launches it again: correct the cause, then use `run-yuno`. |
| `killed` | was ended by a signal: it crashed, or the system had no memory. Its watcher launches it again. |
| `stopped` | ended because somebody asked for it, for example with `kill-yuno`. It has no errors. |
| `not launched` | did not start: it refuses its configuration, or its binary does not run or hangs. The cause is in syslog, or in the log of the agent when `end_exit_code` is `-1`. |

The last error is what the yuno said, and not always the cause. Look at its
`timestamp`: an ERROR of hours before the end is probably of another problem.
A user that cannot read the logs can read these errors, so a password or a token
in them is shown as `********`.

`end` is empty in these cases:

- The yuno has not ended since its last launch. If its verdict is `not running`,
  its process lives and has no link with the agent.
- The yuno was built with an SDK older than 7.44.0. Look for the cause in the
  logcenter.
- An older agent launched the yuno, and it was not launched again after the
  update of the agent.

These fields change no verdict. When a yuno runs after a crash, they say how the
process before it ended. The next launch by the agent empties them. The watcher
of the yuno writes them in a file ([the end file](#entry-point-end-file)), so a
restart of the agent does not lose them.

(yuneta-agent-alerts)=
## The alerts of the node and their email (`list-alerts`, `alert_to`)

The agent knows what somebody has to look at in its node (7.38.0+):

```bash
# what there is now
ycommand -c 'list-alerts'
# an email when each alert starts, and when it is over
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=alert_to value=ops@example.com'
```

```json
[
    {
        "gobj": "C_YUNO^one",
        "why": "disk_low",
        "id": "",
        "detail": "less than 10% free in the filesystem of /yuneta, of 1832 GB",
        "since": 1798192710,
        "yuno_id": "7601",
        "yuno": "builder^one",
        "kind": "alert",
        "mailed": true
    }
]
```

An alert has one of three kinds:

| `kind` | It starts | It is over |
|---|---|---|
| `down` | The link of a yuno with the agent closes, and the agent did not stop the yuno. The yuno ended, or it lost its link. Or the agent launched the yuno and it did not connect (`not_connected`, 7.45.0+). | The yuno connects again, for example because its watcher launched it. |
| `degraded` | The yuno says that it is [degraded](#c_yuno_status). | It says `ok`. |
| `alert` | The yuno says an [alert](#c_yuno_alerts), for example `disk_low`, `certificate_expires`, `store_copy_failed` or `node_lost`. [The table of the alerts](#c_yuno_alerts) has all of them. | It says that the alert is over. |

The three are over too when the agent stops the yuno (`kill-yuno`,
`deactivate-snap`), and when somebody disables or deletes it. The agent says its own
faults with an empty `yuno_id`.

The email goes through the yuno `emailsender` of the node, and its sender is
the `from` of that yuno. `alert_to` takes a list of addresses with commas. These
attributes of the service `agent` control it:

| Attribute | Default | Use |
|---|---|---|
| `alert_to` | empty | Destination of the emails. With no value there is no email, and `list-alerts` works. |
| `alert_delay` | `30000` | Milliseconds from an alert to its email. What starts or ends in that time goes in the same email. |
| `alert_min_period` | `600000` | Minimum milliseconds between two emails. |
| `alert_not_connected` | `600000` | Milliseconds from the launch of a yuno to its alert when it did not connect (7.45.0+). `0`: no alert of a yuno that was launched and did not connect. A launch that failed has its alert also with `0` (up to 7.48.1 it had none). |
| `alerts_to_controlcenter` | `false` | [The control center says the alerts of this node](#yuneta-agent-alerts-to-controlcenter) (7.45.0+). |

```text
Subject: web-01: 1 alerts started, 2 over

Node web-01

Started, and over now:
- builder^one: down (link_closed): the yuno ended or lost its link, and the agent did not stop it
  since 2026-12-25 10:54:53 +0100, over 2026-12-25 10:54:55 +0100

Over:
- builder^one, gate^two: alert (disk_low): less than 10% free in the filesystem of /yuneta, of 1832 GB
  since 2026-12-25 10:54:49 +0100, over 2026-12-25 10:54:55 +0100

Alerts now: 0. To see them: ycommand -c 'list-alerts'
```

A yuno that the agent launches and that does not connect has an alert too, for example after a boot. Its `detail` says how
the yuno ended, when it is known, with its last ERROR:

```json
{
    "why": "not_connected",
    "detail": "it was launched and did not connect: it ended by itself with exit code 0. Its last error: Cannot open the store",
    "yuno": "db_history^one",
    "kind": "down"
}
```

- **The yuno ended in the first minute.** The alert starts one minute after the launch. If its watcher launched it again
  only one time, the yuno can be good now, so the alert waits as if the yuno lives.
- **The launch failed.** The alert starts at once. When it failed before there was a process, the `detail` is
  *"it cannot be launched: the log of the agent has the cause"*.
- **The yuno lives and did not connect, it ended later, or nobody knows how it ended.** The alert starts after `alert_not_connected`. That
  time must be longer than the start of the slowest yuno of the node, because a large store takes time to load. If the
  yuno connects later, the alert is over.

```bash
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=alert_not_connected value=1800000'    # 30 minutes
```

CAUTION: do not set `alert_not_connected` to 0 because a yuno is slow to start. With 0, a yuno that ends in its first
minute has no alert either. Give it a longer time, as in the example.

What to know:

- When no `emailsender` plays in the node, the agent logs one ERROR and keeps
  the alerts. The email goes when an `emailsender` plays. For a node that has no
  `emailsender`, use [`alerts_to_controlcenter`](#yuneta-agent-alerts-to-controlcenter).
- When the `emailsender` answers that the email is not in its queue, or it does
  not answer in 10 seconds, the agent logs one ERROR. The alerts are not `mailed`,
  and the agent sends the email again after `alert_min_period` (5 seconds or more).
  An `emailsender` that was only slow can then send the email two times.
- The agent takes 1000 alerts of each yuno at most. It leaves out the others, with a WARNING.
- A line of the email names 10 yunos at most, and then it says how many more have the same alert (*"and 5 more"*).
- A section of the email has 100 lines. When there are more alerts, the last line says how many
  (*"... and 30 more, in the next email"*), and the next email says them after `alert_min_period`.
- With no email, 1000 alerts that ended wait at most. Then the agent forgets the oldest ones, with one WARNING.
- The table is in memory. After a restart of the agent, the alerts that last
  are said again, with a new email.
- A node that is off sends no email. The control center says it, with the alert
  [`node_lost`](#controlcenter-node-lost) in the node of the control center. When the
  node of the control center is the one that is off, [another node says it](#yuneta-agent-link-lost).
- Up to 7.44.5 a yuno that never connected had no alert. `check-yunos` says it, with
  the verdict `not running`.

(yuneta-agent-alerts-to-controlcenter)=
### A node with no `emailsender` (`alerts_to_controlcenter`)

The agent of a node with no `emailsender` cannot send an email. With `alerts_to_controlcenter`, it tells its alerts to its
control center (7.45.0+). The control center says them, and the agent of the node of the control center lists them and
sends the email:

```bash
# in the node with no emailsender
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=alerts_to_controlcenter value=1'
# in the node of the control center
ycommand -c 'list-alerts'
# "yuno": "controlcenter^cc1", "kind": "alert", "why": "node_alert",
# "detail": "node 'web-02': builder^one: alert (disk_low): less than 10% free in the filesystem of /yuneta, of 1832 GB"
```

- It is off by default. A node does not start to tell its alerts because somebody deleted its `emailsender`.
- The node says no address. The `alert_to` of the node of the control center decides who gets the email.
- The control center takes the alerts only from [a node accepted by its key](#controlcenter-node-keys).
- The control center must be 7.45.0 or later. An older one does not say that it takes the alerts, and the agent does not
  send them to it. The agent logs one WARNING in each session.
- The agent sends the whole list one second after a change, and again at each new session. It sends 20 alerts at most
  and how many it left out, and the control center says that number.
- When the node disconnects, its alerts do not end, because nobody knows if they did. The agent says its list when it is
  back. [`node_lost`](#controlcenter-node-lost) says that the node is lost.
- When you turn it off, or somebody refuses the node, the control center ends the alerts of the node.
- Do not use it in the node of the control center. Its agent has these alerts already, and lists each one two times.

(yuneta-agent-log-errors-to-controlcenter)=
### The errors of this node in the control center (`log_errors_to_controlcenter`)

The `logcenter` of a node groups the warnings and errors of its yunos, and tells them to the agent
([`EV_LOG_ERRORS`](#logcenter-log-errors)). With `log_errors_to_controlcenter`, the agent sends them to its control center
(7.45.0+), which gives them to who [subscribes to the errors of the nodes](#controlcenter-node-errors):

```bash
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=log_errors_to_controlcenter value=1'
```

- It is off by default: the text of an error can say things of the node.
- The agent takes the errors only from the yuno with the role `logcenter`.
- What happens with no session with the control center is not sent later. `logcenter` has it, see
  [`display-summary`](#logcenter-summary-details).
- The control center must be 7.45.0 or later. An older one does not say that it takes the errors, and the agent does not
  send them to it. The agent logs one WARNING in each session.

(yuneta-agent-link-lost)=
### The control center itself is lost (`link_lost`)

The control center says which node is lost. Nobody says it when the control center
is lost, or its whole node, because the email goes out from that node. For that, one or two
other nodes, each with its own `emailsender`, watch their link with the control
center (7.40.0+). In each of them:

```bash
# an email when there is no session with the control center for 10 minutes
ycommand -S __yuno__ -c 'write-attr gobj_name=controlcenter attribute=timeout_link_lost value=600000'
ycommand -S __yuno__ -c 'write-attr gobj_name=agent attribute=alert_to value=ops@example.com'
```

```text
Alert (link_lost): no session with 'controlcenter' since 2026-12-25T18:20:11.0+0100
```

It is `0` by default, and there is no alert. Do not set it in every node: when
the control center is lost, each node sends its own email. The alert also comes
when the fault is in the network of the node that watches, and then the email
goes when the network works again. The attribute is [of any link](#ievent-link-lost)
between two yunos.

(yuneta-agent-busy)=
## A busy yuno is not stopped (`ignore_busy`)

A yuno can say that a stop now loses its work (7.38.0+). Four commands then
refuse at once, and do nothing: `kill-yuno` (with `force=1` too),
`disable-yuno`, `activate-snap` and `deactivate-snap`. They do not wait. The answer has the
result `-1` and one row for each busy yuno:

```bash
ycommand -c 'kill-yuno id=7601'
#   ERROR -1: yuneta_agent^<node>: kill-yuno refused, nothing done: 1 yuno(s) busy,
#             the first 7601 builder^one (job): wait, or ignore_busy=1
```

```json
[
    {
        "id": "7601",
        "yuno_role": "builder",
        "yuno_name": "one",
        "busy_why": "job",
        "busy_detail": "building the package",
        "busy_since": 1798189513
    }
]
```

Wait until `check-yunos` says `"busy": false`, or go on and lose the work:

```bash
ycommand -c 'kill-yuno id=7601 ignore_busy=1'
ycommand -c 'deactivate-snap ignore_busy=1'
```

- `kill-yuno` and `disable-yuno` refuse when one of the yunos that they match is
  busy. They then stop none of them.
- `deactivate-snap` refuses when it has to restart a busy yuno. A busy yuno
  that it keeps running does not stop it.
- `deactivate-snap all=1` refuses when any yuno is busy, and so does
  `activate-snap`, because the agent knows what a snap launches only after it
  loads the snap. `deactivate-snap` does the same while a snap is active.
- `pause-yuno` does not refuse. It pauses the services of the yuno, and the
  process stays alive.
- A busy yuno that is not connected to the agent cannot say it.

(yuneta-agent-min-sdk)=
## A snap too old for a store is refused (`ignore_min_sdk`)

A store can hold what an older SDK does not know: encrypted records and
compressed files need an SDK of 7.36.0 or later. A yuno of 7.38.0 or later
tells the agent the oldest SDK that can open its stores
([`min_sdk_version`](#c_yuno_min_sdk)). `activate-snap` looks at the binary that
the snap has for that yuno. If its SDK is older, the command refuses at once and
does nothing:

```bash
ycommand -c 'activate-snap name=pre-upgrade-20261230'
#   ERROR -1: yuneta_agent^<node>: activate-snap refused, nothing done: the snap has 1 yuno(s)
#             with a binary too old for their stores, the first 7601 db_history^one
#             (SDK 7.35.0, it needs 7.36.0): ignore_min_sdk=1 to go on
```

```json
[
    {
        "id": "7601",
        "yuno_role": "db_history",
        "yuno_name": "one",
        "yuno_disabled": false,
        "role_version": "2.4.0",
        "yuneta_version": "7.35.0",
        "min_sdk_version": "7.36.0"
    }
]
```

Install a corrected release instead of the snap. `ignore_min_sdk=1` goes on, and
then the old binary writes plain records in an encrypted store.

- The agent keeps the version of each yuno on its disk (`yunos_min_sdk`), and
  the version only goes up. `check-yunos` says it, with the yuno running or not.
  If the yuno has a new store, or its store was expanded, use
  `ignore_min_sdk=1`.
- A yuno that did not run one time with an SDK of 7.38.0 said nothing, and the
  agent does not refuse for it.
- A yuno that the snap has disabled counts too. The snap does not start it, but
  the old binary opens the store when somebody enables the yuno. The field
  `yuno_disabled` says it. If no other yuno is in the list, use `ignore_min_sdk=1`.
- A binary that does not say its SDK counts as an old one. Then `yuneta_version`
  is empty.
- If the snap cannot be read whole, nobody can say it, and the command is refused with
  the cause. `ignore_min_sdk=1` goes on there too. The way back does not go on: the alert
  `restart_not_confirmed` has the cause.
- Only `activate-snap` and the [way back](#yuneta-agent-confirm-restart) of `deactivate-snap` look at
  it. `update-binary` and `install-binary` do not.

(yuneta-agent-confirm-restart)=
## A restart that goes back by itself (`back_to`, `confirm-restart`)

After a deploy, somebody must look at the node and go back if it is not correct. Sometimes nobody
can: the yuno that deploys is one of the yunos that restart, or the node lost its link. With
`back_to` and `confirm_within` (7.44.5+), the agent goes back by itself when nobody confirms the
restart in time:

```bash
ycommand -c 'shoot-snap name=pre-upgrade-20261229'
# ... install the new binaries and configurations, find-new-yunos create=1 ...
ycommand -c 'deactivate-snap back_to=pre-upgrade-20261229 confirm_within=300'
ycommand -c 'check-yunos'          # is the node correct?
ycommand -c 'confirm-restart'      # yes: it stays
```

With no `confirm-restart` in 300 seconds, the agent activates the snap `pre-upgrade-20261229`, as
[Recipe E](#dy-recipe-rollback) does by hand. To go back before that time, activate the same snap:

```bash
ycommand -c 'activate-snap name=pre-upgrade-20261229'
```

Without the two parameters, `deactivate-snap` does the same as always. The agent does not judge if
the restart was good. A yuno can run and play, and not do its work, and `check-yunos` does not see that.
So the one who confirms decides what to look at.

`check-yunos` says the restart in `restart_confirm`, and the answer of `deactivate-snap` has the same data:

```json
{
    "state": "waiting",
    "back_to": "pre-upgrade-20261229",
    "confirm_within": 300,
    "asked_by": "deployer@example.com",
    "asked_at": 1798571611,
    "confirm_by": 1798571911,
    "extended": 0,
    "starts": 0,
    "ended_at": 0,
    "why": ""
}
```

| `state` | The node |
|---|---|
| `waiting` | restarted, and waits for `confirm-restart` until `confirm_by`. |
| `confirmed` | stays as it is. |
| `went back` | activated the snap. `why` is `not confirmed in time`, `the agent started again and again with nobody to confirm it`, or `activate-snap` when a person did it. |
| `cannot go back` | stays as it is, with nobody that confirmed it. `why` has the cause. |

- **The time starts with the command**, so it includes the restart. The agent waits up to 10 seconds
  for the old processes, plus [`timeout_orderly_stop`](#yuneta-agent-orderly-stop). Then each
  yuno needs its own time to start. The maximum is 86400 seconds.
- **The snap must exist, and its binaries must be able to open the stores.** The agent looks at both before it restarts
  a yuno, and refuses the command with nothing done ([`min_sdk_version`](#yuneta-agent-min-sdk)). It looks again at the
  end of the time. If a yuno of the new release changed its store in the meantime, the old binary cannot open it. Then the
  agent does not go back: `cannot go back`.
- **Only one restart waits.** Until its end, the agent refuses another `deactivate-snap`, the
  activation of another snap, and `remove-snap` of the snap to go back to.
- **The way back is of the whole node.** It also undoes what other people changed after the snap. It
  does not ask if a yuno is [busy](#yuneta-agent-busy). It restarts only the yunos whose launch changes.
- **A snap holds versions, not files.** It does not bring back a binary that `update-binary` replaced.
- **The wait is on disk.** If the agent or the machine restarts, the wait goes on. The
  agent then gives at least 60 seconds to confirm, or `confirm_within` if that is less.
- **When the node goes back by itself, it is said.** The log has a WARNING, or an ERROR when the node cannot go back. The
  [alert](#yuneta-agent-alerts) `restart_not_confirmed` starts, and it is over at the next restart of the node
  that somebody asks for. A restart of the agent does not end it (7.45.0+).
- **Two starts of the agent can give more time, and the third one goes back.** Only a start with less than those 60 seconds
  left gives more time, and `extended` counts them. At the third one the node goes back at once. The yunos are not
  connected to the agent yet at that time, so all of them restart. In this way, an agent or a machine that falls again
  and again does not keep a bad release. Up to 7.44.5 each start gave the time again, and the node did not go back by
  itself.
- **After ten starts of the agent, the next one goes back too.** A machine that has no clock with a battery can start each
  time at the same hour, and then the time of the wait never ends. So `starts` counts all the starts in the wait, whatever
  the clock says.
- **After the way back the snap is active.** To leave it, see [Recipe E](#dy-recipe-rollback).

`confirm-restart` answers `-1` when no restart waits, and its data has the last one. If the answer to a
first `confirm-restart` was lost, send it again and look at `state`.

(yuneta-agent-list-stores)=
## The stores of the node and their copies (`list-stores`)

Since 7.41.0 the agent lists the stores of [timeranger2](#timeranger2) that the yunos
of its node opened to write, with the newest copy of each one. So you see which store
has no copy:

```bash
ycommand -c 'list-stores'
ycommand -c 'list-stores no_copy=1'                 # only the ones that are not `copied`
ycommand -c 'list-stores yuno_role=db_history'      # also id, realm_id and yuno_name
```

```text
yuneta_agent^node-a: 7 stores, 6 with no copy, 1 yunos that do not say their stores
```

The `state` of a store is one of these:

| `state` | Meaning |
|---|---|
| `copied` | It has a copy. |
| `no-copy` | It has no copy, and it can have one. `why` says what is missing. |
| `cannot` | Nothing can copy it: its yuno opens it with no `C_TRANGER`, and a `C_TRANGER` is who makes the copies. |
| `unknown` | The yuno does not say its stores: its binary is of an SDK before 7.41.0, or it did not run yet. The row has no `path`. |

To give a copy to a store that says `no-copy`, configure
[`copy_directory` and `copy_at`](#c-tranger-copy-directory) in its `C_TRANGER`.

The agent has stores too: its treedb has the realms, the yunos, the binaries and the
configurations of the node. To copy it, write the attributes in the `global` of
`/yuneta/agent/yuneta_agent.json`, with the name that the field `gobj` gives, and restart the agent:

```json
{
    "global": {
        "tranger_treedb_yuneta_agent.copy_directory": "/yuneta/store/copies",
        "tranger_treedb_yuneta_agent.copy_at": "03:10",
        "tranger_treedb_yuneta_agent.copies_kept": 2
    }
}
```

The directory must exist, on the filesystem of `/yuneta/store`. With no copy of that day, the agent makes one
10 seconds after its start. An [`archive_sender`](#archive-sender-copies) sends it to another machine as any other copy.

These are the fields of each row. The times are seconds (UTC), and 0 is no time:

| Field | |
|---|---|
| `yuno_id`, `yuno_role`, `yuno_name` | The yuno of the store. The stores of the agent have an empty `yuno_id`. |
| `yuneta_version` | The SDK of its binary. Empty if the agent does not know it yet. |
| `running`, `open` | The yuno runs, and it opened the store since it started. |
| `state`, `why` | See above. `why` is empty when the store is `copied`. |
| `why_code` | The same as `why` in one word, for a program (7.42.0+). See below. |
| `path`, `database` | The directory of the store, and its name in a copy. |
| `gobj` | The `C_TRANGER` that has it. Empty: none. |
| `encrypted` | The store [encrypts its records](#guide-encrypt-store). |
| `copy_directory`, `copy_at`, `copies_kept` | The configuration of the copies. |
| `journal_directory` | Where the store writes [its journal](#c-tranger-journal-directory), for a live replica in another machine (7.42.0+). Empty: none. |
| `last_copy_id`, `last_copy_t`, `last_copy_files`, `last_copy_bytes` | The newest copy. |
| `last_try`, `last_try_t`, `last_try_cause` | `ok` or `failed`: how the last work of a copy ended, when, and why it failed. |
| `seen_t` | When the yuno last said the store. |

The text of `why` can change in a new version, and `why_code` does not:

| `why_code` | `state` | What is missing |
|---|---|---|
| `no_directory` | `no-copy` | Its `C_TRANGER` has no `copy_directory`. |
| `no_time` | `no-copy` | It has no `copy_at`, and nobody asked for a copy. |
| `first_pending` | `no-copy` | The time of its first copy did not come yet. |
| `failed` | `no-copy` | The last copy failed. `last_try_cause` says why. |
| `no_tranger` | `cannot` | Its yuno opens it with no `C_TRANGER`. |
| `old_yuno` | `unknown` | The binary of the yuno is of an SDK before 7.41.0. |
| `not_said` | `unknown` | The yuno did not run since the agent knows its stores. |

- Each yuno [says its stores](#c_yuno_stores) to the agent, and the agent keeps them on its disk (`yunos_stores`). So
  the stores of a yuno that does not run are in the list too.
- The agent reads the copies in the disk when you ask. So a copy that somebody deleted by
  hand is not in the list.
- A store that the yuno does not open any more stays in the list, with `open` false,
  because its data is still in the disk. It leaves the list when its directory does not exist, or when
  its yuno is deleted.
- A copy that failed does not change the `state` of a store that has an older copy. Look
  at `last_try` too, or at the alert `store_copy_failed` of [`list-alerts`](#yuneta-agent-alerts).
- `journal_directory` is configuration too: it does not say how the replica goes. To know that,
  see [`list-replicated`](#archive-sender-replicas) of the `archive_sender` of the node. A store with a replica and no copy is `no-copy`, because
  a replica does also the deletes by mistake.
- The role `agent-read` grants this command.

(yuneta-agent-crash-yuno)=
## Crashing a yuno on purpose (`crash-yuno`)

A test of faults crashes a yuno while a load runs. Then it measures what is
lost, and how long the yuno takes to run again. Since 7.34.29 the agent does
it with `crash-yuno`:

```bash
crash-yuno id=2120                  # SIGSEGV: a crash
crash-yuno id=2120 signal=KILL      # what the OOM killer sends
crash-yuno id=5120 signal=ABRT      # an abort
```

The user needs the permission `crash-yuno`. The agent sends the signal to
the process of the yuno, after it makes sure that the pid is a process of
that yuno (its `argv[0]` is its role, its configuration is in its bin
directory). The signal never goes to the watcher of the yuno. The watcher
launches the yuno again, also after a SIGKILL (7.34.22+). A yuno with no
watcher stays down, and the answer says so:

```text
yuneta_agent^node-a: yuno 2120 (pid 4242) sent Segmentation fault: its watcher launches it again
```

The `data` of the answer is `{"id", "pid", "signal", "watcher"}`. A refusal
has a `reason` in its `data`: `no-permission`, `no-id`, `bad-signal` (a
signal that is not `SEGV`, `KILL` or `ABRT`), `not-found`, `not-running`,
`not-its-process` or `kill-failed`. The log of the agent has an INFO *"yuno
crashed on purpose (crash-yuno)"* with the pid and the signal. To stop a
yuno in order, use `kill-yuno`.

(yuneta-agent-stores)=
## The stores of a load test (`check-store`, `delete-store`)

A load test starts each run from an empty store, and checks the store at the
end. Since 7.34.29 the agent does both, so a scenario needs no shell on the
node:

```bash
# check a topic: records, keys, duplicates, gaps, rate, latency
check-store path=mydb/myowner/stress.example.com/tracks/raw_tracks expected=72574000
check-store-status                  # the last job; job=<job> for another one

# empty the store of a realm and the queue of a gate, their yunos stopped
delete-store path=mydb/myowner/stress.example.com/tracks/raw_tracks
delete-store path=queues/gate_msgs2/gate_central^2120-0
```

A path is relative to `/yuneta/store`, or absolute inside it. It must be at
least two levels down, with no segment that is `..`, `.` or empty, and with
no symbolic link below the store.

A role that grants `check-store`, `delete-store` and `crash-yuno`, and
nothing else, is in [](#controlcenter-own-scenarios), item 4.

### Checking a topic (`check-store`)

`check-store` runs [`tr2check`](#util-tr2check), the tool of the package
(`/yuneta/bin/tr2check`), on a timeranger2 topic in a job of its own. The
check of tens of millions of records takes minutes, and neither the agent
nor a yuno waits for it. The tool opens the topic as not master, so the yuno
of the topic can run. The user needs the permission `check-store`, also for
`check-store-status`.

| Parameter | Default | Meaning |
|---|---|---|
| `path` | | The directory of the topic |
| `expected` | `0` | The distinct sequences that the test sent, all keys together. 0: not checked |
| `seq_field` | `seq` | The field with the sequence number |
| `seq_scope` | `key` | `key`: one sequence for each key. `topic`: one for the whole topic |
| `rkey` | | Check only the keys that match this regular expression (POSIX extended) |
| `list_max` | `5` | The examples listed for each defect |
| `store_key` | | The name of the keys of an encrypted store, as `list-store-keys` says it |

The topic of an encrypted store needs `store_key`. The agent gives tr2check
the paths of the files of keys (`<name>.keys`, and `<name>.groups/` when it is
there), and never a key. Without it the job ends with the `result` `ERROR`
and the reason, because the topic could not be checked:

```bash
ycommand -c 'check-store path=mydb/acme/site.prod/raw_tracks store_key=mydb'
```

The answer comes at once, with the job:

```text
yuneta_agent^node-a: check of '/yuneta/store/.../raw_tracks' started, job 1797377602419: check-store-status job=1797377602419 gives its result
```

`check-store-status` gives the `state` of the job: `running`, `done` with
the `result` of tr2check, or `failed` when tr2check ended with no result. The
`result` is the json of tr2check. Its own `result` is `PASS`, `FAIL`, or
`ERROR` with the reason in `error`:

```json
{"job": "1797377602419", "path": "/yuneta/store/.../raw_tracks",
 "started_at": 1797377602, "pid": 4242, "start_time": 991234,
 "options": {"expected": 72574000, "seq_field": "seq", "...": "..."},
 "state": "done",
 "result": {"records": 72574000, "keys": 200000, "duplicated": 0,
            "gaps": 0, "missing": 0, "result": "PASS", "...": "..."}}
```

One job runs at a time, because tr2check can take most of the free memory.
A second one is refused with `busy`. The jobs are in
`/yuneta/agent/check-store/<job>/`, and the agent keeps the last 10. A
refusal has a `reason` in its `data`: `no-permission`, `bad-path`,
`not-found`, `not-a-topic`, `bad-option`, `no-keys`, `no-tool`, `busy`,
`no-job-dir` or `launch-failed`, and for `check-store-status` also `bad-job`.

### Deleting a directory of the store (`delete-store`)

`delete-store` deletes one directory of the store. The user needs the
permission `delete-store`. No role has it by default, except a role with the
permission `*`. The agent refuses the delete in these cases, each one with
its `reason` in the `data`:

| Reason | When |
|---|---|
| `bad-path` | The path is outside the store or less than two levels down, has a segment `..`, or has a symbolic link or a file on the way |
| `reserved` | The path is in a directory of the agents and the node: `agent`, `certs`, `packages` or `backups` |
| `no-owner` | No yuno of this agent owns the path. A yuno owns the stores of its realm, `<service>/<owner>/<realm_id>/...`, with its realm id as the third segment and the owner of that realm as the second one. It also owns a segment below the first one that starts with its `<role>^<name>`, followed by nothing, `-`, `.` or `_` (the queue of a gate: `queues/gate_msgs2/gate_central^2120-0`). A realm id or a `<role>^<name>` at another place owns nothing (since 7.34.30) |
| `owner-running` | A yuno that owns the path runs, or lives with no channel to the agent. Stop it with `kill-yuno` first |
| `open-files` | A process of the user of the agent has a file open under the path. The answer names the first one. Up to 7.34.57 no open file was found when `/yuneta/store` was a link to another disk |
| `mount-point` | The directory is a mount point, which cannot be renamed |

The agent renames the directory at once, beside itself, to
`.<name>.deleting-<ms>`. Then a daemon (`rm -rf`) removes it. So the
directory is gone when the answer comes, and the agent does not stop for
gigabytes of files:

```text
yuneta_agent^node-a: '/yuneta/store/queues/gate_msgs2/gate_central^2120-0' deleted (its space is freed in the background)
```

The `data` is `{"path", "deleted": true, "owners": [<yuno ids>], "trash",
"rm_pid"}`. A path that is not there answers 0 with `"deleted": false`. The
log of the agent has an INFO *"delete-store: directory of the store
deleted"*, with the path and its owners.

(yuneta-agent-restart-agent22)=
## Restarting agent22 (`restart-agent22`)

`restart-agent22` restarts `agent22` in its unit with the binary on disk, or
starts `agent22` when it does not run (7.34.19+). It uploads nothing:

```bash
ycommand -c 'restart-agent22'
#   yuneta_agent^node1: restart of yuneta_agent22.service queued: it starts yuneta_agent22 7.34.19
#   data: {"unit": "yuneta_agent22.service", "version": "7.34.19", "was_running": true}
```

Send it only while `agent22` is not the agent that carries your session.
Never restart the two agents at the same time.

On a node that builds from source, the build puts both agents on disk and
restarts neither of them. This is the case for `build-package` of
`agent22` and for `yunetas build`. Then the deploy center does two steps,
one agent at a time:

1. `upgrade-agent` of `agent22` restarts the main agent (see
   [`yuneta_agent22`](#agent22-upgrade-agent)).
2. When the main agent answers again, `restart-agent22` of the main agent
   restarts `agent22`.

Up to 7.34.18 no command did step 2. The `agent22` of a source node kept
its old version until somebody restarted it on the node: on 2026-12-13
four source nodes ran an `agent22` of 7.34.9 to 7.34.17 beside a main
agent of 7.34.18. On a package node the postinst of the package restarts
`agent22`. There, `restart-agent22` is a restart, for example after a
change of the json file of `agent22`.

The command takes no parameters. It does these steps:

1. It refuses the command while a `build-package` job of `agent22` runs.
   The job holds `/yuneta/agent/build-package/lock`, and it replaces the
   agents on disk.
2. It runs `/yuneta/agent/yuneta_agent22 --print-role`, with the limit
   `timeout_print_role` of the agent. If the binary does not say the role
   `yuneta_agent22`, the command refuses. The version that the binary says
   is the `version` of the answer.
3. It reads the main process of `yuneta_agent22.service` (`systemctl show
   -p MainPID`). If the unit does not run `agent22`, but an `agent22` runs,
   the command refuses. The agent knows that an `agent22` runs from the pid
   that `agent22` writes at its start, in
   `/yuneta/realms/agent/yuneta_agent22.pid`, and from the command line of
   that pid.
4. It runs `sudo -n systemctl restart --no-block yuneta_agent22.service`.
   A restart starts a unit that does not run.

The answer comes before `agent22` is back. The deploy center asks `agent22`
its version when it connects again. `was_running` is false when the unit
did not run `agent22`: then the comment says *"agent22 did not run: start
of yuneta_agent22.service queued"*.

A refusal has the result -1 and a `reason` in its data:

| `reason` | When | What to do |
|----------|------|------------|
| `no-permission` | The operator does not have the permission `restart-agent22`. | Link the user to the role `agent-restart-agent22` (below). |
| `busy` | A `build-package` job of `agent22` runs. | Ask again when `build-package-status` of `agent22` says that the job ended. |
| `build-lock-error` | The agent cannot read the lock of `build-package`. | Read the log of the agent. |
| `not-agent22` | `/yuneta/agent/yuneta_agent22` is not there, or it does not say the role `yuneta_agent22`. | Put an `agent22` binary there. |
| `outside-unit` | An `agent22` runs, and its unit does not run it: somebody started it with `--start` in a shell. A start of the unit meets that `agent22` and fails. | Stop it with `--stop`, then start the unit. |
| `restart-failed` | `sudo -n systemctl restart` failed: `yuneta` cannot use `sudo`, or the node has no unit. | Read the log of the agent. |

The permission is `restart-agent22`. The role `root` has every permission.
The `main.c` of the main agent seeds the role `agent-restart-agent22`
(7.34.19), which grants this permission and nothing else. The json file of
the main agent links the user of the deploy center to it:

```json
"global": {
    "Authz.initial_load": {
        "users": [
            {
                "id": "deployer@example.com",
                "roles": [
                    "roles^agent-restart-agent22^users"
                ]
            }
        ]
    }
}
```

Link the user only when the agent that runs has the role. A seed that names
a role that the store does not have is an ERROR at every start. To link it
on a node with an agent older than 7.34.19, put the role itself in the json
file too, as it is in the `main.c`:

```json
"roles": [
    {
        "id": "agent-restart-agent22",
        "disabled": false,
        "description": "restart-agent22 of the agent, nothing else: agent22 restarts with the binary on disk",
        "realm_id": "*",
        "parent_role_id": "",
        "service": "agent",
        "permission": "restart-agent22"
    }
]
```

The command refuses no kind of node, so the role can be linked on every
node. The rules of these seeds (the case of the key `Authz.initial_load`,
the lists merged as a set) are in the permissions of
[`yuneta_agent22`](#agent22-permissions).

The test `test_c_agent_restart_agent22` pins each case.

## Redundancy

Every node also runs [`yuneta_agent22`](yuneta_agent22.md), a minimal second
agent kept alive as an escape hatch so a node is never left unmanageable.
Each agent can restart the other. `upgrade-agent` of `agent22` replaces the
binary of the main agent and restarts it, and `restart-agent` of `agent22`
restarts it with the binary on disk (7.34.21+, see
[`yuneta_agent22`](#agent22-restart-agent)). `restart-agent22` of the main
agent restarts `agent22`.

## Deep dive

The agent is documented at length under **Operating Yuneta**:

- [Entry point (main + watcher)](../../../yunos/c/yuno_agent/ENTRY_POINT.md)
- [Yuno lifecycle](../../../yunos/c/yuno_agent/YUNO_LIFECYCLE.md)
- [Debugging a yuno](../../../yunos/c/yuno_agent/DEBUGGING.md)
- [Inter-process communication](../../../yunos/c/yuno_agent/IPC.md)
- [Realms (multi-tenancy)](../../../yunos/c/yuno_agent/REALMS.md)
- [Scaffolding new yunos](../../../yunos/c/yuno_agent/SCAFFOLDING.md)
- [Auth, permissions, TLS](../../../yunos/c/yuno_agent/YUNO_AUTH.md)
- [gobj framework crash course](../../../yunos/c/yuno_agent/GOBJ.md)
- [timeranger2 + treedb crash course](../../../yunos/c/yuno_agent/YUNO_TREEDB.md)
