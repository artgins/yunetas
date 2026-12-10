# kwid — JSON path access

Structured access to nested JSON (`kw`) payloads using dotted or `id`-based paths. `kwid_*` helpers are the standard way to read, write, and navigate event payloads in Yuneta.

Source code:

- [`kwid.h`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.h)
- [`kwid.c`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c)

(kw_add_binary_type)=
## [`kw_add_binary_type()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L70)

Registers a new binary type for serialization and deserialization in the kw system. `kw_add_binary_type()` associates a binary field with its serialized representation and provides functions for handling reference counting.

```C
int kw_add_binary_type(
    const char *binary_field_name,
    const char *serialized_field_name,
    serialize_fn_t serialize_fn,
    deserialize_fn_t deserialize_fn,
    incref_fn_t incref_fn,
    decref_fn_t decref_fn
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `binary_field_name` | `const char *` | The name of the binary field to be registered. |
| `serialized_field_name` | `const char *` | The name of the corresponding serialized field. |
| `serialize_fn` | `serialize_fn_t` | Function pointer for serializing the binary field. |
| `deserialize_fn` | `deserialize_fn_t` | Function pointer for deserializing the binary field. |
| `incref_fn` | `incref_fn_t` | Function pointer for incrementing the reference count of the binary field. |
| `decref_fn` | `decref_fn_t` | Function pointer for decrementing the reference count of the binary field. |

**Returns**

Returns `0` on success, or `-1` if the maximum number of serialized fields was reached.

**Notes**

The function maintains an internal table of registered binary types. If the table is full, an error is logged, and the function returns `-1`.

A binary field counts only at the **top level** of a kw dict: [`kw_incref()`](#kw_incref), [`kw_decref()`](#kw_decref), [`kw_twin()`](#kw_twin), [`kw_duplicate()`](#kw_duplicate), [`kw_update_missing()`](#kw_update_missing) and the serializers look for it there, and nowhere else. Its name is never data of a peer: [`gbuf2json_from_peer()`](#gbuf2json_from_peer) and [`anystring2json_from_peer()`](#anystring2json_from_peer) drop a `"gbuffer"` key at any depth, and [`kw_deserialize()`](#kw_deserialize) drops it from the top level of a frame's kw. `gobj_start_up()` registers the only one, `gbuffer`:

```C
kw_add_binary_type(
    "gbuffer",
    "__gbuffer___",
    (serialize_fn_t)gbuffer_serialize,
    (deserialize_fn_t)gbuffer_deserialize_from_peer,
    (incref_fn_t)gbuffer_incref,
    (decref_fn_t)gbuffer_decref
);
```

A new binary type has to be dropped at that frontier too. Otherwise, a peer's integer under its name is taken for a pointer.

---

(kw_clone_by_keys)=
## [`kw_clone_by_keys()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2828)

The function `kw_clone_by_keys()` returns a new JSON object containing only the keys specified in `keys`. The keys can be provided as a string, a list of strings, or a dictionary where the keys are the desired fields. If `keys` is empty, the original JSON object is returned. A key is a KEY, not a path: one holding the delimiter is that key (since SDK 7.26.9. Until then, it was READ as a path and WRITTEN as a key, so the field `b` of `a` came out under one flat key ``a`b``). Use [`kw_clone_by_path()`](#kw_clone_by_path) for paths.

```C
json_t *kw_clone_by_keys(
    hgobj   gobj,
    json_t *kw,     // owned
    json_t *keys,   // owned
    BOOL    verbose
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the GObj (Generic Object) system, used for logging and error handling. |
| `kw` | `json_t *` | The JSON object to be filtered. This parameter is owned and will be decremented. |
| `keys` | `json_t *` | A JSON object specifying the keys to retain. It can be a string, a list of strings, or a dictionary. This parameter is owned and will be decremented. |
| `verbose` | `BOOL` | If `TRUE`, logs an error when a specified key is not found in `kw`. |

**Returns**

A new JSON object containing only the specified keys. If `keys` is empty, the original `kw` is returned. The caller owns the returned JSON object.

**Notes**

If `keys` is a dictionary or list, only the keys present in `keys` will be retained in the returned JSON object. If `verbose` is enabled, missing keys will be logged as errors.

---

(kw_clone_by_not_keys)=
## [`kw_clone_by_not_keys()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2912)

Return a new JSON object excluding the specified keys from the input `json_t *`. The keys can be provided as a string, dictionary, or list. If no keys are specified, an empty JSON object is returned. A key is a KEY, not a path (since SDK 7.26.9. Before, a key holding the delimiter was never excluded).

```C
json_t *kw_clone_by_not_keys(
    hgobj      gobj,
    json_t     *kw,     // owned
    json_t     *keys,   // owned
    BOOL       verbose
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Pointer to the GObj instance for logging and error handling. |
| `kw` | `json_t *` | The input JSON object to be cloned, excluding the specified keys. This parameter is owned and will be decremented. |
| `keys` | `json_t *` | A JSON object, list, or string specifying the keys to exclude from the cloned object. This parameter is owned and will be decremented. |
| `verbose` | `BOOL` | If `TRUE`, logs an error when a specified key is not found in the input JSON object. |

**Returns**

A new `json_t *` object with the specified keys removed. If no keys are specified, an empty JSON object is returned.

**Notes**

The function performs a shallow copy of the input JSON object, removing the specified keys. The input `kw` and `keys` parameters are owned and will be decremented.

---

(kw_clone_by_path)=
## [`kw_clone_by_path()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2796)

Return a new JSON object containing only the keys specified in `paths`. If `paths` is empty, the original JSON object is returned. This function does not perform a deep copy.

```C
json_t *kw_clone_by_path(
    hgobj gobj,
    json_t *kw,     // owned
    const char **paths
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the GObj context. |
| `kw` | `json_t *` | The JSON object to be cloned. This parameter is owned and will be decremented. |
| `paths` | `const char **` | An array of key paths specifying which keys to include in the cloned JSON object. |

**Returns**

A new JSON object containing only the specified keys. If `paths` is empty, the original JSON object is returned.

**Notes**

This function does not perform a deep copy. The returned JSON object contains references to the original values.

---

(kw_collapse)=
## [`kw_collapse()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L3483)

`kw_collapse()` returns a new JSON object where arrays or dictionaries exceeding specified size limits are collapsed into a placeholder structure indicating their path and size.

```C
json_t *kw_collapse(
    hgobj gobj,
    json_t *kw,         // not owned
    int collapse_lists_limit,
    int collapse_dicts_limit
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the calling object, used for logging and error reporting. |
| `kw` | `json_t *` | The JSON to be processed. Must be a dictionary or a top-level array. |
| `collapse_lists_limit` | `int` | The maximum allowed size for lists before they are collapsed. |
| `collapse_dicts_limit` | `int` | The maximum allowed size for dictionaries before they are collapsed. |

**Returns**

A new JSON object with large lists and dictionaries collapsed. Returns `NULL` if `kw` is neither a dictionary nor an array.

**Notes**

Collapsed elements are replaced with a structure containing `__collapsed__` metadata, including their path and size.

A list is walked as a dict is, also a **top-level array**. A dict in it is collapsed one level. A list in it is walked the same way, and it is collapsed when it has more items than `collapse_lists_limit`. A scalar is copied. The path of an item is its numeric index after the path of the list, so [`kw_find_path()`](<#kw_find_path>) finds it again. Thus a caller can drill into a list and use the paths of the answer. The `print-tranger path=` drill uses this.

```C
json_t *kw = json_pack("{s:[[i,i,i,i], [i]]}", "rows", 1, 2, 3, 4, 5);
json_t *view = kw_collapse(gobj, kw, 3, 0);
// {"rows": [[{"__collapsed__": {"path": "rows`0", "size": 4}}], [5]]}
JSON_DECREF(view)
JSON_DECREF(kw)
```

Up to 7.31.29 a list in a list was the list of `kw` itself, whole: no limit applied to it.

A container (a dict or a list) that is already above it on the walk answers collapsed, whatever its size. An example is a json that holds itself: a node of a treedb that hangs, by two hooks, from its own child. A container 64 levels down answers collapsed too. The check uses the containers on the walk to the item, not every container seen before. Thus a dict that two parents hold (the `id` index of a treedb and the hook of its parent) is shown under each parent. The answer is always a tree, it shares no container with `kw`, and it can be dumped. Up to 7.31.29 the walk of a json that holds itself did not end: the process ran out of stack or of memory.

```C
json_t *a = json_object();
json_t *b = json_object();
json_object_set(a, "child", b);
json_object_set(b, "parent", a);   // a holds itself, through b
json_t *view = kw_collapse(gobj, a, 0, 0);
// {"child": {"parent": {"__collapsed__": {"path": "child`parent", "size": 1}}}}
JSON_DECREF(view)
json_object_del(b, "parent");      // break the cycle before the decref
JSON_DECREF(a)
JSON_DECREF(b)
```

---

(kw_decref)=
## [`kw_decref()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L333)

