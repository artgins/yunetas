# c_ievent_cli_server_requests test

Tests which links serve the commands and the stats requests of their server
through a `C_IEVENT_CLI` (`kernel/c/root-linux/src/c_ievent_cli.c`): every
link by default, and none of a link configured with `refuse_server_requests`.

One yuno holds both sides: a raw websocket server on `ws://127.0.0.1:7960`
(`C_IOGATE` -> `C_TCP_S`, channels of `C_WEBSOCKET` -> `C_TCP`, no
`C_IEVENT_SRV`) whose frames the test writes by hand, and two clients
(`C_IEVENT_CLI` over `C_IOGATE` -> `C_CHANNEL` -> `C_WEBSOCKET` -> `C_TCP`).
The default service has a command, `mark`, that counts its runs, and a
resettable stat, `hits`, written to 5 before each session:

1. `cli_open`, a link with the default. Its server sends `EV_MT_COMMAND`
   (`mark` of the service) and `EV_MT_STATS` (`__reset__` of the service):
   both run, each answer carries `"result": 0`, `mark` ran once and `hits`
   is 0. This is what the agent does to its yunos and the control center to
   its agents, as up to 7.33.0.
2. `cli_closed`, a link with `"refuse_server_requests": true`. Started after
   the two answers. Its server sends `mark` of the service, `mark` with no
   `service` (the default service), `help` of `__yuno__` and the reset of
   the stats. The four are refused: each answer carries `"result": -1` and
   the comment *"this link serves no command and no stats of its server"*,
   `mark` still ran once, `hits` is still 5, and ONE warning is logged for
   the session (*"command or stats of the server refused: this link serves
   none (refuse_server_requests)"*, `MSGSET_AUTH`). Then the server drops
   the session. The link connects again, and in its second session one
   `mark` is refused again, with a second warning: the mark goes with the
   session. That ends the test.

Up to 7.33.0 no link could refuse: against the unpatched `c_ievent_cli.c`
the requests of `cli_closed` run.

Mutants killed:

- The check removed, or reading only `EV_MT_COMMAND` (the reset runs).
- The per-session brake of the warning removed (four warnings).
- The mark of the refusal not reset when the session closes (one warning for
  two sessions).
- The default turned to refuse (the two requests of `cli_open` fail).

## Run

```bash
ctest -R test_c_ievent_cli_server_requests --output-on-failure --test-dir build
```
