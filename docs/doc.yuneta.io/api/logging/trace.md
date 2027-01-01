# Trace

Fine-grained trace levels per GClass and per gobj instance. Tracing is free when disabled and writes to the same log pipeline as regular log records when enabled.

Source code:

- [`gobj.h`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.h)
- [`gobj.c`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c)

(gobj_add_trace_filter)=
## [`gobj_add_trace_filter()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13947)

Adds a trace filter to a given gclass. This allows selective tracing based on attribute values.

```C
int gobj_add_trace_filter(
    hgclass gclass,
    const char *attr,
    const char *value
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The gclass to which the trace filter will be applied. |
| `attr` | `const char *` | The attribute name to filter traces on. It must be an attribute of type string (`DTP_STRING`). |
| `value` | `const char *` | The attribute value that must match for tracing to be enabled. |

**Returns**

Returns 0 on success. Returns -1, with an ERROR in the log, if the gclass does not have the attribute or if the attribute is not of type string.

**Notes**

The traces of the gclass come only from the gobjs whose attribute has one of the values of the filter:

```C
// Only the traces of the gobjs of C_TCP connected to this url
gobj_add_trace_filter(gclass_find_by_name(C_TCP), "url", "tcp://127.0.0.1:1991");
```

Since 7.45.0, an attribute of another type is refused: *"only an attribute of type string can filter the traces"*. Before, the function took it. A filter of a number never matched, and a filter of a counter (`rxBytes` of `C_TCP`) stopped the yuno with a SIGSEGV.

---

(gobj_get_deep_tracing)=
## [`gobj_get_deep_tracing()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13752)

Retrieves the current deep tracing level, which determines the verbosity of trace logging.

```C
int gobj_get_deep_tracing(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

Returns an integer representing the deep tracing level. A value of 1 enables tracing while considering `__gobj_trace_no_level__`, and values greater than 1 enable full tracing.

**Notes**

This function is useful for debugging and monitoring purposes. This allows developers to control the depth of trace logging.

---

(gobj_get_gclass_trace_level)=
## [`gobj_get_gclass_trace_level()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13201)

Retrieves the trace levels set for the specified `hgclass`.

```C
json_t *gobj_get_gclass_trace_level(
    hgclass gclass
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The `hgclass` whose trace levels are to be retrieved. |

**Returns**

A JSON array containing the active trace levels for the given `hgclass`.

**Notes**

The returned JSON array must be freed by the caller using `json_decref()`.

---

(gobj_get_gclass_trace_level_list)=
## [`gobj_get_gclass_trace_level_list()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13283)

Retrieves a list of trace levels set for a given `gclass`. If `gclass` is NULL, it returns the trace levels for all registered `gclass` instances.

```C
json_t *gobj_get_gclass_trace_level_list(
    hgclass gclass
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The `gclass` whose trace levels are to be retrieved. If NULL, retrieves trace levels for all `gclass` instances. |

**Returns**

A JSON array containing objects with `gclass` names and their respective trace levels.

**Notes**

The returned JSON array must be freed by the caller using `json_decref()`.

---

(gobj_get_gclass_trace_no_level)=
## [`gobj_get_gclass_trace_no_level()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13231)

Retrieves the trace levels that are explicitly disabled for a given gclass.

```C
json_t *gobj_get_gclass_trace_no_level(
    hgclass gclass
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The gclass whose disabled trace levels are to be retrieved. |

**Returns**

A JSON array containing the names of the disabled trace levels for the specified gclass.

**Notes**

This function returns a list of trace levels that were explicitly disabled for the given gclass. The returned JSON array must be freed by the caller.

---

(gobj_get_gclass_trace_no_level_list)=
## [`gobj_get_gclass_trace_no_level_list()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13338)

Retrieves a list of gclasses with their respective trace levels that are explicitly disabled.

```C
json_t *gobj_get_gclass_trace_no_level_list(
    hgclass gclass
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The gclass to retrieve the disabled trace levels for. If NULL, retrieves the list for all gclasses. |

**Returns**

A JSON array containing objects with gclass names and their respective disabled trace levels.

**Notes**

If `gclass_` is NULL, the function iterates over all registered gclasses and returns their disabled trace levels.

---

(gobj_get_global_trace_level)=
## [`gobj_get_global_trace_level()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13173)

