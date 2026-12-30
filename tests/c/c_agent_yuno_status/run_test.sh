#!/bin/bash
#
#   Run the real agent in the sandbox of c_agent_sandbox, with a yuno that says
#   that it is busy or degraded. See client.py.
#
#   The agent is stopped in order and started again, with the yuno alive, and
#   the client runs with --after-restart. Both ends are with 0 and with no
#   "system memory not free", and no ERROR but the ones of a sandbox with no
#   certificate for its 1993, and the ones of a launch that fails on purpose
#   (case 12). The log of the yuno has one WARNING of a gobj
#   that ended without saying that its work was over (case 6).
#
#   Usage: run_test.sh <yuneta_agent binary> <status_teller binary> <ycommand binary>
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
YCOMMAND="$3"
CLIENT="$HERE/../c_agent_sandbox/client.py"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$YUNO" ] || skip "no status_teller binary at '$YUNO' (built with the tests)"
[ -x "$YCOMMAND" ] || skip "no ycommand binary at '$YCOMMAND' (built by yunetas build)"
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
cp "$YCOMMAND" "$WORK/ycommand"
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
    cp '$WORK/ycommand' /yuneta/bin/ycommand
    cp '$WORK/agent.json' /yuneta/agent/yuneta_agent.json
    cd /yuneta/agent
    ulimit -c 0
    run_agent() {   # <log> <what> <args of the client>
        ./yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json > \"\$1\" 2>&1 &
        APID=\$!
        python3 -I '$WORK/client.py' \$3
        echo \"\$2 client exit code \$?\" >> '$WORK/client.rc'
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
        echo \"\$2 agent exit code \$?\" >> '$WORK/client.rc'
    }
    ulimit -c 0     # case 9 aborts the yuno on purpose
    run_agent '$WORK/agent.log' first '$WORK/status_teller'
    run_agent '$WORK/agent2.log' second --after-restart
    find /yuneta/realms -name 'status_teller-*.log' -exec cat {} + > '$WORK/yuno.log'
"

#
#   Check
#
ERROR_LINE='^[^{]*ERROR[^{]*: [{]'     # the agent logs to its stdout with colors
cat "$WORK/client.rc" 2>/dev/null
failed=0
fail() {
    echo "TEST FAILED: $1"
    failed=1
}
for run in first second; do
    grep -q "^$run client exit code 0$" "$WORK/client.rc" || fail "a check of the $run client"
    grep -q "^$run agent exit code 0$" "$WORK/client.rc" || fail "the $run agent did not end in order"
done
cat "$WORK/agent2.log" >> "$WORK/agent.log"
n=$(grep -ac "a gobj ended without saying that its work is over: not busy any more" "$WORK/yuno.log")
[ "$n" = "1" ] || fail "$n WARNINGs of a gobj that ended busy, expected 1"
grep -aq "system memory not free" "$WORK/agent.log" "$WORK/yuno.log" && fail "memory not free at the end of the agent or of the yuno"
n=$(grep -aE "$ERROR_LINE" "$WORK/agent.log" | grep -av 'agent_secure_port' |
    grep -avcE '"msg": "(Cannot run the yuno|run_yuno\(\) FAILED|Program killed: it did not end in its time)"')
[ "$n" = "0" ] || fail "$n ERRORs in the log of the agent"
n=$(grep -aE "$ERROR_LINE" "$WORK/agent.log" | grep -ac '"msg": "Cannot run the yuno"')
[ "$n" = "2" ] || fail "$n launches that failed, expected 2 (case 12)"
n=$(grep -aE "$ERROR_LINE" "$WORK/agent.log" | grep -ac '"msg": "Program killed: it did not end in its time"')
[ "$n" = "1" ] || fail "$n starts killed at their time, expected 1 (case 12)"
grep -aq "ack not from a yuno: dropped" "$WORK/agent.log" && fail "a ycommand said a status to the agent"
expect() {      # <times> <message in the log of the yuno>
    n=$(grep -a "^ERROR" "$WORK/yuno.log" | grep -ac "\"msg\": \"$2\"")
    [ "$n" = "$1" ] || fail "'$2': $n ERRORs, expected $1"
}
expect 2 "The event loop of the yuno is blocked"
expect 1 "The event loop was blocked, and turns again"
expect 2 "Daemon relaunched"         # cases 9 and 12
expect 3 "It cannot go on: exiting"  # case 12: with 0, and twice with -1
expect 2 "Cannot start without all required attributes"     # case 11: at its start, and at the play-yuno
n=$(grep -ac "^ERROR" "$WORK/yuno.log")
[ "$n" = "13" ] || fail "$n ERRORs in the log of the yuno, expected 13"
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    echo "---- yuno log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/yuno.log" | cut -c1-600 | tail -20
    exit 1
fi
echo "TEST PASSED: the agent knows what its yunos say of themselves, and stops no busy yuno unless it is told to"
exit 0
