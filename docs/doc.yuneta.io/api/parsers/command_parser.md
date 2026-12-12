# Command Parser

Default parser for the control-plane `command` verb. Dispatches a textual command (`help`, `stats`, custom commands…) to the gobj that declared it, handling parameter parsing and authorization.

Source code:

- [`command_parser.h`](https://github.com/artgins/yunetas/blob/7.34.15/kernel/c/gobj-c/src/command_parser.h)
- [`command_parser.c`](https://github.com/artgins/yunetas/blob/7.34.15/kernel/c/gobj-c/src/command_parser.c)

(command_parser)=
## [`command_parser()`](https://github.com/artgins/yunetas/blob/7.34.15/kernel/c/gobj-c/src/command_parser.c#L115)

`command_parser()` processes a command string, expands its parameters, checks authorization, and executes the corresponding function or event.

```C
json_t *command_parser(
    hgobj       gobj,
    const char  *command,
    json_t      *kw,
    hgobj       src
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj handling the command execution. |
| `command` | `const char *` | The command string to be parsed and executed. |
| `kw` | `json_t *` | A JSON object containing additional parameters for the command. |
| `src` | `hgobj` | The source GObj that issued the command. |

**Returns**

A JSON object containing the command execution result, or `NULL` if the response is asynchronous.

**Notes**

If the command is not found, an error response is returned.
If the command requires authorization, it is checked before execution.
If the command has a function handler, it is executed directly.
If the command does not have a function handler, it is redirected as an event.

The handler does not get `kw`: it gets a new kw, owned by the handler, with
the parameters of the command and then every key of `kw` that is not a
parameter ([`kw_update_missing()`](#kw_update_missing)). A binary field of
`kw` (a `gbuffer`) is shared with a reference of its own: the handler releases
its kw with `KW_DECREF`, and `command_parser()` releases `kw`. A handler that
keeps the buffer takes it out of its kw, and the reference it takes is its
own:

```C
PRIVATE json_t *cmd_upload(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_gbuf = kw_get_dict_value(gobj, kw, "gbuffer", 0, KW_EXTRACT);
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)json_integer_value(jn_gbuf);
    JSON_DECREF(jn_gbuf)

    // ... gbuf is yours: hand it on, or GBUFFER_DECREF(gbuf) ...

    return msg_iev_build_response(gobj, 0, 0, 0, 0, kw);  // releases kw
}
```

Up to 7.25.4 the copy took no reference, and the gbuffer was released once
too often (*"BAD gbuf_decref()"*).

**What a parameter takes**, whatever gives it -- the command line (text), `kw`
(json) or its declared default (text):

| Declared | Takes | Text is read as |
|---|---|---|
| `DTP_STRING` | a string | the text |
| `DTP_DICT` / `DTP_LIST` | a json object / a json array | its json |
| `DTP_INTEGER` / `DTP_REAL` / `DTP_BOOLEAN` | a number or a boolean, never an object or an array | a number of the JSON grammar with nothing before or after it, in its range: a JSON integer for a `DTP_INTEGER`, a JSON number for a `DTP_REAL`. A boolean as `true`/`false`, `yes`/`no`, `on`/`off` or a JSON integer |
| `DTP_JSON` | anything | its json, or the text itself as a string (a bare word, a date). A text that starts as json (`{`, `[`, `"`) and does not parse is refused, on the command line or as a default. In `kw` a string is a json too, and stays as it came: `"{x"` given in `kw` arrives as that string |

**A json read from text has no `"gbuffer"` key**, at any depth: the parser
drops each one with one warning ([`drop_peer_binary_keys()`](#drop_peer_binary_keys)).
`gbuffer` is the name of the binary field of a kw, and a dict of a parameter
can become the top level of a kw (a treedb record, a tranger record). Up to
7.30.16 `add-record` with `record='{"id": "K", "gbuffer": 4096}'` stored the
key as it came.

**The handler gets the EXACT type** (7.27.0+), so it can read a parameter
with the plain `kw_get_bool()` / `kw_get_int()` / `kw_get_real()` and no
`KW_WILD_NUMBER`:

| Given | to a `DTP_BOOLEAN` | to a `DTP_INTEGER` | to a `DTP_REAL` |
|---|---|---|---|
| `true` / `false` | as it is | `1` / `0` | `1.0` / `0.0` |
| an integer `n` | `true` unless `0` | as it is | `n` as a real |
| a real `d` | `true` unless `0.0` | `d` when it has no decimals (`2.0` -> `2`). With decimals (`2.7`), or out of the 64 bits, **refused**, as the text `"2.7"` is | as it is |

A number written as text is a number of the JSON grammar, the whole text:
nothing before or after it (`" 5"` and `"5 "` are refused), and in its range.
The text of an integer, and of a boolean that is not a word, is a JSON
INTEGER:

```text
-?(0|[1-9][0-9]*)               0  -0  42  -7       not  +5  007  2.0  1e3  0x10  " 5"
```

The text of a real is a JSON NUMBER:

```text
-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?
                                2.5  -0.5  1E5  1e-400  0       not  .5  5.  +5  007  0x10  nan  inf
```

So `limit=99999999999999999999` is refused (`strtoll()` used to saturate it in
silence to 2⁶³-1), and so are `nan`, `inf` and `1e999`. `limit=2.0` and
`force=1.0` are refused, where the json `2.0` is `2` and the json `1.0` is
`true` -- a json number is converted, a text is read. An underflow is a number
(`1e-400` is `0.0`), an overflow is refused. Up to 7.26.9 the text went to
`strtod()` / `strtoll()`, which took `.5`, `5.`, `+5` and `007` (as `7`), and
`0x10` (as `16.0`) for a real. The text is read in the `"C"` locale, whatever
the `LC_NUMERIC` of the process: with the `LC_NUMERIC` of `es_ES`, `strtod()`
read `2.5` as `2` and stopped at the `.` (and took `2,5`). No yuno sets its
numeric locale, so that one was latent.

```bash
ycommand -c 'command-yuno id=<yuno> service=<treedb> command=nodes topic_name=t limit=7'     # limit is 7
ycommand -c 'command-yuno id=<yuno> service=<treedb> command=nodes topic_name=t limit=007'   # refused: no JSON integer
```

The answer of the refusal: *"\<gobj>: command 'nodes', parameter 'limit' must
be an integer, not a text that does not read as one"*.

A string given in `kw` with a NUL inside (an ievent frame is decoded with
`JSON_ALLOW_NUL`) is refused, but for a `DTP_JSON`, where it stays as it came:
C reads a string up to the NUL, so `"5\u0000junk"` was read as `5` and a
string reached the handler other than it was sent.

A `null` is no value (but for a `DTP_JSON`), and so is an empty text given in
`kw` to a number (a form field left empty): the parameter takes its default.
With no default, it is ABSENT from the handler's kw (the `""` used to reach it),
and an `SDF_REQUIRED` one is refused with the answer *"parameter 'x' is
required"*. On the command line an empty number is `0`, as it always was. The
line has the last word: a value of `kw` that is refused does not count when the
same parameter comes as `key=value` -- and it does not reach the handler under
its name either. That holds for a required parameter too (up to 7.30.26 the
`kw` value of a required one was refused before the line was read):

```C
gobj_command(gobj, "command-device device_id=L1 cmd=Lc",
    json_pack("{s:i}", "device_id", 5),   // refused alone (not a string)
    src);                                 // runs: device_id is "L1"
```

Blanks at the end of the line are no parameter: `typed s=a  ` runs with `s`
`a`. Up to 7.30.26 two or more blanks (or a blank and a tab) at the end were
answered *"extra parameters: ' '"* (`ycommand` trims its line, so only a
caller that does not trim saw it).

**A required parameter is given without its key or as `key=value`.** The
leading `SDF_REQUIRED` parameters can be written as words, in their order. From
the first word that is `<a parameter of the command>=value` on, they are all
`key=value`, required ones included, in any order. A required parameter the
line does not give is taken from `kw`. If `kw` does not have it, the answer is *"parameter 'x' is
required"*. A positional value with a `=` in it whose text before the `=` is
not a parameter of the command is still refused as before (*"required
parameter 'x' not found"*). Up to 7.30.26 a required parameter given as
`key=value` was refused: a command sent straight to the service of a yuno
(`ycommand -S <service> -c '<line>'`, where `C_IEVENT_SRV` hands the whole line
to `gobj_command()`) failed, while the same command through the agent
(`command-yuno`, which gives the parameters in `kw`) worked.

```C
PRIVATE sdata_desc_t pm_command_device[] = {
SDATAPM (DTP_STRING,    "device_id",    SDF_REQUIRED,   0,      "Device"),
SDATAPM (DTP_STRING,    "cmd",          SDF_REQUIRED,   0,      "Command to send"),
SDATA_END()
};
```

```bash
ycommand -S <service> -c 'command-device dev17 POWER'                   # positional
ycommand -S <service> -c 'command-device device_id=dev17 cmd=POWER'     # key=value (after 7.30.26)
ycommand -S <service> -c 'command-device dev17 cmd=POWER'               # both
ycommand -S <service> -c 'command-device cmd=POWER'                     # "parameter 'device_id' is required"
```

**A parameter reaches the handler under its DECLARED name.** The line finds a
parameter in any case (`N=5` is the parameter `n`), and the value is stored as
`n`. Up to 7.26.9 it was stored as typed, `"N": 5`: the handler read `n` and
took its default, in silence, and a `kw` `n` beat the line. A key of `kw` is
json, and is matched exactly: a `kw` `"N"` is no parameter `n`.

Anything else is refused before the handler runs, with the answer `-1` that
names the parameter, the shape expected and the shape given (never the value:
it can be a secret). A command with a user in `kw` (`__username__`, which
`C_IEVENT_SRV` puts there) came from outside, and the mistake is the peer's: a
WARNING (*"Command parameter of the wrong type"*). From C code it is a broken
contract: an ERROR with a stack.

```C
/*  `node_id` is declared DTP_STRING; a GUI sends a number  */
json_t *resp = gobj_command(gobj_node, "node",
    json_pack("{s:s, s:i, s:s}",
        "topic_name", "departments",
        "node_id", 5,
        "__username__", "ana@example.com"
    ),
    src
);
/*  resp: {"result": -1, "comment":
 *    "<gobj>: command 'node', parameter 'node_id' must be a string, not an integer"}
 *  one WARNING, and the handler never ran                                      */

/*  `force` is declared DTP_BOOLEAN; a GUI sends 1: the handler reads `true`  */
gobj_command(gobj_treedbs, "close-treedb",
    json_pack("{s:s, s:i}", "treedb_name", "treedb_x", "force", 1), src);

/*  `limit` of C_NODE's `nodes` is declared DTP_INTEGER  */
gobj_command(gobj_node, "nodes",
    json_pack("{s:s, s:f}", "topic_name", "departments", "limit", 2.0), src);  /* limit is 2 */
gobj_command(gobj_node, "nodes",
    json_pack("{s:s, s:f}", "topic_name", "departments", "limit", 2.7), src);
/*  -1 "<gobj>: command 'nodes', parameter 'limit' must be an integer, not a real with decimals"  */
```

```bash
ycommand -c 'command-yuno id=<yuno> service=treedbs command=save-schema treedb_name=treedb_x dry_run=yes'   # dry_run is TRUE
ycommand -c 'command-yuno id=<yuno> service=treedbs command=save-schema treedb_name=treedb_x dry_run=maybe' # refused
```

A handler that takes more than one shape on purpose declares `DTP_JSON` and
reads what it gets (`C_NODE`'s `set-link-events set`, the keycloak
`update-idp-user` flags, the `set` of the trace commands of the yuno).

**What a caller must send (BREAKING, 7.27.0+).** Every parameter is typed,
so a caller that relied on the handler's own reading gets `-1` now. Refused:

- A number, a boolean, an object or an array given to a `DTP_STRING`
  (`node_id: 5`).
- Given to a `DTP_INTEGER`: a text that is not a JSON integer (`limit=y`,
  `"5 "`, `" 5"`, `+5`, `007`, `1e3`, `2.0`, `0x10`, a date), a real with
  decimals (`2.7`), a number past 64 bits.
- Given to a `DTP_REAL`: a text that is not a JSON number (`.5`, `5.`, `+5`,
  `007`, `0x10`, `nan`, `inf`), an overflow (`1e999`).
- Given to a `DTP_BOOLEAN`: a text that is not `true`/`false`, `yes`/`no`,
  `on`/`off` or a JSON integer (`maybe`, `play=y`, `1.0`, `+1`, `007`).
- An object or an array given to a number or a boolean, a non-object to a
  `DTP_DICT`, a non-array to a `DTP_LIST`.
- A string with a NUL inside, given in `kw` to anything but a `DTP_JSON`.
- A text that starts as json and does not parse, given to a `DTP_JSON` on
  the command line or as a default.

Before, such a value reached the handler, which logged an ERROR or read it as
something else. Look at the command's `help` for the type of each parameter:
**the same name can have another type in another command**: `from_t` /
`to_t` are a `DTP_JSON` (a date or a number) in `C_TRANGER`'s `open-list` and a
`DTP_INTEGER` in its `open-iterator`. `options` is a string, an integer or a
json. `set` is a json in the yuno's trace commands and a boolean or a json
elsewhere.

**Authorization comes first.** The per-command gate of the parser
(`SDF_AUTHZ_X`, when the yuno sets `enable_command_authz`) is asked BEFORE the
parameters are read, so a caller without the permission gets `-403`, never the
diagnostic of a parameter. The checker is asked for the command's NAME (the
`command` of `__execute_command__`), and a denial logs and answers the name:
up to 7.26.9 it was given the whole line, with its parameters -- a password
among them -- and logged it. A permission that a HANDLER asks itself
(`C_TREEDB`'s `create`, `C_NODE`'s `read`, ...) is asked by the handler, so
after the typing: the parser does not know it.

**Who is a peer.** A command is a peer's when its kw carries `__username__`.
`C_IEVENT_SRV` writes it into every command that comes in from outside, over
whatever the client put there, so a client cannot choose it. Two things follow,
and they are the model, not a hole:

- A command that comes in by a `C_IEVENT_CLI` link (this yuno is the CLIENT
  of another one, and the other side sends it a command) is dispatched with
  the kw the server sent. If the server is not an agent and does not stamp
  `__username__`, the command is a C caller's here: trusted, its mistakes are
  ERRORs, and the peer checks of `C_TREEDB` / `C_TRANGER` do not apply. A yuno
  connects as a client only to a yuno it trusts.
- A rule of "the same user" (the `force` of `C_TREEDB`'s `close-treedb` on a
  treedb a peer opened) compares that name: everything that comes in under one
  identity of an agent is one user. And a treedb a peer opened, once it is
  closed, is anybody's with the permission: another user can delete it or open
  it again.

Up to 7.26.9 a value of another shape went to the handler as it came, and its
`kw_get_*()` logged the caller's mistake as an ERROR with a stack -- or read it
as something else: `C_TREEDB`'s `save-schema` read `"treedb_name": 5` as no
treedb named, and saved every treedb open. `dry_run=yes` was `atoi()`'d to
FALSE, and the save was real. A `SDF_REQUIRED` parameter given in `kw` was not
converted at all.

---

(gobj_build_cmds_doc)=
## [`gobj_build_cmds_doc()`](https://github.com/artgins/yunetas/blob/7.34.15/kernel/c/gobj-c/src/command_parser.c#L2170)

`gobj_build_cmds_doc()` generates a JSON-formatted documentation of available commands for a given `hgobj`.

```C
json_t *gobj_build_cmds_doc(
    hgobj   gobj,
    json_t *kw
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The `hgobj` instance whose commands are to be documented. |
| `kw` | `json_t *` | A JSON object containing optional parameters such as `level` (integer) to control the depth of command retrieval and `cmd` (string) to ask for a specific command, or to search if no command has that name. |

**Returns**

A JSON string containing the formatted documentation of available commands. If a specific command is requested and found, its detailed documentation is returned. If the command is not found, an error message is returned.

**Notes**

If `level` is set, [`gobj_build_cmds_doc()`](#gobj_build_cmds_doc) will also include commands from child objects of the given `hgobj`.

A `cmd` that is no command is searched: the answer lists the commands that have that text, in any case, in their name, an alias or their description. `level` searches the same gobjs that it lists. If no command has the text, the answer is *"command 'x' not available"*, where `x` is the FIRST word of `cmd` only, as the parser answers an unknown command (`'<...>'` when that word holds a blank, a quote or a backslash). Up to 7.30.26 it was the whole `cmd`, a secret given without its key too:

```bash
ycommand -c "help cmd='nosuch bob hunter2'"
```

```text
C_AGENT^agent: command 'nosuch' not available.
```

```bash
ycommand -c 'help cmd=snap'
```

```text
Commands that mention 'snap'
===========================

> C_AGENT^agent
- snaps                        List snaps
- snap-content                 [snap_id='?'] [id='?'] [name='?'] [topic_name='?']. Show snap content
- shoot-snap                   [name='?'] [description='?']. Shoot snap
- activate-snap                [name='?'] [all='0']. Activate snap; restarts the yunos whose launch changes (all=1: every yuno)
- deactivate-snap              [all='0']. De-Activate snap; restarts the yunos whose launch changes (all=1: every yuno)
- remove-snap                  [name='?']. Remove a snap: what it held can be deleted, its records stay on disk
```

---

(build_command_response)=
## [`build_command_response()`](https://github.com/artgins/yunetas/blob/7.34.15/kernel/c/gobj-c/src/command_parser.c#L2271)

`build_command_response()` builds a standardized JSON response object for command and stats operations. The response contains four fields: `result`, `comment`, `schema`, and `data`.

```C
json_t *build_command_response(
    hgobj gobj,
    json_int_t result,
    json_t *jn_comment,
    json_t *jn_schema,
    json_t *jn_data
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance associated with the response (currently unused in the response body). |
| `result` | `json_int_t` | Numeric result code. Use `0` for success and `-1` (or other negative values) for errors. |
| `jn_comment` | `json_t *` | **Owned.** A JSON string with a human-readable message. If `NULL`, defaults to an empty string `""`. |
| `jn_schema` | `json_t *` | **Owned.** A JSON value describing the schema of the returned data. If `NULL`, defaults to `json_null()`. |
| `jn_data` | `json_t *` | **Owned.** A JSON value containing the response payload. If `NULL`, defaults to `json_null()`. |

**Returns**

A new JSON object with the structure `{"result": <int>, "comment": <string>, "schema": <value>, "data": <value>}`. The caller owns the returned object.

**Notes**

All three owned parameters (`jn_comment`, `jn_schema`, `jn_data`) are consumed by the function and must not be used after the call. This function was previously known as `build_webix()`.

---

(command_get_cmd_desc)=
## [`command_get_cmd_desc()`](https://github.com/artgins/yunetas/blob/7.34.15/kernel/c/gobj-c/src/command_parser.c#L350)

`command_get_cmd_desc()` searches a command table for the descriptor matching a given command name. It extracts the first word from the `command` string and looks it up in `command_table`, checking both the primary name and any aliases defined in each descriptor.

```C
const sdata_desc_t *command_get_cmd_desc(
    const sdata_desc_t *command_table,
    const char *command
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `command_table` | `const sdata_desc_t *` | A null-terminated array of command descriptors to search. |
| `command` | `const char *` | The command string. Only the first word (the command name) is used for matching. |

**Returns**

A pointer to the matching `sdata_desc_t` entry in the command table, or `NULL` if no match is found or the command string is empty.

**Notes**

Aliases have precedence when the descriptor has no `json_fn` command function set. This is the mechanism used to redirect commands as named events.

The first word is read ONCE, with [`get_parameter()`](#get_parameter): one
level of quotes comes off (`'list-yunos' x=1` finds `list-yunos`). That is
how [`command_parser()`](#command_parser) finds the command it runs, so a
caller that looks a line up with this function sees the command the parser
will run. `command-agent` relies on it to refuse a line that, if accepted, runs
itself. A word that still holds a quote or a blank names no command:

```C
command_get_cmd_desc(table, "'list-yunos' x=1");    // list-yunos
command_get_cmd_desc(table, "\"'list-yunos'\"");    // NULL: the word is 'list-yunos'
```

BREAKING (an operator typing a line): up to 7.30.26 the parser read the first
word twice (one level of quotes off each time), so `"'list-yunos'"` ran
`list-yunos` and `"list-yunos x" y=1` ran `list-yunos` with `y=1`. Such a line
answers *"command not available: '<...>'"* now. And while the parser read the
word twice and `command-agent`'s guard once, `command-agent` with
`{"command": "\"'command-agent'\""}` in its kw called itself until the stack
of the agent overflowed (SIGSEGV).

---

(command_parameter_from_text)=
## [`command_parameter_from_text()`](https://github.com/artgins/yunetas/blob/7.34.15/kernel/c/gobj-c/src/command_parser.c#L761)

A value of `type` written as TEXT, read exactly as [`command_parser()`](#command_parser)
reads a parameter written on the command line: a number with nothing before or
after it and in its range, a boolean as `true`/`false`, `yes`/`no`, `on`/`off`
or a number, an object or a list as its json, a `DTP_JSON` as its json or else
the text itself. An empty text is `0` or `false`. It is for a command whose
value takes the type of something else: the yuno's `write-attr value=...`
reads the value as the type of the ATTRIBUTE.

```C
json_t *command_parameter_from_text(
    data_type_t type,
    const char *text,
    const char **refused
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `type` | `data_type_t` | The type to read the text as: `DTP_STRING`, `DTP_INTEGER`, `DTP_REAL`, `DTP_BOOLEAN`, `DTP_DICT`, `DTP_LIST` or `DTP_JSON`. |
| `text` | `const char *` | The text. `NULL` is an empty text. |
| `refused` | `const char **` | Out, can be `NULL`: why the text was refused, a short phrase (`"a text that does not read as one"`, `"a number out of its range"`), never the text, because it can be a secret. `NULL` when it was read. |

**Returns**

A NEW reference to the value, of the exact json type of `type`. `NULL` when the
text does not read as one.

**Example**

```C
const char *why = NULL;
json_t *jn = command_parameter_from_text(DTP_BOOLEAN, "yes", &why);    /* true */
JSON_DECREF(jn)
jn = command_parameter_from_text(DTP_INTEGER, "12abc", &why);
/*  NULL, why: "a text that does not read as one" -- strtoll() read 12  */
jn = command_parameter_from_text(DTP_INTEGER, "99999999999999999999", &why);
/*  NULL, why: "a number out of its range" -- strtoll() saturated it  */
```

**Notes**

`write-attr attribute=<a> value=<text>` of `C_YUNO` reads `value` this way for
a boolean, integer or real attribute: `atoi()` and `strtoll()` wrote `"yes"`
as FALSE, `"abc"` as 0 and `"12abc"` as 12. A text that does not read as the
attribute's type is refused, `-1`, and nothing is written.

---

(command_parameter_from_json)=
## `command_parameter_from_json()`

A value of `type` given as JSON, read exactly as [`command_parser()`](#command_parser)
reads a parameter given in kw (7.27.0+): a string as
[`command_parameter_from_text()`](#command_parameter_from_text) reads a text (a
string with a NUL inside is refused), a number or a boolean as the EXACT type
(an integer to a `DTP_REAL` is its real, a boolean to a `DTP_INTEGER` 1 or 0,
`2.0` to a `DTP_INTEGER` 2, `2.7` refused), an object or a list of its shape as
it is, any other shape refused. It is for a writer of a typed value that is not
a command: every attribute written from json (`gobj_create()` from the config,
[`gobj_write_attr()`](#gobj_write_attr), [`gobj_write_attrs()`](#gobj_write_attrs),
the persistent attributes loaded) reads a `DTP_BOOLEAN`, `DTP_INTEGER`,
`DTP_REAL`, `DTP_LIST` or `DTP_DICT` value through it.

```C
json_t *command_parameter_from_json(
    data_type_t type,
    json_t *value,          // not owned
    const char **refused
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `type` | `data_type_t` | The type to read the value as: `DTP_STRING`, `DTP_INTEGER`, `DTP_REAL`, `DTP_BOOLEAN`, `DTP_DICT`, `DTP_LIST` or `DTP_JSON`. |
| `value` | `json_t *` | The value, not owned. |
| `refused` | `const char **` | Out, can be `NULL`: why the value was refused, a short phrase (`"a text that does not read as one"`, `"a real with decimals"`, `"an object"`), never the value, because it can be a secret. `NULL` when it was read, and when there is no value. |

**Returns**

A NEW reference to the value, of the exact json type of `type`. `NULL` with
`*refused` set when the value does not read as one. `NULL` with `*refused`
`NULL` when there is NO value: a `null`, or an empty text given to a number.

**Example**

```C
const char *why = NULL;
json_t *jn_value = json_string("42");
json_t *jn = command_parameter_from_json(DTP_INTEGER, jn_value, &why);  /* 42 */
JSON_DECREF(jn)
JSON_DECREF(jn_value)

jn_value = json_real(2.7);
jn = command_parameter_from_json(DTP_INTEGER, jn_value, &why);
/*  NULL, why: "a real with decimals"  */
JSON_DECREF(jn_value)
```

**Notes**

An attribute written a value that does not read as its type is not written:
one ERROR, *"Attribute value of the wrong type, not written"*, with the
`attr`, its `type`, why (`got`) and the `value` masked and capped to 64 bytes
(a `SDF_SECRET` attribute's never shown), and the attribute keeps its value.
Up to 7.26.9 a json string given to such an attribute was read from its JSON
dump, quotes included: `"42"` was written 0, `"true"` false, `"2.5"` 0.0, a
list or a dict given as text was always refused, and an integer given to a
real attribute, or a boolean to an integer one, was refused.

---

(command_mask_secret_kw)=
## [`command_mask_secret_kw()`](https://github.com/artgins/yunetas/blob/7.34.15/kernel/c/gobj-c/src/command_parser.c#L1224)

The kw of a command as a trace shows it. A value is `"********"` when its key
is a parameter the command table of `gobj` declares with `SDF_SECRET` (by
name or alias), or when the key has a secret's NAME
([`is_secret_name()`](#is_secret_name): `password`, `token`, `api_key`, ...) --
at any depth of the kw. The name rule is what covers a key the table cannot
know: the free keys of a `SDF_WILD_CMD` command, which forwards them to a table
somewhere else (the agent's `command-yuno ... password=X`, whose `password`
belongs to the remote yuno's command). The rest is
[`json_mask_secrets()`](#json_mask_secrets): a string with a secret
`name=value` in it (the `command` of `command-yuno`) is masked inside, and so
is the `value` of a write-attr whose `attribute` names a secret. A secret is masked whatever its
json type (`"password": 1234` too). Only an absent one or an empty string
shows as it is, so "not set" still shows. The kernel uses it for the
`"command kw"` trace of `gobj_command()` and the `"expanded_command: kw_cmd"`
trace of [`command_parser()`](#command_parser) (both under `ev_kw`).

**A limit: a `SDF_SECRET` parameter whose NAME is not a secret's.** The
`content64` of the agent's `write-tty` (the keystrokes of a console) and of its
`create-config` / `update-config` (a configuration, credentials among it) is
declared `SDF_SECRET`. The parser masks it by its declaration -- in the kw it
hands the authz checker, in the `commands` trace, here -- but the `machine`
trace with `ev_kw` of an EVENT that carries it (the `EV_WRITE_TTY` the agent
sends its console, an inter-event of a peer before it is a command) masks by
names only ([`json_mask_secrets()`](#json_mask_secrets)), and shows it. Name
such a parameter with a secret's name when the trace must not show it.

```C
SDATAPM (DTP_STRING,    "content64",    SDF_SECRET,     0,          "Content in base64"),  // masked by the parser only
SDATAPM (DTP_STRING,    "secret64",     SDF_SECRET,     0,          "Content in base64"),  // masked by the name everywhere
```

```C
json_t *command_mask_secret_kw(
    hgobj gobj,
    const char *command,    // "name [parameters]"
    json_t *kw              // not owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj whose command table describes the command. |
| `command` | `const char *` | The command. Only its first word is used to find the descriptor. |
| `kw` | `json_t *` | The kw of the command. Not owned. |

**Returns**

A NEW reference, to decref: a masked copy, or `kw` itself when nothing in it
is secret. `NULL` for a `NULL` kw.

**Example**

```C
/*
 *  The parameter is declared secret in the command's schema
 */
PRIVATE sdata_desc_t pm_set_email_user[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "username",     0,              0,          "User name"),
SDATAPM (DTP_STRING,    "password",     SDF_SECRET,     0,          "Password"),
SDATA_END()
};

json_t *kw_shown = command_mask_secret_kw(gobj, "set-email-user", kw);
gobj_trace_json(gobj, kw_shown, "command kw");  // "password": "********"
JSON_DECREF(kw_shown)

/*
 *  A wild command: the free keys are masked by name
 */
SDATACM2 (DTP_SCHEMA,   "command-yuno",     SDF_WILD_CMD,   0,  pm_command_yuno, cmd_command_yuno, "Command to yuno"),

kw_shown = command_mask_secret_kw(gobj, "command-yuno",
    kw  // {"id": "x", "command": "set-user-pwd", "password": "hunter2"}
);      // {"id": "x", "command": "set-user-pwd", "password": "********"}
```

---

(command_mask_secret_line)=
## [`command_mask_secret_line()`](https://github.com/artgins/yunetas/blob/7.34.15/kernel/c/gobj-c/src/command_parser.c#L1256)

The command line as a trace shows it: the value of every secret parameter is
`********` -- `SDF_SECRET` in the command table of `gobj`, or with a secret's
name ([`is_secret_name()`](#is_secret_name)), as for
[`command_mask_secret_kw()`](#command_mask_secret_kw) -- given as `key=value`
or as one of the leading required parameters written without key. A
positional value with a `=` in it (`abc==`, `'pa=ss'`) is shown in that
parameter's place, unless what is before the `=` is a key of the command or a
secret's name: then it is the first `key=value`. The parser refuses such a
value (*"required parameter 'user' not found"*, without naming it), and when
the command has a secret parameter it is shown `<...>` (the value of a secret
positional is `********` as always): `opt aHVudGVyMg== user=bob`, with `user`
required and an optional `SDF_SECRET` `password`, is `opt <...> user=bob` (up
to 7.30.26 it showed `aHVudGVyMg==` as the user). With no command table --
`gobj` NULL, or a command its table does not have: the ievents trace of a
command to a remote service -- the line is masked by names only, and a word
that ends in `=` or `==`, or begins with `=`, is no `key=value`: `<...>` (a
password in base64 ends so, the agent's audit file takes the same rule, and up to
7.30.26 it was shown whole). A first word with a blank, a quote or a
backslash in it (its own enclosing quotes apart) is no command name: `<...>`,
the rule of the agent's audit file. In its own quotes a whole line is one word,
which names no command: `'login bob hunter2' note=x` is refused, and the trace
shows `<...> note=x` (up to 7.30.26 the parser ran `login` with `note=x`, and
the trace showed `login bob hunter2 note=x`). A command name alone in its
quotes stays: `'list-yunos'` is `list-yunos`. In a line of `help` the value of
`cmd` is a command line too: it is shown masked the way the header of the help
shows it, with the command table of the gobj where the help finds that
command: `gobj`, or with `level=1`/`level=2` a bottom gobj or a child, or with no
`level` on the line (it can come in the kw) at any level
(`help cmd="login bob hunter2"` is `help cmd='login bob ********'`, or
`help cmd='login <...>'` with no table, and up to 7.30.26 the trace showed `help
cmd=login bob hunter2`). The table of `gobj` itself does not know a child's
`SDF_SECRET` parameter: with that table alone, `help cmd='create-config id=x content64=<s>' level=2`
shows `<s>`. In a `SDF_WILD_CMD` command a value
with a `=` is a command line going on, shown `key='...'` masked by names. The
whole line then goes through [`mask_secrets_inline()`](#mask_secrets_inline):
`write-attr attribute=password value=X` shows `value=********`. What
cannot be parsed as a parameter is shown as `<...>`, never dropped silently.
A value longer than 1 KB, keyed or positional, is shown as `<N bytes>`: the
`content64` of an `install-binary` is tens of MB of base64, nothing a trace
can show (up to 7.26.5 it overflowed the 64 KB buffer of the line and logged
*"MAXIMUM SPACE REACHED"*). The `commands` (and `machine`) trace of `gobj_command()` prints the command
this way.

The masked line has 64 KB at most. Each parameter goes into it whole or not at
all. If a parameter does not fit, the line ends in one `<...>`, for that
parameter and for all the parameters after it. Thus a cut never shows a part
of a credential that the masking by names no longer finds. Also, the
`value=` of a write-attr never shows when its `attribute=` did not fit. A line
that a peer writes, such as the `cmd2agent` of a client, can pass 64 KB with
values of 1 KB or less. The cap logs nothing. Up to 7.31.29 the line kept the
bytes that fitted, and each parameter past 64 KB logged two ERRORs with a
stack. The `cmd` of a `help` gets a header as long as its masked line, and a
search word gets a header as long as the word. Up to 7.31.29 a `cmd` of more
than 4 KB logged an ERROR with a stack for each `=` under the header, and a
search word over 64 KB logged one ERROR. The `level` of a `help` line is read
once for the line, and the masking stops when the line is full. Up to 7.31.29
each `cmd=` of the line read the whole line again: a `help` of a 240 KB line
with 40000 `cmd=` took 37 s of the yuno, and now it takes 8 ms.

```C
char *command_mask_secret_line(
    hgobj gobj,
    const char *command     // "name [parameters]"
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj whose command table describes the command. |
| `command` | `const char *` | The command line. |

**Returns**

A `gbmem` string, to `GBMEM_FREE`: the line as it was parsed (quotes and
blanks are not kept).

**Example**

```C
char *line = command_mask_secret_line(gobj, "set-email-user username=bob password=hunter2");
gobj_trace_msg(gobj, "cmd: %s", line);  // "set-email-user username=bob password=********"
GBMEM_FREE(line)

line = command_mask_secret_line(gobj,   // "password" is SDF_REQUIRED|SDF_SECRET, "note" a parameter
    "set-password-pos 'q=hunter2' note=visible"
);                                      // "set-password-pos ******** note=visible"

line = command_mask_secret_line(gobj,   // a key that is no parameter of a command with a secret
    "set-password-pos 'q=hunter2' aHVudGVyMg=="
);                                      // "set-password-pos ******** <...>"

line = command_mask_secret_line(gobj,   // "user" required, "password" optional SDF_SECRET:
    "opt aHVudGVyMg== user=bob"         // a word the parser refuses in the place of "user"
);                                      // "opt <...> user=bob"

line = command_mask_secret_line(NULL,   // no table: by names only
    "set-user-pwd username=bob aHVudGVyMg=="
);                                      // "set-user-pwd username=bob <...>"

line = command_mask_secret_line(gobj,   // a whole line in quotes is one word: no command name
    "'login bob hunter2' note=x"
);                                      // "<...> note=x"

line = command_mask_secret_line(gobj,   // the cmd of help is a command line ("pin" SDF_SECRET)
    "help cmd=\"login bob hunter2\""
);                                      // "help cmd='login bob ********'"

line = command_mask_secret_line(yuno,   // masked with the table of the gobj where help
    "help cmd='create-config id=x content64=QUJD' level=2"  // finds it: a child (C_AGENT)
);                                      // "help cmd='create-config id=x content64=********' level=2"

line = command_mask_secret_line(agent,  // a value of 46 MB of base64
    "install-binary id=emailsender content64=f0VMRgIBAQAAAA..."
);                                      // "install-binary id=emailsender content64=<45984395 bytes>"

line = command_mask_secret_line(NULL,   // 70 parameters of 1000 bytes: past 64 KB
    "command-agent agent_id=node-1 f0=xxx... f1=xxx... ... f69=xxx..."
);                                      // "command-agent agent_id=node-1 f0=xxx... ... f64=xxx... <...>"

line = command_mask_secret_line(agent,  // command-yuno is SDF_WILD_CMD
    "command-yuno id=x command=\"set-user-pwd password=hunter2\""
);                                      // "command-yuno id=x command='set-user-pwd password=********'"
```

The errors the parser answers for a malformed line mask what they echo. The
extra text of a line is NOT repeated when the line carries a secret: a secret
parameter given on it (`SDF_SECRET`, or a secret's name), or anything
[`mask_secrets_inline()`](#mask_secrets_inline) masks in it -- a secret
`name=value`, the `value=` of a write-attr whose `attribute=` names a secret, a
JWT, a `Bearer` token. A secret written with blanks leaves the rest of it as
extra text: `set-password password=correct horse battery` and
`set-password-pos correct horse battery` (a required `SDF_SECRET` parameter
given without its key: it takes `correct`) are refused with *"command
'set-password' with extra parameters: '<...>'"*, and so is `write-attr
gobj_name=x attribute=password value=correct horse battery`, whose `value` is
no secret parameter of its own. Nor is it repeated when the COMMAND has a
secret parameter, required or optional, or is a `SDF_WILD_CMD` command (its
free keys go to a table the parser does not know): the extra text can be a
secret given without its key (after a `key=value` the line is read as
`key=value` only, so the word is left over). The answer still says that
there are extra parameters, as `'<...>'`:

| Command and line | Answer |
|---|---|
| `login` (`pin` required, `SDF_SECRET`): `login user=bob hunter2` | *"command 'login' with extra parameters: '<...>'"* |
| `set-user-pwd` (`password` optional, `SDF_SECRET`): `set-user-pwd username=bob hunter2` | *"command 'set-user-pwd' with extra parameters: '<...>'"* |
| `command-yuno` (`SDF_WILD_CMD`): `command-yuno id=x login bob hunter2` | *"command 'command-yuno' with extra parameters: '<...>'"* |
| `list-yunos` (no secret): `list-yunos foo` | *"command 'list-yunos' with extra parameters: 'foo'"* |

The same text is what the `ev_kw` trace shows. Up to 7.30.26 the first
answered `'hunter2'` and the second and third still did (an optional secret
and a wild command were echoed), in the answer and in the trace. Else the
extra text is echoed, its secrets masked, as `list-yunos foo` shows. Up to
7.25.21 the positional one showed `'horse battery'`, and up to 7.26.9 the
write-attr one did.

**An unknown option of a command with a secret parameter is not named.** A
word left over that ends in `=` is read as a `key=value`: a password in base64
(`aHVudGVyMg==`) is the key `aHVudGVyMg` with the value `=`, and `hunter2=` is
the key `hunter2`. When the command has a secret parameter (`SDF_SECRET`, or a
secret's name), required or optional, a key that is no parameter of the command
is shown as `<...>`: in the answer *"has no option"*, in the answer *"value
with no closing quote"* (that one for a `SDF_WILD_CMD` command too), in the
`commands` trace and in [`command_mask_secret_line()`](#command_mask_secret_line).
A command without secrets still names it. The free keys of a `SDF_WILD_CMD`
command are not options it refuses, and its trace still shows them.

| Command and line | Answer | `command_mask_secret_line()` |
|---|---|---|
| `set-user-pwd` (`password` optional, `SDF_SECRET`): `set-user-pwd username=bob aHVudGVyMg==` | *"'set-user-pwd' command has no option '<...>'"* | `set-user-pwd username=bob <...>` |
| `set-user-pwd`: `set-user-pwd username=bob hunter2='x` | *"command 'set-user-pwd', parameter '<...>': value with no closing quote"* | `set-user-pwd username=bob <...>` |
| `list-yunos` (no secret): `list-yunos zzz=1` | *"'list-yunos' command has no option 'zzz'"* | `list-yunos zzz=1` |

Up to 7.30.26 the first two answered `'aHVudGVyMg'` and `'hunter2'`, and the
mask of the line showed `aHVudGVyMg==`.

What the masking takes includes, since 7.27.0, a `name: value` of a secret's
name and the credential after `Basic`, so these lines are refused without
their credential too (up to 7.26.9 each was repeated whole):

| Line | Answer |
|---|---|
| `help Authorization: Basic dXNlcjpwYXNz` | *"... 'help' with extra parameters: '<...>'"* |
| `help "password": hunter2` | *"... 'help' with extra parameters: '<...>'"* |
| `help eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ4In0.c2ln=1` | *"... 'help' command has no option '********'"* |
| `help eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ4In0.c2ln='x` | *"... parameter '********': value with no closing quote"* |
| `password=hunter2 user=x` | *"... command not available: 'password=********'. Try 'help' command."* |

A key that is not a parameter, and the first word that names no command, are
the caller's words: they are echoed as `mask_secrets_inline()` shows them (a
JWT written as a key was repeated in clear). A first word with a blank, a
quote or a backslash is no name and is not echoed: `'login bob hunter2' note=x`
answers *"command not available: '<...>'"*, and so does `help` for a `cmd`
whose first word is such a word.

That masking holds because a required secret is always the LAST required
parameter: [`gclass_create()`](#gclass_create) refuses a command table where
a required secret (`SDF_SECRET`, or a secret's name) is followed by another
required parameter. In such a table, a secret written with blanks spills into the
next one: `login correct horse battery` gives `correct` to the secret,
`horse` to the next parameter (shown in the traces and its errors), and
echoes `battery`. Declare a second required parameter BEFORE the secret, or
make it optional:

```C
PRIVATE sdata_desc_t pm_login[] = {
/*-PM----type-----------name------------flag------------------------default-description--*/
SDATAPM (DTP_STRING,    "user",         SDF_REQUIRED,               0,      "User"),
SDATAPM (DTP_STRING,    "password",     SDF_REQUIRED|SDF_SECRET,    0,      "Password, the last required one"),
SDATAPM (DTP_STRING,    "note",         0,                          "",     "Optional, after it"),
SDATA_END()
};
```

A value opened with a quote and never closed (`password='abc`) refuses the
command: *"command 'set-password', parameter 'password': value with no
closing quote"*. Up to 7.25.20 the parameter was dropped and the command ran
without it, with no log.

---

(search_command_desc)=
## [`search_command_desc()`](https://github.com/artgins/yunetas/blob/7.34.15/kernel/c/gobj-c/src/command_parser.c#L1977)

`search_command_desc()` searches for a command descriptor starting in the given GObj and optionally descending into related GObjs depending on the `level` parameter. It first checks the GObj's own command table, then searches deeper if the command is not found locally.

```C
const sdata_desc_t *search_command_desc(
    hgobj gobj,
    const char *command,
    int level,
    hgobj *gobj_found
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance whose command table is searched first. |
| `command` | `const char *` | The command string to search for (first word is used as the command name). |
| `level` | `int` | Search depth: `0` searches only the GObj itself, `1` also searches bottom GObjs (the chain of `gobj_bottom_gobj()`), `2` also searches all direct children. |
| `gobj_found` | `hgobj *` | Output parameter. If not `NULL`, set to the GObj where the command was found, or `NULL` if not found. |

**Returns**

A pointer to the matching `sdata_desc_t` command descriptor, or `NULL` if the command is not found at any searched level.

**Notes**

Reads the first word of `command` once, as [`command_get_cmd_desc()`](#command_get_cmd_desc)
does, and looks it up in each GObj's command table the same way (up to 7.30.26
it read the word twice, so `help cmd="'login bob x'"` found `login`).

---

