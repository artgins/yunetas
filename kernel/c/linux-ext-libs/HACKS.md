# Hacks of External libraries


## OpenSSL — static build options

OpenSSL is built with `no-dso` and `no-sock` in `configure-libs.sh`
to produce a clean `libcrypto.a` for fully static GCC/Clang binaries.

**no-dso**
: Removes the DSO (Dynamic Shared Object) engine loader, which normally
  calls `dlopen`/`dlsym` to load hardware crypto engine plugins at
  runtime.  In a fully static binary there are no `.so` files to load,
  so this code is dead weight and triggers a linker warning.

**no-sock**
: Removes the socket BIO layer (`bio_addr.c`, `bio_sock.c`), which
  provides `BIO_lookup_ex` (→ `getaddrinfo`) and `BIO_gethostbyname`.
  Yuneta never uses OpenSSL's built-in socket BIOs — all network I/O
  goes through `yev_loop` (io_uring) and `ytls` passes raw bytes to
  OpenSSL via custom memory BIOs.  Without this flag, the glibc resolver
  stubs end up in every binary that links `libcrypto.a` and the linker
  warns that they require glibc shared libraries at runtime even in an
  otherwise-static binary.


## Exploit mitigations in every library (configure-libs.sh 1.42)

`configure-libs.sh` puts `-fstack-protector-strong` in the `CFLAGS` of all the
libraries, and `-D_FORTIFY_SOURCE=2` if the compiler does not define it by
itself. These are the flags of `tools/cmake/project.cmake` for the code of the
SDK. nginx also gets `-z relro -z now -z noexecstack`, with `--with-ld-opt`.
The other libraries are archives, so the link of each yuno gives them.

`liburing` has none of the two. It is built without the libc
(`-ffreestanding`), and the canary and the checked calls are functions of the
libc.

To see it, count the calls to `__stack_chk_fail` in an archive:

```bash
nm outputs_ext/lib/libssl.a | grep -c 'U __stack_chk_fail'
```


## CMake install layout — force `lib`, never `lib64` (cross-distro)

The CMake-based libs (jansson, mbedtls, pcre2, argp-standalone) are built
in `configure-libs.sh` with `-DCMAKE_INSTALL_LIBDIR=lib`.

CMake's `GNUInstallDirs` derives `CMAKE_INSTALL_LIBDIR` from the host: it
is `lib` on Debian/Ubuntu but **`lib64`** on RHEL/Rocky/Alma. The Yuneta
kernel links its static deps from a single hard-coded path —
`link_directories("${YUNETAS_BASE}/outputs_ext/lib")` in
`tools/cmake/project.cmake` — so on RHEL `libmbedtls.a` / `libpcre2-8.a`
would land in `outputs_ext/lib64/` and the link would fail
(`cannot find -lpcre2-8`). Forcing `lib` keeps one `outputs_ext/lib` on
every distro. It is a no-op on Debian (already `lib`). OpenSSL already
uses `--libdir=lib`; liburing / ncurses / libbacktrace are autotools and
default to `lib`.


## glibc NSS bypass for CONFIG_FULLY_STATIC

Fully static glibc binaries cannot use glibc's Name Service Switch (NSS)
because NSS loads `libnss_*.so` plugins at runtime via `dlopen`.
When `CONFIG_FULLY_STATIC=y` the following call sites are redirected to
pure-file implementations (`/etc/passwd`, `/etc/group`) defined in
`kernel/c/gobj-c/src/helpers.c`:

- `getpwuid`     → `static_getpwuid`
- `getpwnam`     → `static_getpwnam`
- `getgrnam`     → `static_getgrnam`
- `getgrouplist` → `static_getgrouplist`

DNS resolution is handled by `yuneta_getaddrinfo` / `yuneta_freeaddrinfo`
(defined in `kernel/c/yev_loop/src/static_resolv.c`, declared in
`static_resolv.h`), a minimal UDP resolver that reads `/etc/resolv.conf`
and `/etc/hosts` directly, bypassing glibc's NSS resolver chain.
`#define` macros in `static_resolv.h` redirect all `getaddrinfo` and
`freeaddrinfo` call sites in files that include that header.

> All utils and yunos in the suite (including `emailsender` since 7.4.3)
> build cleanly as fully static GCC/Clang binaries.


## Every input is pinned by content (configure-libs.sh 1.33)

A tag, a branch and a version range are NAMES, and whoever controls the
upstream account can point a name at other content. The release packages are
built from these inputs, and `SHA256SUMS` certifies only the result: a
package built from a re-pointed input has a correct sha256. So each input of
the scripts of this directory has a name for the person who reads it and a
pin by content that the build checks:

