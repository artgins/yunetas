# program_runner

`program_runner` runs an external program and handles it as a yuno. An
external program is one that is not a yuno: a node script, a binary, a shell
script. The agent starts, stops and watches the program with its usual
commands. The configuration and the files of the program arrive through the
agent, so the node needs no shell (7.34.31+).

The first use is a load generator: the MQTT.js generator of a load test runs
in a `program_runner`, and a scenario starts and stops it as it starts and
stops the yunos.

## Summary

Run these commands through the agent of the node (`command-yuno id=<id> ...`),
or through the control center (`command-agent`):

```bash
Y='command-yuno id=<id of the yuno>'

# 1. The tools: the configuration declares the sha256 of each archive
ycommand -c "$Y command=install-tool tool=node content64=\$\$(node-v24.12.0-linux-x64.tar.xz)"
ycommand -c "$Y command=install-tool tool=gen content64=\$\$(generator.tar.gz)"
ycommand -c "$Y command=tools"

# 2. The load of the next run (not saved: a restart goes back to the configuration)
ycommand -c "$Y command=set-params controllers=40 profile=B duration=1800"

# 3. A run: play starts it, pause stops it with SIGTERM
ycommand -c "play-yuno id=<id>"
ycommand -c "$Y command=run-status"
ycommand -c "pause-yuno id=<id>"
```

A tool is a `.tar.gz` or a `.tar.xz`. Its sha256 must be in the `tools` of
the configuration before you install it: `sha256sum generator.tar.gz` gives
it.

## The configuration

```json
{
    "program": "{tool:node}/node-v24.12.0-linux-x64/bin/node",
    "args": [
        "{tool:gen}/generator.mjs",
        "--url", "{url}",
        "--controllers", "{controllers}",
        "--profile", "{profile}",
        "--duration={duration}",
        "--stats-every", "10"
    ],
    "cwd": "",
    "env": {},
    "params": {
        "url": "mqtts://broker.example.com:8883",
        "controllers": 40,
        "profile": "B",
        "duration": 1800
    },
    "tools": {
        "node": "<sha256 of node-v24.12.0-linux-x64.tar.xz>",
        "gen": "<sha256 of generator.tar.gz>"
    },
    "stdout_format": "csv",
    "stderr_format": "json",
    "stop_grace": 660,
    "keep_runs": 10,
    "output_max_size": 104857600
}
```

| Attribute | Default | Meaning |
|---|---|---|
| `program` | | The program: an absolute path, or a path in a tool (`{tool:<name>}/...`). |
| `args` | `[]` | The arguments. Each one is a template, see below. |
| `cwd` | `""` | The working directory, a template. Empty: the directory of the run. |
| `env` | `{}` | Variables added to the environment of the program. The values are templates. |
| `params` | `{}` | The parameters and their defaults. The type of each one is the type of its value: string, integer, real or boolean. |
| `tools` | `{}` | The tools: name, and the sha256 of its archive. |
| `stdout_format` | `text` | `csv`: the first line of stdout is a header, and the last line is given as a dict. `text`: the last line as it is. |
| `stderr_format` | `text` | `json`: the last json document of stderr is the summary of the run. `text`: the end of stderr as it is. |
| `stop_grace` | `60` | Seconds from the SIGTERM of a pause to the SIGKILL of the group. |
| `keep_runs` | `10` | The runs kept on disk. |
| `output_max_size` | `104857600` | The largest `stdout.txt` and the largest `stderr.txt` of a run, in bytes (100 MB). `0`: no limit. |
| `tar_path` | `/usr/bin/tar` | The `tar` that unpacks the tools. |
| `files_max_size` | `134217728` | The largest archive of a tool, in bytes (128 MB). |

The templates:

- `{<param>}` is the value of a parameter, in `args` only. It can be inside
  an argument (`--url={url}`), but an argument stays one argument: a value
  with blanks is not split. `program`, `cwd` and `env` take only
  `{tool:<name>}`. A parameter there chooses the binary that runs, or an
  environment variable that changes it (`NODE_OPTIONS`).
