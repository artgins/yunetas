(yuno-mqtt_broker)=
# `mqtt_broker`

Full MQTT **v3.1.1 + v5.0** broker. The protocol engine (`C_PROT_MQTT2`) is an
adaptation of the Mosquitto logic onto Yuneta GClasses, with sessions,
subscriptions, retained messages and per-client queues persisted on
TreeDB / TimeRanger2.

## Architecture

The yuno (`main.c`) composes two services:

```
C_AUTHZ (service "authz")        <- authentication / authorization
C_MQTT_BROKER (default service)  <- broker: sessions, subscriptions, queues, retained
    per connection:
      C_CHANNEL > C_PROT_MQTT2   <- one MQTT protocol FSM per client connection
```

`mqtt_broker` is a **citizen yuno**: it does not open its own listening socket.
MQTT client connections arrive through the node's public gateway and are
delivered to the broker's `__input_side__` as channels. Each channel runs a
`C_PROT_MQTT2` instance. The same `C_PROT_MQTT2` gclass also works as an MQTT
*client* (it carries client-side attrs like `mqtt_client_id`, `mqtt_protocol`,
will/keepalive).

## Protocol support

- MQTT **v5.0** (default), **v3.1.1** and **v3.1** — negotiated per CONNECT.
- QoS **0 / 1 / 2**, capped per-listener by `max_qos`.
- Retained messages (`retain_available`), Last Will & Testament (incl. v5
  will-delay / message-expiry properties).
- Keepalive / PING, clean vs persistent sessions, **session expiry interval**
  (v5, and also enforced for v3.x through `mqtt_session_expiry_interval`).
- Normal and **shared subscriptions** (`$share`).
- Flow control: in-flight and queued-message limits, `message_size_limit`,
  `max_packet_size`.

(mqtt-broker-persistence)=
## Persistence

