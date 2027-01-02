# External libraries

Third-party libraries used by Yuneta. They are cloned, built and
installed into **`outputs_ext/`** and linked **statically** into the
Yuneta kernel, so they don't conflict with any system-wide version.

## Libraries (statically linked into the Yuneta kernel)

| Library         | Upstream                                            |
|-----------------|-----------------------------------------------------|
| jansson         | https://github.com/artgins/jansson.git (Yuneta's own, on upstream akheron/jansson) |
| liburing        | https://github.com/axboe/liburing                   |
| mbedtls         | https://github.com/Mbed-TLS/mbedtls                 |
| openssl         | https://github.com/openssl/openssl                  |
| pcre2           | https://github.com/PCRE2Project/pcre2               |
| libbacktrace    | https://github.com/ianlancetaylor/libbacktrace      |
| argp-standalone | https://github.com/artgins/argp-standalone.git      |
| ncurses         | https://github.com/mirror/ncurses.git               |
| llhttp          | https://github.com/nodejs/llhttp                    |
| linenoise       | https://github.com/antirez/linenoise                |
| zstd            | https://github.com/facebook/zstd                    |

> Yuneta migrated its HTTP parser from `http-parser` (Joyent, archived)
> to **`llhttp`** (Node.js). The `ghttp_parser` wrapper that bridges it to
> the gobj events has been buggy in the past: treat it as the first suspect
> when you investigate an HTTP issue, before llhttp itself.

**Their licenses are in `THIRD-PARTY-NOTICES`** at the root of the
repository, which the `.deb` and `.rpm` install. When you add a library here,
or move one to a version under another license, update that file in the same
commit.

## Additional utilities (linked **dynamically** against system libs)

| Tool      | Upstream                                  |
|-----------|-------------------------------------------|
| nginx     | https://github.com/nginx/nginx.git        |

nginx is the only web server of Yuneta. openresty was the second one up to
`configure-libs.sh` v1.34 (see *openresty removed*, below).

> **Linking policy is NOT uniform across this directory.**
>
> - **Yuneta kernel** links static against the `.a` files in
>   `outputs_ext/`. This is what gives `CONFIG_FULLY_STATIC=y` its
>   self-contained binaries.
> - **`nginx`** must link **dynamic** against system
>   `libssl` / `libpcre` / `libz`. Do not unify the two — past attempts
>   broke nginx in subtle ways. Each consumer of an ext-lib has to
>   declare its linking mode.
>
> Companion rule: when
> `configure-libs.sh` flips a flag, every header/CMakeLists consumer
> migration must ship in the **same commit**, else the next maintainer
> reverts it (v1.9 → v1.10 → v1.11 cycle).

### jsonschema below 4.18 (configure-libs.sh v1.36)

`requirements/mbedtls.in` keeps `jsonschema` and `types-jsonschema` below
4.18, and `requirements/mbedtls.txt` is written again from it with
`scripts/release_pins.sh --write pip`. From 4.18 on, jsonschema needs
`referencing` and `rpds-py`. `rpds-py` is a Rust module with no wheel for
riscv64, and pip tried to build it there with no `maturin` and no Rust: the
round of v1.33 to v1.35 stopped on a riscv64 node. jsonschema 4.17.3 needs
`pyrsistent`, which has a wheel of pure Python. On riscv64 only `markupsafe`
2.0.1 is built from its source, with setuptools, as before.

jsonschema only validates the JSON of the drivers of mbedtls. The two files
that `generate_driver_wrappers.py` writes are the same, byte for byte, with
4.17.3 and with 4.26.0. The libraries are the same as in v1.35, so no yuno
needs a rebuild. Every node that builds from source must run `./extrae.sh &&
./configure-libs.sh` again.

When `TAG_MBEDTLS` moves, compare its `driver.requirements.txt` with
`requirements/mbedtls.in`, and keep the two limits until rpds-py has a wheel
for every architecture that builds Yuneta.