| Input | Name | Pin | Checked by |
|---|---|---|---|
| jansson, liburing, mbedtls, openssl, pcre2, argp-standalone, ncurses, nginx | `TAG_<LIB>` | `COMMIT_<LIB>` (`repos2clone.sh`) | `checkout_pinned`, in `extrae.sh` and in `configure-libs.sh` |
| libbacktrace (no releases, no tags) | none | `COMMIT_LIBBACKTRACE` | the same |
| submodules of mbedtls, openssl, pcre2 | none | the commit that their parent commit records | git |
| Python modules that generate mbedtls' sources | `requirements/mbedtls*.in` | `requirements/mbedtls-tools.txt`, `requirements/mbedtls.txt` (version and sha256 of every file) | `pip install --require-hashes` in `configure-libs.sh` |

`checkout_pinned <name> <tag> <commit>` (in `repos2clone.sh`) checks out the
tag and compares `git rev-parse HEAD^{commit}` with the pin. When they differ
it stops the script and prints both:

```
[!] ncurses: 'v6.4' is NOT the pinned commit: not built.
        checked out: c11444e368f1d5964bd0f81e6e3b0f8c8ccd09cc
        pinned:      79b9071f2be20a24c7be031655a5638f6032f29f   (repos2clone.sh)
    Either upstream moved the tag (do NOT build: find out why), or the tag
    was bumped here without its commit (scripts/release_pins.sh --write libs).
```

A pin is never written by hand. To move a library, change its `TAG_<LIB>`
and run the script that asks upstream:

```bash
# edit TAG_OPENSSL="openssl-3.6.6" in repos2clone.sh, then
scripts/release_pins.sh --write libs       # writes COMMIT_OPENSSL
git diff kernel/c/linux-ext-libs/repos2clone.sh   # ONE commit moved: the one you bumped
scripts/release_pins.sh                    # every pin against upstream, exit 1 on a moved name
```

`--write untagged` moves libbacktrace to upstream's `HEAD`, and `--write pip`
writes the requirements files again (it needs `uv`). Each of them is a change
to the scripts of this directory: bump `VERSION` in `configure-libs.sh`.

**What is NOT pinned** is everything outside this directory that a release
build takes: `.github/workflows/release-packages.yml` still names its
actions by tag (`actions/checkout@v7`, `softprops/action-gh-release@v3`) and
its container images by tag (`debian:13`, `rockylinux:9`), runs `pip install
yunetas` (kconfiglib comes with it) with no version, and installs the OS packages with
`apt-get` / `dnf` (those under the signature of the distribution). A release
is as trustworthy as those inputs on the day it is built.

Three notes on what the pins say:

- **libbacktrace** was cloned with no checkout at all, so each build linked
  the `master` of that day into every yuno. Its pin is the `master` of
  2026-09-03 (`0b9b49c`), the one the 7.33.0 packages were built from.
- **ncurses** comes from `github.com/mirror/ncurses`, a mirror that is not
  the project's. The tree of the pinned commit is byte for byte the official
  `ncurses-6.4.tar.gz` (sha256 `6931283d...48159`, compared file by file on
  2026-12-04), so the mirror adds no trust of its own once the commit is
  pinned.
- **mbedtls' Python modules** were `pip install --upgrade pip setuptools
  wheel` and the ranges of mbedtls' own `scripts/basic.requirements.txt`.
  `requirements/mbedtls.in` repeats those ranges (compare the two when
  `TAG_MBEDTLS` moves) and `mbedtls.txt` is their resolution for every Python
  from 3.9 on. markupsafe 2.0.1 has no wheel for Python 3.11 and later: it is
  built from its sdist with the setuptools of `mbedtls-tools.txt`
  (`--no-build-isolation`), not with one pip would fetch unpinned. A node
  with a Python or an architecture that some module has no wheel for stops
  at that `pip install` with pip's own error.


## jansson — Yuneta's own (`artgins/jansson`)

jansson is Yuneta's JSON library, and since `configure-libs.sh` 1.26 it is
Yuneta's own: `https://github.com/artgins/jansson`. It is upstream jansson
(`akheron/jansson`) plus a series of Yuneta's commits on its one branch,
`master`: the upstream release it sits on (tag `v2.15.1`) and the series on
top, linear, one commit per change. `master` is rewritten by each rebase, so
nothing builds from it: each state pinned here is an annotated tag
(`2.15.1-yuneta.2`), and `TAG_JANSSON` in `repos2clone.sh` names it. On each
upstream release the series is rebased onto it, and upstream's security
fixes are always brought in. Upstream's code is not reformatted; the code of
the series braces every block. The rules of the repo are in its `CLAUDE.md`.

