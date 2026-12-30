# c_ievent_cli_peer_faults test

Tests what `C_IEVENT_CLI` (`kernel/c/root-linux/src/c_ievent_cli.c`) does with
the faults of the server it is connected to.

One yuno holds both sides: a real `C_IEVENT_CLI` (over `C_IOGATE` ->
`C_CHANNEL` -> `C_WEBSOCKET` -> `C_TCP`) and a raw websocket server on
`ws://127.0.0.1:7887` (`C_IOGATE` -> `C_TCP_S`, channels of `C_WEBSOCKET` ->
`C_TCP`, no `C_IEVENT_SRV`) whose frames the test writes by hand, as a server
that is not a yuno, or a broken one, does. Each identity card of the client
is answered with the next fault. The client closes the channel, connects
again and sends its card again:

0. The card refused: `EV_IDENTITY_CARD_ACK` with `result` -1 and a `comment`
   (what a control center answers to a node whose key is not accepted). The
   client publishes `EV_ON_ID_NAK` with it, and its warning is *"EV_ON_OPEN_ERROR:
   the remote yuno REFUSED this one, the reason in 'refusal'"*, the reason
   (capped at 256 bytes) in `refusal`. Up to 7.31.7 it was the bare
   *"cannot open connection"*, which sends the reader to the network.
1. A session event (`EV_MT_STATS`) before the session.
2. `EV_IDENTITY_CARD_ACK`, then a frame for another `dst_role`.
3. The ACK, then a frame for another `dst_yuno`.
4. The ACK, then a subscription (`__subscribing__`).
5. The ACK, then an unsubscription (`__unsubscribing__`).
6. The ACK: the session opens. Then, in it, `EV_ON_OPEN` and `EV_ON_CLOSE`
   (events of the transport itself, which `C_PROT_HTTP_SR` declares public),
   the ACK again, an `EV_MT_STATS` and an `EV_MT_COMMAND` whose `service` is
   no service, and `EV_TREEDB_NODE_UPDATED` five times: with a
   `dst_service` that is no service, with the test's own service (which does
   not have it as public), with the client's own name (the service its
   identity card gives, where a server addresses what it sends on its own),
   with that name in capitals, and with no `dst_service`. The first three are
   refused (one warning each, the channel stays, the app hears nothing). The
   two requests are answered with an error (*"Service not found"*, one warning
   each, and the raw server, which declares no answer public, says *"Frame of an
   event that is not public, refused"* of each answer). Of the last five, the
   first two are dropped with one warning each (*"service of the event not
   found, event dropped"*, *"event not public in its service, event
   dropped"*, and up to 7.26.9 both were published) and the other three,
   addressed to the client itself, are published: they are the only ones
   heard, in order, and the last ends the test. Before that last one come
   three `EV_TREEDB_NODE_CREATED` with no `dst_service`. The app is subscribed
   to all the events of the client and does not declare this one, so the client
   drops the three. The first gives one warning (*"event of the server the yuno
   does not take now, dropped"*). The stop says the other two in one INFO
   (`not_said` 2). Up to 7.44.5 each one was an *"Event NOT DEFINED in state"*,
   an error with a stack, in the app.

When the first session opens, the test subscribes to all the events of the
client and to its `EV_ON_OPEN`, and unsubscribes. Both subscriptions stay, and
the server hears nothing of them. Up to 7.44.5 the first one was refused and the
second one went to the server.

The test is built twice. In `test_c_ievent_cli_peer_faults` the client is a
service. In `test_c_ievent_cli_peer_faults_child` (`CLI_AS_CHILD`, port 7888)
it is a child of the tester with no `as_service`, so `gobj_find_service()`
does not find its own name and the client compares the name itself,
case-blind as the service lookup is. A case-sensitive comparison drops the
name in capitals in the child only (*"service of the event not found"*), and
without the comparison the child drops both frames addressed to it.

The names the server writes (`dst_role`, `dst_yuno`, `dst_service`, the
`service` of a request) carry a credential (`password=...`, `token=...`). Each fault is the server's, so it is
ONE warning (`MSGSET_PROTOCOL`, no stack), its names masked and capped, and no
credential reaches the log (`main.c` counts the lines of each, their priority,
and looks for the credentials in every line). A fault before the session also
gives the client's own warning, *"EV_ON_OPEN_ERROR: cannot open connection"*.

The faults of cases 1, 2 and 3 are also traced (`trace_inter_event()`, a
DEBUG line with the frame's routing, masked), traces on or off. Each such
line carries its `msg`. Up to 7.30.14 that `msg` was a prefix the client
filled only when its traces were on: bytes of the stack, which the log
dropped as not text (the line had no `msg`) or wrote as they were.

Up to 7.26.9 each fault was an error with the names in clear (the `service`
of a request, a warning in clear). Both
subscriptions said *"subscription event ignored"*. And the session event
before the session went to `mt_inject_event()` (*"Not in session"*, an error)
before its own error.

## Run

```bash
ctest -R test_c_ievent_cli_peer_faults --output-on-failure --test-dir build   # both binaries
```