### openresty removed (configure-libs.sh v1.35)

`extrae.sh`, `configure-libs.sh` and `re-install-libs.sh` do not extract,
build or install openresty any more, and its release tarball left
`sources/`. Its one use that plain nginx cannot do was Lua (a login with
`lua-resty-openidc` in front of a site), and no node uses it now. The nodes
that served with openresty serve with nginx since 2026-12-06. The `.deb` and
the `.rpm` do not ship `/yuneta/bin/openresty`, and they refuse to upgrade a
node whose `/etc/yuneta/webserver` still says `openresty`.

The other libraries are the same as in v1.34, so no yuno needs a rebuild.
Every node that builds from source must run `./extrae.sh &&
./configure-libs.sh` again (`yunetas build` refuses until then). The
`/yuneta/bin/openresty` that an earlier version installed stays on such a
node. It serves nothing, and you can remove it.

The sections below that name openresty describe the versions before v1.35.

### nginx CVE-2026-42945

Resolved in this repo at commit `322d4cb03` by rebuilding the openresty
+ pcre + zlib + libssl stack. A node or an application built before that
commit needs its own rebuild.

### nginx CVE-2026-9256

Buffer overflow in `ngx_http_rewrite_module`.

Resolved in two pin bumps:
- nginx pin → `release-1.30.2` (configure-libs.sh v1.13).
- openresty pin → `1.29.2.5` (configure-libs.sh v1.14), which
  backports the CVE-2026-9256 patch into the openresty-bundled
  nginx core and also fixes a proxy_protocol v2 overflow/over-read.

Same caveat as the previous CVE: each deployed project must
rebuild its own nginx / openresty copy.

### nginx CVE-2026-42530 / CVE-2026-42055 / CVE-2026-48142

- CVE-2026-42530: use-after-free in `ngx_http_v3_module`.
- CVE-2026-42055: buffer overflow in the HTTP/2 paths of
  `ngx_http_proxy_module` / `ngx_http_grpc_module`.
- CVE-2026-48142: buffer overread in `ngx_http_charset_module`.

Resolved for the **standalone nginx** binary by a pin bump:
- nginx pin → `release-1.31.2` (configure-libs.sh v1.17).

Note: `1.31.x` is the nginx **mainline** branch (odd minor), not the
`1.30.x` stable line we were on — chosen because the fixes landed there.

✅ **openresty covered since configure-libs.sh v1.27** (2026-10-27): pin
`1.31.8.1`, nginx core `1.31.8`. What follows is what was true until then.

⚠️ **openresty was NOT yet covered.** The openresty pin was advanced
`1.29.2.5` → `1.31.1.1` (configure-libs.sh v1.18), which moves its
bundled nginx core from `1.29.2` to **`1.31.1`**. But these three CVEs
were fixed in nginx **`1.31.2`** (2026-06-17), and openresty `1.31.1.1`
was tagged 2026-05-29 — *before* 1.31.2. So the openresty binary (the
one that actually fronts the SPAs) remains exposed to CVE-2026-42530 /
42055 / 48142 until upstream ships a release based on ≥ nginx 1.31.2 (or
backports the patches). Track upstream openresty.

Same caveat as the previous CVEs: each deployed project must rebuild its
own nginx / openresty copy.

### OpenSSL 3.6.5, PCRE2 10.49, nginx 1.31.7 (configure-libs.sh v1.24)

Security bumps made before the deploy of SDK 7.27.x (2026-10-15):

- **OpenSSL** `openssl-3.6.3` -> `openssl-3.6.5`: 3.6.4 and 3.6.5 are
  security releases (~25 CVEs, the worst "High": an out-of-bounds access
  after `SSL_set_SSL_CTX()` during a handshake, DTLS 1.2 DoS, EC/SM2 timing
  side channels, CMS, CMP, QUIC). Linked statically into every yuno.
