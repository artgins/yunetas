# test_c_agent_store_keys

The real `yuneta_agent`, in a sandbox, as the keeper of the keys of the
encrypted stores of its node (`kernel/c/timeranger2/DESIGN-encryption-at-rest.md`
§14). A peer of its 1991 (`client.py`) drives the four commands:

- `list-store-keys` with no directory answers an empty list.
- `create-store-key` refuses a name that is not a file name (empty, `../x`,
  `.hidden`, `a/b`, `a b`) and makes nothing. A good name makes
  `/yuneta/agent/keys/<name>.keys`, mode `0600`, in a directory of mode
  `0700`, with one key of 64 hex digits. A name that exists is refused and
  its keys do not change.
- `rotate-store-key` adds the version 2 and names it as the current one. The
  key 1 stays. No other file is left in the directory.
- `list-store-keys` answers a row for each file: its path, its versions and
  the current one. A file that does not load has an `error`, and
  `rotate-store-key` leaves it as it was.
- `delete-store-key` is refused without `force=1`.

No answer has a key. After the agent stops in order, `run_test.sh` checks
that its log and the audit of its commands have no key either, that
`create-store-key` is in the audit, and that the agent left no memory.

It is skipped (exit 77) on a machine with no unprivileged namespaces, no
`ip` command or no `websockets` module of python3.

```bash
ctest -R test_c_agent_store_keys --output-on-failure --test-dir build
```
