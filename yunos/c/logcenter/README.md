# logcenter

logcenter is the yuno that collects the logs of the other yunos. It receives them by UDP and by file handlers, and applies rotation and filters. You can then look at the collected data.

The configuration of each yuno usually adds the `to_udp` log handler (`udp://127.0.0.1:1992`) to send its logs to logcenter.

The records are not authenticated: any process that reaches the UDP port sends them. Two things follow. The summary has one entry per msgset, msg and detail that the records name, so `max_summary_keys` (`5000` by default) keeps a sender of new names from filling the memory: what does not fit is counted under `(others)`. And with `restart_on_alarm` a record of the msgset `Queue` with a `queue_size` at or above `queue_restart_limit` runs the restart command, so keep `url` on the loopback. A record without `queue_size` restarts nothing (up to 7.33.0 it counted as 10000). See the `logcenter` page of the docs.

To know what fails in a node, ask for the errors with their yunos and their times, and for an example of each one:

```bash
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=display-summary details=1'
ycommand -c 'command-yuno yuno_role=logcenter service=logcenter command=display-summary-examples'
```
