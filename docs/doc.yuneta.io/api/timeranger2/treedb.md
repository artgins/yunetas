# tr_treedb

Graph memory database with hook/fkey relationships, persisted through timeranger2. See the [TreeDB crash course](../../../../yunos/c/yuno_agent/YUNO_TREEDB.md) for link/unlink rules and `g_rowid` semantics.

Source code:

- [`tr_treedb.h`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.h)
- [`tr_treedb.c`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c)

(_treedb_create_topic_cols_desc)=
## [`_treedb_create_topic_cols_desc()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L1439)

The `_treedb_create_topic_cols_desc()` function creates and returns a JSON object describing the column schema for a TreeDB topic.

```C
json_t *_treedb_create_topic_cols_desc(void);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `-` | `-` | This function does not take any parameters. |

**Returns**

A JSON list describing what a user column can declare. **The return is yours**:
every caller decrefs it (`parse_schema()`, `treedb_open_db()`).

**Notes**

It is DERIVED from the `cols` topic of `treedb_system_schema`, not written by
hand: `value` is renamed back to `id`, and the storage-only fields of that
topic (`id`, `topics`, `order`, `_geometry`) are dropped, because they say how
a column is stored in `__system__` and not what a column can declare. A field
added there for user columns needs nothing here. A storage-only one has to be
added to that skip list too.

---

(add_jtree_path)=
## [`add_jtree_path()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L18544)

The `add_jtree_path()` function appends a child node to a parent node in a hierarchical JSON tree structure.

```C
int add_jtree_path(
    json_t *parent,  // not owned
    json_t *child    // not owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `parent` | `json_t *` | A pointer to the parent JSON node. This parameter is not owned by the function. |
| `child` | `json_t *` | A pointer to the child JSON node to be added. This parameter is not owned by the function. |

**Returns**

Returns `0` on success, or a negative error code if the operation fails.

**Notes**

The function does not take ownership of the `parent` or `child` nodes. This means the caller is responsible for managing their memory.

---

(create_template_record)=
## [`create_template_record()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L23861)

`create_template_record()` generates a new template record based on the provided column definitions and input data.

```C
json_t *create_template_record(
    const char *template_name, // used only for log
    json_t *cols,       // NOT owned
    json_t *kw          // Owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `template_name` | `const char *` | The name of the template, used only for logging purposes. |
| `cols` | `json_t *` | A JSON object describing the column definitions. This parameter is not owned by the function. |
| `kw` | `json_t *` | A JSON object containing the input data for the template record. This parameter is owned by the function. |

**Returns**

Returns a JSON object representing the created template record.

**Notes**

The returned JSON object must be decremented (`json_decref()`) by the caller when no longer needed.

---

(current_snap_tag)=
## [`current_snap_tag()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L558)

Retrieves the current snapshot tag of the specified `treedb_name` in the given `tranger` instance.

```C
int current_snap_tag(
    json_t  *tranger,
    const char  *treedb_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the `tranger` instance managing the tree database. |
| `treedb_name` | `const char *` | Name of the tree database whose current snapshot tag is to be retrieved. |

**Returns**

Returns the current snapshot tag as an integer.

**Notes**

The snapshot tag is used to track versions of the tree database.

---

(decode_child_ref)=
## [`decode_child_ref()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L7473)

Parses a child reference string formatted as 'child_topic_name^child_id' and extracts its components into separate buffers.

```C
BOOL decode_child_ref(
    const char *pref,
    char *topic_name,    int topic_name_size,
    char *id,           int id_size
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `pref` | `const char *` | The child reference string in the format 'child_topic_name^child_id'. |
| `topic_name` | `char *` | Buffer to store the extracted child topic name. |
| `topic_name_size` | `int` | Size of the 'topic_name' buffer. |
| `id` | `char *` | Buffer to store the extracted child ID. |
| `id_size` | `int` | Size of the 'id' buffer. |

**Returns**

Returns `TRUE` if the reference was successfully parsed, otherwise returns `FALSE`.

**Notes**

This function is used to extract child references from hierarchical tree structures in the TreeDB system.

A part that does not fit its buffer is refused, not cut: the function logs
*"Wrong reference: a part of it is too long"* and returns `FALSE` (new after
7.25.4. Before, it cut the part in silence, and the cut id named another node or none).
Decode into buffers of `NAME_MAX`. A child reference is what a hook gives with
the `refs` option, for example `"users^alice"`:

```C
char topic_name[NAME_MAX], id[NAME_MAX];
if(!decode_child_ref("users^alice",
        topic_name, sizeof(topic_name), id, sizeof(id))) {
    // malformed, or a part too long (logged)
}
// topic_name is "users", id is "alice"
```

The `refs` option lists every child of the hook, also a child whose id holds a
`^` or is `NAME_MAX` bytes long (a topic without hooks keeps such an id):
`"users^a^b"`. `decode_child_ref()` refuses that reference and logs why. In
7.25.4 the reference of a long id was cut in silence, and named another node or
none.

---

(decode_parent_ref)=
## [`decode_parent_ref()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L7352)

Parses a parent reference string into its components: topic name, ID, and hook name. The reference format is 'parent_topic_name^parent_id^hook_name'.

```C
BOOL decode_parent_ref(
    const char *pref,
    char *topic_name,    int topic_name_size,
    char *id,           int id_size,
    char *hook_name,    int hook_name_size
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `pref` | `const char *` | The parent reference string in the format 'parent_topic_name^parent_id^hook_name'. |
| `topic_name` | `char *` | Buffer to store the extracted topic name. |
| `topic_name_size` | `int` | Size of the `topic_name` buffer. |
| `id` | `char *` | Buffer to store the extracted parent ID. |
| `id_size` | `int` | Size of the `id` buffer. |
| `hook_name` | `char *` | Buffer to store the extracted hook name. |
| `hook_name_size` | `int` | Size of the `hook_name` buffer. |

**Returns**

Returns `TRUE` if the reference was successfully parsed, otherwise returns `FALSE`.

**Notes**

This function is used to extract structured information from a parent reference string, which is used in hierarchical relationships within the tree database.

A part that does not fit its buffer is refused, not cut: the function logs
*"Wrong reference: a part of it is too long"* and returns `FALSE` (new after
7.25.4). Decode into buffers of `NAME_MAX`:

```C
char topic_name[NAME_MAX], id[NAME_MAX], hook_name[NAME_MAX];
if(!decode_parent_ref("departments^direction^users",
        topic_name, sizeof(topic_name), id, sizeof(id), hook_name, sizeof(hook_name))) {
    // malformed, or a part too long (logged)
}
```

---

(node_collapsed_view)=
## [`node_collapsed_view()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L17007)

Generates a collapsed view of a node in the tree database, applying filtering and transformation options.

```C
json_t *node_collapsed_view(
    json_t *tranger,    // NOT owned
    json_t *node,       // NOT owned
    json_t *jn_options  // owned, fkey, hook options
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger instance managing the tree database. Not owned by the caller. |
| `node` | `json_t *` | Pointer to the node to be collapsed. Not owned by the caller. |
| `jn_options` | `json_t *` | JSON object containing options for collapsing the node, including fkey and hook options. The function takes it (owned). |

**Returns**

A JSON object representing the collapsed view of the node. The caller must decrement the reference when done.

**Notes**

The function applies filtering and transformation rules based on `jn_options` to generate a simplified representation of the node.

The view is a new dict, but it is not a deep copy. The value of each plain
column is the json of the node itself, with one more reference. A `__`
column (with `with_metadata`) and a hidden column (with `show_hidden`) are
the same. Only the lists of the hooks and of the fkeys are new, and
`__md_treedb__` (with `with_metadata`) is a copy, with `pure_node` false.
So you can set or delete the keys of the view. Change a value inside it (a
dict, a list) only to write the view back with an update of the node.
`C_AUTHZ` does that with `__sessions`, and the MQTT broker with the
`subscriptions` of a session. To change a value for yourself, copy it first.
The functions that `C_NODE` builds on it (`gobj_get_node()`,
`gobj_list_nodes()`, `gobj_create_node()`, `gobj_update_node()`, ...) give
views of this kind.

**Example**

```C
json_t *node = treedb_get_node(tranger, "treedb_test", "users", "alice");  // not yours
json_t *view = node_collapsed_view(tranger, node, json_pack("{s:b}", "with_metadata", 1));

json_object_set_new(view, "seen", json_true());     // a key of the view: the node does not change

json_t *props = json_deep_copy(json_object_get(view, "properties"));   // a value for yourself: copy it
json_object_set_new(props, "draft", json_true());
JSON_DECREF(props)

JSON_DECREF(view)
```

---

(treedb_filter_hidden_col)=
## `treedb_filter_hidden_col()`

Names the key of a filter that reads a column flagged `hidden` of a topic.

```C
const char *treedb_filter_hidden_col(
    json_t *tranger,
    const char *topic_name,
    json_t *jn_filter,  // NOT owned
    BOOL paths
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger that holds the topic. |
| `topic_name` | `const char *` | The topic whose hidden columns are looked up. |
| `jn_filter` | `json_t *` | The filter: a dict, a list of filters, a dict with a `__filter__`. Not owned. |
| `paths` | `BOOL` | Who will match the filter. `FALSE`: [`treedb_list_nodes()`](#treedb_list_nodes) or `treedb_list_instances()`, where a key is a column. The key, or what it has before a `` ` ``, is looked up. `TRUE`: `kw_match_simple()` on the node as the treedb holds it (`treedb_node_children()`, `treedb_node_jtree()`), where a key is a path, a nested dict or list goes on with it, and a hook holds the child nodes. Every segment of every key, at every depth, is looked up. |

**Returns**

The key of `jn_filter` that reads a hidden column (it is NOT yours: it lives
as long as the filter), or `NULL` when the filter reads none, when there is
no filter, or when the tranger does not hold the topic. A filter nested more
than 32 levels is not judged: the answer is `""`, to refuse it. Nothing is
logged.

**Notes**

A filter matches by equality. A view answers `null` for a hidden column, but
a filter on it still says what it holds, a guess a time. So a gclass that
lists nodes with the filter of a peer asks this first and refuses the
filter: `C_NODE` does (`nodes`, `instances`, `children`, `jtree`) and
`C_AUTHZ` too (`users`, `accesses`, `roles`). The filter of C code is not
checked by [`treedb_list_nodes()`](#treedb_list_nodes): it can read any
column.

With `paths` `TRUE` the path of a filter is not tied to one topic: it starts
in a child and goes down its hooks into nodes of other topics
(`` users`alice`credentials `` on a role). So ask it for every topic of the
treedb, as `C_NODE` does. The price is that a segment only spelled as a
hidden column (a node whose id is `credentials`) is named too.

**Example**

```C
// topic `users`: 'credentials' has the flag 'hidden'
json_t *jn_filter = json_pack("{s:s, s:{s:s}}",
    "id", "alice",
    "credentials", "type", "password"
);
const char *key = treedb_filter_hidden_col(tranger, "users", jn_filter, FALSE);    // "credentials"
if(key) {
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "filter on a hidden column, refused",
        "key",          "%.64s", key,
        NULL
    );
}
JSON_DECREF(jn_filter)

// {"name": "Alice"}, {"credentials`0`type": "x"}, [{"name": "a"}, {"credentials": 1}]
//      NULL           "credentials`0`type"         "credentials"

// the filter of `children` of a role: a path down the hook `users`
json_t *jn_path = json_pack("{s:s}", "users`alice`credentials`0`type", "password");
treedb_filter_hidden_col(tranger, "users", jn_path, FALSE);     // NULL: `users` is no hidden column
treedb_filter_hidden_col(tranger, "users", jn_path, TRUE);      // the key: its third segment is
JSON_DECREF(jn_path)
```

---

(treedb_mask_hidden_cols)=
## `treedb_mask_hidden_cols()`

A record of a topic as it is answered to a reader that must not see its
columns flagged `hidden`.

```C
json_t *treedb_mask_hidden_cols(
    json_t *tranger,
    const char *topic_name,
    json_t *record      // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger that holds the topic. |
| `topic_name` | `const char *` | The topic of the record: its `cols` say which columns are hidden. |
| `record` | `json_t *` | A record as the store keeps it (read from disk, or the one an append feeds a realtime list with). Owned. |

**Returns**

`record` itself when it holds no hidden column (none in the topic, none in
the record, or already `null`), when it is not a dict, or when the tranger
does not have the topic open or the topic has no columns. Otherwise a COPY of
it with each hidden column `null`, and `record` is released. The return is
yours. `NULL`, with an ERROR, when there is no memory for the copy: the
record is not to be answered.

**Notes**

`record` is never changed, because it can be shared: an append feeds every
realtime list of the topic, the treedb's too, with one json. The copy is
shallow (the other columns are the same values, increfed).

The columns are those of the topic of the tranger, with or without a treedb
open on it. It is for who reads records without the treedb: `C_TRANGER` calls
it for every record it answers or publishes. A view of a node already answers
`null` ([`node_collapsed_view()`](#node_collapsed_view)).

**Example**

```C
// topic `users`: 'credentials' has the flag 'hidden'
PRIVATE int load_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record   // must be owned
)
{
    jn_record = treedb_mask_hidden_cols(tranger, tranger2_topic_name(topic), jn_record);
    if(!jn_record) {
        // Error already logged
        return -1;
    }
    // {"id": "alice", "disabled": false, "credentials": null, "__md_tranger__": {...}}
    json_array_append_new(kw_get_list(0, list, "data", 0, KW_REQUIRED), jn_record);
    return 0;
}
```

---

(treedb_view_tranger_json)=
## `treedb_view_tranger_json()`

What `print-tranger` answers for a tranger that holds treedbs:
[`tranger2_view_json()`](#tranger2_view_json) with the hidden columns of each
node as `null`.

```C
json_t *treedb_view_tranger_json(
    json_t *tranger,
    const char *path,
    BOOL expanded,
    int lists_limit,
    int dicts_limit
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger to show. |
| `path` | `const char *` | The part to show: segments joined by `` ` ``, a list indexed by number, `""` the whole tranger. |
| `expanded` | `BOOL` | As in [`tranger2_view_json()`](#tranger2_view_json). |
| `lists_limit` | `int` | As in [`tranger2_view_json()`](#tranger2_view_json). |
| `dicts_limit` | `int` | As in [`tranger2_view_json()`](#tranger2_view_json). |

**Returns**

The view (yours). A json `null` when the path ends in a hidden column of a
node. `NULL` when the path names nothing, or goes on below a hidden column.
Nothing is logged: the path is a peer's.

**Notes**

A tranger holds the nodes of its treedbs under `treedbs`, with every column
as it is stored. A node names its topic in its `__md_treedb__`, and wherever
the view shows a node the columns its topic flags `hidden` are set to `null`,
at any depth (a node inside the hook of another). `C_TRANGER` and `C_NODE`
answer their `print-tranger` with it.

**Example**

```C
// topic `users` of treedb_authzs: 'credentials' has the flag 'hidden'
json_t *shown = treedb_view_tranger_json(
    tranger, "treedbs`treedb_authzs`users`id`alice", TRUE, 0, 0
);
// {"id": "alice", "disabled": false, "credentials": null, ...}
JSON_DECREF(shown)

shown = treedb_view_tranger_json(
    tranger, "treedbs`treedb_authzs`users`id`alice`credentials", FALSE, 100, 100
);
// a json null
JSON_DECREF(shown)

shown = treedb_view_tranger_json(
    tranger, "treedbs`treedb_authzs`users`id`alice`credentials`0", FALSE, 100, 100
);
// NULL: answer "path not found"
```

---

(parse_hooks)=
## [`parse_hooks()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L4376)

`parse_hooks()` processes the schema to extract and validate hook definitions.

```C
int parse_hooks(
    json_t *schema  // not owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `schema` | `json_t *` | A JSON object representing the schema. It is not owned by the function. |

**Returns**

Returns `0` on success or a negative number if an error occurs during parsing.

**Notes**

This function makes sure that hooks in the schema are correctly defined and structured.

---

(parse_schema)=
## [`parse_schema()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L4231)

`parse_schema()` validates and processes a JSON schema definition. This makes sure of its structure and integrity.

```C
int parse_schema(
    json_t *schema  // not owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `schema` | `json_t *` | A JSON object representing the schema definition. The caller retains ownership. |

**Returns**

Returns `0` on success, or a negative error code if the schema is invalid.

**Notes**

This function does not modify the input `schema` and does not take ownership of it.

A column flagged both `hook` and `fkey` is refused (*"A column cannot be both
'hook' and 'fkey'"*). A node that is both child and parent carries two
columns, the hook and the fkey:

```C
'manager': {
    'header': 'Manager',
    'type': 'array',
    'flag': ['fkey']
},
'managers': {
    'header': 'Managers',
    'type': 'object',
    'flag': ['hook'],
    'hook': {
        'departments': 'manager'
    }
}
```

A column named `gbuffer` is refused too (*"A column cannot be named
'gbuffer', the name of a kw's binary field"*): `gbuffer` is the name of the
binary field of a kw ([`kw_add_binary_type()`](#kw_add_binary_type)), and a
node is handed on as a kw (`get-node` without metadata is a
[`kw_filter_metadata()`](#kw_filter_metadata) of it), so the value of such a
column was taken for a pointer. Up to 7.30.16 the column was accepted. The
same refusal applies to a topic a peer creates (`create-topic`), to a column
written into `__system__`, and, with an ERROR and the topic kept, to a C
caller's [`treedb_create_topic()`](#treedb_create_topic). Name it otherwise:

```C
'payload': {                    // not 'gbuffer'
    'header': 'Payload',
    'type': 'string',
    'flag': ['persistent']
}
```

---

(parse_schema_cols)=
## [`parse_schema_cols()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L4266)

`parse_schema_cols()` validates and processes the column definitions in a schema. This makes sure of correctness and consistency.

```C
int parse_schema_cols(
    json_t *cols_desc,  // NOT owned
    json_t *data        // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `cols_desc` | `json_t *` | A JSON object describing the schema columns. This parameter is not owned by the function. |
| `data` | `json_t *` | A JSON object containing the column data to be validated. This parameter is owned by the function. |

**Returns**

Returns `0` if the schema columns are valid, or a negative number indicating the number of errors encountered.

**Notes**

The function makes sure that the column definitions conform to the expected schema format. If errors are found, the return value indicates the number of issues detected.

---

(set_volatil_values)=
## [`set_volatil_values()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L5435)

The `set_volatil_values()` function assigns volatile values to a record in the TreeDB. This makes sure that non-persistent fields are set using default values if not provided.

```C
int set_volatil_values(
    json_t *tranger,
    const char *topic_name,
    json_t *record,
    json_t *kw,
    BOOL broadcast
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the TimeRanger database instance. |
| `topic_name` | `const char *` | The name of the topic to which the record belongs. |
| `record` | `json_t *` | The record to update with volatile values. This parameter is not owned by the function. |
| `kw` | `json_t *` | A JSON object containing the values to be set. This parameter is not owned by the function. |

**Returns**

Returns `0` on success, or a negative error code if an issue occurs.

**Notes**

This function does not modify foreign key (`fkey`), hook, or persistent fields. It only updates non-persistent attributes.

---

(treedb_activate_snap)=
## [`treedb_activate_snap()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L23616)

Marks a previously shot snapshot as active (`active: true` on the snap node in `__snaps__`). Use the reserved name `"__clear__"` to instead deactivate whichever snap is currently active — this is the *deactivate-snap* path.

```C
int treedb_activate_snap(
    json_t      *tranger,
    const char  *treedb_name,
    const char  *snap_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the TimeRanger instance managing the TreeDB. |
| `treedb_name` | `const char *` | The name of the TreeDB where the snapshot is stored. |
| `snap_name` | `const char *` | The name of the snapshot to activate, or `"__clear__"` to deactivate the current active snap. |

**Returns**

Returns the snapshot tag (snap `id` = its `g_rowid` in `__snaps__`) as an integer on success, `0` for the `"__clear__"` deactivate path, or a negative value on error (`-1` if the named snap is not found, on a replica, or when a snap node cannot be saved).

A save that fails changes nothing, in memory either: the snap that was active stays active, and the one being activated stays inactive. Until 7.25.3 the `"__clear__"` path answered `0` with the save failed, and the snap went on being active on disk.

An activation saves the active snap inactive FIRST, then the new one active. When the second save fails, the old snap is saved active again and the error says so (*"Cannot activate snap, the one active before is active again"*). Until 7.25.4, it stayed inactive, and the treedb was left with no active snap. Only if that save fails too is no snap active, on disk and in memory, and the error says that instead.

```C
if(treedb_activate_snap(tranger, "treedb_agent", "__clear__") < 0) {
    // still active: the cause is in the log (and gobj_log_last_message())
}
```

A snap is not activated while another treedb is open on the same tranger (7.45.0+). `__snaps__` is a topic of the tranger, and the other treedb, whose records have not the tag, loads empty under that snap. The call answers `-1` with the ERROR *"Cannot activate a snap: another treedb is open on the tranger, it would load empty"* (`other_treedb`). A deactivation is not refused for this. See [one treedb for each tranger](https://doc.yuneta.io/yuno-treedb#one-treedb-for-each-tranger).

Only one snap can be active. When the treedb finds two or more snaps marked
active (at open, and when a snap is shot or activated), it logs *"Too much
actives tags"*, keeps the last one active, and deactivates and saves the
others. A deactivation that cannot be saved puts the flag back: that snap
stays active in memory, as on disk, and an ERROR says so (*"Cannot deactivate
a snap of too many active ones, it stays active on disk"*). A replica does
not repair: it uses the last one, as the master does, and leaves the repair
to the master. 7.25.4 marked the snap inactive in memory whatever the save
said, and the next open found it active again.

```C
/*  __snaps__ on disk: s1 and s2 both "active": true;
 *  the files of the key of s1 are read-only                               */
treedb_open_db(tranger, "treedb_agent", jn_schema, "persistent");
/*  ERROR "Too much actives tags", then "Cannot deactivate a snap of too
 *  many active ones, it stays active on disk"; the treedb loads under s2,
 *  and s1 still says "active": true in memory                            */
```

**Behavior**

This call only toggles the `active` flag on the snap node. The primary index of every topic is **not** refreshed in memory. The new visibility takes effect on the next `treedb_open_db()`:

- With a snap active, the topic loader filters by `user_flag = snap_tag` and only records carrying that tag become primary — this gives rollback to the state captured by [`treedb_shoot_snap()`](<#treedb_shoot_snap>).
- After `"__clear__"` (or with no snap ever shot) the loader applies no filter. The backward scan picks the highest-`rowid` record per key as primary — that is, the latest live record.

Consumers that need the change visible immediately must close and reopen the resource (for example `gobj_stop` + `gobj_start` on the gclass that owns the treedb, which is what the agent's `restart_nodes` does).

**Working from an activated snap**

An activation is a filtered load, **not a restore**: nothing is rewritten and nothing is undone, so the store keeps every record it had and only the answer of the primary index changes. It serves two purposes — looking at a state that was marked as good, and carrying on working from it. The second one has a rule:

> Working from an activated snap **ignores** everything written after the shot, for every key you touch, and it ignores it without destroying it.

Reading a node under snap S gives the record S froze. Saving it appends a new record, tagged 0, whose content is the photo's plus the change, never the content of the records written in between. That record is the newest of its key, so it becomes the primary after the deactivation and its reload. The records in between stay on disk and in the secondary indexes, and stop being read as the current state.

| From inside an activated snap | What it does to what came after |
|---|---|
| read | hides it: the primary answers with the photo |
| update / save | ignores it for that key: the new record descends from the photo |
| create of an id born after the shot | the same, by another door: the id is absent from the FILTERED primary index, so the create is accepted and appends over the record already there |
| delete | **destroys it**: [`treedb_delete_node()`](<#treedb_delete_node>) refuses only what a snap holds, and a node born after the shot is held by none — the key is erased and deactivating does not bring it back |

It is **per key, not per store**: a node never touched keeps the record written after the shot as its newest, so the deactivation brings it back as it was. The activation does not put the treedb into a past state, it makes the past the thing you write from.

```C
/*  binaries^ycommand: 7.21.0 at the shot, 7.23.0 installed after it  */
treedb_activate_snap(tranger, treedb_name, "pre-upgrade");   // + reload
json_t *node = treedb_get_node(tranger, treedb_name, "binaries", "ycommand");
/*  node says 7.21.0, not 7.23.0                                      */
treedb_update_node(tranger, node, json_pack("{s:s}", "description", "patched"), TRUE);
/*  the appended record says 7.21.0 + the new description: the 7.23.0
    record is still on disk and in the pkey2 index, and is no longer
    what the primary index answers after the deactivation.            */
treedb_activate_snap(tranger, treedb_name, "__clear__");     // + reload
```

The full account, with the worked walk of one key, is in [Snapshots](https://doc.yuneta.io/yuno-treedb#id-3-9-snapshots-treedb-level).

**Notes**

Make sure that the snapshot exists before calling [`treedb_activate_snap()`](<#treedb_activate_snap>) (except for `"__clear__"`, which is always valid).

---

(treedb_autolink)=
## [`treedb_autolink()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L15796)

`treedb_autolink()` automatically links a node using foreign key fields from the provided JSON object.

```C
int treedb_autolink(
    json_t  *tranger,
    json_t  *node,   // NOT owned, pure node
    json_t  *kw,     // owned
    BOOL    save
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger database instance. |
| `node` | `json_t *` | Pointer to the node to be linked. This node is not owned by the function. |
| `kw` | `json_t *` | JSON object containing foreign key fields used for auto-linking. This object is owned by the function. |
| `save` | `BOOL` | Flag indicating whether to save the changes to the database. |

**Returns**

Returns `0` on success, or a negative error code on failure.

**Notes**

The function uses the foreign key fields in `kw` to establish links between nodes.
If `save` is `TRUE`, the changes are persisted in the database. When that save
fails, or a link fails, every link of the call is taken back in memory and no
event is told (see [`treedb_link_nodes()`](<#treedb_link_nodes>)).
The `node` parameter must be a valid pure node object.

The bytes of the `file` columns of `kw` are stored BEFORE any link moves.
Storing them can write an asset node (a new name of an asset is an update of
that node). That is a write of its own: it is on disk, and its event is told,
whatever the autolink does after.

A ref is linked through the hook it names, and that hook must fill the column
the ref arrives in, as [`treedb_replace_links()`](<#treedb_replace_links>)
asks. A ref whose hook fills ANOTHER column is refused (*"fkey reference: its
hook does not link into this column"*): the autolink answers `-1`, and nothing
moves. 7.25.4 linked it through the column the hook fills, a column `kw` did
not name.

```C
/*  departments: 'department_id' (fkey) and 'unit_of' (fkey);
 *  the hook 'units' of departments fills 'unit_of'                        */
