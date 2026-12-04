# tr_treedb_rowid test

Tests the id a topic hands out when its `id` column carries the `rowid` flag
and the create sends no `id`.

That id used to be `tranger2_topic_size() + 1`, and `tranger2_topic_size()`
sums the records of every key. So deleting a node lowered the total and
the next id landed on one that already existed. Every update raised it and the
ids skipped. Two real consequences:

- `__snaps__` is a `rowid` topic. Shoot two snaps, delete the row of the
  first (the documented way to release the assets a snap holds), shoot again:
  the new snap asked for the id of the second, the create was refused as
  *"Node already exists"*, and `treedb_shoot_snap()` logged it as critical,
  which exits a yuno whose tranger runs with `exit_on_error`.
- A topic with `pkey2s` (the agent's `yunos`) does not refuse an existing id
  with a DIFFERENT secondary key: it adds an instance. A new node whose id
  collided became an instance of an unrelated one.

The id is now one past every id the topic ever handed out, kept in the topic's
`topic_var.json` as `last_rowid_id`, and never reused: a snap's id rides the
records it tagged as `user_flag`, so a new snap with a deleted snap's id can
inherit them.

The test checks, on a topic declared like this:

```c
'id': {
    'header': 'Id',
    'fillspace': 10,
    'type': 'string',
    'flag': ['persistent', 'required', 'rowid']
}
```

1. Ids are handed out in sequence, and an update does not move the sequence.
2. After a node is deleted, the next create gets a fresh id and does not
   become an instance of another node.
3. The id of the deleted last node is not handed out again.
4. The counter survives a close and reopen, even when the node that held the
   highest id was deleted before the close.
5. The counter survives a `topic_version` change across a RESTART of the
   tranger. The change re-creates `topic_var.json` from the schema, and the
   counter lived there. In the same process the topic stays open in the
   tranger and keeps it in memory, so the loss shows only with a new tranger,
   which is what a yuno restart is. Re-seeded from the ids alive, the next
   create handed out the deleted highest id again (`4`, the id `d` had).
6. The same for `__snaps__`: delete a snap row, shoot again, reload, shoot
   again.
7. A store with no counter yet (`last_rowid_id` 0) and a snap ACTIVE: a node
   created after the shot is on disk and not in the snap-filtered index. The
   seed read that index and handed out the node's own id. It reads the keys
   of the topic (tranger2's cache) now, so the create gets the next one.
8. Ids written by hand between two creates. The keys of the topic are not
   scanned at every create: the last id handed out is kept in memory
   (`rowid_mark` of the open topic, with the count of its keys), and a node created with an id its
   caller chose makes the next create scan again, as any change in the count
   of keys does. A numeric id alive and past the counter is stepped over,
   also when a delete left the topic with as many keys as before, and also
   when the key was written behind the treedb (`tranger2_append_record()`);
   one created and deleted before the next create is not; one below the
   counter moves nothing; and a `topic_var` written with a lower
   `last_rowid_id` while the topic is open hands out no id again.
