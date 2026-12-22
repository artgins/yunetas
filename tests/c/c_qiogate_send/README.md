# c_qiogate_send test

Tests what a `C_QIOGATE` sends to its bottom side: the frame of a message is
the same whichever send it is.

A gate saves each message in its queue and sends it to its bottom side: at
once when the bottom side is open and the messages before it are sent, and
again from the queue when the bottom side opens or an ack makes room. The
send that follows the append sends the json the gate has just saved; the
other sends read the record from the queue (`trq_msg_json()`). Up to 7.33.0
the first one read the record back and parsed it too, which was most of what
a message cost. Both must give the same frame: the message as it was queued,
plus its `__md_trq__` (`__msg_rowid__`, `__msg_md_rowid__`, `__msg_t__`),
which the peer sends back as its ack.

One yuno holds two `C_QIOGATE`, each a persistent queue under
`/tmp/test_c_qiogate_send`: `output-q` (the metadata of a message is taken
out, the default) and `output-qm` (`with_metadata`). The test gclass sets
itself as the bottom side of both, keeps the frames they send as text, and
makes the acks. No port is used. For each gate:

- Bottom side open, five messages: values whose text must come back as it
  went (reals, a NUL in a string, an integer over 2^53), keys in no order,
  an empty message, one with metadata of the sender (`__temp__`,
  `__md_iev__`, `__md_yuno__`) and with the two keys the queue's store
  writes in a record (`__rowid__`, `__md_tranger__`), and one with a
  gbuffer. Each is sent at once: one frame, the message without
  `__rowid__` and `__md_tranger__` and without its metadata (`output-qm`
  keeps it, all but `__temp__`), plus its `__md_trq__`. The kw of the sender
  is left as it was.
- Bottom side closed and open again: the gate sends the five again, from the
  queue. Each frame has the same BYTES as the one sent after the append.
- All acked but two, and an ack repeated (nothing). The gate is stopped and
  started: its queue loads the two messages not acked (the acks reached
  their rows on disk) and sends them, the same bytes again.
- Bottom side closed: a message is queued and not sent; it is sent when the
  bottom side opens.
- `max_pending_acks` 1: of two messages the first is sent, and the second
  when the ack of the first comes.
- The bottom side closes inside a send, from the queue and after an append:
  no more messages are sent, none waits for its ack, and they all go when it
  opens again. Red up to 7.34.57: the gate sent nothing at the next open.

No warning nor error is expected, and the memory is checked at the end.

The test is green before and after the change of 7.33.0's audit (it holds
the behaviour of a change made for speed). It is red with a gate that sends
what it saved without taking out `__rowid__`, and with a rewrite of the
flags of a record at another row.

## Run

```bash
ctest -R test_c_qiogate_send --output-on-failure --test-dir build
```
