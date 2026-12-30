# c_gss_udp_s_self_stop test

Tests `C_GSS_UDP_S` (`kernel/c/root-linux/src/c_gss_udp_s.c`) when its
`C_UDP_S` stops by itself.

A driver gclass (`C_TEST_GSS_SELF_STOP`) creates a `C_GSS_UDP_S` child on
`udp://127.0.0.1:24296` (`timeout_base` 1 s, `disable_end_of_frame`, so each
datagram comes in the gbuffer `C_UDP_S` read it into, and `"exitOnError": 0`,
passed to its `C_UDP_S`: a listen that fails does not end the yuno) and a
plain UDP socket, the peer:

- At its create, a second `C_GSS_UDP_S` with `timeout_base` 0: refused with a
  warning (*"timeout_base <= 0 would arm no timer ..."*), and the attribute
  reads the default `5000`.
0. The `C_UDP_S`'s `rx_buffer_size` goes down to `0` and the peer sends
   `one`. The host keeps that gbuffer and, in the same stack, sends `early`
   (a send in flight) and posts itself an event. The next read needs a new
   gbuffer, of 0 bytes: it cannot start, and `C_UDP_S` stops by itself, in
   `ST_WAIT_STOPPED` until `early` completes. The posted event comes first:
   the host sends `wait` to a `C_UDP_S` still stopping, refused with ONE
   warning (*"EV_SEND_MESSAGE while the UDP server is stopped, dropped"*).
   Then `EV_STOPPED`: *"UDP server stopped by itself, it is started again
   after a backoff"*.
1. The host sends `lost`: refused, no second warning.
2. After `timeout_base` the `C_UDP_S` is started again (*"UDP server started
   again"*). The peer sends `two`, and the host must get it.
3. The host sends `back`. The peer must get `early` and `back`, nothing else.
4. The `C_UDP_S` stops by itself again (`three` kept), within a minute of its
   restart: the backoff doubles to 2 s. It must still be down 1.3 s after
   that stop. Its port is then taken by another socket. At 2.3 s the restart
   has started it and its listen failed: ONE ERROR (*"yev_create_accept_event()
   FAILED"*), and no *"UDP server started again"* (up to 7.30.18 it was said
   anyway). The host's `down` (while it is down) and `deaf` (while it does
   not listen) are refused, ONE warning for both. The port is freed, and at
   its own try the `C_UDP_S` listens (*"Listening again after a failed
   listen"*). The host's `heard` goes out with the INFO *"UDP server
   listening again, sends refused while it was not"*, `tx_dropped` 2, and the
   peer gets `heard`. Up to 7.30.19 nobody said that count: it went into the
   count of the stop in case 6 (3 instead of 1), and the send refused in
   case 5 wrote no warning.
5. Then it is stopped from outside (`gobj_stop()` of the `C_UDP_S`): *"UDP
   server stopped from outside, it is not started again"*, a send meanwhile
   refused with one warning, and 1.2 s later it is still down.
6. The `C_GSS_UDP_S` is stopped and started again, as logcenter's pause and
   play do: at its stop it says the sends refused since (*"UDP server stops
   with sends refused while it was stopped"*), its start finds its timers
   stopped (no *"GObj ALREADY RUNNING"*), and the peer's `four` is heard.
7. The `C_GSS_UDP_S` is stopped and started again in the SAME turn, its
   `C_UDP_S` with its read in flight (still stopping when the start comes):
   it starts the `C_UDP_S` when that stop ends (*"UDP server started
   again"*), and the peer's `five` is heard. Up to 7.25.20 that start found
   the `C_UDP_S` still holding its socket (*"yev_server_udp ALREADY
   exists"*).
8. The same again. The `C_UDP_S` says `EV_STOPPED` to the test
   first (the `C_GSS_UDP_S` subscribed again after it), which posts itself a
   restart, then to the `C_GSS_UDP_S`, which posts itself the start it
   waited for. Then the posted restart stops and starts the `C_GSS_UDP_S`: that
   start starts the `C_UDP_S` at once, and the posted start, delivered after
   it, must do nothing (it restarted the live `C_UDP_S`). The peer's `six` is
   heard. Nothing is stopped or started inside the publish of the
   `C_UDP_S`.
9. Another `C_GSS_UDP_S`, on `udp://127.0.0.1:24298`, with frames that a NUL
   ends. The host stops and starts it INSIDE its own events, and each stop
   frees the peers. In the `EV_ON_OPEN` of a peer: its `lost` does not come.
   In the `EV_ON_MESSAGE` of `first`: the `second` frame of that datagram
   does not come. In the `EV_ON_CLOSE` of a peer that said nothing for a
   second. Then the peer's `fifth` is heard. Up to 7.44.5 it went on with the
   peer that the stop freed, and the test aborted.

Up to 7.25.20 `C_GSS_UDP_S` took that `EV_STOPPED` with no action: `lost` and
`back` each logged *"Event NOT DEFINED in state"* (from `C_UDP_S` in
`ST_STOPPED`), and the host never got `two`. The cases above also check that a
send to a `C_UDP_S` still stopping is refused, not sent (*"Event NOT DEFINED
in state"*), that a self-stop that occurs again is restarted with a growing
backoff and not at every tick, that a `C_UDP_S` stopped from outside is not
restarted, and that a `timeout_base` of 0 is refused (it armed no timer: no
peer forgotten, no restart).

## Run

```bash
ctest -R test_c_gss_udp_s_self_stop --output-on-failure --test-dir build
```
