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

The identity card of `agent22` says which of the two the node is, in the key
`runtime_from` (7.32.6+): `"source"` or `"package"`. The control center shows
it with `list-agents expand=1`.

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
package` and builds the registered projects. It runs as a daemon of `agent22` and answers at once.
The tag is the version that the node runs after its next restart, so a tag
older than `agent22` is refused with the reason `older-tag`. The job gives
way to the yunos: a niceness of 10, and an `oom_score_adj` of 1000. It runs
`build_jobs` jobs at most, and each network step of it lasts
`build_net_timeout` seconds at most (7200 by default), both set in the json
file of `agent22`.
`build-package-status` says how it goes. Their permission is
`build-packages`. A node marked as a development machine
(`"Agent22.development_machine": true` in the json file of `agent22`) gives
no packages: these four commands refuse there. Since 7.32.10, a refusal of
these commands and of `upgrade-agent` carries a reason a program can read,
in `data.reason`. The page describes them in *Building a package on a
source node*. The job is the script `src/build_package_job.sh`: the binary
carries it, made into `build_package_job.h` by `embed_text.cmake` at build
time.
