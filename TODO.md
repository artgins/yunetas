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
4. **[Accepted limitations](#4-accepted-limitations)** — known, documented or
   deliberate, kept as they are for now.
5. **[Future features and improvements](#5-future-features-and-improvements)**
6. **[Operations and deployment](#6-operations-and-deployment)** — per-node
   procedures, rollouts and recurring maintenance, not code.

Severity in parentheses where one was assigned.

---

## 1. Defects to fix

- **`webstats` counts a ban that fail2ban did not apply.** It reads the `Ban` lines of `fail2ban.log`, and fail2ban
  writes one also when the action fails: *"Failed to execute ban jail 'sshd' action 'nftables'"*, an ERROR of the same
  log, `accumulate_fail2ban_line()` drops it. On two nodes with no `nft` (2026-12-28), 964 of 964 bans of `sshd` failed, and the report said
  nothing of it: it warned only because the jail of the web was off. With that jail on, the report shows
  those clients as banned. Read those lines too, and say in "Needs attention" how many bans failed and in which jail.

- **A build from source leaves directories of `/yuneta` that the group cannot
  write.** The rule of `/yuneta` is `g+ws` in each directory that the group can
  enter, as the `postinst` of the `.deb` sets it. Nothing is writable by others.
  The effect: a second user of the group `yuneta` cannot build or install over
  the files of the first one. Seen 2026-12-24 on two nodes. There were two
  causes. 7.37.0 corrected the first one, the umask of the job of
  `build-package`. The fix of the second one is approved, and it waits for its
  moment:
    - **The installers of the libraries.** Some set the mode themselves, for
      example `install -m 755 -d` in the `Makefile` of liburing. With umask 0002,
      19 of the 45 directories of `outputs_ext` are still wrong, and 10 have a
      group that is not `yuneta`. `/yuneta/bin/nginx` and `/yuneta/bin/ncurses`
      have the same defect. Fix: at the end of
      `kernel/c/linux-ext-libs/configure-libs.sh`, set the group and apply the
      rule of the `postinst` to the three directories. Keep its exception:
      `/yuneta/bin/nginx/logs` stays closed to the group (`g-w`), because
      `logrotate` skips it if not. When: the next external library that goes up.
      A change of this script bumps its `VERSION`, and then every node that
      builds from source builds the libraries again.
- **A yuno that calls `system()` is deaf to its signals after 1408 calls.** `system()` blocks
  SIGCHLD, so each child that ends wakes up the io_uring read of the signalfd with nothing to
  read, and at the 128th the kernel ends that read with `EAGAIN` (measured 2026-12-26:
  `system()` number 128, never with 400 `posix_spawn()`). `read_signals_again()` (`c_yuno.c`) logs the
  ERROR *"the read of the signals ended while the yuno runs"*, reads again and counts a
  failure. The count goes back to 0 only when a signal comes, so the 11th one is the last. No yuno of
  the SDK calls `system()` (they use `run_process2()`), but an application can. Fix: an
  `EAGAIN` that did not come at once is no failure, it is read again with no log. Test: 1500
  `system("true")` and a SIGQUIT, in `tests/c/c_yuno_signal_read`.
- **`send-idp-user-actions` answers `kc_unavailable` when the email fails.**
  Keycloak answers 500 to `execute-actions-email` when its SMTP server
  refuses the message, and every 5xx maps to `kc_unavailable` ("Keycloak is
  not available"). The account and Keycloak are fine. `register-idp-user`
  already reports the same failure as the warning `email_send_failed`, so
  this command can answer the error code `email_send_failed`. Seen
  2026-11-23 with a test address in example.org.

- **A knocking node that comes back with another key: the control center
  keeps the first one** (`c_controlcenter.c`, seen 2026-11-14 at the node
  uuid change of 7.31.3). Done since: the agent logs the comment of a
  refused card (7.31.9), the WARNING *"A node knocking"* is repeated every
  `knocking_warning_period` (7.31.10), `list-nodes` gives the `key` presented
  and the mark `other_keys`, and `accept-node presented=<start>` refuses a
  uuid that knocked with two keys (7.31.13); `open-enrollment` refuses such a
  uuid, a full knocking table evicts it last (while those are half the table
  at most), and evicting one closes the enrollment and keeps it shut for an
  hour (7.31.15/7.31.16). Still open: the knocking record
  keeps the FIRST key (a later one only sets `other_keys`, `last_seen`
  stops), and no log line says that a second key came. Proposed: a WARNING
  once per new key (`node_id`, both keys), and decide whether the record
  should show the last key. Propose before touching (consolidated).

- **`test_c_fs` stalled once in a full `-j8` suite on a staging node** (7.27.7
  release suite, 2026-10-22; once already in the first 7.27.6 run, whose log
  was lost). Phase 0 passed; right after the test replaces the two inotify
  fds that have an io_uring read pending (`break_inotify_fds()`, a `dup2()`
  of a directory over them), NOTHING ran for 10 s -- not the 300 ms timer of
  phase 1, not the inotify completions -- until `set_auto_kill_time(10)`'s
  alarm woke the loop; the completions ("inotify read FAILED: the watcher is
  gone") were then processed during the shutdown. Not reproduced: 40 runs
  alone, 8 under `ctest -j8` of a subset, 20 while a full suite loaded the
  machine, and a second full suite: all green. Kernel 6.12 (Debian 13); never
  seen on the dev machine (7.0). The scenario is the test's own sabotage of an
  fd under a pending io_uring op, not a production path; next: arm the
  `liburing` trace from phase 1 on so a recurrence says which completion did
  not come. Log: `LastTest.<node>-7.27.7.log`, `test_c_fs` section, kept in
  the release notes of 7.27.7.

- **`test_fs_watcher_overflow` failed once under `ctest -j8`** (7.29.2 release
  suite, dev machine, 2026-10-29; passed alone and in a second full pass,
  348/348, and in the 25 runs before it). Case "renamed in overflow: the old
  path is forgotten": the paths were right (old forgotten, new indexed, one
  overflow), but the INFO *"watched tree rescanned after lost inotify
  events"* was never seen. The test runs the loop while `root_overflows == 0
  || fs_event->rescan_dirs`, up to 200000 turns, then 10 more: either the
  turns ran out under load before the pass ended, or the pass ended without
  its INFO. fs_watcher did not change in 7.29.2. Next: count the turns the
  loop took and print them on failure, so a recurrence says which.

- **`validate-locales` cannot see 180 keys of gui_agent and 79 of
  gui_treedb** (found 2026-10-29, in gui_agent 1.1.9). They reach `t()` as
  backend data (auth error codes), are asked for by gobj-ui at run time, go
  through unmarked helpers, or may be dead; a deleted one still builds. Each needs its
  own decision (mark it with `*_I18N_KEYS` + `/* i18n */`, `/* i18n: data */`,
  or remove it). They are frozen in `src/i18n_keys_seen.test.js` of each app:
  no other key of the locales can become unseen, and the list may only shrink.
  That test starts from the keys the locales HAVE, so a key handed to `t()`
  by a variable and in NO locale is not its case: since gui_agent 1.2.0
  `src/i18n_key_reads.test.js` freezes the reads whose value the reader cannot
  follow and nobody marked (73 in gui_agent, 21 in gui_treedb), so no new one
  can be added. Still invisible, and rendered as the raw key: a new VALUE
  reaching one of those reads, or a value at run time outside the list its
  marker names. Closing it means marking each listed read with its published
  list, or as data.

- **`delete-realm` that ends well leaves an ERROR in the log of the agent** (said by the deploy center with 7.42.0,
  2026-12-26, not reproduced here): `treedb_get_instance()`, *"Secondary key not found in topic"*, topic `realms`, with an
  empty `pkey2_name`. The topic has no secondary key, and somebody asks for it. The realm is deleted.
- **`delete-yuno` with an active snap leaves two ERRORs** (the same report): *"kw must be list or dict"* and *"node not
  found"*, for a yuno whose id is not in the snap. To see it: `shoot-snap`, `activate-snap`, `create-yuno` with a new id, and `delete-yuno
  id=<id> yuno_release=<release>`. The yuno is deleted.
- **A round of a live replica can have a file with a size that its disk cannot hold.** Its bytes are a hole, so the
  room of the disk is not a limit. On xfs the file can have 8 exabytes, and on ext4 16 terabytes. Then the check of
  that replica reads it for years, and the checks of the other replicas wait for it. No real store has such a file: only a node with a
  damaged disk, or a hostile one, says it. Proposed: the keeper refuses a file larger than its file system.

### Projects (code outside this repo)

Moved to the TODO of each project on 2026-10-02: `msg2db_id_incomplete()` in
the db_history alarms (four applications), and the url in the logs of an
application's gate (one application).

### From the audit of 7.33.0 (2026-12)

- **A master's own `rt_disk` feed was handed no record in a test.** While
  the descriptor ceiling was tested (`test_fd_cache_limit`, the phase of a
  master fed by disk), a master tranger with an in-process `rt_disk` feed
  was handed 0 records, before and after the change. The test checks only
  the `rd_fd_life` marks, and nobody looked at why. A master fed by disk is
  a test configuration (a yuno's master uses `rt_mem`): low priority.
- **`yev_events/test_yevent_sq_nomem` aborted once** inside a full run of the
  suite (`-j4`, a shared VM, 2026-12-05): `yev_loop_run` logged
  *"io_uring_wait_cqe() FAILED"*, err 53, in its phase 2. 43 of 43 alone.
  Neither the test nor `yev_loop.c` had changed. Next time, keep the run's
  `build/<date>.j<N>.txt`.
- **`test_c_agent_controlcenter_link` failed once at the end of a full run**
  on the dev machine (2026-12-05): the agent of the sandbox aborted at
  `yev_loop_create`, five *"io_uring_queue_init_params() pinned-memory
  pressure, retrying"* with errno 12 and `memlock` unlimited. It passed alone
  right after, and the other tests that start the same agent under the same
  `ulimit -v` passed in that run. Cause not found.
- **Sessions an older broker left connected at a crash are not repaired.**
  After 7.33.0 a CONNECT saves time 0 and a start closes every session read
  with time 0. A record written by a broker up to 7.33.0 for a session that
  was connected when it died carries the time of its previous close (or of
  its creation) and cannot be told from a closed one: its Session Expiry is
  counted from that stale time. An orderly upgrade leaves none.

---

## 2. Missing tests

- **Encryption at rest has no test of the whole path**: a browser that
  encrypts with `e2e.js`, a yuno, and the treedb that keeps the value. The
  two sides are tested apart, with the same values
  (`tests/c/tr_treedb_e2e`, `tests/e2e.test.js` of gobj-js). Nor a test of a
  replica yuno of an encrypted store on another node with keys brought by
  `export-store-key` / `import-store-key`.
- **`test_c_ycli_request_answers` failed once in some 30 runs of the suite**
  (2026-12-24, `yunetas test` with 8 jobs): *"the wait for the command 'help
  cmd=read-file' ended in time"*. That command got no answer in 10 seconds,
  and every other check passed. Another run, of 2026-12-22, passed but took the
  same 15 seconds more. Alone it passes. The cause is not known.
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
- **`test_c_node_link_events` fails now and then** — twice on 2026-09-15,
  both inside runs of several suites, never alone; not once in the 75 runs
  logged in `build/` from 2026-09-28 to 2026-10-20. Its message was not
  kept. On 2026-10-03 one test of a serial run of the 25
  c_node/tr_treedb/c_treedb tests failed and its log was overwritten by the
  rerun (three reruns green): it may have been this one. Next time it fails,
  its output is in the run's `build/<date>.j<N>.txt` (`yunetas test` runs
  ctest with `--output-on-failure` since CLI 0.21.2).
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
    - The mbedTLS backend: the SDK of the audit was built with OpenSSL only.
      `test_tls_payloads` (the two checks of the memory asked, the 200,000
      bytes in one call) and `c_tcps/test9` ran against mbedTLS in a build of
      the analyst's own, not in an SDK configured with
      `CONFIG_HAVE_MBEDTLS`. Nothing ran `C_TCP` with `rx_buffer_size` above
      32 KB over mbedTLS end to end.
    - `C_TCP` over TLS when a read does not start (`c_tcp_start_fails` is
      plain TCP).
    - More than 20 MQTT sessions with queues against the real
      `fs.inotify.max_user_instances`, and a real `tr2list --follow` of a
      store opened with `watch_rt_disks` false (said from reading: history,
      then nothing, no error).
    - The ceiling of descriptors of a follower of timeranger2 in two real
      yunos: it was measured with the library, master and follower in two
      processes of a bench. (`test_c_agent22_authz_replica` tests that a real
      replica follows its master.)
    - A process with more than 8 trangers opening files in turn (the room of
      the ceiling is kept in a table of 8).
    - `ycommand -c "*list-yunos realm_id=..." | jq` (the example of
      `REALMS.md`): read in the code, not run against an agent.
    - The release workflow with the hardening flags of `project.cmake`
      (Debian 13, Rocky 9), and the ssh tunnel of `yunetas` 1.1.2
      (`ssh -N -L 127.0.0.1:... -- <target>`) against a real OpenSSH.
- **11 tests of `tests/c/c_mqtt` exit 0 when the auto-kill ends them right
  after "Playing yuno":** acl, broker_answers, broker_no_db, broker_no_play,
  broker_treedb_src, client_queues, gate_flood, gate_reader, malformed,
  queued_in, test1 (a lower bound: others pass if ended after their expected
  logs). A run slower than its auto-kill passes with nothing checked. The
  eight tests that the audit added and `will_acl` say *"TEST: stopped before
  its end"* in their `mt_stop`, as `c_sub_acl` does. The fix for the rest is
  in the kernel: the alarm of `set_auto_kill_time()` ends the process with
  an error code.
- **No test forces the reaction of a master tranger to `EMFILE` any more.**
  `test_tr_msg2` expected its 100 *"TOO MANY OPEN FILES 2"*. With the
  ceiling of descriptors they never happen, and it expects no log. The
  reaction is still the backstop (another tranger of the process, a process
  with more than its share of descriptors).
- **`c_tcp/test10` failed once in 27 runs** with the `c_tcp.c` that reacts to
  a read that does not start, under the load of four other jobs. Its output
  was not kept, and 26 more runs (20 under load) passed, as 26 of the
  original. Not tied to the change, not ruled out.
- **`c_tcps/test9` has no `_mbedtls` twin** for a build with both backends
  (tests 6, 7, 10, 11 and 14 have one): there it runs on OpenSSL only.
- **`perf_mqtt_churn` has one client.** The growth with the sessions that
  stay in the broker, which the audit measured with a Python driver, has no
  permanent benchmark.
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

  Not a route: snap / flatpak (confinement forbids `/yuneta`, io_uring,
  spawning yunos, `/var/crash`). An OCI image as the build environment is the
  portable form of the matrix option. Not urgent while every node is ours.

- **The node uuid** (`yuneta-node-uuid`, after 7.29.1; since 7.31.3 a
  function of the machine: the chip, or the DMI uuid + the lowest on-board
  MAC). The cases left as they are:
    - a card added with a LOWER MAC than the on-board ones changes the uuid
      (warned): the uuid follows the hardware, and telling an on-board
      interface from an added one portably has no answer in `/sys`;
    - two VMs cloned with the same MAC AND the same DMI uuid share it: no
      identifier tells them apart;
    - the packages restart only the agents when the uuid changes: the yunos
      that run keep the old one until restarted (documented, not done);
    - containers that already hold a host-DMI uuid keep it (no uuid a node
      holds is ever changed), so sibling containers stay identical until
      `set` by hand. A container run with `--pid=host` is seen by its `/`:
      not PID 1's root, or, where that root cannot be looked at (a user
      namespace, no `CAP_SYS_PTRACE`, a security module, the runtime, no
      root), not PID 1's mount on `/` (device and root, from
      `/proc/1/mountinfo`, which anybody may read). Left: a
      `/proc/1/mountinfo` that cannot be read (hidepid hides `/proc/1` from
      a root without `CAP_SYS_PTRACE`) is taken for the system; so is a
      chroot whose `/` is a mount of PID 1's device and root
      (`mount --bind / X; chroot X`: the system's own files); and where PID
      1's root cannot be looked at a chroot is not told from a container
      (both store nothing at install; the markers name it).
      A chroot (`/` is not PID 1's root, or no `/proc`) is a container to
      the script, but an agent started in it by hand without `ensure` stores
      node_uuid()'s own random, which a board of that image with no hardware
      identifier keeps (the same as a container started otherwise);
    - two containers with the SAME hostname and the same `uuid.json` claim
      the same uuid: nothing inside a container tells a copy of it from the
      same container re-created over its kept store (an image committed
      from a container that has a uuid, run twice as `--hostname node-01`).
      Documented: delete `uuid.json` before a `docker commit`/`export`, or
      `set` one per copy;
    - a container with no hostname records `"hostname": ""`, and a copy of
      it that also has no hostname claims the same uuid (it warns: "give
      the container a hostname"); a copy with a hostname makes its own.
    - a random uuid that 7.29.2 stored while an image was built (no
      `hostname` recorded) is kept: containers of such an image keep sharing
      it until the image is rebuilt with a later release or `set` by hand.

- **A login to `C_AUTHZ` does not check `azp` or `aud`** (from V105). Any
  client of the realm gives a token that a yuno accepts: the token of
  another SPA of the same realm logs in to an agent or a control center.
  The Yuneta roles of the user still decide what the session can do. A BFF
  with `expose_access_token` gives the access token to the page: since
  2026-12-03 only the one of gui_treedb does, because that SPA forwards the
  token to each backend that it browses. To decide: a list of the clients
  (`azp`) that each yuno accepts, empty for any, as today.

### From the audit of 7.33.0 (2026-12)

- **`run-yuno` waits for the launcher of a yuno with no timeout.**
  `run_yuno()` (`c_agent.c`) calls `run_process2()`: `posix_spawn` and a
  `waitpid()` with no bound, inside the agent's loop. For a real yuno the
  launcher forks its watcher and exits in milliseconds. A binary that hangs
  before `yuneta_entry_point()` daemonizes, or a filesystem that hangs under
  its `work_dir`, stops the agent for as long (no control channel, no
  timers). Only a binary an administrator installed gets there
  (`--print-role` of an uploaded binary is bounded, `timeout_print_role`).
  Proposed: `run_process2_timeout()` beside `run_command_timeout()` (its own
  process group, a `WNOHANG` loop, `SIGKILL` of the group and an ERROR at the
  deadline) with an attribute `timeout_run_yuno`. To decide first: what the
  agent records for a launch killed at its deadline, since the watcher can
  have forked and called `setsid()` already, and the yuno then comes up. The
  same wait is in `exec_startup_command()` and in the cert-sync tick (the
  first entry of section 6). Needs a test with a slow launcher on a node.
- **A change of an MQTT ACL does not reach the subscriptions that are
  alive.** The read ACL is asked at SUBSCRIBE and when a saved session is
  restored, not at each delivery (the `// TODO acl` of `subs__send()`): a
  filter granted is covered by a pattern, so a peer gets no topic its ACL
  refuses, but a pattern an operator removes keeps delivering until the
  broker restarts or the session ends, and a re-SUBSCRIBE refused leaves
  the old subscription. A check at each delivery costs about 78,000
  instructions against 23,000 of the delivery itself. Proposed instead:
  check the subscriptions again when `clients` or `client_groups` change
  (the broker subscribes `EV_TREEDB_NODE_UPDATED`, and the link and unlink
  events are not in its FSM). UNSUBSCRIBE and CONNECT carry the same TODO.
- **Whether `watch_rt_disks` is off for the queues of `mqtt_broker` by
  default.** Decided 2026-12-05: opt-in. With it on (the default) a broker
  holds two inotify instances per session with queues, and about 2,000
  sessions spend `fs.inotify.max_user_instances` for every yuno of the
  node. The structural fix is one inotify instance per loop in `fs_watcher`
  (see *Share one rt_disk feed per topic* in section 5). It also takes the
  18 instances of the treedb topics of the broker.
- **The lazy unsubscribe of `C_TIMER`.** Declined 2026-12-05. A disarm
  stops the timer at once and withdraws its subscription to the yuno's tick
  at the next tick, and a re-arm before it reuses it: -11% instructions on
  `perf_ievent` on top of what is in. It changes what an operator sees (a
  disarmed timer in `__yuno__`'s subscriptions for a tick, one tick received
  while stopped). The other road, with no change of lifecycle: arm the
  payload timer only for an incomplete frame in `C_WEBSOCKET` and
  `C_PROT_TCP4H`, as `C_PROT_MQTT2` does after 7.33.0. Not studied.
- **Performance findings of the audit that are design decisions**, each
  studied and left as it is:
    - Queues of QoS 1/2 in memory for a connected clean session (a QoS 1
      delivery is about 40,000 instructions and 10 file system calls). It
      changes `tr2q_mqtt.c` and what a crash leaves on disk.
    - One `io_uring_submit()` per cycle instead of per SQE: the enters are
      halved (4 per round trip to 2) and `perf_yev_ping_pong` gains 6%, but
      a started event's buffer and fd become untouchable until its
      completion, and `test_yevent_traffic2` to `6` do what the present
      contract allows.
    - `treedb_callback()` of `C_NODE` builds a node view for every create,
      update and delete with no subscriber: 15% of an update. A clean skip
      needs an O(1) "has subscriptions" query in gobj-c, a new public
      function.
    - A free list of write events in `yev_loop` (-1.1% on `perf_c_tcp`): it
      turns a use after free into a read of a live struct that a sanitizer
      no longer sees.
    - `kw_decref()` looks up `"gbuffer"` in every kw: 2 to 3% of
      `perf_mqtt`, and no cheap idea for a kw that is not empty.
    - The default `timeout_backup` of the MQTT queues (1 s: 2,560
      instructions per client-second for a client with queues).
    - gobj-ui: lazy import of the routes' views (G6 404 kB, the json editor
      301 kB, xterm 88 kB of gzip in gui_agent's bundle) is the only way to
      cut what loads before the login. It needs an asynchronous registry of
      a route's gclasses. And a created, deleted or moved record still
      rebuilds the fold model of `C_G6_NODES_TREE` (4 ms each with 3,000
      records).
- **The mbedTLS backend still zeroes a gbuffer of `rx_buffer_size` per read
  delivered** (2,853 M of the 6,943 M instructions of `perf_c_tcps` with
  mbedTLS). Reading into a scratch, as OpenSSL does since 7.28.0, was
  declined then for mbedTLS.
- **The external libraries are built without the hardening flags** the SDK
  asks for after 7.33.0 (stack protector, `_FORTIFY_SOURCE`, relro, now),
  and so is nginx. No `static-pie`. A patch for
  `configure-libs.sh` exists and was not applied: it bumps the ext-libs
  `VERSION`, so every node that builds from source runs the round again.
- **The release workflow does not check what it downloads against the pins**
  the ext-libs round now records (`COMMIT_<LIB>`, the hashed mbedtls lock
  files, `scripts/release_pins.sh`). Not touched in the audit, by decision.
- **The `yunetas` CLI validates the target of its ssh tunnel and nothing
  else of that finding.** The rest of the patch (host key policy, the
  control socket) was left out, by decision.

---

## 4. Accepted limitations

### timeranger2 and treedb

- **A feed nobody reads any more is fed for ever.** The master feeds every
  directory of `<topic>/disks/` (a hard link per key and file), and nothing
  says whether a reader is still behind it: a reader closes its directory
  on an orderly stop, but one killed (SIGKILL, `deactivate-snap`) leaves it,
  and only its own next open takes it back. So the directory of a yuno that
  is deleted for good, or one of the form before the yuno was in the treedb
  list ids (up to 7.27.10), stays fed until it is removed by hand. No data
  is copied, but a purge cannot free the files linked there.

- **A t marker that cannot be written** (`<file>.unordered`, a late
  `__t__`) is retried only by the next append to the same FILE; a file
  never appended again keeps it missing (logged), and a reload reads that
  file's t range from its first and last rows. (`mark-tm-order`, which
  could write it again, went with the tm markers, 2026-10-03.)
- **A demoted master never takes its lock back** while the process lives; it
  needs a restart (documented).
- **In a partial topic, operations on other ids are allowed** (creates,
  updates, links); only the creates of the unloaded ids and the deletes of
  their possible parents are refused.
- **A multi-key (`rkey`) iterator** does not see keys created after it
  opened; the `key_deleted` mark reaches only the process that deleted the
  key. Single-node conveniences by design (philosophy.md, "the key").
- **`default: {}` placeholders are dropped by save + apply**
  (`prune_schema_node()`), so a `required` column whose literal really
  declared `'default': {}` loses it. The lesser of two evils, commented in
  `c_treedb.c`.
- **Apply is off on every in-tree yuno**: the agent, the control center and
  `C_AUTHZ` force `impose_c_schema`, so gui_agent's Apply cannot act on any of
  them until one stops forcing it.

### PostgreSQL

- **`C_POSTGRES` does not connect** (found 2026-10-14): the libpq socket
  polling (`PQconnectPoll` / `PQconsumeInput`, the only `EV_CONNECTED`) is
  commented out since the libuv -> yev_loop port, so it never reaches
  `ST_CONNECTED`. Restore it with a yev poll event on `PQsocket()` (restore,
  don't redesign). Its consumer `dba_postgres` is built by no configuration.
  **Left as it is, by decision (2026-10-15):** no project uses PostgreSQL;
  everything stores in timeranger2/treedb. Restore it when a use appears:
  `yev_create_poll_event()` on `PQsocket()` (no gclass uses that event in
  production yet), the old `on_poll_cb` logic (`PQconnectPoll` while
  connecting, `PQconsumeInput`/`PQflush` after), and the link of
  `dba_postgres` (section 2).

### Traces and secrets

- **The masking rule's limits** (C and JS alike). It over-masks ordinary trace
  text (`token=x is fine now` → `token=********`; a clause up to the next
  `word=` disappears; a secret's name and a `:` is read as a label, so `Wrong
  token: try again` → `Wrong token: ******** again`;
  `command_mask_secret_line()` hides its own ` <...>` marker after a secret),
  and under-masks across a newline (`password=a b\nuser=bob` shows `b`) and a
  later word containing `=` (`token=abc def==` shows `def==`, base64 padding).
  The price of passwords with blanks. A secret's name in the path before a
  query masks the query's values (`/static/token.png?v=2` -> `?v=********`,
  `?token&x=1` -> `x=********`): the word before the `=` is how 7.26.9 masked
  `/reset_password?k=hunter2`, so showing those values would show what 7.26.9
  hid.
- **The word after a bare `Bearer` that cannot be a credential is shown**, by
  decision, so that prose is not masked (`the bearer of this letter`): when it
  is not quoted, not after the scheme again, not under a secret's name and not
  at the end of a dump, and it is shorter than 8 characters, prose of 8 to 23
  (ASCII letters, each run lower case, upper case or capitalized, joined by
  `-`, `.` or `/`) or dots only. So a real token that short or of that shape,
  written bare in a text, shows (`sent Bearer abc123`); under
  `Authorization:` or a secret's name it is masked whole. The agent's audit
  record keeps its stricter reading (any word after `Bearer `). Rule and
  examples: `string_helper.md`; to undo it, `scheme_credential()` in C and its
  twin in gobj-js.
- **A name is judged by its last 128 bytes** (C, and gobj-js since 7.26.22;
  up to 7.26.21 gobj-js judged the last 128 UTF-16 units): a name over 128
  bytes whose secret part lies before them shows its value (`password_` +
  120×`é` + `_x=hunter2`). Its case is folded in ASCII, so a letter that is no
  ASCII makes no secret's name (`toKen` with the Kelvin sign `K`).
- **The name of a query string masks its value only up to a blank or one of
  `&;,"'<>`** (the run of name characters before the `=`): `?password=correct
  horse` shows `horse`, unless the whole word before the `=` is a secret's
  name.
- **A %-encoded URL or query is read decoded twice at most** (C and JS): a value encoded three times shows (`next=https%25253A%25252F%25252Fh%25253Fpassword%25253Dhunter2`), and a `%XX` of a byte over 0x7F stays encoded. Each decoding is one more pass of the rules; the bound keeps the masking linear. A json KEY is judged as written, never decoded: `{"t%6Fken": "x"}` as a dict shows `x` (no producer encodes a json key; as text, inline or in a dump, it is masked).
- **A URL password with an unencoded `/`, `?`, `#` or blank shows** (`https://u:a/b@h`, C and JS): the authority ends at the first of them, as RFC 3986 and a browser read it -- such a password is no userinfo.
- **A `#fragment` after a secret's value is masked with it** (C and JS, as in 7.26.9): the value runs to the end of the run of value bytes, and `#` is one of them, so `?token=abc#section` is `?token=********`.
- **A URL authority that reaches the end of the bytes judged is masked from its first `:` to that end** (C only: the window of `mask_secrets_inline_capped()` and the end of a dump, `mask_secrets_in_text()`; gobj-js masks the whole text and then cuts it, and has no dump), `@` or not: the userinfo ends at the LAST `@`, and the one that ends the password may lie past that end (a password written with a raw `@`, a user that is an email address). So a port there is masked (`connect ws://127.0.0.1:****`), and so is a host after a whole userinfo (`x https://u:*****************`). The colons of an IPv6 literal followed by a port are no password's (`see http://[::1]:****`) when one to five digits run from its `]:` to that end; anything else -- a literal cut before its `]`, a port with another byte, a `[` that is no IPv6 address (`[dead:beef]:`, `[a%x:pass]:`) -- is masked from its first `:`. The price: a userinfo shaped like a literal and a port whose `@` lies past the cut (`[ab::cd]:80…@h`, user `[ab`) shows `[ab::cd]:` when the cut lands inside those digits -- at the end of a dump, or in a capped line after a value masked short (caps 77-78 of `password=`+300 bytes+` url=https://[ab::cd]:80`+300 `z`+`@h/p`) --, and a literal followed by a byte that ends no authority (`[::1]:8080}x`) is masked from its first `:` whole while a cut inside its port keeps it (1 text of 100 000 stretched ones). A literal and its port take 118 bytes at most as written (a zone is 64 bytes at most), fewer than the 256 judged past a cap, so in a capped line a userinfo shaped like a literal never does it alone; %-encoded it takes three times its bytes per decoding (up to 354 once, over 1000 twice), so in the decoded view of a capped line a literal is granted at the cut only when its `[` is written raw and its bytes as written, from that `[` to the cut, are 118 at most. The two ways left are the end of a dump and a value masked short. In a capped line this reaches the bytes shown only when the authority runs from inside the cap to 256 bytes past it. A decoded `&` ends no authority. Ending it at an `@` already seen would show the password in the cases above (the capped tests of `test_secret_attrs`).
- **A json KEY is judged as a name, never as a value**: a key that is itself a
  credential (a dict keyed by tokens, `{"eyJ...": 1}`) is shown as it is
  (`json_mask_secrets()`, C and JS).
- **Secrets a trace cannot tell**: a credential in RECEIVED bytes that has no
  shape the masking knows (an HTTP credential header, a `name=value` or a
  `name: value` with a secret's name, a JWT or a JWE, the word after `Bearer`
  or `Basic` that can be a credential); the rest of a credential cut between
  two reads (the masking of received bytes is per buffer: a JWT or the word
  after a scheme that reaches the END of a buffer is masked whatever its
  shape (and a URL authority, from its first `:`), but what the next read
  brings is not); and a parameter of a command
  for a REMOTE service whose name is not a secret's name (no command table at
  hand says it is `SDF_SECRET`); a credential under a name that is no
  secret's, of a protocol the SDK does not speak: OAuth's `code=` (single use,
  minutes of life; `code` names status, error and country codes everywhere),
  `X-Amz-Signature=` and Azure's `sig=` (`signature` names webstats' attack
  signatures, `sig` a JWKS key use); a `user:password@host` with no `://`
  before it (a DSN, an scp target); a token written as the user of a URL
  (`https://TOKEN@host`).
- **The agent's audit file writes a positional secret of a command sent straight to a
  service of the agent** (`ycommand -S authz -c 'set-user-pwd username=bob <password>'`,
  no `command-yuno` around it): the record is built before the parser runs, and the
  audit callback gets no command table to say which word is a secret. A nested command
  line (`command-yuno` / `command-agent`) has every word with no key written `<...>`;
  doing the same for every command would hide every positional value of the audit, and
  passing the table would change the callback. Left so, by decision.
- **The free keys of a `SDF_WILD_CMD` command, and a secret given without its key in the
  command line it carries, are shown in the traces** (`commands`, `ev_kw`, and
  `command_mask_secret_line()`): `command-yuno id=x aHVudGVyMg==` shows the word, and
  `command-yuno id=x service=authz command='set-user-pwd username=bob <password>'` shows the
  password -- a value with a `=` in a wildcard command is a command line going on, masked by
  names only (`append_masked_parameters()`), and no table here says which of its words is a
  secret. The traces are optional, armed by an operator; the agent's audit file writes
  every word with no key of such a nested line as `<...>`. Left so, by decision.

### Resolver

- **`getaddrinfo()` runs synchronously inside the loop** (`yev_loop.c`:
  connect, source bind, listen). Every gobj, timer and completion of the
  process stops while it resolves. 7.8.2 cached the answers (one lookup per
  host per TTL) and made the cost visible (*"getaddrinfo() BLOCKED the event
  loop"*). A resolution that cannot block would be an async step in the FSM.
  Not urgent while nodes have a working `resolv.conf`.

### Auth

- **OIDC discovery requires `end_session_endpoint`.** `save_oidc_discovery`
  (`c_auth_bff.c`) and `c_task_authenticate` stop when it is absent. Auth0
  does not publish it (proprietary `/v2/logout`) and some Cognito setups omit
  it, so discovery fails there; the workaround is to set explicit
  `token_endpoint` + `end_session_endpoint`, which skips discovery. Kept as
  is; Authentik and Keycloak publish it. (Not live-tested beyond Keycloak: no
  tenants.)

### emailsender

- **A 4xx at MAIL FROM ("451 rate exceeded") costs a retry**, so a rate limit
  dead-letters the head in ~30 s, and the next ones while it lasts. By design.

### Queues

- **A queue link delivers at least once**: when an ack is lost the sender
  resends and the receiver stores the message twice (2026-09-28, `tr2check` on
  a stress store of 36.3 M records: 6.1 M duplicates, same key, `seq` and
  `tm`, stored 3.5 min apart). Repeats are filtered ABOVE the queue, by each
  application, where the data is stored. `C_QIOGATE` carries raw data and
  cannot discriminate by a payload field (a fleet of GPS units may all send
  with the same `id`); if it ever filters anything, it is by **metadata**
  (`__tm__`), never by data. (A filter by key and payload field was written
  and reverted, `02bf70ea5` / `cac246730`.) The application work is in
  the TODO of the application.

### Events

- **A published kw's gbuffer is shared by every subscriber, read cursor
  included** (the design, unchanged): every action the kw passes through sees
  and can process it; one that consumes moves the cursor for the next, one
  that only looks does not. Written in `GOBJ.md` §8.13. C_IOGATE's "send to
  all" copies per channel because each channel's transport consumes.

### From the audit of 7.33.0 (2026-12)

- **Limits delivered off: each hole stays open until a deployment sets the
  attribute.** Decided limit by limit during the audit: a new limit that
  changes what a deployment does ships with its default as before.
    - `C_PROT_MQTT2` / `mqtt_broker`: `max_queued_messages` and
      `max_queued_bytes` (the QoS 1/2 queue of a session),
      `max_retained_messages` and `max_retained_payload`,
      `max_qos0_unwritten_bytes` (QoS 0 to a subscriber that does not read).
    - `C_TCP`: `max_tx_bytes` (what is held to be sent to one connection: a
      retained burst or a fan-out of a broker, and every other protocol).
    - `C_TRANGER`: `max_command_records`, `max_owner_handles`,
      `watch_rt_disks` (false for a master nobody follows from outside: the
      queues of a broker).
    - `C_IEVENT_CLI`: `refuse_server_requests`.
    - `C_AUTHZ`: `deny_wins`. `C_YUNO`: `enable_stats_authz`.
    - `C_AUTH_BFF`: `max_login_failures`, `idp_forward_client_address`.
    - emailsender: `attachments_dir`, `auth_requires_tls`.
    - logcenter: `max_summary_keys`.
- **The findings of the audit in `kernel/c/root-esp32` are not addressed**
  (six, out of scope by decision, and the report is kept outside this
  repository). Some files there are links to sources of `root-linux` and
  `gobj-c` and got those fixes. Nothing of the port was built or run.
- **The ceiling of descriptors of a tranger is per tranger**, half of the
  soft limit of open files each: a yuno with several (treedb, msg2db,
  queues) can hold that much in each, and the reaction to `EMFILE` is the
  backstop. Between two counts a tranger can hold an eighth more. A follower
  keeps, with no ceiling, three descriptors for each key written while a
  feed of the key is open, one more for each other feed, two for each new
  file of the key: they are the watch and the identity of the key's life.
- **`C_AUTHZ` refuses more than 2,000,000 rounds of PBKDF2**, where the
  count is set and where it is used: a credential stored with more no longer
  logs in until its password is set again.
- **logcenter's file is 0660.** An account outside group `yuneta` that read
  it (a log shipper) is added to the group, or the yuno gets
  `"global": {"Logcenter.rpermission": 436}`.
- **`search` of logcenter has no default `maxcount`.** A search that every
  record answers still parses the whole file inside the loop that receives
  the node's logs. A selective one costs a sixth of what it did.
- **`C_GSS_UDP_S` makes a zeroed buffer of 4 KB per frame** (about 4,800 of
  the 10,700 instructions left of a datagram).
- **The failure answers of logcenter's older commands** (*"What text?"*,
  *"What enable?..."*) do not start with the yuno identity. The new ones do.

---

## 5. Future features and improvements

- **A peer can make the browser log "Event NOT DEFINED in state"** (from V108).
  `C_IEVENT_CLI` (gobj-js, and the C transport the same way) publishes a peer's
  event with an EMPTY `dst_service` to its subscribers, and the transport has
  `gcflag_no_check_output_events`. So a node that names any public event of any
  gclass makes a subscriber that does not declare it log the ERROR, once per
  frame. Nothing breaks, but it is a peer's bytes as an ERROR. Proposed: the
  transport publishes only the events that it declares as its own output, and
  drops the others with a WARNING per window.
- **A reader of a peer's json that does not log an ERROR with a stack**
  (from V105). The typed readers of `kwid.c` (`kw_get_int()`,
  `kw_get_str()`, `kw_get_dict()`, ...) log an ERROR with a stack and a
  dump of the kw when a value has another type. On a json of a peer, that
  is the peer's fault, not ours: a WARNING without a stack, capped, is the
  rule for a peer's data. Today a yuno that reads a peer's json must check
  each value with `json_is_*()` first. Proposed: a flag of the readers for
  a peer's data.
- **`ycommand` takes a secret only on its command line.** A command that
  sets a secret (`set-kc-config kc_admin_client_secret=`, `set-user` of a
  client link, `set-email-user`) puts it in the argv of `ycommand` for the
  time of one call. Every account of the node can read it in `/proc` when
  `/proc` has no `hidepid`. The `^^(file)` substitution is no way round,
  because it sends the file in base64 and these commands want the secret
  as it is. Proposed: `ycommand -c -` reads the command from stdin, or a
  `^^raw(file)` substitution sends the content of the file as it is. Found
  2026-11-23 by a security review of the provisioner script of an
  application.
- **`C_PROT_HTTP_CL` pairs each answer with its request.** Today nothing pairs
  them: a keep-alive connection answers in order, and `C_TASK` takes the first
  `EV_ON_MESSAGE` that comes. Two cases in 7.31.x broke that order (a
  discovery that timed out and left its request in flight, and a `1xx`), and
  both are fixed where they happened. Defense in depth: `C_PROT_HTTP_CL`
  publishes the ordinal of the request each answer belongs to, and `C_TASK`
  drops what is not its own. It changes the `C_TASK` contract for every user
  of `C_PROT_HTTP_CL` (`C_AUTH_BFF`, `c_task_authenticate`).
- **`mqtt_broker` sets no `max_packet_size`, and the `0` of `C_PROT_MQTT2` is no limit:**
  a client with a session makes the broker hold a packet of up to 256 MB per connection
  before `message_size_limit` is checked. Same family as the bytes held to be sent
  (`max_tx_bytes` of `C_TCP`), and the case needs an authenticated client. A bound in the
  broker's input config fixes it. Not done, by decision.
- **`C_PROT_HTTP_SR` reads `cur_tx_queue` of the transport by name** at each request and
  answer, about 0.35 µs of a round trip. A way to read it with no walk over the attributes
  would recover part of the price of 7.30.0. In 7.40.0 `max_tx_bytes` and
  `tls_verified_name` come before it in the table of `C_TCP`, so each read walks two more.

### What the SDK does not give yet (proposals of 2026-12-25)

The user asked what is missing after 7.37.1. The sessions Yuneta Dev and Yuneta
Deploy answered with these six proposals, in the order to do them. The user
approved the work on the same day, for the points on which the two sessions
agree. What changes the behavior of today is off by default. Each entry goes
out of this file with the release that has it.

- **The longest turn of the loop, with its gclass.** Measured on 2026-12-25, and
  not done because of its price: the clock in each turn costs from 1 to 1.6% of
  the raw loop (`perf_yev_ping_pong`). `loop_longest_delay_ms` of `C_YUNO` says
  how late a tick came, and it has no price.
- **`gobj_find_gobj()` does not find the yuno by its full name.** It answers
  NULL for `C_YUNO^<name>`, because `gobj_search_path()` returns a child or
  nothing. It finds the yuno only as `__yuno__`. To decide: return the gobj when
  the path is its own.
- **An alert for a yuno that never connects.** `list-alerts` of the agent
  (7.38.0) says a yuno that ended. It does not say one that the agent launched
  and that crashes before it connects, for example after a boot. `check-yunos`
  says it, with `not running`. The agent has the time of each launch
  (`launching_yunos`). It needs a time longer than the load of a large store,
  or a slow start sends two emails.
- **The alerts of a node with no `emailsender`** (Yuneta Deploy, 2026-12-25). With
  `alert_to` set, its agent logs an ERROR and nobody gets the email. The agent
  passes its alerts to its control center, and the agent of the node of the control
  center sends them. The control center has the road already: it says `node_lost`
  with `EV_YUNO_ALERT`. The two sessions agree on this contract:
    - An attribute of the agent turns it on. It is off by default. A node does not
      begin to do it because somebody deleted its `emailsender`.
    - The `alert_to` of the node of the control center decides who gets the email, and
      never an address of the remote node. If not, an agent can make the control
      center send emails to anybody.
    - The control center takes alerts only from the nodes accepted with a key, as for
      `node_lost`.
    - The alerts of a node that disconnects do not end: nobody knows if they did.
      `node_lost` says the loss, and the agent says its open alerts when it is back.
    - The email names the node of the alert.
- **The live replica: what comes later** (`kernel/c/timeranger2/DESIGN-live-replica.md` §12). Programs in
  the machine of the replica that hear the new records. The daily copy made from the replica, so the data goes one
  time by the network. No comparison with the base after an orderly stop of the yuno. `replicate-node` and `upgrade-node` of
  the agent answer *"not implemented"*. There is one master. A store with several masters is not a
  target of Yuneta (`philosophy/typed_graph_model.md`).
- **A command of the agent that starts the copy of its own stores.** Today a person writes `copy_directory` and `copy_at` in
  `/yuneta/agent/yuneta_agent.json` and restarts the agent. In a sealed node nobody can write that file. Proposed: a
  command that sets the two attributes and saves them.
  **Not needed for now (2026-12-27):** the deploy center said that it does not copy the stores of the agents. A lost node is
  installed again and gets its realms from the deploy center. The copies of the deploy center and of the control centers stay.
- **The way back of a copy with no SSH, and the client certificates of the nodes.** A sealed node
  has no SSH, so today nobody can bring a copy to it. And somebody makes the certificate of each
  node by hand. `kernel/c/timeranger2/DESIGN-store-copy.md` §7.11 has the two.

### timeranger2 and C_TRANGER

- **Encryption at rest: what is not done**
  (`kernel/c/timeranger2/DESIGN-encryption-at-rest.md`, the ends of §13 to
  §16). The store key sealed to a TPM. The old plain records of a
  timeranger2 store encrypted in place (`tr2migrate --key-file` does it from a
  timeranger v1). Write-only ingestion for a locked group (a
  wrapped data key beside each file). Groups in a topic of a treedb. The
  wrap of §15 on the mbedTLS backend (it needs ML-KEM). The treedb views of
  gobj-ui reading and writing an `e2e` column with the key of the user. The
  agent sending `reload-keys` to the yunos after a rotation. `keys_file` in
  the gclasses that make a `C_TRANGER` of their own and do not pass it:
  `C_AUTHZ`, `C_TASK_MANAGER`, the MQTT broker, `emailsender`,
  `program_runner`, `webstats`, `mqtt_tui`. The keys in locked pages: a machine with swap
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

- **A follower that starts while its master writes can miss a key.** The
  master feeds a follower from the moment that its event loop sees the
  directory `disks/<rt_id>/`. Nothing links what the master writes between the
  open of the follower and that moment. The follower gets it with the next
  record of the same key, or at its next open. Measured 2026-12-22 with two
  trangers of one process: two records written there, zero heard. After one
  more record of one of the keys, that key was right and the other was not.
  It is true for each follower (a treedb replica, `tr2list --follow`), and it
  is documented in §5.7 of `YUNO_TREEDB.md`. Candidate: when the master takes
  a feed, it links the files of the keys that it wrote since the directory was
  created. The cache of the md2 files does not keep the time of a write, so
  the design has to say how the master knows them. It needs a test that
  writes in the window, and an A/B of the append.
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

### The agent and its snaps

- **What is here now and is not in a snap** (asked by the deploy center, 2026-12-26). `activate-snap` does not
  remove the yunos with a new id that were created after the snap. The deploy center deletes them one by one before it
  goes back. Proposed: a command that lists them, and a parameter that deletes them.

### archive_keeper and archive_sender

- **`list-copies newest=1`** (asked by the deploy center, 2026-12-26): one row for
  each source, the one of its newest copy, with `copies` (how many the keeper has) and
  `damaged_copies`. The deploy center reads the copies of all the nodes at each refresh
  and uses only the newest one of each source and the count. With 14 copies for each source and
  hundreds of nodes, a row for each copy is a very big answer. It is a new parameter:
  what `list-copies` answers today stays.
- **A restore test that nobody has to remember** (asked by the deploy center,
  2026-12-26). From time to time the keeper restores the newest copy of a source in
  a directory apart, compares it with the copy, and removes what it restored. The contract
  agreed with the deploy center:
    - `restore_test_days` (0, off, by default) and `restore_test_directory`. The test does
      not start when that directory is inside the one of the copies.
    - One copy at a time, in slices of the loop of the keeper. It asks for the room of that
      copy, and when it does not fit it says why it was not tested.
    - The result is of the SOURCE, because the copy that was tested goes before the next test:
      `restored_t` (seconds), `restored_copy_id` and `restore_error`, in each row of that source
      in `list-copies`.
    - The comparison proves only that the bytes are the ones of the copy. A copy of a store is also
      opened, and its topics are read. The keeper has no keys: an encrypted store has
      `restore_state: "encrypted"`, neither good nor bad.
    - The alert `restore_failed` ends with the next good test. `test-restore name=<source>` does
      one now.
    - What a test that was cut left is removed at the start, only inside `restore_test_directory`.
- **`cause_code` in `list-replicas`** (asked by the deploy center, 2026-12-26): the cause of
  a replica in one word, as `why_code` of `list-stores`, for a program that translates it.
- **A sender that hangs keeps its channel in the keeper.** A sender whose
  machine or network died does not: each TCP socket has a keepalive
  (`set_tcp_socket_options()`), and the kernel closes the connection some 70 s
  after its last byte (`keep_alive` of `C_YUNO`, 60 s, and 10 probes of 1 s).
  But the kernel of a sender that hangs goes on answering, and the
  `timeout_inactivity` of `C_TCP` works for clients only. Its channel stays
  until a `begin` of any channel drops it (`stale_session_timeout`). Such
  channels can use up the `__range__`. Proposed: a timer of the keeper that
  drops the channels silent for more than `stale_session_timeout`.
- **`same_batch()` rehashes a whole batch in one event**, without yielding
  the loop. It runs only when a sender ships again a batch already stored
  (after a lost `stored`). Hash it in slices, posting an event to itself per
  N MB.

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

- **A negative ack for a refused subscription.** `__subscribing__` is one-way
  (C and gobj-js `send_static_iev()`); when `C_IEVENT_SRV` refuses one
  (`max_subscriptions`, `max_subscription_size`, authz) the only trace is a
  WARNING in the server's log, on the transition. The peer never knows: in a
  SPA the devices beyond the cap just stop updating, with nothing in the
  console, and after a reconnect a different set can go silent. Send a
  negative ack that names the event and the cause, in C and gobj-js alike;
  the client logs it and publishes it, so a view can say which data will not
  update. It changes the wire protocol: an older client must ignore it.
- **Measure what many subscriptions cost.** A client application raises
  `max_subscriptions` to 20000 per channel. Memory (a json per subscription
  per channel) and speed (`peer_has_subscription_room()` runs
  `gobj_find_subscribings()` on every `__subscribing__`: O(N²) at connect and
  reconnect; a publish walks the event's subscription list). Decide from the
  figures whether the default of 5000 stands and whether the count should be
  kept instead of searched.

### Resolver

- **Nameservers are tried strictly in order, 3 s × 2 each**
  (`YUNETA_DNS_QUERY_TIMEOUT`, A then AAAA): a dead first entry always costs
  6 s. Cheapest first: drop the per-query timeout, remember which nameserver
  last answered and start there, or query them concurrently and take the
  first reply.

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

- **Retention of a topic of a treedb, in periods of its files** (user, 2026-12-27). A store is cut in files by its
  `filename_mask` so that its old part can leave: the period of the mask is the minimum that a topic keeps. An
  authority can ask for 5 years of a topic whose mask is `%Y`: the file of this year and the 5 before it stay, and the older ones go
  to another node or are deleted, as the configuration says.
    - **What is there** (7.40.0): `keep_days` of `C_TRANGER` deletes the old files of a topic, or puts them in
      `archive_directory`, and `archive_sender` takes them to the `archive_keeper` of another node
      (`kernel/c/timeranger2/DESIGN-retention.md` §12 to §14). `{"tracks": 1827}` keeps 5 years and the current one.
    - **What is missing: the topics of a treedb.** `keep_days` refuses them with an ERROR, because their keys are nodes. But
      a treedb also has topics that are a history. The first is `users_accesses` (the logins, in the store of `C_AUTHZ`, mask `%Y`): in a
      control center with many agents it has more than 1 GB, and nothing can bound it today.
      Proposed: the topic says in its schema that it is a history, and only such a topic is taken.
    - **The unit.** Days do not say "5 files and the current one": 1825 days leave 4 on 31 December. Proposed: a number of
      periods of the mask, `"keep_periods": {"users_accesses": 5}`, next to `keep_days`. They are periods of time and not a count of files, because
      a key that was silent for a year has no file of it.
    - **To decide.** (1) The last file of a key always stays today, so the last logins of a user that left stay for ever: an
      authority can also ask for a maximum. (2) A snap marks records, and one of them can be in an old
      file: a topic of history must be out of the snaps, or its marked files stay. (3) How many periods `users_accesses` keeps by default, or
      none: today it keeps everything.

- **`agent22`: update, build and give the yunos of the projects of a source node** (asked by the user in the session Yuneta Deploy, 2026-12-28; not
  started). A deploy center can build the package of a source node, but not the yunos of its projects, and no package has them.
  `build-package` stays as it is: the SDK and the projects go up apart, to know where a failure comes from. The contract:
    - **`build-projects [projects=<name>,...] [pull=1] [jobs=]`**, a job of its own as `check-projects` (python, its own directory and lock). For each project:
      `yunetas pull <project>`, `yunetas build <project>`, and then its yunos are COPIED to
      `/yuneta/agent/build-projects/yunos/<project>/`, with a `manifest.json`. One that fails keeps its last copy and does not stop the next ones.
      A name that is not registered is refused before the job starts.
    - **`build-projects-status [lines=]`**: the state, the version and commit of the SDK, and for each project `pull` (updated, up_to_date, refused, failed, not_asked),
      `build` (done, failed, not_done), the commits before and after, how many came, and the reason.
    - **`list-built-yunos [project=]`** gives the manifests: project, role, version, `yuneta_version`, `project_commit`, `project_dirty`, `static`, the target
      of the node, size, mtime and sha256. The job writes them: agent22 runs no binary and hashes none in its loop.
    - **`read-built-yuno project= role= offset= length=`**, with the bound and the `busy` of `read-built-package`.
    - **Why a copy, and why `project=`**: all the projects install in one `outputs/yunos`, and two registered projects with
      a role in common overwrite each other there (`yunetas build` warns of it). The copy is taken after the build of its project, so it is always the right one,
      and `build-package`, that makes `outputs/` again, does not touch it. A list or a read never has to wait for a job.
    - **Busy**: `build-projects`, `build-package` and `check-projects` refuse each other. `upgrade-agent` does not wait for `build-projects`: it does not touch the agents.
    - **Permissions**: `build-packages` and `read-built-packages`, as they are. But who has them can do more than before: bring and build the last commit
      of a project, and read its binaries, that can be of a closed project. To say in the CHANGELOG.
    - **An SDK older than the project needs**: no project declares its SDK, so it fails in the build, and the status gives the end of the log.

- **The script that sets up fail2ban belongs in the package** (user, 2026-12-28). `deploy-fail2ban.sh` (495 lines, and its test) has
  five equal copies, one in each operations repository, and a node that nobody passes it to has the jails of the web off and can have no
  `nft`: two nodes were so for a week. The part that runs in the node goes to `tools/fail2ban/`, next to the two scripts
  that it calls. Root runs it by hand: it installs the command of the ban action, tests the configuration, enables
  the jails of the web, and shows them. It needs a `--check` that changes nothing. The package does not run it: the system policy of a node
  belongs to who runs the node. The copies become a few lines that send the files of the node and call it.

### gui_agent

- **gui_agent stays as it is** (user, 2026-12-15). The GUI of the scenarios
  goes on in the deploy-center (session Yuneta Deploy). The Scenarios
  workspace of gui_agent was removed in gui_agent 1.8.0 (2026-12-18).

### Scenarios and the metrics of each test: in the deploy-center (user, 2026-12-15)

The scenarios and their runs are in `treedb_deploycenter` (yunetadeploy,
deploycenter 0.52.0), and the deploy-center runs them itself through
`command-agent`, as the user `scenarios@artgins.com` (role
`operate-scenarios`: `list-agents` and `command-agent`). So the results and
the metrics of each test are designed and kept there too: the draft of
2026-12-15 (one run id, samples recorded while a run goes, a flat summary,
`metrics_def`, a baseline) went to Yuneta Deploy. A need of the deploy-center
that the SDK has to meet (a figure that no command of the agent gives) comes
here.

- **The scenarios are removed from the control center and from gui_agent**
  (2026-12-18: the user asked to remove all that the deploy center does already):
  gui_agent 1.8.0 and 1.8.1, control center 7.34.38. What stays:
  `command-agent`, its relay of `EV_YUNO_STATS`, and `watch-yuno-stats` of
  the agent. The deploy-center uses them.

### The email account of many nodes (user, 2026-12-27)

Today a person gives each `emailsender` its account by hand, with
`set-email-user` in each node, and tests it with an email, for example the
`send-summary` of `logcenter`. With hundreds of nodes this is too much work.
And nobody keeps the password: `set-email-user` saves it with no encryption in
the persistent attributes of the yuno, a file of its realm. The other way, the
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
  provider asks for a new one. In the node, the file of the persistent attributes
  needs encryption at rest for the attributes with `SDF_SECRET`. The keys
  of the stores (7.36.0, `keys_file`) are a base for it. A node can also have an account of
  its own, so that a stolen password is of one node only.

### The closed system of the deploy center (decision 41, user 2026-12-19)

Decision 41 of the deploy center (`projects/yunetadeploy/TODO.md`, §5.1)
makes a closed system: a leaf node takes everything from its root through the
deploy center, and nobody else installs anything on it. Its SDK side, agreed
with the session Yuneta Deploy and approved by the user, shipped in 7.34.39
(`create-yuno` refuses an id of another yuno, the card of agent22) and 7.34.40
(the gate of a closed leaf and `set-leaf`, the sha256 of the binaries and
`check-binaries`, `check-yunos`), with CLI 1.7.3 (`upgrade-yunos
--check-after`). The docs: the agent page (*A closed leaf*, *The bytes of a
binary*, *Checking that a deploy went well*) and the agent22 page (*Closing a
leaf*). What remains:

- **Open points for the user** (agreed with Yuneta Deploy, 2026-12-19):
  - The consoles are shells, and a shell installs anything. Who can open a
    console on a closed leaf (`open-console` of agent22 and of the main
    agent)? Maybe only the break-glass administrators. Today no role of a
    leaf grants them: only root.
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

### gobj-ui and gobj-js (found from two media-player apps, 2026-10-18)

Seen while reviewing two app SPAs; the apps were fixed on their side, the
kernel was not touched.

- **The developer panel has no chips for an app's own trace levels.**
  `yui_dev.js` offers fixed chips for the framework's levels (automata,
  creation, traffic…) and nothing for a gclass's `s_user_trace_level`. An app
  that traces what happens outside its automata (both media-player apps
  trace their stores under the root gclass's `stores` / `stores-time`) has to
  draw its own chips in its own sheet, calling `set-gclass-trace` itself. A
  generic section listing the user levels of the app's gclasses, set through
  the same yuno command (so they persist), would serve every app.
- **Tracing what is not a gobj.** Both apps grew the same `trace.js`: a
  module-level tracer bound to a gobj's user level, a `traced(store, name,
  fn)` wrapper for the functions an interface calls, a trace of each channel a
  store emits and of each browser callback it answers directly. A plain module
  close to the browser is a legitimate low-level layer; what makes it
  acceptable is that it is not a blind spot. A small gobj-js facility for it
  (named module, level, briefed arguments) would keep every app from copying
  it.
- **`yui_shell_register_overlay()` buys Back but not Escape.** Escape is a
  separate stack (`yui_shell_push_escape` / `yui_shell_pop_escape`), and
  forgetting it is silent: the music player's four dialogs (welcome, install,
  the replace question, a track's card) never closed with Escape. Either let the
  overlay registration take the Escape handler too, or make the pairing
  impossible to miss in the README's dialog section.
- **No `EV_VIEW_HIDDEN`, and no "is this view shown?" query.** A
  `keep_alive` view stays subscribed to whatever feeds it while hidden, and
  rebuilding there was the root of a memory leak and lost focus/scroll in
  both apps. Each view now tracks `shown` from `EV_ROUTE_CHANGED` by comparing
  the route with its own constant. `EV_VIEW_SHOWN` exists (sent on a
  re-show); its counterpart, or `yui_shell_view_is_shown(gobj)`, would replace
  that bookkeeping.
- **`validate-locales` cannot follow an app's own key helpers.** An app that
  names its controls through a helper (`named(key)`, `named_for(key, id)`)
  cannot mark a key it hands to one: the marker is refused unless the
  function is in gobj-ui's `I18N_KEY_FUNCTIONS`. Declaring app key functions
  in `package.json` (next to `attr_keys` / `array_keys`) would let the check
  see them.
- **A plural noun cannot change language in place.** `refresh_language()`
  re-translates by key and cannot pass a count, so the count nouns
  (`t(key, {count})`) carry no key and their views re-render on
  `EV_LANGUAGE_CHANGED`; a dialog open across a language change keeps the old
  word. A `data-i18n-count` (read back by `refresh_language`) would make them
  ordinary.

### Memory and jansson (from the performance round of 7.28.0)

Three decisions of the user (2026-10-24), each one with doubts: kept here to
be weighed again, not as settled. The first one was measured and settled on
2026-12-24.

- **gbmem's own memory manager, the pools of yuneta V6.** **DISCARDED**
  (user, 2026-12-24). V6 had pools of blocks by size and v7 does not carry
  the code. What was left of it in `gbmem.c` and `gbmem.h` is removed. The
  algorithm of V6 was written again for a test and linked with the
  benchmarks of 7.36.1. The table compares three options with the `malloc()`
  of glibc 2.43. It gives the change of the time of one operation, so a plus
  is slower:

  | | V6 (blocks of 512 bytes) | New pools (classes of 16 bytes) | `tcache_count=200` |
  |---|---|---|---|
  | `perf_ievent` | +12% | -7% | -4% |
  | `perf_mqtt` | +7% | -10% | -7% |
  | `perf_tr_treedb_read`, views | x2.2 to x3 (one round) | +32% to +42% | -15% to -22% |
  | Memory of the network benchmarks (8 MB) | 212 MB | 9 MB | 8 MB |
  | Memory of `perf_tr_treedb_read` (65 MB) | 609 MB | 66 MB | 65 MB |

    - **V6 loses** because it gives 512 bytes to a request of 75 bytes, sets
      the whole block to zero and takes a mutex. With blocks of 32 bytes it
      loses too. It never joins free blocks: buffers that grow, with 20 MB
      alive, took 5 GB (34 MB with glibc). It takes a superblock at the
      start, 200 MB to 1 GB with the values of the `main.c` files. And it
      comes from `zmalloc.c` of MAWK (GPL-2.0).
    - **New pools** win in the network and lose in the reads of a treedb,
      with fewer instructions and more cycles. The probable cause is that the
      nodes end up scattered in memory.
    - **The limit of any allocator** is its part of the CPU time: 10% to 20%
      in the network benchmarks, 7% in `perf_tr_treedb`, 25% in
      `perf_c_treedb`.

  Two alternatives, **FUTURE**:

    - **A larger cache of glibc**, for a node that only carries traffic. It
      needs no code: `GLIBC_TUNABLES=glibc.malloc.tcache_count=200` in the
      environment of the process. With glibc 2.41, the one of the nodes
      (wattyzer, 8 rounds), it gains less: `perf_ievent` -4%, `perf_mqtt`
      -3%, and the reads of a treedb go from -6% to +18%. A yuno must inherit
      it from the agent (`run_process2()` keeps the environment). That is
      read in the code, not tested.
    - **Fewer allocations.** One round trip of `perf_ievent` makes some 326
      of them, and one of `perf_mqtt` some 230. To make fewer helps the
      network and the treedb, with any allocator.
- **The ESP32 copy of jansson stays as it is** (2.14 with the lexer fix by
  hand, `kernel/c/root-esp32/components/esp_jansson`). **FUTURE.** To make
  it Yuneta's jansson: a build setting for the size of the dump buffer (on
  the stack, and the yuno's task has 8 KB), a measure of the 64-bit words
  on its 32-bit cores, a build and a run on a device.
- **Slots for the first pairs inside a jansson object.** **Discarded for
  now.** Most pairs of a message would take no block of their own (some 5%
  of `perf_ievent`, estimated), for some 320 bytes more in every object,
  used or not -- and a treedb holds hundreds of thousands of them. The two
  smaller cousins of this idea (the first buckets of a table and the first
  table of an array inside their object) were measured and left out of
  `2.15.1-yuneta.1`: up to 8% more live memory, no gain in time.

---

- **ncurses stays at 6.4** (checked before 7.33.0). The build takes it from the git
  mirror `github.com/mirror/ncurses`, whose last tag is 6.4. Upstream has 6.5
  and 6.6, as tarballs (ftp.gnu.org, invisible-island.net). The CVE of 6.4
  (CVE-2023-29491) needs a setuid program, and no Yuneta tool is one. Moving
  to 6.6 means a tarball with a pinned sha256 in `extrae.sh`, and a new
  `VERSION` of `configure-libs.sh`.

## 6. Operations and deployment

- **The cert-sync tick of the agent is synchronous.** `cert_sync_tick` runs
  `cert_sync_copy_cmd` with `run_process2()`, which waits, so the event loop
  of the agent stops for the whole run of `copy-certs.sh`: tens of ms per
  tick on ARM, more if `sudo` or the disk is slow. Run the command
  asynchronously (a `C_TASK`, or a child-process gobj that sends
  `EV_STOPPED` with the exit code), take the snapshot after it ends, and keep
  the results `reloaded` / `no-change` / `copy-script-failed`. Capture its
  output and log it capped, as a fallback for a script without `logger`; the
  agent's WARNING can then point to `journalctl -t copy-certs`.
- **A package without sudo: root runs no file of `/yuneta`.** Today root runs
  `/yuneta/bin/yuneta-webserver` and nginx at boot
  (`yuneta-webserver.service` has no `User=`), their `-s reload` in the
  certbot hook, and `/yuneta/store/certs/copy-certs.sh` (the hook, and the
  agent's `cert_sync_copy_cmd` with `sudo`). All of them are in the tree that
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
  2. DONE in 7.34.48 for a node whose vhosts read the store:
     `/usr/libexec/yuneta/yuneta-webserver run` starts nginx as `yuneta`
     with only `CAP_NET_BIND_SERVICE` when `nginx -t` passes as `yuneta`,
     and as root when it does not (files-outside-yuneta.md, "The user of
     the web server"). wattyzer runs so since 2026-12-21 (its vhosts moved to
     the store in the artgins, wattyzer and estadodelaire repos). LEFT: move
     the vhosts of the other nodes (hidraulia, the yunovatios nodes, the
     company server, deploycenter) to `/yuneta/store/certs/`, after checking
     that each store has the copies (`certs.list`), and the hook reloads with
     `systemctl reload yuneta-webserver` instead of `nginx -s reload` as
     root.
     Next hardening (security review of 2026-12-21): nginx, its master
     since 7.34.48 and its workers always, runs as `yuneta`, the user that
     has `sudo` with NOPASSWD and reads all of `/yuneta` (the keys of the
     agents, the store, the DNS credentials of certbot). A worker that an
     attacker takes from the Internet is that user. Give nginx a user of
     its own with no `sudo` (`yuneta-web`), that reads only the store of
     certificates (a group, `private/` 0750) and the GUIs, and that writes
     only its logs and temp dirs. `/usr/libexec/yuneta/yuneta-webserver`
     then drops to that user.
  3. Root still runs or works in other places of `/yuneta`:
     `/etc/init.d/yuneta_agent status` runs `/yuneta/bin/yuneta-webserver
     type`; the `postinst` / `%post` runs `yuneta-webserver quit|stop`;
     logrotate rotates `/yuneta/bin/nginx/logs` as root with no `su`. A plain
     `su yuneta yuneta` is not enough there (it cannot keep the root owner
     that the logs have on some nodes, and the `postrotate` signals a root
     master): it
     comes with step 2, when the master runs as `yuneta`. With `su`,
     logrotate does not refuse a log directory that the group can write.
     Then the postinst / `%post` can give the two log directories of the web
     server g+w like the other directories (since 7.34.7 they are g+s, g-w).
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

### From the audit of 7.33.0 (2026-12)

The audit shipped in 7.34.0 (2026-12-06), with `gobj-js` 7.33.0, `gobj-ui`
7.33.2, `yunos-js` (gui_agent 1.6.2 and gui_treedb 1.5.6) and `tui_yunetas`
1.1.2, all published, and the performance study of 7.34.0. What remains:

- **Every node that builds from source runs the ext-libs round again**
  (`VERSION` 1.34: each library at a recorded commit. 1.35: openresty
  removed. 1.36: the Python requirements install on riscv64 again.)
- **The first start of the new `mqtt_broker`:** stop the broker of 7.33.0 in
  order (`kill-yuno`) before `deactivate-snap`, which kills with SIGKILL (with
  no `timeout_orderly_stop`, 7.38.0+). The
  start says one INFO, *"Sessions with no time of close (connected when the
  broker died): closed now"*. The sessions that a broker up to 7.33.0 left
  with time 0 expire their Session Expiry after that start.
- **The first start of the new `logcenter`:** it waits up to 5 s for its UDP
  port, held by the socket of the old one. After a rollback to 7.33.0 the
  old binary does not wait: if logcenter is down, `run-yuno` it.
- **Restart the agents to take the open-files fix** (a hard limit above
  `fs.nr_open` is lowered to it), then check from the console of the control
  center: `ulimit -Hn; ulimit -Sn 1024`.
- **Set the limits that were delivered off** where they matter (the list in
  section 4), at least on a broker open to clients:
  `max_queued_messages`, `max_retained_messages`,
  `max_qos0_unwritten_bytes` and `"tranger_queues.watch_rt_disks": false`.
- **`allowed_origins` for a vite dev server on `http://localhost`.** A
  backend whose SPA runs in a dev server (`http://localhost:5173`) and logs
  in with the session cookie refuses the card until the batch of the backend
  names that origin: `"yuno": {"allowed_origins": ["http://localhost:5173"]}`
  (and the port of a preview server, when it is another one).
- **`CLAUDE.md` of yunetas** still says the protocol implements no
  publish/subscribe ACL (*Module notes*, MQTT). Not touched in the audit, by
  decision.
