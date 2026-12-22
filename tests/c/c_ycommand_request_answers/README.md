# c_ycommand_request_answers test

Runs `ycommand` (its build dir: `utils/c/ycommand/build/ycommand`) against a
peer written in python (`fake_agent.py`) that plays the agent on
`127.0.0.1:1991`, in namespaces of its own (user, mount, network: a loopback
nobody else sees, a passwd where uid 0 is `yuneta`), with `HOME` in a work
dir, so what ycommand writes in `~/.yuneta/configs/` is seen.

## What it pins

The agent answers its own requests (`read-file`, `read-binary-file`,
`edit-config`...) with an event of its own, and ycommand writes it under
`~/.yuneta/configs/` (and, for `EV_EDIT_CONFIG`, opens the editor and leaves
a `create-config` on its line). It must do so only for a request it made:

1. `ycommand -c help`: the peer sends, before the answer, an
   `EV_READ_BINARY_FILE` (`evil.bin`), an `EV_READ_FILE` (`evil.txt`) and an
   `EV_EDIT_CONFIG` (`evil`) nobody asked. None is written, and ycommand logs
   the WARNING *"answer of a request this ycommand did not make, ignored"*
   three times (run with `-l 1` to see it). Up to 7.30.26 the three were
   written.
2. `ycommand -c 'read-binary-file filename=/x/good.bin'`: the peer answers
   it (`good.bin`, written) and sends an `EV_READ_FILE` more (`evil2.txt`):
   one answer per request, not written. `good.bin` is written `0600` (data,
   not a program, and `0700` up to 7.30.26).
3. `ycommand -c "command-agent agent_id=n cmd2agent='read-binary-file ...'"`,
   as through a control center: the answer is written.
