# perf_qiogate

Benchmark of a `C_QIOGATE`: what a message pays to be queued in its
persistent queue (a timeranger2 topic), sent to the bottom side and acked.
It is the way out of a yuno that must not lose a message: a gate to another
node or to a database.

| Service | GClass | Role |
|---|---|---|
| `perf_qiogate` | `C_PERF_QIOGATE` | Creates the gate, sends it `messages` messages (`EV_SEND_MESSAGE`) of 13 fields, about 230 bytes of JSON, and tells the sink when to ack them. |
| `gate` | `C_QIOGATE` | The gate, with its queue in `~/tests_yuneta/perf_qiogate` (topic `msgs`). |
| `sink` (child of `gate`) | `C_PERF_QSINK` | The bottom side, in the place of the channel to a peer: it takes each message, keeps its ack (`trq_answer()`), and publishes the acks kept as `EV_ON_MESSAGE` when it gets `EV_PERF_ACK`. |

One case per timeout of the timer of `C_PERF_QIOGATE`, `messages`
(100 000) messages each:

| Case | What it measures |
|---|---|
| `ack_each` | Each message is acked before the next one is sent: one pending ack at most. |
| `ack_batch` | The acks arrive in batches of `batch` (100): the gate holds up to 100 pending acks. |
| `save_batch_20`, `save_batch_100` | As `ack_batch`, with the attribute `save_batch_msgs` of the gate at 20 and at 100: that many messages in each write of the queue. |

## Run

```bash
$YUNETAS_OUTPUTS/bin/perf_qiogate                                  # 100 000 messages, the reference size
$YUNETAS_OUTPUTS/bin/perf_qiogate --config-file=small.json         # 5 000 messages: what ctest runs
```

Another size goes in a config file, like `small.json`:

```json
{
    "global": {
        "C_PERF_QIOGATE.messages": 5000
    }
}
```

Every result is one line of JSON on stdout, for example:

```json
{"bench": "perf_qiogate", "case": "ack_each", "seconds": 1.249686, "cpu_seconds": 1.235541, "ops": 100000, "us_per_op": 12.497, "cpu_us_per_op": 12.355, "batch": 1}
```

`seconds` and `us_per_op` are wall clock time. `cpu_seconds` and
`cpu_us_per_op` are the CPU time of the process: compare releases with the
CPU time. The first line gives `yuneta_version` and `track_memory`. The
queue is removed at the end. A case that leaves a message in the queue or a
pending ack, or whose sink did not get every message, logs an ERROR, and an
ERROR in the log makes it exit -1.

## Against another release

Compile the other release's `c_qiogate.c` (with the headers of
`kernel/c/root-linux/src`), or its `tr_queue.c` (`kernel/c/timeranger2/src`),
and put its object before the libraries in the link line of the benchmark
(`build/CMakeFiles/perf_qiogate.dir/link.txt`). The binary must keep the
name `perf_qiogate` (the yuno role), so put each variant in its own
directory, and link the object of this release the same way. Run them
alternated, 8 rounds or more, and compare the mean and the spread of
`cpu_us_per_op`.
