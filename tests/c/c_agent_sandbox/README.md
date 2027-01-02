# c_agent_sandbox test

Runs the real agent (`yunos/c/yuno_agent/build/yuneta_agent`) and talks to
its `1991` as a peer, with frames written by hand (`client.py`).

The agent's `1991` and `1993` and its pid file are fixed in the binary, so it
cannot run beside the agent of the machine. `run_test.sh` runs it in
namespaces of its own (`unshare -rmn --pid --fork --mount-proc`): a tmpfs on
`/yuneta`, a `/etc/passwd` where uid 0 is `yuneta`, a loopback nobody else
sees, and `/proc` of its own processes only. It builds nothing: it takes the
agent of its build dir, `outputs/yunos/logcenter` and
`outputs/yunos/emailsender`, all built by `yunetas build`. It is skipped (exit 77, with the reason) when one of them is
missing, or the machine does not allow unprivileged namespaces, or `python3`
has no `websockets`.

## What it pins

1. A `write-tty` for a console that is not there, its kw with a gbuffer (a
   serialized `__gbuffer___`, which the gate makes a gbuffer of the kw): the
   agent answers `EV_TTY_CLOSE` and releases the gbuffer once. Up to 7.30.17
   it handed `json_incref(kw)` as the request of the answer, which releases
   it with `KW_DECREF`: one *"BAD gbuf_decref()"* per write.
2. `check-realm`, `dir-logs`, `dir-local-data` and `update-binary` of an id
   that is not there, with a gbuffer: the same double release, through
   `gobj_get_node()` (`C_NODE` releases its kw with `KW_DECREF`).
3. `list-yunos` and `command-yuno` with a gbuffer of 200 KB: the filter that
   `gobj_list_nodes()` releases with `JSON_DECREF` went in with
   `kw_incref()`, and every call leaked the gbuffer (18 blocks at the end of
   this test, up to 7.30.17).
4. A yuno installed and run by the agent (`logcenter`), then identity cards
   that the agent refuses, each naming a pid:
   - An unknown yuno, the pid of a decoy process: the decoy lives.
   - A second instance of the running yuno, the pid of a decoy: it lives.
   - A second instance of the running yuno, the pid of that yuno: killed (a
     process of its own).
   - An unknown yuno, pid `-1`: nothing is killed.

   Up to 7.30.17 the agent sent SIGKILL to the pid of every card it refused,
   whatever process that was. `-1` is every process of the user: the peer
   was killed too, and the test fails there.

   The yuno killed with SIGKILL stays down: a watcher does not relaunch a
   yuno killed that way (`ydaemon.c`), and the agent runs its enabled yunos
   only once, some 3 s after it starts (`timerStBoot`, 0.1 s in
   `agent.json`, and the test creates the yuno after that). A `run-yuno`
   runs it again, with a new pid. (Up to 7.30.26 the test expected a
   relaunch, and it passed only when that one run of the agent came after
   the kill: an `install-binary` of some 5 s came too late for it.)
5. `kill-yuno` of the running `logcenter` (run again, its new pid
   recorded): it ends. Then a second `logcenter`, registered and not
   run, and a card the agent ACCEPTS for it with `pid: -1` and
   `watcher_pid: -1`: neither is recorded (`yuno_pid` and `watcher_pid` stay
   0, one WARNING), and a `kill-yuno` of it is refused (no pid). Up to
   7.30.17 the agent recorded the card's pids, and that `kill-yuno` sent
   SIGQUIT to every process of the user (the peer dumped a core).

6. `trace-on-yuno` and `trace-off-yuno` of the relaunched `logcenter`:
   - Without `level`, or with `level=machine,no_such_level`: refused (-1),
     the global levels listed in the `data`, nothing set, `traced` false.
   - `level=machine,ev_kw`, then `level=commands` on the traced yuno: the
     yuno's `get-global-trace` (asked with `command-yuno`) says the three,
     and `traced` is true.
   - `trace-off-yuno`: `get-global-trace` says none, `traced` is false.

   Three times. Each answer of the yuno goes to the agent, which logs no
   *"a command of the agent to a yuno failed"*. Up to 7.30.21 the pair set
   the user levels of the yuno's root gobj, which has none: nothing was
   traced. Up to 7.30.18 the command named no gobj (the yuno answered
   *"gobj not found: ''"*), the answer of `trace-off-yuno` reached the peer
   as a second answer (its next question read it), and every call left the
   yunos it found in the agent (421 blocks at the end of this test).
