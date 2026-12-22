---
name: yuneta-deploy
description: "How to deploy or update yunos, configs and the agents on a Yuneta node: same-version hot-patch, version bump, promotion, rollback, batch configs, restart of the agents. Load it BEFORE any install-binary, update-binary, create-config, update-config, find-new-yunos, deactivate-snap, sync-binaries, sync-configs or agent upgrade, and before you change a command of the agents."
---

# Deploy an updated binary

Moved from the root `CLAUDE.md`, which keeps the prohibitions and *Fully Static
Binaries*. The guide by scenario is `docs/doc.yuneta.io/deploying-yunos.md`.

**Always go through the agent — never kill processes manually or overwrite a
running binary directly.**

#### Same-version hot-patch (debug rebuild, `APP_VERSION` unchanged)

```bash
# 1. Build
cd /yuneta/development/yunetas/yunos/c/<yuno>/build && make clean && make install

# 2. Kill the running yuno(s)
ycommand -c 'kill-yuno yuno_role=<role>'

# 3. Overwrite the same-version slot
ycommand -c 'update-binary id=<role> content64=$$(<role>)'

# 4. Verify size/date
ycommand -c 'list-binaries'

# 5. Start the yuno(s), then play them (two steps = one response each)
ycommand -c 'run-yuno play=0'
ycommand -c 'play-yuno'
```

`run-yuno play=0` launches the process(es) without the implicit auto-play, so
it returns a single aggregated response; `play-yuno` then starts the services
(also a single response). In a script this keeps each command in sync. Plain
`run-yuno` (auto-play) still works for interactive use but emits one extra
async answer per `must_play` yuno.

#### Version bump (`APP_VERSION` in `main.c` changed)

`kill-yuno` + `run-yuno` will re-launch the OLD release: the agent's
in-memory primary index for the `yunos` topic does not move when a
new `pkey2` row is appended. The canonical sequence is:

```bash
# 1. Build (APP_VERSION bumped in main.c)
cd /yuneta/development/yunetas/yunos/c/<yuno>/build && make clean && make install

# 2. Install into a NEW slot
ycommand -c 'install-binary id=<role> content64=$$(<role>)'

# 3. Register a yuno-instance row at the new role_version
ycommand -c 'find-new-yunos create=1'

# 4. Trigger restart_nodes() so the new pkey2 becomes primary
ycommand -c 'deactivate-snap'
```

`deactivate-snap` (no args, no active snap) is the supported way to
make the agent promote the highest `yuno_release` per id, reload the
treedb, and bring the yunos back on the new release. (The treedb primary
is the highest-**ROWID** record, not the highest version;
`restart_nodes()` re-appends the newest release first —
`promote_highest_release_yunos()` — so the reload promotes it reliably.)
Since 7.28.11 it restarts **only the yunos whose launch changed** (their
row, binary, configuration, realm or public services): the rest keep
running across the reload, and an INFO *"Node restart: only the yunos
whose launch changed"* lists kept / restarted / stopped. `all=1` restarts
every yuno, as it always did before. Use `shoot-snap name=<tag>` first if
you want a rollback point. Full
flow incl. rollback in
[`yunos/c/yuno_agent/YUNO_LIFECYCLE.md`](../../../yunos/c/yuno_agent/YUNO_LIFECYCLE.md)
§6.5 / §6.6.

**CLI shortcut.** Steps 3–4 (plus the optional rollback snapshot) are
bundled by `yunetas upgrade-yunos`: it previews `find-new-yunos` and stops if
there is nothing new, asks, THEN shoots the rollback snap (idempotent by name,
`--no-snap` to skip — never shot for nothing, since 0.19.2), then `create=1`
and `deactivate-snap`. Steps 1–2 (build + `install-binary`,
or a `yunetas sync-binaries` push) still come first. Use it after the new
binaries are installed; the raw `ycommand` sequence above is the manual
equivalent.

#### Deploy conventions

- **Describe steps by what the agent does**, with the command in parens:
  `kill-yuno` is an **orderly shutdown** (drain + deregister), not a SIGKILL —
  "build → orderly shutdown (kill-yuno) → upload binary (update-binary) →
  verify (list-binaries) → start (run-yuno)".
- **Never send a deploy step to `/dev/null`.** A step shows what it answers,
  and somebody reads it. A `db_history` hot-patch once looked done and was
  not: the shell's *command not found* went down the drain together with the
  output that would have shown it, and the yuno kept running the old binary
  while every line of the recipe had "succeeded".
- **Scope redeploys to actual consumers.** A change in a shared kernel lib
  does not mean bouncing every yuno that links it — identify which running
  yunos actually use the changed feature and propose that narrow set; a
  node-wide bounce of live services has real cost.
