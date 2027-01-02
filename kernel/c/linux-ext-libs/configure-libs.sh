#!/bin/bash

#
#   version 1.1
#       upgrade to liburing-2.9
#   version 1.2
#       upgrade to liburing-2.11
#   version 1.3
#       using musl-gcc
#   version 1.4
#       upgrade to ncurses-6.4
#   version 1.5
#       upgrade to jansson v2.15.0
#       upgrade to liburing-2.14
#       upgrade to mbedtls v4.0.0
#       upgrade to openssl 3.6.1
#       upgrade to pcre2 2.10.47
#       upgrade to nginx 1.28.2
#   version 1.6
#       upgrade to openresty 1.29.2.3
#       upgrade to nginx 1.28.3
#
#   version 1.7
#       upgrade to mbedtls v4.1.0
#   version 1.8
#       add zlib v1.3.1
#       nginx and openresty now link statically against the builtin
#       OpenSSL, PCRE2 and zlib (build/) instead of the system libs
#       verify with ldd that no libssl/libcrypto/libpcre/libz comes
#       from the host
#       drop the legacy `set +e` before the openresty block
#   version 1.9
#       parallelise builds with MAKEFLAGS=-j$(nproc)
#       mbedtls: Debug -> Release, drop ENABLE_PROGRAMS, force PIC
#       jansson / pcre2 / argp-standalone: explicit Release + static + PIC
#       pcre2: drop pcre2grep and tests
#              (16-bit and 32-bit variants kept for downstream apps)
#       libbacktrace: --disable-shared --with-pic
#       ncurses: drop tests/progs/ada/debug, enable widec, force PIC
#       nginx: add http_v2 / realip / stub_status / gzip_static so it
#              matches openresty's module set
#       nginx + openresty: add --with-threads and --with-file-aio
#   version 1.10
#       revert the 1.8 "vendor everything into nginx/openresty" change.
#       The internal openssl + pcre2 builds are for yuneta only (yuneta
#       binaries link statically against outputs_ext/lib/*.a). nginx and
#       openresty are *separate* binaries shipped alongside yuneta, and
#       must link dynamically against the host's libssl / libcrypto /
#       libpcre / libz — same way every distro nginx package does.
#       Concretely:
#         - drop --with-openssl=../openssl + --with-openssl-opt=...
#         - drop --with-pcre=../pcre2 (was added for openresty in 1.8;
#           nginx had it earlier — both removed)
#         - drop --with-zlib=../zlib (already gone)
#         - drop the verify_static_linking block (its premise was that
#           libssl/libpcre/libz must NOT appear in ldd; that was wrong)
#       drop --enable-widec from ncurses. The 1.9 sweep enabled
#       wide-character ncurses, which installs as ncursesw (headers
#       in include/ncursesw/, lib as libncursesw.a). Yuneta's consumers
#       (modules/c/console, utils/c/{ycommand,ycli,mqtt_tui})
#       all include <ncurses/ncurses.h> and link ncurses.a (narrow API),
#       so the flag broke the whole console/CLI layer. Nobody uses the
#       wide API yet, so just drop the flag.
#   version 1.11
#       re-enable --enable-widec on ncurses, this time with the consumer
#       side also updated. Narrow ncurses without setlocale renders any
#       byte >= 0x80 through unctrl(), turning UTF-8 emoji into "M-x"
#       escapes in ycli/mqtt_tui (e.g. the "👤" prefix in BFF logs).
#       Wide ncurses installs libncursesw.a / libpanelw.a and headers
#       in include/ncursesw/. The 1.9 attempt failed because consumers
#       still linked panel.a/ncurses.a and included <ncurses/ncurses.h>.
#       Companion changes (must land together):
#         - modules/c/console/src/help_ncurses.{h,c}:
#               <ncurses/ncurses.h> -> <ncursesw/ncurses.h>
#               <ncurses/panel.h>   -> <ncursesw/panel.h>
#               setlocale(LC_ALL, "") before initscr()
#         - utils/c/ycommand/CMakeLists.txt,
#           utils/c/ycli/CMakeLists.txt,
#           utils/c/mqtt_tui/CMakeLists.txt:
#               panel.a -> panelw.a, ncurses.a -> ncursesw.a
#       Existing waddnstr / mvwaddstr calls keep working unchanged: the
#       narrow API in libncursesw is UTF-8-aware once the locale is set,
#       so it counts cells per character (not per byte).
#   version 1.12
#       upgrade to nginx release-1.30.1 (was release-1.28.3) to fix
#       CVE-2026-42945. nginx is a separate binary that links
#       dynamically against the host libssl/libpcre/libz (see version
#       1.10), so this is a pin-only bump: no yuneta consumer, header
#       or CMakeLists change rides along.
#       upgrade to openresty 1.29.2.4 (was 1.29.2.3): patch within the
#       same 1.29.2 series, same separate-dynamic-binary rationale.
#       upgrade to openssl 3.6.2 (was 3.6.1): patch within the 3.6
#       series, no API change. Stayed on 3.6 (not 4.0): 4.0 is non-LTS
#       (EOL 2027-05) and removes engines/legacy init; deferred as a
#       separate decision.
#   version 1.13
#       upgrade to nginx release-1.30.2 (was release-1.30.1) to fix
#       CVE-2026-9256 (buffer overflow in ngx_http_rewrite_module).
#       Same pin-only bump rationale as 1.12: nginx is a separate
#       binary linked dynamically against the host, no yuneta consumer
#       change rides along. openresty pin (1.29.2.4, based on nginx
#       1.29.2) is NOT covered by this fix — track upstream openresty
#       for a 1.29.2.5+ that picks up the patch before bumping it.
#   version 1.14
#       upgrade to openresty 1.29.2.5 (was 1.29.2.4): backports the
#       CVE-2026-9256 patch into the openresty-bundled nginx core
#       (released 2026-05-22, day after nginx 1.30.2). Also pulls in
#       a proxy_protocol v2 overflow/over-read hardening fix. Same
#       pin-only bump rationale.
#       (Compared to v1.13, this completes the CVE-2026-9256 coverage:
#        v1.13 patched the standalone nginx binary, v1.14 patches the
#        openresty binary that actually runs in front of yuneta SPAs.)

