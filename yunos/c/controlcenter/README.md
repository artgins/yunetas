# controlcenter

`controlcenter` is the yuno that manages a fleet of distributed Yuneta nodes
from one central point. Its gclass `C_CONTROLCENTER` is a server: the agents
of the nodes connect to it, and the control center never connects out to them.
Administrators send commands and stats queries to any connected node through
the control center. It also keeps the key of each node in its own treedb.

## Usage

1. Build and install the yuno on a company host. See "Build & deploy" and
   "Where it runs" below.
2. Accept the key of each node with `accept-node`, or open an enrollment. See
   "Each node's key" below.
3. Send commands to the control center with `ycommand`. `<cc>` is the id of
   the controlcenter yuno:

   ```bash
   ycommand -c 'command-yuno id=<cc> service=controlcenter command=list-agents'
   ycommand -w 10 -c 'command-yuno id=<cc> service=controlcenter command=command-agent agent_id=<host> cmd2agent="list-yunos"'
   ```

4. For `command-agent`, give `ycommand` a wait of some seconds (`-w 10`). The
   node answers after the control center.

## How nodes connect

A node connects only when it has an owner (`node_owner` ≠ `none`). Two client
services on the node connect out to the control center over TLS:

- The primary [`yuno_agent`](../yuno_agent/). Its client is a `controlcenter`
  `C_IEVENT_CLI` service, with the default endpoint port 1988
  (`yunetacontrol.com:1988`).
- The secondary [`yuno_agent22`](../yuno_agent22/). It has its own client,
  with the default endpoint port 1989 (`yunetacontrol.ovh:1989`). It also
  exposes remote consoles on a PTY, and the control center drives them with
  `write-tty`.

Both agents trust ONLY the certificate of the control center,
`/yuneta/agent/certs/controlcenter.crt`. This certificate comes with the
agent, and its key stays on the machine of the control center. The agents
test it against the name `yuneta_agent.yuneta.io`. The control center serves
that certificate on 1988 and 1989:

```json
"crypto": {
    "ssl_certificate": "/yuneta/store/certs/controlcenter.crt",
    "ssl_certificate_key": "/yuneta/store/certs/private/controlcenter.key"
}
```

Up to 7.30.3 the agents connected to 1994 / 1995 and trusted
`yuneta_agent.crt`. That is the certificate that every agent serves on its own
port. A control center continues to serve 1994 and 1995, with that
certificate, for the agents of those versions.

The remote URL has the form
`tcps://<__sys_machine__>.<__node_owner__>.<__output_url__>`. Both agents
connect, so the control plane stays reachable when one of them is down or in
an upgrade. The two agents upgrade each other, and never both at once.

The control center knows a node by its node uuid, and `command-agent` goes to
the first agent with it. An agent can open its session with the uuid of an
agent that is in session from another host. That happens with a copy of the
disk of a node. The control center then logs an ERROR:
*"Two agents with the same node uuid on other hosts"*. Give the copy its own
uuid with `yuneta-node-uuid`.

## Each node's key (7.30.10+)

The agents present their own key pair as the client certificate of their link
(1988/1989 with `"ssl_verify_mode": "request"`). The control center binds each
node uuid to the key that an operator accepted. The `nodes` topic of its
treedb keeps the keys. The commands are `list-nodes`, `accept-node` and
`refuse-node`, with the permission `manage-nodes`. With `enforce_node_keys`,
the control center drops a node that presents another key, or that is not
accepted. Without it, the control center only records the keys, so you can
accept the running nodes first.

```text
list-nodes state=pending
list-nodes state=knocking
list-nodes state=other-key   # accepted nodes whose agent presents another key (a node reinstalled)
list-nodes hostname=^box- version=^7.31.   # uuid, version, hostname, os: regular expressions (PCRE2)
list-nodes hostname='^web|^db-[0-9]{2}$'        # a PCRE2 pattern of 256 bytes at most, run with limits
accept-node node_id=<uuid> spki_sha256=<the key read on the node>
accept-node node_id=<uuid> without_key=1   # an agent before 7.30.10, which presents no key
delete-node node_id=<uuid>    # a node refused or pending, not connected: a machine that is gone
```

