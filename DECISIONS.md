# Decisions: what the SDK leaves as it is, and why

This file has two kinds of entry:

- A limit that is known and stays as it is, for now or for good.
- An idea that was studied, often measured, and not done.

Nothing here is pending work. That is in [`TODO.md`](TODO.md), and what is
done is in [`CHANGELOG.md`](CHANGELOG.md). Read this file before you propose a
change or report a defect: the answer can be here. If a decision changes, its
entry says so, or it goes back to `TODO.md` as work.

---

## timeranger2 and treedb

- **A feed nobody reads any more is fed for ever.** The master feeds every
  directory of `<topic>/disks/` (a hard link per key and file), and nothing
  says whether a reader is still behind it: a reader closes its directory
  on an orderly stop, but one killed (SIGKILL, `deactivate-snap`) leaves it,
  and only its own next open takes it back. So the directory of a yuno that
  is deleted for good, or one of the form before the yuno was in the treedb
  list ids (up to 7.27.10), stays fed until it is removed by hand. No data
  is copied, and a purge removes the links of the files that it takes.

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

## PostgreSQL

- **`C_POSTGRES` does not connect** (found 2026-10-14): the libpq socket
  polling (`PQconnectPoll` / `PQconsumeInput`, the only `EV_CONNECTED`) is
  commented out since the libuv -> yev_loop port, so it never reaches
  `ST_CONNECTED`. Restore it with a yev poll event on `PQsocket()` (restore,
  don't redesign). Its consumer `dba_postgres` is built by no configuration.
  **Left as it is, by decision (2026-10-15):** no project uses PostgreSQL;
  everything stores in timeranger2/treedb. Restore it when a use appears:
  `yev_create_poll_event()` on `PQsocket()` (no gclass uses that event in
  production yet), the old `on_poll_cb` logic (`PQconnectPoll` while
  connecting, `PQconsumeInput`/`PQflush` after). `dba_postgres` links since
  2027-01-02, and the test `tests/c/dba_postgres` builds it.

## Traces and secrets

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

## TLS

- **mbedTLS stays as the second TLS backend. It is not replaced by wolfSSL**
  (user, 2027-01-02), because Yuneta does not go to another license. wolfSSL is
  [GPLv3 or a commercial license](https://www.wolfssl.com/license/), and the
  binaries of Yuneta, which is MIT, have the TLS library inside. A library
  with such a license does not go in the SDK.
  mbedTLS is maintained. Its team stops in April 2027, and
  [Linaro goes on with it](https://www.linaro.org/news/linaro-to-lead-mbed-tls-maintenance-and-stewardship-securing-the-librarys-future-beyond-april-2027/),
  with NXP and Espressif. The license and the repository are the same,
  `github.com/Mbed-TLS/mbedtls`, so `repos2clone.sh` does not change.
  The SDK follows the
  [branch 4.1, with support until March 2029](https://github.com/Mbed-TLS/mbedtls/blob/development/BRANCHES.md),
  and not the last release: Linaro looks first at the serious faults of that
  branch, and ESP-IDF 6.1 has it too. So a new 4.x release is not a reason to
  change it. Look at it again when its next LTS is out.

## Resolver

- **`getaddrinfo()` runs synchronously inside the loop** (`yev_loop.c`:
  connect, source bind, listen). Every gobj, timer and completion of the
  process stops while it resolves. 7.8.2 cached the answers (one lookup per
  host per TTL) and made the cost visible (*"getaddrinfo() BLOCKED the event
  loop"*). A resolution that cannot block would be an async step in the FSM.
  Not urgent while nodes have a working `resolv.conf`.

## Auth

- **OIDC discovery requires `end_session_endpoint`.** `save_oidc_discovery`
  (`c_auth_bff.c`) and `c_task_authenticate` stop when it is absent. Auth0
  does not publish it (proprietary `/v2/logout`) and some Cognito setups omit
  it, so discovery fails there; the workaround is to set explicit
  `token_endpoint` + `end_session_endpoint`, which skips discovery. Kept as
  is; Authentik and Keycloak publish it. (Not live-tested beyond Keycloak: no
  tenants.)

## emailsender

- **A 4xx at MAIL FROM ("451 rate exceeded") costs a retry**, so a rate limit
  dead-letters the head in ~30 s, and the next ones while it lasts. By design.

## MQTT broker

- **`mqtt_broker` sets no `max_packet_size`:** the limit is then the one of MQTT, 256 MB (or the
  largest memory block of the yuno, if it is smaller), so a client with a session makes the
  broker hold a packet of that size per connection before `message_size_limit` is checked. Same family as the bytes held to be sent
  (`max_tx_bytes` of `C_TCP`). The case needs an authenticated client, or a gate with
  `allow_anonymous`, which must set `max_packet_size`. A bound in the broker's input config
  fixes it. Not done, by decision.

## Queues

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

## Events

- **A published kw's gbuffer is shared by every subscriber, read cursor
  included** (the design, unchanged): every action the kw passes through sees
  and can process it; one that consumes moves the cursor for the next, one
  that only looks does not. Written in `GOBJ.md` §8.13. C_IOGATE's "send to
  all" copies per channel because each channel's transport consumes.

## The uuid of a node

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

## Performance: studied, and left as it is

- **Design decisions of the audit of 7.33.0:**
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
- **The lazy unsubscribe of `C_TIMER`.** Declined 2026-12-05. A disarm
  stops the timer at once and withdraws its subscription to the yuno's tick
  at the next tick, and a re-arm before it reuses it: -11% instructions on
  `perf_ievent`. It changes what an operator sees: a disarmed timer in
  `__yuno__`'s subscriptions for a tick, and one tick received while stopped.
- **The longest turn of the loop, with its gclass.** Measured 2026-12-25: the
  clock in each turn costs from 1 to 1.6% of the raw loop
  (`perf_yev_ping_pong`). `loop_longest_delay_ms` of `C_YUNO` says how late a
  tick came, and it has no price.
- **A memory manager of its own in gbmem.** Discarded 2026-12-24, measured
  against the `malloc()` of glibc 2.43 with the benchmarks of 7.36.1:
    - The pools of yuneta V6 (blocks of 512 bytes): `perf_ievent` +12% of
      time, `perf_mqtt` +7%, the reads of a treedb x2.2 to x3, and 609 MB
      where glibc takes 65. They never join free blocks.
    - New pools (classes of 16 bytes): `perf_ievent` -7% and `perf_mqtt`
      -10%, but the reads of a treedb +32% to +42%.
    - The allocator takes 10% to 20% of the CPU time in the network
      benchmarks, so that is the most that any other one can give.
- **Slots for the first pairs inside a jansson object.** Discarded
  2026-10-24. It gives some 5% of `perf_ievent` (estimated), for some 320
  bytes more in every object, and a treedb holds hundreds of thousands of
  them. The first buckets of a table, or the first table of an array, inside
  their object: up to 8% more live memory and no gain in time.

## The agent

- **`activate-snap` and `deactivate-snap` restart a yuno whose launch changed.
  It does not read its new configuration while it runs** (discarded,
  2027-01-02). The yunos that did not change go on (7.28.11). What was
  measured in nine machines:
    - In a week, 580 yunos were restarted and 1626 went on. 579 of the 580
      had another binary, and no process can change its binary.
    - In all the releases that the agents keep, one to two months, 32 of some
      1,600 changes were of the configuration alone. 15 of them have a command
      that needs no restart today (`write-attr`, `reload-certs`, `add-jwk`,
      `create-user`).
    - A yuno that restarts runs again in 0.3 to 1 second, and the slowest in
      1.8.

  The cost: each gclass has to read its attributes again, and more than 500 of
  them are read only at the start. And a restart proves that the yuno starts
  with its new configuration. With no restart, a mistake in it waits for the
  next start, which nobody watches.

## Packages, CLI and GUI

- **The SDK is no snap and no flatpak.** Their confinement forbids
  `/yuneta`, io_uring, a program that starts yunos, and `/var/crash`. An OCI
  image can be the environment of a build for another distribution. Nobody
  needs it while every node is ours.
- **The `yunetas` CLI validates the target of its ssh tunnel and nothing
  else of that finding.** The rest of the patch (host key policy, the
  control socket) was left out, by decision.
- **The agent has no command that sets the copy of its own stores.** A person
  writes `copy_directory` and `copy_at` in `/yuneta/agent/yuneta_agent.json`
  and restarts the agent. The deploy center does not copy the stores of the
  agents (2026-12-27): a lost node is installed again and gets its realms from
  the deploy center.
- **gui_agent stays as it is** (2026-12-15). The GUI of the scenarios is in
  the deploy center.

## From the audit of 7.33.0 (2026-12)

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
      queues of a broker). With it on, the default, a broker holds two
      inotify instances per session with queues, and about 2,000 sessions
      spend `fs.inotify.max_user_instances` for every yuno of the node. The
      structural fix is one instance per loop in `fs_watcher`.
    - `C_IEVENT_CLI`: `refuse_server_requests`.
    - `C_AUTHZ`: `deny_wins`. `C_YUNO`: `enable_stats_authz`.
    - `C_AUTH_BFF`: `max_login_failures`, `idp_forward_client_address`.
    - emailsender: `attachments_dir`, `auth_requires_tls`.
- **The findings of the audit in `kernel/c/root-esp32` are not addressed**
  (six, out of scope by decision, and the report is kept outside this
  repository). Some files there are links to sources of `root-linux` and
  `gobj-c` and got those fixes. The port builds since 2027-01-02
  (`kernel/c/root-esp32/build_check`). It runs in QEMU
  (`yunos/esp32/sonda`). It was not run on a device.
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
- **`c_gss_udp_s_self_stop` phase 11 proves the result, not the order.** It
  shows that the datagram after a restart is heard. The guard
  `!gobj_is_running(udp_s)` of `ac_start_udp_server()` has no test: only a
  start that does not go through `mt_stop` reaches it, and no public call
  makes one. It stays as it is.
- **`C_GSS_UDP_S` makes a zeroed buffer of 4 KB per frame** (about 4,800 of
  the 10,700 instructions left of a datagram).
