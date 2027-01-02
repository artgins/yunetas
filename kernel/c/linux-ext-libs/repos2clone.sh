# Define an associative array with repositories and their corresponding versions
declare -A REPOS

#--------------------------------------------------------------------------
#   VERSIONS
# If you change some version of those libraries
#   remember to change the VERSION of installation in configure-libs.sh
#   and to write its commit (see COMMITS below)
#--------------------------------------------------------------------------
# jansson is Yuneta's own (artgins/jansson): upstream v2.15.1 with Yuneta's
# series on master, pinned by its annotated tag (see HACKS.md)
# -yuneta.2: no -Wstringop-overflow at -O3 in stream_get() (same code paths)
TAG_JANSSON="2.15.1-yuneta.2"
TAG_LIBURING="liburing-2.16"
TAG_MBEDTLS="v4.1.2"     # the 4.1 LTS, supported until March 2029 (it was v4.3.0)
TAG_OPENSSL="openssl-3.6.5"
TAG_PCRE2="pcre2-10.50"
TAG_ZSTD="v1.6.0"
TAG_ARGP_STANDALONE="v1.1.5"
TAG_NCURSES="v6.4"
TAG_NGINX="release-1.31.11" # CVE-2026-141128, TLSv1.3 keepalive segfault (was release-1.31.10); mainline branch

#--------------------------------------------------------------------------
#   COMMITS
# A tag is a name, and upstream can move a name. The commit is the content:
# each COMMIT_<LIB> is the commit its TAG_<LIB> must check out, and
# checkout_pinned (below) stops the build when it is another one. The
# submodules of a library (mbedtls, openssl, pcre2) are named by commit
# inside that commit, so they are pinned with it.
# Never edit a commit by hand. After bumping a TAG_<LIB>:
#   scripts/release_pins.sh --write libs
# asks upstream for the commit of each tag and writes it here. Review the
# diff: one line per library you bumped, and no other.
# libbacktrace has no releases and no tags: it is pinned by commit alone
# (`scripts/release_pins.sh --write untagged` moves it to upstream's HEAD).
#--------------------------------------------------------------------------
COMMIT_JANSSON="2d74f63f7a884e730cdd5bacef0a055fac0b3243"
COMMIT_LIBURING="f81af56ac61c5466c7bbc5afed849420dda82ee9"
COMMIT_MBEDTLS="8808d31cdffb1a2c82645a531a96a0f26dd3e8c3"
COMMIT_OPENSSL="c8bd5a57108599ac650bbae77fcabe3109dab2e8"
COMMIT_PCRE2="0553d50c83f3862d5100518110f83ff7f7fe3e49"
COMMIT_ZSTD="916e8e70b33317d469a41ee837e47317807815c8"
COMMIT_LIBBACKTRACE="0b9b49cf4a2c9229fc052d6716e1528b2f23e91a"   # master of 2026-09-03
COMMIT_ARGP_STANDALONE="c46aa0b794a6b425c56531be2ad29aa0d1862eaa"
COMMIT_NCURSES="79b9071f2be20a24c7be031655a5638f6032f29f"
COMMIT_NGINX="e9b917e3736f8088f5e950cd118a9767760cb3b4"

#------------------------------------------
#   REPOS
#------------------------------------------
# Each repository, the tag to check out ("" = no tag, the commit alone) and
# the commit that checkout must be
declare -A COMMITS
add_repo() {
    REPOS["$1"]="$2"
    COMMITS["$1"]="$3"
}
add_repo "https://github.com/artgins/jansson.git" "$TAG_JANSSON" "$COMMIT_JANSSON"
add_repo "https://github.com/axboe/liburing.git" "$TAG_LIBURING" "$COMMIT_LIBURING"
add_repo "https://github.com/Mbed-TLS/mbedtls.git" "$TAG_MBEDTLS" "$COMMIT_MBEDTLS"
add_repo "https://github.com/openssl/openssl.git" "$TAG_OPENSSL" "$COMMIT_OPENSSL"
add_repo "https://github.com/PCRE2Project/pcre2.git" "$TAG_PCRE2" "$COMMIT_PCRE2"
add_repo "https://github.com/facebook/zstd.git" "$TAG_ZSTD" "$COMMIT_ZSTD"
add_repo "https://github.com/ianlancetaylor/libbacktrace" "" "$COMMIT_LIBBACKTRACE"
add_repo "https://github.com/artgins/argp-standalone.git" "$TAG_ARGP_STANDALONE" "$COMMIT_ARGP_STANDALONE"
add_repo "https://github.com/mirror/ncurses.git" "$TAG_NCURSES" "$COMMIT_NCURSES"
add_repo "https://github.com/nginx/nginx.git" "$TAG_NGINX" "$COMMIT_NGINX"

