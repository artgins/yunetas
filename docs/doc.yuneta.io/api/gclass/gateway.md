# Gateway GClasses

Message routing, multiplexing, and persistent queuing.

**Source:** `kernel/c/root-linux/src/c_channel.c`, `c_iogate.c`,
`c_qiogate.c`, `c_mqiogate.c`

---

(gclass-c-channel)=
## C_CHANNEL

Base communication channel — wraps a transport + protocol stack into a
single open/closed abstraction with message-rate statistics.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_CLOSED`, `ST_OPENED` |
| **Input events** | `EV_ON_MESSAGE`, `EV_SEND_MESSAGE`, `EV_ON_OPEN`, `EV_ON_CLOSE`, `EV_DROP` |
| **Output events** | `EV_ON_MESSAGE`, `EV_ON_OPEN`, `EV_ON_CLOSE` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `opened` | `bool` | Channel state (read-only). |
| `connection` | `integer` | The number of the connection that the channel holds now (read-only, 7.32.3+). Each open gives a new number, never repeated in the yuno. `0`: the channel never opened. |
| `subscriber` | `pointer` | Gobj receiving output events. |
| `txMsgsec` / `rxMsgsec` | `integer` | Current message rate per second (stats). |
| `maxtxMsgsec` / `maxrxMsgsec` | `integer` | Peak message rates (stats). |

### Message rates

The rates of `C_CHANNEL` and `C_IOGATE` are computed when their stats are
read: the messages since the previous computation, divided by the time
elapsed in milliseconds. A read less than a second after the previous one
answers the last rates and does not move the window. So the rate is exact
over any interval of a second or more, and two readers share one window
(each sees the rate since the other's read). Up to 7.25.21 the time was taken
in whole seconds (a read after 1.9 s divided by 1: +90 %), and every read
moved the window, so the messages of a read under a second went into no
rate.

What the design does not do, by choice (there is no timer: a gate nobody
reads costs nothing):

- The window is as wide as the reader's interval: a reader every 60 s gets
  the average of those 60 s, and a burst of one second inside them is
  diluted.
- The maxima (`maxtxMsgsec` / `maxrxMsgsec`) move only when a window closes,
  so they are maxima of the readers' windows, not of any second.
- The messages before the first read go into no rate: the first read opens
  the window.

A rate per second whatever the readers do needs a tick of its own, as the
control center keeps (its `timeout` attr).

A `C_CHANNEL` read by its parent (a gate) answers its BARE counters, which
the gate merges into its own stats.

### An answer that comes later (`connection`)

The channels of a gate are a pool. When a client leaves, its channel
closes, and the next client that connects takes it, name included. So the
name of a channel says who holds it NOW, not who asked. A gclass that
answers later keeps the `connection` of the channel when the request comes
in. Before it answers, it makes sure that the channel is open and holds the
same connection. Else the client that asked is gone, and the answer goes to
nobody. `C_IDP_KEYCLOAK` does this (7.32.3+):

```c
/*  When the request comes in  */
json_int_t asked = gobj_read_integer_attr(channel, "connection");

