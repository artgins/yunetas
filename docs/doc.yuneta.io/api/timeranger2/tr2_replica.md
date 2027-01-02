# tr2_replica

The live replica of a store in another machine (7.42.0+). The *sender* reads the
[journal](#tranger2_open_journal) of a store, and gives what changed. The *keeper* takes it, and has a
second store that is the first one at the end of one of its rounds.

These functions have no link and no timer. Each side gives the frames that the other side takes: a
json with `cmd`, and in some of them bytes. You need them only to write a program that sends
or receives a replica by its own link.

The keeper has a replica in `<replicas_directory>/<node>/<name>/`:

| Name | Content |
|---|---|
| `tree-<n>/store/` | The replica |
| `replica.json` | Which tree is the replica, and its instant |
| `log/` | The rounds that arrived and are not in the tree yet |
| `store.json` | The directory of the store at its node. A replica never changes its store |

A promoted replica has only `store.json` and `promoted.json`, because its tree is the store now. The list of the renames of a
promotion is `<replicas_directory>/<node>/.promotion.json`.

The design is in `kernel/c/timeranger2/DESIGN-live-replica.md`, §5 to §8. The functions are in
`tr2_replica.h` of `kernel/c/timeranger2/src/`.

(tr2_close_replica_keeper)=
## `tr2_close_replica_keeper()`

Closes the keeper of a replica. The replica stays as it is in the disk.

```C
void tr2_close_replica_keeper(tr2_replica_keeper_t *keeper);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). `NULL`: nothing is done. |

**Returns**

Nothing.

**Notes**

It is good at any moment. The next [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper) goes on from what is in the disk.

**Example**

```C
tr2_close_replica_keeper(priv->keeper);
priv->keeper = NULL;
```

---

(tr2_close_replica_sender)=
## `tr2_close_replica_sender()`

Closes the sender of a replica. It leaves nothing in the disk.

```C
void tr2_close_replica_sender(tr2_replica_sender_t *sender);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `sender` | `tr2_replica_sender_t *` | The sender, of [`tr2_open_replica_sender()`](#tr2_open_replica_sender). `NULL`: nothing is done. |

**Returns**

Nothing.

**Example**

```C
tr2_close_replica_sender(priv->sender);
priv->sender = NULL;
```

---

(tr2_delete_replica)=
## `tr2_delete_replica()`

Takes a replica out of the replicas of its node. The store of a promoted one stays where it is.

```C
int tr2_delete_replica(hgobj gobj, const char *node_directory, const char *name);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Whose logs they are. |
| `node_directory` | `const char *` | `<replicas_directory>/<node>`, absolute. |
| `name` | `const char *` | The name of the replica. |

**Returns**

0, or -1 (logged).

**Notes**

The replica gets another name with one `rename()`. Its files go later, with [`tr2_open_removal(gobj, <replicas_directory>, <node>)`](#tr2_open_removal).

While a promotion of replicas of the node did not end, the function deletes none of them: its `errno` is `EBUSY`. Call
[`tr2_go_on_with_promotion()`](#tr2_go_on_with_promotion) before it. The replica can be one of the promoted ones.

The function removes all that the directory of the replica has. If somebody moved the store of a promoted replica back there, it goes too.
So look first at `files_left` of [`tr2_promoted_replica()`](#tr2_promoted_replica).

**Example**

```C
if(tr2_delete_replica(gobj, "/yuneta/store/replicas/node-b", "treedb_myapp") == 0) {
    priv->removal = tr2_open_removal(gobj, "/yuneta/store/replicas", "node-b");
}
```

---

(tr2_go_on_with_promotion)=
## `tr2_go_on_with_promotion()`

Ends the promotion that a stop or a crash cut, or undoes it.

```C
int tr2_go_on_with_promotion(hgobj gobj, const char *node_directory, json_t *jn_names, char *why);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Whose logs they are. |
| `node_directory` | `const char *` | `<replicas_directory>/<node>`, absolute. |
| `jn_names` | `json_t *` | NOT owned. An array, to get the names of the replicas of that promotion. `NULL`: you do not want them. |
| `why` | `char *` | Of `TR2_SHIP_WHY_SIZE` bytes. Why it was undone, or why it cannot end. Empty in the other cases. |

**Returns**

| Value | Meaning |
|---|---|
| 1 | A promotion ended: its replicas are promoted |
| 0 | No promotion is on. With an empty `why`, there was none. Else one was undone (logged): its replicas are the ones of before |
| -1 | There is one, and it cannot end now (logged). Open no replica of that node, and call the function again later |

**Notes**

Call it each time before you open, promote or delete a replica of the node, and not only at the start of your program.

A promotion has two parts. In the first one the stores go to their places. If one of them cannot go, the function returns all of them to their replicas, also the
ones that an older try left there. In the second one each replica gets its mark. From then on no store moves again, because its yuno can
be using it. Only the marks are tried again.

The function also removes the files that the keeper had beside the store. Their names are in the list of the promotion, and the function removes nothing
more. If somebody moved the store before that, the store is not lost:

- The store is again exactly where the replica had it, and its place has nothing or is an empty directory. The function returns -1, and `why`
  begins with *"a store is in the directory of its replica again"*. It names the directory where the store must go. The function removes the empty directory.
- The store is in another part of the directory of the replica, or its place has something. The promotion ends, and the function returns 1. The store
  of the replica stays there, and the function logs a WARNING. `files_left` of [`tr2_promoted_replica()`](#tr2_promoted_replica) is `true`.

**Example**

```C
char why[TR2_SHIP_WHY_SIZE];
json_t *jn_names = json_array();
if(tr2_go_on_with_promotion(gobj, "/yuneta/store/replicas/node-b", jn_names, why) < 0) {
    JSON_DECREF(jn_names)
    return -1;  // Error already logged
}
if(why[0]) {
    gobj_log_info(gobj, 0,
        "msgset",   "%s", MSGSET_INFO,
        "msg",      "%s", "These replicas were not promoted",
        "names",    "%j", jn_names,
        "cause",    "%s", why,
        NULL
    );
}
JSON_DECREF(jn_names)
```

---

(tr2_is_good_promoted_path)=
## `tr2_is_good_promoted_path()`

Says if a text is a path where the store of a replica can go. It looks only at the text, and not at the disk.

```C
BOOL tr2_is_good_promoted_path(const char *path);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `path` | `const char *` | The path. `NULL` is not good. |

**Returns**

`TRUE`: it is absolute, it has no `/` at its end, no `//`, and no name that begins with a `.`.

**Notes**

Use it with the paths of a configuration, to say at the start what is wrong. [`tr2_look_at_promotion()`](#tr2_look_at_promotion) looks at the disk.

**Example**

```C
tr2_is_good_promoted_path("/yuneta/store/myapp/treedb_myapp");      // TRUE
tr2_is_good_promoted_path("/yuneta/store/../treedb_myapp");         // FALSE
```

---

(tr2_look_at_promotion)=
## `tr2_look_at_promotion()`

Says if some replicas of a node can take the place of their stores. Nothing changes in the disk.

```C
int tr2_look_at_promotion(const char *node_directory, json_t *jn_replicas);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `node_directory` | `const char *` | `<replicas_directory>/<node>`, absolute. |
| `jn_replicas` | `json_t *` | NOT owned. The replicas: `[{"name", "path", "promoted_path"}]`. `path` is the `tree` of [`tr2_replica_keeper_report()`](#tr2_replica_keeper_report), and `promoted_path` is where the store goes, absolute. Each one that cannot be promoted gets `cause`: why. |

**Returns**

How many of them cannot be promoted. 0: all of them can.

**Notes**

One that has a `cause` already is not looked at, and counts as one that cannot.

A replica cannot be promoted in these cases:

- It has no `promoted_path`, or the path is not good.
- There is something there, or it cannot be made.
- It is on another filesystem, inside the directory of the replicas, or inside another store.
- Its store needs a newer SDK.

**Example**

```C
json_t *jn_replicas = json_pack("[{s:s, s:s, s:s}]",
    "name", "treedb_myapp",
    "path", "/yuneta/store/replicas/node-b/treedb_myapp/tree-1/store",
    "promoted_path", "/yuneta/store/myapp/treedb_myapp"
);
int bad = tr2_look_at_promotion("/yuneta/store/replicas/node-b", jn_replicas);
```

---

(tr2_open_replica_keeper)=
## `tr2_open_replica_keeper()`

Opens the replica `name` of a node, new or as it was left.

```C
typedef struct {
    yev_loop_h yev_loop;            // NULL: what goes to the disk blocks (syncfs())
    int min_free_percent;           // of the disk, and of its inodes
    int max_sources;                // different names that one node can bring. 0: no limit
    json_int_t window;              // of the files of a base: bytes asked for and not received
    json_int_t checkpoint_ms;       // the rounds of this time wait in the log, and then go to the tree
    json_int_t checkpoint_bytes;    // or when they are these bytes
    json_int_t check_again_ms;      // of a check: a path that is different is looked at again after them
    json_int_t check_answer_ms;     // of a check: if its node does not let it go on in them, it ends with a cause. 0: 30 minutes
    tr2_ship_wake_t wake;           // the disk has something: call tr2_replica_keeper_step()
    void *user_data;
} tr2_replica_keeper_cfg_t;

tr2_replica_keeper_t *tr2_open_replica_keeper(
    hgobj gobj,
    const char *node_directory,
    const char *name,
    const tr2_replica_keeper_cfg_t *cfg,
    char *why                       // TR2_SHIP_WHY_SIZE
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `node_directory` | `const char *` | The directory of the replicas of a node: `<replicas_directory>/<node>`. |
| `name` | `const char *` | The name of the replica, one plain name. |
| `cfg` | `const tr2_replica_keeper_cfg_t *` | The limits, and the loop. Copied. |
| `why` | `char *` | The cause when it returns `NULL`, a buffer of `TR2_SHIP_WHY_SIZE`. |

**Returns**

The keeper, or `NULL`. It is not logged: `why` has the cause.

**Notes**

Keep one keeper for each replica while your program runs. A link comes and goes, and the keeper stays.

It makes no directory until the node sends its first frame. After the open, call
[`tr2_replica_keeper_step()`](#tr2_replica_keeper_step): the rounds that wait in the log go to the tree with no link.

A tree with no `replica.json` is good too. Its files are compared with the ones of the store, and
only the different ones are asked for. If `replica.json` is there and cannot be read, for example in a disk with errors, the function returns `NULL`. Open the replica
again later.

**Example**

```C
char why[TR2_SHIP_WHY_SIZE];
tr2_replica_keeper_cfg_t cfg = {
    .yev_loop = yuno_event_loop(),
    .min_free_percent = 10,
    .max_sources = 100,
    .window = 4*1024*1024,
    .checkpoint_ms = 60*1000,
    .checkpoint_bytes = 64*1024*1024,
    .check_again_ms = 60*1000,      // tr2_replica_keeper_check()
    .wake = disk_has_something,     // it posts an event to the gobj
    .user_data = gobj
};
priv->keeper = tr2_open_replica_keeper(
    gobj, "/yuneta/store/replicas/node-b", "tr_tracks", &cfg, why
);
```

---

(tr2_open_replica_sender)=
## `tr2_open_replica_sender()`

Opens the sender of a replica: one for each link and store.

```C
typedef struct {
    const char *journal;        // <journal_directory>/<database>
    const char *name;           // of the replica in its keeper, one plain name. NULL: the database
    json_int_t window;          // bytes sent that the keeper did not take yet, 512 KB or more
    json_int_t round_bytes;     // the rounds that wait are joined up to these bytes
    json_int_t last_try;        // the numbers of its tries are above it. The answers to the ones of
                                // another sender, with the same link, can still come
} tr2_replica_sender_cfg_t;

tr2_replica_sender_t *tr2_open_replica_sender(hgobj gobj, const tr2_replica_sender_cfg_t *cfg);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | The gobj that the logs name. |
| `cfg` | `const tr2_replica_sender_cfg_t *` | The journal, and the limits. Copied. |

**Returns**

The sender, or `NULL` (logged) when `journal` is not an absolute path or `name` is not a plain name.

**Notes**

When you close a sender and open another one with the same link, give in `last_try` a number that the first one
did not reach, for example `time_in_milliseconds_monotonic()`.

The sender never has more than `window` bytes on their way, plus one frame. With the window full,
`tr2_replica_sender_frame()` gives no frame until the keeper says that it took some bytes, and the report has
`"waits": "keeper"`. A keeper of an SDK up to 7.44.5 does not say what it took of a base. With such a keeper, the
window has effect on the rounds only, and a large file of the base waits whole in the memory of the link.

A journal that is not there yet is not an error. The sender is `IDLE` until the yuno of the store makes it.

**Example**

```C
tr2_replica_sender_cfg_t cfg = {
    .journal = "/yuneta/store/journals/tr_tracks",
    .window = 4*1024*1024,
    .round_bytes = 64*1024*1024
};
priv->sender = tr2_open_replica_sender(gobj, &cfg);
```

---

(tr2_promote_replicas)=
## `tr2_promote_replicas()`

Puts some replicas of a node in the place of their stores. All of them go there, or none does.

```C
int tr2_promote_replicas(hgobj gobj, const char *node_directory, json_t *jn_replicas, char *why);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `gobj` | `hgobj` | Whose logs they are. |
| `node_directory` | `const char *` | `<replicas_directory>/<node>`, absolute. |
| `jn_replicas` | `json_t *` | NOT owned. As in [`tr2_look_at_promotion()`](#tr2_look_at_promotion). Each one can also have `origin`, `epoch`, `round`, `t` and `encrypted` of its report, for [`tr2_promoted_replica()`](#tr2_promoted_replica). |
| `why` | `char *` | Of `TR2_SHIP_WHY_SIZE` bytes. Why it was not done, or what is missing. |

**Returns**

0, or -1 (logged), with `why`. With 0 the stores are in their places. If `why` is not empty then, the mark of a replica is missing
(logged), and the next [`tr2_go_on_with_promotion()`](#tr2_go_on_with_promotion) makes it. With -1 there are two cases:

- Nothing changed: the replicas are the ones of before.
- A rename failed, and another one did not go back. Then `why` begins with *"it is cut in the middle, and it goes on by itself"*, and the
  next [`tr2_go_on_with_promotion()`](#tr2_go_on_with_promotion) ends it, or undoes it. It returns -1 until then, so nobody opens a replica that is in the middle.

**Notes**

The keepers of the replicas finished ([`tr2_replica_keeper_is_finished()`](#tr2_replica_keeper_is_finished)) and are closed. The
function blocks: it does some `rename()` and `fsync()` calls, and copies no file.

It writes the list of the renames in the disk before the first one. After a crash, [`tr2_go_on_with_promotion()`](#tr2_go_on_with_promotion)
ends them. If a rename fails, it does the other ones back.

A node has one promotion at a time. While the list of another one is in the disk, the function refuses the new one.

The files that are left of a promoted replica go with [`tr2_open_removal(gobj, node_directory, name)`](#tr2_open_removal).

**Example**

```C
char why[TR2_SHIP_WHY_SIZE];
if(tr2_promote_replicas(gobj, "/yuneta/store/replicas/node-b", jn_replicas, why) < 0) {
    // Error already logged: open the keepers again, after tr2_go_on_with_promotion()
}
```

---

(tr2_promoted_replica)=
## `tr2_promoted_replica()`

Says if a replica was promoted, and where its store is.

```C
json_t *tr2_promoted_replica(const char *node_directory, const char *name);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `node_directory` | `const char *` | `<replicas_directory>/<node>`, absolute. |
| `name` | `const char *` | The name of the replica. |

**Returns**

`NULL` with `errno` 0: it was not promoted. `NULL` with another `errno`: nobody can know it now (not logged). Then do not open its keeper.
If it was promoted, a json, yours:

| Field | Description |
|---|---|
| `promoted_path`, `promoted_t` | Where its store went, and when, in seconds |
| `origin`, `encrypted` | As in [`tr2_replica_keeper_report()`](#tr2_replica_keeper_report) |
| `epoch`, `round`, `t` | The instant that the store had. `t` is in milliseconds |
| `files_left` | `true`: the directory of the replica has more files than its marks. They can be the store, if somebody moved it back |

**Notes**

The keeper of a promoted replica must not be opened, because its store is not there. The mark goes away with [`tr2_delete_replica()`](#tr2_delete_replica).

**Example**

```C
json_t *jn_promoted = tr2_promoted_replica("/yuneta/store/replicas/node-b", "treedb_myapp");
if(jn_promoted) {
    const char *path = kw_get_str(gobj, jn_promoted, "promoted_path", "", KW_REQUIRED);
    JSON_DECREF(jn_promoted)
} else if(errno != 0) {
    return -1;      // nobody can see if it was promoted
}
```

---

(tr2_replica_keeper_check)=
## `tr2_replica_keeper_check()`

Begins to compare the bytes of the replica with the ones of the store. Each side reads its own disk.

```C
int tr2_replica_keeper_check(tr2_replica_keeper_t *keeper, BOOL repair);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |
| `repair` | `BOOL` | `TRUE`: the files that are different come again from the store, with a base that asks only for them. |

**Returns**

`1`: it is on. If it was on before, `repair` is added to it. `0`: not now, because there is no replica yet, or a base is on its way.
It is `0` too while the replica is broken or cannot be written, while the keeper puts it in order after a start, and in a promotion.
`-1`: it cannot begin (logged).

**Notes**

The work is done in the next calls to [`tr2_replica_keeper_step()`](#tr2_replica_keeper_step), after the work of the
rounds. Without a link the check waits, and it goes on with the next one. A new base ends it, with no result.

A node that is connected and does not let the check go on in `check_answer_ms` ends it too, with `cause` in
[`tr2_replica_keeper_checked()`](#tr2_replica_keeper_checked). It is a node that does not answer, or one whose rounds leave no time for the check.

A path that is different is looked at again after `check_again_ms` of the configuration. Something that is different two times has a WARNING,
for the first 20 of them.

Use `repair` only when you know that the damaged disk is the one of the replica.

**Example**

```C
if(tr2_replica_keeper_check(priv->keeper, FALSE) == 0) {
    priv->check_later = TRUE;       // not now, for example a base is on its way
}
```

---

(tr2_replica_keeper_checked)=
## `tr2_replica_keeper_checked()`

Gives the result of a check that ended, one time.

```C
json_t *tr2_replica_keeper_checked(tr2_replica_keeper_t *keeper);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |

**Returns**

`NULL`: no check ended since the last call. Else a json, yours:

| Field | Description |
|---|---|
| `files`, `bytes` | What the check read in the replica |
| `different_files` | How many files and directories are different |
| `different` | The first 20 of their names. A directory has `/` at the end |
| `changing_files` | The files that changed in each look. They have no result |
| `repair` | The check was asked with `repair` |
| `cause` | Not empty: the check did not end, and this is why |

**Example**

```C
json_t *jn_checked = tr2_replica_keeper_checked(priv->keeper);
if(jn_checked && kw_get_int(gobj, jn_checked, "different_files", 0, KW_REQUIRED) > 0) {
    raise_alert(gobj, kw_get_list(gobj, jn_checked, "different", 0, KW_REQUIRED));
}
JSON_DECREF(jn_checked)
```

---

(tr2_replica_keeper_end_check)=
## `tr2_replica_keeper_end_check()`

Ends the check that is on, with no result. If there is none, it does nothing.

```C
void tr2_replica_keeper_end_check(tr2_replica_keeper_t *keeper);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |

**Returns**

Nothing.

**Example**

```C
tr2_replica_keeper_end_check(priv->keeper);     // the machine has other work now
```

---

(tr2_replica_keeper_finish)=
## `tr2_replica_keeper_finish()`

Says to the keeper that the replica takes no more rounds. What it has goes to its tree, up to its last instant.

```C
void tr2_replica_keeper_finish(tr2_replica_keeper_t *keeper);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |

**Returns**

Nothing.

**Notes**

The work is done in the next calls to [`tr2_replica_keeper_step()`](#tr2_replica_keeper_step). First end its link with
[`tr2_replica_keeper_no_link()`](#tr2_replica_keeper_no_link). To undo it, close the keeper and open it again.

**Example**

```C
tr2_replica_keeper_no_link(priv->keeper);
tr2_replica_keeper_finish(priv->keeper);
```

---

(tr2_replica_keeper_frame)=
## `tr2_replica_keeper_frame()`

Gives the next frame for the node.

```C
json_t *tr2_replica_keeper_frame(tr2_replica_keeper_t *keeper);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |

**Returns**

The frame, yours. `NULL`: there is none now.

**Notes**

Call it after each [`tr2_replica_keeper_step()`](#tr2_replica_keeper_step) and after each [`tr2_replica_keeper_take()`](#tr2_replica_keeper_take).

**Example**

```C
json_t *jn_frame;
while((jn_frame = tr2_replica_keeper_frame(priv->keeper))) {
    send_frame(gobj, jn_frame);
}
```

---

(tr2_replica_keeper_is_finished)=
## `tr2_replica_keeper_is_finished()`

Says if everything that the replica has is in its tree, after [`tr2_replica_keeper_finish()`](#tr2_replica_keeper_finish).

```C
BOOL tr2_replica_keeper_is_finished(tr2_replica_keeper_t *keeper);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |

**Returns**

`TRUE`: the tree is the store at its last instant, and the keeper can be closed. `FALSE`: call [`tr2_replica_keeper_step()`](#tr2_replica_keeper_step) again. A replica that is damaged never finishes: see the `cause` of [`tr2_replica_keeper_report()`](#tr2_replica_keeper_report).

**Example**

```C
tr2_replica_keeper_step(priv->keeper, 20);
if(tr2_replica_keeper_is_finished(priv->keeper)) {
    tr2_close_replica_keeper(priv->keeper);
    priv->keeper = NULL;
}
```

---

(tr2_replica_keeper_no_link)=
## `tr2_replica_keeper_no_link()`

Says to the keeper that the link of the node ended.

```C
void tr2_replica_keeper_no_link(tr2_replica_keeper_t *keeper);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |

**Returns**

Nothing.

**Notes**

A round that arrived whole stays, and goes to the tree. A part of a round is lost, and the node sends it again.

**Example**

```C
tr2_replica_keeper_no_link(priv->keeper);    // in EV_ON_CLOSE
```

---

(tr2_replica_keeper_report)=
## `tr2_replica_keeper_report()`

Says where the replica is.

```C
json_t *tr2_replica_keeper_report(tr2_replica_keeper_t *keeper);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |

**Returns**

A json, yours:

| Field | Description |
|---|---|
| `name`, `origin` | The name of the replica, and the directory of the store at its node |
| `state` | `empty`, `base`, `following`, `broken` (it waits for a base) or `failed` |
| `epoch`, `round`, `t` | The last instant that is whole and in the disk. `t` is in milliseconds |
| `even` | The node had nothing more to send |
| `tree` | The directory of the replica |
| `log_bytes` | The bytes that wait to go to the tree |
| `cause` | Why it is `broken` or `failed` |
| `encrypted`, `min_read_version` | As in the manifest of a copy |
| `undone_files`, `undone_records`, `undone_bytes` | The records that the replica had and its store lost, for example in a power cut: in how many files of keys, how many, and their size |
| `undone_t` | When the keeper saw it, in milliseconds. 0: not since the open |
| `base` | The report of the base that arrives, or `null` |
| `check` | How the check goes, with the fields of [`tr2_replica_keeper_checked()`](#tr2_replica_keeper_checked), or `null` if there is none |

**Example**

```C
json_t *jn_report = tr2_replica_keeper_report(priv->keeper);
json_int_t t = kw_get_int(gobj, jn_report, "t", 0, KW_REQUIRED);
JSON_DECREF(jn_report)
```

---

(tr2_replica_keeper_step)=
## `tr2_replica_keeper_step()`

Does a part of the work of the keeper: a base, a round, or a log that goes to the tree.

```C
tr2_ship_t tr2_replica_keeper_step(tr2_replica_keeper_t *keeper, int max_ms);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |
| `max_ms` | `int` | The longest time of the call, in milliseconds. |

**Returns**

`TR2_SHIP_BUSY` (call again soon), `TR2_SHIP_IDLE` (after a frame of the node, after `wake`, or after
[`tr2_replica_keeper_wait_ms()`](#tr2_replica_keeper_wait_ms)), or `TR2_SHIP_FAILED`.

**Notes**

After `TR2_SHIP_FAILED` the keeper does nothing more. Close it and open it later: the cause is of this machine, as a full disk.

**Example**

```C
switch(tr2_replica_keeper_step(priv->keeper, 10)) {
    case TR2_SHIP_BUSY:
        gobj_post_event(gobj, EV_STEP, json_object());
        break;
    case TR2_SHIP_FAILED:
        close_keeper_and_try_later(gobj);
        break;
    default:
        break;
}
```

---

(tr2_replica_keeper_take)=
## `tr2_replica_keeper_take()`

Takes a frame of the node.

```C
int tr2_replica_keeper_take(
    tr2_replica_keeper_t *keeper,
    json_t *kw,                     // not owned
    const char *data,
    size_t size
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |
| `kw` | `json_t *` | The json of the frame. Not owned. |
| `data` | `const char *` | The bytes of the frame, or `NULL`. |
| `size` | `size_t` | How many bytes. |

**Returns**

`0`, or `-1` when the frame is refused. Then [`tr2_replica_keeper_frame()`](#tr2_replica_keeper_frame) has the frame that says it.

**Notes**

Each value is of a peer, and the keeper looks at all of them. No path of a peer goes out of the directory of its replica.

**Example**

```C
if(tr2_replica_keeper_take(priv->keeper, kw, data, size) < 0) {
    BOOL own_fault, no_space;
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "A frame of a replica is refused",
        "cause",        "%s", tr2_replica_keeper_why(priv->keeper, &own_fault, &no_space),
        NULL
    );
}
```

---

(tr2_replica_keeper_wait_ms)=
## `tr2_replica_keeper_wait_ms()`

Says how long the rounds of the log can wait yet.

```C
json_int_t tr2_replica_keeper_wait_ms(tr2_replica_keeper_t *keeper);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |

**Returns**

Milliseconds until the keeper has work by the time alone. `-1`: it has none.

**Example**

```C
json_int_t ms = tr2_replica_keeper_wait_ms(priv->keeper);
if(ms >= 0) {
    set_timeout(priv->timer, ms + 1);
}
```

---

(tr2_replica_keeper_why)=
## `tr2_replica_keeper_why()`

Says why the keeper refused a frame, or failed.

```C
const char *tr2_replica_keeper_why(tr2_replica_keeper_t *keeper, BOOL *own_fault, BOOL *no_space);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `keeper` | `tr2_replica_keeper_t *` | The keeper, of [`tr2_open_replica_keeper()`](#tr2_open_replica_keeper). |
| `own_fault` | `BOOL *` | `TRUE`: the cause is of this machine and not of the peer. |
| `no_space` | `BOOL *` | `TRUE`: the cause is that the disk is full. |

**Returns**

The cause, of the keeper. It is good until the next call.

**Example**

```C
BOOL own_fault, no_space;
const char *why = tr2_replica_keeper_why(priv->keeper, &own_fault, &no_space);
```

---

(tr2_replica_sender_frame)=
## `tr2_replica_sender_frame()`

Gives the next frame for the keeper.

```C
json_t *tr2_replica_sender_frame(
    tr2_replica_sender_t *sender,
    char *bf,
    size_t bfsize,
    size_t *size,
    int max_ms,
    tr2_ship_t *state
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `sender` | `tr2_replica_sender_t *` | The sender, of [`tr2_open_replica_sender()`](#tr2_open_replica_sender). |
| `bf` | `char *` | Where the bytes of the frame go. |
| `bfsize` | `size_t` | The size of `bf`: the most bytes of one frame. |
| `size` | `size_t *` | How many bytes the frame has. |
| `max_ms` | `int` | The longest time of the call, in milliseconds. |
| `state` | `tr2_ship_t *` | What to do when there is no frame. |

**Returns**

The frame, yours. `NULL`: there is none now, and `state` is `TR2_SHIP_BUSY` (call again soon), `TR2_SHIP_IDLE` (after a frame of
the keeper, a new round of the journal, or [`tr2_replica_sender_wait_ms()`](#tr2_replica_sender_wait_ms)), or `TR2_SHIP_FAILED`.

**Notes**

The bytes go from the files of the store. The yuno of the store does nothing for it.

**Example**

```C
size_t size;
tr2_ship_t state;
json_t *jn_frame = tr2_replica_sender_frame(
    priv->sender, priv->bf, FRAME_SIZE, &size, 10, &state
);
if(jn_frame) {
    send_frame(gobj, jn_frame, priv->bf, size);
}
```

---

(tr2_replica_sender_report)=
## `tr2_replica_sender_report()`

Says what the keeper has, and what is left.

```C
json_t *tr2_replica_sender_report(tr2_replica_sender_t *sender);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `sender` | `tr2_replica_sender_t *` | The sender, of [`tr2_open_replica_sender()`](#tr2_open_replica_sender). |

**Returns**

A json, yours:

| Field | Description |
|---|---|
| `name`, `origin` | The name of the replica, and the directory of the store |
| `state` | `no-journal`, `waiting` (for the keeper), `base`, `following` or `failed` |
| `waits` | When it is `IDLE`, for what it waits: `keeper`, `journal`, or empty when the keeper has all |
| `epoch`, `round`, `t` | The last round that was read of the journal. `t` is in milliseconds |
| `stored_epoch`, `stored_round`, `stored_t` | The last instant that the keeper has in its disk. 0: it has none, or it did not say it yet |
| `even` | The keeper has all |
| `files_left`, `bytes_left` | What is read and the keeper does not have |

**Example**

```C
json_t *jn_report = tr2_replica_sender_report(priv->sender);
json_int_t bytes_left = kw_get_int(gobj, jn_report, "bytes_left", 0, KW_REQUIRED);
JSON_DECREF(jn_report)
```

---

(tr2_replica_sender_take)=
## `tr2_replica_sender_take()`

Takes a frame of the keeper.

```C
int tr2_replica_sender_take(tr2_replica_sender_t *sender, json_t *kw);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `sender` | `tr2_replica_sender_t *` | The sender, of [`tr2_open_replica_sender()`](#tr2_open_replica_sender). |
| `kw` | `json_t *` | The json of the frame. Not owned. |

**Returns**

`0`, or `-1`: the frame is not good, or the keeper refuses the replica. Then the sender failed.

**Example**

```C
if(tr2_replica_sender_take(priv->sender, kw) < 0) {
    close_sender_and_try_later(gobj);
}
```

---

(tr2_replica_sender_wait_ms)=
## `tr2_replica_sender_wait_ms()`

Says how long the sender waits yet for a round that explains a file that is not there.

```C
json_int_t tr2_replica_sender_wait_ms(tr2_replica_sender_t *sender);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `sender` | `tr2_replica_sender_t *` | The sender, of [`tr2_open_replica_sender()`](#tr2_open_replica_sender). |

**Returns**

Milliseconds until the sender has work by the time alone. `-1`: it has none.

**Example**

```C
json_int_t ms = tr2_replica_sender_wait_ms(priv->sender);
if(ms >= 0) {
    set_timeout(priv->timer, ms + 1);
}
```

---

(tr2_replica_sender_why)=
## `tr2_replica_sender_why()`

Says why the sender failed.

```C
const char *tr2_replica_sender_why(tr2_replica_sender_t *sender, BOOL *is_promoted);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `sender` | `tr2_replica_sender_t *` | The sender, of [`tr2_open_replica_sender()`](#tr2_open_replica_sender). |
| `is_promoted` | `BOOL *` | `TRUE`: the replica has the place of the store now, so its keeper takes no more rounds. |

**Returns**

The cause, of the sender. It is good until the next call.

**Example**

```C
BOOL is_promoted;
const char *why = tr2_replica_sender_why(priv->sender, &is_promoted);
```
