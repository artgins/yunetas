#!/bin/bash
#
#   Run the real agent in the sandbox of c_agent_sandbox, with the yuno of
#   c_agent_yuno_status and the real emailsender. The emailsender has no
#   account: it keeps the emails in its queue and sends none. See client.py.
#
#   The log of the agent has one ERROR of the email with no emailsender to
#   take it (case 3), two of an email that emailsender does not queue, two of a
#   launch that fails and eight of one that cannot write its files (case 11),
#   besides the ones of a sandbox with no
#   certificate for its 1993. Its end is with 0 and with no "system memory not
#   free".
#
#   Usage: run_test.sh <yuneta_agent binary> <status_teller binary> <emailsender binary>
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
EMAILSENDER="$3"
CLIENT="$HERE/../c_agent_sandbox/client.py"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$YUNO" ] || skip "no status_teller binary at '$YUNO' (built with the tests)"
[ -x "$EMAILSENDER" ] || skip "no emailsender binary at '$EMAILSENDER' (built by yunetas build)"
[ -f "$CLIENT" ] || skip "no client at '$CLIENT'"
python3 -c "import websockets" 2>/dev/null || skip "python3 without the websockets module"
command -v openssl >/dev/null || skip "no 'openssl' command to make the certificates"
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
cp "$EMAILSENDER" "$WORK/emailsender"
cp "$CLIENT" "$WORK/sandbox_client.py"
for days in 5 365; do
    openssl req -x509 -newkey rsa:2048 -nodes -days $days -subj "/CN=agent" \
        -keyout "$WORK/days$days.key" -out "$WORK/days$days.crt" 2>/dev/null || skip "openssl cannot make a certificate"
done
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
    run_agent '$WORK/agent.log' first '$WORK/status_teller $WORK/emailsender'
    find /yuneta/realms -name 'status_teller-*.log' -exec cat {} + > '$WORK/yuno.log'
    find /yuneta/realms -name 'emailsender-*.log' -exec cat {} + > '$WORK/emailsender.log'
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
grep -q "^first client exit code 0$" "$WORK/client.rc" || fail "a check of the client"
grep -q "^first agent exit code 0$" "$WORK/client.rc" || fail "the agent did not end in order"
grep -aq "system memory not free" "$WORK/agent.log" "$WORK/yuno.log" && fail "memory not free at the end of the agent or of the yuno"
n=$(grep -aE "$ERROR_LINE" "$WORK/agent.log" | grep -ac "The email of the alerts is not sent")
[ "$n" = "1" ] || fail "$n ERRORs of an email with no emailsender, expected 1"
n=$(grep -aE "$ERROR_LINE" "$WORK/agent.log" | grep -ac "The email of the alerts is not in the queue of emailsender")
[ "$n" = "2" ] || fail "$n ERRORs of an email that emailsender does not queue, expected 2 (refused, no answer)"
n=$(grep -aE "$ERROR_LINE" "$WORK/agent.log" | grep -avc 'agent_secure_port')
[ "$n" = "13" ] || fail "$n ERRORs in the log of the agent, expected 13"
grep -aq "a gobj ended without saying" "$WORK/agent.log" "$WORK/yuno.log" && fail "an alert or a fault forgotten: its gobj is there"
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    echo "---- yuno log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/yuno.log" | cut -c1-600 | tail -20
    exit 1
fi
echo "TEST PASSED: the agent lists the alerts of its node, and an email says the start and the end of each one"
exit 0
