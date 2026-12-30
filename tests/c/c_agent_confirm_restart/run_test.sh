#!/bin/bash
#
#   Run the real agent in the sandbox of c_agent_sandbox, and have it restart a
#   yuno with a restart to confirm (back_to of deactivate-snap). See client.py.
#
#   The agent is stopped in order while a restart waits, and started again: the
#   client runs with --after-restart. Then it is stopped and started three
#   times while another one waits (--starts-again 1 and 2, --third-start). And
#   once more, with the alert of a node that cannot go back
#   (--after-another-restart). Every end is with 0 and with no "system memory
#   not free". The log has three WARNINGs of a node that went back (cases 3, 7
#   and 7b), one of an agent that started again and again, one ERROR of one
#   that cannot (case 8), and no other ERROR but the ones of a sandbox with no
#   certificate for its 1993.
#
#   Usage: run_test.sh <yuneta_agent binary> <status_teller binary>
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
    run_agent '$WORK/agent3.log' third '--starts-again 1'
    run_agent '$WORK/agent4.log' fourth '--starts-again 2'
    run_agent '$WORK/agent5.log' fifth --third-start
    grep -rl '\"starts\"' /yuneta --include='*.json' | xargs sed -i 's/\"starts\": *0/\"starts\": 10/'
    run_agent '$WORK/agent6.log' sixth --too-many-starts
    run_agent '$WORK/agent7.log' seventh --after-another-restart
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
for run in first second third fourth fifth sixth seventh; do
    grep -q "^$run client exit code 0$" "$WORK/client.rc" || fail "a check of the $run client"
    grep -q "^$run agent exit code 0$" "$WORK/client.rc" || fail "the $run agent did not end in order"
done
for n in 2 3 4 5 6 7; do
    cat "$WORK/agent$n.log" >> "$WORK/agent.log"
done
grep -aq "system memory not free" "$WORK/agent.log" && fail "memory not free at the end of the agent"
n=$(grep -ac '"msg": "Restart of the node not confirmed in time: back to the snap"' "$WORK/agent.log")
[ "$n" = "4" ] || fail "$n WARNINGs of a node that went back, expected 4"
n=$(grep -ac "the agent started again and again with nobody to confirm it, no more time" "$WORK/agent.log")
[ "$n" = "2" ] || fail "$n WARNINGs of an agent that started again and again, expected 2"
CANNOT="Restart of the node not confirmed in time, and it cannot go back to the snap"
n=$(grep -ac "\"msg\": \"$CANNOT\"" "$WORK/agent.log")
[ "$n" = "1" ] || fail "$n ERRORs of a node that cannot go back, expected 1"
n=$(grep -aE "$ERROR_LINE" "$WORK/agent.log" | grep -av "$CANNOT" | grep -avc "agent_secure_port")
[ "$n" = "0" ] || fail "$n ERRORs in the log of the agent"
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|CRITICAL|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    exit 1
fi
echo "TEST PASSED: a restart that nobody confirms goes back to its snap, also after a restart of the agent"
exit 0