#   version 1.15
#       cross-distro install layout: force -DCMAKE_INSTALL_LIBDIR=lib on the
#       CMake-based libs (jansson, mbedtls, pcre2, argp-standalone). On RHEL
#       /Rocky/Alma, CMake's GNUInstallDirs defaults CMAKE_INSTALL_LIBDIR to
#       lib64, so mbedtls + pcre2 landed in outputs_ext/lib64/ while the
#       yuneta build only link_directories() outputs_ext/lib (see
#       tools/cmake/project.cmake) — link failures for libpcre2-8.a /
#       libmbedtls.a. Forcing lib keeps a single outputs_ext/lib on every
#       distro. No-op on Debian (already lib). openssl already uses
#       --libdir=lib; liburing / ncurses / libbacktrace are autotools and
#       default to lib.
#   version 1.16
#       upgrade to openssl 3.6.3 (was 3.6.2): security patch release within
#       the 3.6 series, no API change. Fixes one High CVE (CVE-2026-45447,
#       heap use-after-free in PKCS7_verify) plus a batch of CMS / QUIC /
#       ASN.1 / AES CVEs. openssl is linked statically into every yuno, so
#       every yuno must be rebuilt + relinked to pick it up. Stayed on 3.6
#       (not 4.0) — same LTS rationale as 1.12.
#   version 1.17
#       upgrade to nginx release-1.31.2 (was release-1.30.2) to fix three
#       CVEs: CVE-2026-42530 (use-after-free in ngx_http_v3_module),
#       CVE-2026-42055 (buffer overflow in the HTTP/2 paths of
#       ngx_http_proxy_module / ngx_http_grpc_module) and CVE-2026-48142
#       (buffer overread in ngx_http_charset_module). Same pin-only bump
#       rationale as 1.12 / 1.13: nginx is a separate binary linked
#       dynamically against the host libssl/libpcre/libz (see version
#       1.10), so no yuneta consumer, header or CMakeLists change rides
#       along. NOTE: 1.31.x is the nginx *mainline* branch (odd minor),
#       not the 1.30.x stable line we were on — chosen because the fixes
#       landed there; revisit if a 1.30.x stable backport appears.
#       openresty (1.29.2.5) is a separate binary and is NOT covered by
#       this bump — track upstream openresty for a release that picks up
#       these patches before bumping it.
#   version 1.18
#       upgrade to openresty 1.31.1.1 (was 1.29.2.5): advances the
#       openresty-bundled nginx core from 1.29.2 to 1.31.1 (released
#       2026-05-29). Same pin-only / separate-dynamic-binary rationale as
#       v1.14 — no yuneta consumer change rides along; openresty links
#       dynamically against host libssl/libpcre/libz, so its bundled
#       OpenSSL 3.5.6 is irrelevant to our build.
#       CVE STATUS: nginx 1.31.1 core fixes CVE-2026-9256 (already had a
#       backport in 1.29.2.5). It does NOT cover the three CVEs fixed in
#       nginx 1.31.2 (2026-06-17): CVE-2026-42530 (http_v3 UAF),
#       CVE-2026-42055 (proxy/grpc HTTP/2 overflow) and CVE-2026-48142
#       (charset overread). openresty 1.31.1.1 was tagged 2026-05-29,
#       before nginx 1.31.2 — so the openresty binary remains exposed to
#       those three until upstream ships a 1.31.x.y based on >= nginx
#       1.31.2 (or backports). The standalone nginx binary IS patched
#       (pinned to release-1.31.2, v1.17). Track upstream openresty.
#   version 1.19
#       upgrade to liburing-2.15 (was liburing-2.14). No API/ABI change
#       and no removed/renamed symbols, so no yuneta consumer, header or
#       CMakeLists change rides along. Two of the bug fixes land on the
#       exact APIs the event loop uses (kernel/c/yev_loop/src/yev_loop.c):
#         - io_uring_peek_cqe(): drops out-of-line round trips and a
#           redundant acquire ordering (used in yev_loop_run drain path).
#         - stale CQE pointer fix on wait-with-timeout errors
#           (io_uring_wait_cqe_timeout in the loop's wait path).
#       The new helpers (register_bpf_filter / register_query /
#       register_zcrx_ctrl) are additive and unused here. liburing.a is
#       linked statically into every yuno, so every yuno that links
#       yev_loop must be rebuilt + relinked to pick it up.