`kw_decref()` decrements the reference count of a JSON object and its associated binary fields, freeing memory if necessary.

```C
json_t *kw_decref(
    json_t *kw
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `kw` | `json_t *` | The JSON object whose reference count will be decremented. |

**Returns**

Returns `NULL` if the operation is successful or if `kw` is already `NULL`. If an error occurs, logs an error message and returns `NULL`.

**Notes**

If `kw` is `NULL`, the function returns immediately.
If the reference count of `kw` is already zero or negative, an error is logged.
If `kw` contains binary fields, their reference counts are also decremented using the appropriate function.
Uses [`JSON_DECREF`](#JSON_DECREF) to safely decrement the reference count of `kw`.

---

(kw_delete)=
## [`kw_delete()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L955)

The function `kw_delete()` removes a value from a JSON dictionary based on a specified path.

```C
int kw_delete(
    hgobj    gobj,
    json_t  *kw,
    const char *path
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the gobj (generic object) that can be used for logging or context. |
| `kw` | `json_t *` | A JSON dictionary from which the value will be deleted. |
| `path` | `const char *` | The path to the value that must be removed from the dictionary. |

**Returns**

Returns 0 on success, or -1 if the specified path does not exist.

**Notes**

If the path does not exist, an error is logged, and the function returns -1. The function does not support deleting values from JSON arrays.

---

(kw_delete_metadata_keys)=
## [`kw_delete_metadata_keys()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L3200)

Removes metadata keys from the given JSON object. Metadata keys are identified by the convention of starting with '__'.

```C
int kw_delete_metadata_keys(
    json_t *kw  // NOT owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `kw` | `json_t *` | A JSON object from which metadata keys will be removed. The object is not owned by the function. |

**Returns**

Returns 0 upon successful removal of metadata keys.

**Notes**

Metadata keys are identified as keys that start with '__'.
Only the first level of keys in the JSON object is checked and removed.
This function does not modify nested objects or arrays.

---

(kw_delete_private_keys)=
## [`kw_delete_private_keys()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L3170)

Deletes private keys from the given JSON object. Private keys are identified by names that begin with a single underscore (`_`).

```C
int kw_delete_private_keys(
    json_t *kw  // NOT owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `kw` | `json_t *` | A JSON object from which private keys will be removed. The object is not owned by the function. |

**Returns**

Returns `0` on success.

**Notes**

This function only removes private keys at the first level of the JSON object. It does not perform a deep traversal.

---

(kw_delete_subkey)=
## [`kw_delete_subkey()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L1006)

Deletes a sub-key from a JSON dictionary located at the specified path. If the sub-key does not exist, an error is logged.

```C
int kw_delete_subkey(
    hgobj    gobj,
    json_t  *kw,
    const char *path,
    const char *key
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The handler object used for logging errors. |
| `kw` | `json_t *` | The JSON dictionary from which the sub-key will be deleted. |
| `path` | `const char *` | The path to the dictionary containing the sub-key. |
| `key` | `const char *` | The sub-key to be deleted. |

**Returns**

Returns 0 on success, or -1 if the sub-key or dictionary is not found.

**Notes**

If the dictionary at the specified path does not exist, an error is logged. If the sub-key does not exist, an error is also logged.

---

(kw_deserialize)=
## [`kw_deserialize()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L231)

The function `kw_deserialize()` deserializes the serialized fields of a kw **received from a peer** (the kw of an inter-event of the wire: [`iev_create_from_gbuffer()`](#iev_create_from_gbuffer) is its caller), converting them back into their binary representation. A binary field the peer wrote as such (a `"gbuffer"` integer) is dropped first: a peer cannot hand over a pointer. A serialized `"__gbuffer___"` becomes the `"gbuffer"` of the kw through [`gbuffer_deserialize_from_peer()`](#gbuffer_deserialize_from_peer): one that cannot be read is ONE warning and a `"gbuffer"` of `0`. It is not for what we serialized ourselves: read that with [`gbuffer_deserialize()`](#gbuffer_deserialize), which says a failure as an ERROR.

```C
json_t *kw_deserialize(
    hgobj     gobj,
    json_t   *kw
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | ``hgobj`` | A handle to the gobj (generic object) that can be used for logging or context. |
| `kw` | ``json_t *`` | A JSON object containing serialized fields that need to be deserialized. |

**Returns**

Returns the same JSON object `kw` with its serialized fields converted back to their original binary representation.

**Notes**

The function iterates over predefined serialized fields and applies the corresponding deserialization function. If a field is found, the serialized field is removed from the JSON object.

**Example**

```C
// The kw of a frame: {"jwt": "...", "__gbuffer___": {"label": "", "data": "cGVlciBieXRlcw=="}}
kw = kw_deserialize(gobj, kw);
gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
// gbuf holds "peer bytes"; it is released with the kw (KW_DECREF)
```

---

(kw_duplicate)=
## [`kw_duplicate()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2727)

`kw_duplicate()` creates a deep copy of a JSON object or array, processing serialized fields to make sure that proper duplication.

```C
json_t *kw_duplicate(
    hgobj gobj,
    json_t *kw  // NOT owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Handle to the gobj (generic object) for logging and error handling. |
| `kw` | `json_t *` | The JSON object or array to duplicate. Must not be NULL. |

**Returns**

A new JSON object or array that is a deep copy of `kw`, with serialized fields properly handled. Returns `NULL` if `kw` is not an object or array.

**Notes**

Unlike `json_deep_copy()`, [`kw_duplicate()`](#kw_duplicate) processes serialized fields to make sure that correct duplication of binary data.

The binary field counts only at the TOP level of a dict, as in [`kw_incref()`](#kw_incref): the copy takes a reference of its own of the `gbuffer` there, and [`KW_DECREF`](#kw_decref) of the copy releases it. A `"gbuffer"` nested in a dict, or in a list, is copied as an integer and nothing more. Up to 7.30.16 it was increfed at any depth: a peer's `{"x": {"gbuffer": 4096}}` (which [`kw_deserialize()`](#kw_deserialize) does not clean, it is not the top level) made `gbuffer_incref()` write at address 4096 -- a crash -- and a real gbuffer nested that way leaked, because `kw_decref()` never releases a nested one.

```C
json_t *kw = json_pack("{s:I, s:{s:I}}",
    "gbuffer", (json_int_t)(uintptr_t)gbuf,     // the binary field: increfed in the copy
    "x", "gbuffer", (json_int_t)4096            // data: copied as an integer
);
json_t *copy = kw_duplicate(gobj, kw);
KW_DECREF(copy)     // releases the copy's reference of gbuf
KW_DECREF(kw)       // and kw its own
```

A string is copied as it is, with its bytes and its length, as `json_deep_copy()` copies it: a NUL inside it is kept (a frame of a peer is decoded with `JSON_ALLOW_NUL`), and so is a text or a key made with a `_nocheck` function of jansson that is not UTF-8. Up to 7.33.0 each string was copied with `json_string(json_string_value())`: the copy of a text with a NUL ended at the NUL, and a text or a key that is not UTF-8 was left out of the copy with nothing said (in a list, the items after it moved down one place). [`kw_filter_private()`](#kw_filter_private) and [`kw_filter_metadata()`](#kw_filter_metadata) copy the same way.

```C
json_t *kw = json_pack("{s:o}", "payload", json_stringn("a\0b", 3));
json_t *copy = kw_duplicate(gobj, kw);
json_string_length(json_object_get(copy, "payload"));   // 3 (1 up to 7.33.0)
json_equal(copy, kw);                                    // 1
KW_DECREF(copy)
KW_DECREF(kw)
```

---

(kw_twin)=
## [`kw_twin()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2751)

