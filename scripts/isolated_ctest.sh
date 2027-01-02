#!/bin/bash
#
#   Run ctest apart from what runs in the machine: another suite, and the
#   yunos.
#
#   Each test has a fixed port and a fixed directory, so two suites at the
#   same time fail each other. Here ctest has a network of its own (only a
#   loopback, with every port free) and, of its own too, ~/tests_yuneta, /tmp
#   and /dev/shm. They are empty at the start, and they go at the end. The
#   user is the same.
#
#   The build tree is NOT apart: do not build in it while a suite runs. Two
#   suites of one tree also write the same Testing/Temporary/LastTest.log, so
#   give each one its own file with -O.
#
#   Usage: scripts/isolated_ctest.sh [arguments of ctest]
#
#       scripts/isolated_ctest.sh --test-dir build -j12
#       scripts/isolated_ctest.sh --test-dir build -R c_tcp --output-on-failure
#
#   Exit: the one of ctest; 77 when this machine does not allow the namespaces
#
#   Copyright (c) 2027, ArtGins.
#   All Rights Reserved.
#
set -u

if ! unshare -Urnm true 2>/dev/null; then
    echo "$0: unprivileged namespaces are not allowed here" >&2
    exit 77
fi

WORK=$(mktemp -d "${TMPDIR:-/tmp}/isolated_ctest.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/tests_yuneta" "$WORK/tmp" "$HOME/tests_yuneta"
chmod 1777 "$WORK/tmp"

#
#   Root of the namespace to make the network and the mounts, and then the
#   user again: a test that asks who it is must have the same answer
#
unshare -Urnm bash -c '
    WORK="$1"; HOME_TESTS="$2"; ID="$3"; GROUP="$4"; shift 4
    ip link set lo up || exit 1
    mount --bind "$WORK/tests_yuneta" "$HOME_TESTS" || exit 1
    mount -t tmpfs -o mode=1777 none /dev/shm || exit 1
    mount --bind "$WORK/tmp" /tmp || exit 1
    exec unshare -U --map-user="$ID" --map-group="$GROUP" ctest "$@"
' isolated "$WORK" "$HOME/tests_yuneta" "$(id -u)" "$(id -g)" "$@"
