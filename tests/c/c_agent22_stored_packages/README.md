# c_agent22_stored_packages test

Runs the real agent22 (`yunos/c/yuno_agent22/build/yuneta_agent22`) in the
sandbox of [`c_agent22_install_package`](../c_agent22_install_package/README.md),
with its control center (`control_center.py`). It sends the commands of the
store of packages: `upload-package`, `list-stored-packages` and
`install-stored-package`.

The sandbox adds these items to the one of `c_agent22_install_package`:

- Stubs of the package tools that `agent22` asks for versions: `dpkg-deb`
  and `dpkg-query`, or `rpm` on a node of `.rpm`.
- Small packages: files whose first line is `Version: <version>`.
- `/yuneta/installed-version`: the version that the stubs say is installed.
- Two operators, linked to the roles `agent22-install-package` and
  `agent22-upload-packages`. The control center signs their assertions
  (lines `AS <user> <command>`).

The line `PUSH <file> <name> <chunk>` of the control center uploads a file
with `upload-package`, one chunk a request, as a deploy center does.

## What it pins

1. The store is empty at first. A package uploaded in 3 chunks is stored
   with its `.sha256`, and no upload file is left. The same package again is
   `already_stored`, in one request.
2. After an upload, the store keeps the package uploaded and the package of
   the version installed. It removes the others: with 7.34.18 installed,
   7.34.19 and then 7.34.20 uploaded, 7.34.19 is removed.
   `list-stored-packages` gives 7.34.20 and then 7.34.18, with their
   versions, and says which one is installed. The newest is the first also
   when the two files are of the same second.
3. Each refusal of `upload-package` has its reason in `data.reason`:
   `bad-file`, `bad-size`, `bad-sha256`, `no-upload`, `bad-offset` (with
   `expected_offset`), `other-upload`, `bad-chunk` (not base64, or more
   bytes than are left) and `sha256-mismatch`. A refused or dropped upload
   leaves no file in the store.
4. `upload-package` and `list-stored-packages` need the permission
   `upload-packages`. `install-stored-package` needs `install-package`.
5. `install-stored-package` refuses a sha256 that is not the one of the
   store (`sha256-mismatch`), a package that is not in the store
   (`not-stored`) and a path (`bad-file`). With the right values, `agent22`
   writes only `file` and `sha256` in `/yuneta/agent/install-package`. The
   root program takes the file into its state, with no URL, and starts the
   unit. An `install-package` after it leaves only `url` and `sha256`. On a
   node that builds from source, `install-stored-package` is refused
   (`source-node`), and `upload-package` still works.

Run it by hand:

```bash
bash tests/c/c_agent22_stored_packages/run_test.sh yunos/c/yuno_agent22/build/yuneta_agent22
```

It exits 77 (skipped) when the machine cannot run it, and says why.