`kw_twin()` makes a twin of a kw dict: a NEW top-level object whose values are the SAME json values of `kw`, increfed, not copied. Its binary fields (`gbuffer`) are increfed as [`kw_incref()`](#kw_incref) does.

```C
json_t *kw_twin(
    hgobj gobj,
    json_t *kw  // NOT owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj, for the log of an error. |
| `kw` | `json_t *` | The kw dict to twin. It is not owned. |

**Returns**

A new kw dict, yours, which you release with `KW_DECREF`. Returns `NULL`, logged, when `kw` is not a dict.

**Notes**

The twin is a kw of its own at the top level. Adding, removing or replacing a top-level key of it does not touch `kw`. Each of the two releases its own reference of a gbuffer, so `kw_decref()` of both never releases one twice.

A nested value is SHARED with `kw`. A caller that changes a nested value in place replaces it with a copy first.

The cost does not grow with the size of the nested values, unlike [`kw_duplicate()`](#kw_duplicate). [`gobj_publish_event()`](#gobj_publish_event) gives one to each subscription with a `__local__` or a `__global__` (since 7.25.5).

```C
json_t *twin = kw_twin(gobj, kw);           // kw carries a "gbuffer"
json_object_set_new(twin, "tag", json_string("mine"));   // kw has no "tag"
json_t *md = json_object_get(twin, "__md_iev__");
if(md && md->refcount > 1) {                 // shared with kw: copy it before changing it
    json_object_set_new(twin, "__md_iev__", json_deep_copy(md));
}
KW_DECREF(twin)                              // releases the twin's gbuffer reference only
```

---

(kw_filter_metadata)=
## [`kw_filter_metadata()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L3871)

The function `kw_filter_metadata()` returns a duplicate of the given JSON object or array, removing all metadata keys that begin with '__'.

```C
json_t *kw_filter_metadata(
    hgobj gobj,
    json_t *kw  // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the GObj system, used for logging errors. |
| `kw` | `json_t *` | The JSON object or array to be filtered. This parameter is owned and will be decremented. |

**Returns**

A new JSON object or array with all metadata keys removed. The caller owns the returned JSON object.

**Notes**

Metadata keys are identified as those beginning with '__'. If `kw` is not an object or array, an error is logged, and `NULL` is returned.

The binary field is copied as [`kw_duplicate()`](#kw_duplicate) copies it: increfed at the top level only. Up to 7.30.16 a `"gbuffer"` at any depth was increfed, so a node of a treedb holding `"_geometry": {"gbuffer": 4096}`, written by a peer with `update-node`, crashed every `saved-schema` after it, across restarts.

```C
json_t *clean = kw_filter_metadata(gobj, json_incref(node));   // node: {"id": "a", "__md_treedb__": {...}}
// clean: {"id": "a"}
JSON_DECREF(clean)
```

---

(kw_filter_private)=
## [`kw_filter_private()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L3845)

The function `kw_filter_private()` returns a duplicate of the given JSON object or array, removing all private keys that begin with a single underscore (`_`).

```C
json_t *kw_filter_private(
    hgobj gobj,
    json_t *kw  // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the GObj instance, used for logging errors. |
| `kw` | `json_t *` | The JSON object or array to be filtered. This parameter is owned and will be decremented. |

**Returns**

A new JSON object or array with private keys removed. The caller owns the returned JSON object.

**Notes**

Private keys are identified as those that begin with a single underscore (`_`). The function uses `_duplicate_object()` and `_duplicate_array()` to create a filtered copy of the input JSON. The binary field is copied as [`kw_duplicate()`](#kw_duplicate) copies it: increfed at the top level only.

```C
json_t *pub = kw_filter_private(gobj, json_incref(record));    // record: {"id": "a", "_geometry": {...}}
// pub: {"id": "a"}
JSON_DECREF(pub)
```

---

(kw_find_json_in_list)=
## [`kw_find_json_in_list()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L1120)

Search for a JSON item in a JSON list and return its index. If the item is not found, return -1. The comparison is performed using [`json_is_identical()`](<#json_is_identical>).

```C
int kw_find_json_in_list(
    hgobj     gobj,
    json_t   *kw_list,  // not owned
    json_t   *item,     // not owned
    kw_flag_t flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Pointer to the gobj context. |
| `kw_list` | `json_t *` | JSON array to search within. Must not be NULL. |
| `item` | `json_t *` | JSON item to search for in `kw_list`. Must not be NULL. |
| `flag` | `kw_flag_t` | Flags to modify behavior. If `KW_VERBOSE` is set, errors will be logged. |

**Returns**

Returns the index of `item` in `kw_list` if found, otherwise returns -1.

**Notes**

If `kw_list` is not a JSON array or `item` is NULL, the function returns -1. If `KW_VERBOSE` is set in `flag`, an error message is logged when `item` is not found.

---

(kw_find_path)=
## [`kw_find_path()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L611)

The function `kw_find_path()` retrieves a JSON value from a hierarchical JSON structure by following a specified path. It traverses dictionaries and lists to locate the desired value.

```C
json_t *kw_find_path(
    hgobj      gobj,
    json_t    *kw,
    const char *path,
    BOOL       verbose
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the calling object, used for logging and error reporting. |
| `kw` | `json_t *` | The JSON object or array to search within. |
| `path` | `const char *` | The path to the desired value, using the configured delimiter (default: '`'). |
| `verbose` | `BOOL` | If `TRUE`, logs errors when the path is not found. |

**Returns**

Returns a pointer to the JSON value found at the specified path. If the path is invalid or not found, returns `NULL`.

**Notes**

The function [`kw_find_path()`](#kw_find_path) supports traversing both dictionaries and lists. A segment is a key of a dict, or the number of an item of a list. It walks the path in a LOOP, a segment a turn, so a path of any depth and a segment of any length are walked (since 7.27.0). With `verbose` FALSE nothing is logged for a path that is not there -- a key or an index that is not there, or a segment under a value that is not a dict or a list --: the caller decides what it means. Only a broken call or a broken json is an ERROR, whatever `verbose` says: `kw` not a dict or a list, a `NULL` path, and a container met on the way with a refcount of 0 (*"json refcount 0"*: a json already freed, our own invariant broken).

```C
json_t *kw = json_pack("{s:{s:[i,i]}}", "topics", "ids", 7, 8);
json_t *v = kw_find_path(gobj, kw, "topics`ids`1", FALSE);    /* 8 */
v = kw_find_path(gobj, kw, "topics`names`0", FALSE);           /* NULL, nothing logged */
v = kw_find_path(gobj, kw, "topics`ids`1`x", TRUE);            /* NULL, an ERROR: "Segment is not a dict or a list" */
```

Up to 7.26.9 it recursed once per segment, and the walk was cut at 64 segments and at a segment of 255 bytes -- each one an ERROR even with `verbose` FALSE, and a path that is there answered as not found. A peer's `print-tranger path=` reached it, so `C_TRANGER` and `C_NODE` walked the path themselves and refused those with a WARNING. They call it now.

---

(kw_find_str_in_list)=
## [`kw_find_str_in_list()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L1038)

`kw_find_str_in_list()` searches for a string in a JSON list and returns its index if found, otherwise returns -1.

```C
int kw_find_str_in_list(
    hgobj      gobj,
    json_t *   kw_list,
    const char *str
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the gobj instance, used for logging errors. |
| `kw_list` | `json_t *` | A JSON array to search within. |
| `str` | `const char *` | The string to search for in the JSON list. |

**Returns**

Returns the index of the string in the list if found, otherwise returns -1.

**Notes**

The function only searches for exact string matches within the JSON array.

---

(kw_get_bool)=
## [`kw_get_bool()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2226)

Retrieves a boolean value from a JSON dictionary at the specified `path`. If the key does not exist, the `default_value` is returned. Supports type conversion from integers, strings, and null values.

```C
BOOL kw_get_bool(
    hgobj      gobj,
    json_t     *kw,
    const char *path,
    BOOL       default_value,
    kw_flag_t  flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Pointer to the GObj instance for logging and error handling. |
| `kw` | `json_t *` | JSON dictionary to search for the boolean value. |
| `path` | `const char *` | Path to the boolean value within the JSON dictionary. |
| `default_value` | `BOOL` | Default boolean value to return if the key is not found. |
| `flag` | `kw_flag_t` | Flags controlling behavior, such as `KW_REQUIRED` for logging errors if the key is missing. |

**Returns**

Returns the boolean value found at `path`. If the key does not exist, the `default_value` is returned. If `KW_EXTRACT` is set, the value is removed from `kw`.

**Notes**

Supports type conversion: integers and real numbers are treated as `TRUE` if nonzero, `FALSE` otherwise. Strings are compared case-insensitively against 'true' and 'false'.

---

(kw_get_dict)=
## [`kw_get_dict()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L1842)

Retrieves the dictionary value from the `kw` JSON object at the specified `path`. If the key does not exist, it returns `default_value` or creates a new entry if `KW_CREATE` is set.