json_t *kw = json_pack("{s:s}", "department_id", "departments^sales^units");
treedb_autolink(tranger, admin, kw, TRUE);     // -1, nothing moved
```

A ref with a NUL in it is refused before anything moves, *"Invalid fkey
reference: it holds a NUL"*, as a create refuses it (7.27.0+, see
[`treedb_create_node()`](<#treedb_create_node>)). Up to 7.26.9 the ref was
read up to the NUL, and the node was linked to the parent named before it:

```C
json_t *kw = json_pack("{s:s%}", "departments", "departments^direction^users\0x", (size_t)29);
treedb_autolink(tranger, alice, kw, TRUE);     // -1, nothing moved
```

It only ADDS links, and it stops at the first ref it cannot link. To make the links of a node equal to the ones a record names, use [`treedb_replace_links()`](<#treedb_replace_links>): it does not touch the links that do not change, and a bad ref does not stop the others. `C_NODE`'s `update-node` with `autolink` uses [`treedb_update_node_and_links()`](<#treedb_update_node_and_links>), which replaces the links as `treedb_replace_links()` does, not `treedb_clean_node()` + `treedb_autolink()`.

```C
/*  alice hangs from nobody: link her to direction, and save her  */
json_t *kw = json_pack("{s:s, s:[s]}",
    "id", "alice",
    "departments", "departments^direction^users"
);
if(treedb_autolink(tranger, alice, kw, TRUE) < 0) {
    // Error already logged: alice hangs from nobody, and no event was told
}
```

---

(treedb_blob_path)=
## [`treedb_blob_path()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L19157)

Where the bytes of an asset of a `file` column live: `<treedb dir>/.blobs/ab/cd/<id>.<ext>`. The id is the lowercase sha256 of the bytes. The two fanout levels are its first four hex characters, and the extension is taken from the stored content type ([`treedb_file_ext()`](#treedb_file_ext)), never from the name the file was given. The directory starts with a dot so no scan of the treedb directory takes it for a topic.

It is the name of a file in clear. In a store with keys, a new file has `.enc` after that name: ask for the file that is there with [`treedb_find_blob()`](#treedb_find_blob), and for its bytes with [`treedb_read_blob()`](#treedb_read_blob).

```C
int treedb_blob_path(
    json_t      *tranger,
    const char  *id,
    const char  *content_type,
    char        *bf,
    size_t      bflen
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger of the treedb (its `directory` is the root). |
| `id` | `const char *` | The asset id: 64 lowercase hex characters. |
| `content_type` | `const char *` | The stored mime type. It picks the extension. |
| `bf` | `char *` | Output buffer. |
| `bflen` | `size_t` | Size of `bf` (`PATH_MAX`). |

**Returns**

`0`, or `-1` with *"Asset id is not a lowercase sha256"* logged when `id` is not one, or when the path does not fit.

**Example**

```C
char path[PATH_MAX];
treedb_blob_path(tranger,
    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
    "image/png", path, sizeof(path));
/* <directory>/.blobs/ba/78/ba7816bf...15ad.png */
```

---

(treedb_find_blob)=
## [`treedb_find_blob()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L19226)

Which file has the bytes of an asset, and whether it is encrypted (7.46.0+). A store with no keys has files in clear. A store with keys encrypts each new file, and the ones of before stay in clear.

```C
typedef enum {
    TREEDB_BLOB_ERROR       = -1,   // the id is not one of an asset (logged)
    TREEDB_BLOB_NONE        = 0,    // no bytes on disk
    TREEDB_BLOB_PLAIN       = 1,    // in clear
    TREEDB_BLOB_ENCRYPTED   = 2,    // <id>.<ext>.enc
} treedb_blob_t;

treedb_blob_t treedb_find_blob(
    json_t      *tranger,
    const char  *id,
    const char  *content_type,
    char        *bf,
    size_t      bflen
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger of the treedb. |
| `id` | `const char *` | The asset id: 64 lowercase hex characters. |
| `content_type` | `const char *` | The stored mime type. It picks the extension. |
| `bf` | `char *` | Optional. It gets the path of the file. With `TREEDB_BLOB_NONE`, it is the path of a file in clear. |
| `bflen` | `size_t` | Size of `bf` (`PATH_MAX`). |

**Returns**

One of the values of `treedb_blob_t`.

**Notes**

Only [`treedb_read_blob()`](#treedb_read_blob) reads an encrypted file. Do not give its path to another program, for example a web server or `tar`.

**Example**

```C
char path[PATH_MAX];
if(treedb_find_blob(tranger, id, "application/gzip", path, sizeof(path)) == TREEDB_BLOB_PLAIN) {
    // another program can read the file of `path`
}
```

---

(treedb_read_blob)=
## [`treedb_read_blob()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L19382)

The bytes of an asset, in clear, whether its file is encrypted or not (7.46.0+).

```C
gbuffer_t *treedb_read_blob(
    json_t      *tranger,
    const char  *id,
    const char  *content_type
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger of the treedb, with the keys of the store if it has them. |
| `id` | `const char *` | The asset id: 64 lowercase hex characters. |
| `content_type` | `const char *` | The stored mime type. It picks the extension. |

**Returns**

A `gbuffer` with the whole file, which is yours, or `NULL` when there are no bytes or they cannot be read. The log says the cause. An encrypted file that this tranger cannot decrypt logs *"Cannot read the file, it is encrypted and it cannot be decrypted"*, and counts in `not_read` of [`tranger2_keys_info()`](#tranger2_keys_info).

The id of an asset is the sha256 of its bytes, so each read computes it again. A file with other bytes is not given: the log says *"The bytes of the file are not the ones of its asset"*, with the id and the path. To repair it, store the same file again: the good bytes take the place of the damaged ones. If the file that is there cannot be read, the store of the file is refused, and nothing changes.

**Example**

```C
gbuffer_t *gbuf = treedb_read_blob(tranger, id, "image/png");
if(gbuf) {
    gbuffer_t *gbuf_b64 = gbuffer_binary_to_base64(gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf));
    // ... send it ...
    GBUFFER_DECREF(gbuf_b64)
    GBUFFER_DECREF(gbuf)
}
```

---

(treedb_clean_node)=
## [`treedb_clean_node()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L15660)

`treedb_clean_node()` removes all foreign key links from a given node in the tree database, effectively disconnecting it from its parent and child relationships.

```C
int treedb_clean_node(
    json_t  *tranger,
    json_t  *node,   // NOT owned, pure node
    BOOL     save
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the TimeRanger database instance. |
| `node` | `json_t *` | The target node to be cleaned. This node is not owned by the function. |
| `save` | `BOOL` | If `TRUE`, the changes are saved to the database. |

**Returns**

Returns `0` on success, or a negative error code on failure.

**Notes**

This function only removes foreign key links. It does not delete the node itself. If `save` is `TRUE`, the changes are persisted in the database. When that save fails, or an unlink fails, every unlink of the call is taken back in memory and no event is told (see [`treedb_link_nodes()`](<#treedb_link_nodes>)).

---

(treedb_close_db)=
## [`treedb_close_db()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L2401)

Closes the TreeDB instance identified by `treedb_name` in the given `json_t *` `tranger`. This function makes sure that all resources associated with the TreeDB instance are properly released.

```C
int treedb_close_db(
    json_t *tranger,
    const char *treedb_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A pointer to the `json_t *` object representing the TimeRanger instance. |
| `treedb_name` | `const char *` | The name of the TreeDB instance to be closed. |

**Returns**

Returns `0` on success, or a negative error code if the operation fails.

**Notes**

Make sure that [`treedb_open_db()`](<#treedb_open_db>) was previously called before attempting to close the TreeDB instance.

---

(treedb_close_topic)=
## [`treedb_close_topic()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L3765)

Closes the specified topic in the TreeDB system. This makes sure that all associated resources are properly released.

```C
int treedb_close_topic(
    json_t  *tranger,
    const char  *treedb_name,
    const char  *topic_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger instance managing the TreeDB. |
| `treedb_name` | `const char *` | Name of the TreeDB containing the topic to be closed. |
| `topic_name` | `const char *` | Name of the topic to be closed. |

**Returns**

Returns `0` on success, or a negative error code if the operation fails.

**Notes**

Make sure that the topic is not in use before calling [`treedb_close_topic()`](<#treedb_close_topic>).

---

(treedb_content_type_of_name)=
## [`treedb_content_type_of_name()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L18997)