Retrieves the current global trace levels as a JSON array of strings.

```C
json_t *gobj_get_global_trace_level(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

A JSON array containing the names of the currently enabled global trace levels.

**Notes**

The returned JSON object must be managed properly to avoid memory leaks. Use `json_decref()` when done.

---

(gobj_get_global_trace_no_level)=
## [`gobj_get_global_trace_no_level()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13187)

Retrieves the current global **no-trace** levels as a JSON array of strings: the
levels silenced for every gobj, such as the `timer_periodic` that each
`main()` silences.

```C
json_t *gobj_get_global_trace_no_level(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

A JSON array with the names of the global levels that are silenced. You own it.

**Examples**

```C
gobj_set_global_no_trace("timer_periodic", TRUE);
json_t *jn_levels = gobj_get_global_trace_no_level();   // ["timer_periodic"]
json_decref(jn_levels);
```

---

(gobj_get_gclass_trace_level2)=
## [`gobj_get_gclass_trace_level2()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13216)

Retrieves the trace levels of a gclass **without** the global ones.
[`gobj_get_gclass_trace_level()`](#gobj_get_gclass_trace_level) returns the
union with the global levels. This one returns only what is set on the gclass.
`C_YUNO` saves it as the scope of the gclass in `trace_levels`.

```C
json_t *gobj_get_gclass_trace_level2(
    hgclass gclass
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The gclass whose own trace levels are retrieved. |

**Returns**

A JSON array with the names of the levels set on the gclass. You own it.

**Examples**

```C
gobj_set_global_trace("machine", TRUE);
gobj_set_gclass_trace(gclass_find_by_name(C_IEVENT_SRV), "ievents", TRUE);
json_t *jn_own = gobj_get_gclass_trace_level2(gclass_find_by_name(C_IEVENT_SRV));
// ["ievents"] -- without "machine"
json_decref(jn_own);
```

---

(gobj_get_gobj_trace_level)=
## [`gobj_get_gobj_trace_level()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13246)

Retrieves the trace levels set for the specified `hgobj`. The function returns a JSON array containing the active trace levels.

```C
json_t *gobj_get_gobj_trace_level(
    hgobj gobj
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The `hgobj` instance whose trace levels are to be retrieved. |

**Returns**

A JSON array containing the active trace levels for the given `hgobj`.

**Notes**

If `gobj` is `NULL`, the function returns the global trace levels.

---

(gobj_get_gobj_trace_level_tree)=
## [`gobj_get_gobj_trace_level_tree()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13416)

Retrieves the trace levels set for a given gobj and its entire child tree.

```C
json_t *gobj_get_gobj_trace_level_tree(
    hgobj gobj
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj whose trace levels and child tree trace levels are to be retrieved. |

**Returns**

A JSON array containing the trace levels of the specified gobj and all its child gobjs.

**Notes**

This function iterates over the entire child tree of the given gobj and collects their trace levels.

---

(gobj_get_gobj_trace_no_level)=
## [`gobj_get_gobj_trace_no_level()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13269)

Retrieves the trace levels that are explicitly disabled for the given `gobj`.

```C
json_t *gobj_get_gobj_trace_no_level(
    hgobj gobj
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance whose disabled trace levels are to be retrieved. |

**Returns**

A JSON array containing the names of the disabled trace levels for the given `gobj`. The caller does not own the returned JSON object.

**Notes**

This function returns a list of trace levels that were explicitly disabled for the given `gobj`. The returned JSON object must not be modified or freed by the caller.

---

(gobj_get_gobj_trace_no_level_tree)=
## [`gobj_get_gobj_trace_no_level_tree()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13450)

Retrieves a hierarchical list of trace levels that are explicitly disabled for a given gobj and its child tree.

```C
json_t *gobj_get_gobj_trace_no_level_tree(
    hgobj gobj
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj whose trace levels are to be retrieved, including its child tree. |

**Returns**

A JSON array containing objects with the gobj name and its disabled trace levels.

**Notes**

This function traverses the entire gobj tree and collects trace levels that were explicitly disabled.

---

(gobj_get_trace_filter)=
## [`gobj_get_trace_filter()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L14072)

