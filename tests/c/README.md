# tests/c

Unit and integration tests for the C kernel. Each sub-directory tests a specific GClass or subsystem and is built as a standalone CTest target.

A new test is run in parallel with the others (`yunetas test` runs `ctest -j<cores>`). It takes ports no other test uses, below 32768 (the ephemeral range, 32768-60999, is the kernel's to give to any socket), and a directory under `~/tests_yuneta` (or `/tmp`) of its own. When it shares one with another test, both declare the same `RESOURCE_LOCK` in their `CMakeLists.txt`. It links the SDK archives by full path (`${YUNETAS_KERNEL_LIBS}`, or `${LIB_DEST_DIR}/libfoo.a`), never a bare `libfoo.a`, or it is not relinked when the library changes. Three scripts check it:

```bash
python3 scripts/check_test_ports.py       # two tests on one port, or a port in 32768-60999
python3 scripts/check_test_databases.py   # two tests that can use one directory at once (needs a built build/)
python3 scripts/check_test_links.py       # an archive named bare, or a built binary that does not depend on one that it links
```

## Running

```bash
# Build everything (first time)
yunetas init && yunetas build

# Run the whole suite
yunetas test

# Or a single test
ctest -R '^test_c_timer$' --output-on-failure --test-dir build

# Loop until first failure (flaky detection)
./ctest-loop.sh

# Beside another suite: ports, ~/tests_yuneta, /tmp and /dev/shm of its own
scripts/isolated_ctest.sh --test-dir build -j4
```

## What is here

Every sub-directory that `tests/c/CMakeLists.txt` builds:

| Directory | Target |
|---|---|
| `yev_loop` (`yev_events`, `yev_events_tls`, `static_resolv`) | io_uring event loop: listen, connect, TCP and UDP traffic, timers, TLS, the static resolver. A full or failing submission queue, stops, the end of a loop, a closed fd with other events' submissions on it, a stop in a wrapped ring |
| `ytls` | TLS layer: certificate info and reload, a certificate or a key read from a file, handshakes refused, the TLS floor, peer verification |
| `timeranger2` | timeranger2 append / read / iterator tests |
| `timeranger2_power_cut` | What timeranger2 says that is on the disk is there after a power cut: a virtual machine killed while it writes |
| `tr_msg` | msg2db wrapper (`tr_msg.c`) |
| `tr_msg2db` | msg2db (`tr_msg2db.c`): an empty `pkey2`, a key whose history did not load whole |
| `tr_queue` | timeranger2 queue: enqueue, dequeue, ack, restart. A queue whose load cannot read every pending message. A backup that fails. The queued messages of an mqtt queue (a content that cannot be read stays queued, no backup while messages are queued) |
| `tr_treedb`, `tr_treedb_link_events` | TreeDB core and link-event subscriptions |
| `tr_treedb_failed_save` | A treedb write whose save fails is taken back whole in memory, with no event (update, links, update with its links, clean, stale refs). A refused forced delete changes nothing, and a child it cannot put back stays unlinked in memory as on disk. Two active snaps at open. A snap whose tags cannot all be written does not exist |
| `tr_treedb_delete_instance` | `treedb_delete_instance()` on a `pkey2` index, and a tombstone write that fails. A delete of a key looks at every instance of it (the children of each, and each instance a parent's hook holds). A deleted instance leaves the hooks of its parents and hands its children to the primary. A save of a node no index holds is refused. After a reopen, the instance of the primary IS the primary node. An unlink clears the parent ref in every instance of the child, and a delete of a parent sees the instances that name it without a hook holding them. Two `pkey2`s keep the primary's slot. The gc keeps an instance's asset. A forced delete, a delete taken back and a snap shot keep the newest record of each key on the instance that wrote it. A relink through a dict hook over a string fkey keeps the sibling instance |
| `tr_treedb_hook_hygiene` | Hook fixes on a versioned (`pkey2`) parent: reverse-hook unlink, idempotent link |
| `tr_treedb_e2e` | The column flag `e2e`: a value that the client encrypted is kept as it is; a plain value is refused at the create and at the update; a topic whose `e2e` column is not a plain string, or is one of its `pkey2s`, is refused. |
| `tr_treedb_update_instance` | An update is seen through the `pkey2` index too |
| `tr_treedb_snap`, `tr_treedb_snap_clone` | Snap shoot / activate / clear, and the clone of a record another snap tagged |
| `tr_treedb_immutable` | Immutable topics and records |
| `tr_treedb_files` | The `file` column and `__assets__` |
| `tr_treedb_schema_parse` | `parse_schema()` on a column with no `flag` |
| `tr_treedb_rowid` | The id of a topic whose `id` column has the `rowid` flag |
| `tr_treedb_load_failed` | A topic whose keys cannot all be read: treedb loads the others, remembers the failed keys, and refuses what memory answers wrong (a create of such an id, snapshot operations with a partial `__snaps__`) |
| `tr_treedb_relink` | A link into a single-valued fkey replaces the old one |
| `tr_treedb_hook_rename` | Renaming a hook, and the derived `fkey` mark. A stale ref in a string fkey column is removed by a clean and a forced delete |
| `archive_shipping` | `archive_sender` and `archive_keeper`: a native sender ships to a keeper over TCP the batches its scan finds, one told by its ready mark, and one the keeper has already (shipped again, answered stored at its end, its content being the same). An rsync sender ships to a local directory with room for one batch of two (the oldest dropped with a WARNING). What arrives is whole and nothing is left in the archives. A batch of the same name planted in the backup first (same files and sizes, other bytes) is refused by its sha256 and kept, and the sender keeps its own. Over mutual TLS, a sender with the certificate of another node and one without a certificate are refused. `test2`: the keeper against a fake sender writing the frames by hand -- a forged sha256, too few of them, not lowercase hex, data out of the order of the files, a batch of a kept name with other bytes: each refused, nothing left in the backup. `test3`: the copies of the stores, `C_COPY_SENDER` with a keeper, with cuts of the link, a damaged file, a disk with no room, and frames written by hand. `test4`: `C_COPY_SENDER` with a keeper that fails, and `archive_keeper` with a node that fails, with no link. `test5`: the live replicas, `C_REPLICA_SENDER` with a keeper, with cuts of the link, starts of the two sides, a damaged file, a log that cannot be written, and frames written by hand. The promotion of the replicas, and the way back (`test6`). `test7`: the check of the bytes of the replicas |
| `tr_dt_unknown` | A topic on a filesystem whose `readdir()` gives no `d_type`: keys found with `lstat()`, a symbolic link is not a key, an unreadable key is flagged |
| `gobj_post_event` | `gobj_post_event()`: delivery on the next cycle of the loop |
| `gobj_dispatch` | A gobj destroyed while an event is dispatched to it or published by it: the kernel never reads it after. A gobj destroyed under code still running on it (a publication, an outer action) is an ERROR. A self-destroy, in an action or a framework method, and the `EV_STOPPED` of the stop contract are not |
| `c_timer0`, `c_timer` | `C_TIMER0` / `C_TIMER` scheduling |
| `c_yuno_cpu_core` | A yuno with `cpu_core` runs on that cpu alone and logs one INFO with what it got, without the real-time priority or the memory lock it has no capability for (`test1`). A `cpu_core` that is not a cpu of the machine is an ERROR and pins nothing (`test2`) |
| `c_yuno_info_machine` | `info-machine` of `C_YUNO`: `ifs` has one entry for each interface name, in the order of `getifaddrs()`, with its addresses. A hostname that is not UTF-8 (a wrapped `get_hostname()`) gives `-1` and one ERROR (`test1`) |
| `c_yuno_open_files_limit` | A yuno started with a hard limit of open files above `fs.nr_open` (a wrapped `getrlimit()`/`setrlimit()` with the rule of Linux and the real `fs.nr_open`) lowers it to `fs.nr_open`, says it with one INFO, and `limit_open_files_done` says `fs.nr_open`. A `setrlimit()` that lowers the soft limit is then taken. With the soft limit the hard one (`test1`) and 1024 (`test2`) |
| `c_yuno_log_handlers` | `add-log-handler` of `C_YUNO`, type `udp`: a `bf_size` or an `udp_frame_size` that is negative or above its limit answers `-1` and adds no handler, in kw or on the line. Sizes in range are taken (`test1`) |
| `c_yuno_gobj_commands` | The commands of `C_YUNO` over one gobj: `disable-gobj` of a volatil gobj, `reset-all-traces gobj=<name>` and its saved levels, and `remove-persistent-attrs` of a gobj that is not a service (`test1`) |
| `c_yuno_log_file_mode` | The log files of a yuno: a new one is `0660`, a handler with its own `rpermission` has that mode, one that was there with `0664` is narrowed to `0660` (`test1`). The report of a memory leak, the last thing that a yuno says, is in the log file (`test2`) |
| `c_counter` | `C_COUNTER`: an expiration publishes the final count on the next turn, late counts do not count |
| `c_editline` | `C_EDITLINE`: a delete on an empty line, the history after a clear, a text with nothing to insert, a completion longer than the line (built with `CONFIG_MODULE_CONSOLE`) |
| `c_tcp`, `c_tcp2` | `C_TCP` client GClass (connect, I/O, timeouts). A write that does not start drops the connection (`test5`). The stop of a client already disconnected publishes `EV_STOPPED` and it starts again (`test6`). A local stop says the writes it drops and counts them (`test9`), and with TLS the encrypted output it drops (`test12`) |
| `c_tcps`, `c_tcps2` | `C_TCP_S` TLS client (handshake, OpenSSL + mbedTLS) |
| `c_tcp_inactivity` | `C_TCP` `timeout_inactivity` |
| `c_prot_modbus_m` | `C_PROT_MODBUS_M` over TCP against a raw slave: a cycle publishes only what it read, an exception ends its block at once and is logged once (and again when the block answers), a queued write is sent once and the polling goes on (`c_prot_modbus_m/test1`, built with `CONFIG_MODULE_MODBUS`) |
| `mbus_telegram` | The M-Bus telegram decoder of `modules/c/mbus`: frames found and refused, requests built, one case per rule of EN 13757-3 (codings, the VIF tables, VIFEs, dates, units), refusals, and six real telegrams checked against libmbus (built with `CONFIG_MODULE_MBUS`) |
| `c_prot_mbus_m` | `C_PROT_MBUS_M` against a simulated M-Bus behind a raw TCP server: a reading in two telegrams with the FCB toggled, a silent slave logged once and not published, a broken answer repeated with the same FCB, a secondary slave selected every cycle, a disabled one never asked, and the counters (`c_prot_mbus_m/test1`). The operations on a bus of six meters: `scan-primary` with a collision, the `scan-secondary` tree search, `set-primary-address` checked at the new address, the refusals, and `read-now` (`c_prot_mbus_m/test2`, built with `CONFIG_MODULE_MBUS`) |
| `c_tcp_s_ip_lists` | `C_TCP_S` at accept: a peer in `denied_ips` is refused (the deny wins over `allowed_ips`), with `only_allowed_ips` one not in `allowed_ips` is refused, loopback is exempt. A refusal is logged on the transition (one line a minute at most per cause) and counted in `refusedConnxs`. A full server's refusals are one warning, counted in `noChannelConnxs`. The list key of each peername form (IPv4, bracketed IPv6, IPv4 on a dual-stack socket). The `add-`/`remove-` ip commands store the form a peer is looked up by, refuse what is not an ip, and a `remove-` of an ip not in the list answers `-1`. Entries stored as typed are renamed or dropped at load |
| `c_qiogate_stats` | `C_QIOGATE`'s queue gauges (`msgs_in_queue`, `pending_acks`) in the stats of a `C_MQIOGATE` above it, one entry per child |
| `c_qiogate_alert` | `C_QIOGATE`'s queue-size alert: once per step climbed, not again while the queue swings on a step, and each gate's own email limit |
| `c_qiogate_alert_email` | The email of that alert when the link of the `emailsender` is down: it waits and goes once when the link opens, with the last alert of its gate. A gate that stops with it waiting says it |
| `c_qiogate_send` | What a `C_QIOGATE` sends to its bottom side: the frame sent after the append of a message has the bytes of the frame sent again from the queue, with and without `with_metadata`. The acks reach the disk |
| `c_qiogate_synced` | `EV_QUEUE_SYNCED` of `C_QIOGATE` and `C_MQIOGATE`: the sender of a message hears when it is in the disk |
| `c_iogate_channel` | `C_IOGATE`: the channel it writes in a message replaces a `__temp__` that is not a dict (a list, a string, an integer: one ERROR each), and "No channel FOUND to send" (also of a send to all) and "channel NOT FOUND" of a drop said once per 1000 per gate, each in a run of its own, the end of each run said once with what was not said, `txMsgsNoChannel` (reset by `__reset__`) |
| `c_tcp_s_stats` | The connection stats of `C_TCP_S`, with `child_tree_filter` and with the new method: `connxs` counts the connections held now and `tconnxs` those accepted since the start, as attributes and in `stats` (both read 0 up to 7.25.20) |
| `c_udp_s_tx` | `C_UDP_S` sends every datagram of its queue, and drops one it cannot send (no peer address: an error, refused by the kernel: a warning) and goes on listening |
| `c_udp_tx` | `C_UDP` (the UDP client, registered by the test) sends every datagram of its queue in order, publishes `EV_TX_READY` when the queue is done and one turn after an empty send, counts what it sent, and its stop publishes `EV_STOPPED` |
| `c_udp_s_restart` | `C_UDP_S` reads and sends again after a stop and a start (a file on the old socket number, and a stop and a start in the same turn), and publishes `EV_STOPPED` |
| `c_udp_s_addr_in_use` | `C_UDP_S` with `exitOnError` whose address is in use at its start tries again each 200 ms for 5 s, with one WARNING and one INFO, and listens when the address is free |
| `c_udp_s_self_stop` | `C_UDP_S` whose next read cannot start says it and stops by itself, and the stop ends (`EV_STOPPED`) with a send in flight. A `udps://` url is refused at the start |
| `c_fs` | `C_FS` publishes one `EV_FS_CHANGED` per change of the watched tree: a file created, written and removed (3), a directory created (1) and a directory removed (1, which up to 7.25.20 published nothing and leaked its kw) |
| `c_gss_udp_s_self_stop` | `C_GSS_UDP_S` when its `C_UDP_S` stops by itself: one warning, the sends refused meanwhile (one warning), the `C_UDP_S` started again at the next `timeout_base`, and the service hears and sends again (up to 7.25.20 it stayed deaf and every send logged *"Event NOT DEFINED in state"*) |
| `c_udp_s_rx` | `C_UDP_S` labels every datagram with its peer, so `C_GSS_UDP_S` joins the interleaved pieces of two peers apart. The yuno's ip lists drop a denied peer, and with `only_allowed_ips` one that is not allowed, with one warning per cause (not per datagram) and the drops counted in `rxRefusedMsgs`. The caps of what a peer holds in `C_GSS_UDP_S` (peers, frame size, pending bytes). A host answers the peer of a frame by its label or its address |
| `c_udp_s_echo` | An answer written in the gbuffer of an `EV_RX_DATA` (the kw sent back as `EV_TX_DATA`) reaches its sender whole while other sends wait or are in flight and more datagrams arrive: the next read takes a new gbuffer when the host kept the old one |
| `c_subscriptions` | subscribe/publish semantics of the GObj core. A repeated hard subscription is one, a repeated `__own_event__` / `__rename_event_name__` subscription is overridden and can be withdrawn (`test3`) |
| `kw` | `kw_*` helpers from `gobj-c/kwid.c`. `kw_set_dict_value()` overwrites and answers `-1` when it writes nothing |
| `helpers` | `helpers.c` string helpers, the directory walks and listings (and the errno of a failed `mkrdir()`), the agent's audit record builder (the routing of a peer redacted and capped too), the rotatory (log files, `exit_on_fail` only at the open, the size limit in bytes) |
| `time_cli` | the `time2date` and `time2range` tools, built here from their sources and run by a script (ctest `time_cli/test_time_cli`): the answer and the exit code for good input, a date that is no date, an unknown zone, a range that is no JSON integer and a time no calendar holds |
| `build_path` | `build_path()` and its clamped `..` |
| `gbuffer` | NULL guards of the gbuffer accessors. A refused `gbmem_realloc()` leaves the old block valid and tracked |
| `glogger_utf8` | The logger never writes a record that is not valid UTF-8 JSON, also with a NaN or an infinite (`"%f"`) and with no memory to grow its buffers |
| `gobj_trace_tab` | `tab()`: four spaces per nesting level, one at depth 0, at most `bflen-2`, a buffer under 2 bytes refused. `trace_machine()` carries the whole indentation at depth 12 |
| `command_authz` | The per-command authorization gate (`SDF_AUTHZ_X`) |
| `c_ievent_srv_peer_subs` | What a remote peer can put in a subscription through `C_IEVENT_SRV` (`__global__` keys of its own only, no `__local__`, no stray keys) and hold (`max_subscriptions`, `max_subscription_size`). A subscription's `__local__`/`__global__` change only its own copy of the event. Each peer-repeated log written once. A client withdraws a subscription with a `__global__`. A `gbuffer` published to two remote subscribers and a local one (each twin holds its own reference). A `__username__` and routing stamps a peer sends are overwritten by the gate's. The routing a subscription stores is the peer's reversed hop only, and measured. A repeated subscription is kept as it is. A frame with no routing closes the channel with one capped warning |
| `c_ievent_srv_identity_card` | The identity cards a peer sends to `C_IEVENT_SRV` before its session: a card without routing, for another role or yuno, without `src_role` / `src_service`, for a service that does not exist, with a `jwt`, `username` or `password` that is not a string, and an event before any card are each refused with ONE capped warning (no stack, the jwt hidden) and the channel closed. A good card opens the session |
| `c_ievent_srv_cookie_origin` | The `Origin` of the websocket upgrade whose `access_token` cookie `C_IEVENT_SRV` takes as the jwt of an identity card: the gate's `allowed_origins`, else the yuno's (the twin `_yuno`), else the gate's own host name (`https://`, or `http://` when not on TLS). A sibling subdomain, no `Origin`, `null` and a repeated one are refused with ONE warning each, a card with its own jwt is not checked |
| `c_ievent_cli_operator` | `C_IEVENT_CLI`'s `verify_operator`: an operator assertion (signed for this node, `C_AUTHZ` `assertion_jwks`) verified and its `sub` taken as `__username__`, `service_principal` for a request without one, bad assertions refused (another key or node, expired past the leeway, a login token, too long a life, no `sub`), neither it nor the old `__operator_jwt__` reaching a command or a log (+ `_unverified`) |
| `c_ievent_cli_play_pause` | `C_IEVENT_CLI`: only a link configured to reach a `yuneta_agent` plays and pauses the yuno. Any other refuses `EV_PLAY_YUNO` / `EV_PAUSE_YUNO` (ack `result` -1 with a comment, ONE warning per session, said again in the next session), even when its server claims to be an agent. The agent's link pauses and plays it |
| `c_ievent_cli_server_requests` | `C_IEVENT_CLI`: a link serves the commands and the stats requests of its server (the default, as the agent and the control center need), and a link configured with `refuse_server_requests` serves none: `mark` of a service, of the default service, `help` of `__yuno__` and a reset of the stats are answered `result` -1 with a comment, nothing runs, ONE warning per session, said again in the next one |
| `c_ievent_srv_transport_events` | `C_IEVENT_SRV` under a `C_IOGATE`: a peer that sends, in session, the six events of the transport itself (`EV_ON_OPEN` with a forged identity card, `EV_ON_CLOSE`, `EV_ON_MESSAGE`, `EV_ON_IEV_MESSAGE`, `EV_ON_ID`, `EV_ON_ID_NAK`) is refused with ONE warning, and the five events a treedb publishes (`EV_TREEDB_NODE_*`) with another. An event the subscriber does not take is refused by the `C_IOGATE` with a third (no "Event NOT DEFINED in state"). The gate publishes none of them. An event of the service still goes |
| `c_ievent_srv_frame_values` | What a frame of a peer costs `C_IEVENT_SRV` to parse (`max_frame_values`, default 1000000 json values): a frame with one string of 3 MB and one with 200000 values are delivered. One with 1000001 values is not parsed, a warning with no dump, and its channel closed. With the limit at 1000: punctuation inside a string is not counted, exactly 1000 values pass, 1001 do not. Up to 7.33.0 a session frame was parsed whole (15 MB of `{}`: 1.16 GB) |
| `c_ievent_srv_peer_config` | The `__config__` of a remote peer's subscription through `C_IEVENT_SRV`: `__first_shot__` is kept only as a flag (a boolean or an integer). A string of 64 KB, a dict, a list or a real is dropped with one warning that names the key, and three subscriptions that differ only in it are one. The withdrawal that repeats the value matches. Up to 7.33.0 the value was stored unmeasured (200 subscriptions of 1 MB: 211 MB) |
| `c_ievent_srv_refused_card` | A connection of `C_IEVENT_SRV` takes one identity card: after a card the authentication refuses, a second one (a good one, or twenty at once) is not authenticated and closes the channel, ONE warning. A refused card alone is closed at `timeout_idgot`. The channel serves the next connection. And the same after the card refused for the `Origin` of its cookie, on a gate built by hand |
| `c_subscription_authz` | The subscription authorization gate (`enable_subscription_authz`): `C_IEVENT_CLI` peers over websocket subscribe to `C_NODE`'s `EV_TREEDB_NODE_*` feed and to `C_TRANGER`'s `EV_TRANGER_RECORD_ADDED`. With the gate on, a peer without `read` is refused and the feed reaches only the accepted subscriptions. A peer's `__config__` keeps only `__first_shot__`. A channel disabled and enabled again serves a new session. The six `C_IOGATE` channel commands with a `channel_name` that matches nothing. The `authzs` trace prints the kw it checked. An orderly teardown of the gate |
| `c_ievent_srv_stats_authz` | The stats authorization gate (`enable_stats_authz`): `C_IEVENT_CLI` peers over websocket ask the stats of a service through `C_IEVENT_SRV`. Gate off, anybody reads and resets them. Gate on, a read asks `__read_stats__` and a reset `__reset_stats__` too: a user without them is answered -403 and the counters keep their value, ONE warning per channel and 10 s |
| `command_delete_user` | `delete-user` of C_AUTHZ: immutability is the only boundary |
| `authz_sessions` | The sessions of a user in `C_AUTHZ` are one per connection: two peers that log in with ONE token (one `sid`) are two entries of `__sessions`, each with an id of its own and the `sid` kept. The close of one removes its own entry only. `disable-user`, `delete-user` and `EV_REJECT_USER` reach every connection. `max_sessions` counts sessions of the IdP: with 2, three peers of one token stay, and three tokens drop the oldest. With 1, the close of the dropped peer takes nothing of the one that dropped it. A token with no `sid` has an empty `sid`. A login that a subscriber refuses, and one whose connection ends inside its ACK, leave no session |
| `authz_password_failures` | The brake of the logins by password of `C_AUTHZ` (`max_password_failures` 3, `password_failure_wait` 100 ms, `password_failure_max_wait` 200 ms, `max_password_failure_records` 6): the failures of a user from an address start a wait in which the right password is refused and not checked. Another address, another user, a token and the login by the peer address do not wait. A name that is no user waits as a user. An ipv6 is its /64. The wait doubles up to its maximum. A login that passes, and time, forget the failures. The table is bounded. Its twin `_off` (`max_password_failures` 0) counts nothing. `RUN_SERIAL`: its waits are real time |
| `authz_scoped_commands` | A permission scoped by a role is asked on what the command acts on, by `C_NODE`, `C_TRANGER`, `C_TREEDB` and `C_AUTHZ`, and what the client writes in its request changes no answer. The credentials of a user that are checked in a login |
| `command_shutdown` | `shutdown` answers first and stops after |
| `yshutdown_stale_pid` | `yshutdown` sends no signal to a stale pid that is now of a program of the system, nor to its parent. A yuno and its watcher are stopped |
| `command_binary_kw` | A command, and `build_stats()`, whose kw carries a `gbuffer`: the handler's kw holds a reference of its own, and the caller's references are intact after the command |
| `c_tranger` | `C_TRANGER` commands: topics, keys, paged records, `add-record`, the `rt_id` of a live list's pushes, a handle refused to another session and through the agent's link to another user, and the permission `add-record` asks. A store with its master and its follower in two yunos |
| `libjwt` | JWT algorithm-confusion regression, and the `jwks_*` keyring functions with a NULL set |
| `c_node_link_events` | TreeDB `EV_TREEDB_NODE_LINKED/UNLINKED`, and `import-db` |
| `c_node_failed_save` | `update-node` with `autolink` whose save fails: answered `NULL` / `-1`, taken back whole, no event (update and create) |
| `c_node_initial_load` | The `initial_load` seed of `C_NODE` |
| `c_assets` | `C_ASSETS`: the bytes a treedb node owns |
| `c_node_paged_nodes` | Paging of `C_NODE`'s `nodes` |
| `c_node_authz` | The permission every `C_NODE` command asks for |
| `c_node_hidden` | Who reads the columns flagged `hidden` through `C_NODE`, a record that was read and is sent again (its nulls), and the columns that only the yuno writes |
| `c_node_snaps` | `__snaps__` is written by the snap commands of `C_NODE` only |
| `c_tranger_hidden` | `C_TRANGER` answers no column flagged `hidden`: lists, pages, feeds and `print-tranger` of the tranger of a treedb |
| `c_agent_find_new_yunos` | The rows of the agent's `find-new-yunos` against a real `C_NODE` with the agent's schema: a yuno already registered at the new release is marked, not listed as new |
| `c_agent_webserver` | How the agent reads nginx (`webserver.c`): the directives of a configuration, the summary of a file, the files of `conf/`, the certificates they name, and the master process |
| `c_agent_node_certs` | The rows of the agent's `info-certs` (`node_certs.c`): the status, the key and the chain of each certificate of a directory, and the yunos whose configuration names it |
| `c_agent_alerts` | The alerts of a node and their emails, with the real agent and the real `emailsender` in a sandbox |
| `c_agent_node_alerts` | The table of the alerts of a node and the text of its email (`node_alerts.c`) |
| `c_controlcenter` | The control center on its own source, between a fake web side and a real `C_IEVENT_SRV` of an agent, with freed memory poisoned, so a read after the free shows (up to 7.34.37 `c_controlcenter_scenarios`, which tested its scenarios too). What an agent sends back (answers, the PTY mirror) reaches a channel only while it is the connection that asked, and only from `__input_side__` (a client injecting them reaches nobody). An agent's close drops the client of each console mirrored through it. `EV_PERMISSIONS_CHANGED` only for an event of the users store whose source is the store |
| `c_logcenter_summary_bound` | `C_LOGCENTER` with records that are well formed: with `max_summary_keys` the summary takes that many entries and counts the rest under `(others)` (one WARNING), and takes entries again after `reset-counters`. A record of the msgset `Queue` restarts the node only with a `queue_size` |
| `c_logcenter_search_tail` | What the commands `search` and `tail` of `C_LOGCENTER` answer from its log file: the records with the text in a string value of their first level (not in a key, not nested), in order, up to `maxcount`. The last `lines` records. A record written with escapes is found, a record cut in the file is never answered. With the log file removed both answer `result` -1 and a comment that starts with the yuno and names the file (up to 7.33.0: `result` 0 and an empty list). One datagram with two records and a half checks the frames of `C_GSS_UDP_S` |
| `c_logcenter_file_mode` | The log file of `C_LOGCENTER` is `0660`: one that was there with `0664` is narrowed, a new one is made `0660`, and with the attribute `rpermission` 436 it is `0664` (`test_logcenter_file_mode`, UDP port 24330) |
| `c_logcenter_summary_email` | The summary email of `C_LOGCENTER` when the link of the `emailsender` is down: the summaries of the new log files wait and go in order when the link opens, up to 10. `send-summary` answers -1 when the `emailsender` does not take its email (`test_logcenter_summary_email`, UDP port 24336) |
| `c_logcenter_details` | The errors of `C_LOGCENTER` with their yunos, times and an example (`display-summary details=1`), the summary of the previous log file, the filters of `search` and `tail`, and the event `EV_LOG_ERRORS` (`test_logcenter_details`, UDP port 24338) |
| `c_tcp_start_fails` | A read or an accept of a `C_TCP` that does not start (`yev_start_event()` wrapped to answer `-1`): the read at a connection, after a read and at the resume of `rx_paused` drops the connection with ONE ERROR, the accept of a clisrv at its start and at the end of a connection is started again by its `C_TCP_S`, and a client connects again (`test_c_tcp_start_fails` on port 24331, and `test_c_tcp_start_fails_legacy`, a server with `child_tree_filter`, on port 24332) |
| `c_treedb_system_schema` | `__system__`, the meta-treedb of `C_TREEDB`: projection, save, apply, delete |
| `c_treedb_literal_wins` | `C_TREEDB`: a schema from C newer than the schema file in use wins whole, `__system__` is projected from it whole, the operator work it discards is reported once, and an unfinished or killed projection completes at the next open. `save-schema` of a node of two parents (and of one unshared again), of two topics of one name, and of a draft that shifts its siblings' places. A failed open keeps the saved schema |
| `treedb_schema_fidelity` | Every real schema of the tree through `__system__` and back |
| `c_mqtt` | Embedded MQTT broker + client round-trip. The ACL, `list-queues` / `clean-queues` of a store that cannot be listed, malformed packets, incoming QoS 2 messages queued at a session reload. The out window (the client's Receive Maximum), `list-queues qos=`, an ack of the wrong type. An MQTT client with persistent queues (a QoS 2 dup, an expired queued message) |
| `c_auth_bff` | BFF HTTP auth flow (mock Keycloak + signed JWTs) |
| `c_auth_bff_browser_limits` | The limits `C_AUTH_BFF` gives to the `C_PROT_HTTP_SR` of its browser side: a body over `browser_max_body_size` (16384 by default) gets `413`, a request that drips gets `408` at `browser_timeout_request` while its channel, the only one, refuses a second peer, a connection that sends nothing is dropped at it with no answer, an idle one at `browser_timeout_inactivity`, and a second request has its deadline from its first byte |
| `c_closed_inside` | A connection closed INSIDE what its own gobj writes or publishes, on a fake transport: `C_WEBSOCKET`, `C_PROT_HTTP_SR`, `C_IEVENT_SRV`, `C_IEVENT_CLI`, `C_AUTH_BFF`, `C_PROT_MBUS_M` and `C_PROT_MODBUS_M` send nothing more, leave no timer and touch nothing that the close freed |
| `c_task` | `C_TASK`: every end runs on the next turn (a timeout -2, an answer 0, once), a late answer is not processed, an answer inside the job's action is processed once, and a task stopped inside its action says nothing more |
| `c_task_authenticate` | `C_TASK_AUTHENTICATE`, the OIDC password-grant task |
| `c_llhttp_parser` | The vendored llhttp and `ghttp_parser` |
| `msg_interchange` | `msg_ievent` / `iev_msg` conversion |
| `mqtt_tui_broker_text` | `mqtt_tui` in a pty against a broker in python: the C1 control characters and the DEL of a json payload are printed as `\u00XX`, never raw on the terminal |

### Directories with more than one binary

The ctest name is `<directory>/<name>` for these (run one directory with
`ctest -R '^<directory>/' --output-on-failure --test-dir build`). A directory
with one binary registers it as `test_<directory>`. The name is the binary's,
except in `c_tcp`, `c_tcps`, `c_tcp2`, `c_tcps2`, `c_tcp_inactivity`,
`c_subscriptions`, `c_mqtt`, `c_auth_bff` and `c_task_authenticate`, whose
binaries carry a prefix: `c_mqtt/acl` runs `test_mqtt_acl`, `c_tcp/test5` runs
`test_tcp_test5` (the prefixes are `test_tcp_`, `test_tcps_`, `test_tcp2_`,
`test_tcps2_`, `test_tcp_inactivity_`, `test_subs_`, `test_mqtt_`,
`test_auth_bff_` and `test_task_authenticate_`).

| Directory | Names |
|---|---|
| `yev_loop/yev_events` | `test_yevent_listen1` - `4`, `test_yevent_connect1`, `2`, `test_yevent_traffic1` - `6`, `test_yevent_udp_traffic1`, `test_yevent_udp_zerocopy`, `test_yevent_udp_ipv6`, `test_yevent_udp_other_user`, `test_yevent_stop_in_flight`, `test_yevent_loop_end_drain`, `test_yevent_connect_src_url`, `test_yevent_timer_once1`, `2`, `test_yevent_timer_periodic1`, `test_yevent_sq_full`, `test_yevent_sq_retry`, `test_yevent_sq_nomem`, `test_yevent_stop_nomem`, `test_yevent_kept_after_post`, `test_yevent_close_fd_kept`, `test_yevent_stop_stale_sqe` (ctest names `yev_events/...`) |
| `yev_loop/yev_events_tls` | `test_yevent_traffic_secure1`, `test_yevent_reload_live`, `test_yevent_reload_stress` |
| `yev_loop/static_resolv` | `test_static_resolv_spoof`, `test_static_resolv_numeric` (ctest name `static_resolv/...`) |
| `ytls` | `test_cert_reload`, `test_cert_info`, `test_cert_reload_mem`, `test_handshake_reject_openssl`, `test_handshake_reject_mbedtls`, `test_tls_floor_openssl`, `test_tls_verify_openssl`, `test_verifying_server_resume`, `test_tls_payloads`, `test_cert_file`, `test_crypto_config_notices` |
| `timeranger2` | 42 binaries, each one described in `tests/c/timeranger2/README.md` |
| `tr_msg` | `test_tr_msg1`, `test_tr_msg2` |
| `tr_msg2db` | `test_pkey2_empty`, `test_msg2db_load_failed` |
| `tr_queue` | `test_tr_queue1`, `test_tr_queue_load_failed`, `test_tr_queue_backup_failed`, `test_tr2q_queued` |
| `c_tcp`, `c_tcps`, `c_tcp2`, `c_tcps2`, `c_tcp_inactivity` | `test1` - `test4` each. `c_tcp` also `test5`, `test6` |
| `c_subscriptions` | `test1`, `test2`, `test3` |
| `kw` | `test_kw1`, `test_json_flat`, `test_kw_set_dict_value` |
| `helpers` | `test_helpers`, `test_rotatory`, `test_audit_record`, `test_dir_array_nomem`, `test_dir_listing`, `test_dir_read_error`, `test_exit_code`, `test_mains_verdict` (a script) |
| `gbuffer` | `test_gbuffer_guards`, `test_gbmem_realloc_refused` |
| `c_mqtt` | `test1`, `acl`, `malformed`, `queued_in`, `client_queues`, `out_flight` |
| `c_auth_bff` | `test1_login`, `test2_kc_401`, `test3_callback`, `test4_refresh`, `test5_logout`, `test6_invalid_body`, `test7_slow_login`, `test8_queue_full`, `test9_browser_cancel`, `test10_kc_silence`, `test11_cancel_retry`, `test12_stale_reply`, `test13_refresh_expired`, `test14_method_not_allowed`, `test15_missing_body`, `test16_unknown_endpoint`, `test18_discovery_failure`, `test19_logout_no_cookie` |
| `c_task_authenticate` | `test1_discovery`, `test2_explicit_endpoints`, `test4_discovery_failure` |
| `msg_interchange` | `test_mqtt_qos0`, `test_tcp_connect`, `test_tcp_reconnect` |
| `authz_password_failures` | `test_authz_password_failures`, `test_authz_password_failures_off` |
| `authz_scoped_permissions` | `test_authz_scoped_permissions`, `test_authz_scoped_permissions_deny_wins` |

The single-binary directories that also register under `<directory>/`:
`build_path`, `glogger_utf8`, `gobj_trace_tab`, `command_authz`, `command_delete_user`,
`command_shutdown`, `yshutdown_stale_pid`, `command_binary_kw`, `c_tranger`, `libjwt` and
`mbus_telegram`
(for example `libjwt/test_jwt_alg_confusion`).

`c_treedb_literal_wins` registers its one binary seven times, once per group
of scenarios, so that `ctest -j` runs them at once:
`test_c_treedb_literal_wins/early`, `/late1`, `/late2`, `/dcd`, `/dcn`, `/o4`
and `/o4xa`
(`--group=<name>`, see its `README.md`).

### Added after 7.25.4

| Directory | New binaries |
|---|---|
| `c_agent_find_new_yunos`, `c_controlcenter`, `c_ievent_srv_identity_card`, `c_ievent_srv_peer_subs`, `c_node_failed_save`, `c_subscription_authz`, `c_tcp_s_ip_lists`, `c_tcp_s_stats`, `c_treedb_literal_wins`, `c_udp_s_tx`, `c_udp_tx`, `c_udp_s_restart`, `c_udp_s_self_stop`, `c_gss_udp_s_self_stop`, `c_udp_s_rx`, `c_udp_s_echo`, `c_fs`, `command_binary_kw`, `tr_treedb_failed_save`, `tr_treedb_load_failed` | new directories, one binary each (`test_<directory>`) |
| `gbuffer` | `test_gbmem_realloc_refused` |
| `c_subscriptions` | `test_subs_test3` |
| `kw` | `test_kw_set_dict_value` |
| `c_tcp` | `test_tcp_test5`, `test_tcp_test6` |
| `c_mqtt` | `test_mqtt_queued_in`, `test_mqtt_client_queues`, `test_mqtt_out_flight` |
| `helpers` | `test_audit_record`, `test_rotatory`, `test_dir_array_nomem`, `test_dir_listing`, `test_dir_read_error` |
| `timeranger2` | `test_tm_order`, `test_lost_lock`, `test_topic_var_replace`, `test_key_reborn_pages`, `test_open_list_history`, `test_unreadable_at_open`, `test_uncommitted_append`, `test_torn_md2_tail`, `test_md2_read_error`, `test_md2_short_write`, `test_nul_escape_record`, `test_torn_tail_check_fails`, `test_cmp_file_ids`, `test_unlistable_dirs`, `test_unlisted_relist_once` |
| `tr_msg2db` | `test_msg2db_load_failed` |
| `tr_queue` | `test_tr_queue_load_failed`, `test_tr_queue_backup_failed`, `test_tr2q_queued` |
| `yev_loop/yev_events` | `test_yevent_sq_full`, `test_yevent_sq_nomem`, `test_yevent_sq_retry`, `test_yevent_stop_in_flight`, `test_yevent_udp_ipv6`, `test_yevent_udp_zerocopy`, `test_yevent_loop_end_drain`, `test_yevent_connect_src_url`, `test_yevent_stop_nomem`, `test_yevent_kept_after_post`, `test_yevent_close_fd_kept`, `test_yevent_stop_stale_sqe` |

Tests that compare against expected `INFO`-level log output rely on the backend being silent in `set_trace()`. See `kernel/c/ytls/README.md`.
