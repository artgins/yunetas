#!/bin/bash
#
#   Run the test in a network namespace of its own.
#
#   choose_service_port() does not give a port that a process of the node
#   listens on, and the test expects 11102, a port that the yunos of a node
#   can have. In a network of its own nothing listens but the test.
#
#   Where the namespaces are not allowed it runs in the network of the node,
#   and it fails if that port is taken.
#
#   Usage: run_test.sh <test binary>
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

BIN="$1"
if [ ! -x "$BIN" ]; then
    echo "no test binary at '$BIN'"
    exit 1
fi

#
#   The loopback needs root in the namespace, and a yuno does not run as
#   root: a second user namespace gives the user back
#
in_own_network() {
    unshare -rn sh -c 'ip link set lo up && uid=$1 && gid=$2 && shift 2 &&
        exec unshare --user --map-user="$uid" --map-group="$gid" "$@"' sh "$(id -u)" "$(id -g)" "$@"
}

if in_own_network true 2>/dev/null; then
    in_own_network "$BIN"
    exit $?
fi

echo "no network namespace here: the test runs in the network of the node"
exec "$BIN"
