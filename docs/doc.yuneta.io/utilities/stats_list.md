(util-stats_list)=
# `stats_list`

`stats_list` lists the history of the statistics of a store. The agent writes such a store
when its [`stats_history_period`](#yuneta-agent-stats-history) is set, and so does any
yuno that uses [`tr2_stats`](../api/timeranger2/tr2_stats.md). The tool opens the store as a
replica, so the yuno that writes it goes on.

Up to 7.39.0 this tool did not work: it printed *"rstats API not yet available in V7"*. It
does not read a stats store of V6.

## Usage

```bash
# the metrics and the groups of a store
stats_list -a /yuneta/store/agent/yuneta_agent.trdb/stats_history
# the values of a group
stats_list -a <store> -b 7601 --metric=minutes --variable=proc.cpu_percent --from-t=-6h
# the highest CPU of the machine in each day of the last week
stats_list -a <store> -b __node__ --metric=hours --variable='cpu*' --compute=max --step=86400 --from-t=-7d
# the stores of statistics below a directory, with the times of each group
stats_list -a /yuneta/store --limits
```

The values come one in each line, with the time in UTC, the variable and the value:

```text
Stats store '/yuneta/store/agent/yuneta_agent.trdb/stats_history'
Group '7601', metric 'hours' (HOUR), max
2026-12-25T16:00:00.0+0000  app.orders  3
2026-12-25T16:00:00.0+0000  state.yuno_running  1
```

A value whose record cannot be read is `null`. The errors go to stderr, so `--raw` gives only json in stdout:

```bash
stats_list -a <store> -b __node__ --metric=hours --raw 2>/dev/null | jq .
```

`stats_list` takes no positional arguments:

| Option | Purpose |
|--------|---------|
| `--path` / `-a` | Directory of the store. If it is not a store, the tool looks for the stores of statistics below it |
| `--group` / `-b` | Group. In the store of the agent, the id of a yuno or `__node__` (the machine). With no group, the tool names the metrics and the groups |
| `--recursive` / `-r` | The values of all the groups |
| `--limits` | The first and the last time of each group, and its records, with no values |
| `--variable` | Variables, comma separated. One that ends in `*` is every name that begins so |
| `--metric` | Metric, by its name: `minutes` |
| `--units SEC\|MIN\|HOUR\|MDAY` | Metric, by its units |
| `--compute average\|min\|max\|sum\|last` | What is shown of each point. The default is `average` |
| `--step` | Seconds of each point. The default is the unit of the metric |
| `--from-t` / `--to-t` | Time range, in seconds, read as [`tranger2_time_of_text()`](<#tranger2_time_of_text>) reads a time: the text of a JSON integer (`1790812800`), or a date (`2026-10-01`, `-1d`, `"2 hours ago"`). A number of another shape (`007`, `" 5"`, `1,5`) or a text that is no date is refused with its reason: `stats_list ... --from-t=007` answers *"TIME of --from-t refused, a number that is not the text of a JSON integer: '007'"* |
| `--raw` | Json: what [`rstats_get_data()`](#rstats_get_data) returns for each group and metric. The names and `--limits` are always text |
| `--keys-file` | Keys of an encrypted store |
| `--verbose` / `-l` | The time in seconds too, and how long the tool took |

The tool ends with 1 when there is no store, no such group or metric, or a file that cannot be read.

## See also

- [The history of the statistics of the agent](#yuneta-agent-stats-history).
- [`ystats`](ystats.md): the statistics of a yuno that runs, now.
- [`utils/c/stats_list/README.md`](https://github.com/artgins/yunetas/blob/7.47.0/utils/c/stats_list/README.md).
