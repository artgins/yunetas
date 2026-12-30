# c_yuno_gobj_commands test

Tests the commands of `C_YUNO` that work on one gobj (`c_yuno.c`).

- `test1`: `C_TEST_GOBJ_COMMANDS` asks its yuno for these commands:
  - `disable-gobj` of a volatil gobj, which is destroyed when it stops. The
    answer has the name of the gobj. Up to 7.44.5 the name was read of a gobj
    that was freed.
  - `reset-all-traces gobj=<name>`. It takes off the levels of the gclass, and
    the levels that the yuno saves say so. Up to 7.44.5 the saved levels came
    back at the next start.
  - `remove-persistent-attrs` of a gobj that is not a service. It answers `-1`
    with a WARNING. Up to 7.44.5 it answered `0` and left a file with an empty
    dict.
  - `view-gobj` of the yuno by its full name. The test also asks
    `gobj_find_gobj()` and `gobj_search_path()` for the yuno, for a child with
    the name of its parent, and for a gobj that is not there. Up to 7.44.5 the
    yuno was found only as `__yuno__`.

  The test also writes the traces that the yuno finds saved at its start, with
  a number where the name of a level goes. The yuno leaves them out, with an
  ERROR for each. Up to 7.44.5 the number turned on all the traces of its
  gclass, and the first global one.

## Run

```bash
ctest -R c_yuno_gobj_commands --output-on-failure --test-dir build
```