- **PCRE2** `pcre2-10.47` -> `pcre2-10.49`: seven GHSA advisories
  (out-of-bounds reads and writes). Linked statically (timeranger2,
  `c_tranger`, `json_replace_vars`).
- **nginx** `release-1.31.2` -> `release-1.31.7`: CVE-2026-42533,
  CVE-2026-60005, CVE-2026-56434 (1.31.3), CVE-2026-90439 (1.31.6),
  CVE-2026-15176, CVE-2026-93479, CVE-2026-95101, CVE-2026-97629,
  CVE-2026-97205 (1.31.7).

⚠️ **openresty is still NOT covered**: there is no release after
`1.31.1.1` (checked 2026-10-15), so its nginx 1.31.1 core is exposed to the
CVEs of 1.31.2 to 1.31.7. Track upstream openresty.

### mbedtls 4.1.2, the LTS (configure-libs.sh v1.43)

`TAG_MBEDTLS` moves from `v4.3.0` to `v4.1.2`. The number goes down, and the security fixes are the same: the two releases are of 2026-11-16 and fix
the same 21 CVEs, in mbedtls and in its TF-PSA-Crypto. The reasons:

- The branch 4.1 has support until March 2029. The 4.3 has support until the next release.
- From April 2027, [Linaro maintains mbedtls](https://www.linaro.org/news/linaro-to-lead-mbed-tls-maintenance-and-stewardship-securing-the-librarys-future-beyond-april-2027/)
  with NXP and Espressif, and looks first at the serious faults of 4.1. The repository is the same one.
- ESP-IDF 6.1 has 4.1 too, so the ESP32 port and Linux have the same branch.

Yuneta uses nothing that only 4.3 has. Neither of the two gives an application a post-quantum algorithm.

mbedtls is linked only with `CONFIG_HAVE_MBEDTLS=y`, which is off by default, on every node and in the packages. So no binary of a node changes. A
build that has it on must be redone. Every node that builds from source runs `./extrae.sh && ./configure-libs.sh` again, because `yunetas build` asks
for the version 1.43.

Checked in a tree with mbedtls alone (`CONFIG_HAVE_OPENSSL` off): the whole suite passes, 683 tests. Two of them are
skipped, because the copies of the keys to another node need OpenSSL (`test_c_agent_key_copies`, `test_c_encryption_whole_path`). Up to 7.48.2, 20 of
them failed. See the CHANGELOG.

### mbedtls 4.3.0 (configure-libs.sh v1.29)

`TAG_MBEDTLS` moves from `v4.2.0` to `v4.3.0`, which fixes 22 security
advisories: TLS 1.3 handshakes (a client that completes one without keying
material, CVE-2026-115490; a HelloRetryRequest that changes the SNI,
CVE-2026-116375), session resumption (a 1.3 ticket accepted by a 1.2 server
with an all-zero master secret, CVE-2026-93831; cross-SNI resumption,
CVE-2026-93776), 1.2 renegotiation (use-after-free, CVE-2026-93844; memory
disclosure, CVE-2026-115488), X.509 (a URI matched against DNS wildcards,
CVE-2026-90470), and Spectre-PHT hardening of AES, GCM, ECDSA and PSA ECC.

mbedtls is linked only into a build with `CONFIG_HAVE_MBEDTLS=y`. That is
off by default (Kconfig), on every node and in the `.deb`/`.rpm`, so no
deployed binary carries it (`nm` finds no `mbedtls_*` symbol). A build with
it on must be redone. Every node that builds from source still reruns
`./extrae.sh && ./configure-libs.sh`: `yunetas build` refuses to build while
the installed version is not 1.29. Checked against 4.3.0 in a tree with both backends on
(`CONFIG_HAVE_MBEDTLS=y`): the kernel libraries build with no warning, and
`tests/c/ytls` (11, seven of them on the mbedTLS backend), `tests/c/c_tcps`
(19, the mbedTLS transport among them) and `test_jwt_alg_confusion` pass.

### openresty is skipped where LuaJIT cannot run (configure-libs.sh v1.28)

openresty is built on LuaJIT, and LuaJIT supports a fixed set of
architectures. riscv64 is not one of them: `lj_arch.h` stops with
*"Architecture not supported"*. openresty is the last block of
`configure-libs.sh`, so on such a target everything else was installed and
the script died before it wrote `VERSION_INSTALLED.txt`.

Now the script asks LuaJIT itself. It preprocesses `lj_arch.h` with the
compiler of the build, and on a target that LuaJIT rejects it prints a
warning and goes on without openresty:

```
WARNING: openresty NOT built: its LuaJIT does not support riscv64-linux-gnu. This node serves with nginx.
```

`re-install-libs.sh` skips it in the same way. Such a node must serve with
nginx, the default (`/etc/yuneta/webserver` must not say `openresty`). The
`.deb` builder already skips a missing `/yuneta/bin/openresty`. Nothing
changes on the other targets.

### nginx 1.31.8 (configure-libs.sh v1.25)

- **nginx** `release-1.31.7` -> `release-1.31.8` (2026-10-21): bug fixes,
  no CVE. A relative path in `working_directory` is now relative to the
  nginx prefix, not to the current directory; no configuration of the tree
  or of the nodes uses that directive.

openresty stays `1.31.1.1` (no newer release, checked 2026-10-22).

### nginx 1.31.9: ten CVEs (configure-libs.sh v1.31)

- **nginx** `release-1.31.8` -> `release-1.31.9` (2026-11-18). Ten CVEs; with
  the modules built here and the configurations of the nodes, four can be
  reached: CVE-2026-123007 (memory corruption in HTTP/2 flow control) and
  CVE-2026-118899 (infinite loop reading a request body over TLS 1.3), both
  major; CVE-2026-123633 (use-after-free in HTTP/2) and CVE-2026-123634
  (use-after-free in the resolver). The other six need HTTP/3, the mail
  proxy or `ssl_preread` (not built), client certificates in `stream`, PROXY
  protocol v2, or `alias` with `try_files` (not used).

openresty got the same fixes in `1.31.9.1` (configure-libs.sh v1.32, below).
Up to v1.31 it stayed `1.31.8.1` (nginx 1.31.8 core) and was exposed.

### openresty 1.31.9.1 and nginx 1.31.10 (configure-libs.sh v1.32)

- **openresty** `1.31.8.1` -> `1.31.9.1` (2026-11-25). Its nginx core is
  1.31.9, so a node that serves with openresty gets the fixes of the four
  CVEs above. Bundled modules move too, and one is new:
  `lua-resty-openssl-aux-module` 0.3.0 (BSD-2-Clause), added to
  `THIRD-PARTY-NOTICES`.
- **nginx** `release-1.31.9` -> `release-1.31.10` (2026-11-23).
  CVE-2026-132779 (excessive CPU use with `ssl_early_data`) and a CPU hog
  with SSL connections to backends. No configuration of the nodes uses
  `ssl_early_data` or `proxy_pass https`, so neither can be reached there.

### nginx 1.31.11: six CVEs (configure-libs.sh v1.37)

- **nginx** `release-1.31.10` -> `release-1.31.11` (2026-12-09). Six CVEs.
  With the modules built here and the configurations of the nodes, one can
  be reached: CVE-2026-141128 (segmentation fault of a worker with TLSv1.3,
  when a connection goes to keepalive with a write pending). Every node
  serves TLSv1.3 with keepalive.
- The other five cannot be reached on the nodes:
  - CVE-2026-137663 needs a subrequest while a request body is discarded.
    No node uses `ssi` or `mirror`.
  - CVE-2026-141132 needs `underscores_in_headers` with a FastCGI, SCGI or
    uwsgi backend. No node uses them.
  - CVE-2026-141133 needs a variable in `root` or `alias`. No node uses one.
  - CVE-2026-141135 needs HTTP/3, and CVE-2026-141138 needs the mp4 module.
    Neither is built.
- Fixes in HTTP/2 flow control and in the resolver come with it, and the
  nodes use both.

nginx is a separate binary linked against the system's libraries, so no yuno
needs a rebuild. Every node that builds from source must run `./extrae.sh &&
./configure-libs.sh` again (`yunetas build` refuses until then).

### jansson: Yuneta's own, `artgins/jansson` (configure-libs.sh v1.26, v1.30)

jansson comes from `artgins/jansson` at the tag `2.15.1-yuneta.2`: upstream
v2.15.1 with Yuneta's series (the lexer fix that was
`patches/jansson/0001`, the speed changes of the performance round of
7.28.0, a dump that fails on a key it cannot dump; since v1.30 no
`-Wstringop-overflow` warning at `-O3`), built with
`JANSSON_THREAD_SAFE_REFCOUNT=OFF`. See `HACKS.md`. Every node that builds
from source must run `./extrae.sh && ./configure-libs.sh` again, and then
rebuild the SDK and every yuno (`jansson_config.h` changed).