The mime type a file NAME claims, by its extension (case-insensitive). The pairs that share a container are told apart by extension on purpose: `.webm` is video and `.weba` audio, `.mp4` video and `.m4a` audio, `.ogv` video and `.ogg` audio. A name is only a claim: the write path checks it against the bytes ([`treedb_sniff_content_type()`](#treedb_sniff_content_type)).

```C
const char *treedb_content_type_of_name(
    const char  *name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `name` | `const char *` | A file name or path. |

**Returns**

A static string: one of `image/jpeg`, `image/png`, `image/webp`, `image/gif`, `application/pdf`, `video/mp4`, `video/webm`, `video/quicktime`, `video/ogg`, `video/x-matroska`, `audio/mpeg`, `audio/mp4`, `audio/ogg`, `audio/wav`, `audio/webm`, `audio/flac`, and since 7.34.31 `application/gzip` (`.gz`, `.tgz`) and `application/x-xz` (`.xz`, `.txz`). `""` when the name has no extension or an unknown one.

**Example**

```C
treedb_content_type_of_name("site-1.JPG");     /* "image/jpeg" */
treedb_content_type_of_name("voice.m4a");      /* "audio/mp4" */
treedb_content_type_of_name("notes.txt");      /* "" */
treedb_content_type_of_name("node-v24.12.0-linux-x64.tar.xz");  /* "application/x-xz" */
```

---

(treedb_create_node)=
## [`treedb_create_node()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L9336)

Creates a new node in the TreeDB. The node is stored in [`tranger`](<#treedb_create_node>) under the specified [`treedb_name`](<#treedb_create_node>) and [`topic_name`](<#treedb_create_node>).

```C
json_t *treedb_create_node(
    json_t       *tranger,
    const char   *treedb_name,
    const char   *topic_name,
    json_t       *kw // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the [`tranger`](<#treedb_create_node>) database instance. |
| `treedb_name` | `const char *` | Name of the TreeDB where the node will be created. |
| `topic_name` | `const char *` | Name of the topic under which the node will be stored. |
| `kw` | `json_t *` | JSON object containing the attributes of the new node. This parameter is owned by the function. With a `gbuffer` in it, see the notes. |

**Returns**

Returns a JSON object representing the newly created node. WARNING: The returned object is NOT owned by the caller and must not be modified or freed.

**Notes**

A `kw` with a file has the bytes of the file in its `gbuffer`. The treedb takes the `gbuffer` when it stores the file, and leaves it when it
refuses the node before that. So give the treedb a reference of the JSON, and release your `kw` after the call. The same is true for
[`treedb_update_node()`](#treedb_update_node):

```C
json_incref(kw);
json_t *node = treedb_create_node(tranger, "treedb_myapp", "photos", kw);
KW_DECREF(kw)       // frees the gbuffer that the treedb left
```

This function creates a 'pure node' without loading hook links. The primary key (`pkey`) of all topics must be 'id', and it must be a string.

A create of a new instance of a key that has a primary (a new pkey2 value)
does not make the new instance the primary. Only a reload does that. See
[which instance is the primary](<#treedb_get_node>).

`id` is mandatory, but the topic can hand it out. A given `id` is a string
(a `null` is none): another type is refused, *"Field 'id' must be a string"*
-- an ERROR, a WARNING inside the window of a peer's data. Up to 7.26.9 an
integer was read with an ERROR of `kw_get_str()`, and the node was made with a
uuid or a rowid in silence, over the id the caller gave:

```C
treedb_create_node(tranger, "my_db", "users", json_pack("{s:i}", "id", 5));   // NULL
treedb_create_node(tranger, "my_db", "users", json_pack("{s:s}", "id", "5"));  // created
```

**No NUL in the id nor in a pkey2 value.** A json decoded with
`JSON_ALLOW_NUL` -- an ievent frame -- carries strings with a NUL in them, and C
reads a string up to it: the node was indexed under one name and saved with
another. A create or an update ([`treedb_update_node()`](#treedb_update_node))
whose `id`, or the value of one of the topic's `pkey2s`, holds a NUL is refused
before anything is written, *"Invalid id or pkey2 value: it holds a NUL"* with
the `field` -- an ERROR with a stack from C, a WARNING inside the window of a
peer's data (7.27.0+). Up to 7.26.9 a create of `"dx\u0000evil"` took the key
`dx`, and an update of `g1` with the id `"g1\u0000x"` saved that id under the
key `g1`, kept after a reload, with no log:

```C
treedb_create_node(tranger, "my_db", "users",
    json_pack("{s:s%}", "id", "dx\0evil", (size_t)7));                            // NULL
treedb_update_node(tranger, node_g1,
    json_pack("{s:s%, s:s}", "id", "g1\0x", (size_t)4, "name", "G1"), TRUE);        // NULL
```

**No NUL in an fkey reference either** (7.27.0+). Every write that reads an
fkey reference from its `kw` refuses one with a NUL -- a string, or a string of
its list or dict -- before anything moves, *"Invalid fkey reference: it holds a
NUL"* with the `field`, an ERROR with a stack from C. The writes that ask are a
create, an update ([`treedb_update_node()`](#treedb_update_node): it links the
`file` columns of its `kw`), an update with its links
([`treedb_update_node_and_links()`](#treedb_update_node_and_links), with fields
or without), an autolink ([`treedb_autolink()`](#treedb_autolink)) and a
replace of links ([`treedb_replace_links()`](#treedb_replace_links)). C read
the ref up to the NUL: `"\u0000users^u1^users"` was the empty ref, left out,
and the create saved the node with no parent and no log. A ref with the NUL
after its three parts linked the node to the parent C read. And an update of a
`file` column with `"\u0000junk"` unlinked its file and answered success. A
link or an unlink takes nodes, not refs: no NUL reaches them.

```C
treedb_create_node(tranger, "my_db", "users",
    json_pack("{s:s, s:s%}", "id", "u9", "departments", "\0departments^direction^users", (size_t)28)
);                                                                                  // NULL
treedb_update_node_and_links(tranger, node_u1,
    json_pack("{s:s, s:s%}", "id", "u1", "departments", "departments^direction^users\0x", (size_t)29),
    TRUE, NULL
);                                                                                  // NULL
treedb_update_node(tranger, node_item1,
    json_pack("{s:s, s:s%}", "id", "item1", "image", "\0junk", (size_t)5),         // a `file` column
    TRUE
);                                                                                  // NULL
treedb_autolink(tranger, node_u1,
    json_pack("{s:s%}", "departments", "departments^direction^users\0x", (size_t)29),
    TRUE
);                                                                                  // -1
```

`C_NODE` refuses a peer's record with a NUL in ANY string of it, before the
treedb is asked ([`json_nul_fault()`](#json_nul_fault)).

When the `kw` carries no `id`, the flag on the `id` column decides what the new
one is:

| Flag on `id` | The id the topic hands out |
|---|---|
| `uuid` | A random UUID. |
| `rowid` | One past every id the topic ever handed out. An id is never reused, not even after its node is deleted: a snap's id rides the records it tagged. The counter lives in the topic's `topic_var.json` (`last_rowid_id`) and survives a `topic_version` change, which re-creates that file from the schema. It is raised past every numeric key of the TOPIC (tranger2's cache, every key on disk), not past the treedb's index: with a snap active that index holds only what the snap loaded, and a node created after the shot got its id handed out again (fixed after 7.24.1). The keys are scanned when the topic is opened and after a node is created with an id its caller chose (`{"id": "500", ...}`), not at every create: between two scans the last id handed out is kept in memory, in the open topic (up to 7.33.0 each create walked every key, so N creates in a topic of N nodes visited N*N/2 keys). |
| `qualified` | The id of the parent, a dot, and the name of the record. The name is the first secondary key of the topic (`pkey2s`). The parent is the one named in the fkey of the `kw`. |

A column carries at most one of the three. With none of them, a `kw` with no
`id` is an error. A `qualified` id is an error too when the `kw` carries no
secondary key, when it carries no parent fkey, or when the composed id is
longer than a record key: a key too long is refused, never trimmed, because a
truncated id is the address of another node. In all of these the function logs
the cause and returns `NULL`.

**The id of a node of a topic with hooks must make a reference.** Its children
hold it in their fkeys as `topic^id^hook`, so such an id cannot hold a `^` (the
separator), and it must be shorter than `NAME_MAX` (a reference is decoded
into parts of `NAME_MAX`). Either is refused, with *"Invalid 'id': it holds a
'^', the separator of a reference"* or *"Invalid 'id': too long to be part of
a reference"* (new after 7.25.4. Before, they were accepted, and every reference to the
node was undecodable, or cut in silence). A topic with no hooks is not named by
any reference, and keeps any id a key can be:

```C
treedb_create_node(tranger, "my_db", "departments", json_pack("{s:s}", "id", "a^b"));  // NULL
treedb_create_node(tranger, "my_db", "users", json_pack("{s:s}", "id", "a^b"));        // created: no hooks
```

A pkey2 value is indexed as the record holds it. When the `kw` does not carry
the pkey2 column, or carries it as another type than a string, the create
takes the value the record gets (the column's `default`, a `wild`
conversion), and looks up and fills the instance of that value. Until 7.25.4
it used the raw value of the `kw`: a column with a default filled the slot of
`""` while the record held the default, and the instance of the default was
missing until a reload (new after 7.25.4).

```C
// 'version' is a pkey2 with 'default': 'v0'
json_t *d = treedb_create_node(tranger, "my_db", "defaulted", json_pack("{s:s}", "id", "d"));
treedb_get_instance(tranger, "my_db", "defaulted", "version", "d", "v0");   // d
```

**The time of the tkey must fit the record.** The tkey of the topic is the
`__tm__` of the record's md2 row, which keeps 44 bits
([`TRANGER2_MAX_TIME`](#timeranger2-max-time)). The time is the one the
append keeps ([`tranger2_record_tkey_time()`](<#tranger2_record_tkey_time>)):
an integer as it is, a string read by
[`tranger2_time_of_text()`](<#tranger2_time_of_text>) (the text of a JSON
integer as that integer, and a date times 1000 on an `sf_tm_ms` topic). A string
that is no date, or one written as a number that is not the text of a JSON
integer (`" 5"`, `"10.5"`, `"007"`, `"1,5"`), or with a NUL inside, is refused the same way, with *"Node
refused: its tkey is a text that is no date"* (`why`, `tkey`, `value`. Up to
SDK 7.29.3, a text that is no date was NOW, in silence). One that is negative or
past the 44 bits is refused before anything is written: the function returns `NULL`, sets the last
message, and logs *"Node refused: the time of its tkey does not fit a record
(negative, or past 44 bits)"* (`tkey`, `value`, `int_value`, `tm`) -- a
WARNING inside the window of a peer's data, an ERROR with a stack for C code
(new after 7.26.9. Before, it was appended with the time cut, and the node's `__tm__`
was not its date). [`treedb_update_node()`](<#treedb_update_node>) asks the
same of what a saved update writes. A save that only links, unlinks or tags a
snapshot is not asked. If it refused such a save, a node that already holds
such a time can no longer be saved.

```C
/*  topic `events`, tkey `when`, a string column  */
treedb_create_node(tranger, "my_db", "events",
    json_pack("{s:s, s:s}", "id", "e1", "when", "@99999999999999 +0000"));  // NULL, refused
treedb_create_node(tranger, "my_db", "events",
    json_pack("{s:s, s:s}", "id", "e2", "when", "@1760000000 +0000"));      // created
```

See the [TreeDB crash course](../../../../yunos/c/yuno_agent/YUNO_TREEDB.md)
§3.3 for the flags and §3.11 for why the schema topics are keyed this way.

---

(treedb_create_topic)=
## [`treedb_create_topic()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L3440)

`treedb_create_topic()` creates a new topic in the TreeDB with the specified schema and primary key constraints.

```C
json_t *treedb_create_topic(
    json_t       *tranger,
    const char   *treedb_name,
    const char   *topic_name,
    json_int_t   topic_version,
    const char   *topic_tkey,
    json_t       *pkey2s,      // owned, string or dict of string | [strings]
    json_t       *jn_cols,     // owned
    uint32_t     snap_tag,
    BOOL         system_topic, // TRUE: topic cannot be deleted (persisted in topic_var)
    BOOL         create_schema
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger instance managing the TreeDB. |
| `treedb_name` | `const char *` | Name of the TreeDB where the topic will be created. |
| `topic_name` | `const char *` | Name of the topic to be created. |
| `topic_version` | `json_int_t` | Version number of the topic schema. 64 bits since SDK 7.27.0 (it was an `int`, and a version past 2147483647 was cut to a negative one). A caller that passes an `int` compiles unchanged. A version that is given from outside is at most [`TRANGER2_VERSION_MAX`](#timeranger2-version-max). |
| `topic_tkey` | `const char *` | Topic key used for indexing. |
| `pkey2s` | `json_t *` | The secondary keys of the topic: a name, a list of names, or a dict keyed by them. An empty name is no key. See the rules below. |
| `jn_cols` | `json_t *` | The columns of the topic: a dict keyed by column id, or a list of columns, each one a json object. See the rules below. |
| `snap_tag` | `uint32_t` | Snapshot tag associated with the topic creation. |
| `system_topic` | `BOOL` | If `TRUE`, the topic is marked non-deletable: [`treedb_delete_topic()`](<#treedb_delete_topic>) refuses it and `force` does NOT override. The flag is persisted in `topic_var.json` (metadata, not a data column), so it survives reload and needs no `topic_version` bump. |
| `create_schema` | `BOOL` | Flag indicating whether to create the schema if it does not exist. |

**Returns**

Returns a JSON object representing the created topic. WARNING: The returned object is not owned by the caller.

**Notes**

The primary key (`pkey`) of all topics must be `id`.
This function does not load hook links.
The returned JSON object must not be modified or freed by the caller.

A topic that the treedb has already is not created again. The function returns the topic, as it does for a new one. Up to 7.44.5 it
returned the indexes of the topic in the treedb, which is a different object.

The `__system__` structural topics and the per-treedb `__snaps__` / `__graphs__`
topics are created with `system_topic = TRUE`. See
[`treedb_set_node_immutable()`](<#treedb_set_node_immutable>) for marking
individual records (rather than whole topics) non-deletable.

There is no parameter for the main topic. That mark comes only from the
schema that [`treedb_open_db()`](<#treedb_open_db>) reads.

A topic with a column flagged both `hook` and `fkey` is refused, and the
function returns `NULL`. See [`parse_schema()`](<#parse_schema>).

So is a topic whose columns cannot open: no columns, no `id` column, or a
column that fails the validation [`parse_schema()`](<#parse_schema>) applies
when a schema is read. The function logs *"Topic refused: bad columns"* with
the reason, sets the last message (*"topic 'things' refused: no 'id' column
(the pkey is 'id')"*), and creates nothing on disk. Until 7.24.1
the topic was written first and validated after, so a caller was told
*"Topic created!"* for a topic that the next open failed to load.

```C
/*  refused: no `id` column  */
treedb_create_topic(tranger, "my_db", "things", 1, "", 0,
    json_pack("{s:{s:s, s:s, s:[s]}}",    /* cols, keyed by column name */
        "name", "header", "Name", "type", "string", "flag", "persistent"),
    0, FALSE, FALSE);   /* -> NULL, and no topic on disk */
```

**What a new topic must be.** First, before the treedb is looked up, three
faults of the names return `NULL`, each one with its own ERROR:

- An empty `treedb_name`: *"treedb_name empty"*.
- An empty `topic_name`: *"topic_name empty"*.
- A `topic_name` that breaks the topic rule
  ([`tranger2_name_is_identifier()`](<#tranger2_name_is_identifier>)):
  ``Invalid name: empty, '.', '..', '/' or '`' not allowed``.

These three are ERRORs always, inside the window of a peer's data too. An
ERROR copies its `msg` into the last message, so the last message is that
`msg` (for example *"topic_name empty"*). The form *"topic '\<topic>'
refused: \<why>"* is NOT set for them: it is the last message of the faults
of the table below.

```C
/*  a topic_name with a '/': NULL, the ERROR above, and
 *  gobj_log_last_message() answers the msg of that ERROR  */
treedb_create_topic(tranger, "my_db", "a/b", 1, "", 0,
    json_pack("{s:{s:s, s:s, s:[s]}}", "id", "header", "Id", "type", "string", "flag", "persistent"),
    0, FALSE, FALSE);   /* -> NULL */
```

A topic that the treedb has in memory is answered as it
is (the function is idempotent). A NEW one is asked these, in this order,
before anything is written. The first fault refuses it: the function returns
`NULL` and sets the last message (*"topic '\<topic>' refused: \<why>"*).
[`treedb_check_new_topic()`](<#treedb_check_new_topic>) asks the same
before a create:

| Rule | Logged | `why` of the log |
|---|---|---|
| The name is `NAME_MAX` (255) bytes at most (the topic rule is asked above, and `treedb_check_new_topic()` asks both here) | *"Topic refused: bad name"* | ``the topic name breaks the name rule (empty, '.', '..', '/', '`', or longer than NAME_MAX)`` |
| The columns are a dict or a list, not empty, and each column is a json object | *"Topic refused: bad columns"* | *"no columns"*, *"a column is not a json object"* |
| In a LIST of columns, each column has an `id`, a string | *"Topic refused: bad columns"* | *"a column without an id, or an id that is not a string"* |
| A `file` column is flagged `fkey` and `file`, on a `string` | *"Topic refused: bad 'file' column"* | |
| No column is flagged both `hook` and `fkey` | *"Topic refused: a column is both 'hook' and 'fkey'"* | |
| Each column id is of the column rule ([`treedb_col_name_is_identifier()`](<#treedb_col_name_is_identifier>)). An `id` column is there (the pkey is `id`). Each column passes [`parse_schema_cols()`](<#parse_schema_cols>) | *"Topic refused: bad columns"* | `` a column id breaks the name rule (empty or '`') ``, *"no 'id' column (the pkey is 'id')"*, *"a column is not valid (see the log)"* |
| `pkey2s` is a name, a list of names or a dict of them. Each name (an empty one is no key) has no backtick, is not `id` and not the tkey, and is named once | *"Topic refused: bad pkey2s"* | *"a pkey2 cannot be the pkey 'id'"*, *"a pkey2 cannot be the tkey: the lists of their indexes would share one id"*, *"a pkey2 named twice"*, ... |
| The id of the list that loads each index, `treedb-<yuno>-<gclass>-<gobj>-<treedb>-<topic>-<key>`, is shorter than `NAME_MAX`. `<yuno>` is the process, `<role>^<name>` (only `<role>` for a yuno with no name, and no `<yuno>-` out of a yuno). `<gobj>` is the tranger's gobj (no `<gclass>-<gobj>-` for a tranger with none). `<key>` is the tkey for the `id` index and the pkey2 for its own. Example, the `users` topic of the authz treedb read by the yuno `db_history^7301`: `treedb-db_history^7301-C_TRANGER-tranger_authz-treedb_authzs-users-`. A replica names a directory of the store after the id (`<topic>/disks/<id>/`), so the yuno keeps two yunos that read one store from sharing one. Up to 7.27.10, the id had no yuno, and they shared it | *"Topic refused: the id of a list of its indexes is longer than NAME_MAX"* | |
| The name of the topic and the id of each `hook` column hold no `^`, and a hook id is shorter than `NAME_MAX`: they are parts of the references of its children (`topic^id^hook`, split at the `^`, each part copied into a `char[NAME_MAX]`). The id of a `file` column holds no `^` either: it is in the hook the column derives on `__assets__`, `as_<topic>_<col>`. Each pkey2 names a column of the topic: the value of a pkey2 is the value of the column of its name | *"Topic refused: a name of its references or of its keys"* | *"the topic name holds a '^', the separator of the parts of a reference"*, *"a hook or file column id holds a '^', the separator of the parts of a reference, or is too long to be a part of one"*, *"a pkey2 names no column of the topic: its index would hold nothing"* |

The faults of the table are ERRORs, and WARNINGs inside the window of a
peer's data ([`treedb_set_peer_data()`](<#treedb_set_peer_data>)). The list
id one is an ERROR always (the gobj's name is in the id, so it is never a
peer's), and only `treedb_create_topic()` asks it. Up to 7.26.9 a `^` in the
name of a topic or of a hook was taken, and every reference to its nodes was
undecodable (*"Wrong fkey (parent) reference"*). So was one in the id of a
`file` column, and every link of a file failed (*"Cannot build the reference
of a node: ... holds a '^'"*). A pkey2 of no column was
taken, and its index held nothing -- the code failed to build the name of a `qualified` id, which is its
first pkey2. Before SDK 7.27.0 a column that was not a json object, a pkey2 of
`id` or of the tkey, and a pkey2 named twice were taken, and their index was
built wrong (a node stored inside itself, two lists on one id). A list id
that did not fit was cut, and two lists of the topic shared what was left.

```C
/*  taken: a list of columns, each one with its string id, and one pkey2  */
treedb_create_topic(tranger, "my_db", "things", 1, "", json_string("name"),
    json_pack("[{s:s, s:s, s:s, s:[s]}, {s:s, s:s, s:s, s:[s]}]",
        "id", "id",   "header", "Id",   "type", "string", "flag", "persistent",
        "id", "name", "header", "Name", "type", "string", "flag", "persistent"),
    0, FALSE, FALSE);

/*  refused: a column of the list without its id  */
treedb_create_topic(tranger, "my_db", "things2", 1, "", 0,
    json_pack("[{s:s, s:s}]", "header", "Id", "type", "string"),
    0, FALSE, FALSE);   /* -> NULL, "Topic refused: bad columns" */

/*  refused: the pkey2 is the pkey  */
treedb_create_topic(tranger, "my_db", "things3", 1, "", json_string("id"),
    json_pack("{s:{s:s, s:s, s:[s]}}", "id", "header", "Id", "type", "string", "flag", "persistent"),
    0, FALSE, FALSE);   /* -> NULL, "Topic refused: bad pkey2s" */

/*  refused: the pkey2 is the tkey  */
treedb_create_topic(tranger, "my_db", "things4", 1, "tm", json_string("tm"),
    json_pack("{s:{s:s, s:s, s:[s]}, s:{s:s, s:s, s:[s]}}",
        "id", "header", "Id", "type", "string",  "flag", "persistent",
        "tm", "header", "Tm", "type", "integer", "flag", "persistent"),
    0, FALSE, FALSE);   /* -> NULL, "Topic refused: bad pkey2s" */

/*  refused: the pkey2 names no column  */
treedb_create_topic(tranger, "my_db", "things5", 1, "", json_string("nmae"),
    json_pack("{s:{s:s, s:s, s:[s]}, s:{s:s, s:s, s:[s]}}",
        "id",   "header", "Id",   "type", "string", "flag", "persistent",
        "name", "header", "Name", "type", "string", "flag", "persistent"),
    0, FALSE, FALSE);   /* -> NULL, "Topic refused: a name of its references or of its keys" */

/*  refused: a '^' in the name of a hook, the separator of its refs  */
treedb_create_topic(tranger, "my_db", "groups", 1, "", 0,
    json_pack("{s:{s:s, s:s, s:[s]}, s:{s:s, s:s, s:[s], s:{s:s}}}",
        "id",        "header", "Id",      "type", "string", "flag", "persistent",
        "members^x", "header", "Members", "type", "dict",   "flag", "hook",
            "hook", "users", "group_id"),
    0, FALSE, FALSE);   /* -> NULL, "Topic refused: a name of its references or of its keys" */

/*  refused: a '^' in the id of a file column, which goes into the hook it
 *  derives on __assets__ (as_people_pic^x)  */
treedb_create_topic(tranger, "my_db", "people", 1, "", 0,
    json_pack("{s:{s:s, s:s, s:[s]}, s:{s:s, s:s, s:[s,s]}}",
        "id",    "header", "Id",      "type", "string", "flag", "persistent",
        "pic^x", "header", "Picture", "type", "string", "flag", "fkey", "file"),
    0, FALSE, FALSE);   /* -> NULL, "Topic refused: a name of its references or of its keys" */
```

**A topic already on disk opens as it was.** When the directory of the topic
holds its `topic_desc.json` (an existing store) and the call is OUTSIDE the
window of a peer's data -- the open of a C caller --, the pkey2s rule, the
list-id rule and the references-and-keys rule of the table are not asked (the
others are): the topic opens with its names, its pkey2s and the ids of its
lists as they are, and each fault is said instead, an ERROR naming it:

| Fault | Logged |
|---|---|
| its pkey2s (`id`, the tkey, a name twice, ...) | *"Topic on disk opened as it was, with bad pkey2s: fix its schema, a new topic with them is refused"*, with `why` and `pkey2` |
| a `^` in its name or in the id of a hook or a file column, a hook id of `NAME_MAX` or more, a pkey2 of no column | *"Topic on disk opened as it was, with a name of its references or of its keys at fault: fix its schema, a new topic with it is refused"*, with `why` and `name` |
| the id of a list of its indexes past `NAME_MAX` (cut, as it always was) | *"Topic on disk opened as it was, the id of a list of its indexes cut to NAME_MAX: shorten its names, a new topic with them is refused"*, with `index_key`, `length` and `max` |

If the open refused it, the next open of a store that lived with it loses the
topic, with the CRITICAL *"Cannot create topic of the
schema"* -- an exit of a yuno whose `on_critical_error` exits. So the topic
runs as it ran:
a pkey2 `id` indexes nothing, and each node that it is meant to index logs *"cannot add
an instance to the pkey2 index"*, as before. A NEW topic with these faults is
refused, from C code too (up to 7.26.9 it was created), and so is every topic
inside the window of a peer's data. Fix the schema, or shorten the names:

```C
/*  the store has `items` on disk; the literal now gives it the pkey2 "id"  */
treedb_create_topic(tranger, "my_db", "items", 2, "", json_string("id"),
    json_pack("{s:{s:s, s:s, s:[s]}, s:{s:s, s:s, s:[s]}}",
        "id",   "header", "Id",   "type", "string", "flag", "persistent",
        "name", "header", "Name", "type", "string", "flag", "persistent"),
    0, FALSE, FALSE);   /* -> the topic, opened as before, and the ERROR "Topic on disk opened as it was, with bad pkey2s: ..." */

/*  the same call on a store with no `items` directory  */
/*  -> NULL, "Topic refused: bad pkey2s"  */
```

**Its schema is not saved nor applied while the fault is in it.**
`C_TREEDB`'s `save-schema` and `apply-schema` ask every topic of the draft as a
NEW one, because the open that follows creates it as one: a treedb that opened
with a fault on disk refuses a save or an apply that keeps it -- *"cannot save
the schema of '\<treedb>': topic '\<topic>' of its draft: \<why>, the treedb
would refuse it at its next open"*. The remedy is in the schema, the same as
for the literal: drop the pkey2 of no column, rename the hook or the `file`
column with the `^` (the references that hold it on disk were undecodable
already), with the topic's `topic_version` bumped as every change of its
columns needs. Then save and apply.

```bash
# the draft keeps `items` with the pkey2 "id": refused
ycommand -c 'command-yuno id=<yuno> service=treedbs command=save-schema treedb_name=my_db'
# -1 "...: cannot save the schema of 'my_db': topic 'items' of its draft: a pkey2 cannot be the pkey 'id', ..."
```

---

(treedb_check_new_topic)=
## [`treedb_check_new_topic()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L3252)

What [`treedb_create_topic()`](<#treedb_create_topic>) refuses of a NEW
topic, asked BEFORE anything is created: the name, the columns, the `file`
columns, a column both `hook` and `fkey`, the `id` column and the pkey2s (see
*What a new topic must be* there). The id of the lists of its indexes is not
asked: it holds the name of the tranger's gobj. And one rule that only this
function asks: a `hook` column is of type `dict` or `list` (or `object`,
`array`), an `fkey` column of type `dict`, `list` or `string` (or `object`,
`array`). `treedb_create_topic()` takes such a column, as it always did: a
store whose schema has one keeps its topic at the open. The columns are read
from a copy, so `jn_cols` is not changed.

A fault is logged as `treedb_create_topic()` logs it: an ERROR, and a WARNING
inside the window of a peer's data
([`treedb_set_peer_data()`](<#treedb_set_peer_data>)). `C_TREEDB` asks it of
each topic of a PEER's `open-treedb` schema, of a NEW topic that a PEER's
`create-topic` makes, and of each topic of a schema that `save-schema` or
`apply-schema` is about to publish, whoever asks (a WARNING for a peer, an
ERROR for C code, since SDK 7.27.0). A C caller's `open-treedb` and
`create-topic` are not asked it: they reach `treedb_create_topic()` as they
always did.

```C
int treedb_check_new_topic(
    hgobj       gobj,           // the gobj that logs
    const char  *treedb_name,
    const char  *topic_name,
    const char  *topic_tkey,
    json_t      *pkey2s,        // NOT owned, string or dict of string | [strings]
    json_t      *jn_cols,       // NOT owned, dict or list
    const char  **why
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that logs the fault. |
| `treedb_name` | `const char *` | The treedb, for the log. |
| `topic_name` | `const char *` | The name of the new topic. |
| `topic_tkey` | `const char *` | Its tkey, `""` or `NULL` for none. A pkey2 cannot be the tkey. |
| `pkey2s` | `json_t *` | Its secondary keys, not owned. `NULL`: none. |
| `jn_cols` | `json_t *` | Its columns, not owned: a dict or a list. |
| `why` | `const char **` | Where the cause goes (a static string), or `NULL`. |

**Returns**

`0` when the topic can be created, `-1` (logged, the cause in `*why` and in
the last message) when it is refused.

**Example**

```C
/*  a topic a peer hands, asked before anything is made  */
const char *why = NULL;
BOOL peer_data = treedb_set_peer_data(TRUE);    // a WARNING, not an ERROR
int ret = treedb_check_new_topic(gobj, "treedb_x", "devices", "",
    pkey2s,     // e.g. json_string("serial")
    cols,       // e.g. {"id": {...}, "serial": {...}, "place": {"type": "string", "flag": ["hook"], ...}}
    &why
);
treedb_set_peer_data(peer_data);
if(ret < 0) {
    /*  logged; why: "a hook column must be of type dict or list, an fkey
     *  one of type dict, list or string"  */
    return -1;
}
```

---

(treedb_check_file_hooks)=
## [`treedb_check_file_hooks()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L3306)

Each `file` column derives a hook of `__assets__` named `as_<topic>_<col>`
(see [File columns](#treedb-file-columns)). The name is ambiguous: the topic
`a` with the column `b_c` and the topic `a_b` with the column `c` both
derive `as_a_b_c`, and the second column then linked through the first
one's hook, onto the other topic's column. This function asks the `file`
columns of `topics` BEFORE they are created, and refuses:

- A hook name that does not fit `NAME_MAX` (it was cut): *"the names of the
  topic and of its 'file' column are too long for the name of their
  __assets__ hook"*.
- A hook that another `file` column derives too, of `topics` or one that the
  `__assets__` of `tranger` already has: *"two 'file' columns derive the same
  __assets__ hook (as_<topic>_<col>): rename one of them"*.

The log is *"Topic refused: its 'file' column has no __assets__ hook of its
own"*, with `why`, `topic_name` and `col`: an ERROR, and a WARNING inside the
window of a peer's data ([`treedb_set_peer_data()`](<#treedb_set_peer_data>)).
`C_TREEDB` asks it of the whole schema of a PEER's `open-treedb`, of
`save-schema` and `apply-schema` (whoever asks), and in a PEER's
`create-topic` against the hooks the open treedb has (since SDK 7.27.0). A
C caller's `open-treedb` and `create-topic` are not asked it.

```C
int treedb_check_file_hooks(
    hgobj       gobj,           // the gobj that logs
    json_t      *tranger,       // NOT owned, may be NULL
    const char  *treedb_name,
    json_t      *topics,        // NOT owned, [{"topic_name": name, "cols": dict or list}]
    const char  **why
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that logs the fault. |
| `tranger` | `json_t *` | The tranger whose `__assets__` hooks are asked too, not owned. `NULL`: none (a schema before its open). |
| `treedb_name` | `const char *` | The treedb, for the log. |
| `topics` | `json_t *` | Not owned: a list of `{"topic_name": <name>, "cols": <dict or list of columns>}`. A topic without a name is skipped. |
| `why` | `const char **` | Where the cause goes (a static string), or `NULL`. |

**Returns**

`0` when every `file` column has a hook of its own, `-1` (logged, the cause
in `*why` and in the last message) when not.

**Example**

```C
/*  the open treedb has the topic `a` with the `file` column `b_c`  */
json_t *topics = json_pack("[{s:s, s:{s:{s:s, s:s}, s:{s:s, s:s, s:[s,s,s,s]}}}]",
    "topic_name", "a_b",
    "cols",
        "id", "header", "Id", "type", "string",
        "c",  "header", "Pic", "type", "string",
              "flag", "fkey", "file", "writable", "persistent"
);
const char *why = NULL;
if(treedb_check_file_hooks(gobj, tranger, "treedb_x", topics, &why) < 0) {
    /*  why: "two 'file' columns derive the same __assets__ hook
     *  (as_<topic>_<col>): rename one of them"  */
}
json_decref(topics);
```

---

(treedb_delete_instance)=
## [`treedb_delete_instance()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L13647)

`treedb_delete_instance()` durably deletes ONE instance of a node — one value of a secondary key (`pkey2`). Its slot in that `pkey2` index goes, every md2 row of that `(id, pkey2 value)` is tombstoned on disk, and the instance leaves the hooks of its parents in memory: nothing writes it back, and a reopen does not bring it back. The primary `id` index is not touched: route only a NON-primary instance here. [`treedb_delete_node()`](<#treedb_delete_node>) deletes a whole key.

```C
int treedb_delete_instance(
    json_t      *tranger,
    json_t      *node,       // pure node borrowed from the index; consumed only on success
    const char  *pkey2_name,
    json_t      *jn_options  // owned, bool "ignore_snaps"
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger database instance. |
| `node` | `json_t *` | The instance as the `pkey2` index holds it. Borrowed: the index's reference goes on success only. |
| `pkey2_name` | `const char *` | Name of the secondary key that identifies the instance. |
| `jn_options` | `json_t *` | Owned. `ignore_snaps` skips the snapshot guard (not the immutable one). `force` does nothing here: a delete of an instance is never refused for its links (see below). |

**Returns**

Returns `0` on success, or a negative value if the deletion is refused or fails.

**Notes**

**Its links are moved in memory, never refused.** An fkey names the parent's
KEY, never one of its instances, so a reload links the primary instance of a
node alone, and hangs every child from the primary of its parent. A link made
at run time lands on the instance it is given, and the delete puts memory
where a reload puts it (new after 7.25.4):

- The instance leaves the hooks of its parents (every instance of each
  parent its fkeys name, found by pointer). When the primary of its key names
  that parent too, the primary takes its place: a hook holds one entry per
  child id, so it had kept the primary out.
- The children the instance holds go to the hooks of the primary. Their fkeys
  name the key, which is still there.

Nothing is written: the rows of the instance are tombstoned, and a record with
its fkeys cleared, if written, brings it back. Its fkeys stay as they are. An instance
that is also the primary (the same object in the primary index) stays the node
in memory, with its links.

In a topic with two `pkey2s`, the call looks at one of them only. It tombstones every row with that value, and an instance of those rows
stays in the index of the other `pkey2` until the next open. A save of that instance writes it again. So delete the value of
each `pkey2`, as `delete-node` of `C_NODE` does with a record that names the two:

```bash
delete-node topic_name=builds record={"id":"M","release":"r1","build":"b1"}
```

In 7.25.4 the instance stayed in the hooks of its parents. A delete of such a
parent without `force` was refused for an instance that was gone, and a forced
delete saved it back: its newest row, the primary of its key after a reopen.
And its children hung from no visible parent until a reload, so a delete of
the key did not see them and left their fkeys naming a parent that was gone.

```C
/*  kids x/v1 (the primary) and x/v2; parents O and P, P with instances v1
 *  (the primary) and v2. O.kids holds x/v2; P/v2.kids holds kid a.  */
treedb_delete_instance(tranger, x2, "version", 0);   // 0: O.kids is [] (or [x/v1],
                                                     //    when x/v1 names O too)
treedb_delete_instance(tranger, p2, "version", 0);   // 0: P/v1.kids holds a
treedb_delete_node(tranger, o, json_object());       // 0: O holds nothing
treedb_delete_node(tranger, p1, json_object());      // -1: has down links (a)
```

It refuses, before it tombstones or drops anything, when it cannot read every
row of the key: a row whose metadata cannot be read (*"Cannot delete instance,
cannot read every row of its key"*), or whose content cannot be read (*"Cannot
delete instance, a row of its key cannot be read"*: a row that cannot be read
cannot say whose instance it is). Until 7.25.4 it tombstoned what it had read,
dropped the slot, answered `0`, and the instance came back at the next open.

It tombstones the rows **oldest first**, and the first tombstone that fails
stops it: the delete answers `-1` (*"Cannot delete instance, a row of it
cannot be tombstoned: the instance stays, its newest rows alive"*, with
`rows` and `tombstoned`), and the instance stays in memory. A tombstone cannot
be taken back, but the newest row is still alive, so the next open loads the
instance as memory has it. The older rows tombstoned before the failure are
gone from its history. In 7.25.4 it tombstoned newest first, went on after a
failure, answered `0` and dropped the instance, which came back at the next
open from an OLDER row. (new after 7.25.4)

```C
// Delete the release "1.2.0" of yuno "gate1" (topic `yunos`, pkey2 `yuno_release`)
json_t *inst = treedb_get_instance(tranger, "treedb_yuneta_agent", "yunos",
    "yuno_release", "gate1", "1.2.0");
if(inst && treedb_delete_instance(tranger, inst, "yuno_release", 0) < 0) {
    // refused: immutable, a snapshot holds it, a row of the key cannot be read,
    // or a row cannot be tombstoned (logged); the instance is still there
}
```

A record marked immutable (`` __md_treedb__`immutable ``, see
[`treedb_set_node_immutable()`](<#treedb_set_node_immutable>)) is refused and
`force` does NOT override it.

The function tombstones every md2 row of this `(id, pkey2 value)`, so it
refuses an instance that a snapshot holds a record of: *"cannot delete
instance, a snapshot still holds it"*. It does not read the tag the node
carries in memory — a save is untagged, so an instance updated after a shot
carries 0 while the record the snap froze is still under it. It reads the
records of the key instead and keeps the ones of this instance (which
instance a record belongs to is a FIELD, so that walk reads the content of
the record). `ignore_snaps` overrides this guard, and `force` does not
(since after 7.24.1. Before, it did). It is the twin of the one
[`treedb_delete_node()`](<#treedb_delete_node>) has for a whole key.

For a C caller the refusal is an ERROR with a stack. Inside the window of a
peer's data ([`treedb_set_peer_data()`](<#treedb_set_peer_data>)), which the
commands of C_NODE and the `delete-*` commands of the agent open, it is a
WARNING: the caller asked for what a snapshot keeps. Both write the cause in
the last message, which the agent's commands answer:

```C
BOOL peer = treedb_set_peer_data(TRUE);
treedb_delete_instance(tranger, node, "version", NULL);   // -1, a WARNING
treedb_set_peer_data(peer);
gobj_log_last_message();
// "Cannot delete 'item-9' version 'v9' of topic 'items': a snapshot still holds it"
```

Up to 7.34.43 the WARNING left the last message empty, so a caller inside the
window answered no cause.

---

(treedb_delete_node)=
## [`treedb_delete_node()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L12791)

The `treedb_delete_node()` function deletes a node from the tree database. If the node has existing links, the deletion will fail unless the 'force' option is enabled.

```C
int treedb_delete_node(
    json_t *tranger,
    json_t *node,       // NOT owned: borrowed from the index, whose reference goes on success
    json_t *jn_options  // bool "force" (unlink children), bool "ignore_snaps"
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the tranger database instance. |
| `node` | `json_t *` | The node to be deleted: the pure node as the index holds it. It is **borrowed**, never the caller's own reference: do not decref it, before or after. On success, the index's reference is released with the key. On a refusal, the node is left as it was, still indexed. |
| `jn_options` | `json_t *` | A JSON object containing options for deletion. `force` unlinks the children and the parents first (without it, a node with links is refused). `ignore_snaps` deletes a node a snapshot holds a record of. |

**Returns**

Returns 0 on success, or a negative error code if the deletion fails.

**Notes**

If the node has existing links and 'force' is not enabled, [`treedb_delete_node()`](<#treedb_delete_node>) will fail.

**Every instance of the key is looked at.** The delete takes the key whole,
every instance of it on disk, and each instance is a node of its own in memory:
a link made at run time lands on the instance it is given. So the guard counts
the children of every instance, and the parents of every instance that a hook
holds (found by pointer). Without `force` a child or a parent of any of them
refuses the delete (*"Cannot delete node: has down links"* / *"has up
links"*). With `force` every child is unlinked and saved (a child that two
instances hold through one hook is one link, unlinked once), and every other
instance is taken out of the hooks that hold it, in memory: nothing else of it
moves, its key goes. An fkey of an instance that no hook holds links nothing
in memory, and does not refuse the delete. A delete that is refused puts all
of it back. In 7.25.4 the delete looked at the node it was given alone: a
child of another instance kept naming the deleted key (*"Node not found"* at
the next open), and another instance stayed in the hook of its parent, where a
forced delete of that parent saved it back into the deleted key, which was
back after a reopen (new after 7.25.4).

```C
/*  P/v1 is the primary; kid a hangs from P/v2 only  */
treedb_delete_node(tranger, p1, json_object());                     // -1: has down links
treedb_delete_node(tranger, p1, json_pack("{s:b}", "force", 1));   // 0: a["parent"] is ""

/*  x/v1 is the primary, hanging from nothing; x/v2 hangs from O2  */
treedb_delete_node(tranger, x1, json_object());                     // -1: has up links
treedb_delete_node(tranger, x1, json_pack("{s:b}", "force", 1));   // 0: O2.kids is []
```

**An instance of a child that NAMES the node is a down link, held or not.** An
instance of a child inherits the fkeys of its primary at its create, and a
hook holds one object per child id: so an instance can name the node with no
hook holding it. The guard counts them, in the child topics with pkey2s (a
topic without pkey2s has one node per key, which the hook holds when it names
the node: nothing more is looked at). Without `force` they refuse the delete
(*"Cannot delete node: has down links"*, with `children` and
`unheld_instances`). With `force` each one stops naming the node and is saved,
before the children are unlinked. None of those saves, nor the saves of the
children, is a write of the child that the caller asked for: the instance that
wrote the newest record of each key they touch before the delete writes it
again, last, so the next reload takes the same primary as without the
delete. A delete that is refused puts them back, and keeps the newest record of
each key where it was too. In 7.25.4 the child the delete unlinked last was
the primary of the next reload, over a new instance created after it. And
the delete did not see the instances that no hook holds: it went without
`force`, and they named a node that is gone (*"Node not found"*
at the next open, once one of them was the newest record of its key). And a
forced delete saved a child it unlinked through one hook with its ref of
another hook still there.

```C
/*  a/v1 moved from P to Q (a relink moves the instance it is given);
 *  a/v2 still names P, and P's hooks hold nothing  */
treedb_delete_node(tranger, P, json_object());                     // -1: has down links
treedb_delete_node(tranger, P, json_pack("{s:b}", "force", 1));   // 0: a/v2["parent"] is ""
    // after a reopen a/v1 -- it wrote the newest record of a -- is the primary, in Q
```

**A key that only the secondary indexes hold** is deleted whole, quietly. With a
snap active the primary index holds what the snap tagged, and a key created
after the snap has instances and no primary. Up to 7.25.4 its delete logged
*"delete_primary_node() FAILED"*, with a stack, on a delete that went.

**Every child a hook holds is a down link, whatever its id.** A topic without
hooks keeps any id (an id that holds `^`, or one of `NAME_MAX` bytes), and such
a child hangs from its parent like any other. A delete without `force` is
refused (*"Cannot delete node: has down links"*), and a forced delete unlinks
it. In 7.25.4 a dict hook did not count a child whose id holds two `^`: the
parent was deleted, forced or not, and the child's fkey named a node that is
gone, also after a reopen (*"Node not found"*).

```C
/*  users has no hooks: "u^1" is a valid id; u^1 hangs from P1 (owners.members)  */
treedb_delete_node(tranger, p1, json_object());                     // -1: has down links
treedb_delete_node(tranger, p1, json_pack("{s:b}", "force", 1));   // 0: u^1["owner"] is ""
```

**A node whose child topic did not load whole is not deleted**, forced or not:
a topic one of its hooks holds has keys that did not load (see [A topic that
did not load whole](<#treedb-topic-not-loaded-whole>)), a child that did not
load can name the node, and memory does not know it. The delete answers `-1`
with *"Cannot delete node: a topic its hooks hold did not load whole, a child
that did not load may hang from it"* (`child_topic`), and nothing moves.
Repair or delete the key that did not load, then delete the node (new after
7.25.4. Before, the node was deleted and that child named a parent that is gone).

```C
/*  boxes.things hooks things.box; the key of the thing t2, linked to b1, did not load  */
treedb_delete_node(tranger, b1, json_pack("{s:b}", "force", 1));   // -1, b1 and t1 as they were
```

**With `force`, a delete that is refused changes nothing.** A child whose
unlink cannot be saved stays linked, and the delete is refused (*"Cannot
delete node: still has down links"*). A key that cannot be deleted refuses it
too (*"Cannot delete node"*). Then the children that were unlinked and saved
before the refusal are put back as they were (a list fkey keeps its order,
and each child goes back to its place in the hooks), and saved again. The node
keeps its parents in memory, and no event of the delete is told.

When the delete goes through, the events of its unlinks are told after the
node has left the indexes, and before `EV_TREEDB_NODE_DELETED`. A subscriber
that looks the node up by its id finds nothing. Until the delete returns, a
save of the node is refused (*"Cannot save a node that is being deleted"*),
from these callbacks and from the one of `EV_TREEDB_NODE_DELETED`: its key is
gone, and if written, a record in it brings the node back from the disk.

```C
/*  gina hangs from legal; the callback of the treedb saves legal when it
 *  is told EV_TREEDB_NODE_UNLINKED                                        */
treedb_delete_node(tranger, legal, json_pack("{s:b}", "force", 1));   // 0
/*  told: EV_TREEDB_NODE_UNLINKED (gina), EV_TREEDB_NODE_UPDATED (gina),
 *  EV_TREEDB_NODE_DELETED (legal). The save in the callback answered -1,
 *  and legal is not on disk.                                              */
```

In 7.25.4, a child whose unlink failed to save did not stop the delete:
its record on disk kept naming the deleted node. And a key whose delete
failed left the node unlinked from its parents in memory, and every child
unlinked on disk.

A child that cannot be saved again stays unlinked, in memory as on disk, and
an ERROR names it: *"A refused delete cannot put back a child it had
unlinked: the child stays unlinked, in memory as on disk"*. Its unlink stays,
so its events are told: `EV_TREEDB_NODE_UNLINKED` (or the parent's
`EV_TREEDB_NODE_UPDATED`, without link events) and the `EV_TREEDB_NODE_UPDATED`
of the child. The delete answers `-1` all the same.

```C
/*  finance hangs from board; audit, bob and carol hang from finance;
 *  the files of the key of carol are read-only                            */
treedb_delete_node(tranger, finance, json_pack("{s:b}", "force", 1));    // -1
/*  audit and bob were unlinked and saved before carol failed: both are
 *  linked to finance again, on disk too, and bob's fkey keeps its order.
 *  finance still hangs from board. No event was told.                     */
```

A node that a snapshot holds a record of is refused (*"cannot delete node, a
snapshot still holds it"*) unless `ignore_snaps` is given. The refusal is a
WARNING inside the window of a peer's data, and an ERROR for a C caller. The
last message gets the cause in both cases: *"Cannot delete 'gate.main' of topic
'configurations': a snapshot still holds it"* (see
[`treedb_delete_instance()`](<#treedb_delete_instance>)). **`force` does not
override that** (since 7.25.0): `force` means "unlink the
children" and nothing else. It used to mean both, and the two callers that
force every delete to get the first -- the agent's `delete-yuno` and the
gobj-ui topic table -- switched the snapshot guard off with it.

```C
/*  a node with children, that no snap holds  */
treedb_delete_node(tranger, node, json_pack("{s:b}", "force", 1));

/*  a node a snap froze: deleting it breaks that snap's rollback  */
treedb_delete_node(tranger, node, json_pack("{s:b, s:b}",
    "force", 1, "ignore_snaps", 1));
```

A record marked immutable (`` __md_treedb__`immutable ``, see
[`treedb_set_node_immutable()`](<#treedb_set_node_immutable>)) is refused and
`force` does NOT override it.

---

(treedb_delete_topic)=
## [`treedb_delete_topic()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L3822)

Deletes a topic from the TreeDB identified by `treedb_name`. The topic and all its associated data will be permanently removed.

```C
int treedb_delete_topic(
    json_t  *tranger,
    const char  *treedb_name,
    const char  *topic_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger database instance. |
| `treedb_name` | `const char *` | Name of the TreeDB from which the topic will be deleted. |
| `topic_name` | `const char *` | Name of the topic to be deleted. |

**Returns**

Returns `0` on success, or a negative error code if the operation fails.

**Notes**

Make sure that the topic does not contain critical data before calling [`treedb_delete_topic()`](<#treedb_delete_topic>).

A topic created with `system_topic = TRUE` (see [`treedb_create_topic()`](<#treedb_create_topic>))
is refused. There is no `force` override.

---

(treedb_file_ext)=
## [`treedb_file_ext()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L18968)

The extension a blob is stored with, derived from its mime type: it is what a web server reads to set the `Content-Type`, so it is taken from the type stored and never from the name given.

```C
const char *treedb_file_ext(
    const char  *content_type
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `content_type` | `const char *` | A mime type. |

**Returns**

A static string without the dot: `jpg`, `png`, `webp`, `gif`, `pdf`, `mp4`, `webm`, `mov`, `ogv`, `mkv`, `mp3`, `m4a`, `ogg`, `wav`, `weba`, `flac`, `gz` (`application/gzip` and `application/x-gzip`, 7.34.31+), `xz` (`application/x-xz`, 7.34.31+). `bin` for an empty or unknown type.

**Example**

```C
treedb_file_ext("video/quicktime");    /* "mov" */
treedb_file_ext("text/plain");         /* "bin" */
```

---

(treedb_gc_files)=
## [`treedb_gc_files()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L22694)

The garbage collector of the bytes of `file` columns. It takes every asset of `__assets__` that **no live node, no instance of one, and no snapshotted version of a node** links (row and bytes), and every blob of `.blobs/` that no row names (what an interrupted write leaves: the blob goes down before the index node). Never automatic: `treedb_delete_node()` with `force` UNLINKS the children instead of deleting them, so an unlinked asset is a normal intermediate state of a bulk operation. It reads the snapshots on disk, which makes the answer conservative. The command is C_NODE's `gc-assets`.

```C
json_t *treedb_gc_files(
    json_t      *tranger,
    const char  *treedb_name,
    BOOL        dry_run
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger of the treedb. |
| `treedb_name` | `const char *` | The treedb. |
| `dry_run` | `BOOL` | `TRUE`: take nothing, answer what a run without `dry_run` takes. |

**Returns**

The list of asset ids taken (or, with `dry_run`, to be taken), **yours** to decref. `NULL` with *"__assets__ index not found"* logged when the treedb has no `__assets__` topic.

`NULL`, and **nothing taken** -- no asset row, and not even the blobs no row names -- when the gc is refused. It refuses:

- while a **snap is active** in any treedb of the tranger. The nodes in memory are then the snap's photo: a node written after the snap is not there, and the asset it links reads as linked by nobody. *"gc refused: a snap is active, the nodes in memory are its photo and not the live links (deactivate it first)"*. Up to 7.25.4 (since 7.18.1) the gc took the row and the bytes of such an asset, a live node's on disk.
- while **a topic of the store with a `file` column is open in no treedb** (7.45.0+). What its records link is not in memory, and the gc took its files. It can be a topic of a closed treedb, a topic that the schema does not name any more, or a topic that `create-topic` made and that no treedb opened after a restart. *"gc refused: a topic of this store with files is not open, its links are unknown: open its treedb, or delete the topic if it is gone (see the log)"*. The ERROR before it gives the name of the topic (*"a topic with files is open in no treedb: the assets that its records link are unknown"*, `topic_name`). Open its treedb. If the topic has no use any more, delete it from the store, with the `delete-topic` of the `C_TRANGER` of that store: `command-yuno id=<id> service=tranger_treedb_items command=delete-topic topic_name=photos force=1`. The backup of a topic (`.bak`) does not count.
- when what the snapshots hold cannot be read whole: a tagged record of an existing snap whose content is not an object, a key of a topic with a `file` column whose records do not load (*"cannot read every instance of a topic: the assets a snapshot holds are unknown"*), or a `__snaps__` that did not load whole. The log says which, and *"gc refused: cannot tell which assets a snapshot links"*. Such a record can name any blob, so no asset is taken. Until 7.25.4, the gc took the ones it was not able to see held. [`treedb_delete_node()`](<#treedb_delete_node>) of an `__assets__` node refuses in the same case: *"cannot delete asset, cannot tell which assets a snapshot links (see the log)"*.
- when a topic that links assets, or `__assets__`, in any treedb of the tranger, did not load whole (see [A topic that did not load whole](<#treedb-topic-not-loaded-whole>)): a node that did not load links its asset all the same, so the live links are unknown (*"gc refused: a topic that links assets did not load whole, the live links are unknown"*). This holds after a restart too: a key whose files were damaged while the yuno was down fails its load the same way.

**The delete of one asset asks the same questions** (7.45.0+). [`treedb_delete_node()`](<#treedb_delete_node>) of an `__assets__` node
answers `-1` in each of these four cases, with `force` too: *"cannot delete asset, a snap is active, ..."*. Up to 7.44.5 it asked only for
the snapshots, so with a snap active it deleted an asset that a node written after the snap links.

**Only the master collects.** In a replica the two functions of the gc answer `NULL`, with the ERROR *"Only master can collect the files"*
(7.45.0+). The files of a replica are the files of its master.

**An instance holds its asset.** After a reopen only the primaries are linked,
so the hooks of `__assets__` do not show what the other instances of a node
name: the gc reads the `file` columns of every node the secondary indexes hold
(in the topics with pkey2s), and holds what they name. Up to 7.25.4 it took the
asset of an instance that is not the primary, row and bytes. Once that
instance was the newest record of its key, the reload said *"Node not found"*.

```C
/*  docs has pkey2 `version`: d/v1 holds photo A, d/v2 (the primary) photo B  */
json_t *taken = treedb_gc_files(tranger, "my_db", FALSE);   // []: A is d/v1's
```

A refusal takes nothing, not even the blobs no row names. [`treedb_gc_files2()`](<#treedb_gc_files2>) sweeps those blobs on a refusal too, and says which blobs it took. What to do after a refusal: see *What the operator does* under [`treedb_open_db()`](<#treedb_open_db>).

**Example**

```C
json_t *would = treedb_gc_files(tranger, "treedb_myapp", TRUE);
if(!would) {
    /* refused (logged): nothing was taken, see gobj_log_last_message() */
}
/* ["3f1c...", "9a0b..."]: look at them before running it for real */
JSON_DECREF(would)
```

---

(treedb_gc_files2)=
## [`treedb_gc_files2()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L22723)

The same gc as [`treedb_gc_files()`](<#treedb_gc_files>), answered as a **report** that says what a refusal still did. The blobs of `.blobs/` that no row names need no link nor snapshot to be judged -- nothing can lead to them -- so they are swept (or listed, `dry_run`) even when the asset rows are refused, and the report names them. For a command that must answer everything it deleted (C_NODE's `gc-assets`).

```C
json_t *treedb_gc_files2(
    json_t      *tranger,
    const char  *treedb_name,
    BOOL        dry_run
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger of the treedb. |
| `treedb_name` | `const char *` | The treedb. |
| `dry_run` | `BOOL` | `TRUE`: take nothing, answer what a run without `dry_run` takes. |

**Returns**

A dict, **yours** to decref:

| Key | Type | Description |
|---|---|---|
| `dry_run` | bool | The `dry_run` of the call. |
| `refused` | string | Only when the asset rows were refused: why (the same text [`treedb_gc_files()`](<#treedb_gc_files>) logs). |
| `assets` | list | The ids of the asset rows taken, or, with `dry_run`, to be taken. `[]` when refused. |
| `blobs` | list | The ids of the blobs no row names that were taken, or, with `dry_run`, to be taken -- on a refusal too. An id already in `assets` is not repeated. |
| `blobs_refused` | string | Only when the sweep refused too: *"gc: the blobs are not swept, __assets__ did not load whole"* (otherwise, the bytes of a row that did not load read as bytes no row names). |

`NULL` only on an error, logged: *"__assets__ index not found"*.

On a refusal with blobs taken it also logs, as info, *"gc: the asset rows were refused; blobs no row names were taken"* (dry run: *"would be taken"*) with their ids.

**Example**

```C
json_t *report = treedb_gc_files2(tranger, "treedb_items", FALSE);
/*
 *  {"dry_run": false,
 *   "refused": "gc refused: a snap is active, the nodes in memory are its photo ...",
 *   "assets": [],
 *   "blobs": ["0123...cdef"]}
 */
const char *refused = kw_get_str(gobj, report, "refused", 0, 0);
if(refused) {
    /* answer the refusal, AND the blobs of report["blobs"] that were taken */
}
JSON_DECREF(report)
```

---

(treedb_get_id_index)=
## [`treedb_get_id_index()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L1199)

`treedb_get_id_index()` retrieves the index of node IDs for a given topic in a TreeDB instance.

```C
json_t *treedb_get_id_index(
    json_t      *tranger,
    const char  *treedb_name,
    const char  *topic_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the `tranger` instance managing the TreeDB. |
| `treedb_name` | `const char *` | Name of the TreeDB instance. |
| `topic_name` | `const char *` | Name of the topic whose ID index is to be retrieved. |

**Returns**

A JSON object containing the ID index of the specified topic. WARNING: The returned object is NOT owned by the caller.

**Notes**

The returned JSON object must not be modified or freed by the caller.

---

(treedb_get_instance)=
## [`treedb_get_instance()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L16880)

`treedb_get_instance()` retrieves a specific node instance from a TreeDB topic using both primary and secondary keys.

```C
json_t *treedb_get_instance(
    json_t       *tranger,
    const char   *treedb_name,
    const char   *topic_name,
    const char   *pkey2_name, // required
    const char   *id,         // primary key
    const char   *key2        // secondary key
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger database instance. |
| `treedb_name` | `const char *` | Name of the TreeDB database. |
| `topic_name` | `const char *` | Name of the topic within the TreeDB. |
| `pkey2_name` | `const char *` | Name of the secondary key field (required). |
| `id` | `const char *` | Primary key of the node instance. |
| `key2` | `const char *` | Secondary key of the node instance. |

**Returns**

Returns a pointer to a `json_t` object representing the requested node instance. The returned object is NOT owned by the caller and must not be modified or freed.

**Notes**

If the specified instance does not exist, `NULL` is returned. Use [`treedb_get_node()`](<#treedb_get_node>) if only the primary key is needed.

**The instance of the primary IS the primary.** When `key2` is the pkey2
value of the primary, the pointer returned is the node that
[`treedb_get_node()`](<#treedb_get_node>) returns, with its links, after a
create, a save and a reopen alike. Up to 7.25.4 a reopen built that slot from
its own record: a second object with no links, until the first save of the
primary re-pointed it. An update through it after a restart changed a copy the
primary never saw, and the next save of the primary wrote the old values back
over the new ones. That save also dropped the copy, and a caller still holding
the pointer held freed memory (new after 7.25.4).

```C
/*  after a reopen, x/v2 is the primary of x  */
json_t *x = treedb_get_node(tranger, "my_db", "kids", "x");
json_t *inst = treedb_get_instance(tranger, "my_db", "kids", "version", "x", "v2");
/*  inst == x: an update through inst is an update of x, saved once  */
treedb_update_node(tranger, inst, json_pack("{s:s}", "note", "A"), TRUE);
```

It holds with more than one pkey2 (a save never takes the slot the primary
holds, see [`treedb_save_node()`](<#treedb_save_node>)), and for a key that
has instances and no primary -- what a snap active shows of a key created
after it: the create that makes the primary takes the slot of its value, where
up to 7.25.4 the slot kept the loaded object, a second one of the same
instance.

```C
/*  snap s1 active; P was created after it: P/v2 is loaded, P has no primary  */
json_t *P = treedb_create_node(tranger, "my_db", "parents",
    json_pack("{s:s, s:s}", "id", "P", "version", "v2"));
treedb_get_instance(tranger, "my_db", "parents", "version", "P", "v2");   // P
```

---

(treedb_get_node)=
## [`treedb_get_node()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L16837)

Retrieves a node from the TreeDB using its primary key. The function returns a reference to the node stored in the database, which must not be modified directly.

```C
json_t *treedb_get_node(
    json_t       *tranger,
    const char   *treedb_name,
    const char   *topic_name,
    const char   *id
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the TimeRanger database instance. |
| `treedb_name` | `const char *` | The name of the TreeDB from which to retrieve the node. |
| `topic_name` | `const char *` | The topic within the TreeDB that contains the node. |
| `id` | `const char *` | The primary key of the node to retrieve. |

**Returns**

A reference to the requested node as a `json_t *`. The returned node must not be modified directly.

**Notes**

The returned node is not owned by the caller and must not be modified or freed. Use [`treedb_update_node()`](<#treedb_update_node>) to modify the node safely.

**Which instance is the primary of a key with `pkey2s`.** A key with a
secondary key (`pkey2s`) has one node per pkey2 value, its instances. This
function returns one of them, the primary. Only a reload of the treedb
changes which instance it is:

- At the open, the primary of each key is its newest record (the highest
  `rowid`), whatever its pkey2 value. With a snap active, it is the newest
  record that the snap tagged.
- At run time, a create of a new instance does not change the primary. A key
  loaded from disk keeps the instance of the open. A key created in this
  session keeps its first instance.
- A save of an instance ([`treedb_update_node()`](<#treedb_update_node>) with
  `save`) does not change the primary either. But its record is now the
  newest of the key, so after the next open that instance is the primary,
  also when its version is older.

So the primary is not the highest version. When the order of the versions
matters, read every instance with
[`treedb_list_instances()`](<#treedb_list_instances>) and compare them. The
agent does this: `find-new-yunos` takes the highest version of each binary
and configuration from their instances, and `deactivate-snap` writes the
highest release of each yuno again just before its reload, so that the
reload makes it the primary. Since 7.34.43 the commands that write a binary
or a configuration also write its highest version again after a lower one
([The highest version stays on top](#yuneta-agent-highest-version-on-top)).
The pre-v7 treedb had the same rule.

```C
/*  topic "binaries": pkey "id", pkey2s "version"  */
treedb_create_node(tranger, "db", "binaries", json_pack("{s:s, s:s}", "id", "logcenter", "version", "7.34.3"));
treedb_create_node(tranger, "db", "binaries", json_pack("{s:s, s:s}", "id", "logcenter", "version", "7.34.0"));
treedb_create_node(tranger, "db", "binaries", json_pack("{s:s, s:s}", "id", "logcenter", "version", "7.34.5"));
treedb_get_node(tranger, "db", "binaries", "logcenter");    // 7.34.3, the first one created

json_t *old = treedb_get_instance(tranger, "db", "binaries", "version", "logcenter", "7.34.0");
treedb_update_node(tranger, old, json_pack("{s:s}", "description", "x"), TRUE);
treedb_get_node(tranger, "db", "binaries", "logcenter");    // still 7.34.3

/*  treedb_close_db() and treedb_open_db()  */
treedb_get_node(tranger, "db", "binaries", "logcenter");    // 7.34.0: its record is the newest
```

The test `tests/c/tr_treedb_update_instance` checks these four answers.

**Give a topic only one secondary key.** `pkey2s` takes a list, and each name
of it has its own index. But the treedb does not keep two of them in step:

- A create whose value of the second key exists already does not put the new
  instance in that index. The reload does.
- A delete of an instance by one of the keys deletes every record with that
  value of the key, also the ones that differ in the other key.
- The deleted instance stays in the index of the other key until the reload.

When two columns identify an instance, make one column of both:

```C
/*  not 'pkey2s': ['version', 'platform']  */
'pkey2s': 'release',        // "7.45.0-debian13"
```

---

(treedb_get_topic_hooks)=
## [`treedb_get_topic_hooks()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L18820)

Retrieves a list of column names that are hooks in the specified topic of the `treedb_name` tree database.

```C
json_t *treedb_get_topic_hooks(
    json_t      *tranger,
    const char  *treedb_name,
    const char  *topic_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the tranger database instance. |
| `treedb_name` | `const char *` | The name of the tree database containing the topic. |
| `topic_name` | `const char *` | The name of the topic whose hook columns are to be retrieved. |

**Returns**

A JSON array containing the names of the columns that are hooks in the specified topic. The returned JSON object is NOT owned by the caller.

**Notes**

Hooks define relationships between nodes in the tree database. Use [`treedb_get_topic_links()`](<#treedb_get_topic_links>) to retrieve foreign key links instead.

---

(treedb_get_topic_links)=
## [`treedb_get_topic_links()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L18779)

`treedb_get_topic_links()` returns a list of column names that are foreign key links in the specified topic of a TreeDB.

```C
json_t *treedb_get_topic_links(
    json_t      *tranger,
    const char  *treedb_name,
    const char  *topic_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the TimeRanger database instance. |
| `treedb_name` | `const char *` | The name of the TreeDB to query. |
| `topic_name` | `const char *` | The name of the topic whose foreign key links are to be retrieved. |

**Returns**

A JSON array containing the names of the columns that are foreign key links in the specified topic. The returned JSON object is not owned by the caller.

**Notes**

The function provides insight into the schema of a topic by identifying its foreign key relationships. The returned list must not be modified or freed by the caller.

---

(treedb_history_cut)=
## [`treedb_history_cut()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L21777)

The `treedb_history_cut()` function says where the old files of a key can be cut, in a
topic that is a [history](#treedb-history-topic). A file with a record that a snapshot
holds must stay, and so must the file with the record that is the node now. A clock that went
back for a while leaves that record in an old file.
[`tranger2_delete_key_files()`](#tranger2_delete_key_files) does not look at the snapshots
nor at the nodes, so ask this function first.

```C
json_int_t treedb_history_cut(
    json_t      *tranger,
    const char  *topic_name,
    const char  *key,
    json_int_t  cut
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A pointer to the TimeRanger database instance. |
| `topic_name` | `const char *` | The topic, with `'history': true` in its schema. |
| `key` | `const char *` | The key, which is the `id` of the node. |
| `cut` | `json_int_t` | Where you want to cut, in the unit of `t` of the topic. |

**Returns**

- The same `cut`, when no record before it must stay.
- The time of the first record before `cut` that a snapshot holds, or that is the node. The
  files go from the oldest one, in order, so the ones after a file that stays wait with it.
- `-1` (logged), when the snapshots or the records cannot be read. Then delete nothing.

**Example**

```C
json_int_t before = tranger2_period_start("%Y", time_in_seconds(), 5);
json_int_t cut = treedb_history_cut(tranger, "users_accesses", "ana@example.com", before);
if(cut > 0) {
    tranger2_delete_key_files(tranger, "users_accesses", "ana@example.com", (uint64_t)cut);
}
```

**Notes**

It reads the metadata of the records of the key before `cut`, and not their content. With
no snapshot in the treedb it reads nothing. `C_TRANGER` calls it for each key in
[`keep_periods`](#c-tranger-keep-periods). Test: `tests/c/c_tranger/test_c_tranger_history.c`.

---

(treedb_import_files)=
## [`treedb_import_files()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L22961)

The second door of `file` columns: a directory already on the node becomes N assets in one call, with no bytes on the wire. It creates index nodes in `__assets__` and links nothing. It **answers the map `path -> id`**, so the loader can link what it imported (where a file came from is a fact of the load, not of the asset). The command is C_NODE's `import-assets`.

It is confined to `import_root`, and an empty root means **refused** -- a call that reads a path is a call that reads anything on the node. The confinement is resolved, not only spelled: a `source_dir` with `..`, or one that resolves out of `import_root` through a symlink, is refused.

```C
json_t *treedb_import_files(
    json_t      *tranger,
    const char  *treedb_name,
    const char  *import_root,
    const char  *source_dir,
    BOOL        dry_run,
    const char  *uploaded_by
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger of the treedb. |
| `treedb_name` | `const char *` | The treedb. |
| `import_root` | `const char *` | The only tree it is allowed to read. Empty: refused. |
| `source_dir` | `const char *` | Directory under `import_root` to import, walked recursively. |
| `dry_run` | `BOOL` | `TRUE`: store nothing, answer what a run without `dry_run` imports. |
| `uploaded_by` | `const char *` | Kept in each asset node. |

**Returns**

`{"source_dir", "dry_run", "imported", "would_import", "skipped", "failed", "bytes", "files": {"<relative path>": "<id>"}}`, **yours**. `NULL` with the cause in `gobj_log_last_message()` when refused (no root, `..`, not a directory, out of the root).

**Example**

```C
json_t *result = treedb_import_files(
    tranger, "treedb_myapp",
    "/yuneta/store/myapp", "photos/site-1",
    FALSE, "yuneta"
);
/* result.files: {"photos/site-1/hall-1.jpg": "ba7816bf..."} */
JSON_DECREF(result)
```

---

(treedb_col_name_is_identifier)=
## [`treedb_col_name_is_identifier()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L1188)

`treedb_col_name_is_identifier()` tells whether a name follows the name rule of a **column**: a column id, a hook or an fkey. Since SDK 7.26.9.

```C
BOOL treedb_col_name_is_identifier(
    const char *name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `name` | `const char *` | The name to check. `NULL` is refused. |

**Returns**

`TRUE` when `name` is not empty and holds no path delimiter `` ` ``. `FALSE` otherwise.

**Notes**

A column is a key of the records and a segment of the kw paths the treedb builds (`` topics`<topic>`cols`<col> ``), never a directory: so `/`, `.` and `..` are allowed in it. A treedb or topic name is a directory too, and follows the stricter [`tranger2_name_is_identifier()`](<#tranger2_name_is_identifier>). [`treedb_open_db()`](<#treedb_open_db>) leaves out a topic with a column that breaks this rule, and [`treedb_link_nodes()`](<#treedb_link_nodes>) and the other functions that take a hook or an fkey refuse it with ``Invalid column name: empty or '`' not allowed``.

```C
treedb_col_name_is_identifier("departments");   // TRUE
treedb_col_name_is_identifier("kids/all");      // TRUE: a column is not a directory
treedb_col_name_is_identifier("..");            // TRUE: a hook ".." links (looked up by key)
treedb_col_name_is_identifier("a`b");           // FALSE: the path delimiter
treedb_col_name_is_identifier("");              // FALSE
```

---

(treedb_is_treedbs_topic)=
## [`treedb_is_treedbs_topic()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L1119)

`treedb_is_treedbs_topic()` checks if a given topic belongs to the internal system topics of a TreeDB instance.

```C
BOOL treedb_is_treedbs_topic(
    json_t      *tranger,
    const char  *treedb_name,
    const char  *topic_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger instance managing the TreeDB. |
| `treedb_name` | `const char *` | Name of the TreeDB instance to check. |
| `topic_name` | `const char *` | Name of the topic to verify. |

**Returns**

Returns `TRUE` if the topic is an internal system topic of the TreeDB, otherwise returns `FALSE`.

**Notes**

System topics include `__snaps__` and `__graphs__`.

---

(treedb_link_nodes)=
## [`treedb_link_nodes()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L16390)

The `treedb_link_nodes()` function establishes a hierarchical relationship between a parent node and a child node using the specified hook.

```C
int treedb_link_nodes(
    json_t      *tranger,
    const char  *hook,
    json_t      *parent_node,    // NOT owned, pure node
    json_t      *child_node      // NOT owned, pure node
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the tranger database instance. |
| `hook` | `const char *` | The name of the hook defining the relationship between the parent and child nodes. |
| `parent_node` | `json_t *` | The parent node to which the child node will be linked. This parameter is not owned by the function. |
| `child_node` | `json_t *` | The child node that will be linked to the parent node. This parameter is not owned by the function. |

**Returns**

Returns `0` on success, or a negative error code if the operation fails.

**Notes**

The function does not take ownership of `parent_node` or `child_node`. Make sure that both nodes exist and are valid before calling [`treedb_link_nodes()`](<#treedb_link_nodes>).

**A link writes the CHILD, and only when the child moved.** The persistent
half of a relationship is the child's `fkey`. The parent's `hook` is in
memory and is rebuilt at the next load. So a link that only fills a hook
writes nothing: that is the ordinary case of a second instance of a node,
which inherits the fkey of the instance before it (the ref names the
parent's **id**, shared by both instances) while the hook of the new parent
is empty. Such a link logs nothing either (up to 7.25.4 it warned *"Parent
ref already in child fkey"*, once per `create-yuno` of a new release). When no
other instance of the parent's key explains the ref -- none holds the child,
and the parent is not a new instance with an empty hook -- the hook LOST a
child its fkey names: the link puts it back and warns *"Parent hook had lost a
child its fkey names: repaired"*. A link asked twice, with nothing to move on either side, writes
nothing and publishes nothing, and it warns (*"Parent ref already in child
fkey, skipping duplicate"*). The link EVENT follows either side: filling a
hook is a new relationship in memory even when nothing is written.

A link into a **single-valued** fkey (a `string` column) replaces the old one:
the child is first unlinked from the parent its string names, which emits
`EV_TREEDB_NODE_UNLINKED` for it. When the string the child holds is longer
than a reference can be (a record of an older store, 765 bytes or more), the
link is refused and nothing moves (*"Cannot link, the reference the child has
is too long"*, with `ref`): for example a `users.department_id` loaded as a
string of 800 bytes refuses `treedb_link_nodes(tranger, "users", dept,
user)` with `-1`. [`treedb_unlink_nodes()`](<#treedb_unlink_nodes>)
from a parent the child does not name is refused (*"Cannot unlink, the child
does not hang from that parent"*): nothing moves, no event, no save.

A link that asks to hang a node from its own descendant through the **same**
hook is refused (*"Cannot link, the link would close a cycle in the hook"*),
and nothing moves. A cycle through two different hooks is data, and is
accepted. For example, with the `departments.departments` hook, linking
`direction` as a child of `administration` fails when `administration` is
already a child of `direction`:

```C
treedb_link_nodes(tranger, "departments", direction, administration);   // 0
treedb_link_nodes(tranger, "departments", administration, direction);   // -1
```

**A hook can hold the nodes of several topics, and an id names a node inside
its topic only**: the user `x` and the group `x` are two nodes. A list hook
holds both. A dict hook is keyed by the id alone, so it cannot: the link of
the second one is refused (*"Cannot link, the dict hook holds a node of
another topic with this id"*) and nothing moves. A load that finds such a pair
on disk loads the first one and says so for the second (*"A dict hook holds a
node of another topic with this id: this link is not loaded"*). Until 7.25.4
the membership of a hook was tested by the bare id: the second link of a list
hook was a duplicate that was skipped, and the second one of a dict hook took
the first one's place. An unlink of the second one from a dict hook does not
delete the first one's entry: it finds the slot taken by the other topic's
node, leaves it, and logs *"Child data not found in dict parent hook: its slot
holds a node of another topic"*.

```C
/*  owners.members is a list hook, owners.tagged a dict hook, both of users and groups  */
treedb_link_nodes(tranger, "members", owner, user_x);   // 0
treedb_link_nodes(tranger, "members", owner, group_x);  // 0: members holds both
treedb_link_nodes(tranger, "tagged", owner, user_x);    // 0
treedb_link_nodes(tranger, "tagged", owner, group_x);   // -1: the slot "x" is the user's
```

**In the `__system__` treedb, a name is unique among siblings.** A schema is
rebuilt by name, so the link of a column into a topic that already has a
column of that name, and of a topic into a treedb that already has a topic of
that name, is refused and nothing moves (*"Topic already has a column with this
name"*, *"Treedb already has a topic with this name"*, with `id` and
`sibling_id`). The child already linked there is no clash, and neither is a
child keyed by its qualified id under that parent (`<parent id>.<name>`): the
name is its own there. For example, with the treedbs `treedb_x` and
`treedb_y` both holding a topic `users`:

```C
treedb_link_nodes(tranger, "topics", treedb_x, treedb_y_users);    // -1
treedb_link_nodes(tranger, "topics", treedb_x, treedb_x_users);    // 0: already there
```

A link is refused, and nothing moves, when the reference of the parent
(`topic^id^hook`) cannot be decoded back: a part of `NAME_MAX` or more, or a
part that holds a `^` (the separator). It logs *"Cannot build the reference of
a node: a part of it is too long, or holds a '^'"*. A create refuses such an
id for a topic with hooks, but a parent loaded from an older store can have
one. Until 7.25.4 the link answered `0`: a long reference was saved and lost
at the next open, and a reference with a `^` was refused by the save:

```C
/*  "a^b" is a parent of an older store: its id holds the separator  */
treedb_link_nodes(tranger, "members", a_caret_b, user_u2);  // -1
/*  u2["owner"] is still "", a_caret_b hooks nothing                  */
```

A save never drops a whole fkey column for one wrong reference in it. The
wrong reference is left out and logged (*"Wrong fkey reference: must be
\"topic_name^id^hook_name\""*), and the valid references of the column are
saved. Until 7.25.4 the record was saved without the column, and all its
links were lost at the next open.

**A save that fails takes the link back.** The link moves the child's fkey
and the parents' hooks in memory first, then saves the child. When the save
fails, the link is undone in memory (a single-valued fkey goes back to its old
parent), the call answers `-1`, and no event is told: the events of a link
are told only once the child is on disk, `EV_TREEDB_NODE_UPDATED` of the
child last. The same holds for [`treedb_unlink_nodes()`](<#treedb_unlink_nodes>),
[`treedb_autolink()`](<#treedb_autolink>), [`treedb_clean_node()`](<#treedb_clean_node>),
[`treedb_replace_links()`](<#treedb_replace_links>),
[`treedb_update_node_and_links()`](<#treedb_update_node_and_links>) and the
unlinks of a forced [`treedb_delete_node()`](<#treedb_delete_node>) (a refused
forced delete changes nothing, see there):

```C
/*  the files of the key of `admin` are read-only; admin hangs from direction  */
treedb_link_nodes(tranger, "departments", sales, admin);    // -1
/*  admin["department_id"] is still "departments^direction^departments",
 *  direction still hooks it, sales does not, no event was told            */
```

A forced delete whose child cannot be saved unlinked is refused. The child
stays linked, in memory and on disk, and the delete logs *"Cannot delete node:
still has down links"*:

```C
/*  the files of the key of `admin` are read-only; admin hangs from direction  */
treedb_delete_node(tranger, direction, json_pack("{s:b}", "force", 1));    // -1
/*  direction is not deleted, admin still hangs from it                    */
```

When memory cannot be taken back whole (a parent hook cannot be restored),
an ERROR says so: *"A write that did not reach the disk could not be taken
back whole in memory: the links in memory differ from the disk until the
treedb is opened again"*.

A ref that was never a link is not linked again when a write is taken back.
A stale ref (its hook no longer exists, or the hook fills another column since
a schema re-pointed it) and a ref whose parent is not in memory go back into
the field alone, as a load of the disk leaves them.

```C
/*  erin: departments ["departments^sales^users", "departments^direction^nohook"]
 *  (no hook `nohook`); the files of the key of erin are read-only         */
treedb_clean_node(tranger, erin, TRUE);     // -1
/*  erin["departments"] is the same two refs, sales hooks erin,
 *  direction does not                                                     */
```

A child that a take-back links again goes back to its PLACE in the hook of the
parent, not to the end: every hook holds its children in the order it had
before the write. That holds for a list hook and for a dict hook (a dict keeps
its keys in the order they were set), and for the children a refused forced
delete puts back. In 7.25.4 nothing was taken back.

```C
/*  sales["users"] holds bob, erin, frank; the files of erin are read-only  */
treedb_clean_node(tranger, erin, TRUE);     // -1
/*  sales["users"] holds bob, erin, frank again, in that order             */
```

A reference names the parent by its **id**, so all the instances of a parent
with a `pkey2` can hold the same child. An unlink takes the child out of all
of them, and a take-back puts it back into all of them, each one in its place:

```C
/*  x hangs from the two instances P/v1 and P/v2 of the parent P,
 *  P/v2["items"] holds w, x; the files of the key of x are read-only   */
treedb_unlink_nodes(tranger, "items", p_v1, x);    // -1
/*  P/v1["items"] holds x, P/v2["items"] holds w, x again             */
```

---

(treedb_list_instances)=
## [`treedb_list_instances()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L17589)

`treedb_list_instances()` returns a list of instances from a specified topic in a tree database, optionally filtered by a given JSON filter and a custom match function.

```C
json_t *treedb_list_instances(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    const char *pkey2_name,
    json_t *jn_filter,  // owned
    BOOL (*match_fn) (
        json_t *topic_desc, // NOT owned
        json_t *node,       // NOT owned
        json_t *jn_filter   // NOT owned
    )
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the tranger database instance. |
| `treedb_name` | `const char *` | The name of the tree database. |
| `topic_name` | `const char *` | The name of the topic from which instances are retrieved. |
| `pkey2_name` | `const char *` | The secondary key name used to identify instances. |
| `jn_filter` | `json_t *` | A JSON object containing filter criteria. This parameter is owned by the function. |
| `match_fn` | `BOOL (*)(json_t *, json_t *, json_t *)` | A function pointer to a custom match function that determines whether an instance matches the filter criteria. |

**Returns**

A JSON array containing the list of matching instances. The caller must decrement the reference count when done.

**Notes**

The returned list must be decrefed by the caller to avoid memory leaks. Filtering is applied using both `jn_filter` and `match_fn` if provided.

---

(treedb_list_nodes)=
## [`treedb_list_nodes()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L17446)

`treedb_list_nodes()` retrieves a list of nodes from a specified topic in a tree database, optionally filtering the results based on a provided filter and a custom matching function.

```C
json_t *treedb_list_nodes(
    json_t *tranger,
    const char *treedb_name,
    const char *topic_name,
    json_t *jn_filter,  // owned
    BOOL (*match_fn) (
        json_t *topic_desc, // NOT owned
        json_t *node,       // NOT owned
        json_t *jn_filter   // NOT owned
    )
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the tranger database instance. |
| `treedb_name` | `const char *` | The name of the tree database to query. |
| `topic_name` | `const char *` | The name of the topic from which to retrieve nodes. |
| `jn_filter` | `json_t *` | A JSON object containing filter criteria for selecting nodes. This parameter is owned by the function. |
| `match_fn` | `BOOL (*)(json_t *, json_t *, json_t *)` | A function pointer to a custom matching function that determines whether a node matches the filter criteria. |

**Returns**

Returns a JSON array containing the list of nodes that match the filter criteria. The caller must decrement the reference count of the returned JSON object when done.

**Notes**

If `match_fn` is provided, it is used to further refine the selection of nodes based on custom logic. The returned JSON object must be properly decremented to avoid memory leaks.

---

(treedb_list_parents)=
## [`treedb_list_parents()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L18185)

`treedb_list_parents()` returns a list of parent nodes linked to the given node through a specified foreign key (`fkey`). The function can return either full parent nodes or collapsed views based on the `collapsed_view` parameter.

```C
json_t *treedb_list_parents(
    json_t *tranger,
    const char *fkey,
    json_t *node,
    json_t *jn_options
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the tranger database instance. |
| `fkey` | `const char *` | The foreign key field used to identify parent nodes. |
| `node` | `json_t *` | The node whose parents are to be retrieved. This parameter is not owned by the function. |
| `collapsed_view` | `BOOL` | If `TRUE`, returns a collapsed view of the parent nodes. Otherwise, returns full parent nodes. |
| `jn_options` | `json_t *` | Options for filtering and formatting the returned parent nodes. This parameter is owned by the function. |

**Returns**

A JSON array containing the list of parent nodes. The caller must decrement the reference count of the returned JSON object.

**Notes**

The function retrieves parent nodes based on the specified `fkey`. If `collapsed_view` is `TRUE`, the function returns a simplified representation of the parent nodes. The `jn_options` parameter allows customization of the output format.

---

(treedb_list_snaps)=
## [`treedb_list_snaps()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L23841)