```C
json_t *kw_get_dict(
    hgobj      gobj,
    json_t     *kw,
    const char *path,
    json_t     *default_value,
    kw_flag_t  flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Handle to the calling object, used for logging errors. |
| `kw` | `json_t *` | JSON object to search within. |
| `path` | `const char *` | Path to the dictionary key, using the configured delimiter. |
| `default_value` | `json_t *` | Default value to return if the key is not found. |
| `flag` | `kw_flag_t` | Flags controlling behavior, such as `KW_CREATE` to create the key if missing. |

**Returns**

Returns the dictionary value at `path` if found. If `KW_CREATE` is set, it creates and returns a new dictionary. If the key is missing and `KW_REQUIRED` is set, an error is logged and `default_value` is returned.

**Notes**

If `KW_EXTRACT` is set, the retrieved value is removed from `kw`. The function logs an error if `path` does not exist and `KW_REQUIRED` is set.

`default_value` is **owned**, but not spent on every path. When the dict is
found, the default is freed and the dict is returned. WITHOUT `KW_CREATE`, a
path that is not there or that holds a value of another type hands the default
back to the caller, who owns it again.

With `KW_CREATE` the caller means to write inside what it gets, so the function
answers the dict held by `kw`, or **NULL** -- never an orphan (since SDK
7.26.9):

- The path is not there: the default is written at `path` and returned, held
  by `kw`. When it cannot be written (an empty path or segment, a scalar on the
  path, an index outside its list) [`kw_set_dict_value()`](#kw_set_dict_value)
  logs and frees it, and NULL is returned (it returned the freed pointer).
- The path holds a `null`: it is "no value", and a non-NULL default replaces
  it, as for a missing key (since SDK 7.26.9). With a NULL default, the answer
  is NULL, unlogged, as for a missing key.
- The path holds a value of another type: logged, the default freed, NULL
  (the default was returned unwritten, and what the caller wrote into it was
  lost and leaked).
- `kw` is NULL: logged, the default freed, NULL.

Check the answer of a create whose path is taken from data.
gobj-js does not return null there: its reader logs and gives the default back
unwritten (since gobj-js 7.26.14, which also replaces a `null` as C does. See
[`kw_set_dict_value()` in JS](../js/helpers_kw.md)).

```C
json_t *md = kw_get_dict(gobj, kw, "__md_iev__", json_object(), KW_CREATE);
if(!md) {
    return -1;  // Error already logged: kw could not hold it
}

/*  kw = {"a": 5}: "a" is a scalar, nothing can be created inside it  */
json_t *d = kw_get_dict(gobj, kw, "a`b", json_object(), KW_CREATE);  // NULL, logged
```

---

(kw_get_dict_value)=
## [`kw_get_dict_value()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2366)

Retrieves a JSON value from the dictionary `kw` using the specified `path`. If the key does not exist, it returns `default_value` based on the provided `flag` options.

```C
json_t *kw_get_dict_value(
    hgobj      gobj,
    json_t     *kw,
    const char *path,
    json_t     *default_value,  // owned
    kw_flag_t  flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the calling object, used for logging and error reporting. |
| `kw` | `json_t *` | A JSON dictionary from which the value is retrieved. |
| `path` | `const char *` | The key path used to locate the value within `kw`. |
| `default_value` | `json_t *` | The default value to return if the key is not found. This value is owned by the caller. |
| `flag` | `kw_flag_t` | Flags that modify the behavior of the function, such as `KW_REQUIRED`, `KW_CREATE`, or `KW_EXTRACT`. |

**Returns**

Returns the JSON value found at `path`. If the key does not exist, it returns `default_value` based on the `flag` settings. If `KW_EXTRACT` is set, the value is removed from `kw`.

**Notes**

If `KW_REQUIRED` is set and the key is not found, an error is logged. If `KW_CREATE` is set, `default_value` is inserted into `kw` if the key does not exist. When it cannot be inserted, or `kw` is NULL, the function returns **NULL**, as [`kw_get_dict()`](#kw_get_dict) does (since SDK 7.26.9).

---

(kw_get_int)=
## [`kw_get_int()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2076)

Retrieves an integer value from a JSON object by following a specified path. If the path does not exist, a default value is returned. Supports optional creation of the key if it does not exist.

```C
json_int_t kw_get_int(
    hgobj      gobj,
    json_t     *kw,
    const char *path,
    json_int_t default_value,
    kw_flag_t  flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Pointer to the GObj context, used for logging errors. |
| `kw` | `json_t *` | JSON object to search within. |
| `path` | `const char *` | Path to the desired integer value within the JSON object. |
| `default_value` | `json_int_t` | Default integer value to return if the path does not exist. |
| `flag` | `kw_flag_t` | Flags controlling behavior, such as `KW_REQUIRED` for error logging or `KW_CREATE` for creating the key if missing. |

**Returns**

Returns the integer value found at the specified path, or the `default_value` if the path does not exist or is not an integer.

**Notes**

If `KW_CREATE` is set and the path does not exist, a new key is created with the `default_value`. If `KW_REQUIRED` is set and the path is missing, an error is logged.

---

(kw_get_list)=
## [`kw_get_list()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L1939)

Retrieves a JSON list from the dictionary `kw` at the specified `path`. If the key does not exist, it returns `default_value` or creates a new list if `KW_CREATE` is set in `flag`.

```C
json_t *kw_get_list(
    hgobj      gobj,
    json_t     *kw,
    const char *path,
    json_t     *default_value,
    kw_flag_t   flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Handle to the calling object, used for logging errors. |
| `kw` | `json_t *` | JSON dictionary to search for the list. |
| `path` | `const char *` | Path to the list within `kw`, using the configured delimiter. |
| `default_value` | `json_t *` | Default value to return if the key does not exist. Owned by the caller. |
| `flag` | `kw_flag_t` | Flags controlling behavior, such as `KW_CREATE` to create the list if missing. |

**Returns**

Returns a JSON list if found. If `KW_CREATE` is set and the key does not exist, a new list is created and returned. If the key is not found and `KW_REQUIRED` is set, an error is logged and `default_value` is returned.

**Notes**

If `KW_EXTRACT` is set in `flag`, the retrieved list is removed from `kw` and returned with an increased reference count. If the key exists but is not a list, an error is logged (with `KW_REQUIRED`) and `default_value` is returned. With `KW_CREATE` the answer is the list held by `kw` or **NULL** -- a `default_value` that cannot be written, a key that holds another type, or a NULL `kw` -- as [`kw_get_dict()`](#kw_get_dict) does (since SDK 7.26.9).

---

(kw_get_list_value)=
## [`kw_get_list_value()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2036)

Retrieves the JSON value at the specified index from the JSON list `kw`. If the index is out of bounds and `KW_REQUIRED` is set, an error is logged. If `KW_EXTRACT` is set, the value is removed from the list.

```C
json_t *kw_get_list_value(
    hgobj     gobj,
    json_t    *kw,
    int        idx,
    kw_flag_t  flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Pointer to the gobj context, used for logging errors. |
| `kw` | `json_t *` | A JSON list from which the value is retrieved. |
| `idx` | `int` | The index of the value to retrieve. |
| `flag` | `kw_flag_t` | Flags controlling behavior, such as `KW_REQUIRED` for error logging and `KW_EXTRACT` for removing the value. |

**Returns**

Returns the JSON value at the specified index. If `KW_EXTRACT` is set, the value is removed from the list. Returns `NULL` if the index is out of bounds or `kw` is not a list.

**Notes**

If `kw` is not a JSON array, an error is logged. If `KW_REQUIRED` is set and the index is out of bounds, an error is also logged.

---

(kw_get_real)=
## [`kw_get_real()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2155)

Retrieves the real (floating-point) value associated with the given `path` in the JSON dictionary `kw`. If the key does not exist, the `default_value` is returned. Supports automatic type conversion for integers, booleans, and strings when `KW_WILD_NUMBER` is set.

```C
double kw_get_real(
    hgobj      gobj,
    json_t     *kw,
    const char *path,
    double     default_value,
    kw_flag_t  flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Handle to the GObj instance, used for logging errors. |
| `kw` | `json_t *` | JSON dictionary to search for the specified `path`. |
| `path` | `const char *` | Path to the desired real value within the JSON dictionary. |
| `default_value` | `double` | Value to return if the key does not exist or is of an incompatible type. |
| `flag` | `kw_flag_t` | Flags controlling behavior, such as `KW_REQUIRED`, `KW_CREATE`, and `KW_WILD_NUMBER`. |

**Returns**

Returns the real (floating-point) value found at `path`. If the key does not exist or is incompatible, `default_value` is returned.

**Notes**

If `KW_WILD_NUMBER` is set, the function attempts to convert integers, booleans, and numeric strings to a real value. If `KW_REQUIRED` is set and the key is missing, an error is logged.

---

(kw_get_str)=
## [`kw_get_str()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2304)

Retrieve a string value from a JSON dictionary at the specified `path`. If the key does not exist, return `default_value`.