An agent before 7.30.10 has no key pair, so it presents no key. While
`allow_nodes_without_key` is on, the control center lets it in and records
its node `pending`. `accept-node node_id=<uuid> without_key=1` records your
decision about it as the state `accepted_without_key` (7.34.8+). The node is
let in as before, and `list-nodes` shows it apart from the nodes that wait for
a decision. Its agent that presents a key is refused with
`enforce_node_keys`: accept that key with `spki_sha256=`, read on the node.
The command refuses a node whose record holds a key, accepted or presented.

A node installed again keeps its uuid and makes a new key. `list-nodes` shows
that key in a row with the state `other-key`, and its comment gives the
command: compare the start of the key with the one read on the node
(`yuneta-agent-cert key`), then `accept-node node_id=<uuid>
presented=<start>` (7.31.26+).

One key is for one node. `accept-node` refuses a key that is accepted for
another node, because a copy of the disk of a node carries its key pair. A
decision drops the sessions of the node that it no longer lets in. A new key
drops the session of the old key, and `refuse-node` drops the agent of the
node. Without `enforce_node_keys`, only a session that logged in by its key is
dropped.

To accept many nodes at once (a migration, a batch of new boxes), open an
enrollment for some minutes (7.31.15+). An enrollment is a time window for
automatic acceptance. While it is open, the control center accepts the key
that the agent presents, for a node with no accepted key. It never accepts the
key in these cases:

- A node that is accepted with another key.
- A refused node.
- A node that was let in with no key (an older agent).
- A uuid that came with two keys.
- A key of another node.

The enrollment closes after its minutes, at `max_nodes`, with
`close-enrollment`, or when the control center pauses. It exists in memory
only.

The table of knocking nodes holds `max_knocking_nodes` uuids (256 by default).
When the table is full, a new knock evicts the oldest one. The evicted uuid
keeps the key that it knocked with, in a second table of `max_evicted_knocks`
uuids (1024 by default). If the evicted uuid knocks again with another key,
the uuid has two keys. The control center keeps no knock of that uuid, and
the enrollment refuses both keys. To accept the node, use `accept-node
node_id=<uuid> spki_sha256=<the key read on the node>`, or forget the uuid with
`delete-node`. If the uuid knocks again with its own key only, the enrollment
accepts it. Thus a batch of nodes larger than the table enrolls. If the second
table is full, a new eviction overwrites a kept key: that is a flood, and the
enrollment closes for `mark_evicted_quarantine` seconds (3600 by default). A flood of knocks cannot put another key under
a uuid. Up to 7.31.29, the flood erased the key, and an enrollment accepted
another key under that uuid. A restart empties both tables.

The control center logs a refused knock the first time in each enrollment.
After that, it logs it once every `knocking_warning_period` seconds, not at
each knock. The same pace applies to the agent of a refused node.

A uuid that enters the knocking table is a WARNING, and so is an identity
card that is not valid. Anyone who reaches the port makes a new one at each
connection, so the control center says at most `max_knock_warnings` of them
(256 by default) in one `knocking_warning_period`. It counts the rest, says
so once (*"Too many agents not authenticated"*), and says the count
(`not_said`) when the next period starts. The knocks are in the table and in
`list-nodes` all the same. `0` takes the bound away.

```text
open-enrollment minutes=10 max_nodes=20
close-enrollment
```

Detail: `docs/doc.yuneta.io/yunos/controlcenter.md`, "Each node's key".

## A node is reached by its uuid

`command-agent`, `stats-agent` and `write-tty` name a node by
its uuid or by its hostname.

The uuid is the identity for which the control center accepted the session of
the agent. If an accepted uuid has two sessions, the uuid names the session
that logged in by the key.

The hostname is only what the agent writes in its card. For an accepted node,
the hostname names the node through its record. Only a session that logged in
by the key of the node writes that hostname. For any other node, the hostname
names the node only through the card of its agent in session. The reason is
that any session of its uuid writes the record of a node without a key, so
that record names nobody. An open that is refused writes nothing.

