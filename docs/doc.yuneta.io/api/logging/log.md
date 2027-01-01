# Log

Structured logging API. Every log call emits a JSON record with severity, gobj context, and user-supplied key/value pairs. Handlers (UDP, rotatory file, stdout…) are registered separately and receive a copy of each record.

**A log call leaves `errno` as it found it.** `gobj_log_*()` and the trace functions that write through `_log_bf()` save `errno` on entry and put it back before they return. So a function can log its failure, answer `-1`, and leave the cause in `errno` for its caller, which logs `strerror(errno)` in turn and names the same cause:

```C
if(mkrdir(path, xpermission) < 0) {
    // mkrdir() logged "newdir() FAILED" with errno 28; errno is still ENOSPC here
    gobj_log_critical(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "Cannot create subdir. mkrdir() FAILED",
        "errno",        "%d", errno,
        "serrno",       "%s", strerror(errno),     // "No space left on device"
        NULL
    );
    return -1;
}
```

Up to 7.25.4, the handlers of a log (a `write()`, the json dump) sometimes changed `errno`. The caller's log then named another cause, or *"Success"*: `tranger2_create_topic()`'s *"Cannot create TimeRanger subdir. mkrdir() FAILED"* always said errno 0.

Source code:

- [`gobj.h`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.h)
- [`gobj.c`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/gobj.c)

(glog_end)=
## [`glog_end()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L238)

The `glog_end()` function deinitializes the logging system, freeing allocated resources and unregistering log handlers.

```C
void glog_end(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

This function does not return a value.

**Notes**

This function must generally not be called, as the logging system consumes minimal memory and must remain available throughout the program's execution.

---

(glog_init)=
## [`glog_init()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L202)

`glog_init()` initializes the global logging system, setting up default log handlers and registering built-in log handler types.

```C
void glog_init(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

This function does not return a value.

**Notes**

This function makes sure that the logging system is initialized only once. It registers built-in log handlers such as `stdout`, `file`, and `udp`.

---

(gobj_get_log_data)=
## [`gobj_get_log_data()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L636)

Retrieves a JSON object containing log statistics, including counts of different log levels such as debug, info, warning, error, critical, and alert.

```C
json_t *gobj_get_log_data(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

A JSON object containing log statistics with keys: 'debug', 'info', 'warning', 'error', 'critical', and 'alert', each holding the respective count.

**Notes**

The returned JSON object must be managed by the caller. This makes sure of proper memory deallocation when no longer needed.

---

(gobj_get_log_priority_name)=
## [`gobj_get_log_priority_name()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L625)

Retrieves the string representation of a log priority level based on its integer value.

```C
const char *gobj_get_log_priority_name(int priority);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `priority` | `int` | The log priority level, expected to be within predefined system log levels. |

**Returns**

A string representing the name of the log priority level. If the priority is out of range, an empty string is returned.

**Notes**

The function maps integer priority levels to predefined log level names such as `LOG_ERR`, `LOG_WARNING`, and `LOG_DEBUG`.

---

(gobj_info_msg)=
## `gobj_info_msg()`

`gobj_info_msg()` logs an informational message with a formatted string and optional arguments.

```C
void gobj_info_msg(
    hgobj gobj,
    const char *fmt,
    ... ) JANSSON_ATTRS((format(printf, 2, 3))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The object generating the log message. |
| `fmt` | `const char *` | The format string for the log message. |
| `...` | `variadic` | Additional arguments for the format string. |

**Returns**

This function does not return a value.

**Notes**

The log message is formatted using `vsnprintf()` and logged with priority `LOG_INFO`.

---

(gobj_log_add_handler)=
## [`gobj_log_add_handler()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L323)

Registers a new log handler with the specified name, type, options, and handler object. The function makes sure that the handler name is unique and associates it with a registered handler type.

```C
int gobj_log_add_handler(
    const char *handler_name,
    const char *handler_type,
    log_handler_opt_t handler_options,
    void *h
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `handler_name` | `const char *` | The unique name of the log handler to be added. |
| `handler_type` | `const char *` | The type of the log handler, which must be previously registered. |
| `handler_options` | `log_handler_opt_t` | Bitmask of options that configure the behavior of the log handler. |
| `h` | `void *` | A pointer to the handler-specific data structure. |

**Returns**

Returns 0 on success, or -1 if the handler name already exists or the handler type is not found.

**Notes**

The function checks if the handler name is already registered and makes sure that the handler type exists before adding the handler. If the handler type is not found, the function returns an error.

---

(gobj_log_alert)=
## [`gobj_log_alert()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L535)

