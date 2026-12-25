#!/bin/bash
#######################################################################
#   test_build_facts.sh
#
#   The facts of the build that project.cmake puts in each executable
#   (tools/cmake/build_facts.cmake), on a project of one program made here:
#   its CMakeLists.txt includes project.cmake and calls add_executable(),
#   with nothing about the facts.
#
#     1. In a repository with no changes: its commit, project_dirty false,
#        and the compiler, build type, glibc and commit of the SDK.
#     2. A commit relinks nothing, and the binary keeps the facts of its link.
#     3. A source with a change with no commit: project_dirty true.
#     4. The change with its commit, and a new link: the new commit, false.
#     5. Out of a repository: no commit, project_dirty false.
#######################################################################
HERE="$(cd "$(dirname "$0")" && pwd)"
export YUNETAS_BASE="$(cd "$HERE/../../.." && pwd)"

T="$(mktemp -d)" || exit 1
trap 'rm -rf "$T"' EXIT
failed=0

check() {       # <what> <value> <expected>
    if [ "$2" = "$3" ]; then
        echo "ok    $1: $2"
    else
        echo "FAIL  $1: '$2', expected '$3'"
        failed=1
    fi
}

fact() {        # <name>
    "$1/build/facts" | python3 -c 'import json, sys; print(json.load(sys.stdin)[sys.argv[1]])' "$2"
}

build() {       # <project>
    if ! { cmake -S "$1" -B "$1/build" && make -C "$1/build"; } > "$T/build.log" 2>&1; then
        cat "$T/build.log"
        echo "FAIL  the project $1 does not build"
        exit 1
    fi
}

new_project() { # <directory>
    mkdir -p "$1" || exit 1
    cat > "$1/CMakeLists.txt" <<'END'
cmake_minimum_required(VERSION 3.11)
project(facts C)
set(YUNETAS_BASE "$ENV{YUNETAS_BASE}")
include("${YUNETAS_BASE}/tools/cmake/project.cmake")
add_executable(facts main.c)
END
    cat > "$1/main.c" <<'END'
#include <stdio.h>
extern const char yuneta_build_facts_text[];
int main(void)
{
    puts(yuneta_build_facts_text);
    return 0;
}
END
    echo "build/" > "$1/.gitignore"
}

git_in() {      # <project> <arguments of git>
    git -C "$1" -c user.name=test -c user.email=test@localhost -c commit.gpgsign=false "${@:2}"
}

#
#   1. A repository with no changes
#
P="$T/project"
new_project "$P"
git_in "$P" init -q
git_in "$P" add -A
git_in "$P" commit -q -m one
one="$(git -C "$P" rev-parse HEAD)"
build "$P"
check "1. project_commit" "$(fact "$P" project_commit)" "$one"
check "1. project_dirty" "$(fact "$P" project_dirty)" "False"
check "1. build_type" "$(fact "$P" build_type)" "RelWithDebInfo"
check "1. glibc" "$(fact "$P" glibc)" "$(getconf GNU_LIBC_VERSION | cut -d' ' -f2)"
check "1. sdk_commit" "$(fact "$P" sdk_commit)" "$(cut -d' ' -f1 "$YUNETAS_BASE/outputs/lib/yuneta_sdk_commit.stamp")"
case "$(fact "$P" compiler)" in
    gcc\ [0-9]*|clang\ [0-9]*)  echo "ok    1. compiler: $(fact "$P" compiler)" ;;
    *)                          echo "FAIL  1. compiler: $(fact "$P" compiler)"; failed=1 ;;
esac

#
#   2. A commit relinks nothing
#
echo "a text" > "$P/README.md"
git_in "$P" add -A
git_in "$P" commit -q -m two
build "$P"
check "2. links after a commit" "$(grep -ci 'linking' "$T/build.log")" "0"
check "2. project_commit, of its link" "$(fact "$P" project_commit)" "$one"

#
#   3. A change with no commit
#
echo "// a change" >> "$P/main.c"
build "$P"
check "3. project_dirty" "$(fact "$P" project_dirty)" "True"
check "3. project_commit" "$(fact "$P" project_commit)" "$(git -C "$P" rev-parse HEAD)"

#
#   4. The change with its commit, linked again
#
git_in "$P" commit -q -a -m three
rm "$P/build/facts"
build "$P"
check "4. project_dirty" "$(fact "$P" project_dirty)" "False"
check "4. project_commit" "$(fact "$P" project_commit)" "$(git -C "$P" rev-parse HEAD)"

#
#   5. Out of a repository
#
new_project "$T/loose"
build "$T/loose"
check "5. project_commit" "$(fact "$T/loose" project_commit)" ""
check "5. project_dirty" "$(fact "$T/loose" project_dirty)" "False"
check "5. warnings of its build" "$(grep -ci 'warning' "$T/build.log")" "0"

if [ "$failed" != "0" ]; then
    echo "TEST FAILED"
    exit 1
fi
echo "TEST PASSED"
