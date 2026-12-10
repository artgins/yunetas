#!/bin/bash

#
#   release_pins.sh
#
#   The inputs of kernel/c/linux-ext-libs are pinned by CONTENT (a commit, a
#   sha256), and each pin has a NAME beside it that a person reads (a tag, a
#   version). This script is the only writer of the pins: a person changes
#   the name, the script asks upstream what the name is today and writes it.
#
#       release_pins.sh                 check (the default): exit 1 when a
#                                       tag is not the pinned commit any more
#       release_pins.sh --write libs    COMMIT_<LIB> of each TAG_<LIB> of
#                                       kernel/c/linux-ext-libs/repos2clone.sh
#       release_pins.sh --write untagged  libbacktrace -> upstream's HEAD
#       release_pins.sh --write pip     requirements/mbedtls-tools.txt and
#                                       requirements/mbedtls.txt, with hashes
#                                       (needs `uv`)
#
#   A write changes files of the tree and nothing else: review the diff and
#   commit it. Every write changes the scripts of kernel/c/linux-ext-libs, so
#   bump VERSION in configure-libs.sh too.
#
#   What the check calls an error (exit 1): a library tag that is not the
#   pinned commit any more; a pin that is missing. What it only reports: a
#   newer master of libbacktrace (it moves by design; the pin keeps the build
#   on the old one until a deliberate write).
#
#   Not covered: .github/workflows/release-packages.yml (its actions and its
#   container images are named by tag, and its `pip install yunetas` has no
#   version; kconfiglib comes with the CLI).
#

set -u

BASE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPOS2CLONE="$BASE/kernel/c/linux-ext-libs/repos2clone.sh"
EXT_REQUIREMENTS="$BASE/kernel/c/linux-ext-libs/requirements"

export GIT_TERMINAL_PROMPT=0

ERRORS=0
NOTES=0

error() {
    echo "[!] $*" >&2
    ERRORS=$((ERRORS + 1))
}

note() {
    echo "[i] $*"
    NOTES=$((NOTES + 1))
}

#
#   Upstream
#

# The commit a tag of a remote repository names today (an annotated tag is
# peeled to its commit). Prints nothing when the tag does not exist.
#   remote_tag_commit <url> <tag>
remote_tag_commit() {
    local url="$1"
    local tag="$2"
    local lines

    if ! lines=$(git ls-remote "$url" "refs/tags/$tag" "refs/tags/$tag^{}"); then
        return 1
    fi
    if echo "$lines" | grep -q '\^{}$'; then
        echo "$lines" | grep '\^{}$' | awk '{print $1}'
    else
        echo "$lines" | awk '{print $1}'
    fi
}

#   remote_head_commit <url>
remote_head_commit() {
    local lines

    if ! lines=$(git ls-remote "$1" HEAD); then
        return 1
    fi
    echo "$lines" | awk '{print $1}'
}

#
#   Libraries (repos2clone.sh)
#

# Rewrite the value of COMMIT_<VAR>="..." and keep the rest of its line.
#   write_commit <VAR> <commit>
write_commit() {
    sed -i -E "s|^(COMMIT_$1=\")[^\"]*(\".*)\$|\1$2\2|" "$REPOS2CLONE"
}

