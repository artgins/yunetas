# c_ievent_srv_peer_subs test

Tests what a remote peer can put in a subscription, and what it can hold,
through `C_IEVENT_SRV` (SDK 7.25.5).

One yuno holds both sides: a `C_IEVENT_SRV` gate on `ws://127.0.0.1:7795`
whose channels allow `max_subscriptions` 4 and `max_subscription_size` 512,
a `publisher` service, two local subscribers (`strip` and `local`, of the
gclass `C_TEST_PEER_SINK`) and two `C_IEVENT_CLI`: `alice`, whose frames the
test writes by hand, as a hostile peer does, and `bob`, a plain client.

1. The subscribers of `EV_TEST_FEED`, in this order: `strip` (local, with a
   `__local__` that removes `secret` and a `__global__` that adds `sink`),
   `alice` (a `__global__` with `topic_name: users`, a forged `node`,
   `__md_iev__` and `__service__`, a `__local__` with `secret`, and a stray
   key), `bob` (a `__filter__` on `topic_name: devices` and a `__global__`
   with `tag`) and `local` (plain). `alice` also subscribes `EV_TEST_OPEN`
   with a `__global__` holding `gbuffer: 1`. The publisher publishes
   `{topic_name: devices, node: dev1, secret}`:
   - `bob` and `local` get the event whole, `bob` with his `tag`, `local`
     with no `__md_iev__`.
   - `strip` gets it without `secret`.
   - `alice` gets her own `topic_name`, and the `secret` (a peer cannot
     remove keys).
   - The publisher's kw is not changed.
   - The keys that `alice` cannot set are logged ONCE.

   Up to 7.25.4 the publish shared one kw: `bob` got nothing (alice's
   `topic_name` failed his filter), `local` got the forgery without the
   secret and alice's `__md_iev__`, and the publisher's kw was changed.
2. `alice` holds 3 subscriptions (the third, `EV_TEST_BIN`, below) and asks
   4 more: 1 is accepted, 3 refused (`max_subscriptions`, logged once). 2 with a `__filter__` over 512 bytes
   are refused (logged once). 5 withdrawals of nothing, each with a 2 KB
   key, are ONE warning, capped (`main.c` counts the lines and measures
   them). 3 subscriptions of `EV_TEST_SECRET`, which only `bob` can read,
   are ONE warning (*"No permission to subscribe event"*: the peer asks for
   it, and `main.c` checks its priority. Up to 7.30.15 it was an error).
3. `bob` withdraws his subscription with its `__global__`, as
   `C_IEVENT_CLI` does it: it goes. Up to 7.25.4 the server compared it with
   the `__global__` it had stored, which carries its own back-metadata, and
   the subscription stayed until the channel closed.
3c. `EV_TEST_BIN` carries a gbuffer to two remote subscribers (`alice`,
   `bob`: each subscription gets a `kw_twin()` of the kw, sharing the
   gbuffer, which the gate serializes and releases) and one local (`local`,
   the kw itself). Each gets the bytes, and when the publish returns the
   gbuffer holds only the publisher's own reference: no twin releases it
   twice, none keeps it.
4. `alice` sends a command, a stats request and an event (and one more
   subscription), each with a `__username__` of her own (`admin`, `bob`) and,
   in the routing stack, a forged `__username__`, `input_channel` and
   `input_service`. The service gets the gate's values, never hers. Up to
   7.25.4 `kw_set_dict_value()` kept a key that was already there, so the
   peer's `__username__` reached the command, the stats and the event, and
   the authz of `command_parser` reads that key (fixed in `kwid.c` by
   fdf138144, and this test holds it).
5. The publisher publishes `EV_TEST_OPEN`: `alice`'s subscription without a
   filter gets it, without `gbuffer`. Up to 7.25.4 the gate took her integer
   for a gbuffer when it serialized the event back to her, and the yuno
   crashed.

6. What the gate keeps to route the events back: `alice`'s `EV_TEST_OPEN`
   frame carries a 4 KB key of her own in `__md_iev__`, and the stored
   subscription holds only the reversed hop of her frame (up to 7.25.4 the
   whole `__md_iev__`, unmeasured). A subscription whose routing (a 1 KB
   `host`) is over the 512 bytes is refused, logged once. And after an
   `EV_TEST_OPEN` is published to her, the routing stored is as it was: the
   gate writes the message type in a copy of its top level.