Retrieves the trace filter configuration for a given `hgclass`.

```C
json_t *gobj_get_trace_filter(
    hgclass gclass
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The `hgclass` whose trace filter configuration is to be retrieved. |

**Returns**

A JSON object containing the trace filter configuration. The returned object is not owned by the caller.

**Notes**

The function returns the trace filter settings applied to the specified `hgclass`. The caller must not modify or free the returned JSON object.

---

(gobj_load_trace_filter)=
## [`gobj_load_trace_filter()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13911)

Loads a trace filter into the specified `hgclass`, replacing any existing filter.

```C
int gobj_load_trace_filter(
    hgclass gclass, 
    json_t *jn_trace_filter // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The `hgclass` instance where the trace filter will be applied. |
| `jn_trace_filter` | `json_t *` | A JSON object containing the trace filter rules. This parameter is owned and will be managed internally. |

**Returns**

Returns `0` on success. Returns `-1` if it removed an attribute from the filter.

**Notes**

This function replaces any existing trace filter in the specified `hgclass`. The filter is a list of values for each attribute:

```json
{"url": ["tcp://127.0.0.1:1991", "tcp://127.0.0.1:1992"]}
```

Since 7.45.0, the function removes from the filter each attribute that cannot filter, with one ERROR for each: an attribute that the gclass does not have, one that is not of type string, or one whose values are not a list. If nothing is left, the gclass has no filter. A yuno calls this function when it starts, with the filter that `set-trace-filter` saved.

---

(gobj_remove_trace_filter)=
## [`gobj_remove_trace_filter()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L14010)

Removes a trace filter from the specified `hgclass`. If `attr` is empty, all filters are removed. If `value` is empty, all values for the given attribute are removed.

```C
int gobj_remove_trace_filter(
    hgclass gclass, 
    const char *attr, 
    const char *value
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The `hgclass` from which the trace filter must be removed. |
| `attr` | `const char *` | The attribute name whose filter must be removed. If empty, all filters are removed. |
| `value` | `const char *` | The specific value to remove from the filter. If empty, all values for the given attribute are removed. |

**Returns**

Returns `0` on success, or `-1` if the attribute or value is not found.

**Notes**

If the last value of an attribute is removed, the attribute itself is also removed from the trace filter.

---

(gobj_repr_gclass_trace_levels)=
## [`gobj_repr_gclass_trace_levels()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13101)

Returns a JSON array containing trace level information for all registered GClasses or a specific GClass if a name is provided.

```C
json_t *gobj_repr_gclass_trace_levels(
    const char *gclass_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass_name` | `const char *` | The name of the GClass to retrieve trace levels for. If NULL, retrieves trace levels for all registered GClasses. |

**Returns**

A JSON array containing objects with GClass names and their respective trace levels.

**Notes**

If `gclass_name` is NULL, the function iterates over all registered GClasses and includes their trace levels in the output.

---

(gobj_repr_global_trace_levels)=
## [`gobj_repr_global_trace_levels()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13070)

Returns a JSON array containing the global trace levels and their descriptions.

```C
json_t *gobj_repr_global_trace_levels(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

A JSON array where each element is an object containing the trace level name and its description.

**Notes**

This function provides a list of predefined global trace levels used for debugging and logging.

---

(gobj_set_deep_tracing)=
## [`gobj_set_deep_tracing()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13746)

Sets the deep tracing level for all gobjs, controlling the verbosity of trace logs.

```C
int gobj_set_deep_tracing(int level);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `level` | `int` | The tracing depth level. A value of 1 enables tracing while considering `__gobj_trace_no_level__`, and values greater than 1 enable full tracing. |

**Returns**

Returns 0 on success.

**Notes**

This function is useful for debugging and monitoring gobj behavior at different levels of detail.

---

(gobj_set_gclass_no_trace)=
## [`gobj_set_gclass_no_trace()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L14081)

Sets or resets the no-trace level for a given `hgclass`.

