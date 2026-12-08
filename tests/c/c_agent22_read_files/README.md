# c_agent22_read_files test

Runs the real agent22 (`yunos/c/yuno_agent22/build/yuneta_agent22`) in the
sandbox of [`c_agent22_write_tty`](../c_agent22_write_tty/README.md), with
its control center (`control_center.py`). The test sends `list-directory`
and `read-file-chunk` (7.34.4). The Files workspace of `gui_agent` uses these
two commands to browse the disk of a node and to read its files. Their
permission is `read-files`.

The sandbox adds a tree of files in `/yuneta/files` to the one of
`c_agent22_write_tty`:

| Entry | What it is |
|-------|------------|
| `a.txt` | 6 bytes, `hello\n`, mode `0640` |
| `big.bin` | 9 MiB and 123 bytes of random bytes |
| `empty` | 0 bytes |
| `sub/` | a directory with one file |
| `link-to-a` | a link to `a.txt` |
| `broken` | a link to `/nonexistent` |
| `fifo` | a fifo, that nobody writes |
| `with space.txt` | a name with a space |
| `bad\377name` | a name that is not UTF-8 |

Four lines of `control_center.py` serve this test:

- `KW <command> -- <json>` sends the command with the json as its kw. A
  path with a space goes in the kw.
- `READFLOODFILE <n> <path>` sends `n` requests `read-file-chunk` of the
  file at once, and then does not read the link for 3 s. It prints how many
  were answered and how many were refused `busy`, and the memory of
  `agent22` before and at its peak.
- `READFLOODLIST <n> <path> <dir>` is `READFLOODFILE` with a
  `list-directory` of `<dir>` sent last, in the same burst. Its line ends
  with `, then list-directory busy` (or `answered`, or `other`).
- `FETCHFILE <path> <out>` takes a file as the Files workspace does:
  `read-file-chunk` with the default length, one request at a time, until
  `eof`.

## What it pins

1. `list-directory` of `/yuneta/files` gives the 9 entries, sorted by name,
   and `total` 9 and `truncated` false. Each entry has its type, size,
   mtime, mode, owner and group. A link has its `target`, and its
   `target_type`, which is `broken` when the link points to nothing. The
   name that is not UTF-8 comes as `bad?name`, with `name_not_utf8` true.
   `list-directory` of `sub/..` gives `/yuneta/files` as its `path` (the
   realpath). These are refused:
   - A file (`Not a directory`).
   - A relative path.
   - A path that is not there (`No such file or directory`).
2. `read-file-chunk` gives the bytes of `a.txt`, also through `link-to-a`.
   A read from offset 2 with length 3 gives `llo`, with `eof` false. The
   empty file gives 0 bytes and `eof` true. The path with a space, given in
   the kw, is read. These are refused:
   - The fifo, `/dev/null` and the directory, with *"is a fifo: only a
     regular file is read"* and the like. `agent22` does not open them for
     reading, so the fifo does not hold it.
   - The broken link.
   - Offset 7 of the file of 6 bytes, past the end.
   - Length 0.
3. `READFLOODFILE 24` of `big.bin`: 24 reads of 8 MiB at once, with the
   link not read. One to three are answered. The rest are refused `busy`,
   because the link holds an answer that the control center did not take.
   `agent22` grows less than 120 MB, and its log has one WARNING
   *"read-file-chunk refused (busy)"* for all of them. Then `FETCHFILE` of
   `big.bin` takes 2 chunks, the biggest 8 MiB (8388608 bytes), and the
   sha256 of the bytes is the sha256 of the file. Then `READFLOODLIST 8`
   sends 8 reads of `big.bin` and a `list-directory` of `/yuneta/files`
   last, in the same burst, with the link not read. The `list-directory`
   is refused `busy` (7.34.5). Up to 7.34.4 it was answered, however much
   the link held.
4. An operator whose role is `agent22-install-package` gets *"No permission
   to 'read-files'"* for both commands. An operator whose role grants
   `read-files` (the role `agent22-read-files` of the test) runs both.

The agent then ends in order (exit 0), with no *"system memory not free"*
and no ERROR in its log.

Run it by hand:

```bash
bash tests/c/c_agent22_read_files/run_test.sh yunos/c/yuno_agent22/build/yuneta_agent22
```

It takes about 50 s. It exits 77 (skipped) when the machine cannot run it,
and says why.