```C
const char *kw_get_str(
    hgobj        gobj,
    json_t       *kw,
    const char   *path,
    const char   *default_value,
    kw_flag_t     flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Pointer to the GObj instance for logging and error handling. |
| `kw` | `json_t *` | JSON dictionary to search for the string value. |
| `path` | `const char *` | Path to the key in the JSON dictionary. |
| `default_value` | `const char *` | Default string value to return if the key is not found. |
| `flag` | `kw_flag_t` | Flags to control behavior, such as `KW_REQUIRED` for logging errors if the key is missing. |

**Returns**

Returns the string value associated with `path` in `kw`. If the key does not exist, returns `default_value`. If `KW_EXTRACT` is set, the key is removed from `kw`.

**Notes**

If the value at `path` is not a string, an error is logged, and `default_value` is returned. The function does not duplicate the returned string, so it must not be modified.

---

(kw_get_subdict_value)=
## [`kw_get_subdict_value()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2411)

Retrieve a value from a subdictionary within a JSON object. If the subdictionary does not exist, it can be created based on the provided flags. The function searches for the key within the subdictionary and returns the corresponding value.

```C
json_t *kw_get_subdict_value(
    hgobj      gobj,
    json_t    *kw,
    const char *path,
    const char *key,
    json_t    *jn_default_value,  // owned
    kw_flag_t  flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Pointer to the GObj (generic object) context. |
| `kw` | `json_t *` | JSON object containing the dictionary to search within. |
| `path` | `const char *` | Path to the subdictionary within the JSON object. |
| `key` | `const char *` | Key to retrieve from the subdictionary. |
| `jn_default_value` | `json_t *` | Default value to return if the key is not found. This value is owned by the caller. |
| `flag` | `kw_flag_t` | Flags controlling behavior, such as whether to create the subdictionary if it does not exist. |

**Returns**

Returns the JSON value associated with the specified key in the subdictionary. If the key is not found, the default value is returned. If `KW_CREATE` is set, the subdictionary is created if it does not exist.

**Notes**

If `KW_REQUIRED` is set and the key is not found, an error is logged. If `KW_EXTRACT` is set, the value is removed from the dictionary before returning. With `KW_CREATE`, a subdictionary that cannot be created (a scalar on `path`) returns **NULL**, logged, and `jn_default_value` is spent (since SDK 7.26.9. Before, it went on reading the freed subdictionary).


`path` is a path to the subdictionary. `key` is a KEY inside it, never split
at the delimiter (since SDK 7.26.9): an id or a name used as `key` that holds a
backtick is that key. (A subdictionary that is a list is still indexed by
`atoi(key)`.)

```C
json_t *v = kw_get_subdict_value(gobj, kw, "index", "q`b", 0, 0);  // kw.index["q`b"]
```
---

(kw_has_key)=
## [`kw_has_key()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L377)

Checks if the dictionary `kw` contains the specified key `key`.

```C
BOOL kw_has_key(
    json_t *kw,
    const char *key
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `kw` | `json_t *` | The JSON dictionary to check. |
| `key` | `const char *` | The key to search for in the dictionary. |

**Returns**

Returns `TRUE` if the key exists in the dictionary, otherwise returns `FALSE`.

**Notes**

The function only works with JSON objects. If `kw` is not a dictionary, it returns `FALSE`.

---

(kw_has_word)=
## [`kw_has_word()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L4211)

Checks if a given `word` exists within the JSON object `kw`. The word can be found in a string, list, or dictionary. Supports recursive search and verbosity options.

```C
BOOL kw_has_word(
    hgobj    gobj,
    json_t  *kw,   // NOT owned
    const char *word,
    kw_flag_t kw_flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Handle to the calling object, used for logging errors. |
| `kw` | `json_t *` | JSON object to search within. Must be a dictionary, list, or string. |
| `word` | `const char *` | The word to search for within `kw`. |
| `kw_flag` | `kw_flag_t` | Flags controlling search behavior, such as `KW_VERBOSE` for logging and `KW_REQUIRED` for strict checking. |

**Returns**

Returns `TRUE` if the `word` is found in `kw`, otherwise returns `FALSE`.

**Notes**

The function supports searching within JSON strings, lists, and dictionaries. If `kw_flag` includes `KW_VERBOSE`, errors will be logged when `kw` is not a valid type.

---

(kw_incref)=
## [`kw_incref()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L289)

Increments the reference count of the given JSON object `kw` and its associated binary fields if applicable.

```C
json_t *kw_incref(
    json_t *kw
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `kw` | `json_t *` | A pointer to the JSON object whose reference count must be incremented. |

**Returns**

Returns the same JSON object `kw` with an incremented reference count, or `NULL` if `kw` is invalid.

**Notes**

If `kw` contains binary fields registered with [`kw_add_binary_type()`](#kw_add_binary_type), their reference counts are also incremented.

---

(kw_match_simple)=
## [`kw_match_simple()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L3152)

The function `kw_match_simple()` compares a JSON dictionary against a JSON filter, matching only string, integer, real, and boolean values.

```C
BOOL kw_match_simple(
    json_t *kw,         // NOT owned
    json_t *jn_filter   // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `kw` | `json_t *` | The JSON dictionary to be matched against the filter. This parameter is not owned by the function. |
| `jn_filter` | `json_t *` | The JSON filter used for comparison. This parameter is owned by the function and will be decremented. |

**Returns**

Returns `TRUE` if `kw` matches `jn_filter`, otherwise returns `FALSE`.

**Notes**

This function only compares simple JSON elements such as strings, integers, reals, and booleans. If `jn_filter` is `NULL`, the function returns `TRUE` by default. If `jn_filter` is an empty object, it also evaluates as `TRUE`.

---

(kw_pop)=
## [`kw_pop()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2993)

Removes all keys in `kw2` from the dictionary `kw1`. The `kw2` parameter can be a string, dictionary, or list.

```C
int kw_pop(
    json_t *kw1, // NOT owned
    json_t *kw2  // NOT owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `kw1` | `json_t *` | The dictionary from which keys will be removed. This parameter is not owned by the function. |
| `kw2` | `json_t *` | The keys to be removed from `kw1`. This can be a string, dictionary, or list. This parameter is not owned by the function. |

**Returns**

Returns 0 after removing the specified keys from `kw1`.

**Notes**

If `kw2` is a dictionary, all its keys are removed from `kw1`. If `kw2` is a list, all its elements are removed from `kw1`. If `kw2` is a string, the corresponding key is removed from `kw1`.

---

(kw_select)=
## [`kw_select()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L1166)

`kw_select()` returns a new JSON list containing **duplicated** objects from `kw` that match the given `jn_filter`. If `match_fn` is `NULL`, [`kw_match_simple()`](#kw_match_simple) is used as the default matching function.

```C
json_t *kw_select(
    hgobj gobj,
    json_t *kw,         // NOT owned
    json_t *jn_filter,  // owned
    BOOL (*match_fn) (
        json_t *kw,         // NOT owned
        json_t *jn_filter   // owned
    )
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the gobj (generic object) context. |
| `kw` | `json_t *` | A JSON object or array to be filtered. It is **not owned** by the function. |
| `jn_filter` | `json_t *` | A JSON object containing the filter criteria. It is **owned** by the function. |
| `match_fn` | `BOOL (*)(json_t *, json_t *)` | A function pointer used to match elements in `kw` against `jn_filter`. If `NULL`, [`kw_match_simple()`](#kw_match_simple) is used. |

**Returns**

A new JSON array containing **duplicated** objects that match the filter criteria. The caller is responsible for freeing the returned JSON object.

**Notes**

If `kw` is an array, each element is checked against `jn_filter`, and matching elements are duplicated into the returned list.
If `kw` is an object, it is checked against `jn_filter`, and if it matches, it is duplicated into the returned list.
The returned JSON array contains **duplicated** objects. This means they have new references and must be freed by the caller.

---

(kw_serialize)=
## [`kw_serialize()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L102)

`kw_serialize()` serializes specific fields in a JSON object by replacing binary fields with their serialized JSON representations.

```C
json_t *kw_serialize(
    hgobj     gobj,
    json_t   *kw
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the gobj instance, used for logging and context. |
| `kw` | `json_t *` | A JSON object containing fields to be serialized. |

**Returns**

Returns the same JSON object with specified binary fields replaced by their serialized JSON representations.

**Notes**

This function iterates over predefined binary fields and applies their corresponding serialization functions. If a field is not found or serialization fails, an error is logged.

---

(kw_set_dict_value)=
## [`kw_set_dict_value()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L727)

The function `kw_set_dict_value()` writes a value at the specified path of a JSON dictionary, and the value **replaces** what the path holds there, like `json_object_set()`. The dictionaries the path needs are created. A list is walked (a segment is an index) but never created.

```C
int kw_set_dict_value(
    hgobj      gobj,
    json_t    *kw,
    const char *path,   // The last word after delimiter (`) is the key
    json_t    *value    // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the GObj context, used for logging and error handling. |