The uuid of an accepted node always names it. The control center refuses any
other name that two nodes give. It also refuses a name that is the uuid of a
session and the hostname of another node (*"is the hostname of more than one
node: give its node uuid"*). `drop-agent` names a node the same way.
`write-tty` goes to one agent only, and the control center refuses it without
`agent_id`.

```text
command-agent agent_id=board-b cmd2agent=list-yunos
# -> -1 "...: 'board-b' is the hostname of more than one node: give its node uuid"
```

## Who asks: operator assertions (7.30.9+)

The control center forwards the command of an operator to an agent with
`__username__`. With `operator_assertion_key`, it also adds an operator
assertion, `__operator_assertion__`. This is an ES256 JWT that the control
center signs for that node. Its `aud` is the node uuid, its `sub` is the
operator, and it lives 60 s. The agent verifies it with the public key in its
`main.c`, and believes the `sub`, not the `__username__`. The control center
adds an assertion only for an agent whose identity card says
`knows_operator_assertion`. A `write-tty` carries one too (7.32.5+): the
agents ask its operator for the permission `open-console`, so deploy the
control center before the agents. The key is a private JWK of EC P-256 on
the machine of the control center. In production:

```json
"operator_assertion_key": "/yuneta/store/certs/private/controlcenter-assertion.jwk"
```

Detail and attributes: `docs/doc.yuneta.io/yunos/controlcenter.md`, "Who asks".

## Commands

The commands are in the `command_table` of `src/c_controlcenter.c`:

| Command          | Purpose                                                                       |
|------------------|-------------------------------------------------------------------------------|
| `help`           | List commands.                                                                |
| `authzs`         | Authz help for this service.                                                  |
| `logout-user`    | Force a user to log out (`username=`, permission `logout-user`). `disabled=1` also disables the user, and `disabled=0` enables it. Without `disabled`, the user stays as it is. |
| `list-agents`    | List the connected nodes (UUID, hostname, status). `uuid=`, `version=`, `hostname=`, `os=` are regular expressions (PCRE2, 256 bytes, run with a match limit and a budget of 50 ms per command: a filter that hits its limit is named in the answer, and a spent budget is said. `(*UCP)`, a back-reference, `\G`, `(*COMMIT)`, `(*SKIP)`, `(*NOTEMPTY_ATSTART)` and a newline other than LF are refused), and the agent must match all of them (`list-agents hostname=^box- version=^7.31.`, `list-agents os=^Rocky`). For the hardware of a node, use `command-agent agent_id=<node> agent_service=__yuno__ cmd2agent=info-machine`. |
| `command-agent`  | Forward any command to one node (`SDF_WILD_CMD`). `agent_id` is a UUID, or a hostname that one node has. |
| `stats-agent`    | Get stats from a specific node.                                               |
| `info-machine`   | Show the machine of a node: os, cpu, memory, disks, network interfaces, uptime (`info-machine agent_id=<uuid or hostname>`, permission `list-agents`). Give `ycommand` a `-w`. |
| `info-certs`     | Show the certificates of a node: status, days left, key, chain, the yunos that use them (`info-certs agent_id=<uuid or hostname> [warn_days=N]`, permission `list-agents`, agents 7.34.47+). Give `ycommand` a `-w`. |
| `drop-agent`     | Drop every session of a node (`agent_id` as for `command-agent`, empty for every agent). |
| `write-tty`      | Write bytes to the PTY console of one node (the `yuno_agent22` backdoor). `agent_id` is required. The agent asks the operator for `open-console` (7.32.5+). |
| `my-permissions` | The permissions of the user who asks: `true` or `false` for each one. |

Besides answers, the control center relays what the agent of a node PUSHES
along the route of a request. That is the PTY of `open-console`
(`EV_TTY_OPEN/DATA/CLOSE`) and, since 7.25.13, the readings of a
`watch-yuno-stats` (`EV_YUNO_STATS`). `command-agent` removes the
`__relays__` of the client. It writes its own `__relays__: ["EV_YUNO_STATS"]`
only when the request of the client said that it takes that event, that is,
when its own `__relays__` names it. The agent refuses a watch whose kw does
not say it. The reason is that a control center that receives an event that
it does not know drops the connection of the agent. Also, a client that does
not know the event (`ycommand`) logs *"Event NOT DEFINED"* on every reading.
Up to 7.25.20 the control center said it for every client. So a `ycommand ...
command-agent cmd2agent="watch-yuno-stats ids=..."` received readings that it
was not able to handle.

Deploy order: deploy gui_agent 0.29.7 or later first, or together with this
control center. An older gui_agent does not send `__relays__` through the
control center. So the agent refuses its watch, and its Monitor uses polling
of `stats-yuno` instead. The Monitor does the same for an agent that refuses a
direct watch.

What an agent sends back goes to one of two places. Usually it reaches the
channel of a web client of `__top_side__`. A request can also come in by the
link of the control center to its own agent
(`ycommand -w 10 -c 'command-yuno id=<cc> service=controlcenter command=command-agent ...'`).
Then the answer reaches that `C_IEVENT_CLI` link, but only for an agent that
the link sent a request to. The channel of the agent remembers the link until
it closes. Nothing else gets the answer. The control center drops with a
warning a route that names any other local service, or a link that did not ask
that agent. Up to 7.25.20 the control center used a service named by the own
hop of the client in the route instead. So the answers of the request through
the local agent went nowhere.

What the control center relays of an agent says which node gave it. The
control center writes `cc_answered_by` in the `__md_iev__` of each answer and
each stream of an agent that it relays, to a web client or to a link. The
value is the node uuid (`id`) and the `host` of the identity card of the
session of that agent, as `list-agents` shows them. The control center writes
the key over any value that the agent wrote there. A client that sends
requests to several nodes compares `id` with the uuid of the node that it
asked, to know which node gave an answer. The client gets that uuid from the
`data` of the first answer of its request (see the dispatch answer below),
also when it asks by hostname. The `host` is for information only: it is
what the agent writes in its own identity card, and two agents can give the
same hostname. So never compare `host`. An answer looks as follows:

```json
{
    "result": 0,
    "comment": "...",
    "data": [],
    "__md_iev__": {
        "ievent_gate_stack": ["..."],
        "cc_answered_by": {"id": "6f1c2e4a-...", "host": "web-01"}
    }
}
```

An agent writes back the route and the stamps of the request that it
answers. So without this key, a node can send an answer with the route of a
request to another node, and the client takes it as the answer of that node.
Up to 7.32.13 an answer did not say which node gave it.

The control center writes `cc_answered_by` in everything that it relays of an
agent, also when the session of the agent has no identity card (then `id` is
empty). It writes none in an answer that it makes itself. So an answer with
no `cc_answered_by` is the answer of the control center. A client that waits
for an answer of the control center itself (`list-agents`, `my-permissions`)
drops an answer with the key: a node gave it, with the keys
of a request that the client sent to that node. A control center before
7.33.0 writes no `cc_answered_by` at all.

A web client can send an event that only an agent sends (an answer, the PTY,
`EV_YUNO_STATS`). The control center drops it with the warning *"event of an
agent not from the agents' side, dropped"*. It logs this warning at most once
per `drops_warning_window` (ms, default 60000), and `dropped=` counts the
drops. When its window ends, or when the control center stops, the control
center tells what such a capped warning counted after it last spoke (`when=`,
`dropped=`). It never tells it at each connection close, because a client can
loop on that. A new `drops_warning_window` applies at once to the open
windows. A value under 1 is refused, and 60000 is put back.
`drops_timer_armed` (read-only) tells whether a count waits for its window.
The same cap applies to what an agent in session sends with a route of its
own: an answer for no requester, and an answer for a channel that holds
another connection now. Up to 7.33.0 each of those frames was a WARNING.

To talk to it with `ycommand`, use the commands in "Usage" above.

`command-agent` answers AT ONCE, before the node does. The first answer comes
from the control center itself: *"Command sent to 1 nodes"*. When no connected
agent matches, the answer is -1 and tells why: *"node 'web-01' (11111111-…,
accepted) is not connected, last seen 2026-11-18T23:36:02.0+0100"*, or *"'x'
names no node connected"* (since 7.31.19). The answer of the node comes later,
as a second answer along the same route. A non-interactive `ycommand` exits
`--wait` seconds after an answer (`-w`, default 1). So it shows the answer of
the node only if that answer arrives in that time. Give it room (`-w 10`, as
in the second command of "Usage"), or stay interactive (`-i`).

