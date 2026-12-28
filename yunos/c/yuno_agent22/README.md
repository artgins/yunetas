# yuno_agent22

`yuno_agent22` is the secondary Yuneta agent. It is a backdoor management channel that `controlcenter` controls. It uses a PTY for advanced remote administration features (interactive shells, remote commands), independent of the primary `yuno_agent`.

Enable it only on hosts that a control center must reach.

`yuno_agent22` also replaces the binary of the main agent and restarts it in
its systemd unit, with `upgrade-agent content64=<binary>`. The command runs
only on a node that builds from source. On a package node,
`install-package url=<https url> sha256=<hex>` installs the `yuneta-agent`
package instead. Its root part is `/usr/libexec/yuneta/install-package`, a
program of the package: `agent22` writes only the URL and the sha256. The page
[`yuneta_agent22`](https://doc.yuneta.io/yuneta-agent22) gives the steps.

The other way round, the main agent restarts `agent22` with
`restart-agent22` (7.34.19+), with the binary on disk. On a node that builds
from source, the build puts the new `agent22` there, and nothing else
restarts it. The page [`yuneta_agent`](https://doc.yuneta.io/yuneta-agent)
describes the command.

`restart-agent` (7.34.21+) restarts the main agent in its systemd unit with
the binary on disk, and uploads nothing. It is for a node whose main agent on
disk is already the one it must run: a changed json, a new group of the user
`yuneta`, or a main agent older than its binary on disk. Its permission is
`restart-agent` (role `agent22-restart-agent`). The page
[`yuneta_agent22`](https://doc.yuneta.io/yuneta-agent22) describes it.

Each node has a store of packages, `/yuneta/agent/packages` (7.34.18+). A
deploy center uploads a package there through the control center with
`upload-package`, chunk by chunk, and `list-stored-packages` lists the store.
Their permission is `upload-packages` (role `agent22-upload-packages`).
`install-stored-package file=<name> sha256=<hex>` installs a package of the
store, as `install-package` installs a download, with the permission
`install-package`. When a package comes in, the store keeps it and the
package of the version installed, and removes the others. The page
[`yuneta_agent22`](https://doc.yuneta.io/yuneta-agent22) describes them in
*The store of packages*.

`agent22` tells which of the two the node is by its disk: a node that builds
from source holds `kernel/` and `.git` in `/yuneta/development/yunetas`. Its
identity card does not say it (7.34.39+). From 7.32.6 to 7.34.38 the card said
it in the key `runtime_from`, `"source"` or `"package"`. The deploy center
keeps the kind of each node.

On a node that builds from source, `list-built-packages` and
`read-built-package file=<name> offset=<n>` (7.32.9+) give a deploy center the
packages that `yunetas package` made there, in chunks of 8 MiB at most,
through the control center. Their permission is `read-built-packages`. Ask
for one chunk at a time: while the link to the control center holds 8 MiB
or more of answers not sent, `read-built-package` refuses with the reason
`busy`. The page [`yuneta_agent22`](https://doc.yuneta.io/yuneta-agent22)
describes them in *Taking a package of a source node*.

`build-package tag=<tag>` (7.32.10+) has such a node make that package. The
job checks out the tag (a detached HEAD, whatever `main` is at, since
7.32.12), builds the external libraries when they changed, runs `yunetas
package` and builds each registered project. A project that does not build is
in `projects_failed` of the status, and the job ends `done` with its package
(7.37.2+). It runs as a daemon of `agent22` and answers at once.
The tag is the version that the node runs after its next restart, so a tag
older than `agent22` is refused with the reason `older-tag`. The job gives
way to the yunos: a niceness of 10, and an `oom_score_adj` of 1000. It runs
`build_jobs` jobs at most in each step that compiles, the external libraries
too: it sets `OMP_NUM_THREADS`, so the `nproc` of `configure-libs.sh` gives
the jobs. The `git fetch` and the `git submodule update` of the job, and
`extrae.sh`, each last `build_net_timeout` seconds at most (7200 by
default). Both values are set
in the json file of `agent22`. `configure-libs.sh` also uses the network,
with no limit of time: there, and in each step, git stops a transfer that
moves less than 1000 bytes per second for 120 seconds, and pip keeps its own
limit (it stops a read that waits more than 15 seconds). A submodule that only points at another
commit (a job stopped in its `git` step leaves that) does not stop the next
job with `dirty-tree`: the job moves it to the commit of the tag. A stash
does not stop it either, also when `status.showStash` makes `git status`
write it (`# stash 1`).
`build-package-status` says how it goes. Their permission is
`build-packages`. A node marked as a development machine
(`"Agent22.development_machine": true` in the json file of `agent22`) gives
no packages: these four commands refuse there. Since 7.32.10, a refusal of
these commands and of `upgrade-agent` carries a reason a program can read,
in `data.reason`. The page describes them in *Building a package on a
source node*. The job is the script `src/build_package_job.sh`: the binary
carries it, made into `build_package_job.h` by `embed_text.cmake` at build
time.

`check-projects` (7.37.2+) asks each registered project of the node what it
has against its remote, and `check-projects-status` gives the answer: branch,
commits, commits ahead and behind, and changes not committed. It runs `git
fetch` and changes no file. It has a job of its own,
`src/check_projects_job.py`, that the binary carries in the same way. The
permission is `build-packages`. The page describes it in *The registered
projects of a node*.

`build-projects` (7.43.0+) brings the registered projects of a source node up
to date, builds them, and keeps a copy of the yunos of each one.
`list-built-yunos` and `read-built-yuno` give those copies to a deploy center.
`test-sdk` (7.43.0+) runs the test suite of the SDK in a source node. Each one
has its `-status` command, and its `-stop` command (7.43.1+). The two jobs are one file,
`src/source_node_job.py`, that the binary carries. The contract, field by
field, is [`DESIGN-build-projects.md`](DESIGN-build-projects.md).

`list-directory path=<path>` and `read-file-chunk path=<path> offset=<n>`
(7.34.4+) list a directory of the node and read a file, in chunks of 8 MiB
at most, through the control center. They read any directory and any
regular file that the user of the agents can read, on the whole disk, and
they write nothing. They run on every node. Their permission is
`read-files`, and no role of the main agent grants it except `root`.
`read-file-chunk` refuses a directory, a fifo, a socket and a device before
it opens them for reading. Both commands have the rule `busy` of
`read-built-package` (`list-directory` since 7.34.5). The Files workspace of `gui_agent` uses both. The
page [`yuneta_agent22`](https://doc.yuneta.io/yuneta-agent22) describes them
in *Browsing the files of the node*.
