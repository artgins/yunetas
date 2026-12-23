# c_qiogate_save_batch test

Tests the attribute `save_batch_msgs` of `C_QIOGATE`: the messages of a turn of
the loop are saved in the store of the queue with one write.

One yuno holds a gate with `save_batch_msgs` 5, its queue under
`/tmp/test_c_qiogate_save_batch`. The test is the bottom side of the gate and
takes what it sends. No port is used.

1. The messages of a turn are not in the queue inside their send. At the end of
   the turn they are saved together and sent, in order.
2. The fifth message saves the five at once.
3. The `ack` of a sender comes back when its message is in the disk, never
   inside the send.
4. `save_batch_msgs` changes to 1 with messages that wait: the next message
   does not go before them.
5. A gate that stops saves the messages that wait. The next start sends them.
6. The disk gets full in the middle of a batch: what fits is saved and sent.
   The rest is counted in `dropped_msgs`, and its `ack` comes back with -1.

Three ERRORs are expected, all of step 6. The test takes about 2 seconds.

```bash
yunetas build && ctest -R test_c_qiogate_save_batch --output-on-failure --test-dir build
```
