# tr_treedb_replica test

A treedb opened over a tranger that is not the master (a replica) follows its
master. The test opens a master and a replica of one store in one process. After
each write of the master, the loop runs until the memory of both is the same:
the nodes, their columns and rowids, both halves of each link, and the instances
of the `pkey2` index.

The header of `test_tr_treedb_replica.c` lists the steps. After the steps with
names, a generator with a fixed seed makes 1500 writes. To try other writes,
change `s_seed` and `RANDOM_WRITES`.

The test also applies the events of the replica (`EV_TREEDB_NODE_CREATED`,
`LINKED` and the rest) to a second copy. That copy must say the same as the
memory of the replica.

## Run

```bash
ctest -R test_tr_treedb_replica --output-on-failure --test-dir build
```
