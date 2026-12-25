#!/bin/bash
#
#   Run the real agent in the sandbox of c_agent_sandbox, and have it stop a
#   yuno with and without timeout_orderly_stop. See client.py.
#
#   After the client the agent is stopped in order: it ends with 0 and with no
#   "system memory not free". Its log has three WARNINGs of a yuno that did
#   not end in its time (cases 3, 4 and 5), none of a yuno still alive after
#   the wait of the restart, and no ERROR but the ones of a sandbox with no
#   certificate for its 1993.
#
#   Usage: run_test.sh <yuneta_agent binary> <logcenter binary>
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
YUNO="$2"
CLIENT="$HERE/../c_agent_sandbox/client.py"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$YUNO" ] || skip "no logcenter binary at '$YUNO' (built by yunetas build)"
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
cp "$YUNO" "$WORK/logcenter"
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
    python3 -I '$WORK/client.py' '$WORK/logcenter'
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
"

#
#   Check
#
cat "$WORK/client.rc" 2>/dev/null
failed=0
fail() {
    echo "TEST FAILED: $1"
    failed=1
}
grep -q "^client exit code 0$" "$WORK/client.rc" || fail "a check of the client"
grep -q "^agent exit code 0$" "$WORK/client.rc" || fail "the agent did not end in order"
n=$(grep -ac "yuno did not end in the time of its orderly stop: killed" "$WORK/agent.log")
[ "$n" = "3" ] || fail "$n WARNINGs of a yuno that did not end in its time, expected 3"
n=$(grep -ac "yunos killed for the restart still alive" "$WORK/agent.log")
[ "$n" = "0" ] || fail "$n WARNINGs of a yuno still alive after the wait of the restart, expected 0"
grep -aq "system memory not free" "$WORK/agent.log" && fail "the agent ended with memory not free"
n=$(grep -a "^ERROR" "$WORK/agent.log" | grep -avc 'agent_secure_port')
[ "$n" = "0" ] || fail "$n ERRORs in the log of the agent"
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    exit 1
fi
echo "TEST PASSED: with timeout_orderly_stop a yuno ends by itself in its time or is killed after it, and without it the agent kills as always"
exit 0
