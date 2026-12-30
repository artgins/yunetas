# c_pty_flow_control test

A `C_PTY` running `bash` (`C_TEST_PTY` drives it, `src/c_test_pty.c`) prints
`seq 1 200000` (1.3 MB), and its reading is paused and resumed with
`rx_paused`:

1. Paused INSIDE its `EV_TTY_DATA` (the read that just ended is not
   re-armed): no `EV_TTY_DATA` comes in 500 ms.
2. Resumed: the output comes again. After 50 more `EV_TTY_DATA`, on the next
   turn of the loop (a read in flight): paused, resumed while that read is
   still in flight (it must start no second read), paused again: at most
   that read comes in 500 ms.
3. Resumed: every line of `seq` comes, in order, none lost (a second read
   started over the one in flight loses or mixes them).
4. Paused inside its `EV_TTY_DATA` again, and stopped: its `EV_TTY_CLOSE` and
   `EV_STOPPED` come at once, and it is destroyed.
5. A `C_PTY` created with `rx_paused` `TRUE` and sent `echo HELLO`: no
   `EV_TTY_DATA` in 500 ms. Once resumed, its output comes.
6. Stopped INSIDE its `EV_TTY_DATA`: its `EV_TTY_CLOSE` and its `EV_STOPPED`
   come after that event, not inside it.
7. The same with a volatil `C_PTY`: it destroys itself after its event. Up to
   7.44.5 it was under it: an ERROR *"Destroying a gobj while its tree is
   publishing"*, and the read went on with freed memory.
8. Destroyed INSIDE its `EV_TTY_DATA`, with a write in flight. This is an
   error of the host, and the kernel says it with that same ERROR (`main.c`
   expects it once). The read and the completion of the write do not go on
   with the freed gobj, and the `bash` of the terminal does not stay alive.

A failure is an ERROR *"TEST FAIL"*, which the strict FIFO of expected logs
(`main.c`) does not hold. Up to 7.30.26 `C_PTY` had no `rx_paused` (the
writes of the attribute were *"GClass Attribute NOT FOUND"*, and the output
never stopped), and a `C_PTY` that is not volatile published `EV_STOPPED`
without declaring it.

## Run

```bash
ctest -R test_c_pty_flow_control --output-on-failure --test-dir build
```
