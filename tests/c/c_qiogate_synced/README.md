# c_qiogate_synced test

Tests that a `C_QIOGATE` says when a message is in the disk
(`EV_QUEUE_SYNCED`). The sender puts an `ack`, any json, in the `__temp__` of
its `EV_SEND_MESSAGE`, and gets it back when the message is in the disk of the
queue.

One yuno holds four gates, their queues under `/tmp/test_c_qiogate_synced`:
`output-q` (a `C_QIOGATE`), `digits` (a `C_MQIOGATE` `lastdigits` with two
queues), `all` (a `broadcast` with two queues) and `some` (a `broadcast` whose
second queue refuses every message, `min_free_disk_percentage` 101). No bottom
side opens, so the messages stay in the queues. No port is used.

1. Nothing is said inside the send. `acks_waiting` counts the senders that
   wait.
2. Each `ack` comes back once, as it was given (a dict, a string, a number).
   The one of a broadcast comes when its two queues have the message, and
   never if one of them refused it (the send answers -1).
3. The disk fails: the test sends the gate an `EV_TRANGER_SYNCED` with result
   -1. The `ack` comes back with -1. For a broadcast, after the other queue has
   answered.
4. A gate that stops with senders waiting says nothing, and leaks nothing.

One ERROR is expected, *"Queue refuses new messages"*, of the second queue of
`some`. The test takes about 4 seconds.

```bash
yunetas build && ctest -R test_c_qiogate_synced --output-on-failure --test-dir build
```