#   version 1.20
#       upgrade to jansson v2.15.1 (was v2.15.0): patch release within the
#       2.15 series (2026-06-30), no API/ABI change. libjansson.a is linked
#       statically into every yuno (and jansson is routed through gbmem_*),
#       so every yuno must be rebuilt + relinked to pick it up — no consumer,
#       header or CMakeLists change rides along. Relevant fixes:
#         - Limit recursion depth in json_dump / json_equal / json_deep_copy
#           to prevent stack overflow on deeply nested JSON (anti-DoS
#           hardening; those three run on every kw serialize/compare/copy).
#         - Reject negative string length in the json_pack "s#" / "+#"
#           formats (json_pack is used pervasively across the kernel).
#         - Include the object key / array index in json_unpack type-mismatch
#           error messages (better diagnostics).
#       Build-side: CMake now only exports json_ / jansson_ symbols and only
#       passes --default-symver when the linker supports it — helps the
#       fully-static / cross (ARM/RISCV) builds. No CVE announced.

#   version 1.21
#       upgrade to mbedtls-4.2.0

#   version 1.22
#       jansson v2.15.1 + patches/jansson/0001-load-stop-the-lexer-when-a-save-fails.patch
#       (first patch of this directory: every patch under patches/<lib>/ is
#       applied after the checkout of <lib>, see apply_patches). The lexer
#       ignored a failed save of a token byte (the allocator refuses a block
#       larger than MEM_MAX_BLOCK), and lex_scan_string() then read and wrote
#       past its buffers: a heap overflow from json text alone, a string
#       longer than about half of the largest block. Upstream has not fixed
#       it (v2.15.1 and master, 2026-09-23). Now the lexer stops with
#       json_error_out_of_memory, and every allocation failure of the parser
#       sets that error. No API/ABI change, no symbol added or removed, no
#       header change: no consumer, header or CMakeLists change rides along.
#       libjansson.a is linked statically into every yuno, so every yuno must
#       be rebuilt + relinked to pick it up. Verify: `strings` of the
#       installed libjansson.a has "not enough memory" (load.o had none).

#   version 1.23
#       openresty 1.31.1.1 from its release tarball (openresty.org, sha256
#       pinned as SHA256_OPENRESTY in repos2clone.sh, downloaded and checked
#       by extrae.sh) instead of the git tag + `make`. That `make` ran
#       util/mirror-tarballs, which fetches ~45 modules as tarballs from
#       github.com and stops where only git reaches GitHub. The release
#       tarball is the output of mirror-tarballs, with the same modules at the
#       same versions, and ./configure keeps its flags: the openresty binary is
#       built from the same sources. No library version changes and no
#       consumer, header or CMakeLists change rides along; the bump is because
#       the scripts changed. Every node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again.

#   version 1.24
#       Security bumps, before the deploy of SDK 7.27.x:
#         - openssl-3.6.5 (was openssl-3.6.3): 3.6.4 (2026-08-25) and 3.6.5
#           (2026-09-29) are security releases, ~25 CVEs, the worst "High"
#           (an out-of-bounds access after SSL_set_SSL_CTX() in a handshake,
#           DTLS 1.2 DoS, EC/SM2 timing side channels, CMS/CMP, QUIC).
#           libssl.a / libcrypto.a are linked statically into every yuno.
#           Kept on the 3.6 branch (4.0.x is a major).
#         - pcre2-10.49 (was pcre2-10.47): 10.48 fixes six GHSA advisories
#           (out-of-bounds reads/writes in DFA, invalid UTF, 32-bit compile,
#           serialization), 10.49 one more (an out-of-bounds write with a
#           growable JIT stack). libpcre2-8.a is linked statically
#           (timeranger2, c_tranger, json_replace_vars). The API additions
#           of 10.48 are unused here.
#         - nginx release-1.31.7 (was release-1.31.2): CVE-2026-42533 (map
#           regex heap overflow), CVE-2026-60005, CVE-2026-56434 (SSI UAF),
#           CVE-2026-90439 (HTTP/3), CVE-2026-15176 (alias after rewrite),
#           CVE-2026-93479 (string expressions), CVE-2026-95101 (HTTP/3 body),
#           CVE-2026-97629 (session ticket keys), CVE-2026-97205 (SSI + AIO).
#           A separate binary linked against the system's libs.
#       openresty stays 1.31.1.1 (no newer upstream release, 2026-10-15): its
#       nginx 1.31.1 core is still exposed to the CVEs of 1.31.2..1.31.7.
#       No API/ABI change that a consumer sees: no header or CMakeLists change
#       rides along. Every yuno must be rebuilt and relinked; every node that
#       builds from source must run `./extrae.sh && ./configure-libs.sh` again.