- `{tool:<name>}` is the directory where the archive of that tool is
  unpacked.
- `{{` is a `{`.
- A template that names a parameter or a tool that is not declared stops the
  run, and the cause is in the log and in `run-status`.

The duration is a parameter of the program, not of the yuno. For the
MQTT.js generator, `-1` means that it generates until it is paused. Write a
value that can be negative in the same argument as its option
(`--duration={duration}`): the option parser of node in strict mode takes a
separate `-1` for an option, and the program exits with an error.

## The commands

| Command | What it does |
|---|---|
| `run-status` | The run: `state`, `pid`, `started_at`, `ended_at`, `exit_code`, `stopped_by`, `last` (the last line of stdout), `summary`, `run_dir`, `argv`, and the parameters of the next run. |
| `runs` | The runs kept on disk, newest first, each one with its `run.json`. |
| `params` | The parameters of the next run, and those of the configuration. |
| `set-params <param>=<value> ...` | Change parameters for the next run. All or nothing. |
| `tools` | Each tool of the configuration: `installed`, `missing` or `mismatch`, and whether it is unpacked. |
| `install-tool tool=<name> content64=<bytes>` | Install the archive of a tool. Optional: `tool_version`, `description`, `original_name`. |
| `remove-tool tool=<name>` | Remove a tool: its node, its archive and its unpacked files. |

`set-params` refuses a name that is not in `params`, and a value of another
type. A text that is an integer is an integer for an integer parameter
(`count=4`). The keys of those that relay the command are not parameters,
and set-params leaves them out. The keys of the agent are `id`, `service`,
`realm_id`, and every key that starts with `yuno_`. The keys of the
controlcenter are `agent_id`, `cmd2agent` and `agent_service`.
`command-yuno` forwards its whole
kw, with its filter of the yuno, and it adds `yuno_disabled` and
`yuno_running` to every one (up to 7.34.33 they made every set-params
through the agent fail). `command-agent` of the controlcenter leaves its
own keys in the kw that it sends to the agent (up to 7.34.34 `agent_id` made
every set-params through the controlcenter fail). So do not give a
parameter one of those names. It also refuses a text that starts with `-` or `/`, that has a
`..` segment, or that has a control character. Such a text goes into an
argument of the program, and there it is an option (`--require` runs code
in node) or a path out of the tools. An url passes. A negative number
passes only inside an argument (`--duration={duration}`): when its
`{param}` starts an argument, the argument starts with `-`, and set-params
refuses it. The run checks the arguments as they are built, too: an
argument whose template does not start with a literal, and that starts
with `-` (`{prefix}{shift}` with an empty `prefix` and a negative `shift`),
stops the run before the program starts, with the cause in `run-status`. Do not give a parameter the name of a column of the yunos of the agent
(`id`, `date`, `size`, `tags`, `version`, `description`, ...):
`command-yuno` takes such a key as a filter of the yuno.

`install-tool` refuses the bytes in these cases, each one with its `reason`
in the `data` of the answer:

| `reason` | When |
|---|---|
| `not-declared` | The tool is not in the `tools` of the configuration. |
| `bad-size` | The archive is empty or over `files_max_size`. |
| `bad-base64` | `content64` is not base64. |
| `sha256-mismatch` | The sha256 of the bytes is not the one of the configuration. The answer gives both. Nothing is stored. |
| `refused` | The treedb refused the archive: it is not a gzip or an xz. |
| `no-treedb` | The treedb of the tools is not open. The log says why. |

The yuno has no users of its own. The agent checks who can send
`command-yuno` to it.

## What a run is

A run is one execution of the program.

