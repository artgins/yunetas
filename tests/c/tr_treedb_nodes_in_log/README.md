# test_tr_treedb_nodes_in_log

The log is not encrypted. An ERROR of a treedb or of a msg2db does not show the
record that caused it when its store encrypts: it says only the topic and the
`id` (`tranger2_trace_record()`). In a store with no encryption it shows the
record, because a developer needs it.

The same faults go through a plain store and through one with keys:

| Fault | Plain store | Encrypted store |
|---|---|---|
| a node with no `id` | shown | hidden |
| a node that is not a pure node (`treedb_save_node()`) | shown | hidden |
| a node with no metadata, that does not say its topic | shown | hidden |
| an autolink with no fkey (*"fkey empty"*) | only the id | only the id |
| a node linked with itself | only the id | only the id |
| a message with no `id` | shown | hidden |
| a message with no `pkey2` | shown | hidden |
| the close of a msg2db that is not open | only the name | only the name |
| a message of the disk with no `pkey2`, at the load | shown | hidden |

Then the store opens a treedb with an `e2e` column, and it changes two of them:

| Fault | Plain store | Encrypted store |
|---|---|---|
| a node of the topic with the `e2e` column, with no `id` | hidden | hidden |
| a node with no metadata | hidden | hidden |
| a node of another topic with no `id` | shown | hidden |

Each record has a mark in one of its columns. A log handler with all the levels
says if the mark came to the log, and if the log said that the record is
hidden. Before the change, each fault but the ones of the `e2e` column showed
the mark in the encrypted store.

```bash
ctest -R test_tr_treedb_nodes_in_log --output-on-failure --test-dir build
```