#   version 1.25
#       upgrade to nginx release-1.31.8 (was release-1.31.7): no security
#       fix. Bug fixes: HTTP/3 SIGBUS on strict-alignment platforms, false
#       "recv() failed (5: Input/output error)" alerts with kernel TLS and
#       OpenSSL >= 3.2, workers that exited on an invalid
#       "working_directory". One change of behaviour: a relative
#       "working_directory" is now relative to the nginx prefix, not to the
#       current directory. No nginx.conf of the tree or of the nodes uses
#       that directive (checked 2026-10-22). A separate binary linked
#       against the system's libs: no yuneta consumer, header or CMakeLists
#       change rides along, and no yuno needs a relink. openresty stays
#       1.31.1.1 (no newer upstream release, 2026-10-22). Every node that
#       builds from source must run `./extrae.sh && ./configure-libs.sh`
#       again.

#   version 1.26
#       jansson from artgins/jansson, Yuneta's own JSON library (was
#       akheron/jansson v2.15.1 + patches/jansson/): TAG_JANSSON is the
#       annotated tag 2.15.1-yuneta.1, upstream v2.15.1 with Yuneta's series
#       (on master, rebased on each upstream release). The series
#       carries the lexer fix that was patches/jansson/0001 (configure-libs
#       1.22), now stopping only on a failed save (a top-level number or
#       literal followed by a byte that is not UTF-8 answers as upstream
#       again), and the speed changes of the performance round of 7.28.0:
#       ASCII eight bytes at a time in the dump and the UTF-8 check, runs in
#       the lexer, a seeded hash of 32-bit words in place of lookup3, a short
#       string in one block, a string token without its own allocation, the
#       loop check without a hashtable for 32 levels, the dump gathered in a
#       buffer; and a key that cannot be dumped fails the dump (it wrote
#       invalid json and answered 0). The API does not change; what a custom
#       allocator sees does, and a dump callback that fails once fails the
#       dump. jansson is built with JANSSON_THREAD_SAFE_REFCOUNT=OFF (Yuneta
#       has no threads): jansson_config.h changes, so every yuno must be
#       rebuilt (not only relinked); every node that builds from source must
#       run `./extrae.sh && ./configure-libs.sh` again.

#   version 1.27
#       openresty 1.31.8.1 (was 1.31.1.1): its nginx core goes from 1.31.1 to
#       1.31.8, and with it the three CVEs fixed in nginx 1.31.2 that the
#       openresty binary -- the one in front of the SPAs -- still carried:
#       CVE-2026-42530 (use-after-free, ngx_http_v3_module), CVE-2026-42055
#       (buffer overflow, HTTP/2 paths of the proxy and grpc modules),
#       CVE-2026-48142 (buffer overread, ngx_http_charset_module). A separate
#       binary linked against the system's libs: no yuno needs a relink.
#       Every node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again.

#   version 1.28
#       openresty is skipped, with a warning, on a target its LuaJIT does not
#       support (riscv64: lj_arch.h stops with "Architecture not supported").
#       It was the last block, so on such a target everything else installed
#       and the script died before writing VERSION_INSTALLED.txt. The target
#       is asked to LuaJIT itself (its lj_arch.h preprocessed with $CC), not
#       to a list. The node serves with nginx. re-install-libs.sh skips it
#       the same way. Same libraries and binaries on every other target:
#       nothing to rebuild there.

#   version 1.29
#       upgrade to mbedtls v4.3.0 (was v4.2.0): 22 security advisories, most
#       of them in TLS 1.2/1.3 handshakes, session resumption and X.509
#       (CVE-2026-115490: a TLS client finishing a 1.3 handshake without
#       keying material; CVE-2026-93831: a 1.3 ticket resumed as 1.2 with an
#       all-zero master secret; CVE-2026-93844: use-after-free in 1.2
#       renegotiation), plus Spectre-PHT hardening. mbedtls is linked only
#       with CONFIG_HAVE_MBEDTLS, which is off by default and on every node:
#       no deployed binary carries it. A build with it on must be redone;
#       every node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again.

#   version 1.30
#       jansson 2.15.1-yuneta.2 (was -yuneta.1): stream_get() shows the
#       compiler that a UTF-8 sequence is at most 4 bytes, so GCC 14/15 at
#       -O3 -DNDEBUG no longer warn -Wstringop-overflow in load.c. No
#       answer changes (differential test with -a, the same allocations).
#       clones and submodule updates retry after 30, 90, 180 s
#       (git_with_retry) and never wait for a username
#       (GIT_TERMINAL_PROMPT=0). Every node that builds from source must
#       run `./extrae.sh && ./configure-libs.sh` again, then rebuild the SDK
#       and every yuno (jansson is linked into every binary).

#   version 1.31
#       upgrade to nginx release-1.31.9 (was release-1.31.8): ten CVEs. With
#       the modules built here (http_v2, ssl, stream, stream_ssl; no http_v3,
#       no mail, no ssl_preread) and the nginx.conf of the nodes (http2 on,
#       TLSv1.3, a resolver; no PROXY protocol, no alias with try_files, no
#       stream{} block), four can be reached: CVE-2026-123007 (memory
#       corruption in HTTP/2 flow control, major), CVE-2026-118899 (infinite
#       loop reading a request body over TLS 1.3, major), CVE-2026-123633
#       (use-after-free in HTTP/2) and CVE-2026-123634 (use-after-free in
#       the resolver). A separate binary linked against the system's libs:
#       no yuno needs a relink. openresty stays 1.31.8.1 (nginx 1.31.8 core,
#       no newer upstream release on 2026-11-18): it is still exposed. Every
#       node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again.