### Every input pinned by content (configure-libs.sh v1.33)

Each `TAG_<LIB>` of `repos2clone.sh` has a `COMMIT_<LIB>`, and `extrae.sh`
and `configure-libs.sh` stop, with both commits, when a tag does not check
out the commit pinned for it. libbacktrace, which had no version at all, is
pinned to a commit. The Python modules that generate mbedtls' sources come
from `requirements/mbedtls-tools.txt` and `requirements/mbedtls.txt` with
`pip install --require-hashes`. The pins are written by
`scripts/release_pins.sh`, never by hand. See `HACKS.md` (*Every input is
pinned by content*).

The tags, the commits and the module versions are those of a v1.32 built on
2026-12-03, so the installed libraries are the same and no yuno needs a
rebuild for it. Every node that builds from source must run `./extrae.sh &&
./configure-libs.sh` again (`yunetas build` refuses until then).

### openresty: release tarball (configure-libs.sh v1.23)

openresty comes from its release tarball on openresty.org (sha256 pinned in
`repos2clone.sh`), not from a git clone: building from the git tag fetches
about 45 modules as tarballs from github.com. Same sources, same binary.
Every node that builds from source must run `./extrae.sh &&
./configure-libs.sh` again.

> **Any change to the scripts of this directory bumps `VERSION` in
> `configure-libs.sh`**, with its entry in the header — a library version, a
> patch, a flag, or where a source comes from. The `yunetas` CLI compares it
> with `VERSION_INSTALLED.txt` and refuses to build until the libraries are
> reinstalled, which is how every node that builds from source learns that
> its external libraries are stale.
>
### PCRE2 10.50: twelve advisories (configure-libs.sh v1.38)