Logs an alert message with priority `LOG_ALERT`. The message is formatted using a variable argument list and processed by the logging system.

```C
void gobj_log_alert(
    hgobj gobj,
    log_opt_t opt,
    ...
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The object generating the log message. |
| `opt` | `log_opt_t` | Logging options that control behavior such as stack tracing or process termination. |
| `...` | `variadic` | Format string followed by arguments for message formatting. |

**Returns**

This function does not return a value.

**Notes**

The function increments the global alert log counter and processes the message through registered log handlers. If `LOG_OPT_TRACE_STACK` is set, a stack trace is included in the log output.

---

(gobj_log_clear_counters)=
## [`gobj_log_clear_counters()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L651)

Resets all internal log counters, including debug, info, warning, error, critical, and alert counts.

```C
void gobj_log_clear_counters(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

This function does not return a value.

**Notes**

This function is useful for resetting log statistics before starting a new monitoring session.

---

(gobj_log_critical)=
## [`gobj_log_critical()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L550)

Logs a critical message with the specified format and arguments. The message is processed by registered log handlers.

```C
void gobj_log_critical(
    hgobj gobj,
    log_opt_t opt,
    ...
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The object generating the log message. Can be NULL. |
| `opt` | `log_opt_t` | Logging options that control behavior such as stack tracing or process termination. |
| `...` | `variadic` | Format string followed by arguments, similar to printf. |

**Returns**

None.

**Notes**

Critical logs indicate severe conditions that require immediate attention. The function internally calls `_log_jnbf()` to process the log message.

---

(gobj_log_debug)=
## [`gobj_log_debug()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L610)

Logs a debug message with a specified priority and options. `gobj_log_debug()` formats the message using variadic arguments and sends it to registered log handlers.

```C
void gobj_log_debug(
    hgobj gobj,
    log_opt_t opt,
    ...
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance associated with the log message. |
| `opt` | `log_opt_t` | Logging options that control behavior such as stack tracing or exit conditions. |
| `...` | `variadic` | Format string followed by arguments for message formatting. |

**Returns**

This function does not return a value.

**Notes**

The function internally calls `_log_jnbf()` to process and dispatch the log message. It increments the global debug log counter.

---

(gobj_log_del_handler)=
## [`gobj_log_del_handler()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L386)

Removes a registered log handler by its name. If the handler name is empty, all handlers are removed.

```C
int gobj_log_del_handler(
    const char *handler_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `handler_name` | `const char *` | The name of the log handler to remove. If empty, all handlers are removed. |

**Returns**

Returns 0 if the handler was successfully removed, or -1 if the handler was not found.

**Notes**

If a handler is removed, its associated resources are freed, and if it has a close function, it is called.

---

(gobj_log_error)=
## [`gobj_log_error()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L565)

The function `gobj_log_error()` logs an error message with a specified priority level and optional formatting arguments.