#   version 1.32
#       upgrade to openresty 1.31.9.1 (was 1.31.8.1): its nginx core goes
#       from 1.31.8 to 1.31.9, so the openresty binary gets the fixes of
#       the four CVEs of version 1.31 that the nodes can reach
#       (CVE-2026-123007, CVE-2026-118899, CVE-2026-123633,
#       CVE-2026-123634). Bundled modules move too (LuaJIT 2.1-20261117,
#       ngx_stream_lua 0.0.20rc4, lua-resty-openssl 1.10.0, and others;
#       new: lua-resty-openssl-aux-module 0.3.0, BSD-2-Clause).
#       upgrade to nginx release-1.31.10 (was release-1.31.9):
#       CVE-2026-132779 (excessive CPU with `ssl_early_data`) and a CPU hog
#       with SSL connections to backends. No configuration of the nodes
#       uses `ssl_early_data` or `proxy_pass https`. Both are separate
#       binaries linked against the system's libs: no yuno needs a relink.
#       Every node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again.

#   version 1.33
#       every input of the build is pinned by content, not by name. Each
#       TAG_<LIB> of repos2clone.sh has its COMMIT_<LIB>, and extrae.sh and
#       this script stop, with both commits, when the tag checks out another
#       one (checkout_pinned): a tag moved upstream no longer builds.
#       libbacktrace, which was cloned at whatever its master was that day,
#       is pinned to a commit (0b9b49c, its master since 2026-09-03). The
#       Python modules that generate mbedtls' sources are installed from
#       requirements/mbedtls-tools.txt and requirements/mbedtls.txt, with
#       --require-hashes (they were `pip install --upgrade pip setuptools
#       wheel` and unpinned ranges). `scripts/release_pins.sh` checks the
#       pins against upstream and writes them after a bump. The same tags,
#       the same commits and the same module versions as a 1.32 built on
#       2026-12-03: the installed libraries come out the same, and no yuno
#       needs a rebuild for it. A node whose 1.32 cloned libbacktrace before
#       2026-09-03 gets its newer master. Every node that builds from source
#       must run `./extrae.sh && ./configure-libs.sh` again.

#   version 1.34
#       openresty's release tarball is kept in sources/, in the repository,
#       and extrae.sh takes it from there: openresty.org answered 502 for a
#       day (2026-12-05) and the round stopped at the download, after every
#       clone was done. The tarball is checked against SHA256_OPENRESTY as
#       before, whatever it comes from; extrae.sh downloads it, into
#       sources/, only when sources/ has none of the tag (a bump of
#       TAG_OPENRESTY not saved yet). The same tarball as 1.33 (same
#       sha256): the installed openresty comes out the same, and nothing
#       needs a rebuild for it. Every node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again.

#   version 1.35
#       openresty is removed. It is not extracted, built or installed any
#       more, and its release tarball leaves sources/. nginx is the only web
#       server of Yuneta, and the nodes that served with openresty serve with
#       nginx since 2026-12-06. The other libraries are the same as in 1.34,
#       so no yuno needs a rebuild. Every node that builds from source must
#       run `./extrae.sh && ./configure-libs.sh` again. The tree that an
#       earlier version installed in /yuneta/bin/openresty stays on the node
#       until somebody removes it.

#   version 1.36
#       requirements/mbedtls.in keeps jsonschema and types-jsonschema below
#       4.18, and requirements/mbedtls.txt is written again from it. From
#       4.18 on jsonschema needs referencing and rpds-py, a Rust module with
#       no wheel for riscv64: pip tried to build it there, with no maturin
#       and no Rust, and the round of 1.33 to 1.35 stopped on a riscv64
#       node. jsonschema 4.17.3 needs pyrsistent, which has a wheel of pure
#       Python. jsonschema only validates the JSON of the drivers, and the
#       sources that mbedtls generates are the same, byte for byte. The
#       libraries are the same as in 1.35, so no yuno needs a rebuild.
#       Every node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again.

#   version 1.37
#       upgrade to nginx release-1.31.11 (was release-1.31.10): six CVEs.
#       With the modules built here and the nginx.conf of the nodes, one can
#       be reached: CVE-2026-141128 (segmentation fault of a worker with
#       TLSv1.3, when a connection goes to keepalive with a write pending).
#       The other five need a subrequest while a request body is discarded
#       (no node uses ssi or mirror), underscores_in_headers with FastCGI,
#       SCGI or uwsgi, a variable in root or alias, HTTP/3, or the mp4
#       module (none of them used or built). Fixes in HTTP/2 flow control
#       and in the resolver come with it, and the nodes use both. A separate
#       binary linked against the system's libs: no yuno needs a relink.
#       Every node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again.

