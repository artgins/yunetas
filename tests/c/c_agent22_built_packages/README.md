# c_agent22_built_packages test

Runs the real agent22 (`yunos/c/yuno_agent22/build/yuneta_agent22`) in the
sandbox of [`c_agent22_write_tty`](../c_agent22_write_tty/README.md), with
its control center (`control_center.py`). The test sends
`list-built-packages` and `read-built-package`. A deploy center uses these
two commands to take the packages that `yunetas package` made on a node that
builds from source.

The sandbox adds these items to the one of `c_agent22_write_tty`:

- `/yuneta/development/yunetas` holds `kernel/` and `.git`, so the node
  builds from source.
- An `/etc/os-release` of the test: `ID=testos`, `VERSION_ID="1.0"`. The
  target of the node is `testos-1.0`.
- Packages in `packages/deb/dist` and `packages/rpm/dist`:

| File | What it is | Listed |
|------|------------|--------|
| `yuneta-agent-7.32.9-1-amd64-testos-1.0.deb` | 9 MiB and 123 bytes, the newest, with its `.sha256` | yes, first |
| `yuneta-agent-7.32.8-1-amd64-testos-1.0.deb` | 1000 bytes of `seq 1 400`, with its `.sha256` | yes, second |
| `yuneta-agent-7.32.9-1.el9.x86_64-testos-1.0.rpm` | in `packages/rpm/dist`, the oldest, with its `.sha256` | yes, third |
| `yuneta-agent-7.32.9-1-amd64.deb` | the name that the builder gives, no `.sha256` | no |
| `yuneta-agent-7.32.9-1-amd64-otheros-2.deb` | another target, with its `.sha256` | no |
| `yuneta-agent-7.32.7-1-amd64-testos-1.0.deb` | a link to `/etc/passwd`, with a `.sha256` | no |
| `yuneta-agent-7.32.6-1-amd64-testos-1.0.deb` | its `.sha256` names another file | no |

The line `FETCH <file> <out>` of `control_center.py` takes a package as a
deploy center does: `read-built-package` with the default length, one
request at a time, until `eof`. Each chunk must start where the last one
ended, and must give the size, mtime and sha256 of the first chunk. The line
`DATA <command>` also prints the data of the answer. The line `READFLOOD <n>
<file>` sends `n` requests `read-built-package` of the file at once, and
then does not read the link for 3 s. It prints how many were answered and
how many were refused `busy`, and the memory of `agent22` before and at its
peak.

## What it pins

1. `list-built-packages` lists the three packages of the target, newest
   first, with their size and the sha256 of their `.sha256`. Its comment
   says `3 package(s) of testos-1.0` and that other files are there.
2. `FETCH` of the package of 9 MiB takes 2 chunks, the biggest 8 MiB
   (8388608 bytes). The sha256 of the bytes is the sha256 of the file.
   Before it, `READFLOOD 24` of that package: 24 reads of 8 MiB at once,
   with the link not read. One to three are answered (what the sockets
   take). The rest are refused `busy`, because the link holds an answer
   that the control center did not take. `agent22` grows less than 120 MB,
   and its log has one WARNING *"read-built-package refused (busy)"* for
   all of them. Up to 7.32.13 the 24 reads were answered, and `agent22`
   grew from 11 to 307 MB.
3. A read from offset 10 with length 20 gives bytes 10 to 29 of the file,
   with `eof` false. A read at offset 1000 of the file of 1000 bytes gives 0
   bytes and `eof` true. These reads are refused:
   - Offset 1001, past the end.
   - Length 8388609, and length 0.
   - `../../../../../etc/passwd`, and the full path of a package.
   - The link, the name of the builder, the other target, the `.sha256`
     that names another file, and a package that is not there.
4. An operator whose role is `agent22-install-package` gets *"No permission
   to 'read-built-packages'"* for both commands. An operator whose role is
   `agent22-read-built-packages` runs both.
5. After `rm -rf kernel/`, the node runs from a package, and both commands
   are refused with *"this node runs from a package"*.

The agent then ends in order (exit 0), with no *"system memory not free"*
and no ERROR in its log.

Run it by hand:

```bash
bash tests/c/c_agent22_built_packages/run_test.sh yunos/c/yuno_agent22/build/yuneta_agent22
```

It takes about 40 s. It exits 77 (skipped) when the machine cannot run it,
and says why.