```C
int gobj_set_gclass_no_trace(
    hgclass gclass, 
    const char *level, 
    BOOL set
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The `hgclass` whose no-trace level is modified. |
| `level` | `const char *` | The trace level to set or reset. If empty, all levels are affected. |
| `set` | `BOOL` | If `TRUE`, the level is set. If `FALSE`, the level is reset. |

**Returns**

Returns `0` on success, or `-1` if the specified trace level is not found.

**Notes**

If `level` is empty, all trace levels are affected. If `gclass` is `NULL`, an error is logged.

---

(gobj_set_gclass_trace)=
## [`gobj_set_gclass_trace()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13693)

Sets or resets the trace level for a given `hgclass`. If `level` is `NULL`, all trace levels are set or reset. If `level` is an empty string, only user-defined trace levels are affected.

```C
int gobj_set_gclass_trace(
    hgclass gclass,
    const char *level,
    BOOL set
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The `hgclass` whose trace level is modified. |
| `level` | `const char *` | The trace level to set or reset. If `NULL`, all levels are affected. If an empty string, only user-defined levels are affected. |
| `set` | `BOOL` | If `TRUE`, the trace level is set. If `FALSE`, it is reset. |

**Returns**

Returns `0` on success, or `-1` if the specified trace level is not found.

**Notes**

If `gclass` is `NULL`, the function modifies the global trace level instead.

---

(gobj_set_global_no_trace)=
## [`gobj_set_global_no_trace()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13804)

Sets or resets the global no-trace level for debugging and logging control.

```C
int gobj_set_global_no_trace(
    const char *level,
    BOOL set
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `level` | `const char *` | The trace level to be set or reset. If empty, all global trace levels are affected. |
| `set` | `BOOL` | If TRUE, the specified trace level is set. If FALSE, it is reset. |

**Returns**

Returns 0 on success, or -1 if the specified trace level is not found.

**Notes**

This function modifies the global trace level settings, affecting all objects in the system.

---

(gobj_set_global_trace)=
## [`gobj_set_global_trace()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13760)

Sets or resets the global trace level for debugging and logging purposes.

```C
int gobj_set_global_trace(
    const char *level,
    BOOL        set
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `level` | `const char *` | The trace level to set or reset. If empty, all global trace levels are affected. |
| `set` | `BOOL` | If `TRUE`, the trace level is set. If `FALSE`, the trace level is reset. |

**Returns**

Returns 0 on success, or -1 if the specified trace level is not found.

**Notes**

If `level` is empty, all global trace levels are affected. The function makes sure that the trace level exists before modifying it.

---

(gobj_set_gobj_no_trace)=
## [`gobj_set_gobj_no_trace()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L14240)

Sets or resets the no-trace level for a given `gobj`. This function modifies the trace level settings to exclude specific trace levels from being logged.

```C
int gobj_set_gobj_no_trace(
    hgobj gobj,
    const char *level,
    BOOL set
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The `gobj` whose no-trace level is modified. |
| `level` | `const char *` | The trace level to be set or reset. If empty, all trace levels are affected. |
| `set` | `BOOL` | If `TRUE`, the specified trace level is added to the no-trace list. If `FALSE`, it is removed. |

**Returns**

Returns `0` on success, or `-1` if an error occurs.

**Notes**

This function prevents specific trace levels from being logged for the given `gobj`. If `level` is empty, all trace levels are affected.

---

(gobj_set_gobj_trace)=
## [`gobj_set_gobj_trace()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13664)

Sets or resets the trace level for a given `hgobj`. If `gobj` is `NULL`, it modifies the global trace level instead. Calls [`mt_trace_on()`](#mt_trace_on) or [`mt_trace_off()`](#mt_trace_off) if applicable.

```C
int gobj_set_gobj_trace(
    hgobj gobj,
    const char *level,
    BOOL set,
    json_t *kw
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The `hgobj` whose trace level is modified. If `NULL`, modifies the global trace level. |
| `level` | `const char *` | The trace level to set or reset. If `NULL`, all levels are affected. If an empty string, only user-defined levels are affected. |
| `set` | `BOOL` | If `TRUE`, enables the specified trace level. If `FALSE`, disables it. |
| `kw` | `json_t *` | Additional parameters (owned). |

**Returns**

Returns `0` on success, or `-1` if the specified trace level is invalid.

**Notes**

If `gobj` is not `NULL`, this function invokes [`mt_trace_on()`](#mt_trace_on) or [`mt_trace_off()`](#mt_trace_off) if they are defined in the object's gclass.

---

(gobj_trace_level)=
## [`gobj_trace_level()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13480)

