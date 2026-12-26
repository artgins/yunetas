# tr2_journal

The journal of a store (7.42.0+): which files changed, and from which size to which size, in
rounds. A round ends between two events of the yuno, so its end is one instant of the
whole store. The journal has no data. A program that has the journal and the files of the store
can make a second store that is the first one at the end of any round.

A yuno sets [`journal_directory`](#c-tranger-journal-directory) of `C_TRANGER` and does not call
these functions. You need them only in a program with no `C_TRANGER`.

The files of a journal are in `<journal_directory>/<database>/<epoch>/`:

| File | Content |
|---|---|
| `epoch.json` | The store and the SDK of the epoch, and the rounds of its list of files |
| `files.jsonl` | The list of all the files of the store, the base of the epoch |
| `000001.rounds`, ... | The rounds, one json for each line |

An epoch is a list of files and the rounds that follow it. A new one begins when the journal is
opened, and when the rounds take more than `max_bytes`. The format is in
`kernel/c/timeranger2/DESIGN-live-replica.md` §4.

The functions are in `tr2_journal.h` of `kernel/c/timeranger2/src/`.

(tranger2_close_journal)=
## `tranger2_close_journal()`

Writes the last round, and closes the journal. Its files stay.

```C
void tranger2_close_journal(tranger2_journal_t *journal);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `journal` | `tranger2_journal_t *` | The journal, of [`tranger2_open_journal()`](#tranger2_open_journal). `NULL`: nothing is done. |

**Returns**

Nothing.

**Notes**

Close the journal before [`tranger2_shutdown()`](#tranger2_shutdown). A journal whose store is closed
first fails, and its last round is not written.

**Example**

```C
tranger2_close_journal(journal);
tranger2_shutdown(tranger);
```

---

(tranger2_journal_has_work)=
## `tranger2_journal_has_work()`

Says if the list of the files of the store is on its way.

```C
BOOL tranger2_journal_has_work(const tranger2_journal_t *journal);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `journal` | `const tranger2_journal_t *` | The journal, of [`tranger2_open_journal()`](#tranger2_open_journal). |

**Returns**

`TRUE` when [`tranger2_journal_step()`](#tranger2_journal_step) has work to do.

**Example**

```C
if(tranger2_journal_has_work(journal)) {
    set_timeout0(priv->gobj_timer, 5);
}
```

---

(tranger2_journal_report)=
## `tranger2_journal_report()`

Says how the journal goes.

```C
json_t *tranger2_journal_report(tranger2_journal_t *journal);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `journal` | `tranger2_journal_t *` | The journal, of [`tranger2_open_journal()`](#tranger2_open_journal). |

**Returns**

A json, yours:

| Field | Description |
|---|---|
| `epoch` | The number of the epoch. The one of a later epoch is higher. |
| `round`, `t` | The last round, and its instant in milliseconds since 1970. |
| `base_round` | The round where the list of the files was whole. `-1`: it is not whole yet. |
| `files`, `bytes` | The files of the list, and the sum of their sizes. |
| `rounds_bytes` | What the rounds of the epoch take in the disk. |
| `round_files`, `round_us` | The files of the last round, and the microseconds that it took. |
| `failed`, `comment` | If the journal failed, and the cause. |

**Example**

```C
json_t *jn_report = tranger2_journal_report(journal);
gobj_trace_json(gobj, jn_report, "the journal");
JSON_DECREF(jn_report)
```

---

(tranger2_journal_round)=
## `tranger2_journal_round()`

Ends a round: it writes in the journal what the store wrote since the last one.

```C
int tranger2_journal_round(tranger2_journal_t *journal);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `journal` | `tranger2_journal_t *` | The journal, of [`tranger2_open_journal()`](#tranger2_open_journal). |

**Returns**

`1` when a round was written, `0` when the store wrote nothing, and `-1` when the journal
failed. The failure is logged one time. A journal that failed is over: close it, and open another
one later.

A journal fails when its disk is full, for example. It fails too when the store has something that is neither
a file nor a directory, for example a symbolic link: a replica does not get what is behind it.

**Notes**

- The round goes in one go. With 1000 files it takes 2 or 3 milliseconds, and with 10,000 files
  it takes 30 to 45.
- It closes the files that the store has open to write. The next append of each key opens them again.
- A round can begin a new epoch, so call [`tranger2_journal_step()`](#tranger2_journal_step) after it.

**Example**

```C
if(tranger2_journal_round(journal) < 0) {
    tranger2_close_journal(journal);    // Error already logged
    journal = NULL;
}
```

---

(tranger2_journal_step)=
## `tranger2_journal_step()`

Does a slice of the list of the files of the store, the base of the epoch.

```C
int tranger2_journal_step(
    tranger2_journal_t *journal,
    int                max_ms
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `journal` | `tranger2_journal_t *` | The journal, of [`tranger2_open_journal()`](#tranger2_open_journal). |
| `max_ms` | `int` | The milliseconds of the slice. `0`: to the end. |

**Returns**

`1` when there is more to do, `0` when there is nothing to do, and `-1` when the journal failed.

**Notes**

The store works between two slices, and the rounds go on. If a topic or a key is renamed
meanwhile, the list begins again.

**Example**

```C
int ret = tranger2_journal_step(journal, 5);
if(ret > 0) {
    set_timeout0(priv->gobj_timer, 5);  // let the yuno work, and go on
}
```

---

(tranger2_open_journal)=
## `tranger2_open_journal()`

Begins the journal of a store. **Master-only.** It begins a new epoch in
`<journal_directory>/<database>/`, and removes the ones of before.

```C
typedef void (*tranger2_journal_changed_t)(void *user_data);

tranger2_journal_t *tranger2_open_journal(
    json_t      *tranger,
    const char  *journal_directory,
    json_int_t  max_bytes,
    tranger2_journal_changed_t changed,
    void        *user_data
);
```

**Parameters**

| Key | Type | Description |
|---|---|---|
| `tranger` | `json_t *` | The TimeRanger database. It must be the master. |
| `journal_directory` | `const char *` | An absolute path that exists. It must not be inside the store, or hold it. The directory of the database is of the first store that has its journal there. |
| `max_bytes` | `json_int_t` | The size of the rounds of an epoch. With more, another epoch begins, and the one before it is removed at the next time. Give 1 MB or more: each epoch lists all the files of the store. |
| `changed` | `tranger2_journal_changed_t` | Called at the first write after a round. It can be `NULL`. |
| `user_data` | `void *` | The parameter of `changed`. |

**Returns**

The journal, or `NULL` (logged) when it is refused: not the master, a store that has a journal
already, a store that has its journal in that directory, or a `journal_directory` that is not good.

**Notes**

`changed` is called from inside the write, before the write ends. Do not call the store or the
journal there. Set a timer, and call [`tranger2_journal_round()`](#tranger2_journal_round) when it ends.

**Example**

```C
/*
 *  A program with no event loop
 */
tranger2_journal_t *journal = tranger2_open_journal(
    tranger, "/yuneta/store/journals", 256*1024*1024, NULL, NULL
);
if(journal) {
    tranger2_journal_step(journal, 0);      // the list of the files
    /* ... appends ... */
    tranger2_journal_round(journal);        // they are in the journal
    tranger2_close_journal(journal);
}
```