```C
void gobj_log_error(
    hgobj gobj,
    log_opt_t opt,
    ...
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance associated with the log entry. |
| `opt` | `log_opt_t` | Logging options that control behavior such as stack tracing or process termination. |
| `...` | `variadic` | A variadic list of arguments for formatted message output. |

**Returns**

This function does not return a value.

**Notes**

The function increments the global error count and formats the log message before passing it to the logging system. It supports optional stack tracing and process termination based on the `opt` parameter.

**The arguments: key, format, value.** After `opt` come triples ended by `NULL`: a key, a format, and the argument(s) of the format. Each format is read for its **conversion**, and a value is meant to be ONE conversion: text around it is not logged (`"prefix %s"` logs only the string). The same rules apply to every `gobj_log_*()` function:

| Format | Logs | Since |
|---|---|---|
| `%s`, `%.64s`, `%.*s` | a string. The precision caps it (a peer's value, a dump), and a cap never cuts a UTF-8 character: it ends before the character that does not fit ([`utf8_prefix_len()`](<#utf8_prefix_len>)) | precision: SDK 7.26.9. Whole characters: 7.27.0 |
| `%d`, `%ld`, `%lld`, `%zd`, `%jd`, `%hd`, `%hhd` | a signed integer of that size | `z`, `j`, `t`, `h`, `hh`: SDK 7.26.9 |
| `%u`, `%lu`, `%llu`, `%zu`, `%x`, `%o` | an unsigned integer of that size, as a json number (in decimal: `%x` and `%o` do not change the base). One above `LLONG_MAX` is logged as text | SDK 7.26.9 |
| `%f`, `%g`, `%Lf` | a real number. A NaN or an infinite is not a json number: it is logged as text, `"nan"`, `"inf"`, `"-inf"` (`"v", "%f", 0.0/0.0` logs `"v": "nan"`) | as text: after SDK 7.33.0 (before, the bare `nan` made the record one that no json parser reads) |
| `%p` | a pointer | |
| `%j` | a `json_t *`, as compact json | |
| no conversion (`"100%"`, `"%%"`) | the text itself, `%%` as `%`. Nothing is consumed. `"50% done"` is NOT one: `"% d"` is a conversion, for `printf` too | SDK 7.26.9 |
| `%m` | `strerror(errno)`, as glibc's `%m`: no argument is consumed. `errno` is the one the caller had when it called the log function. A precision is ignored (`%.3m` logs the whole message, but glibc cuts it) | SDK 7.27.0 |
| a conversion the logger does not know (`%C`, `%b`, `%n`) | the format's text. One argument is consumed, so the keys after it stay aligned | |
| a positional argument or a non-standard size (`%1$s`, `%qd`, `%I64d`) | the format's text, and one argument consumed, like a conversion the logger does not know: write `%s`, `%lld`. SDK 7.26.8 logged their value (what crashed it were the forms with `*` and `%j…`) | SDK 7.26.9 |

Before SDK 7.26.9 the precision was ignored (every capped value was logged whole), a `size_t` was read as an `int` (`5000000000` logged `705032704`) and an `unsigned long long` as a `long long` (`ULLONG_MAX` logged `-1`), `%jd` was read as the json conversion, and a `%` with no conversion consumed an argument that was not there, losing every key after it.

```C
gobj_log_error(gobj, 0,
    "function",     "%s", __FUNCTION__,
    "msgset",       "%s", MSGSET_PROTOCOL,
    "msg",          "%s", "frame too long",
    "len",          "%zu", len,             // a size_t
    "head",         "%.64s", peer_bytes,    // at most 64 bytes of the peer's data
    "frame",        "%j", jn_frame,         // a json_t *
    "errno",        "%m",                   // strerror(errno), no argument
    NULL
);
```

---

(gobj_log_exist_handler)=
## [`gobj_log_exist_handler()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L298)

Checks if a log handler with the specified name exists in the system.

```C
BOOL gobj_log_exist_handler(
    const char *handler_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `handler_name` | `const char *` | The name of the log handler to check. |

**Returns**

Returns `TRUE` if the log handler exists, otherwise returns `FALSE`.

**Notes**

If `handler_name` is empty or `NULL`, the function returns `FALSE`.
This function makes sure that the logging system is initialized before performing the check.

---

(gobj_log_info)=
## [`gobj_log_info()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L595)

Logs an informational message with optional formatting and arguments. The message is processed and sent to registered log handlers.

```C
void gobj_log_info(
    hgobj gobj,
    log_opt_t opt,
    ...
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance associated with the log message. |
| `opt` | `log_opt_t` | Logging options that control additional behavior such as stack tracing or exit conditions. |
| `...` | `variadic` | Format string followed by optional arguments, similar to printf. |

**Returns**

This function does not return a value.

**Notes**

The function formats the message and sends it to all registered log handlers that accept informational messages. It uses `_log_jnbf()` internally to process the log entry.

---

(gobj_log_last_message)=
## [`gobj_log_last_message()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L682)

Retrieves the last logged message recorded by the logging system.

