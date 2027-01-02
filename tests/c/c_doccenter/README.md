# test_c_doccenter

The yuno `doccenter` as an installation has it, in namespaces of their own: the real
binary, the real agent that makes its keys, and git. The client (`client.mjs`)
is JavaScript. It makes the sources and it is the users that read.

The sources are a git repository (`team`) and a directory (`manual`). The third
source of the configuration has a bad id, and it is left out.

1. With no file of keys, `doccenter` ends by itself, and it keeps no document.
2. The agent makes the keys (`create-store-key`).
3. Three users get a password and a role each: one reads `team`, one reads
   `manual`, and one reads nothing. Each one sees only what is theirs. A source of
   another user has the answer of a source that does not exist. The
   store, the users and the configuration are closed to them.
4. A fourth reader comes while the yuno runs, and the session stays open. The reader gets one role
   more and loses another, and each change is in the next answer. `disable-user` and
   `delete-user` end the session. A user of `initial_load` is never deleted, but can be
   disabled.
5. A hidden file, an excluded one, a symbolic link, a binary and a big file are
   not served. Names with spaces, with letters that are not ASCII and with a backtick are.
   A name that is not UTF-8 is not served, and `skipped` says so.
6. A commit changes one document, adds one and deletes one. The event of the
   end of the read says it, only to who can read the source. The repository goes away, and the last
   documents continue to be served.
7. The yuno stops in the middle of a read and starts again with its default
   configuration. A local program with no password does not enter.
8. The repository goes away and the configuration changes. With one more pattern in
   `exclude`, the document that it excludes is not served, although no read ends
   well. With the same id and another repository, no document of the last
   repository is served.
9. The key of the store gets a second version, and the file of keys is then the
   old one. The yuno ends by itself and says why. It does the same with no
   `keys_file`, because the store is encrypted.
10. A read does not end: git waits for an object of the remote. The yuno stops, or the
   time of the read passes, or the yuno is killed. In the first two cases git ends at once and
   nothing is left in `/dev/shm`. After a kill, the next start removes what was
   left, also when its source is not in the configuration now and had a `memory_path` of its own.
11. A commit that has the same name two times is read, and the name is served once.

Then it looks for the text, the titles and the names of the documents in the
store, in the realm and in the logs. Nothing must be there, and nothing must be left
in `/dev/shm`. Both programs stop in order, and their memory is checked.

The test is skipped (77) with no git, with no Node.js of version 22 or later, and
where unprivileged namespaces are not allowed.

```bash
ctest -R test_c_doccenter --output-on-failure --test-dir build
```