Since 7.33.0 the `data` of the first answer tells where the command went:
`agent_id` as the client gave it, `id` (the node uuid) and `host` (the
hostname of the session that got the command). The answers of the node carry
the same uuid in `cc_answered_by.id`. `stats-agent` and `info-machine` answer
the same way. An answer -1 has no `data`. For
example:

```text
command-agent agent_id=web-01 cmd2agent=list-yunos
# -> 0 "Command sent to 1 nodes"
#    data: {"agent_id": "web-01", "id": "6f1c2e4a-2b7d-4c1e-9a3f-5d8e7c6b4a21", "host": "web-01"}
```

A client learns from it which node a hostname names, as the control center
decided it. Do not learn it from the lines of `list-agents`: a node writes its
own role in its line, and the role can hold a text such as
`HOSTNAME:'web-02'`.

When the link of the agent is closing, the link refuses the request at once.
The first answer is then the only one, -1 with its reason:
*"controlcenter^cc1: service 'input-7' not in session: Command sent to 0
nodes"*. The same occurs for `stats-agent` and a `write-tty`. Up to 7.30.26
the refusal was dropped, and the operator waited for an answer that nobody
sent.

The control center finds the matching connected agent and forwards the
command. That agent is a `C_IEVENT_SRV` child of its `__input_side__` gate in
state `ST_SESSION`. The agent of the node then runs the command. The agent can
itself send it to a specific yuno with its own `command-yuno`.