- **PCRE2** `pcre2-10.49` -> `pcre2-10.50` (2026-12-15). Twelve GHSA
  advisories. A user of Yuneta can write a pattern: the `rkey` of `open-list`
  (timeranger2 and `C_TRANGER`, with the JIT) and the filters of the control
  center (with no JIT). Four advisories are in the code that runs such a
  pattern, and all four are writes out of bounds:
  - GHSA-xp6h-2mfg-88g9, high: the JIT, with possessive groups and arguments
    of a recursion.
  - GHSA-46fg-xrp3-pq67, high: the JIT, after a group with the quantifier
    `{0}`.
  - GHSA-q9x7-hgmq-fm6m, medium: the JIT, with possessive repeats of a back
    reference.
  - GHSA-x6q9-rrjj-fq64, medium: `pcre2_match()`, with an assertion repeated
    `{65535,}`.
- The other eight are in functions that Yuneta does not call
  (`pcre2_dfa_match()`, `pcre2_substring_list_get()`), on 32-bit systems, or
  in the compile of very large patterns.
- The license text did not change.

PCRE2 is linked statically into every yuno, so every yuno needs a rebuild.
Every node that builds from source must run `./extrae.sh &&
./configure-libs.sh` again (`yunetas build` refuses until then).

### zstd: a new library (configure-libs.sh v1.39)

