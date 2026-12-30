# Entry Point

Functions for initializing and launching a yuno application.

**Source:** `kernel/c/root-linux/src/entry_point.h`,
`kernel/c/root-linux/src/manage_services.h`,
`kernel/c/root-linux/src/yunetas_register.h`

---

(yuneta_setup)=
## [`yuneta_setup()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/root-linux/src/entry_point.c#L258)

Configures the yuneta runtime: persistent-attribute handlers,
command / stats parsers, authentication / authorization callbacks,
and memory allocator settings. Call **once**, before `yuneta_entry_point()`.

```C
int yuneta_setup(
    const persistent_attrs_t    *persistent_attrs,
    json_function_fn            command_parser,
    json_function_fn            stats_parser,
    authorization_checker_fn    authz_checker,
    authentication_parser_fn    authentication_parser,
    size_t                      mem_max_block,
    size_t                      mem_max_system_memory
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `persistent_attrs` | `const persistent_attrs_t *` | Custom persistent-attribute callbacks (`NULL` uses the built-in `dbsimple` backend). |
| `command_parser` | `json_function_fn` | Custom command parser (`NULL` uses the built-in `command_parser`). |
| `stats_parser` | `json_function_fn` | Custom stats parser (`NULL` uses the built-in `stats_parser`). |
| `authz_checker` | `authorization_checker_fn` | Authorization checker (`NULL` uses the default `C_AUTHZ` monoclass). |
| `authentication_parser` | `authentication_parser_fn` | Authentication parser (`NULL` uses the default `C_AUTHZ` monoclass). |
| `mem_max_block` | `size_t` | Largest memory block, in bytes (`0` uses the default, 16 MiB). |
| `mem_max_system_memory` | `size_t` | Maximum memory of the process, in bytes (`0` uses the default, 64 MiB). |

**Returns**

`0` on success.

**Example**

```C
#define MEM_MAX_BLOCK           (200*1024*1024L)        // 200*M
#define MEM_MAX_SYSTEM_MEMORY   (2*1024*1024*1024L)     // 2*G

yuneta_setup(
    NULL,       // persistent_attrs, default internal dbsimple
    NULL,       // command_parser, default internal command_parser
    NULL,       // stats_parser, default internal stats_parser
    NULL,       // authz_checker, default Monoclass C_AUTHZ
    NULL,       // authentication_parser, default Monoclass C_AUTHZ
    MEM_MAX_BLOCK,
    MEM_MAX_SYSTEM_MEMORY
);
```

:::{note}
Up to 7.36.1 the function took three more parameters, which had no effect:
`use_own_system_memory`, `mem_min_block` and `mem_superblock`. Delete them from
the call, and delete their macros from the `main.c`.
:::

---

(yuneta_entry_point)=
## [`yuneta_entry_point()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/root-linux/src/entry_point.c#L334)

Main entry point for a yuno application. Parses command-line arguments,
loads configuration, sets up the environment, creates the yuno GObj tree,
and runs the event loop.

