# tr2migrate

`tr2migrate` moves data from the legacy on-disk format of timeranger (v1) to timeranger2. It is an upgrade tool that you run one time.

## Usage

```bash
tr2migrate PATH_TRANGER PATH_TRANGER2 [--key-file=FILE] [--verbose=LEVEL]
```

Example, with an encrypted destination:

```bash
tr2migrate /yuneta/store/old/tracks /yuneta/store/myapp/tracks --key-file=/yuneta/agent/keys/myapp.keys
```

With `--key-file` each record is written encrypted with the current key of
that file. Give the same file to the yuno that will use the store (`keys_file`
of its `C_TRANGER`). If the file does not load, or it says `"encrypt": false`, nothing is migrated.

The tool copies the topics, records, and indices from the source path to the destination path.
