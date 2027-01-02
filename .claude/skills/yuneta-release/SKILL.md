---
name: yuneta-release
description: "The release checklist of the Yuneta SDK: tags, lite releases, the pre-tag audit (also for \"save\" and \"save and quit\"), performance studies and reports, coverage of the API docs, repin of the deep links, packages and SHA256SUMS, the body of the GitHub release. Load it BEFORE you bump YUNETA_VERSION, create a tag, publish a release or upload a package."
---

# Release checklist

Moved from the root `CLAUDE.md`, which keeps the prohibitions.

- **Tags have no `v` prefix.** Before creating any tag, run
  `git tag -l | grep <version>` (catches both prefixed and unprefixed forms);
  if anything matches, stop and ask — duplicate `7.x.y`/`v7.x.y` tags pointing
  at different commits is a serious error.
- **A change that touches only the agent or the controlcenter gets a LITE
  release while a cycle is open** (rule of 2026-09-29). Bump `YUNETA_VERSION`
  (`RELEASE` back to 1), write its CHANGELOG section and tag it as usual, but:
  run only the tests the change affects (not the full suite below), and
  deploy ONLY the affected binary -- the agent with `systemctl restart` of its
  unit (`--stop`/`--start` on a node without the units), one
  agent at a time and a copy of the running one in `/yuneta/agent/backups/`
  first (none on a development machine); the
  controlcenter as a new release of 1996/1997 on `deploycenter`. No rebuild of every
  yuno, no `sync-binaries` round over the nodes. **Why:** the full procedure
  cost hours for two standalone binaries (7.25.13). The full procedure comes back when the
  cycle is CLOSED, or when it is strictly necessary -- a kernel change that
  every yuno links is the typical case.
- **The release suite runs on the dev machine only**: `yunetas test` under
  `ulimit -Sn 1024`, before the tag. There is no second run on a **staging
  node** (dropped 2026-10-23), so what only a node shows is nobody's: the dev
  machine differs from the
  nodes in `CONFIG_DEBUG_TRACK_MEMORY` (on locally, off on the nodes), the
  kernel (7.0 has fine-grained ctime and never reuses a removed directory's
  inode and birth time; Debian's 6.12 does), and the DNS (a local stub that
  answers at once). A test that fails only on a node shows up after the
  deploy, so say in the release which machine the suite ran on.
- **Bumping `YUNETA_VERSION` means resetting `RELEASE` to `1`.** The two files
  are independent and nothing links them: `RELEASE` is the packaging revision
  (`yuneta-agent-<VERSION>-<RELEASE>`), it is bumped alone for a repackage, and
  it does **not** reset itself. Nothing breaks if forgotten (the version is
  compared first), but the number claims revisions that never existed (7.12.0
  shipped as `-3`).
- **Pre-tag audit** (also on any "save" / "save and quit" request), checked
  against `git log <last-tag>..HEAD`:
  1. `CHANGELOG.md ## Unreleased` lists every non-docs/test change.
  2. READMEs of touched modules reflect behavior changes (simple isolated bug
     fixes are exempt; BREAKING changes never are).
  3. `docs/doc.yuneta.io/` mirrors them.
  4. `TODO.md` is pruned of items the commits resolved. What was decided and
     is not work (a limit that stays, an idea discarded) goes to
     `DECISIONS.md` with its reason.
  5. READMEs/docs scanned for stale content (old versions, removed features,
     renamed APIs).
     Two pages do not change by themselves when a feature ships: the landing
     (`docs/doc.yuneta.io/landing/index.html`, its "What comes already made")
     and `docs/doc.yuneta.io/find-by-need.md`. From 7.37 to 7.48 nobody looked at
     them, and the landing said nothing of the copies, the alerts or
     `doccenter`. Ask of each "Added": what need does it answer, and is it there?
     The step-by-step pages (`data-copies`, `deploy-and-back`, `who-tells-you`,
     `private-documents`, `store-encryption`) say in their first comment which
     page or code they are read off: when that changes, they change too.
  6. The three checks of the tests pass: `scripts/check_test_ports.py`
     and `scripts/check_test_databases.py` (both need a built `build/`), and
     `scripts/check_test_links.py` (an archive linked by a bare name is never
     relinked when it changes).
  7. `scripts/check_schema_versions.py` passes: a `treedb_schema_*.c` whose
     literal changed since the last tag has a higher `schema_version`. With
     the same number, every node that has a store keeps its old schema and
     logs a WARNING at each start (7.34.45 did it to the agent). A new
     store takes the literal, so the test suite does not show it.
  Surface gaps as a punch list before committing/tagging.