Returns the trace level bitmask for the given `hgobj`.

```C
uint32_t gobj_trace_level(
    hgobj gobj
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The `hgobj` instance whose trace level is to be retrieved. |

**Returns**

A 32-bit bitmask representing the trace levels enabled for the given `hgobj`.

**Notes**

If `gobj` is `NULL`, the function returns the global trace level bitmask.

---

(gobj_trace_level_list)=
## [`gobj_trace_level_list()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13150)

Returns a JSON object containing the trace levels available for a given `hgclass`.

```C
json_t *gobj_trace_level_list(
    hgclass gclass
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gclass` | `hgclass` | The `hgclass` whose trace levels are to be retrieved. |

**Returns**

A JSON object containing the trace levels available for the specified `hgclass`.

**Notes**

The returned JSON object must be decremented when no longer needed.

---

(gobj_trace_no_level)=
## [`gobj_trace_no_level()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13523)

Retrieves the trace level mask that is explicitly disabled for the given `hgobj`.

```C
uint32_t gobj_trace_no_level(
    hgobj gobj
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The `hgobj` instance whose disabled trace levels are to be retrieved. |

**Returns**

Returns a 32-bit mask representing the disabled trace levels for the given `hgobj`.

**Notes**

The function combines the global disabled trace levels with those specific to the `hgobj` and its [`gclass`](#gclass).

---

(tab)=
## [`tab()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L14202)

Generates an indentation string based on the current depth level of nested function calls.

```C
char *tab(
    char *bf,
    int   bflen
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `bf` | `char *` | Buffer to store the generated indentation string. |
| `bflen` | `int` | Maximum length of the buffer. |

**Returns**

A pointer to the buffer containing the generated indentation string.

**Notes**

The indentation is determined by the global variable `__inside__`, which tracks the depth level of nested function calls: four spaces per level, never less than one space, and never more than `bflen - 2`. A buffer smaller than 2 bytes logs an error and gets no indentation. An event sent from inside another event's action is traced one level deeper:

```text
    🔄 EV_CONNECT C_TCP^server-1 ST_DISCONNECTED from C_IOGATE^gate
        🔄 EV_CONNECTED C_IOGATE^gate ST_IDLE from C_TCP^server-1
```

**Example**

```C
char indent[256];
tab(indent, sizeof(indent));    // "    " at depth 1, "        " at depth 2
```

---

(trace_machine)=
## `trace_machine()`

The `trace_machine()` function logs formatted trace messages for debugging purposes.

```C
void trace_machine(
    const char *fmt,
    ...) JANSSON_ATTRS((format(printf, 1, 2))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `fmt` | `const char *` | The format string, similar to `printf()`, specifying the message format. |
| `...` | `variadic arguments` | Additional arguments corresponding to the format specifiers in `fmt`. |

**Returns**

This function does not return a value.

**Notes**

This function is used for debugging and tracing execution flow. It formats and logs messages based on the provided format string and arguments.

---

(gobj_global_trace_level)=
## [`gobj_global_trace_level()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13461)

Returns the current global trace level bitmask, considering the deep trace setting.

```C
uint32_t gobj_global_trace_level(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

A `uint32_t` bitmask of the active global trace levels. If deep tracing is enabled, all bits are set (all levels active).

**Notes**

When deep tracing is active (level >= 2), this function returns `0xFFFFFFFF` to enable all trace levels unconditionally. Use [`gobj_global_trace_level2()`](#gobj_global_trace_level2) to get the raw bitmask without deep trace influence.

---

(gobj_global_trace_level2)=
## [`gobj_global_trace_level2()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13472)

Returns the current global trace level bitmask without considering deep trace.