`treedb_list_snaps()` returns a list of snapshots associated with a given TreeDB.

```C
json_t *treedb_list_snaps(
    json_t       *tranger,
    const char   *treedb_name,
    json_t       *filter
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the tranger database instance. |
| `treedb_name` | `const char *` | The name of the TreeDB whose snapshots are to be listed. |
| `filter` | `json_t *` | A JSON object containing filtering criteria for the snapshots. Owned by the caller. |

**Returns**

A JSON array containing the list of snapshots. The caller must decrement the reference count when done.

**Notes**

The returned JSON array must be properly decremented using `json_decref()` to avoid memory leaks.

---

(treedb_list_treedb)=
## [`treedb_list_treedb()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L3895)

`treedb_list_treedb()` returns a list of available TreeDB names stored in the given `tranger` instance.

```C
json_t *treedb_list_treedb(
    json_t *tranger,
    json_t *kw
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the `tranger` instance containing the TreeDBs. |
| `kw` | `json_t *` | Optional filtering options (owned). |

**Returns**

A JSON array containing the names of available TreeDBs. The caller must not modify or free the returned value.

**Notes**

The returned list is managed internally and must not be altered or freed by the caller.

---

(treedb_node_children)=
## [`treedb_node_children()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L18480)

`treedb_node_children()` returns a list of child nodes linked to a given node through a specified hook, optionally applying filters and recursive traversal.

