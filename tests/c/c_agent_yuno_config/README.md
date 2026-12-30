# c_agent_yuno_config test

Runs the real agent (`yunos/c/yuno_agent/build/yuneta_agent`) in the
sandbox of `c_agent_sandbox`: namespaces of its own, a tmpfs on `/yuneta`,
an `/etc/passwd` where uid 0 is `yuneta`, and a loopback that nobody else
sees. A websocket client written by hand (`client.py`) creates two yunos of
the role `logcenter`, each with its configuration. They never run.

## What it pins

1. `view-yuno-config` answers with `EV_VIEW_YUNO_CONFIG`, and
   `edit-yuno-config` with `EV_EDIT_YUNO_CONFIG`. Each answer has one
   record, the configuration of the yuno with its content, as the answer of
   `view-config`.
2. The configuration is the one that the yuno names (its `name_version`).
   A newer version, installed and not given to the yuno, changes nothing.
3. Each command refuses a yuno that is not there (*"Yuno not found"*), more
   than one yuno (*"Select only one yuno please"*), and a yuno whose
   configuration is not there (*"Configuration 'logcenter.y' version '1' not
   found"*).
4. A yuno with a name of 80 bytes has its configuration (*"not found"* up to
   7.44.5: the agent cut the id at 79 bytes).

Then the agent is stopped in order (SIGINT). It must end with 0, with no
*"system memory not free"*, no *"Event NOT DEFINED in state"* and no ERROR of
`C_AGENT` in its log. About 6 s.

Up to 7.44.3 the two commands always answered *"Yuno without
configuration"*, with an ERROR in the log: they read a field (`config_ids`)
that the topic `yunos` does not have.

Skipped (77) without the binaries, `ip`, python `websockets` or
unprivileged namespaces.

```bash
bash run_test.sh $YUNETAS_BASE/yunos/c/yuno_agent/build/yuneta_agent $YUNETAS_BASE/outputs/yunos/logcenter
```