| `kw` | `json_t *` | A JSON dictionary where the value will be set. Must be a valid JSON object. |
| `path` | `const char *` | A path delimited by `` ` `` (see [`kw_set_path_delimiter()`](<#kw_set_path_delimiter>)). The last segment is the key. |
| `value` | `json_t *` | The JSON value to set at the specified path. Owned: the reference is spent in every case, written or not. |

**Returns**

Returns `0` when the value is written, or `-1` (logged) when nothing is: `kw` is not a dictionary, the path is empty or has an EMPTY SEGMENT (``"a`"``, ``"`a"``, ``"a``b"``, since SDK 7.26.9. Before, the segment was dropped, so ``"a`"`` wrote over `a`), a segment in the middle of the path is a scalar or a `null`, an index is not in its list, or a key of the path cannot be added (not valid UTF-8). The `kw` is then left as it was -- except for that last case, where the walk stops at the bad key and the dicts it created before it stay (``"a`\xff`b"`` over `{}` leaves `{"a": {}}`). gobj-js refuses an empty segment the same way.

```C
json_t *kw = json_pack("{s:i}", "a", 5);
kw_set_dict_value(gobj, kw, "a`", json_integer(1));    // -1, logged; a is still 5
```

**Example**

```C
json_t *kw = json_pack("{s:s, s:{s:i}}", "parent", "topic^x^hook", "a", "b", 1);
kw_set_dict_value(gobj, kw, "parent", json_string(""));   // 0: {"parent": "", ...}
kw_set_dict_value(gobj, kw, "a`b", json_integer(5));      // 0: {"a": {"b": 5}}
kw_set_dict_value(gobj, kw, "x`y`z", json_true());        // 0: {"x": {"y": {"z": true}}}
kw_set_dict_value(gobj, kw, "parent`k", json_true());     // -1: "parent" is a string
```

**Notes**

Until 7.25.4 it wrote only a key that did not exist: over a key that was there it dropped the value and answered `0`, against its own header and against its gobj-js twin, which always overwrote. Every caller meant to overwrite. Two of them paid for it: a stale ref the treedb clears from a STRING fkey column stayed (nobody was able to clean or force-delete the node), and the `__username__` that `C_IEVENT_SRV` sets in the kw a peer sends did not replace one the peer had put there. It also answered `0` when it wrote nothing.

---

(kw_set_path_delimiter)=
## [`kw_set_path_delimiter()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L391)

Sets the path delimiter used for key navigation in JSON structures. The default delimiter is '`'.

```C
char kw_set_path_delimiter(
    char delimiter
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `delimiter` | `char` | The new delimiter character to be used for path navigation. |

**Returns**

Returns the previous delimiter character before the change.

**Notes**

This function modifies a global setting, affecting all subsequent key path operations.

---

(kw_set_subdict_value)=
## [`kw_set_subdict_value()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L909)

The function `kw_set_subdict_value()` sets a key-value pair inside a subdictionary located at the specified path within a JSON object. If the subdictionary does not exist, it is created.

```C
int kw_set_subdict_value(
    hgobj      gobj,
    json_t     *kw,
    const char *path,
    const char *key,
    json_t     *value // owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the gobj (generic object) that can be used for logging or context. |
| `kw` | `json_t *` | A JSON object where the subdictionary is located. |
| `path` | `const char *` | The path to the subdictionary within `kw`. The last segment of the path is the subdictionary name. |
| `key` | `const char *` | The key to be set inside the subdictionary. |
| `value` | `json_t *` | The JSON value to be assigned to `key`. Ownership is transferred to the function. |

**Returns**

Returns `0` on success, or `-1` if an error occurs (for example if `kw` is not a valid JSON object).

**Notes**

If the subdictionary at `path` does not exist, it is created as a new JSON object. The function uses [`kw_get_dict()`](#kw_get_dict) to retrieve or create the subdictionary.

---

(kw_update_except)=
## [`kw_update_except()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2506)

Updates the dictionary `kw` with key-value pairs from `other`, excluding keys specified in `except_keys`.

```C
void kw_update_except(
    hgobj      gobj,
    json_t    *kw,          // not owned
    json_t    *other,       // not owned
    const char **except_keys
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Handle to the gobj (generic object) system. |
| `kw` | `json_t *` | The target JSON dictionary to be updated. This parameter is not owned by the function. |
| `other` | `json_t *` | The source JSON dictionary containing key-value pairs to update `kw`. This parameter is not owned by the function: the caller releases it. |
| `except_keys` | `const char **` | A NULL-terminated array of keys that must be excluded from the update. |

**Returns**

This function does not return a value.

**Notes**

Only the first level of `kw` is updated. Keys in `except_keys` are ignored during the update.

---

(kw_update_missing)=
## [`kw_update_missing()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L2547)

Adds to `kw` the keys of `other` that `kw` does not have. A binary field (the `gbuffer` of an event) gets a reference of its own.

```C
int kw_update_missing(
    hgobj   gobj,
    json_t *kw,     // not owned
    json_t *other   // not owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that logs an error. |
| `kw` | `json_t *` | The dictionary that gets the keys. Not owned. |
| `other` | `json_t *` | The dictionary that gives the keys. Not owned. `NULL` adds nothing. |

**Returns**

`0`, or `-1` (with an error in the log) if `kw` or `other` is not an object. A `NULL` `other` is not an error.

**Notes**

Only the first level is read. A key that `kw` already has keeps its value. The values are shared (incref), not copied.

A binary field registered with [`kw_add_binary_type()`](#kw_add_binary_type) gets one more reference, so `kw` and `other` can each be released with [`KW_DECREF`](#kw_decref). Do not use `json_object_update_missing()` on a kw that can carry a `gbuffer`: it shares the field without a reference, and the second `KW_DECREF` releases the gbuffer once too often (*"BAD gbuf_decref()"*). The command parser uses this function to give the command handler the keys of the caller's kw.

**Example**

```C
json_t *kw_cmd = json_pack("{s:s}", "name", "x");
kw_update_missing(gobj, kw_cmd, kw);    // kw carries "gbuffer": both hold a reference

// ... the handler uses kw_cmd ...

KW_DECREF(kw_cmd)   // releases its reference of the gbuffer
KW_DECREF(kw)       // releases the other one
```

---

(kwid_compare_lists)=
## [`kwid_compare_lists()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L1823)

Compare two JSON lists of records. This allows for unordered comparison. The function checks if both lists contain the same elements, considering optional metadata and private key exclusions.

```C
BOOL kwid_compare_lists(
    hgobj gobj,
    json_t *list,
    json_t *expected,
    const char **ignore_keys,
    BOOL without_metadata,
    BOOL without_private,
    BOOL verbose
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Pointer to the GObj context for logging and error handling. |
| `list` | `json_t *` | The first JSON list to compare. Not owned by the function. |
| `expected` | `json_t *` | The second JSON list to compare against. Not owned by the function. |
| `without_metadata` | `BOOL` | If TRUE, metadata keys (keys starting with '__') are ignored during comparison. |
| `without_private` | `BOOL` | If TRUE, private keys (keys starting with '_') are ignored during comparison. |
| `verbose` | `BOOL` | If TRUE, detailed error messages are logged when mismatches occur. |

**Returns**

Returns TRUE if both lists contain the same elements, considering the specified exclusions. Returns FALSE if they differ.

**Notes**

This function performs a deep comparison of JSON lists. This allows for unordered elements. It internally calls [`kwid_compare_records()`](#kwid_compare_records) for record-level comparison.

---

(kwid_compare_records)=
## [`kwid_compare_records()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L1802)

Compares two JSON records deeply. This allows for unordered elements. The function checks for structural and value equivalence, optionally ignoring metadata and private fields.

```C
BOOL kwid_compare_records(
    hgobj gobj,
    json_t *record,
    json_t *expected,
    const char **ignore_keys,
    BOOL without_metadata,
    BOOL without_private,
    BOOL verbose
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Handle to the GObj instance, used for logging errors. |
| `record` | `json_t *` | The JSON record to compare, not owned by the function. |
| `expected` | `json_t *` | The expected JSON record to compare against, not owned by the function. |
| `without_metadata` | `BOOL` | If TRUE, metadata fields (keys starting with '__') are ignored during comparison. |
| `without_private` | `BOOL` | If TRUE, private fields (keys starting with '_') are ignored during comparison. |
| `verbose` | `BOOL` | If TRUE, logs detailed error messages when mismatches occur. |

**Returns**

Returns TRUE if the records are identical, considering the specified filtering options. Returns FALSE if differences are found.

**Notes**

This function is useful for validating JSON records in databases or structured data comparisons. It internally calls [`kwid_compare_lists()`](#kwid_compare_lists) for array comparisons.

---

(kwid_get_ids)=
## [`kwid_get_ids()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L4092)

