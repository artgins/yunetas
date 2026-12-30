#!/bin/bash
#
#   Run the real agent linked to the real control center, both in one
#   sandbox, and look at both logs. See README.md.
#
#   Usage: run_test.sh <yuneta_agent binary> <controlcenter binary> <logcenter binary>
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
CC="$2"
LOGCENTER="$3"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$CC" ] || skip "no control center binary at '$CC' (built by yunetas build)"
[ -x "$LOGCENTER" ] || skip "no logcenter binary at '$LOGCENTER' (built by yunetas build)"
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
cp "$CC" "$WORK/controlcenter"
cp "$LOGCENTER" "$WORK/logcenter"
cp "$HERE/client.py" "$HERE/agent.json" "$HERE/controlcenter.json" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"
#   The link's url is tcps://<machine>.<node_owner>.<__output_url__>
MACHINE=$(uname -m | tr _ -)
printf '127.0.0.1 localhost\n127.0.0.1 %s.sandbox.cc.test\n' "$MACHINE" > "$WORK/hosts"
#   5 days: the alert certificate_expires (cert_warn_days 7), and no CRITICAL (2)
openssl req -x509 -newkey rsa:2048 -nodes -days 5 -subj "/CN=yuneta_agent.yuneta.io" \
    -addext "subjectAltName=DNS:yuneta_agent.yuneta.io" \
    -keyout "$WORK/cc.key" -out "$WORK/cc.crt" 2>/dev/null || skip "openssl cannot make a certificate"
openssl req -x509 -newkey rsa:2048 -nodes -days 5 -subj "/CN=agent" \
    -keyout "$WORK/agent.key" -out "$WORK/agent.crt" 2>/dev/null || skip "openssl cannot make a certificate"

timeout 200 unshare -rmn --pid --fork --mount-proc bash -c "
    ip link set lo up || exit 1
    mount -t tmpfs none /yuneta || exit 1
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    mount --bind '$WORK/hosts' /etc/hosts || exit 1
    mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store/certs /yuneta/bin
    cp '$WORK/cc.crt' /yuneta/agent/certs/controlcenter.crt
    cp '$WORK/agent.crt' /yuneta/agent/certs/yuneta_agent.crt
    cp '$WORK/agent.key' /yuneta/agent/certs/yuneta_agent.key
    cp '$WORK/cc.crt' /yuneta/store/certs/controlcenter.crt
    cp '$WORK/cc.key' /yuneta/store/certs/controlcenter.key
    cp '$WORK/yuneta_agent' '$WORK/controlcenter' '$WORK/logcenter' '$WORK/controlcenter.json' /yuneta/agent/
    cp '$WORK/agent.json' /yuneta/agent/yuneta_agent.json
    ulimit -c 0
    python3 -u -I '$WORK/client.py' '$WORK' > '$WORK/client.out' 2>&1
    echo \"client exit code \$?\" >> '$WORK/client.out'
"

#
#   Check
#
cat "$WORK/client.out" 2>/dev/null
failed=0
if ! grep -q "^client exit code 0$" "$WORK/client.out" 2>/dev/null; then
    echo "TEST FAILED: the client did not end well"
    failed=1
fi
#   Nothing of the link is an error, or a warning, for either of them
ERROR_LINE='^[^{]*(ERROR|CRITICAL)[^{]*: [{]'     # they log to their stdout with colors
for yuno in agent cc; do
    log="$WORK/$yuno.log"
    if grep -aq "system memory not free" "$log"; then
        echo "TEST FAILED: $yuno ended with memory not free"
        failed=1
    fi
    #   logcenter asks for an emailsender, and this node has none
    n=$(grep -aE "$ERROR_LINE" "$log" | grep -acvE 'required service NOT FOUND.*"emailsender"')
    if [ "$n" != "0" ]; then
        echo "TEST FAILED: $n ERROR(s) in the log of $yuno (expected 0)"
        failed=1
    fi
    if grep -aE "WARNING" "$log" | grep -aqE "routing|does not take the|not authorized|refused|channel closed|peer"; then
        echo "TEST FAILED: a WARNING of the link in the log of $yuno"
        failed=1
    fi
done
if [ -n "$KEEP_LOGS" ]; then
    cp "$WORK/agent.log" "$WORK/cc.log" "$KEEP_LOGS/"
fi
if [ $failed -ne 0 ]; then
    for yuno in agent cc; do
        echo "---- log of $yuno (errors and warnings) ----"
        grep -aE "ERROR|WARNING|CRITICAL" "$WORK/$yuno.log" | grep -o '"function".*' | cut -c1-400 | tail -20
    done
    exit 1
fi
echo "TEST PASSED: the real agent and the real control center: the node came in by its key, a command went down and its answer came back, and the control center said the alerts and the errors of the node"
exit 0