```C
json_t *treedb_node_children(
    json_t       *tranger,
    const char   *hook,
    json_t       *node,       // NOT owned, pure node
    json_t       *jn_filter,  // filter to children tree
    json_t       *jn_options  // fkey,hook options, "recursive"
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger database instance. |
| `hook` | `const char *` | The hook name used to retrieve child nodes. |
| `node` | `json_t *` | The parent node from which child nodes are retrieved. This parameter is not owned. |
| `jn_filter` | `json_t *` | Optional filter criteria to apply to the child nodes. This parameter is owned. |
| `jn_options` | `json_t *` | Options for controlling the retrieval, including fkey and hook options, and whether to perform recursive traversal. |

**Returns**

Returns a JSON array containing the child nodes that match the specified criteria. The caller must decrement the reference count when done.

**Notes**

If the `recursive` option is enabled in `jn_options`, [`treedb_node_children()`](<#treedb_node_children>) will traverse the hierarchy recursively: each node after its parent, depth first. The walk is a loop with a stack of its own, so the depth of the hook bounds nothing (up to 7.33.0 it was a recursion, and a chain of some 15000 nodes overflowed the stack of the process).

```C
// departments: top -> dev -> backend (the self hook "departments")
json_t *top = treedb_get_node(tranger, "treedb_x", "departments", "top");
json_t *children = treedb_node_children(
    tranger, "departments", top, 0, json_pack("{s:b}", "recursive", 1)
);
// children: [dev, backend] -- the nodes themselves, NOT yours; the list is
json_decref(children);
```

---

(treedb_node_jtree)=
## [`treedb_node_jtree()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L18696)

`treedb_node_jtree()` constructs a hierarchical tree representation of child nodes linked through a specified hook.

```C
json_t *treedb_node_jtree(
    json_t      *tranger,
    const char  *hook,
    const char  *rename_hook,
    json_t      *node,
    json_t      *jn_filter,
    json_t      *jn_options
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger database instance. |
| `hook` | `const char *` | Hook name used to establish parent-child relationships. |
| `rename_hook` | `const char *` | Optional new name for the hook in the resulting tree. |
| `node` | `json_t *` | Pointer to the parent node from which the tree is built. Not owned. |
| `jn_filter` | `json_t *` | Filter criteria for selecting child nodes. Not owned. |
| `jn_options` | `json_t *` | Options for controlling the structure of the resulting tree, including fkey and hook options. |

**Returns**

A JSON object representing the hierarchical tree of child nodes. The caller must decrement the reference count when done.

**Notes**

The function recursively traverses child nodes using the specified `hook`. Each node of the tree is its collapsed view, with its `__path__` (the ids from the root, joined by `` ` ``). The children of a node go, whole, in its `hook` -- or in `rename_hook` when given, the `hook` itself then left out. Each child appears ONCE: up to 7.25.22, without `rename_hook`, the hook kept the refs of the collapsed view and the children were appended after them, so every child was there twice. **The tree holds `TREEDB_JTREE_MAX_LEVELS` (1000) levels of nodes below its root**: a node at that level stays a leaf (its hook an empty list), and the cut is said once for the whole tree, a WARNING, *"Tree too deep, cut: the nodes of its last level stay leaves"*. A level of nodes is two levels of json (the node, the list of its hook) and jansson writes, copies and compares no json deeper than `JSON_PARSER_MAX_DEPTH` (2048), so no answer carries a deeper tree. Up to 7.33.0 the recursion had no limit, and a chain of some 12000 nodes overflowed the stack.

```C
// departments: top -> dev, ops (the self hook "departments")
json_t *top = treedb_get_node(tranger, "treedb_x", "departments", "top");
json_t *tree = treedb_node_jtree(tranger, "departments", "", top, 0, 0);
// tree: {"id": "top", ..., "__path__": "top",
//        "departments": [{"id": "dev", ..., "__path__": "top`dev", "departments": []},
//                        {"id": "ops", ..., "__path__": "top`ops", "departments": []}]}
json_t *webix = treedb_node_jtree(tranger, "departments", "data", top, 0, 0);
// webix: the same, the children in "data" and no "departments" key
JSON_DECREF(tree)
JSON_DECREF(webix)
```

---

(treedb_open_db)=
## [`treedb_open_db()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L1525)

`treedb_open_db()` initializes and opens a tree database within a `tranger` instance, using the specified schema and options.

