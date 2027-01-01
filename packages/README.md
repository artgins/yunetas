# packages

This directory holds the OS packaging for the Yuneta Agent. It makes a `.deb`
and an `.rpm` of the same `/yuneta` runtime payload.

## Quick Start

```bash
# 1. Build yunetas first (see top-level CLAUDE.md)
source yunetas-env.sh
yunetas init && yunetas build

# 2a. Debian / Ubuntu
cd packages/deb && ./AMD64.sh          # -> dist/yuneta-agent-<ver>-<rel>-amd64.deb

# 2b. RHEL / Rocky / Alma
cd packages/rpm && ./x86_64.sh         # -> dist/yuneta-agent-<ver>-<rel>.x86_64.rpm
```

On a machine that builds from source, `yunetas package` (CLI 1.0.9 and
later) does these steps for you. It refuses a tree that is not the tag of
`YUNETA_VERSION`, that has changes, or whose `.config` is not the release
configuration (`yunetas config diff`). Then it builds the SDK from scratch and runs
the wrapper of the arch. The package gets the target of the machine in its
name, and a `.sha256` beside it:

```bash
yunetas package -n      # check and show the plan
yunetas package         # -> deb/dist/yuneta-agent-<ver>-<rel>-amd64-<ID>-<VERSION_ID>.deb
```

Each wrapper reads the framework version from `../../YUNETA_VERSION` and the
package release number from `../../RELEASE`. For the details of each format
(install actions, file layout, packaged CLI tools, system configuration), see
[`deb/README.md`](deb/README.md) and [`rpm/README.md`](rpm/README.md).