```C
const char *gobj_log_last_message(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

A pointer to a string containing the last logged message. The returned string is managed internally and must not be modified or freed by the caller.

**Notes**

Auto-populated only by `gobj_log_*()` entries whose priority is `LOG_ERR` or higher (`LOG_ERR`, `LOG_CRIT`, `LOG_ALERT`, `LOG_EMERG`). `gobj_log_info` / `gobj_log_warning` / `gobj_log_debug` do **not** touch the buffer — if you want an info-level failure to be surfaced via `gobj_log_last_message()`, call [`gobj_log_set_last_message()`](#gobj_log_set_last_message) explicitly.

The buffer is **reset to `""` at the entry of `command_parser()`**, so inside a command dispatch the result reflects only logs that ran during this command — never an unrelated strerror left behind by an earlier flow (a previous TCP disconnect, a parallel handler, …). Callers that pipe this value into a response comment (`json_string(gobj_log_last_message())`) can rely on that scope.

---

(gobj_log_list_handlers)=
## [`gobj_log_list_handlers()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L428)

Retrieves a list of registered log handlers, returning a JSON array with details about each handler.

```C
json_t *gobj_log_list_handlers(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

A JSON array containing dictionaries with details about each registered log handler. Each dictionary includes 'handler_name', 'handler_type', and 'handler_options'.

**Notes**

The returned JSON array must be managed by the caller to avoid memory leaks.

---

(gobj_log_register_handler)=
## [`gobj_log_register_handler()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L261)

Registers a new log handler by specifying its type and associated functions for logging and formatting messages.

```C
int gobj_log_register_handler(
    const char *handler_type,
    loghandler_close_fn_t close_fn,
    loghandler_write_fn_t write_fn,
    loghandler_fwrite_fn_t fwrite_fn
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `handler_type` | `const char *` | The name of the log handler type to be registered. It has 16 bytes at most. |
| `close_fn` | `loghandler_close_fn_t` | Function pointer for closing the log handler, or NULL if not applicable. |
| `write_fn` | `loghandler_write_fn_t` | Function pointer for writing log messages. |
| `fwrite_fn` | `loghandler_fwrite_fn_t` | Function pointer for formatted writing of log messages. |

**Returns**

Returns 0 on success, or -1 if the maximum number of log handler types was reached, or if the name is empty or too long. Since 7.45.0 the function prints the cause.

**Notes**

This function allows the registration of custom log handlers, which can be later used with [`gobj_log_add_handler()`](#gobj_log_add_handler).

---

(gobj_log_set_global_handler_option)=
## [`gobj_log_set_global_handler_option()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L468)

Sets or clears a global log handler option in the logging system.

