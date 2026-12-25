# stats_list

`stats_list` does not list statistics in V7. It is the tool of V6 for a stats store, and the library that reads that store (`rstats`) is not ported. It finds the stats stores below a directory and names their groups and metrics. For the values, it prints *"rstats API not yet available in V7"*. No yuno of V7 writes a stats store.

To see the statistics of a yuno that runs, use `ystats`.

## Usage

```bash
stats_list [--path <dir>] [--group <g>] [--variable <v>] [--from <t>] [--to <t>] [options]
```

Run `stats_list --help` to see all the options.
