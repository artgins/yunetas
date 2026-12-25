# c_ievent_cli_link_lost test

Tests the alert `link_lost` of `C_IEVENT_CLI`
(`kernel/c/root-linux/src/c_ievent_cli.c`). The client says it when it has no
session for `timeout_link_lost` ms.

One yuno holds the two sides: a `C_IEVENT_CLI`, and a raw websocket server on
`ws://127.0.0.1:7906` with no `C_IEVENT_SRV`. The client connects again 8
seconds after a close.

1. `timeout_link_lost` is 0, the default. The server drops the connection at
   the identity card, before it answers it. Three seconds later the yuno has no
   alert. In the first version of the alert, the timer of the answer
   (`timeout_idack`, 1 second here) was not cleared by the close, and it said
   the alert.
2. The test writes 1000 in `timeout_link_lost`, with the link down. Three
   seconds later the yuno has the alert, once.
3. The server answers the second identity card. With the session, the alert is
   over.

## Run

```bash
ctest -R test_c_ievent_cli_link_lost --output-on-failure --test-dir build
```