#   version 1.38
#       upgrade to pcre2-10.50 (was pcre2-10.49): twelve GHSA advisories, two
#       of them "high" (GHSA-xp6h-2mfg-88g9 and GHSA-46fg-xrp3-pq67: writes
#       out of bounds in the JIT matcher). A pattern of a user reaches the
#       JIT here: the `rkey` of timeranger2, which open-list and the lists of
#       the control center take. libpcre2-8.a is linked statically, so every
#       yuno must be rebuilt and relinked. No header or CMakeLists change
#       rides along. Every node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again.

#   version 1.39
#       new library: zstd v1.6.0 (libzstd.a, static). timeranger2 compresses
#       with it the files of a topic that take no more records
#       (DESIGN-compression.md), and every binary that links timeranger2
#       links it. Built with no threads, no legacy formats and no programs,
#       and with the `fast` compressor alone (levels 1 and 2, any other level
#       falls to it): the others were not better on the stores, and they are
#       half of the library. Its debug information is the line numbers.
#       The other libraries are the same as in 1.38.
#       Every node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again: without libzstd.a no yuno
#       links.

#   version 1.40
#       the build works as the own user of a developer (a member of the group
#       yuneta) on a machine that has the package installed, whose files are
#       of the user yuneta. `make install` of nginx copied its stock files
#       over those of the package, which only yuneta can write, and the
#       script died in its last step ("cp: cannot create regular file
#       '/yuneta/bin/nginx/conf/koi-win': Permission denied"), before
#       VERSION_INSTALLED.txt. And what it installs is open to the group: some
#       installers set the mode of their directories, and a second user of
#       the group could not build over the first one. The libraries are the
#       same as in 1.39.
#   version 1.41
#       that last step (open_to_group) died with "Permission denied" on the
#       *_temp directories that nginx makes when it runs, if the user that
#       builds is not the one of nginx. It leaves out what the user cannot
#       enter, and its failure says what to do and does not stop the script.
#       The libraries are the same as in 1.39.

#   version 1.42
#       upgrade to liburing-2.16 (was liburing-2.15): fixes in the setup of a
#       ring on memory of the application and in the registered waits, and
#       nothing of security.
#       every library, and nginx, is built with the exploit mitigations that
#       the SDK asks for its own code (tools/cmake/project.cmake): a canary
#       in the functions with arrays (-fstack-protector-strong) and the
#       checked calls of the libc (_FORTIFY_SOURCE). nginx is linked with
#       relro, now and noexecstack, as a yuno is. The compilers of Ubuntu add
#       the two first by themselves, and the ones of Debian and RHEL do not,
#       so the packages had none in the libraries. The cost was measured: no
#       difference in 66 pairs of runs of the performance programs.
#       Every yuno must be rebuilt and relinked. Every node that builds from
#       source must run `./extrae.sh && ./configure-libs.sh` again.

#   version 1.43
#       mbedtls v4.1.2 (was v4.3.0): from the last release to the branch with
#       long support, 4.1 LTS, until March 2029. The two are of the same day
#       and fix the same advisories. The team that takes mbedtls over in
#       April 2027 looks first at that branch. mbedtls is linked only with
#       CONFIG_HAVE_MBEDTLS, off by default and on every node: the other
#       libraries, and every binary of a node, are the same as in 1.42.
#       Every node that builds from source must run
#       `./extrae.sh && ./configure-libs.sh` again.

VERSION="1.43"


source ./repos2clone.sh
PATCHES_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/patches"
REQUIREMENTS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/requirements"
export CC=cc
export CFLAGS="-Wno-error=char-subscripts -O3 -g -DNDEBUG" # let each library to be, or not

#  The exploit mitigations of tools/cmake/project.cmake. _FORTIFY_SOURCE is
#  left alone when the compiler defines it by itself: a -D would LOWER the 3
#  of Ubuntu to 2.
CFLAGS="$CFLAGS -fstack-protector-strong"
if ! $CC -O2 -dM -E -x c /dev/null | grep -q "#define _FORTIFY_SOURCE "; then
    CFLAGS="$CFLAGS -D_FORTIFY_SOURCE=2"
fi
HARDENING_LDFLAGS="-Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack"
export MAKEFLAGS="-j$(nproc)"

[ -f "./VERSION_INSTALLED.txt" ] && rm "./VERSION_INSTALLED.txt"

#  A clone never waits for a username: GitHub answers 401 to anonymous
#  clones of public repos when it is loaded (several nodes cloning at once),
#  and git then asks on the terminal, which hangs an unattended run.
#  Fail instead, with the error.
export GIT_TERMINAL_PROMPT=0

#  Exit immediately if a command exits with a non-zero status.
set -e

#-----------------------------------------------------#
#   Get yunetas base path:
#   Resolve YUNETAS_BASE:
#       1) $YUNETAS_BASE if valid dir,
#       2) /yuneta/development/yunetas,
#       3) /yuneta/development,
#       else fail.
#-----------------------------------------------------#
# If env is set but invalid, warn and ignore
if [[ -n "${YUNETAS_BASE:-}" && ! -d "$YUNETAS_BASE" ]]; then
    echo "Warning: YUNETAS_BASE is set to '$YUNETAS_BASE' but is not a directory. Falling back..." >&2
    unset YUNETAS_BASE
