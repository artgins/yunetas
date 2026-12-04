# c_agent_command_loop test

Runs the real agent (`yunos/c/yuno_agent/build/yuneta_agent`) in the
sandbox of `c_agent_sandbox` (namespaces of its own: a tmpfs on `/yuneta`, a
`/etc/passwd` where uid 0 is `yuneta`, a loopback nobody else sees), with its
memory bounded (`ulimit -v 4000000`, or none for an agent built with ASan, whose
shadow memory fits no bound) and no core, and sends it on its `1991`
`command-agent` lines whose forwarded command is `command-agent` again.

## What it pins

`command-agent` forwards its `command` to a service of the agent with the
same kw, which still carries that `command`. A line that names
`command-agent` therefore runs `command-agent` again, for ever. The agent
refuses it with *"Loop command"*: the command the line names is found as the
parser finds it (its first word, in any case), in the table of the service
it goes to.

These lines must answer -1 *"…: Loop command"*:

```
command-agent command="'command-agent'"
command-agent command="command-agent service=agent"
command-agent command="command-agent "
command-agent command="COMMAND-AGENT service=agent"
command-agent service=agent command='"command-agent" x=1'
command-agent command=command-agent
command-agent          (kw: {"command": "'command-agent' service=agent"})
```

Up to 7.30.26 the guard compared the WHOLE text of `command` with the name,
so every line but `command=command-agent` passed it: the agent called itself until its
stack overflowed (SIGSEGV), writing one audit record per call (about 35 000).

Then four lines in the kw with two levels of quotes. The guard and the
parser read the first word once each (the parser's own lookup,
`command_get_cmd_desc()`), so both see a word in quotes, which is no
command: each must answer -1 *"…: command not available: '<...>'"*.

```
command-agent          (kw: {"command": "\"'command-agent'\""})
command-agent          (kw: {"command": "'\"COMMAND-AGENT\" x=1'"})
command-agent          (kw: {"command": " \t\"'command-agent'\" service=agent"})
command-agent          (kw: {"command": "'\"'command-agent'\"'"})
```

Up to 7.30.26 the parser read the first word TWICE (each read takes one
level of quotes off) and the guard once: the guard saw `'command-agent'`,
the parser `command-agent`, and the first of these lines killed the agent
the same way. Quotes cannot nest a third level (the next quote of its kind
closes a quoted word), so the last line names no command either.

Then `command-agent service=controlcenter command=list-yunos`: that service
is the agent's link to the control center (`C_IEVENT_CLI`), down in the
sandbox. It must answer -1 *"…: service 'controlcenter' not in session"* at
once, and so must `stats-agent service=controlcenter`. The agent log must
hold two WARNINGs *"Not in session"* (the command and the stats) and no
ERROR. Up to 7.30.26 the link returned NULL (*"the answer will come"*) after
an ERROR with a stack, and the peer waited for ever.

Then `create-config`, `update-config` and `install-binary` with
`content64=@@@notbase64@@@`: each must answer -1 naming it (*"Invalid base64
in content64"*, *"Bad data in content64"*), and the log must hold three
WARNINGs *"base64 of a peer not decodable, refused"* and no ERROR. Up to
7.30.26 each wrote *"b64_decode() FAILED"* as an ERROR with a stack.

Then `create-config` and `update-config` with a `content64` that decodes to
nothing (`content64='  '`) and with one that is not json (a private key
under `ssl_certificate_key` in it): each must answer -1 *"Bad json in
content64"*. The log must hold two WARNINGs *"content64 of a config is
empty, refused"*, two *"content64 of a config is not json, refused"*, no
ERROR and nothing of the content. Up to 7.30.26 they were *"len is ZERO"*
and *"json_loads() FAILED"*, ERRORs with a stack, and a dump of the whole
config.

Then three `create-config` (versions `g1`, `g2`, `g3`) with a `gbuffer` key:
written whole, split by a line (`"gbu` / `ffer"`), and split by a comment
(`"gbu#^^ a comment` / `ffer"`), which the comment cut joins. None of the
configs stored (`list-configs-instances id=gbuf`) can hold a `gbuffer` key,
and the log holds three WARNINGs *"Json of a peer with 'gbuffer' keys, a
binary field name: dropped"*. Up to 7.30.26 only the first was dropped.

Then a `create-config` of `{"__version__": "1", "pw": "ab#^^cd"}`, json that
the comment cut breaks: -1 *"Bad json in content64"* and one WARNING
*"content64 of a config is not json once its comments are removed,
refused"* (up to 7.30.26 *"not json"*, with no error and no position). And
`create-config` and `update-config` of `[1, 2]`, `{"__version__": 5}` and
`{"__version__": "1", "__description__": 7}`: -1 *"Bad json in content64"*,
two WARNINGs *"content64 of a config is not a json object, refused"*, four
*"content64 of a config with a key of its own that is not a string,
refused"*, and no *"path MUST BE a json str"* (up to 7.30.26 an ERROR with a
stack, up to two per order).

Then five lines whose secret's key the shell's quotes split
(`create-realm p'a'ssword=<s>`, `'p'assword=<s>`, `p"a"ssword=<s>`,
`record='{"p'a'ssword":"<s>"}'`, `record='{"'p'assword":"'<s>'"}'`): the
agent's audit file must not hold any of the secrets. Up to 7.30.26 it wrote
all five.

Then `write-tty name=__yuno__ content64=YQ==` and `write-tty name=agent
content64=YQ==`: each must be answered with `EV_TTY_CLOSE` naming it, and
log one WARNING *"not a console"*. And a `write-tty name=nosuch` without
`content64` must log one WARNING *"content64 required"*. No ERROR. Up to
7.30.26 `__yuno__` answered *"Event NOT DEFINED in state"* with a stack,
`agent` made the agent send the write to itself (*"content64 required"*),
and a missing `content64` was an ERROR.

Then `replicate-node`, `upgrade-node realm_id=x` and `replicate-binaries
id=x`, commands of the table that v7 does not implement: each must answer -1
*"…: <command> is not implemented"*. Up to 7.33.0 their handlers returned
NULL (*"the answer will come"*): the peer waited for its own timeout, and
each call left its kw in memory (148 blocks at the end of the agent with
`CONFIG_DEBUG_TRACK_MEMORY`).

Then `read-file`, `read-json` and `read-binary-file` of `/yuneta/store/a_fifo`,
a FIFO with no writer: each must answer at once with a negative result that
says *"not a regular file"*. Up to 7.33.0 the agent waited in `open()` for a
writer, and answered nobody meanwhile. When no answer comes in 3 s the test
opens the FIFO for writing, so an agent that waits fails the test and does
not hang it.

Then `install-binary id=slow` of a shell script that sleeps 20 s, a "binary"
that does not answer its `--print-role`: it must answer -1 *"It seems a
wrong yuno binary"* in less than 8 s (`agent.timeout_print_role` is 1000 ms
in `agent.json`), and the log must hold one ERROR *"Command killed: it did
not end in its time"*. Up to 7.33.0 the agent waited for the program,
whatever it took (here 20 s).

Then `command-agent command="help cmd=list-yunos"` is still forwarded and
answered, and the agent answers a `help`.

At the end the agent is stopped in order (SIGINT): it must end with 0, its
log must have no *"system memory not free"*, and its audit file must hold one
record per command sent (8 to 20 records of `command-agent`), not one per
call to itself.

Skipped (exit 77) without the agent binary, unprivileged namespaces, `ip`,
or python `websockets`.

## Run

```bash
ctest -R test_c_agent_command_loop --output-on-failure --test-dir build
```
