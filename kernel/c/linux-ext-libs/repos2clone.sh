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
TAG_LIBURING="liburing-2.15"
TAG_MBEDTLS="v4.3.0"
TAG_OPENSSL="openssl-3.6.5"
TAG_PCRE2="pcre2-10.49"
TAG_ARGP_STANDALONE="v1.1.5"
TAG_NCURSES="v6.4"
TAG_OPENRESTY="1.31.9.1"    # nginx 1.31.9 core (was 1.31.8.1 / nginx 1.31.8); warning: without the initial 'v'
# openresty comes as its release tarball, not as a git clone: building from the
# git tag runs util/mirror-tarballs, which fetches ~45 modules as tarballs from
# github.com. The release tarball is the output of that same step, with the same
# module versions. The tarball is kept in sources/ (extrae.sh takes it from
# there and checks it against SHA256_OPENRESTY). When bumping TAG_OPENRESTY,
# save the new tarball, update its sha256 and remove the old one, all in the
# same commit:
#   curl -fsSL -o sources/openresty-<tag>.tar.gz https://openresty.org/download/openresty-<tag>.tar.gz
#   sha256sum sources/openresty-<tag>.tar.gz
SHA256_OPENRESTY="71d49935bdc186dafc1f4b0a8ba44dba1bf4abc8ca52d4621f2039ec8fdcc95f"
TAG_NGINX="release-1.31.10" # CVE-2026-132779, ssl_early_data (was release-1.31.9); mainline branch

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
COMMIT_LIBURING="d41bf9220ec39277ff235379e9089d9e0fd6c2a5"
COMMIT_MBEDTLS="eafb4a72592addfd5ba1326caad2f3e9adef49ad"
COMMIT_OPENSSL="c8bd5a57108599ac650bbae77fcabe3109dab2e8"
COMMIT_PCRE2="6f9d7c1373262c541324a16a358785b33ef116cf"
COMMIT_LIBBACKTRACE="0b9b49cf4a2c9229fc052d6716e1528b2f23e91a"   # master of 2026-09-03
COMMIT_ARGP_STANDALONE="c46aa0b794a6b425c56531be2ad29aa0d1862eaa"
COMMIT_NCURSES="79b9071f2be20a24c7be031655a5638f6032f29f"
COMMIT_NGINX="6c42faed5ed3b296074dfe59dea3d9312118702f"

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