```C
int yuneta_entry_point(
    int argc, char *argv[],
    const char *APP_NAME,
    const char *APP_VERSION,
    const char *APP_SUPPORT,
    const char *APP_DOC,
    const char *APP_DATETIME,
    const char *fixed_config,
    const char *variable_config,
    int (*register_yuno_and_more)(void),
    void (*cleaning_fn)(void)
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `argc` | `int` | Argument count from `main()`. |
| `argv` | `char *[]` | Argument vector from `main()`. |
| `APP_NAME` | `const char *` | Application / yuno role name. |
| `APP_VERSION` | `const char *` | Application version string. |
| `APP_SUPPORT` | `const char *` | Support e-mail address. |
| `APP_DOC` | `const char *` | Short documentation string. |
| `APP_DATETIME` | `const char *` | Build date/time. |
| `fixed_config` | `const char *` | Fixed configuration (JSON string). |
| `variable_config` | `const char *` | Variable configuration (JSON string). |
| `register_yuno_and_more` | `int (*)(void)` | Callback to register custom GClasses — executed after the environment is ready, but before yuno creation. It answers `0`, or the sum of what its `register_c_*()` answer: a NEGATIVE answer (a gclass refused) stops the yuno -- an ERROR and `exit(-1)`, before it runs, as a refused gclass of the core does (7.27.0+). |
| `cleaning_fn` | `void (*)(void)` | Cleanup callback — executed after all resources are freed. |

**Returns**

Process exit code.

A gclass of the yuno that [`gclass_create()`](#gclass_create) refuses stops
the yuno before it is created: *"register_yuno_and_more() FAILED: a gclass of
the yuno was refused, the yuno exits"*, an ERROR, and `exit(-1)` (7.27.0+). Up
to 7.26.9 the answer was added to the exit code and the yuno RAN: its services
failed later with *"gclass NOT FOUND"*. So `register_yuno_and_more()` hands
back what the registrations answer:

```C
static int register_yuno_and_more(void)
{
    int result = 0;
    result += register_c_my_service();  // 0, or -1: refused, its ERROR logged
    result += register_c_my_child();
    return result;                      // < 0: the yuno exits
}
```

**Command-line options**

Parsed here, so **every yuno accepts them** — the agent, the brokers, your own
citizen yunos, the test binaries:

| Flag | Effect |
|---|---|
| `-S, --start` | Run as a daemon: double fork plus the `ydaemon` watcher that relaunches the yuno on abnormal exit. Without it, the yuno runs in the foreground. |
| `-K, --stop` | Stop the daemon of the same process name and exit. |
| `-f, --config-file=FILE` | Load settings from a JSON config file, or from a JSON list of files merged in order. A pipe is good too: `--config-file=<(jq . my_yuno.json)`. |
| `-p, --print-config` | Print the final merged configuration and exit. |
| `-P, --print-verbose-config` | Print the configuration with every default expanded, and exit. |
| `-r, --print-role` | Print the yuno's identity (role, name, version, tags…) and [how it was built](#yuneta_build_facts), and exit. |
| `-v, --version` | Print the yuno's version and exit. |
| `-V, --yuneta-version` | Print the Yuneta runtime version and exit. |
| `-l, --verbose-log=N` | Override `handler_options` of the **stdout** log handler — the bitmask selecting which *fields* each log line prints. Despite the name this has nothing to do with traces. |
| `-g, --global-trace=LEVEL` | Enable a global trace level from start up. See below. |

:::{note}
**`--global-trace` (since 7.8.2)**

```bash
my_yuno --config-file='[…]' --global-trace=machine
my_yuno --config-file='[…]' --global-trace=machine,create_delete,start_stop
my_yuno --global-trace=list        # print the available levels and exit
```

Repeatable and comma-separated. Levels are applied **after every gclass is
registered and before the first service starts**, so they cover start up
itself. An unknown level exits pointing at `list` instead of being silently
ignored.

This is the only way to trace a yuno that fails *before* it reaches the agent.
The usual `set-global-trace` command travels over the very control channel that
a broken yuno never opens, and `kill -10 <pid>` (SIGUSR1, which cycles the
global trace mask) only helps once the process is already up. Levels set here
compose with the yuno's `trace_levels` config — `set_user_gclass_traces()` only
adds — and the yuno's own `gobj_set_gclass_no_trace()` calls still silence what
they silence.

Deeper treatment, including reading the output:
[Debugging a yuno](../../../../yunos/c/yuno_agent/DEBUGGING.md).
:::

---

(set_auto_kill_time)=
## [`set_auto_kill_time()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/root-linux/src/entry_point.c#L1103)

For testing: kills the yuno after a specified number of seconds.
Only effective when the yuno is **not** running as a daemon.

```C
void set_auto_kill_time(int seconds);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `seconds` | `int` | Timeout in seconds after which the yuno is killed. |

**Returns**

This function does not return a value.

**Notes**

When the time is over, the yuno ends in order and
[`yuneta_entry_point()`](#yuneta_entry_point) returns `-1`, with *"ended by
set_auto_kill_time()"* in the console. So a test that adds that value to its
result fails when it waits for something that does not come. Up to 7.44.5 it
returned `0`:

```C
set_auto_kill_time(20);
result += yuneta_entry_point(
    argc, argv,
    APP_NAME, APP_VERSION, APP_SUPPORT, APP_DOC, APP_DATETIME,
    fixed_config,
    variable_config,
    register_yuno_and_more,
    NULL
);
return test_exit_code(result);
```

---

(yuneta_is_daemon)=
## [`yuneta_is_daemon()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/root-linux/src/entry_point.c#L1111)

`TRUE` when the process was launched with `--start`, that is, it runs as a
daemon under the ydaemon watcher. `FALSE` for a plain foreground process: a
CLI utility, a test, a yuno run by hand. The signal policy depends on it (see
the `SIGTERM` case in `c_yuno.c`).

```C
BOOL yuneta_is_daemon(void);
```

**Returns**

`TRUE` under the watcher, `FALSE` in the foreground.

**Example**

```C
if(!yuneta_is_daemon()) {
    /* run by hand: print to the terminal as well */
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
}
```

---