fi

# Pick first existing candidate
if [[ -z "${YUNETAS_BASE:-}" ]]; then
    for d in "/yuneta/development/yunetas" "/yuneta/development"; do
        if [[ -d "$d" ]]; then
            YUNETAS_BASE="$d"
            break
        fi
    done
fi

# Hard fail if still unset
if [[ -z "${YUNETAS_BASE:-}" ]]; then
    echo "Error: Could not determine YUNETAS_BASE. Set the env var or ensure /yuneta/development[/yunetas] exists." >&2
    exit 1
fi

export YUNETAS_BASE
echo "Using YUNETAS_BASE: $YUNETAS_BASE"

# Optional: verify a required file (uncomment if needed)
# req="${YUNETAS_BASE}/tools/cmake/project.cmake"
# if [[ ! -f "$req" ]]; then
#     echo "Error: Missing required file: $req" >&2
#     exit 1
# fi

YUNETA_INSTALL_PREFIX="${YUNETAS_BASE}/outputs_ext"

rm -rf "$YUNETA_INSTALL_PREFIX"
mkdir -p "$YUNETA_INSTALL_PREFIX"

export PKG_CONFIG_PATH="$YUNETA_INSTALL_PREFIX/lib/pkgconfig"

#------------------------------------------
#   Patches
#------------------------------------------
# Apply every patches/<lib>/*.patch to the checkout of <lib> (run from its
# directory). A patch already applied (a second run of this script over the
# same checkout) is skipped; a patch that does not apply stops the script.
apply_patches() {
    local lib="$1"
    local p
    for p in "$PATCHES_DIR/$lib/"*.patch; do
        if [ ! -f "$p" ]; then
            continue
        fi
        if git apply --reverse --check "$p" 2>/dev/null; then
            echo "patch already applied: $p"
        else
            echo "apply patch: $p"
            git apply "$p"
        fi
    done
}

#------------------------------------------
#   Jansson
#------------------------------------------
echo "===================== JANSSON ======================="
cd build/jansson

checkout_pinned jansson "$TAG_JANSSON" "$COMMIT_JANSSON" || exit 1   # its fixes are commits of artgins/jansson

mkdir -p build
cd build

cmake -DCMAKE_INSTALL_PREFIX:PATH="${YUNETA_INSTALL_PREFIX}" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DJANSSON_BUILD_DOCS=OFF \
    -DJANSSON_EXAMPLES=OFF \
    -DJANSSON_WITHOUT_TESTS=ON \
    -DJANSSON_THREAD_SAFE_REFCOUNT=OFF \
    ..
make
make install
cd ..
cd ../..

#------------------------------------------
#   liburing
#------------------------------------------
echo "===================== liburing ======================="
cd build/liburing

checkout_pinned liburing "$TAG_LIBURING" "$COMMIT_LIBURING" || exit 1

./configure --prefix="${YUNETA_INSTALL_PREFIX}"

make
make install
cd ../..

#------------------------------------------
#   mbedtls
#------------------------------------------
echo "===================== MBEDTLS ======================="
cd build/mbedtls

checkout_pinned mbedtls "$TAG_MBEDTLS" "$COMMIT_MBEDTLS" || exit 1
git_with_retry submodule update --init --recursive

VENV_DIR=".venv"
# Create venv if it doesn't exist
if [ ! -d "$VENV_DIR" ]; then
    python3 -m venv "$VENV_DIR"
fi

# Activate venv
# shellcheck disable=SC1091
source "$VENV_DIR/bin/activate"

# The Python modules that generate mbedtls' sources, each at the version and
# sha256 of requirements/mbedtls*.txt (pip refuses any other file). markupsafe
# is built from its sdist on a recent Python: setuptools and wheel go in
# first, and the build uses THEM (--no-build-isolation), not whatever
# setuptools PyPI serves that day.
python3 -m pip install --require-hashes --only-binary :all: \
    -r "$REQUIREMENTS_DIR/mbedtls-tools.txt"
python3 -m pip install --require-hashes --no-build-isolation \
    -r "$REQUIREMENTS_DIR/mbedtls.txt"

mkdir -p build
cd build

cmake -DCMAKE_INSTALL_PREFIX:PATH="${YUNETA_INSTALL_PREFIX}" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DUSE_SHARED_MBEDTLS_LIBRARY=Off \
    -DUSE_STATIC_MBEDTLS_LIBRARY=On \
    -DENABLE_TESTING=Off \
    -DENABLE_PROGRAMS=Off \
    ..
make
make install
cd ..
cd ../..

#------------------------------------------
#   openssl
#------------------------------------------
echo "===================== OPENSSL ======================="
cd build/openssl

checkout_pinned openssl "$TAG_OPENSSL" "$COMMIT_OPENSSL" || exit 1
git_with_retry submodule update --init

#    --openssldir=/yuneta/bin/ssl3 \

./config \
    --prefix="${YUNETA_INSTALL_PREFIX}" \
    --libdir=lib \
    -fPIC \
    no-tests \
    no-shared \
    no-docs \
    no-dso \
    no-sock \
    enable-ssl-trace