## Stats

`rxMsgs`/`txMsgs` count the messages that the control center relays, once in
each direction. In: a `command-agent`/`stats-agent`/`write-tty` of a client,
or an answer or stream of an agent. Out: a request to an agent, or an answer
or stream to a client.

`rxMsgsec`/`txMsgsec` are their rates. The control center computes them on a
tick every `timeout` ms (1000), over the exact interval since the last tick.
So a reading returns the same value, whoever reads it. `maxrxMsgsec`/`maxtxMsgsec`
are the highest rates of any tick (write 0 to start again). `stats=__reset__`
sets them all to zero. Up to 7.25.20 nothing counted them, and all six read 0.

## Data model

`src/treedb_schema_controlcenter.c` declares `treedb_controlcenter`, the own
treedb of the control center (`schema_version` 8). It has one topic, `nodes`:
the key of each node (see *Each node's key* above). The connected agents are
NOT in it. The control center discovers them live, when it scans the
`__input_side__` gate for sessions. The users are not in it either. The
`authz` store (`C_AUTHZ`) of the control center holds who can use it.

Up to 7.34.37 the treedb also kept the scenarios of the fleet and the runs of
their actions (topics `scenarios` and `scenario_runs`), with the commands
`scenarios`, `save-scenario`, `delete-scenario`, `run-scenario`,
`scenario-runs` and `watch-scenario`, the permissions `read-scenarios`,
`write-scenarios`, `run-scenarios` and `scenario-any-agent-url`,
`accept-hostname`, and the fields `accepted_hostname` and `accepted_address`
of a node. 7.34.38 removed them. The scenarios live in the deploy center,
which runs them with `command-agent`. The two topics stay in the store of a
node that ran them, and nothing reads them. A role that grants one of the four
permissions grants nothing now.

The control center tells a web client apart by its connection, not by its
channel name, because the next client takes that name. Answers
(`command-agent`, `stats-agent`) and streams (the PTY of `open-console`,
`EV_YUNO_STATS`) reach the channel only while it holds the same connection
(7.25.20+). The control center takes those events only from
`__input_side__`. If a web client sends one itself, the control center drops
that event with a warning. Several consoles can be mirrored through the
connection of one agent. When that connection closes, the client of each
console is dropped, once, and only if it is still the same connection.

The treedb uses the standard graph model. See
[`YUNO_TREEDB.md`](../yuno_agent/YUNO_TREEDB.md).

## Build & deploy

Use the standard Yuneta build (`make install` from the `build/` of the yuno).
Then run the `install-binary` + `create-yuno` + `run-yuno` cycle of the agent.
See [`YUNO_LIFECYCLE.md`](../yuno_agent/YUNO_LIFECYCLE.md) §6.

## Where it runs

It usually runs on a dedicated company host (for example `artgins.com`), not
on the hosts of production applications. The agents of production nodes
connect out to this control center: `yuno_agent` on :1988 and `yuno_agent22`
on :1989. Agents before 7.30.4 use :1994 and :1995.
