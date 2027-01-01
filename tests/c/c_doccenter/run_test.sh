#!/bin/bash
#
#   The yuno doccenter with a git repository and a directory: who reads what,
#   what a change of the repository does, and that no document is in clear
#   on the disk. See README.md.
#
#   Usage: run_test.sh <doccenter binary> <yuneta_agent binary>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2027, ArtGins.
#   All Rights Reserved.
#

#
#   What it needs
#
HERE=$(dirname "$(readlink -f "$0")")
DOCCENTER="$1"
AGENT="$2"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$DOCCENTER" ] || skip "no doccenter binary at '$DOCCENTER' (built by yunetas build)"
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
command -v git >/dev/null || skip "no 'git' on this machine"
#   The node of nvm is in the PATH of a login shell only
NODE_BIN=$(command -v node || ls -d "$HOME"/.nvm/versions/node/*/bin/node 2>/dev/null | sort -V | tail -n 1)
[ -n "$NODE_BIN" ] || skip "no node (Node.js) on this machine"
"$NODE_BIN" -e 'process.exit(typeof WebSocket === "function" ? 0 : 1)' \
    || skip "this Node.js has no WebSocket (it is there from the version 22)"
command -v ip >/dev/null || skip "no 'ip' command to bring up the loopback of the sandbox"
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"

#
#   Sandbox
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/node"
cp "$DOCCENTER" "$WORK/doccenter"
cp "$AGENT" "$WORK/yuneta_agent"
cp "$NODE_BIN" "$WORK/nodejs"
cp "$HERE/client.mjs" "$HERE"/*.json "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"

timeout 150 unshare -rmn --pid --fork --mount-proc bash -c "
    ip link set lo up || exit 1
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    mount -t tmpfs none /dev/shm || exit 1
    mount --bind '$WORK/node' /yuneta || exit 1
    mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store /yuneta/bin /yuneta/repos
    ulimit -c 0
    cd /yuneta/agent && '$WORK/nodejs' '$WORK/client.mjs' '$WORK'
"
failed=$?

#
#   What the logs say
#
for log in "$WORK"/*.log; do
    name=$(basename "$log")
    if grep -aq "WITHOUT subscribers" "$log" && [ "$name" != "agent.log" ]; then
        echo "FAIL  $name: an event with no subscriber"
        failed=1
    fi
    if grep -aq "BAD gbuf_decref\|BAD json_decref\|system memory not free" "$log"; then
        echo "FAIL  $name: a bad decref, or memory not free"
        failed=1
    fi
done
#   Everything that a peer, a source or the configuration does here is a WARNING
EXPECTED='A source with no valid id'
if grep -aE '^[^{]*(ERROR|CRITICAL)[^{]*: [{]' "$WORK/doccenter.log" "$WORK/restarted.log" "$WORK/other.log" |
        grep -avE "$EXPECTED" | cut -c1-500 | grep -a .; then
    echo "FAIL  an ERROR in the log of doccenter"
    failed=1
fi

if [ $failed -ne 0 ]; then
    for log in "$WORK"/*.log; do
        echo "---- $(basename "$log") (errors and warnings) ----"
        grep -aE "ERROR|WARNING|CRITICAL" "$log" | cut -c1-700 | tail -40
    done
    echo "TEST FAILED"
    exit 1
fi
echo "TEST PASSED: each user reads their sources, and no document is in clear on the disk"
exit 0
