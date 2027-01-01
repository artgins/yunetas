# doccenter

Gives private documents to the people who can read them, in a browser. The
documents are in git repositories or in directories of the node, and
`doccenter` keeps a copy of them in an encrypted store. It is the model of a yuno with an
encrypted store: it encrypts by default, and with no keys it does not start.

How to install it, its configuration, its commands and the encryption step by
step: [`doccenter` in doc.yuneta.io](https://doc.yuneta.io/doccenter).

| File | What it has |
|---|---|
| `src/c_doccenter.c` | `C_DOCCENTER`: the store, the permissions and the commands |
| `src/c_document_source.c` | `C_DOCUMENT_SOURCE`: reads one source. One child for each source |
| `src/document_paths.c` | The patterns of `include` and `exclude` |
| `src/treedb_schema_doccenter.c` | The schema of the store |

The test is `tests/c/c_doccenter`. It runs this binary and the real agent in a sandbox:

```bash
ctest -R test_c_doccenter --output-on-failure --test-dir build
```

The SPA is `gui_doccenter`, in [`yunos/js`](../../js/).