- Play starts a run. The tools that are not unpacked are unpacked first,
  with `tar`, each one in a directory named by its sha256. Then the program
  runs. A run that cannot start (a tool `missing` or `mismatch`, a template
  that names an unknown parameter, a program that is not executable) leaves
  the yuno playing. The cause is an ERROR in the log, and `run-status` has
  `state` `failed` and the `reason`. The answer of `play-yuno` is the answer
  of the yuno, and says nothing about the run.
- No shell. The program runs with `posix_spawn`, with the list of
  arguments of the templates. No value can add a command.
- A group of its own. The program is the leader of a process group,
  because it can start children (the MQTT.js generator starts one process for
  each `--procs`).
- The output. stdout and stderr go through two pipes that the event loop
  reads all the time, so the program never stops on a full pipe. The bytes go
  to the files of the run. The yuno keeps the last line of stdout and the
  last 64 KB of stderr. A byte that is not UTF-8 is a `?` in `last` and in
  `summary`. The files keep it as it is.
- The size of the output. When a file of the run gets to `output_max_size`,
  the yuno closes it and says it with one WARNING. The run then has
  `"output_cut": ["stdout.txt"]`. The program goes on, and `last` and
  `summary` still follow its output. Up to 7.34.57 the files had no limit.
- The end of the program is told by a pidfd that the event loop polls.
  Nothing waits.
- Pause stops the run. The yuno sends SIGTERM to the leader only: a
  program with children sends the signal on itself, and a second SIGTERM can
  confuse it. If the program does not end in `stop_grace` seconds, the yuno
  sends SIGKILL to the whole group, with a WARNING. The MQTT.js generator
  stops publishing at SIGTERM, waits for the acknowledgements it is owed
  (`--drain`), and writes its summary. Give `stop_grace` a value above its
  `--drain`.
- A run that ends by itself (its duration) ends with `state` `ended`.
  The agent still sees the yuno playing, because a yuno does not pause itself.
  The next run is a pause and a play.
- A play while a run ends (during its drain) starts the next run when
  that run ends. A pause after it cancels that start.
- Stop of the yuno (`kill-yuno`) sends SIGKILL to the group at once. The
  summary of the run is lost: pause first to keep it.
- A run of a previous life. If the yuno dies while a run goes on, the
  group of the program goes on alone. At its next start, the yuno reads the
  pid and the start time of the last run, kills that group if it is still the
  same process, and says it with a WARNING.

After the end of the program, the run ends when its pipes close. If something
that it started still holds them after 5 seconds, the yuno kills the group
and ends the run. A pause in those 5 seconds changes nothing: the program
already ended, and `stopped_by` is `its own end`. Up to 7.34.57 that pause
made the end of the run wait `stop_grace`.

`run-status` of a run that ended (the MQTT.js generator, paused):

```json
{
    "state": "ended",
    "pid": 41712,
    "started_at": 1797408000,
    "ended_at": 1797409872,
    "exit_code": 0,
    "stopped_by": "pause",
    "last": {"time": "2026-12-16T10:31:02Z", "elapsed_s": 1860, "sent_s": 20000, "acked_s": 19998, "...": "..."},
    "summary": {"records_expected": 36000000, "messages_sent": 72000, "errors": 0, "...": "..."},
    "run_dir": "/yuneta/store/program_runner/<owner>/<realm_id>/program_runner^gen/runs/20261216T100000Z"
}
```

`stopped_by` is `pause`, `its own end`, `stop of the yuno`, or `killed at the
next start`. The stats of the yuno give a copy of the same object under `run`,
so the `app` reading of `watch-yuno-stats` shows the run while it goes on. The
run is not a counter: a reset of the stats (`stats-yuno ... stats=__reset__`)
leaves the run and the parameters as they are. Up to 7.34.35 the reset
set the numbers and booleans of the parameters of the next run to zero, and a
`set-params` after it changed only the parameters that it named.

## The tools