```C
uint32_t gobj_global_trace_level2(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

A `uint32_t` raw bitmask of the active global trace levels, regardless of the deep trace setting.

**Notes**

Unlike [`gobj_global_trace_level()`](#gobj_global_trace_level), this function always returns the actual bitmask value, even when deep tracing is enabled.

---

(gobj_set_global_no_trace2)=
## [`gobj_set_global_no_trace2()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13868)

Sets or resets specific bits in the global no-trace level bitmask.

```C
int gobj_set_global_no_trace2(
    uint32_t level,
    BOOL set
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `level` | `uint32_t` | Bitmask of trace levels to set or reset in the global no-trace mask. |
| `set` | `BOOL` | If `TRUE`, the specified bits are set (disabling those trace levels). If `FALSE`, the bits are cleared (re-enabling those trace levels). |

**Returns**

Returns 0.

**Notes**

This is the numeric bitmask variant of [`gobj_set_global_no_trace()`](#gobj_set_global_no_trace), which accepts trace level names as strings.

---

(gobj_set_global_trace2)=
## [`gobj_set_global_trace2()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L13848)

Sets or resets specific bits in the global trace level bitmask.

```C
int gobj_set_global_trace2(
    uint32_t level,
    BOOL set
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `level` | `uint32_t` | Bitmask of trace levels to set or reset in the global trace mask. |
| `set` | `BOOL` | If `TRUE`, the specified bits are set (enabling those trace levels). If `FALSE`, the bits are cleared (disabling those trace levels). |

**Returns**

Returns 0.

**Notes**

This is the numeric bitmask variant of [`gobj_set_global_trace()`](#gobj_set_global_trace), which accepts trace level names as strings.

---

(gobj_is_level_tracing)=
## [`gobj_is_level_tracing()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L14254)

Determines whether a specific trace level is enabled for a given gobj.

```C
BOOL gobj_is_level_tracing(
    hgobj gobj,
    uint32_t level
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj instance to check. Can be NULL, in which case only the global trace level is consulted. |
| `level` | `uint32_t` | The trace level bitmask to test. |

**Returns**

Returns `TRUE` if the specified trace level is active for the gobj (considering global, gclass, and per-instance settings), `FALSE` otherwise.

**Notes**

The function combines the global trace level, the gclass trace level, and the per-instance trace level. It also respects no-trace masks that can suppress specific levels.

---

(gobj_is_level_not_tracing)=
## [`gobj_is_level_not_tracing()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L14273)

Determines whether a specific trace level is explicitly disabled for a given gobj.

```C
BOOL gobj_is_level_not_tracing(
    hgobj gobj,
    uint32_t level
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj instance to check. Can be NULL, in which case only the global no-trace level is consulted. |
| `level` | `uint32_t` | The trace level bitmask to test. |

**Returns**

Returns `TRUE` if the specified trace level is explicitly disabled (present in the no-trace mask) for the gobj, `FALSE` otherwise.

**Notes**

This checks the no-trace masks at global, gclass, and per-instance levels. A level in the no-trace mask will suppress tracing even if it is enabled in the regular trace mask.

---

(gobj_set_trace_machine_format)=
## [`gobj_set_trace_machine_format()`](https://github.com/artgins/yunetas/blob/7.47.0/kernel/c/gobj-c/src/gobj.c#L14186)

Sets the output format for trace_machine messages.

```C
void gobj_set_trace_machine_format(
    int format
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `format` | `int` | The format mode. Use 0 for the default format that includes a timestamp prefix. |

**Returns**

This function does not return a value.

**Notes**

The format setting affects how [`trace_machine()`](#trace_machine) and [`trace_machine2()`](#trace_machine2) render their output.

---

(trace_machine2)=
## `trace_machine2()`

Logs formatted trace messages without adding timestamps.

```C
void trace_machine2(
    const char *fmt,
    ...) JANSSON_ATTRS((format(printf, 1, 2))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `fmt` | `const char *` | The format string, similar to `printf()`, specifying the message format. |
| `...` | `variadic arguments` | Additional arguments corresponding to the format specifiers in `fmt`. |

**Returns**

This function does not return a value.

**Notes**

Unlike [`trace_machine()`](#trace_machine), this variant does not prepend a timestamp to the output. It is useful for continuation lines or structured output where timestamps will add noise.

---