/*  When the answer is ready: the same connection, still open  */
if(gobj_read_bool_attr(channel, "opened") &&
        gobj_read_integer_attr(channel, "connection") == asked) {
    gobj_send_event(channel, EV_SEND_IEV, iev, gobj);
} else {
    KW_DECREF(iev)      // and say it: the work was done, the answer is lost
}
```

The agent (`__session__`) and the control center (`cc_connection`) keep a
number of their own in the user data of their channels, for the same reason.

---

(gclass-c-iogate)=
## C_IOGATE

I/O gate — routes messages between channels and upper-layer destinations.
Supports one-at-a-time (rotated) or broadcast delivery.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |
| **Input events** | `EV_ON_MESSAGE`, `EV_SEND_MESSAGE`, `EV_ON_IEV_MESSAGE`, `EV_SEND_IEV`, `EV_ON_OPEN`, `EV_ON_CLOSE`, `EV_DROP`, `EV_STOPPED` |
| **Output events** | `EV_ON_MESSAGE`, `EV_ON_OPEN`, `EV_ON_CLOSE` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `persistent_channels` | `bool` | Keep channels alive across reconnections. |
| `send_type` | `integer` | `0` = rotated one-at-a-time, `1` = broadcast to all. A kw can choose for itself with `__send_type__`. |

### Send to all

With `send_type` 1 every open channel gets the message. A message in a
gbuffer is read out by the channel that sends it (`C_PROT_TCP4H` appends it
to its frame), so every open channel but the last gets a COPY of what is
left to read -- with its secret flag, label and address -- and the last one
takes the original gbuffer. So a sender that kept a reference to that
gbuffer finds it read out after a send to all, as after a send to one. A
kw without a gbuffer is shared (`kw_incref()`). Up to 7.25.20 the gbuffer was
shared: the first channel sent the message, and the others an empty frame,
which a `C_PROT_TCP4H` peer drops the connection on (*"frame_length cannot be
0"*).

```C
gbuffer_t *gbuf = gbuffer_create(len, len);
gbuffer_append(gbuf, data, len);
gobj_send_event(gate, EV_SEND_MESSAGE,
    json_pack("{s:I, s:i}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf,     // the kw owns it
        "__send_type__", 1                          // to every open channel
    ),
    gobj
);
```

`tests/c/c_tcp` (`test8`).

`__send_type__` is a key of the yuno, like `__temp__`: the kw of a send is
built by the yuno's own code, never taken from a peer (see
[`iev_create_from_gbuffer()`](#iev_create_from_gbuffer)), so the frontier does
not delete it.

### The channel of a message

What the gate publishes (`EV_ON_MESSAGE`, `EV_ON_OPEN`, `EV_ON_CLOSE`, and
the event of an `EV_ON_IEV_MESSAGE`) carries the channel it came in by, in
`__temp__`: `channel`, its name, and `channel_gobj`, its pointer. A send
(`EV_SEND_MESSAGE`, `EV_SEND_IEV`) whose kw carries them goes to that
channel, so an answer goes back by the channel of its request:

```C
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    // kw: {"gbuffer": ..., "__temp__": {"channel": "input-1", "channel_gobj": ...}}
    json_t *kw_answer = json_pack("{s:I, s:O}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf_answer,
        "__temp__", json_object_get(kw, "__temp__")
    );
    gobj_send_event(src, EV_SEND_MESSAGE, kw_answer, gobj);   // to input-1
    KW_DECREF(kw)
    return 0;
}
```

`__temp__` is local to the yuno: a peer's is dropped when its frame is
decoded, and it is left out of every frame sent (7.30.27+, see
[`iev_create_from_gbuffer()`](#iev_create_from_gbuffer)). So a `__temp__`
that is not a dict was put by code of this yuno: the gate replaces it, with
one ERROR, *"__temp__ of a message is not a dict, replaced"* (7.30.27+. Up to
7.30.26, it was two ERRORs and the value stayed, and the subscriber read it as
the channel).

The event of an `EV_ON_IEV_MESSAGE` is one a peer sent, and the gate
publishes it as its own. So a peer can never name an event the transport
publishes itself (`EV_ON_OPEN`, `EV_ON_CLOSE`, `EV_ON_MESSAGE`, ...), nor
an event a treedb publishes (`EV_TREEDB_NODE_CREATED`, `_UPDATED`,
`_DELETED`, `_LINKED`, `_UNLINKED`: the gate's subscriber is often subscribed
to its own treedb too, and cannot tell the two apart): the session refuses
it before it gets here (7.30.27+, see
[`C_IEVENT_SRV`](#gclass-c-ievent-srv), "A frame the gate cannot route").

And an event of a peer that no subscriber of the gate takes in its current
state (no action for it there, no `mt_inject_event`) is refused by the gate:
the frame is dropped, the channel stays, and the subscriber never sees it. If
one subscriber takes it, the gate publishes it (7.45.0+. Before, one
subscriber that did not take it was enough to drop it for all). The subscriber is often the yuno's main gclass, subscribed to every
event of the gate, and a peer can name any event some gclass has as public.
Said with a WARNING at most once per 10 s per channel, `suppressed` the ones
not said since. The rest are said, once, when the channel closes or the gate
stops (7.30.27+). Up to 7.30.26 each such frame was an *"Event NOT DEFINED in
state"* in the subscriber, an ERROR with a stack: 200 frames were 200 stacks
and over 1 MB of log. The same event sent by the yuno's own code is still that
loud error. The check is
[`gobj_find_subscriber_refusing_event()`](#gobj_find_subscriber_refusing_event).

```text
WARNING "event of a peer the yuno does not take now, refused",
    "event": "EV_TRANGER_RECORD_ADDED", "subscriber": "C_AGENT^agent",
    "state": "ST_IDLE", "channel": "input-3", "peername": "10.0.0.7:51200",
    "username": "operator@example.com", "suppressed": 0
INFO "Events of a peer refused, not said", "why": "the channel closed",
    "channel": "input-3", "not_said": 199