- **A performance study only for a release with large changes in the C code**
  (user, 2026-12-26, about 7.42.1). A large change is one in a path that the study
  measures: timeranger2 append/read/open, tr_treedb writes, c_treedb, the event
  loop, the protocols. A release of small fixes has no study, even when it
  changes `.c` files: read the diff first (`objdiff.py` of the kit in
  `~/.yuneta/perf-kit` says which functions change). It says in its CHANGELOG
  section or in its report that it has none. In doubt, ask the user before you
  start: a study takes half an hour or more.
- **Performance variations are studied, not assumed** (rule of 2026-09-23).
  A release with such a change compares speed against the last STUDIED
  release (below).
  `yunetas test` keeps each ctest run in `build/<timestamp>.j<N>.txt` (CLI
  0.21.1+; older runs have no `.j<N>`). Compare runs of ONE job count: under
  `-j` only the `RUN_SERIAL` tests (the benchmarks, the
  `test_topic_pkey_integer` chain) run alone, so the trend of the others is
  read from serial runs (`yunetas test --serial`): grep the tests that time
  something (`grep "timeranger2/test_topic_pkey_integer \.\.\." build/*.j1.txt`)
  and list every test whose time moved more than ~10%. A single run varies
  ±3-4%, so a suspected loss gets a controlled A/B: build the last studied
  release in a separate `git worktree` with its own outputs, run both binaries ALTERNATED
  (8+ rounds), report mean and spread. A real loss is either the price of a named
  correctness fix, said in the CHANGELOG with its figure, or it is fixed before
  the tag. Why: `test_topic_pkey_integer` drifted from 1.94 s to 2.03-2.25 s
  over the unmeasured passes of 7.25.5 before anybody looked.
- **A study is always against the last release that HAS a study** (rule of
  2026-10-22) -- the newest `performance/reports/<version>.json` -- never
  against the tag just before when that tag has none: that leaves the
  unmeasured releases in between a hole nobody looked at. The `previous` of
  a report's json names that studied release.
