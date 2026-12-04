# c_ievent_srv_peer_config test

Tests what a remote peer can put in the `__config__` of a subscription,
through `C_IEVENT_SRV` (`kernel/c/root-linux/src/c_ievent_srv.c`): of its
keys only `__first_shot__`, and of that key only a flag (a boolean, or an
integer).

Up to 7.33.0 the key was kept with whatever value the peer gave it. Nobody
read it as more than a flag, `max_subscription_size` did not measure
`__config__`, and two subscriptions that differ in it are two: 200 frames
with a `__first_shot__` of 1 MB each left 211 MB in the yuno (measured with
this test's gate), and `max_subscriptions` lets a peer hold 5000.

One yuno holds both sides: a `C_IEVENT_SRV` gate on `ws://127.0.0.1:7942`
with its defaults, a `publisher` service that counts the subscriptions made
to it, and a `C_IEVENT_CLI`, `alice`, in session with no role at all, whose
frames the test writes by hand.

1. `alice` subscribes `EV_TEST_FEED` three times, each with a
   `__first_shot__` that is a string of 64 KB with a number of its own. The
   value is dropped: ONE warning, *"SUBSCRIBING __config__ keys a peer may
   not set, ignored"*, whose `keys` are `["__first_shot__ (its value is not
   a boolean)"]` and which is a short line. The three are then the same
   subscription: it is made once, and the repeats say ONE *"SUBSCRIBING
   repeated, the one held is kept"*.
2. A dict, a list and a real in `__first_shot__` are dropped the same way;
   `false` and `0` are kept as they came.
3. The `__config__` of all that `alice` holds is a few bytes.
4. She withdraws the first one with the frame she subscribed it with (its
   64 KB string) and the one of `false`: the withdrawal is filtered the same
   way, quietly, and both match.

The expected logs are those two warnings, in that order, and nothing else.

## Run

```bash
ctest -R test_c_ievent_srv_peer_config --output-on-failure --test-dir build
```
