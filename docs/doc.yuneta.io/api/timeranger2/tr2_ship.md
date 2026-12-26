# tr2_ship

The shipping of [a copy of a store](#c-tranger-copy-directory) to another machine
(7.41.0+): what the node of the store does with the files of the copy, and what the
keeper of the copies does with its own ones. `C_COPY_SENDER` of
[`archive_sender`](#archive-sender-copies) and
[`archive_keeper`](#archive-keeper-copies) use it. To send copies, use those two yunos:
you need these functions only to write another one.

There is no network here. The caller has the link, the frames and the timers. Each
function gives or takes a json and some bytes:

| The node | The keeper |
|---|---|
| [`tr2_open_outgoing()`](#tr2_open_outgoing), [`tr2_outgoing_step()`](#tr2_outgoing_step) | |
| [`tr2_outgoing_begin()`](#tr2_outgoing_begin) → | [`tr2_open_arriving()`](#tr2_open_arriving), [`tr2_arriving_step()`](#tr2_arriving_step) |
| [`tr2_outgoing_want()`](#tr2_outgoing_want) | ← [`tr2_arriving_want()`](#tr2_arriving_want) |
| [`tr2_outgoing_read()`](#tr2_outgoing_read) → | [`tr2_arriving_data()`](#tr2_arriving_data) |

Each work goes in slices of some milliseconds, and returns one of these values:

| `tr2_ship_t` | |
|---|---|
| `TR2_SHIP_BUSY` | There is more to do: call it again soon |
| `TR2_SHIP_IDLE` | There is nothing to do until the other side, or the disk, says something |
| `TR2_SHIP_CHUNK` | A part of a file is in the buffer |
| `TR2_SHIP_GONE` | Somebody removed the copy in the node |
| `TR2_SHIP_CHANGED` | A file of a plain directory is not the one of its list |
| `TR2_SHIP_DONE` | The work ended |
| `TR2_SHIP_FAILED` | It failed: the `*_why()` function has the cause |

A copy is named `<name>/<copy_id>`. The name is the database of the store or the name of the
directory, and [`tr2_open_outgoing()`](#tr2_open_outgoing) can give another one. The design is
`kernel/c/timeranger2/DESIGN-store-copy.md` §7.

The functions are in `tr2_ship.h` of `kernel/c/timeranger2/src/`.

(tr2_arriving_data)=
## `tr2_arriving_data()`

`tr2_arriving_data()` writes a part of a file.

```C
int tr2_arriving_data(
    tr2_arriving_t *arriving,
    json_t *kw,                 // not owned
    const char *data,
    size_t size
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `arriving` | `tr2_arriving_t *` | The copy, of [`tr2_open_arriving()`](#tr2_open_arriving). |
| `kw` | `json_t *` | The json of the peer: `"line"`, `"offset"`, and `"sha256"` in the last part of the file. Not owned. |
| `data` | `const char *` | The bytes. |
| `size` | `size_t` | How many. |

**Returns**

0, or -1 when the part is not the one that must come, or it cannot be written. [`tr2_arriving_why()`](#tr2_arriving_why) has the cause.

**Example**

```C
if(tr2_arriving_data(arriving, jn_frame, gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf)) < 0) {
    BOOL own_fault, no_space;
    refuse(gobj, tr2_arriving_why(arriving, &own_fault, &no_space));
}
```

---

(tr2_arriving_report)=
## `tr2_arriving_report()`

`tr2_arriving_report()` says how a copy that arrives goes.

```C
json_t *tr2_arriving_report(tr2_arriving_t *arriving);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `arriving` | `tr2_arriving_t *` | The copy, of [`tr2_open_arriving()`](#tr2_open_arriving). |

**Returns**

`{"copy", "state", "files", "bytes", "files_here", "bytes_here", "bytes_new"}`, yours to decref. `state` is `arriving` or `whole`, and `files` and `bytes` are of the manifest. `bytes_new` came by the network, the rest of `bytes_here` are links.

**Example**

```C
json_t *jn_report = tr2_arriving_report(arriving);
json_int_t left = kw_get_int(gobj, jn_report, "bytes", 0, 0) - kw_get_int(gobj, jn_report, "bytes_here", 0, 0);
JSON_DECREF(jn_report)
```

---

(tr2_arriving_step)=
## `tr2_arriving_step()`

`tr2_arriving_step()` does a slice of the work of a copy that arrives.

```C
tr2_ship_t tr2_arriving_step(tr2_arriving_t *arriving, int max_ms);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `arriving` | `tr2_arriving_t *` | The copy, of [`tr2_open_arriving()`](#tr2_open_arriving). |
| `max_ms` | `int` | Milliseconds of work, more or less, before it returns. |

**Returns**

`TR2_SHIP_BUSY`, `TR2_SHIP_IDLE` (it waits for the peer or for the disk), `TR2_SHIP_DONE` (the copy is whole) or `TR2_SHIP_FAILED`.

**Notes**

After each call, read [`tr2_arriving_want()`](#tr2_arriving_want) until it returns `NULL`.

**Example**

```C
tr2_ship_t ret = tr2_arriving_step(arriving, 5);
json_t *jn_want;
while((jn_want = tr2_arriving_want(arriving))) {
    json_object_set_new(jn_want, "cmd", json_string("copy-want"));
    send_to_node(gobj, jn_want);
}
if(ret == TR2_SHIP_DONE) {
    copy_is_whole(gobj);
}
```

---

(tr2_arriving_want)=
## `tr2_arriving_want()`

`tr2_arriving_want()` gives what to ask the node for.

```C
json_t *tr2_arriving_want(tr2_arriving_t *arriving);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `arriving` | `tr2_arriving_t *` | The copy, of [`tr2_open_arriving()`](#tr2_open_arriving). |

**Returns**

`{"copy", "lines"}`, or `{"copy", "line", "have", "have_sha256"}` for a file that grew, yours to decref. `NULL`: there is nothing to ask for.

**Example**

```C
json_t *jn_want = tr2_arriving_want(arriving);
if(jn_want) {
    send_to_node(gobj, jn_want);
}
```

---

(tr2_arriving_why)=
## `tr2_arriving_why()`

`tr2_arriving_why()` says why a copy that arrived failed.

```C
const char *tr2_arriving_why(tr2_arriving_t *arriving, BOOL *own_fault, BOOL *no_space);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `arriving` | `tr2_arriving_t *` | The copy, of [`tr2_open_arriving()`](#tr2_open_arriving). |
| `own_fault` | `BOOL *` | `TRUE`: the cause is of this machine and not of the peer. |
| `no_space` | `BOOL *` | `TRUE`: the disk has no room for the copy. |

**Returns**

The cause, of the copy: do not free it. `""` when nothing failed.

**Example**

```C
BOOL own_fault, no_space;
const char *why = tr2_arriving_why(arriving, &own_fault, &no_space);
```

---

(tr2_check_report)=
## `tr2_check_report()`

`tr2_check_report()` says the result of a check.

```C
json_t *tr2_check_report(tr2_check_t *check);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `check` | `tr2_check_t *` | The check, of [`tr2_open_check()`](#tr2_open_check). |

**Returns**

`{"checked_t", "check", "damaged_files", "damaged"}`, yours to decref. `check` is `ok`, `damaged`, or `checking` until the check ends. `damaged` has the paths of the first 20.

**Example**

```C
json_t *jn_result = tr2_check_report(check);
if(strcmp(kw_get_str(gobj, jn_result, "check", "", 0), "damaged") == 0) {
    say_alert(gobj);
}
JSON_DECREF(jn_result)
```

---

(tr2_check_step)=
## `tr2_check_step()`

`tr2_check_step()` does a slice of a check.

```C
tr2_ship_t tr2_check_step(tr2_check_t *check, int max_ms);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `check` | `tr2_check_t *` | The check, of [`tr2_open_check()`](#tr2_open_check). |
| `max_ms` | `int` | Milliseconds of work, more or less, before it returns. |

**Returns**

`TR2_SHIP_BUSY`, `TR2_SHIP_DONE`, or `TR2_SHIP_FAILED` (logged: the check did not end). A copy with damaged files is `TR2_SHIP_DONE`: see [`tr2_check_report()`](#tr2_check_report).

**Example**

```C
if(tr2_check_step(check, 5) == TR2_SHIP_BUSY) {
    gobj_post_event(gobj, EV_NEXT_SLICE, 0, gobj);
}
```

---

(tr2_close_arriving)=
## `tr2_close_arriving()`

`tr2_close_arriving()` closes a copy that arrives.

```C
void tr2_close_arriving(tr2_arriving_t *arriving);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `arriving` | `tr2_arriving_t *` | The copy, of [`tr2_open_arriving()`](#tr2_open_arriving). |

**Returns**

Nothing.

**Notes**

`NULL` is good. What arrived stays in the disk, and the next [`tr2_open_arriving()`](#tr2_open_arriving) of the same copy, or of a newer one, uses it.

**Example**

```C
tr2_close_arriving(arriving);
arriving = NULL;
```

---

(tr2_close_check)=
## `tr2_close_check()`

`tr2_close_check()` closes a check.

```C
void tr2_close_check(tr2_check_t *check);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `check` | `tr2_check_t *` | The check, of [`tr2_open_check()`](#tr2_open_check). |

**Returns**

Nothing.

**Notes**

`NULL` is good. A check that did not end leaves no result.

**Example**

```C
tr2_close_check(check);
check = NULL;
```

---

(tr2_close_listing)=
## `tr2_close_listing()`

`tr2_close_listing()` ends the work of a list.

```C
void tr2_close_listing(tr2_listing_t *listing);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `listing` | `tr2_listing_t *` | The list, of [`tr2_open_listing()`](#tr2_open_listing). |

**Returns**

Nothing.

**Notes**

`NULL` is good. A list that is not done leaves a directory `.new-<copy_id>` in `base`, and the next list
removes it.

**Example**

```C
tr2_close_listing(listing);
listing = NULL;
```

---

(tr2_close_outgoing)=
## `tr2_close_outgoing()`

`tr2_close_outgoing()` closes a copy that was sent, or that is left.

```C
void tr2_close_outgoing(tr2_outgoing_t *out);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `out` | `tr2_outgoing_t *` | The copy, of [`tr2_open_outgoing()`](#tr2_open_outgoing). |

**Returns**

Nothing.

**Notes**

`NULL` is good. The copy stays in its directory.

**Example**

```C
tr2_close_outgoing(out);
out = NULL;
```

---

(tr2_close_removal)=
## `tr2_close_removal()`

`tr2_close_removal()` closes a removal. What it did not remove stays for the next one.

```C
void tr2_close_removal(tr2_removal_t *removal);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `removal` | `tr2_removal_t *` | The removal, of [`tr2_open_removal()`](#tr2_open_removal). |

**Returns**

Nothing.

**Notes**

`NULL` is good.

**Example**

```C
tr2_close_removal(removal);
removal = NULL;
```

---

(tr2_delete_kept_copy)=
## `tr2_delete_kept_copy()`

`tr2_delete_kept_copy()` takes a copy out of the keeper.

```C
int tr2_delete_kept_copy(
    hgobj gobj,
    const char *node_directory,
    const char *name,
    const char *copy_id
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `node_directory` | `const char *` | The directory of the copies of a node: `<copies_directory>/<node>`. |
| `name` | `const char *` | The database of the store, or the name of the directory. |
| `copy_id` | `const char *` | The copy, also one that is arriving when nobody has it open. |

**Returns**

0, or -1 (logged).

**Notes**

It only gives the copy another name. [`tr2_open_removal()`](#tr2_open_removal) removes its files.

**Example**

```C
if(tr2_delete_kept_copy(gobj, "/backups/copies/node-b", "treedb_myapp", "1798201046") == 0) {
    tr2_removal_t *removal = tr2_open_removal(gobj, "/backups/copies/node-b", "treedb_myapp");
}
```

---

(tr2_list_kept_copies)=
## `tr2_list_kept_copies()`

`tr2_list_kept_copies()` lists the copies that the keeper has of a node.

```C
json_t *tr2_list_kept_copies(hgobj gobj, const char *node_directory, const char *name);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `node_directory` | `const char *` | The directory of the copies of a node: `<copies_directory>/<node>`. |
| `name` | `const char *` | Only the copies with this name. `NULL` or `""`: all of them. |

**Returns**

A list, yours to decref, with one row for each copy, whole or arriving. The fields are the ones of [`list-copies`](#archive-keeper-copies). Never `NULL`.

**Example**

```C
json_t *jn_copies = tr2_list_kept_copies(gobj, "/backups/copies/node-b", "treedb_myapp");
size_t idx; json_t *jn_copy;
json_array_foreach(jn_copies, idx, jn_copy) {
    printf("%s %s %s\n",
        kw_get_str(gobj, jn_copy, "name", "", 0),
        kw_get_str(gobj, jn_copy, "copy_id", "", 0),
        kw_get_str(gobj, jn_copy, "state", "", 0)
    );
}
JSON_DECREF(jn_copies)
```

---

(tr2_listing_report)=
## `tr2_listing_report()`

`tr2_listing_report()` says what a list has.

```C
json_t *tr2_listing_report(tr2_listing_t *listing);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `listing` | `tr2_listing_t *` | The list, of [`tr2_open_listing()`](#tr2_open_listing). |

**Returns**

`{"copy_id", "files", "bytes", "links", "others"}`, yours to decref. `links` and `others` are not in the list: the symbolic links, and what is not a file or a directory.

**Example**

```C
json_t *jn_report = tr2_listing_report(listing);
json_int_t not_sent = kw_get_int(gobj, jn_report, "links", 0, 0) + kw_get_int(gobj, jn_report, "others", 0, 0);
JSON_DECREF(jn_report)
```

---

(tr2_listing_step)=
## `tr2_listing_step()`

`tr2_listing_step()` does a slice of the work of a list.

```C
tr2_ship_t tr2_listing_step(tr2_listing_t *listing, int max_ms);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `listing` | `tr2_listing_t *` | The list, of [`tr2_open_listing()`](#tr2_open_listing). |
| `max_ms` | `int` | Milliseconds of work, more or less, before it returns. |

**Returns**

`TR2_SHIP_BUSY`, `TR2_SHIP_IDLE`, `TR2_SHIP_DONE` or `TR2_SHIP_FAILED`.

**Example**

```C
switch(tr2_listing_step(listing, 5)) {
    case TR2_SHIP_BUSY:
        gobj_post_event(gobj, EV_NEXT_SLICE, 0, gobj);
        break;
    case TR2_SHIP_DONE:
        list_is_ready(gobj);
        break;
    case TR2_SHIP_FAILED:
        list_failed(gobj, tr2_listing_why(listing));
        break;
    default:    // IDLE: `wake` says when
        break;
}
```

---

(tr2_listing_why)=
## `tr2_listing_why()`

`tr2_listing_why()` says why a list failed.

```C
const char *tr2_listing_why(tr2_listing_t *listing);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `listing` | `tr2_listing_t *` | The list, of [`tr2_open_listing()`](#tr2_open_listing). |

**Returns**

The cause, of the list: do not free it. `""` when it did not fail.

**Example**

```C
printf("%s\n", tr2_listing_why(listing));
```

---

(tr2_newest_copy)=
## `tr2_newest_copy()`

`tr2_newest_copy()` returns the manifest of the newest copy of a directory of copies.

```C
json_t *tr2_newest_copy(const char *base);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `base` | `const char *` | `<copy_directory>/<database>`, or the `base` of [`tr2_open_listing()`](#tr2_open_listing). |

**Returns**

The manifest, yours to decref. `NULL` when there is no copy (not logged).

**Example**

```C
json_t *jn_newest = tr2_newest_copy("/yuneta/store/copies/treedb_myapp");
const char *copy_id = jn_newest? kw_get_str(gobj, jn_newest, "copy_id", "", 0): "";
JSON_DECREF(jn_newest)
```

---

(tr2_open_arriving)=
## `tr2_open_arriving()`

`tr2_open_arriving()` starts to receive a copy, or goes on with one that did not end.

```C
typedef struct {
    yev_loop_h yev_loop;        // NULL: what goes to the disk blocks (syncfs())
    int copies_kept;            // 0: all of them
    int min_kept_days;          // since it arrived: until then a copy does not count for copies_kept
    int min_free_percent;       // of the disk, and of its inodes, after the copy
    int max_sources;            // different names that one node can bring. 0: no limit
    json_int_t window;          // bytes asked for and not received
    tr2_ship_wake_t wake;       // the disk has something: call tr2_arriving_step()
    void *user_data;
    BOOL is_replica;            // the base of a live replica (tr2_replica.h), and not a copy
    const char *old_tree;       // with is_replica: the tree whose files are good for this one
} tr2_arriving_cfg_t;

tr2_arriving_t *tr2_open_arriving(
    hgobj gobj,
    const char *node_directory,
    json_t *jn_begin,           // not owned
    const tr2_arriving_cfg_t *cfg,
    char *why,                  // TR2_SHIP_WHY_SIZE
    BOOL *own_fault,
    BOOL *no_space
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `node_directory` | `const char *` | The directory of the copies of a node: `<copies_directory>/<node>`. |
| `jn_begin` | `json_t *` | The json of [`tr2_outgoing_begin()`](#tr2_outgoing_begin), as the peer sent it. Not owned. |
| `cfg` | `const tr2_arriving_cfg_t *` | The limits, and the loop. Copied. |
| `why` | `char *` | The cause when it returns `NULL`, a buffer of `TR2_SHIP_WHY_SIZE`. |
| `own_fault` | `BOOL *` | `TRUE`: the cause is of this machine and not of the peer. |
| `no_space` | `BOOL *` | `TRUE`: the cause is that the disk is full (`ENOSPC`, `EDQUOT`). Then `own_fault` is `TRUE` too. |

**Returns**

The copy, or `NULL` when it is refused. It is not logged: the caller knows the peer.

**Notes**

Each value of `jn_begin` is of a peer, and the function looks at all of them. The caller must
know that `node_directory` is of that peer. Only one arriving copy of a source can be open at a time. It refuses a copy with a time
that is more than one hour (`TR2_CLOCKS_APART_S`) after the clock of this machine.

What arrived of a copy that did not end stays, and the next one uses its files. When there are more than 3 of
them, the function removes the oldest ones. If the disk has no room, it removes the other ones too.

The function refuses a copy when 50 copies of the same name arrived in the last 24 hours. Until the list is there and
its files are linked, the disk must have half of `min_free_percent` free. After that, it must have all of it
after the files that are to come.

**Example**

```C
char why[TR2_SHIP_WHY_SIZE];
BOOL own_fault;
BOOL no_space;
tr2_arriving_cfg_t cfg = {
    .yev_loop = yuno_event_loop(),
    .copies_kept = 3,
    .min_kept_days = 2,
    .min_free_percent = 10,
    .max_sources = 200,
    .window = 8*1024*1024,
    .wake = wake_arriving,
    .user_data = gobj
};
tr2_arriving_t *arriving = tr2_open_arriving(gobj, "/backups/copies/node-b", jn_begin, &cfg, why, &own_fault, &no_space);
if(!arriving) {
    if(no_space) {
        say_disk_low(gobj);
    }
    refuse(gobj, why);
}
```

---

(tr2_open_check)=
## `tr2_open_check()`

`tr2_open_check()` starts to read a kept copy again, to compare each file with the sha256 that it had when it arrived.

```C
tr2_check_t *tr2_open_check(hgobj gobj, const char *copy_path);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `copy_path` | `const char *` | The directory of the copy in the keeper: `<copies_directory>/<node>/<name>/<copy_id>`. |

**Returns**

The check, or `NULL` (logged) when the directory is not one of a copy, or there is no memory.

**Notes**

The check reads the list first, `files.jsonl`, against the sha256 that it had when it arrived. A list that is damaged or
that is not there is a damage of the copy, and nothing more is read. A damaged file loses its sha256, so no other copy links it and the next one brings it again. The result stays in `check.json` of the copy.

**Example**

```C
tr2_check_t *check = tr2_open_check(gobj, "/backups/copies/node-b/treedb_myapp/1798201046");
while(check && tr2_check_step(check, 5) == TR2_SHIP_BUSY) {
    // in a yuno, a slice in each turn of the loop
}
json_t *jn_result = check? tr2_check_report(check): NULL;
tr2_close_check(check);
JSON_DECREF(jn_result)
```

---

(tr2_open_listing)=
## `tr2_open_listing()`

`tr2_open_listing()` starts the list of a plain directory, a directory of files that is not a store.

```C
typedef struct {
    const char *directory;      // absolute
    const char *base;           // of its lists, it is made
    const char *name;           // of its copies, one plain name
    json_t *jn_exclude;         // patterns of names, fnmatch(). NULL: none
    const char *after;          // stays in the manifest, for the caller. NULL: nothing
    yev_loop_h yev_loop;        // NULL: what goes to the disk blocks (fsync())
    tr2_ship_wake_t wake;       // the disk has something: call tr2_listing_step()
    void *user_data;
} tr2_listing_cfg_t;

tr2_listing_t *tr2_open_listing(hgobj gobj, const tr2_listing_cfg_t *cfg);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `cfg` | `const tr2_listing_cfg_t *` | What to list. The function copies the texts, and it keeps a reference of `jn_exclude`: do not change that json until the end. |

**Returns**

The list, or `NULL` (logged) when a path is too long, or `base` cannot be made. A `directory` that cannot be opened is a failure of the first [`tr2_listing_step()`](#tr2_listing_step).

**Notes**

The list is a copy with no files in it: `<base>/<copy_id>/`, with `files.jsonl` and
`manifest.json`. The files stay in `directory`. The new list takes the place of the one of
before. Symbolic links, pipes, sockets, devices and names that are not UTF-8 are not in the
list, and [`tr2_listing_report()`](#tr2_listing_report) counts them.

**Example**

```C
json_t *jn_exclude = json_pack("[s]", "*.part");
tr2_listing_cfg_t cfg = {
    .directory = "/yuneta/store/myapp/binaries",
    .base = "/yuneta/store/copy_lists/binaries",
    .name = "binaries",
    .jn_exclude = jn_exclude,
    .yev_loop = yuno_event_loop(),
    .wake = wake_listing,       // it posts an event to the gobj
    .user_data = gobj
};
tr2_listing_t *listing = tr2_open_listing(gobj, &cfg);
JSON_DECREF(jn_exclude)
```

---

(tr2_open_outgoing)=
## `tr2_open_outgoing()`

`tr2_open_outgoing()` opens a copy to send it.

```C
tr2_outgoing_t *tr2_open_outgoing(hgobj gobj, const char *copy_path, const char *name, const char *tree);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `copy_path` | `const char *` | The directory of the copy: `<copy_directory>/<database>/<copy_id>`. |
| `name` | `const char *` | The name of the copy in the keeper, one plain name. `NULL`: the database of its manifest. |
| `tree` | `const char *` | Where its files are, when they are not in the copy: the `directory` of [`tr2_open_listing()`](#tr2_open_listing). `NULL`: they are in the copy. |

**Returns**

The copy, or `NULL` (logged) when it cannot be read.

**Notes**

The copy has no lock. When somebody removes it, [`tr2_outgoing_read()`](#tr2_outgoing_read) returns `TR2_SHIP_GONE`. With a
`tree`, a file that is not the one of the list any more gives `TR2_SHIP_CHANGED`.

**Example**

```C
tr2_outgoing_t *out = tr2_open_outgoing(gobj, "/yuneta/store/copies/treedb_myapp/1798201046", NULL, NULL);
if(!out) {
    return -1;  // Error already logged
}
```

---

(tr2_open_removal)=
## `tr2_open_removal()`

`tr2_open_removal()` starts to remove the files of the deleted copies of a source.

```C
tr2_removal_t *tr2_open_removal(hgobj gobj, const char *node_directory, const char *name);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `node_directory` | `const char *` | The directory of the copies of a node: `<copies_directory>/<node>`. |
| `name` | `const char *` | The database of the store, or the name of the directory. |

**Returns**

The removal, or `NULL` (logged).

**Example**

```C
tr2_removal_t *removal = tr2_open_removal(gobj, "/backups/copies/node-b", "treedb_myapp");
while(removal && tr2_removal_step(removal, 5) == TR2_SHIP_BUSY) {
    // in a yuno, a slice in each turn of the loop
}
tr2_close_removal(removal);
```

---

(tr2_outgoing_begin)=
## `tr2_outgoing_begin()`

`tr2_outgoing_begin()` gives what the keeper must know of a copy before it asks for its files.

```C
json_t *tr2_outgoing_begin(tr2_outgoing_t *out);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `out` | `tr2_outgoing_t *` | The copy, of [`tr2_open_outgoing()`](#tr2_open_outgoing). |

**Returns**

`{"copy", "manifest", "list_size", "list_sha256"}`, yours to decref.

**Notes**

Call it when [`tr2_outgoing_step()`](#tr2_outgoing_step) returned `TR2_SHIP_IDLE`.

**Example**

```C
json_t *jn_begin = tr2_outgoing_begin(out);
json_object_set_new(jn_begin, "cmd", json_string("copy-begin"));
json_object_set_new(jn_begin, "node", json_string("node-b"));
```

---

(tr2_outgoing_read)=
## `tr2_outgoing_read()`

`tr2_outgoing_read()` reads the next part of what the keeper asked for.

```C
typedef struct {
    json_int_t line;
    json_int_t offset;
    size_t size;                        // the bytes in the buffer
    BOOL last;                          // the file ends here, with `sha256`
    char sha256[SHA256_HEX_LEN + 1];    // of the whole file
} tr2_chunk_t;

tr2_ship_t tr2_outgoing_read(
    tr2_outgoing_t *out,
    char *bf,
    size_t bfsize,
    int max_ms,
    tr2_chunk_t *chunk
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `out` | `tr2_outgoing_t *` | The copy, of [`tr2_open_outgoing()`](#tr2_open_outgoing). |
| `bf` | `char *` | Where the bytes go. |
| `bfsize` | `size_t` | The size of `bf`. |
| `max_ms` | `int` | Milliseconds of work, more or less, before it returns. |
| `chunk` | `tr2_chunk_t *` | What the bytes are. |

**Returns**

`TR2_SHIP_CHUNK`: `bf` has `chunk->size` bytes. `TR2_SHIP_IDLE`: nothing is asked for. `TR2_SHIP_BUSY`, `TR2_SHIP_GONE`, `TR2_SHIP_CHANGED` or `TR2_SHIP_FAILED`.

**Example**

```C
tr2_chunk_t chunk;
while(tr2_outgoing_read(out, bf, sizeof(bf), 5, &chunk) == TR2_SHIP_CHUNK) {
    json_t *jn_data = json_pack("{s:s, s:I, s:I}",
        "cmd", "copy-data", "line", chunk.line, "offset", chunk.offset);
    if(chunk.last) {
        json_object_set_new(jn_data, "sha256", json_string(chunk.sha256));
    }
    send_to_keeper(gobj, jn_data, bf, chunk.size);
}
```

---

(tr2_outgoing_step)=
## `tr2_outgoing_step()`

`tr2_outgoing_step()` reads the list of a copy, to know its sha256.

```C
tr2_ship_t tr2_outgoing_step(tr2_outgoing_t *out, int max_ms);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `out` | `tr2_outgoing_t *` | The copy, of [`tr2_open_outgoing()`](#tr2_open_outgoing). |
| `max_ms` | `int` | Milliseconds of work, more or less, before it returns. |

**Returns**

`TR2_SHIP_BUSY`, `TR2_SHIP_IDLE` (it is known) or `TR2_SHIP_FAILED`. The list is open since [`tr2_open_outgoing()`](#tr2_open_outgoing), so this function does not see that somebody removed the copy.

**Example**

```C
if(tr2_outgoing_step(out, 5) == TR2_SHIP_IDLE) {
    send_begin(gobj, tr2_outgoing_begin(out));
}
```

---

(tr2_outgoing_want)=
## `tr2_outgoing_want()`

`tr2_outgoing_want()` takes what the keeper asks for.

```C
int tr2_outgoing_want(tr2_outgoing_t *out, json_t *kw);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `out` | `tr2_outgoing_t *` | The copy, of [`tr2_open_outgoing()`](#tr2_open_outgoing). |
| `kw` | `json_t *` | The json of the keeper: `"lines"` (`[[from, to], ...]`), or `"line"` with `"have"` and `"have_sha256"`. Not owned. |

**Returns**

0, or -1 when `kw` is not good (not logged: it is of a peer).

**Notes**

Line 0 is the list, `files.jsonl`. The lines of the files are counted from 1.

**Example**

```C
json_t *kw = json_pack("{s:[[i,i]]}", "lines", 0, 0);     // the list
if(tr2_outgoing_want(out, kw) < 0) {
    peer_is_wrong(gobj);
}
JSON_DECREF(kw)
```

---

(tr2_outgoing_why)=
## `tr2_outgoing_why()`

`tr2_outgoing_why()` says why a copy cannot be sent.

```C
const char *tr2_outgoing_why(tr2_outgoing_t *out);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `out` | `tr2_outgoing_t *` | The copy, of [`tr2_open_outgoing()`](#tr2_open_outgoing). |

**Returns**

The cause, of the copy: do not free it. `""` when nothing failed.

**Example**

```C
printf("%s\n", tr2_outgoing_why(out));
```

---

(tr2_removal_step)=
## `tr2_removal_step()`

`tr2_removal_step()` does a slice of a removal.

```C
tr2_ship_t tr2_removal_step(tr2_removal_t *removal, int max_ms);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `removal` | `tr2_removal_t *` | The removal, of [`tr2_open_removal()`](#tr2_open_removal). |
| `max_ms` | `int` | Milliseconds of work, more or less, before it returns. |

**Returns**

`TR2_SHIP_BUSY`, `TR2_SHIP_DONE`, or `TR2_SHIP_FAILED` (logged: the next copy that arrives tries it again).

**Example**

```C
if(tr2_removal_step(removal, 5) == TR2_SHIP_BUSY) {
    gobj_post_event(gobj, EV_NEXT_SLICE, 0, gobj);
}
```
