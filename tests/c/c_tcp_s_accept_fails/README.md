# c_tcp_s_accept_fails test

An accept of `C_TCP_S` that fails does not close the port of a running yuno.

With `child_tree_filter` (the legacy method) the server holds the only accept
of its port. When that accept fails by itself (`EMFILE`, `ENFILE`, `ENOBUFS`,
`ENOMEM`), the server keeps its socket, says it with ONE ERROR, and starts the
accept again from 1 s, the wait doubling up to 60 s. One INFO when a
connection is accepted again. Up to 7.33.0 the failure was taken for the end
of a stop: the socket closed, `ST_STOPPED`, nothing said, nothing tried.

How the accept is made to fail: `main()` sets the limit of open files to 256,
soft and hard (`C_YUNO` raises the soft limit to the hard one), and the test
opens `/dev/null` until no number is left. The accept already waits in the
kernel and asks for its socket number when a connection comes, so the peer, a
raw socket made before, connects after. The yuno's tick is 50 ms and its
`timeout_stats` is 0 (the periodic stats open files of `/proc`).

From the failure, on `127.0.0.1:7895`:

1. 0 ms: the accept fails. ERROR *"Accept failed: not accepting, trying
   again"* (`errno` 24). The listener has `exitOnError` `-1`, the default, and
   the yuno does not exit.
2. 300 ms: the server is in `ST_IDLE`, `listening` false, `tconnxs` 0.
3. 1000 ms: its retry fails too, and says nothing.
4. 2000 ms: the test closes its files.
5. 2500 ms: still nobody accepted: the second wait is 2 s.
6. 3000 ms: the retry accepts the peer, which waited in the backlog. INFO
   *"Accepting again after a failed accept"*.
7. 4000 ms: `listening` true, `tconnxs` 1, `connxs` 1. The test takes every
   file again and connects a second peer: the accept fails, and it is
   another failure, so the ERROR is said again.
8. 4300 ms: `listening` false. The test stops the server while its accept
   waits for the retry: `ST_STOPPED` at once, nothing said, and no memory
   left at the end.

The captured log is checked in strict order: ERROR, INFO, ERROR.

No phase is nearer than 500 ms to a retry of the server, and the test runs
alone under `ctest -j` (`RUN_SERIAL`).

Run it:

```bash
ctest -R test_c_tcp_s_accept_fails --output-on-failure --test-dir build
```