7. `alice` repeats her `EV_TEST_BIN` subscription 3 times: it is kept as it
   is (the publisher's `mt_subscription_added` is not called again), one
   warning. Up to 7.25.4 each repeat was deleted and made again, with a
   warning carrying a stack trace and the whole kw.
8. `alice` sends 3 commands to `tester`, a service her channel cannot
   reach: 3 negative answers, one warning, capped. She sends 2 commands that name
   no command: 2 negative answers, one warning. She also sends a command routed to her
   own service whose `service` is `__yuno__`: a negative answer, and no
   warning more (the same kind, capped). Up to 7.30.14 that command reached
   `__yuno__`: its `help`, and `write-attr`, `shutdown`, ... Then a frame with no
   `__md_iev__` (50 KB): one warning, capped, and her channel is closed. Up
   to 7.25.4 each such frame logged an error with a stack trace and the
   whole kw, and the frame without routing was processed.

9. The transport of `bob`'s channel says `EV_ON_OPEN` to its gate in the
   session: an event of the gate's own tree that its FSM does not take there
   is ONE error (*"Event of the gate's own tree not taken in this state, not
   sent to the peer"*), and `bob` gets nothing. Up to 7.30.14 every such event
   went to the peer as a frame (the `EV_TIMEOUT` of a card refused in a
   session did).
10. The server sends `bob` (an anonymous yuno: no `yuno_name`) two events of
   its own, `EV_TEST_OPEN`, through the `C_IEVENT_SRV` of his channel, as an
   app does: with no `__service__` the gate addresses it to the service of his
   identity card, his transport, which publishes it to its subscribers (the
   `tester`, which is not that service). With `__service__: tester` it goes to
   `tester` by name. Each arrives once. Up to 7.26.9 both closed bob's channel:
   the gate wrote its own label for an anonymous yuno (`^peer-sock`) as
   `dst_yuno`, and the client refused it (*"It's not my name"*).

11. `alice` sends an `EV_MT_COMMAND_ANSWER` and an `EV_MT_STATS_ANSWER` to
   `tester`, a service that asked her nothing: neither reaches it, no warning
   more (the kind of 8, capped), and her channel stays. `tester` sends a
   command and a stats request to `bob` through the gate of his channel: both
   answers reach it, although `bob` has no role in `tester`, and his channel
   stays. An event of his that is no answer reaches it too, because the
   answer to an `open-console` is a stream of events. Then `bob` sends a
   command to `tester`: a negative answer and one
   warning, because a peer that was asked gets no right to ask. Up to 7.34.55 each of these answers closed the channel. A control
   center relays by its link to its own agent, and a `command-agent` sent that
   way disconnected the node.

12. Two services of `bob` (two views of one page) subscribe `EV_TEST_FEED` with
   the same `__filter__`: the gate has two subscriptions. One of them
   withdraws its own, and the other one stays and gets the next event. Up to
   7.34.57 both went, and the second view got no more events.

13. Each subscription of `alice` that the gate refused is told to her client with
   `EV_SUBSCRIPTION_REFUSED`: 3 for the size, 3 for `max_subscriptions` and 4
   for the permission. Her frames name `tester`, so `tester` gets the event, the
   service, the cause and the filter of each one. There is no filter when the
   cause is the size. The client writes ONE warning. Up to 7.44.5 the client
   knew nothing. An event that `publisher` does not publish is refused too.
   `bob` has the permission and gets `not_public`. `alice` does not have it and
   gets `authz`, so she does not learn which events are public. With a filter
   over 512 bytes, the cause is the size. `bob` also subscribes `EV_TEST_OWN`,
   which `publisher` refuses in its `mt_subscription_added`. He gets
   `refused_by_service`, and no subscription is left.

`main.c` counts the lines of each of these logs and measures them.

## Run

```bash
ctest -R test_c_ievent_srv_peer_subs --output-on-failure --test-dir build
```
