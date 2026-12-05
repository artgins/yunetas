# c_udp_s_addr_in_use test

Tests a `C_UDP_S` (`kernel/c/root-linux/src/c_udp_s.c`) that starts while its
address is in use, with `exitOnError` true, its default.

A yuno that is killed and launched again at once finds its port still held
by the dead process for some milliseconds: the io_uring ring of the process
holds the socket after the process is gone. A UDP socket of 7.33.0 or before
has `SO_REUSEADDR` and one of now has `SO_REUSEPORT`, and Linux does not bind
the two side by side. So the first relaunch on a new release met
`EADDRINUSE`, and the yuno exited with code 0, which its watcher does not
relaunch. logcenter listens with `C_UDP_S`.

The driver (`C_TEST_UDP_ADDR_IN_USE`) binds a plain UDP socket with
`SO_REUSEADDR` to the address of the server, as the old binary does, then
starts the `C_UDP_S` child and closes its socket right after. The first try
fails with one WARNING of `yev_loop` (`bind() FAILED`) and one of `C_UDP_S`
(`Address in use: listening again`). The try 200 ms later must listen
(`UDP listening ...`, `Listening after an address in use`), and the server
must be in `ST_IDLE` with `listening` true.

`main.c` registers an `atexit()` check: a process that exits before the end
of the test (the `exit(0)` of `exitOnError`) fails with code 1, so the test
cannot pass by exiting early.

Port: 24291.
