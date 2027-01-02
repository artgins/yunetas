#!/bin/bash
#
#   Run two real agents, a node and the holder of its keys, linked to the
#   real control center, the three in one sandbox, and look at their logs.
#   See README.md.
#
#   Usage: run_test.sh <yuneta_agent binary> <controlcenter binary>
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
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$CC" ] || skip "no control center binary at '$CC' (built by yunetas build)"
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
cp "$HERE/client.py" "$HERE/node.json" "$HERE/holder.json" "$WORK/"
cp "$HERE/../c_agent_real_controlcenter/client.py" "$WORK/cc_client.py"
cp "$HERE/../c_agent_real_controlcenter/controlcenter.json" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"
#   The link's url is tcps://<machine>.<node_owner>.<__output_url__>
MACHINE=$(uname -m | tr _ -)
printf '127.0.0.1 localhost\n127.0.0.1 %s.sandbox.cc.test\n' "$MACHINE" > "$WORK/hosts"
openssl req -x509 -newkey rsa:2048 -nodes -days 30 -subj "/CN=yuneta_agent.yuneta.io" \
    -addext "subjectAltName=DNS:yuneta_agent.yuneta.io" \
    -keyout "$WORK/cc.key" -out "$WORK/cc.crt" 2>/dev/null || skip "openssl cannot make a certificate"
for node in node holder; do     # the control center knows each node by its key
    openssl req -x509 -newkey rsa:2048 -nodes -days 30 -subj "/CN=$node" \
        -keyout "$WORK/$node.key" -out "$WORK/$node.crt" 2>/dev/null || skip "openssl cannot make a certificate"
    echo "$node-box" > "$WORK/$node.hostname"
done

timeout 200 unshare -rmn --pid --fork --mount-proc bash -c "
    ip link set lo up || exit 1
    mount -t tmpfs none /yuneta || exit 1
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    mount --bind '$WORK/hosts' /etc/hosts || exit 1
    mkdir -p /yuneta/agent /yuneta/store/certs
    cp '$WORK/cc.crt' /yuneta/store/certs/controlcenter.crt
    cp '$WORK/cc.key' /yuneta/store/certs/controlcenter.key
    cp '$WORK/controlcenter' '$WORK/controlcenter.json' /yuneta/agent/
    for node in node holder; do
        root='$WORK'/\$node
        mkdir -p \$root/agent/certs \$root/realms/agent \$root/store/certs \$root/bin
        cp '$WORK/cc.crt' \$root/agent/certs/controlcenter.crt
        cp '$WORK/'\$node.crt \$root/agent/certs/yuneta_agent.crt
        cp '$WORK/'\$node.key \$root/agent/certs/yuneta_agent.key
        cp '$WORK/yuneta_agent' \$root/agent/
        cp '$WORK/'\$node.json \$root/agent/yuneta_agent.json
    done
    ulimit -c 0
    python3 -u -I '$WORK/client.py' '$WORK' > '$WORK/client.out' 2>&1
    echo \"client exit code \$?\" >> '$WORK/client.out'
"

#
#   Check
#
cat "$WORK/client.out" 2>/dev/null
if grep -q "^client exit code 77$" "$WORK/client.out" 2>/dev/null; then
    skip "an agent with no OpenSSL sends no copy of its keys"
fi
failed=0
if ! grep -q "^client exit code 0$" "$WORK/client.out" 2>/dev/null; then
    echo "TEST FAILED: the client did not end well"
    failed=1
fi
#   What the test does on purpose is an error of the node: the wrong
#   fingerprint of a holder (1), the directory with no watch (4), the file of keys
#   that is lost, the one with a bad name, and the directory of the keys that
#   cannot be read (6: each part of encryption-status that looks there, and the
#   one ERROR of the files that the agent does not read now)
cat > "$WORK/node.expected" <<END
A file of keys is not there, and delete-store-key did not delete it: its records are not read until it is back
Cannot read a directory of the keys of the stores
Cannot read files of keys of the stores: no copy of them goes until they are read
Cannot read the file of keys of the store
No command takes the name of this file of keys: no copy of it is made. Rename it
The public key is not the one of its fingerprint: the keys are not wrapped for it
inotify_add_watch() FAILED
END
: > "$WORK/holder.expected"
: > "$WORK/cc.expected"
ERROR_LINE='^[^{]*(ERROR|CRITICAL)[^{]*: [{]'     # they log to their stdout with colors
for yuno in node holder cc; do
    log="$WORK/$yuno.log"
    if grep -aq "system memory not free" "$log"; then
        echo "TEST FAILED: $yuno ended with memory not free"
        failed=1
    fi
    if ! grep -aE "$ERROR_LINE" "$log" | sed -E 's/.*"msg": "([^"]*)".*/\1/' | LC_ALL=C sort -u |
            diff "$WORK/$yuno.expected" -; then
        echo "TEST FAILED: the ERRORs in the log of $yuno are not the expected ones (<)"
        failed=1
    fi
    #   No key in a log, nor in what a node keeps for another one
    if [ -s "$WORK/seen_keys" ] && grep -aqF -f "$WORK/seen_keys" "$log"; then
        echo "TEST FAILED: a key in the log of $yuno"
        failed=1
    fi
done
if [ ! -s "$WORK/seen_keys" ] || grep -rqF -f "$WORK/seen_keys" "$WORK/holder" "$WORK/node/agent/keys/.copies"; then
    echo "TEST FAILED: a key in clear in the holder or in the records of the copies"
    failed=1
fi
if ! grep -a "WARNING" "$WORK/holder.log" | grep -q "does not come from the control center: ignored"; then
    echo "TEST FAILED: the holder did not say the copy that came from a peer"
    failed=1
fi
if [ -n "$KEEP_LOGS" ]; then
    cp "$WORK/node.log" "$WORK/holder.log" "$WORK/cc.log" "$KEEP_LOGS/"
fi
if [ $failed -ne 0 ]; then
    for yuno in node holder cc; do
        echo "---- log of $yuno (errors and warnings) ----"
        grep -aE "ERROR|WARNING|CRITICAL" "$WORK/$yuno.log" | grep -o '"function".*' | cut -c1-400 | tail -30
    done
    exit 1
fi
echo "TEST PASSED: a node has the copies of its keys in its holder, they follow each change, and the keys that it lost come back"
exit 0