The files that the packages put outside `/yuneta`, the system files that their
scripts change, and the features that need `sudo` are listed on the page
[Files outside `/yuneta`](https://doc.yuneta.io/files-outside-yuneta)
(`docs/doc.yuneta.io/files-outside-yuneta.md`). Keep that list as short as
possible: some sites install the package as root and do not let `yuneta` use
`sudo`. When a change adds, moves or removes a file outside `/yuneta`, update
the page in the same commit.

## Release packages and SHA256SUMS

The workflow `.github/workflows/release-packages.yml` builds the AMD64
`.deb` and the x86_64 `.rpm` when a GitHub release is published. It uploads
each package with its `<package>.sha256`. A last job joins every `.sha256`
of the release into `SHA256SUMS`. `install.sh` and the operators of
`install-package` read the sha256 of a package there. Since 7.37.2 the
workflow also makes and uploads `yuneta-perf`, the
[package of the benchmarks](#the-package-of-the-benchmarks).

`SHA256SUMS` certifies the package, not what the package was built from. A
package built from an input that somebody changed upstream has a correct
sha256. This is what a release build takes, and how each input is named:

| Input | Where | Pinned by |
|---|---|---|
| This repository and its four submodules | the tag of the release | the commit of the tag |
| External libraries (10 git repositories) | `kernel/c/linux-ext-libs/repos2clone.sh` | `COMMIT_<LIB>` beside each `TAG_<LIB>`, compared after the checkout |
| Submodules of mbedtls, openssl and pcre2 | their parent commit | commit |
| Python modules that generate the sources of mbedtls | `kernel/c/linux-ext-libs/requirements/*.txt` | version and sha256, `pip --require-hashes` |
| The `yunetas` CLI (kconfiglib comes with it) | `pip3 install` of the workflow | **not pinned**: the newest version of PyPI |
| GitHub Actions | `uses:` of the workflow | **not pinned**: a tag (`@v7`, `@v3`) |
| Container images | `image:` of the workflow | **not pinned**: a tag (`debian:13`, `rockylinux:9`) |
| OS packages (`apt-get`, `dnf`) | the workflow | **not pinned**: apt and dnf check the signature of the distribution |

The build stops when an external library or a Python module of the mbedtls
step is not its pin. `scripts/release_pins.sh` checks those pins against
upstream and writes them after a bump. `kernel/c/linux-ext-libs/HACKS.md`
has the steps. Run it with no argument before a tag: it exits 1 when the tag
of a library is not the pinned commit any more. Do not release then: find
out why upstream moved the tag.

A manual run of the workflow (`workflow_dispatch`) on a tag that is already
published builds the packages again and replaces them. The new packages
have other bytes, so each sha256 that an operator copied before does not
match any more. The run builds the revision of the `RELEASE` file of the
tag (`-1`), never a `-2`.

A package that `yunetas package` made on a node has the target of the node
in its name (`yuneta-agent-7.32.6-1-amd64-debian-12.deb`). The packages of
the workflow have a plain name, so the two do not replace each other on a
release. `install.sh` takes the package of the target of its machine first.
Do not upload a node package for a target that the workflow builds (Debian 13
for the `.deb`, Rocky 9 for the `.rpm`).

A package that you upload by hand, for example a `-2` on the same tag or a
riscv64 `.deb`, needs its line in `SHA256SUMS`. Upload the package with its
`.sha256` (made with `sha256sum` in the directory of the package, so that
the line has no directory), then make `SHA256SUMS` again. Do not rebuild
the other packages. Use one of these two ways:

```bash
# 1. The workflow, with the builds skipped
gh workflow run release-packages.yml -f release_tag=7.31.29 -f checksums_only=true

# 2. By hand
mkdir sums && cd sums
gh release download 7.31.29 --pattern '*.sha256'
cat *.sha256 | sort -k2 > SHA256SUMS
gh release upload 7.31.29 --clobber SHA256SUMS
```

## The two packagers

Both packagers stage the same `/yuneta` runtime payload. The payload has the
agent binaries, CLI tools, web server, init scripts, kernel tuning, TLS
certificate management, and a dedicated `yuneta` system user. The packagers
differ only in the packaging format and the install glue of each distro.

| Format | Directory            | Distros                          | Service / sudo glue            |
|--------|----------------------|----------------------------------|--------------------------------|
| `.deb` | [`deb/`](deb/README.md) | Debian / Ubuntu               | `update-rc.d`, `sudo` group    |
| `.rpm` | [`rpm/`](rpm/README.md) | RHEL / Rocky / Alma / Fedora  | `chkconfig`, `wheel` group     |

```
packages/
├── README.md       <- this index
├── templates/      <- shared files: agent config samples, agent units, yuneta-node-uuid, yuneta-node-label, yuneta-agent-cert
├── make-yuneta-perf.sh <- the package of the benchmarks, .deb or .rpm
├── install-yuneta-node-uuid.sh <- the node uuid by hand, on a node without the package
├── install-yuneta-agent-cert.sh <- the agent's own certificate by hand, on a node without the package
├── install-yuneta-root-programs.sh <- the other programs of root of the package by hand, on a node without the package
├── tests/          <- tests of the shared scripts (run them from anywhere)
├── deb/            <- Debian packaging (AMD64/ARM32/ARMhf/RISCV64 wrappers)
└── rpm/            <- RPM packaging (x86_64/aarch64/riscv64 wrappers)
```

Both packagers share `templates/`. They reference it by absolute path from
`$YUNETAS_BASE/packages/templates/`. For this reason, `templates/` stays at
this level and not inside `deb/` or `rpm/`.

## The package of the benchmarks

`make-yuneta-perf.sh` makes the package `yuneta-perf`: the benchmarks of the
SDK (`perf_*`) and `static_binary_test`. They are static programs, to
measure a machine by hand. Run it after `yunetas build`:

```bash
packages/make-yuneta-perf.sh deb   # -> deb/dist/yuneta-perf-<ver>-<rel>-<arch>.deb
packages/make-yuneta-perf.sh rpm   # -> rpm/dist/yuneta-perf-<ver>-<rel>.<arch>.rpm
```

It packs the files that the `install_manifest.txt` of `performance/c/*` and
`utils/c/test-static` name. It puts them in
`/yuneta/development/yunetas/outputs/bin`, the place that they had in the
package of the agent up to 7.37.1. It has no scripts and needs no other
package. It does not install beside a `yuneta-agent` older than 7.37.2, which
has the same files: `apt` and `dnf` say so.

`yunetas package` does not make it. `list-built-packages` does not give it,
and `install-package` and the store of a node do not take it. Install it by hand.
`tests/test-yuneta-perf.sh` tests it with a fake tree:

```bash
packages/tests/test-yuneta-perf.sh
```

## The node uuid

`templates/yuneta-node-uuid` writes the node uuid from the hardware (see its
header). `tests/test-yuneta-node-uuid.sh` tests it against a fake `/sys`.

`install-yuneta-node-uuid.sh` installs it by hand on a node that builds from
source and does not take the package. The script is idempotent (a second run
changes nothing). To make sure that a node is correct, run it again.

`templates/yuneta-node-label` prints the label of a box: its node uuid as a
QR code, the model and the MAC of each wired port, as text or as an SVG (see
its header). It reads `yuneta-node-uuid show` and refuses a uuid that the
hardware does not give. The units do not run it. On a node that builds from
source, run it from the tree: `sudo packages/templates/yuneta-node-label`.
It uses the `yuneta-label-print` in its own directory, so `--print` also
works from the tree. `tests/test-yuneta-node-label.sh` tests it against a
fake `/sys`.

`templates/ylabel` is the short command of the operator, in `/yuneta/bin`:
`ylabel` prints the label of the box with the title `CONTROLLER`, and
`ylabel <title>` with another title. It runs `yuneta-node-label --title
<title> --print` with `sudo`, so the operator runs it without `sudo`. It
takes `/usr/libexec/yuneta/yuneta-node-label`, or the `yuneta-node-label`
in its own directory when that file does not exist. On a node that builds
from source, link it once from the tree:
`ln -s /yuneta/development/yunetas/packages/templates/ylabel /yuneta/bin/ylabel`.
`tests/test-ylabel.sh` tests it with stubs.

`templates/yuneta-label-print` sends a label image (a PNG) to a Brother QL
label printer, through usbfs and without a driver (see its header).
`yuneta-node-label --print` uses it. `tests/test-yuneta-label-print.sh`
compares the bytes that it sends with the bytes of the Brother raster
reference, and gives it fake printer statuses. It needs no printer.

## install-package

`templates/install-package` is the root part of `install-package` of
`yuneta_agent22`. The packages install it as
`/usr/libexec/yuneta/install-package`. `agent22` writes the URL and the
sha256 in `/yuneta/agent/install-package/` and runs
`sudo -n /usr/libexec/yuneta/install-package start`. The program checks the
data, copies it to `/var/lib/yuneta/install-package/`, and starts a
transient unit that downloads, checks and installs the package. Its header
gives the layout, the checks and a `sudoers` line for a site whose `yuneta`
has no `sudo`.

The same program installs a package of the store of the node,
`/yuneta/agent/packages` (`install-stored-package` of `yuneta_agent22`, and
`yunetas install-stored-package`). Then `agent22` writes `file`, the name of
the package in the store, in place of `url`. The unit copies the package from
the store as `yuneta`, with `runuser`, so root opens nothing in a directory
that `yuneta` writes. Then it checks the copy and installs it as it does with
a download.

`tests/test-install-package.sh` tests it as a normal user, in a fake root,
with stubs for `curl`, `systemd-run`, `systemctl`, `apt-get`, `dpkg-deb`,
`dnf`, `rpm` and `journalctl`. It runs the installs from a URL and from the
store. For the downloads that are cut, it runs the real `curl` against
`tests/cutting-https-server.py`, an `https` server on the same machine that does
not finish its answers. `tests/test-install-sh.sh` does the same with the
download of `install.sh`. It tests its check of the sha256 and its install too, with
stubs for the package managers:

```bash
packages/tests/test-install-package.sh
packages/tests/test-install-sh.sh
```

The web server has a test of what the packages say about it. The two scripts
that make the packages read the libraries of nginx from its binary, and write
them as dependencies of the package (after 7.44.0). The test runs that part
with stubs for `objdump`, `ldd` and `dpkg-query`. It also examines the wait of
the unit, and what the install says when nginx cannot run:

```bash
packages/tests/test-package-webserver.sh
```

To see the dependencies of a package that is made:

```bash
dpkg-deb -f packages/deb/dist/yuneta-agent-<version>-<release>-amd64.deb Depends
rpm -qp --requires packages/rpm/dist/yuneta-agent-<version>-<release>.el9.x86_64.rpm | grep '^lib'
```

The user `yuneta` and its groups, in the `postinst` and in the `%post`, have
their own test, with stubs for the commands that change users:

```bash
packages/tests/test-package-groups.sh
```

## The certificates of Let's Encrypt

`templates/copy-certs.sh` is installed as `/yuneta/store/certs/copy-certs.sh`,
and `templates/reload-certs` as the certbot deploy hook
`/etc/letsencrypt/renewal-hooks/deploy/reload-certs`. Both packagers install
the same two files. Root runs both. They read the keys of `/etc/letsencrypt`
as root, and they run everything else as `yuneta` (`setpriv`). Their headers
and the page
[Files outside `/yuneta`](https://doc.yuneta.io/files-outside-yuneta) give
the limit: root still runs files of `/yuneta`.

`tests/test-copy-certs.sh` tests both as a normal user, in a fake root, with
a stub of `setpriv` that writes down the user it runs a command as:

```bash
packages/tests/test-copy-certs.sh
```

`templates/node-certs` is the root half of the certificate commands of the
agent. `tests/test-node-certs.sh` tests it in the same way, with a stub of
certbot: what an issue adds to `certs.list`, and what a delete takes out:

```bash
packages/tests/test-node-certs.sh
```

## fail2ban

`templates/yuneta-fail2ban` enables the jails of the web server at the end of
an install, and makes sure that their bans work. Both packagers install it with
two scripts of `tools/fail2ban/`. `tests/test-yuneta-fail2ban.sh` tests it as a
normal user, in a fake root, with stubs of `fail2ban-client`, `systemctl`, the
firewalls and SELinux:

```bash
packages/tests/test-yuneta-fail2ban.sh
```

`tests/test-fail2ban-cut.sh` tests the command that cuts the open connections
of a banned address, on real connections in a network of its own. It needs
`conntrack` and fail2ban in the machine. If they are not there, it says it and
tests nothing:

```bash
packages/tests/test-fail2ban-cut.sh
```

The triggers of dpkg and rpm that run it have no test in the repository. Test a
change of them with an install in a container that runs systemd: the package and
fail2ban together, and fail2ban after the package.

## The web server

`templates/yuneta-webserver` decides the user of nginx at each start:
`yuneta-web`, the user of the agents, or root (see
[The user of the web server](https://doc.yuneta.io/files-outside-yuneta#files-outside-yuneta-webserver-user)).
`tests/test-yuneta-webserver.sh` tests it in a fake root, with stubs of `id`,
nginx, `setpriv`, `stat` and `chown`: which files it gives to the user of the
agents, and which it does not touch. If this machine has a nginx in
`/yuneta/bin/nginx`, one check runs a second copy of that nginx in the fake
root, on two free ports of the loopback address:

```bash
packages/tests/test-yuneta-webserver.sh
```

`tests/test-yuneta-webserver-as-root.sh` tests it as root, with the real
users, permissions and nginx. It makes users, so it runs only in a container
that is thrown away. After a change of `yuneta-webserver`, `copy-certs.sh` or
`reload-certs`, run it in Debian and in Rocky. Its header has the command.

## The certificate of the agent

`templates/yuneta-agent-cert` makes the own pair of the agent
(`/yuneta/agent/certs/yuneta_agent.{crt,key}`) on the node. It makes a pair in
these cases:

- There is no pair.
- The pair is the pair published with Yuneta up to 7.30.5.
- The script made the pair for another node uuid, for example on a cloned
  disk. `yuneta_agent.uuid` holds the uuid that each pair was made for. The
  script removes the key of the other node. It does not keep it.

For the details, see the header of the script. The units of both agents run
it, after `yuneta-node-uuid`.

`install-yuneta-agent-cert.sh` installs it by hand on a node without the
package, after `install-yuneta-node-uuid.sh` ran. The packages carry no agent
pair. They carry only `certs/controlcenter.crt`.

`install-yuneta-root-programs.sh` (7.34.52) installs by hand, on a node that
builds from source, the system user `yuneta-web` of the web server (7.47.0) and
the other programs of root of the package:
`templates/yuneta-webserver`, `node-certs`, `install-package`,
`yuneta-node-label`, `yuneta-label-print` and `yuneta-fail2ban` (7.43.0) with
its two scripts, in `/usr/libexec/yuneta`. It does not run `yuneta-fail2ban`. It
adds a drop-in to `yuneta-webserver.service` so that the unit runs and reloads
`yuneta-webserver`, unless the unit of the package already does. It also
installs the `copy-certs.sh` of the checkout as the owner of that file, and
says when the certbot hook of the node is another one (7.47.0). It does
not restart the web server, installs no package and changes no mark. It says
which user nginx will run as after the restart, and the command. The build
of the agent warns when one of these programs is not the one of the
checkout. In 7.34.50 and 7.34.51, `install-yuneta-webserver.sh` and
`install-yuneta-package-installer.sh` did this work:

```bash
sudo packages/install-yuneta-root-programs.sh -n    # what it would do
sudo packages/install-yuneta-root-programs.sh       # install
```

`tests/test-yuneta-agent-cert.sh` tests the script in a private directory: a
cloned disk against a fake `/sys`, with `yuneta-node-uuid`. The test also
makes sure of these points:

- `yunos/c/yuno_agent/service/` (`yuneta_agent`, `install-yuneta-service.sh`,
  `remove-yuneta-service.sh`) holds the same three files as the `.deb` and
  the `.rpm`. A node that builds from source installs that copy, and it can
  have either package. Up to 7.34.12 the `.rpm` had its own three files.
- The helper, the postinsts, the `%pre` of the `.rpm`, and the SysV script
  find an agent outside its unit by its `argv[0]`. They find it when its
  executable is replaced, renamed, behind a symlinked `/yuneta`, or
  unreadable. They leave the SysV script alone. For this point, the test runs
  `install-yuneta-service.sh` in a fake root, with stubs for `systemctl`,
  `pgrep` and `su`, and a fake `/proc`. The cases are systemd with and without
  the units, a unit that does not restart, and an old
  `/etc/init.d/yuneta_agent`.
- The helper, both postinsts, and the SysV script with the units start
  `agent22` only when the main agent answers `*list-realms`. A stub of `su`
  gives the answer, and a stub of `sleep` moves the clock of `/proc/uptime`.
  The cases are an answer, no answer in 60 seconds, a main agent that does
  not start, an `agent22` that does not run, and no `ycommand`.
- The two helpers use the SysV tools of the system: `update-rc.d` and
  `invoke-rc.d` on Debian, `chkconfig` and `service` on Red Hat. The test runs
  each helper once with each set of tools.
- The build of the agent gives its warning about the installed scripts
  (`cmake -P`).
