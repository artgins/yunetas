# perf_c_timer

Benchmark of arming and disarming a `C_TIMER` while many other `C_TIMER`
are armed in the yuno. A server with N connections keeps a keepalive or an
inactivity timer armed for each one, and a protocol arms and disarms its
payload timer with every frame. An armed `C_TIMER` is a subscription to the
`EV_TIMEOUT_PERIODIC` of the yuno, so the cost of a pair can grow with N.
It is the only benchmark that holds many armed timers: `perf_ievent` and
`perf_mqtt` hold one connection.

A yuno with one service, `C_PERF_TIMER`. One step per timeout of its own
timer. A step arms timers (periodic, of an hour: none fires) until N are
armed, with N `timers`/100, `timers`/10 and `timers` (100, 1 000 and
10 000), and then times `pairs` (100 000) pairs of each case:

| Case | What it measures |
|---|---|
| `newest_<N>` | One more timer armed (`set_timeout()`) and disarmed (`clear_timeout()`): the last one armed. |
| `oldest_<N>` | The timer armed the longest ago disarmed and armed again, in turn. |
| `random_<N>` | The same with a timer picked at random (a fixed sequence). |

## Run

```bash
$YUNETAS_OUTPUTS/bin/perf_c_timer                                  # up to 10 000 timers, the reference size
$YUNETAS_OUTPUTS/bin/perf_c_timer --config-file=small.json         # up to 1 000 timers, 20 000 pairs: what ctest runs
```

Another size goes in a config file, like `small.json`:

```json
{
    "global": {
        "C_PERF_TIMER.timers": 1000,
        "C_PERF_TIMER.pairs": 20000
    }
}
```

Every result is one line of JSON on stdout, for example:

```json
{"bench": "perf_c_timer", "case": "random_10000", "timers": 10000, "seconds": 1.077474, "ops": 100000, "ns_per_op": 10774.7}
```

`ns_per_op` is the wall clock time of one pair. The first line gives
`yuneta_version` and `track_memory`. An ERROR in the log (a timer of the
benchmark that fires) makes it exit -1.

## What to read in it

`newest_<N>` must not grow with N. `oldest_<N>` and `random_<N>` grow:
disarming a timer that is not the last one armed moves the subscriptions
after it in the list of the yuno. On a shared VM, 7.33.0 and the changes
after it: about 1.1 us a pair at 100 timers in the three cases, and at
10 000 timers 1.5 us (`newest`), 4.5 us (`oldest`) and 10.8 us (`random`).

## Against another release

Compile the other release's `gobj.c` (with the headers of
`kernel/c/gobj-c/src`) and put its object before the libraries in the link
line of the benchmark (`build/CMakeFiles/perf_c_timer.dir/link.txt`). The
binary must keep the name `perf_c_timer` (the yuno role), so put each
variant in its own directory, and link the object of this release the same
way. Run them alternated, 8 rounds or more, and compare the mean and the
spread; `valgrind --tool=callgrind` gives the instructions of a pair with
no noise (the three cases are functions of their own: `case_newest`,
`case_oldest`, `case_random`).