- **What a study leaves, and a loss is located by release** (rule of
  2026-10-22). The A/B, its raw `performance/reports/<version>.json`, and a
  section and a row of the trend on the docs' performance page. A study spans
  every release after the last studied one, so each figure that got slower
  outside its noise is BISECTED BY TAG: build the releases in between, measure
  only that figure on each, alternated, until the release where it appears is
  named -- then the commit when cheap -- and the report says it ("appeared in
  7.27.3, commit ...").
- **A release with a large change in the `.c` files ships a performance
  report: an `.html` with charts that SELLS the release** (rule of
  2026-09-23; a release of small fixes ships no `.html` and has no study,
  see above). When such a version is generated,
  collect the performance figures (the A/B against the last studied release, the
  timing tests of `build/*.txt`, the benchmarks under `performance/c/` —
  appends/s, TLS round-trips, message rates, binary sizes) and build a
  good-looking, self-contained `.html` with charts: this release against the
  previous ones, what each figure means for a user, the machine it was
  measured on. It is written to show the qualities of Yuneta to someone
  deciding whether to adopt it — honest numbers, including any loss with its
  reason — not as an internal log. Keep the raw figures of each release
  (so the next report can chart the trend), and publish the page with the
  release. **It must be easy to reach on GitHub**: commit the page as
  `performance/reports/<version>.html` beside its raw figures
  (`performance/reports/<version>.json`) and a `performance/reports/README.md`
  that lists every report, newest first; attach the `.html` to the GitHub
  release as an asset; and link it from the release body and from the
  repository `README.md` ("Performance"), which shows the LATEST report only:
  one sentence and its links, replaced by the next one, never a growing list
  (rule of 2026-12-14; the list is `performance/reports/README.md`, which
  keeps every report): the root README is a summary with no padding. GitHub
  shows an `.html` in the tree
  as source, so every link names both the file and a rendered view of it. **And it is
  part of the documented history**: doc.yuneta.io carries a performance page
  (`docs/doc.yuneta.io/performance.md`, in the toc next to the CHANGELOG) that
  grows with every release — the figures of each version as a row of its
  trend charts, the report of each release linked from it — so the site tells
  how Yuneta's speed evolved, release after release, not only what the last
  one measured.
- **A submodule bump of `kernel/js/gobj-js` or `kernel/js/gobj-ui` means
  running `python3 scripts/verify_js_api_coverage.py --repin`, then `--write`.**
  Those two packages carry their own tags, so `check_doc_line_refs.py --repin`
  does not touch their links: it only matches
  `github.com/artgins/yunetas/blob/`. `--repin` retags every hand-written page
  and recomputes its `#L` anchors from each entry's `(js_<name>)=` label;
  `--write` regenerates `api/appendix_js_api_index.md`. Run the script with no
  flag as a guard before tagging — it exits non-zero on a new undocumented
  export, a stale anchor, or an index that drifted.
- **The C API reference is complete before a tag:**
  `python3 scripts/verify_api_coverage.py` shows no `[!!]` (every public
  function of the checked headers has its page entry, with an example), and
  `python3 scripts/api_index.py --check` passes -- the appendix
  `api/appendix_api_index.md` is WRITTEN by `scripts/api_index.py` from the
  headers, never edited by hand. A gap found is fixed in the same pass, not listed as
  pending: the docs are always current and published.
- **Every release includes the live docs:** repin the `blob/<old>/` /
  `tree/<old>/` deep links across `docs/doc.yuneta.io/**` and
  `yunos/c/yuno_agent/*.md` with
  **`python3 scripts/check_doc_line_refs.py --repin=<NEW_TAG>`** — never a hand
  `sed` over the URL segment. The tag swap is the easy half: the script also
  **recomputes every `#L<line>` symbol anchor to the symbol's current def
  line**, and those drift silently whenever code is inserted above a documented
  function (a `sed`-only repin once left 210 wrong anchors, and the right tag
  hid them).
  Run it with no flag first as a guard (exits non-zero if a ref points past
  EOF), and leave "since X" prose alone. Then clear the myst cache (a repin is
  a bulk edit); run `docs/doc.yuneta.io/deploy.sh` and curl-verify the live
  site. The release is not done until the live site reflects it.
- **A package uploaded to a release by hand** (a `-2` on the same tag, a
  riscv64 `.deb`) also needs its line in `SHA256SUMS`, or `install.sh` refuses
  the release. Upload it WITH its `<package>.sha256` (`sha256sum <file>` run
  in the directory of the package, so the line has no directory): without
  it, `checksums_only` writes a `SHA256SUMS` that lacks the package and still
  passes its checks. Never re-run `release-packages.yml` plainly on a published
  tag: it rebuilds and REPLACES the packages with other bytes, and every
  sha256 an operator copied for `install-package` stops matching. Remake only
  the sums: `gh workflow run release-packages.yml -f release_tag=<tag> -f
  checksums_only=true` (or by hand: `gh release download <tag> --pattern
  '*.sha256'`, `cat *.sha256 | sort -k2 > SHA256SUMS`, `gh release upload
  <tag> --clobber SHA256SUMS`).
- **GitHub release body from the CHANGELOG:** the section goes in as it is.
  Its bullets are at column 0 and its sub-bullets at 4 spaces, and GitHub nests
  them; stripping 4 spaces from every line flattens every sub-bullet into
  the first level. Strip ONE level only
  from an old section whose first-level bullets are indented (otherwise GitHub
  renders it as one code block). When backfilling an older release, restore
  `gh release edit <newest-tag> --latest` afterwards.
