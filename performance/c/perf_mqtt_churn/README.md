# perf_mqtt_churn

Benchmark of the MQTT connections of the embedded broker (`C_AUTHZ` +
`C_MQTT_BROKER` on `mqtt://127.0.0.1:24340`), in one yuno, from
[`perf_mqtt`](../perf_mqtt/README.md): what a device that comes and goes
costs. `perf_mqtt` holds one connection and measures its publications.

The client (`C_PERF_MQTT_CHURN`, over `C_IOGATE` -> `C_CHANNEL` ->
`C_PROT_MQTT2` -> `C_TCP`) connects (CONNECT, CONNACK), subscribes
`perf/topic` (SUBSCRIBE, SUBACK) and disconnects (DISCONNECT, and it closes
its transport when the DISCONNECT is written), `connections` times (2 000),
timed from the first CONNACK. An error, or a connection closed before its
SUBACK, fails it. The broker's store goes in `/tmp/store/perf_mqtt_churn`,
and each run deletes the store of the previous one when it starts.

The client uses MQTT 5 with Clean Start 1 and the same client id every
time. Its Session Expiry Interval is 0xFFFFFFFF, the default `-1` of
`mqtt_session_expiry_interval`, so its session does not end with its
connection. So the broker opens the session, its subscription and its two
queues at each CONNECT, and the Clean Start of the next CONNECT deletes
them.

The transport of the client connects on demand
(`timeout_between_connections` -1): `C_PERF_MQTT_CHURN` asks for the next
connection (`EV_CONNECT`) from an event it posts to itself when the
previous one closes.

## With sessions stored in the broker

`stored_sessions` (0 by default) is the number of sessions that the broker
holds before the timed connections. As many clients, each one with its own
client id (`perf_stored_<n>`), connect, subscribe and disconnect once. Those
connections are not timed. Their sessions do not expire, so they stay in the
broker with their subscription and their queues.

The benchmark then answers this question: does a connection cost more when
the broker holds many sessions? Compare `cpu_us_per_op` of two runs with the
same `connections`: one with `stored_sessions.json`, and one with
`stored_sessions` 0.

```json
{
    "global": {
        "tranger_queues.watch_rt_disks": false,
        "perf_mqtt_churn.connections": 1000,
        "perf_mqtt_churn.stored_sessions": 2000
    }
}
```

With 2 000 sessions the watch of the queues must be off
(`watch_rt_disks` false), as in a broker of many sessions. With it on, each
session holds two inotify instances, and the run fails when the user has no
more of them. See
[MQTT broker](https://doc.yuneta.io/mqtt-broker#mqtt-broker-queue-watchers).

Measured on the reference laptop on 2026-12-30, 1 000 timed connections and
one run of each:

| `stored_sessions` | CPU of a connection | Wall clock of a connection |
|---|---|---|
| 0 | 3.74 ms | 28.8 ms |
| 2 000 | 3.95 ms | 28.7 ms |

## Run

```bash
$YUNETAS_OUTPUTS/bin/perf_mqtt_churn                               # 2 000 connections, the reference size
$YUNETAS_OUTPUTS/bin/perf_mqtt_churn --config-file=small.json      # 300 connections and 20 stored sessions: what ctest runs
$YUNETAS_OUTPUTS/bin/perf_mqtt_churn --config-file=stored_sessions.json    # 1 000 connections with 2 000 stored sessions
```

Another size goes in a config file, like `small.json`:

```json
{
    "global": {
        "perf_mqtt_churn.connections": 300,
        "perf_mqtt_churn.stored_sessions": 20
    }
}
```

It prints two lines, the second one with the CPU time of the process (the
broker and the client):

```
#TIME (count: 2000): elapsed 9629803936 ns, ops/sec        207 : mqtt connect, subscribe, disconnect
{"bench": "perf_mqtt_churn", "case": "connect_subscribe_disconnect", "stored_sessions": 0, "seconds": ..., "cpu_seconds": ..., "ops": 2000, "us_per_op": ..., "cpu_us_per_op": ...}
```

The wall clock is mostly the disk: each connection
makes and removes directories and files of the store, with their `fsync()`
(on a VM, `strace -c`: 4 `fsync()`, 7 `mkdir()`, 7 `rmdir()` and 18
`unlink()` a connection). So the figure depends on the disk of `/tmp`:
compare releases on one machine, with `strace -c -w` or
`valgrind --tool=callgrind` beside the clock.

These figures are for a session whose queues the broker opens at its
CONNECT, as for this client. The broker opens the queues of a session that
ends with its connection (MQTT 5 with Session Expiry 0, MQTT 3.1.1 with a
clean session) only at its first QoS 1 or 2 message. So the figures do not
apply to such a client that uses only QoS 0: the broker creates no queues
for it.