```

A send with no channel to go to (none named, none open) is refused with
*"No channel FOUND to send"*, an ERROR said once every 1000 in a row, per
gate, its `repeated` the ones not said since the last one. A send to all
channels (`__send_type__` 1) that finds none goes through the same brake. A
drop (`EV_DROP`) of a channel name the gate does not have (*"channel NOT
FOUND"*) has a brake of its own, so a drop never hides the first send of an
outage, nor counts as one of its sends. The run ends when a send finds a
channel (for the drops, when a drop finds its channel), or when the gate
stops: then ONE INFO says it (*"Sends with no channel ended"*, *"Drops of a
channel not found ended"*), with the whole run and the ones the brake did not
say, and the count starts again, so a new outage is said at once (7.30.27+.
Up to 7.30.26, every send said it, the send to all with a stack, and nothing
said the end of the run):

```text
ERROR: {"msg": "No channel FOUND to send", "event": "EV_SEND_MESSAGE", "repeated": 0, ...}
ERROR: {"msg": "No channel FOUND to send", "event": "EV_SEND_MESSAGE", "repeated": 999, ...}
INFO:  {"msg": "Sends with no channel ended", "why": "a channel found to send", "without_channel": 1500, "not_said": 499, ...}
```

The messages that the gate failed to send are counted in its stats,
`txMsgsNoChannel` (a drop is not a message).

### Drop a channel after its last message

An `EV_DROP` to the gate closes the channel of its `__temp__`, or all the open channels if
it names none. It closes at once, and the peer can lose the last messages. To close after
the peer gets them, add `after_tx` (since 7.40.0):

```C
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    json_t *kw_answer = json_pack("{s:I, s:O}",
        "gbuffer", (json_int_t)(uintptr_t)gbuf_answer,
        "__temp__", json_object_get(kw, "__temp__")
    );
    gobj_send_event(src, EV_SEND_MESSAGE, kw_answer, gobj);

    json_t *kw_drop = json_pack("{s:b, s:O}",
        "after_tx", 1,
        "__temp__", json_object_get(kw, "__temp__")
    );
    gobj_send_event(src, EV_DROP, kw_drop, gobj);
    KW_DECREF(kw)
    return 0;
}
```

The gate, `C_CHANNEL` and the protocols `C_WEBSOCKET`, `C_PROT_TCP4H` and `C_PROT_RAW` pass
it down to the `C_TCP`, which does the work (see
[*A drop after what is held is sent*](#gclass-c-tcp)). `C_PROT_MQTT2` always closes this
way, with `after_tx` or without it.

`tests/c/c_iogate_channel`.

### Commands

| Command | Description |
|---------|-------------|
| `view-channels` | List managed channels and their state. |
| `enable-channel` / `disable-channel` | Enable or disable a channel. |
| `trace-on-channel` / `trace-off-channel` | Toggle tracing on a channel. |
| `reset-stats-channel` | Reset channel statistics. |

### Stats

`stats-yuno` on a `C_IOGATE` service answers the usual envelope, with the
gate's counters and rates under `data`. Up to 7.25.21 its `mt_stats` returned
the bare counters and the command answered `-1` with no comment (the same
for `C_QIOGATE`).

```bash
ycommand -c 'stats-yuno id=<id> service=__input_side__'
# {"result": 0, "data": {"txMsgs": 1519, "rxMsgs": 1520, "txMsgsec": 12, "rxMsgsec": 12, ..., "txMsgsNoChannel": 0}}
```

From C, a parent reads it the same way:

```C
json_t *jn_stats = gobj_stats(gobj_gate, NULL, 0, gobj);
json_t *jn_data = kw_get_dict(gobj, jn_stats, "data", 0, 0);   // the counters
json_int_t txMsgs = kw_get_int(gobj, jn_data, "txMsgs", 0, 0);
JSON_DECREF(jn_stats)
```

---

(gclass-c-qiogate)=
## C_QIOGATE

Queued I/O gate — extends C_IOGATE with **persistent message queuing**
backed by timeranger. Provides ack-based delivery with automatic retry.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |
| **Input events** | same as C_IOGATE + `EV_TIMEOUT` |
| **Output events** | same as C_IOGATE + `EV_QUEUE_SYNCED` (see [*When is a message in the disk?*](#c-qiogate-synced)) |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `tranger_path` | `string` | Path for the timeranger queue storage. |
| `tranger_database` | `string` | Database name. |
| `topic_name` | `string` | Queue topic name. |
| `max_pending_acks` | `integer` | The window: the most messages sent and not acked yet (default `10000`). A message that does not fit waits in the queue, and an ack sends the next one. Make it cover what arrives while an ack returns, with room for peaks: a gate that takes 6,700 messages/s, with acks that take up to 1 s under load and peaks of 25,000 in flight, needs `50000`. `0` is NO limit, not "none": every message goes to the bottom side as it arrives, a slow peer makes the transmit queue of `C_TCP` grow in memory without a bound, a peer that connects again gets the whole queue at once, and a crash of the peer duplicates all that was in flight. It is also in the stats (7.34.37+), next to `pending_acks`. Example: `'kw': {'max_pending_acks': 50000}`. |
| `max_cached_msgs` | `integer` | Messages queued and not sent yet whose json is kept in memory (default `50000`, 7.34.24+). A message that is not sent at once (the window full, the bottom side closed) is sent from memory when its turn comes. Over this number it is read back from the disk and parsed. `0`: none is kept. Example: `'kw': {'max_cached_msgs': 100000}`. |
| `max_cached_bytes` | `integer` | The most bytes of those messages kept in memory, counted as their size in the queue's store (default `67108864`, 64 MB, 7.34.25+). The json in memory takes more than its text. A message that does not fit is read back from the disk at its send. Both limits apply: a gate of messages of tens of KB (a whole controller in one message) is held by this one. `0`: none is kept. Example: `'kw': {'max_cached_bytes': 268435456}`. |
| `timeout_ack` | `integer` | Ack timeout in seconds. |
| `timeout_poll` | `integer` | Poll of the queue, in milliseconds (default `1000`): it resends what waits for its ack and checks the backup. `0` or less is raised to 1000 ms with a WARNING, at start and when code writes it later (*"timeout_poll 0 or less never polls, the floor is used"*): up to 7.26.9 such a gate never resent anything. Example: `'kw': {'timeout_poll': 2000}`. |
| `backup_queue_size` | `integer` | Backup retention size. |
| `alert_queue_size` | `integer` | Queue size step for alerts (default `2000`, `0`: no alert): at each step the queue climbs, the gate logs an ERROR (*"ALERT Queuing N msgs"*) and sends an email through the `emailsender` service of its yuno, at most one a minute for each gate (see [*The email of an alert*](#c-qiogate-alert-email)). A step is alerted again only after the queue went half a step below it: with `1000`, an alert at 10000, none while the queue swings 9999 <-> 10000, and a new one at 10000 only after it fell below 9500. Example: `'kw': {'alert_queue_size': 1000}`. Up to 7.30.3 the test was "the size is a multiple of it", so a queue that swung around a multiple alerted at every message that landed on it, and one gate's email silenced the others' for a minute. |
| `alert_to` | `string` | The destination of the email of the alerts (default empty: the email has no destination, and `emailsender` does not deliver it). Example: `'kw': {'alert_to': 'ops@example.com'}`. |
| `disable_alert` | `boolean` | No alert at all, neither the ERROR nor the email (default `false`). For the gates of a test, which fill their queue on purpose. Example: `'kw': {'alert_queue_size': 1000, 'disable_alert': true}`. |
| `min_free_disk_percentage` | `integer` | The gate refuses new messages while the disk of `tranger_path` has less free space than this, in percent (default `10`). `0` or less: it refuses them only when the queue cannot save one. Example: `'kw': {'min_free_disk_percentage': 5}`. |
| `msgs_in_queue` | `integer` (stats) | Messages in the queue, not acked yet: a gauge, read live. |
| `pending_acks` | `integer` (stats) | Messages sent and waiting for their ack: a gauge, read live. |
| `dropped_msgs` | `integer` (stats) | Messages refused because the queue failed to save them, or failed to open, since the yuno started. |
| `batch_msgs` | `integer` | Messages sent in one frame (default `1`, 7.34.26+): `{"__trq_batch__": [msg, ...]}`, each message as a plain frame sends it, with its `__md_trq__`. `1`: one frame each, as always. Raise it only when the peer reads batches ([`trq_frame_msgs()`](<#trq_frame_msgs>)): a peer that does not takes a batch for one strange message. With more than 1, a new message goes at the end of the turn of the loop, with the others of that turn. It is also in the stats (7.34.37+), next to `batch_frames`. Example: `'kw': {'batch_msgs': 100}`. |
| `batch_max_bytes` | `integer` | The most bytes of the messages of one batch, counted as their size in the queue's store (default `1048576`): a batch ends at `batch_msgs` messages or at this size. A batch of one message goes as a plain frame. Example: `'kw': {'batch_max_bytes': 262144}`. |
| `batch_frames` | `integer` (stats) | Frames of more than one message sent, since the yuno started. |
| `save_batch_msgs` | `integer` | Messages saved in the store of the queue with one write (default `1`: each one is saved when it arrives). See [*Saves in batches*](#c-qiogate-save-batch). It is also in the stats, next to `batch_saves`. Example: `'kw': {'save_batch_msgs': 100}`. |
| `batch_saves` | `integer` (stats) | Saves of more than one message, since the yuno started. |
| `msgs_cached` | `integer` (stats) | Messages not sent yet whose json is in memory: a gauge, up to `max_cached_msgs`. |
| `msgs_cached_bytes` | `integer` (stats) | Their size in the queue's store: a gauge, up to `max_cached_bytes`. |
| `msgs_read_from_disk` | `integer` (stats) | Messages sent with their json read back from the disk, since the yuno started: a backlog bigger than `max_cached_msgs`, the messages loaded at the start, and the messages sent again after the bottom side closed. |
| `keys_file` | `string` | `SDF_RD`, default `""`: a plain queue. Encryption at rest: the [`keys_file`](#c-tranger-keys-file) of the tranger of the queue. See [*An encrypted queue*](#c-qiogate-keys-file). |
| `groups_keys_dir`, `groups_autocreate`, `topic_groups` | `string`, `bool`, `dict` | The [groups](#c-tranger-groups) of the tranger of the queue, as they are there. Example: `'topic_groups': {'msgs': 'tenant1'}`. |
| `sync_ms` | `integer` | `SDF_RD`, default `0`: never. The [`sync_ms`](#c-tranger-sync-ms) of the tranger of the queue, for a power cut. Example: `'kw': {'sync_ms': 1000}`. |
| `exitOnError` | `integer` | What a queue that cannot be opened at the start does to the yuno (default `-1`). Not `0`: one ERROR, *"Queue cannot be opened: exiting"*, and the yuno exits with this code (`-1`: its watcher launches it again). `0`: the gate degrades and the yuno goes on (see *A queue that cannot be opened*). Example: `'kw': {'exitOnError': 0}`. |
| `acks_waiting` | `integer` (stats) | Messages queued whose sender waits to hear that they are in the disk ([`EV_QUEUE_SYNCED`](#c-qiogate-synced)): a gauge, read live. |
| `queue_ready` | `bool` (stats) | The queue is open. False while stopped, and when it failed to open at the start with `exitOnError` `0` (see *A queue that cannot be opened*). |

`msgs_in_queue` and `pending_acks` are stats attributes, so they are in the
stats of the gate itself and in those of a `C_MQIOGATE` above it, one entry
per child (up to 7.25.21 only the gate's own `mt_stats` said them, which a
`C_MQIOGATE` never asks: the size of a persistent link's queue was not readable
through it).

`max_pending_acks` and `batch_msgs` are in the stats too (7.34.37+). So one
answer gives each figure with its limit: `pending_acks` with
`max_pending_acks`, and `batch_frames` with `batch_msgs`. Up to 7.34.36 the two
limits were only attributes, and only `view-attrs` showed them.

```bash
ycommand -c 'stats-yuno id=<id> service=__output_side__'
# {"output-qiogate-sensors": {"msgs_in_queue": 12, "pending_acks": 3, "max_pending_acks": 10000, "dropped_msgs": 0, "batch_msgs": 1, ...}, ...}
```

**An ack is the peer's data.** The gate sends each message with its
`__md_trq__` (`__msg_rowid__`, `__msg_t__`), and the peer answers it back
with a `result` ([`trq_answer()`](<#trq_answer>)):

```json
{"__md_trq__": {"__msg_rowid__": 12, "__msg_md_rowid__": 12, "__msg_t__": 1764856800, "result": 0}}
```

An ack that names no message of the queue is refused with a WARNING,
*"Ack of a peer refused: it names no message of the queue"* (`why`,
`peername`, `rowid`, `t`), at most one a minute, with the acks refused since
the last one (`acks`): a frame with no `__md_trq__`, one whose rowid or time
is 0 or is not a number, and one that names a message that is not in the
queue and that the disk does not know as acked. An ack of a message acked
before (sent again, and acked twice) is nothing, as always. Up to 7.33.0 a
frame without metadata was nine ERRORs, eight with a stack. An ack with a
rowid and a time that are not 0 and are no record's is refused the same way:
the queue answers it itself
([`trq_check_pending_rowid()`](<#trq_check_pending_rowid>), -1), with no log
of timeranger2. Until then each such frame was a critical with a stack, as
of a damaged store (*"Cannot read record metadata, short read"*, *"__t__
not match"*):

```json
{"__md_trq__": {"__msg_rowid__": 999999, "__msg_t__": 1764856800, "result": 0}}
```

(c-qiogate-alert-email)=
### The email of an alert

The email goes through the `emailsender` service of the yuno, so the yuno must
declare that service:

```json
{
    "yuno": {
        "required_services": ["emailsender"]
    },
    "global": {
        "C_QIOGATE.alert_to": "ops@example.com"
    }
}
```

If the link to `emailsender` is down, the email waits in memory and goes when the
link opens. The log of the gate says the two moments:

| Level | Message |
|---|---|
| WARNING | *"The emailsender does not take the email of an alert: it waits for its link"* |
| INFO | *"Email of an alert that waited for the emailsender, sent"* |

One email waits for each gate. A newer alert takes its place, because it says the
size of the queue now. Each alert is an ERROR in the log too, so no alert is lost
there.

A gate that stops with an email waiting loses it and logs a WARNING: *"Stopping
with the email of an alert not sent: it is lost"*. The gate knows that
`emailsender` took the email, not that the email arrived.

Up to 7.42.4 the gate did not look at the answer of `emailsender`. An email sent
with the link down was lost.

### A full disk

A gate whose queue cannot save a message **refuses** it and goes on. The
`EV_SEND_MESSAGE` returns `-1` to its sender, and `dropped_msgs` counts it.
What is already in the queue is still delivered. The gate refuses new
messages:

- While the disk of `tranger_path` has less free space than
  `min_free_disk_percentage` (checked every second): so no record is half
  written on a full disk.
- After a save that failed, until the next check (one second later).

It logs one ERROR when it starts to refuse (*"Queue refuses new messages"*,
with the `cause` and the `free_percent`), and one INFO when it accepts them
again (*"Queue accepts new messages again"*, with the count `dropped`). The
poll of the gate does the check also when no message arrives, so the gate
recovers by itself when disk space is free again. Up to 7.28.3, a message that the
queue failed to save aborted the yuno (CRITICAL *"Message NOT SAVED in the
queue"*). The yuno started again, loaded its queue and aborted again on the
next message, in a loop, for as long as the disk stayed full.

A sender sees the refusal in the return of the event:

```C
if(gobj_send_event(gobj_output_side, EV_SEND_MESSAGE, kw, gobj) < 0) {
    // the queue refused it: see dropped_msgs and the gate's ERROR
}
```

(c-qiogate-keys-file)=
### An encrypted queue

With `keys_file` the messages are encrypted in the store of the queue. The
frames that the gate sends do not change: TLS protects them. A queue of one
tenant can have the keys of that tenant:

```json
"kw": {
    "tranger_path": "/yuneta/store/queues/myapp",
    "tranger_database": "output",
    "topic_name": "msgs",
    "keys_file": "/yuneta/agent/keys/queues.keys",
    "groups_keys_dir": "/yuneta/agent/keys/queues.groups",
    "groups_autocreate": true,
    "topic_groups": {
        "msgs": "tenant1"
    }
}
```

With `groups_autocreate` the gate makes the keys of the group at its first
message. Without it, make them before the start, or the group is locked and
the queue saves no message:

```bash
ycommand -c 'create-store-key name=queues'
ycommand -c 'create-store-key name=queues group=tenant1'
```

The queue has one topic, its `topic_name`. If `topic_groups` names another
one, the queue is not opened: *"topic_groups names a topic that is not the
topic_name of the queue: the queue is not opened"*.

After a rotation, send `reload-keys` to the tranger of the queue. Its
service is `gobj_tranger_<name of the gate>`:

```bash
command-yuno id=<id> service=gobj_tranger_output-qiogate command=reload-keys
```

A queue whose keys do not load cannot save a message, so it is a queue that
cannot be opened (see below). With `exitOnError` `0` the gate opens it as
soon as the file of keys is there.

### A queue that cannot be opened

The queue is the role of a qiogate, so by default a gate whose queue cannot
be opened at its start (a `tranger_path` that cannot be made, a disk, a
permission, keys that do not load, a bad config) **ends the yuno, at the open**: the causes logged
by timeranger2, one ERROR, *"Queue cannot be opened: exiting"* (with `path`,
`queue`, `topic_name`, `exitOnError`), and the yuno exits with `exitOnError`
(`-1`). Its watcher launches it again, from 2 s up to each 60 s, so the gate
opens by itself when the cause is gone, the same cadence as the degraded
gate below. Up to 7.30.17 the yuno went on without its queue and aborted at
its first message (CRITICAL *"trq_msgs NULL"*). 7.30.18 degraded every gate.

With `exitOnError` `0` (a queue that is secondary for its yuno), the gate
**goes on without it**: `queue_ready`
false, and every message refused (`-1` to its sender, counted in
`dropped_msgs`, no log per message). It says it ONCE, *"Queue cannot be
opened: the gate refuses messages, trying again"* (with `path`, `queue`,
`topic_name`), after the causes logged by timeranger2, and tries to open the
queue again at each timeout of its timer, the wait doubling from 1 s up to
60 s. Each try writes the causes of timeranger2 again. When it opens: one
INFO, *"Queue opened: the gate accepts messages"*. What the queue held is
loaded, and sent if the bottom side is open. An empty `tranger_path`,
`tranger_database` or `topic_name` is not tried again (they are read only):
*"Queue cannot be opened, its config is bad: the gate refuses messages"*. A
stop takes the tries back.

A store that another process has open is a queue that cannot be opened too
(7.46.0+): *"Another process has the store of the queue open: the queue is not
opened"*. For example, the process of before did not end yet. When it ends, the
gate opens the queue. Up to 7.45.0 the queue opened, and the gate sent its
messages. It did not take them out of the store, nor save the new ones, so
they were sent again at the next start. The log says it at the first try only.

A log watcher alerts on the ERROR, or on `queue_ready` false:

```bash
ycommand -c 'stats-yuno id=<id> service=__output_side__'
# {"output-qiogate-sensors": {"queue_ready": false, "dropped_msgs": 40, ...}, ...}
```

```json
{
    "name": "output-qiogate-sensors",
    "gclass": "C_QIOGATE",
    "kw": {
        "tranger_path": "/yuneta/store/queues/gate_sensors",
        "tranger_database": "sensors",
        "topic_name": "msgs",
        "exitOnError": 0
    }
}
```

`tests/c/c_qiogate_stats` (`exitOnError` `0`) and
`tests/c/c_tcp_s_addr_in_use`'s `test_exit_on_error` (the default exits).

(c-qiogate-save-batch)=
### Saves in batches

By default the gate saves each message when it arrives, before its
`EV_SEND_MESSAGE` returns. With `save_batch_msgs` above 1 the messages of a turn
of the loop wait in memory. The gate saves them with one write at the end of the
turn, or when they are `save_batch_msgs`, and then it sends them:

```json
"kw": {
    "tranger_path": "/yuneta/store/queues",
    "tranger_database": "output-q",
    "topic_name": "msgs",
    "save_batch_msgs": 100
}
```

`save_batch_msgs` is a limit, not a size. The gate never waits for a message that
has not arrived. So it gains only when messages arrive in bursts: a frame with
several messages, or an input that brings many in one read. What a message costs,
saved, sent and acked (`perf_qiogate`):

| Case | CPU time per message |
|---|---|
| `save_batch_msgs` 1 | 15.1 µs |
| 20 messages in each save | 12.8 µs (-15 %) |
| 100 messages in each save | 11.9 µs (-21 %) |

**The price is the answer of the send.** `EV_SEND_MESSAGE` returns 0 when the gate
takes the message, and at that moment the message is not saved yet:

- A yuno that dies inside that turn of the loop loses the messages that wait. An
  orderly stop saves them.
- A message that cannot be saved (a full disk) is counted in `dropped_msgs`, and
  the ERROR *"Queue refuses new messages"* says it. Its sender got a 0.

A message whose time (the `tkey` of the queue) is a text that is not a date is
refused in its own send, with `-1` and a WARNING. The other messages are saved,
with batches or without them.

A sender that must know puts an `ack` in its message, and
[`EV_QUEUE_SYNCED`](#c-qiogate-synced) gives it back: with result `0` when the
message is in the disk, and with `-1` when it was not saved. So with
`save_batch_msgs` above 1, acknowledge a peer from that event and not from the
return of the send.

(c-qiogate-synced)=
### When is a message in the disk?

`EV_SEND_MESSAGE` answers `0` when the queue has the message. The kernel has
it then, and the disk has it later: a power cut in between loses it. A gate
that acknowledges the message to a device at that `0` can lose a message that
the device has already forgotten.

A sender that must not acknowledge too early puts an `ack` in the `__temp__`
of the message. It is any json of its own (what it needs to answer), and it is
never saved or sent. The gate gives it back in `EV_QUEUE_SYNCED` when the
message is in the disk:

```C
/*  To the queue, with what is needed to answer the device  */
json_t *kw_send = json_pack("{s:s, s:i, s:{s:{s:s, s:I}}}",
    "id", "DVES_40AC66",
    "temperature", 21,
    "__temp__", "ack", "channel", channel, "ack_id", ack_id
);
return gobj_send_event(priv->gobj_output_side, EV_SEND_MESSAGE, kw_send, gobj);
```

```C
/*  EV_QUEUE_SYNCED: {"result": 0, "acks": [{"channel": "input-1", "ack_id": 17}]}  */
PRIVATE int ac_queue_synced(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    BOOL saved = kw_get_int(gobj, kw, "result", -1, KW_REQUIRED) == 0;
    int idx; json_t *jn_ack;
    json_array_foreach(kw_get_list(gobj, kw, "acks", 0, KW_REQUIRED), idx, jn_ack) {
        if(saved) {
            answer_to_device(gobj, jn_ack);
        } else {
            drop_device(gobj, jn_ack);  // not acknowledged: it sends the message again
        }
    }
    KW_DECREF(kw)
    return 0;
}
```

Subscribe to it at the play, if the gate is a service with no `subscriber`:
`gobj_subscribe_event(priv->gobj_output_side, EV_QUEUE_SYNCED, 0, gobj)`.

- An `ack` comes back once, in another turn of the loop, and never inside
  `EV_SEND_MESSAGE`. It does not come if `EV_SEND_MESSAGE` answered `-1`, or if
  the gate stops before.
- `result` `-1` (logged): the disk failed, and those messages may never be in
  it. Do not acknowledge them.
- The gate asks a sync of its store at the first message that waits, and the
  messages that arrive while it runs share the next one. So a gate with a load
  makes few syncs, and the yuno does not wait for any of them. It does not
  need `sync_ms`: with `0` only the messages with an `ack` ask a sync. The
  first sync of a store blocks the yuno once (`syncfs()`), and with `sync_ms`
  that one is made at the start.
- It guards against a power cut or a kernel that fails. A yuno that crashes
  loses nothing that the queue took, with or without an `ack`.

The complete example, a gate of MQTT devices, is in
[*A gate that acknowledges what is in the disk*](#mqtt-prot2-gate-acks).

### What the queue keeps

The queue keeps JSON: what the gate saves is a copy of the message, its
metadata (`__*__` keys) taken out unless `with_metadata`. A binary field at
its top level (a `gbuffer`) is saved as its content, in the serialized form
of `kw_serialize()` (`__gbuffer___`), and the copy keeps no reference of it. Up to 7.30.17 the copy increfed the gbuffer and nobody gave
it back -- one leaked per message -- and its address was saved as a number.

```C
json_t *kw = json_pack("{s:s, s:I}", "id", "1", "gbuffer", (json_int_t)(uintptr_t)gbuf);
gobj_send_event(qiogate, EV_SEND_MESSAGE, kw, gobj);   // queued as {"id": "1", "__gbuffer___": ...}
```

With `with_metadata` the `__*__` keys are kept, all but `__temp__` (7.30.27+):
it is local, the channel a message came in by and a pointer of this process
(C_IOGATE), and the queue sends what it keeps to the peer. Up to 7.30.26 it
was queued and sent.

```C
json_t *kw = json_pack("{s:s, s:s, s:{s:I}}",
    "id", "1", "__md_x__", "kept", "__temp__", "channel_gobj", (json_int_t)(uintptr_t)channel);
