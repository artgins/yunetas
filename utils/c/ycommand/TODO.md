# ycommand: ideas

Ideas to make ycommand easier to use, by size. They add to what is there
(see [README.md](README.md) and `!help`). What is done leaves this file.

## Small

- **Show the match of Ctrl+R in bold.** In `refreshSearchLine()` of
  `modules/c/console/src/c_editline.c`, the part of the line that matches the
  pattern: `(reverse-i-search)'yuno': kill-`**`yuno`**` id=foo`.
- **Ctrl+C stops the wait of a remote command.** When a remote command is
  slow, Ctrl+C returns to the prompt, and nobody has to kill the process. Take
  Ctrl+C (`0x03`) in `on_read_cb()` of `c_ycommand.c` only while a command
  waits for its answer.
- **A command in more than one line, with `\`.** If the line ends in `\`, do
  not run it: read the next line and join them. It is useful for a long
  `kw={...}`. It goes in `ac_enter` of editline, or in `ac_command`.

## Medium

- **`!connect <role>[^<name>]` and `!disconnect`.** Change of yuno without a
  restart of ycommand. It destroys the `C_IEVENT_CLI`, makes a new one with the
  new `yuno_role`, `yuno_name` and `yuno_service`, and loads the cache of
  commands again.
- **`!set var=value` and `$var`.** Variables of the session, with `!vars` to
  list them and `!unset var` to remove one. `exec_one_command()` puts the
  values before `replace_cli_vars`. It is useful with `!source`.
- **`!echo <text>` and `!sleep <seconds>`**, for scripts: one prints its
  text, the other waits before the next command of the queue.

## Large

- **Suggestions while you type, as the fish shell does.** The newest line of
  the history that starts with what you typed shows in gray, and the right
  arrow takes it. It shares the space at the right of the cursor with the hint
  of the parameters.
- **JSON with colors.** In the form mode (`*cmd`), a color for the keys, one
  for the strings and one for the numbers. `print_json` prints it plain today.
- **`!diff`.** Compare an answer with the previous one of the same command,
  and show only what changed. It is useful with `stats` and `list-yunos`.

## Discarded

- Scripts with a JSON format: `ybatch` does it.
- The commands of `__yuno__` in the completion: they need
  `service=__yuno__`, so they would confuse it.
- The cache of commands on disk: each yuno has other commands, and ycommand
  goes from one yuno to another.