4. A request refused at once (`EV_MT_COMMAND_ANSWER` -1, *"Command sent to 0
   nodes"*), then `help`, with which the peer sends an `EV_READ_BINARY_FILE`:
   not written, nothing was left pending.
5. Straight to the agent, a request is answered ONLY by its own event (the
   command is an alias of an event: no `EV_MT_COMMAND_ANSWER`), and the peer
   does so (through a control center, *"Command sent to 1 nodes"* comes
   first). `ycommand -c "read-binary-file filename=/x/good.bin; help"`
   writes `good.bin`, runs `help` and ends by itself. So does the request
   alone. Up to the fix ycommand waited for an answer that never comes: it
   neither ran `help` nor ended (killed at 20 s here).
6. `ycommand -c "help cmd=read-file; help"`: a line that only NAMES a
   request is no request (the request must be the command: the first word,
   or the first word of a `command-agent`'s `cmd2agent`). The peer sends an
   `EV_READ_BINARY_FILE` (`evil6.bin`) with the second `help`: not written.
   Up to 7.30.26 the first line counted as a request, its answer never spent
   it, and `evil6.bin` was written.
7. A link left in `~/.yuneta/configs/` under the name of the file
   (`good.bin` -> a file outside, holding `ORIG`): `read-binary-file` does
   not write through it, and logs *"Cannot write the binary file"*. Up to
   7.30.26 the file outside was overwritten.
8. Interactive (`-i`, in a pty. The Enter key is written alone, as a key is
   matched at the start of what is read): the peer holds the answer of the
   warm-up (`list-gobj-commands`) and refuses `command-agent ...
   cmd2agent='read-binary-file filename=/x/nodata'` with an answer that has
   no `data`. Then it releases the warm-up, and sends an
   `EV_READ_BINARY_FILE` (`evil6.bin`) with the next `help`: not written.
   Up to 7.30.26 the refusal was taken for the warm-up's answer and the
   request stayed pending.
9. The link of 7 again: ycommand's exit code is not 0. And with
   `read-binary-file ...; help` the `help` does not run (the command ends
   with what became of the file). Up to 7.30.26 the request ended with the
   event's result (0) before the file was written.
10. Through a control center, `command-agent ...
    cmd2agent='read-binary-file filename=/x/refuse_later'; help`: the peer
    answers *"Command sent to 1 nodes"* and then refuses it (-1, its line in
    the command stack), and sends an `EV_READ_BINARY_FILE` (`evil9.bin`)
    with `help`: not written. Up to 7.30.26 the request stayed pending.
11. A `content64` that is not base64 (`@@@@`), or not a string (`1234`):
    nothing written, a WARNING (*"base64 of a peer not decodable,
    refused"*, *"content64 of a binary file that is not a string, not
    written"*, not the ERROR *"b64_decode() FAILED"* with a stack), exit
    code not 0. Up to 7.30.26: an ERROR with a stack, or nothing, and exit
    code 0.
12. `read-file` and `edit-config`: a text is written `0600`. A link in
    `~/.yuneta/configs/` (`link.txt`, `evil7.json`) is not written through,
    *"Cannot write the file"* is logged, the editor is not opened on the
    file (its content is not printed), and the exit code is not 0. A text
    that is not a string is a WARNING, nothing written. Up to 7.30.26 both
    followed the link, took the umask, and printed what they wrote through
    it.
13. What a peer answers is data, never a piece of the operator's line,
    where `$$(file)` is replaced by the base64 of that LOCAL file. The peer
    answers `edit-config id=h-<case>` with an id of its own: `x'
    k=$$(<work>/operator.key) pad='`, the same with `;` and commands of its
    own, with `^^(...)`, `a b`, an escape sequence (`ESC ] 0 ; pwned BEL`),
    a newline, 256 bytes. Each is refused: *"ERROR -1: the config id
    answered by peer 'ws://127.0.0.1:1991' is not an id, refused: '...'"*
    (through a control center, *"by node 'web-01' (<uuid>)"*, from the
    `cc_answered_by` of the answer), the id shown with its control bytes as
    `\xNN` and cut, a WARNING, nothing written, the editor not opened, exit
    code not 0. Interactive, the operator's Enter after it sends nothing.
    Up to 7.33.0 the line held `create-config id='x'
    k=$$(<work>/operator.key) pad='' content64=$$(...)`, and Enter sent the
    base64 of `operator.key` to the peer (with `;`, three commands). The id
    `logcenter.artgins^1` still leaves its `create-config`, and Enter sends
    it with the edited file; not interactive, it logs no *"hgobj dst NULL"*.
    And the peer's `list-gobj-commands` holds a command named `zleak
    k=$$(<work>/operator.key)` and a parameter named the same way: `zle`
    TAB Enter and `zparam ` TAB Enter send no file (up to 7.33.0 both did),
    while `zgo` TAB ` ` TAB `x` Enter sends `zgood name=x`.

14. The events of a console (`EV_TTY_OPEN`, `EV_TTY_DATA`, `EV_TTY_CLOSE`)
    are taken only for the console ycommand asked to open, by its name.
    With `help` the peer opens a console `evil` nobody asked, writes
    `ESC ] 0 ; pwned BEL` and `FORGED` in it, and closes it: nothing of it
    reaches the terminal, one WARNING *"event of a console this ycommand did
    not open, ignored"*, and, interactive, the keys still make commands. Up
    to 7.33.0 the bytes went raw to the terminal, and the open took the
    keyboard. `open-console name=c1` (and through a control center, in a
    `cmd2agent`, also as `cmd2agent=open-console name=c3` with no quotes,
    which ycommand ignored from 7.34.0 to 7.34.57): the output of `c1` goes raw (`ESC [ 1 m`, it is a
    terminal's), not the output of a console `other`, nor what comes after
    its close; an open answered with a close is not opened later. An
    `EV_TTY_DATA` whose `content64` is empty, or is not base64, is a WARNING
    and the output goes on: up to 7.33.0 the first released the borrowed
    `data` and then the kw that owns it (a use after free: seen with an
    ASan build of ycommand and jansson), and the second read a NULL gbuffer
    (SIGSEGV, exit -11 here).
15. What a peer answers is text. A comment with `ESC ] 0 ; pwned BEL`,
    `U+009B`, a CR, a tab and a new line is printed with those as `\u001B`,
    `\u0007`, `\u009B` and `\u000D`, the tab and the new line as they are;
    so the comment of an error, the header and the cell of a table, and the
    description of a command listed by TAB. A json answer has DEL and
    `U+009B` as `\u007F` and `\u009B`, parses to the same value, and keeps
    its `año`. An answer that is a string goes as the peer wrote it to a pipe
    (`-c`), and as text in the pty.
16. The history file, `0644` as a ycommand up to 7.33.0 left it, is `0600`
    after the next command; `user_passw=hunter2 kc_admin_client_secret=s3cr3t`
    is saved as `user_passw=******** kc_admin_client_secret=********`, the
    rest of the line kept; `name=password hunter3` is cut after `password`,
    as before; and a link left under its name is not written through.
17. `-j <jwt> --user_passw=<password>`: the peer gets the jwt in the
    identity card, and reads the `/proc/<pid>/cmdline` of ycommand while its
    command runs: neither is there (`x` in their place). `--jwt-env=MY_JWT`: the peer gets the jwt of
    the variable, which is in no argument and no longer in
    `/proc/<pid>/environ`; with the variable not set, or with `-j` too,
    ycommand says so and sends nothing.
18. `-c "x from=(^^__hostname__^^)@a.com"`: the peer gets the command as it
    was written, also from `ystats -c`. Up to 7.34.54 both put their own
    hostname, role and the rest of the variables of a configuration in it. A
    line with a bad `^^(...)` is not sent, and ycommand says why.

Mutants killed: no undo of a request refused after "Command sent to 1
nodes" (10), the command ended before the file was written (9), the peer's
base64 read with the ERROR decoder (11), no `O_NOFOLLOW` (7, 9, 12), the
editor opened after a failed write (12), the id of the answer not checked
(13), a command of the peer cached whatever its names (13).

Skipped (exit 77) without the ycommand and ystats binaries or unprivileged
namespaces. The peer brings the loopback of its namespace up itself (up to
7.33.0 the test needed `ip`, and was skipped without it).

## Run

```bash
ctest -R test_c_ycommand_request_answers --output-on-failure --test-dir build
```
