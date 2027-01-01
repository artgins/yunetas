# NODE_SEALING.md

**The black-box node: no inbound SSH, access only inward-out through the
controlcenter.**

> **Status: DESIGN PROPOSAL — not yet implemented.**
> This document is the validated mental model for a node-sealing lifecycle.
> The commands, the agent22↔agent heartbeat and the node-state topic described
> here **do not exist in the code yet**. Read the
> [What exists today](#1-what-exists-today-vs-what-this-proposes) table before
> assuming any of it ships. When a piece lands, move it from the "proposed"
> column to the "exists" column and link the commit.

---

## 0. The goal

A provisioned node is a **black box**: no operator can reach it by SSH. The only
way in is *inward-out* — the agent (and its redundant twin, `yuneta_agent22`)
hold an outbound connection to a controlcenter, and the controlcenter opens an
interactive **PTY** back down that connection. The forward door (SSH) is
closed. The reverse door, a PTY over the outbound link of the agent, is the
only door.

The break-glass of last resort is **the hosting provider's out-of-band console**
(OVH rescue mode / KVM / IPMI / serial). There is deliberately **no automatic
un-seal**: a sealed box stays sealed even if both reverse channels die, and is
recovered only from the provider console. This is the security/robustness trade
chosen for OVH-hosted nodes — see [§6](#6-break-glass-the-provider-console-is-the-contract).

---

## 1. What exists today vs what this proposes

| Piece                                   | Status | Where |
|-----------------------------------------|--------|-------|
| `C_PTY` pseudoterminal gclass           | **Exists** | [`kernel/c/root-linux/src/c_pty.c`](../../../kernel/c/root-linux/src/c_pty.c) |
| Agent/agent22 create a PTY for the CC   | **Exists** | [`yuno_agent22/src/c_agent22.c`](../yuno_agent22/src/c_agent22.c) (`gobj_create_service(name, C_PTY, …)`) |
| Outbound controlcenter client (`tcps://`) | **Exists** | both `main.c` (`controlcenter` service, `C_IEVENT_CLI` → `C_PROT_TCP4H`) |
| Dual-homing (agent `:1988` / agent22 `:1989`, `.com`/`.ovh`, and `:1994`/`:1995` before 7.30.4) | **Exists** | both `main.c` `__output_url__` |
| `node_owner != "none"` gates the CC link | **Exists** | [`c_agent.c`](src/c_agent.c) `mt_start`, [`c_agent22.c`](../yuno_agent22/src/c_agent22.c) `mt_start` |
| Long-lived controlcenter JWT + cert auto-sync | **Exists** | agent config `controlcenter.jwt`, `cert_sync_*` (see [`YUNO_AUTH.md`](YUNO_AUTH.md)) |
| agent22 survives an empty `node_owner` | **Exists** (7.45.0+) | Hardening #0 — [§5.1](#51-hardening-0-agent22-must-never-suicide) |
| **agent22 → agent CC-connection heartbeat** | **Proposed** | [§5.2](#52-the-agent22agent-heartbeat) |
| **`seal-node` / `unseal-node` / `node-seal-status`** | **Proposed** | [§3](#3-command-surface), [§4](#4-the-seal-is-self-proving-and-self-validating) |
| **`/yuneta/bin/yuneta-unseal-local`** (console break-glass) | **Proposed** | [§6](#6-break-glass-the-provider-console-is-the-contract) |
| **Node-state topic + fleet view** | **Proposed** (phase 2) | [§7](#7-node-state-phase-2) |
| **SSH-dependency ledger** — what still needs SSH, and at which tier | **Living inventory** | [§5.4](#54-the-ssh-dependency-ledger) |

---

## 2. The governing property: the OS enforces the seal, not the agent

For a real black box, **the seal must hold even when the agent is dead.** So
every seal step is a *persistent OS-level* change, not something the agent
re-applies on each boot:

| Step | Mechanism | Why it persists |
|------|-----------|-----------------|
| 1 · stop SSH | `systemctl disable --now ssh` | systemd will not start it on boot |
| 2 · firewall :22 | nftables rule dropping inbound `:22`, saved | survives reboot |
| 3 · keys | move every `~/.ssh/authorized_keys` → `…/authorized_keys.sealed`, `passwd -l` the bootstrap user | on-disk, survives reboot |
| 4 · agent port | nftables rule dropping inbound `:1993` (the agent's wss+OAuth2 listener, bound `0.0.0.0` today), saved | forces every operation through the reverse channel, and survives reboot |

None of these depend on a running agent. The agent is needed **only to
un-seal in-band** (over the reverse PTY). If the agent crashes, is SIGKILLed,
or fails to start, the box **stays sealed**. Step 1 (`disable sshd`) is the
primary lever, because it cuts every user at one time and not key by key. The
key-move is a second layer of defense.

Corollary: sealing is durable across reboot *by construction*. The agent does
**not** re-seal on startup, because the OS already holds the line.

### 2.1 The access doors: three SSH-less paths, and the mutual-update rule

Verified 2026-07-24 against the live artgins fleet. Excluding SSH (which is only
for hand-over / provisioning — "the machine is given to us"), a node is
reachable **three** ways, and they are **not** equivalent:

| # | Door | Endpoint | Reaches | Surface |
|---|------|----------|---------|---------|
| 1 | Direct to the agent | `wss://<node>:1993` (OAuth2) — **inbound** | the node's own `yuneta_agent` | full `C_AGENT` |
| 2 | Controlcenter, agent plane | `wss://<cc>.com:1996` → `command-agent agent_id=<node> cmd2agent=…` | `yuneta_agent` (`C_AGENT`) | **full**: deploy, lifecycle, realms, configs, snaps, `command-yuno`, `dir-*`, `read-*`, cert-sync, `open-console`, … |
| 3 | Controlcenter, agent22 plane | `wss://<cc>.ovh:1997` → `command-agent …` | `yuneta_agent22` (`C_AGENT22`) | **minimal**: `help`, `list/open/close-console`, `write-tty` (the shell), the packages and the main agent (`install-package`, `upgrade-agent`, `build-package`, `list/read-built-package(s)`), the projects and the tests of a source node (`build-projects`, `list-built-yunos`, `read-built-yuno`, `test-sdk`, 7.43.0), and the files, read only (`list-directory`, `read-file-chunk`, 7.34.4) |

- **Door 1 (`:1993`) is inbound** and open to `0.0.0.0` today — it is the one
  the seal must close (step 4 in the table above). Doors 2 and 3 are the node's
  **outbound** reverse channels to the controlcenter and are what survives the
  seal: you never connect *to* a sealed node, it reaches out and you ride its
  channel back down through the controlcenter.
- **The two controlcenter planes reach different agents with different
  surfaces.** `.com` with `agent` is full node management. `.ovh` with `agent22` is a
  deliberately minimal escape hatch: the console, the commands that install
  the agents, and (7.34.4) a read of any file of the node. So the
  redundancy is "a full agent + a bare-shell twin", not two equal copies. (On
  our 7.8.x nodes the homing is clean: `.com`→`yuneta_agent`,
  `.ovh`→`yuneta_agent22`. Legacy 6.x nodes can home differently.)
- **The controlcenter is a multi-tenant hub.** One CC (artgins) is the
  reverse-channel endpoint for *many* independent fleets (the nodes of
  several customers, a cluster of ~15, single boards, …). Any operator it
  authenticates with the `command-agent` permission can address every agent
  registered there. **Under a seal the controlcenter's security IS the whole
  fleet's security** — it needs the strongest hardening in the network. (This is
  compounded by the per-command gate being off on the nodes — see [§5.4](#54-the-ssh-dependency-ledger):
  authenticated ⇒ full non-gated surface on every node.)

#### The mutual-update rule — never saw off your own branch

The two agents exist so **each can maintain the other**. The agent is a
standalone daemon (not a managed yuno), so updating an agent binary is a
replace + `sudo systemctl restart yuneta_agent` (or `yuneta_agent22`: each
agent has its own unit since 7.25.21, and `--stop` / `--start` on a node without
them) run **on the box, from a root console**. You must open that
console through the *other* agent's plane:

- To update / restart **`yuneta_agent`** → through **agent22** (`.ovh:1997`):
  its `upgrade-agent` command on a node that builds from source (7.31.27), or
  a console opened there to do the stop/replace/start. If instead you entered
  through the agent's own plane (`.com:1996`) and killed it, you kill the very
  reverse channel your session rides on and **lose the node**.
- To update **`yuneta_agent22`** → through **`yuneta_agent`** (`.com:1996`):
  its `restart-agent22` command (7.34.19) when the new binary is on disk
  already (the build of a source node puts it there), or a console opened
  there.
- Rule: **you can never kill or restart the agent whose reverse channel carries
  your session.** Cross over — maintain each agent from the other's plane. This
  is the concrete operational reason for the two-agent design (mutual,
  cross-channel maintenance) and the sharp edge behind "never stop or upgrade
  both agents at once": doing so, or killing the one you came in on, strands the
  node with no in-band channel, recoverable only from the provider console
  ([§6](#6-break-glass-the-provider-console-is-the-contract)).

---

## 3. Command surface

Three agent commands, invoked **from the controlcenter over the reverse
channel** (and, for `node-seal-status`, locally over `:1991`):

| Command | What it does |
|---------|--------------|
| `seal-node [force=false]` | Run the [precondition gate](#4-the-seal-is-self-proving-and-self-validating), then apply the three OS-persistent steps. Records which steps it applied. |
| `unseal-node` | Reverse exactly the recorded steps. Only reachable while the reverse channel is alive. |
| `node-seal-status` | Report current seal state, the steps applied, and the last verification snapshot. |

`unseal-node` is **not** a recovery path for a dead channel — if the reverse
channel is down there is no way to deliver it. That case is the provider
console ([§6](#6-break-glass-the-provider-console-is-the-contract)).

---

## 4. The seal is self-proving AND self-validating

Two independent safety layers, because there is no automatic recovery:

**Self-proving.** `seal-node` arrives *through* the controlcenter→agent reverse
channel. If it executes and ACKs back, the channel demonstrably works at the
instant of sealing. You only ever close the forward door by sending a command
through the door that replaces it.

**Self-validating (the hard gate).** `seal-node` **refuses** unless *all* hold:

1. `node_owner != "none"`.
2. `controlcenter.jwt` present and **not expired** (the agent introspects its
   own `exp` claim).
   3. The controlcenter link of the agent is established. The session is
   connected, not only configured.
4. **agent22 is also connected** to its controlcenter — redundancy is present.
   See the heartbeat in [§5.2](#52-the-agent22agent-heartbeat). This is the one
   new piece that the gate needs.
5. `authz.jwks` present and the `tcps` client certs present.
6. A recent PTY self-test round-trip succeeded (or the live PTY session the
   command was issued from).

`force=true` bypasses the gate but logs *who* and *why* (the
[no-silent-errors axiom](../../../CLAUDE.md) applies). With no safety net,
`force` is "on your head".

---

## 5. The plumbing this exposes (must land first)

### 5.1 Hardening #0: agent22 must never suicide

Done (7.45.0+). When `node_owner` is empty, both agents say it with an ERROR,
write `"none"` and go on with no link to the control center (`mt_create` of
[`c_agent.c`](src/c_agent.c) and of [`c_agent22.c`](../yuno_agent22/src/c_agent22.c)).

Up to 7.44.5 agent22 did `exit(0)`. For a black box this was dangerous: if a
provisioning mistake cleared `node_owner`, the second agent ended at the time
when the node needed it.

### 5.2 The agent22↔agent heartbeat

The seal gate needs to know "is agent22 connected to its controlcenter?".
agent22 is **outbound-only** (it opens no listening port), and the two agents
talk to *different* controlcenters (`.com` vs `.ovh`), so the primary's
controlcenter cannot answer the question. The signal must be **node-local**:

> agent22 writes a small heartbeat — its CC-connection state + a timestamp —
> to a node-local sink the primary agent reads (a file under `/yuneta/agent/`
> or a record in the agent treedb). The primary derives "agent22 connected =
> last_seen within N seconds".

This mirrors the existing in-memory-presence pattern used elsewhere in the
fleet (touch-a-timestamp, derive liveness). It is the only new inter-process
channel the design introduces.

### 5.3 Expiry is a guaranteed brick

Sealed box + short-lived JWT or cert = a guaranteed eventual brick: the reverse
channel dies on expiry and the only way back is the console. Design rule for a
sealed node: **`controlcenter.jwt` and the `tcps` certs must be long-lived or
auto-renewed**, never short. (Today's agent JWT carries `exp` in 2038 —
effectively perpetual — and `cert_sync_*` already auto-renews the Let's Encrypt
path. Keep it that way. See [`YUNO_AUTH.md`](YUNO_AUTH.md).)

### 5.4 The SSH-dependency ledger

**The seal is blocked by whatever still needs SSH.** Sealing a node is not a
switch to flip — it is the moment every remaining SSH dependency turns into an
outage. So this ledger is a standing inventory, kept current: *policy is
agent-first — if the agent can do it, do it through the agent, and every time
something genuinely cannot be done through the agent, it gets recorded here.*

**Verified end-to-end SSH-less (2026-07-24).** The whole reverse-channel path
was exercised with a real non-owner operator identity (a test operator,
root in the controlcenter, **not** in any node's authz), no SSH anywhere:
operator → `wss://<cc>:1996` (OAuth2 password grant, client `yunetacontrol`) →
`command-agent agent_id=<node> cmd2agent=<cmd>` → node agent. Results on the
agent of a staging node:

- `list-agents`, and `command-agent … cmd2agent=list-yunos` → **worked**
  ("Command sent to 1 nodes" + the table). So **every Tier-1 command runs for
  any operator the controlcenter authenticates** — because the per-command
  `SDF_AUTHZ_X` gate is **off** on the node (`enable_command_authz` absent), so
  authentication alone is enough. The agent does not read the authz list of
  the node.
- `command-agent … cmd2agent=open-console` → **`No permission to 'open-console'
  in service 'agent'`**. The *only* command that refused, because
  `cmd_open_console` calls `gobj_user_has_authz` unconditionally and the operator is
  not in the node's authz.

**Two consequences for the seal.** (1) With the per-command gate off, the
security boundary of a sealed node collapses to *"who can authenticate to the
controlcenter"* plus *"who is in the node authz for `open-console`"* — the node
authz list governs the kitchen and nothing else. (2) To give a principal full
"to-the-kitchen" access you must add them to **each node's** authz (see the
identity model in [`IPC.md`](IPC.md) §4.7). `yuneta_admin@artgins.com`, a seed
immutable admin on every node, already has it, so it is today's working
full-access operator over the reverse channel.

Turning this into a real boundary (enable the gate + a role→permission matrix)
is deliberately deferred to a **single final phase** — the running backlog of
every place needing a role/permission check lives in
[`YUNO_AUTH.md`](YUNO_AUTH.md) §4.10.

The distinction below is **not** "possible / impossible" but which of three
tiers a task falls in:

**Tier 1 — a structured agent command exists.** Safe under a seal today.
Verified against [`c_agent.c`](src/c_agent.c) (2026-07-22 command surface):

- Yuno lifecycle: `run-yuno`, `kill-yuno`, `play-yuno`, `pause-yuno`,
  `enable-yuno`, `disable-yuno`, `create-yuno`, `delete-yuno`,
  `find-new-yunos`.
- Binaries: `install-binary`, `update-binary`, `delete-binary`.
  (`replicate-binaries` is in the table and is not implemented in v7: it
  answers `-1` *"…: replicate-binaries is not implemented"*.)
- Configs / realms: `create-config`, `edit-config`, `update-config`,
  `view-config`, `delete-config`, and the `*-realm` family.
- Snapshots: `shoot-snap`, `activate-snap`, `deactivate-snap`,
  `confirm-restart`, `remove-snap`, `snaps`, `snap-content`,
  `list-yunos-out-of-snap`.
- Observability: `read-file`, `read-binary-file`, `read-json`, the `dir-*`
  family (`dir-logs`, `dir-realms`, `dir-store`, …), `top`, `stats-yuno`,
  `trace-on-yuno` / `trace-off-yuno`, `command-yuno`.
- Fleet: `replicate-node`, `upgrade-node` — in the table, **not implemented
  in v7** (their v6 code is commented out): each answers `-1` *"…: <command>
  is not implemented"*. They replicated **realms' yunos**, they were *not* an
  OS package upgrade.
- Certs: `cert-sync-now`, `cert-sync-status`, and `info-certs` (7.34.47),
  the certificates of the node with their dates, their keys and the yunos
  that name them. Before it, an operator read them with `openssl x509` over
  SSH. Since 7.34.48 also `issue-cert`, `renew-certs`, `delete-cert`,
  `install-cert`, `list-certbot-certs` and the account and credentials of
  certbot (§5.6, phase D).
- The web server (7.34.48, §5.6): `webserver-status`,
  `list-webserver-confs`, the read, write, delete, restore and confirmation
  of its configuration, its test and its reload. A write needs nginx to run
  as `yuneta`.
- The bundles of the SPAs (7.34.48, §5.6): `upload-gui`, `rollback-gui`,
  `list-guis`, in place of `rsync` over SSH, and `delete-gui` (7.34.50). The
  `yunetas` CLI 1.7.4 drives them with `--node`: `yunetas publish-gui <dist>
  --fqdn <vhost>` makes the bundle and sends it in parts. The deploy center
  publishes its own SPA that way since 2026-12-21.
- **Reading any file of the node** (7.34.4). `agent22`'s `list-directory`
  and `read-file-chunk` (permission `read-files`) list any directory and
  read any regular file that the user of the agents can read, in chunks of
  8 MiB at most, through the control center (`.ovh:1997`). The Files
  workspace of `gui_agent` (1.7.0) uses them. The `read-file` and `dir-*`
  commands of the main agent read only under `/yuneta`. Nothing writes a
  file yet: see the `write-file` item of Tier 2.
- **Accepting a new node in its control center** (2026-11-17, 7.31.12/13). The
  control center pins a node's uuid to its key (`accept-node`), and until
  7.31.11 the key was readable only on the node, by SSH (`openssl x509 …
  | sha256sum`). Now it needs no SSH: the install prints it
  (`[postinst] This node for its control center: node_id=… spki_sha256=…`,
  from `yuneta-agent-cert key`), `list-nodes` shows the start of the key
  each node presented, and `accept-node node_id=… presented=<start>` pins
  the presented key when it starts as the operator compared (7.31.13). A node not accepted
  yet is not reachable through the control center, so the install output
  is the out-of-band channel. Keep it with the provisioning record. For a
  batch of nodes (a migration of the control center) an operator opens an
  enrollment for some minutes (7.31.15, `open-enrollment`), which accepts
  the key of each node with no key accepted.

- **Upgrading the main agent on a node that builds from source** (7.31.27).
  `agent22`'s `upgrade-agent content64=<binary>`, sent through the control
  center (`.ovh:1997`): it checks the role with `--print-role`, keeps one
  copy of the old binary as `backups/yuneta_agent` (none on a development
  machine, and up to 7.34.15 it was `yuneta_agent.bak-pre-<version>`),
  renames the new binary in place, and
  restarts `yuneta_agent.service` with `sudo -n systemctl restart
  --no-block`. Verified on a staging node 2026-11-20: a 36 MB binary went
  through the control center, the agent came back in its unit, and no yuno
  restarted. See the `yuneta_agent22` page.

- **Restarting `agent22` on a node that builds from source** (7.34.19).
  The build (`build-package` of `agent22`) puts both agents on disk and
  restarts neither, and `upgrade-agent` restarts only the main agent. The
  main agent's `restart-agent22`, sent through the control center
  (`.com:1996`) when the main agent answers again, restarts
  `yuneta_agent22.service` with the binary on disk (`sudo -n systemctl
  restart --no-block`). It starts the unit when `agent22` does not run.
  Up to 7.34.18 nothing did it: on 2026-12-13 four source nodes ran an
  `agent22` of 7.34.9 to 7.34.17 beside a main agent of 7.34.18, and two
  of them were restarted over SSH. See the `yuneta_agent` page.
- **Restarting the main agent with the binary on disk** (7.34.21).
  `restart-agent` of `agent22`, sent through the control center
  (`.com:1997`), restarts `yuneta_agent.service` (`sudo -n systemctl
  restart --no-block`), or starts it when it does not run. It is for a node
  whose main agent on disk is already the one it must run: a changed json
  of the main agent, a new group of `yuneta` (a process keeps the groups it
  started with), or a main agent older than the binary on disk. Up to
  7.34.20 only `upgrade-agent` restarted it, and that uploads a binary: on
  2026-12-14 `yuneta` got the group `adm` on central, so that `webstats`
  reads `fail2ban.log`, and the restart of its main agent needed SSH. See
  the `yuneta_agent22` page.

- **Upgrading the agents on a package node** (7.31.27). `agent22`'s
  `install-package url=<https url> sha256=<hex>` installs the `yuneta-agent`
  package in a transient systemd unit, and the postinst restarts the main
  agent and then `agent22`. `install-package-status` reads the result.
  Verified end to end through the control center on both package nodes
  (2026-11-20, 7.31.27): a wrong sha256 installs nothing, and the `.deb` and
  the `.rpm` of the version installed end in `done 0` with nothing changed.
  The first real upgrade (7.31.27 to 7.31.28, sha256 read from the
  `SHA256SUMS` of the release) ended in `done 0` on both nodes. The
  postinst restarted the main agent and then `agent22` in the middle of the
  install, and the install went on in its own unit.

- **Installing a riscv64 package on a package node** (2026-12-02). A riscv64
  board that builds from source makes the riscv64 `.deb`, and no release
  publishes it. Up to 7.32.9 it was copied to the node and installed with
  `dpkg -i` over SSH (in the Tier 2 list from 2026-11-20). Each step has a
  command now:
    1. The board makes the package at a tag with `build-package` of
       `agent22` (7.32.10+).
    2. The deploy center takes it through the control center with
       `list-built-packages` and `read-built-package` (7.32.9+), and serves
       it over `https://`.
    3. The package node installs it from that URL with `install-package`.

  Verified 2026-12-02: the deploy center took the 7.32.9 package off one
  board, and a second board installed it with `install-package` (`done 0`
  in 4.5 minutes, version `7.32.9-1`). Step 1 did not run on the
  board yet: its `agent22` was 7.32.9, so the package was made through the
  PTY.

  Since 7.34.18 step 3 needs no URL that the node can reach: the deploy
  center uploads the package into the store of the node with
  `upload-package`, through the control center, and the node installs it
  with `install-stored-package`. Not yet verified on a node.

The deploy tooling already lives in this tier: `sync_binaries`, `sync_configs`
and `set_start_priorities` (`yunetas.agent_tools.*`) drive a remote `wss://`
agent through `ycommand` with a single OAuth2 password-grant login, reusing the
JWT via `-j`. They were written for SSH-disabled nodes on purpose.

**Tier 2 — only through the agent's PTY** (`open-console` + `write-tty`, the
same channel the `gui_agent` Terminal workspace uses). Reachable under a seal,
but as free-form shell text: no schema, no authz granularity beyond the
`open-console` permission, nothing an operator can audit as a command. Anything
here is a candidate for promotion to Tier 1:

- Writing an **arbitrary file** to the node. There is `read-file` but **no
  `write-file`**. Only binaries and configs have structured write commands. So
  certs, `/etc/security/limits.d/*.conf`, `resolv.conf`, nginx vhosts, secret
  overlays all fall here. The nginx vhosts, the reload of nginx, the certificates of
  certbot and the bundles of the SPAs have their plan in §5.6.
- **Replacing a file a yuno seeds once** (2026-10-20). A yuno that copies a
  built-in file into `/yuneta/store/resources/` when it is missing, and never
  overwrites it after (the copy is the operator's from then on), only picks up
  a newer built-in if the old copy is moved aside before it restarts: an `mv`
  on the node, then the relay through the agent (Tier 1). Same gap as the
  missing `write-file`. A `move-file`, or a command of the yuno itself that
  re-seeds its copy, is the Tier-1 answer.
- **Taking away the schema file of a treedb that a yuno no longer opens**
  (2026-12-30). While the file is in the directory of the tranger, the gc of
  the attached files refuses (*"a treedb of this tranger with files is
  closed"*). No command removes it (`delete-treedb` of `C_TREEDB` does not
  touch the store), so it is an `rm` on the node. It is seen only where two
  treedbs share a tranger.
- **Publishing a SPA bundle** into a vhost (`rsync dist/ → /yuneta/gui/<fqdn>/`).
  Tier 1 since 7.34.48 (`upload-gui`, above), and `yunetas publish-gui`
  (CLI 1.7.4) sends a `dist/` that way. The SPA of the deploy center moved
  to it on 2026-12-21. What is left is to move the deploy scripts of the
  other SPAs from `rsync` to it. The history of the gap: same gap as above and today's most frequent one: every front-end release
  goes this way. It is also the one that bites first when a node is
  reimaged — on 2026-08-27 a reimaged node's SSH host key had changed and the
  deploy hung at the verification prompt, while
  every backend task of the same session (binaries, configs, snapshots, commands)
  went through the agent untouched. On 2026-09-13 it failed a second way: an
  Internet-wide password botnet (2,000-3,000 attempts per hour per node) filled
  sshd's `MaxStartups` slots, and sshd dropped the rsync deploys to two nodes
  at random, up to 1,464 drops per hour, while the agent's
  `wss://` channel was not affected. Relaxing `LoginGraceTime` and `MaxStartups`
  brought the drops to zero, but only the seal removes the exposure. On
  2026-11-30 it failed a third way: two test boards are on a private network
  in another city, so no SSH reaches them from the operator. Their agents
  connect out to the controlcenter, and the bundle went through the PTY of
  each agent. The console typed a script that downloaded the same files from
  the public vhost of another node, compared each file with its sha256, and
  then replaced the vhost. A
  `write-file`, or a vhost-aware command, can promote it to Tier 1.
- **Removing what a service leaves on a node after it moves to another
  node** (2026-11-22). The two controlcenters and a treedb SPA moved to
  another node. The old node kept its realm directories (logs), the SPA
  vhosts under `/yuneta/gui/`, and the certificates and keys of the
  controlcenter under `/yuneta/store/certs/`. `delete-realm` and
  `delete-yuno` remove the records of the agent, not these files. Since
  7.34.48 `delete-cert` removes a certificate of the store and
  `delete-webserver-conf` a vhost, and since 7.34.50 `delete-gui` removes a
  SPA with its previous versions. Since 7.42.4 `delete-realm` removes the
  directory of the realm, with the logs of its deleted yunos. What is left is
  the directory of a realm deleted before, by an older agent or with
  `record_only=1`: create the realm again and delete it. The stores of the
  yunos (`/yuneta/store`) have `delete-store`.
- **Moving the services that are not yunos to a new node** (2026-11-29).
  The company server moved to a new box with GitLab, Keycloak and postgres.
  GitLab moves with a backup: `gitlab-backup create` on the old node, then
  `gitlab-backup restore` on the new one, at the same GitLab version. The
  backup does not include `/etc/gitlab/gitlab-secrets.json`, so that file
  is copied too. Keycloak got `cache=local` in `keycloak.conf`, then
  `kc.sh build` and a restart of its unit. Each service has its own tool,
  runs as root and keeps its files outside `/yuneta`. The agent has no
  command for any of it, so it all went through SSH. The same move copied
  the saved SMTP credentials of the `emailsender` yuno (its
  persistent-attrs file). `read-file` reads that file on the old node. No
  agent command writes it on the new one, so it waits for the `write-file`
  of the first item of this tier.
- **Upgrading a service that is not a yuno** (2026-12-15). Keycloak of the
  company server went from 26.8.2 to 26.8.3, a release of security fixes. Its
  database was copied with `pg_dump`. The new release was downloaded and its
  checksum checked, then the new directory got the configuration and the
  systemd unit and was built (`kc.sh build`) beside the running one. The cut
  was a stop of the unit, a swap of the two directories and a start: 10
  seconds. The old directory stays for a way back. Each step runs as root or
  as the owner of the service, outside `/yuneta/store`, and the agent has no
  command for any of it, so it all went through SSH.
- **Moving the yunos of a node and their data to a new machine**
  (2026-12-13). Two nodes of an application moved from virtual machines to
  dedicated servers, and their DNS names moved with them. The agent built
  the realms, the binaries, the configurations and the yunos on the new
  node. The data had no agent command. The stores of the yunos under
  `/yuneta/store/` (7 GB, with a queue of 6.4 GB) and the `data/`
  directories of the yunos went from the old node to the new one with
  `rsync` over SSH. The `data/` directories hold the persistent attributes,
  with the SMTP and IdP credentials. `read-file-chunk` of `agent22` reads
  these files, but no agent command writes a file. `replicate-node` is not
  implemented in v7. A sealed node has no inbound SSH, so a copy of this
  size needs its own channel between the two agents. The preparation of the
  new node also went through SSH: the first Let's Encrypt certificates (the
  DNS plugin of certbot and the file of the DNS credentials), the start of
  `firewalld`, and the jails of `fail2ban`.
- OS administration: `systemctl`, `nftables`, `sysctl`, `tmpfiles.d`,
  `core_pattern`/apport, certbot renewals, nginx reload, the node's
  time zone (`timedatectl set-timezone`, and the restart of `rsyslog`/`crond`
  so they take it: all five nodes went from UTC to `Europe/Madrid` this way on
  2026-10-27).
- **Preparing a machine that keeps the copies of other nodes** (2026-12-26). `archive_keeper`
  itself goes through the agent: its binary, its realm and its configuration. Four steps
  before it do not. An `nftables` table opens its port only for the addresses of
  `allowed_nodes`, with a systemd unit that loads it at the start of the machine. A
  private certificate authority signs the certificate of the server and the one of each
  node that sends (`openssl`). The key of that authority must never leave the machine. The
  directory of the copies is made by hand too. A node that sends makes its own key and its
  request, and only the request and the signed certificate travel. `install-cert` is for
  the certificates of the web server, so it does not do this. A sealed node needs a command that
  makes the key and the request of a node, and one that signs it.
- **A daemon that kept the old time zone** (2026-12-03). After a change of
  the time zone, each daemon that writes the local time must restart, and
  not only `rsyslog` and `crond`. A daemon can keep the zone that it loaded
  when it started. On one node `fail2ban` did not restart on 2026-10-27, so
  its log stayed in UTC for five weeks while nginx wrote in `Europe/Madrid`.
  The daily `webstats` report then showed each ban one hour before the
  requests that caused it. The diagnosis took three reads over SSH:
    - The zone of the node (`/etc/localtime`).
    - The start time of each daemon (`ps -o lstart`).
    - The last lines of `/var/log/fail2ban.log`.

  Since 7.34.4 two of the three are Tier 1. `list-directory` of `/etc`
  gives the target of the link `/etc/localtime`, which names the zone, and
  `read-file-chunk` reads the log, where the user of the agents is in the
  group `adm` (it is on the staging node, checked on 2026-12-08). No agent command
  gives the start time of a daemon. The fix is a restart of `fail2ban`,
  which is `systemctl` (the item above).
- **Turning a node that builds from source into a package node**
  (2026-11-28). On a package node, `install-package` of `agent22` (7.31.27+)
  installs and upgrades the `.deb`/`.rpm` through the control center, so
  that is Tier 1. A node that builds from source refuses it (`agent22` looks
  at its disk). To turn it into a package node, an
  operator moves its source tree aside and installs the package, over SSH
  (installation guide, "Turn a source node into a package node"). On
  2026-11-28 the user decided that no agent command does it: two nodes need
  it, one time each, before they are sealed. A node sealed while it builds
  from source keeps a larger dependency: its runtime is built on the node
  (`build-package` of `agent22`), `upgrade-agent` restarts its main agent,
  and `restart-agent22` of the main agent (7.34.19) restarts `agent22`.
- **Changing the configuration of the agents themselves** (2026-11-28).
  `/yuneta/agent/yuneta_agent.json` and `yuneta_agent22.json` are files of
  the node: no command writes them, and an agent applies its
  `Authz.initial_load` only when it starts. The deploy script of the ops
  repos (`deploy_agent_configs.sh`) copies them with `scp` and restarts each
  agent with `sudo systemctl restart`, over SSH. On 2026-11-28 it was the
  only way to give the deploy account its two roles of `agent22` on agents
  before 7.32.5: those roles come with the agent that the account installs.
  A command that writes the json of the other agent and restarts it (one
  agent does it for the other) can promote it to Tier 1. Until then, a role
  that every node needs also goes in the `main.c` of the agent, so a package
  upgrade brings it.
- **Setting a user's password in the IdP** (2026-09-08). `C_IDP_KEYCLOAK` can
  create an account (`register-idp-user`) and mail it an invitation, but no
  agent or yuno command sets a password: a test identity with a KNOWN password
  (a read-only test user of an application) was created by
  running the Keycloak admin API **from the node**, with the provisioner
  secret the yuno keeps in its persistent attrs — the secret never left the
  box, but the operation was a shell on the node. Either an
  `set-idp-user-password` command joins `C_IDP_KEYCLOAK` (Tier 1) or this
  stays a break-glass operation.
- **Checking a store's schemas before an SDK upgrade** (2026-10-14):
  `tools/treedb/check_store_schemas.py` walks `/yuneta/store` and says, per
  persisted `*.treedb_schema.json` / `*.msg2db_schema.json`, what the new SDK
  will log when it opens it. It is a python3 script run ON the node (over ssh
  today, the PTY under a seal). The files themselves are reachable through
  Tier 1 (`dir-store`, `read-json`), but the check also asks whether each
  topic is on disk, so a `check-store-schemas` agent command is the Tier-1
  answer.
- **Searching every log of a node for one message** (2026-10-14): to decide
  whether any C client ever received an event for an unknown `dst_service`,
  the five nodes were asked for *"service NOT FOUND"* with a `grep` over
  `/yuneta/realms/*/*/logs/*` (the logcenter's collected `[1-7].log`
  included: one file per weekday, 40 MB each on a staging node). Tier 1 can read
  one file (`dir-logs`, `read-file`), but a search means carrying every log
  of the node over the channel to grep it elsewhere. A `search-logs` agent
  command (a pattern, an optional realm/yuno, a cap on the lines answered)
  is the Tier-1 answer.
- **Reading the log of a service that is not a yuno** (2026-11-23). The
  Keycloak admin API refused the token of a provisioner client, and Keycloak
  gave the reason only in its own log. An operator read two logs on the IdP
  node over ssh: the journal of the Keycloak unit, and the access log of the
  reverse proxy. `read-file` reads one text file, so it can read the access
  log, with two limits: the file must be under `/yuneta` (the logs of the
  nginx of the package are), and it must fit in one memory
  block of the agent (a log that logrotate rotates daily does). Since
  7.34.4 `read-file-chunk` of `agent22` reads the access log with neither
  limit, in chunks. The journal is a binary store that only `journalctl` reads. A
  `read-journal` agent command (a unit, a time window, a pattern, a cap on
  the lines answered) is the Tier-1 answer, next to `search-logs`.
- **Putting a yuno's `data/` (and its queues) in a tmpfs** (2026-10-25). The
  generator fleets of a load test (several `sim_load` yunos on one node)
  cannot run their queues on a node's
  HDDs (every save of their counters fsyncs), so the node got a tmpfs (`mount
  -t tmpfs ... /mnt/ramdisk`, with sudo) and each yuno's realm dir a `data ->
  /mnt/ramdisk/data/<name>` symlink made BEFORE its first run. The binary, the
  configs, the yunos and their run are Tier 1 (`install-binary`,
  `create-config`, `create-yuno`, `run-yuno`), but the mount and the symlink
  are a shell on the node -- and a reboot drops the mount, so it is done
  again. A per-yuno `data_path` the agent honours (or a `tmpfs` flag of the
  yuno record) is the Tier-1 answer.
- Upgrading **the binary of `yuneta_agent22` on a node that builds from
  source** left this tier in 7.34.19. The agent is a standalone daemon, not
  a managed yuno: `update-binary` does not reach it, and it is restarted
  with `systemctl restart` of its unit. The main agent left this tier in
  7.31.27 on both kinds of node (`agent22`'s `upgrade-agent` and
  `install-package`, Tier 1 above). On a package node the package brings
  `agent22` too. On a source node the build puts the new `agent22` on disk,
  and the main agent's `restart-agent22` restarts it (Tier 1 above).
  `yunetas restart-agents` (CLI 0.23.0) does the ordered restart (main,
  verify, then the spare), but it runs ON the node, so through a shell: it
  stays here, in Tier 2.

**Tier 2 is reachable — and it is root.** Resolved on a staging node 2026-07-22:

- [`c_pty.c`](../../../kernel/c/root-linux/src/c_pty.c) spawns the shell with
  `forkpty()` + `execv()` and **no `setuid`/`setgid`** — the PTY child inherits
  the agent's own uid.
- On that node both agents run as **`yuneta`**, and `yuneta` has
  `(ALL) NOPASSWD: ALL`.

So the PTY is a passwordless-root shell, and every OS-level item above really
is doable under a seal: a sealed node can be *maintained*, not merely observed.
The price is that **`open-console` is effectively root on the box** — under a
seal it is the only door, and that door is total. Two consequences:

- The `open-console` permission is the entire security boundary of a sealed
  node. It must never be granted as a convenience. Since 7.45.0 the role
  `agent-console` gives it alone, for the person who repairs the node: that
  person needs no `root` in the agent, and nobody has the role by default.
- Promoting Tier 2 items to Tier 1 is worth real effort — a structured
  `write-file`, a package-upgrade command — because each promotion is one
  fewer reason to hand out root.

Verified on one staging node only. Confirm it per node before you seal, especially the uid
the agent runs as (the local dev node, for one, runs the primary agent as the
developer's own user).

**The two authz paths are not the same, and the asymmetry is deliberate:**
`cmd_open_console` calls `gobj_user_has_authz(gobj, "open-console", …)`
**unconditionally** ([`c_agent.c`](src/c_agent.c)), so the console is gated by
the `Authz.initial_load` user list whatever else is configured. The generic
per-command gate is different: `SDF_AUTHZ_X` runs only when the yuno sets
`enable_command_authz` (see
[`command_parser.c`](../../../kernel/c/gobj-c/src/command_parser.c)), and that
attr is **absent on that node** — so the rest of the surface (`install-binary`,
`kill-yuno`, `read-file`, …) is **authenticated but not authorized**: any
principal holding a valid realm token can drive it. Before sealing, decide
whether that is acceptable, because the only remaining defense of a sealed node is
this gate. Tracked with the wider role-matrix work in
[`YUNO_AUTH.md`](YUNO_AUTH.md) §4.5.

**Tier 3 — genuinely SSH-only.** Nothing is known to be here yet, *because*
Tier 2 exists: the PTY is a shell, so a shell-shaped task is never impossible,
only unauditable. Treat this tier as the alarm — an entry here means the seal
cannot be applied to that node until it is resolved or accepted as a
console-only (break-glass) operation.

**Who reaches the node through the reverse channel:** the operator, not the
system user. The agent's own JWT identity (`yuneta_agent@…`) authenticates the
*link* into the controlcenter, but the operator's `__username__` is propagated
end to end and is what the node's `authz_checker` evaluates — so every
principal expected to run authz-gated commands on a sealed node must exist in
**that node's** authz list, not only in the controlcenter's. Full chain,
measurement method and the client-side trust asymmetry in
[`IPC.md`](IPC.md) §4.7.

**Resolved (2026-08-25): the CLI's node registry no longer assumes SSH.**
`~/.yuneta/nodes.json` now carries, per node, `url` (`wss://<host>:1993`),
`issuer`, `client_id`, `user_id` and the TLS pinning pair
(`ssl_trusted_certificate`, `ssl_server_name`). `ssh` is an optional fallback
used only by `--tunnel`, and `url` wins when both are present. A node can be
registered with a `url` and **no** `ssh` field at all, so a sealed node is
already registrable. Note the client_id is the **node's own**
(`node.example.com`), not the SPA's (`yunetacontrol`, auth-code-only
and therefore useless headless) — picking the wrong one is what makes a
headless login hang rather than refuse.

### 5.5 An internal yuno needs its own `C_AUTHZ`, or the seal locks it out

**Found 2026-08-25 on internal yunos of an application.** `authz_checker()`
([`c_authz.c`](../../../kernel/c/root-linux/src/c_authz.c)) opens with
`gobj_find_service_by_gclass(C_AUTHZ)` and, finding nothing, denies **everyone**
— fail-closed by design. Those yunos had no such service, and every
authz-guarded command answered `-403 No permission` to every principal,
`yuneta_admin@artgins.com` with the `root` role included. Not a permissions
problem: there was nobody to read the permissions. Their own logs said it
plainly — `{"function": "authz_checker", "msg": "No gclass authz found"}`.

None of them listens outside its node (loopback ports only), so **SSH
was the only way to touch them**. Before the fix, a seal left no way at
all. That was a Tier-3 entry created by omission rather than by a missing command, and
invisible until someone tried.

The fix is per-yuno configuration, not framework: declare the `authz` service
(`C_AUTHZ`, priority 0) and point it at the node's authzs store as a
**follower** (`Authz.master: false`, `Authz.authz_service: <store>`). The
store's master stays the yuno that carries `Authz.initial_load` (the node's
`db_history`). `master` governs who can WRITE
the authz store. It is not a privilege level, and a follower authorizes just
as well as a master.

**Sealing prerequisite.** Before sealing a node, check that every yuno with no
public listener has the service. `command-yuno id=<id>
service=__yuno__ command=services` names it. A yuno that answers `-403` to a
plain `list-keys` or `topics` is the symptom.

**Live confirmation of the identity propagation asserted above.** With
`C_AUTHZ` running, the yuno's own trace (`set-gclass-trace gclass=C_AUTHZ
level=messages`, driven over `wss://<node>:1993` with no SSH) reads:

```
user 'yuneta_admin@artgins.com', service: 'C_TRANGER^tranger_events',
authz 'list', allow -> YES
```

So the operator's identity does reach the *internal* yuno, not only the agent
— and it is super-user today because of what the store holds (`yuneta`,
`yuneta_admin@artgins.com` and a test operator all carry
`roles^root^users` = `realm_id:*, service:*, permission:*`), not because of the
architecture. A narrower role is possible without touching any code.

**PENDING — how an SPA user acts on an internal yuno.** Two doors exist today
and the choice is not yet made:

- **(a) A public service on the yuno.** An application gate (call it
  `gate_device` here, an example name) declares
  `public_services: ['__top_side__']` with a `service_descriptor`, so the SPA
  opens a session **straight to the yuno** and calls `set-output` — the agent is
  not in the path. It works, it is in production, and it is the one that gets
  reached for by default. It also un-seals that yuno quietly: the yuno stops
  being internal for that service, and `cmd_set_output` carries no
  `gobj_user_has_authz` guard, so the authenticated session **is** the
  permission.
- **(b) Through the agent (`command-yuno`), the yuno staying internal.**
  Reachable now that `C_AUTHZ` is in place, and the real user arrives, so
  per-user roles work. It only becomes a *boundary* once
  `enable_command_authz` is on AND roles narrower than `root` exist — both of
  which belong to the single final phase tracked in
  [`YUNO_AUTH.md`](YUNO_AUTH.md) §4.10.

Recorded here rather than only in that backlog because door (a) is a *sealing*
decision disguised as an application one: every service published that way is
one more inbound port the seal has to keep open.

---


### 5.6 The web server and the certificates of a sealed node (design of 2026-12-21)

A sealed node has no SSH, so the agent must manage its web server and its
certificates. The user chose this design on 2026-12-21. The commands are in
the main agent, in five phases. All five are in 7.34.48. A node moves to
nginx as `yuneta` when its vhosts read the store (phase B): wattyzer since
2026-12-21, the other nodes when the deploy center moves their vhosts. A
node that builds from source gets the programs of root of phases B and D
with `packages/install-yuneta-root-programs.sh` (7.34.52), because no package
of 7.34.48 or later brings them.
Their commands are in `yunos/yuneta_agent.md`.

| Phase | Commands of the agent, or change | Role of a leaf |
|---|---|---|
| A | `webserver-status`, `list-webserver-confs`. `info-certs` names `webserver` in `used_by`, and gives a `missing` row for a certificate that a configuration names and that is not on disk. | `agent-read` |
| B | The package runs nginx as `yuneta` when its configuration allows it (below). | none |
| C | `read-webserver-conf`, `write-webserver-conf`, `delete-webserver-conf`, `restore-webserver-conf`, `confirm-webserver-conf`, `list-webserver-backups`, `test-webserver`, `reload-webserver`. | `agent-deploy`, and `agent-operate` for the test and the reload |
| D | `install-cert`, `delete-cert`, `issue-cert`, `renew-certs`, `certs-job-status`, `list-certbot-certs`, `set-certbot-account`, `set-certbot-credentials`. | `agent-deploy`, and `agent-read` for the lists |
| E | `upload-gui`, `rollback-gui`, `list-guis`: the bundle of a SPA into `/yuneta/gui/<fqdn>/`, with no `rsync`. `delete-gui` (7.34.50). | `agent-deploy`, and `agent-read` for the list |

**Why the main agent and not agent22.** agent22 is the way into a node and
the way to fix the main agent. Neither agent goes through nginx, so nginx is
not part of that way. The main agent has the roles of a leaf, the cert-sync
and `info-certs`. agent22 keeps `read-file-chunk`, which already reads every
configuration and log of nginx.

**Why phase B comes before phase C.** Today the master process of nginx
runs as root, and its configuration is a file of `yuneta`. So whoever writes
the configuration is root: `load_module` loads a library into the master,
`error_log` makes root create a file at any path, and `nginx -t` prints a
line of a file of root in its error. A command that writes the
configuration gives root to every operator with that permission. With
the master as `yuneta` or `yuneta-web`, the configuration gives no more than
`yuneta` already has.

Phase B changes three things:

- The unit runs `/usr/libexec/yuneta/yuneta-webserver run`, a program of
  root in the package (not a file of `/yuneta`). On a node that builds from
  source, `packages/install-yuneta-root-programs.sh` installs it and adds a
  drop-in to the unit.
- That program tests the configuration as `yuneta-web`, a user that only the
  web server has (7.47.0), and then as `yuneta`. It starts nginx as the first
  user that passes, with only the capability `CAP_NET_BIND_SERVICE` for the
  ports 80 and 443. When both tests fail (a vhost reads a file of root, such
  as `/etc/letsencrypt/live/...`), it starts nginx as root, as before. The
  journal has the reason. `webserver-status` shows `runs_as`.
- A vhost reads its certificate from the store:
  `/yuneta/store/certs/<name>.crt` (the fullchain) and
  `/yuneta/store/certs/private/<name>.key`. `copy-certs.sh` keeps them
  current, and the sync reloads them.

So nginx of a node stops running as root when its last vhost reads the store,
at the next restart of the web server.

**Why `yuneta-web` and not `yuneta`.** nginx answers the Internet. `yuneta`
has `sudo` and owns the agents, the stores and the keys, so a process of
nginx that an attacker takes gets all of it. `yuneta-web` has no
`sudo`, and it reads only the keys that its vhosts name. The agent cannot
signal its master, so it reloads it with
`sudo -n /usr/libexec/yuneta/yuneta-webserver reload`, which opens the keys of
a new vhost first. The details are in
[The user of the web server](https://doc.yuneta.io/files-outside-yuneta#files-outside-yuneta-webserver-user).

**Rules of a write (phase C).**

1. The agent refuses a write while the master runs as root.
2. The agent copies the whole configuration directory, puts the new file in
   the copy, and runs `nginx -t` on the copy as the user of the web server. A
   failed test changes nothing, and the answer has the output of nginx.
3. The file has a name of `nginx.conf` or `conf.d/<name>.conf`. A link is
   refused.
4. The caller gives the `sha256` of the file that it read (empty for a new
   file). When the file changed since then, the write is refused.
5. The agent keeps the old file in `conf.backups/`, the last 10 of each
   file. Then it moves the new file into place and reloads the master
   (`SIGHUP`).
6. With `confirm_within=<seconds>`, the agent puts the old file back and
   reloads, unless `confirm-webserver-conf` comes in time. Use it when nginx
   is on the way to the operator: on the node of the identity provider,
   Keycloak is behind nginx. A bad reload there stops the login of both
   planes of the control center, and the operator has no way back but the
   console of the provider. Only one change waits for its confirmation at a
   time. A restart of the agent in that window forgets the change.

**The certificates (phase D).** certbot runs as root and writes
`/etc/letsencrypt`. The agent never runs certbot itself:

- A program of root in the package, `/usr/libexec/yuneta/node-certs`, does
  it, as `install-package` of agent22 does. The agent writes only the data
  of the request. The program checks every value again (names, domains, a
  challenge of a fixed list), and runs certbot in a transient unit.
  `certs-job-status` gives the result and the journal of the unit.
- After an `issue-cert`, the program runs `copy-certs.sh --wait`, so the
  store has the copy at once.
- `delete-cert` refuses a certificate that is in use, or whose users are not
  known (a file of nginx that is not read, a `node-certs` that fails), unless
  `force=1`. It deletes the lineage of certbot, the copies of the store,
  and the name in `certs.list`. A certificate that certbot does not have is
  deleted by the agent itself.
- `install-cert` puts a certificate of another CA in the store (a CA of
  the client, or a certificate that was bought), with no root. The agent
  checks that the key is the key of the certificate. A name that certbot
  also has is refused, because the next sync writes over it.
- The credentials of the DNS challenge move to root:
  `/etc/yuneta/certbot/<plugin>.ini`, mode 0600, written by
  `set-certbot-credentials`. Today they are in `/yuneta/store/certs/`
  (`ovh.artgins.ini` on the nodes of artgins), a file of `yuneta`. So
  `read-file` of the agent and `read-file-chunk` of agent22 read them, and
  with them the DNS of every domain of the account can change. A
  credentials path is never a parameter: root does not read a file that the
  operator chose.

**The bundle of a SPA (phase E).** The agent receives a `tar.gz` in parts,
checks its `sha256`, unpacks it next to the vhost, and exchanges the two
directories in one step (`renameat2(RENAME_EXCHANGE)`). The old one stays as
`/yuneta/gui/.<fqdn>.prev-<time>`, the last 3. `rollback-gui` exchanges back.

---

## 6. Break-glass: the provider console is the contract

Because recovery is out-of-band by choice, it must be a documented,
tooled procedure — not folklore:

- **`/yuneta/bin/yuneta-unseal-local`** — a standalone script an operator runs
  as root *from the provider console* (KVM / rescue / serial). It reverses the
  three seal steps **without needing the agent or the network**: re-enable
  sshd, drop the nftables block, restore `authorized_keys.sealed`, unlock the
  bootstrap user. It reads the same recorded step-list `seal-node` wrote.
- **Per-provider runbook** (OVH first): boot into rescue mode → mount the
  system disk → either run `yuneta-unseal-local` chrooted, or restore
  `authorized_keys.sealed` and `systemctl enable ssh` by hand.

There is **no** dead-man's-switch and **no** auto-unseal watchdog. A sustained
controlcenter outage does **not** reopen SSH. The box stays black, and the
console is the only fallback. (The alternative, an auto-unseal after N hours
offline, was considered and rejected for OVH nodes: it trades the brick risk
for a
recurring SSH-reopen security window, and the OVH console is trusted.)

---

## 7. Node state (phase 2)

Persist a node lifecycle state in the agent treedb so the controlcenter can
show a **fleet view** — which nodes are still SSH-open vs sealed:

```
bootstrapped  →  provisioned  →  verified  →  sealed
  (host SSH)      (project        (CC + PTY    (SSH closed,
                   config on        proven on    reverse PTY
                   both agents)     both)        only)
```

Record: `{ state, sealed_at, sealed_by, steps_applied, last_verify }`.
`seal-node` is the `verified → sealed` transition. The controlcenter must issue
it only after it saw independently that **both** agents are registered and that
a PTY round-trip succeeded. The human never decides "is it safe to close SSH" — the
controlcenter proves it, then seals.

---

## 8. End-to-end flow

```
1 bootstrap   install.sh over the hosting's SSH/user (cloud-init ideal)
              → agents run standalone (node_owner=none): black, no reverse channel
2 provision   push the project agent JSONs to agent AND agent22 → restart
              → both dial their controlcenter (.com:1988 / .ovh:1989)
3 verify      controlcenter sees BOTH registered + a PTY round-trip OK
4 seal        controlcenter issues seal-node → gate passes → OS seals → ACK
              → from here: reverse PTY only; recovery = OVH console
```

The bootstrap key is **ephemeral by construction**: it exists only to run
install + provision (ideally via cloud-init user-data, so no human SSHes in for
a normal node), and the `seal` step retires it. The forward door is temporary
by design, not by discipline.

---

## 9. Build order

0. **Keep the SSH-dependency ledger current** ([§5.4](#54-the-ssh-dependency-ledger)) — continuous, not a step: it is the readiness gate for every node. Work agent-first and record each new SSH-only need as it appears.
1. **Hardening #0** — done: agent22 goes on with an empty `node_owner` ([§5.1](#51-hardening-0-agent22-must-never-suicide)).
2. **agent22↔agent heartbeat** ([§5.2](#52-the-agent22agent-heartbeat)) — the gate's precondition #4.
3. **`seal-node` / `unseal-node` / `node-seal-status`** ([§3](#3-command-surface)) — the three OS-persistent steps + the gate ([§4](#4-the-seal-is-self-proving-and-self-validating)).
4. **`yuneta-unseal-local`** + the OVH break-glass runbook ([§6](#6-break-glass-the-provider-console-is-the-contract)).
5. **Node-state topic + fleet view** ([§7](#7-node-state-phase-2)) — phase 2.

---

## See also

- [`YUNO_AUTH.md`](YUNO_AUTH.md) — controlcenter JWT, `C_AUTHZ`, cert auto-sync (the credentials a sealed node lives or dies by).
- [`IPC.md`](IPC.md) — `C_IEVENT_CLI` outbound, the gate stack, how the reverse channel is built.
- [`../yuno_agent22/`](../yuno_agent22/) — the redundant escape-hatch agent.
- [`ENTRY_POINT.md`](ENTRY_POINT.md) — the `ydaemon.c` watcher (the autonomous-survival kernel the heartbeat and seal sit on top of).