(yuneta_json_config)=
## [`yuneta_json_config()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/root-linux/src/entry_point.c#L1119)

Returns the currently loaded JSON configuration object.

```C
json_t *yuneta_json_config(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

Pointer to the configuration `json_t` object. The pointer is **not** owned
by the caller — do not modify or free it.

---

(yuneta_build_facts)=
## [`yuneta_build_facts()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/root-linux/src/entry_point.c#L1131)

Returns how this binary was built. `--print-role` and the command `print-role`
of `C_YUNO` show it in the object `build`. Since 7.38.0.

```C
json_t *yuneta_build_facts(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

A new `json_t` object, owned by the caller. It is empty in a binary whose
`CMakeLists.txt` does not include `project.cmake`.

| Field | Meaning |
|---|---|
| `compiler` | The compiler and its version. |
| `build_type` | The CMake build type. |
| `static` | `true` when the binary runs with no shared libraries. |
| `glibc` | The glibc that the binary was built with. |
| `tls` | The TLS backends of the SDK: `openssl`, `mbedtls`. |
| `debug` | The options `CONFIG_DEBUG_*` that the SDK was built with. |
| `sdk_commit`, `sdk_dirty` | The commit of the installed libraries of the SDK. `sdk_dirty` is `true` when its repository had changes with no commit. |
| `project_commit`, `project_dirty` | The same for the repository of the binary. |

**Example**

```C
json_t *jn_build = yuneta_build_facts();
if(kw_get_bool(gobj, jn_build, "project_dirty", 0, 0)) {
    gobj_log_warning(gobj, 0,
        "msgset",       "%s", MSGSET_STARTUP,
        "msg",          "%s", "Built from sources with no commit",
        NULL
    );
}
JSON_DECREF(jn_build)
```

**How the build takes them**

`tools/cmake/build_facts.cmake` takes the facts at the link of each executable.
A project does not change its `CMakeLists.txt`: to include `project.cmake` is
enough. A commit does not link anything again. So a binary that is up to date
keeps the commit of its own link. For a release, build from a clean tree.

A commit is empty when the sources are not in a git repository. The commit of
the SDK is in `outputs/lib/yuneta_sdk_commit.stamp`, which the packages carry.
So a node with no sources of the SDK also gives it to the yunos of its projects.
CMake must be 3.19 or later. An older one logs a warning and gives no facts.

---

(run_services)=
## [`run_services()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/root-linux/src/manage_services.c#L37)

Starts and plays services and the yuno in priority order.
Calls `gobj_start()` on the yuno, starts autostart services,
calls `gobj_play()` on the yuno if autoplay is enabled, and
plays autoplay services.

```C
void run_services(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

This function does not return a value.

---

(stop_services)=
## [`stop_services()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/root-linux/src/manage_services.c#L63)

Pauses and stops services and the yuno in reverse priority order
(priority 9 down to 0).

```C
void stop_services(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

This function does not return a value.

---

(yuno_shutdown)=
## [`yuno_shutdown()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/root-linux/src/manage_services.c#L93)

Stops the yuno by marking it as shutting down and stopping the
event loop.

```C
void yuno_shutdown(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

This function does not return a value.

**Notes**

- Calls [`gobj_set_shutdown()`](#gobj_set_shutdown) followed by
  `yev_loop_reset_running()`.

---

(yunetas_register_c_core)=
## [`yunetas_register_c_core()`](https://github.com/artgins/yunetas/blob/7.44.5/kernel/c/root-linux/src/yunetas_register.c#L52)

Registers all built-in runtime GClasses in one call. This is the
centralized registration point invoked during yuno startup.

```C
int yunetas_register_c_core(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

`0` on success, `-1` when a gclass was refused or when it is called a second
time (an ERROR logged in both cases).

**Notes**

- Internally calls every `register_c_*()` function listed in
  [GClass Registration](registration.md).
- [`yuneta_entry_point()`](#yuneta_entry_point) calls it once, before the
  yuno's `register_yuno_and_more()`. A yuno never calls it: its
  `register_yuno_and_more()` registers its OWN gclasses only.
- A second call registers nothing and returns `-1` with an ERROR that says
  why (*"yunetas_register_c_core() called twice: ..."*). Made from
  `register_yuno_and_more()`, that `-1` stops the yuno before it runs, as a
  refused gclass does. Up to 7.26.9 the second call returned `-1` with no
  log, and the only line was the entry point's, naming no cause.

```C
static int register_yuno_and_more(void)
{
    int result = 0;
    result += register_c_my_service();      // the yuno's own gclasses
    // yunetas_register_c_core();           // NO: the entry point already did
    return result;
}
```
