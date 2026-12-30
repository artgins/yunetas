# perf_replica

Benchmark of a live replica: a store that one node writes and another node
follows (`kernel/c/timeranger2/DESIGN-live-replica.md`). It answers two
questions: how far behind its store the replica is, and what it costs to each
process.

`perf_replica.py` runs three processes of the program `perf_replica`, joined
by TCP, as in a real installation. The attribute `role` says what each one is:

| Role | What it has | In a real installation |
|---|---|---|
| `store` | A `C_TRANGER` with a journal. It writes `rate` records each second, one key after another, of 13 fields and about 230 bytes of JSON. | The yuno of the data. |
| `sender` | A `C_REPLICA_SENDER` (the source of `archive_sender`). | `archive_sender`, in the node of the data. |
| `keeper` | A `C_ARCHIVE_KEEPER` with `replicas_directory` (the source of `archive_keeper`). | `archive_keeper`, in the other machine. |

By default there are 10 000 keys and 10 000 records each second: 10 000
devices that say where they are one time each second. This is the worst case
of a replica, because each round of the journal has a change in every file.

## Run

```bash
cd performance/c/perf_replica
./perf_replica.py                                    # 10 000 keys, 10 000 records/s, 60 seconds
./perf_replica.py --keys=2000 --rate=20000           # another load
./perf_replica.py --no-journal                       # only the store: what the journal costs
./perf_replica.py --verbose                          # the line that each process says each second, too
./perf_replica.py --keys=500 --rate=500 --warm-up=3 --seconds=5     # what ctest runs
```

The run has three parts:

1. The store writes the first record of each key. The benchmark waits
   `--warm-up` seconds (15) for the keeper to get the base (the whole store).
2. The figures are of the next `--seconds` seconds (60).
3. The store stops. The benchmark waits for the last round, and compares the
   replica with the store by `diff -r`.

The exit code is not 0 if the replica is not the store, if the replica was
more than `--max-behind` seconds behind (10), or if a process logs an ERROR.
The files are in `~/tests_yuneta/perf_replica`, or in `--directory`. A good run removes them, and each run
begins with an empty directory. The benchmark removes only a directory that it made. If the one that you
give has other files, the benchmark stops and says so.

## Output

One line of JSON for each result. This is a run with `--seconds=20` in a Core i7-11370H:

```json
{"bench": "perf_replica", "case": "load", "keys": 10000, "records_per_second": 9996, "seconds": 19.6, "round_ms_max": 103.9, "round_files_max": 20000}
{"bench": "perf_replica", "case": "keeper", "cpu_percent": 29.2, "rss_mb": 21, "late_ms_max": 11}
{"bench": "perf_replica", "case": "sender", "cpu_percent": 16.4, "rss_mb": 74, "late_ms_max": 42}
{"bench": "perf_replica", "case": "store", "cpu_percent": 31.3, "rss_mb": 75, "late_ms_max": 84}
{"bench": "perf_replica", "case": "lag", "acks": 18, "ack_ms_mean": 359, "behind_ms_max": 3081}
{"bench": "perf_replica", "case": "even", "seconds": 0.0}
{"bench": "perf_replica", "case": "end", "seconds": 8.9, "replica_is_the_store": true}
```

| Field | Meaning |
|---|---|
| `round_ms_max`, `round_files_max` | The longest round of the journal, and the most files in one round. The yuno of the store does nothing else during a round. |
| `cpu_percent`, `rss_mb` | Of each process: the CPU (100 is one core) and the most memory. |
| `late_ms_max` | The most that a timer of 50 ms came late: how long the event loop of that process was busy. |
| `ack_ms_mean` | From the instant of a round to the answer of the keeper that says that it is in its disk. |
| `behind_ms_max` | The most that the replica lacked: what is lost if the node of the store burns at the worst moment. |
| `seconds` of `even` | From the stop of the store to the answer of the keeper that has all of it in its disk. |
| `seconds` of `end` | From the same instant until the tree of the replica is the store: the keeper writes it in its next checkpoint. |

## The keeper in another machine

With three processes in one machine, the keeper and the store share the disk
and the cores. To put the keeper in another machine, copy the program (a fully
static build runs on any Linux of the same architecture) and the script there.
Then run one side in each machine, the keeper first:

```bash
./perf_replica.py --only=keeper --program=./perf_replica --url=tcp://0.0.0.0:7971   # in the other machine
./perf_replica.py --only=node --url=tcp://<the other machine>:7971                  # in this one
```

The side `node` gives the figures of the store, of the sender and of the lag.
The side `keeper` shows the line that its process says each second, and it
ends with ctrl+c. The clocks of the two machines have no part in the lag: the
sender reads the instant of its own round. Each side leaves its files in its
directory (`--directory`), and you compare the two trees:

```bash
rsync -acni --delete ~/tests_yuneta/perf_replica/store/tr_perf_replica/ \
    <the other machine>:<directory>/replicas/perf_node/tr_perf_replica/tree-<n>/store/
```

It prints nothing when the replica is the store. The link has no TLS and no
authentication: stop the keeper when the measure ends.
