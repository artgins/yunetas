# Yunetas

[![License Shield](https://img.shields.io/badge/license-MIT-orange)](https://github.com/artgins/yunetas/blob/main/LICENSE.txt)
[![API Docs](https://img.shields.io/badge/api-docs-informational.svg)](https://doc.yuneta.io/)
[![Ask DeepWiki](https://deepwiki.com/badge.svg)](https://deepwiki.com/artgins/yunetas)

<a href="https://yuneta.io/">
    <img src="https://github.com/artgins/yunetas/blob/main/docs/doc.yuneta.io/_static/yuneta-image.svg?raw=true" alt="Icon" width="200" /> <!-- Adjust the width as needed -->
</a>

# Yuneta Simplified

An Asynchronous Development Framework

<!-- yuneta-intro-start: also the introduction of doc.yuneta.io (get_started.md includes it) -->
`Yuneta Simplified` is an _open source_ development framework for messaging and services. It uses the
[event-driven](https://en.wikipedia.org/wiki/Event-driven_programming),
[automata-based](https://en.wikipedia.org/wiki/Automata-based_programming)
and [object-oriented](https://en.wikipedia.org/wiki/Object-oriented_programming)
programming paradigms. It makes heavy use of time-series, key-value, flat-file and graph concepts.

It is a real-time system that covers development, testing and deployment.
It is built for [Linux](https://en.wikipedia.org/wiki/Linux), and you can deploy it on any bare-metal server.

It specializes in IoT data collection from any kind of device, and in data exchange and protocol adaptation
between systems. It gives publication/subscription and queries of messages in real time, with historical storage.

A message can be encrypted or in plain text, in transit and on disk. It can be kept on disk, or it can live only in
transit or in the memory of a service. The old files on disk can be compressed. All data is JSON.

There are versions in C (the reference implementation) and in JavaScript (browser/Node).
<!-- yuneta-intro-end -->

For more details, see [doc.yuneta.io](https://doc.yuneta.io).

## Install

> [!IMPORTANT]
> Yuneta needs Linux 5.19 or later, because its event loop runs on io_uring.
> RHEL, Rocky and Alma 9 also work. Red Hat backports io_uring into their 5.14,
> but it is disabled by default: set `kernel.io_uring_disabled=0`. RHEL / Rocky /
> Alma 8 (kernel 4.18) have no io_uring and cannot run Yuneta. Details:
> [Linux kernel](https://doc.yuneta.io/installation#kernel-required).

One command works on both distribution families: Debian/Ubuntu (`.deb`) and
RHEL/Rocky/Alma (`.rpm`). It installs the `yuneta-agent` package and the
developer toolchain. The package is the runtime: the agent, the CLI tools, a
bundled web server, and the libraries, headers and CMake toolchain under
`/yuneta/development/yunetas/`. With both, the machine can run yunos and build
your own projects:

    curl -fsSL https://raw.githubusercontent.com/artgins/yunetas/main/install.sh | sudo sh

To install only the `yuneta-agent` package, without the developer toolchain
(a pure deployment node), run:

    curl -fsSL https://raw.githubusercontent.com/artgins/yunetas/main/install.sh | sudo sh -s -- --runtime-only

Both forms also install certbot. To pin a published release and not the
latest, give its tag: `… | sudo sh -s -- 7.8.6`.

> [!WARNING]
> The packages *run* anywhere. They *build* only on one distribution each.
>
> | Package | Node that can build against it | glibc |
> |---------|--------------------------------|-------|
> | `.rpm` (EL9)   | **Rocky Linux / AlmaLinux 9** | 2.34 |
> | `.deb` (amd64) | **Debian 13** (trixie)        | 2.41 |
>
> The shipped binaries are fully static. Thus the agent, the CLI tools and your
> yunos run on any Linux of the same architecture with the kernel above. But the
> package also carries a sparse SDK: prebuilt static archives under `outputs/`.
> Those archives reference glibc internals, and the layout of those internals
> moves between releases. If you link your own code against them, the glibc of
> the node must match exactly.
>
> A mismatch does not fail the link. The link succeeds silently and corrupts the
> heap at run time. The result is a SIGABRT inside the glibc allocator seconds
> after start, with no Yuneta error logged first, and a stack that points at
> innocent code. A build guard stops this at configure time. Do not override it.
>
> Every other distribution is runtime-only: Ubuntu (24.04 is glibc 2.39, 26.04 is
> 2.43), Debian 12 (2.36). To develop there, build on a matching node and push
> the binaries with `yunetas sync-binaries`. Or build the framework from source
> (below) on that machine.
>
> The web server of the package (nginx) uses the OpenSSL of the distribution. The
> one of the `.deb` does not start on Debian 12 or on Ubuntu 24.04. See
> [The web server of the package](https://doc.yuneta.io/installation#package-web-server).

[Installation](https://doc.yuneta.io/installation/) tells what the script does
step by step, and gives the full list of verified distributions.

## See it running

The JavaScript version runs live in the browser, with no backend and no login:

- [demo.yuneta.io](https://demo.yuneta.io): the UI library itself. It shows every
  `C_YUI_NAV` layout and the responsive model of each zone. One JSON file
  declares them, and the shell builds them.

Two shipped apps run on the same shell (`C_YUI_SHELL` + `C_YUI_NAV`): a
music player and a video player for the files that are already on the phone or
the computer. You authorize a folder. The app reads it on the device, and it
copies or uploads nothing. You can install the apps, they work offline, and
they have ten languages. In all of them, every tap reaches a state machine as
an event.

## Performance

A release that changes a lot of code ships a performance report against the
release before. The latest is 7.36.0: a record encrypted on the disk costs
0.6 microseconds more to store, and the old files of a device take 9 times
less space compressed.
[Report](performance/reports/7.36.0.html) ·
[rendered view](https://htmlpreview.github.io/?https://github.com/artgins/yunetas/blob/7.36.0/performance/reports/7.36.0.html) ·
[raw figures](performance/reports/7.36.0.json)

Every report: [performance/reports/](performance/reports/README.md). The trend:
[doc.yuneta.io/performance](https://doc.yuneta.io/performance/).

## Build from source

To develop the framework itself, or to build it with different options
(TLS backend, modules, static/dynamic), clone the repository with its submodules:

    git clone --recurse-submodules https://github.com/artgins/yunetas.git

[pypi-badge]: https://img.shields.io/pypi/v/yunetas