#------------------------------------------
#   checkout_pinned
#------------------------------------------
# Check out <tag> in the repository of the current directory (the commit
# itself when <tag> is empty) and answer 0 only when what is checked out is
# <commit>. Anything else is an error, said with both commits: nothing is
# built from a tag that is not the commit this file pins.
#   checkout_pinned <name> <tag> <commit>
checkout_pinned() {
    local name="$1"
    local tag="$2"
    local commit="$3"
    local ref="$tag"
    local got

    if ! [[ "$commit" =~ ^[0-9a-f]{40}$ ]]; then
        echo "[!] $name: repos2clone.sh pins no commit for it ('$commit'): not built." >&2
        echo "    Run scripts/release_pins.sh --write libs" >&2
        return 1
    fi
    if [ -z "$ref" ]; then
        ref="$commit"
    fi
    if ! git -c advice.detachedHead=false checkout "$ref"; then
        echo "[!] $name: 'git checkout $ref' failed: not built." >&2
        return 1
    fi
    if ! got=$(git rev-parse --verify --quiet "HEAD^{commit}"); then
        echo "[!] $name: cannot read the commit checked out: not built." >&2
        return 1
    fi
    if [ "$got" != "$commit" ]; then
        echo "[!] $name: '$ref' is NOT the pinned commit: not built." >&2
        echo "        checked out: $got" >&2
        echo "        pinned:      $commit   (repos2clone.sh)" >&2
        echo "    Either upstream moved the tag (do NOT build: find out why), or the tag" >&2
        echo "    was bumped here without its commit (scripts/release_pins.sh --write libs)." >&2
        return 1
    fi
    echo "[✓] $name: $ref is $commit"
    return 0
}

#------------------------------------------
#   install_nginx
#------------------------------------------
# `make install` of nginx, run in build/nginx.
#   - The package gives its files to the user yuneta, and a developer builds
#     with their own user, a member of that group: the directory takes a new
#     file, but nginx copies its stock files OVER the old ones, which only
#     yuneta can write. So those are removed first. They are the files that
#     `make install` writes again each time: never nginx.conf, mime.types or
#     another one that the node can have changed.
#   - logrotate rotates the logs as root, and it skips a log whose directory
#     a group other than root can write, as `umask 002` makes it.
install_nginx() {
    local conf="/yuneta/bin/nginx/conf"
    local logs="/yuneta/bin/nginx/logs"
    local file

    for file in koi-win koi-utf win-utf \
            {mime.types,fastcgi_params,fastcgi.conf,uwsgi_params,scgi_params,nginx.conf}.default; do
        if [ -e "$conf/$file" ] && [ ! -w "$conf/$file" ]; then
            rm -f "$conf/$file"
        fi
    done
    make install
    if [ -O "$logs" ]; then
        chmod g-w "$logs"
    fi
}

#------------------------------------------
#   open_to_group
#------------------------------------------
# The rule of /yuneta, as the postinst of the packages applies it: every
# directory is of the group yuneta, setgid, and writable by the group when
# the group can enter it. The installers of some libraries give a mode of
# their own (`install -m 755 -d` in liburing), so another user of the group
# could not build over what this one built.
#   - Only what this user owns: nobody else can change it.
#   - No file changes its mode, and the logs of nginx stay closed to the
#     group (see install_nginx).
#   - A directory that this user cannot enter is left out: nginx makes its
#     *_temp directories closed (0700, of its own user) when it runs, and find
#     ends with an error there, which stops the build (set -e).
#   - Its failure does not stop the caller: the libraries are installed by
#     then, and it says what is left to do.
#   - A user that is not in the group yuneta (a build with no /yuneta of a
#     node) has nothing to open.
open_to_group() {
    local me dir rc=0
    me="$(id -u)"
    if ! id -nG | tr ' ' '\n' | grep -qx yuneta; then
        echo "[i] $(id -un) is not in the group yuneta: the libraries stay as they are."
        return 0
    fi
    for dir in "$@"; do
        if [ ! -d "$dir" ]; then
            continue
        fi
        find "$dir" -type d ! \( -readable -executable \) -prune \
            -o -user "$me" ! -group yuneta -exec chgrp -h yuneta {} + || rc=1
        find "$dir" -type d ! \( -readable -executable \) -prune \
            -o -path /yuneta/bin/nginx/logs -prune \
            -o -type d -user "$me" -perm -g=x -exec chmod g+ws {} + || rc=1
    done
    if [ "$rc" -ne 0 ]; then
        echo "[!] Some directories were not opened to the group yuneta (see above)." >&2
        echo "    The libraries are installed and complete: this user can build with them." >&2
        echo "    Another user of the group cannot build over those directories until" >&2
        echo "    their owner opens them: chgrp yuneta <directory>; chmod g+ws <directory>" >&2
    fi
    return 0
}

#------------------------------------------
#   git_with_retry
#------------------------------------------
# GitHub answers 401 to anonymous clones of public repos when one address
# pulls too much at once (a whole extrae.sh, several nodes together); it
# clears within minutes. git's own retry of a submodule is immediate and hits
# the same limit, so wait between tries. A failed clone removes its directory
# and a submodule update resumes, so the same command is simply run again.
#   git_with_retry <git arguments...>
git_with_retry() {
    local waits=(30 90 180)
    local n=0
    while true; do
        if git "$@"; then
            return 0
        fi
        if [ "$n" -ge "${#waits[@]}" ]; then
            echo "[!] 'git $*' failed $((n + 1)) times; giving up." >&2
            return 1
        fi
        echo "[!] 'git $*' failed (try $((n + 1))); retrying in ${waits[$n]}s..." >&2
        sleep "${waits[$n]}"
        n=$((n + 1))
    done
}
