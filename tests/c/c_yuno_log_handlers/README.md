# c_yuno_log_handlers test

Tests the sizes that the `add-log-handler` command of `C_YUNO` takes
(`cmd_add_log_handler()` in `c_yuno.c`).

- `test1`: `C_TEST_LOG_HANDLERS` runs `add-log-handler` of type `udp` on its
  yuno:
  - a `bf_size` of `-1` or above `UDPC_MAX_BUFFER_SIZE`, and an
    `udp_frame_size` of `-1` or above `UDPC_MAX_UDP_FRAME_SIZE`, answer `-1`
    and add no handler, given in kw or on the line;
  - sizes in range, and no sizes, answer `0` and add the handler.

  Up to 7.33.0 `bf_size=-1` answered `0` and added a handler with a buffer of
  0 bytes (the next record was written past it), and a size given on the line
  was refused: the command did not declare it.

The udp handlers point to `127.0.0.1:7951`, where nobody listens. The test
binds no port.

## Run

```bash
ctest -R c_yuno_log_handlers --output-on-failure --test-dir build
```