```C
json_t *treedb_open_db(
    json_t      *tranger,
    const char  *treedb_name,
    json_t      *jn_schema,  // owned
    const char  *options     // "persistent"
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the `tranger` instance managing the database. |
| `treedb_name` | `const char *` | The name of the tree database to open. |
| `jn_schema` | `json_t *` | A JSON object defining the schema of the tree database. This parameter is owned by the function. |
| `options` | `const char *` | `"persistent"`: load the schema from its file, which wins unless `jn_schema` has a strictly higher `schema_version`. `"persistent,impose"`: `jn_schema` also wins over a HIGHER version on disk (see below). |

**Returns**

A JSON dictionary representing the opened tree database inside `tranger`. The returned object must not be used directly by the caller.

**Notes**

Make sure that `tranger` is already initialized before calling [`treedb_open_db()`](<#treedb_open_db>).
The function follows a hierarchical structure where nodes are linked via parent-child relationships.
If the `persistent` option is enabled, the schema is loaded from a file, and modifications require a version update.

**What the open reads, and the lists it leaves.** The `id` index of a topic
is loaded from the newest record of each key (a damaged older row is not
read, see [a topic that did not load whole](<#treedb-topic-not-loaded-whole>)),
then the links: every fkey of every node is hooked into its parent, the
parent's hook arrays indexed for the time of the load (a parent with
thousands of children cost a scan of its hook for each of them, half a
second for 3 000 up to 7.27.7). The realtime lists the open leaves on each
topic (`id`, each `pkey2`, `__snaps__`, `__graphs__`) read nothing of a
record appended later, so once loaded their `match_cond` says `only_md`:
their callback gets the metadata and a NULL record, and a save of a node
does not build, for them, the `__md_tranger__` of its content.

```C
json_t *treedb = treedb_open_db(tranger, "treedb_items", jn_schema, "persistent");
// every topic loaded: one record per key read, the links hooked
```

**A schema file that is there and cannot be read** (cut, not json, or with no permission). This is the behavior since 7.45.0. Its version is unknown, and it can be newer than
`jn_schema`, for example after an `apply-schema`. So a master opens the treedb with `jn_schema` and leaves the file as it is. It logs the ERROR *"The schema file
cannot be read: the treedb opens with the schema of the code, and the file is left as it is"* (`schema_file`). Up to 7.44.5 it wrote `jn_schema` over the
file. With `"persistent,impose"` the file does not decide anything, so `jn_schema` takes its place.

A master with `jn_schema` opens also when the `on_critical_error` of the tranger ends the process, because it does not need the file. A replica, or an open with no
`jn_schema`, needs it. There `on_critical_error` decides, as with any critical error: the process ends, or the open returns NULL with *"Cannot load TreeDB schema from file"*.

The ERROR comes at each open until the file is good again. To correct it, stop the yuno, then put a good copy of the file in its place. If you do not have a copy, remove the file:
the next open writes `jn_schema` in it.

```bash
jq -e .schema_version <tranger_dir>/treedb_items.treedb_schema.json   # an error: the file is not good
rm <tranger_dir>/treedb_items.treedb_schema.json                      # with the yuno stopped, and no good copy
```

**A name too long for the ids of its system lists is refused.** The lists of
the system topics have the id
`treedb-<yuno>-<gclass>-<gobj>-<treedb>-__graphs__` (and `__snaps__`), and
`tranger2_open_list()` refuses one longer than `NAME_MAX`. A treedb whose name
makes either one longer is refused before anything is made, with the ERROR
*"treedb name too long for the ids of its lists"*, and NULL is returned. Up to
7.29.1, it opened without those lists (the active snap unknown) and each of its
topics was refused. The name is in the id once, the yuno (`<role>^<name>`) and
the tranger's gobj too, so in a yuno such as `db_history^7301` with the
gobj `tranger_<treedb>` of `C_TREEDB` the limit is about 100 bytes. A name
longer than `NAME_MAX` is refused too (it was cut), and so is a treedb opened
in a yuno whose `<role>^<name>` alone is too long.

```C
treedb_open_db(tranger, "treedb_items", jn_schema, 0);   // fits: opened
treedb_open_db(tranger, name_of_240_bytes, jn_schema, 0);
// out of a yuno, with no gobj: "treedb-<name>-__graphs__" is 258 bytes, NULL
```

The open checks the system lists only. The lists of the topics,
`treedb-<yuno>-<gclass>-<gobj>-<treedb>-<topic>-<tkey or pkey2>`, are longer
by the topic and its key, and they are checked topic by topic, as before: a
NEW topic whose ids do not fit `NAME_MAX` is refused at its create (the ERROR
*"Topic refused: the id of a list of its indexes is longer than NAME_MAX"*,
and for a topic of the schema given to the open, also the CRITICAL *"Cannot create
topic of the schema"*, which exits a yuno whose `on_critical_error` exits),
and the rest of the treedb opens. A topic that is already on disk opens with
its ids as they always were (cut), so a store that lived with them keeps
its topic.

**The `impose` option.** With `"persistent,impose"`, and only on the master,
`jn_schema` wins over a newer schema on disk too. The rule is the same at both
levels, the treedb and each topic: a stored `schema_version` or
`topic_version` lower than the one passed takes the new one, an equal one is
kept, and a **higher** one is overwritten with the one passed (the log says
*"Imposing TreeDB schema from C over a newer one"* and *"Imposing
topic_version from C over a newer one"*). It exists to revert changes made to
the schema outside the code. `C_TREEDB` uses it when its `impose_c_schema` is
on, and, on the master, projects the schema into its `__system__` treedb when
that projection is missing or behind, so a schema in use can always be asked
for. The records are not touched.

**The main topic.** A schema topic can carry `'main_topic': true` (since
7.19.0). The mark names the topic that the tree of the treedb hangs from.
Viewers use it: the treedb graph of gobj-ui opens its tree from this topic.
Two rules apply:

- Only a topic with a hook to itself can carry the mark (for example, places
  inside places).
- Only one topic in each treedb can carry the mark.

If a mark breaks a rule, [`treedb_open_db()`](<#treedb_open_db>) logs an error
and ignores that mark. With two marks, the first one stays. The mark is not
kept in the topic files of the store: the function sets it in memory on each
open. [`tranger2_topic_desc()`](<#tranger2_topic_desc>) sends the mark to
clients, together with `system_topic`.

(treedb-history-topic)=
**A history.** A schema topic can carry `'history': true` (7.45.0+). The mark says
that the old records of the topic are a history, and that its old files can be deleted.
[`keep_periods`](#c-tranger-keep-periods) and [`keep_days`](#c-tranger-keep-days) of
`C_TRANGER`, and [`tranger2_delete_key_files()`](#tranger2_delete_key_files), take such a
topic. They refuse any other topic of a treedb, because its keys are its nodes.

This topic keeps one node for each user, and each login writes a record of it:

```C
        {                                                           \n\
            'id': 'logins',                                         \n\
            'pkey': 'id',                                           \n\
            'tkey': 'tm',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'history': true,                                        \n\
            'cols': {                                               \n\
```

- **No node is lost.** The last record of a key is its node, and the last file of a key is
  never deleted.
- **A topic with `pkey2s` cannot carry the mark.** Each instance is a node, and its last
  record can be in an old file. `treedb_open_db()` logs an ERROR and ignores the mark.
- **The mark is of the schema**, as `main_topic`. It is not in the topic files of the
  store. To add it to a schema in use, raise the `topic_version` of the topic or the
  `schema_version` of the treedb.

**Names.** A schema has TWO name rules (since SDK 7.26.9):

- a **topic** name is a directory and a key, and follows
  [`tranger2_name_is_identifier()`](<#tranger2_name_is_identifier>): not
  empty, not `.` or `..`, no `/` and no `` ` `` (a leading `.` is fine).
- a **column** name (a column id, a hook, an fkey) is only a key, and follows
  [`treedb_col_name_is_identifier()`](<#treedb_col_name_is_identifier>): not
  empty and no `` ` ``. A `/`, `.` or `..` in a column is fine.

A topic that breaks its rule, or holds a column that breaks the column rule,
is **left out**, not fatal: the function logs *"Topic of the schema left out:
a name breaks the name rule"* and opens the rest of the treedb. Its records
stay on disk, unreachable until it is renamed. Renaming a topic or a hook is
not only the schema: every child keeps a ref `topic^id^hook` in its fkey, and
those refs must be rewritten too. This schema opens `users`, whose column
`home/dir` is legal, and leaves out `a/b`
(`tests/c/tr_treedb_delete_instance` runs it):

```C
static char treedb_schema_names[]= "\
{                                                                   \n\
    'id': 'treedb_names',                                           \n\
    'schema_version': '1',                                          \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'users',                                          \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 10,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent', 'required']              \n\
                },                                                  \n\
                'home/dir': {                                       \n\
                    'header': 'Home',                               \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent', 'writable']              \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'id': 'a/b',                                            \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 10,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent', 'required']              \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";
```

**To check a store before an upgrade, run
[`tools/treedb/check_store_schemas.py`](../../tools/check_store_schemas.md)**
(7.27.0+. It ships with the packages, and needs only `python3`). It says, per
persisted schema, everything the SDK will log when it opens it -- a name that
breaks a rule, and the faults a topic already on disk is opened with, at
every open -- with the level of what the open does and the message it logs.
A clean store prints nothing but the count:

```bash
python3 /yuneta/development/yunetas/tools/treedb/check_store_schemas.py /yuneta/store
# checked 126 schema files: 0 faults, 0 unreadable
ssh <node> python3 - /yuneta/store < tools/treedb/check_store_schemas.py   # an older node
```

The names alone can be asked by hand too: ask the persisted schemas (the KEYS,
not the values: a description can hold a `/`). They are `<treedb>.treedb_schema.json`
(a `topics` list or dict) and, for a topic created at run time,
`<treedb>-<topic>.treedb_schema.json` (one topic). The recipe reads both, and
its `cols` as a dict or as a list. It prints one line per name that breaks a
rule, with its file, and nothing on a clean store. A treedb
opened without `"persistent"` writes no schema file (`C_NODE` always opens with
it):

```bash
find /yuneta/store -name '*.treedb_schema.json' -exec jq -r '
  def bt: type!="string" or .=="" or test("^[.]{1,2}$|[/`]");
  def bc: type!="string" or .=="" or test("`");
  input_filename as $f
  | ((.topics|objects,arrays|.[]) // .) | objects
  | (if (.topic_name|type)=="string" and .topic_name!="" then .topic_name else (.id // "") end) as $t
  | (if ($t|bt) then "\($f): TOPIC \($t|@json)" else empty end),
    (.cols | if type=="object" then keys[] elif type=="array" then (.[] | objects | (.id // "")) else empty end
     | select(bc) | "\($f): COLUMN \($t).\(.|@json)")' {} +
```

Three things in it are on purpose:

- the topic is named by `topic_name` first and `id` second, as the treedb
  names it ([`tr_treedb.c`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c)):
  a recipe that read `.id // .topic_name` let `` {"id": "ok", "topic_name": "a`b"} ``
  through.
- a topic with no name at all is a line (`TOPIC ""`), not a jq error that stops
  the reading of the rest of its file.
- the program has no `{}` in it: `find -exec ... {} +` replaces every one.

`jq` is not installed by default on Debian. The same check in Python, which
every node has:

```bash
python3 - <<'PY'
import json, os, re
bad_topic = lambda v: not isinstance(v, str) or v == "" or re.search(r"^[.]{1,2}$|[/`]", v)
bad_col = lambda v: not isinstance(v, str) or v == "" or "`" in v
for root, _, files in os.walk("/yuneta/store"):
    for fn in files:
        if not fn.endswith(".treedb_schema.json"):
            continue
        f = os.path.join(root, fn)
        d = json.load(open(f))
        topics = d.get("topics") if isinstance(d, dict) else None
        topics = list(topics.values()) if isinstance(topics, dict) else topics or [d]
        for t in topics:
            if not isinstance(t, dict):
                continue
            tn = t.get("topic_name")
            name = tn if isinstance(tn, str) and tn else t.get("id", "")
            if bad_topic(name):
                print(f"{f}: TOPIC {json.dumps(name)}")
            cols = t.get("cols")
            ids = list(cols) if isinstance(cols, dict) else \
                [c.get("id", "") for c in cols if isinstance(c, dict)] if isinstance(cols, list) else []
            for c in ids:
                if bad_col(c):
                    print(f"{f}: COLUMN {name}.{json.dumps(c)}")
PY
```

After an upgrade, the logs say what was left out. An ERROR *"Topic of the
schema left out: a name breaks the name rule"* (or *"Topic of the msg2db left
out"*) names the topic, and the hooks of other topics that point at it log
*"link topic not found"*.

A `.` in a name is fine for both rules: the treedb looks its topics, hooks and
fkeys up by key ([`kwid_get_by_keys()`](<#kwid_get_by_keys>)), never through a
`kwid_get()` path, which splits at `.` too (since SDK 7.26.9. Before it, a link
by a hook `kids.all`, or to a topic `par.v1`, answered -1).

A `%` is fine for both rules too, even in a name that reads as a format, such
as `%s%n`. No name of a treedb, a topic or a column goes through a format
string: the logs, the paths and the references take it as an argument. A
treedb and a topic named `%s%n` open, take nodes and links, and open again
after a close like any other (checked on SDK 7.27.0). Such a name is legal,
but a tool that expands `%` on its own (a shell `printf`, a cron line) reads it
as a format, so quote it there:

```C
json_t *db = treedb_open_db(tranger, "%s%n", jn_schema, "persistent");  // legal: a treedb "%s%n"
json_t *n = treedb_create_node(tranger, "%s%n", "%s%n",                 // legal: its topic "%s%n"
    json_pack("{s:s, s:s}", "id", "%s%n", "name", "%p%p%n"));           // and the data is data
```

A non-master open reads the mark from the persisted schema file, like the rest
of the schema, so a reader that is not the master sees it too. A tool that
opens the topics with timeranger2 only (`tr2list`) does not see it: the mark is
not in `topic_desc.json` or `topic_var.json`.

The mark is a change to its topic, and it is published like one: raise the
`topic_version` of that topic and, when the runtime must use it, the
`schema_version` of the treedb. With the `persistent` option, the persisted
schema file wins unless `jn_schema` has a strictly higher `schema_version`.

Example — the agent's schema marks `realms`, which holds its sub-realms
through the fkey `parent_realm_id`
([`treedb_schema_yuneta_agent.c`](https://github.com/artgins/yunetas/blob/7.48.2/yunos/c/yuno_agent/src/treedb_schema_yuneta_agent.c)):

```c
    'schema_version': '24',                                         \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'realms',                                         \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '8',                                   \n\
            'pkey2s': '',                                           \n\
            'main_topic': true,                                     \n\
            'cols': {                                               \n\
                ...
                'realms': {                                         \n\
                    'header': 'Realms',                             \n\
                    'fillspace': 10,                                \n\
                    'type': 'dict',                                 \n\
                    'flag': ['hook'],                               \n\
                    'hook': {                                       \n\
                        'realms': 'parent_realm_id'                 \n\
                    }                                               \n\
                },                                                  \n\
                'parent_realm_id': {                                \n\
                    'header': 'Realm Parent',                       \n\
                    'fillspace': 10,                                \n\
                    'type': 'string',                               \n\
                    'flag': [                                       \n\
                        'fkey'                                      \n\
                    ]                                               \n\
                },                                                  \n\
```



(treedb-topic-not-loaded-whole)=
**A topic that did not load whole.** A topic is loaded with keyless,
backward [`tranger2_open_list()`](<timeranger2.md#tranger2_open_list>)s (one
for the `id` index, one per `pkey2`). A key whose history cannot be read whole
is named in the list, every other key is loaded, and the realtime feed is
opened. A key fails:

- When a row's metadata (`.md2`) or its content (`.json`) cannot be read
  during the load -- a file cut, damaged or unreadable behind the running
  yuno's back. The list of the `id` index reads only the NEWEST record of
  each key (the one that is its node. The load is backward and stops
  there), so a damaged OLDER row of a key does not fail it there: the key
  loads. A `pkey2` list reads the whole history of the key, as every list
  did up to 7.27.7, when the open read and parsed every record of every
  key to keep the newest.
- After a RESTART, when the topic's cache, built from disk at the open,
  failed to count a `.md2` file of the key: one that cannot be opened or
  read, or one that ends on no row boundary and must not be cut (below).
  Up to 7.25.4 the cache build dropped such a file and nothing failed:
  after a restart the guards below never fired.

A `.md2` whose size is not a whole number of 32-byte rows does not fail the
key. Its last row is torn: a power cut during the write of the row, an
append that was never acknowledged. The master cuts the `.md2` back to its
whole rows at the open, with one warning, and the key loads whole:

```text
WARNING load_first_and_last_record_md: md2 file of the key ends in a part of a row: an append that
      was never acknowledged was cut back
      topic=items key=k2 file_id=2026-09-23 path=<store>/items/keys/k2/2026-09-23.md2
      old_size=1285 new_size=1280
```

The cut removes fewer than 32 bytes, all after the last whole row. A replica
does not cut: it reads the whole rows, and the master cuts the file when it
opens the store. (Up to 7.25.4 the cache build left such a file out of the
key with a CRITICAL, and nothing failed.)

The master cuts only a tail that is a torn row after good rows: a row is good
when its content is one whole record of the `.json` (the rules are in
[`tranger2_open_iterator()`](<timeranger2.md#tranger2_open_iterator>)). Two
other shapes also end on no row boundary. They are NOT cut, the bytes of the
file do not change, and the key fails (a replica makes the same check):

- a `.md2` that 7.25.4 wrote after a torn row. 7.25.4 did not cut a torn row
  back: the next appends wrote their rows after the torn bytes, on no row
  boundary, and those rows were acknowledged. The last 32 bytes of the file
  are a whole row whose content is a whole record of the `.json`, at its end
  or followed by content no row names. If cut, the file loses the end of that
  row:

  ```text
  CRITICAL check_torn_md2_rows: md2 file of the key ends in a whole row that is not on a row
        boundary: written by 7.25.4 after a torn row; not cut, repair it by hand
        cause="its content ends the content file"
        topic=items key=k2 file_id=2026-09-23 path=<store>/items/keys/k2/2026-09-23.md2
        md2_size=173 content_size=192 row_at=141 __offset__=160 __size__=32
  ```

  With content after that row, the `cause` is *"its content is a whole record
  of the content file"*. When the yuno that checks has not the memory to
  parse the record (`MEM_MAX_BLOCK` is set for each yuno, and the writer's
  can be larger. A record smaller than the block can need more to parse),
  the `cause` is *"its content has no NUL but the one at its end, and this
  process has not the memory to parse it (MEM_MAX_BLOCK): it can be a record
  written by a yuno with a larger block"*: not cut either.

- a `.md2` whose last whole row, or the whole row before it, is not good:

  ```text
  CRITICAL check_torn_md2_rows: md2 file of the key ends in a part of a row after a last whole
        row that is not valid: not cut, repair it by hand
        cause="its content is not a record"
        topic=items key=k2 file_id=2026-09-23 path=<store>/items/keys/k2/2026-09-23.md2
        md2_size=109 content_size=96 row_at=64 __offset__=65 __size__=31
  ```

  The `cause` is one of *"its content is not inside the content file"*, *"its
  content is not a record"*, *"this process has not the memory to parse its
  content (MEM_MAX_BLOCK): it cannot be checked"*, *"the whole row before it
  is not a good row"*, *"this process has not the memory to parse the content
  of the whole row before it (MEM_MAX_BLOCK): it cannot be checked"* (for
  these two, `row_at` is that row) and *"its content starts before the end of
  the content of the row before it"*.

When the check itself cannot run, the file is not cut, and the CRITICAL is
one of three:

- *"Cannot check the torn tail of a md2 file, its content file cannot be
  read: not cut"*: the `.json` cannot be opened or read (its `path`).
- *"Cannot check the torn tail of a md2 file, no memory to read a content:
  not cut"* (the `path` of the `.json`, the `size`).
- *"Cannot read a record of md2 file, read FAILED"* or *"Cannot read a record
  of md2 file, short read"*: a row of the `.md2` cannot be read (its `path`,
  the `row`, its `offset`).

The open flags the file. On a master, the next append into the file counts
it again, and the check runs then. On a replica, the file is counted again
at the next notification of it from the master.

A `.md2` of 0 bytes whose `.json` is NOT empty does not fail the key. It is
the shape an append that was never acknowledged leaves: the content is
written first and the md2 row after, and the row was never written (the creation
or the write of the md2 failed, or the yuno died between the two). The
file is ignored, as until 7.25.4, with a warning that names it, and the key
loads from its other files:

```text
WARNING load_key_cache_from_disk: md2 file of the key with no rows and a content file that is not
      empty: an append that was never acknowledged, the file is ignored
      topic_directory=<store>/items key=k2 file_id=2099-01-01 content_size=41
```

An append whose md2 fails does not leave that shape: it answers -1 and its
content is cut back, BEFORE the critical that reports the failure. With
`exit_on_error` `2` (the default, `LOG_OPT_EXIT_ZERO`) that critical ends the
yuno inside the log call, so the cut comes first. 7.25.4 did not cut the
content back at all. A kill or a power cut between the two
writes still leaves it, and the next open ignores it with the warning above.

The rows read BEFORE the failure are handed over, and backward they are the
key's NEWEST: its node is in memory when its newest record was readable (the
damage is in older rows), and absent when the damage is there. treedb logs
the keys:

```text
ERROR tranger2_open_list: Cannot load the whole history of a key of the list: the records read before
      the failure were handed, the list goes on with the next key
      topic_name=items key=k2
ERROR note_keys_not_loaded: treedb topic loaded WITHOUT the whole history of keys that cannot be read:
      their node is in memory only if its newest record was read, and a create of those ids is refused
      treedb_name=treedb_items topic_name=items keys=["k2"]
```

Memory is what treedb answers from, so it refuses a request whose answer can
be wrong, until the topic is opened again or the key is deleted:

| What | With a topic that did not load whole |
|---|---|
| [`treedb_create_node()`](<#treedb_create_node>) of such an id | refused: *"Cannot create node, its id has records on disk that could not be loaded"*. If created, its record becomes the newest of the key, over records nobody read. Other ids are created as usual. |
| `__snaps__` | also logs *"__snaps__ loaded without some snaps: the active snap is unknown, ..."*. The treedb is loaded from the live records (the active snap can be the one that did not load). [`treedb_shoot_snap()`](<#treedb_shoot_snap>) and [`treedb_activate_snap()`](<#treedb_activate_snap>) refuse (*"Cannot shoot a snap: __snaps__ did not load whole, the active snap is unknown"*, *"Cannot activate a snap: __snaps__ did not load whole, the active snap is unknown"*. The command `shoot-snap name=s3` answers `-1: <role^name>: cannot shoot snap 's3' (see the log)`). [`treedb_delete_node()`](<#treedb_delete_node>), `treedb_delete_instance()` and the delete of an asset refuse too, because which snap holds a record is unknown (*"cannot tell which snaps exist: __snaps__ did not load whole"*). `ignore_snaps` still overrides the node and instance deletes. |
| a topic that links assets (a `file` column), or `__assets__`, in ANY treedb of the tranger | [`treedb_gc_files()`](<#treedb_gc_files>) refuses and takes nothing: *"gc refused: a topic that links assets did not load whole, the live links are unknown"*. The delete of one asset refuses too (7.45.0+). |
| `__assets__`, in any treedb of the tranger | the sweep of the blobs no row names ([`treedb_gc_files2()`](<#treedb_gc_files2>)) refuses too: *"gc: the blobs are not swept, __assets__ did not load whole"*. |
| a topic a hook holds (the CHILD topic) | [`treedb_delete_node()`](<#treedb_delete_node>) of a node of the PARENT topic refuses, forced or not, with or without children in memory: *"Cannot delete node: a topic its hooks hold did not load whole, a child that did not load may hang from it"* (`child_topic` names the topic). A child that did not load can name the node, and the links of a node are known only from its children in memory: deleted, the node left that child naming a parent that is gone (new after 7.25.4). |

A key deleted since ([`tranger2_delete_key()`](<timeranger2.md#tranger2_delete_key>),
step 3 below) has no records on disk any more: treedb forgets it the next
time a guard asks (*"A key that did not load has been deleted since: it is not
a key that did not load any more"*), with no reopen.

Until 7.25.4 such a topic loaded without the key and nothing said so.

**A topic that did not open at all** is the same case for all its keys (after
7.44.5). Its directory is there, but the treedb has no index of it: its
`topic_desc.json` cannot be read, or its schema is refused. Nobody knows which
nodes it holds, so these requests are refused until the topic opens:

| What | With a topic that did not open |
|---|---|
| [`treedb_create_node()`](<#treedb_create_node>) of any id of it | refused: *"Cannot create node: its topic did not open, its id can have records on disk that nobody read"*. |
| `__snaps__` | the same refusals as when it did not load whole. The open logs the ERROR *"__snaps__ did not open: the active snap is unknown, shoot-snap, activate-snap, gc-files and the delete of a node refuse"*. Up to 7.44.5 there was only the error of the topic, and those four went on as if no snap existed. |
| any topic that a snap holds | [`treedb_shoot_snap()`](<#treedb_shoot_snap>) refuses: *"Cannot shoot a snap: a topic did not open, the snap would not have its records"*. |
| the CHILD topic of a hook | [`treedb_delete_node()`](<#treedb_delete_node>) of a node of the PARENT topic refuses, as when the child topic did not load whole. |
| a topic with a `file` column, or `__assets__` | [`treedb_gc_files()`](<#treedb_gc_files>) refuses, with *"a topic did not open: the assets that its records link are unknown"* in the log. The delete of an `__assets__` node refuses too. |

A topic that is new, with no directory in the store, is not this case.

**What the operator does** when a guard fails closed (this refusal, or the
snapshot guard of [`treedb_gc_files()`](<#treedb_gc_files>) that cannot read
a tagged record):

1. Read the log: the read error names the file (`path`, `file_id`, `rowid`),
   the lines above name the treedb, the topic and the keys.
2. Look at the key's directory, `<store>/<topic>/keys/<key>/`: a `.md2`
   shorter than what was written (the rows past its end fail), a `.json`
   that was cut (a row's content past its end fails), or a file the yuno's user
   cannot read. It can also be a `.md2` whose size is not a multiple of 32 bytes, when the
   log has one of the two CRITICALs above (*"...not cut, repair it by
   hand"*). Without them, such a `.md2` is not on this list: the master cuts
   it back itself, see above.
3. Repair it with the yuno STOPPED (the running yuno caches the store and
   writes it), with the least that brings the file back, in this order:
   - A file the yuno's user cannot read: give it back its owner and mode.
   - A `.md2` whose size is not a multiple of 32 bytes, when the master
     logged *"Cannot cut back a md2 file that ends in a part of a row: the
     file is damaged"* (the cut itself failed, for example on a read-only
     file system): cut it back to whole rows by hand. The part of a row that
     is cut was never a readable row, and every whole row before it stays.
     This is the same cut the master does:

     ```bash
     cd <store>/items/keys/k2                  # topic, key and file: from the log
     f=2026-09-23.md2
     stat -c %s $f                             # 1285: 40 rows and 5 bytes
     truncate -s $(( $(stat -c %s $f) / 32 * 32 )) $f
     stat -c %s $f                             # 1280
     ```

   - A `.md2` that 7.25.4 wrote after a torn row (*"md2 file of the key ends
     in a whole row that is not on a row boundary: written by 7.25.4 after a
     torn row; not cut, repair it by hand"*): remove the bytes of the torn
     row, not the end of the file. They are `size % 32` bytes (13 in the log
     above) and they start on a row boundary. The script below tries each
     row boundary, and keeps the one where, with those bytes removed, the
     content of every row is whole (inside the `.json`, its last byte a NUL
     and no other NUL, or only zero bytes for an instance deleted with its
     content zeroed), each row's content comes after the content of the row
     before, and the removed bytes can be the start of the torn row: when
     they hold its `__offset__` (17 bytes or more, not all zero), that offset
     is between the end of the content of the row before and the
     `__offset__` of the row after. Without this last test, two boundaries
     can pass (a torn row of 31 bytes whose `__size__` is a multiple of 256),
     and the first one is not always the torn row. The `.json` can have
     content after the last row (an append killed between its two writes):
     the script accepts it. It writes the result only when exactly one
     boundary passes. It checks each row twice at most, whatever the number
     of boundaries (a file of 86 400 rows takes less than one second).

     Set the topic, the key and the file from the log. The block keeps a copy
     of the `.md2` in your home directory, with the topic, the key and the
     file in its name (`items.k2.2026-09-23.md2.orig`), so the copies of two
     keys do not overwrite each other. If that copy exists already (an
     earlier try), the block stops: move the old copy away first. The block
     writes the result into `$f.tmp`, a copy of the `.md2` with its owner and
     mode (`cp -p`: run it as the owner of the store, or as root), then
     renames it over the `.md2` (`mv`, one step). It runs in a subshell with
     `set -e`: when a command before the `mv` fails (the copy first of all, or
     a full disk), the block stops there and the `.md2` does not change. The
     `mv` replaces the `.md2` in one step, so the `.md2` is always the old file
     or the repaired one:

     ```bash
     (
     set -e                                    # stop at the first command that fails
     t=items                                   # topic, key and file: from the log
     k=k2
     f=2026-09-23.md2
     cd <store>/$t/keys/$k
     b=~/$t.$k.$f.orig                         # the copy: one for each topic, key and file
     if [ -e $b ]; then                        # never overwrite an earlier copy
         echo "$b exists: stop"
         exit 1
     fi
     cp -p $f $b                               # keep the original
     rm -f $f.new $f.tmp                       # no file of an earlier try
     python3 - $f <<'EOF'
     import os, struct, sys
     md2 = sys.argv[1]
     c = open(md2[:-4] + '.json', 'rb').read()
     b = open(md2, 'rb').read()
     k = len(b) % 32                           # the bytes of the torn row
     rows = len(b) // 32                       # the whole rows, with the torn bytes removed
     def whole(tm, offset, size):              # the content an append wrote
         if size < 2 or offset + size > len(c):
             return False
         seg = c[offset:offset + size]
         if seg[-1] != 0:
             return False
         zeros = seg.count(0)                  # a NUL at the end, no other
         return zeros == 1 or (zeros == size and ((tm >> 44) & 0x400) != 0)
     def row(at):                              # its offset, its size, is its content whole
         t, tm, offset, size = struct.unpack('>QQQQ', b[at:at + 32])
         return offset, size, whole(tm, offset, size)
     left = [row(32 * j) for j in range(rows)]  # rows before the torn row: on a boundary
     right = [row(k + 32 * j) for j in range(rows)]  # rows after it: moved by k bytes
     head = [True]                             # head[m]: left[:m] are good, in order
     ends = [0]                                # ends[m]: where the content of left[m-1] ends
     for offset, size, ok in left:
         head.append(head[-1] and ok and offset >= ends[-1])
         ends.append(offset + size)
     tail = [True] * (rows + 1)                # tail[m]: right[m:] are good, in order
     for m in range(rows - 1, -1, -1):
         offset, size, ok = right[m]
         tail[m] = tail[m + 1] and ok and (m + 1 == rows or right[m + 1][0] >= offset + size)
     def fits(at):                             # the removed bytes start the torn row
         r = b[at:at + k]
         if k < 17 or r.count(0) == k:         # no byte of its __offset__, or only zeros
             return True
         n = min(k, 24) - 16                   # the bytes of its __offset__ they hold
         lo = int.from_bytes(r[16:16 + n], 'big') << (8 * (8 - n))
         hi = lo + (1 << (8 * (8 - n))) - 1
         end = 0                               # where the content of the row before ends
         if at >= 32:
             t, tm, offset, size = struct.unpack('>QQQQ', b[at - 32:at])
             end = offset + size
         t, tm, after, size = struct.unpack('>QQQQ', b[at + k:at + k + 32])
         return lo <= after and hi >= end      # its content between the two rows
     found = [32 * m for m in range(rows)      # the torn row at 32*m: left[:m], right[m:]
              if head[m] and tail[m] and right[m][0] >= ends[m] and fits(32 * m)]
     print('torn row at', found, 'of', k, 'bytes')
     if len(found) == 1:
         open(md2 + '.new', 'wb').write(b[:found[0]] + b[found[0] + k:])
     EOF
     if [ -f $f.new ]; then                    # 'torn row at [96] of 13 bytes'
         cp -p $f $f.tmp                       # the owner and mode of the .md2
         cat $f.new > $f.tmp                   # the result, into that copy
         mv $f.tmp $f                          # one step: the old .md2 or the new one
         rm $f.new
     fi
     stat -c %s $f                             # 160: 5 whole rows
     )
     ```

     The torn row is gone (its append was never acknowledged). Its content
     stays in the `.json`, and no row names it. Every row that 7.25.4
     acknowledged is read again. When the script prints no boundary, or more
     than one, it writes no `.new` file and the `.md2` does not change. When
     more than one boundary passes, do not choose one by hand: put the key's
     directory back from a backup copy.

   - *"... cannot be checked with the keys of this process"* (an encrypted
     store): do not repair the file. Open the store with its keys, and the
     torn row is cut.

   - anything else (a last whole row that is not valid, too): put the key's
     directory back from a backup copy of the store.

   Only when the records of the key are lost for good and that is
   acceptable, remove the key, on the master, with the `delete-key` command
   of `C_TRANGER` (`force=1` when the key still holds rows). It removes
   EVERY record of the key, the readable ones too -- it is the last answer,
   never the first:

   ```bash
   ycommand -c 'command-yuno id=<id> service=<tranger service> command=delete-key topic_name=items key=k2 force=1'
   ```
4. Open the treedb again (restart the yuno). After a repair from a whole
   backup, the next load is whole and the keys are forgotten. After a
   `delete-key` the key is forgotten at once (a create of its id is accepted
   with no restart), but a node of that id that loaded from its newest rows
   stays in memory until the topic is opened again: restart all the same.

**The warning of an append never acknowledged** needs no repair: nothing
fails, and the next append into that day's file names its content with a
row of its own. To quiet it, remove the pair with the yuno STOPPED. Only the
two files the warning names, the `.md2` of 0 bytes AND its `.json`, never
one of them alone and never the key:

```bash
cd <topic_directory>/keys/k2          # topic_directory, key and file_id: from the warning
ls -l 2099-01-01.md2 2099-01-01.json   # the .md2 is 0 bytes
rm 2099-01-01.md2 2099-01-01.json
```

A `.json` far larger than one record is worth a look first: a `.md2` cut to
0 bytes behind the yuno's back has the same shape, and then the rows of that
file are gone unless a backup has them. Put the pair back from the backup in
that case, instead of removing it.

---

(treedb_parent_refs)=
## [`treedb_parent_refs()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L18088)

Retrieves a list of parent references for a given node using a specified foreign key. The references are formatted according to the provided options.

```C
json_t *treedb_parent_refs(
    json_t       *tranger,
    const char   *fkey,
    json_t       *node,       // NOT owned, pure node
    json_t       *jn_options  // owned, fkey options
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the tranger database instance. |
| `fkey` | `const char *` | The foreign key field used to retrieve parent references. |
| `node` | `json_t *` | The node whose parent references are to be retrieved. This parameter is not owned by the function. |
| `jn_options` | `json_t *` | Options for formatting the returned references. This parameter is owned by the function. |

**Returns**

A JSON array containing the parent references. The caller must decrement the reference count when done using the returned value.

**Notes**

The function supports multiple formatting options for the returned references, including full references, only IDs, and list dictionaries.

---

(treedb_replace_links)=
## [`treedb_replace_links()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L16237)

`treedb_replace_links()` replaces the links of a node by the ones the fkey columns of `kw` name, and touches only what differs. [`C_NODE`](#gclass-c-node) runs the same replace for an `update-node` with `autolink`, inside [`treedb_update_node_and_links()`](<#treedb_update_node_and_links>), together with the fields and the save.

```C
int treedb_replace_links(
    json_t  *tranger,
    json_t  *node,   // NOT owned, pure node
    json_t  *kw,     // owned
    BOOL    save
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger database instance. |
| `node` | `json_t *` | The child node whose links are replaced. Must be a pure node. Not owned. |
| `kw` | `json_t *` | The record. Its fkey columns name the parents the node must have. Owned. |
| `save` | `BOOL` | If `TRUE`, the node is saved when a link changed. |

**Returns**

Returns `0` when every column was replaced, or `-1` when at least one column was refused. Every refusal is logged, and the other columns are processed.
A save that fails answers `-1` too: every link of the call is taken back in memory and no event is told (see [`treedb_link_nodes()`](<#treedb_link_nodes>)).

**Behavior**

For each fkey column of the node's topic, the refs of the node are compared with the refs of the same column in `kw`:

- A ref that `kw` does not name is unlinked (`EV_TREEDB_NODE_UNLINKED`).
- A ref that `kw` names and the node does not have is linked (`EV_TREEDB_NODE_LINKED`).
- A ref in both is not touched: no event, no write.

A column that `kw` does not carry is an **empty** column, and its links are removed, with the warning *"fkey absent in the record: the links it had are dropped"* (the links in `links`). A column the node had no links in logs nothing: a record with no parent there is a valid record (up to 7.26.9 every such column logged *"fkey empty"*, with the whole record). Send every fkey column, or do not use `autolink` for a partial update.

**A column is replaced whole, or not at all** (since 7.25.0). Every new ref of a column is checked BEFORE any old link of it is undone, and a column with one ref that cannot be linked keeps the links it has. A ref cannot be linked when:

- It is malformed: *"Wrong parent reference: …"*.
- Its hook does not link the topic into the column where the ref arrived: *"fkey reference: its hook does not link into this column"*.
- Its parent does not exist: *"fkey reference: parent node not found"*.
- It names the node itself: *"Cannot link self node"*.
- The link closes a cycle in the hook: *"Cannot link, the link would close a cycle in the hook"*.

A ref with a NUL in it refuses the whole call before anything moves, *"Invalid
fkey reference: it holds a NUL"* (7.27.0+, see
[`treedb_create_node()`](<#treedb_create_node>)): `-1`, no column replaced. Up
to 7.26.9 the ref was read up to the NUL, and the node was linked to the
parent named before it:

```C
json_t *kw = json_pack("{s:s, s:s%}",
    "id", "alice", "departments", "departments^research^users\0x", (size_t)28);
treedb_replace_links(tranger, alice, kw, TRUE);    // -1, alice keeps her links
```

Before, the old links were undone first and a refused new one failed after, so a node whose only parent was replaced by an impossible one was left with NO parent, on disk, `EV_TREEDB_NODE_UNLINKED` published. A refused column does not stop the other columns. The caller can still save the record, and repair the link later with [`treedb_link_nodes()`](<#treedb_link_nodes>).

**Example**

The node `users^alice` is linked to `departments^engineering`. This record keeps that link and adds `departments^research`:

```C
json_t *kw = json_pack("{s:s, s:s, s:[s, s, s]}",
    "id", "alice",
    "username", "alice_w",
    "departments",
        "departments^engineering^users",
        "departments^research^users"
);
if(treedb_replace_links(tranger, alice, kw, TRUE) < 0) {
    // Error already logged: the column kept the links it had
}
```

The result: one `EV_TREEDB_NODE_LINKED` (research), no event for engineering. If the column also named `departments^ghost^users` (not found), NOTHING of it moves: no link to research, no event, one error for ghost, and alice keeps engineering.

---

(treedb_save_node)=
## [`treedb_save_node()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L11629)

The `treedb_save_node()` function directly saves a given node to the `tranger` database. The record is always written with tag 0 (`user_flag`), whether a snap is activated or not: only [`treedb_shoot_snap()`](<#treedb_shoot_snap>) tags a record, so a snap holds exactly what was live when it was shot.

```C
int treedb_save_node(
    json_t *tranger,
    json_t *node    // NOT owned, pure node.
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A pointer to the `tranger` database instance where the node will be saved. |
| `node` | `json_t *` | A pointer to the node to be saved. This node is not owned by the function. |

**Returns**

Returns `0` on success, or a negative error code on failure.

**Notes**

The record is always written with tag 0, whether a snap is activated or not. A record gets a snap's tag only once, from [`treedb_shoot_snap()`](<#treedb_shoot_snap>). A save never gives a tag, so it never writes into a snap. With a snap activated, the primary index is loaded from the records that the snap tagged. An edit made during that time appears in the primary index only after the snap is deactivated.

A node that [`treedb_delete_node()`](<#treedb_delete_node>) is deleting cannot be saved: from the moment its key is deleted until the delete returns, a save of it (from a callback of the delete) answers `-1` and logs *"Cannot save a node that is being deleted"*. If written then, a record brings the node back from the disk.

A node that no index holds is not saved either: its key was deleted
([`treedb_delete_node()`](<#treedb_delete_node>)), or its instance
([`treedb_delete_instance()`](<#treedb_delete_instance>)). The save answers
`-1` and logs *"Cannot save a node that no index holds: its record would bring
back what was deleted"*, whatever kept the pointer (a hook of a parent, a
caller). The primary index is asked first, by pointer. A node that is not the
primary is looked for among the instances of its key. Until 7.25.4 such a save
wrote a record into the deleted key, and the node was back at the next open
(new after 7.25.4).

```C
json_t *x2 = json_incref(treedb_get_instance(tranger, "my_db", "kids", "version", "x", "v2"));
treedb_delete_instance(tranger, x2, "version", 0);   // 0
treedb_save_node(tranger, x2);                       // -1: no index holds it
json_decref(x2);
```

A node whose pkey2 value was changed in place is not saved either. A pkey2
value names the **instance**, and the record is written under the value that
the node holds now: the new value is a new instance on disk, while memory keeps
the node in the slot of the old value. [`treedb_update_node()`](<#treedb_update_node>)
refuses such a change. A direct save of a node that another slot of its key
holds answers `-1` and logs *"Cannot save a node whose pkey2 value changed in
place: its record would be another instance"*, with `topic_name`, `id`,
`pkey2_name`, `old_value` (the slot that holds the node) and `new_value`. Put
the value back and the node saves again. To make the new value, create the
instance. Only a topic with pkey2s is asked. An empty value is not asked (the save
does not index it). Until 7.25.4 such a save wrote the new instance to disk,
and when the new value was the one of another instance, it took that
instance's slot in memory (new after 7.25.4).

```C
json_t *x = treedb_get_node(tranger, "my_db", "kids", "x");   // x/v1, the primary
json_object_set_new(x, "version", json_string("v9"));
treedb_save_node(tranger, x);                                 // -1: v9 would be a new instance
json_object_set_new(x, "version", json_string("v1"));
treedb_save_node(tranger, x);                                 // 0
treedb_create_node(tranger, "my_db", "kids",                  // the new instance: x/v9
    json_pack("{s:s, s:s}", "id", "x", "version", "v9"));
```

**A save never takes the slot the primary holds.** A save points the slot of
each pkey2 value of the node at the node, and with MORE than one pkey2 an
instance shares with the primary the slots of the values they have in common.
The slot the primary holds stays the primary's: the invariant *"the instance of
the primary's value is the primary"* (see [`treedb_get_instance()`](<#treedb_get_instance>))
holds with any number of pkey2s. Up to 7.25.4 a save of the instance took it: a
lookup of the primary's value answered the instance, and C_NODE's delete-node
through it tombstoned the rows of the primary too, and answered `0`.

```C
/*  pkey2s ['a', 'b']: P (a=1, b=1) is the primary of x, Q (a=1, b=2) an instance  */
treedb_update_node(tranger, Q, json_pack("{s:s}", "note", "q"), TRUE);
treedb_get_instance(tranger, "my_db", "multi", "a", "x", "1");   // P, not Q
treedb_get_instance(tranger, "my_db", "multi", "b", "x", "2");   // Q
```

---

(treedb_set_callback)=
## [`treedb_set_callback()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L2356)

Sets a callback function for `treedb_name` in `tranger`. The callback is triggered on node operations such as creation, update, or deletion.

```C
int treedb_set_callback(
    json_t *tranger,
    const char *treedb_name,
    treedb_callback_t treedb_callback,
    void *user_data,
    treedb_callback_flag_t flags
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the `tranger` instance managing the tree database. |
| `treedb_name` | `const char *` | Name of the tree database where the callback will be set. |
| `treedb_callback` | `treedb_callback_t` | Function pointer to the callback that will be invoked on node operations. |
| `user_data` | `void *` | User-defined data that will be passed to the callback function. |

**Returns**

Returns `0` on success, or a negative error code on failure.

**Notes**

The callback function must follow the `treedb_callback_t` signature and will receive parameters such as `tranger`, `treedb_name`, `topic_name`, `operation`, and `node`. The callback is triggered on events like `EV_TREEDB_NODE_CREATED`, `EV_TREEDB_NODE_UPDATED`, and `EV_TREEDB_NODE_DELETED`.

`EV_TREEDB_NODE_CREATED` comes once for each create, when the node is in every
index of its topic, the ones of its `pkey2s` too (up to 7.44.5 it came before
them). The links of the create come after it. If the link of a `file` column
fails, the create is taken back, and the callback gets
`EV_TREEDB_NODE_CREATED` and then `EV_TREEDB_NODE_DELETED`.

**Do not delete the node of the event inside the event.** The function that
publishes it (`treedb_create_node()`, `treedb_save_node()`, a link) goes on
with that node, and returns it to its caller. The same is true for a
subscriber of the `EV_TREEDB_NODE_*` events of a `C_NODE`. The callback can
write other nodes. To delete this one, post an event to yourself, and delete
the node there:

```C
/*  EV_TREEDB_NODE_CREATED of the topic "devices"  */
PRIVATE int ac_device_created(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    json_t *node = kw_get_dict(gobj, kw, "node", 0, KW_REQUIRED);
    if(!is_known_device(gobj, node)) {
        gobj_post_event(gobj, EV_DELETE_DEVICE,
            json_pack("{s:s}", "id", kw_get_str(gobj, node, "id", "", KW_REQUIRED)),
            gobj
        );
    }
    KW_DECREF(kw)
    return 0;
}
```

---

(treedb_set_files_limits)=
## [`treedb_set_files_limits()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L19447)

The ceiling of a treedb's `file` columns: the largest file one write can cost this process, and the mime types the store will ever hold. A column can NARROW it with its `properties.max_size` / `properties.content_types`, never raise it. Without a call the ceiling is 128 MB and the sixteen types of [`treedb_content_type_of_name()`](#treedb_content_type_of_name). C_TREEDB forwards `files_max_size` / `files_content_types` of `open-treedb` here.

```C
int treedb_set_files_limits(
    json_t      *tranger,
    const char  *treedb_name,
    json_int_t  max_size,
    json_t      *content_types  // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger of the treedb. |
| `treedb_name` | `const char *` | The treedb (must be open). |
| `max_size` | `json_int_t` | Bytes. `0` keeps the current ceiling. |
| `content_types` | `json_t *` | Owned. A list of mime types. `NULL` keeps the current list. |

**Returns**

`0`, or `-1` with *"TreeDB not found"* or *"files content_types must be a list"* logged.

**Example**

```C
treedb_set_files_limits(tranger, "treedb_myapp",
    20*1024*1024,
    json_pack("[s,s,s]", "image/jpeg", "image/png", "application/pdf")
);
```

---

(treedb_set_node_immutable)=
## [`treedb_set_node_immutable()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L11796)

`treedb_set_node_immutable()` marks (or unmarks) a single node as immutable —
once set, the record cannot be deleted by [`treedb_delete_node()`](<#treedb_delete_node>)
or [`treedb_delete_instance()`](<#treedb_delete_instance>), and `force` does NOT
override it.

```C
int treedb_set_node_immutable(
    json_t *tranger,
    json_t *node,   // NOT owned, pure node.
    BOOL   set
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the `tranger` database instance. |
| `node` | `json_t *` | The node to mark/unmark. NOT owned, must be a pure node. |
| `set` | `BOOL` | `TRUE` to mark the node immutable, `FALSE` to clear the mark. |

**Returns**

Returns `0` on success, or a negative error code on failure.

**Notes**

The mark rides the md2 `system_flag` bit (`sf_immutable_record`), NOT a data
column: it persists across reload and is surfaced as `` __md_treedb__`immutable ``.
No user-schema change and no `topic_version` bump are required.

The current primary record is rewritten in place (no new record is appended).
[`treedb_save_node()`](<#treedb_save_node>) re-applies the bit on every later
update, like the snap tag — so the mark is inherited across updates.

To protect a whole topic from deletion (rather than individual records), pass
`system_topic = TRUE` to [`treedb_create_topic()`](<#treedb_create_topic>).

---

(treedb_set_trace)=
## [`treedb_set_trace()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L8746)

Enables or disables trace logging for the TreeDB system.

```C
int treedb_set_trace(
    BOOL set
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `set` | `BOOL` | If `TRUE`, enables trace logging. If `FALSE`, disables it. |

**Returns**

Returns `TRUE` if trace logging was successfully enabled or disabled, otherwise `FALSE`.

**Notes**

This function is useful for debugging and monitoring TreeDB operations.

---

(treedb_set_peer_data)=
## [`treedb_set_peer_data()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L8757)

Say that the data of the calls that follow is from a PEER. A fault of the
DATA is then logged as a WARNING without a stack trace, not as an ERROR with
one: a field required or of the wrong type, an fkey reference that cannot be
linked, a link that closes a cycle or links a node to itself, an unlink
of a child that does not hang from that parent, a create of an id that
exists, a `pkey2` that is not a secondary index, a time of the tkey that the
record cannot keep (since SDK 7.27.0). Since SDK 7.27.0 so is a
fault of the schema of a NEW topic, or of a schema that a peer hands: the
columns, the pkey2s and the hooks
([`treedb_check_new_topic()`](<#treedb_check_new_topic>),
[`treedb_check_file_hooks()`](<#treedb_check_file_hooks>),
[`parse_schema()`](<#parse_schema>)). A store that does not open, and the id
of a list that does not fit `NAME_MAX`, are an ERROR always.

```C
BOOL treedb_set_peer_data(
    BOOL peer_data
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `peer_data` | `BOOL` | `TRUE`: the data in course is a peer's. |

**Returns**

The previous value: put it back after the calls.

**Notes**

For a C caller a bad record is a broken contract, and the ERROR with its stack
says where. For a peer -- a GUI, a remote command -- it is the peer's mistake,
and an ERROR per mistake is noise that any user with the permission can make.
`C_NODE` sets it around the treedb calls of its commands (create, update,
delete, link, unlink, import-db), since SDK 7.27.0 -- see
[what a command names is the peer's data](#c-node-peer-data).

A create and a saved update of a peer do not write the columns that only the
yuno writes (since SDK 7.45.0): see
[a column that only the yuno writes](#c-node-yuno-columns). So a service that
passes the `kw` of a command to [`treedb_create_node()`](<#treedb_create_node>)
does it inside this window, as the agent does in `create-yuno`.

The flag is process-wide, so the treedb turns it OFF wherever code that is
not the treedb's runs inside its calls: while it publishes a change, and
while it appends a record, whose rt lists ([`tranger2_open_rt_mem()`](<#tranger2_open_rt_mem>),
`C_TRANGER`'s `open-rt` publishing `EV_TRANGER_RECORD_ADDED`) are fed in the
same call. A subscriber of either runs as a C caller, and what it writes keeps
its ERRORs. An application's `db_history` writes `treedb_authzs` from its
`EV_TREEDB_NODE_CREATED` handler, inside the create of a peer. A fault of that
write is its own, not the peer's. Restore the flag, do not reset it, because
the calls nest:

```C
BOOL peer_data = treedb_set_peer_data(TRUE);    // the record is a peer's
json_t *node = treedb_create_node(tranger, treedb_name, topic_name, record);
treedb_set_peer_data(peer_data);
```

---

(treedb_peer_data)=
## [`treedb_peer_data()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L8767)

`TRUE` while the data in course is a peer's ([`treedb_set_peer_data()`](<#treedb_set_peer_data>)).

```C
BOOL treedb_peer_data(void);
```

**Returns**

`TRUE` inside a [`treedb_set_peer_data(TRUE)`](<#treedb_set_peer_data>) span.

**Notes**

For a layer above the treedb that logs a failure of the same call: `C_NODE`
logs *"Cannot update node: ... (see the previous log)"* as a WARNING when the
treedb's own log was one.

```C
if(treedb_peer_data()) {
    gobj_log_warning(gobj, 0, "msg", "%s", "cannot update the node", NULL);
} else {
    gobj_log_error(gobj, LOG_OPT_TRACE_STACK, "msg", "%s", "cannot update the node", NULL);
}
```

---

(treedb_shoot_snap)=
## [`treedb_shoot_snap()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L23262)

Captures the current primary set of every user topic by stamping each primary record's `user_flag` field with the snap's id. The function reserves the `id`, the next one of `__snaps__`, and writes it *in place* via `tranger2_write_user_flag()` on the live `.md2` record of each current primary. When every record has the tag, the function registers the snap as a row in `__snaps__` with that `id`. The snap is created with `active: false` — use [`treedb_activate_snap()`](<#treedb_activate_snap>) to switch to it.

```C
int treedb_shoot_snap(
    json_t      *tranger,
    const char  *treedb_name,
    const char  *snap_name,
    const char  *description
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the `tranger` instance managing the TreeDB. |
| `treedb_name` | `const char *` | Name of the TreeDB instance to snapshot. |
| `snap_name` | `const char *` | Name assigned to the snapshot. Must be unique within the treedb — the call fails if one already exists. The literal `"__clear__"` is reserved. It is refused, and so is an empty name: *"Cannot shoot a snap with this name"* (7.45.0+). |
| `description` | `const char *` | Optional description providing details about the snapshot. |

**Returns**

Returns `0` on success, or a negative error code on failure (snap already exists, or the snap `id` will exceed the 16-bit `user_flag` ceiling — that is, `>= 0xFFFF` snaps in this treedb's history).

The ceiling is asked before anything is written (after 7.33.0): when `__snaps__` has handed out the id 65534 (`0xFFFE`), the call logs the ERROR *"Cannot shoot a snap: the ids of __snaps__ are spent, a snap id is a tag of 16 bits and is never reused"*, creates no row and leaves the counter (`last_rowid_id` of `__snaps__/topic_var.json`) as it was. Up to 7.33.0 it created the row, raised the counter and logged the critical *"rowid for tag too big"* at every shot, which ends a yuno whose tranger has `on_critical_error` 2. A numeric id written into `__snaps__` by hand raises that counter too: [`C_NODE`](#gclass-c-node) refuses `create-node` on the topic for that reason.

```C
/*  __snaps__ holds a row with the id "65534"  */
int ret = treedb_shoot_snap(tranger, "treedb_links", "s3", "");
    // -1, ERROR "Cannot shoot a snap: the ids of __snaps__ are spent, ...": no row 's3', the counter as it was
```

A snap exists only when all its records have its tag (7.45.0+). When a tag cannot be written (a full disk), the call logs *"Snap not made: some of its records could not take its tag"* and answers `-1`, and `__snaps__` has no row of it. A stop in the middle of a shot leaves the same. The records keep the tag of a snap that does not exist, and nothing honors it. The same name can be shot again, and it takes a new id. That shot writes a clone of each record that kept the tag (see below), so a shot that fails again and again costs one id and up to one record per node each time: find the cause in the log before you repeat it. Up to 7.44.5 the row was written first. A shot that failed was listed as a snap, and its activation loaded a treedb without the records that had no tag.

```C
/*  the disk is full  */
treedb_shoot_snap(tranger, "treedb_links", "s4", "");   // -1: `snaps` does not list s4
/*  with space again  */
treedb_shoot_snap(tranger, "treedb_links", "s4", "");   // 0: s4 with all the records
```

A snap must have a record of every node, or it is not made (7.45.0+). When a topic of the treedb did not open, the call answers `-1` with *"Cannot shoot a snap: a topic did not open, the snap would not have its records"*. When a node did not load, it answers `-1` with *"Cannot shoot a snap: a node did not load, the snap would not have it"* (`id`). Up to 7.44.5 the snap was made without them, and an activation of it showed a treedb with fewer nodes. See [a topic that did not load whole](<#treedb-topic-not-loaded-whole>).

**Behavior**

For every user topic — and for `__graphs__`, the one meta-topic the photo carries — the function walks the primary index and, for each current primary node, calls `tranger2_write_user_flag(tranger, topic_name, key, t, i_rowid, snap_id)`. This modifies the underlying `.md2` record byte without appending a new instance — so the chronological `rowid` order is preserved, and `tranger2_read_user_flag()` on the same `(topic, key, t, rowid)` immediately returns the new tag.

Because the tag rides on the existing record, the snap captures *exactly* the primaries that were live at shoot-time — including records originally written with `user_flag = 0`. The tag stays on THAT record: a later save of the node appends an untagged record (see [`treedb_save_node()`](<#treedb_save_node>)), so the snap goes on holding what the node was when it was shot.

When the next shoot finds a primary record that *already* carries a tag from an earlier snap (that is, `__md_treedb__.tag != 0 && != snap_id`), the function appends a **clone** of that record via `tranger2_append_record()` with the new snap's id, rather than overwriting the prior tag in place. The cloned record sits at a higher `rowid` and carries only the new snap's tag. The original record keeps its earlier tag intact. This makes multiple snaps over an unchanged set of primaries co-exist: `activate-snap` of either snap can find its own tagged records on reload. Untagged primaries still take the cheaper in-place path — no clone cost when the record is snapped for the first time.

The clone is the newest record of the node. When another instance of its key wrote a newer record (a new instance, created after the load: the primary of the next reload), that record is written again after the clone, untagged, so a shot does not choose the primary of the next reload: up to 7.25.4 the clone was the newest record, and the new instance lost to the photo. The node in memory moves to the clone at once (`g_rowid`, `i_rowid`, `t`, `tm` and `tag` in `__md_treedb__`), and an immutable node keeps its immutable bit on the clone. The clone does not publish `EV_TREEDB_NODE_UPDATED`.

```C
/*  a/v1 is tagged by s1; a/v2 is created after it (the primary of the next reload)  */
treedb_shoot_snap(tranger, "treedb_links", "s2", "second");
    // 0: a clone of a/v1 tagged s2, then the record of a/v2 again, untagged
/*  reopen: a/v2 is the primary; activate s2 and reopen: a/v1 is  */
```

**The layout travels with the photo.** `__graphs__` holds how the treedb was arranged (one record per topic, written by the graph view), and a snap tags it like any other topic, so an activation reads back the arrangement of the shot and not the one in use. `treedb_open_db()` opens `__graphs__` filtered by the activated tag for exactly that. A snap shot before anything was arranged holds no layout, so activating it leaves `__graphs__` empty and the graph uses its automatic layout instead. The other two meta-topics stay out: `__snaps__` cannot tag itself, and `__assets__` is held another way: `assets_held_by_snaps()` walks the links of the records the snap froze, because its blobs are shared by every treedb of the tranger.

```C
/*  the arrangement of `devices`, as the graph view writes it  */
treedb_create_node(tranger, treedb_name, "__graphs__",
    json_pack("{s:s, s:s, s:b, s:{s:{s:{s:i, s:i}}}}",
        "id", "devices", "topic", "devices", "active", 1,
        "properties", "nodes", "dev-a", "x", 10, "y", 20));

treedb_shoot_snap(tranger, treedb_name, "arranged", "");
/*  ... the cards are moved and saved again ...  */
treedb_activate_snap(tranger, treedb_name, "arranged");  // reload: x is 10 again
```

**What a snap holds, and for how long.** Only `shoot-snap` tags records, and a save is always written with tag 0. So `activate-snap` returns every topic to what it was when the snap was shot: rows created after it are absent, and rows updated after it show their content at the shot. This is also true for rows written WHILE the snap is activated. Two earlier rules broke this. Up to 7.22.x a save inherited the node's tag, so the latest snap followed every later update (fixed in 7.23.0). In 7.23.x a save took the tag of the activated snap, so a binary installed during a rollback went into the photo (fixed in 7.24.0). Two guards follow the snap rather than the node's tag in memory:

**After `deactivate-snap`, `shoot-snap` waits for a reload.** The refusal of a
shot while a snap is active (7.25.0) also holds while the treedb is still
LOADED from one: `deactivate-snap` clears the tag on disk but the primary
index in memory is the filtered one until the treedb is opened again, and a
shot of that index, if allowed, is a shot of the photo. C_NODE has no reload command.
The agent's `deactivate-snap` reloads (`restart_nodes()`), and any other yuno is
restarted. Until then `shoot-snap` answers *"reload it first"*.


- [`treedb_delete_node()`](<#treedb_delete_node>) erases the whole key, so it refuses a node any existing snap holds a record of (*"cannot delete node, a snapshot still holds it"*), asking the key's records when the primary carries no tag. `ignore_snaps` overrides (`force` does not, since after 7.24.1).
- `treedb_gc_files()` holds an asset a node named when a snap was shot for as long as that snap's row exists, whether or not the node has moved on. Deleting the snap frees it.

```C
treedb_shoot_snap(tranger, "treedb_yuneta_agent", "pre-upgrade", "before 7.23");
// ... rows created, rows updated ...
treedb_activate_snap(tranger, "treedb_yuneta_agent", "pre-upgrade");   // reload: the state at the shot
```

**Notes**

Snapshots allow restoring the TreeDB to a previous state using [`treedb_activate_snap()`](<#treedb_activate_snap>). Like all snap operations, the visibility change is materialised on the next `treedb_open_db()`, not in memory at call time — see [`treedb_activate_snap()`](<#treedb_activate_snap>) for the reload semantics.

---

(treedb_sniff_content_type)=
## [`treedb_sniff_content_type()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L19036)

The mime type the BYTES say, from their first bytes (magic numbers). Containers shared by several types answer one representative (`video/mp4` for the ISO-BMFF family, `video/webm` for EBML, `audio/ogg` for Ogg). The declared type then picks the member. An SVG or any HTML/XML text is recognized on purpose, as `image/svg+xml` / `text/html`, so the allowlist can REFUSE it by name. Otherwise, declared as `image/png` by a client, it walks past the check. Since 7.34.31 it also knows the gzip (`application/gzip`, the bytes `1F 8B`) and xz (`application/x-xz`, the bytes `FD 37 7A 58 5A 00`) archives, for a treedb that keeps the files of a program ([`program_runner`](../../yunos/program_runner.md)). They are not in the default list of types: only a treedb that names them in `files_content_types` takes them. `application/x-gzip`, the name some browsers give, is taken as gzip.

```C
const char *treedb_sniff_content_type(
    const char  *data,
    size_t      len
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `data` | `const char *` | The first bytes of the file (a few dozen are enough). |
| `len` | `size_t` | How many. Under 4 answers `""`. |

**Returns**

A static string: a mime type, or `""` when the content is not recognized.

**Example**

```C
treedb_sniff_content_type("\x89PNG\r\n\x1a\n....", 12);   /* "image/png" */
treedb_sniff_content_type("  <svg xmlns=...", 16);          /* "image/svg+xml": refused */
treedb_sniff_content_type("\x1f\x8b\x08\x00....", 8);      /* "application/gzip" */
```

---

(treedb_store_files)=
## [`treedb_store_files()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L20277)

The write path of a record with `file` columns: it consumes the `__files__` manifest (and the kw's `gbuffer`), stores the bytes under `.blobs/`, creates or refreshes the `__assets__` node and rewrites every `file` column into its full fkey reference, `__assets__^<id>^as_<topic>_<column>`. [`treedb_create_node()`](#treedb_create_node), [`treedb_update_node()`](#treedb_update_node) and [`treedb_autolink()`](#treedb_autolink) call it. A direct caller needs it only for a kw that never goes through them. Idempotent: a second pass finds full references and no manifest, and does nothing. Design: [`DESIGN-treedb-files.md`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/DESIGN-treedb-files.md).

```C
int treedb_store_files(
    json_t      *tranger,
    const char  *treedb_name,
    const char  *topic_name,
    json_t      *kw     // NOT owned, modified in place
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger of the treedb. |
| `treedb_name` | `const char *` | The treedb. |
| `topic_name` | `const char *` | The topic of the record. |
| `kw` | `json_t *` | The record as it arrived. Modified: each `file` column leaves holding its reference, and `__files__`, `gbuffer` and `__username__` are dropped. A column with a bare id and no manifest names an asset that must already exist. |

The manifest has two doors, one per transport. The second one slices the kw's single `gbuffer`, which carries the bytes of every column:

```json
"__files__": {"map": {"content64": "...", "original_name": "map.pdf", "content_type": "application/pdf"}}
"__files__": {"map": {"offset": 0, "size": 51234, "original_name": "map.pdf", "content_type": "application/pdf"}}
```

**Returns**

`0`, or `-1` with the cause in `gobj_log_last_message()` (a `file` column not flagged `fkey`, a key of the manifest of another type, bytes that do not match the declared type, a type outside the allowlist, a file over the ceiling). The manifest is data of a peer, so a key of another type (`"content64": 5`) is one WARNING, *"File REFUSED: a key of its manifest has another type"* (up to 7.44.5: an ERROR with a stack, and a last message that said "no bytes").

**Example**

```C
json_t *kw = json_pack("{s:s, s:{s:{s:s, s:s, s:s}}}",
    "id", "site-1",
    "__files__",
        "image", "content64", b64, "original_name", "site-1.jpg", "content_type", "image/jpeg"
);
if(treedb_store_files(tranger, "treedb_myapp", "sites", kw) == 0) {
    /* kw.image == "__assets__^<sha256>^as_sites_image" */
}
```

---

(treedb_topic_pkey2s)=
## [`treedb_topic_pkey2s()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L784)

`treedb_topic_pkey2s()` returns a list of primary key secondary values (`pkey2s`) for a given topic in the tree database.

```C
json_t *treedb_topic_pkey2s(
    json_t      *tranger,
    const char  *topic_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the tranger database instance. |
| `topic_name` | `const char *` | The name of the topic whose `pkey2s` values are to be retrieved. |

**Returns**

A JSON list containing the `pkey2s` values of the specified topic. The returned value is not owned by the caller.

**Notes**

The returned list must not be modified or freed by the caller.

---

(treedb_topic_pkey2s_filter)=
## [`treedb_topic_pkey2s_filter()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L826)

`treedb_topic_pkey2s_filter()` retrieves a filtered list of primary key secondary values (`pkey2s`) for a given topic in a TreeDB, based on the provided node and identifier.

```C
json_t *treedb_topic_pkey2s_filter(
    json_t      *tranger,
    const char  *topic_name,
    json_t      *node,      // NOT owned
    const char  *id
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the TimeRanger instance managing the TreeDB. |
| `topic_name` | `const char *` | The name of the topic from which to retrieve `pkey2s` values. |
| `node` | `json_t *` | A JSON object representing the node to filter against. This parameter is not owned by the function. |
| `id` | `const char *` | The primary key identifier used to filter the `pkey2s` values. |

**Returns**

Returns a JSON array containing the filtered `pkey2s` values. The returned object is not owned by the caller and must not be modified or freed.

**Notes**

This function is useful for retrieving secondary key values associated with a primary key in a structured TreeDB topic. The filtering is based on the provided `node` and `id` parameters.

---

(treedb_create_system_schema)=
## [`treedb_create_system_schema()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L1408)

The treedb **meta-schema**: the schema that describes what a schema can say.

```C
json_t *treedb_create_system_schema(void);
```

**Returns**

The meta-schema, which the caller owns.

**Notes**

It is what validates a treedb schema before it is opened, so a schema that
declares an unknown column type or flag is refused where it is written instead
of failing later, once, on the record that happens to use it.

---

(treedb_topic_size)=
## [`treedb_topic_size()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L3977)

`treedb_topic_size()` returns the number of nodes in the specified topic within the given TreeDB instance.

```C
size_t treedb_topic_size(
    json_t      *tranger,
    const char  *treedb_name,
    const char  *topic_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the `tranger` instance managing the TreeDB. |
| `treedb_name` | `const char *` | Name of the TreeDB instance containing the topic. |
| `topic_name` | `const char *` | Name of the topic whose node count is to be retrieved. |

**Returns**

Returns the number of nodes in the specified topic.

**Notes**

If the topic does not exist, the function can return `0`.

---

(treedb_topic_has_its_nodes)=
## [`treedb_topic_has_its_nodes()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L661)

Know if a topic has in memory the node of every id that has records in the disk (7.46.0+).

```C
BOOL treedb_topic_has_its_nodes(
    json_t      *tranger,
    const char  *treedb_name,
    const char  *topic_name
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The tranger of the treedb. |
| `treedb_name` | `const char *` | The name of the treedb. |
| `topic_name` | `const char *` | The name of the topic. |

**Returns**

`TRUE` if every id has its node. `FALSE` if the topic is not open, or if the newest record of an id was not read. A record is not read when it is
damaged, or when its key is not in the file of keys.

**Notes**

A treedb opens without the nodes that it cannot read, and the log says which ones: *"treedb topic loaded WITHOUT the whole history of keys that
cannot be read"*. A node that is not there because it was not read is not the same as one that never was. If your code decides something with that
difference, ask it after the open. `C_AUTHZ` does not open its store without all its roles, because a role can deny
permissions ([A role that cannot be read](#authz-role-not-read)).

**Example**

```C
if(!treedb_topic_has_its_nodes(tranger, "treedb_myapp", "limits")) {
    // a limit is not known: do not start the machines
}
```

---

(treedb_topics)=
## [`treedb_topics()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L3928)

`treedb_topics()` retrieves a list of topic names from the specified TreeDB, optionally returning detailed information in dictionary format.

```C
json_t *treedb_topics(
    json_t       *tranger,
    const char   *treedb_name,
    json_t       *jn_options  // "dict" return list of dicts, otherwise return list of strings
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A reference to the `tranger` database instance. |
| `treedb_name` | `const char *` | The name of the TreeDB from which to retrieve topic names. |
| `jn_options` | `json_t *` | Options for the output format. If set to `"dict"`, returns a list of dictionaries. Otherwise, returns a list of strings. |

**Returns**

A JSON array containing the topic names or a list of dictionaries if `jn_options` is set to `"dict"`. The returned value is not owned by the caller.

**Notes**

The returned JSON object must not be modified or freed by the caller. Use [`treedb_list_treedb()`](<#treedb_list_treedb>) to retrieve available TreeDB names.

---

(treedb_unlink_nodes)=
## [`treedb_unlink_nodes()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L16490)

The `treedb_unlink_nodes()` function removes the hierarchical relationship between a parent and a child node in the tree database, identified by the specified hook.

```C
int treedb_unlink_nodes(
    json_t      *tranger,
    const char  *hook,
    json_t      *parent_node,    // NOT owned, pure node
    json_t      *child_node      // NOT owned, pure node
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | A pointer to the tranger database instance. |
| `hook` | `const char *` | The name of the hook defining the relationship to be removed. |
| `parent_node` | `json_t *` | A pointer to the parent node from which the child node will be unlinked. This node is not owned by the function. |
| `child_node` | `json_t *` | A pointer to the child node that will be unlinked from the parent node. This node is not owned by the function. |

**Returns**

Returns `0` on success, or a negative error code if the unlinking operation fails.
A child whose fkey does not name `parent_node` is not linked to it, so the
call is refused with *"Cannot unlink, the child does not hang from that
parent"*: the hook and the child are left as they are, no
`EV_TREEDB_NODE_UNLINKED` is published and the child is not saved. The check
is the same for the three shapes of an fkey: the string itself, one of the
strings of an array, or a key of a dict.

```C
// ch hangs from p2
treedb_unlink_nodes(tranger, "departments", p1, ch);   // -1, refused, ch untouched
treedb_unlink_nodes(tranger, "departments", p2, ch);   // 0, UNLINKED published, ch saved
```

**Notes**

The function does not take ownership of `parent_node` or `child_node`. This means the caller is responsible for managing their memory. Make sure that the specified `hook` exists before calling [`treedb_unlink_nodes()`](<#treedb_unlink_nodes>).

A save of the child that fails takes the unlink back in memory, answers `-1`,
and tells no event (see [`treedb_link_nodes()`](<#treedb_link_nodes>)).

**The link undone is the child KEY's.** A child's fkey names the parent's key,
and a new instance of the child inherits the fkeys of its primary at its
create, while a hook holds one object per child id: so the OTHER instances of
the child name the parent too, and no hook holds them. The unlink clears the
ref in each of them and saves each one, before the child (the primary of the
key last among them, the child after all: a save makes its record the newest
of its key, the one a reload takes for the primary). When one of those saves
fails, or the child's does, all of them are put back as they were, saved again,
the instance that wrote the newest record of the key before the unlink writes
it again, last, and the unlink answers `-1`. Not for a `file` column (a parent in
`__assets__`): an asset is what each instance holds, its own. Up to 7.25.4 the
other instances kept naming the parent: a delete of it without `force` went,
and they named a node that is gone (*"Node not found"* at the next open, once
one of them was the newest record). Or, once one of them was the newest
record, the reload hung the child from the parent it was unlinked from.

```C
/*  a/v1 hangs from P through `kids`; a/v2 was created after, and inherited
 *  a["parent"] = "parents^P^kids"  */
treedb_unlink_nodes(tranger, "kids", P, a1);   // 0: a/v1 AND a/v2 have parent ""
```

An instance of the child that the parent's hook does not hold is no error of
the unlink either: the hook holds another instance of the child, or, for an
instance that is not the primary, nothing (it inherited the ref and no hook
took it). What happens to the instance the hook holds depends on the call:

- a **relink** -- a [`treedb_link_nodes()`](#treedb_link_nodes) that moves the
  instance it is given to another parent, through a single-valued fkey --
  moves that instance alone. The one the hook holds stays there, naming the
  parent. A dict hook is emptied by pointer only: its slot holds the other
  instance, and keeps it.
- a **direct unlink** (`treedb_unlink_nodes()`) undoes the link of the KEY, as
  above: the instance the hook holds leaves it too, and stops naming the
  parent, like every other instance.

A relink of such an instance to another parent logged *"Child data not found
in dict parent hook"*, of a list hook, though the relink went, and a dict hook
dropped the other instance with it (up to 7.25.4). A primary that names the
parent and that no hook holds is a hook that lost its child: *"Child data not
found in list parent hook"* (or *"... in dict parent hook"*).

```C
/*  b/v1 hangs from P through `kids`; b/v2 was created after, and inherited
 *  b["parent"] = "parents^P^kids". P's hook holds b/v1.  */
treedb_link_nodes(tranger, "kids", Q, b2);     // 0: b/v2 in Q; b/v1 stays in P, naming P
/*  or, instead of that relink:  */
treedb_unlink_nodes(tranger, "kids", P, b2);   // 0: P holds nothing; b/v1 and b/v2 have parent ""
```

---

(treedb_update_node)=
## [`treedb_update_node()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L12067)

`treedb_update_node()` updates an existing node with the provided fields from `kw`, without modifying foreign keys (`fkeys`) or hook fields.

```C
json_t *treedb_update_node(
    json_t *tranger,
    json_t *node,   // NOT owned, pure node.
    json_t *kw,     // owned
    BOOL save
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger database instance. |
| `node` | `json_t *` | Pointer to the existing node to be updated. This parameter is not owned by the function. |
| `kw` | `json_t *` | JSON object containing the fields to update. This parameter is owned by the function. |
| `save` | `BOOL` | If `TRUE`, the updated node is saved to the database. |

**Returns**

Returns a pointer to the updated node. The returned node is not owned by the caller.
Returns `NULL` if the update is refused. A refused update does not change the node and does not save it.

A saved update (`save` TRUE) on a **replica** is refused before the node moves,
with *"Cannot update node, NO master"*: the append, if tried, is refused anyway,
and the node in memory used to take the update all the same, answered as if
written, until the next reload. A memory-only update (`save` FALSE) is a
replica's business and goes on. And a save that fails on a master answers
`NULL` too, where the node was answered whatever the save said.

**A save that fails takes the update back.** The update changes the node in
memory first and saves it after. When the save fails (the files of the key
cannot be written), the node in memory goes back to what the disk has: the
fields the update replaced, and the links of its `file` columns. No event is
told, `EV_TREEDB_NODE_UPDATED` included. In 7.25.4 the node kept the update: a
read answered a value the disk never held, and a retry of the same update
found nothing to write.

```C
/*  the files of the key of `node` are read-only  */
json_t *n = treedb_update_node(tranger, node, json_pack("{s:s}", "name", "x"), TRUE);
/*  n == NULL, the CRITICALs of the write logged, node["name"] as before, no event  */
```

```C
/*  tranger opened with "master": false  */
json_t *n = treedb_update_node(tranger, node, json_pack("{s:s}", "name", "x"), TRUE);
/*  n == NULL, one error logged, node unchanged  */
```

**A `null` in a column flagged `hidden` is no value** (since SDK 7.45.0). A view
answers `null` for it, so a saved update leaves the column as it is, and a
create takes it as an absent field. An empty value of the type empties it:

```C
treedb_update_node(tranger, user, json_pack("{s:n}", "credentials"), TRUE);     // the credentials stay
treedb_update_node(tranger, user, json_pack("{s:{}}", "credentials"), TRUE);    // removed
```

An update whose `id`, or the value of a pkey2, holds a NUL is refused before
anything is stored, as a create is (see [`treedb_create_node()`](#treedb_create_node)):

```C
json_t *n = treedb_update_node(tranger, node,     // node "g1"
    json_pack("{s:s%, s:s}", "id", "g1\0x", (size_t)4, "name", "x"), TRUE);
/*  n == NULL, "Invalid id or pkey2 value: it holds a NUL", node unchanged  */
```

So is an update whose fkey column holds a reference with a NUL (7.27.0+).
The update writes no ordinary fkey, but it links the `file` columns of its
`kw`, and up to 7.26.9 it read their reference up to the NUL: `"\u0000junk"`
unlinked the file and `"<id>\u0000evil"` linked the asset `<id>`, both
answered as a success:

```C
json_t *n = treedb_update_node(tranger, item1,    // 'image' is a `file` column
    json_pack("{s:s, s:s%}", "id", "item1", "image", "\0junk", (size_t)5), TRUE);
/*  n == NULL, "Invalid fkey reference: it holds a NUL", the image still linked  */
```

A saved update whose tkey time does not fit the md2 row (negative, or past
the 44 bits of [`TRANGER2_MAX_TIME`](#timeranger2-max-time)) is refused
before the node moves, as [`treedb_create_node()`](<#treedb_create_node>)
refuses it: *"Node refused: the time of its tkey does not fit a record
(negative, or past 44 bits)"*, a WARNING inside the window of a peer's data,
an ERROR with a stack for C code (new after 7.26.9). An update that does not
write the tkey keeps the time the node had, and a memory-only update
(`save` FALSE) is not asked.

```C
/*  topic `events`, tkey `when`: the node keeps "@1760000000 +0000"  */
json_t *n = treedb_update_node(tranger, node,
    json_pack("{s:s}", "when", "@99999999999999 +0000"), TRUE);   // NULL, node unchanged
```

**Notes**

Foreign keys (`fkeys`) and hook fields are not updated by [`treedb_update_node()`](<#treedb_update_node>).
The returned node must not be modified or freed by the caller.

A pkey2 value names an **instance**, so an update cannot change it. A `kw` that
carries a pkey2 with a different value, the empty string included, is refused
(*"An update cannot change a pkey2 value, create the instance"*). A `kw` that
carries the same value is an ordinary update. To add an instance, create it:

```C
/*  topic `binaries`, pkey2s: 'version'  */
json_t *node = treedb_get_node(tranger, treedb_name, "binaries", "ycommand");

/*  Refused: this would move the node to another instance  */
treedb_update_node(tranger, node, json_pack("{s:s}", "version", "7.21.0"), TRUE);

/*  Right: a second instance of the same id  */
treedb_create_node(tranger, treedb_name, "binaries",
    json_pack("{s:s, s:s}", "id", "ycommand", "version", "7.21.0"));
```

Only the fields the `kw` carries are normalized — with ONE exception, a column
flagged `now`: the clock writes it, not the caller, so no `kw` ever carries
one. Every write stamps it, create and update, `writable` or not, persistent
or volatile (since after 7.24.1. 7.24.0 stamped it on an update only when it
was `writable`). The instant a record was BORN is a `time` column without
`now`: the create gives it the clock when the kw brings no value, and an
update leaves it alone. A `now` column is an integer epoch. A `now` column of any other type
is not stamped.

```C
/*  `now`: every write stamps it -- when this record was last written  */
"updated", "id","updated", "type","integer", "flag",["persistent","time","now"]

/*  `time` alone: the create stamps it -- when this record was born  */
"t",       "id","t",       "type","integer", "flag",["persistent","time"]
```

```C
/*  `time` moves to the clock although the kw says nothing about it  */
treedb_update_node(tranger, layout,
    json_pack("{s:o}", "properties", json_pack("{s:{s:i,s:i}}",
        "dev-a", "x", 30, "y", 40)),
    TRUE);
```

---

(treedb_update_node_and_links)=
## [`treedb_update_node_and_links()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L16315)

`treedb_update_node_and_links()` writes a record over a node as ONE write: its fields (as [`treedb_update_node()`](<#treedb_update_node>) does), its links replaced by the ones the fkey columns of the record name (as [`treedb_replace_links()`](<#treedb_replace_links>) does), and a save. It is what [`C_NODE`](#gclass-c-node) runs for an `update-node` with `autolink`.

```C
json_t *treedb_update_node_and_links(
    json_t  *tranger,
    json_t  *node,          // NOT owned, pure node
    json_t  *kw,            // owned
    BOOL    with_fields,    // FALSE: the links alone
    BOOL    *links_refused  // optional
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | Pointer to the tranger database instance. |
| `node` | `json_t *` | The node to write. Must be a pure node. Not owned. |
| `kw` | `json_t *` | The record: its fields, and in its fkey columns the parents the node must have. Owned. |
| `with_fields` | `BOOL` | `TRUE`: write the fields and the links. `FALSE`: write the links alone, for a node just created from the same record (the create wrote its fields). |
| `links_refused` | `BOOL *` | Optional. Set to `TRUE` when a link failed, else `FALSE`. |

**Returns**

The node (NOT yours), or `NULL` when the update is refused (for the same causes as [`treedb_update_node()`](<#treedb_update_node>): a replica, a field the schema refuses, a changed pkey2 value) or the save fails. Every failure is logged, and after a `NULL` nothing moved.

**Notes**

A link that cannot be made is logged and skipped, `*links_refused` is set, and
the record is saved all the same: a link can be repaired later, a lost record
cannot. The causes of a refused link are the ones of
[`treedb_replace_links()`](<#treedb_replace_links>), and its column keeps the
links it had.

The node is saved always, also when no field and no link changed.

**A save that fails takes the whole write back.** The fields, the links and
the hooks of the parents go back in memory to what the disk has, and none of
the events of the write is told. When the save goes through, the events are
told in their order, `EV_TREEDB_NODE_UPDATED` last.

In 7.25.4 `C_NODE` made this write with three calls: `treedb_update_node()`
without save, `treedb_replace_links()` without save, and
[`treedb_save_node()`](<#treedb_save_node>). The first two closed as
successes, so a failed save took nothing back: memory kept the fields and the
links until the next load, and `EV_TREEDB_NODE_LINKED` was already told.

**Example**

```C
/*  alice hangs from nobody; `ghost` is not a department  */
BOOL links_refused = FALSE;
json_t *n = treedb_update_node_and_links(
    tranger,
    alice,
    json_pack("{s:s, s:s, s:[s, s]}",
        "id", "alice",
        "username", "Alice",
        "departments",
            "departments^direction^users",
            "departments^ghost^users"
    ),
    TRUE,
    &links_refused
);
/*  n == alice, saved once with username "Alice"; links_refused is TRUE,
 *  the column is replaced whole or not at all, so alice still hangs from
 *  nobody, direction included ("fkey reference: parent node not found")  */
```

```C
/*  the same call, with the files of the key of alice read-only  */
/*  n == NULL, the CRITICALs of the write logged, alice as the disk has
 *  her (username and links), direction does not hook her, no event        */
```

---

(get_hook_list)=
## [`get_hook_list()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L8775)

`get_hook_list()` converts hook data of various JSON types into a uniform JSON array of child node references. This normalizes the different internal representations of hook data (array, object, or dict) into a single list format for iteration.

```C
json_t *get_hook_list(
    hgobj gobj,
    json_t *hook_data
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance used for logging. |
| `hook_data` | `json_t *` | **Not owned.** The hook field data from a node. Can be a JSON array (returned as-is with incremented refcount), a JSON object (values are collected into a new array), or a JSON string (currently unsupported, logs an error). |

**Returns**

A new JSON array containing the child references from the hook data. The caller owns the returned array and must call `json_decref()` on it. Returns `NULL` if the hook data type is not supported.

**Notes**

When `hook_data` is a JSON array, the returned array is the same object with an incremented reference count. When it is a JSON object (dict-based hook), the object values are extracted into a new array.

---

(topic_desc_fkey_names)=
## [`topic_desc_fkey_names()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L4597)

`topic_desc_fkey_names()` extracts the names of all foreign key (`fkey`) fields from a topic descriptor. It iterates over the columns in the topic descriptor and collects the `id` of each column whose `flag` contains the word `"fkey"`.

```C
json_t *topic_desc_fkey_names(
    json_t *topic_desc
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `topic_desc` | `json_t *` | **Owned.** A JSON array describing the topic columns (the topic descriptor). It is consumed (decremented) by this function. |

**Returns**

A new JSON array of strings, each being the `id` of a column flagged as `fkey`. The caller owns the returned array and must call `json_decref()` on it.

**Notes**

The `topic_desc` parameter is consumed by this function. Do not use it after calling `topic_desc_fkey_names()`. See also [`topic_desc_hook_names()`](#topic_desc_hook_names) for the equivalent function for hook fields.

---

(topic_desc_hook_names)=
## [`topic_desc_hook_names()`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/timeranger2/src/tr_treedb.c#L4572)

`topic_desc_hook_names()` extracts the names of all hook fields from a topic descriptor. It iterates over the columns in the topic descriptor and collects the `id` of each column whose `flag` contains the word `"hook"`.

```C
json_t *topic_desc_hook_names(
    json_t *topic_desc
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `topic_desc` | `json_t *` | **Owned.** A JSON array describing the topic columns (the topic descriptor). It is consumed (decremented) by this function. |

**Returns**

A new JSON array of strings, each being the `id` of a column flagged as `hook`. The caller owns the returned array and must call `json_decref()` on it.

**Notes**

The `topic_desc` parameter is consumed by this function. Do not use it after calling `topic_desc_hook_names()`. See also [`topic_desc_fkey_names()`](#topic_desc_fkey_names) for the equivalent function for fkey fields.

---