Every change is checked with `test/differential/run.sh <commit>` in the
jansson repo: the same results, errors and positions, and the same bytes of
every dump as the commit pinned before, also under AddressSanitizer and
UndefinedBehaviorSanitizer.

What the series of `2.15.1-yuneta.2` changes:

- **The lexer stops when a save of the token text fails** (it was
  `patches/jansson/0001-load-stop-the-lexer-when-a-save-fails.patch`,
  configure-libs.sh 1.22-1.25). The lexer saves each byte of a token in a
  buffer that grows by doubling, and it ignored a failed save. Yuneta routes
  jansson through `gbmem_*`, which refuses a block larger than
  `MEM_MAX_BLOCK`, so a string token longer than about half of that block
  lost its closing quote and `lex_scan_string()` decoded past the end of its
  buffers: a heap overflow, from json text alone. A failed save now stops
  the lexer with `json_error_out_of_memory` (*"not enough memory"*), and
  every other allocation failure of the parser sets that error too. The
  stop after a number or a literal happens only on a failed save: the patch
  stopped there on any error of the stream, so `"1\xff"` loaded with
  `JSON_DECODE_ANY | JSON_DISABLE_EOF_CHECK` was refused where upstream
  returns the value. Upstream has the defect (v2.15.1 and master).
- **Speed, from the performance round of 7.28.0**: plain ASCII taken eight
  bytes at a time in the dump of a string and in the UTF-8 check (read with
  `memcpy()`, the same on any byte order); the lexer takes runs of plain
  bytes (string text, digits, blanks) and reads a byte without the generic
  stream calls; a seeded hash of 32-bit words in place of lookup3's
  `hashlittle()` (still seeded from `/dev/urandom`, no more resistant to
  flooding than lookup3 was); a short string with its value in its own
  block; a string token decoded without an allocation of its own; a NUL
  looked for only in a string that had escapes; the loop check of a dump,
  a deep copy or a compare without a hashtable for 32 levels; the output
  of a dump gathered in a buffer of 4 KB before its callback.
- **A key that cannot be dumped fails the dump.** A key with bytes that are
  not UTF-8 (set with a `_nocheck` call) was dumped as `{":1}`, invalid
  json, and the dump answered 0. Upstream has the defect.
- **`JANSSON_THREAD_SAFE_REFCOUNT`**, a CMake option of the series (ON by
  default). This script turns it OFF: Yuneta has no threads, and
  `json_incref()`/`json_decref()`, inline in every caller, were a locked
  instruction each. `jansson_config.h` changes, so every yuno is rebuilt,
  not only relinked. **A project that adds threads sharing json must turn
  it ON again**: nothing else warns.
- **No `-Wstringop-overflow` in `stream_get()`** (`-yuneta.2`). GCC 14/15
  at `-O3 -DNDEBUG` warned four times that the read of a UTF-8 sequence
  could write past `char buffer[5]`: with the `assert` gone it could not
  see that `utf8_check_first()` answers at most 4. The bound is now a test
  against the buffer's own size, a branch never taken; no answer changes.

What a caller can see besides the speed: what a custom allocator is asked
(fewer and other blocks), and a dump callback that fails once fails the
dump (upstream went on calling it). Measured and left out of the series:
the first buckets of a table and the first table of an array kept inside
their object (up to 8% more live memory in a treedb-like load, no gain in
time).

The ESP32 copy of jansson (2.14, `kernel/c/root-esp32/components/esp_jansson`)
is not this library: it carries only the lexer fix, by hand.

Check an installed library: `strings outputs_ext/lib/libjansson.a | grep
"not enough memory"` finds the text (upstream's `load.o` has none).

---

## zstd: one compressor, and the debug information of the line numbers

`configure-libs.sh` builds zstd with seven of its eight block compressors left
out (`-DZSTD_EXCLUDE_DFAST_BLOCK_COMPRESSOR` and the ones of `GREEDY`, `LAZY`,
`LAZY2`, `BTLAZY2`, `BTOPT` and `BTULTRA`), and with `-g1`. The macros are of
upstream (`lib/README.md` of zstd). What stays is `fast`, the compressor of
levels 1 and 2.

The only user is timeranger2, at level 1 (`TR2_ZIP_LEVEL` of
`src/tr2_zip.h`). On nine files of real stores a higher level was not worth
its time (`kernel/c/timeranger2/DESIGN-compression.md` §2). zstd is linked
into every binary, so its size is paid in each one:

| Build | Size that a binary grows |
|---|---|
| All the compressors, `-g` | 6.7 MB |
| `fast` alone, `-g1` | 1 MB |

A higher level is accepted and falls to `fast`: it gives no error and no gain.
To use one, take its compressor out of the list first. The decompressor reads
the frames of every level.
