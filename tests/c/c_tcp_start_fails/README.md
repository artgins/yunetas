# c_tcp_start_fails test

A read or an accept of a `C_TCP` that does not start.

`yev_start_event()` answers `-1` when the event was not submitted (no memory
to keep its submission, no buffer to read into), with its own ERROR. A read
believed started that is not never completes: nothing more comes from the
peer, not even the end of the connection. An accept believed started that is
not never takes a connection. `C_TCP` checked the `-1` of a write (`c_tcp`,
`test5`) and of a connect. Up to 7.33.0 the others were ignored: the
connection stayed up and deaf, and the channel of the clisrv never accepted
again.

The test makes the next start of one type of event of a `C_TCP` fail:
`yev_start_event()` is wrapped at link time (`-Wl,--wrap=yev_start_event`),
and the wrap answers `-1` and says nothing, so every ERROR of the run is
`C_TCP`'s or its server's.

A `C_TCP_S` of the new method on `127.0.0.1:24331` with ONE channel
(`C_CHANNEL` -> `C_PROT_TCP4H` -> `C_TCP`, its clisrv), raw sockets of the
test as peers, and a `C_TCP` client that is a child of the driver. Each step
waits for what it checks, at most 5 s:

1. The accept of the clisrv does not start at its start: the server says it
   (ONE ERROR, *"Accept failed: not accepting, trying again"*, `errno` 12)
   and starts it again 1 s later. The peer that waited in the backlog is
   accepted: ONE INFO, *"Accepting again after a failed accept"*.
2. The read does not start at a connection: ONE ERROR, *"Cannot start the
   read: the connection is dropped"*, the peer reads the end of the
   connection, no `EV_ON_OPEN` was published for it, and the clisrv accepts
   again.
3. The read does not start again after a read (the peer sent 2 bytes): the
   ERROR, `EV_ON_CLOSE`, the peer reads the end of the connection, and
   `disconnect_cause` is *"Cannot start the read"*.
4. The accept does not start at the end of a connection: the server says it
   (`listening` false) and starts it again, as in 1.
5. The read does not start when the host resumes the reading it paused
   (`rx_paused`): as in 3.
6. The read of the client does not start at its connection: the ERROR, no
   `EV_CONNECTED` (the clisrv took the connection and sees it end), and the
   client connects again 100 ms later (`timeout_between_connections`):
   `EV_CONNECTED`. Stopped, it publishes `EV_DISCONNECTED` and `EV_STOPPED`,
   once each.

Before the fix the test stops at its step 1, at the deadline. With only one
of the five starts left unchecked, it stops at the step of that start.

`test_c_tcp_start_fails_legacy` is the same test, built with
`LEGACY_METHOD`, for a server with `child_tree_filter` on `127.0.0.1:24332`:
the server accepts by itself and starts the `C_TCP` of a free channel at each
connection, which connects in its `mt_start` and stops itself at the end of
the connection. A clisrv has no accept there, so the steps 1 and 4 only
connect the peer the next step needs, and in the step 2 the clisrv ends
inside its own start.

`test_c_tcp_start_fails_tls` (`src/c_test_tcps_start_fails.c`) is the test of
the reads of a TLS connection, on `127.0.0.1:24333`. The read of its start comes
before the handshake, and each flight of the handshake starts it again. A
TLS client that connects again 100 ms after its connection ends is the peer.
Six cases, one after another:

| Case | The read that does not start |
|---|---|
| 1 | of the clisrv, at its connection |
| 2 | of the clisrv, in the handshake |
| 3 | of the client, at its connection |
| 4 | of the client, in the handshake |
| 5 | of the clisrv, in session, after a message |
| 6 | of the clisrv, in session, when its host resumes the reading (`rx_paused`) |

Each case has ONE ERROR, the connection ends for the two sides, and the client
connects again, with its handshake done. Each `EV_ON_OPEN` has its
`EV_ON_CLOSE`, and each `EV_CONNECTED` its `EV_DISCONNECTED`. If `C_TCP` ignores
the `-1`, the test stops at the case 1 (the start of the connection) or 2 (any
other start). `test_c_tcp_start_fails_tls_mbedtls` (port 24334) is the same test
on mbedTLS, when the two backends are built.

## Run

```bash
ctest -R test_c_tcp_start_fails --output-on-failure --test-dir build
```
