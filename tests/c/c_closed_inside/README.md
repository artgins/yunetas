# c_closed_inside test

A connection that is closed INSIDE what its own gobj writes or publishes.

A `C_TCP` whose write fails (a failure of TLS or of memory) ends the
connection inside the `EV_TX_DATA`. The gobj that is told of an open or of a
message can also close the connection at that moment. When the write or the
event returns, the gobj must stop: its connection is gone.

The test uses no socket. Each protocol gobj stands on a `C_FAKE_BOTTOM`
(`c_fake_bottom.c`), which gives each write to the driver at once. The driver
(`c_closed_inside.c`) plays the peer. It closes the connection inside the
write or the event that the case names, and then compares what the gobj wrote
and published, in order.

| Case | Gclass | What closes the connection | What must not come after it |
|---|---|---|---|
| 1 | `C_WEBSOCKET` | An empty Close, with a text in the same read | The text |
| 2 | `C_WEBSOCKET` | The pong of an empty ping, with a text in the same read | The text, and a second Close |
| 3 | `C_PROT_HTTP_SR` | Its `EV_ON_OPEN` | A timer |
| 4 | `C_PROT_HTTP_SR` | The answer `431` to a head that is too long | A timer |
| 5 | `C_IEVENT_SRV` | The ACK of a good identity card | `EV_ON_OPEN` |
| 6 | `C_IEVENT_SRV` | The ACK of a refused identity card | The refusal of the good card of the next connection |
| 7 | `C_IEVENT_CLI` | Its `EV_ON_OPEN` | The subscriptions |
| 8 | `C_IEVENT_CLI` | The first of two subscriptions | The second one |
| 9 | `C_AUTH_BFF` | The answer of a login to the browser | A `C_TASK` destroyed while it runs, or a task that stays |
| 10 | `C_PROT_MBUS_M` | Its `EV_ON_OPEN` | The first telegram of a cycle |
| 11 | `C_PROT_MBUS_M` | The reading of a slave | The question to the next slave |
| 12 | `C_PROT_MBUS_M` | Nothing. A search is asked for in its `EV_ON_OPEN` | The first telegram of a cycle, over the search |
| 13 | `C_PROT_MODBUS_M` | Its `EV_ON_OPEN` | A timer |
| 14 | `C_PROT_MODBUS_M` | The answer of a request | The poll of the next block |
| 15 | `C_PROT_MODBUS_M` | The message of a cycle | A timer |

A timer that was left running says it later, with the ERROR *"Event NOT
DEFINED in state"*. The driver waits for the timers before the end, and the
test expects no ERROR.

The cases of M-Bus need `CONFIG_MODULE_MBUS`, and the cases of Modbus need
`CONFIG_MODULE_MODBUS`.

With the code of 7.44.5 each case fails, but not the case 1. That case keeps
the behavior that was right.

## Run

```bash
ctest --test-dir build -R c_closed_inside --output-on-failure
```
