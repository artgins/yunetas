# c_treedb_literal_wins test

Tests what `C_TREEDB` does when a dynamic-schema treedb (`impose_c_schema`
off) opens with a schema from C (the literal) that is newer than the schema
file in use. The rule is the user's decision of 2026-09-23:

- A literal whose `schema_version` is higher than the file in use (or
  with no file) wins whole. It replaces the whole file, `__system__` is
  projected from it whole, and a topic it does not declare disappears from
  both.
- The operator work that this discards is reported: one WARNING *"Schema
  from C withdrew work on the schema at open"* that names the treedb and the
  topics, and `withdrawn_at_open` in `treedbs` and `saved-schema`, per topic
  `applied` (an apply that never ran), `in_use` (an apply that ran),
  `saved` or `unsaved`.
- A literal that is not higher is not installed: the file runs, and
  `__system__` keeps what it holds.

## Groups of scenarios

The scenarios are in seven groups. ctest runs each group as a test of its
own, in a store of its own (`~/tests_yuneta/c_treedb_literal_wins_<group>`),
so `ctest -j` runs them at the same time. In one binary, the whole run took
~215 s and was the floor of a parallel suite. The seven run at once in ~34 s
on 8 cores, and none takes more than ~30 s alone (`o4xa`: 18 s, measured
2026-10-05).

| Group | ctest name | Scenarios |
|---|---|---|
| `early` | `test_c_treedb_literal_wins/early` | `run_tests()`: RM to MV/NP, whose log is compared line by line, then CR |
| `late1` | `test_c_treedb_literal_wins/late1` | The late scenarios before DC (LM to DTK and the legacy moves) |
| `late2` | `test_c_treedb_literal_wins/late2` | The late scenarios after O4C/O4A/O4X (FP, OL and the scenarios after them) |
| `dcd` | `test_c_treedb_literal_wins/dcd` | DC with drafts (`tw_dcd_*`, 76 sequences) |
| `dcn` | `test_c_treedb_literal_wins/dcn` | DC without drafts (`tw_dcn_*`, 23 sequences) |
| `o4` | `test_c_treedb_literal_wins/o4` | O4C, O4A, and O4X of the literal that changes (`tw_o4cr_*`) |
| `o4xa` | `test_c_treedb_literal_wins/o4xa` | O4X of the literal that adds (`tw_o4ar_<n>_<k>`) |

Select a group with `--group=<name>`. With no `--group` (or `--group=all`),
the binary runs every scenario, as one test:

```bash
ctest -R '^test_c_treedb_literal_wins/dcd$' --output-on-failure --test-dir build
build/tests/c/c_treedb_literal_wins/test_c_treedb_literal_wins --group=o4
```

`main.c` takes `--group` out of argv and gives it to the yuno as its json
config (`{"global": {"C_TEST_LITERAL_WINS.group": "<name>"}}`), the attribute
`group` of `C_TEST_LITERAL_WINS`. `main.c` also picks the expected log from
it: the start up and the end for every group, and the scenarios of
`run_tests()` only for `early` and `all`. A late scenario names its group in
the table `late_scenarios`, so a new scenario goes in the group where it is
added.

Each step of the test runs ONE scenario, or ONE iteration of a sweep (CR, DC,
O4C/O4A/O4X, FP), and the steps are 10 ms apart (`C_TIMER0`). Between two
steps the loop runs, and completes what the step closed: the watcher of a
treedb that closes is stopped with a cancel, and its inotify instance is
released only when the loop sees that cancel complete. A group that ran a
whole sweep in one step held up to ~1900 inotify instances, and the groups
running at once under `ctest -j` reached the per-user limit (4096), shared
with every other test and every yuno of the user: on a node, tests that
open a watcher failed with *"inotify_init1() FAILED"*. With one iteration per
step the largest group holds ~290, and the whole suite peaks at ~700. Write a
new sweep the same way: one iteration per call, `repeat_step` until it is
done (see `sweep_n`).

## Scenarios

Each scenario opens its own treedb. At the end, it checks that the three
places of the schema agree: what the store RUNS (the open topics, their
`topic_version` and columns), the schema FILE in use, and `__system__`
(`saved-schema` answers no draft that differs from the file).