Extracts and returns a new JSON list containing all unique IDs from the given JSON object, list, or string representation of IDs.

```C
json_t *kwid_get_ids(
    json_t *ids // not owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `ids` | `json_t *` | A JSON object, list, or string containing IDs to be extracted. |

**Returns**

A new JSON list containing all extracted IDs as strings. Returns an empty list if no valid IDs are found.

**Notes**

The function supports extracting IDs from various JSON structures, including objects with ID keys, lists of ID strings, and mixed lists containing both strings and objects with 'id' fields.

---

(kwid_match_id)=
## [`kwid_match_id()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L4278)

Checks if the given `id` exists within the JSON structure `ids`, which can be a string, list, or dictionary. The function returns `TRUE` if the `id` is found, otherwise `FALSE`.

```C
BOOL kwid_match_id(
    hgobj   gobj,
    json_t *ids,
    const char *id
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the GObj instance, used for logging errors. |
| `ids` | `json_t *` | A JSON object, array, or string containing the possible matches for `id`. |
| `id` | `const char *` | The identifier to search for within `ids`. |

**Returns**

Returns `TRUE` if `id` is found in `ids`, otherwise returns `FALSE`.

**Notes**

The function supports different JSON structures:
- If `ids` is a string, it is directly compared to `id`.
- If `ids` is an array, it checks for `id` in string elements or in objects with an `id` field.
- If `ids` is a dictionary, it checks if `id` exists as a key.

---

(kwid_match_nid)=
## [`kwid_match_nid()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L4339)

Checks if the given `id` with a limited size exists in the JSON list, dictionary, or string `ids`. The comparison is performed up to `max_id_size` characters.

```C
BOOL kwid_match_nid(
    hgobj    gobj,
    json_t  *ids,
    const char *id,
    int      max_id_size
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the GObj instance, used for logging errors. |
| `ids` | `json_t *` | A JSON object, array, or string containing the IDs to check against. |
| `id` | `const char *` | The ID to search for within `ids`. |
| `max_id_size` | `int` | The maximum number of characters to compare in the `id`. |

**Returns**

Returns `TRUE` if the `id` (up to `max_id_size` characters) is found in `ids`, otherwise returns `FALSE`.

**Notes**

If `ids` is an empty object or array, the function returns `TRUE`. The function supports searching in JSON objects, arrays, and strings.

---

(kwjr_get)=
## [`kwjr_get()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L3921)

Retrieve the first record from a JSON list or dictionary that matches the given `id`. If the record is not found and `KW_CREATE` is set, a new record is created using `json_desc`. The function supports extracting the record from the list or dictionary if `KW_EXTRACT` is set.

```C
json_t *kwjr_get(
    hgobj gobj,
    json_t *kw,
    const char *id,
    json_t *new_record,
    const json_desc_t *json_desc,
    size_t *idx_,
    kw_flag_t flag
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Pointer to the GObj context. |
| `kw` | `json_t *` | JSON object or array containing the records. Not owned by the caller. |
| `id` | `const char *` | The identifier of the record to retrieve. |
| `new_record` | `json_t *` | A new record to insert if `KW_CREATE` is set. Owned by the caller. |
| `json_desc` | `const json_desc_t *` | JSON descriptor defining the structure of the records. |
| `idx` | `size_t *` | Pointer to store the index of the found record in case of an array. Can be NULL. |
| `flag` | `kw_flag_t` | Flags controlling the behavior of the function, such as `KW_CREATE`, `KW_EXTRACT`, and `KW_BACKWARD`. |

**Returns**

Returns a pointer to the found or newly created JSON record. If `KW_EXTRACT` is set, the record is removed from `kw`. Returns NULL if the record is not found and `KW_CREATE` is not set.

**Notes**

If `kw` is a dictionary, the function searches for a key matching `id`. If `kw` is a list, it searches for a record where the `id` field matches. If `KW_CREATE` is set, a new record is created using `json_desc` and `new_record`. If `KW_EXTRACT` is set, the record is removed from `kw` and returned with an increased reference count.

---

(flat2json)=
## [`flat2json()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L4934)

Rebuilds the nested JSON of a flat dictionary. See [`json2flat()`](#json2flat) for the form and its grammar.

```C
json_t *flat2json(
    json_t *jn_flat,
    char   *error,
    int    error_size
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `jn_flat` | `json_t *` | Flat dictionary, id -> value. |
| `error` | `char *` | Filled with the first id that does not fit, and why. |
| `error_size` | `int` | Size of `error`. |

**Returns**

The nested JSON, which the caller owns, or NULL with `error` set.

**Notes**

It refuses instead of guessing, and the whole call fails. Without the refusal, an id used as a leaf and as a container rebuilds differently depending on the order the ids are read in. Without the refusal, an array index over the limit materializes a million nulls for one id. A path deeper than the limit used to be truncated in silence. A flat dictionary that cannot be rebuilt exactly is not a flat dictionary, and rebuilding most of it is how a configuration is restored subtly different from the one that was saved.

---

(flat_apply)=
## [`flat_apply()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L5012)

Applies to a flat dictionary the changes [`flat_diff()`](#flat_diff) reported. The dictionary is mutated and is not owned.

```C
int flat_apply(
    json_t *jn_flat,
    json_t *jn_diff,
    char   *error,
    int    error_size
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `jn_flat` | `json_t *` | Flat dictionary to change. |
| `jn_diff` | `json_t *` | What `flat_diff()` answered. |
| `error` | `char *` | Filled on failure. |
| `error_size` | `int` | Size of `error`. |

**Returns**

0, or -1 with `error` set.

**Notes**

It works on the flat form and not on the nested one on purpose: there an id addresses one value, so applying is setting and deleting, with nothing to walk and nothing to guess. For a nested JSON the sequence is [`json2flat()`](#json2flat), `flat_apply()`, [`flat2json()`](#flat2json).

---

(flat_diff)=
## [`flat_diff()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L4967)

Says what changed between two flat dictionaries.

```C
json_t *flat_diff(
    json_t *jn_flat1,
    json_t *jn_flat2
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `jn_flat1` | `json_t *` | The flat dictionary taken as the origin. |
| `jn_flat2` | `json_t *` | The flat dictionary taken as the target. |

**Returns**

`{"added": {id: value}, "removed": {id: value}, "changed": {id: {"from": value, "to": value}}}`, which the caller owns.

**Notes**

Comparing in the flat form is what makes a difference readable: one id per leaf, so a change names the exact item instead of two trees that differ somewhere. [`kwid_compare_records()`](#kwid_compare_records) still answers the other question — whether two records are equal — on the nested form.

---

(flat_key_join)=
## [`flat_key_join()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L4569)

Composes a flat id from its segments.

```C
char *flat_key_join(
    json_t *jn_segments
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `jn_segments` | `json_t *` | Array of segments: a string is a dict key, an integer is an array index. |

**Returns**

The id, which the caller frees with `gbmem_free()`, or NULL on error.

**Notes**

A key and an index are two types and not two spellings: if both are written as strings, the key `"[0]"` and the index `0` are both `"[0]"`, which is the ambiguity the `[N]` form exists to remove. Keys are escaped here, so any key can be composed.

---

(flat_key_split)=
## [`flat_key_split()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L4611)

Takes a flat id apart, undoing the escapes.

```C
json_t *flat_key_split(
    const char *key
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `key` | `const char *` | The flat id. |

**Returns**

The array of segments — a string per dict key, an integer per array index — which the caller owns, or NULL if the id is malformed.

---

(json2flat)=
## [`json2flat()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L4744)

A nested JSON as a flat dictionary: one entry per leaf, the id being the path of the item.

```C
json_t *json2flat(
    json_t *jn_nested
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `jn_nested` | `json_t *` | The JSON to flatten. |

**Returns**

The flat dictionary, which the caller owns, or NULL if the JSON is deeper than the limit.

**Notes**

`{"a": {"b": 1}, "c": [10, 20]}` becomes `{"a`b": 1, "c`[0]": 10, "c`[1]": 20}`. Segments are joined by a backtick, the delimiter this library already uses for paths; a literal backtick inside a key is doubled, so no key is forbidden; an array index is written `[N]`, canonical, and a key starting with `[` doubles it so it can never be read as an index; and an empty container is itself a leaf, because `{}` and `[]` hold no leaves and would otherwise vanish from the form.

The same grammar is implemented in `gobj-js` (`json2flat` in `helpers.js`), and the two must stay identical: a flat JSON is written by one side and read by the other.

---

(json_flatten_dict)=
## [`json_flatten_dict()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L5069)

