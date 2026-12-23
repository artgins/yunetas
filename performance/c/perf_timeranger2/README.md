# perf_timeranger2

Benchmark of timeranger2 alone (no gclass, no yuno): the open of a store, the
create of topics, a tm query, and the read path of an iterator as a master and
as a replica.

| Case | What it measures |
|---|---|
| `build_appends` | The appends that build the store of `open`: 2000 keys x 10 daily md2 files x 20 rows. |
| `open_master`, `open_replica` | One open of that topic (20 000 md2 files), mean of 10, as a master and as a replica. |
| `create_topic` | 10 topics created (each one writes its topic files with their fsyncs). |
| `topic_version_change` | The `topic_version` of those 10 topics raised. |
| `tm_build_appends` | The appends of a topic of 1 key x 30 daily files x 20 000 rows. |
| `tm_query_unmigrated` | A tm query of one minute (`from_tm` / `to_tm`) in the middle file of that topic: a filter on its 600 000 rows. The name is the one it had while the tm markers existed (7.25.5..7.25.22), kept so the reports chart one trend. `mark_tm_order` and `tm_query_migrated` went with the markers. |
| `append_rt_no_rkey` | 200 000 appends over 100 keys with one keyless `rt_mem` list open, with no `rkey`. Each case has a topic of its own, and its keys are made before the timed part. The records the list got (`records_seen`) are checked: a wrong count fails the case. |
| `append_rt_rkey` | The same with the `rkey` `^0+1$`: one key of the 100 goes to the list. |
| `append_rt_rkey_costly` | 200 appends over 20 keys of 20 digits with the anchored `rkey` `(*NO_JIT)^(0+)+$`, which reaches the limit of one match on 19 of them. |
| `first_append_rt_rkey_unanchored` | The first append of 200 new keys of 255 bytes with a list whose `rkey` is unanchored and costly at every position (`RK_UNANCHORED`): what a writer pays for a new key, once for each list. The pattern matches every key (`\|$`), so a list that judged them all got 200 records. One that gave up on keys says how many (`keys_not_judged`) and `"complete": false`: its time is the time of a judgement that stopped, not a speed-up. |
| `load_rt_rkey_unanchored` | The load of a live list (`tranger2_open_list()`) over 3000 keys of 36 bytes with that `rkey`: its time, `refused` 1 when the budget of the load refused it, `keys_not_judged`, and `"complete": false` for either. |
| `read_open_<role>` | The open and the close of an unfiltered iterator on a key of 10 000 rows (10 daily files x 1000 rows), mean of 2000. `<role>` is `master` or `replica`: the same store opened by the tranger that owns it and by one that follows it. |
| `read_open_filtered_<role>` | The same with a filter (`from_rowid`/`to_rowid`, 100 rows in the middle of the key): the open builds the iterator's index. |
| `read_page1_<role>` | `tranger2_iterator_get_page()` of 1 row of the unfiltered iterator, mean of 20 000: what one page costs beyond its rows. |
| `read_page1_filtered_<role>` | A page of 1 row of the filtered iterator (a position of its index), mean of 20 000. |
| `read_page100_<role>` | A page of 100 rows of the unfiltered iterator, mean of 1000. |
| `keys_first_append` | The first append of each of 4000 keys of a topic: each one makes the directory and the two files of its key. Each line of this phase says `fds_open`, the descriptors the process holds open after it: a master keeps the two files of each key it wrote or read, up to a ceiling (half of the soft limit of open files, in descriptors, whatever keys they are of). |
| `keys_load_first` | The store opened again, and the first load of a keyless list with no realtime (`to_rowid` -1) over the 4000 keys: what a treedb does with each topic when it opens. Per key. |
| `keys_load` | The same load again, mean of 10: the files of the keys are already open. Per key. |
| `keys_append_each` | One more append to each of the 4000 keys, in turn. Per key. |
| `cipher_appends_plain`, `cipher_appends_encrypted` | 200 000 appends to one key (10 daily files), in a plain store and in a store with keys (`tranger2_set_keys()`): what encryption at rest costs an append. A database of its own. |
| `cipher_appends_group`, `cipher_load_group` | The same with the key of a group (`tranger2_set_groups_dir()`, the group `"{key}"`): what a group frame costs over a frame of the store. |
| `cipher_load_plain`, `cipher_load_encrypted` | The load of those records by a keyless list, per record: what it costs a read. |
| `cipher_appends_keys_plain`, `cipher_appends_keys_encrypted` | 200 000 appends over 500 keys in turn, each key its file and each file its data key: what encryption at rest costs a store of many keys. It measures the cache of the data keys (`tr2_cipher.c`); with a cache too small for the files in use, each append builds its cipher again. Run it with a limit of open files above 1 100. |
| `batch_appends_1`, `batch_appends_5`, `batch_appends_20`, `batch_appends_100` | 200 000 records of some 300 bytes to one key, one by one (`tranger2_append_record()`) and in lists (`tranger2_append_records()`), per record. |
| `compress_open_<state>` | The open of a topic of 1 key x 10 daily files x 20 000 records of a device. `<state>` is `plain`, before its files are compressed, or `compressed`. |
| `compress_load_<state>` | The load of its 200 000 records in order, per record. |
| `compress_page_1_<state>` | Pages of 1 row in turn through all the files, mean of 20 000: each one expands a block that is not in memory. |
| `compress_files`, `compress_expand` | The compression of the ten files, and the way back, per record, with `bytes_before` and `bytes_after`. |

## Run

