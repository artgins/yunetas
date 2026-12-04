# c_agent_file_content test

Tests how the agent reads a file whole for its `read-file` and `read-json`
commands, on the agent's own source (`yunos/c/yuno_agent/src/file_content.c`,
compiled into the test), against a maximum block of 1 MiB (`MEM_MAX_BLOCK` in
`main.c`).

Up to 7.28.9 the agent read at most the largest block a yuno can allocate and
cut the rest without saying so, and a `read()` that failed was taken for an
empty file.

## What it pins

1. A small file, and one of exactly the most that fits (its NUL is the last
   byte of the block), return whole.
2. A file a byte longer is refused, with the reason, not cut.
3. An empty file is an empty string.
4. A file whose size the kernel does not tell (`/proc/self/status`, size 0)
   is read whole all the same: the agent grows the block.
5. A directory and a file that does not exist are refused, with the reason.
6. A FIFO with no writer is refused at once, with the reason (*"it is not a
   regular file"*): only a regular file is read. Up to 7.33.0 the `open()`
   waited for a writer, and the agent with it. A child of the test opens the
   FIFO for writing after 3 s, so a read that waits fails the test (the
   content comes back empty, and late) and does not hang it.

## Run

```bash
ctest -R test_c_agent_file_content --output-on-failure --test-dir build
```