- **On a node that builds from source, the version that counts is the binary's,
  not the package's.** `dpkg -l` / `rpm -q` reporting an older release next to
  `<binary> --version` reporting the current one is the **correct** state
  there, not a pending upgrade — do not "align" it. The package ships whole
  trees built on the build machine (`/yuneta/bin/nginx`,
  `outputs/`, `outputs_ext/`, `tools/`), so installing it on such a node
  replaces a web server that runs with one built against another glibc, and
  replaces the node's own archives with foreign ones — the provenance trap
  under *Fully Static Binaries* above. What it delivers is a version string;
  what it costs is a full rebuild, external libraries FIRST. `preinst` / `%pre`
  refuse a source node for exactly this reason, and
  `/etc/yuneta/allow-package-over-source` lifts the refusal, never the damage.
- **Security defaults cut over hard fail-closed** — no warn-then-enforce or
  migration windows; outdated peers are allowed to break loudly. On a noisy
  deploy, **snap-rollback first** (`shoot-snap`/`activate-snap`), analyze
  offline, redeploy.
- **Binary and config deploys travel together:** run `sync-configs` right
  after `sync-binaries` — new runtime + stale config has caused a real
  incident.
- **Batch configs** (`yunos/batches/<host>/<yuno>.json`): every edit bumps
  `__version__` and rewrites `__description__` as **ONE short line saying what
  that version changes** — operators read it in `list-configs`, and a long one
  is read by nobody. No chained history of earlier versions, no rationale, no
  long rollback notes: those go in the commit and the CHANGELOG (an
  application's descriptions had grown past 7,000 characters that way). Rollback is
  config-row reassignment, not file reverts.
  ⚠️ **A bumped version does not reach the yuno on its own, and the reason is
  not the config's primary index — it is the YUNO's record.** `get_yuno_config()`
  in `c_agent.c` picks the config by `(id, name_version)`, where `name_version`
  is a field **of the yuno row**. So a new config row can exist, and
  `list-configs` can even show it as primary, while the yuno goes on
  materialising the old one — and what the yuno actually runs is the file the
  agent writes at launch, `bin/3-<role>^<name>.json`. **That file is the only
  authority; `list-configs` is not.**

  The order therefore matters and is not the obvious one:

  1. `create-config` (the version travels INSIDE the content, as `__version__`;
     the command takes only `id` and `content64` — there is no `version`
     parameter),
  2. **then** `find-new-yunos create=1` — this is what creates the yuno row
     carrying the new `name_version`,
  3. **then** `deactivate-snap` to promote it.

  Run `find-new-yunos` before `create-config` and nothing happens: the config
  sits in the store and the yuno keeps its old `name_version` for ever.

  For a single-yuno config fix, prefer **overwriting the row in use** with
  `update-config` — which matches by `(id, __version__)`, so the file must
  carry the version already installed — and restart just that yuno. Do not
  bounce a whole node to change one yuno's config.

  ⚠️ **Deleting a config row can leave the index inconsistent**, and then
  `update-config` answers *"Configuration not found"* for a version that
  `list-configs-instances` plainly shows: `list-configs` keeps naming the
  deleted version as primary. A `deactivate-snap` reloads the treedb and
  settles it. (`delete-config` refuses a version still in use unless
  `force=1`.)
- **The agent itself is a standalone daemon, not a managed yuno** —
  `kill-yuno` / `update-binary` / `run-yuno` do nothing to it. Since the
  native units (`yuneta_agent.service`, `yuneta_agent22.service`, after
  7.25.21) deploy it with the new binary moved into place and
  `sudo systemctl restart yuneta_agent` (or `yuneta_agent22`): a hand-run
  `--start` puts the agent OUTSIDE its unit, where systemd does not see it
  and the next boot does not start it. A node still on the SysV script (no
  `/usr/lib/systemd/system/yuneta_agent.service`) keeps
  `yuneta_agent --config-file=<its json> --stop` then `--start`. SIGTERM is
  ignored by design. Every node
  runs `yuneta_agent` + `yuneta_agent22` (minimal escape hatch) as deliberate
  redundancy — each can upgrade the other; **never stop or upgrade both at
  once**. `yunetas restart-agents` restarts both agents of the node it runs
  on, for any reason (a build replaced the binary, a changed json; CLI 1.6.0,
  before it only stale ones), in that order (main, check it answers, then
  agent22), starts an agent that does not run (a stopped spare FIRST), and
  keeps a replaced running binary first; `yunetas build` warns when they are
  stale. It runs as the agents' owner, never automatically.
- **The agents change by adding, not by changing** (rule of 2026-12-12). A
  change to `yuneta_agent` or `yuneta_agent22` adds a command, a parameter,
  an attribute or a field of an answer. What the existing ones do stays the
  same. A change of behavior is the exception, and a command, parameter or
  attribute that is removed or renamed is a change of behavior too. Such a
  change gets its own heading in its CHANGELOG section, `### Changed
  behavior of the agents`. Its release notes ask for staging (`wattyzer`)
  first, because the operator updates the nodes from the deploy center. A
  bug fix is not a change of behavior when the agent then does what its
  documentation says. **Why:** a node does not go back to an older package
  (no downgrade, decided 2026-12-12). `apt-get install -y` refuses it, and
  an `agent22` that works can also install a newer package with the fix. So
  the protection against a regression is an agent that keeps what worked.
