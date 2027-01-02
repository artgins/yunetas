# GBuffer

Reference-counted, append-optimised byte buffer used as the standard payload for I/O and serialization inside Yuneta.

Source code:

- [`gobj.h`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gobj.h)
- [`gobj.c`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gobj.c)

(gbuf2json)=
## [`gbuf2json()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L1526)

Converts a [`gbuffer_t *`](#gbuffer_t) containing JSON data into a `json_t *` object. The function consumes the input buffer and returns a parsed JSON object.

```C
json_t *gbuf2json(
    gbuffer_t *gbuf,  // WARNING gbuf own and data consumed
    int verbose       // 1 log, 2 log+dump
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | The input [`gbuffer_t *`](#gbuffer_t) containing JSON data. This buffer is consumed and must not be used after calling this function. |
| `verbose` | `int` | Logging verbosity level: `1` logs errors, `2` logs errors and dumps the buffer content. |

**Returns**

Returns a `json_t *` object if parsing is successful. Returns `NULL` if parsing fails.

**Notes**

The function uses `json_load_callback()` to parse the JSON data from the buffer. If parsing fails, an error is logged based on the `verbose` level.

Use it for JSON that YOUR code wrote. For JSON received from a peer, use [`gbuf2json_from_peer()`](#gbuf2json_from_peer): `gbuf2json(gbuf, 2)` logs a frame from outside as an ERROR with a stack trace and the whole buffer, and names no peer.

---

(gbuf2json_from_peer)=
## [`gbuf2json_from_peer()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L1692)

