# perf_mqtt_churn

Benchmark of the MQTT connections of the embedded broker (`C_AUTHZ` +
`C_MQTT_BROKER` on `mqtt://127.0.0.1:24340`), in one yuno, from
[`perf_mqtt`](../perf_mqtt/README.md): what a device that comes and goes
costs. `perf_mqtt` holds one connection and measures its publications.

The client (`C_PERF_MQTT_CHURN`, over `C_IOGATE` -> `C_CHANNEL` ->
`C_PROT_MQTT2` -> `C_TCP`) connects (CONNECT, CONNACK), subscribes
`perf/topic` (SUBSCRIBE, SUBACK) and disconnects (DISCONNECT, and it closes
its transport), `connections` times (2 000), timed from the first CONNACK.
It has a clean session and the same client id every time, so the broker
opens and closes its session, its subscription and its queues in each
connection. An error, or a connection closed before its SUBACK, fails it.
The broker's store goes in `/tmp/store/perf_mqtt_churn`.

The transport of the client connects on demand
(`timeout_between_connections` -1): `C_PERF_MQTT_CHURN` asks for the next
connection (`EV_CONNECT`) from an event it posts to itself when the
previous one closes.

## Run

```bash
$YUNETAS_OUTPUTS/bin/perf_mqtt_churn                               # 2 000 connections, the reference size
$YUNETAS_OUTPUTS/bin/perf_mqtt_churn --config-file=small.json      # 300 connections: what ctest runs
```

Another size goes in a config file, like `small.json`:

```json
{
    "global": {
        "perf_mqtt_churn.connections": 300
    }
}
```

It prints one line:

```
#TIME (count: 2000): elapsed 9629803936 ns, ops/sec        207 : mqtt connect, subscribe, disconnect
```

The time is wall clock, and less than half of it is CPU: each connection
makes and removes directories and files of the store, with their `fsync()`
(on a VM, `strace -c`: 4 `fsync()`, 7 `mkdir()`, 7 `rmdir()` and 18
`unlink()` a connection). So the figure depends on the disk of `/tmp`:
compare releases on one machine, with `strace -c -w` or
`valgrind --tool=callgrind` beside the clock.
