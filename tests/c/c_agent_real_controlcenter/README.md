# c_agent_real_controlcenter test

Runs the real agent (`yunos/c/yuno_agent/build/yuneta_agent`) and the real control center
(`yunos/c/controlcenter/build/controlcenter`) in one sandbox, with the link between them: tcp4h over TLS, with throwaway
certificates. The other tests have one real side only: `c_agent_controlcenter_link` has a control center written in
python, and `c_controlcenter` has fake agents. A message that one side sends and the other does not take passes both of
them. The first case was `EV_NODE_ALERTS`: the agent sent it with no routing, and the real control center closed the
channel.

The sandbox is the one of `c_agent_sandbox` (namespaces of its own, a tmpfs on `/yuneta`, a `/etc/passwd` where uid 0 is
`yuneta`). `client.py` starts and stops the two yunos. It is also the operator of each: a websocket client written by hand,
so the test needs no python package.

## What it pins

1. The control center has `enforce_node_keys`, and opens an enrollment for one node. The agent connects, and its node is
   accepted by its key.
2. `command-agent` with `ping` has two answers: the one of the control center, and the one of the agent.
3. With `alerts_to_controlcenter` off, the control center says no `node_alert`. With it on, it says the alert of the
   certificate of the node, then the one of the disk (`disk_alert_percent` 101), and the second one ends. The link stays.
4. The agent stops: its alert stays. The agent starts again: it tells its alerts again, because the attribute is persistent.
5. With the attribute off again, the control center says no `node_alert`.
6. Both end in order with exit code 0, with no ERROR, no *"system memory not free"* and no WARNING of the link in their
   logs.

Skipped (exit 77) without the two binaries, `openssl`, `ip` or unprivileged namespaces.

## Run

```bash
ctest -R test_c_agent_real_controlcenter --output-on-failure --test-dir build
```
