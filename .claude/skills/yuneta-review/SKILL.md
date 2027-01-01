---
name: yuneta-review
description: "How to review the code of the Yuneta SDK by reading it: the order of the work, what to look for, when a finding counts, how to write it, and the rounds of review and answer. Load it BEFORE you review a range of commits of yunetas, gobj-js, gobj-ui, yunos-js or the CLI, and before you answer a review."
---

# Review the SDK by reading

The reviewer reads and reports. The owner of the SDK reproduces each finding
with a test, corrects it and answers. Load `yuneta-team` too.

The reviewer does not change the code, does not compile it and does not run
the tests. It writes only in the private repository of the team
(`yuneta-team`, see the skill of the same name): one file for each round,
`revisiones/rondas/<number>.md`. The SDK repository is public. A finding about security
never goes there, in a commit, an issue or a pull request.

## Before you read the code

1. Run `git pull --recurse-submodules` in the SDK, and make sure that the head
   is the commit of the task.
2. Read `CLAUDE.md`. Its rules marked as critical are also what you look for.
3. Read `revisiones/README.md` of the repository of the team: the rules, what
   was decided, and the list of what is true but not useful.
4. Read section 1 of `TODO.md`, the known defects, and `DECISIONS.md`, the
   accepted limits and the ideas that were discarded. None of them is a
   finding.
5. Read the `DESIGN-*.md` file of the part that you review. The code must do
   what it says. A difference between the two is a finding.

## How to read

- Read the full function and its callers, not only the changed lines. The
  defect is often in a caller that did not change.
- Follow each external value from the read to the use. Its origin is a peer, a file on the disk, a command, or a configuration.
- Follow each error path to its end: what stays open, what stays half written,
  what the caller believes.
- For code with files, stop the process in your mind between each two writes.
  Then start it again and read what the start does with that state.
- Do not believe a comment, a test or a commit message. Read the code that
  they describe.
- Read the tests of the range too. Ask which defect each one can see, and
  which one it lets pass.

## What to look for

Order the work by what a defect costs:

1. Data that is lost or wrong: an append, a purge, a copy, a replica, a
   restore. Also what is deleted, and what proves that it can be deleted.
2. What a peer can do: a crash, a permission that nobody asks, memory or
   descriptors with no limit, a path that leaves its directory, a secret in a
   log or in an answer.
3. Memory: `kw_incref()` with `json_decref()`, a `kw_get_dict()` with a
   borrowed default, a gbuffer released two times, a gobj used after its
   destroy, `malloc()` in place of `gbmem_malloc()`.
4. The event loop: a call that blocks, a stop or a destroy of the publisher
   inside its own publication, an event that a state does not declare.
5. An error with no log, or an ERROR with a stack for bad bytes of a peer.
6. A key taken from data and read as a path. A backtick in it splits the path.
7. Compatibility: a node with the previous version on the other side, a store
   written by the previous version, a command that changed what it does.
8. A document that says something that the code does not do.

Performance goes in its own section. Say what the operation costs today, how
many times it runs, and what the change gains. Separate the path of each
message from what runs one time for each command.

## When a finding counts

A finding counts when it is true and useful. The user decided the rule: a
change with much code and less speed, for a very strange case with no security
risk, is not useful. A crash or a hole that a peer can cause is useful, also
when it is rare.

Give each finding its confidence:

- `certain`: you read the full path, from the input to the damage.
- `probable`: one step of the path is not read or not clear. Say which one.
- `question`: the code can be right, and you do not see why.

Do not leave out a finding because it is only probable. Do not write it as
certain either. When the code is right, a review with no findings is a good
answer.

## How to write a finding

```text
### V200.3 (high, certain) keeper: a purge can take the only good copy
File: yunos/c/example/src/c_example.c:412, purge_old_copies()
Input: two copies, the newest one damaged, and `keep_copies` 1.
What happens: the count includes the damaged copy, so the good one goes.
Why: count_copies() (line 377) does not read `damaged`.
Damage: no copy left to restore.
Proposed: count only the good copies.
```

The severity is `high` for lost data, or for a crash or a hole that a peer can
cause. It is `medium` for a wrong result in normal use. It is `low` for the
rest. Write one finding for one cause. If the cause is in several places, list
the places.

## The rounds

1. Yuneta Dev asks for a review, V and its number, with the range and the
   parts in order.
2. The reviewer writes that review in the file of the round, and commits and
   pushes it. Then it sends a short message: how many findings of each
   severity, and what it did not read.
3. Yuneta Dev reproduces each finding, corrects the useful ones, and answers
   in the same file with R and the same number: the commit of each correction, and the reason
   for each finding that it refuses.
4. The next review reads the corrections first. New code brings new defects.
5. The cycle ends with a review that has no findings. The full release comes
   after it.

Push the findings when a part is finished. Do not wait for the full range.

Yuneta Dev wrote much of the code that you read, so it cannot be the only
judge. If it refuses a finding about security or lost data, read its reason
and answer one time. If you still do not agree, tell the user.