The tools are the nodes of the topic `tools` of the yuno's own treedb,
`treedb_program_runner`. Each node has the archive in a `file` column. The
bytes are blobs of `__assets__`, named by their sha256
([`treedb_store_files()`](#treedb_store_files)). The treedb takes only the
gzip and xz archives: it reads the type from the bytes, and refuses any other
type.

`install-tool` decodes the base64 once and computes its sha256. If the
sha256 is not the one of the configuration, nothing is stored. So the
configuration decides which bytes run, as the configurations of the agent
decide which binaries run. A new archive of a tool that is already installed
replaces it, and the old archive goes with the next gc. If the treedb refuses
the new archive, the tool stays as it was (7.46.0+).

The first run that needs a tool unpacks its archive. The yuno computes the
sha256 of the archive again before it unpacks it (7.46.0+). If the bytes in the
disk changed, the run fails with *"cannot read the archive of a tool: see the
log"*, and the log names the file. To repair it, send `install-tool` again with the
same archive.

To change a tool:

1. Compute the sha256 of the new archive: `sha256sum generator.tar.gz`.
2. Put it in `tools` in a new version of the configuration, and bring the
   yuno to that configuration.
3. Install the archive with `install-tool`.

The size: a tool arrives in base64 inside one message. jansson reads that
text into a buffer that doubles from 16 bytes, so the largest memory block
is the next power of two above the base64. An archive of 128 MB
(`files_max_size`) is 171 MB of base64 and a block of 256 MB. Every yuno
that the message crosses must accept that block: since 7.34.31 the
`max_block` of the agent, of the control center and of this yuno is 512 MB.
Up to 7.34.30, the 200 MB block of the agent took archives up to about 96 MB.

## The directories

The store of the realm, with the name of the yuno, so that `delete-store` of
the agent knows the owner:

```text
/yuneta/store/program_runner/<owner>/<realm_id>/program_runner^<name>/
    tools/                          the store of the treedb of the tools (the blobs, in .blobs/)
    tools/<sha256>/                 an unpacked tool
    runs/<YYYYmmddTHHMMSSZ>/        a run
        run.json                    the run, as run-status gives it
        stdout.txt
        stderr.txt
```

(program-runner-keys-file)=
## Encrypted records of the tools

With `keys_file` the records of the treedb of the tools and the archives (`tools/.blobs/`) are encrypted in the disk (7.46.0+). Make the keys with the agent
(`create-store-key name=tools`), and put their path in the configuration of the yuno:

```json
"global": {
    "program_runner.keys_file": "/yuneta/agent/keys/tools.keys"
}
```

The unpacked tools and the files of the runs stay in clear. An archive goes to `tar` from the memory of the yuno, never as a file in clear. An archive
that was installed before the keys stays in clear until you install it again: run `remove-tool` first. When the store is encrypted and the file is not
there, the yuno exits with code 0 when it opens its treedb. After a rotation, send `reload-keys` to the service `tranger_program_runner`.

## The trace levels

| Level | What it traces |
|---|---|
| `runs` | The unpack of each tool, and the end of the program |
| `output` | Each read of the pipes of the program |

## Example: the MQTT.js generator of a load test

The generator is `generator.mjs` with its `node_modules` (MQTT.js). Pack it
with its dependencies, and take node from its official archive:

```bash
tar -czf generator.tar.gz -C generator .        # generator.mjs + node_modules
sha256sum generator.tar.gz node-v24.12.0-linux-x64.tar.xz
```

Then write both sha256 in `tools`, install the two archives, and set the load
with `set-params` before each play. A scenario does the same with
`command-agent`:

```bash
command-agent agent_id=node-b cmd2agent="command-yuno id=7700 service=program_runner command=set-params controllers=40 duration=1800"
command-agent agent_id=node-b cmd2agent="play-yuno id=7700"
command-agent agent_id=node-b cmd2agent="pause-yuno id=7700"
command-agent agent_id=node-b cmd2agent="command-yuno id=7700 service=program_runner command=run-status"
```

The `records_expected` of the summary of the generator is the `expected` of
[`check-store`](#yuneta-agent-stores).
