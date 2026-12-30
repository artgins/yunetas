#!/bin/bash
#
#   Run the real agent in a sandbox and drive it from its 1991: client.py
#   checks the commands of the keys of the encrypted stores
#   (list-store-keys, create-store-key, rotate-store-key, delete-store-key).
#   Then the agent is stopped in order: its log must have no
#   "BAD gbuf_decref()" and no "system memory not free", and no key of the
#   files may be in its log or in the audit of its commands.
#
#   Usage: run_test.sh <yuneta_agent binary>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

#
#   What it needs
#
HERE=$(dirname "$(readlink -f "$0")")
AGENT="$1"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
python3 -c "import websockets" 2>/dev/null || skip "python3 without the websockets module"
command -v ip >/dev/null || skip "no 'ip' command to bring up the loopback of the sandbox"
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"

#
#   Sandbox
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$AGENT" "$WORK/yuneta_agent"
cp "$HERE/client.py" "$HERE/agent.json" "$WORK/"
mkdir -p "$WORK/audit"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"

unshare -rmn --pid --fork --mount-proc bash -c "
    ip link set lo up || exit 1
    mount -t tmpfs none /yuneta || exit 1
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store/certs/private /yuneta/bin
    cp '$WORK/yuneta_agent' /yuneta/agent/yuneta_agent
    cp '$WORK/agent.json' /yuneta/agent/yuneta_agent.json
    cd /yuneta/agent
    ./yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json > '$WORK/agent.log' 2>&1 &
    APID=\$!
    python3 -I '$WORK/client.py' '$WORK/keys.txt'
    echo \"client exit code \$?\" > '$WORK/client.rc'
    kill -INT \$APID 2>/dev/null
    for i in \$(seq 1 150); do
        kill -0 \$APID 2>/dev/null || break
        sleep 0.1
    done
    if kill -0 \$APID 2>/dev/null; then
        echo 'the agent did not end in 15 s' >> '$WORK/client.rc'
        kill -9 \$APID
    fi
    wait \$APID
    echo \"agent exit code \$?\" >> '$WORK/client.rc'
    find /yuneta/realms -path '*/audit/*.log' -exec cp {} '$WORK/audit/' ';'
"

#
#   Check
#
cat "$WORK/client.rc" 2>/dev/null
failed=0
if ! grep -q "^client exit code 0$" "$WORK/client.rc" 2>/dev/null; then
    echo "TEST FAILED: the peer did not end well"
    failed=1
fi
if ! grep -q "^agent exit code 0$" "$WORK/client.rc" 2>/dev/null; then
    echo "TEST FAILED: the agent did not end in order"
    failed=1
fi
n=$(grep -ac "BAD gbuf_decref" "$WORK/agent.log")
if [ "$n" != "0" ]; then
    echo "TEST FAILED: $n x \"BAD gbuf_decref()\" in the agent"
    failed=1
fi
if grep -aq "system memory not free" "$WORK/agent.log"; then
    echo "TEST FAILED: the agent ended with memory not free"
    failed=1
fi
if ! grep -aq "Keys of a store rotated" "$WORK/agent.log"; then
    echo "TEST FAILED: the log of the agent does not say what it did with the keys"
    failed=1
fi
if ! cat "$WORK"/audit/*.log 2>/dev/null | grep -aq "create-store-key"; then
    echo "TEST FAILED: create-store-key is not in the audit of the commands"
    failed=1
fi
if [ ! -s "$WORK/keys.txt" ]; then
    echo "TEST FAILED: the peer did not write the keys it read from the disk"
    failed=1
else
    #   One piece of a key in each line
    if grep -aqFf "$WORK/keys.txt" "$WORK/agent.log"; then
        echo "TEST FAILED: the log of the agent has a key"
        failed=1
    fi
    if cat "$WORK"/audit/*.log 2>/dev/null | grep -aqFf "$WORK/keys.txt"; then
        echo "TEST FAILED: the audit of the commands has a key"
        failed=1
    fi
fi
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    exit 1
fi
echo "TEST PASSED: the agent keeps the keys of the encrypted stores, and never says one"
exit 0
