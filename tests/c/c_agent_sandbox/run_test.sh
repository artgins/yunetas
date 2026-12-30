#!/bin/bash
#
#   Run the real agent in a sandbox and drive it as a peer of its 1991
#
#   The agent's 1991/1993 and its pid file are fixed in the binary, so it
#   runs in namespaces of its own (user, mount, network, pid): a tmpfs on
#   /yuneta, a passwd where uid 0 is `yuneta`, and a loopback nobody else
#   sees. client.py speaks to it; then the agent is stopped in order, and
#   its log must have no "BAD gbuf_decref()" and no "system memory not free"
#   (the gbmem audit of an orderly end, CONFIG_DEBUG_TRACK_MEMORY), and the
#   WARNINGs of the pids of cards not killed (3) and not recorded (1), and
#   no "a command of the agent to a yuno failed" (trace-on/off-yuno), and
#   two "yuno ALREADY living" (the second cards of the running yuno: none
#   for its relaunch by the watcher), and of the certificate sync one
#   WARNING of a lock taken at several ticks in a row, one INFO of the
#   lock free again, three "cert-sync copy command FAILED" (busy is not a
#   failure), one of them killed at its time, three "cert-sync timer armed" and one "timer stopped" (the
#   start and the write-attr of case 13).
#   Then the agent starts again on the same store and client.py runs with
#   --after-restart (case 19): one INFO of the grant of agent-read written
#   from the binary, none at the first start, and the same checks of an
#   orderly end.
#
#   Usage: run_test.sh <yuneta_agent binary> <logcenter binary> <emailsender binary>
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
OTHER="$3"     # a yuno whose domain_dir the agent gives (logcenter's is fixed)
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$YUNO" ] || skip "no logcenter binary at '$YUNO' (built by yunetas build)"
[ -x "$OTHER" ] || skip "no emailsender binary at '$OTHER' (built by yunetas build)"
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
cp "$OTHER" "$WORK/emailsender"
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
    ulimit -c 0     # a crash of a yuno in here (case 7) leaves no core in the host's /var/crash
    ./yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json > '$WORK/agent.log' 2>&1 &
    APID=\$!
    python3 -I '$WORK/client.py' '$WORK/logcenter' '$WORK/emailsender'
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

    ./yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json > '$WORK/agent2.log' 2>&1 &
    APID=\$!
    python3 -I '$WORK/client.py' --after-restart
    echo \"second client exit code \$?\" >> '$WORK/client.rc'
    kill -INT \$APID 2>/dev/null
    for i in \$(seq 1 150); do
        kill -0 \$APID 2>/dev/null || break
        sleep 0.1
    done
    if kill -0 \$APID 2>/dev/null; then
        echo 'the second agent did not end in 15 s' >> '$WORK/client.rc'
        kill -9 \$APID
    fi
    wait \$APID
    echo \"second agent exit code \$?\" >> '$WORK/client.rc'
"

#
#   Check
#
cat "$WORK/client.rc" 2>/dev/null
failed=0
if ! grep -q "^client exit code 0$" "$WORK/client.rc" 2>/dev/null; then
    echo "TEST FAILED: the peer did not end well (killed with every process of the user?)"
    failed=1
fi
if ! grep -q "^agent exit code 0$" "$WORK/client.rc" 2>/dev/null; then
    echo "TEST FAILED: the agent did not end in order"
    failed=1
fi
n=$(grep -ac "BAD gbuf_decref" "$WORK/agent.log")
if [ "$n" != "0" ]; then
    echo "TEST FAILED: $n x \"BAD gbuf_decref()\" in the agent: a gbuffer of a peer released twice"
    failed=1
fi
if grep -aq "system memory not free" "$WORK/agent.log"; then
    blocks=$(grep -ac '"msg": "mem-not-free"' "$WORK/agent.log")
    echo "TEST FAILED: the agent ended with memory not free ($blocks blocks)"
    failed=1
fi
n=$(grep -ac "identity card refused: its pid is not a process of that yuno, not killed" "$WORK/agent.log")
if [ "$n" != "3" ]; then
    echo "TEST FAILED: $n warnings of a card pid not killed, expected 3"
    failed=1
fi
n=$(grep -ac "identity card accepted: its pid is not a process of that yuno, not recorded" "$WORK/agent.log")
if [ "$n" != "1" ]; then
    echo "TEST FAILED: $n warnings of a card pid not recorded, expected 1"
    failed=1
fi
n=$(grep -ac "a command of the agent to a yuno failed" "$WORK/agent.log")
if [ "$n" != "0" ]; then
    echo "TEST FAILED: $n x \"a command of the agent to a yuno failed\": trace-on/off-yuno refused by the yuno"
    failed=1
fi
n=$(grep -ac "yuno ALREADY living" "$WORK/agent.log")
if [ "$n" != "2" ]; then
    echo "TEST FAILED: $n x \"yuno ALREADY living\", expected 2 (the second cards of the running yuno)"
    failed=1
fi
n=$(grep -ac "cert-sync: the copy command found its lock taken at several ticks in a row" "$WORK/agent.log")
if [ "$n" != "1" ]; then
    echo "TEST FAILED: $n warnings of a copy lock taken at several ticks in a row, expected 1 (said on the transition)"
    failed=1
