# test_key_copies

The records of the safe copies of the files of keys (`yunos/c/yuno_agent/src/key_copies.c`), with no agent and no control center.
[`c_agent_key_copies`](../c_agent_key_copies/README.md) has the whole way, with the real programs.

## What it pins

1. One copy is on its way at a time. An answer whose `result` is not an integer is a refusal, with its cause and one WARNING.
2. An answer that comes after its time is as good as one that comes in its time. An answer when no copy went is not taken.
3. A copy is of the holder only when it was wrapped for the key that the holder has now. If the holder changes its key while a copy is on
   its way, the copy is noted for the old key, it is not safe, and the next one goes for the new key.
4. If a person deletes the holder while a copy is on its way, the answer notes that this node has the keys.
5. After a new session with the control center nothing is on its way, and an answer of the session before is not taken. The fingerprint of
   a holder in capitals is the same fingerprint.
6. If the keys are deleted while their copy is on its way, their record stays until the answer: the holder can have them.
   Keys that are made again with the name of deleted ones, and whose file is then lost, are lost and not deleted: nobody must delete their copies.
7. A copy is safe for three days after its holder confirmed it, and it is asked for after one day. A time that is to come does not count.
8. A file with a name that no command takes, or that is not UTF-8, is said once in the log, and each time in the status. A directory of
   groups with a bad name is said once, with its count of files.
9. When a directory cannot be read, the keys stay as they were, no copy goes, and the log says it once until it is read again. The same with a
   directory that gives its names and does not let anybody look at its files (`r` with no `x`). This last part does not run as root, and the test says it.
   With one file that cannot be read (a link that goes nowhere, a file with no permission), only its copy waits. The copies of the others go.
10. A file that does not load is counted apart: nobody can make a copy of it.
11. Who names a file of keys: a path with `//`, with `..`, through a link to the directory or to the file is the same file. An attribute with
    another name counts when its path is in the directory. Only `keys_file`, `groups_keys_dir` and `persistent_attrs_keys_file` are said when they are out of it.
12. The stores that a yuno said, when the directory of keys is not there yet. A store that is not open needs no keys. The file of keys of the
    secrets that the yuno saves counts too.
13. In the holder, a delete that cannot delete every copy says how many it deleted and how many it did not. This does not run as root, and the test says it. A copy that does not open is a WARNING and not an ERROR: another node sent it.
14. A file that was deleted and is there again, but cannot be read, is not a deleted one: nobody must delete its copies. A file that changed and cannot
    be read is not `safe` with the copy of before, also after more looks that fail and after a start of the agent. Who confirms a copy of
    all the groups gets the count of the files that were not noted. A fingerprint that a person writes in capitals is the same one.
15. The keys are in a disk that is mounted after the agent starts, through a link higher up in the path or on the directory of the keys. What a
    person said of the copies is there when the disk comes, and the files are not files deleted while it is away. The same when the directory
    of the records cannot be read at the start (not as root, and the test says it).
16. The disk is mounted on a directory of the keys that has old records of the same keys. What counts is what the disk says, at the start of
    the agent and when the disk is mounted again, and the log says it each time. A record that cannot be read is not made again, and `to_do`
    names it. What a person says and cannot be saved is not noted, and the person can say it again. A file that a command deletes while its
    record cannot be read is said as deleted, and not as lost, when the record is read (these not as root, and the test says it).
17. The disk is mounted between two looks, while a copy goes to a holder. Neither the answer of the holder nor what a person says is written over
    the records of the disk before they are read. A command that deletes a file of keys of the directory under the disk says nothing of the file
    of the disk with the same name.

## Run

```bash
ctest -R '^test_key_copies$' --output-on-failure --test-dir build
build/tests/c/key_copies/test_key_copies 30000   # tests nothing: the time of a look at 30000 files of the keys of groups
```

The second command, in a development machine: 2.4 seconds for the first look, that reads every file, 0.2 seconds for each look after it,
and 93 MB of memory.
