# **Installation**

> **Prerequisites:** Linux with a kernel of **5.19 or later** (or RHEL /
> Rocky / Alma **9**, see [Linux kernel](#kernel-required)), Python 3.7+,
> `sudo` access.
> The full lists of dependencies and licenses are in [Reference](#reference).

Yunetas has two installation methods. Your task decides which method you use:

- **[Quick install](#quick-install)** — a pre-built package. It is a `.deb` on
  Debian and Ubuntu, and a `.rpm` on RHEL, Rocky and Alma. One installer
  supports the two distro families. The package installs the runtime: the
  agent, the CLI tools and the bundled web server. It also installs the Yuneta
  libraries, the headers and the CMake toolchain under
  `/yuneta/development/yunetas/`. By default it installs the developer
  toolchain too. You can then *run* yunos, and you can *compile your own
  projects* against the published runtime. The package does not include the
  source tree of Yuneta.
- **[Build from source](#build-from-source)** — the full source tree. Use this
  method to develop the framework. Use it also to make a runtime with different
  build options. The options are the TLS backend, the modules, the static or
  dynamic link, and the build type. See
  [`yunetas menuconfig`](#configure-menuconfig).

> ℹ️ The PyPI package `yunetas` (`pipx install yunetas`) is the CLI for
> management and builds. Its current version is 1.8.3. It is not the C
> framework runtime, which is at 7.x. The `.deb` contains the two of them. A
> build from source uses the CLI to drive the build.

---

(kernel-required)=
## Linux kernel

Yuneta needs **Linux 5.19 or later**. Its event loop (`yev_loop`) does all its
work with **io_uring**, and it uses these operations of it:

| io_uring | Since | Used for |
|---|---|---|
| `NOP`, `POLL_ADD` | 5.1 | wake-ups, readiness |
| `SENDMSG`, `RECVMSG` | 5.3 | UDP |
| `ACCEPT`, `CONNECT`, `ASYNC_CANCEL` | 5.5 | TCP, stopping events |
| `READ`, `WRITE`, `IORING_SETUP_CLAMP`, the opcode probe | 5.6 | sockets, files, timers, signals, inotify |
| `ASYNC_CANCEL` with `IORING_ASYNC_CANCEL_ALL \| ANY` | **5.19** | stopping the loop: every event still in flight is canceled |
| `SENDMSG_ZC` | 6.1 | zero-copy UDP send, **optional**: probed at start, plain `SENDMSG` without it |

5.19 is the floor because of the stop: a loop cannot cancel what it has in
flight on an older kernel. Below 5.6 a yuno cannot run at all.

| Distribution | Kernel | Yuneta |
|---|---|---|
| Debian 13 (trixie) | 6.12 | ✅ (staging and production nodes) |
| Debian 12 (bookworm) | 6.1 | ✅ (production nodes). The [web server of the package](#package-web-server) does not start there |
| Ubuntu 24.04 and later | 6.8+ | ✅ by its kernel (the development machine runs Ubuntu 26.04, kernel 7.0). No package install is tested there. The [web server of the package](#package-web-server) does not start on 24.04, and on 26.10 it needs `libssl3t64` |
| RHEL / Rocky / Alma 9 | 5.14 | ✅ — Red Hat backports io_uring into its 5.14: on Rocky 9.7 (`5.14.0-611`) every operation above is there, `CANCEL_ALL \| ANY` and `SENDMSG_ZC` included. It is **disabled by default**: [enable it](#io_uring-required) |
| RHEL / Rocky / Alma **8** | 4.18 | ❌ **no io_uring at all**: Yuneta does not run |
| Any other kernel below 5.19 | | ❌ not supported |

A yuno checks this when its loop is created, and on a kernel that does not
have it, it says so and stops at its start (a CRITICAL, then an abort):
*"Linux kernel without io_uring, cannot run yunetas"* when there is no
io_uring at all (or it is disabled), and *"Linux kernel too old for yunetas:
it needs Linux 5.19 or later (or RHEL/Rocky/Alma 9)"*, with `lacks` (the
operation missing) and `kernel` (`uname -r`), when io_uring is there but
lacks one of the operations above. Up to 7.25.21 a yuno started on 5.6 to
5.18 and failed only when it stopped. To check a node before installing:

```bash
uname -r                                 # 5.19 or later (or an EL9 5.14)
sysctl kernel.io_uring_disabled          # must be 0 (RHEL family: see below)
```

(quick-install)=
## Quick install

:::{important}
**One command installs all the software.** It supports the two distro
families: Debian and Ubuntu, and RHEL, Rocky and Alma.

```bash
curl -fsSL https://raw.githubusercontent.com/artgins/yunetas/main/install.sh | sudo sh
```
:::

If the network cuts the download, the installer continues it from the byte
where it stopped, and says so:

```text
[!] The download was cut: it continues at byte 171048960 in 5 s.
```

It stops after 5 attempts in a row with no new byte. Then nothing is
installed, and you can run the command again.

The installer compares the package with the `SHA256SUMS` of its release
(7.31.27 and later) before it installs it. If the sha256 is not the one in
the file, or the file has no line for the package, it stops and installs
nothing:

```text
ERROR: yuneta-agent-7.31.27-1-amd64.deb does NOT have the sha256 of its release: not installed.
       expected 4c3a7a113dc0b7cea6ae5d658534bffeb839ece2e9bbce72a252d3f7030d9790
       got      513beeb430e319415ea6d562d14cb17919f9bd302d8b1a8c29cd4a3feccbe464
```

A release before 7.31.27 has no `SHA256SUMS`. The installer then installs
the package without a check and says so. To refuse such a release, set
`YUNETA_REQUIRE_SHA256=1`, after `sudo`:

```bash
curl -fsSL https://raw.githubusercontent.com/artgins/yunetas/main/install.sh \
  | sudo YUNETA_REQUIRE_SHA256=1 sh
```

If you download a package from a release yourself, compare it with the
`SHA256SUMS` of that release. Run the command in the directory of the
package:

```bash
curl -fsSL https://github.com/artgins/yunetas/releases/download/7.31.27/SHA256SUMS \
  | sha256sum -c --ignore-missing
```

The output is `yuneta-agent-7.31.27-1-amd64.deb: OK` for a good package.

A release can have more than one package for an arch. The packages of the
release workflow have a plain name, for example
`yuneta-agent-7.32.6-1-amd64.deb`, and are built on Debian 13 (the `.deb`)
and Rocky 9 (the `.rpm`). A package made on a node with
[`yunetas package`](#cli-package) has the `ID` and `VERSION_ID` of that node
in its name, for example `yuneta-agent-7.32.6-1-amd64-debian-12.deb`. The
installer takes the package of the `ID` and `VERSION_ID` of its machine
first. If the release has none, it takes the package with the plain name.

The workflow `release-packages.yml` builds the packages once, when the
release is published. A manual run of it on a published tag builds the
packages again and replaces them, with other bytes, and each sha256 that was
copied before stops matching. To add the
line of a package uploaded by hand (a `-2`, a riscv64 `.deb`) to
`SHA256SUMS`, run the workflow with `checksums_only=true`, which builds
nothing:

```bash
gh workflow run release-packages.yml -f release_tag=7.31.29 -f checksums_only=true
```

`packages/README.md` gives the same steps by hand.

`SHA256SUMS` tells you that the package is the one that the workflow built.
It does not tell you what the workflow built it from. Some inputs of the
build are pinned by their content, and some are not:

- Each external library has a tag and a commit in
  `kernel/c/linux-ext-libs/repos2clone.sh`. The build stops when the tag
  does not give that commit.
- The Python modules that the build of mbedtls uses are installed with
  `pip install --require-hashes`: only the files whose sha256 is in a
  requirements file.
- The workflow names its GitHub Actions and its container images by tag,
  not by content. Its `pip install yunetas` (kconfiglib comes with it) has no
  version.
- The OS packages are not pinned. `apt` and `dnf` examine the signature of
  the distribution.

`packages/README.md` has the full list.

(yuneta-perf-package)=
### The package of the benchmarks

The benchmarks of the SDK (`perf_*`) and `static_binary_test` are in a
package of their own since 7.37.2, `yuneta-perf`. They are static programs
that measure a machine. No yuno and no build needs them. Up to 7.37.1 they
were in `yuneta-agent`, and each node had 470 MB more on its disk.

`install.sh` does not install it. If you want to measure a machine, download
the `.deb` or the `.rpm` of `yuneta-perf` from the release and install it:

```bash
# Debian / Ubuntu
curl -fLO https://github.com/artgins/yunetas/releases/download/7.37.2/yuneta-perf-7.37.2-1-amd64.deb
sudo apt install ./yuneta-perf-7.37.2-1-amd64.deb

# RHEL / Rocky / Alma
sudo dnf install https://github.com/artgins/yunetas/releases/download/7.37.2/yuneta-perf-7.37.2-1.el9.x86_64.rpm
```

The programs go to the directory that they had before,
`/yuneta/development/yunetas/outputs/bin`:

```bash
/yuneta/development/yunetas/outputs/bin/perf_timeranger2 --small
```

The package needs no other package, so you can install it on a machine
without Yuneta. It does not go on a node with a `yuneta-agent` older than
7.37.2, because that package has the same files. Upgrade `yuneta-agent`
first. [Benchmarks](benchmarks.md) describes each program.

(package-web-server)=
### The web server of the package

The package brings a web server, nginx, in `/yuneta/bin/nginx`. The other
binaries of the package contain all their libraries. nginx does not: it uses
the OpenSSL, the PCRE2 and the zlib of the distro, and thus gets their security
updates. So the `.deb` of a release does not start its web server on all
distros:

| Distro | OpenSSL of the distro | The web server of the `.deb` |
|---|---|---|
| Debian 13 | 3.5 | Starts |
| Ubuntu 26.04 | 3.5 | Starts |
| Ubuntu 26.10 | 4.0, and 3.5 in the package `libssl3t64` | Starts when `libssl3t64` is installed |
| Debian 12 | 3.0 | Does not start |
| Ubuntu 24.04 | 3.0 | Does not start |

The agents and the tools run on all of them.

The packages after 7.44.0 name the libraries of nginx as dependencies, so the
install on Ubuntu 26.10 brings `libssl3t64`. If the package of the node is
7.44.0 or older, install it by hand:

```bash
/yuneta/bin/nginx/sbin/nginx -v             # the version of nginx, or the library that it does not find
sudo apt install libssl3t64
sudo systemctl restart yuneta-webserver
```

The `.deb` is built on Debian 13, and its nginx uses a function of OpenSSL 3.2
(`SSL_CTX_compress_certs`). No package of Debian 12 or of Ubuntu
24.04 has it. To serve web on such a node,
[build from source](#package-to-source): the build makes an nginx for the
libraries of the node.

When the web server cannot run, the install of a package after 7.44.0 says it,
with the cause:

```text
[postinst] WARNING: the web server cannot run on this node, which serves NO web: /yuneta/bin/nginx/sbin/nginx: error while loading shared libraries: libssl.so.3: cannot open shared object file: No such file or directory
```

systemd starts a web server that fails again, with no limit of starts. In the
`.deb` the wait before each start grows from 2 seconds to 1 minute, in ten
starts (after 7.44.0, with systemd 254 or later). In the `.rpm`, and in older
packages, it is always 2 seconds. After you repair the cause, restart the
service. Then you do not wait for the next start, and the wait is 2 seconds
again.

The nginx of the 7.44.0 `.deb` was tested in a container of each distro of the
table on 2026-12-28.

### Files in the system directories

The package puts almost all its files in `/yuneta`. The files that it puts in
the system directories, the system files that it changes, and the features
that need `sudo` are in [Files outside `/yuneta`](#files-outside-yuneta).

(install-on-a-build-node)=
### Not on a node that builds from source

The installer **refuses** a node that keeps the sources in
`/yuneta/development/yunetas`. It looks for `kernel/` and `.git`. The package
makes the same refusal when you install it by hand.

The package contains libraries, headers and binaries from a different machine.
It puts them in `outputs/` and `outputs_ext/`, the tree that `yunetas build`
owns. After that, the tree is not consistent. New objects link against archives
that a **different glibc** built.

A dynamic link fails with a clear error. A **static** link is worse, because it
resolves the archives with no message. The binary then corrupts its heap at run
time. You get a SIGABRT inside `malloc` some seconds after the start. There is
no framework error before it, and the stack shows unrelated code. This is the
same fault that
[`libc_guard.cmake`](https://github.com/artgins/yunetas/blob/7.48.2/tools/cmake/libc_guard.cmake)
catches at configure time.

You can install the package on such a node. But it must be a decision:

```bash
curl -fsSL https://raw.githubusercontent.com/artgins/yunetas/main/install.sh \
    | sudo YUNETAS_FORCE_OVER_SOURCE=1 sh
```

Put the variable **after** `sudo`. The `sudo` command resets the environment,
so `VAR=1 sudo …` does not reach the scripts of the package. Some nodes are
deliberately a build machine and a package node. For those nodes, make the
permission permanent with a marker file:

```bash
sudo touch /etc/yuneta/allow-package-over-source
# or, with the yunetas CLI 1.7.1+ (it writes the file with sudo -n):
yunetas node-marks set allow-package-over-source
```

`yunetas node-marks show` says whether the node has the mark, and `yunetas
node-marks reset allow-package-over-source` takes it away.

:::{warning}
After you force the install, **build all the software on that node again.
Start with the external libraries**:

```bash
cd /yuneta/development/yunetas
source yunetas-env.sh
cd kernel/c/linux-ext-libs && ./extrae.sh && ./configure-libs.sh
cd /yuneta/development/yunetas
yunetas init
yunetas clean && yunetas build
```

Build the external libraries **first**. If you build the SDK only, the external
libraries of the package stay on the node. This gives the same glibc mismatch.
:::

(version-on-a-build-node)=
### Which version a build node shows

On a node that builds from source, read the version from the **binary**. Do not
read it from the package database.

`dpkg -l` or `rpm -q` can show an older release than `<binary> --version`. On a
build node, this is the correct state. It is not an upgrade that you must do.

The node builds its own SDK, and it already has that code. The package adds
only a version string to the package database.

:::{important}
Do not install the package to make the two numbers agree.

The package contains full trees from the build machine: `/yuneta/bin/nginx`,
`outputs/`, `outputs_ext/` and `tools/`. The build
machine can have a different glibc. Then the package installs a web server that
cannot start on this node. It also installs archives that this node did not
build. After that, you must build all the software again, external libraries
first.

The marker file `/etc/yuneta/allow-package-over-source` removes the refusal. It
does not remove this effect.
:::

(source-node-keeps-package)=
### A source node keeps its package

:::{warning}
Do not remove the package from a node that builds from source. The command
`apt remove yuneta-agent` stops and disables the agents and the web server. It
also deletes each file of the package, and the build put its own files at the
same paths.
:::

The package installs the parts of the system that a build from source does not
install:
- The systemd units of the agents and of the web server.
- The files in `/etc/yuneta`.
- The `sysctl` settings, the PAM limits and the sudoers file.

So each node that runs the agents has the package installed, and a node that
builds from source has it too. On such a node, `dpkg -V yuneta-agent` lists
many changed files. This is the correct state. The package database cannot
tell the two types of node apart. `agent22` tells them apart by the disk of
the node (see [The origin of the runtime of the node](#agent22-runtime-from)).

(package-to-source)=
### Turn a package node into a source node

Run these commands on a node that has the package installed. Run all of them
as the same user: `yuneta`, or your own user (see
[Work with your own user](#own-user)).

```bash
# 1. Put the sources of the installed version over the sparse SDK
yunetas clone-sdk               # CLI 1.5.0+; --main for origin/main
cd /yuneta/development/yunetas

# 2. Install the OS packages for the build (without sudo: the script calls it)
./install-dependencies.sh

# 3. Build: the external libraries first, then the SDK
source yunetas-env.sh
./set_compiler.sh
cd kernel/c/linux-ext-libs && ./extrae.sh && ./configure-libs.sh
cd /yuneta/development/yunetas
yunetas init
yunetas build

# 4. Start the agents that the build installed
yunetas restart-agents
```

Keep the package installed (see
[A source node keeps its package](#source-node-keeps-package)).

The steps of [Build from source](#build-from-source) start with
`git clone`. On a package node that command fails, because the package already
made the directory `/yuneta/development/yunetas` for its sparse SDK. Step 1
puts the repository into that directory. The package gives the directory to
`yuneta`, and git refuses a directory of another user (*"detected dubious
ownership"*). So with your own user, the command first adds the directory to
`safe.directory` of your git configuration, and says so (CLI 1.8.2+).
`yunetas clone-sdk` runs `git init`,
adds the remote, runs `git fetch --tags`, then `git checkout -f` of the tag
of the installed version, and updates the submodules. It reads the version in
`outputs/include/yuneta_version.h`. A CLI older than 1.5.0 does not have the
command: run those git commands by hand.

- `git checkout -f` replaces the files that git tracks, for example `tools/`.
  When the tag is the version of the package, they have the same content, and
  `git status --short` shows nothing.
- Git does not track `outputs/`, `outputs_ext/` and `.config`, so they stay.
  The build replaces `outputs/` and `outputs_ext/`.
- The `.config` of the package is a working configuration. Run
  [`yunetas menuconfig`](#configure-menuconfig) only to change the build options.

Step 1 takes the tag of the installed version, so the sources are the code
that the node runs. For the code in development, use
`yunetas clone-sdk --main` instead. It checks out `origin/main` as the branch
`main`, which `yunetas pull` then updates. With the tag, HEAD is detached,
and `yunetas pull` refuses it: run `git checkout main` before the first pull.

To clone the projects too, use `yunetas clone-project <url>...`. It clones each
one in `/yuneta/development/projects/<name>`, with its submodules, and
registers it. Then `yunetas init` and `yunetas build` process them after the
SDK.

Step 3 builds the external libraries and the SDK. The archives of the package
were built on the build machine, so an SDK build alone links against them (see
[Not on a node that builds from source](#install-on-a-build-node)).

After step 4 the node builds from source. The installer refuses a package over
it, `dpkg -V yuneta-agent` lists the files that the build changed, and
`agent22` refuses `install-package` there (the node builds from source).

This recipe was tested on 2026-12-28 in a clean Debian 13 container: the
package 7.44.0, then all the steps with the sources of 7.44.1. A user of the
group `yuneta` did them, not `yuneta`, with no other command between the steps.
The container has no systemd, so step 4 used a script in the place of
`systemctl`. On the same day, such a user did steps 3 and 4 with 7.44.2 on
Ubuntu 26.10, with systemd, the agents and the web server running.

(source-to-package)=
### Turn a source node into a package node

Do these steps only on a node that has the glibc of the package: Debian 13 for
the `.deb`. On another glibc, the web server of the package does not start.

```bash
# 1. As yuneta: make sure that the source tree holds nothing that you need
cd /yuneta/development/yunetas
git status --short                              # no output
git stash list                                  # no output
git log --branches --not --remotes --oneline    # no output: all commits are pushed
yunetas list-projects                           # these build against the package after this

# 2. As yuneta: move the source tree aside
mv /yuneta/development/yunetas /yuneta/development/yunetas.source-$(date +%Y%m%d)

# 3. Install the package, as in the quick install
curl -fsSL https://raw.githubusercontent.com/artgins/yunetas/main/install.sh | sudo sh

# 4. Make sure that the sparse SDK is back, with no sources
ls /yuneta/development/yunetas                  # LICENSE.txt THIRD-PARTY-NOTICES outputs outputs_ext tools
dpkg -V yuneta-agent                            # no output
```

:::{warning}
Step 3 restarts the agents and the web server. The sites of the node stop for
some seconds.

If the package database already has the version that you install, step 3 does
nothing. apt says *"yuneta-agent is already the newest version"*, and
`/yuneta/development/yunetas` stays missing. Then download the package, compare
it with the `SHA256SUMS` of its release, and install it again:

```bash
cd /var/tmp
curl -fsSLO https://github.com/artgins/yunetas/releases/download/<version>/yuneta-agent-<version>-1-amd64.deb
curl -fsSL https://github.com/artgins/yunetas/releases/download/<version>/SHA256SUMS | sha256sum -c --ignore-missing
sudo apt-get install -y --reinstall ./yuneta-agent-<version>-1-amd64.deb
```
:::

The preinst of the package looks for `kernel/` and `.git` in
`/yuneta/development/yunetas`. After step 2 they are not there, so the package
installs with no force. It puts its sparse SDK at that path again. Its agents,
its web server and its tools replace the ones that the build installed.

The package keeps the `nginx.conf` of the node. The preinst saves it and the
postinst restores it. A node that serves with openresty must move to nginx
first: the preinst of the packages after 7.34.0 refuses it, and the README of
the `.deb` gives the steps.

The tools that the build installed in `/yuneta/bin`, and that the package does
not carry, stay at the version of the build. This command lists them:

```bash
for f in /yuneta/bin/*; do [ -f "$f" ] && ! dpkg -S "$f" >/dev/null 2>&1 && echo "$f"; done
```

The projects of `yunetas list-projects` build against the sparse SDK of the
package after this, and only on the glibc of the package. Keep the moved
source tree until you know that the node works with the package. Then delete
it. After the postinst starts `agent22` again, it refuses `upgrade-agent`
there (the node runs its package).

This recipe was tested on 2026-11-28 in a Debian 13 container: a node that
builds 7.32.4 from source (the recipe above), with openresty chosen and a
changed `nginx.conf`, then steps 1 to 4 to the package 7.32.5 (the packages
up to 7.34.0 carried openresty). The choice of
openresty and the two `nginx.conf` files stayed. `dpkg -V yuneta-agent` showed
no changed file. The tests did not include the `.rpm`.

### Tested on

The command above gets a complete test on a new installation of the OS:

| Distro | Package | Tested |
|---|---|---|
| **Rocky Linux 9** (Blue Onyx) | `.rpm` (EL9, x86_64) | 7.9.11-3 · 2026-08-06 |
| **Debian 13** (trixie) | `.deb` (amd64) | 7.9.11-3 · 2026-08-06 |

The test of Debian 13 uses **a VM and a dedicated server**. This is deliberate.
The faster machine loses a start-up race that the slower machine wins. A snapd
bug in the certbot step stayed hidden for this reason. The test of Rocky also
includes **a reboot**. At that moment firewalld starts for the first time, and
the agent must start without help.

Other releases of the same families can also work, because the script selects
`apt` or `dnf` and does not read the version. There is no test for them.

The test at 7.9.11-3 installed the OS again on the two nodes and did a complete
test. Only for this reason it found two defects. First, the installer took the
**oldest** package of a release, not the newest. Second, the fail2ban filter
matched nothing on a node whose vhost is a single-page app. A node that is
already configured shows neither defect.

A container of the target distro builds each package: **`debian:13`** for the
`.deb` (glibc 2.41) and **`rockylinux:9`** for the `.rpm` (glibc 2.34). This
build base decides if a node can *compile* against the SDK of the package. See
the glibc warning below. It has no effect on the binaries of the package, which
run on any node. The one exception is
[the web server](#package-web-server).

The script does all the work in one run. There is no second step:

- It finds the distro (`apt` or `dnf`) and the architecture.
- **On RHEL, Rocky and Alma**, it enables **EPEL and CRB** first. Those repos
  hold mercurial, ninja-build and the `-devel` and `-static` packages.
  `dnf` cannot install from a repo that it enables in the same transaction.
- It gets the correct package (`.deb` or `.rpm`) from the most recent
  [GitHub Release](https://github.com/artgins/yunetas/releases) and installs
  it. The dependencies then resolve correctly.
- It installs the **full developer toolchain**: git, mercurial, clang, gcc,
  cmake, ninja, wget, pipx and more. The node can then build yunos
  immediately. The script asks no questions and does not stop. It runs from the
  start to the end. To omit the toolchain on a deployment node, use
  `--runtime-only` (`… | sudo sh -s -- --runtime-only`).

Select a version. It must exist as a published Release:

```bash
curl -fsSL https://raw.githubusercontent.com/artgins/yunetas/main/install.sh | sudo sh -s -- 7.5.7
```

> ⚠️ **RHEL, Rocky and Alma must have io_uring enabled.** The `.rpm` contains
> `kernel.io_uring_disabled=0` and applies it in `%post`. If SELinux
> (`Enforcing`) or a host policy keeps io_uring disabled, the agent does not
> start. See the [io_uring requirement](#io_uring-required) below. If the agent
> does not run after the installation, `%post` prints a warning. The warning
> names the cause, io_uring or SELinux. It also gives the `systemctl status`
> and `journalctl` commands for the diagnosis.

You can also download the package from the
[Releases page](https://github.com/artgins/yunetas/releases) and install it.
This installs the runtime and its declared dependencies only. To add the
developer toolchain after that, run
`sudo /yuneta/bin/install-yuneta-dev-deps.sh`, or use the one-line command
above. Run it again to bring the `yunetas` CLI of a node to its last version
(7.34.33+): a `pipx install` of an installed CLI does nothing, so the script
reinstalls it.

```bash
# Debian / Ubuntu
sudo apt install ./yuneta-agent-<version>-<release>-<arch>.deb

# RHEL / Rocky / Alma  (enable EPEL + CRB first so the deps resolve)
sudo dnf -y install epel-release && sudo crb enable
sudo dnf -y install ./yuneta-agent-<version>-<release>.x86_64.rpm
```

You can also build the package yourself, for a different architecture or with
different options. First [build from source](#build-from-source). Then run
`packages/deb/<ARCH>.sh` or `packages/rpm/<arch>.sh`. See
[`packages/README.md`](https://github.com/artgins/yunetas/tree/7.48.2/packages).

The package installs the agent, the CLI tools and the bundled nginx under
`/yuneta/`. It creates the `yuneta` system user. It applies the kernel tuning
and the PAM limits. Then it starts the two agents, each in its systemd unit.

The package also installs a sparse SDK under `/yuneta/development/yunetas/`.
This sparse SDK holds the Yuneta libraries, the headers, the CMake toolchain
and the build `.config` (`outputs/`, `outputs_ext/`, `tools/` and `.config`,
with no sources). This base path is the SAME path as a full source checkout.
Your projects thus compile against the published runtime with no source tree
and with no difference of layout. The full inventory is in
[`packages/README.md`](https://github.com/artgins/yunetas/tree/7.48.2/packages).

> 🔴 **The sparse SDK compiles only on the glibc that built the package.** The
> `outputs/lib/*.a` files of the package are static archives. They reference
> internals of glibc, and the layout of those internals changes between
> releases. If you link new objects against them on a node with a *different*
> glibc, the binary corrupts its heap at run time. You get a SIGABRT in
> `_int_malloc` some seconds after the start, with no framework error before it
> and a stack that shows unrelated code. The **binaries of the package continue
> to work**, because they are self-contained (nginx is not, see
> [The web server of the package](#package-web-server)). Only the *build* fails. Before
> you build on a node, do this test:
>
> ```bash
> cat /yuneta/development/yunetas/outputs/lib/yuneta_libc.stamp   # what built the package
> ldd --version | head -1                                          # what the node has
> ```
>
> If the two values are different, that node is **runtime-only**. Build on a
> different machine and push the binaries with `yunetas sync-binaries`.
> `tools/cmake/libc_guard.cmake` applies this rule at configure time.
> `-DYUNETA_ALLOW_LIBC_MISMATCH=ON` removes the message only. It does not make
> the link safe.
>
> A container of the target distro builds each package. Each package thus
> matches one glibc only:
>
> | Package | Built in | glibc | Nodes that can build on-node |
> |---|---|---|---|
> | `.rpm` (EL9) | `rockylinux:9` | 2.34 | Rocky/Alma 9 |
> | `.deb` (AMD64) | `debian:13` | 2.41 | Debian 13 (trixie) |
>
> Thus **Ubuntu nodes are runtime-only**. Ubuntu 24.04 has glibc 2.39 and
> Ubuntu 26.04 has glibc 2.43, and neither value is 2.41. Debian 12 is
> runtime-only for the same reason. Build for those nodes on a different
> machine and push the binaries. Until **7.8.6-3**, an `ubuntu-22.04` runner
> (glibc 2.35) built the `.deb`. If you have an older package, read its stamp
> and do not use this table.

> ℹ️ **Build options of the published `.deb`.** The Kconfig defaults
> (`alldefconfig`) compile the release asset. These defaults are **GCC**,
> **RelWithDebInfo**, **fully static** binaries and the **OpenSSL** TLS backend
> (mbedTLS is off). All the modules are enabled: console, mqtt, postgres, test
> and modbus. The installation puts the exact configuration at
> `/yuneta/development/yunetas/.config`. Read that file to know the options of
> a given package. For a different combination, build from source and select
> your options with [`yunetas menuconfig`](#configure-menuconfig). Two examples are
> mbedTLS for smaller binaries, and a smaller set of modules.

> ⚠️ **The two agents are systemd units: `yuneta_agent.service` and
> `yuneta_agent22.service`. Start, stop and restart them with `systemctl`.**
> Each unit runs the agent's own daemon (`--start`), whose watcher relaunches
> the agent when it crashes, and writes the watcher's pid for systemd
> (`--pid-file`). The watcher also relaunches an agent or a yuno that the
> OOM killer ends, and the units keep running then (`OOMPolicy=continue`,
> 7.34.22+). With the default of systemd, `stop`, an OOM kill of any yuno
> stopped the main agent's unit. Stopping or restarting a unit does not stop the yunos
> (`KillMode=process`). The units are independent: one agent can be stopped,
> upgraded or fail while the other keeps the node reachable, so never stop
> both at once.
>
> ```bash
> sudo systemctl restart yuneta_agent          # the agent, on its new binary
> sudo systemctl status yuneta_agent yuneta_agent22
> ```
>
> **An agent started by hand runs outside its unit**, and systemd does not
> see it: `systemctl status` says `inactive` while it runs, and nothing starts
> it at the next boot. Do not use `yuneta_agent --start` on a node with the
> units. `--stop` is what the unit's `ExecStop` runs. A binary cannot be
> written over while it runs (`ETXTBSY`): copy the new one beside it, move it
> into place, then restart the unit.
>
> ```bash
> cp yuneta_agent /yuneta/agent/yuneta_agent.new
> mv /yuneta/agent/yuneta_agent.new /yuneta/agent/yuneta_agent
> sudo systemctl restart yuneta_agent
> ```
>
> On a node that builds from source, `yunetas build` installs both agents
> into `/yuneta/agent` and warns when they still run the old binary.
> [`yunetas restart-agents`](#cli-restart-agents) restarts them in order: it
> keeps the running binary, restarts the main agent, checks that it answers,
> and only then restarts agent22.
>
> The unit is named like the SysV script (`/etc/init.d/yuneta_agent`), so
> systemd uses it instead of the unit it generated from the script, and
> `service yuneta_agent ...` reaches it too (the main agent's unit alone,
> `service yuneta_agent22 ...` reaches agent22's). The script stays, and
> under systemd it drives the PAIR of units: `sudo /etc/init.d/yuneta_agent
> start` starts both (agent22 once the main agent is up), `stop` stops the
> main agent alone (agent22, the escape hatch, keeps running, as the SysV
> `stop` always did), `status` reports both. An agent started by hand
> outside its unit is stopped first and started in it. Up to 7.25.21 there was no native unit: an agent
> started by hand was invisible to systemd, and `yuneta_agent22` had no unit
> at all. The web server has its own unit (`yuneta-webserver.service`) and is
> not started or stopped with the agent. It has `OOMPolicy=continue` too
> (7.34.23+): when the OOM killer kills a worker, the master starts a new
> one, and the server keeps its requests in flight.
>
> **How an agent outside its unit is recognized.** The SysV script, the
> packages' install scripts and `install-yuneta-service.sh` look for a process
> named `yuneta_agent` (or `yuneta_agent22`) whose `argv[0]` has that base
> name, the way the agent's own `--stop` finds it. The SysV script has the
> same name, but its `argv[0]` is its shell, so it is not taken. To see what
> they see:
>
> ```bash
> for p in $(pgrep -x yuneta_agent); do
>     printf '%s: ' "$p"; tr '\0' '\n' < "/proc/$p/cmdline" | head -n 1
> done
> # 4120: /yuneta/agent/yuneta_agent      <- the agent
> # 4377: /bin/sh                         <- the SysV script
> ```
>
> Up to 7.30.17 they read `/proc/<pid>/exe` instead. That fails when
> `/yuneta` is a symlink, when the running binary was renamed
> (`yuneta_agent.bak-pre-<version>`), and when root has no `CAP_SYS_PTRACE`
> (a container by default): the agent was then not found, and an `.rpm`
> upgrade left the old agent running.

> ℹ️ **You can build the `.deb` yourself** and not use the published asset.
> See `packages/README.md` for the four wrapper scripts, one for each
> architecture
> ([`AMD64.sh`](https://github.com/artgins/yunetas/blob/7.48.2/packages/deb/AMD64.sh), [`ARM32.sh`](https://github.com/artgins/yunetas/blob/7.48.2/packages/deb/ARM32.sh), [`ARMhf.sh`](https://github.com/artgins/yunetas/blob/7.48.2/packages/deb/ARMhf.sh), [`RISCV64.sh`](https://github.com/artgins/yunetas/blob/7.48.2/packages/deb/RISCV64.sh)). The SDK must be built
> first (next section).
>
> On a machine that builds from source, [`yunetas package`](#cli-package)
> does the whole job. It makes sure that the tree is the tag, with no changes
> and the release configuration. Then it builds the SDK from scratch, runs the
> wrapper of the arch, and names the package with the target of the machine.

### Tests after a fresh install

There are six tests, and they apply to the two distro families. Run them
immediately after the one-line command ends. They find all the faults that
occurred on a new node:

```bash
# 1. The three processes are up (agent, agent22, bundled web server)
ps -ef | grep -E 'yuneta_agent|nginx' | grep -v grep

# 2. They come back after a reboot, and systemd sees them running
systemctl is-enabled yuneta_agent yuneta_agent22 yuneta-webserver
systemctl is-active yuneta_agent yuneta_agent22 yuneta-webserver

# 3. The control channel answers (empty list on a fresh node is correct)
sudo -u yuneta ycommand -c 'list-yunos'

# 4. The CLI runs
sudo -u yuneta yunetas --help

# 5. Core dumps land where the debugger looks for them
cat /proc/sys/kernel/core_pattern      # -> /var/crash/core.%e

# 6. The node uuid comes from the hardware, not from chance
sudo /usr/libexec/yuneta/yuneta-node-uuid show   # source: not "random"

# 7. The agent's certificate is this node's own (7.30.6+)
sudo /usr/libexec/yuneta/yuneta-agent-cert show  # state: own
```

The node uuid is a function of the machine. A reinstall gives the same
uuid, two machines never give the same uuid, and a cloned disk gets its own
uuid on its first start. The control center knows a node by it.

- **A box with an identifier burned into its chip** (an Arm board: the SoC
  serial number, or the devicetree `serial-number`) takes its uuid from it.
  `show` says `source: soc-serial` (or `devicetree-serial`).
- **Any other machine** (an x86 server, a VM) takes it from its DMI uuid
  **and** its lowest permanent on-board MAC, together (`source: machine`).
  One of them is not enough. Two Supermicro servers of one batch gave the
  same DMI uuid, `00000000-0000-0000-0000-0123456789ab`, and up to 7.31.2
  they got the same node uuid. A cloned VM can keep its MAC, but it gets a
  new DMI uuid. A network interface in a bond counts with its own MAC
  (`/sys/class/net/<if>/bonding_slave/perm_hwaddr`), because the kernel
  gives each interface of a bond the MAC of the bond. Up to 7.31.29 such an
  interface did not count, so two servers of one batch with all their
  interfaces in a bond got the same node uuid again.
- `random` means that no identifier was readable: the node works, but a
  reinstall gives it a new identity (`ensure` logs a warning).

The stored file is only the answer written down. When the hardware gives
another uuid, `ensure` replaces the stored uuid, keeps a copy of the old
file and logs a warning: a disk in other hardware, a card added with a
lower MAC, or a uuid made by an older release. `ensure` runs at each start
of the agents, so a node that is already deployed gets the new uuid at the
first start after an upgrade.

For example, the upgrade from 7.31.29 changes the uuid of a server when an
interface in a bond has the lowest on-board MAC of the server. This is true
also when only some interfaces are in a bond. A server whose interfaces in
a bond all have higher MACs than another on-board interface keeps its uuid.
To find the servers with interfaces in a bond, run
`ls /sys/class/net/*/bonding_slave` on each server. At the first start of
the agents after the upgrade, the warning says that the lowest MAC is now
that of an interface in a bond. The control center must then accept the
node again (`accept-node`), and a label printed with the old uuid
(`yuneta-node-label`) must be printed again.

The uuid is kept only when
something is missing at one start and nothing new is here: the chip gives
no value, or the interface the uuid was made from is missing while the DMI
uuid is the same and no new card is present.

```bash
sudo /usr/libexec/yuneta/yuneta-node-uuid show
# hardware: machine -> 8eebab45-a352-8300-9516-fe077f8e0995
# status:   the stored uuid is the one this hardware gives
```

A node installed with 7.29.1 to 7.31.2 gets the uuid of its hardware at its
first `ensure` of 7.31.3 (a new uuid, and its agent key changes too):
restart both agents and every yuno, and accept the node again in each
control center (see below). A uuid set by hand is never changed.
`yuneta-node-uuid unset` goes back to the uuid of the hardware.

A value that the script knows as a placeholder is not an identity, because
all the boxes of the model give it. Example: the devicetree `serial-number`
of an Orange Pi RV2 is `0123456789ABCDEF` on every board, so up to 7.30.2 two
of these boards got the same uuid. A uuid made from a placeholder is
replaced by the uuid of this hardware (here the SoC serial), or by a random
uuid when the box has nothing else. `ensure` keeps a copy
of the old file and logs a warning. Restart both agents and every yuno after
that (see below).

```bash
sudo /usr/libexec/yuneta/yuneta-node-uuid show
# hardware: devicetree-serial gives the stored uuid from a placeholder, no identity: ensure replaces it with soc-serial -> c9936647-...
sudo /usr/libexec/yuneta/yuneta-node-uuid ensure
```

If the chip gives no value at one start (a driver that did not load), the
uuid is kept and `ensure` logs a warning. If it gives another value, this is
other hardware (a cloned card), and the box gets the uuid of its own chip.

In a container `random` is correct: its `/sys` is the host's, so no hardware
is read there. The uuid belongs to the container's hostname, which the file
records: a restart of the container keeps it, and a container with another
hostname makes its own. A container with no hostname records `""`: its uuid
is kept across its restarts, and a copy of it that has a hostname makes its
own. A Docker or Podman container takes its own id as hostname, so a
re-created container is a new node. To keep the identity of a re-created
container, give it a fixed hostname:

```bash
docker run --hostname node-01 -v yuneta-store:/yuneta/store my-yuneta-image
```

There is a limit. Nothing inside a container tells a copy of it from the
same container re-created over its kept store. So two containers that have
the **same** hostname and the same `uuid.json` share the uuid. This occurs
when you commit an image from a container that has a uuid, and then run it
twice as `--hostname node-01`. Before a `docker commit` or a `docker export`,
delete the uuid file. If copies already share a uuid, set a uuid in each
copy (`yuneta-node-uuid set <uuid>`):

```bash
sudo rm -f /yuneta/store/agent/uuid/uuid.json    # in the container, before the commit
```

A board written from a `docker export` is not a container: it starts its own
init in the initial pid namespace. Thus the `/.dockerenv` that it keeps does
not count. The `/run/systemd/container` of an Ubuntu image (it contains
`docker`) does not count either, if `/run` is not a tmpfs. The random uuid
of the container is not the uuid of the board, also with the same hostname:
on its first start the board gets the uuid of its hardware (or a new random
uuid if it has no identifier), keeps a copy of the old file and logs a
warning.

The script finds a container from the pid namespace first. A system that
starts on its own runs in the initial pid namespace, and a container does
not. Thus all processes out of the initial pid namespace are in a container,
also without a marker file: a BuildKit `RUN` step (no `/.dockerenv`, no
`container=`), and containerd or Kubernetes. The marker files
(`/.dockerenv`, `/run/.containerenv`) only give the name. In the initial pid
namespace, only what this start made counts, because an image can keep
files:

- The `container=` in the environment of PID 1 counts.
- `/run/systemd/container` and `/run/host/container-manager` count only if
  `/run` is a tmpfs. Each start with systemd mounts a new tmpfs on `/run`, so
  a file there is from this start.
- `/.dockerenv` and `/run/.containerenv` do not count.
- Of `systemd-detect-virt`, only `wsl`, `openvz` and `proot` count: the
  kernel is their source. The files above can be the source of its other answers.

In the initial pid namespace, the script also compares `/` with the root of
PID 1 (`/proc/1/root`), as `systemd-detect-virt --chroot` does:

- If `/` is not the root of PID 1, this is a chroot. An example is an image
  that you build in a chroot, over an exported or a debootstrapped rootfs.
  The script treats a chroot as a container: the install stores no uuid
  there. A board that you write from that image is not a chroot: it reads
  its hardware, and with no identifier it gets a new random uuid.
- If there is no `/proc` at all, no system started there: this is also a
  chroot.
- If the script cannot look at the root of PID 1, it compares the mount on
  `/` (device and root) in `/proc/1/mountinfo` and `/proc/self/mountinfo`.
  Anybody can read these files. If the mount is not the mount of PID 1,
  this is a container: for example, a container that you start with
  `--pid=host` (Toolbx and distrobox do this). If the mount is the same,
  this is the system.

Only a root with `CAP_SYS_PTRACE` in the initial user namespace can look at
the root of PID 1, and a security module or the container runtime can
refuse it also to that root. The root of Docker has no `CAP_SYS_PTRACE`, and
the root of rootless Podman is in a user namespace. A root that you start
without `CAP_SYS_PTRACE` on the box itself (with `setpriv`, `capsh`, a
`CapabilityBoundingSet=` or a hardened provisioning agent) has the mount of
PID 1 on `/`: the script reads the hardware.

The mount does not tell a chroot from a container. If the script cannot look
at the root of PID 1 and `/` is another mount, the script treats it as a
container, and the marker files give the name.

If `/proc/1/mountinfo` cannot be read either (for example, a security module
refuses both files to a pod that runs with `hostPID`), the mount does not
tell. Then the script uses the capabilities: a root in a user namespace, or a
root without `CAP_SYS_PTRACE`, is a container, and the script does not read
the hardware. Any other user (a root with `CAP_SYS_PTRACE`, or not root) is
the system, and the script reads the hardware.

```bash
# As root: the same question that the script asks
sudo systemd-detect-virt --chroot; echo $?   # 0 = a chroot, 1 = not
# The mount on /, of PID 1 and of this shell: the same two fields = no chroot
awk '$5 == "/" {print $3, $4}' /proc/1/mountinfo /proc/self/mountinfo
```

`systemd-detect-virt --chroot` also fails where root cannot look at the root
of PID 1.

To see what the script finds in a build step, emulate the step without
Docker:

```bash
# As a normal user: a pid namespace of its own and no /.dockerenv,
# as in a BuildKit RUN step
unshare -Upf --mount-proc /usr/libexec/yuneta/yuneta-node-uuid show
# hardware: none read: this is a container (container-other), ...
readlink /proc/self/ns/pid       # pid:[4026531836] = the initial namespace
```

The package's install stores nothing in a container or a chroot
(`ensure --installing`), because the install can be the build of an image
(a `RUN` step of a `docker build` too).
Without systemd, the install also does not start the agents there. Otherwise,
their start stores a uuid in the image. Start them in the container
(`/etc/init.d/yuneta_agent start`). Their first start makes the uuid and the
agent's pair. A container that starts the agents without their units or the
SysV script runs both scripts first, as root and in this order: the pair is
bound to the node uuid (see [the agent's own certificate](#agent-own-certificate)).

```bash
/usr/libexec/yuneta/yuneta-node-uuid ensure
/usr/libexec/yuneta/yuneta-agent-cert ensure
# then the agents, as yuneta
```

The agents and the yunos read the uuid when they start. If the uuid changes
(a disk moved to other hardware, `yuneta-node-uuid set <uuid>`, a random uuid
replaced by the uuid of the hardware, or a uuid made by an older release),
restart both agents and then every yuno: the package
restarts the agents only.

```bash
sudo systemctl restart yuneta_agent; sudo systemctl restart yuneta_agent22
sudo -u yuneta ycommand -c 'kill-yuno'; sudo -u yuneta ycommand -c 'run-yuno'
```

A changed uuid also changes the node for its control centers, which know it
by its uuid and its key. The pair that `yuneta-agent-cert` made is bound to
the old uuid, so the agents' restart makes a new pair and removes the old key
(see [the agent's own certificate](#agent-own-certificate)). This is true
also after `set <uuid>` with the uuid the node had before. Accept the node
again in each control center (1996 and 1997), with its uuid and its new key,
both read on the node after the restart:

```bash
# on the node
sudo /usr/libexec/yuneta/yuneta-agent-cert show      # node: <its uuid>
openssl x509 -in /yuneta/agent/certs/yuneta_agent.crt -noout -pubkey \
    | openssl pkey -pubin -outform DER | sha256sum
# through each control center
accept-node node_id=<its uuid> spki_sha256=<the sha256 read on the node>
```

The script's warning says the same: *"... accept the node again in each
(accept-node node_id=<this uuid> spki_sha256=<its new key>)"*.

When many nodes must be accepted at once, an operator can open an enrollment
in each control center for some minutes instead (7.31.15+,
`open-enrollment minutes=10 max_nodes=20`). It accepts a node with no key
accepted, never a node accepted with another key, so a node whose key
changed still needs `accept-node`.

A node that builds from source does not install the package, so it keeps the
random uuid until it is given the script by hand, from its checkout:

```bash
sudo packages/install-yuneta-node-uuid.sh -n   # what it would do
sudo packages/install-yuneta-node-uuid.sh      # install, and the uuid
```

It does what the package does (the script, root's, and the `ExecStartPre` of
both agent units, as a drop-in) and only what differs, so a second run says
*"Nothing changed"* with the same uuid: that is also how to check any node,
with the package or without it.

(box-label)=
### The label of a box

To print the label of a box, connect a Brother QL label printer to a USB
port of the box. Then run this on the box, as the user `yuneta`, after the
package is installed:

```bash
ylabel                # the label, with the title CONTROLLER
ylabel CONTROLADOR    # the label, with another title
```

`ylabel` runs `yuneta-node-label --title <title> --print` with `sudo`. Do
not type `sudo` before `ylabel`. `ylabel` is in `/yuneta/bin`, which the
user `yuneta` can change, and it asks `sudo` only for the tool in
`/usr/libexec/yuneta`, which is root's file.

The tool itself gives the label as text, as an SVG, or on the printer. Run
it as root:

```bash
sudo /usr/libexec/yuneta/yuneta-node-label --title CONTROLLER
# title:  CONTROLLER
# uuid:   5f3e8a21-0c4b-8d17-9e2a-6b1c0d4e7f90
# short:  5f3e8a21
# source: soc-serial
# model:  ky x1 orangepi-rv2 board
# port:   end0 02:00:00:00:50:94
# port:   end1 02:00:00:00:50:95
# qr:     5F3E8A21-0C4B-8D17-9E2A-6B1C0D4E7F90

# Print the label on the Brother QL label printer that is on a USB port of the box
sudo /usr/libexec/yuneta/yuneta-node-label --title CONTROLLER --print

# Or get the printable label as an SVG, from another machine
ssh <box> 'sudo /usr/libexec/yuneta/yuneta-node-label --title CONTROLLER --svg -' > label.svg
```

A node that builds from source does not have the package. On such a node,
link `ylabel` once from the tree. `ylabel` then uses the
`yuneta-node-label` of the tree, which uses the `yuneta-label-print` of the
tree:

```bash
ln -s /yuneta/development/yunetas/packages/templates/ylabel /yuneta/bin/ylabel
ylabel
```

The SVG needs `qrencode` on the box. `--print` also needs `rsvg-convert`
and `python3`. The package recommends the three, so `apt` installs them by
default. Print `label.svg` from a browser when the box has no printer.

Before the first print on a Brother QL-700, set it to printer mode: hold its
Editor Lite button until the green LED goes off. In Editor Lite mode the
printer is a USB disk and it does not print. Load a 62 mm roll: continuous
tape (DK-22205), or die-cut labels of 62 x 100 mm. The label of a box is
taller than the die-cut labels of 62 x 29 mm.

A field box is known by its node uuid. A central declares the box with it,
and an installer finds the box with it in a list of pending boxes. The uuid
is a hash of the hardware, so it exists only after the box starts with the
package. The label of the maker does not give it. Thus the box makes its own
label, when it is prepared, before it goes to its site.

The tool refuses to make a label in two cases:

- `yuneta-node-uuid show` does not say `the stored uuid is the one this
  hardware gives`. Such a label names another box, or the next `ensure`
  replaces its uuid.
- The source is `random` or `manual` (`set` by hand). A reinstall loses
  both.

A uuid from the `machine` source (an x86 box, a VM) gives a warning. A
network card with a lower MAC changes that uuid.

The label carries these items:

- A QR code with the uuid alone, in upper case. In upper case the QR code
  uses its alphanumeric mode: 25 modules instead of 29, so the modules are
  bigger on the same label. The QR code holds no URL, because the address of
  the server that reads it can change during the life of the box.
- The first 8 characters of the uuid in big type, to say aloud and to find
  in a list.
- The full uuid in lower case, as the system shows it.
- The model, and the MAC of each on-board wired port with its interface
  name. The uuid is a hash and does not give the MACs. The network of the
  site can ask for a MAC.
- The `--title` text, on top.

The SVG is 62 mm wide, a common size of label roll. Its height grows with
the number of ports. Nothing on the label is a secret: the uuid identifies
the box, but it does not authenticate it.

#### How the label gets to the printer

`--print` renders the SVG as a PNG 696 dots wide with `rsvg-convert`. That
is the width that a Brother QL prints on 62 mm tape at 300 dpi. Then it
gives the PNG to `/usr/libexec/yuneta/yuneta-label-print`, which sends the
PNG to the printer. Use `--printer <printer>` instead of `--print` to name
the printer.

`yuneta-label-print` needs no printer driver. It sends the raster protocol
of the printer itself, from the Brother document "Raster Command Reference"
for the QL series. It reaches the printer through `/dev/bus/usb` (usbfs).
Every Linux kernel with USB has usbfs. The kernel of the Orange Pi RV2 has
no `usblp`, the usual driver of USB printers. No vendor gives a printer
driver for riscv64.

The tool asks the printer for its status first. It refuses to print, and
says why, in these cases:

- The printer reports an error, for example no media or a cover that is
  open.
- The roll is not 62 mm wide.
- The label is longer than the die-cut label in the printer.
- The printer is not a Brother QL with 720 pins (the QL-700 is the one
  that is tested).

Then it sends the label and waits until the printer says "printing
completed". The printer cuts the label.

The `yuneta-label-print` command line:

```bash
# The status of the printer
sudo /usr/libexec/yuneta/yuneta-label-print --status
# model:  QL-700
# media:  continuous 62 mm
# errors: none

# Print any PNG 696 dots wide or narrower (a narrower one is centered)
sudo /usr/libexec/yuneta/yuneta-label-print label.png

# Name the printer: /dev/usb/lpN (usblp), /dev/bus/usb/BBB/DDD (usbfs)
sudo /usr/libexec/yuneta/yuneta-label-print --printer /dev/bus/usb/001/007 label.png

# Keep the bytes for the printer in a file, without a printer
/usr/libexec/yuneta/yuneta-label-print --printer file:label.bin --media continuous-62 label.png
```

(agent-own-certificate)=
### The agent's own certificate

The agent serves `/yuneta/agent/certs/yuneta_agent.{crt,key}` on its secure
port (`wss://...:1993`). Up to 7.30.5 that pair came with the agent, the same
on every node, and its key was published with the source. Since 7.30.6 each
node makes its own: `yuneta-agent-cert ensure` (the package's install, both
agents' units before each start, after `yuneta-node-uuid ensure`, and the
agent's build on a node that builds from source) makes a pair when there is none or when it is the published one,
keeping a copy of the old files, and keeps any other pair. The new pair is EC
P-256, valid from 2000 to 2126, named `yuneta_agent.yuneta.io` (the name the
clients already check) with the host's name in its SAN.

**An agent without its pair keeps running.** Its secure port does not
listen, and it says why once (the ERROR of the missing file, then *"TLS server
without its TLS context: not listening, trying again"*). 1991 still serves
`ycommand`, and the agent still manages its realms and yunos. The port opens
by itself when the pair is there (the next try, 60 s at most), or at once
with `reload-certs`. Up to 7.30.17 the agent exited with code 0, and only a
start by hand brought it back:

```bash
sudo /usr/libexec/yuneta/yuneta-agent-cert ensure
ycommand -c 'command-agent service=agent_secure_port command=reload-certs'
```

Since 7.30.10 the same pair is also **who the node is to its control center**:
the agent presents it as the client certificate of its link, and the control
center pins the node's uuid to its key once an operator accepts it
([`controlcenter`](yunos/controlcenter.md), "Each node's key"). A new pair
(another key) is a node the control center has to accept again. Since 7.30.11
that key is also the agent's login to its control center: a node needs no
token in its agent's json. To read the
key the control center will show for a node (`spki_sha256`):

```bash
openssl x509 -in /yuneta/agent/certs/yuneta_agent.crt -noout -pubkey \
    | openssl pkey -pubin -outform DER | sha256sum
```

So a **copy of a node must not keep its key**: a disk or SD copied from a box
that already started, a VM template, a `docker commit` of a started
container. If it keeps it, every copy presents the same key, and any of them can
claim the node of another. Each pair that `yuneta-agent-cert` makes is bound
to the node uuid it was made for, written beside it in
`/yuneta/agent/certs/yuneta_agent.uuid`. A copy whose hardware gives
another identifier gets its own node uuid on its first start
(`yuneta-node-uuid`, which runs first), so `ensure` finds a pair made for
another uuid (`state: cloned`): it makes a new pair and logs a warning. It keeps a copy of the old certificate (it is public), but **not of
the old key**: that key is the other node's login, so it is overwritten and
removed. Both agents' units run `ensure` (the two agents serve the same pair,
and the script locks, so their runs do not overlap), so neither serves the copied
key. Restart both agents if they were already running, and accept the copy's
key in the control center as a new node's. A pair made by an earlier version has no
`yuneta_agent.uuid`: `ensure` binds it to the node uuid it finds, so take
the image after one `ensure` of this version. A pair that the script did not
make (a certificate of your own CA) is never bound and never replaced.

**A copy that keeps the uuid keeps the key**, and nothing warns. That is the
case when:

- The box has no hardware identifier (`source: random` in `uuid.json`, not in
  a container): the copy keeps the random uuid.
- The copy has the same identifier: a VM copied with its SMBIOS uuid, or a
  filler DMI uuid that the script does not know as a placeholder.
- The copy was made before the first `ensure` of 7.30.15: the pair has no
  `yuneta_agent.uuid`, and its first `ensure` binds it to the copy's uuid.
- The node builds from source and does not have `yuneta-node-uuid`
  (`install-yuneta-node-uuid.sh`): its uuid is the random one that
  `node_uuid()` wrote, and the copy carries it.

Give such a copy its own uuid before its agents start (or restart them
after), then make its pair, as root:

```bash
cat /proc/sys/kernel/random/uuid                     # a new uuid
/usr/libexec/yuneta/yuneta-node-uuid set 7d3f0a52-9c1e-4b8a-a6d4-2e5f8c1b9a03
/usr/libexec/yuneta/yuneta-agent-cert ensure         # state: cloned -> a new pair
```

Then accept the copy as a new node, with its uuid and its key (see above).
On a node that builds from source, run `install-yuneta-node-uuid.sh` first.

```bash
sudo /usr/libexec/yuneta/yuneta-agent-cert show
# state:   cloned
# node:    16b087c8-46c2-8d38-8928-ea7a11521ec6
# bound:   ab81a85f-a234-8d07-9345-928dbac002e6
#          a pair made for another node uuid (a cloned disk): run 'ensure'
sudo /usr/libexec/yuneta/yuneta-agent-cert ensure
# WARNING: the agent's pair was made for node uuid ab81a85f-..., and this
# node is 16b087c8-... (a cloned disk or image): a new pair (sha256 ...), the
# old certificate kept and its key removed (it is the other node's login) ...
```

```bash
sudo /usr/libexec/yuneta/yuneta-agent-cert show
# state:   public   -- the published pair: 'ensure' replaces it
sudo /usr/libexec/yuneta/yuneta-agent-cert ensure
sudo systemctl restart yuneta_agent; sudo systemctl restart yuneta_agent22   # both serve the new pair
```

A node that builds from source gets the units' step by hand, as for the uuid
(a drop-in `zz-yuneta-agent-cert.conf` in both units: systemd runs drop-ins
in the order of their names, so it runs after `yuneta-node-uuid.conf`. The
`yuneta-agent-cert.conf` of up to 7.30.14 ran before it and is removed):

```bash
sudo packages/install-yuneta-agent-cert.sh -n   # what it would do
sudo packages/install-yuneta-agent-cert.sh      # install, and the pair
```

It refuses a node without `/usr/libexec/yuneta/yuneta-node-uuid`: run
`install-yuneta-node-uuid.sh` first. A `git pull` does not update the
installed scripts or the drop-ins. The agent's build (`yunetas build`) warns
when they are not the checkout's, and tells you to run both installers
again:

```
CMake Warning: /usr/libexec/yuneta/yuneta-agent-cert is not this tree's;
  /etc/systemd/system/yuneta_agent.service.d/yuneta-agent-cert.conf is of
  7.30.14 (it runs before the node uuid).  From this checkout, as root, one
  after the other: packages/install-yuneta-node-uuid.sh, then
  packages/install-yuneta-agent-cert.sh
```

It also warns when only one of the two scripts is installed: the pair is
bound to the node uuid, so each one needs the other.

The same build compares `/etc/init.d/yuneta_agent` with the checkout's SysV
script (`yunos/c/yuno_agent/service/yuneta_agent`). Without the units, this
script starts the agents, and the script of up to 7.30.15 does not run
`yuneta-node-uuid` or `yuneta-agent-cert`. The warning tells you to run the
service helper, which replaces it:

```
CMake Warning: /etc/init.d/yuneta_agent is not this tree's (without the
  units it starts the agents, and up to 7.30.15 it ran neither
  yuneta-node-uuid nor yuneta-agent-cert).  As root:
  /yuneta/agent/service/install-yuneta-service.sh (it keeps the old one
  beside it, and starts or restarts both agents)
```

```bash
sudo /yuneta/agent/service/install-yuneta-service.sh
# /etc/init.d/yuneta_agent replaced by this agent's, the old one kept as
#   /etc/init.d/yuneta_agent.20261108120000.bak
```

The old script stays beside the new one, not executable, so no init system
runs it. Then the helper restarts the units, but only where
`yuneta_agent.service` exists, as the SysV script decides. On a node without
the units it enables and starts the SysV script, also under systemd. Up to
7.30.16 a systemd without the units was enough: the helper stopped the
agents that ran outside, failed to restart a unit that does not exist, and
left them stopped with exit 0. Now, when a restart fails, the helper says so
and exits 1.

The helper restarts `yuneta_agent22` only when the main agent answers
`*list-realms` on its local url, in 60 seconds or less. The units are
`Type=forking`, so a successful restart proves only that the process forked.
If the main agent does not restart or does not answer, a running
`yuneta_agent22` stays on its old binary: it is the way into the node. A
`yuneta_agent22` that does not run is started, because it has nothing to
keep. The SysV script with the units (`start`, `restart`) waits the same
way. The postinst of the packages also waits the same way.

Since 7.34.13 the `.deb` and the `.rpm` carry the same SysV script and the
same two helpers. The helpers use `update-rc.d` and `invoke-rc.d` on Debian,
and `chkconfig` and `service` on Red Hat. Up to 7.34.12 the `.rpm` had its
own script, so each build on a Red Hat node that builds from source gave this
warning, and the helper that it named needed the Debian tools. The common
script is the one of the `.rpm`, so on such a node the warning stops at the
first build of 7.34.13.

On a Debian node that builds from source, the first build of 7.34.13 gives
the warning once, because the script changed. With the units, the script
starts nothing, so you can copy it without a restart of the agents:

```bash
sudo install -m 0755 /yuneta/agent/service/yuneta_agent /etc/init.d/yuneta_agent
```

A client that trusted the old certificate to reach a node's port 1993 needs
the node's new one -- it is public, copy it (a node whose agent serves a
certificate of a public CA on 1993, set in its json, is not concerned):

```bash
scp yuneta@node:/yuneta/agent/certs/yuneta_agent.crt ~/.yuneta/certs/node.crt
yunetas register-node node --url wss://node:1993 \
    --ssl-trusted-certificate ~/.yuneta/certs/node.crt \
    --ssl-server-name yuneta_agent.yuneta.io
```

If the node must **build** software, do the glibc-stamp test above too.

One result looks like a fault and is correct: on RHEL,
`certbot-renew.timer` is `enabled` but `inactive` until the next boot. And
one is a fault even if the agent answers: `systemctl is-active yuneta_agent`
answering `inactive` while `ps` shows the agent means it was started by hand,
outside its unit (see above). After a restart of a unit, its journal says
*"Found left-over process ... in control group"* for the yunos the agent
launched: they are meant to survive the agent, and that is the line saying
so.

(installation-source-node-root-programs)=
### The programs of root of a node that builds from source

The package installs the programs of root of a node in `/usr/libexec/yuneta`.
A node that builds from source keeps the package of its setup, so it has old
copies of them, or none. Install them from the checkout, as root:

```bash
cd /yuneta/development/yunetas
sudo packages/install-yuneta-root-programs.sh -n      # what it would do
sudo packages/install-yuneta-root-programs.sh         # install
sudo systemctl restart yuneta-webserver.service       # when the script says so
```

The script installs these programs, root's, with mode `0755`:

| Program | What runs it |
|---|---|
| `yuneta-webserver` | The unit `yuneta-webserver.service` (7.34.48+). It starts nginx as its own user, `yuneta-web` (7.47.0+), when the configuration of nginx allows it. Else it starts nginx as the user of the agents, or as root. |
| `node-certs` | The certificate commands of the agent (7.34.48+): `issue-cert`, `renew-certs`, `delete-cert` and the others. It runs certbot. |
| `install-package` | `yunetas install-stored-package`, on a node with the mark `allow-package-over-source` (`yunetas node-marks`). agent22 refuses a package on a node that builds from source. |
| `yuneta-node-label`, `yuneta-label-print` | The operator, by hand: the label of a box. |
| `yuneta-fail2ban` | The operator, by hand, and the install of the package (7.43.0+). It turns on the fail2ban jails of the web server. Two scripts that it runs are installed with it. |

`yuneta-node-uuid` and `yuneta-agent-cert` are not in the list. They make the
identity of the node, so their own scripts install them and run them (above).

Without the first two programs, nginx runs as root, the agent refuses to
change the configuration of the web server, and the agent cannot run
certbot. So the script also adds the drop-in
`/etc/systemd/system/yuneta-webserver.service.d/zz-yuneta-webserver.conf`,
which makes the unit run and reload `/usr/libexec/yuneta/yuneta-webserver`. It does not
restart the web server, because a restart cuts the sites for a moment. It
says which user nginx runs as now, and which user it will run as after the
restart:

```
[+] install /usr/libexec/yuneta/yuneta-webserver (root:root 0755)
[+] install /usr/libexec/yuneta/node-certs (root:root 0755)
[+] install /usr/libexec/yuneta/install-package (root:root 0755)
[i] /usr/libexec/yuneta/yuneta-node-label is current
[i] /usr/libexec/yuneta/yuneta-label-print is current
[+] make the system user yuneta-web (the web server)
[+] install /yuneta/store/certs/copy-certs.sh (of its user: a file of /yuneta)
[+] install /etc/letsencrypt/renewal-hooks/deploy/reload-certs (the one there is of an earlier package, not changed)
[+] write /etc/systemd/system/yuneta-webserver.service.d/zz-yuneta-webserver.conf
[i] systemctl daemon-reload
[i] yuneta-webserver.service runs: /usr/libexec/yuneta/yuneta-webserver run
[i] nginx runs now as: root
[i] nginx would run as: yuneta-web
[!] The web server runs as before until it restarts. The restart cuts
    the sites for a moment:
      sudo systemctl restart yuneta-webserver.service
[i] this node builds from source, with no /etc/yuneta/allow-package-over-source: it takes no package
```

Since 7.47.0 the script also makes the system user `yuneta-web`, and installs
the `copy-certs.sh` of the checkout, as the owner of that file. An older
`copy-certs.sh` closes again the keys that the web server opened. The script
also installs the certbot hook of the checkout in place of the one of an
earlier package. Up to 7.46.0 that hook ran the nginx of `/yuneta` as root,
and nginx does not run as `yuneta-web` while a hook does it. A hook that
somebody changed stays, because it is a configuration file. The script then
gives two commands: one to see the difference, and one to install the hook.

Build and restart the agent of 7.47.0 before you restart the web server. An
older agent cannot reload a nginx of `yuneta-web`, so a renewed certificate
waits for the certbot hook or for a reload by hand.

nginx runs as `yuneta-web` only when its configuration allows it: every vhost
reads its certificate from the store (`/yuneta/store/certs/`), and the other
users can read what it serves. Otherwise "would run as" gives `yuneta:` or
`root:` with the reason, and nginx runs as that user after the restart. See
[The user of the web server](#files-outside-yuneta-webserver-user) for what to
do with each reason. The script also names
the tools of `install-package` that the node does not have (`systemd-run`,
`runuser`, `curl`, and `dpkg-deb` with `apt-get`, or `rpm` with `dnf`). It
installs no package and changes no mark.

A `git pull` does not update the installed programs. The build of the agent
warns when one is not the one of the checkout, when one is missing, or when
the unit does not run `yuneta-webserver`:

```
CMake Warning: /usr/libexec/yuneta/node-certs is not this tree's.  From this
  checkout, as root: packages/install-yuneta-root-programs.sh (-n: what it
  would do)
```

Run the script again then. A second run changes nothing and says so. When
the package of the node is 7.34.48 or later, its unit already runs
`yuneta-webserver`, and the script removes its own drop-in. In 7.34.50 and
7.34.51 two scripts did this work, `install-yuneta-webserver.sh` and
`install-yuneta-package-installer.sh`. Since 7.34.52 there is this one.

### Logs and banning

The package also configures the logs of the web server. nginx does not rotate
its logs, and it does not ban an attacker.

**The rotation is automatic.** `/etc/logrotate.d/yuneta` rotates the access log
and the error log of the web server of the node, one time each day. It keeps 30
compressed files. Without this rotation, those files increase in size for the
full life of the node. nginx has no rotation function. It can only open its
files again when it receives a signal. logrotate skips a log whose directory
a group other than root can write. The package keeps `/yuneta/bin/nginx/logs`
setgid, but not writable by the group (7.34.7+).

**The ban function is ON since 7.43.0.** Two jails of fail2ban ban a client
that probes the node for `.php` paths, `.env`, `.git` or the WordPress paths. A
Yuneta node serves none of these, thus such a request cannot be an error. The
package sets the jails up at the end of the install. It also installs `nftables`
and `iptables`, because without the command of the ban action fail2ban counts
the bans and applies none. Where firewalld applies the bans (RHEL, for
example), each ban also cuts the connections that the address has open
(7.45.0+), with `conntrack`.

To see the jails and to make sure that their bans work:

```bash
sudo /usr/libexec/yuneta/yuneta-fail2ban check
```

```text
yuneta-fail2ban: jail sshd: on, 0 banned now, action nftables
yuneta-fail2ban: jail yuneta-nginx-probe: on, 1 banned now, action nftables
yuneta-fail2ban: jail nginx-botsearch: on, 0 banned now, action nftables
```

If `check` names something that is wrong, `setup` corrects it, and installs what
is missing:

```bash
sudo /usr/libexec/yuneta/yuneta-fail2ban setup
```

If you do not want the package to configure fail2ban on a node, make this file
before the install:

```bash
sudo mkdir -p /etc/yuneta
sudo touch /etc/yuneta/no-fail2ban-setup
```

If the package already set it up, turn the jails off. An upgrade does not turn
them on again:

```bash
sudo rm /etc/fail2ban/jail.d/zz-yuneta-nginx-enabled.conf
sudo systemctl reload fail2ban
```

On RHEL, Rocky and Alma, the package does not start firewalld, and the ban
action needs it. After you open the ports of the node and start firewalld, run
`setup`.

**A third party can make the jail ban one of your users.** The filter reads
what was asked for, not who caused the request. A web page or an email that a
user of the node opens can contain three images such as
`<img src="https://your-node/x.php">`. The browser of the user asks for them
from the address of the user, and the jail bans that address for one day, with
everybody behind it. No field of `access.log` shows the difference from a
scanner, so the filter cannot be made safe against this. If your users come
from known addresses (the office, the VPN), add them to `ignoreip` in the same
`zz-` file:

```bash
printf '[yuneta-nginx-probe]\nenabled = true\nignoreip = 127.0.0.1/8 ::1 198.51.100.0/24\n[nginx-botsearch]\nenabled = true\nignoreip = 127.0.0.1/8 ::1 198.51.100.0/24\n' \
    | sudo tee /etc/fail2ban/jail.d/zz-yuneta-nginx-enabled.conf
sudo systemctl reload fail2ban
sudo fail2ban-client get yuneta-nginx-probe ignoreip
```

The `ignoreip` of a jail replaces the list of `[DEFAULT]`, so repeat the
loopback addresses. To release a client that was banned this way:

```bash
sudo fail2ban-client set yuneta-nginx-probe unbanip 203.0.113.7
```

On a node whose users connect from any address, the risk stays while the jail is
on. If you do not accept that risk, turn the jail off there.

The full detail is in
[`packages/deb/README.md`](https://github.com/artgins/yunetas/blob/7.48.2/packages/deb/README.md).

---

(build-from-source)=
## Build from source

The seven steps below install the full SDK at `/yuneta/development/yunetas`,
the same path on every node (see the layout contract in step 5). The SDK holds
the sources, the build dependencies and the tools.

### 1. Create the `yuneta` user

```bash
sudo adduser yuneta
sudo mkdir /yuneta
sudo chown yuneta:yuneta /yuneta
sudo chmod 2775 /yuneta
```

Close the session. Then start a new session as the `yuneta` user for the other
steps, or [work with your own user](#own-user).

The mode `2775` (`drwxrwsr-x`) makes `/yuneta` setgid and writable by the
group `yuneta`. A file or a directory made below it takes the group `yuneta`,
and a new directory is setgid too. The packages set the same bits on each
directory of `/yuneta` (7.34.6+). The log directory of the web server is the
exception (7.34.7+). It is setgid, but not writable by the group.

(own-user)=
#### Work with your own user

On a development machine you can do every step with your own user, and not
with `yuneta`. Add your user to the group `yuneta`:

```bash
sudo usermod -aG yuneta "$USER"
echo 'umask 002' >> ~/.profile
```

Then close your session and start a new one. `id` must show the group
`yuneta`.

With the usual umask `022`, git and the editors make files and directories
that the group cannot write. The yunos give each file and directory its mode,
so the umask does not change them.

It works with the package installed too, although the package gives the files
of `/yuneta` to `yuneta` and its units run the agents as `yuneta` (SDK 7.44.2
and CLI 1.8.2, or later). The build replaces the files that it installs, which
is possible for a member of the group. The files that it makes are yours. Each
other file keeps its owner, also the private key of the agent.
[`yunetas restart-agents`](#cli-restart-agents) restarts the agents with
`sudo`, and they run as `yuneta` again. Up to 7.44.0, the build stopped with
*"Permission denied"* in nginx and with *"file INSTALL cannot set
permissions"* in the skeletons and in the agent.

Do not add a user to the group `yuneta` if that user cannot already be root.
A member of the group can change files that root runs. The page
[Files outside `/yuneta`](#files-outside-yuneta-root-run) lists them.

### 2. Install OS packages

The repo contains a helper script. It installs all the packages below, the
`yunetas` CLI (its `yunetas menuconfig` brings kconfiglib), and `myst-plain-lint`, the
plain-English check of the docs. It also installs the tools of
[the JavaScript part](#install-js-tools). It reads `/etc/os-release` to find the
distro family: Debian and Ubuntu, or RHEL, Rocky, Alma and Fedora. It is in
the repo, so clone it first (step 4), then return to this step:

```bash
cd /yuneta/development/yunetas
./install-dependencies.sh
```

Run it as the user that builds, without `sudo`. The script calls `sudo` for the
package manager, and installs pipx, the CLI and `myst-plain-lint` in your
`~/.local`. When you run it with `sudo`, these three still go to your
`~/.local`, not to that of root. Up to 7.34.11 they went to `/root/.local`.

(install-js-tools)=
#### Node.js and mystmd

The web apps, `gobj-js` and `gobj-ui` need Node.js 22.22.2 or later. The docs
need `mystmd`. Since 7.44.3, the script installs both by default:

- [nvm](https://github.com/nvm-sh/nvm), the version manager of Node.js, in your
  `~/.nvm`. It adds its lines to your `~/.bashrc`.
- The LTS version of Node.js, with nvm. If you have a Node.js that is new
  enough, the script keeps it.
- `mystmd`, with `npm install -g`.

Open a new terminal after the script, then make sure that they answer:

```bash
node --version
myst --version
```

The C build does not need them. On a server that builds only C, leave them out:

```bash
./install-dependencies.sh --no-js
```

The option `--js` asks for them by name. It does the same as no option, so use
it in a script of yours that must say what it installs:

```bash
./install-dependencies.sh --js
```

If the machine has the rest already, install only this part (since 7.44.5). The
script installs no package of the distro and no CLI, and it does not call
`sudo`. It needs `curl`, and Node.js needs `libatomic` (the package
`libatomic1` on Debian and Ubuntu), which `gcc` brings:

```bash
./install-dependencies.sh --only-js
```

If you write more than one of these options, the last one counts.

If this part fails, the script says it and installs the rest. With `--only-js`
there is no rest, and the exit code is 1. Node.js has no
official binary for some machines, for example riscv64. There, the script does
not build Node.js from source, because that takes hours.

With an older copy of the script, install them by hand:

```bash
curl -fsSL https://raw.githubusercontent.com/nvm-sh/nvm/v0.42.0/install.sh | bash
# In a new terminal:
nvm install --lts
npm install -g mystmd
```

#### The packages of the distro

To run the package manager yourself, select your distro below.

::::{tab-set}

:::{tab-item} Debian / Ubuntu

```bash
sudo apt -y install --no-install-recommends \
  git mercurial make cmake ninja-build \
  gcc clang g++ \
  python3-dev python3-pip python3-setuptools \
  python3-tk python3-wheel python3-venv python3-websockets \
  libjansson-dev libpcre2-dev liburing-dev \
  zlib1g-dev libssl-dev \
  perl dos2unix tree curl wget \
  postgresql-server-dev-all libpq-dev \
  kconfig-frontends telnet pipx \
  patch gettext fail2ban rsync gh \
  build-essential pkg-config ca-certificates linux-libc-dev

pipx install yunetas
```

:::

:::{tab-item} RHEL / Rocky / Alma / Fedora

Some packages are in **EPEL**: mercurial, ninja-build, telnet, fail2ban, gh
and python3-wheel. One package is in **CRB (CodeReady Builder)**:
liburing-devel. Enable the two repos first. Fedora has neither repo, thus omit
this step on Fedora:

```bash
sudo dnf -y install epel-release
sudo crb enable        # or: sudo dnf config-manager --set-enabled crb
```

Then install the packages. The names below are the RHEL names for the Debian
list:

```bash
sudo dnf -y install \
  git mercurial make cmake ninja-build \
  gcc clang gcc-c++ \
  python3-devel python3-pip python3-setuptools \
  python3-tkinter python3-wheel python3-websockets \
  jansson-devel pcre2-devel liburing-devel \
  zlib-devel openssl-devel \
  perl dos2unix tree wget \
  libpq-devel \
  telnet \
  patch gettext fail2ban conntrack-tools rsync gh \
  pkgconf-pkg-config ca-certificates glibc-devel kernel-headers \
  glibc-static libstdc++-static libxcrypt-static \
  rpm-build

python3 -m pip install --user pipx
python3 -m pipx install yunetas
```

No repo of RHEL 9 or its clones has pipx: EPEL 9 removed it in 2026. So pip
installs it for your user, in `~/.local`. On Fedora, `sudo dnf -y install pipx`
installs it from the distro.

(io_uring-required)=

> ⚠️ **RHEL and Rocky disable io_uring. Yuneta does not run until you enable
> it.** The event loop of Yuneta (`yev_loop`) uses Linux **io_uring** for all
> its work. RHEL 9, Rocky 9 and Alma 9 set `kernel.io_uring_disabled=2`, which
> disables io_uring completely. This value is a hardening default. Thus every
> yuno aborts at the start, and all the tests fail with
> *"Subprocess aborted"*. Enable io_uring:
>
> ```bash
> # Persist across reboots (production):
> echo 'kernel.io_uring_disabled = 0' | sudo tee /etc/sysctl.d/99-yuneta-iouring.conf
> sudo sysctl --system
>
> # Or just for the current boot:
> sudo sysctl -w kernel.io_uring_disabled=0
> ```
>
> The values are `0` for all users, `1` for `CAP_SYS_ADMIN` or the members of
> the `io_uring` group, and `2` for fully disabled. `2` is the default on RHEL
> and Rocky. Debian and Ubuntu set `0`, thus only the RHEL family needs this
> step. To make sure that the value is correct, run
> `sysctl kernel.io_uring_disabled`.
>
> **SELinux is a second and independent control.** The sysctl can be `0`, and an
> `Enforcing` policy can still deny `io_uring_setup(2)` to a confined service.
> The agent then aborts. If the agent does not start and io_uring is enabled,
> read `getenforce` and the audit log (`ausearch -m AVC -ts recent`).

> ℹ️ **A static build needs static archives.** The default configuration is
> `CONFIG_FULLY_STATIC=y`. The link then needs `libc.a`, `libstdc++.a` and
> `libcrypt.a`. On RHEL, `glibc-static`, `libstdc++-static` and
> `libxcrypt-static` supply them, all in CRB. On Debian they are inside `libc6-dev` and
> `build-essential`, thus the Debian list does not show them.

```{dropdown} Debian → RHEL package name mapping
| Debian / Ubuntu                  | RHEL / Rocky / Alma / Fedora            |
|----------------------------------|-----------------------------------------|
| `g++`                            | `gcc-c++`                               |
| `python3-dev`                    | `python3-devel`                         |
| `python3-tk`                     | `python3-tkinter`                       |
| `python3-venv`                   | *(ships with `python3`, no package)*    |
| `libjansson-dev`                 | `jansson-devel`                         |
| `libpcre2-dev`                   | `pcre2-devel`                           |
| `liburing-dev`                   | `liburing-devel` *(CRB)*                |
| `zlib1g-dev`                     | `zlib-devel`                            |
| `libssl-dev`                     | `openssl-devel`                         |
| `postgresql-server-dev-all` / `libpq-dev` | `libpq-devel`                  |
| `kconfig-frontends`              | *(none, use `yunetas menuconfig`)*      |
| `build-essential`                | `gcc gcc-c++ make` *(or "Development Tools" group)* |
| `pkg-config`                     | `pkgconf-pkg-config`                    |
| `linux-libc-dev`                 | `glibc-devel kernel-headers`            |
| *(static archives in `libc6-dev`)* | `glibc-static libstdc++-static libxcrypt-static` *(CRB)* |
| `curl`                           | *(already present as `curl-minimal`)*   |
| *(`dpkg-deb` is in `dpkg`, always installed)* | `rpm-build`                |

`jansson-devel`, `liburing-devel`, `pcre2-devel` and `openssl-devel` give the
development headers only. Yunetas builds its own static copies under
`kernel/c/linux-ext-libs` (step 7). Thus on RHEL these packages are necessary
only for the dynamic link of nginx.
```

:::

::::

```{dropdown} What each non-obvious package is for
- `libjansson-dev` / `jansson-devel` — required for libjwt
- `libpcre2-dev` / `pcre2-devel`      — required by nginx, which links PCRE2. PCRE1 (`libpcre3-dev` / `pcre-devel`) is not needed: Debian 13 and Rocky 10 no longer have it
- `perl`                              — required by the build of OpenSSL (its `Configure` is a Perl script)
- `dos2unix mercurial wget`           — tools of the developer toolchain
- `pipx yunetas`                      — the yunetas CLI. Its `yunetas menuconfig` and `yunetas config` edit `.config` (kconfiglib comes with it)
- `pipx myst-plain-lint`              — plain-English (ASD-STE100) check of the docs, from [artgins/myst-plain-english](https://github.com/artgins/myst-plain-english)
- `kconfig-frontends`                 — alternative configuration tool (Debian only)
- `telnet`                            — required by tests
- `gh`                                — GitHub CLI, to work with the repositories (releases, issues, pull requests)
- `rpm-build`                         — gives `rpmbuild`. A source node on RHEL, Rocky or Alma makes its `.rpm` with it (`yunetas package`, and the `build-package` of agent22). Without it the build ends with *"rpmbuild not found"*. On Debian, `dpkg-deb` is part of `dpkg`
```

### 3. Install the `yunetas` CLI

::::{tab-set}

:::{tab-item} With `pipx`

```bash
sudo apt install pipx     # Ubuntu 23.04+
pipx ensurepath
pipx install yunetas
```

````{dropdown} Older Ubuntu (≤22.04)
```bash
python3 -m pip install --user pipx
python3 -m pipx ensurepath
```
````

````{dropdown} Update / uninstall
```bash
pipx upgrade yunetas
pipx uninstall yunetas
```
````

:::

:::{tab-item} With `conda`

```bash
pip install yunetas
```

````{dropdown} Bootstrap miniconda from scratch
```bash
mkdir -p ~/miniconda3
wget https://repo.anaconda.com/miniconda/Miniconda3-latest-Linux-x86_64.sh -O ~/miniconda3/miniconda.sh
bash ~/miniconda3/miniconda.sh -b -u -p ~/miniconda3
rm -rf ~/miniconda3/miniconda.sh
~/miniconda3/bin/conda init bash
exit   # close and re-open the shell

conda config --add channels conda-forge
conda create -y -n conda_yunetas pip
conda config --set auto_activate_base false
echo 'conda activate conda_yunetas' >> ~/.bashrc
source ~/.bashrc
```
````

:::

::::

### 4. Clone the repo

```bash
mkdir -p /yuneta/development
cd /yuneta/development
git clone --recurse-submodules https://github.com/artgins/yunetas.git
```

````{dropdown} Pin a specific version
```bash
git clone -b <version> --recurse-submodules https://github.com/artgins/yunetas.git <version>
```
````

(activate-environment)=
### 5. Activate the environment

```bash
cd /yuneta/development/yunetas
source yunetas-env.sh
```

[`yunetas-env.sh`](https://github.com/artgins/yunetas/blob/7.48.2/yunetas-env.sh) exports four variables. It also puts `/yuneta/bin` and
`$YUNETAS_BASE/scripts` at the start of `PATH`:

| Variable              | Value                                       |
|-----------------------|---------------------------------------------|
| `YUNETAS_BASE`        | The yunetas repo root (the dir you sourced from). |
| `YUNETAS_OUTPUTS`     | `$YUNETAS_BASE/outputs`                     |
| `YUNETAS_OUTPUTS_EXT` | `$YUNETAS_BASE/outputs_ext`                 |
| `YUNETAS_YUNOS`       | `$YUNETAS_OUTPUTS/yunos`                    |

> ℹ️ **Layout contract.** The build artifacts (`outputs/` and `outputs_ext/`)
> are INSIDE `$YUNETAS_BASE`. Git ignores the two directories. The base is the
> SAME path on every node: `/yuneta/development/yunetas/`. On a development
> node it is a full source checkout. On a runtime-only node it is the sparse
> SDK from the `.deb` or the `.rpm` (`outputs/`, `outputs_ext/`, `tools/` and
> `.config`, with no sources). Your own project repos can be at any path.
> Register them with `yunetas register-project` (below).

> ⚠️ **Source the file again in each shell.** A new SSH session, a cron job
> and CI must source [`yunetas-env.sh`](https://github.com/artgins/yunetas/blob/7.48.2/yunetas-env.sh) again. Without it, [`ybatch`](#util-ybatch), [`ycommand`](#util-ycommand)
> and [`yshutdown`](#util-yshutdown) are not on `PATH`. The deploy scripts then
> fail with "command not found".

**To make this permanent**, add this line to `~/.bashrc`:

```bash
source /yuneta/development/yunetas/yunetas-env.sh
```

If `~/.yunetasrc` exists, the script sources it too. Use that file for your
own additions.

(configure-menuconfig)=
### 6. Configure (`yunetas menuconfig`)

```bash
yunetas menuconfig              # the menus; it runs from any directory
yunetas menuconfig --defaults   # or every option at its default, as the release packages
```

Select the compiler, the build type and the modules. Then **save**. This
writes `/yuneta/development/yunetas/.config`, and the build needs that file.
The menus are those of kconfiglib, which comes with the `yunetas` CLI since
1.3.0. When the `.config` changes, run `yunetas init` again: `yunetas build`
and `yunetas test` warn when the `.config` is not the one of the last
`init`.

~~~~{dropdown} Full menuconfig options
```text
(Top) → Compiler Selection
    (X) GCC compiler (default)
    ( ) Clang compiler

(Top) → Build Configuration
    Build Type
        (X) RelWithDebInfo (default)
        ( ) Release
        ( ) Debug
        ( ) MinSizeRel
    [*] Build fully static binaries (default y)
         Produces binaries with no shared library dependencies.
         Copy to any Linux machine of the same architecture and run — nothing to install.
    [ ] Build without exploit mitigations (default n)
         Leave it off. See the note below.

(Top) → TLS Library
    (X) OpenSSL (default)
    ( ) Mbed-TLS

(Top) → Debug Options
    [*] Use backtrace library (default y)
    [ ] Enable track memory
    [ ] Print times of yev_loop

(Top) → Modules
    [*] C_CONSOLE support
    [*] C_MQTT support
    [*] C_MODBUS support
    [*] C_POSTGRES support
    [*] C_TEST support
```
~~~~

> ⚠️ **Save `.config`, or the build fails.** If you change the compiler, run [`./set_compiler.sh`](https://github.com/artgins/yunetas/blob/7.48.2/set_compiler.sh) again. It builds the external
> libraries with the correct toolchain.

**Every build has exploit mitigations.** `tools/cmake/project.cmake` compiles
each object of the SDK, of its yunos and of your projects with
`-fstack-protector-strong`. In the optimized build types it adds
`-D_FORTIFY_SOURCE=2`, unless the compiler defines `_FORTIFY_SOURCE` by itself
(Ubuntu's does, as 3). It links each executable with
`-z relro -z now -z noexecstack`. Some distributions make the compiler add
these flags and some do not (Debian, RHEL). Thus the flags are in the build,
and the same sources give the same protection on every machine. They work in
a fully static binary, with GCC and with Clang.

The external libraries and nginx have the same mitigations (round 1.42 of
`configure-libs.sh`, 7.45.0+). `liburing` is the exception. It is built without
the libc, and the two first flags need the libc.

To see what an archive or a binary has:

```bash
# objects compiled with the stack protector (0 = built without it)
nm outputs/lib/libyunetas-gobj.a | grep -c 'U __stack_chk_fail'
# fortified libc calls of the SDK (0 = built without _FORTIFY_SOURCE)
nm outputs/lib/libyunetas-gobj.a | grep -cE 'U __[a-z0-9_]+_chk$'
# the same in an external library
nm outputs_ext/lib/libssl.a | grep -c 'U __stack_chk_fail'
# the stack of a yuno must be RW, never RWE
readelf -lW outputs/yunos/mqtt_broker | grep -E 'GNU_STACK|GNU_RELRO'
```

To build without them (to measure their cost, or for a toolchain that does
not have them), write the opt-out in `.config` and build again from clean:

```bash
echo 'CONFIG_BUILD_WITHOUT_HARDENING=y' >> .config   # or yunetas menuconfig, Build Configuration
yunetas init && yunetas clean && yunetas build
```

A `.config` that does not name the symbol builds with the mitigations. What is
**not** done: a yuno is not a position independent executable (a fully static
binary loads at fixed addresses).

The symbol does not change the external libraries nor `nginx`: `configure-libs.sh` builds them with the stack protector and with the
fortified calls, always. To build them without that, for a compiler that does not have it, remove the flags from that script.

### 7. Build and test

First, build the bundled external libraries. Do it again only when their version changes: `yunetas pull` and
`yunetas build` say so.

```bash
cd /yuneta/development/yunetas/kernel/c/linux-ext-libs
./extrae.sh         # clone libraries
./configure-libs.sh # configure, build and install
```

`extrae.sh` clones each library at a tag and compares the commit with the
one that `repos2clone.sh` records. If the two are different, the script
stops and prints both commits. This occurs when upstream moved the tag. Do
not build in that case.

Then build, install and test yunetas with the **`yunetas` CLI**. This CLI is
the standard build interface, with the commands `init`, `build`, `clean` and
`test`. Use it, and do not call `cmake` directly. The CLI does the installation
to `$YUNETAS_OUTPUTS/lib` and the relink of each yuno in the correct order:

```bash
cd /yuneta/development/yunetas
yunetas init     # configure build dirs + compiler/build-type from .config (yunetas menuconfig)
yunetas build    # regenerate yuneta_version.h + `make install` everything (kernel + yunos)
yunetas test     # ctest
# yunetas clean  # wipe the build dirs
```

The artifacts go to `$YUNETAS_OUTPUTS/`, which is `$YUNETAS_BASE/outputs/`.
The subdirectories are `include/`, `lib/`, `bin/` and `yunos/`.

**Raise the inotify limits before `yunetas test`.** timeranger2 opens one
inotify instance per watched topic (the master's watch of `disks/`, and one per
`rt_disk` reader), and all of them count against ONE per-user limit. The Linux
default is 128, and some treedb tests open more than that in one process: they
fail with *"inotify_init1() FAILED"*, errno 24, *"The user limit on the total
number of INOTIFY INSTANCES has been reached"*. A node installed from the
`.deb`/`.rpm` already has the right values (`/etc/sysctl.d/99-yuneta-core.conf`).
A machine that only builds from source needs them set by hand:

```bash
sudo tee /etc/sysctl.d/99-yuneta-inotify.conf <<'EOF'
fs.inotify.max_user_instances = 4096
fs.inotify.max_user_watches = 524288
fs.inotify.max_queued_events = 65536
EOF
sudo sysctl --system
```

Run the tests as the `yuneta` user or as your own user (step 1), never as root: a yuno refuses to
start for a user that is not `yuneta` and not in the `yuneta` group, and a run
as root leaves `root`-owned state under `/yuneta` and `/tmp` that makes the
next run as `yuneta` fail with *Permission denied*.

#### External projects

The `yunetas` CLI can also build your own projects. A project is any repo
whose `yunos/CMakeLists.txt` includes `tools/cmake/project.cmake`. Register a
project one time. Then `init`, `build` and `clean` process it immediately after
the SDK:

```bash
yunetas register-project /yuneta/development/projects/myproject
yunetas list-projects
yunetas build                 # SDK + every registered project
yunetas build myproject       # only that project (SDK skipped)
yunetas build --sdk-only      # only the SDK
yunetas unregister-project myproject
```

The registry is user state of the local machine (`~/.yuneta/projects.json`).
It stays outside the source tree.

A deploy has **two steps. First push the artifacts. Then promote them.** The
helpers below run the agent tools that ship inside the CLI package. They
forward the shared arguments without a change: `-n` for a dry run, `-a` for
all, and the OAuth2 options. [The `yunetas` CLI](yunetas-cli.md) gives the full CLI reference, with
the build commands and the project-management commands:

```bash
# 1. Push binaries AND configs together (recommended)
yunetas sync -n               # = sync-binaries + sync-configs, dry-run

# 2. Promote the freshly pushed releases to primary and restart
yunetas upgrade-yunos -n      # preview the agent commands without running them
yunetas upgrade-yunos         # snapshot -> find-new-yunos -> deactivate-snap
```

Push the two kinds of artifact with **`sync`**. Do not push them one at a
time. A new binary must never go to a node without its new configuration.

One example shows the risk. A new fail-closed runtime verifies TLS by default.
Against an old configuration with no CA, the OIDC login fails. `sync` connects
the two steps, thus you cannot forget one. If the push of the binaries fails,
`sync` stops before the configurations. There is no half-deploy. (Up to CLI
0.21.2 a failed push did not stop `sync`: the tool exited with `0`.)

The individual helpers stay available. Use them when you need one kind only, or
a flag of one tool:

```bash
yunetas sync-binaries -n      # outputs/yunos vs the local agent
yunetas sync-configs -n       # each project's yunos/batches/<host>/, auto-matched to local realms
yunetas sync-configs -n --host my.host.com   # or target one batches dir explicitly
```

`sync-configs` reads the registered projects, and the configuration pass of
`sync` does the same. Without `--host`, it asks the local agent for its realms
(`*list-realms`). It then syncs every `batches/<host>/` directory whose name is
a realm_id of that agent. A node with several realms thus deploys all of them
in one pass. The name of a batches directory is its realm_id, which is the
deploy FQDN. If the agent does not answer, the tool matches one hostname only.

With no registered project, `sync` pushes only the binaries and says so (CLI
1.8.0+). Give it `--batches-dir <dir>` to push the configurations of a
directory too:

```bash
yunetas sync --batches-dir /path/to/ops-repo
```

`upgrade-yunos` does four operations:

1. It shows the new yuno rows that `find-new-yunos` creates, and it asks for a
   confirmation. Use `--yes` to omit the question. With no new row, it stops here.
2. It makes an optional snapshot for a rollback. The name makes it idempotent,
   and the default name is `pre-upgrade-<YYYYMMDD>`. Use `--no-snap` to omit
   the snapshot. If a snap is already active, the tool uses that one.
3. It registers those rows with `find-new-yunos create=1`.
4. It runs `deactivate-snap`. The agent promotes the newest release of every yuno,
   and restarts only the yunos whose launch changed.

A hot-patch of the same version has no change of `APP_VERSION`. For that case,
run `sync` only. It stops each rebuilt yuno, writes its binary and starts it again.

> ℹ️ **Fully static builds** (`CONFIG_FULLY_STATIC=y`) use the same
> `configure-libs.sh` with GCC or with Clang. They need no different toolchain.
> The build of OpenSSL uses `no-dso` and `no-sock`. This keeps the glibc
> resolver stubs out of the static binary. See
> `kernel/c/linux-ext-libs/HACKS.md` for the details.

---

## Troubleshooting

````{dropdown} Restore /var/log/syslog
```bash
sudo apt-get update
sudo apt-get install rsyslog
sudo systemctl enable --now rsyslog
```
````

````{dropdown} Correct the "Setting locale failed" warnings
```bash
dpkg-reconfigure locales
```
````

---

(reference)=
## Reference

### License

MIT, except for `kernel/c/libjwt/*` which is **MPL-2.0**.

### Build dependencies (C / Linux)

- [Jansson](https://jansson.readthedocs.io/en/latest/) — MIT
- [libjwt](https://github.com/benmcollins/libjwt) — MPL-2.0
- [liburing](https://github.com/axboe/liburing) — MIT, LGPL-2.1, GPL-2.0
- [mbedtls](https://www.trustedfirmware.org/projects/mbed-tls/) — Apache-2.0 or GPL-2.0
- [openssl](https://www.openssl.org/) — Apache-2.0
- [pcre2](https://github.com/PCRE2Project/pcre2) — BSD and others
- [libbacktrace](https://github.com/ianlancetaylor/libbacktrace) — BSD 3-Clause
- [argp-standalone](https://github.com/artgins/argp-standalone.git) — LGPL-2.1
- [ncurses](https://github.com/mirror/ncurses.git) — MIT
- [llhttp](https://github.com/nodejs/llhttp) — MIT
- [zstd](https://github.com/facebook/zstd) — BSD-3-Clause or GPL-2.0

### Runtime / deploy dependencies

- [nginx](https://nginx.org) — BSD-2-Clause

[pipx]:     https://pipx.pypa.io/stable/
[yunetas]:  https://pypi.org/project/yunetas/
[conda]:    https://docs.anaconda.com/free/miniconda/#miniconda