fi
n=$(grep -ac "cert-sync: the lock of the copy command is free again" "$WORK/agent.log")
if [ "$n" != "1" ]; then
    echo "TEST FAILED: $n infos of the copy lock free again, expected 1"
    failed=1
fi
n=$(grep -ac "cert-sync copy command FAILED" "$WORK/agent.log")
if [ "$n" != "3" ]; then
    echo "TEST FAILED: $n warnings of a copy command that failed, expected 3 (busy is not a failure)"
    failed=1
fi
n=$(grep -ac "Program killed: it did not end in its time" "$WORK/agent.log")
if [ "$n" != "1" ]; then
    echo "TEST FAILED: $n programs killed at their time, expected 1 (the copy that does not end)"
    failed=1
fi
n=$(grep -ac "cert-sync timer armed" "$WORK/agent.log")
if [ "$n" != "3" ]; then
    echo "TEST FAILED: $n x \"cert-sync timer armed\", expected 3 (the start, write-attr cert_sync_enabled=1, write-attr cert_sync_interval_sec)"
    failed=1
fi
n=$(grep -ac "cert-sync disabled: timer stopped" "$WORK/agent.log")
if [ "$n" != "1" ]; then
    echo "TEST FAILED: $n x \"cert-sync disabled: timer stopped\", expected 1 (write-attr cert_sync_enabled=0)"
    failed=1
fi
n=$(grep -ac "cert-sync: cannot read the store of certificates" "$WORK/agent.log")
if [ "$n" != "0" ]; then
    echo "TEST FAILED: $n x \"cannot read the store of certificates\", expected 0"
    failed=1
fi
n=$(grep -a "a snapshot still holds it" "$WORK/agent.log" | grep -ac "ERROR")
if [ "$n" != "0" ]; then
    echo "TEST FAILED: $n ERRORs \"a snapshot still holds it\", expected 0 (17: a refusal the operator can expect is a WARNING)"
    failed=1
fi
n=$(grep -a "a snapshot still holds it" "$WORK/agent.log" | grep -ac "WARNING")
if [ "$n" != "3" ]; then
    echo "TEST FAILED: $n WARNINGs \"a snapshot still holds it\", expected 3 (17: the delete-config that the snap stops, 24: the public service that a snap holds, 25: the yuno that a later snap holds)"
    failed=1
fi
for msg in "Secondary key not found in topic" "kw must be list or dict" "node not found"; do
    n=$(grep -a "$msg" "$WORK/agent.log" | grep -ac "ERROR")
    if [ "$n" != "0" ]; then
        echo "TEST FAILED: $n ERRORs \"$msg\", expected 0 (21: delete-realm, 22: a delete with a snap active)"
        failed=1
    fi
done
n=$(grep -ac "The grant of a role of a leaf written from the binary" "$WORK/agent.log")
if [ "$n" != "0" ]; then
    echo "TEST FAILED: $n x \"The grant of a role of a leaf written from the binary\" at the first start, expected 0 (a new store)"
    failed=1
fi

#
#   The second start, on the same store (19)
#
if ! grep -q "^second client exit code 0$" "$WORK/client.rc" 2>/dev/null; then
    echo "TEST FAILED: the peer after the restart did not end well"
    failed=1
fi
if ! grep -q "^second agent exit code 0$" "$WORK/client.rc" 2>/dev/null; then
    echo "TEST FAILED: the restarted agent did not end in order"
    failed=1
fi
n=$(grep -a "The grant of a role of a leaf written from the binary" "$WORK/agent2.log" | grep -c '"role_id": "agent-read"')
c=$(grep -a "The grant of a role of a leaf written from the binary" "$WORK/agent2.log" | grep -c '"role_id": "agent-deploy-configs-store"')
m=$(grep -ac "The grant of a role of a leaf written from the binary" "$WORK/agent2.log")
if [ "$n" != "1" ] || [ "$c" != "1" ] || [ "$m" != "2" ]; then
    echo "TEST FAILED: $m x \"The grant of a role of a leaf written from the binary\" after the restart, $n of agent-read and $c of agent-deploy-configs-store, expected one of each"
    failed=1
fi
n=$(grep -ac "role of a leaf is seeded but\|Cannot write the grant of a role of a leaf" "$WORK/agent2.log")
if [ "$n" != "0" ]; then
    echo "TEST FAILED: $n ERRORs of the refresh of the roles of a leaf"
    failed=1
fi
if grep -aq "system memory not free" "$WORK/agent2.log"; then
    echo "TEST FAILED: the restarted agent ended with memory not free"
    failed=1
fi
n=$(grep -ac "BAD gbuf_decref" "$WORK/agent2.log")
if [ "$n" != "0" ]; then
    echo "TEST FAILED: $n x \"BAD gbuf_decref()\" in the restarted agent"
    failed=1
fi
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    echo "---- restarted agent log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/agent2.log" 2>/dev/null | cut -c1-600 | tail -20
    exit 1
fi
echo "TEST PASSED: the agent signalled only processes of its own yunos, and released every gbuffer of the peer once"
exit 0