The broker keeps its state in a TreeDB
(`treedb_mqtt_broker`, schema [`treedb_schema_mqtt_broker.c`](https://github.com/artgins/yunetas/blob/7.48.2/modules/c/mqtt/src/treedb_schema_mqtt_broker.c)) plus TimeRanger2
queues:

- **clients / sessions / subscriptions** — TreeDB nodes.
- **retained messages** — TreeDB topic `retained_msgs`.
- **inflight / queued messages** — TimeRanger2 queues (per client).

Persistent sessions survive broker restarts, with their subscriptions (saved
in the session at each SUBSCRIBE and UNSUBSCRIBE and rebuilt when the treedb
opens, and up to 7.31.1 they were lost). `clean_session` clients are transient.

**There is no in-memory broker.** `mqtt_persistent_db` must be true (the
default). The clients, sessions and retained messages live only in the
treedb, so a broker without it cannot accept a client. With `false` the
broker refuses to start: it logs ONE critical error that names the attribute,
it does not play, and it exits as its `on_critical_error` says (`2`, the
default: exit 0, so the agent does not restart it in a loop). Up to 7.30.26
`false` was accepted: every CONNECT was refused, and the periodic timer
logged two ERRORs per tick.

```json
{
    "name": "mqtt_broker",
    "gclass": "C_MQTT_BROKER",
    "kw": {
        "mqtt_persistent_db": false
    }
}
```

gives, at the start of the yuno:

```text
CRITICAL: {"gclass": "C_MQTT_BROKER", "msgset": "Parameter",
  "msg": "mqtt_persistent_db false is not supported: the broker keeps its clients, sessions and retained messages in its treedb",
  "attribute": "mqtt_persistent_db"}
```

With `on_critical_error` `0` the yuno stays up and the broker does not play.
Its commands that read the treedb, the input side or the subscriptions
(`list-channels`, `list-sessions`, `list-queues`, `normal-subs`,
`shared-subs`, `flatten-subs`, `list-retains`, `remove-retains`,
`clean-queues`) answer `-1` and log nothing. `help` and `authzs` still answer.
Up to 7.30.26 they logged about 25 ERRORs and answered as an empty broker
(*"Delete 0 retained messages"*):

```text
command-yuno id=<id> service=mqtt_broker command=list-sessions
  -> {"result": -1,
      "comment": "mqtt_broker^<name>: broker not playing (mqtt_persistent_db false is refused at start)"}
```

A database that cannot be opened ends in the same way (7.46.0+), for example when there is a file in the place of its directory. The
CRITICAL is *"The database of the broker cannot be opened: the broker does not play"*, and the ERRORs before it say the cause. Up to 7.45.0 the
broker played without its database, and each client was refused.

The queues' tranger is opened with `on_critical_error` `LOG_OPT_EXIT_ZERO`: a
CRITICAL of timeranger2 ends the broker. The periodic backup of a queue
(`backup_queue_size` of `C_PROT_MQTT2`) is the exception: a backup whose new
topic cannot be created (no space, a `mkdir` that fails) moves the backup back
and the queue goes on in its topic, not backed up. The CRITICAL of the failed
create is logged and does not exit, so the messages of the queue never stay
in `<queue>.bak` (see [`tranger2_backup_topic()`](#tranger2_backup_topic)).
A queue that failed to open its topic again after a failed backup takes it
again as soon as it can be opened (see [`trq_check_backup()`](#trq_check_backup)).

(mqtt-broker-queue-watchers)=
**Each session with queues holds two inotify instances, unless
`watch_rt_disks` is off.** The queues of a session are two topics of the
queues' tranger (`<client id>-IN`, `<client id>-OUT`), and a master tranger
watches `disks/` of every topic it opens, for the realtime readers of other
processes: one inotify instance each. A topic stays open, with its instance,
until it is deleted (the end of the session) or the broker stops: also while
the session has no connection. The instances are counted per user
(`fs.inotify.max_user_instances`, 4096 with the package): about 2,000
sessions with queues (persistent ones, and the ones that used QoS 1 or 2)
spend them for every yuno of the node, and each new watcher fails with the
CRITICAL *"inotify_init1() FAILED"*. Measured with 20 persistent sessions:

| | inotify instances of the broker |
|---|---|
| before the clients | 18 |
| 20 sessions, as up to 7.33.0 (and by default) | 58 |
| 20 sessions, `watch_rt_disks` false | 18 |

A broker of many such sessions turns the watch off, in its config:

```json
"global": {
    "tranger_queues.watch_rt_disks": false
}
```

What is lost is the live view of a queue from another process:
`tr2list --follow` on a queue topic lists what the queue holds and then
shows nothing more. The broker's own commands (`list-queues`) read the
store in its own process and are not affected. **It is off only where it is
configured**: by default the broker watches, as up to 7.33.0. See
[`watch_rt_disks`](#c-tranger-watch-rt-disks) of `C_TRANGER`.

(mqtt-broker-treedb-user)=
**The broker opens its treedb as C code.** At its start (`mt_start`) the broker creates its own `C_TREEDB` service,
`treedbs`, in `open_database()`, and sends it `open-treedb`
(`treedb_mqtt_broker`, `filename_mask` `%Y`, `exit_on_error` `0`,
`impose_c_schema` `1`). It opens its msg2db `msg2db_alarms` on the same
tranger. At its stop (`mt_stop`) `close_database()` sends `close-treedb`
and destroys the service. Not at play and pause: the `EV_ON_CLOSE` of the
sessions must reach the database, so the treedb and its `treedbs` service
live through a `pause-yuno`. `C_TREEDB` asks the permission of those commands
with the yuno's user, and it reads that user from their `src`, the broker's
gobj: the broker copies the yuno's `__username__` into its own `__username__`
attribute before the open, as the agent and the controlcenter do. It does
NOT put `__username__` in the kw of the commands: for `C_TREEDB` a kw with a
`__username__` is a command from outside, a peer's, and a peer's
`impose_c_schema` is refused, and a peer's open is asked what an open by C
code is not (see [What a peer hands C_TREEDB](#c-treedb-peer-data)). The
broker passed it in the kw until SDK 7.27.0, when `C_TREEDB` started to
tell the two apart.

**A broker that runs and never plays** (`run-yuno play=0`, then `kill-yuno`,
or a standalone broker without `yuno.autoplay`) stops clean: it opened its
database at the start, and it knows its input side from the start too, the
service it hands its queues to at the play and takes them back from at the
stop. Up to 7.30.26 it found the input side only at the play, and such a stop
logged the ERROR *"gobj NULL"* with a stack (`broadcast_tranger_queues()`
from `close_database()`).

**A take-over whose old connection closes late** is quiet. A client id that
connects again takes the session over, and the broker closes the old
connection. That close can take a while (an MQTT 5 client that does not
close after its DISCONNECT waits `timeout_close`, an MQTT 3.1.1 one that does
not read waits for its answers to be written). When the new connection has
come and gone meanwhile, with a session that is not kept, the old one's
`EV_ON_CLOSE` finds no session for its client id: nothing of it is left to
clean, as when the session is another connection's. Up to 7.30.26 that was
the ERROR *"session NULL"*:

```text
A  CONNECT tko_cl (MQTT 5, clean start)    CONNACK 0
B  CONNECT tko_cl (MQTT 5, clean start)    A gets DISCONNECT 0x8E, B gets CONNACK 0
B  DISCONNECT, closes                      B's session deleted
A  does not close                          1 s later (timeout_close 1000): WARNING
                                           "Timeout waiting mqtt disconnected", A dropped,
                                           its EV_ON_CLOSE finds no session: no ERROR
```

**The old connection of a take-over is told why.** An MQTT 5 client whose
client id connects again gets DISCONNECT `0x8E` (Session taken over), as MQTT 5
asks [MQTT-3.1.4-3], whether the session is kept or not. The broker sends its
`EV_DROP` with `"session_take_over": true`, and `"delete_session": true` when
the new connection does not keep the session (a clean start): then the queues
of the old connection are closed with it. Up to 7.30.26 a session that was not
kept got `0x00` (Normal disconnection), the reason of a client that leaves.
An MQTT 3.1.1 client gets no DISCONNECT (a server of 3.1.1 sends none).

**A take-over with a clean session starts empty** [MQTT-3.1.2-4] (5.0),
[MQTT-3.1.2-6] (3.1.1). When the new connection does not keep the session,
the queues of the old one are closed AND their topics deleted before the new
connection opens its own, whether the old connection kept its session or
not. A take-over that keeps the session gets its messages, as before. The will
of the old connection is published only when its session is deleted, as
Mosquitto does:

```text
A  CONNECT sess (clean session 0; MQTT 5: Session Expiry 3600)   CONNACK 0
A  SUBSCRIBE q/# QoS 1, PUBLISH 5 x QoS 1 to q/x                  5 PUBACK, 5 PUBLISH, not acked
B  CONNECT sess (clean session 1)                                 CONNACK 0, nothing more
   (or) CONNECT sess (clean session 0)                            CONNACK 1, the 5 messages again
```

Up to 7.30.26 the broker deleted the queues of a session it did not keep only
when that session had no connection, and a connection told to go deleted them
only when IT had a clean session: B with a clean session got CONNACK 0 and
then the 5 messages of A's session. The same holds when the take-over comes
while the old connection is itself still closing (its last answers not yet
written to a peer that does not read): its queues are closed and deleted at
the take-over, not left to the end of that close.

**A session that is kept outlives its connection, whatever its Clean
Start.** In MQTT 5 Clean Start only says whether the CONNECT starts from an
empty session [MQTT-3.1.2-4]. How long the session lives is its Session
Expiry Interval, the one of the CONNECT or of its DISCONNECT. The close of a
connection deletes its queues only when that interval is 0 (in MQTT 3.1.1,
with a clean session), and the broker deletes them when a kept session
expires. A take-over that keeps the session leaves the queues to the new
connection, and the end of the old one does not touch them:

```text
A  CONNECT x (MQTT 5, Clean Start 1, Session Expiry 300)   CONNACK 0
A  SUBSCRIBE q/# QoS 1, PUBLISH 5 x QoS 1 to q/x            5 PUBLISH, not acked
B  CONNECT x (Clean Start 0, Session Expiry 300; or 3.1.1 clean session 0)
                                                           A taken over; B: CONNACK 1, the 5
B  PUBACK the 5                                            nothing more: no ERROR, no crash
```

Up to 7.30.26 the close of A deleted the queue topics because A had come with
Clean Start 1, its session kept or not: the topics B had open were deleted
under it, and its queue read the freed topic at every backup check (an ERROR
*"json refcount 0"* every second, or a crash once messages were queued and
acknowledged), and a client that sent DISCONNECT and came back keeping the
session got only what was published after it left.

**A broker that stops while connections are still closing** stops clean. A
peer that does not take what is written to it holds its connection in the
`C_TCP` (up to `timeout_stop_tx`, 10 s), and a stop of the yuno
(`kill-yuno`, an update) closes the broker's database before that connection
ends. When its `EV_ON_CLOSE` comes, the broker has no database: it logs the
INFO *"Mqtt connection closed after the broker stopped, its session left as
it is"*, and the session stays in the store as after a crash (not in session:
the next CONNECT of that client id deletes it, and its queues, if it is not
kept). The queues the connection had open are freed, and so is the rest of a
read the bound on the answers had paused. Up to 7.30.26 the broker
kept the pointer of its destroyed treedb and read it there: a use of freed
memory that ended the process at its stop (SIGSEGV), and that any peer was able to
arm by not reading. Also, the queues of such a connection leaked.

**The expiry of a session after a crash of the broker.** A session that is
open has the time 0 in the store, and the next start closes it with the time
of that start. Its Session Expiry counts from there. A broker of 7.33.0 or
before did not write that 0. So a session that it left open in a crash keeps
the time of its previous close, and its Session Expiry counts from that older
time: it can expire too soon. An orderly stop before the update leaves no such
session.

A connection whose transport is STILL stopping when the yuno ends (one the
bound on the answers dropped, waiting `timeout_stop_tx` for its write in
flight, or a subscriber that does not read, whose `C_TCP` holds QoS 0
forwards) gets no `EV_ON_CLOSE` at all: the protocol frees its queues when it
is destroyed, and the session is left as after a crash. Up to 7.30.26 those
queues leaked: 2 x 768 bytes per session, and with a subscriber that does not
read while QoS 0 and QoS 1 publications mix, every QoS 1 message its queue
held (some 20000 blocks with one publisher of 20000 messages). The yuno
ended with *"system memory not free"* and exit 255. For example:

```text
client:  CONNECT, 5 SUBSCRIBEs of 8000 filters (40 KB of SUBACKs), 0xF0, reads nothing
broker:  WARNING "Command unknown or not implemented"; the close waits for the SUBACKs
yuno:    kill-yuno 1.5 s later; the database closes; the client resets the connection
broker:  INFO "Mqtt connection closed after the broker stopped, its session left as it is"
         the yuno ends with no ERROR (was: SIGSEGV)
```

So the treedb is the code's, and no command from outside closes it, the
broker paused or not, with `force` or without (since SDK 7.27.0): the broker
holds its `C_NODE`, its tranger and the msg2db on that tranger, and a close
of a paused broker was a use of freed memory at its next `play-yuno` or
stop. A restart (`kill-yuno` + `run-yuno`) closes and opens it:

```bash
ycommand -c 'pause-yuno id=<broker>'
ycommand -c 'command-yuno id=<broker> service=treedbs command=close-treedb treedb_name=treedb_mqtt_broker'
# -1: <role^name>: cannot close treedb 'treedb_mqtt_broker': the code of the yuno opened it and holds its handles, playing or paused; the yuno's own lifecycle closes it (pause-yuno + play-yuno, or a restart of the yuno)
ycommand -c 'play-yuno id=<broker>'
```

```C
gobj_write_str_attr(gobj, "__username__", gobj_read_str_attr(gobj_yuno(), "__username__"));
json_t *jn_resp = gobj_command(priv->gobj_treedbs,
    "open-treedb",
    json_pack("{s:s, s:i, s:s, s:o, s:b}",
        "filename_mask", "%Y",
        "exit_on_error", 0,
        "treedb_name", priv->treedb_mqtt_broker_name,
        "treedb_schema", jn_treedb_schema_mqtt_broker,
        "impose_c_schema", 1    // the binary imposes its schema
    ),
    gobj    // src: the permission is asked with its __username__
);
```

## Configuration

`C_MQTT_BROKER` (the `mqtt_broker` service):

| Attribute | Default | Purpose |
|-----------|---------|---------|
| `mqtt_persistent_db` | `true` | Must be `true`: the clients, sessions, subscriptions, queues and retained messages live in the treedb. `false` is refused at the start (see [Persistence](#mqtt-broker-persistence)) |
| `enable_new_clients` | `false` | Auto-create unknown clients on connect |
| `enable_acl` | `false` | Enforce per-group publish/subscribe ACLs (see [Authorization](#mqtt-acl)) |
| `deny_subscribes` | — | JSON list of topic filters whose SUBSCRIBE is refused (SUBACK `0x80`), each compared exactly, also as the filter of a shared subscription: `["test/nosubscribe"]` refuses `test/nosubscribe` and `$share/g/test/nosubscribe`. It protects no topic: `test/+` and `#` are other filters and get its messages. To separate topics use the ACL (`enable_acl`) |
| `max_retained_messages` | `0` | Retained messages (topics) the broker keeps, `0` no limit. With a limit, a retained PUBLISH to a new topic past it is delivered and not kept, with one WARNING every 10 s (see [`C_MQTT_BROKER`](../modules/mqtt.md)) |
| `max_retained_payload` | `0` | Largest payload, in bytes, of a retained message the broker keeps, `0` no limit. With a limit, a larger one is delivered and not kept |
| `keys_file` | — | Encryption at rest of the treedb and of the queues of the broker (7.46.0+). Empty: plain stores. See [below](#mqtt-broker-keys-file) |
| `mqtt_service` | *(yuno_role)* | Service name (multi-service) |
| `mqtt_tenant` | *(yuno_name)* | Tenant id (multi-tenant) |
| `on_critical_error` | `2` | Log options of the broker's critical errors (`mqtt_persistent_db` false, a database that cannot be opened, or [keys that do not read all its database](#mqtt-broker-keys-file)): `2` = `LOG_OPT_EXIT_ZERO`, exit 0, no auto-restart. `0` = the yuno stays up, the broker does not play and its commands answer `-1` *"broker not playing"* |
| `__username__` | *(the yuno's)* | `SDF_RD`, not configured: the broker writes the yuno's `__username__` here before it opens its treedb, and `C_TREEDB` asks the permission of the broker's `open-treedb` / `close-treedb` with it (see [above](#mqtt-broker-treedb-user)) |

Session limits are from [`C_AUTHZ`](#gclass-c-authz) (for example `Authz.max_sessions_per_user`,
default 4 in `main.c`).

(mqtt-broker-keys-file)=
**The stores of the broker, encrypted.** With `keys_file` (7.46.0+) the broker encrypts its treedb (the clients, the sessions, the
subscriptions and the retained messages) and its queues (the messages that wait for a client). One file of keys serves the two. Make it
with the agent (`create-store-key name=broker`):

```json
"global": {
    "mqtt_broker.keys_file": "/yuneta/agent/keys/broker.keys"
}
```

When the stores are encrypted and the file is not there, the broker exits with code 0 at its start.

The broker does not play either when the file is an old copy that does not have all the versions of the key. It logs the CRITICAL *"The database of the broker is encrypted, and its keys do not read all of it (keys_file): the broker does not play"*, and exits with code 0. With
`on_critical_error` `0` the yuno stays up, and the commands of the broker answer *"broker not playing"*. A client or a group whose last record is not read is not
in the treedb, and nobody knows what it was denied. Put the last file of keys in its place, and start the yuno again.

After a rotation, send `reload-keys` to its two services:

```bash
ycommand -c 'command-yuno id=<id> service=treedbs command=reload-keys'
ycommand -c 'command-yuno id=<id> service=tranger_queues command=reload-keys'
```

The names of the clients and of the topics of the retained messages stay in clear, because they are the keys of the
records. The users that log in are in the store of [`C_AUTHZ`](#authz-keys-file), with its own setting.

Per-connection limits live on `C_PROT_MQTT2` and apply to each client:

| Attribute | Default | Purpose |
|-----------|---------|---------|
| `max_qos` | `2` | Max QoS allowed for connecting clients |
| `retain_available` | `true` | Allow retained messages (else RETAIN clients are dropped) |
| `max_inflight_messages` | `20` | Outgoing QoS 1/2 in flight (1 = strict in-order, 0 = no maximum of the broker's own: the client's Receive Maximum still applies) |
| `max_inflight_bytes` | `0` | Byte cap on in-flight messages (0 = no limit) |
| `max_queued_messages` | `0` | QoS 1 and 2 messages that wait for a client above the ones in flight. `0`, the default: no maximum, the queue is not bounded. With a maximum, one more is dropped (see [below](#mqtt-broker-queue-limits)) |
| `max_queued_bytes` | `0` | Bytes those waiting messages can take in the store, the size of their records (0 = no limit). The first of the two limits reached drops |
| `message_size_limit` | `0` | Max publish payload accepted (0 = MQTT max) |
| `max_packet_size` | `0` | Max MQTT packet (v5 advertises it). `0`: 256 MB, the limit of MQTT, or the largest memory block of the yuno if it is smaller. It is not advertised |
| `max_keepalive` | `60` | Highest keepalive of an MQTT 5 client: over it, or 0, the broker answers this one and applies it. An MQTT 3.1 or 3.1.1 client keeps the value it asks for, also 0 (no check of the keepalive). To close those that stay silent, set `timeout_inactivity` in their `C_TCP` |
| `max_qos0_unwritten_bytes` | `0` | Memory that can wait in the send queue of a client (`cur_tx_bytes` of its `C_TCP`, plus about 300 bytes per packet) before the QoS 0 messages to it are dropped, with one WARNING and the count in `msgs_dropped_qos0`. `0`, the default: no limit, a subscriber that does not read its socket grows the broker with every QoS 0 message of its filters. Megabytes: `4000000`. See [a subscriber that does not read](#mqtt-qos0-not-read). |
| `max_unwritten_bytes` | `100000` | Memory that the answers to a client (PINGRESP, PUBACK, SUBACK...) can hold in its send queue (`cur_tx_queue` of its `C_TCP`) before its reading is paused until they are written (backpressure): a client that reads is slowed, never dropped, however much it pipelines (1000 QoS 1 in one write, as a client with no in-flight window sends). One that takes nothing during `timeout_close` is dropped with the WARNING *"Mqtt: the peer does not read its answers, connection dropped"*. 0 = no limit. The messages the broker forwards to a subscriber are not answers: they do not count (see the [MQTT page](../modules/mqtt.md)) |

`max_inflight_messages` also bounds the INCOMING QoS 2 messages that wait for
their PUBREL (the receive maximum the broker advertises): a client that sends
more is disconnected (`RECEIVE_MAXIMUM_EXCEEDED`), with one WARNING *"Mqtt:
QoS 2 PUBLISH past max_inflight_messages (Receive Maximum), disconnecting"*
(`client_id`, `max_inflight_messages`, `peername`). Up to 7.30.26 a broker
said nothing of it (an MQTT 3.1.1 client got only the close):

```text
client:  CONNECT (3.1.1), 21 QoS 2 PUBLISH without PUBREL (max_inflight_messages 20)
broker:  PUBREC 1 .. 20; WARNING "Mqtt: QoS 2 PUBLISH past max_inflight_messages
         (Receive Maximum), disconnecting"; the connection closed
```
 When a persistent session is
reloaded with more such messages than that (the limit was lowered between two
connections), the ones beyond it wait QUEUED, and each goes in flight when a
PUBREL frees a slot, as mosquitto does: with ITS OWN packet id, the client's,
and its PUBREC is sent again then. Up to 7.25.4 the broker moved a queued one
when the in-flight list was NOT empty (the quota test was inverted), gave it a
NEW packet id and sent the PUBREC with it: the PUBREL of the client for its own
id found nothing (*"Message not found"*), and the message was never released
to its subscribers. `tests/c/c_mqtt` (`test_mqtt_queued_in`).

The queues of `C_PROT_MQTT2` (`tr2q_mqtt`) are the same on both sides, the
broker's and a client's (a client with `tranger_queues`). The messages above
`max_inflight_messages` are QUEUED: on disk, without their content in memory.

(mqtt-broker-queue-limits)=
**The queue of a subscriber is bounded when a limit is set:
`max_queued_messages`, `max_queued_bytes`.** A subscriber of QoS 1 or 2 that
does not acknowledge, that does not read, or whose persistent session has no
connection, has its messages kept for it. **By default (both 0) there is no
limit**: every message is kept, on disk and, while it is connected, in memory
(376 and 176 bytes for a message of 100: 10000 of them are 3.8 MB and 1.9
MB), for as long as the session lives, and an MQTT 3.1.1 session does not
expire. Set a limit on a broker open to clients that you do not control, in
the `kw` of the `C_PROT_MQTT2` of its input gate:

```json
{
    "name": "(^^__input_port__^^)-(^^__range__^^)",
    "gclass": "C_PROT_MQTT2",
    "kw": {
        "iamServer": true,
        "max_inflight_messages": 20,
        "max_queued_messages": 1000,
        "max_queued_bytes": 50000000
    }
}
```

With a limit, as in mosquitto, a message for a subscriber:

1. goes in flight while there is room: `max_inflight_messages` (20), or the
   Receive Maximum of the client when it is lower.
2. else waits QUEUED, while fewer than `max_queued_messages` wait and they
   take less than `max_queued_bytes` in the store (a limit of 0 is not
   asked).
3. else is DROPPED: it takes no record and no packet id.

A session with no connection has nothing in flight: the two limits bound
every message that waits for it. They are the limits of its last connection
(saved with its queue), and the broker asks them: a session that is away
when the limit is set has none until it connects again.

```text
max_inflight_messages 20, max_queued_messages 1000, a subscriber that acknowledges nothing:
    connected:      20 PUBLISH sent, 1000 queued on disk, the 1021st dropped
    no connection:  1000 kept (the 20 that were in flight are among them), the next dropped
```

So with a limit a slow QoS 1 or 2 subscriber loses what is past it. A
dropped message is not delivered to that subscriber, and nobody is told on
the wire: the publisher's PUBACK or PUBCOMP says the broker took its message
(the other subscribers get it), and MQTT has no packet to tell a subscriber
what it did not get. QoS 0 messages are never queued and are not counted.
`max_queued_bytes` counts what the waiting messages take in the store, the
records (a payload of 64 bytes is a record of about 300: the payload goes in
base64, with the topic, the properties and the other fields of the message).

The log says it ONCE when the dropping starts, a WARNING (`MSGSET_MQTT`)
*"Mqtt: messages to the client past max_queued_messages or max_queued_bytes,
dropped"* (`client_id`, `peername`, `in_flight`, `queued`, `queued_bytes` and
the two limits), and not again per message: they are counted in
`msgs_dropped_queue_full` of the connection's `C_PROT_MQTT2`. An INFO says
the count at the first message taken with the queue empty again (*"Mqtt: the
queue of the client is empty again, messages no longer dropped"*, `dropped`)
or at the close of the connection, and the next time is said again. For a
session with no connection it is the broker's WARNING, *"Mqtt: messages to a
session with no connection past max_queued_messages or max_queued_bytes,
dropped"*, once until the session connects again, and the load of its queue
then says how many (INFO *"Queue loaded: messages were dropped while it was
full, with no connection"*). The retained messages of a SUBSCRIBE whose
connection ends before the broker sends them have the same limits. Up to
7.34.57 they passed them.

With `max_inflight_messages` 0 and a client that announces no Receive
Maximum nothing is ever queued: every message goes in flight, with its
content in memory, and a limit, when one is set, bounds those. Up to 7.33.0
the two attributes were declared (`max_queued_messages` with a default of
1000) and not applied. `tests/c/c_mqtt` (`test_mqtt_queue_limits`).

What these two limits do not bound: the QoS 0 messages forwarded to a
subscriber that does not read wait in the send queue of its `C_TCP`. They
have a limit of their own, `max_qos0_unwritten_bytes`, off by default too
(see [a subscriber that does not read](#mqtt-qos0-not-read)):

```json
"kw": {
    "iamServer": true,
    "max_queued_messages": 1000,
    "max_qos0_unwritten_bytes": 4000000
}
```

- **A message that expires before it is sent gives its slot to the next
  one.** An outgoing message with `expiry_interval` is checked when it goes in
  flight: expired, it is discarded, and the queued messages go in flight while
  there is room and are sent. Up to 7.25.4 nothing moved after an expiry: the
  queued messages waited for more traffic, which possibly never came.
- **No backup while messages are queued.** `tr2q_check_backup()` is called
  every second when nothing is in flight. With messages still queued it does
  nothing and answers `0`. A backup re-creates the topic empty, and a queued
  message keeps only the rowid of its record: after a backup its content was not
  readable any more (*"No message content in queue entry"*, the message
  lost). Up to 7.25.4 the backup was made.
- **A queued message goes in flight with its content.**
  `tr2q_move_from_queued_to_inflight()` reads the content FIRST. When it
  cannot, the message stays queued, with an ERROR *"Cannot load the content of
  a queued message: it stays queued"*, and `-1`. Up to 7.25.4 it was moved in
  flight first: an incoming QoS 2 message then stayed in flight with no content
  and no PUBREC, and nobody completed it.
- **A QoS 2 message received again** (its PUBREC was lost) replaces the copy
  that waits for its PUBREL, found by its PACKET ID in flight or queued: it is
  delivered once [MQTT-4.3.3-10]. A client logs the WARNING *"QoS 2 message
  received again: it replaces the copy waiting for its PUBREL"*. The broker
  logs one per connection, only if the message came without DUP. Up to 7.44.5
  only a message with DUP replaced the copy. Without DUP two copies waited,
  and a later PUBREL delivered the second one. Up to 7.25.4 a client
  searched the copy by the rowid of its queue record: the old copy stayed for
  ever, and the PUBREL of the next message with that packet id delivered the
  stale copy again (an unrelated message whose rowid equalled the id was
  removed instead). A client also logged *"QoS mismatch"* at every QoS 2
  PUBREL (the flag bits of the message were compared with the qos level).

```text
raw broker -> client                      client -> raw broker
PUBLISH 5 'a' (QoS 2)                     PUBREC 5
PUBLISH 5 'a' (QoS 2, DUP)                PUBREC 5      the copy is replaced
PUBREL 5                                  PUBCOMP 5     'a' delivered once
PUBLISH 5 'b' (QoS 2)                     PUBREC 5
PUBREL 5                                  PUBCOMP 5     'b' delivered (7.25.4: 'a' again)
```

`tests/c/c_mqtt` (`test_mqtt_client_queues`: a client against a raw broker)
and `tests/c/tr_queue` (`test_tr2q_queued`).

- **A QoS 2 message leaves the queue after its delivery.** The PUBREL delivers
  the message to the subscribers, and then the broker takes it out of the
  queue. If the process stops between the two, the message comes again after
  the restart. The other order loses it. If the delivery closes the
  connection of its own client, the message was delivered and leaves the queue
  too. Up to 7.44.5 it stayed, and the next PUBREL delivered it again.
- **A reconnection with a smaller window sends every message again.** The
  messages with no ack that do not fit in the new window wait queued. Each
  one is sent again, with DUP and its packet id, when an ack frees a slot. Up
  to 7.44.5 only the ones that fitted at the CONNECT were sent. The others
  took the slots and were not sent until the next connection.

```text
connection 1, Receive Maximum 10          connection 2, Receive Maximum 1
PUBLISH 1 'a'      (no PUBACK)            PUBLISH 1 'a' DUP
PUBLISH 2 'b'      (no PUBACK)            <- PUBACK 1
                                          PUBLISH 2 'b' DUP     (7.44.5: nothing)
```

**The out window is the lower of the two maximums.** A MQTT 5 client says in
its CONNECT how many QoS 1/2 messages it takes unacknowledged (Receive
Maximum). The broker sends at most the lower of that and its own
`max_inflight_messages`. The others wait queued, and each ack sends the next.
With `max_inflight_messages` 0 (no maximum of the broker's own) the client's
Receive Maximum is the limit [MQTT-3.3.4-9]. Up to 7.25.4 the broker checked
only its OWN maximum: with it at 0 it sent every queued message at once, over
the client's Receive Maximum, and the client disconnected (0x93, *Receive
Maximum exceeded*).

```text
max_inflight_messages 0, client Receive Maximum 2, four QoS 1 messages for it:
broker -> PUBLISH 1, PUBLISH 2          (3 and 4 wait)
client -> PUBACK 1, PUBACK 2
broker -> PUBLISH 3, PUBLISH 4
```

**An ack of the wrong kind is a protocol error, not a delivery.** A PUBACK is
the ack of QoS 1, PUBREC/PUBCOMP of QoS 2. An ack of the other QoS (a PUBCOMP
of a QoS 1 message, a PUBACK of a QoS 2 one), or a PUBCOMP of a QoS 2 message
still waiting for its PUBREC, is the PEER's error: a WARNING (`MSGSET_MQTT`,
with `client_id`, `peername`, `mid`, `msg_qos`, `expected_qos`), *"QoS
mismatch"* or *"Unexpected message state for QoS 2"*, the message STAYS in
flight, and the broker answers a MQTT 5 client with DISCONNECT 0x82
(*Protocol Error*) and closes -- as mosquitto (`MOSQ_ERR_PROTOCOL`). The
message is sent again at the next session. An ack of an unknown packet id is a
WARNING too, *"Message not found in trq_out_msgs"*, and nothing else. Up to
7.25.4 the three were ERRORs, and the first two removed the message as
delivered: its QoS 2 exchange was skipped. A PUBREC of a QoS 1 message is the
same *"QoS mismatch"* WARNING and DISCONNECT 0x82 (up to 7.25.20 an ERROR
that named neither the client nor the peer).

```text
broker -> PUBLISH 4 (QoS 1)
client -> PUBCOMP 4          WARNING "QoS mismatch", msg_qos 1, expected_qos 2
broker -> DISCONNECT 0x82    message 4 still pending
```

**A PUBREL of a packet id with no QoS 2 message waiting is answered, not
refused.** Only QoS 2 messages wait for a PUBREL, so a PUBREL of a QoS 1
message, or one repeated after a reconnection, finds nothing: the broker says
*"Message not found"* as a WARNING (`MSGSET_MQTT`, `client_id`, `peername`,
`mid`) and answers PUBCOMP, as mosquitto does. Up to 7.25.20 it was an ERROR
with a stack trace.

```text
client -> PUBLISH 20 (QoS 1)
broker -> PUBACK 20
client -> PUBREL 20          WARNING "Message not found", mid 20
broker -> PUBCOMP 20         the session goes on
```

`tests/c/c_mqtt` (`test_mqtt_out_flight` and `test_mqtt_wrong_ack`: a raw
MQTT 5 client against the broker).

(mqtt-acl)=
## Authorization (publish/subscribe ACL)

Authentication (who the client is) is handled by [`C_AUTHZ`](#gclass-c-authz) —
see [Authentication, authorization, and TLS](../../../yunos/c/yuno_agent/YUNO_AUTH.md). Authorization of
*which topics a client can use* is a separate, broker-local mechanism: a
**per-group topic ACL** stored in the broker's own TreeDB.

The model (model A — group-based ACL in the treedb):

- The `client_groups` topic
  ([`treedb_schema_mqtt_broker.c`](https://github.com/artgins/yunetas/blob/7.48.2/modules/c/mqtt/src/treedb_schema_mqtt_broker.c))
  carries two array columns: **`publish_acl`** and **`subscribe_acl`**, each a
  list of MQTT topic-filter patterns (`+` / `#` wildcards).
- A `clients` row fkeys to one or more `client_groups`. A client is allowed an
  access if **any** of its groups has a pattern matching the topic, using the
  same wildcard logic the broker uses for routing.
- A SUBSCRIBE asks for a filter, not for a topic: a pattern grants it only
  when it covers every topic the filter can match. A `#` asked needs a `#`
  of the pattern, a `+` asked a `+` or a `#`:

  | `subscribe_acl` pattern | Filter asked | |
  |---|---|---|
  | `sensors/+/cmd` | `sensors/gw1/cmd`, `sensors/+/cmd`, `$share/g/sensors/+/cmd` | granted |
  | `sensors/+` | `sensors/#` | refused (up to 7.33.0 granted) |
  | `sensors/gw1/cmd` | `sensors/+/cmd` | refused |
  | `sensors/#` | `sensors/+/cmd`, `sensors/#`, `sensors` | granted |

  A shared subscription is granted by its filter, whatever its group. The
  ACL is asked at the SUBSCRIBE, when a saved session is restored, and when
  the ACL changes. It is not asked at each delivery.

### Posture (backward-compatible, default off)

Enforcement is gated by the `enable_acl` attr on `C_MQTT_BROKER` (default
`false`). The ACL helper allows when:

- `enable_acl` is **off** (default) — no enforcement, allow-all. OR
- the client's groups define **no patterns** for that access — allow-all
  (so adding the columns does not break an existing broker until ACLs are
  authored). Every group that the client names must be there.

With `enable_acl` **on** and patterns authored, a topic must match one of the
client's group patterns. An **unknown client** (with ACL on) is **denied**.
Both PUBLISH and SUBSCRIBE denials are **logged** (never silently dropped).

If the record of a client names a group that is not in the treedb, nobody knows
what that group allowed. The broker logs the WARNING *"ACL: client references
unknown client_group"*, and only a pattern of another group of the client allows a topic. Up to 7.45.0 such a client had all
the topics allowed when its other groups had no patterns. For example,
`gw1` names two groups:

| `g_limited` | `g_open` (no patterns) | `gw1` on `sensors/gw1/up` | `gw1` on `other` |
|---|---|---|---|
| `["sensors/+/up"]` | is there | allowed | denied |
| `["sensors/+/up"]` | is not there | allowed | denied |
| is not there | is there | denied (up to 7.45.0, allowed) | denied (up to 7.45.0, allowed) |

### Wiring

The two sides enforce at the point where each one's outcome is decided, both
through the same `mqtt_acl_check()` helper:

- **PUBLISH** — `C_PROT_MQTT2` decides the publish outcome, so it asks the broker
  over a **direct** `EV_MQTT_ACL_CHECK` event (`0` = allowed / `-1` = denied) —
  a direct `gobj_send_event`, not a publish (the published path runs through the
  intermediate `C_CHANNEL` / `C_IOGATE`, which do not carry the event). A denied
  publish is rejected with `MQTT_RC_NOT_AUTHORIZED`. If no `C_MQTT_BROKER`
  service is found the protocol **fails open** (allows) with a warning.
- **SUBSCRIBE** — the per-topic SUBACK reason is built in the broker's
  `ac_mqtt_subscribe`, so the check lives there (alongside the existing
  `deny_subscribes` gate), calling `mqtt_acl_check(..., "read")` directly per
  requested filter. A denied filter is **not** added and its SUBACK reason is
  `MQTT_RC_NOT_AUTHORIZED` (v5) / `0x80` (v3.x). The rest of the SUBSCRIBE
  succeeds (per-topic, as MQTT requires).
- **WILL** -- the will is a publish the broker makes for the client, so it
  goes through `mqtt_acl_check(..., "write")` when it is sent (at the
  client's unclean end), with the ACL in force then. A refused will is not
  published, with the warning *"Will message refused by the ACL: not
  published"*. Up to 7.25.22 it bypassed the ACL: a client was able to publish, as
  its will, to a topic its groups refused.

```{warning}
The ACL is keyed by the `client_id` the client chooses in its CONNECT, and
no client is bound to the user that authenticated it: the `clients` topic
has no user link, and CONNECT compares nothing. Any authenticated user can
connect with another client's `client_id` and get its groups. Until the
model binds clients to users, the ACL separates TOPICS, not USERS -- one
tenant's devices on a broker of their own, not tenants sharing a broker.

    # a device of tenant A, authenticated as user "a", CONNECTs as
    # client_id "tenant-b-gw1": it gets tenant B's groups and ACL
```

```{note}
`enable_acl` is off by default, and to turn it on is a decision of each
deployment. A group with no patterns allows all the topics, so give patterns
to each group that you want to limit.
```

### Authoring an ACL

```bash
# 1. Give a group its patterns (in the treedb of the broker):
ycommand -c 'command-yuno id=<id> service=treedb_mqtt_broker command=update-node topic_name=client_groups record={"id":"g_limited","publish_acl":["sensors/+/up"],"subscribe_acl":["sensors/+/cmd"]} options={"create":1}'

# 2. Link the client to the group (parent_topic^parent_id^hook):
ycommand -c 'command-yuno id=<id> service=treedb_mqtt_broker command=link-nodes parent_ref=client_groups^g_limited^clients child_ref=clients^<client_id>'

# 3. Write enable_acl. It is saved, and it needs no restart:
ycommand -c 'command-yuno id=<id> service=__yuno__ command=write-attr gobj_name=mqtt_broker attribute=enable_acl value=1'
```

### A change of the ACL with the clients connected

A change reaches the subscriptions that are alive, with no restart. The broker
asks the read ACL again for what each client holds, and removes the
subscriptions that it refuses now. It does this after each of these changes:

| Change | Clients that the broker asks |
|---|---|
| `subscribe_acl` of a record of `client_groups` changes, or a group is created with one | The clients of that group |
| Another column of a group changes | None. All, if `set-link-events` of the treedb is off |
| A group is deleted | All |
| A client is linked to a group, or unlinked from it | That client. All, if `set-link-events` of the treedb is off |
| A record of `clients` is deleted | That client. An unknown client holds nothing |
| `enable_acl` is written `true` | All |

What a removed subscription means:

- The client stays connected, and MQTT has no message to tell it. The broker
  logs one WARNING for each change, with the first 20 subscriptions:

  ```text
  "msg": "Subscriptions refused now by the ACL, which changed: removed",
  "clients": 2, "subscriptions": 3, "first": "['gw1 sensors/+/cmd', ...]"
  ```
- A persistent session loses the filter in its record too.
- The filter still counts in `max_subscriptions_per_client` until the client
  sends its UNSUBSCRIBE or closes the connection.
- The messages that are already in the queue of the client are delivered.
- If you give the permission back, the client must subscribe again.

To move a client to another group, link it to the new group first. Then unlink
it from the old one:

```bash
ycommand -c 'command-yuno id=<id> service=treedb_mqtt_broker command=link-nodes parent_ref=client_groups^g_new^clients child_ref=clients^gw1'
ycommand -c 'command-yuno id=<id> service=treedb_mqtt_broker command=unlink-nodes parent_ref=client_groups^g_limited^clients child_ref=clients^gw1'
```

In the other order, the client has no group between the two commands. A client
with no patterns has all the topics allowed. The other groups of the client
can also refuse a filter for that moment, and then its subscription is lost.

Two changes do not reach the subscriptions that are alive:

- `deny_subscribes` is configuration of the broker. A new value starts to work
  at the next start.
- `activate-snap` changes what the treedb loads the next time that it is
  opened. Then the broker asks the ACL for each session that it loads.

`tests/c/c_mqtt/acl_live` does each one of these changes with raw clients.

A group with empty `publish_acl`/`subscribe_acl` keeps allow-all for that access
(useful for an unrestricted `g_open` group while others are constrained).

Regression test: [`tests/c/c_mqtt/acl`](https://github.com/artgins/yunetas/blob/7.48.2/tests/c/c_mqtt/acl)
(`main_acl.c` + `c_acl.c`) drives `EV_MQTT_ACL_CHECK` at an embedded broker —
the exact path the protocol gate uses — across matching/non-matching publish and
subscribe, `#` wildcard (incl. the parent level), the two allow-all fallbacks,
the unknown-client deny, and a client whose group is not there.
[`tests/c/c_mqtt/sub_acl`](https://github.com/artgins/yunetas/blob/7.48.2/tests/c/c_mqtt)
(`main_sub_acl.c` + `c_sub_acl.c`) does it with raw clients: the SUBACK code
of each filter, and what each subscriber gets afterwards.

(mqtt-broker-users-sync)=
### The users of the treedb and the users of authz

The topic `users` of the broker's treedb (`treedb_mqtt_broker`) is kept in
step with the users of [`C_AUTHZ`](#gclass-c-authz). The broker subscribes to
`EV_TREEDB_NODE_CREATED` / `_UPDATED` / `_DELETED` of its treedb, and a change
of `users` becomes the administration of an authz user:

| Change in `treedb_mqtt_broker.users` | What the broker asks authz |
|---|---|
| a user created | `EV_ADD_USER`, role `roles^user-<mqtt_service>^users` (when the user has no role yet) |
| `enabled` written | `EV_ADD_USER` with `disabled` = `!enabled` |
| a user deleted | `EV_REJECT_USER` with `disabled` true: the user is disabled and its sessions are dropped |

```bash
# Disable a user of the broker: authz disables it and drops its sessions
ycommand -c 'command-yuno id=<yuno> service=<mqtt_service> command=update-node \
    topic_name=users record={"id":"dev1","enabled":false}'
```

**Only the events published by the broker's own treedb are obeyed.** The three
names are public (they are output events of `C_NODE`), so a peer of a gate of
the broker (an ievent session of its `__top_side__`, with any role) can send
them, and `C_IOGATE` publishes them again as its own. Such an event is refused
(the action answers `-1`, authz is not asked) with a WARNING (`msgset`
`Auth`) that names the `src`, the channel and the user of the session, said
once every 10 seconds, and the
next one carries `suppressed`, the count of the ones not said:

```json
{"msgset": "Auth", "msg": "treedb event not published by the treedb of the broker, refused",
 "event": "EV_TREEDB_NODE_DELETED", "src": "C_IOGATE^__top_side__", "channel": "input-2",
 "username": "dev1", "suppressed": 0}
```

Up to 7.30.26 they were obeyed: one frame disabled any user of authz
(`admin` too, persistent, its sessions dropped), re-enabled a disabled one, or
created a user. Regression test: `tests/c/c_mqtt` `broker_treedb_src`.

## Commands

| Command | Description |
|---------|-------------|
| `list-channels` | Input channels of connected devices |
| `list-sessions` | Active/persistent sessions |
| `list-queues` | Per-client message queues: the names, or with `queue=<name>` the messages of one (`level=0..3`, `pending=1`, `qos=`, and the conditions add up: `qos=1` lists the PENDING QoS 1 messages, `pending=0 qos=1` the delivered ones) |
| `normal-subs` / `shared-subs` | List normal / shared (`$share`) subscribers |
| `flatten-subs` | Flattened subscriber view |
| `list-retains` / `remove-retains` | List / remove retained messages (note: `#` shown as `/`) |
| `clean-queues` | Drop non-persistent, not-in-use sessions and their queues |
| `authzs` | Authorization help |
| `help` | Command help |

`list-queues queue=<name>` of a queue that exists and cannot be opened (its
`keys/` cannot be listed) answers `-1`, *"cannot open the queue '\<name>', see
the log"*. One whose messages cannot all be read answers `-1` with the messages
it read, *"the list is PARTIAL"*. Up to 7.25.4 both answered `0`: an empty, or
a short, queue. A store whose topics cannot be listed answers `-1` for
`list-queues` (*"cannot list the topics of the store, see the log"*) and
`clean-queues` (*"cannot list the topics of the store, nothing cleaned, see the
log"*). The cause (`errno`) is in the ERROR *"Cannot list the topics of the
store"* that the log carries. Up to 7.25.4 both answered an empty list with
`0`.

```bash
ycommand -c 'command-yuno id=<id> service=mqtt_broker command=list-queues queue=client1 level=3'
ycommand -c 'command-yuno id=<id> service=mqtt_broker command=list-queues queue=client1-OUT qos=1'             # the QoS 1 messages still to deliver
ycommand -c 'command-yuno id=<id> service=mqtt_broker command=list-queues queue=client1-OUT pending=0 qos=1'   # the QoS 1 messages delivered
```

Up to 7.25.4 `qos=` replaced the condition of `pending=1` (the default): it
listed the delivered messages of that QoS too, a backlog that did not exist.

## Debugging

| GClass | Level | Shows |
|--------|-------|-------|
| `C_MQTT_BROKER` | `messages` / `messages2` | Broker-level message flow (verbose / icon form) |
| `C_PROT_MQTT2` | `traffic` | MQTT packets in/out (no payload) |
| `C_PROT_MQTT2` | `traffic-payload` | Include payload bytes |
| `C_PROT_MQTT2` | `show-decode` | Decoded packet structure (a CONNECT shows the username and the password's LENGTH, never the password) |
| `C_PROT_MQTT2` | `messages2` | Simplified per-packet trace (icons) |

Enable with
`ycommand command-yuno id=<id> service=__yuno__ command=set-gclass-trace gclass=<G> set=1 level=<L>`.

## Tests

Three batteries in
[`yunos/c/mqtt_broker/tests/`](https://github.com/artgins/yunetas/tree/7.48.2/yunos/c/mqtt_broker/tests),
one per directory. `tests/mqtt_broker.json` is the broker configuration of all three:

| Directory | What it is | Result |
|-----------|------------|--------|
| `hivemq/` | HiveMQ MQTT CLI: its spec compliance checks (MQTT 3.1.1 and 5.0), functional tests and performance | 25 of 25 |
| `connect_disconnect/` | Raw-packet CONNECT / DISCONNECT edge cases (Python) | 22 of 22 |
| `mosquitto/` | Eclipse Mosquitto's own broker test suite (below) | 83 pass |

```bash
cd yunos/c/mqtt_broker/tests
rm -rf /tmp/mqtt_broker_test
mqtt_broker --config-file=mqtt_broker.json &         # listens on 1810

(cd hivemq && ./run_hivemq_tests.sh)                 # downloads mqtt-cli.jar if missing (Java 11+)
(cd connect_disconnect && ./test_connect_disconnect.sh)
kill -INT %1
```

### Conformance: Mosquitto's test suite

Eclipse Mosquitto's own broker tests (about 270, in Python) run against
`mqtt_broker` through a stand-in for the `mosquitto` binary. The scripts, the
stand-in and the reference results are in
[`yunos/c/mqtt_broker/tests/mosquitto/`](https://github.com/artgins/yunetas/tree/7.48.2/yunos/c/mqtt_broker/tests/mosquitto).
The suite itself is fetched at a pinned commit, not copied into the repository.

```bash
cd yunos/c/mqtt_broker/tests/mosquitto
./setup.sh          # once: fetch Mosquitto's test/ and patch it
./run_all.sh        # every test, one at a time; prints changes against baseline.txt
./run_all.sh 05-session-expiry-v5.py    # one test
```

With Mosquitto 2.1.2, 83 of the 270 tests pass. 105 are skipped because they test a
feature this broker does not have (TLS, websockets, plugins, bridges...), and most of
the other failures are of the same kind. The 10 left expect a choice the spec leaves
to the server, such as the SUBACK before the retained messages (MQTT-3.8.4). The
README of the directory lists them, with what the stand-in translates and how to
debug one test.
