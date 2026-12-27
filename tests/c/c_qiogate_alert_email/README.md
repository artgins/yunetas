# c_qiogate_alert_email test

Tests the email of the queue alert of `C_QIOGATE`
(`kernel/c/root-linux/src/c_qiogate.c`) when the `emailsender` does not take it.

One yuno holds four `C_QIOGATE` with `alert_queue_size` 10, whose bottom side
never opens (queues under `/tmp/test_c_qiogate_alert_email`). Its `emailsender`
is a real `C_IEVENT_CLI`. The server of that link is a raw websocket gate on
`ws://127.0.0.1:7916`, with no `C_IEVENT_SRV`.

1. The link is down. `q1` and `q2` alert at 10, and `q1` alerts again at 20. The
   two emails wait, and each gate says it with one WARNING.
2. The server drops the connection at the first identity card and refuses the
   second one. The emails wait. The gates take the events of the link
   (`EV_ON_OPEN_ERROR`, `EV_ON_ID_NAK`).
3. The server accepts the third card. The two emails arrive, and the one of `q1`
   is of its last alert, *"ALERT Queuing 20 msgs"*.
4. `q3` alerts in session. Its email arrives at once.
5. The server drops the session. `q4` alerts, and the test stops it with its
   email waiting: a WARNING says that the email is lost.
6. The session opens again. No other email arrives.

The server fails the test for a frame that is not an identity card nor an email.
So the subscription of a gate to the events of the link must not reach the remote
yuno.

Up to 7.42.4 the gate did not look at the answer of the `emailsender`: no email
of steps 1 to 3 arrived.

## Run

```bash
ctest -R test_c_qiogate_alert_email --output-on-failure --test-dir build
```
