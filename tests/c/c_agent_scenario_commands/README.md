# c_agent_scenario_commands test

Runs the real agent (`yunos/c/yuno_agent/build/yuneta_agent`) in the
sandbox of `c_agent_sandbox`: namespaces of its own, a tmpfs on `/yuneta`,
an `/etc/passwd` where uid 0 is `yuneta`, and a loopback that nobody else
sees. Its memory is bounded (`ulimit -v 4000000`, none for an agent built
with ASan) and it makes no core. `outputs/yunos/logcenter` is the yuno of a
test, in the realm `w.prod.test` (owner `t`). The tr2check of this checkout
(`utils/c/tr2check/build/tr2check`) goes in the `/yuneta/bin` of the
sandbox. A websocket client written by hand (`client.py`) drives the
commands that a scenario of a load test uses.

## What it pins

1. `watch-yuno-stats ids=<id> period=1000 node=1`: each period brings a
   reading of the kind `node` (`cpus`, `cpu_percent` from the second one,
   the memory, the disks, the filesystem of `/yuneta/store`) and one of the
   kind `proc` of the yuno (its pid, `cpu_percent` from the second one,
   `rss_kb`, `write_bytes`). The readings of the yuno still come. A watch
   without `node=1` gets no `node` and no `proc` reading. A watch that joins
   0.6 s after a period gets the last readings of that period, three times of
   three (7.34.57 took a new sample for it, and moved the rates of the others).
2. `crash-yuno` is refused with no `id` (`no-id`), with `signal=TERM`
   (`bad-signal`) and for a yuno that is not there (`not-found`). With
   `signal=SEGV` the process of the yuno ends, the answer says that its
   watcher launches it again, and the yuno runs again with a new pid.
3. `check-store` is refused for a path that is not there (`not-found`), one
   level only (`bad-path`), a directory that is no topic (`not-a-topic`) and
   `seq_scope=nope` (`bad-option`). It checks a topic of the agent's own
   treedb, by a relative path and by an absolute one: `check-store-status`
   says `running`, then `done` with the result of tr2check. A job that is
   no number is refused (`bad-job`), and one that is not there too
   (`not-found`).
4. `delete-store` is refused for `testdb` (one level only), `testdb/../certs`
   and a path through a symbolic link (`bad-path`), for `certs/private` and
   `certs/t/w.prod.test` (`reserved`), for `other/x/w.prod.test`, whose
   realm is not in its place (`no-owner`), and for the store of the realm
   while its yuno runs
   (`owner-running`). After a `kill-yuno`, it is refused while the client
   has a file open in it (`open-files`, naming the process). With the file
   closed, the store is deleted: gone at once, its files removed in the
   background. Asked again, it is not there: nothing to delete. The queue
   `queues/q1/logcenter^x-0` is the yuno's, and is deleted by its absolute
   path.

Then the agent is stopped in order (SIGINT). It must end with 0, with no
*"system memory not free"* and no *"Event NOT DEFINED in state"*, and its log
must say each command once: one crash, two deletes, two checks. About 25 s.
Skipped (77) without the binaries, `ip`, python `websockets` or unprivileged
namespaces.
