# c_yuno_open_files_limit test

Tests what `C_YUNO` does at its start (`set_limit_open_files()` in
`c_yuno.c`) when the process has a hard limit of open files above
`fs.nr_open`.

Linux refuses with `EPERM` every `setrlimit(RLIMIT_NOFILE)` whose hard limit
is above `fs.nr_open`, also the one that only lowers the soft limit. An agent
started by its unit with `LimitNOFILE=infinity` has such a limit: systemd
gives the limit it has itself, the `fs.nr_open` it raised at boot
(2147483584), and the sysctl of the package sets `fs.nr_open` to 4000000.
Its yunos and the shells of its consoles inherit the limit.

The tests link with `-Wl,--wrap=getrlimit,--wrap=setrlimit`. `nofile_model.c`
answers `RLIMIT_NOFILE` with the rule of Linux and the real `fs.nr_open` of
the machine, and starts the process with a hard limit above it. So the tests
need neither root nor a sysctl, and the real limit of the process does not
change.

- `test1`: the soft limit is the hard one (2147483584).
- `test2`: the soft limit is 1024.

In both, `C_TEST_OPEN_FILES_LIMIT` checks 100 ms after the play that:

- the hard limit and the soft limit are `fs.nr_open`;
- `limit_open_files_done` of the yuno is `fs.nr_open`;
- the yuno asked for no limit that the kernel refuses;
- a `setrlimit()` that lowers the soft limit to 1024 is taken (the
  `ulimit -Sn 1024` of a console shell).

The main checks that the yuno said one INFO, *"Hard limit of open files above
fs.nr_open: lowered to it"*, with the limit it found (`was`) and `nr_open`.
`capture_log_write()` of `testing.c` drops that line in every test, so the
main counts it with a log handler of its own.

Up to 7.33.0 the limit stayed. In `test1` `limit_open_files_done` said
2147483584. In `test2` the yuno logged *"setrlimit() FAILED: the soft limit
of open files stays"* and kept 1024.

## Run

```bash
ctest -R c_yuno_open_files_limit --output-on-failure --test-dir build
```
