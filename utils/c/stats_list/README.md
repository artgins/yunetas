# stats_list

`stats_list` lists the history of the statistics of a store: the one that the agent writes when its `stats_history_period` is set, or the one of any yuno that uses `tr2_stats.h` of timeranger2. It opens the store as a replica, so the yuno that writes it goes on.

To see the statistics that a yuno has now, use `ystats`.

## Usage

```bash
# the metrics and the groups of a store
stats_list -a /yuneta/store/agent/yuneta_agent.trdb/stats_history
# the values of a group, one in each line: time, variable, value
stats_list -a <store> -b __node__ --metric=hours --variable='cpu*' --compute=max --from-t=-7d
```

Run `stats_list --help` to see all the options. The page of the tool is in <https://doc.yuneta.io/stats-list>.
