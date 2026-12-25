(util-tr2migrate)=
# `tr2migrate`

One-shot bulk migration of legacy **timeranger (v1)** on-disk data into
**timeranger2**.

## Usage

```bash
tr2migrate PATH_TRANGER PATH_TRANGER2 [--key-file=FILE] [--verbose <level>]
```

- `PATH_TRANGER` — source (old timeranger) — required.
- `PATH_TRANGER2` — destination (new timeranger2) — required.
- `--key-file=FILE` — encrypt the destination with the keys of this file (json,
  mode `0600`, see [`tranger2_set_keys()`](#tranger2_set_keys)). Give the same
  file to the yuno that will use the store. If it does not load, or it says `"encrypt": false`, nothing is
  migrated.
- `--verbose` / `-l` — verbosity level.

```bash
tr2migrate /yuneta/store/old/tracks /yuneta/store/myapp/tracks --key-file=/yuneta/agent/keys/myapp.keys
```

## See also

- [`utils/c/tr2migrate/README.md`](https://github.com/artgins/yunetas/blob/7.41.0/utils/c/tr2migrate/README.md).