```bash
$YUNETAS_OUTPUTS/bin/perf_timeranger2            # every phase, the reference sizes
$YUNETAS_OUTPUTS/bin/perf_timeranger2 tm         # one phase: open, create, tm, read, rkey, keys, cipher, batch or compress
$YUNETAS_OUTPUTS/bin/perf_timeranger2 --small    # sizes / 10: what ctest runs
$YUNETAS_OUTPUTS/bin/perf_timeranger2 '--rkey=(*NO_JIT)(?:a?|b?)(?:~?){30000}(?!)' rkey   # another pattern for the two unanchored cases
$YUNETAS_OUTPUTS/bin/perf_timeranger2 --rkey-compiled-max=1024 rkey   # their lists with the cap of a peer's list
```

`--rkey=<pattern>` puts another pattern in place of `RK_UNANCHORED`: a study of
the worst case. The first line says the pattern (`rk_unanchored`). With another
pattern the count of records is not checked. `make_report.py` shows a figure
marked `gave_up` (by `analyze.py` of the kit, from `complete` and `refused`) in
grey, with its text in place of a factor: a run that did less is not faster.

Every result is one line of JSON on stdout, for example:

```json
{"bench": "perf_timeranger2", "case": "open_master", "seconds": 0.082630, "ops": 1, "us_per_op": 82630.000, "keys": 2000, "md2_files": 20000}
```

The first line gives `yuneta_version`, `track_memory` and the sizes, the `rk_*` ones too. The logs go to stderr, so stdout has only the JSON lines. The
store is `~/tests_yuneta/perf_timeranger2`, removed at the end.

## Against another release

Compile the other release's `timeranger2.c` and put its object before the
libraries in the link line of the benchmark (the one in
`build/CMakeFiles/perf_timeranger2.dir/link.txt`). Run the two binaries
alternated, 10 rounds or more, with a `sync` and a pause before each run (a
run leaves much to write back, and it slows the next one), and compare mean
+- standard deviation. Linked against 7.25.5..7.25.22, the topic the tm phase
creates marks its tm order, and `tm_query_unmigrated` is the query of a marked
topic (~7 ms, the files out of range skipped). Linked against 7.25.4 it is the
query of 7.25.4 (~13 ms, wrong when a file's tm went back). The figures are in
`../README.md`.

## The worst measured cost of an `rkey`

The time of one judgement of a key has no bound of its own but the compiled
code of the pattern (64 KB at most): a search reads no clock inside a start
position, and the first search of a key reads none at all. So the cost is
measured, with the worst patterns found. The figures for 64 KB of code, on the
development machine, idle:

| What | Pattern | Worst measured |
|---|---|---|
| The first append of a new key of 255 bytes, a live list open: its first search, 7 frames at each of 256 positions | `(*NO_JIT)(?:h?\|i?\|j?\|k?\|l?\|m?\|n?)(?:~?~?~?~?~?~?~?~?){2048}(?!)` over keys with none of those letters | 146 ms (143 to 146, 3 runs of 200 keys) |
| The same, the key judged position by position: one position of 1000 frames | `(*NO_JIT)()(?:[\s\S]?){10}(?:[\s\S]?\|[\s\S]?)(?:\1\1\1\1\1\1\1\1){2048}(?!)\|$` | 129 ms (123 to 129) |
| The load of a live list over 3000 keys, with either pattern | the same | refused at 2.00 to 2.12 s |
| The first append of a new key of 255 bytes, a PEER's list (1 KB of code, `--rkey-compiled-max=1024`) | `(?:[\s\S]?){9}(?:~?~?~?~?~?~?~?~?){32}(?!)\|$` (the key out of its time) | 2.6 ms (2.51 to 2.57) |
| The same, its first search | `(*NO_JIT)(?:h?\|i?\|j?\|k?\|l?\|m?\|n?)(?:~?~?~?~?~?~?~?~?){32}(?!)` | 2.4 ms (2.30 to 2.44) |
| The same, with back-references (the first search, the 2 ms of the positions and one position more) | `(*NO_JIT)()(?:[\s\S]?){10}(?:[\s\S]?\|[\s\S]?)(?:\1\1\1\1\1\1\1\1){30}(?!)\|$` | 1.9 ms (1.88 to 1.89) |
| The FIRST key that a new peer's list judges: its matcher grows the memory of its backtracking (up to 1 MB, `RKEY_HEAP_LIMIT_KB`) | the one before | 5.7 ms on average (5.3 to 5.7, 3 runs of 200 lists), 9.0 ms the longest key |
| The load of a peer's live list over 3000 keys | the first of these | refused at 2.0009 s |

A peer's `rkey` (a command of C_TRANGER with a peer's kw) compiles to 1 KB at
most. A local one (tr2list, tr2keys, the code of a yuno) compiles to 64 KB. To measure
a pattern of your own, as a local caller or as a peer:

```bash
$YUNETAS_OUTPUTS/bin/perf_timeranger2 '--rkey=(*NO_JIT)(?:h?|i?|j?|k?|l?|m?|n?)(?:~?~?~?~?~?~?~?~?){2048}(?!)' rkey
$YUNETAS_OUTPUTS/bin/perf_timeranger2 '--rkey=(?:[\s\S]?){9}(?:~?~?~?~?~?~?~?~?){32}(?!)|$' --rkey-compiled-max=1024 rkey
```

The two unanchored cases then use it: `first_append_rt_rkey_unanchored`
gives the time of the first append of a new key, and `load_rt_rkey_unanchored`
the time of the load. The first case judges its 200 keys with ONE list, so
only its first key pays the growth of the matcher's memory. The figure of the
first key of a new list was measured with a list for each key, pinned to one
CPU (`taskset -c 5`).
