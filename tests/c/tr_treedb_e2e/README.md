# test_tr_treedb_e2e

The column flag `e2e` of a treedb: a value that only its end user reads
(`kernel/c/timeranger2/DESIGN-encryption-at-rest.md` §16). The client encrypts
it and the treedb keeps the text, `e2e:1:<key id>:<nonce>:<ciphertext>`. The
server has no key: it checks the shape of the value and what the column can
be.

1. A schema with an `e2e` column that is a plain string opens. A node is
   created with an encrypted value, and another with none. The value is kept
   as it is, after an update with another encrypted value and after the
   treedb is closed and opened again.
2. A plain value is refused, at the create and at the update, with *"Value
   of an 'e2e' column is not encrypted by the client..."*. So are a plain
   text before or after an encrypted value, or in the place of its key id or
   of its ciphertext. So are a nonce of another length, a key id of 65
   characters, a ciphertext shorter than its tag, a value of another version
   and a value that is not a string. The refused node is not in the treedb,
   and a refused update leaves the value as it was. No file of the store has
   the refused texts.
3. A topic whose `e2e` column is an integer, an `enum`, a `time`, an `fkey`,
   a `hook`, a `file`, a `now`, a `rowid`, a `template` or an `inherit`, or
   has a `default`, is refused and not made. So is a topic whose `id` is
   `e2e`. The cause is said (*"An 'e2e' column is a plain string that the
   engine never reads"*).

4. A topic that names its `e2e` column in its `pkey2s` is refused and not
   made (*"Topic refused: its tkey or a pkey2 is an 'e2e' column"*): the
   engine reads a secondary key, and the client writes another text at each
   update. So is a topic that names it in its `tkey`. The same topic with
   another column as its `pkey2s` opens.

5. The flag put on a column that has plain values: they stay in clear until
   the client writes them encrypted. Each open of the treedb says with one
   WARNING how many nodes have one (*"An 'e2e' column has values in
   clear..."*), and nothing when there is none.

The values of the test are the ones of `tests/e2e.test.js` of gobj-js: the
two sides must take and refuse the same shapes.

```bash
ctest -R test_tr_treedb_e2e --output-on-failure --test-dir build
```