- **zstd** `v1.6.0` (2026-12-23). timeranger2 compresses the old files of a
  topic with it (`kernel/c/timeranger2/DESIGN-compression.md`). A store
  compresses nothing until its configuration asks for it.
- Its build has no threads, no legacy formats and no programs. It has the
  `fast` compressor alone, which is the one of levels 1 and 2. A higher level
  falls to it. The debug information is the line numbers (`-g1`). With all the
  compressors and `-g` each binary was 6.7 MB larger. It is now 1 MB.
- The license is BSD (the other choice of upstream is GPL-2.0).

Every binary that links timeranger2 links `libzstd.a`. A CMakeLists that uses
`${YUNETAS_EXTERNAL_LIBS}` needs no change. Every node that builds from source
must run `./extrae.sh && ./configure-libs.sh` again (`yunetas build` refuses
until then).

### The build of a developer with their own user (configure-libs.sh v1.40 and v1.41)

- The libraries are the same as in v1.39 (2026-12-28).
- `make install` of nginx copies its stock files (`koi-win`, `*.default`) over
  the old ones. The package gives those to the user `yuneta`, so the script
  stopped there for a developer of the group `yuneta`. `install_nginx`
  (`repos2clone.sh`) removes first the ones that the user cannot write. It
  never removes a file that a node can change, such as `nginx.conf`.
- `open_to_group` (`repos2clone.sh`) gives the directories that the user made
  in `outputs_ext/`, `/yuneta/bin/nginx` and `/yuneta/bin/ncurses` to the group
  `yuneta`, setgid and writable by it. Some installers set another mode. The
  directory of the logs of nginx is the exception: logrotate skips a log whose
  directory the group can write.
- In v1.40 that step stopped the script on a machine where nginx had run and
  the user that builds is not the user of nginx. The `*_temp` directories of
  nginx are closed to that user. v1.41 leaves them out. A failure of the step
  no longer stops the script: the libraries are installed by then.

Every node that builds from source must run `./extrae.sh &&
./configure-libs.sh` again (`yunetas build` refuses until then).

> **Moving a library is two lines, and the second is not typed**: change its
> `TAG_<LIB>` in `repos2clone.sh`, then run
> `scripts/release_pins.sh --write libs`, which writes its `COMMIT_<LIB>`.
> A tag bumped without its commit stops `extrae.sh`.
>
> A fix to a library that upstream has not released goes in
> `patches/<lib>/NNNN-<what>.patch` (a `git diff` with a header that says
> why). `configure-libs.sh` applies it after the checkout of `<lib>`.

## Build flow

1. (Optional) Select the compiler in `menuconfig`, then run `./set_compiler.sh` in the repo root so this directory uses the same compiler as the rest of Yuneta.
2. Then, from this directory:

```bash
./extrae.sh             # clone the libraries, each at its pinned commit
./configure-libs.sh     # configure, build and install into outputs_ext/
./re-install-libs.sh    # re-install without re-configuring
```

## Static builds (`CONFIG_FULLY_STATIC`)

`configure-libs.sh` already includes the extra OpenSSL flags needed for fully-static glibc binaries:

| Flag | Effect |
|---|---|
| `no-dso` | Drop the DSO/dlopen engine loader (removes `dlopen`/`dlsym` warnings) |
| `no-sock` | Drop socket BIO (`bio_addr.c` / `bio_sock.c`) — removes `getaddrinfo`/`BIO_gethostbyname` warnings. Safe because Yuneta routes all I/O through `ytls` + `yev_loop`, never through OpenSSL socket BIOs. |

See the top-level `CLAUDE.md` for the full static-build notes and the NSS/resolver replacements used at runtime.
