# c_mqtt test

MQTT GClass test. Spins up an embedded MQTT broker and a client inside the same process and exercises a QoS 0 publish/subscribe round-trip to verify the client-side protocol and broker integration.

`test_mqtt_acl` (`main_acl.c` + `c_acl.c`) drives the broker's publish/subscribe ACL through `EV_MQTT_ACL_CHECK`. It also checks `list-queues queue=<name>` of a queue that exists and cannot be opened (its `keys/` of mode 0, SKIPPED as root): `-1`, *"cannot open the queue"*. Up to 7.25.4 it answered `0` with an empty list. And `list-queues` / `clean-queues` of a store whose directory cannot be listed (mode 0, SKIPPED as root): `-1`, *"cannot list the topics of the store[, nothing cleaned], see the log"*. It is a cause of their own, not the last ERROR of the process read back (which said *"...: Success"*, the `errno` of the log call, not of the listing).

`test_mqtt_malformed` sends malformed MQTT packets to the broker.

`test_mqtt_client_drop` (`main_client_drop.c` + `c_client_drop.c`, port
18153) pins the close of a C client: a `C_PROT_MQTT2` client (MQTT 5, a
retained will to `cd/will`) connects, and at its CONNACK the driver sends it
`EV_DROP`. Its `EV_ON_CLOSE` must come in less than 1 s (`timeout_close` is
3 s), with no WARNING of either side, and 300 ms later the broker holds no
retained message: it got the DISCONNECT and discarded the will. Red up to
7.33.0: the client waited `timeout_close` for the broker to close and the
broker for the client (*"Client did not close after its DISCONNECT, closed by
the server"*, *"Timeout waiting mqtt disconnected"*). It keeps its store in
a dir of its own run, as the tests listed below. About 1 s.

`test_mqtt_client_last_bytes` (`main_client_last_bytes.c` + `c_client_last_bytes.c`, port
18154) is a C client that publishes and says goodbye to a server that reads slowly. The
server is a raw socket of the test that reads 64 KB every 20 ms. At its CONNACK the client
(MQTT 3.1.1) publishes 2 MB in QoS 0 and gets `EV_DROP`. The server must get the PUBLISH
whole, the DISCONNECT as the last two bytes, and then the end of the connection. Up to 7.39.0
it got 128 KB and a reset. About 1 s.

`test_mqtt_will_acl` (`main_will_acl.c` + `c_will_acl.c`) uses RAW MQTT 3.1.1
clients against the broker with `enable_acl` on. The group of `will_bad` and
`will_ok` can publish only to `allowed/#`. `will_sub` (a group with no
patterns) subscribes `forbidden/will` and `allowed/will`. `will_bad` connects
with a will to `forbidden/will` and goes away with no DISCONNECT: the broker
must refuse the will (the WARNING *"Will message refused by the ACL: not
published"*) and `will_sub` must get nothing. `will_ok` does the same with a
will to `allowed/will`, which `will_sub` must get. Up to 7.25.22 the will
bypassed the ACL (red: `will_sub` got the will to `forbidden/will`). Then
`will_ret` publishes a RETAINED message with a payload (QoS 1), and `will_late`
subscribes it afterwards: it must get it flagged retained, with its payload.
Each step waits for the packet it depends on (CONNACK, SUBACK, PUBACK, the
PUBLISH the subscriber gets). The timer is only a guard that names the step
that did not come: it fires at 15 s, under the 30 s of the auto kill of the
main (10 s up to 7.33.0: the guard never fired, and a run with a step
missing ended as passed), and the driver says *"TEST: stopped before its
end"* if the yuno stops before its last check. The memory check at the end caught a second defect: each
CONNECT with a will, and each retained PUBLISH with a payload, leaked its
payload (`C_NODE` handed the treedb the event's shared kw, whose `gbuffer` the
treedb takes. Red: 3 x 357 bytes not freed). Last, `will_deny`, an MQTT 3.1
client (`MQIsdp`, level 3), subscribes `denied/topic`, in the broker's
`deny_subscribes`: the SUBACK must say `0x80`. Up to 7.30.26 a 3.1 client got
the QoS it asked for, as if granted (red: code 0).

The leak checks of these tests (*"system memory not free"* at the end) work
only in a build with `CONFIG_DEBUG_TRACK_MEMORY`. Where it is off (the nodes'
builds, a staging node's release run), they pass whatever leaks.

`test_mqtt_queued_in` (`main_queued_in.c` + `c_queued_in.c`) uses a RAW client
(a `C_TCP` that writes MQTT 3.1.1 packets by hand). Session 1 (clean session 0)
sends four QoS 2 PUBLISH, ids 1..4, gets four PUBREC, and goes away without
PUBREL. The broker's `max_inflight_messages` goes down to 2, and session 2
reloads the four: 1 and 2 in flight, 3 and 4 QUEUED. PUBREL 1..4 must be
answered `PUBREC 3, PUBCOMP 1, PUBREC 4, PUBCOMP 2, PUBCOMP 3, PUBCOMP 4`, with
no error: a queued message goes in flight when a slot frees, with its own
packet id, as in mosquitto. Up to 7.25.4 the quota test was inverted and the
moved message got a NEW packet id: the broker answered `PUBREC 1`, `PUBREC 2`,
and the PUBREL of 3 and 4 logged *"Message not found"* (never released).
Then the store of the queues refuses a write (the test takes its `master` away),
and the client sends a QoS 2 PUBLISH with id 5. It must get no PUBREC, and the
connection must close. With the store as before, session 3 sends the PUBLISH
again and gets `PUBREC 5` and `PUBCOMP 5`. Up to 7.44.5 the first PUBLISH got
its PUBREC, and the message was in no queue.

`test_mqtt_client_queues` (`main_client_queues.c` + `c_client_queues.c`) is the
other side: a C_PROT_MQTT2 CLIENT with persistent queues (`tranger_queues`)
against a RAW broker (a `C_PROT_RAW` channel of the driver that writes the MQTT
3.1.1 packets by hand). A. `PUBLISH 5 'a'` (QoS 2), again with DUP=1 (its
PUBREC 'lost'), `PUBREL 5`, then `PUBLISH 5 'b'` and `PUBREL 5`: the user must
get `a` once and then `b`, with no error. Up to 7.25.4 the duplicate was
searched by the rowid of its queue record: the old copy stayed, and the second
PUBREL delivered `a` again (red: *"a,a,"*). And every QoS 2 PUBREL logged
*"QoS mismatch"* (the flag bits compared with the qos level). B. 22 QoS 1
messages of the user with 20 in flight, `m21` with `expiry_interval` 1: after
2.5 s, `PUBACK 1` frees a slot, `m21` goes in flight expired and is discarded,
and `m22` must be sent. Up to 7.25.4 nothing moved after the expiry (red: `m22`
never sent).

`test_mqtt_out_flight` (`main_out_flight.c` + `c_out_flight.c`) uses a RAW MQTT 5
client against the broker, whose `max_inflight_messages` is 0 ("no maximum").
The client connects with Receive Maximum 2 (no clean start), subscribes to
`t/o` with QoS 1 and publishes four QoS 1 messages to it. A. The broker must
send TWO of them, and the other two after the client's PUBACKs: up to 7.25.4
it checked only its own maximum and sent all four. B. With three acked,
`list-queues queue=oflight_cl-OUT qos=1` must list ONE message: up to 7.25.4
`qos=` replaced the pending condition and listed the delivered ones too. C. The
fourth is acked with a PUBCOMP (the ack of QoS 2): the broker must say *"QoS
mismatch"* as a WARNING, answer DISCONNECT 0x82 and keep the message pending.
Up to 7.25.4 it logged an ERROR and removed the message as delivered.

`test_mqtt_wrong_ack` (`main_wrong_ack.c` + `c_wrong_ack.c`) uses a RAW MQTT 5
client against the broker, and a log handler of `main` that reads EVERY line,
traces included. A. `auth_data` written on the broker's `C_PROT_MQTT2` must be
shown as `********` by `view-attrs attribute=auth_data` and `view-gobj`: up to
7.25.20 it lacked `SDF_SECRET` and showed in clear. B. With the `show-decode`
trace armed, a CONNECT with username `wack_user` and a 300-byte password: the
password must appear in no line of the log, and the username must be printed
as `'wack_user'`. Up to 7.25.20 the trace printed the password, and read the
username past its end (the packet is not NUL-terminated): *"username
'wack_user,PASSWORD...'"*. C. A QoS 1 PUBLISH 20, then PUBREL 20: the broker
has no QoS 2 message 20, so it must answer PUBCOMP 20 and say *"Message not
found"* as a WARNING. D. PUBREC of the QoS 1 message the broker delivered: a
*"QoS mismatch"* WARNING and DISCONNECT 0x82. Up to 7.25.20 both C and D were
ERRORs (C with a stack). The test fails on any ERROR in the log. E. A second
raw client sends the same CONNECT with one byte too many: the broker refuses
it and dumps the frame, and the dump must not carry the password (the scanner
also looks for a 16-byte row of it, as a dump splits it). Up to 7.25.20 the
whole CONNECT was dumped.

`test_mqtt_gate_prot` (`main_gate_prot.c` + `c_gate_prot.c`) drives
`C_PROT_MQTT2` as the input of a gate: no broker, no queues
(`tranger_queues` NULL), `allow_anonymous`, `max_subscriptions_per_client` 3,
`max_topic_filter_length` 16, `max_inflight_messages` 2. The driver is its
upper level, as a gate's decoder is: it answers the CONNECT, writes the reason
codes of a (UN)SUBSCRIBE, takes the messages (returns 1), and sends one to the
client. On a `C_FAKE_TRANSPORT`, with the packets written by hand:

1. MQTT 3.1.1 with a username and a password nobody checks: CONNACK 0.
2. PUBLISH QoS 0, 1 and 2, each delivered once (PUBACK, PUBREC). The QoS 2
   sent again with DUP before its PUBREL gets PUBREC and is not delivered
   again. Its PUBREL gets PUBCOMP.
3. A PUBREL, PUBACK, PUBREC and PUBCOMP of ids the server never used: PUBCOMP
   and PUBREL, one WARNING for the connection. No crash.
4. SUBSCRIBE of 5 filters: the one of 22 bytes and the one past 3 get `0x80`,
   the others QoS 0. A filter held is granted again and not counted. An
   UNSUBSCRIBE makes room.
5. A QoS 1 message to the client goes in QoS 0.
6. Two QoS 2 without PUBREL, then a third: the client is dropped at once
   (3.1.1: no DISCONNECT from the server), with a WARNING.
7. MQTT 5 on a new connection: `0x8F` and `0x97` in the SUBACK (the counts
   are of the connection), PUBACK Success for a message taken.
8. A PUBLISH with the property 127, which MQTT 5 does not define: ONE
   WARNING *"Mqtt unknown property"*, DISCONNECT `0x81`, the drop (up to
   7.30.26: two ERRORs, *"Mqtt unknown property"* and *"Mqtt empty
   property"*, and a WARNING).

9. MQTT 5 on a third connection: a CONNECT with the property 0x01
   (Payload Format Indicator, not of a CONNECT): one WARNING *"Mqtt invalid
   property of command"* whose `command` is `CMD_CONNECT` (up to 7.30.26 a
   number: a string printed with `%d`).

No log of an ACL (there is no broker). Up to 7.30.25: CONNACK 5 (the CONNECT
was authenticated against the broker's treedb) and nothing else.

`test_mqtt_gate_limits` (`main_gate_limits.c` + `c_gate_limits.c`) is what a
peer can do to the same gate input, on a `C_FAKE_TRANSPORT`, with
`max_subscriptions_per_client` 3, `message_size_limit` 16, `max_packet_size`
70000, `max_qos` 1 and `timeout_close` 2 s. Every line was red on 7.30.26:

1. MQTT 5 CONNACK carries Maximum QoS 1 (it was not sent, and an ERROR
   *"Mqtt property int16 unknown"* was logged).
2. Two QoS 1 PUBLISHes with three user properties past
   `message_size_limit`: PUBACK `0x95` each, ONE WARNING for the connection
   (one per PUBLISH), and no leak (its properties were not freed: the memory
   check at the end). The second connection (10a) says it again.
3. A SUBSCRIBE of 13000 copies of `a`: the upper level is asked once, 13000
   codes in the SUBACK (all went up. A 12 KB buffer: 8426 pairs of ERRORs and
   a SUBACK of mixed codes).
4. A filter the upper level refuses (`0x87`) is not held: two filters more fit
   under 3, the third gets `0x97`.
5. An UNSUBSCRIBE of 20000 filters: 20000 codes in the UNSUBACK (12287).
6. The upper level writes no code for one filter: ERROR *"The upper level did
   not answer one reason code per filter"*, and `0x80` for it (the UNSUBACK
   was short of a code, and nothing was said).
   6b. A SUBSCRIBE of `b/1 deny/2 b/1 deny/2 b/2` and an UNSUBSCRIBE of
   `q r q r q`: each distinct filter goes up once, and every occurrence takes
   its code, the refusal `0x87` too (each occurrence went up).
   6c. A SUBSCRIBE of `o/1` (QoS 1) and `o/1` again (options `0x2C`: retain
   handling 2, retain as published, no local): `o/1` goes up once, with the
   options of the last occurrence (`subscription_options` 44,
   `retain_handling` 32).
7. `EV_SEND_MESSAGE` to `cmnd/x/#`: `-1` and an ERROR (it was published). To a
   topic of 202 levels: `-1` and an ERROR, the server's own limit of 200
   separators (a client has none).
8. Five acks of unknown packet ids: one WARNING (five).
9. `EV_DROP` with `session_take_over`: DISCONNECT `0x8E`. Then, while the
   connection is closing, `EV_SEND_MESSAGE` is `-1` (twice, one WARNING) and another
   `EV_DROP` drops the transport as soon as the DISCONNECT is written, on the
   next cycle (both were *"Event NOT DEFINED"* ERRORs, and the drop waited for
   `timeout_close`).
10. A PUBLISH of 20000 bytes written in two parts, cut after its 1st to 5th
    byte: delivered every time (cut after the 3rd, the second byte of the
    length was read twice and the connection ended as malformed).
11. A DISCONNECT `e0 02 00 00` and a PUBLISH behind it in the same write: no
    ERROR, and the PUBLISH is not read (*"kw must be list or dict"* with a
    stack, and the PUBLISH delivered).
12. A CONNECT with client id `.`: CONNACK `0x85`, and `main` finds no dump
    *"MQTT malformed packet: CMD_CONNECT"* in the log (there was one, and an
    ERROR *"Mqtt proplist NULL"*).
13. An MQTT 5 CONNECT with properties and a will of QoS 2, past `max_qos`:
    CONNACK `0x9B`, and no leak (its properties were not freed).
14. A PUBLISH to `a/+`: DISCONNECT `0x81`, and the WARNING *"Mqtt: invalid
    topic in PUBLISH, disconnecting"* (it said *"Mqtt will: invalid topic"*).

`test_mqtt_client_noqueue` (`main_client_noqueue.c` + `c_client_noqueue.c`)
drives `C_PROT_MQTT2` as a CLIENT on a `C_FAKE_TRANSPORT`, with
`max_packet_size` 1000. The driver plays the broker (MQTT 5). Without
queues: its CONNECT announces Maximum Packet Size 1000 (not sent). Its user
publishes in QoS 1 inside `EV_ON_OPEN`: `-1` and an ERROR *"qos not
supported"* (it went to the NULL queue: SIGSEGV). A QoS 0 message goes out. A
QoS 1 PUBLISH of the broker is delivered and acked. A SUBSCRIBE asked in QoS 2
goes out in QoS 0 (QoS 2). A QoS 2 PUBLISH disconnects the client (DISCONNECT
`0x93`, a WARNING) and is not delivered (its payload was released twice).
Then with queues (a `C_TRANGER` of the driver): the user's QoS 1 publish
inside `EV_ON_OPEN` goes out (the queues opened after it: SIGSEGV), and a
PUBLISH announced at 300000 bytes is refused at its header, DISCONNECT `0x82`
(a client kept what it was announced). Then a hostile broker, one connection
per step, each a WARNING: a second CONNACK in session, DISCONNECT `0x82`, with
queues and without (the queues were opened again and their first handles
leaked, and the user heard `EV_ON_OPEN` again). A DISCONNECT with properties and
a PUBLISH behind it in the same read: the PUBLISH is not delivered and the
properties are freed (delivered, leaked). A PUBLISH of QoS 3 and one to
`a/#` and to `a/+/b`: DISCONNECT `0x81` (dropped in silence, delivered). A
PUBLISH of QoS 0 with DUP: DISCONNECT `0x81` (delivered). A CONNACK of
MQTT 5 that refuses (`0x87`): the user hears `EV_ON_CLOSE` with the reason
and nothing is sent (DISCONNECT `0x82`, no `EV_ON_CLOSE`). A PUBLISH whose
topic has 250 levels is delivered: MQTT puts no limit on levels (the client
refused more than 200 separators, the limit of the server, with DISCONNECT
`0x81`), and its user can publish to it, by `EV_MQTT_PUBLISH` and by
`EV_SEND_MESSAGE` (both refused it, `-1`). A wildcard there is still `-1` and
an ERROR. Last, with MQTT 3.1.1, a CONNACK with the reserved code `6`: the user
hears `EV_ON_CLOSE` with `reason_code` 6 and nothing is sent (a protocol
error: a WARNING and no `EV_ON_CLOSE`). Then, with MQTT 5 again, a CONNACK
with the code `0x06` and one with `0x7F`: MQTT 5 defines no code below `0x80`
but Success, so each is a protocol error (ONE WARNING *"Mqtt protocol error:
CONNACK reason code not defined in MQTT 5"* with a text `reason`, no dump,
DISCONNECT `0x82`), and the user hears `EV_ON_CLOSE` with the code (up to
7.30.26 it heard nothing). Last, a CONNACK in the form of 3.1.1 (no
properties) to the MQTT 5 client, with the code `1` and with `4`: the user
hears `EV_ON_CLOSE` with `0x84` and `0x86`, one WARNING *"Mqtt connection
refused"*, nothing sent (up to 7.30.26: *"Error in properties"*, DISCONNECT
`0x81` and no `EV_ON_CLOSE`). Then a CONNACK of MQTT 5 (with its
properties) with the code `2`, a code of 3.1.1: a protocol error as `0x06`
(up to 7.30.26 a refusal with the text *"Granted QoS 2"* and no DISCONNECT).
And a CONNACK in the form of 3.1.1 with the code `0` and with `6`: the user
hears `EV_ON_CLOSE` with `0x81`, one WARNING *"Mqtt protocol error: CONNACK
of MQTT 3.1.1 to an MQTT 5 client"*, nothing sent (up to 7.30.26:
*"Error in properties"*, a dump, DISCONNECT `0x81`, no `EV_ON_CLOSE`). The
alarm is 45 s (the run is about 20 s).

`test_mqtt_gate_acks` (`main_gate_acks.c` + `c_gate_acks.c`) is a gate that
acknowledges a message to its device when it is in the disk. The driver is its
main gclass: the subscriber of the input side (`C_IOGATE` > `C_CHANNEL` >
`C_PROT_MQTT2` with `ack_by_upper_level` > `C_FAKE_TRANSPORT`) and of a
`C_QIOGATE`. The packets are written by hand:

1. Three QoS 1 and one QoS 2 PUBLISH go to the queue: no answer yet. The
   PUBACKs and the PUBREC go when `EV_QUEUE_SYNCED` says that they are in the
   disk.
2. Three messages acknowledged out of order: PUBACK in the order of the
   messages.
3. A QoS 1 and a QoS 2 sent again (DUP) before they are acknowledged: not
   delivered again, answered once. The same packet id with no DUP is another
   message.
4. A message acknowledged before the driver returns from it: PUBACK at the
   return.
5. A message refused (-1) with another one waiting: none is answered, and the
   connection ends (one WARNING).
6. MQTT 5, a new connection: the old `ack_id` of the same packet id does not
   answer it, its own does. The reason code is the one of what the driver
   returned.
7. The disk fails (an `EV_TRANGER_SYNCED` with result -1): the driver drops the
   channel, and the message is not answered.

`test_mqtt_gate_cut` (`main_gate_cut.c` + `c_gate_cut.c`) is the cut of a
gate's MQTT 3.1.1 connection over a REAL socket (port 18115): the driver is
the upper level of a server `C_PROT_MQTT2` behind a `C_TCP_S`, and cuts a
connection as a gate's decoder does, posting `EV_DROP` to the protocol, on a
PUBLISH whose payload is `cut` and on a SUBSCRIBE of `cut/#`. After the cut
it takes nothing. A RAW client (a `C_TCP` of the driver) writes each case in
ONE write after its CONNACK. Three QoS 1 PUBLISH and the marker: the client
gets `PUBACK 1` to `PUBACK 4`, then the close, and the gate took the three
readings. `SUBSCRIBE a/b` and `SUBSCRIBE cut/#`: `SUBACK 0x00`, `SUBACK 0x80`,
then the close. No WARNING: the drop does not wait for `timeout_close`. Up to
7.30.26 a server of 3.1.1 (which sends no DISCONNECT) dropped its `C_TCP` at
once, and the `C_TCP` discarded what waited behind its write in flight: the
client got `[PUBACK 1, close]` and `[SUBACK 0x00, close]`. Three more cases
start the close otherwise, and get every answer before it too: three QoS 1
PUBLISH and a DISCONNECT with flags `1` (a protocol error), in 3.1.1 and in
MQTT 5 (where `DISCONNECT 0x82` comes after the three PUBACKs). Three QoS 1
PUBLISH, the marker and a malformed packet (type 0, the WARNING *"Mqtt
malformed packet, payload required"*), whose close the `EV_DROP` of the
marker reaches while it waits. Up to 7.30.26 the three got `[PUBACK 1,
close]`. A fake transport cannot show it: it writes at once (its
`EV_TX_READY` comes on the next cycle, as a `C_TCP`'s at the end of its
writes). Three cases are a message that the upper level did not take: the
driver answers -1 to a PUBLISH whose payload is `no`. The client gets the
close and no PUBACK (3.1.1, QoS 1), `DISCONNECT 0x83` and no PUBACK (MQTT 5),
and the close with no PUBREC (3.1.1, QoS 2), with one WARNING *"Mqtt: PUBLISH
not taken by the upper level: not acknowledged, disconnecting"* each. Up to
7.34.57 they got the PUBACK (in MQTT 5, before a DISCONNECT `0x80`) and the
PUBREC. The last case writes two QoS 0 `no` between two good messages: the
second good one gets its PUBACK, because the connection goes on, with one
WARNING *"Mqtt: QoS 0 PUBLISH not taken by the upper level: lost"*, and the
statistic `msgs_lost_qos0` of the connection is 2.

`test_mqtt_gate_flood` (`main_gate_flood.c` + `c_gate_flood.c`) is a peer
that asks a gate for answers faster than it reads them, over a REAL socket
(port 18116), with the default `max_unwritten_bytes` (100000) and
`timeout_close` 10 s. A client that reads (twenty bursts of 200 PINGREQ, each
after the answers of the one before) gets its 4000 PINGRESP and is not
dropped: what is bounded is what waits, not the total. A flood of 131072
PINGREQ in one write, and one of 40000 QoS 1 PUBLISH, the client not reading
(`rx_paused`) for 3 s and then reading: the gate pauses its reading while the
answers wait (backpressure), the memory sampled every 20 ms (the yuno's
`timeout_periodic` is 10 ms) grows less than 2 MB, and the client gets every
PINGRESP / PUBACK and is not dropped. 20000 QoS 0 PUBLISH and a PINGREQ in one
write: all taken, the PINGRESP back, not dropped (QoS 0 asks for no answer).
No WARNING. Red on 7.30.26: no bound, the memory grown by 39 MB for the
PINGREQ and 13.6 MB for the PUBLISH (`MEM_MAX_SYSTEM_MEMORY` is 1 GB, so the
red is a failure and not an abort). Red on the bounds that came after it
(never released): the client of the floods dropped.

`test_mqtt_gate_answers` (`main_gate_answers.c` + `c_gate_answers.c`) is the
bound on the answers against many connections and big answers, over REAL
sockets (port 18122): raw plain sockets that never read, each with a receive
buffer of 4 KB set before it connects, and the gate's side with a send buffer
of 4 KB, so the kernel takes little. `timeout_close` 500, `timeout_stop_tx`
3 s. 1. 50 connections, each sending exactly 10000 PINGREQ in one write: the
reading of each is paused, and each is dropped when nothing more is written
for `timeout_close`, with one WARNING. The memory grows less than 12 MB
(measured: 6.5-6.8 MB, the bound and one read each, and the clients' own
buffers). Then the transport of each says its abort at `timeout_stop_tx`.
The kernel aborts at its first probe past that timeout, some seconds later
(7 s measured on x86, 16 s on the riscv64 kernel of an Orange Pi), so each
case has a guard of 40 s (`PHASE_GUARD_MS`. It was 20 s, and the Orange Pi
failed it on every run).
2. One connection subscribes 100 filters (granted), then sends SUBSCRIBEs of
16000 times the filter `a`, refused past `max_subscriptions_per_client`, each
answered by a SUBACK of 16 KB: paused, dropped, the memory growing less than
1 MB (measured: 0.2 MB). Red on the bound in packets: case 1 not dropped,
176 MB. Case 2 not dropped after 150 SUBSCRIBEs, 2.3 MB. And the drop said a
second time, *"Timeout waiting mqtt disconnected"*.

`test_mqtt_gate_reader` (`main_gate_reader.c` + `c_gate_reader.c`) is the
bound on the answers against peers that pipeline AND read, over REAL sockets
(port 18125): 20 raw plain sockets with the kernel's default buffers, each
sending a CONNECT and then PINGREQ without end (up to 64 KB of them not yet
answered: 16 reads of the gate, and it bounds the drain, which with 512 KB did
not end in 300 s on a loaded riscv64 board) and reading everything every 20 ms, for 20 s. The reading of each
is paused by the bound again and again and resumed when its answers are
written: none is dropped, each gets its CONNACK and one PINGRESP per PINGREQ,
in order (checked byte by byte), and the memory grows less than 5 MB
(measured: 2.6 MB, the bound and one read each, and about 11 million PINGRESP in
the run with the old 512 KB window). Then the clients stop, get the PINGRESP still owed to them, and
close. No WARNING.

What fails, in the run and in the drain alike: a reader that is owed
answers and gets no byte for 1 s, in 10 looks or more. The gate and the
readers share one loop, so a reader that is owed gets bytes at every look
(every 20 ms), however slow the machine: no look found one without bytes, at
a full CPU, at an eighth of one, and under ASan at a quarter of one. The 10
looks are a margin for a look that comes late after a pause of the whole
process (a freeze of 2 s passed with them and without them). A reading that
is not resumed (an `EV_RX_RESUME` lost) waits for the look of
`timeout_close` (3 s), or for ever: red in about 1.4 s, even when only one
reader of the 20 is stuck and the others go on. Red so with 1
`EV_RX_RESUME` of every 10 lost, 1 of 4, 1 of 2, all of them (rescued every
3 s, or every 9 s), and with a reading never resumed. At a quarter of a CPU as well: 1 of 10, all of them,
every 9 s and never resumed.

The drain fails too when it is not over in 300 s. A drain that is slow but
goes on is not a failure. That limit is the one that depends on the machine.
The whole test (the 20 s run included) takes about 40 s here (the drain about
17 s), 140-170 s at a quarter of a CPU and 286 s at an eighth. Under ASan it takes
64-67 s, and 287-304 s at a quarter of a CPU, where the drain comes within
about 20 s of its 300. Slower than that (ASan at an eighth of a CPU) the drain
passes 300 s and the test fails with no defect.

Up to its first version the drain had 60 s in all, and failed under ASan. Up
to its second it failed only when NO reader got a byte for 10 s, so a resume
lost now and then, rescued at 3 s, passed with the drain at half speed (in
275-296 s). Red on the first pause (never released): the resume let the
`C_TCP` read before the rest held was read, the rest grew by a read on each
pause, and the memory passed 5 MB in under 2 s.

`test_mqtt_broker_answers` (`main_broker_answers.c` + `c_broker_answers.c`)
runs the broker on port 18123 and RAW MQTT 3.1.1 clients that read
everything: 1. S subscribes to `fc/#` and publishes 30000 QoS 0 to `fc/x` in
one write: it gets the 30000 back and is not dropped (the messages the broker
forwards are not answers). 2. L, as a client of a library, subscribes to
`lib/#` and publishes 2000 QoS 1 with a window of 20 (a new one at each
PUBACK), then 2000 QoS 2 with a window of 20 (PUBREC, PUBREL, PUBCOMP): it
gets every ack and the 4000 messages, and is not dropped. 3. P publishes 3000
QoS 1 in ONE write (no in-flight window, as mqtt.js by default): it gets the
3000 PUBACKs, its reading paused and resumed, not dropped. QoS 2 cannot be
sent that way: past `max_inflight_messages` the broker disconnects. 4. K
sends 30000 PINGREQ in ONE write, reading: the 30000 PINGRESPs, not dropped.
5. T subscribes to `/b`, publishes 3 QoS 1 to `$share/a`, a share group with no
topic, and 3 retained to `$share/a/b`, and subscribes to `b`: it gets the
6 PUBACKs, no message, and the PINGRESP of the PINGREQ that comes after them,
with ONE WARNING.
Red on the bound in packets: S dropped after 23 messages. Red on the bound in
bytes that dropped instead of pausing: P dropped after 2 PUBACKs.

`test_mqtt_broker_stop_drain` (`main_broker_stop_drain.c` +
`c_broker_stop_drain.c`) runs the broker on port 18124 and four raw clients on
plain sockets, receive buffer 4 KB, the broker's side of each with a send
buffer of 4 KB. None reads. A (3.1.1) and B (MQTT 5) send 8000 PINGREQ and
the byte `0xF0`: their reading is paused by the bound on the answers before
the `0xF0`, which is held. C (3.1.1) and D (MQTT 5) send 5 SUBSCRIBEs of 8000
times `a` (40 KB of SUBACKs) and `0xF0` (*"Command unknown or not
implemented"*): their closes wait for the SUBACKs. 1.5 s later the yuno
stops. The driver, stopped right after the broker, closes its sockets and the
kernel resets the connections: the four `EV_ON_CLOSE` reach the broker with
its database closed (four INFOs *"Mqtt connection closed after the broker
stopped, its session left as it is"*), and the reads held are released. No
ERROR, no crash, no leak. Red on 7.30.26: SIGSEGV at the stop (the broker
read its destroyed treedb). With only that fixed, the queues of the closing
connections leaked (*"system memory not free"*).

`test_mqtt_broker_stop_dropped` (`main_broker_stop_dropped.c` +
`c_broker_stop_dropped.c`) runs the broker on port 18127 and four raw clients
on plain sockets that keep their sockets open through the stop: A (3.1.1) and
B (MQTT 5) send 20 SUBSCRIBEs of 16000 times `a` and never read (receive
buffer 4 KB, the broker's side send buffer 4 KB, `timeout_close` 500): each is
dropped with one WARNING *"Mqtt: the peer does not read its answers,
connection dropped"*, its `C_TCP` waiting `timeout_stop_tx`. C subscribes to
`s/#` QoS 1 and never reads, while D (reading) publishes 20000 messages to
`s/x`, QoS 0 and 1 in turn. 3 s later the yuno stops: no transport has ended,
no `EV_ON_CLOSE` comes, and the protocol frees the queues at its destroy. No
ERROR, no leak, exit 0. Red up to the fix: *"system memory not free"*, 21452
blocks (the queues of the sessions, and the QoS 1 messages of C's), exit 255.

`test_mqtt_broker_sessions` (`main_broker_sessions.c` +
`c_broker_sessions.c`) runs the broker on port 18126 and raw clients on plain
sockets. 1 (MQTT 3.1.1) and 2 (MQTT 5): A keeps its session, subscribes to
`q<n>/#` QoS 1, publishes 5 QoS 1 messages to it and does not ack the
forwards. B takes the client id over with a CLEAN session: CONNACK with
session present 0 and nothing more. 3 and 4: the same, B keeping the session:
session present 1 and the 5 messages. 5 (MQTT 5): A as in 2 sends `0xF0`, the
broker answers DISCONNECT and drops it. B with a clean session gets nothing.
6 (3.1.1): 21 QoS 2 PUBLISH without PUBREL against `max_inflight_messages`
20: at most 20 PUBREC, then the close with one WARNING *"Mqtt: QoS 2 PUBLISH
past max_inflight_messages (Receive Maximum), disconnecting"*. 7 and 8 (3.1.1):
A as in 1, then STALLED (receive buffer 4 KB, the broker's side send buffer
4 KB): it reads nothing more and sends 5 SUBSCRIBEs of 8000 times `a` and
`0xF0`, so the broker's close waits for 40 KB of SUBACKs. B takes the session
over while A is still closing, with a clean session (7: nothing) or keeping
it (8: the 5 messages). 9 to 18: what the CLOSE of a connection does to the
queues of its session. B acknowledges what it gets and stays 2.5 s (the queue
backup looks every second). A comes with MQTT 5, Clean Start 1 and Session
Expiry 300 (a session kept): taken over, still connected, by B keeping the
session in MQTT 5 (9) and 3.1.1 (10): session present 1, the 5 messages, no
ERROR. 25 messages (20 in flight), DISCONNECT and close, 5 more published by C,
B back keeping it (11): the 30. 30 messages, STALLED in MQTT 5 as in 7, B
keeping it while A closes (12): the 30. DISCONNECT with Session Expiry 0,
still connected (13), or closing by its keepalive of 1 s (14: one WARNING
*"Client keepalive timeout, closing connection"*), B keeping it (the broker's
record still says 300): session present 1, the 5, no ERROR. What is not kept
is still deleted at the close, B keeping: 3.1.1 clean session (15), MQTT 5
without Session Expiry (16), with a DISCONNECT of Session Expiry 0 (17),
Session Expiry 1 and B 3 s later (18, the broker's expiry): session present 0
and nothing. About 42 s. Red on 7.30.26: B of 1, 2 and 7 got the 5 messages of
A's session. 6 closed with no log. The close of A deleted the topics B had
open: 9, 10, 13 and 14 the ERRORs *"Cannot open topic"* and *"kw must be list
or dict"* every second, 12 a SIGSEGV. And 11 B got 5 of 30.

`test_mqtt_broker_session_subs` (`main_broker_session_subs.c` +
`c_broker_session_subs.c`) runs the broker on port 18133, with
`max_subscriptions_per_client` 5, and raw clients on plain sockets. A
(MQTT 3.1.1, clean session 0) subscribes `f/1`, `f/2`, `f/3`, then sends 20
SUBSCRIBEs of `f/1` with the same QoS: the `i_rowid` of its session record
must not move. A SUBSCRIBE of `f/1` with QoS 0 must move it by one. A
connects again (session present 1) and subscribes `f/1`, `f/4`, `f/5`,
`f/6`: `f/6` is past the 5 of the session and gets `0x80`, with one WARNING
*"Mqtt: SUBSCRIBE past max_subscriptions_per_client of the session, filters
refused"*. B (MQTT 5, Session Expiry 300) subscribes `g/1` to `g/5`,
connects again and subscribes `g/1` and `g/6`: `g/6` gets `0x97` (its WARNING
falls in the 10 s of the first, and is not written). C (3.1.1, clean
session) subscribes two share groups of `sh/x` and publishes to it: it gets
the message twice, once per group. Its UNSUBSCRIBE of one group leaves one
group (`shared-subs`), and its close leaves none. Then A unsubscribes `f/2`:
its session holds 4 filters, and `f/6` is granted. D (3.1.1, clean session 0)
has a session above the limit: the test sets the limit of its first
connection to 10, and D subscribes `h/1` to `h/7`. On its next connection
(limit 5) the session holds 7: `h/8` gets `0x80`, and `h/1`, a filter that it
holds, is granted. After the UNSUBSCRIBEs of `h/2`, `h/3` and `h/4` the session
holds 4, and `h/8` is granted. Red on 7.31.29: the 20 SUBSCRIBEs wrote the
session 20 times (`i_rowid` 22, not 2), and `f/6` and `g/6` were granted.
Last, B (clean session 0) and C subscribe `$share/g5/sh/y` with QoS 0, and B
goes. C sends four PUBLISHes to `sh/y` and must get the four. Up to 7.44.5 it
got two: the turns of B were lost.

`test_mqtt_broker_takeover` (`main_broker_takeover.c` +
`c_broker_takeover.c`) runs the broker on port 18120 with `timeout_close`
1000 and two RAW MQTT 5 clients of one client id, clean start. A connects. B
connects (A gets DISCONNECT `0x8E`, Session taken over, though its session is
not kept, and does not close). B disconnects and closes
(its session deleted). A is dropped at `timeout_close`, with the WARNING
*"Timeout waiting mqtt disconnected"*, and its late `EV_ON_CLOSE` finds no
session. No ERROR (up to 7.30.26: *"session NULL"*, and A got DISCONNECT
`0x00`).

`test_mqtt_broker_no_play` (`main_broker_no_play.c` + `c_broker_no_play.c`)
runs the broker started and never played (its service `autoplay` false),
and ends the yuno half a second later: the stop logs no ERROR (up to 7.30.26:
*"gobj NULL"* with a stack, from `broadcast_tranger_queues()` at the stop).
Port 18121, never opened.

`test_mqtt_broker_no_db` (`main_broker_no_db.c` + `c_broker_no_db.c`) runs a
`C_MQTT_BROKER` with `mqtt_persistent_db` false and `on_critical_error` 0:
one CRITICAL *"mqtt_persistent_db false is not supported: ..."* at its start,
the broker does not play, its commands that need the treedb, the input side
or the subscriptions (`list-channels`, `list-sessions`, `list-queues`,
`normal-subs`, `shared-subs`, `flatten-subs`, `list-retains`,
`remove-retains`, `clean-queues`) answer `-1` *"broker not playing"* with no
ERROR while `help` answers `0`, and nothing more is logged in the next two
seconds (up to 7.30.26 it played without a treedb, refused every CONNECT and
logged two ERRORs per tick, and its commands logged about 25 ERRORs and answered
as an empty broker). No port, no store.
With the argument `not_open` (the test `c_mqtt/broker_db_not_open`) `mqtt_persistent_db`
is true, and there is a file in the place of the directory of the database: the broker logs
*"The database of the broker cannot be opened: the broker does not play"*, and its commands
answer the same. Up to 7.45.0 it played.

`test_mqtt_broker_treedb_src` (`main_broker_treedb_src.c` +
`c_broker_treedb_src.c`) runs the broker with `mqtt_service` `mqtt` and a
`C_AUTHZ` master with a store (`admin` enabled, `carol` disabled, the role
`user-mqtt`). The driver forges the treedb events, each one from a `src` that
is not the treedb of the broker and that a looser guard can let through:
`EV_TREEDB_NODE_DELETED` of `admin` from itself, `EV_TREEDB_NODE_UPDATED` of
`carol` with `enabled` true from the broker's `__top_side__` (a `C_IOGATE`),
`EV_TREEDB_NODE_CREATED` of `mallory` from another `C_NODE` (the treedb of
authz), and `EV_TREEDB_NODE_CREATED` of `trudy` from a `C_IEVENT_SRV` (a child
of the driver, never started): each one answered `-1`, ONE WARNING *"treedb
event not published by the treedb of the broker, refused"* for the four (the
brake, `suppressed` 0), and authz unchanged. Then the same changes made in
the broker's treedb reach authz: `bob` created (enabled), `enabled` false
(disabled), true (enabled), deleted (disabled). 11 s later, past the 10 s
window of the brake, two more forged events: the WARNING of the first says
the three not said, `suppressed` 3, and the second is held back. 11 s later,
one more: its WARNING says only that one, `suppressed` 1 (the count goes back
to 0 at each WARNING). About 24 s. No port. Red on 7.30.26: `admin` disabled, `carol`
enabled, `mallory` created, no WARNING. Mutants killed: the guard also
accepting the broker's `__top_side__` (or any `C_IOGATE`), any `C_NODE`, or
any `C_IEVENT_SRV`. The suppressed ones not counted. The count never put
back to 0 (`suppressed` 4 in the third WARNING). Every event refused (the
treedb's own too).

The tests of `C_PROT_MQTT` (`legacy_prot` and `legacy_sessions`) went with it
after 7.30.26: the gclass was removed once every gate was on `C_PROT_MQTT2`.

`test_mqtt_client_pubrec` (`main_client_pubrec.c` + `c_client_pubrec.c`) drives
`C_PROT_MQTT2` as a CLIENT on a `C_FAKE_TRANSPORT`, with its queues in a
`C_TRANGER` of the driver. The driver plays the broker. After CONNACK: a PUBREC
of a packet id the client never used must be said once, as the WARNING *"Mqtt:
Received PUBREC for an unknown packet ID"*, and answered with PUBREL (up to
7.25.20 the client also logged an ERROR *"Message not found"* with a stack).
Then the server refuses two messages of the client: one of QoS 1 with PUBACK
`0x97`, one of QoS 2 with PUBREC `0x87`. The user must hear each one end with
its `reason_code`.
Then a QoS 1 PUBLISH of the client, and PUBREC of it: *"QoS mismatch"*, a
WARNING that must name the client (`client_id`, checked in the log), and
DISCONNECT 0x82.

`test_mqtt_closed_in_send` (`main_closed_in_send.c` + `c_closed_in_send.c`)
drives a client and a server of `C_PROT_MQTT2`, each on a `C_FAKE_TRANSPORT`.
The driver plays the peer, and closes the connection inside the write of one
packet, as a transport does when its write fails. The close frees the queues
of the session, so the code that sends must not use them again. Client: the
redelivery of a QoS 1 PUBLISH, a new one, and a PUBREL. No `EV_ON_OPEN` when
the redelivery closes, and every message comes in the next connection.
Server: the CONNACK (the closed connection opens no queues), the PUBREC of a
message that waited for its turn, and the delivery of a QoS 2 message whose
own client is a subscriber: the message leaves the queue, and its PUBREL sent
again finds nothing (the WARNING *"Message not found"*). Up to 7.44.5 it ended with a SIGSEGV. Mutants
killed: each check of the queue after a send, and the ones of the session, but
the check of the server after its redelivery (nothing in the test shows it).

`test_mqtt_packet_edges` (`main_packet_edges.c` + `c_packet_edges.c`) drives
a client and a server of `C_PROT_MQTT2` in the same way. 1. The client leaves
four messages with no final ack, and the next CONNACK says Receive Maximum 1:
each one comes again when the ack of the one before frees the window. 2. A
QoS 2 PUBLISH whose packet id waits for its PUBREL, without DUP: delivered
once, with a WARNING. 3. A CONNECT with the version byte 0x85: its properties
are read, and the client id is the one of the packet. With no Session
Expiry Interval, the session ends with its connection, as in MQTT 5. 4. A PUBLISH whose
header announces 256 MB, with no `max_packet_size`: one WARNING and
DISCONNECT 0x95. 5. A property longer than the length of the properties: the
WARNING *"MQTT property length underflow"* and DISCONNECT 0x81. 6. With the
levels `traffic` and `traffic-payload` on, a CONNECT with a password in each
side: a log handler of the main looks for the password in all the log and
counts the dumps that say *"bytes hidden"* (11). A second CONNECT in an open
session, in one read after a PINGREQ, and an AUTH are hidden too. Every step but the 5 was red
with the module of 7.44.5.

`test_mqtt_empty_property` (`main_empty_property.c` + `c_empty_property.c`,
port 18128): a v5 client subscribes to `test/topic` and writes, below the
protocol, a raw QoS 0 PUBLISH to it with an EMPTY Content Type (the property
`03 00 00`, legal). The broker writes the message back and the client gets
it. Nothing is logged. Red on 7.33.0: the broker read the empty string as
NULL, kept the property with no value and died in `mqtt_write_string()`
(`strlen(NULL)`), SIGSEGV of the test.

`test_mqtt_truncated_utf8` (`main_truncated_utf8.c` + `c_truncated_utf8.c`,
port 18129): the same client writes a raw QoS 0 PUBLISH whose Content Type is
one byte, a 3-byte UTF-8 lead (`03 00 01 E1`), with a payload that begins
with its two continuation bytes (`80 80`). The broker refuses the packet with
the one WARNING *"malformed utf8"*, no message returns, and a timer of
700 ms proves it lives. Red on 7.33.0: `mqtt_validate_utf8()` read the
continuation bytes past the string and accepted it, jansson refused it, and
the broker died in `mqtt_write_string()` (SIGSEGV of the test, as
`empty_property`).

`test_mqtt_queue_limits` (`main_queue_limits.c` + `c_queue_limits.c`) is the
bound of what a broker keeps for a subscriber that takes nothing
(`max_queued_messages`, `max_queued_bytes`), when a limit is set. The broker's
side has `max_inflight_messages` 5 and the default of the two limits (0,
none). The limits of the test are in the `kw` of the driver
(`max_queued_messages` 30, `max_queued_bytes` 2000), which writes them on
the broker's side when a step says. Two RAW MQTT 3.1.1 clients on plain
sockets of the driver (port 18131): S, a persistent session subscribed to
`q/#` with QoS 1, and P, which publishes QoS 1 messages of 64 bytes to `q/x`
and must get a PUBACK for every one. 0. The default: S does not acknowledge
and P publishes 100: the queue lists the 100, S gets them all once it
acknowledges, and nothing is logged. Then `max_queued_messages` 30 is
written (S connected). A. S does not acknowledge and P publishes 100: `list-queues queue=ql_sub-OUT` lists 35 (5
in flight, 30 queued), and S, once it acknowledges, gets the first 35 and
nothing more. One more, published with the queue empty, is delivered. B. The
same with 50 more: 35, and the dropping is said again. C. S disconnects, P
publishes 100: the queue of the session keeps 30 (nothing is in flight for
it), and S gets those 30 at its return (session present 1). D. The limits
change with S connected, to no maximum of messages and `max_queued_bytes`
2000: of 100 more, 5 go in flight and 7 are queued (records of 296 bytes.
The test takes any count the bytes allow). E. S goes away with no DISCONNECT
and P publishes 50: all dropped, the queue already holds its 2000 bytes (the
limits a connection changed were saved with the queue). F. P retains 10
messages in `r/0` to `r/9`, and the driver gives the broker the SUBSCRIBE of
S to `r/#` with S gone, as when the connection ends while S gets the retained
messages of an earlier filter. The 10 are dropped too. Up to 7.34.57 they
passed the limit and went to the queue. Five WARNINGs, one for each time a
queue begins to drop (none in the step 0 and in the step F), and no leak. Red
on 7.33.0: the two attributes were never asked. The queue held 100, 50, 100,
100 and 150 messages in the steps A to E, S got them all, and no WARNING was
said.

`test_mqtt_publish_oversize` (`main_publish_oversize.c` +
`c_publish_oversize.c`) uses two RAW MQTT 5 clients on plain sockets of the
driver (port 18132). S connects with Maximum Packet Size 60 and Topic Alias
Maximum 10 and subscribes to `o/#`. P publishes, each with a Message Expiry
Interval: 50 messages of 100 bytes to `o/a` (none fits 60), `ok1` and
`ok2` to `o/a`, one of 100 bytes to `o/b`, and `ok3` to `o/b`. S must get
three PUBLISH: `ok1` with the topic `o/a` and the alias 1, `ok2` with an
empty topic and the alias 1, `ok3` with the topic `o/b` and the alias 2. The
broker says the 51 drops with ONE WARNING (*"Dropping too large outgoing
PUBLISH"*), counts them in `msgs_dropped_oversize` of the connection, and
ends with no leak. Red on 7.33.0: `ok1` and `ok3` came with an EMPTY topic
and an alias S was never told (the alias was held by the PUBLISH that was
dropped), 51 WARNINGs, no `msgs_dropped_oversize`, and, with
`CONFIG_DEBUG_TRACK_MEMORY`, *"system memory not free"*: 408 blocks, 53244
bytes, the two properties of each drop.

`test_mqtt_retained` (`main_retained.c` + `c_retained.c`, port 18140) pins
what a SUBSCRIBE gets of the retained messages, so a change of how the broker
finds them cannot change it. A raw MQTT 5 publisher stores retained messages
(`r/a/1`, `r/a/2` QoS 1, `r/b/1` QoS 2, `r/b/1/x`, `r`, `/r`, `r/a/`,
`$foo/x`, `other`, `$SYS/x`, `$share/g/q`). Then, for each filter, a new raw
client subscribes and sends a PINGREQ: what it got before the PINGRESP must be
the list of the step, entry by entry and in order (topic, payload, QoS, retain
flag, Subscription Identifier, Message Expiry Interval). A filter without
wildcards gets its topic. `+` takes one level, `#` the rest and the parent
level. The order is the one the topics were first stored in. A filter that
starts with a wildcard gets no `$` topic, and `$foo/#` gets them. `$SYS`
topics are not stored. A shared subscription gets none. The QoS is the lower
of the two. MQTT 3.1.1 gets them at every SUBSCRIBE. MQTT 5 with Retain
Handling 1 only when the subscription is new, with 2 never. Two filters of
one SUBSCRIBE get theirs one after the other. An empty payload deletes, a new
payload replaces in place. A message past its expiry (2 s) is not sent. A
retained PUBLISH to `$share/g/q` is not kept, and a WARNING says it: no
filter gets it (up to 7.44.5 `q`, `+` and `#` did). About 7 s. The rest is
green on 7.33.0 too: it is the test that the new lookup of SEC-16 delivers
what the old one did.

`test_mqtt_retained_limit` (`main_retained_limit.c` + `c_retained_limit.c`,
port 18141) runs the broker with its defaults first: both limits read 0, and
five retained topics, one of 9 bytes, are all kept with no log. The test
deletes them and writes `max_retained_messages` 3 and `max_retained_payload`
8 with the yuno's `write-attr`. A raw subscriber of `t/#` stays connected and
must get every message live. A raw MQTT 5 publisher stores `t/1`, `t/2`,
`t/3`, then `t/4` (QoS 1): not kept, delivered live, PUBACK Success, with the
one WARNING *"Mqtt: retained message not kept, past the limit of the
broker"*. `t/2` again is replaced. `t/5` to `t/8` are not kept (their
WARNINGs fall in the 10 s of the first). An empty payload deletes `t/1`, and
then `t/9` is kept. `t/3` with 9 bytes is not kept, and `t/3` keeps the
message it had. A retained will on `t/w` of a client that closes without
DISCONNECT is delivered live and not kept. Then the test writes
`max_retained_messages` 0, and `t/10` is kept. After each group a new client
subscribes, and `list-retains` is counted. Last, a topic that starts with `.`
and one of 258 bytes: the store has no name for them, so they are not kept
(two ERRORs each up to 7.44.5, one with a stack). Red on 7.33.0: the broker has no
such attributes and keeps all of them.

`test_mqtt_sub_acl` (`main_sub_acl.c` + `c_sub_acl.c`, port 18142) runs the
broker with `enable_acl` on and `deny_subscribes` `["denied/topic"]`, and six
raw MQTT 3.1.1 clients. Five subscribe, one after the other, and the SUBACK
of each is compared code by code. `acl_plus`, whose group has `subscribe_acl`
`["room/+", "tree/#", "end/marker"]`: `room/#` and `$share/g/room/#` refused
(`0x80`), `room/+`, `room/a`, `tree/+/x`, `tree/#` granted, `other/x`
refused. `acl_deny`: `$share/g/denied/topic` and `denied/topic` refused,
`denied/+` and `denied/other` granted (the list names filters, it protects
no topic). `acl_victim` subscribes `t/x`, `acl_ghost` only the marker, and
`acl_evil` `t/x/@subs/acl_ghost`. Then `acl_pub` publishes `room/a/deep`,
`room/a`, `t/x`, `t/x/@subs/acl_ghost`, `denied/topic` and `end/marker`,
which every subscriber has: with its marker a client has got all it was
going to get, and it must be exactly its own (`acl_plus` only `room/a`,
`acl_ghost` nothing, `acl_evil` its own topic). Last, `acl_evil` subscribes
`t/x/@subs/acl_victim/qos/z` (SUBACK 0) and a second round is published.
Red on 7.33.0: `room/#`, `$share/g/room/#` and `$share/g/denied/topic`
granted, `room/a/deep` delivered to `acl_plus`, `t/x` delivered to
`acl_ghost`, and no SUBACK for the last filter (*"Failed to create tree
node"*). Its driver says *"TEST: stopped before its end"* if the yuno is
stopped (the auto kill of the main) before its last check. About 1.5 s.

`test_mqtt_acl_live` (`main_acl_live.c` + `c_acl_live.c`, port 18155) changes
the read ACL with the subscriptions alive. Six raw MQTT 3.1.1 clients
subscribe `a/x` with `enable_acl` off, so all of them are granted. Then
`enable_acl` is written `true`, and `live_off`, whose group does not grant
`a/x`, loses it. After a first round of messages, one action changes the
rest: the pattern leaves the group of `live_edit` and of `live_saved` (a
persistent session), `live_left` is unlinked from one of its two groups,
`live_moved` is updated with `autolink` to a group that does not grant `a/x`
and to its own one again, and the node of `live_gone` is deleted. The second
round shows what each one holds: `live_moved` lost nothing, `live_left` keeps
`b/x`, and `live_gone` holds nothing. The broker says it in one WARNING, with
4 clients and 5 subscriptions. The saved session keeps the marker alone. Red
on 7.44.5: each one goes on receiving `a/x`.

Then another column of a group is written: the broker makes no check (the
`machine` trace shows no `EV_CHECK_SUBSCRIPTIONS`). At the end
`with_link_events` of the treedb is turned off and `live_moved` is unlinked
from its group: the broker makes one check of all the clients, and
`live_moved` loses `a/x`, `a/+` and `$share/s/a/x`. About 1.5 s.

`test_mqtt_qos0_not_read` (`main_qos0_not_read.c` + `c_qos0_not_read.c`,
port 18152) pins `max_qos0_unwritten_bytes` (1000000 on the broker's side).
`nr_stall` and `nr_read` subscribe `f/#` with QoS 0. `nr_read` reads every
20 ms and `nr_stall` does not read (its socket has a small receive buffer).
`nr_pub` publishes 16000 QoS 0 messages of 1000 bytes, 100 every 20 ms.
It waits while `nr_read` has 500 or more of them to get, so a loaded machine
does not make `nr_read` a client that does not read.
`nr_read` gets the 16000 and none of its messages is dropped. The transport
of `nr_stall` (`cur_tx_bytes` of its `C_TCP`) holds no more than the limit
and one message, and the rest is counted in `msgs_dropped_qos0` of its
connection, with ONE WARNING. Then `nr_stall` reads: what it gets plus what
was dropped is the 16000, and one more message published reaches both
(nothing more is dropped). Each step waits for what it needs (up to 30 s).
Red without the limit (*"GClass Attribute NOT FOUND"*, and 12.8 MB held in
the transport of `nr_stall`). About 4 s.

`test_mqtt_queue_watchers` (`main_queue_watchers.c` + `c_queue_watchers.c`,
port 18150, the yuno ticking every 0.1 s) pins `watch_rt_disks` false of the
tranger of the queues (`'tranger_queues.watch_rt_disks': false` in `global`).
Eight raw MQTT 3.1.1 clients with a persistent session connect: the store
holds the two topics of each, and the yuno holds as many inotify instances
as before them (it counts the `inotify` links of `/proc/self/fd`). The
queues work as with the watch: `qw_0` subscribes `k/#` with QoS 1 and goes,
`qw_1` publishes `k/1` with QoS 1, `list-queues` lists the message that
waits, `qw_0` returns, finds its session and gets it. When every client
has gone the instances are still those of the start. Each phase waits for
what it needs (up to 10 s), so it does not depend on the load. Red without
the attribute (*"GClass Attribute NOT FOUND"*, and 34 instances against 18:
two per session, also with the clients gone). About 2 s.

`test_mqtt_broker_restart` (`main_broker_restart.c` + `c_broker_restart.c`,
port 18151) pins what a broker does, at its start, with the sessions that
were connected when it died. The yuno runs TWICE on one work dir. The first
run is a child process: `rs_w` (3.1.1, a persistent session) subscribes
`w/#` with QoS 1 and disconnects. `rs_r` (5, Session Expiry 4) connects,
disconnects and resumes its session. `rs_a` (5, Session Expiry 4), `rs_b`
(5, Session Expiry 60, a will to `w/b`), `rs_c` (the same, a will to `w/c`
with Will Delay 1) and `rs_d` (3.1.1, clean session, a will to `w/d`)
connect. 5 s after the DISCONNECT of `rs_r` the driver kills the process
with SIGKILL (any other end of the child fails the test). The second run
starts on that store: the session of `rs_d` is not there, `rs_w` finds the
wills `w/b` and `w/d` in its queue and not `w/c`, which comes after its
delay. 2 s later `rs_r` and `rs_a` are still there, and both expire after
their 4 s counted from the start. `rs_t` (5, Session Expiry 1) is taken
over by a second connection when its first is 6 s old, and resumes its
session. Red up to 7.33.0 (the session of `rs_d` in the store, `rs_r` and
`rs_a` expired at the first tick, `w/b` and `w/d` not published, session
present 0 for `rs_t`). It runs alone (`RUN_SERIAL`): its checks are 2 to 8 s
of wall clock after the start. About 13 s.

`test_mqtt_session_paths` (`main_session_paths.c` + `c_session_paths.c`,
port 18143, `timeout_payload` 1 s, the yuno ticking every 0.1 s) pins what a
client sees of the paths of a session that the performance round of 7.33
changed, with five raw clients. `pp_a` (3.1.1, clean session) sends CONNECT,
SUBSCRIBE and a PUBLISH in one write (all processed), a PUBLISH cut in two
writes 0.3 s apart (delivered at its last byte, not before), and a PUBLISH
whose payload never comes (*"Timeout waiting mqtt PAYLOAD data"*, closed).
While it only used QoS 0 the store of the queues holds no topic of it. After
its first QoS 1 message, both. After its close, none. `pp_d` (5, Session
Expiry 2) holds `o/+` (QoS 0, Subscription Identifier 5), `o/#` (QoS 1,
identifier 9) and `$share/g/s/#`: a QoS 1 PUBLISH of `pp_c` to `o/x` reaches
it once, with QoS 1 and both identifiers, and `pp_c` (its own filter, QoS 0)
with QoS 0. `s/1` reaches it by the share group. Then `pp_b` (5, a will
with Will Delay 1) and `pp_d` leave with no DISCONNECT: the will is
published once, the retained message with a Message Expiry Interval of 3 s
leaves the store, the session of `pp_d` expires and takes its subscriptions,
its share group and the topics of its queues, and the session of `pp_b`
stays. `pp_e` (5, Session Expiry 3, a will with Will Delay 1) leaves with
them: its will is published once, and then its session expires (red up to
7.33.0: publishing the delayed will erased the time of the disconnect, and
the session stayed for ever). When the last client has gone `normal-subs`
and `shared-subs` answer `{}`. Red before the queues were opened on demand
(the topics of `pp_a` exist with QoS 0 only) and before that fix of the
expiry. Every other check is green before and after. It runs alone
(`RUN_SERIAL`): its phases are 0.2 to 0.4 s apart. About 7 s.

The tests that keep a store (`acl`, `queued_in`, `client_queues`, `qos0_not_read`,
`out_flight`, `wrong_ack`, `client_pubrec`, `closed_in_send`, `packet_edges`, `gate_prot`, `gate_acks`, `gate_limits`,
`client_noqueue`, `gate_cut`, `gate_flood`, `gate_answers`,
`broker_takeover`, `broker_no_play`, `broker_answers`, `broker_stop_drain`,
`gate_reader`, `broker_sessions`, `broker_session_subs`,
`broker_stop_dropped`, `broker_treedb_src`,
`queue_limits`, `publish_oversize`, `retained`, `retained_limit`,
`sub_acl`, `acl_live`, `session_paths`, `queue_watchers`, `broker_restart`)
work in a dir of
their own run, `<$TMPDIR or /tmp>/test_mqtt_<name>.<pid>.<n>`
(`test_work_dir.c`), removed at the end. Each binary has a port of its own.
So they run at once (`ctest -j`). Up to 7.25.20 each wiped a fixed
`/tmp/test_mqtt_<name>` at its start.

## Run

```bash
ctest -R '^c_mqtt/' --output-on-failure --test-dir build
```

Requires `CONFIG_MODULE_MQTT=y`.
