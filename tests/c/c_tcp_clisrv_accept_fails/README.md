# c_tcp_clisrv_accept_fails test

The accept of a clisrv that fails is said by its `C_TCP_S` and started again.

With the new method of `C_TCP_S` (no `child_tree_filter`) each channel's
`C_TCP`, its clisrv, holds an accept of its own on the socket of the server.
When one fails by itself (`EMFILE`, `ENFILE`, `ENOBUFS`, `ENOMEM`), the clisrv
stays running in `ST_DISCONNECTED` and tells its server (`EV_ACCEPT_FAILED`).
The server says it with ONE ERROR whatever the number of clisrvs that failed,
and starts their accepts again (`EV_ACCEPT_AGAIN`, sent to every clisrv that
waits for a connection) from 1 s, the wait doubling up to 60 s. One INFO at
the first connection one of them takes after that (`EV_ACCEPT_RECOVERED`).
Up to 7.33.0 the failure was only traced and nothing started the accept
again: the channel never accepted again, and each connection that came while
no file was free took one more channel from the server, with `listening`
true.

`test_c_tcp_s_accept_fails` is the same test for a server with
`child_tree_filter`, and says how the accepts are made to fail (the limit of
open files set by `main()`, `/dev/null` opened until no number is left, raw
peers made before). The yuno's tick is 50 ms and its `timeout_stats` is 0.

An accept that waits takes nothing from the backlog by itself: the kernel
wakes ONE of them when a connection arrives, the one that waited longest. An
accept that is started takes what the backlog holds.

Four channels, on `127.0.0.1:7904`, and three failures.

The first, two accepts at once. From the failure:

1. 0 ms: two peers connect with no file free: two clisrvs fail, the others
   still wait. ONE ERROR, *"Accept failed: not accepting, trying again"*
   (`errno` 24).
2. 300 ms: the server is in `ST_IDLE`, `listening` false, `connxs` 0.
3. 1000 ms: the two accepts started again fail too, and nothing is said.
4. 2000 ms: the test closes its files.
5. 2500 ms: still nobody accepted: the second wait is 2 s.
6. 3000 ms: the two accepts started again take the two peers, which waited
   in the backlog. ONE INFO, *"Accepting again after a failed accept"*.
7. 4000 ms: `listening` true, `connxs` 2, `tconnxs` 2.

The second, where the recovery comes from a clisrv that never failed. The
test takes every file again and connects a third peer. From that failure:

1. 0 ms: the accept of a third clisrv fails: the ERROR again.
2. 300 ms: `listening` false. The test closes its files and the first peer:
   its clisrv starts its accept by itself and takes the third peer from the
   backlog.
3. 500 ms: `connxs` 2, `tconnxs` 3, and `listening` still false: a
   connection accepted before the retry is not the recovery.
4. 1000 ms: the accept that failed is started again, with nobody in the
   backlog. It waits behind the accept of the fourth clisrv.
5. 1500 ms: `listening` still false. A fourth peer connects, and the fourth
   clisrv takes it: the INFO.
6. 1800 ms: `listening` true, `connxs` 3, `tconnxs` 4.

The third: the test takes every file again and connects a fifth peer, which
fails the accept of the only clisrv that waits: the ERROR again. 300 ms later
`listening` is false, and the test stops the server while that accept waits
for its retry: nothing said, and no memory left at the end.

The captured log is checked in strict order: ERROR, INFO, ERROR, INFO, ERROR.

No phase is nearer than 500 ms to a retry of the server, and the test runs
alone under `ctest -j` (`RUN_SERIAL`).

Run it:

```bash
ctest -R test_c_tcp_clisrv_accept_fails --output-on-failure --test-dir build
```