| Scenario | Treedb | What it checks |
|---|---|---|
| RM | `tw_rm` | The literal removes a parent topic and the fkey to it. The treedb opens, twice. The parent is gone from the file, from what runs and from `__system__`. |
| TIE+HOOK | `tw_tie` | An apply of `users` (topic_version 2) is not opened yet. The literal gives `users` 2 with a new fkey, and adds a parent `groups` that hooks it. The literal runs. The apply is reported as `applied`. |
| EQ | `tw_eq` | The same, with a new plain column: a record that uses it is accepted. A second open with the same literal reports nothing. |
| SAVED | `tw_saved` | A saved draft of `users` and an unsaved draft of `departments` are both withdrawn and reported, with the withdrawn saved schema. |
| OLD | `tw_old` | A literal equal to the file (other content) and one older than it are not installed. The unopened apply runs at that open. |
| REN | `tw_ren` | A topic is renamed, with its hook and fkey. The old topic is gone. |
| NR | `tw_nr` | A topic is changed without a higher `topic_version`. The file and `__system__` show the literal. The store keeps its own columns, and a warning says so. |
| IMP | `tw_imp` | With `impose_c_schema` forced by the code, a newer literal also re-makes `__system__` whole. |
| GONE | `tw_l2` | A topic whose store directory is gone is not reported as `applied`. An apply is recorded when it is made (`saved_schemas/<treedb>.applied.json`), not guessed from a missing `topic_var.json`. |
| SNAP | `tw_snap` | A snapshot of `__system__` holds the topic the literal removes. The projection is unfinished and says so: warning, `c_schema_version` 0, `unfinished_projection`, `save-schema` refused, retried at every open. Once the snapshot is deleted, the next open completes it. |
| TWICE | `tw_twice` | A second `open-treedb` of a treedb that is open is refused as "already open" before anything is reconciled: `__system__`, the saved schema and the file stay as they were. |
| RAN | `tw_ran` | An apply that ran (an open read it), then a newer literal: the running dynamic `users` is reported as `in_use`. `departments`, changed only by the developer, is not reported. |
| SEED | `tw_seed` | After `delete-treedb`, a projection seeded from a dynamic file has `c_schema_version` 0, and the tie with a literal of the same number is said at every open. |
| LOCK | `tw_lock` | The store of the treedb is locked (as by another process): it opens as a replica and `__system__` is not reconciled. When the lock is free, the literal is installed and projected. |
| REC | `tw_rec` | The record of an apply cannot be written: the apply is refused and the file in use does not change. |
| UNF | `tw_m1` | A projection is unfinished (a snapshot holds `departments`). `saved-schema` does not show the leftover as a draft. The operator adds a column to `users`: it is the only draft. The retry of the projection replaces that column and reports `users` as `unsaved`. A column added to the leftover topic makes that topic a draft: when the snapshot is gone, the projection completes and reports `departments` as `unsaved`. |
| LEFT | `tw_m2i`, `tw_m2d` | An unedited leftover of an unfinished projection is not reported as withdrawn work when the projection completes: on the imposed retry, and when a newer literal arrives. |
| SEED0 | `tw_l1` | A projection seeded from a dynamic file (`c_schema_version` 0) is not unfinished. The file itself, as the literal, projects nothing: the operator's column and header draft stay, nothing is reported. |
| APCR | `tw_l3` | The process died between the record of an apply and its rename (the record is written by hand). The next apply keeps the topics of the apply that ran, from the record's `previous`: a newer literal reports `users` as `in_use` and `departments` as `applied`. |
| SEEDF | `tw_l4` | A projection seeded from the file fails (a column flag that the meta-schema refuses). It is recorded, retried at every open, its partial projection is no draft, and `save-schema` refuses. When the file is fixed, the next open completes it. |
| FAIL | `tw_l6` | An open that fails answers `-1` and names the yuno: a literal that C_TREEDB refuses, and a schema file that `treedb_open_db()` refuses (no topics). The second answer tells to `close-treedb` first. |
| UNF2 | `tw_m1b` | A column the operator adds to the leftover topic stays a draft through a retry that cannot finish (the snapshot still holds the topic): `saved-schema` shows it, the record does not name it as a leftover, nothing is reported. The open that removes it reports `departments` as `unsaved`. |
| KEEP | `tw_m2r`, `tw_m2c` | A draft that the projection cannot replace (its delete is refused) stays a draft and is reported once, by the open that replaces it: a column and a header edit on a topic the literal removes (`tw_m2r`), and a column added to a topic the literal keeps (`tw_m2c`). |
| TORN | `tw_l1b` | The record of an unfinished projection is torn. It still says "unfinished": `saved-schema` answers `unfinished_projection`, `save-schema` refuses, ONE WARNING is logged at every read (with the cause in `error`, and no CRITICAL). The next open retries and writes the record again. What the torn record left is unknown, so it is taken for a draft and reported when the projection completes. |
| STAMP | `tw_l2b` | The node of a new treedb in `__system__` is created with `schema_version` and `c_schema_version` 0 (its first record on disk), and stamped last. |
| FAIL2, YUNO | `tw_l3b` | After an open that failed, a second open says that the treedb did not open and tells to `close-treedb`. The `treedbs` row has `opened: false`. `delete-treedb` is refused: it says that the treedb did not open, and to `close-treedb` it first. `close-treedb` logs nothing (C_NODE does not close a treedb that never opened). Writing `with_link_events` on the C_NODE of that treedb logs nothing either (there is no callback to change). Every answer of `open-treedb` and `close-treedb` starts with the yuno. |
| DEL | `tw_n7u`, `tw_n7s` | The operator deletes the topic `departments` in `__system__` (a draft). A newer literal declares it: the topic is created again, and the deletion is reported as `unsaved` (`tw_n7u`), or as `saved` with the withdrawn saved schema when `save-schema` published it (`tw_n7s`). |
| EMPTY | `tw_n1` | After `delete-treedb`, a seed that died before its end is emulated: the `treedbs` node with `schema_version` and `c_schema_version` 0, and no record. The next open completes it (the file runs), reports nothing, and stamps `c_schema_version` 1. Then the operator deletes every topic: `save-schema` refuses a draft with no topics, and a saved schema with no topics (written by hand) is refused: `saved-schema` answers `can_apply` false and says why, and `apply-schema` refuses it. The file in use does not change. |
| SAVRM | `tw_n4` | A SAVED draft on the topic that the literal removes, and a snapshot refuses the delete. The first open reports only the withdrawn saved schema, and the record keeps `draft_kinds: {"departments": "saved"}`. When the snapshot is gone, the open that completes the projection reports `departments` as `saved`. |
| LE | `tw_lec`, `tw_let` | A snapshot holds `departments`, which the literal removes, so it is a leftover. The operator edits it: the header of `departments.name` (`tw_lec`), or the attribute `main_topic` of the topic (`tw_let`). The edit is a draft: `saved-schema` shows `departments` in `draft_changed`. A retry that cannot finish reports nothing, keeps the edit a draft (the edited column is not a leftover in the new record, `draft_kinds` keeps `"unsaved"`). The open that removes the topic reports `departments` as `unsaved`. |
| AD | `tw_adu`, `tw_adl`, `tw_adr`, `tw_dlu`, `tw_ads` | A save of `users` is pending, and the operator adds a topic `groups` that is not saved. A newer literal reports `groups` as `unsaved`, not `saved`: when the literal does not declare it (`tw_adu`), when it does (`tw_adl`), and through a projection that a snapshot leaves unfinished, where the record keeps `draft_kinds: {"groups": "unsaved"}` (`tw_adr`). The cases next to it do not change: an unsaved deletion with another save pending is `unsaved` (`tw_dlu`), and an added topic that was saved is `saved` (`tw_ads`). |
| FW | `tw_fw` | A write of the projection fails on disk (the files of `users.username` are read-only): the update is taken back in memory, and the record lists the column in `not_written`, with no node kept for it. After a restart of `__system__` and with the files writable, the open that completes the projection reports nothing. |
| FWS | `tw_fws` | The same failed write, retried by the same process (no restart). The failed update was taken back in memory, so the retry writes it: after a restart of `__system__` the disk says what the literal says, nothing is a draft, nothing is reported. |
| UL | `tw_ul` | A snapshot holds `departments`, which the literal removes. The operator unlinks the leftover column `departments.name` from its topic. It is a draft: `saved-schema` shows `departments` in `draft_changed`. The open that completes the projection removes the topic and the column, which no topic holds any more, and reports `departments` as `unsaved`. A later literal that declares the column again creates it and completes. |
| OA | `tw_oa` | The operator creates a column node that no topic holds, with the id that a newer literal declares. It changes no schema (`draft_changed` is empty). The newer literal takes the node for the column (written as the literal says and linked to `users`) instead of failing on it at every open, and reports `users` as `unsaved`. |
| OT | `tw_ot` | The operator unlinks the topic `departments` from its treedb node. A newer literal that declares the topic takes the topic node and its columns, and reports `departments` as `unsaved`. |
| MS | `tw_ms` | The leftovers were kept under an older meta-schema (the record has a lower `system_schema_version`, and the kept columns have no `description`, as if the newer meta-schema added it). Every leftover is taken as left, a WARNING says it, and the open that completes the projection reports nothing. |
| LF | `tw_lf` | The link of a new topic to its treedb fails (every write of the topic node fails once it is created). No column is written under the topic that no tree reaches, and the record names the topic in `not_written`. After a restart, the open that completes the projection takes the topic, writes its columns and reports nothing. |
| FT, FC | `tw_ft`, `tw_fc` | The write that TAKES a topic the operator unlinked fails (its files are read-only), and the create of a new topic fails while the operator's column for it is in no topic (the keys directory of `topics` is read-only). No node is deleted, nothing is reported, and the record keeps `draft_kinds: {"departments": "unsaved"}` (`tw_ft`). The open that succeeds takes the nodes and reports `departments` once, as `unsaved`. |
| DN | `tw_dn`, `tw_dn.b` | Two treedbs whose names start the same. A newer literal of `tw_dn` leaves the nodes of `tw_dn.b` alone, linked or not, and reports nothing. A column of `tw_dn.b` that the operator linked into `tw_dn.users` is only unlinked (and `users` is reported). `delete-treedb` of `tw_dn` deletes its own topic and no node of `tw_dn.b`. A newer literal of `tw_dn.b` takes its own orphan column and reports `c`. |
| MV, NP | `tw_mv`, `tw_np` | The operator moves `departments.name` to `users` (`tw_mv`), or links it to `users` too (`tw_np`). A newer literal puts it back where it declares it in ONE open, with no record left, and reports it once: `departments` and `users` (`tw_mv`), `users` (`tw_np`). The node is never deleted. |
| CR | `tw_crn_*`, `tw_crd_*` | The process DIES half way through a projection. A child process opens a newer literal (a header changed, a column and a topic added, a topic removed) and is killed (SIGKILL) at the k-th write of `__system__`, for every k (23 writes, 26 with drafts). It always leaves a record with `in_progress: true`. The next open completes the projection with no error, reports nothing that nobody did, and reports the operator's drafts (a header edited in `users`, a column added to `groups`, in `tw_crd_*`) exactly once. The open after that reports nothing. The log of this scenario is not compared line by line (where the process dies decides what the retry logs). Each retry counts its errors and warnings. |
| DC | `tw_dcd_*`, `tw_dcn_*` | The process DIES TWICE: a child is killed at the k1-th write of the projection, a second child retries it and is killed at its first write or at its last (with drafts), or completes it, and then the parent opens twice. This runs for every k1 (26 writes with drafts, 23 without), 99 sequences. Every process appends what it REPORTS (the warning of withdrawn work) to `<db>.reports` the moment it logs it, so a child that dies after its report is counted. Across the sequence the operator's drafts are reported EXACTLY ONCE, by whichever process completes the projection (often the second child), nothing that nobody did is reported, the parent's first open logs no error and warns only when it reports, its second open reports nothing, and no record is left. |
| LM | `tw_lm` | A snapshot holds `departments` (a leftover). The operator MOVES its column `name` to `users`: the place of a leftover is part of "as left", so the move is a draft of both topics (`draft_changed`). The open after the snapshot is deleted removes the column and reports `departments` and `users` as `unsaved`. |
| OE | `tw_oe0_*`, `tw_oe1_*` | A process dies between the delete of `departments` and the delete of its columns: `departments.name` is in NO topic. The operator edits its header (`tw_oe0_*`) or links it to `users` (`tw_oe1_*`). A node in no topic is still compared: the edit is a draft, and the open that completes the projection deletes the column and reports it (`departments`, and `users` for the link). |
| AMB | `tw_am`, `tw_am.b`, `tw_zz` | The operator deletes the topic node `tw_am.b.departments` with force. Its columns can be of `tw_am` or `tw_am.b`. The schema file of `tw_am.b` declares them: an unrelated treedb and `tw_am` say nothing and leave them. The newer literal of `tw_am.b` takes them (ONE WARNING each), deletes them and reports `departments`. A later open says nothing. |
| AF | `tw_af`, `tw_af.b` | AMB with the record of a projection that FAILED for `tw_af` (`not_written: ["tw_af"]`, nothing `planned`: what a failed move of ids, a failed seed or a lost record leaves). It names no id: the open of `tw_af` (the record it reads) logs no error and leaves the columns of `tw_af.b`, and the open of `tw_af.b` (the record read from `tw_af`'s file) takes them, ONE WARNING each, and reports `departments`. Red before: such a record "named" every id, with an ERROR each time: `tw_af` took and deleted `tw_af.b.departments.name`. |
| AC | `tw_cx`, `tw_cx.b*` | The same ambiguity left by a process that dies between the delete of `departments` and of its columns: the record of the projection in progress names them, so the retry takes them (one WARNING each), deletes them and reports nothing. |
| DTM | `tw_dtm` | `delete-treedb` deletes every node of its treedb: a column the operator moved to another of its topics, and a column the operator left in no topic. |
| DTK | `tw_dtk<k>` | `delete-treedb` dies at each of its writes of `__system__` (a child killed at write k), and runs again: the second run answers `0`, logs no error, and leaves no node of the treedb and no record. k 0 is a delete of 7.25.4 cut after its first write, the node of the treedb (deleted by hand): the nodes left in no tree are still the treedb's, and they go. |
| O4C | `tw_o4c<k\|r>_<n>_0` | 7.25.4 opening a literal that changes the headers of two columns of `users` dies after each of its writes (emulated write by write: the stamp first, then the topic, then its columns). The next open completes the projection, reports nothing, and the three homes agree. The next literal reports nothing. Once with the record of the upgrade kept, once removed. Red before: a topic with one column written and one not was reported `"unsaved"`. |
| O4A | `tw_o4a<k\|r>_<n>_0` | The same with a literal that adds a column to `users` and the topic `roles`: a create killed before its link leaves a node in no tree, which is the projection's (it is what the literal writes, and the old file does not declare it). Red before: `{"users": "unsaved"}` or `{"roles": "unsaved"}`. |
| O4X | `tw_o4<c\|a>r_<n>_<k>` | O4C and O4A on a 7.25.4 store, and the open that completes is killed too, at each of its writes k. The open after it completes. No process reports anything and no error is logged. Red before (without `stamped_base` in the record the retry compared with the old file alone). |
| FP | `tw_fp<mode>_<n>` | A FIRST projection of 7.25.4 over a schema file already at the literal's version (emulated: the treedb opened, its projection and records deleted, then 7.25.4's writes, the stamp first) died after each of its writes n. The first open by this release restores from the literal what `__system__` misses (mode 0: the file runs, 1: imposed) or takes it for no deletion (mode 2: a newer literal installed at that first open): nothing reported, no error, the three homes agree, and the next literal reports nothing. Then a topic the operator deletes (a draft) is NOT restored by the next open with the same literal: the record of the upgrade says this release was here. Red before: never completed, every missing topic a draft, reported `"unsaved"` by the next literal. |
| OL | `tw_ol`, `tw_ole`, `tw_ol3` | What 7.25.4 LEFT in `__system__`: v2 dropped `departments` and `users.email`, and 7.25.4 never deleted them (emulated: v1 opened, the record of the upgrade removed, 7.25.4's writes and file v2). The first open with v2 shows no draft, withdraws and removes nothing, and warns nothing. v3 removes them and reports `{"departments": "left_by_older_release", "users": "left_by_older_release"}` with two warnings (the withdrawn one and the one naming the ids). v4 reports nothing. `tw_ole`: the operator edits `departments.name` after the upgrade, which makes it a draft (`draft_changed` `{"departments": true}`) reported `"unsaved"`. `tw_ol3`: the first open installs v3 and reports the same. Red before: `draft_changed` named both topics and v3 reported them `"unsaved"`. |
| RU, RL | `tw_ru`, `tw_rl` | The record of an unfinished projection cannot be written (`saved_schemas/` read-only) and a snapshot refuses a delete. The node says `c_schema_version: -1`, the record is kept in memory (no draft, `save-schema` refuses) and written at the next open. The open that completes reports nothing (`tw_ru`). When the process that kept it is gone (a child), the record is LOST: one WARNING, `save-schema` refuses, and the open that completes reports what `__system__` held over the file, as `unsaved` (`tw_rl`). |
| DD | `tw_dd`, `tw_dx`, `tw_dx.b`, `tw_ds` | Names with a dot give two elements one id. A literal whose columns collide (`tw_dd`), and one whose topic collides with another treedb's (`tw_dx.b` against `tw_dx`), are refused: the treedb does not open, one ERROR, nothing projected. A draft that collides is not saved, and a saved schema that collides is not applied (`tw_ds`). |
| COLF | `tw_l8` | The literal removes `departments`, which holds a column the operator added. The topic is deleted and the deletes of its columns fail: the draft is still in `__system__`, so it is not reported, and the record keeps its kind. The open that removes the columns reports it. |
| SE | `tw_se` | A node stamped with the literal 2 and no topic and no schema file, as a crash of 7.25.4 left it (it wrote the numbers first). The open with the literal 2 completes the projection and reports nothing. |
| SH, SI | `tw_sh`, `tw_si` | 7.25.4 wrote the stamp, then each topic, then its columns. Its process died after it raised `users` to `topic_version` 2 and before it wrote the new header of `users.username`. The open with the literal 2 completes the projection: `__system__` shows the new header and holds no draft. The next literal reports nothing. `tw_sh` opens with the file, `tw_si` with `impose_c_schema`. |
| SJ | `tw_sj` | SE with `impose_c_schema`: the imposed open with the literal 2 completes the projection and reports nothing. |
| SK | `tw_sk` | With `impose_c_schema`, a header draft over a complete projection stays a draft when the same literal opens again, and nothing is reported. |
| LG | `tw_lg*` | A projection keyed by rowid (an older meta-schema) moves to qualified ids, and the process is killed at each write of the move. The next open completes it: no legacy id is left, every node is at its qualified id, linked, with its content (an operator's column included), and no error is logged. |
| OS | `tw_os`, `tw_ose` | What 7.25.4 left (as OL) is left out of `save-schema`: a save with no edit has nothing to save and names the four ids in `left_by_older_release`. A save after an edit of `users.username` publishes `users` (topic_version 3) without `email` and no `departments`, and the apply does not put them back. `tw_ose`: an edit of `departments.name` makes it the operator's, and the save publishes it WHOLE: `departments` keeps its left `id` column (asserted), and its other left columns. Red before: the save with no edit published both, and the apply put them back. Red before too (`tw_ose`): the save published `departments` without its `id` column, a topic the treedb refuses at its next open. |
| DF | `tw_dfa`, `tw_dfb` | The file in use holds its topics as a DICT. A seed from it after `delete-treedb` (`tw_dfa`), and the completion of an unfinished projection from it (`tw_dfb`), project every topic, remove the record, and show no draft. Red before: nothing was projected, the projection was stamped complete, and the missing topics read as drafts. |
| LQ | `tw_lq` | The first open of a rowid projection (as LG, its nodes what the projector of 7.13.1 wrote, field for field) with a schema file in use and a topic an older release left: the ids move FIRST, so no warning, NO draft (`users` included: its nodes, written before `order` existed, carry the default 9999, and that is no reorder), and the record of the upgrade names `departments` at its qualified ids. A save (dry run, after an edit) keeps the file's order: `users` columns `id, username, zeta, alpha` and topics `users, groups`, none alphabetical, every node with `order` 9999. The next literal reports `departments` and `users` (its `operator_col`) as `left_by_older_release`. Red before (the order): the save gave `alpha, id, username, zeta` and `groups, users`, the order the store loaded them in, a reorder nobody made. Red before: a false warning, an empty record, `departments` reported `"unsaved"`. And, after the move was fixed, `users` still a draft for its `order`, withdrawn `"unsaved"`. |
| LX | `tw_lx` | The move of a rowid projection fails half way (the keys directory of `cols` read-only), at an open that installs a newer literal: nothing is projected, the node keeps its old meta-schema version, `save-schema` refuses. With the directory writable, the next open completes the move, logs no error and two warnings, and reports `users` (its `operator_col`, declared by no schema) as `left_by_older_release`. Red before (that open): the record of the failed move carries no `planned`, and it "named" every id, with an ERROR each time: `operator_col` was withdrawn `"unsaved"`, work nobody did. Red before: the projection of the same open stamped the meta-schema version, and no later open moved what was left. |
| SV | `tw_sv` | A literal with another content under the same `schema_version` as the file (a column added, the number not raised) is said with ONE WARNING at every open. The literal that IS the file says nothing. Red before: nothing was said when `__system__`'s `c_schema_version` was that same number. |
| SVI | `tw_svi` | SV with `impose_c_schema`: an imposed literal installs nothing at the file's number, the file runs, and it is said with ONE WARNING at every open (`imposed: 1`), and nothing is said when the literal IS the file. After `delete-treedb`, the seed at that tie is made from the file: ONE WARNING, no draft, `c_schema_version` not the literal's. Red before: nothing was said, and the seed projected the literal, whose column read as a draft. |
| OP | `tw_op` | A column the operator adds with `order` 99 (the third of `users`) is a draft. Right after `save-schema`, and after the apply, `draft_changed` is `{}`: the save writes the place into `__system__`. Red before: `{"users": true}` after the save, and after the apply. |
| OM | `tw_om` | The operator moves `departments.name` to `users` (the node keeps the id `tw_om.departments.name`) and saves: right after the save, and after the apply, `draft_changed` is `{}`, the store runs `name` in `users`, and a second save has nothing to save. The save finds each node by NAME, as the diff does, and writes its place under the node's own id. Red before: the place went to the composed id `tw_om.users.name`, which is no node. `users` read as unsaved after the save and after the apply, and every later save published it again. |
| SC / ST | `tw_sc`, `tw_sa` + `tw_sb` | A node with TWO parents (the meta-schema's fkeys are lists). SC: the operator links `tw_sc.departments.name` to `users` too. ST: links `tw_sb.extra` into `tw_sa`, and it stays in `tw_sb`. Each save publishes the same topics (`{users: 2}`, `{extra: 1}`) and names the node in `places_not_written`: its one `order` cannot say its place in both parents, so the save writes it as saying nothing (9999), the draft places it by the file in use, then the schema from C, then last, and the diff does not compare it. `draft_changed` is `{}` in both parents after every save. SC, applied and reopened, has nothing to save, and `tw_sb` never has. Then each node stops being shared by an edit of the other parent only (SC: unlinked from `departments`, ST: `tw_sa` applied, `extra` unlinked from `tw_sb`): SC reads `{departments}` alone and its save publishes `departments` alone. `tw_sa` reads `{}` and has nothing to save. It fails when a save writes the place in ITS parent (the other parent reads the node as moved: the saves flip for ever, and raise topics nobody edited), and when an unshared node keeps a stale `order` (its place in its first parent, read as a real place in the parent that remained: drafts nobody made, `{extra, departments}`, published by a save). |
| DT | `tw_da` + `tw_db` | Two topics with one name in one treedb. Linking `tw_db.users` into `tw_da` is refused with ONE ERROR (*"Treedb already has a topic with this name"*). The same pair made by an autolink update is refused by `save-schema` (`-1`, ONE ERROR, both ids in the comment and in `data.twins`), and nothing is saved. Unlinked, the save of `tw_da`'s own topics goes. Red before: the link was accepted, `saved-schema` said nothing, and a save published `tw_db`'s `users` at the topic_version `tw_da` ran. |
| KS | `tw_ks` | An open that installs a newer literal and does NOT open keeps the saved schema: `users` edited and saved (saved schema 2 over the file 1), a literal 3 with no `topics` is refused by `treedb_open_db()` (which wrote it over the file first). The saved schema is still there at version 2, an INFO says it, `withdrawn_at_open` says `saved_schema_version` 0 (`users` still `"saved"`: its draft in `__system__` was replaced), and `saved-schema` answers it `stale`. With the file 1 put back and the literal 1, it is pending (`can_apply`), and `apply-schema` installs it. Red before: the reconcile removed it before `treedb_open_db()` ran. |
| OX | `tw_ox` | A topic given an `order` behind its sibling shifts it: `order` 5 on `users` makes the draft `departments, users`. Before the save `draft_changed` names `users` and `departments`. The save publishes `{users: 2, departments: 2}` (the place it writes for `departments` is not the file's), a second save the same, `draft_changed` is `{}` after each. Applied and reopened, nothing to save. Red before: `draft_changed` named `users` alone, the first save published `{users: 2}` and the second `{users: 2, departments: 2}`. |
| BH | `tw_bh` | The store runs `users` AHEAD of its file: an apply raised it to 2 (with `email`), then a newer literal declares it at 1 without `email`, installed whole. tranger2 keeps its own. Every open that runs the file says it (ONE WARNING). A save with no edit has nothing to save (`__system__` holds the file's columns) and names `users` in `store_ahead` (`{"topic_version": 1, "running_version": 2, ...}`) with what to do. A save of `users` edited publishes it at 3, past what runs, and the apply installs it: the store runs the saved `users`, the next open says nothing, and `store_ahead` is `{}`. Red before: nothing said, the save published 2, and the apply reached nothing. The no-edit save named nothing. |
| SW | `tw_sw` | `save-schema` writes the saved schema whole: a new inode, no `.new` left. A save that cannot write (the directory read-only) answers `-1` and leaves the pending save. Red before: the file was rewritten in place (same inode). |
| GB | `tw_gb1`, `tw_gb2` | `saved-schema` with no `treedb_name` over two treedbs, its kw carrying a `gbuffer`: the caller keeps its reference, no error. Red before: *"BAD gbuf_decref()"* and the gbuffer freed. |
| EV | (none) | `EV_OPEN_TREEDB` and `EV_CLOSE_TREEDB`, public and not implemented, answer `-1` with ONE WARNING each. Red before: nothing was said. |
| UF | `tw_uf` | A schema file in use that cannot be read. The treedb runs the literal, the file stays as it is, `__system__` is not reconciled (one WARNING) and the saved draft of the operator stays saved. With the good file back, a newer literal wins. Red before: the literal went over the file and the saved draft was withdrawn. |

An unfinished projection is RECORDED in
`saved_schemas/<treedb>.unfinished.json` under the `__system__` tranger. The
record says which ids of `__system__` the projection left. Only these, while
they stay as the projection left them, are not drafts, on every path. An
operator's draft that the projection cannot replace is not a leftover: it
stays a draft, the record keeps its kind (`draft_kinds`), and the open that
replaces it reports it with that kind.
The record also keeps what the projection left at each of those ids
(`leftover_nodes`): only the attributes that a projection writes (for a
column: `value`, `order` and the attributes of the column descriptor, and for a
topic: `value`, `order`, `pkey`, `pkey2s`, `system_flag`, `tkey`,
`topic_version`, `system_topic`, `main_topic`), and the version of the
meta-schema (`system_schema_version`). A leftover that the operator EDITS
afterwards in one of those attributes is no longer as the projection left
it: the edit is a draft like any other, and the open that replaces it
reports it (see YUNO_TREEDB.md §3.11). A link and the editor geometry are
not compared, but a leftover column that is unlinked from its topic, or
deleted, is an edit too. No node is kept for an id that the projection failed to write
(`not_written`): it is taken as left. When the meta-schema version changed,
every leftover is taken as left, with a WARNING.

A projection records what it is about to write BEFORE its first write (the
same record, with `in_progress: true`, `planned`, `target_nodes` and
`replaced_kinds`). A node at a planned id that is as it was, or as the
projection writes it, is the projection's: only a node that is neither can
be the operator's work (scenario CR).

The expected log list in `src/main.c` is strict FIFO: every line from INFO
up, in order. It covers the scenarios of `run_tests()` (RM to MV/NP). CR and
the scenarios from LM on are not in it: they count the errors and warnings of
each open instead. Every scenario, and every iteration of a sweep, runs in a
step of its own (see *Groups of scenarios*). A forked child takes an io_uring
ring of its own before it does anything: the rings of the parent are mapped
shared, and a child that submits on them breaks every later submission of
the parent.

## Run

```bash
ctest -R test_c_treedb_literal_wins --output-on-failure --test-dir build
```