make
make install
cd ../..

#------------------------------------------
#   PCRE
#------------------------------------------
echo "===================== PCRE2 ======================="
cd build/pcre2

checkout_pinned pcre2 "$TAG_PCRE2" "$COMMIT_PCRE2" || exit 1
git_with_retry submodule update --init

mkdir -p build
cd build
cmake -DCMAKE_INSTALL_PREFIX:PATH="${YUNETA_INSTALL_PREFIX}" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_STATIC_LIBS=ON \
    -DBUILD_SHARED_LIBS=OFF \
    -DPCRE2_BUILD_PCRE2_16=ON \
    -DPCRE2_BUILD_PCRE2_32=ON \
    -DPCRE2_STATIC_PIC=ON \
    -DPCRE2_SUPPORT_JIT=ON \
    -DPCRE2_BUILD_PCRE2GREP=OFF \
    -DPCRE2_BUILD_TESTS=OFF \
    ..

make
make install
cd ..
cd ../..

#------------------------------------------
#   zstd
#------------------------------------------
echo "===================== ZSTD ======================="
cd build/zstd

checkout_pinned zstd "$TAG_ZSTD" "$COMMIT_ZSTD" || exit 1

mkdir -p build-yuneta
cd build-yuneta

ZSTD_ONLY_FAST=""
for compressor in DFAST GREEDY LAZY LAZY2 BTLAZY2 BTOPT BTULTRA; do
    ZSTD_ONLY_FAST="${ZSTD_ONLY_FAST} -DZSTD_EXCLUDE_${compressor}_BLOCK_COMPRESSOR"
done

cmake -DCMAKE_INSTALL_PREFIX:PATH="${YUNETA_INSTALL_PREFIX}" \
    -DCMAKE_C_FLAGS="${CFLAGS} -g1 ${ZSTD_ONLY_FAST}" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DZSTD_BUILD_STATIC=ON \
    -DZSTD_BUILD_SHARED=OFF \
    -DZSTD_BUILD_PROGRAMS=OFF \
    -DZSTD_BUILD_TESTS=OFF \
    -DZSTD_MULTITHREAD_SUPPORT=OFF \
    -DZSTD_LEGACY_SUPPORT=OFF \
    ../build/cmake
make
make install
cd ..
cd ../..

#------------------------------------------
#   libbacktrace
#------------------------------------------
echo "===================== libbacktrace ======================="
cd build/libbacktrace

checkout_pinned libbacktrace "" "$COMMIT_LIBBACKTRACE" || exit 1

./configure --prefix="${YUNETA_INSTALL_PREFIX}" \
    --disable-shared \
    --with-pic
make
make install
cd ../..

#------------------------------------------
#   argp-standalone
#------------------------------------------
echo "===================== ARGP-STANDALONE ======================="
cd build/argp-standalone

checkout_pinned argp-standalone "$TAG_ARGP_STANDALONE" "$COMMIT_ARGP_STANDALONE" || exit 1

mkdir -p build
cd build

cmake -DCMAKE_INSTALL_PREFIX:PATH="${YUNETA_INSTALL_PREFIX}" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    ..
make
make install
cd ..
cd ../..


#------------------------------------------
#   libncurses
#------------------------------------------
echo "===================== NCURSES ======================="
cd build/ncurses

checkout_pinned ncurses "$TAG_NCURSES" "$COMMIT_NCURSES" || exit 1

./configure \
    --prefix="${YUNETA_INSTALL_PREFIX}" \
    --datarootdir=/yuneta/bin/ncurses \
    --with-default-terminfo-dir=/yuneta/bin/ncurses/terminfo \
    --without-cxx --without-cxx-binding \
    --without-ada \
    --without-manpages \
    --without-tests \
    --without-progs \
    --without-debug \
    --with-pic \
    --enable-sp-funcs \
    --enable-widec
make
make install
cd ../..


#------------------------------------------
#   nginx
#------------------------------------------
echo "===================== NGINX ======================="
cd build/nginx

checkout_pinned nginx "$TAG_NGINX" "$COMMIT_NGINX" || exit 1

./auto/configure \
    --prefix=/yuneta/bin/nginx \
    --with-http_ssl_module \
    --with-http_v2_module \
    --with-http_realip_module \
    --with-http_stub_status_module \
    --with-http_gzip_static_module \
    --with-http_secure_link_module \
    --with-stream \
    --with-stream_ssl_module \
    --with-threads \
    --with-file-aio \
    --with-pcre-jit \
    --with-ld-opt="$HARDENING_LDFLAGS"
make
install_nginx
cd ../..


#------------------------------------------
#   The group yuneta can build over it
#------------------------------------------
open_to_group "$YUNETA_INSTALL_PREFIX" /yuneta/bin/nginx /yuneta/bin/ncurses


#------------------------------------------
#   Save the version installed
#------------------------------------------
echo "Version $VERSION installed"
echo "$VERSION" > VERSION_INSTALLED.txt
echo "" >> VERSION_INSTALLED.txt

unset CC
unset CFLAGS
unset PKG_CONFIG_PATH