#   do_libs check|write|untagged
do_libs() {
    local mode="$1"
    local url tag pinned now var

    # shellcheck disable=SC1090
    source "$REPOS2CLONE"

    for url in "${!REPOS[@]}"; do
        tag="${REPOS[$url]}"
        pinned="${COMMITS[$url]:-}"
        # shellcheck disable=SC2016
        var=$(grep -F "add_repo \"$url\"" "$REPOS2CLONE" | sed -n -E 's/.*"\$COMMIT_([A-Z0-9_]+)"[[:space:]]*$/\1/p')
        if [ -z "$var" ] || ! grep -q "^COMMIT_$var=\"" "$REPOS2CLONE"; then
            error "$url: no COMMIT_<LIB> for it in repos2clone.sh"
            continue
        fi
        if [ -z "$pinned" ] && [ "$mode" = "check" ]; then
            error "$url: COMMIT_$var is empty"
            continue
        fi

        if [ -z "$tag" ]; then
            if ! now=$(remote_head_commit "$url") || [ -z "$now" ]; then
                error "$url: upstream did not answer"
                continue
            fi
            if [ "$mode" = "untagged" ]; then
                write_commit "$var" "$now"
                echo "[w] COMMIT_$var=$now   (HEAD of $url; was $pinned)"
            elif [ "$now" != "$pinned" ]; then
                note "$url has no tags: pinned $pinned, its HEAD is now $now"
            else
                echo "[✓] COMMIT_$var=$pinned   (HEAD of $url)"
            fi
            continue
        fi
        if [ "$mode" = "untagged" ]; then
            continue
        fi

        if ! now=$(remote_tag_commit "$url" "$tag") || [ -z "$now" ]; then
            error "$url: upstream has no tag '$tag' (or did not answer)"
            continue
        fi
        if [ "$mode" = "write" ]; then
            if [ "$now" != "$pinned" ]; then
                write_commit "$var" "$now"
                echo "[w] COMMIT_$var=$now   ($tag; was $pinned)"
            else
                echo "[✓] COMMIT_$var=$pinned   ($tag)"
            fi
        elif [ "$now" != "$pinned" ]; then
            error "$url: tag '$tag' is commit $now upstream, repos2clone.sh pins $pinned"
        else
            echo "[✓] COMMIT_$var=$pinned   ($tag)"
        fi
    done
}

#
#   pip (requirements with hashes)
#

#   do_pip check|write
do_pip() {
    local mode="$1"
    local f

    if [ "$mode" = "check" ]; then
        for f in "$EXT_REQUIREMENTS/mbedtls-tools.txt" "$EXT_REQUIREMENTS/mbedtls.txt"; do
            if ! grep -q -- '--hash=sha256:' "$f" 2>/dev/null; then
                error "$f: missing, or it has no hashes"
            elif grep -E '^[A-Za-z0-9]' "$f" | grep -qv '=='; then
                error "$f: a requirement without an exact version"
            else
                echo "[✓] ${f#"$BASE"/}"
            fi
        done
        return
    fi

    if ! command -v uv >/dev/null 2>&1; then
        error "'uv' not found: it writes the requirements files (https://docs.astral.sh/uv/)"
        return
    fi
    for f in "$EXT_REQUIREMENTS/mbedtls-tools" "$EXT_REQUIREMENTS/mbedtls"; do
        # Every platform and every Python from 3.9 (Rocky 9) on. An existing
        # .txt keeps its versions; delete it first to take the newest ones.
        if ! uv pip compile --quiet --universal --python-version 3.9 \
                --generate-hashes --no-annotate \
                --custom-compile-command "scripts/release_pins.sh --write pip" \
                "$f.in" -o "$f.txt"; then
            error "$f.in: uv could not resolve it"
        else
            echo "[w] ${f#"$BASE"/}.txt"
        fi
    done
}

#
#   Main
#
MODE="check"
WHAT="all"
case "${1:-}" in
    ""|--check)
        ;;
    --write)
        MODE="write"
        WHAT="${2:-}"
        ;;
    *)
        sed -n '3,31p' "${BASH_SOURCE[0]}" | sed 's/^#   \{0,1\}//; s/^#$//'
        exit 2
        ;;
esac

case "$MODE:$WHAT" in
    check:all)
        do_libs check
        do_pip check
        ;;
    write:libs)
        do_libs write
        ;;
    write:untagged)
        do_libs untagged
        ;;
    write:pip)
        do_pip write
        ;;
    *)
        echo "release_pins.sh --write libs|untagged|pip" >&2
        exit 2
        ;;
esac

if [ "$ERRORS" -gt 0 ]; then
    echo "[!] $ERRORS error(s). Do not release until each one is explained." >&2
    exit 1
fi
if [ "$MODE" = "check" ]; then
    echo "[✓] every pin is what upstream serves under its name ($NOTES note(s))."
fi
exit 0
