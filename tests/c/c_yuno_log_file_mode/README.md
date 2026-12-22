# c_yuno_log_file_mode test

Tests the mode of the files of the `file` log handlers of a yuno
(`entry_point.c`).

- `test1`: the yuno has three `file` handlers in its `console_log_handlers`,
  with its logs in `/tmp/c_yuno_log_file_mode/test1/logs`.
  - `new.log` is made by the yuno: its mode is `0660`, the `rpermission` of
    the environment (`0664`) without the bits of the other users.
  - `own_mode.log` has `"rpermission": 436` (`0664`) in its handler: its mode
    is `0664`.
  - `old.log` is there before the yuno starts, with `0664`: the open narrows
    it to `0660`.

  Up to 7.33.0 the three files were `0664`.

  The `yuno.pid` of the yuno (it has a `launch_id`, as one that the agent runs)
  is `0644`: `yshutdown` kills the pid that it says. Up to 7.34.57 it was
  `0666`.

## Run

```bash
ctest -R c_yuno_log_file_mode --output-on-failure --test-dir build
```
