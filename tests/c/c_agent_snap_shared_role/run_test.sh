#!/bin/bash
#
#   Run the real agent in the sandbox of c_agent_sandbox, with two realms that
#   share a role, and activate a snap whose yuno runs a version that is not the
#   newest one of its binary, or of its configuration. See client.py.
#
#   The agent ends in order, with no "system memory not free", and its log has
#   no ERROR but the ones of a sandbox with no certificate for its 1993.
#
#   Usage: run_test.sh <yuneta_agent binary> <status_teller binary>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2027, ArtGins.
#   All Rights Reserved.
#

#
#   What it needs
#
HERE=$(dirname "$(readlink -f "$0")")
AGENT="$1"
YUNO="$2"
CLIENT="$HERE/../c_agent_sandbox/client.py"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$YUNO" ] || skip "no status_teller binary at '$YUNO' (built with the tests)"
[ -f "$CLIENT" ] || skip "no client at '$CLIENT'"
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
cp "$YUNO" "$WORK/status_teller"
cp "$CLIENT" "$WORK/sandbox_client.py"
cp "$HERE/client.py" "$HERE/agent.json" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"

unshare -rmn --pid --fork --mount-proc bash -c "
    ip link set lo up || exit 1
    mount -t tmpfs none /yuneta || exit 1
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store/certs /yuneta/bin
    cp '$WORK/yuneta_agent' /yuneta/agent/yuneta_agent
    cp '$WORK/agent.json' /yuneta/agent/yuneta_agent.json
    cd /yuneta/agent
    ulimit -c 0
    ./yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json > '$WORK/agent.log' 2>&1 &
    APID=\$!
    python3 -I '$WORK/client.py' '$WORK/status_teller'
    echo \"client exit code \$?\" >> '$WORK/client.rc'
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
"

#
#   Check
#
ERROR_LINE='^[^{]*(ERROR|CRITICAL)[^{]*: [{]'     # the agent logs to its stdout with colors
cat "$WORK/client.rc" 2>/dev/null
failed=0
fail() {
    echo "TEST FAILED: $1"
    failed=1
}
grep -q "^client exit code 0$" "$WORK/client.rc" || fail "a check of the client"
grep -q "^agent exit code 0$" "$WORK/client.rc" || fail "the agent did not end in order"
grep -aq "system memory not free" "$WORK/agent.log" && fail "memory not free at the end of the agent"
n=$(grep -aE "$ERROR_LINE" "$WORK/agent.log" | grep -avc "agent_secure_port")
[ "$n" = "0" ] || fail "$n ERRORs in the log of the agent"
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|CRITICAL|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    exit 1
fi
echo "TEST PASSED: a snap runs each yuno with its own versions, also when its role has newer ones"
exit 0