Converts a [`gbuffer_t *`](#gbuffer_t) RECEIVED from a peer into a `json_t *`. Bytes that are not JSON are the peer's doing, not a broken invariant of ours, so the failure is one WARNING (`MSGSET_PROTOCOL`, *"frame is not json"*) that names the peer, gives the parser's error, its `position` and the length, and dumps at most 256 bytes, masked ([`mask_secrets_in_text()`](#mask_secrets_in_text)). No stack trace. The error is jansson's WITHOUT the bytes it quotes near it (7.27.0+): `{"password": "hunter2` said *"premature end of input near '"hunter2'"*, the secret the dump masked. It says *"premature end of input"* and `"position": 21` now. [`gbuf2json()`](#gbuf2json) logs its error the same way.

```C
json_t *gbuf2json_from_peer(
    hgobj gobj,
    gbuffer_t *gbuf,    // owned
    hgobj peer_gobj     // the channel it came through, NULL if unknown
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that logs the warning. |
| `gbuf` | `gbuffer_t *` | The received data. It is consumed: do not use it after the call. |
| `peer_gobj` | `hgobj` | Any gobj above the transport the data came through (the channel of a `C_IOGATE`, or the protocol gobj). The `peername` of the transport under it goes into the warning. `NULL` if unknown. |

**Returns**

A `json_t *` (yours) if the data is JSON, `NULL` otherwise.

**A json of a peer has no `"gbuffer"` key, at any depth.** `gbuffer` is the name of the binary field of a kw ([`kw_add_binary_type()`](#kw_add_binary_type)), and [`kw_incref()`](#kw_incref), [`kw_decref()`](#kw_decref), [`kw_twin()`](#kw_twin) and [`kw_duplicate()`](#kw_duplicate) take the integer under it for a pointer wherever a dict of the json becomes the top level of a kw: a treedb record, an HTTP body, an MQTT payload. Every such key is dropped, and said with ONE warning (`MSGSET_PROTOCOL`, *"Json of a peer with 'gbuffer' keys, a binary field name: dropped"*, the `peername` and the number dropped). A binary field of a peer arrives serialized (`"__gbuffer___"`, see [`kw_deserialize()`](#kw_deserialize)), never as a `"gbuffer"`. Up to 7.30.16 the keys were kept: a `create-node` of a peer with `{"record": {"id": "a", "gbuffer": 4096}}` crashed the yuno. A text that holds neither the name nor a `\u006` or `\u007` (a letter in a json string is spelled literally or with a `\u` escape, and the letters of `gbuffer` escape only as `\u006X` or `\u007X`) is not walked: the check costs a scan of the bytes, not a walk of the json. So `{"gb\u0075ffer": 1}` is walked and its key dropped, while `{"name": "caf\u00e9"}` is not walked. Up to 7.30.17 any `\u` escape walked the json (one `\u00e9` in 1 MB cost +12-30% of the parse).

```json
{"gbuffer": 4096, "a": {"gbuffer": 1, "l": [{"gbuffer": 2}, 3]}, "b": "gbuffer"}
```

comes out as

```json
{"a": {"l": [{}, 3]}, "b": "gbuffer"}
```

**Example**

A gate reading the frames of its input side:

```C
gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
GBUFFER_INCREF(gbuf)
json_t *jn_msg = gbuf2json_from_peer(
    gobj,
    gbuf,
    (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", (json_int_t)(size_t)src, 0)
);
if(!jn_msg) {
    // Error already logged, as a warning: the bytes are the peer's
    KW_DECREF(kw);
    return -1;
}
```

---

(anystring2json_from_peer)=
## `anystring2json_from_peer()`

[`anystring2json()`](#anystring2json) for bytes RECEIVED from a peer that are not in a gbuffer of their own -- the JSON body of an HTTP request or response (7.27.0+). It reads the `len` bytes of `bf`, any JSON value, and refuses a NUL as `anystring2json()` does. A failure is logged as [`gbuf2json_from_peer()`](#gbuf2json_from_peer) logs it: one WARNING (`MSGSET_PROTOCOL`, *"data of a peer is not json"*) that names the peer, gives the parser's error WITHOUT the bytes it quotes ([`json_error_for_log()`](#json_error_for_log)), its `position` and the length, and dumps at most 256 bytes, masked. No stack trace.

`ghttp_parser` reads every `application/json` body with it, so a malformed body sent to the BFF's `/auth/login` (`{"username":"bob","password":"hunter2",}`) and an IdP's answer with its tokens are a warning with the bytes masked. Up to 7.26.9 they went through `anystring2json(..., TRUE)`: an ERROR with a stack trace and the whole body, in clear, in a `"bf"` field.

```C
json_t *anystring2json_from_peer(
    hgobj gobj,
    const char *bf,
    size_t len,
    hgobj peer_gobj     // the channel it came through, NULL if unknown
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that logs the warning. |
| `bf` | `const char *` | The received bytes, not necessarily NUL-terminated. `NULL` is a caller's bug: an ERROR. |
| `len` | `size_t` | How many bytes of `bf` to read. |
| `peer_gobj` | `hgobj` | Any gobj above the transport the bytes came through. The `peername` of the transport under it goes into the warning. `NULL` if unknown. |

**Returns**

A `json_t *` (yours) if the bytes are JSON, `NULL` otherwise. Its `"gbuffer"` keys are dropped, at any depth, as [`gbuf2json_from_peer()`](#gbuf2json_from_peer) drops them.

**Example**

The body of an HTTP message, as `ghttp_parser` reads it:

```C
char *body = gbuffer_cur_rd_pointer(parser->gbuf_body);
size_t body_len = gbuffer_leftbytes(parser->gbuf_body);
json_t *jn_body = anystring2json_from_peer(gobj, body, body_len, gobj);
if(!jn_body) {
    // Error already logged, as a warning: the bytes are the peer's
}
```

---

(drop_peer_binary_keys)=
## `drop_peer_binary_keys()`

The frontier of [`gbuf2json_from_peer()`](#gbuf2json_from_peer) and [`anystring2json_from_peer()`](#anystring2json_from_peer), for a json of a peer that was parsed some other way. It drops every `"gbuffer"` key of `jn`, at any depth, and says it with ONE warning (`MSGSET_PROTOCOL`, *"Json of a peer with 'gbuffer' keys, a binary field name: dropped"*, the `peername` and the number dropped). `gbuffer` is the name of the binary field of a kw ([`kw_add_binary_type()`](#kw_add_binary_type)): the integer under it is taken for a pointer wherever a dict of the json becomes the top level of a kw.

The command parser calls it on every parameter given as json text (a `DTP_DICT`, `DTP_LIST` or `DTP_JSON` written as text, as `ycommand` and `command-yuno` send them). Up to 7.30.16 a peer's `add-record` with `"record": "{\"id\": \"K\", \"gbuffer\": 4096}"` stored the key as it came.

```C
size_t drop_peer_binary_keys(
    hgobj gobj,
    json_t *jn,
    const char *bf,
    size_t len,
    hgobj peer_gobj     // the channel it came through, NULL if unknown
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that logs the warning. |
| `jn` | `json_t *` | The json of the peer. Not owned: its keys are dropped in place. |
| `bf` | `const char *` | The text `jn` was parsed from: the walk runs only when it holds `gbuffer`, `\u006` or `\u007` (the only escapes that spell a letter of the name). `NULL` walks `jn` always. |
| `len` | `size_t` | The length of `bf`. |
| `peer_gobj` | `hgobj` | Any gobj above the transport the json came through: its `peername` goes into the warning. `NULL` if unknown. |

**Returns**

How many keys were dropped.

**Example**

```C
json_t *jn = string2json(text, FALSE);
if(jn) {
    drop_peer_binary_keys(gobj, jn, text, strlen(text), src);
}
```

---

(drop_binary_keys)=
## `drop_binary_keys()`

The walk of [`drop_peer_binary_keys()`](#drop_peer_binary_keys) without its log. It drops every `"gbuffer"` key of `jn`, at any depth, and returns how many it dropped. It logs nothing: **the caller logs**.

Use it in a decoder that says a peer's bad data once per connection. [`drop_peer_binary_keys()`](#drop_peer_binary_keys) logs one warning for each json that has the key, so a peer that puts `"gbuffer"` in every message fills the log.

```C
size_t drop_binary_keys(
    json_t *jn
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `jn` | `json_t *` | The json of the peer. Not owned: its keys are dropped in place. `NULL` or a scalar drops nothing. |

**Returns**

How many keys were dropped.

**Example**

A decoder that parses the payloads of a device itself and says each kind of bad data once per connection (the flag goes back to `FALSE` when the connection closes). [`anystring2json_from_peer()`](#anystring2json_from_peer) is not used here: it logs every bad payload, and it already drops the keys with its own warning.

```C
json_error_t jn_error;
json_t *jn_msg = json_loadb(payload, len, 0, &jn_error);
if(!json_is_object(jn_msg)) {
    // said once per connection, then
    JSON_DECREF(jn_msg)
    return 0;
}
if(drop_binary_keys(jn_msg) > 0 && !priv->binary_key_said) {
    priv->binary_key_said = TRUE;
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_MQTT,
        "msg",          "%s", "Payload with 'gbuffer' keys, a binary field name: dropped",
        NULL
    );
}
```

---

(json_error_for_log)=
## `json_error_for_log()`

The text of a jansson error as a log can show it (7.27.0+). jansson ends the text of a parse error with the bytes near it -- `premature end of input near '"hunter2'` -- and those bytes are what the JSON carried: the value of a secret among them, whatever the dump of the same bytes masks. This writes the text without them into `bf` and returns it. Log the error's `position` (and `line`, `column`) with it: they say where the error is.

The SDK logs a jansson error through it wherever the JSON can carry a secret: [`gbuf2json()`](#gbuf2json), [`gbuf2json_from_peer()`](#gbuf2json_from_peer), [`anystring2json()`](#anystring2json), [`string2json()`](#string2json), [`anyfile2json()`](#anyfile2json), the persistent-attrs file, a timeranger2 record that is not JSON, the yuno's own config.

```C
const char *json_error_for_log(
    const json_error_t *error,
    char *bf,
    size_t bfsize
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `error` | `const json_error_t *` | The error jansson filled. Not modified. |
| `bf` | `char *` | Where the text is written. `JSON_ERROR_TEXT_LENGTH` bytes hold any. |
| `bfsize` | `size_t` | The size of `bf`. |

**Returns**

`bf`.

**Example**

```C
json_error_t error;
json_t *jn = json_loads(text, 0, &error);
if(!jn) {
    char error_shown[JSON_ERROR_TEXT_LENGTH];
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_JSON,
        "msg",          "%s", "Bad json",
        "error",        "%s", json_error_for_log(&error, error_shown, sizeof(error_shown)),
        "position",     "%d", error.position,
        NULL
    );
    return -1;
}
```

---

(gbuffer_append)=
## [`gbuffer_append()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L354)

Appends a specified number of bytes from a given buffer to the [`gbuffer_t`](#gbuffer_t) structure, expanding its capacity if necessary.

```C
size_t gbuffer_append(
    gbuffer_t *gbuf,
    void *data,
    size_t len
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | Pointer to the [`gbuffer_t`](#gbuffer_t) structure where data will be appended. |
| `bf` | `void *` | Pointer to the buffer containing the data to append. |
| `len` | `size_t` | Number of bytes to append from `bf`. |

**Returns**

Returns the number of bytes successfully appended to the [`gbuffer_t`](#gbuffer_t).

**Notes**

If the [`gbuffer_t`](#gbuffer_t) does not have enough space, it will attempt to reallocate memory. If reallocation fails, fewer bytes can be appended than requested.

---

(gbuffer_append_gbuf)=
## [`gbuffer_append_gbuf()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L417)

Appends the contents of one `gbuffer_t` to another. The data from `src` is copied into `dst`, preserving the read position of `src`.

```C
int gbuffer_append_gbuf(
    gbuffer_t *dst,
    gbuffer_t *src
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `dst` | `gbuffer_t *` | The destination buffer where data will be appended. |
| `src` | `gbuffer_t *` | The source buffer whose data will be copied into `dst`. |

**Returns**

Returns `0` on success, or `-1` if an error occurs during the append operation.

**Notes**

The function iterates over `src` in chunks, copying data into `dst`. Make sure that `dst` has enough space to accommodate the data from `src`.

---

(gbuffer_create)=
## [`gbuffer_create()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L28)

`gbuffer_create()` allocates and initializes a new `gbuffer_t` structure with a specified data size and maximum memory size.

```C
gbuffer_t *gbuffer_create(
    size_t data_size,
    size_t max_memory_size
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `data_size` | `size_t` | Initial size of the buffer's allocated memory. |
| `max_memory_size` | `size_t` | Maximum allowed memory size for the buffer. |

**Returns**

Returns a pointer to the newly allocated `gbuffer_t` structure, or `NULL` if memory allocation fails.

**Notes**

If memory allocation for the buffer fails, an error is logged, and `NULL` is returned.

The buffer grows as data is appended, doubling, up to `max_memory_size`: a
growth whose doubling goes past it takes the buffer to the max when what is
needed fits, so a buffer started small can hold `max_memory_size - 1` bytes.
Up to 7.25.21 that growth was refused (*"MAXIMUM SPACE REACHED"*), and the
buffer stopped at its last doubling under the max.

```C
gbuffer_t *gbuf = gbuffer_create(4*1024, 10000);  // starts at 4 KB
gbuffer_append(gbuf, data, 9000);                  // grows to hold it: 9000 <= 10000
```

---

(gbuffer_deserialize)=
## [`gbuffer_deserialize()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L771)

`gbuffer_deserialize()` reconstructs a `gbuffer_t` object from a JSON representation, decoding its base64-encoded data.

```C
gbuffer_t *gbuffer_deserialize(
    hgobj gobj,
    const json_t *jn  // not owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | A handle to the calling object, used for logging errors. |
| `jn` | `const json_t *` | A JSON object containing the serialized `gbuffer_t` data, including label, mark, and base64-encoded content. |

**Returns**

A newly allocated `gbuffer_t *` containing the deserialized data, or `NULL` if an error occurs.

**Notes**

The function decodes the base64-encoded data from the JSON object and reconstructs the `gbuffer_t`. The caller is responsible for managing the returned buffer's memory.

---

(gbuffer_deserialize_from_peer)=
## [`gbuffer_deserialize_from_peer()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L1753)

[`gbuffer_deserialize()`](#gbuffer_deserialize) of a serialized gbuffer RECEIVED from a peer: the `"__gbuffer___"` of a frame, which [`kw_deserialize()`](#kw_deserialize) turns into the `gbuffer` of the kw. A `data` that is missing, not a string, or not base64 is the peer's doing, not a broken invariant of ours, so the failure is ONE warning (`MSGSET_PROTOCOL`, no stack) that names the peer (the `peername` of the transport under `gobj`) and the length of `data`, with its first 256 bytes in a trace dump: *"Serialized gbuffer of a peer without a 'data' string, refused"* or *"Serialized gbuffer of a peer whose 'data' is not base64, refused"*. [`gbuffer_deserialize()`](#gbuffer_deserialize) logs an ERROR with a stack: it is for what we serialized ourselves (a queue of our own store). It is the deserializer of the `gbuffer` binary type. Up to 7.30.15, that was `gbuffer_deserialize()`, and any peer, before any login, was able to write an ERROR with a stack per frame.

```C
gbuffer_t *gbuffer_deserialize_from_peer(
    hgobj gobj,
    const json_t *jn  // not owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that logs the warning, a gobj above the transport the frame came through (a `C_IEVENT_SRV`, a `C_IEVENT_CLI`): the `peername` of the transport under it goes into the warning. |
| `jn` | `const json_t *` | The serialized gbuffer: `label` (a string), `mark` (an integer) and `data` (the bytes in base64). |

**Returns**

A new `gbuffer_t *` (yours) with the bytes, its label and its mark, or `NULL` if `data` cannot be read (the warning said it).

**Example**

What a peer writes in the kw of an inter-event, and what the gate reads (`kw_deserialize()` does it for every frame):

```C
// {"jwt": "...", "__gbuffer___": {"label": "", "mark": 0, "data": "cGVlciBieXRlcw=="}}
json_t *jn_serialized = json_object_get(kw, "__gbuffer___");
gbuffer_t *gbuf = gbuffer_deserialize_from_peer(gobj, jn_serialized);
if(!gbuf) {
    // Error already logged, as a warning: the bytes are the peer's
    return -1;
}
// gbuf holds "peer bytes"
GBUFFER_DECREF(gbuf)
```

---

(gbuffer_encode_base64)=
## [`gbuffer_encode_base64()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L1339)

Encodes the content of the given [`gbuffer_t *`](#gbuffer_t) into a Base64-encoded [`gbuffer_t *`](#gbuffer_t). The input buffer is decremented in reference count after encoding.

```C
gbuffer_t *gbuffer_encode_base64(
    gbuffer_t *gbuf_input  // decref
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf_input` | `gbuffer_t *` | The input [`gbuffer_t *`](#gbuffer_t) containing the data to be Base64-encoded. This buffer is decremented in reference count after encoding. |

**Returns**

A new [`gbuffer_t *`](#gbuffer_t) containing the Base64-encoded representation of the input buffer. Returns `NULL` on failure.

**Notes**

The caller is responsible for managing the reference count of the returned [`gbuffer_t *`](#gbuffer_t).

---

(gbuffer_get)=
## [`gbuffer_get()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L274)

`gbuffer_get()` extracts a specified number of bytes from the given `gbuffer_t` and returns a pointer to the extracted data.

```C
void *gbuffer_get(
    gbuffer_t *gbuf,
    size_t      len
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | Pointer to the `gbuffer_t` instance from which data will be extracted. |
| `len` | `size_t` | Number of bytes to extract from the buffer. |

**Returns**

Returns a pointer to the extracted data if `len` bytes are available. Otherwise, returns `NULL`.

**Notes**

Make sure that `len` does not exceed the available data in [`gbuffer_t`](#gbuffer_t). If `len` is greater than the remaining bytes, the function returns `NULL` without modifying the buffer.

---

(gbuffer_getline)=
## [`gbuffer_getline()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L293)

`gbuffer_getline()` retrieves a line from the given `gbuffer_t` up to the specified separator character, replacing it with a null terminator.

```C
char *gbuffer_getline(
    gbuffer_t *gbuf,
    char       separator
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | Pointer to the `gbuffer_t` instance from which the line is extracted. |
| `separator` | `char` | Character that marks the end of the line. |

**Returns**

Returns a pointer to the beginning of the extracted line within the buffer, or `NULL` if no more characters are available.

**Notes**

The function modifies the buffer by replacing the separator with a null terminator. It does not allocate new memory.

---

(gbuffer_printf)=
## `gbuffer_printf()`

The function `gbuffer_printf()` appends formatted text to a [`gbuffer_t *`](#gbuffer_t) buffer using a `printf`-style format string and arguments.

```C
int gbuffer_printf(
    gbuffer_t *gbuf,
    const char *format,
    ...) JANSSON_ATTRS((format(printf, 2, 3))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | Pointer to the [`gbuffer_t *`](#gbuffer_t) buffer where the formatted text will be appended. |
| `format` | `const char *` | A `printf`-style format string specifying how subsequent arguments are formatted. |
| `...` | `variadic` | Additional arguments corresponding to the format specifiers in `format`. |

**Returns**

Returns the number of bytes written to the buffer. If an error occurs, it returns `0`.

**Notes**

If the buffer does not have enough space, it attempts to reallocate memory. If reallocation fails, the function logs an error and returns `0`.

---

(gbuffer_remove)=
## [`gbuffer_remove()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L198)

The function `gbuffer_remove()` deallocates memory associated with a [`gbuffer_t *`](#gbuffer_t) instance, including its internal data buffer and label. This makes sure of proper cleanup.

```C
void gbuffer_remove(gbuffer_t *gbuf);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | Pointer to the [`gbuffer_t`](#gbuffer_t) instance to be deallocated. |

**Returns**

This function does not return a value.

**Notes**

This function must not be called directly. Instead, use `gbuffer_decref()` to manage reference counting and make sure that proper deallocation.

---

(gbuffer_serialize)=
## [`gbuffer_serialize()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L709)

`gbuffer_serialize()` converts a [`gbuffer_t *`](#gbuffer_t) into a JSON object, encoding its data in Base64 format.

```C
json_t *gbuffer_serialize(
    hgobj gobj,
    gbuffer_t *gbuf  // not owned
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The `hgobj` context for logging and error handling. |
| `gbuf` | `gbuffer_t *` | The [`gbuffer_t *`](#gbuffer_t) to be serialized. The buffer is not modified or owned by the function. |

**Returns**

A JSON object containing the serialized [`gbuffer_t *`](#gbuffer_t), including its label, mark, and Base64-encoded data.
`NULL` (logged, *"Cannot serialize a secret gbuffer"*) when the gbuffer is
secret ([`gbuffer_set_secret()`](#gbuffer_set_secret)): if serialized, its bytes go
as base64 into a json that the traffic traces print, and neither copy is
wiped. `NULL` (logged, *"gbuffer_serialize() with NULL gbuf"*) when `gbuf` is
`NULL`: up to 7.25.21 that was a segfault.

**Notes**

The function encodes the buffer's data in Base64 format to make sure that safe storage and transmission. The returned JSON object must be freed by the caller.

**Example**

```C
gbuffer_t *gbuf = gbuffer_create(64, 64);
gbuffer_append_string(gbuf, "hello");
json_t *jn = gbuffer_serialize(gobj, gbuf);     // {"label": "", "mark": 0, "data": "aGVsbG8="}
gbuffer_t *copy = gbuffer_deserialize(gobj, jn);
JSON_DECREF(jn)
GBUFFER_DECREF(copy)

gbuffer_set_secret(gbuf, TRUE);
jn = gbuffer_serialize(gobj, gbuf);             // NULL: "Cannot serialize a secret gbuffer"
GBUFFER_DECREF(gbuf)
```

---

(gbuffer_set_rd_offset)=
## [`gbuffer_set_rd_offset()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L242)

Sets the read offset of the given `gbuffer_t` instance to the specified position. This makes sure of it does not exceed the allocated data size or the current write position.

```C
int gbuffer_set_rd_offset(
    gbuffer_t *gbuf,
    size_t     position
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | Pointer to the `gbuffer_t` instance whose read offset is to be set. |
| `position` | `size_t` | The new read offset position within the buffer. |

**Returns**

Returns `0` on success. Returns `-1` if the specified position exceeds the allocated data size or the current write position.

**Notes**

If `position` is greater than the allocated data size or the current write position, an error is logged and `-1` is returned.

---

(gbuffer_set_wr)=
## [`gbuffer_set_wr()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L325)

Sets the write offset of the `gbuffer_t` structure, adjusting the position where new data will be written.

```C
int gbuffer_set_wr(
    gbuffer_t *gbuf,
    size_t     offset
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | Pointer to the `gbuffer_t` structure whose write offset is to be set. |
| `offset` | `size_t` | The new write offset position within the buffer. |

**Returns**

Returns 0 on success. Returns -1 if the specified offset exceeds the buffer size.

**Notes**

This function is useful when using [`gbuffer_t`](#gbuffer_t) as a write buffer. This allows manual control over the write position.

---

(gbuffer_setaddr)=
## `gbuffer_setaddr()`

`gbuffer_setaddr()` keeps a peer address in the [`gbuffer_t *`](#gbuffer_t), with its length. `C_UDP_S` keeps there the address of the peer that sent the datagram, and sends an answer written in the same gbuffer back to it.

```C
static inline int gbuffer_setaddr(
    gbuffer_t *gbuf,
    const struct sockaddr *addr,
    socklen_t addrlen
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | The gbuffer that keeps the address. |
| `addr` | `const struct sockaddr *` | The address: a `struct sockaddr_in` (IPv4), a `struct sockaddr_in6` (IPv6), or any other address that a `struct sockaddr_storage` can hold. It is copied. |
| `addrlen` | `socklen_t` | The length of `addr`. |

**Returns**

Returns `0` on success. If `gbuf` or `addr` is `NULL`, or `addrlen` is `0` or bigger than `sizeof(struct sockaddr_storage)`, an error is logged and `-1` is returned.

**Notes**

**BREAKING** in 7.25.5: the `addrlen` parameter is new, and the gbuffer keeps a `struct sockaddr_storage`. Up to 7.25.4 it kept a `struct sockaddr` (16 bytes), too small for an IPv6 address (28 bytes).

```C
// A datagram received with a recvmsg event: keep its peer
gbuffer_setaddr(gbuf, yev_event->msghdr->msg_name, yev_event->msghdr->msg_namelen);

// An address made by hand
struct sockaddr_in6 dst = {0};
dst.sin6_family = AF_INET6;
dst.sin6_addr = in6addr_loopback;
dst.sin6_port = htons(5000);
gbuffer_setaddr(gbuf, (struct sockaddr *)&dst, sizeof(dst));
```

---

(gbuffer_getaddr)=
## `gbuffer_getaddr()`

`gbuffer_getaddr()` returns the peer address kept in the [`gbuffer_t *`](#gbuffer_t) by [`gbuffer_setaddr()`](#gbuffer_setaddr).

```C
static inline struct sockaddr *gbuffer_getaddr(
    gbuffer_t *gbuf
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | The gbuffer. |

**Returns**

A pointer to the address inside the gbuffer. It is valid while the gbuffer lives. Its length is [`gbuffer_getaddrlen()`](#gbuffer_getaddrlen).

**Notes**

Use it with its length, never alone:

```C
yev_event_h yev_reply = yev_create_sendmsg_event(
    yev_loop, callback, gobj, fd,
    gbuffer_incref(gbuf),       // the event holds the gbuffer, and so the address
    gbuffer_getaddr(gbuf),
    gbuffer_getaddrlen(gbuf)
);

char peername[80];
print_socket_address(peername, sizeof(peername), gbuffer_getaddr(gbuf));
```

---

(gbuffer_getaddrlen)=
## `gbuffer_getaddrlen()`

`gbuffer_getaddrlen()` returns the length of the peer address kept in the [`gbuffer_t *`](#gbuffer_t).

```C
static inline socklen_t gbuffer_getaddrlen(
    gbuffer_t *gbuf
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | The gbuffer. |

**Returns**

The length given to [`gbuffer_setaddr()`](#gbuffer_setaddr): 16 for an IPv4 address, 28 for an IPv6 address. `0` when no address is set.

**Notes**

```C
if(gbuffer_getaddrlen(gbuf) == sizeof(struct sockaddr_in6)) {
    // an IPv6 peer
}
```

---

(gbuffer_setlabel)=
## [`gbuffer_setlabel()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L592)

Sets the label of the given [`gbuffer_t *`](#gbuffer_t). If a label already exists, it is freed before assigning the new one.

```C
int gbuffer_setlabel(
    gbuffer_t *gbuf,
    const char *label
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | Pointer to the [`gbuffer_t *`](#gbuffer_t) whose label is to be set. |
| `label` | `const char *` | New label string to assign. If `NULL`, the existing label is removed. |

**Returns**

Returns `0` on success. If `gbuf` is `NULL`, an error is logged and `-1` is returned.

**Notes**

If a label is already set, it is freed before assigning the new one. The function duplicates the input string to make sure that memory safety.

---

(gbuffer_set_secret)=
## [`gbuffer_set_secret()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L616)

Marks the [`gbuffer_t *`](#gbuffer_t) as holding a secret: a credential sent
as data, such as an SMTP `AUTH` line. A secret gbuffer:

- is never dumped: [`gobj_trace_dump_gbuf()`](#gobj_trace_dump_gbuf) and
  [`gobj_trace_dump_full_gbuf()`](#gobj_trace_dump_full_gbuf) print
  `"<N bytes hidden>"` (and `"secret": true`) instead of its bytes, so the
  `traffic` trace of `C_TCP`, `C_UDP` and `C_UDP_S` does not show it.
- is wiped (zeroed) when it is freed, and its old block is wiped when it grows.
- keeps the flag through the tx queues, and passes it to the destination
  of [`gbuffer_append_gbuf()`](#gbuffer_append_gbuf) (before the copy, so a
  destination left with part of the secret by a failed append is flagged too).
- is never serialized: [`gbuffer_serialize()`](#gbuffer_serialize) refuses it
  (`NULL`, logged), so a secret never leaves the yuno as base64 in a json
  (a kw with it that crosses an ievent loses its `gbuffer`, logged too).

`C_TCP` also sets it from the kw of `EV_TX_DATA`: `"__secret__": true`.
`C_WEBSOCKET` and `C_PROT_TCP4H` pass that key on from the kw of
`EV_SEND_MESSAGE` (`C_PROT_TCP4H` since 7.45.0).

```C
int gbuffer_set_secret(
    gbuffer_t *gbuf,
    BOOL secret
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | The gbuffer. |
| `secret` | `BOOL` | `TRUE` to mark it secret, `FALSE` to clear the mark. |

**Returns**

`0`, or `-1` (logged) when `gbuf` is `NULL`.

**Example**

```C
/*
 *  Set the flag BEFORE writing the secret if the gbuffer may grow:
 *  a block freed before the flag was set is not wiped.
 */
gbuffer_t *gbuf = gbuffer_create(line_len + 2, line_len + 2);
gbuffer_set_secret(gbuf, TRUE);
gbuffer_append(gbuf, (void *)line, line_len);      // "AUTH PLAIN AGFsaWNlAGh1bnRlcjI="
gbuffer_append(gbuf, "\r\n", 2);

json_t *kw_tx = json_pack("{s:I}", "gbuffer", (json_int_t)(uintptr_t)gbuf);
gobj_send_event(gobj_bottom_gobj(gobj), EV_TX_DATA, kw_tx, gobj);
// traffic trace: "data": "<32 bytes hidden>"
```

---

(gbuffer_is_secret)=
## [`gbuffer_is_secret()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L634)

Answers whether the [`gbuffer_t *`](#gbuffer_t) was marked with
[`gbuffer_set_secret()`](#gbuffer_set_secret).

```C
BOOL gbuffer_is_secret(
    gbuffer_t *gbuf
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | The gbuffer. |

**Returns**

`TRUE` if it is secret, and `FALSE` if not, or (logged) when `gbuf` is `NULL`.

**Example**

```C
if(gbuffer_is_secret(gbuf)) {
    gobj_trace_msg(gobj, "tx %lu bytes (secret)", (unsigned long)gbuffer_leftbytes(gbuf));
} else {
    gobj_trace_dump_gbuf(gobj, gbuf, "tx");
}
```

---

(gbuffer_vprintf)=
## `gbuffer_vprintf()`

`gbuffer_vprintf()` appends a formatted string to a [`gbuffer_t *`](#gbuffer_t) using a `va_list` argument list.

```C
int gbuffer_vprintf(
    gbuffer_t *gbuf,
    const char *format,
    va_list ap) JANSSON_ATTRS((format(printf, 2, 0))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | Pointer to the [`gbuffer_t *`](#gbuffer_t) where the formatted string will be appended. |
| `format` | `const char *` | Format string specifying how subsequent arguments are converted for output. |
| `ap` | `va_list` | Variable argument list containing the values to format and append. |

**Returns**

Returns the number of characters written, or a negative value if an error occurs.

**Notes**

If the buffer is too small, [`gbuffer_vprintf()`](#gbuffer_vprintf) attempts to reallocate it before writing.

---

(gobj_trace_dump_full_gbuf)=
## `gobj_trace_dump_full_gbuf()`

Logs a full hexdump of the given [`gbuffer_t *`](#gbuffer_t) including all written data.

```C
void gobj_trace_dump_full_gbuf(
    hgobj gobj,
    gbuffer_t *gbuf,
    const char *fmt,
    ... ) JANSSON_ATTRS((format(printf, 3, 4))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The `hgobj` instance used for logging. |
| `gbuf` | `gbuffer_t *` | The [`gbuffer_t *`](#gbuffer_t) to be dumped. |
| `fmt` | `const char *` | A format string for additional log message details. |
| `...` | `variadic` | Additional arguments for the format string. |

**Returns**

This function does not return a value.

**Notes**

Unlike [`gobj_trace_dump_gbuf()`](#gobj_trace_dump_gbuf), this function logs the entire buffer, not just a chunk.

---

(gobj_trace_dump_gbuf)=
## `gobj_trace_dump_gbuf()`

Logs a hexadecimal dump of the given [`gbuffer_t *`](#gbuffer_t), displaying a chunk of its data for debugging purposes.

```C
void gobj_trace_dump_gbuf(
    hgobj gobj,
    gbuffer_t *gbuf,
    const char *fmt,
    ... ) JANSSON_ATTRS((format(printf, 3, 4))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The `hgobj` instance used for logging. |
| `gbuf` | `gbuffer_t *` | The [`gbuffer_t *`](#gbuffer_t) to be dumped. |
| `fmt` | `const char *` | A format string for additional log message details. |
| `...` | `variadic` | Additional arguments for the format string. |

**Returns**

This function does not return a value.

**Notes**

Only a chunk of the [`gbuffer_t *`](#gbuffer_t) data is printed. Use [`gobj_trace_dump_full_gbuf()`](#gobj_trace_dump_full_gbuf) to log the entire buffer.

A gbuffer marked with [`gbuffer_set_secret()`](#gbuffer_set_secret) is not
dumped: `"data"` is `"<N bytes hidden>"`.

What is not secret is dumped with the credentials that can be told in its
bytes written as `*`, the length kept ([`mask_secrets_in_text()`](#mask_secrets_in_text),
which sees one buffer at a time: a credential cut between two reads shows in
the second dump, see its *Limits*):
the value of an HTTP `Cookie:`, `Set-Cookie:`, `Authorization:` or
`Proxy-Authorization:` header (after the scheme), of a `name=value` and of a
json `"name": value` whose name is a secret's. `"masked": N` says how many
bytes. This is what covers RECEIVED data, which no sender can mark: up to
7.25.20 the `traffic` trace of a server gate printed a browser's Cookie
header, or a password in a form body, in clear.

---

(json2gbuf)=
## [`json2gbuf()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L1457)

The function `json2gbuf()` serializes a JSON object into a `gbuffer_t` structure, appending the JSON data to the buffer.

```C
gbuffer_t *json2gbuf(
    gbuffer_t *gbuf,
    json_t *jn,
    size_t flags
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | A pointer to an existing `gbuffer_t` buffer. If NULL, a new buffer is created. |
| `jn` | `json_t *` | A JSON object to be serialized. The function takes ownership of this parameter. |
| `flags` | `size_t` | Flags controlling the JSON serialization behavior. |

**Returns**

Returns a pointer to a `gbuffer_t` containing the serialized JSON data: `gbuf` when one was given, a new one otherwise.

**Notes**

The function uses `json_dump_callback()` to serialize the JSON object into the buffer. If `gbuf` is NULL, a new buffer is made. For a dump of up to 4 KB, the buffer has the size of the dump (it has no free space). For a bigger one, the buffer starts at 4 KB and grows as the dump needs, up to `gbmem_get_maximum_block()`. A caller that appends to the buffer it gets grows it.

A dump that cannot finish logs an ERROR with a stack, *"Cannot dump the json whole, the gbuffer holds only its start"*, and the function still returns the gbuffer, holding only the start of the json. Two things stop a dump: a json jansson refuses to dump (a cycle, `a` holding `b` holding `a`), and a `gbuf` that cannot grow to take it (the growth and the append log their own errors first). Up to 7.28.7, the function returned the start of the json without a word, and a peer that got it refused the frame (*"frame is not json"*), far from the cause.

**Example**

```C
gbuffer_t *gbuf = json2gbuf(0, json_pack("{s:s}", "hello", "world"), JSON_COMPACT);
// gbuffer_cur_rd_pointer(gbuf) is "{\"hello\":\"world\"}", 17 bytes
gbuffer_decref(gbuf);
```

---

(config_gbuffer2json)=
## [`config_gbuffer2json()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L1815)

Parses the contents of a `gbuffer_t` as a configuration string and returns the resulting JSON object. The buffer is consumed (decremented) by this function.

```C
json_t *config_gbuffer2json(
    gbuffer_t *gbuf,
    int verbose
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | The buffer containing the configuration string to parse. Ownership is taken -- the buffer is decremented after use. |
| `verbose` | `int` | Verbosity level for error reporting: 1 logs errors, 2 logs errors and dumps the buffer content. |

**Returns**

Returns a `json_t *` object parsed from the buffer content, or NULL if parsing fails.

**Notes**

The function reads from the current read position of the buffer, passes the data to `json_config_string2json()`, and then calls `gbuffer_decref()` on the buffer.

---

(gbuf2file)=
## [`gbuf2file()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L652)

Writes the entire contents of a `gbuffer_t` to a file on disk. The buffer is consumed (decremented) after the operation, regardless of success or failure.

```C
int gbuf2file(
    hgobj gobj,
    gbuffer_t *gbuf,
    const char *path,
    int permission,
    BOOL overwrite
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The GObj instance used for error logging. |
| `gbuf` | `gbuffer_t *` | The buffer whose contents will be written to the file. Ownership is taken -- the buffer is decremented after the operation. |
| `path` | `const char *` | The file path where the data will be written. |
| `permission` | `int` | File permission mode (for example 0644) applied when creating the file. |
| `overwrite` | `BOOL` | If TRUE, an existing file at `path` will be overwritten. If FALSE, the function fails if the file already exists. |

**Returns**

Returns 0 on success, or -1 on error (for example file creation failure or write error).

**Notes**

The function writes all available chunks from the buffer sequentially. The buffer is always decremented after the call, even if an error occurs.

---

(gbuffer_append_json)=
## [`gbuffer_append_json()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L462)

Serializes a JSON object to a string and appends it to a `gbuffer_t`, followed by a newline character.

```C
size_t gbuffer_append_json(
    gbuffer_t *gbuf,
    json_t *jn
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gbuf` | `gbuffer_t *` | The buffer to append the serialized JSON to. |
| `jn` | `json_t *` | The JSON object to serialize. Ownership is taken -- the reference is decremented after use. |

**Returns**

Returns the number of bytes appended (excluding the trailing newline), or -1 (cast to `size_t`) on serialization error.

**Notes**

The JSON object is converted to a compact string using `json2str()`, appended to the buffer, and then a `\n` character is appended. The JSON reference is always decremented, even on error.

---

(gbuffer_base64_to_binary)=
## [`gbuffer_base64_to_binary()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L1249)

Decodes a Base64-encoded string into a new `gbuffer_t` containing the raw binary data.

```C
gbuffer_t *gbuffer_base64_to_binary(
    const char *base64,
    size_t base64_len
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `base64` | `const char *` | Pointer to the Base64-encoded input string. |
| `base64_len` | `size_t` | Length of the Base64 input string in bytes. |

**Returns**

Returns a new `gbuffer_t` containing the decoded binary data, or NULL on error (for example NULL input, memory allocation failure, or decoding error).

**Notes**

The output buffer is sized based on the expected decoded length. The caller is responsible for calling `gbuffer_decref()` on the returned buffer when done.

It reads `base64_len` characters at most, or up to a `'\0'` if one comes first, so a slice of a longer text can be decoded in place. Up to 7.25.4 the length was ignored and the decoder read up to the `'\0'`: a slice followed by other text (the value of `content64='...'` inside a command line) failed on the closing quote.

The alphabet is that of RFC 4648 section 4 (`A-Z a-z 0-9 + /`, padded with `=`). The url-safe `-` and `_` are refused. Whitespace (space, `\t`, `\n`, `\v`, `\f`, `\r`) is skipped anywhere, also between the two pads, whatever the locale of the process is. A text that is not a whole number of quanta, a pad out of its place, text after the padding, or bits left after the last byte (`"QUJ="`) is refused. The decoder reads the value of each char in a table (up to 7.33.0 it searched the alphabet for each one, five times slower on a large binary): what it takes and what it refuses did not change.

```C
gbuffer_base64_to_binary("QU JD\n", 6);     // "ABC": the whitespace is skipped
gbuffer_base64_to_binary("QUI=", 4);        // "AB"
gbuffer_base64_to_binary("QUJ-", 4);        // NULL, with an ERROR: '-' is not of the alphabet
```

**Example**

```C
const char *line = "install-binary id=x content64='QUJD'";
const char *value = strstr(line, "content64='") + strlen("content64='");
gbuffer_t *gbuf = gbuffer_base64_to_binary(value, 4);   // "ABC", 3 bytes
if(gbuf) {
    size_t len = gbuffer_leftbytes(gbuf);
    const char *data = gbuffer_cur_rd_pointer(gbuf);
    // ... use data, len
    GBUFFER_DECREF(gbuf)
}
```

---

(gbuffer_base64_to_binary_from_peer)=
## [`gbuffer_base64_to_binary_from_peer()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L1299)

The same as [`gbuffer_base64_to_binary()`](#gbuffer_base64_to_binary), for a Base64 text that came from **outside**: the `content64` of a command, an operator's bytes.

```C
gbuffer_t *gbuffer_base64_to_binary_from_peer(
    hgobj gobj,
    const char *base64,
    size_t base64_len
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that logs the refusal. |
| `base64` | `const char *` | Pointer to the Base64-encoded input string. |
| `base64_len` | `size_t` | Length of the Base64 input string in bytes. |

**Returns**

A new `gbuffer_t` with the decoded data, or NULL when the text is missing or is not Base64. The caller answers the sender.

**Notes**

A text that is not Base64 is the sender's doing, not a broken contract: it is logged as a WARNING (`MSGSET_PARAMETER`, no stack trace) with its length only, never its bytes (they can be a secret: a configuration, a binary). [`gbuffer_base64_to_binary()`](#gbuffer_base64_to_binary) logs an ERROR with a stack trace, for a Base64 we encoded ourselves. The agent's `create-config`, `update-config`, `install-binary`, `update-binary` and `write-tty` use this one: up to 7.30.26 a bad `content64` wrote *"b64_decode() FAILED"* as an ERROR with a stack trace.

**Example**

```C
const char *content64 = kw_get_str(gobj, kw, "content64", "", 0);
gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(gobj, content64, strlen(content64));
if(!gbuf) {
    // A WARNING already logged: answer the sender
    return msg_iev_build_response(gobj,
        -1,
        json_sprintf("%s: Invalid base64 in content64", gobj_yuno_role_plus_name()),
        0, 0, kw
    );
}
```

---

(gbuffer_binary_to_base64)=
## [`gbuffer_binary_to_base64()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L1172)

Encodes raw binary data into a new `gbuffer_t` containing the Base64-encoded string.

```C
gbuffer_t *gbuffer_binary_to_base64(
    const char *src,
    size_t len
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `src` | `const char *` | Pointer to the raw binary data to encode. |
| `len` | `size_t` | Length of the input data in bytes. |

**Returns**

Returns a new `gbuffer_t` containing the Base64-encoded string, or NULL on error (for example memory allocation failure or encoding error).

**Notes**

The output buffer is sized to hold the full Base64-encoded output. The caller is responsible for calling `gbuffer_decref()` on the returned buffer when done.

---

(gbuffer_file2base64)=
## [`gbuffer_file2base64()`](https://github.com/artgins/yunetas/blob/7.48.1/kernel/c/gobj-c/src/gbuffer.c#L1208)

Reads a file from disk and returns its contents as a Base64-encoded string in a new `gbuffer_t`.

```C
gbuffer_t *gbuffer_file2base64(
    const char *path
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | Path to the file to read and encode. |

**Returns**

Returns a new `gbuffer_t` containing the Base64-encoded file contents, or NULL on error (for example file not found, memory allocation failure).

**Notes**

The function reads the entire file into memory, encodes it using [`gbuffer_binary_to_base64()`](#gbuffer_binary_to_base64), and frees the intermediate buffer. The caller is responsible for calling `gbuffer_decref()` on the returned buffer when done.

---

(str2gbuf)=
## `str2gbuf()`

Creates a new `gbuffer_t` and fills it with a printf-formatted string.

```C
gbuffer_t *str2gbuf(
    const char *fmt,
    ... ) JANSSON_ATTRS((format(printf, 1, 2))
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `fmt` | `const char *` | A printf-style format string. |
| `...` | `variadic` | Additional arguments corresponding to the format specifiers in `fmt`. |

**Returns**

Returns a new `gbuffer_t` containing the formatted string, or NULL on allocation failure.

**Notes**

The formatted output is limited to `PATH_MAX` bytes. The buffer is created with an exact size matching the resulting string length. The caller is responsible for calling `gbuffer_decref()` on the returned buffer when done.

---