```C
int gobj_log_set_global_handler_option(
    log_handler_opt_t log_handler_opt,
    BOOL              set
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `log_handler_opt` | `log_handler_opt_t` | The log handler option to be modified. |
| `set` | `BOOL` | If `TRUE`, the option is enabled. If `FALSE`, the option is disabled. |

**Returns**

Returns `0` on success.

**Notes**

This function modifies global logging behavior by enabling or disabling specific log handler options.

---

(gobj_log_set_last_message)=
## `gobj_log_set_last_message()`

Sets the last log message for retrieval using [`gobj_log_last_message()`](#gobj_log_last_message).

```C
void gobj_log_set_last_message(
    const char *msg,
    ...) JANSSON_ATTRS((format(printf, 1, 2))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `msg` | `const char *` | The format string for the log message. |
| `...` | `variadic` | Additional arguments for the format string. |

**Returns**

This function does not return a value.

**Notes**

The stored message can be retrieved using [`gobj_log_last_message()`](#gobj_log_last_message).

Use this to surface an info-level failure cause to a caller that builds its response comment from `gobj_log_last_message()`. The auto-populator only fires for `LOG_ERR`-or-higher entries, so `gobj_log_info("Snap not found")` does **not** update the buffer on its own — call `gobj_log_set_last_message("%s", "Snap not found: ...")` alongside the info log if the caller needs the text.

---

(gobj_log_warning)=
## [`gobj_log_warning()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L580)

Logs a warning message with the specified format and arguments. The function increments the internal warning counter and processes the log message through registered handlers.

```C
void gobj_log_warning(
    hgobj gobj,
    log_opt_t opt,
    ...
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The object generating the log message. Can be NULL if not associated with a specific object. |
| `opt` | `log_opt_t` | Logging options that control additional behavior such as stack tracing or process termination. |
| `...` | `variadic` | Format string followed by arguments, similar to printf, specifying the log message. |

**Returns**

This function does not return a value.

**Notes**

The function checks if logging is initialized before proceeding. If logging is already in progress, it prevents recursive calls. The log message is processed by registered handlers, and if configured, a backtrace can be printed.

---

(gobj_trace_dump)=
## `gobj_trace_dump()`

The `gobj_trace_dump()` function logs a hex dump of a given buffer with an associated formatted message.

```C
void gobj_trace_dump(
    hgobj gobj,
    const char *bf,
    size_t len,
    const char *fmt,
    ... ) JANSSON_ATTRS((format(printf, 4, 5))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance associated with the trace log. |
| `bf` | `const char *` | Pointer to the buffer containing the data to be dumped. |
| `len` | `size_t` | The length of the buffer in bytes. |
| `fmt` | `const char *` | A format string for the log message. |
| `...` | `variadic` | Additional arguments for the format string. |

**Returns**

This function does not return a value.

**Notes**

The `gobj_trace_dump()` function is useful for debugging by providing a hex dump of a buffer. It formats the message using the provided format string and arguments before logging the output.

The bytes are dumped with the credentials that can be told in them written as
`*`, the length kept ([`mask_secrets_in_text()`](#mask_secrets_in_text)): an
HTTP `Cookie:` or `Authorization:` header value, a secret `name=value`, a json
`"token": ...`. `"masked": N` says how many bytes. Up to 7.25.20, they were dumped as they came.

---

(gobj_trace_json)=
## `gobj_trace_json()`

Logs a JSON object with an associated message for debugging purposes. The function formats the log entry with metadata such as timestamp, gobj attributes, and system memory usage.

```C
void gobj_trace_json(
    hgobj gobj,
    json_t *jn,
    const char *fmt,
    ... ) JANSSON_ATTRS((format(printf, 3, 4))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj instance associated with the log entry. |
| `jn` | `json_t *` | The JSON object to be logged. This parameter is not owned by the function. |
| `fmt` | `const char *` | A format string for the log message. |
| `...` | `variadic` | Additional arguments for formatting the log message. |

**Returns**

This function does not return a value.

**Notes**

If the gobj has the `TRACE_GBUFFERS` trace level enabled, the function will also log the contents of the associated [`gbuffer_t`](#gbuffer_t) -- as `"<N bytes hidden>"` when it is secret ([`gbuffer_set_secret()`](#gbuffer_set_secret)), and else with its credentials masked: a json one by [`json_mask_secrets()`](#json_mask_secrets), bytes by [`mask_secrets_in_text()`](#mask_secrets_in_text). Up to 7.25.20 a gbuffer that parsed as json was printed as it was.

---

(gobj_trace_json_masked)=
## `gobj_trace_json_masked()`

[`gobj_trace_json()`](#gobj_trace_json) of a json that can hold a
credential: what [`json_mask_secrets()`](#json_mask_secrets) masks is shown
`"********"`. It masks keys with a secret's name at any depth, whatever the json type
of the value. It also masks the `value` of a write-attr of a secret, and a `name=value` secret
inside a string. The kernel dumps with it every kw it prints on an error or
a trace: the `kw_get_*()` errors (*"path MUST BE a json str"*, *"path NOT
FOUND"*...), the `machine` trace with `ev_kw` (the kw of an event sent,
executed and published), the authz trace, *"No subscription found"*,
*"Publish event WITHOUT subscribers"* and the `ievents` traces. Up to 7.25.20
they printed the kw as it was, credentials with it. The kw is not changed.
With the `gbuffers` trace the `gbuffer` of the kw is dumped too, as
[`gobj_trace_json()`](#gobj_trace_json) does it.

```C
void gobj_trace_json_masked(
    hgobj gobj,
    json_t *jn,     // not owned
    const char *fmt,
    ... ) JANSSON_ATTRS((format(printf, 3, 4))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj instance associated with the log entry. |
| `jn` | `json_t *` | The JSON to be logged. Not owned, not modified. |
| `fmt` | `const char *` | A format string for the log message. |
| `...` | `variadic` | Additional arguments for formatting the log message. |

**Returns**

This function does not return a value.

**Example**

```C
json_t *kw = json_pack("{s:s, s:s}", "username", "bob", "password", "hunter2");
gobj_trace_json_masked(gobj, kw, "kw received");
// {"username": "bob", "password": "********"}
```

---

(gobj_trace_msg)=
## `gobj_trace_msg()`

Logs a debug-level message with formatted text. The function formats the message using `printf`-style arguments and logs it with priority `LOG_DEBUG`.

```C
void gobj_trace_msg(
    hgobj gobj,
    const char *fmt,
    ... ) JANSSON_ATTRS((format(printf, 2, 3))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance associated with the log message. |
| `fmt` | `const char *` | The format string, similar to `printf`. |
| `...` | `variadic` | Additional arguments for the format string. |

**Returns**

This function does not return a value.

**Notes**

Internally, [`trace_vjson()`](#trace_vjson) is used to format and log the message.

---

(print_backtrace)=
## [`print_backtrace()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L804)

The `print_backtrace()` function prints a backtrace of the current execution stack using the configured backtrace function.

```C
void print_backtrace(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

This function does not return a value.

**Notes**

The function relies on the `show_backtrace_fn` callback function to perform the actual backtrace printing. If `show_backtrace_fn` is not set, no backtrace will be printed.

---

(print_error)=
## `print_error()`

The `print_error()` function prints an error message to stdout and syslog, and optionally exits or aborts the program based on the specified flag.

```C
void print_error(
    pe_flag_t quit,
    const char *fmt,
    ... ) JANSSON_ATTRS((format(printf, 2, 3))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `quit` | `pe_flag_t` | Determines the behavior after printing the error message. Possible values: `PEF_CONTINUE` (continue execution), `PEF_EXIT` (exit with -1), `PEF_ABORT` (abort execution), or `PEF_SYSLOG` (log to syslog). |
| `fmt` | `const char *` | The format string for the error message, similar to `printf()`. |
| `...` | `variadic arguments` | Additional arguments corresponding to the format specifiers in `fmt`. |

**Returns**

This function does not return a value.

**Notes**

If `quit` is set to `PEF_ABORT`, the function will call `abort()`. If `quit` is set to `PEF_EXIT`, the function will call `exit(-1)`. The function also logs the error message to syslog on Linux systems.

---

(set_show_backtrace_fn)=
## [`set_show_backtrace_fn()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L776)

Sets the function pointer for handling backtrace display. The provided function will be used to print backtrace information when logging errors or critical messages.

```C
void set_show_backtrace_fn(
    show_backtrace_fn_t show_backtrace_fn
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `show_backtrace_fn` | `show_backtrace_fn_t` | Function pointer to the backtrace display handler. |

**Returns**

This function does not return a value.

**Notes**

If `show_backtrace_fn` is set to `NULL`, backtrace logging will be disabled.

---

(stdout_fwrite)=
## [`stdout_fwrite()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L743)

`stdout_fwrite()` writes a formatted message to the standard output stream using a specified priority level.

```C
int stdout_fwrite(
    void* v,
    int priority,
    const char* format,
    ...
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `v` | `void *` | Unused parameter, included for compatibility with log handler function signatures. |
| `priority` | `int` | The priority level of the log message, determining its severity. |
| `format` | `const char *` | The format string specifying how subsequent arguments are formatted. |
| `...` | `variadic` | Additional arguments corresponding to the format specifiers in `format`. |

**Returns**

Returns `0` on success.

**Notes**

This function formats the message using `vsnprintf()` and writes it to `stdout`. It applies ANSI color codes based on the priority level.

---

(stdout_write)=
## [`stdout_write()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L701)

`stdout_write()` writes a log message to the standard output with a priority label.

```C
int stdout_write(
    void   *v,
    int     priority,
    const char *bf,
    size_t  len
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `v` | `void *` | Unused parameter, included for compatibility with log handler function signatures. |
| `priority` | `int` | Log priority level, determining the severity of the message. |
| `bf` | `const char *` | Pointer to the log message string. |
| `len` | `size_t` | Length of the log message string. |

**Returns**

Returns 0 on success, or -1 if the input parameters are invalid.

**Notes**

The function applies ANSI color codes to differentiate log levels visually.

---

(trace_msg0)=
## `trace_msg0()`

The `trace_msg0()` function logs a debug message with a formatted string.

```C
int trace_msg0(
    const char *fmt,
    ...) JANSSON_ATTRS((format(printf, 1, 2))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `fmt` | `const char *` | The format string, similar to `printf()`. |
| `...` | `variadic` | Additional arguments corresponding to the format specifiers in `fmt`. |

**Returns**

Returns 0 after logging the message.

**Notes**

This function formats the message using `vsnprintf()` and logs it with a debug priority.

---

(trace_vjson)=
## [`trace_vjson()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L1232)

Logs a JSON-formatted message with optional structured data, using a specified priority level.

```C
void trace_vjson(
    hgobj gobj,
    int priority,
    json_t *jn_data,
    const char *msgset,
    const char *fmt,
    va_list ap
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance associated with the log message. |
| `priority` | `int` | The priority level of the log message, typically using syslog priority values. |
| `jn_data` | `json_t *` | Optional JSON data to include in the log message. Not owned by the function. |
| `msgset` | `const char *` | A string identifier categorizing the log message. |
| `fmt` | `const char *` | A format string for the log message, similar to printf. |
| `ap` | `va_list` | A variable argument list containing values to format into the log message. |

**Returns**

This function does not return a value.

**Notes**

The function formats the log message as JSON, including metadata such as timestamps and system information. It is used internally by logging functions like [`gobj_trace_json()`](#gobj_trace_json) and [`gobj_trace_msg()`](#gobj_trace_msg).

---

(_log_bf)=
## [`_log_bf()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L1058)

Dispatches a pre-formatted log buffer to all registered log handlers. This is a low-level function used internally by the logging system.

```C
void _log_bf(
    int priority,
    log_opt_t opt,
    const char *bf,
    size_t len
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `priority` | `int` | The syslog priority level of the message (for example `LOG_ERR`, `LOG_DEBUG`). |
| `opt` | `log_opt_t` | Logging options that control behavior such as stack trace printing or process exit. |
| `bf` | `const char *` | Pointer to the pre-formatted log message buffer. |
| `len` | `size_t` | Length of the log message in bytes. Must be greater than 0. |

**Returns**

This function does not return a value.

**Notes**

If no log handlers are registered, the message is printed to stderr. Each registered handler receives the message unless its priority filter excludes it. If `LOG_OPT_TRACE_STACK` is set in `opt`, or the handler has `LOG_HND_OPT_TRACE_STACK` enabled and the priority is `LOG_ERR` or higher, a backtrace is appended. A handler's write function can return a negative value to stop propagation to subsequent handlers.

---

(gobj_log_clear_log_file)=
## [`gobj_log_clear_log_file()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L664)

Truncates all file-based log handlers, clearing their log file contents.

```C
void gobj_log_clear_log_file(void);
```

**Parameters**

This function takes no parameters.

**Returns**

This function does not return a value.

**Notes**

The function iterates over all registered log handlers and truncates those whose handler type is `"file"`, by calling [`rotatory_truncate()`](#rotatory_truncate) on each. Non-file handlers are unaffected.

---

(set_trace_with_full_name)=
## [`set_trace_with_full_name()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L794)

Sets whether trace log messages include the full name of the GObj instance. Returns the previous setting.

```C
BOOL set_trace_with_full_name(
    BOOL trace_with_full_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `trace_with_full_name` | `BOOL` | If TRUE, the full hierarchical GObj name will be included in trace messages. If FALSE, it will be omitted. |

**Returns**

Returns the previous value of the `trace_with_full_name` setting.

**Notes**

The default value is TRUE. This setting controls whether the `gobj_full_name` field appears in JSON-formatted log output.

---

(set_trace_with_short_name)=
## [`set_trace_with_short_name()`](https://github.com/artgins/yunetas/blob/7.48.0/kernel/c/gobj-c/src/glogger.c#L784)

Sets whether trace log messages include the short name of the GObj instance. Returns the previous setting.

```C
BOOL set_trace_with_short_name(
    BOOL trace_with_short_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `trace_with_short_name` | `BOOL` | If TRUE, the short GObj name will be included in trace messages. If FALSE, it will be omitted. |

**Returns**

Returns the previous value of the `trace_with_short_name` setting.

**Notes**

The default value is FALSE. This setting controls whether the `gobj_short_name` field appears in JSON-formatted log output.

---

