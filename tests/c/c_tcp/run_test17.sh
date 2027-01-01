#!/bin/bash
#
#   Run test17 in a network namespace of its own
#
#   The test loses segments with a filter on the sockets of its peers. The
#   kernel of Ubuntu 26.10 (7.0) does not let a plain user attach a filter to
#   a TCP socket, not even to its own. In a namespace of its own the user can,
#   and it keeps its name, which a yuno asks for.
#
#   Usage: run_test17.sh <test_tcp_test17 binary>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2027, ArtGins.
#   All Rights Reserved.
#

#
#   What it needs
#
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$1" ] || skip "no test binary at '$1'"
command -v ip >/dev/null || skip "no 'ip' command to bring up the loopback of the namespace"
unshare --map-current-user --keep-caps -n true 2>/dev/null || skip "unprivileged namespaces not allowed here"

#
#   The test
#
exec unshare --map-current-user --keep-caps -n bash -c '
    ip link set lo up || { echo "SKIPPED: the loopback of the namespace does not start"; exit 77; }
    exec "$0"
' "$1"
