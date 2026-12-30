# c_yuno_signal_read test

Tests that a yuno keeps reading its signals when the read of its signalfd
ends with no stop asked (`read_signals_again()` in `c_yuno.c`).

- `test1`: `C_TEST_SIGNAL` puts `/dev/null` on the number of the yuno's
  signalfd, as a wrong close of a stale fd does, and sends a SIGPIPE (in the
  mask, ignored). The pending read still holds the signalfd and gets it. The
  read armed again after it is on `/dev/null` and ends at once. The yuno must
  log the ERROR *"the read of the signals ended while the yuno runs: read
  again"*, read its signals on a new signalfd, and stop at the SIGQUIT sent
  at the next timeout (*"Exit to die"*). Up to 7.28.1 the read was not armed again
  and nothing was said: the yuno was deaf to every signal, and the test hung: its
  own auto-kill is a SIGALRM, read the same way (SIGQUIT and SIGALRM stay
  pending for ever). Seen in production as an agent whose unit's stop
  timed out into a SIGKILL.
  The driver's `mt_stop()` then asks the stop again, as a stop that reaches
  a daemon twice does (its watcher passes its SIGQUIT on, and whoever stops
  it sends one too): *"Exit to die"* must be logged once. Up to 7.29.3 it was
  logged a second time, after *"Pausing yuno"*.
- `test2`: `C_TEST_SIGNAL` calls `system("true")` 1500 times, 10 in each cycle
  of the loop, and then sends the SIGQUIT. `system()` blocks SIGCHLD, so each
  child wakes up the read with no signal to give, and io_uring ends the read
  with `EAGAIN` after 128 of those. The yuno reads again, logs nothing, and stops
  at the SIGQUIT. Up to 7.44.5 each end was an ERROR and counted as a failure:
  after the 11th (1408 calls) the yuno was deaf to its signals, and the test hung.
- `test3`: `C_TEST_SIGNAL` does nothing, and the alarm of `set_auto_kill_time(2)` ends the yuno in
  order. `yuneta_entry_point()` must return -1: a test that waits for something that does not come is a
  test that fails. Up to 7.44.5 it returned 0, and 11 MQTT tests were able to pass with nothing done.

## Run

```bash
ctest -R c_yuno_signal_read --output-on-failure --test-dir build
```
