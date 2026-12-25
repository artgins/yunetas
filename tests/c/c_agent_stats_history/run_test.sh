#!/bin/bash
#
#   Run the real agent in the sandbox of c_agent_sandbox, with the history of
#   the statistics on (stats_history_period), and one yuno. See client.py.
#
#   The agent is stopped in order and started again, and the client runs with
#   --after-restart. Both ends are with 0 and with no "system memory not
#   free". Its only ERRORs are the ones of a store that another process holds
#   (case 7) and of a sandbox with no certificate for its 1993.
#
#   Usage: run_test.sh <yuneta_agent binary> <status_teller binary> <stats_list binary>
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
STATS_LIST="$3"
CLIENT="$HERE/../c_agent_sandbox/client.py"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$YUNO" ] || skip "no status_teller binary at '$YUNO' (built with the tests)"
[ -x "$STATS_LIST" ] || skip "no stats_list binary at '$STATS_LIST' (built by yunetas build)"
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
cp "$STATS_LIST" "$WORK/stats_list"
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
    cp '$WORK/stats_list' /yuneta/bin/stats_list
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
    run_agent '$WORK/agent.log' first '$WORK/status_teller'
    run_agent '$WORK/agent2.log' second --after-restart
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
for run in first second; do
    grep -q "^$run client exit code 0$" "$WORK/client.rc" || fail "a check of the $run client"
    grep -q "^$run agent exit code 0$" "$WORK/client.rc" || fail "the $run agent did not end in order"
done
cat "$WORK/agent2.log" >> "$WORK/agent.log"
grep -aq "system memory not free" "$WORK/agent.log" && fail "memory not free at the end of the agent"
n=$(grep -ac '"msg": "The store of the history of the statistics does not open: there is no history, trying again"' "$WORK/agent.log")
[ "$n" = "1" ] || fail "$n ERRORs of a store of the history that does not open, expected 1"
HELD='"msg": "Cannot open an exclusive json file".*/stats_history/__timeranger2__.json'     # one for each try
NOT_OPEN='"msg": "The store of the history of the statistics does not open'
n=$(grep -aE "$ERROR_LINE" "$WORK/agent.log" | grep -avc "agent_secure_port\|$HELD\|$NOT_OPEN")
[ "$n" = "0" ] || fail "$n ERRORs in the log of the agent"
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|CRITICAL|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    exit 1
fi
echo "TEST PASSED: the agent keeps the history of the statistics, and goes on without its store"
exit 0