Flattens a nested JSON object into a single-level dictionary with backtick-delimited path keys.

```C
json_t *json_flatten_dict(
    json_t *jn_nested
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `jn_nested` | `json_t *` | The nested JSON object to flatten. |

**Returns**

A new flattened `json_t *` object where each key is a backtick-delimited path representing the original nested structure. The caller owns the returned object.

**Notes**

Deprecated: [`json2flat()`](#json2flat) says it better, and its companion [`flat2json()`](#flat2json) can explain a failure instead of answering half a tree. This name is kept because two callers use it, and it answers the current form.

---

(json_unflatten_dict)=
## [`json_unflatten_dict()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L5074)

Reconstructs a nested JSON structure from a flattened dictionary.

```C
json_t *json_unflatten_dict(
    json_t *jn_flat
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `jn_flat` | `json_t *` | A flattened JSON object with backtick-delimited path keys, as produced by [`json_flatten_dict()`](#json_flatten_dict). |

**Returns**

A new nested `json_t *` object reconstructed from the flattened dictionary. The caller owns the returned object.

**Notes**

This is the inverse of [`json_flatten_dict()`](#json_flatten_dict). The backtick-delimited keys are parsed to recreate the original nested hierarchy.

---

(kw_collect)=
## [`kw_collect()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L1217)

Collects all records matching a filter criteria from a JSON array or object.

```C
json_t *kw_collect(
    hgobj gobj,
    json_t *kw,
    json_t *jn_filter,
    BOOL (*match_fn) ( json_t *kw, json_t *jn_filter )
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | GObj handle, used for logging. |
| `kw` | `json_t *` | The JSON array or object to search through. Not owned. |
| `jn_filter` | `json_t *` | Filter criteria to match records against. Owned by the function. |
| `match_fn` | `callback` | Optional matching function. If NULL, the default matching logic is used. |

**Returns**

A new `json_t *` array containing duplicated copies of all matching records. The caller owns the returned array.

**Notes**

Each matching record is duplicated into the result array, so modifications to the returned records do not affect the originals.

---

(kw_serialize_to_string)=
## [`kw_serialize_to_string()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L158)

Serializes a JSON object to a compact JSON string, handling binary fields.

```C
char *kw_serialize_to_string(
    hgobj gobj,
    json_t *kw
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | GObj handle, used for logging. |
| `kw` | `json_t *` | The JSON object to serialize. |

**Returns**

A `char *` containing the compact JSON string representation. The caller must free the returned string with `jsonp_free()`.

**Notes**

Binary fields registered via [`kw_add_binary_type()`](#kw_add_binary_type) are converted to their serialized form before encoding.

---

(kw_size)=
## [`kw_size()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L3896)

Returns the size of a JSON object or array.

```C
size_t kw_size(
    json_t *kw
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `kw` | `json_t *` | The JSON value whose size is to be determined. |

**Returns**

For objects, returns the number of keys. For arrays, returns the number of elements. For all other JSON types, returns 1.

**Notes**

This is a convenience wrapper that works uniformly across JSON types, avoiding the need to check the type before calling `json_object_size()` or `json_array_size()`.

---

(kw_walk)=
## [`kw_walk()`](https://github.com/artgins/yunetas/blob/7.34.10/kernel/c/gobj-c/src/kwid.c#L3260)

Iterates through all key-value pairs in a JSON object, invoking a callback for each.

```C
int kw_walk(
    hgobj gobj,
    json_t *kw,
    int (*callback)(hgobj gobj, json_t *kw, const char *key, json_t *value)
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | GObj handle, passed through to the callback. |
| `kw` | `json_t *` | The JSON object to iterate over. Not owned. |
| `callback` | `function` | Function called for each key-value pair. Receives the gobj, the parent object, the key name, and the value. |

**Returns**

Returns 0 on success, or -1 if an error occurs.

**Notes**

The callback is invoked once per key-value pair in the object. If the callback returns a non-zero value, iteration can stop early.

---

(kwid_get)=
## `kwid_get()`

Retrieves a value from a JSON object using a formatted path with variable arguments.

```C
json_t *kwid_get(
    hgobj gobj,
    json_t *kw,
    kw_flag_t flag,
    const char *path,
    ... ) JANSSON_ATTRS((format(printf, 4, 5))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | GObj handle, used for logging. |
| `kw` | `json_t *` | The JSON object to search in. |
| `flag` | `kw_flag_t` | Flags controlling the lookup behavior. |
| `path` | `const char *` | A `printf`-style format string specifying the dotted path to the desired value. |
| `...` | variadic | Arguments for the format string. |

**Returns**

The `json_t *` value at the specified path, not owned by the caller. Returns NULL if the path does not exist.

**Notes**

The path is split at `` ` `` **and** at `.` -- unlike the `kw_get_*()` readers, which split at `` ` `` only. A list on the path is walked by the `"id"` of its records. So a name that is taken from data (a topic, a hook, a key a user chose) must not go into the path: one with a `.` addresses another place. Use [`kwid_get_by_keys()`](#kwid_get_by_keys) for those. `KW_VERBOSE` logs only when `kw` is NULL (a missing key is silent). `KW_BACKWARD` walks a list from its end.

```C
json_t *flag = kwid_get(gobj, tranger, 0, "topics`users`cols`id`flag");  // a path written in code
```

---

(kwid_get_by_keys)=
## `kwid_get_by_keys()`

[`kwid_get()`](#kwid_get) by KEYS: `nkeys` segments, each one a key of a dict or the `"id"` of a record of a list, never split. Since SDK 7.26.9.

```C
json_t *kwid_get_by_keys( // Return is NOT YOURS
    hgobj gobj,
    json_t *kw,  // NOT owned
    kw_flag_t flag,
    int nkeys,
    ...         // const char *key1, ..., const char *keyN
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | GObj handle, used for logging. |
| `kw` | `json_t *` | The JSON to walk, not owned. |
| `flag` | `kw_flag_t` | Only `KW_VERBOSE` is read: it logs the segment that is not found, as an ERROR (*"key not found"*) -- leave it out where the caller says it itself. The other flags are ignored. |
| `nkeys` | `int` | How many segments follow. |
| `...` | `const char *` | The segments. A NULL segment is not found: it is no terminator, because a name read from data can be NULL. |

**Returns**

The value, not owned by the caller, or NULL when a segment is not found.

**Notes**

The treedb looks its topics, hooks and fkeys up with it: they are names a schema (or a peer) chooses, and a `.` in one of them sent a `kwid_get()` path to another place.

Call it through the macro `KWID_GET_BY_KEYS(gobj, kw, flag, key1, ..., keyN)`, which counts the keys at compile time: a count written by hand that does not match the keys walks the wrong number of segments, and nothing says so.

```C
/*  The hook mapping of the column `kids.all` of the topic `par.v1`  */
json_t *hook = KWID_GET_BY_KEYS(gobj, tranger, 0,
    "topics", "par.v1", "cols", "kids.all", "hook"
);
```

---

(kwid_new_dict)=
## `kwid_new_dict()`

Converts a JSON array or object at a specified path into a dictionary keyed by record IDs.

```C
json_t *kwid_new_dict(
    hgobj gobj,
    json_t *kw,
    kw_flag_t flag,
    const char *path,
    ... ) JANSSON_ATTRS((format(printf, 4, 5))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | GObj handle, used for logging. |
| `kw` | `json_t *` | The JSON object to search in. |
| `flag` | `kw_flag_t` | Flags controlling the lookup behavior. |
| `path` | `const char *` | A `printf`-style format string specifying the dotted path to the target value. |
| `...` | variadic | Arguments for the format string. |

**Returns**

A new `json_t *` dictionary where each record is keyed by its ID field, or NULL if the path does not resolve. The caller owns the returned object.

**Notes**

This function is useful for converting lists of records into dictionaries for fast lookup by ID.

---

(kwid_new_list)=
## `kwid_new_list()`

Converts a JSON array or object at a specified path into a standardized array of records.

```C
json_t *kwid_new_list(
    hgobj gobj,
    json_t *kw,
    kw_flag_t flag,
    const char *path,
    ... ) JANSSON_ATTRS((format(printf, 4, 5))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | GObj handle, used for logging. |
| `kw` | `json_t *` | The JSON object to search in. |
| `flag` | `kw_flag_t` | Flags controlling the lookup behavior. |
| `path` | `const char *` | A `printf`-style format string specifying the dotted path to the target value. |
| `...` | variadic | Arguments for the format string. |

**Returns**

A new `json_t *` array containing the records found at the specified path, or NULL if the path does not resolve. The caller owns the returned object.

**Notes**

If the value at the path is a dictionary, its values are extracted into the returned array. If it is already an array, it is duplicated.

---

