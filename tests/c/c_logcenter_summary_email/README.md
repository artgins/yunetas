# c_logcenter_summary_email test

Tests the summary email of `C_LOGCENTER`
(`yunos/c/logcenter/src/c_logcenter.c`, compiled into this test) when the
`emailsender` does not take it.

The `emailsender` of the yuno is a real `C_IEVENT_CLI`. The server of that link
is a raw websocket gate on `ws://127.0.0.1:7917`, with no `C_IEVENT_SRV`.
`logcenter` listens on `udp://127.0.0.1:24336`. Its log file is
`/tmp/c_logcenter_summary_email/test/logs/logcenter.log`, with a maximum size of
1 MB. The test makes the file longer than that, so the next record begins a new
file, and a new file sends a summary.

1. The link is down. Two new files are made. The record that begins the second
   one is a log of this yuno. Their summaries wait, and one WARNING says it.
   `send-summary` answers -1.
2. The server refuses the first identity card. The summaries wait. `logcenter`
   takes the events of the link (`EV_ON_OPEN_ERROR`, `EV_ON_ID_NAK`).
3. The server accepts the second card. The two summaries arrive in order, each
   with the errors of its own file.
4. In session, `send-summary` answers 0 and its email arrives. The summary of a
   new file arrives too.
5. The server drops the session, and 11 new files are made. The oldest summary is
   lost, and a WARNING says it. The test pauses `logcenter` with the other ten
   waiting: a WARNING says that they are lost.
6. The session opens again. No other email arrives.

The server fails the test for a frame that is not an identity card nor an email.
So the subscription of `logcenter` to the events of the link must not reach the
remote yuno.

Up to 7.42.4 `logcenter` did not look at the answer of the `emailsender`: the two
summaries of step 1 were lost, and `send-summary` answered 0.

## Run

```bash
ctest -R test_logcenter_summary_email --output-on-failure --test-dir build
```