gobj_send_event(qiogate, EV_SEND_MESSAGE, kw, gobj);   // queued as {"id": "1", "__md_x__": "kept"}
```

### What the gate sends

Each message goes to the bottom side as one frame of JSON: the message as
the queue keeps it, plus `__md_trq__`, which the peer sends back as its ack
(with a `result`). The frame is the same whenever it is sent: at once after
its append (the bottom side open, the messages before it sent, and less
than `max_pending_acks` waiting), or later from the queue (when the bottom
side opens, when an ack makes room, at the poll). The send that follows the
append sends the json it has just saved. Up to 7.33.0 that send read the
record back and parsed it too.

A message that is not sent at once keeps its json in memory (7.34.24+, up
to `max_cached_msgs` and, 7.34.25+, `max_cached_bytes`), and its send from
the queue takes it from there. Only
the messages that did not fit, the messages loaded at the start and the
messages sent again after the bottom side closed are read back from the disk
(`msgs_read_from_disk`). Up to 7.34.23 every send from the queue read its
message back and parsed it. A gate near its CPU limit whose window filled
(the start of 1,000 devices at once) then spent more on each message, and at
20,000 messages/s it did not catch up while the load went on.

### Batches

With `batch_msgs` above 1 the gate sends several messages in one frame, and
the peer can ack them in one frame (7.34.26+). The window (`max_pending_acks`)
counts messages, not frames. Each frame and each ack costs a write, a call of
the loop to the kernel and the dump and the parse of an envelope, so a batch
of 100 pays them once for 100 messages.

```json
{"__trq_batch__": [
    {"id": "dev-1", "tm": 1700000000, "__md_trq__": {"__msg_rowid__": 7, "__msg_md_rowid__": 7, "__msg_t__": 1796427154}},
    {"id": "dev-2", "tm": 1700000000, "__md_trq__": {"__msg_rowid__": 8, "__msg_md_rowid__": 8, "__msg_t__": 1796427154}}
]}
```

The peer reads every frame with [`trq_frame_msgs()`](<#trq_frame_msgs>) and
answers with one ack of several ([`trq_answers()`](<#trq_answers>),
[`trq_answers_add()`](<#trq_answers_add>)), or with an ack of each message as
before. The gate takes both:

```json
{"__trq_acks__": [
    {"__msg_rowid__": 7, "__msg_md_rowid__": 7, "__msg_t__": 1796427154, "result": 0},
    {"__msg_rowid__": 8, "__msg_md_rowid__": 8, "__msg_t__": 1796427154, "result": 0}
]}
```

A batch is the gate's envelope: the key `__trq_batch__` alone, with no
`__md_trq__`. The gate takes `__trq_batch__` and `__trq_acks__` out of every
message it queues (`with_metadata` too), and `trq_frame_msgs()` reads any
frame with its `__md_trq__` as one message. So a payload cannot pass as a
batch and choose messages and metadata of its own.

A message that the peer does not ack is sent again, as always. A peer that
stops in the middle of a batch gets the whole batch again, so the duplicates
are still bounded by the window. Raise `batch_msgs` only for a peer that
reads batches: the peer is updated first, then the gate's configuration.

#### How big a batch is

`batch_msgs` is a limit, not a size. The gate puts each message that arrives
in its queue, and sends the queue on the next turn of the loop. So a batch
holds the messages that arrived in one turn: when the network brings them,
what one read of the gate's input brought. When the window is
full, the gate sends only what each ack frees, so a batch then holds what
one ack freed, and small batches stay small.

For example, a producer has 20 devices and spreads their readings over each
second: every 100 ms it sends the readings of 2 devices. Its gate has
`'kw': {'batch_msgs': 100}`. Each read of the gate's input brings 2
messages, so each frame carries 2 messages, not 100. When the producer sends
the 20 readings at once every second, each frame carries 20.

So the size of the batches depends on how the producer writes, and a higher
`batch_msgs` does not change it. To get bigger batches, make the producer
send many messages in one write. A producer that waits to send in bursts
adds that wait to the delay of each message.

To see the size, read the stats of the gate: `batch_frames` counts the
frames of more than one message, so at `0` every frame carried one message.
The stats also give `batch_msgs` (7.34.37+), the limit that the gate uses.
That value can differ from the configuration: a `write-attr` saves the
attribute in the persistent attributes of the gate, and at the next start that
saved value replaces the value of the configuration.
The peer knows the size of each frame: it is the length of the list that
`trq_frame_msgs()` gives.

One call sends at most 1,000 messages from the queue. The rest go on the
next turns of the loop, so a gate that sends a long backlog (a wide window, a
bottom side open again) still reads its inputs between two batches. Up to
7.34.23 one call sent the whole window.

```C
gobj_send_event(qiogate, EV_SEND_MESSAGE, json_pack("{s:s, s:I}", "id", "1", "tm", (json_int_t)1700000000), gobj);
// frame: {"id":"1","tm":1700000000,"__md_trq__":{"__msg_rowid__":7,"__msg_md_rowid__":7,"__msg_t__":1796427154}}
// ack:   {"__md_trq__":{"__msg_rowid__":7,"__msg_md_rowid__":7,"__msg_t__":1796427154,"result":0}}
```

Test: `tests/c/c_qiogate_send`.

### Commands

| Command | Description |
|---------|-------------|
| `queue_mark_pending` | Mark the messages of a range (`from-rowid`, `to-rowid`) as pending on disk: a load sends them again. |
| `queue_mark_notpending` | Mark them as not pending: a load does not send them. |

Both need the yuno paused, and act on the OPEN queue: the range is read into
a list of its own, the live queue and its messages in memory are not touched,
and a mark is taken at the next load (the next start of the gate). On a gate
whose queue is not open (`queue_ready` false) they answer `-1`, *"the queue
is not open (queue_ready false): nothing marked"*. Up to 7.30.17 they opened
the queue again over the open one (*"tranger NOT NULL"*, the live store shut
down) and closed it after them. This left the gate with no queue. On a
queue that failed to open, they crashed the yuno.

```bash
ycommand -c 'command-yuno id=<id> service=<the C_QIOGATE> command=queue_mark_pending from-rowid=1200 to-rowid=1300'
# 101 messages marked as PENDING
```

---

(gclass-c-mqiogate)=
## C_MQIOGATE

Multiple-queue I/O gate. It sends each message to one of its `C_QIOGATE`
children, chosen from a key of the message, or to all of them. Each child is
a persistent queue towards one destination, so an outage of one destination
does not stop the others. This is the entry gateway that spreads the keys of
a treedb over several nodes (see [the key](#philosophy-the-key)).

Its children must all be `C_QIOGATE`.

| Property | Value |
|----------|-------|
| **States** | `ST_STOPPED`, `ST_IDLE` |
| **Input events** | same as C_IOGATE |
| **Output events** | same as C_IOGATE + `EV_QUEUE_SYNCED` |

### Key attributes

| Attribute | Type | Description |
|-----------|------|-------------|
| `method` | `string` | `lastdigits` (default): send to ONE child. `broadcast`: send to every child. |
| `digits` | `integer` | How many characters at the end of the key value choose the child. Default `1`. |
| `key` | `string` | Field of the message kw that holds the key. Default `id`. It must be a **string**. |

### How `lastdigits` chooses the child

1. Take the last `digits` characters of `kw[key]`.
2. Read them as a decimal number if they are all digits. Otherwise read
   them as hexadecimal.
3. The child is that number modulo the number of children (child 0 is the
   first).

With two children and `digits: 1`, `id: "dev-0042"` goes to `output-0`
(2 % 2 = 0) and `id: "dev-0043"` goes to `output-1`. With `id: "a1b2c3"` the
last character `3` is used.

The same key always goes to the same child while the number of children
stays the same. **If you add or remove a child, keys move to other
children.** Plan the number of children, or move the data of the keys with
them.

A key that is not a string, or is empty, is logged as an error and goes to
the first child.

### `EV_QUEUE_SYNCED` of several queues

A message with an `ack` in its `__temp__` is answered as with one
[`C_QIOGATE`](#c-qiogate-synced), and the sender does not need to know how many
queues there are. With `broadcast`, the `ack` comes back once, when all the
children have the message in their disks. If the disk of one of them failed,
`result` is `-1`. If one child refuses the message, `EV_SEND_MESSAGE` answers
`-1` and the `ack` does not come back.

### Example

Two destinations, one queue each (the queue kw is the `C_QIOGATE` one,
shortened here):

```json
{
    "name": "__output_side__",
    "gclass": "C_MQIOGATE",
    "kw": {
        "method": "lastdigits",
        "digits": 1,
        "key": "id"
    },
    "children": [
        {
            "name": "output-0",
            "gclass": "C_QIOGATE",
            "kw": {"topic_name": "gate_events", "tkey": "tm"},
            "children": [
                {"name": "output-0", "gclass": "C_IOGATE", "children": [
                    {"name": "output-0", "gclass": "C_CHANNEL", "children": [
                        {"name": "output-0", "gclass": "C_PROT_TCP4H", "children": [
                            {"name": "output-0", "gclass": "C_TCP",
                             "kw": {"url": "tcp://node-0:2000"}}
                        ]}
                    ]}
                ]}
            ]
        },
        {
            "name": "output-1",
            "gclass": "C_QIOGATE",
            "kw": {"topic_name": "gate_events", "tkey": "tm"},
            "children": [
                {"name": "output-1", "gclass": "C_IOGATE", "children": [
                    {"name": "output-1", "gclass": "C_CHANNEL", "children": [
                        {"name": "output-1", "gclass": "C_PROT_TCP4H", "children": [
                            {"name": "output-1", "gclass": "C_TCP",
                             "kw": {"url": "tcp://node-1:2000"}}
                        ]}
                    ]}
                ]}
            ]
        }
    ]
}
```

### Commands

| Command | Description |
|---------|-------------|
| `view-channels` | List child queue gates and their state. |
