# TODO

Only **open** work lives here. Anything shipped is deleted from this file the
moment it ships — its record is [`CHANGELOG.md`](CHANGELOG.md) (release notes),
the docs (`yunos/c/yuno_agent/YUNO_AUTH.md`,
`docs/doc.yuneta.io/yunos/mqtt_broker.md`,
`docs/doc.yuneta.io/guide/guide_tls.md`) and git history.

Six sections, by what the next step is:

1. **[Defects to fix](#1-defects-to-fix)** — wrong behaviour, nothing left to
   decide.
2. **[Missing tests](#2-missing-tests)** — the code is fixed, the proof is
   not there.
3. **[Decisions pending](#3-decisions-pending)** — the work cannot start
   until a choice is made; several are live defects meanwhile.
4. **[Accepted limitations](#4-accepted-limitations)** — not work: they are in
   [`DECISIONS.md`](DECISIONS.md).
5. **[Future features and improvements](#5-future-features-and-improvements)**
6. **[Operations and deployment](#6-operations-and-deployment)** — per-node
   procedures, rollouts and recurring maintenance, not code.

Severity in parentheses where one was assigned.

---

## 1. Defects to fix

- **`keep_periods` counts the periods of the disk, and nobody says it when the configuration asks for others** (high: data
  loss, Yuneta Travel, V170.1, 2027-01-02). The `filename_mask` of a store is the one that it was made with
  (`keep_disk_fields()` and `json_object_update_existing()` in `tranger2_startup()`), and the retention uses it
  (`start_retention` in `c_tranger.c`). So `"filename_mask": "%Y", "keep_periods": {"x": 5}` in a store made with the default
  mask keeps five days, and deletes the rest one minute after the start. The docs have a CAUTION now. The fix: when
  `C_TRANGER` starts with `keep_periods`, and the configuration gives a `filename_mask` that is not the one of the disk, an ERROR
  says the two masks, and the files of those topics stay. No store of `C_AUTHZ` has the problem: its mask is always `%Y`.
- **A snap can hold a binary that its yuno does not run, and the way back leaves the yuno stopped** (medium, Yuneta
  Deploy, 2027-01-02, reproduced with an agent of 7.48.0). `treedb_shoot_snap()` marks the primary record of each topic. The
  primary of a binary is its newest version, not the one that each yuno uses. With two realms that share a role, the
  snap of the second realm holds the new binary. `activate-snap`, by hand or with `back_to`, then kills the yuno and
  `get_yuno_binary()` says *"primary binary not found"*. The same occurs when the agent restarts between the upload of
  a binary and the snap. The way out is in the docs: `delete-yuno` of the bad release, and `deactivate-snap`. Proposed fix: with a
  snap active, `get_yuno_binary()` looks for the version of the row in the instances too, as it does with no snap. Look
  first if the configurations have the same case. The proof: a test with the two orders.
- **`archive_sender` removes a directory that is not a batch** (medium: data loss with a wrong configuration, Yuneta Travel,
  V170.3, 2027-01-02). With `max_archive_bytes` over 0, `enforce_limit()` removes the oldest directory of four levels of
  `archive_directory`, and `add_pending()` does not look for its `manifest.json`. An `archive_directory` set by mistake to a
  store loses its keys. The send does ask for the manifest. The fix: with no `manifest.json` it is not a batch, and it is said
  one time.
- **Small defects that the reading of the docs found** (low, round 170, 2027-01-02). The docs say what the code does today.
    - A value that disables more than it says: `alert_not_connected` 0 also stops the alert of a launch that failed
      (`c_agent.c`), and `send_summary_disabled` also stops the email of low disk and memory (`c_logcenter.c`).
    - `keep_history_days` 0 of `C_TASK_MANAGER` deletes every task that ended. In the same class, 0 is "no limit" in other attributes.
    - `check-yunos` with a `realm_id` that does not exist answers `all_ok` true, with 0 yunos checked.
    - `delete-store-key force=1` does not look at `used_by`, and the yuno goes on writing with keys that are lost.
    - `archive_sender` makes its `archive_directory` when the disk is not mounted, with no log. `archive_keeper` refuses two
      directories that are the same one, and not one inside another.
    - `doccenter`: what a dead yuno left in the own `memory_path` of a source that was removed is not cleaned, and its
      documents stay in the store with no log.
    - `logcenter`: `log_level=AUDIT` and `MONITOR` of `search` and `tail` can match nothing (a monitor record goes to the file as
      DEBUG, `rotatory.c`). The attribute `subject` is not read. `write-attr` skips the minimums that the command asks for.
- **A websocket client drops the path of its url** (low, Yuneta Deploy, 2027-01-02). `ycommand -u wss://<host>/ws`
  sends `GET /`, so it does not reach a yuno that nginx serves under a path. `C_WEBSOCKET` asks for its attribute
  `resource`, whose default is `/`, and nobody writes the path of the url in it. No log says that the path was not used. The
  tool says *"Cannot connect"*, and the cause, *"NO 101 HTTP Response"*, is only in the log. A client that is in a
  configuration can write `resource` in the `kw` of its `C_WEBSOCKET`. The fix: with `resource` at its default, the client takes the path
  and the query of its url. Look first for clients whose url has a path that is ignored today. The browser client of gobj-js is
  not affected.

---

## 2. Missing tests

- **No test cuts the power.** What a power cut leaves is made by hand in the
  files (`tests/c/timeranger2`), and that a sync reaches the disk is taken
  from the kernel's word.
- **18 tests fail on an SDK built with mbedTLS alone** (whole suite of
  2026-12-23, 7.35.0 fails the same 18). They have three causes, and no node
  runs such an SDK:
    - `libjwt` loads no EC key with mbedTLS (*"MBedTLS does not yet implement
      EC JWK"*), so nothing verifies an `ES256` token. That is the signature of
      the operator assertions of the control center: `libjwt`, `c_ievent_cli`,
      `authz_login`, `c_controlcenter`.
    - mbedTLS does not take a name with an underscore as a DNS name when the
      certificate has a `subjectAltName`, and the certificate of the control
      center is of `yuneta_agent.yuneta.io`. The agent refuses it (*"The
      certificate Common Name (CN) does not match with the expected CN"*), and
      its link does not open: `c_agent22_*`, `c_agent_controlcenter_link`.
      The same certificate with no `subjectAltName` is accepted, and OpenSSL
      accepts the two.
    - `archive_shipping/test1` gets one WARNING that it does not expect: the
      mbedTLS server logs a client with no certificate (*"Certificate was
      missing"*), and the OpenSSL one does not.
- **Each test binary has a fixed port and a fixed directory under
  `~/tests_yuneta`**: two whole suites run at once on one machine collide
  (`ctest -j` within one run is safe since `scripts/check_test_ports.py`,
  `scripts/check_test_databases.py` and the `RESOURCE_LOCK`s of 7.26.1).
  Ports and dirs chosen at run time would end it.
- **`dba_postgres` does not link when `CONFIG_DBA_POSTGRES` is on** (it is
  off everywhere, so nothing builds it): the static `libpq.a` needs
  `libpgcommon` and `libpgport` too (`undefined reference to
  pg_strcasecmp`). Found 2026-10-05 while its `libyunetas-c_postgres.a`, a
  name no build makes, became `${MODULE_POSTGRES}`.
- **`c_gss_udp_s_self_stop` phase 11 does not prove its order** (nit): it
  relies on the subscription order for its restart to come before the start
  C_GSS_UDP_S would post. Looked at 2026-10-03: in that order the restart's
  `mt_stop` clears `start_when_stopped`, so the start is never even posted --
  the "stale start" is not observable from outside, and the guard
  `!gobj_is_running(udp_s)` of `ac_start_udp_server()` is reached only by a
  start that does not go through `mt_stop`, which no public call makes.
  What the phase proves is the outcome (the datagram after it is heard).
- **gobj-ui**: the save kw as it leaves `publish_treedb_write()`
  (`c_yui_treedb_topic_with_form.js`) is untested. Not reachable by vitest:
  the document double does not render Tabulator rows (`element.after`) nor
  `C_YUI_FORM`, and the form opens only from them (tried 2026-10-03). The way
  is a browser check on a deployed SPA (the QA drivers of gui_treedb /
  gui_agent), reading the frame the save sends.
- **No red test** for fixes made after 7.25.4: the entry point closing the log files after the leak report;
  the relink of a test after an installed archive changed; the test harness
  not counting *"io_uring_queue_init_params() pinned-memory pressure,
  retrying"* as an unexpected log (it needs the machine short of locked
  memory). In `c_agent.c`, which no ctest compiles, only the last step of
  `create-yuno`'s refusal stays untested: the -1 answer it builds when
  `build_yuno_release_name()` refuses (the refusal itself is pinned by
  `c_agent_find_new_yunos`). Not exercised live: a form Save through a real
  websocket drop.

### From the audit of 7.33.0 (2026-12)

- **Tests that still need a run where their defect lives.** Each one is
  green where it ran.
    - The refusal of `setrlimit()` with a hard limit above `fs.nr_open`
      (`c_yuno_open_files_limit`, `test_fd_cache_limit`,
      `test_rt_disk_emfile`, `test_fs_watcher_overflow`,
      `test_rt_disk_overflow`, `command_shutdown`): reproduced only from the
      console of the control center of the dev machine. Run the suite from
      there after any change to those tests.
    - The ceiling of descriptors of a follower of timeranger2 in two real
      yunos: it was measured with the library, master and follower in two
      processes of a bench. (`test_c_agent22_authz_replica` tests that a real
      replica follows its master.)
    - The release workflow with the hardening flags of `project.cmake`
      (Debian 13, Rocky 9), and the ssh tunnel of `yunetas` 1.1.2
      (`ssh -N -L 127.0.0.1:... -- <target>`) against a real OpenSSH.
- **The legitimate duplicate ack of a queue message** (a rowid the gate no
  longer holds, with its right time) is pinned by `test_tr_queue1` only:
  `test_c_qiogate_alert` cannot know the time of a message.

---

## 3. Decisions pending

- **`activate-snap` / `deactivate-snap`: reload in place** (level 2; level 1
  is done, 7.28.11: only the yunos whose launch changed are restarted,
  `restart_plan.c`). Not killing a changed yuno at all, where the change
  allows it (a config row that a gclass can take live), needs each gclass to
  re-read its part of the configuration: a new contract, to decide.

### From the audit of 7.33.0 (2026-12)

- **The executables are not `static-pie`**: their code is at a fixed address.
- **The release workflow does not check what it downloads against the pins**
  the ext-libs round now records (`COMMIT_<LIB>`, the hashed mbedtls lock
  files, `scripts/release_pins.sh`). Not touched in the audit, by decision.

---

## 4. Accepted limitations

They are in [`DECISIONS.md`](DECISIONS.md): what is known and stays as it is,
and what was studied and discarded, each one with its reason. Nobody has to
do them, so they are not here.

---

## 5. Future features and improvements

- **A reader of a peer's json that does not log an ERROR with a stack**
  (from V105). The typed readers of `kwid.c` (`kw_get_int()`,
  `kw_get_str()`, `kw_get_dict()`, ...) log an ERROR with a stack and a
  dump of the kw when a value has another type. On a json of a peer, that
  is the peer's fault, not ours: a WARNING without a stack, capped, is the
  rule for a peer's data. Today a yuno that reads a peer's json must check
  each value with `json_is_*()` first. Proposed: a flag of the readers for
  a peer's data.
- **`C_PROT_HTTP_CL` pairs each answer with its request.** Today nothing pairs
  them: a keep-alive connection answers in order, and `C_TASK` takes the first
  `EV_ON_MESSAGE` that comes. Two cases in 7.31.x broke that order (a
  discovery that timed out and left its request in flight, and a `1xx`), and
  both are fixed where they happened. Defense in depth: `C_PROT_HTTP_CL`
  publishes the ordinal of the request each answer belongs to, and `C_TASK`
  drops what is not its own. It changes the `C_TASK` contract for every user
  of `C_PROT_HTTP_CL` (`C_AUTH_BFF`, `c_task_authenticate`).
- **A port that is still closing at a restart is said with two WARNINGs** (Yuneta Deploy, 2027-01-01). When a yuno
  with a listener restarts, its first `bind()` can find the port of the old process: *"bind() FAILED"* and *"Address in use:
  listening again"*. One second later it listens. It was 3 of 6 restarts of `auth_bff` in one day, and nobody has to do
  anything. Proposed: an INFO at the first try, and the WARNING when the port is not free after some seconds.
- **Arm the payload timer only for an incomplete frame** in `C_WEBSOCKET` and `C_PROT_TCP4H`, as `C_PROT_MQTT2` does
  after 7.33.0. It can give the speed of the lazy unsubscribe of `C_TIMER` (`DECISIONS.md`) with no change of its lifecycle.
  Not studied.
- **`C_PROT_HTTP_SR` reads `cur_tx_queue` of the transport by name** at each request and
  answer, about 0.35 µs of a round trip. A way to read it with no walk over the attributes
  would recover part of the price of 7.30.0. In 7.40.0 `max_tx_bytes` and
  `tls_verified_name` come before it in the table of `C_TCP`, so each read walks two more.

### What the SDK does not give yet (proposals of 2026-12-25)

What is left of six proposals that the user approved. What changes the
behavior of today is off by default.

- **The live replica: what comes later** (`kernel/c/timeranger2/DESIGN-live-replica.md` §12). Programs in
  the machine of the replica that hear the new records. The daily copy made from the replica, so the data goes one
  time by the network. No comparison with the base after an orderly stop of the yuno. `replicate-node` and `upgrade-node` of
  the agent answer *"not implemented"*. There is one master. A store with several masters is not a
  target of Yuneta (`philosophy/typed_graph_model.md`).
- **The way back of a copy with no SSH, and the client certificates of the nodes.** A sealed node
  has no SSH, so today nobody can bring a copy to it. And somebody makes the certificate of each
  node by hand. `kernel/c/timeranger2/DESIGN-store-copy.md` §7.11 has the two.
- **A restart of `logcenter` keeps the counts of its day** (Yuneta Deploy, 2026-12-31). The counts live in memory. When a
  deploy restarts `logcenter`, `display-summary` begins from zero, and `previous=1` answers *"No previous summary"*. What
  the other yunos logged just before is still in the file of the day, but only a person who can read the logs sees it.
  Proposed: read the counts from that file at the start. Until then, deploy the realm of `logcenter` first in each node.
- **`restart-agent22` keeps a copy of the agent22 that runs** (seen in the deploy of 7.45.0, 2026-12-31). On a node that builds
  from source, `upgrade-agent` keeps the main agent that runs as `/yuneta/agent/backups/yuneta_agent`, and
  `yunetas restart-agents` keeps the two. `restart-agent22` of the main agent keeps nothing. The build replaced the file on
  disk before, so after the restart the old agent22 is nowhere on the node, and `backups/yuneta_agent22` is a much older one.
  The risk is small: the main agent runs, and the package of each release has its agent22. Proposed: the same copy as
  `upgrade-agent` makes, from `/proc/<MainPID>/exe` of the unit.

### timeranger2 and C_TRANGER

- **Encryption at rest: what is not done**
  (`kernel/c/timeranger2/DESIGN-encryption-at-rest.md`, the ends of §13 to
  §17). The store key sealed to a TPM. The old plain records of a
  timeranger2 store encrypted in place (`tr2migrate --key-file` does it from a
  timeranger v1). Write-only ingestion for a locked group (a
  wrapped data key beside each file). Groups in a topic of a treedb. The
  wrap of §15 on the mbedTLS backend (it needs ML-KEM). The treedb views of
  gobj-ui reading and writing an `e2e` column with the key of the user. The
  agent sending `reload-keys` to the yunos after a rotation (`encryption-status` says which ones need it, §17).
  All the keys of a node in one `export-held-key`, for a store with many groups. The answer of a holder of keys signed by it (§17:
  today the node believes its control center). `keys_file` in
  `mqtt_tui`, the last program with a store that takes no keys. The keys in locked pages: a machine with swap
  needs it encrypted (§14). Integrity against who can write the disk: the tag
  of a record covers its times and not its flags, a plain record can take the
  place of an encrypted one, and a row taken away is not seen (§13, §14). Public keys that
  prove whose they are: today a person compares a fingerprint, for the wrap
  of a node (§15) and for the share of an end user (§16). The pool of nonces
  of a group keyring, 1.5 KB of its 2.4 KB.
- **No gate uses the acknowledgement after the disk yet**
  (`EV_QUEUE_SYNCED` of `C_QIOGATE`, `ack_by_upper_level` of
  `C_PROT_MQTT2`). `dba_postgres` answers its queue when the database says
  that the row is in, and also when it says that it is not
  (`result_add_row()`, `result == 0 || 1`).
- **Acks of a queue in batches** (`kernel/c/timeranger2/DESIGN-deferred-writes.md`
  §9): each ack reads and writes its md2 row. A frame of acks (`__trq_acks__`)
  names rows that go one after the other, and one read and one write can clear
  them all. About 8 % of a message through a gate, only for a gate whose peer
  acks in batches.
- **Snaps of two treedbs on ONE tranger.** A row of `__snaps__` does not say which treedb it is of. So a snap is not activated while
  another treedb is open on the tranger, and a treedb that is closed is not seen
  ([One treedb for each tranger](https://doc.yuneta.io/yuno-treedb#one-treedb-for-each-tranger)). The solution is a column with the name of
  the treedb, and an open that looks only at its own rows. No yuno has that shape today.
- **`remove-snap` asks if the snap is active in this treedb's copy of `__snaps__`.**
  Two treedbs open on ONE tranger share the topic and not the copy: one can remove a
  snap the other activated. `C_TREEDB` makes a `C_TRANGER` per treedb, so no yuno has
  that shape today.
- **Bound the size of an archive batch at its cause**
  (`tranger2_archive_key_files()`). A first archive of a long history makes a
  batch of unbounded file count, and `archive_keeper` refuses anything above
  `max_files` (100000 since 7.29.2; it was 10000, which a first retention of
  about seven months on an hourly topic passed). Split one purge into several
  batches of at most N file ids, all made durable before the base, each with
  its manifest and ready mark, all removed if the base fails: the same cut
  still gives the same answer.
- **A batch whose purge did not happen should not stay visible.** A batch
  whose base was not written holds hard links to live files, so a late
  append, `tranger2_write_user_flag()` or `tranger2_delete_instance()`
  changes it after its `manifest.json` (documented in 7.29.2: a reader takes a
  file id from the batch with the latest `@<t>`). Keep the batch hidden
  (`.new-`) until after the base and settle leftovers at the next archive of
  the key (`upto` at or before the base: rename; after it: remove), the case
  of a purge that takes no files included.

- **A replica does not follow a snap, a schema or `delete-instance`.** It
  follows the rest, and says the snap with a WARNING. A replica that opens its
  treedb again by itself when the master activates a snap covers the first
  one.
- **A replica pays about 1 us per iterator open and per page for
  `check_purge_before_read()`** (since 7.27.5, `83a771089`; study of 7.27.5
  against 7.27.0). A page of 1 row: 5.25 -> 6.20 us (+18%); a filtered page
  +22%; an open +7%; a filtered open +9%. The cause: before each open and
  each page, the replica does a `stat()` of the first md2 file of the key, to
  notice a purge whose signal it did not hear. This is a correctness price,
  so keep the check. The candidates are cheaper ways to do it: one check per
  open and not per page, or skip it while nothing changed on the key. Each
  candidate needs a test that removes the signal, and an A/B on the read
  phase of `perf_timeranger2`.
- **A follower re-reads the first row of the md2 on every notification.**
  Profiled 2026-09-27 on an application's `db_history`: 10.9 % of its work was
  `load_cache_cell_from_disk()` → `load_first_and_last_record_md()`.
  `b2f972382` removed the per-append open/close in the common case (a
  kept-open md2 descriptor, `fstat` instead of `open`+`lseek`), but
  `update_new_records_from_disk()` still reloads a KNOWN cell: the first row
  and the last row on every append, plus a `file_exists()` for the
  `.unordered` marker. For a known cell the first row
  cannot change (md2 files are append-only, a torn tail is cut from the END):
  take the row count from the size, skip the first row, take the last row
  from what `publish_new_rt_disk_records()` reads anyway, keep `fr_t` /
  `fr_tm`. Keep the whole path for a new cell and for a marked file, and keep
  the torn-tail check. Needs a `test_rt_disk*` test and an A/B against the
  last tag; nobody has measured the descriptor path against the 10.9 % yet.
- **Share one rt_disk feed per topic across Live cards.** On a reader
  (`master:false`) C_TRANGER each `open-rt` opens a `tranger2_open_rt_disk`
  feed = one inotify instance, so N Live cards = N instances (a node sat at
  128/128 `max_user_instances` on 2026-07-12; the packages now raise it to
  4096 in `99-yuneta-core.conf`, `info-inotify` shows the usage — that only
  raises the ceiling). One refcounted feed per topic caps it at one instance
  per followed topic. It is a design change across C and the SPA, not a small
  one (read 2026-09-16): the `rt_id` a client gets back stops naming a feed
  and names a SUBSCRIPTION to a shared one, so `cmd_close_rt` and
  `reap_handles_of()` must decrement a refcount instead of closing;
  `publish_rt_callback()` stamps the shared feed's `rt_id` into every publish,
  so gui_treedb's `live_filter()` (`c_tranger_view.js`) must go back to
  filtering by key in the same change, or the cards go silent; and the master
  path (`rt_mem`) has no inotify, so decide whether the shared feed is
  unconditional (two publish contracts otherwise). Same release, coordinated
  deploy, plus a test that opens two cards on one topic and counts inotify
  instances.
- **A follower hears its OWN consumption: half its inotify queue is echo.**
  Each hard link the follower consumes is an `IN_DELETE` in a watched key
  directory, which it then ignores (*"it's me"*). Half of its queue under load
  is that echo, which is why a follower overflowed at ~3000 records/s and why
  one burst overflows it twice. An overflow no longer aborts (the feed is
  rescanned) but costs a rescan of every key. Watch the key directories
  without `IN_DELETE` (the root keeps it: the key-delete signal is a
  `.d<seq>.<key>` directory made and removed there); needs a per-level mask in `fs_watcher`, and `C_FS` still
  wants file deletes.

### Schema editing

- **Applying an edit restarts the whole yuno** (`kill-yuno` → `run-yuno
  play=0` → `play-yuno`), not just the treedb: its gate goes down and every
  client — the editor included — reconnects. Reopening only the treedb is not
  available to a third party and should not be (`close-treedb` destroys
  services whose handles the owner has cached). A true in-place reload lives
  in the owner, as a local method — "reload your schema" — using
  `tranger2_write_topic_cols()` (today only called by
  `tranger2_create_topic()`) plus `parse_schema_cols()` + `parse_hooks()` and
  a link reload when hooks or fkeys change.
- **Not every treedb is projected into `__system__`.** `C_AUTHZ` creates its
  `C_NODE` directly (`c_authz.c` ~557) instead of going through `C_TREEDB`'s
  `open-treedb`, so `treedb_authzs` never reaches `__system__` and cannot be
  edited; any other direct `C_NODE` consumer is in the same position.
- **The Schemas console's authz is the target yuno's, and nobody provisions
  it.** A console user needs `read` / `create` / `update` / `delete` of that
  `C_NODE` in **that yuno's** `C_AUTHZ`; an operator who can log into the
  control center still gets `-403` per topic on a yuno where they have no
  role. Part of the authz-roles work. Before diagnosing one: `descs` and
  `nodes` take DIFFERENT authz (`a_schemas` and `a_nodes` in `c_node.c`), so
  an identity with one and not the other loads the schema and is then refused
  per topic — which reads as a broken build and is a missing role.

### Inter-yuno subscriptions (decided 2026-09-25)

- **Measure what many subscriptions cost.** A client application raises
  `max_subscriptions` to 20000 per channel. Memory (a json per subscription
  per channel) and speed (`peer_has_subscription_room()` runs
  `gobj_find_subscribings()` on every `__subscribing__`: O(N²) at connect and
  reconnect; a publish walks the event's subscription list). Decide from the
  figures whether the default of 5000 stands and whether the count should be
  kept instead of searched.

### Auth

- **ROPC → device / client-credentials** — deferred until a non-Keycloak IdP
  is adopted. `c_task_authenticate`'s `action_get_token` uses
  `grant_type=password`, which works because every deployed IdP is Keycloak.
  All 6 callers (`ycli`, `ycommand`, `ystats`, `ytests`, `ybatch`,
  `mqtt_tui`) are headless CLI/server tools with no browser and no local
  listener, so PKCE does not fit. Interactive use → **Device Authorization
  Grant** (RFC 8628: print URL + user code, poll with
  `urn:ietf:params:oauth:grant-type:device_code`, handle
  `authorization_pending` / `slow_down`, discover
  `device_authorization_endpoint`). Headless CI (`ybatch`, `ytests`) →
  **Client Credentials** (a service-account client + secret). Scope:
  `c_task_authenticate` (new FSMs, discovery fields, config attrs) + the 6
  callers + tests + docs; keep ROPC as a Keycloak fallback. **Do not point any
  CLI at a ROPC-disabled IdP before this lands.**
- **`EVF_AUTHZ_INJECT` is declared but not enforced**: no gate exists for
  `gobj_send_event` (`gobj.h` ~333).

### The email account of many nodes (user, 2026-12-27)

Today a person gives each `emailsender` its account by hand, with
`set-email-user` in each node, and tests it with an email, for example the
`send-summary` of `logcenter`. With hundreds of nodes this is too much work.
And nobody keeps the password: `set-email-user` saves it in
the persistent attributes of the yuno, a file of its realm, with no encryption by default. The other way, the
configuration file of the yuno, leaves it with no encryption in the
configurations of the agent too. Two parts:

- **One order for many nodes.** From the deploy center: choose the nodes, give
  the account once, set it in each `emailsender`, send a test email from each
  one, and show which nodes delivered it. `check-yunos` already says the nodes
  that wait for their account (`account_not_complete`, 7.42.4). The SDK can
  give the test: a command of `emailsender` that sends one email and answers
  when the server takes it. `send-email` answers when it is queued.
- **The custody of the password.** One place keeps it, encrypted. It is never in a
  configuration, a log, a command line, an answer or an audit record. It
  can be changed in all the nodes at once, for example when the mail
  provider asks for a new one. A node can also have an account of
  its own, so that a stolen password is of one node only. In the node, it can be
  encrypted since 7.46.0 (`persistent_attrs_keys_file` of the yuno).

### The closed system of the deploy center (decision 41, user 2026-12-19)

The SDK side shipped in 7.34.39 and 7.34.40. What remains:

- The local user `yuneta` (a peer of `127.0.0.*`) keeps root. The seal of
  the node (`NODE_SEALING.md`) closes that door, not the gate. Until the
  seal, the gate stops the remote operators only.

### gui_treedb

- **Backend features with no UI** (the SPA uses 15 of ~45 C_NODE / C_TRANGER
  commands). Highest operator value, in order: **snapshots** (`snaps`,
  `snap-content`, `shoot-snap`, `activate-snap`, `deactivate-snap`, `remove-snap`: tag a
  version, browse it read-only, roll back); **backup / restore** (`export-db`
  / `import-db`, a base64 payload maps to a browser download / file input);
  and the relationship inspector (`parents` / `children` / `links`, plus
  `jtree`, whose ready-made tree with `__path__` is ignored in favour of a
  flat `nodes` list).

### Memory

- **Fewer allocations.** One round trip of `perf_ievent` makes some 326 of
  them, and one of `perf_mqtt` some 230. To make fewer helps the network and
  the treedb, with any allocator.
- **A larger cache of glibc**, for a node that only carries traffic. It needs
  no code: `GLIBC_TUNABLES=glibc.malloc.tcache_count=200` in the environment
  of the process. On a node (glibc 2.41, 8 rounds) `perf_ievent` gains 4% and
  `perf_mqtt` 3%, and the reads of a treedb go from -6% to +18%. A yuno must
  inherit it from the agent (`run_process2()` keeps the environment). That is
  read in the code, not tested.
- **The ESP32 copy of jansson is the upstream 2.14** with the lexer fix by
  hand (`kernel/c/root-esp32/components/esp_jansson`). To make it Yuneta's
  jansson: a build setting for the size of the dump buffer (on the stack, and
  the task of the yuno has 8 KB), a measure of the 64-bit words on its 32-bit
  cores, and a build and a run on a device.

### gobj-ui and gobj-js (found from two media-player apps, 2026-10-18)

Seen while reviewing two app SPAs; the apps were fixed on their side, the
kernel was not touched.

- **Tracing what is not a gobj.** Both apps grew the same `trace.js`: a
  module-level tracer bound to a gobj's user level, a `traced(store, name,
  fn)` wrapper for the functions an interface calls, a trace of each channel a
  store emits and of each browser callback it answers directly. A plain module
  close to the browser is a legitimate low-level layer; what makes it
  acceptable is that it is not a blind spot. A small gobj-js facility for it
  (named module, level, briefed arguments) would keep every app from copying
  it.

---

## 6. Operations and deployment

- **ncurses stays at 6.4** (checked before 7.33.0). The build takes it from the git
  mirror `github.com/mirror/ncurses`, whose last tag is 6.4. Upstream has 6.5
  and 6.6, as tarballs (ftp.gnu.org, invisible-island.net). The CVE of 6.4
  (CVE-2023-29491) needs a setuid program, and no Yuneta tool is one. Moving
  to 6.6 means a tarball with a pinned sha256 in `extrae.sh`, and a new
  `VERSION` of `configure-libs.sh`.
- **The cert-sync tick of the agent is synchronous.** `cert_sync_tick` runs
  `cert_sync_copy_cmd` with `run_process2_timeout()`, which waits, so the event
  loop of the agent stops for the whole run of `copy-certs.sh`: tens of ms per
  tick on ARM, more if `sudo` or the disk is slow, and `cert_sync_copy_timeout`
  (60 seconds) at most. Run the command
  asynchronously (a `C_TASK`, or a child-process gobj that sends
  `EV_STOPPED` with the exit code), take the snapshot after it ends, and keep
  the results `reloaded` / `no-change` / `copy-script-failed`. Capture its
  output and log it capped, as a fallback for a script without `logger`; the
  agent's WARNING can then point to `journalctl -t copy-certs`.
- **A package without sudo: root runs no file of `/yuneta`.** Today root runs
  nginx only when its configuration needs root, `/yuneta/store/certs/copy-certs.sh`
  (the hook, and the agent's `cert_sync_copy_cmd` with `sudo`), and
  `/yuneta/bin/yuneta-webserver type|quit|stop` (the SysV status and the
  install). `install.sh` runs two more after each
  install: `/yuneta/bin/install-certbot.sh` and
  `/yuneta/bin/install-yuneta-dev-deps.sh`. All of them are in the tree that
  `yuneta` owns, so removing `sudo` does not make `yuneta` a privilege
  boundary (said in `files-outside-yuneta.md`, "Files of /yuneta that root
  runs"). The designed fix (user, 2026-11-21: document and harden now, this
  later):
  1. `copy-certs` becomes a root-owned program of the package,
     `/usr/libexec/yuneta/copy-certs`, built like `install-package`. It reads
     `certs.list` as data, validates it, and writes as `yuneta`. The default
     of `cert_sync_copy_cmd` in `c_agent.c` becomes
     `/usr/bin/sudo -n /usr/libexec/yuneta/copy-certs`. Decide what happens to
     `/yuneta/store/certs/copy-certs.sh`: remove it, or keep a wrapper and say
     that a sudo grant on the wrapper is not safe.
  2. What is left of the user of the web server (`yuneta-web`, 7.47.0;
     files-outside-yuneta.md, "The user of the web server"):
     - one node still runs nginx as root, because its vhosts read
       `/etc/letsencrypt/live/`: move them to `/yuneta/store/certs/` in its
       own repository;
     - a board whose web server uses the key of the agent (a link in
       `private/`), or whose `/yuneta/store` is closed to the other users,
       stays with `yuneta`: it needs a certificate of its own;
     - what the other users can read in `/yuneta` and in `/home/yuneta`,
       because now it is what the web server can read: look at the modes of
       the configurations, the stores and the logs, and close what has no
       reason to be open.
  3. Root still runs or works in other places of `/yuneta`:
     `/etc/init.d/yuneta_agent status` runs `/yuneta/bin/yuneta-webserver
     type`; the `postinst` / `%post` runs `yuneta-webserver quit|stop`;
     logrotate rotates `/yuneta/bin/nginx/logs` as root with no `su`: one
     stanza serves the three users that the directory can have
     (`yuneta-web`, `yuneta`, root), and the `postrotate` signals the master.
     It can have a `su` when no node runs nginx as root.
  4. Then `files-outside-yuneta.md` can say that a no-sudo site is a
     privilege boundary, with the sudoers lines to grant.
  The test is `packages/tests/test-copy-certs.sh`, extended to the program and
  the unit.
- **Per-command authz gate — production enablement.** **FUTURE** (user,
  2026-10-03: not now; do not raise it as pending until asked). For the
  agent of a closed leaf of the deploy center it shipped in 7.34.40 (§5,
  *The closed system of the deploy center*). NOT by
  flipping the default: a yuno with no C_AUTHZ (gates, db_history,
  logcenter...) would refuse every external command, the agent's forwarded
  ones included (`authz_checker()` answers FALSE with no C_AUTHZ). Only in
  the five yunos that hold one, by config. `enable_command_authz`
  is default-off (YUNO_AUTH.md §4.5). Per node:
  - provision **every principal that sends commands TO each C_AUTHZ yuno**
    with `__execute_command__` / root — not only `yuneta` / admins but the
    **control center** user(s) that reach the agent's `:1993` port (the agent
    store has `yuneta` + `yuneta_admin@…` + `yunetas_admin@…`, NOT
    `yuneta_agent@…`);
  - confirm each of the 5 C_AUTHZ stores (agent, agent22 [shared],
    controlcenter, mqtt_broker, emailsender) holds the `root` / `yuneta`
    model at runtime (a store that missed `Authz.initial_load` re-seeds on its
    next master start, so this is a check, not a repair);
  - run a real **low-privilege deny test** on staging (needs a non-root
    external principal);
  - set `enable_command_authz: true` per yuno, the agent first, staging →
    production. (User management no longer waits for it: C_AUTHZ asks the
    permissions of `treedb_authzs` on its own since 7.25.22; the gate is still
    what guards every OTHER command, the agent's `install-binary` / `run-yuno`
    among them.)
- **Subscription gate.** `enable_subscription_authz` (YUNO_AUTH.md §4.6) is
  default-off too. Enabling it needs the same role model, and every user of a
  treedb GUI needs `read` on the C_NODE and C_TRANGER services it watches
  (`EV_TREEDB_NODE_*` and `EV_TRANGER_RECORD_ADDED` are
  `EVF_AUTHZ_SUBSCRIBE`); a refused GUI keeps its session and gets no live
  updates.
- **ytls TLS posture — per-gate rollout** (validate on staging). The support
  is in ytls and the IdP-client crypto blocks of the project batches are
  hardened (`ssl_use_system_ca` + `ssl_verify_mode=required`). Left: check
  that every client crypto block in the realm configs sets the CA (or the
  explicit `ssl_allow_insecure_client` opt-out for IoT gates); raise the
  server-side gates explicitly where wanted; set the IoT-compat profile
  (`ssl_min_version` + `ssl_ciphers "@SECLEVEL=0"`, OpenSSL backend) on legacy
  gates — no batch carries it yet.
- **Vendored libjwt: periodic re-vendor** from upstream (procedure in
  `kernel/c/libjwt/README.md`, § Re-vendor procedure). Vendored base
  `375e539`, analyzed up to upstream v3.8.0 (2026-11-21), plus local
  backports (NULL-safety 2026-09, key in error 7.31.4, token size limit,
  `alg:none` and EC key check after 7.31.28).
- **Memory-safety review not done yet**: `modules/postgres` (libpq wrapper;
  delegated to libpq, lower priority).
- **Set the limits that were delivered off** where they matter (the list in
  `DECISIONS.md`), at least on a broker open to clients:
  `max_queued_messages`, `max_retained_messages`,
  `max_qos0_unwritten_bytes` and `"tranger_queues.watch_rt_disks": false`.
