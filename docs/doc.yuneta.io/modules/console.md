(module-console)=
# Console

**Kconfig:** `CONFIG_MODULE_CONSOLE` — **GClasses:** `C_EDITLINE`

Interactive terminal line editing with history (based on linenoise). Used by
[`ycli`](#util-ycli), [`ycommand`](#util-ycommand) and [`mqtt_tui`](#util-mqtt_tui).

## C_EDITLINE

Line editor with keyboard input handling, cursor movement, text
manipulation, completion, and history navigation. Provides the input
layer for the `ycli`, `ycommand` and `mqtt_tui` clients.

**Events handled:** `EV_KEYCHAR`, `EV_EDITLINE_MOVE_START / _END / _LEFT / _RIGHT`,
`EV_EDITLINE_DEL_CHAR / _EOL / _LINE / _PREV_WORD`, `EV_EDITLINE_BACKSPACE`,
`EV_EDITLINE_COMPLETE_LINE`, `EV_EDITLINE_ENTER`,
`EV_EDITLINE_PREV_HIST / _NEXT_HIST`, `EV_EDITLINE_REVERSE_SEARCH / _FORWARD_SEARCH`
(incremental Ctrl+R / Ctrl+S history search), `EV_EDITLINE_SWAP_CHAR`,
`EV_SETTEXT` / `EV_GETTEXT`, `EV_CLEAR_HISTORY`.

**Public helpers (for clients):**

| Function | Purpose |
|----------|---------|
| [`editline_set_completion_callback(gobj, cb, user_data)`](#editline_set_completion_callback) | Register a TAB-completion callback. `cb` fills an `editline_completions_t` with candidates + optional descriptions via `editline_add_completion(lc, str, desc)`. |
| [`editline_set_hints_callback(gobj, cb, free_cb, user_data)`](#editline_set_hints_callback) | Register an inline-hint callback. `cb` returns a heap-allocated string (plus optional ANSI color/bold) rendered to the right of the cursor in gray. `free_cb` releases the string after draw. |
| [`editline_history_count(gobj)`](#editline_history_count) / [`editline_history_get(gobj, idx)`](#editline_history_get) | Read-only access to the in-memory history (1-based) for bang expansion (`!N`), `!history`-style listings, or custom search UIs. |

History entries are de-duplicated on insert (bash `HISTCONTROL=erasedups` style)
and the file is overwritten from memory on `EV_EDITLINE_ENTER`.

The history file (`history_file`) is written `0600` (after 7.33.0, an older
file is set so at the next save), never through a link left under its name,
and a save that fails is one ERROR *"Cannot save the command history"* (said
again only after a save that worked). A line is kept, in the file and in
memory, with its secrets masked by
[`mask_secrets_inline()`](#mask_secrets_inline):

```
publish topic=t mqtt_passw=hunter2 qos=1    ->    publish topic=t mqtt_passw=******** qos=1
```

and a line that names a `password` / `passw` and gives it with no name is
cut after that word, as before. A secret given by position to a command
whose name says nothing stays: `C_EDITLINE` does not know the command.

Every function, with its parameters and an example, is in the
[Console C API](#module-console-api): these helpers, the keyboard
([`tty_keyboard_init()`](#tty_keyboard_init)) and the ncurses helpers of
`help_ncurses.h`.

## Registration

(register_c_editline)=
### `register_c_editline()`

Registers `C_EDITLINE`. Call it once, in `register_yuno_and_more()`, before
creating an editline. A second call fails with *"GClass ALREADY created"*.

```C
int register_c_editline(void);
```

**Returns** — `0`, or `-1` (logged) when the gclass cannot be created.

```C
static int register_yuno_and_more(void)
{
    int result = 0;
    result += register_c_editline();
    return result;  // a gclass refused stops the yuno (7.27.0+)
}
```
