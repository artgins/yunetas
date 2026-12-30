# tr2_stats

The history of the statistics in a store of timeranger2 (7.40.0+). `wstats_*()`
writes it and `rstats_*()` reads it. The agent uses it for
[the history of its yunos](#yuneta-agent-stats-history), and
[`stats_list`](#util-stats_list) shows it.

A writer takes readings: at a time, a group has some variables with a value. It
reduces them in memory to one record for each unit of time. A store has these
parts:

- **Metric**: a topic of the store. It has its units: a second, a minute, an hour or
  a day, always in UTC. One reading goes to all the metrics of the writer.
- **Group**: the key of the record. In the store of the agent it is the id of a yuno.
- **Variable**: a number of the group, for example `cpu_percent`.
- **Record**: one for each group and unit, with all its variables. For each
  variable it keeps the count, the minimum, the maximum, the sum and the last value.

The reader computes the average, the minimum, the maximum, the sum or the last value
when somebody asks. So the writer does not decide which one is kept. A step that
reduces 60 minutes to one hour gives the exact values too.

The files of a metric are of a day (seconds and minutes), of a month (hours) or of a
year (days). [`keep_days`](#c-tranger-keep-days) and `compress_after_days` of
`C_TRANGER` take care of the old ones.

Source code:

- [`tr2_stats.h`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.h)
- [`tr2_stats.c`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.c)

(rstats_get_data)=
## [`rstats_get_data()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.c#L1213)

`rstats_get_data()` gives the values that the variables of a group had, a point for each
unit of the metric or for each step.

```C
json_t *rstats_get_data(
    hgobj gobj,
    json_t *tranger,
    const char *metric,
    const char *group,
    json_t *jn_query    // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `tranger` | `json_t *` | The store, a handle of [`tranger2_startup()`](#tranger2_startup). Not owned. |
| `metric` | `const char *` | The name of the metric. |
| `group` | `const char *` | The name of the group. |
| `jn_query` | `json_t *` | What is asked, see the table below. Owned. |

**Returns**

The data, yours to decref. The points are in the order of the time, and a point has only
the variables that had a value in it. `truncated` is true when `max_points`,
`max_values` or `max_ms` cut the answer. Then the first points in time are here, each one
whole, and `next_t` is the `from_t` of the query that goes on. No point is lost or repeated
between the two, also when the clock went back while they were written. With no points and a `next_t` after
`from_t`, there are none until then. If `next_t` is not after `from_t`, `max_ms` was not
enough for one point of that step. `load_failed` is true when a file of the store cannot
be read: points are missing. A group that is not there gives no points.

`NULL` (logged) when `compute` is not one of its values, or when there is no such metric.

```json
{
    "metric": "hours", "units": "HOUR", "group": "__node__",
    "compute": "max", "step": 3600,
    "points": [
        {"t": 1798214400, "t2": "2026-12-25T16:00:00.0+0000", "values": {"cpu_percent": 41.5}}
    ],
    "truncated": false,
    "next_t": 0,
    "load_failed": false
}
```

**Notes**

| Key of `jn_query` | Default | Description |
|---|---|---|
| `variables` | all | List of names. One that ends in `*` is every name that begins so: `"proc.*"`. |
| `from_t`, `to_t` | 0 | First and last time in seconds, both included. 0: no bound. |
| `compute` | `average` | `average`, `min`, `max`, `sum` or `last`. |
| `step` | the unit | Seconds of each point. With 86400 there is a point for each day, in UTC. |
| `max_points` | 0 | Most points of the answer. 0: no limit. |
| `max_values` | 0 | Most values in all the points of the answer. There is always one point at least. 0: no limit. It is the bound of the memory: a point has a value for each variable. |
| `max_ms` | 0 | Milliseconds of reading. 0: no limit. The call looks at the time between two files of the store: a day of seconds or minutes, a month of hours, or a year of days. So it can last one file more. |

The call reads and reduces each record between `from_t` and `to_t` before it returns, also
with a long step. On the development machine, 21,600 records (15 days of minutes) with 30
variables are 0.9 seconds, and with 300 variables 9 seconds. The event loop of the yuno does not
turn in that time. So a yuno gives `max_ms`, or asks the metric of the hours.

**Example**

```C
// the highest CPU of each day of the last month
json_t *jn_data = rstats_get_data(gobj, tranger, "hours", "__node__",
    json_pack("{s:[s], s:I, s:s, s:i}",
        "variables", "cpu_percent",
        "from_t", (json_int_t)time(NULL) - 30*86400,
        "compute", "max",
        "step", 86400
    )
);
JSON_DECREF(jn_data)
```


---

(rstats_list_groups)=
## [`rstats_list_groups()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.c#L912)

`rstats_list_groups()` lists the groups of a metric.

```C
json_t *rstats_list_groups(hgobj gobj, json_t *tranger, const char *metric);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `tranger` | `json_t *` | The store, a handle of [`tranger2_startup()`](#tranger2_startup). Not owned. |
| `metric` | `const char *` | The name of the metric. |

**Returns**

A sorted list of names, yours to decref. Never `NULL`: with no such metric the list is empty, and that is logged.

**Example**

```C
json_t *jn_groups = rstats_list_groups(gobj, tranger, "minutes");   // ["1", "2", "__node__"]
JSON_DECREF(jn_groups)
```


---

(rstats_list_limits)=
## [`rstats_list_limits()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.c#L923)

`rstats_list_limits()` gives the first and the last time that a group has in a metric.

```C
json_t *rstats_list_limits(
    hgobj gobj,
    json_t *tranger,
    const char *metric,
    const char *group
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `tranger` | `json_t *` | The store, a handle of [`tranger2_startup()`](#tranger2_startup). Not owned. |
| `metric` | `const char *` | The name of the metric. |
| `group` | `const char *` | The name of the group. |

**Returns**

`{"from_t": 1798156800, "to_t": 1798204800, "rows": 801}`, yours to decref. `NULL` when the metric
has no such group: that is not logged.

**Example**

```C
json_t *jn_limits = rstats_list_limits(gobj, tranger, "minutes", "__node__");
if(jn_limits) {
    json_int_t from_t = kw_get_int(gobj, jn_limits, "from_t", 0, KW_REQUIRED);
    JSON_DECREF(jn_limits)
}
```


---

(rstats_list_metrics)=
## [`rstats_list_metrics()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.c#L889)

`rstats_list_metrics()` lists the metrics of a store. A topic that is not of statistics is not
in the list, and it is not opened.

```C
json_t *rstats_list_metrics(hgobj gobj, json_t *tranger);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `tranger` | `json_t *` | The store, a handle of [`tranger2_startup()`](#tranger2_startup). Not owned. |

**Returns**

A list, the metric of the shortest unit first, yours to decref. Never `NULL`.

**Example**

```C
json_t *jn_metrics = rstats_list_metrics(gobj, tranger);
// [{"id": "minutes", "units": "MIN", "seconds": 60}, {"id": "hours", "units": "HOUR", "seconds": 3600}]
JSON_DECREF(jn_metrics)
```


---

(rstats_list_variables)=
## [`rstats_list_variables()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.c#L1151)

`rstats_list_variables()` lists the variables of a group: the ones of its last 60 records.

```C
json_t *rstats_list_variables(
    hgobj gobj,
    json_t *tranger,
    const char *metric,
    const char *group
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `tranger` | `json_t *` | The store, a handle of [`tranger2_startup()`](#tranger2_startup). Not owned. |
| `metric` | `const char *` | The name of the metric. |
| `group` | `const char *` | The name of the group. |

**Returns**

A sorted list of names, yours to decref. Never `NULL`.

**Example**

```C
json_t *jn_names = rstats_list_variables(gobj, tranger, "minutes", "1");
// ["app.rxMsgs", "app.txMsgs", "proc.cpu_percent", "state.yuno_running"]
JSON_DECREF(jn_names)
```


---

(wstats_add_values)=
## [`wstats_add_values()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.c#L671)

`wstats_add_values()` takes a reading of the variables of a group.

```C
int wstats_add_values(
    wstats_t *stats,
    const char *group,
    time_t t,
    json_t *jn_values   // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `stats` | `wstats_t *` | The handle of [`wstats_open()`](#wstats_open). |
| `group` | `const char *` | The name of the group. |
| `t` | `time_t` | The time of the reading, seconds in UTC. |
| `jn_values` | `json_t *` | A dict with the values. Owned. |

**Returns**

0. Or -1 when a unit that ended was not written: that unit is lost.

**Notes**

- A boolean is 0 or 1. Its average is the part of the time that it was true.
- A dict inside gives its names after its own name and a dot. A text, a null and a list
  are not values, and they are left out.
- Nothing is written while the unit goes on. The first reading of another unit writes the
  one before, also when the clock went back.
- A group with more than `STATS_MAX_VARIABLES` (1000) variables keeps the first ones, with
  one WARNING. A name longer than `NAME_MAX` (255 bytes) is not kept, with another WARNING.
- When the write of a group fails there is one ERROR. That group is not tried again for
  some minutes, and its units that end in that time are lost. When it works again, an INFO says how
  many were lost. The other groups are written.
- When three groups begin to fail one after another, it is the store, for example a full
  disk. There is one more ERROR, and no group is tried for a minute.
- A group waits one minute more than the number of groups that fail, up to 10 minutes: 2
  minutes when it is the only one. So the log has the errors of about one try each minute,
  and not the errors of all the groups. The first write that
  works ends the wait of all the groups.
- A time in a period that was purged is not a failure of the store. The clock is behind. The
  group has one WARNING, *"The time of the statistics is in a period that was purged: the
  records are lost until a later one, look at the clock"*. When its time is out of that
  period, an INFO says how many records were lost.
- What is known of a group that fails is forgotten one hour and three units after its last
  reading. So a yuno that was deleted does not make the other groups wait. The WARNING of a
  group with too many variables, or with a long name, is forgotten in one hour. The WARNING of
  [`wstats_close()`](#wstats_close) counts the lost records of the forgotten groups too.

**Example**

```C
wstats_add_values(stats, "node", time(NULL),
    json_pack("{s:f, s:b, s:{s:i}}",
        "cpu_percent", 38.5,
        "running", 1,
        "store", "free_gb", 67      // the variable "store.free_gb"
    )
);
```


---

(wstats_close)=
## [`wstats_close()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.c#L760)

`wstats_close()` writes what is reduced of the units that go on, and frees the handle.

```C
void wstats_close(wstats_t *stats);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `stats` | `wstats_t *` | The handle. `NULL` is accepted. |

**Returns**

Nothing.

**Notes**

A store that is opened again in the same unit has two records of it. The reader makes one
point of them. A process that does not close its handle (a crash) loses the units that went
on, one of each metric.

**Example**

```C
wstats_close(priv->stats);
priv->stats = NULL;
tranger2_shutdown(tranger);     // after it: the close writes
```


---

(wstats_open)=
## [`wstats_open()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.c#L309)

`wstats_open()` opens the metrics of a store to write them. A topic that is not there is made.

```C
wstats_t *wstats_open(
    hgobj gobj,
    json_t *tranger,    // not owned
    json_t *jn_metrics  // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `tranger` | `json_t *` | The store, opened as master. Not owned. |
| `jn_metrics` | `json_t *` | List of `{"id": <name of the topic>, "units": <"SEC", "MIN", "HOUR" or "MDAY">}`. Owned. |

**Returns**

The handle. Close it with [`wstats_close()`](#wstats_close). `NULL` (logged) when a metric is wrong, when its
topic does not open, or when that topic has other units.

**Example**

```C
json_t *tranger = tranger2_startup(gobj, json_pack("{s:s, s:s, s:b}",
    "path", "/yuneta/store/myapp",
    "database", "stats",
    "master", 1
), 0);
wstats_t *stats = wstats_open(gobj, tranger, json_pack("[{s:s, s:s}, {s:s, s:s}]",
    "id", "minutes", "units", "MIN",
    "id", "days", "units", "MDAY"
));
```


---

(wstats_save_ended)=
## [`wstats_save_ended()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/timeranger2/src/tr2_stats.c#L743)

`wstats_save_ended()` writes the units of every group that ended before a time. A group with no
more readings, for example a yuno that stopped, has nobody to write its last unit.

```C
int wstats_save_ended(wstats_t *stats, time_t t);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `stats` | `wstats_t *` | The handle of [`wstats_open()`](#wstats_open). |
| `t` | `time_t` | Seconds in UTC, usually now. |

**Returns**

0. Or -1 as [`wstats_add_values()`](#wstats_add_values).

**Example**

```C
// at each period of the readings
wstats_save_ended(priv->stats, time(NULL));
```