7. A crash of the running `logcenter` (SIGSEGV, and the sandbox runs with
   `ulimit -c 0`, so no core reaches the host's `/var/crash`): its watcher
   relaunches it 2 s later, and a `run-yuno` asked 1 s after the crash
   launches nothing (*"alive but not connected to the agent: not launched
   again"*: the watcher is a process of the yuno). The relaunched one is
   registered with its new pid and the same watcher, and only two processes
   of it live. It is the order of events of a relaunch by the watcher that
   meets a launch by the agent. The agent log has no *"yuno ALREADY
   living"* for it (two in all, from the cards of 4).

   `check-yunos` (7.34.40+) gives the relaunched one the verdict
   `restarted`, with one restart (a new pid of the same launch), its release
   running and its start date read. With `since=` after the restart it is
   `ok`, with no open. A SIGKILL from outside makes the same watcher launch
   it again, and then it has two restarts.
8. `trace-on-yuno` and `trace-off-yuno` of a yuno not connected: the
   `logcenter` is run again and traced (`machine,ev_kw`), then killed.
   `trace-off-yuno` answers -1, *"…: yuno 1 not connected to the agent
   (stopped, starting or stopping): its trace not changed"*, and `traced`
   stays true. A `trace-on-yuno` of it is refused the same way. Run again,
   the yuno has its saved levels. `trace-off-yuno` then answers 0, `traced`
   is false and the yuno traces nothing. Up to 7.30.22 `trace-off-yuno` of
   the stopped yuno answered 0 and set `traced` false, and the yuno started
   again with `ev_kw` and `machine`.
9. `delete-yuno whole=1` removes the trace the yuno saved: an
   `emailsender` (`logcenter` fixes its `domain_dir` in its binary, so the
   agent does not know where it saves) traced with `machine`, its
   `data/C_YUNO-z-persistent-attrs.json` there. Killed, deleted whole: the
   file is gone. Created again with the same id and run: it traces nothing,
   `traced` false. Up to 7.30.22 the file stayed and the new yuno traced
   `machine`.
10. `delete-yuno yuno_release=<its only release>` takes the whole yuno, so
    it removes the saved trace too: the same `emailsender`, run and traced
    with `machine` again, killed, deleted by its only release (the answer
    is 0 and `list-yunos` shows no row): the file is gone. Created again
    with the same id and run, it traces nothing. Up to 7.30.23 only
    `whole=1` removed the file, and the new yuno traced `machine`.
11. A `run-yuno` that plays (`play=1`, the default) keeps its requester for
    the answer of the play, and that answer goes with the first open of
    that launch only. The `logcenter` does not play by itself (`must_play`
    false): a session runs it (answered), plays it with `play-yuno`
    (answered), and its watcher relaunches it after a SIGSEGV, which plays
    it (`must_play` is true now). The session gets no answer then. Nor does
    another session that took its channel when it left. Twice: the session
    stays, then it leaves. Up to 7.30.26 the relaunch answered that
    `run-yuno` again, to whoever held the channel then (with nobody, the
    yuno itself, whose link to the agent was cut by it).
12. A `run-yuno` of a yuno that plays by itself (`must_play` true, set by a
    `play-yuno`): the session that ran it gets the answer of the run and
    the answer of the play, once each. The watcher's relaunch after a
    SIGSEGV plays it again and answers nothing more. Then a session runs it
    and leaves before the yuno reaches the agent (the test holds the yuno's
    processes with SIGSTOP as they appear), another session takes its
    channel, and the yuno goes on (SIGCONT): the play is answered to nobody
    (the agent checks the session that holds the channel).
13. The certificate sync. In `agent.json`, `cert_sync_copy_cmd` writes down
    each run in `/yuneta/store/copy-runs` and exits with the code in
    `/yuneta/store/fake-copy-rc`, so the test chooses the exit code of the
    copy. With `/yuneta/store/fake-copy-touch` it also grows a `.crt` of
    the store. 75 is what `copy-certs.sh` exits with when another run holds
    its lock:
    - Two busy ticks give `busy`, `busy_ticks` 2 and no failure, and then a
      free one (0) gives `no-change`, with no INFO (a short streak).
    - Three busy ticks give the WARNING. A copy that fails (1) after them
      is `copy-script-failed` and keeps `busy_ticks` at 3, with no INFO. One
      more busy tick, then a free one: the INFO, once.
    - A busy tick with a `.crt` that changed is `reloaded`.
    - With `/yuneta/store/fake-copy-hang` the copy does not end. The agent
      kills it in `cert_sync_copy_timeout` (4 s in this test) with what it
      started, and the tick is `copy-script-failed`. Before, the agent waited
      for it with no limit.
    - Each `cert-sync-now` comment says the result of its tick.
    - `write-attr cert_sync_enabled=0` (a command of `__yuno__`) stops the
      sync: `cert-sync-now` runs no copy and says `nothing done,
      cert_sync_enabled is 0`, and `cert-sync-status` says `enabled`
      false. `=1` arms the timer again (the copy runs), and `write-attr
      cert_sync_interval_sec=60` arms it with that interval.
    - A `.crt` of the store that changes while the sync is off is
      `reloaded` at the first tick after `=1`, and one that changes
      between two ticks is `reloaded` at the tick after the `write-attr`
      of the interval: arming the timer again keeps the snapshot of the
      last tick.

    A busy run used to exit 0, and the agent said `no-change` for it. A
    `write-attr` of either attribute did nothing until the agent restarted.
    Up to 7.32.13 each `write-attr` took a new snapshot, and the two
    changes above were `no-change`, never reloaded.

14. The id of a yuno is a key of the whole node. A logcenter `g` of the realm
    `w.prod.test` holds the id `sandbox_g`. A `create-yuno` of that id with
    another realm and name (`v.prod.test`, `h`), and one with another name
    only, are refused (-1), and the answer names the realm, role and name of
    the yuno that holds the id. A new release of `g` (its configuration at
    version 2) is created, and the id then has two releases, both of
    `w.prod.test` and `g`. Up to 7.34.38 the first create was taken as a
    release of the id (`7.34.38-2`, of `v.prod.test` and `h`, the highest
    one), and the real new release of `g` failed with *"Node already
    exists"*.

15. The sha256 of a binary (7.34.40+). Before any job, `check-binaries-status`
    is refused. `install-binary` of the `logcenter` recorded the sha256 of
    the bytes sent. `check-binaries id=logcenter` hashes the file again in a
    job, more than one turn of 4 MB, and ends `done` and `all_equal`, with
    the hash of the bytes sent. The file is then replaced on disk with other
    bytes (a rename, so the running yuno keeps its own), and a second job
    says `differ`, with the hash of the new bytes. The file is put back. A
    `check-binaries` of a role that is not installed is refused.
16. The highest version stays the newest record of its id (7.34.43+). A
    `create-config` of `logcenter.k` at version 2 writes nothing more. One
    at the lower version 1 writes version 2 again, and its answer says
    *"Version 2 written again"*. After the reload of `deactivate-snap`,
    `list-configs id=logcenter.k` gives version 2. Up to 7.34.42 it gave 1,
    the version written last.
17. A delete that a snap stops (after 7.34.43). After `shoot-snap
    sandbox17`, `delete-config id=logcenter.k` is refused with the cause
    *"Cannot delete 'logcenter.k' of topic 'configurations': a snapshot still
    holds it"*. `run_test.sh` counts the line in the log of the agent: one
    WARNING and no ERROR. Up to 7.34.43 it was an ERROR with a stack.
18. The ports of a realm (7.34.45+). `create-realm` refuses a `range_ports`
    whose first port is above its last, and keeps a good one, which
    `list-realms` gives. The public service of an `emailsender` of that
    realm takes the first port of the range. `update-realm range_ports=[]`
    clears it. `update-realm` and `update-public-service` with no `id` are
    refused and change nothing. Up to 7.34.57 they changed every realm, and
    every public service. `list-listening-ports all=1` gives the 1991 of the agent,
    which no yuno holds. A binary of the test (a script) has a public service
    with a backtick in its name, and `list-public-services` gives its
    description and schema. Up to 7.34.57 they were empty.
19. The grant of a role of a leaf follows the binary (7.34.46+). The
    sandbox seeds the roles of the binary (`Authz.initial_load` in
    `agent.json`). The test cuts the stored `agent-read` down to `help` with
    `command-agent service=treedb_authzs command=update-node`, and gives
    the realm of 18 the range `[[12300, 12301]]`. `run_test.sh` then
    restarts the agent on the same store and runs `client.py
    --after-restart`. `agent-read` grants the commands of the binary
    again, `list-listening-ports` included, and `list-realms` gives the
    range that the agent kept on disk. The restarted agent logs one INFO
    *"The grant of a role of a leaf written from the binary"* for
    `agent-read`, and the first start logs none. Up to 7.34.45 the role
    kept `help` only. The same with `agent-deploy-configs-store`, a child
    role that names commands: the test cuts it down to `create`.
20. `can-execute` with the gate of the commands off (7.42.3+): the answer
    says that the gate is off, `true` for `kill-yuno` and `known: false`
    for a command that the agent has not.
21. `delete-realm` removes the directory of the realm (7.42.4+), and keeps
    one that another realm has or that is not in `/yuneta/realms`.
22. A delete of a record made after a snap, with the snap active, is refused
    and the answer names the snap.
23. The names and the columns of the agent (7.45.0+). `create-realm` and
    `create-yuno` refuse a name that is not one file name: `../../t`, `..`,
    `a/b`, a quote, a line break. A `create-yuno` that says `yuno_running`,
    `yuno_playing`, `yuno_pid`, `watcher_pid` and `_channel_gobj` creates the
    yuno with none of them. Up to 7.44.5 the realms were created, and
    `list-yunos` answered what the client had said.
24. The public services of a deleted yuno (7.45.0+). In a realm with a range
    of two ports, a yuno with a public service is created and deleted three
    times (with `whole=1` and with its only release): it has the first port
    each time, and its public service goes with it. Up to 7.44.5 the third
    `create-yuno` was refused with *"no free port"*. A public service that a
    snap holds stays, and the answer of `delete-yuno` says it.
25. The yunos created after a snap (7.45.0+). `list-yunos-out-of-snap` lists
    them, also with the snap active. `delete-yuno out_of_snap=<snap>` deletes
    them, each one whole. It deletes none when one of them runs, when a snap
    is active, when the snap is not there, and when another selector
    (`id`, `realm_id`) goes with it. One that a later snap holds stays, and
    goes with `force=1`. The yunos of the snap stay.
26. A name of release that does not fit (after 7.48.1). With a configuration
    whose version is 250 characters long, `create-yuno` is refused with
    *"release name too long"*, and no yuno is stored.

Two waits are the design's, not a clock: `kill-yuno` answers once the yuno
left the agent, and its watcher ends right after it (its child ended with
0). Until then a `run-yuno` is refused (*"alive but not connected to the
agent: not launched again"*), as it must be while a process of the yuno
lives. So every kill waits until the yuno and its watcher are gone.
`trace-on-yuno` answers once it sent the order, and the yuno saves its trace
when it takes it: the test waits for the file (up to 10 s).

The test does not have a process of another user (the sandbox maps one uid
only), so it cannot show that `find_living_yuno_pids()` skips one: it shows
that the agent still takes its own processes (the card with the yuno's own
pid is killed, `kill-yuno` ends the yuno).

At the end the agent is stopped in order (SIGINT) and its log must have no
*"BAD gbuf_decref()"*, no *"system memory not free"* (the gbmem audit of
`CONFIG_DEBUG_TRACK_MEMORY`), three WARNINGs *"identity card refused: its pid
is not a process of that yuno, not killed"*, one *"identity card accepted:
its pid is not a process of that yuno, not recorded"*, two *"yuno
ALREADY living, killing new yuno"* (the second cards of 4), and from 13 one
WARNING *"cert-sync: the copy command found its lock taken at several ticks
in a row"* (at the third busy tick, not at each), one INFO *"cert-sync: the
lock of the copy command is free again"*, two WARNINGs *"cert-sync copy
command FAILED"* (the exits 1 only: a busy run is not a failure), three
INFOs *"cert-sync timer armed"* (the start and two `write-attr`), one INFO
*"cert-sync disabled: timer stopped"*, and no *"cannot read the store of
certificates"*. The restarted agent of 19 also ends in order, with no
*"BAD gbuf_decref()"* and no *"system memory not free"*.

## Run

```bash
ctest -R test_c_agent_sandbox --output-on-failure --test-dir build
```
