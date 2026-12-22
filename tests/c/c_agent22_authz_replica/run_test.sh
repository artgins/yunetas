#!/bin/bash
#
#   The authorization db of the main agent, followed by agent22
#
#   agent22 opens the authz store of the main agent as a read-only replica.
#   Up to 7.34.56 it kept the users and the roles that it read at its start:
#   a permission given or taken away in the main agent did not reach it
#   until its next restart.
#
#   Both real agents run in the sandbox of c_agent22_write_tty (user, mount,
#   network and pid namespaces, a tmpfs on /yuneta, a passwd where uid 0 is
#   `yuneta`), agent22 linked to the control center of that test
#   (control_center.py). The control center asks agent22 for
#   list-stored-packages as ana@sandbox.test, with an operator assertion.
#   Between two of its commands, ycommand writes the user in the main agent.
#   agent22 never restarts.
#
#   What it pins:
#     1. No such user: no-permission.
#     2. The user created with the role: allowed.
#     3. The role taken away (unlink-nodes): no-permission.
#     4. The role given again (link-nodes): allowed.
#     5. The user disabled: refused as an operator. Enabled: allowed.
#     6. The user deleted: no-permission.
#     7. The main agent restarted with a new user in the initial_load of its
#        json, as set-leaf does: allowed.
#     8. Both agents end in order, with no memory left, and agent22 logs no
#        ERROR.
#
#   Usage: run_test.sh <yuneta_agent22 binary> <yuneta_agent binary> <ycommand binary>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

#
#   What it needs
#
HERE=$(dirname "$(readlink -f "$0")")
AGENT22="$1"
AGENT="$2"
YCOMMAND="$3"
CC_PY="$HERE/../c_agent22_write_tty/control_center.py"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT22" ] || skip "no agent22 binary at '$AGENT22' (built by yunetas build)"
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$YCOMMAND" ] || skip "no ycommand binary at '$YCOMMAND' (built by yunetas build)"
[ -f "$CC_PY" ] || skip "no control center at '$CC_PY'"
command -v openssl >/dev/null || skip "no 'openssl' command to make the certificates"
command -v ip >/dev/null || skip "no 'ip' command to bring up the loopback of the sandbox"
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"

#
#   Sandbox
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$AGENT22" "$WORK/yuneta_agent22"
cp "$AGENT" "$WORK/yuneta_agent"
cp "$YCOMMAND" "$WORK/ycommand"
cp "$CC_PY" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"
#   The link's url is tcps://<machine>.<node_owner>.<__output_url__>
MACHINE=$(uname -m | tr _ -)
printf '127.0.0.1 localhost\n127.0.0.1 %s.sandbox.cc.test\n' "$MACHINE" > "$WORK/hosts"
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=yuneta_agent.yuneta.io" \
    -addext "subjectAltName=DNS:yuneta_agent.yuneta.io" \
    -keyout "$WORK/cc.key" -out "$WORK/cc.crt" 2>/dev/null || skip "openssl cannot make a certificate"
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=agent" \
    -keyout "$WORK/agent.key" -out "$WORK/agent.crt" 2>/dev/null || skip "openssl cannot make a certificate"
#   The key of the operator assertions (control_center.py signs them), and
#   its public half as a JWK: x and y are the last 64 bytes of the DER
openssl ecparam -name prime256v1 -genkey -noout -out "$WORK/as.key" 2>/dev/null \
    || skip "openssl cannot make an EC P-256 key"
AS_XY=$(openssl ec -in "$WORK/as.key" -pubout -outform DER 2>/dev/null | tail -c 64 | python3 -I -c '
import base64, sys
b = sys.stdin.buffer.read()
print(base64.urlsafe_b64encode(b[:32]).rstrip(b"=").decode(), base64.urlsafe_b64encode(b[32:]).rstrip(b"=").decode())
')
read -r AS_X AS_Y <<< "$AS_XY"
[ -n "$AS_Y" ] || skip "openssl cannot write the public half of the EC key"

cat > "$WORK/yuneta_agent.json" <<'EOF2'
{
    "global": {
        "Authz.initial_load": {
            "roles": [
                {
                    "id": "test-packages",
                    "disabled": false,
                    "description": "the packages of agent22, nothing else",
                    "realm_id": "*",
                    "parent_role_id": "",
                    "service": "agent22",
                    "permission": "upload-packages"
                }
            ],
            "users": [
                {"id": "controlcenter", "roles": ["roles^root^users"]}
            ]
        }
    },
    "environment": {
        "node_owner": "none"
    }
}
EOF2
cat > "$WORK/yuneta_agent22.json" <<'EOF2'
{
    "global": {
        "controlcenter.__json_config_variables__": {
            "__output_url__": "cc.test:19899"
        },
        "Authz.assertion_jwks": [
            {
                "kid": "test-controlcenter",
                "kty": "EC",
                "crv": "P-256",
                "alg": "ES256",
                "use": "sig",
                "x": "__AS_X__",
                "y": "__AS_Y__"
            }
        ]
    },
    "environment": {
        "node_owner": "sandbox"
    }
}
EOF2
sed 's|{"id": "controlcenter"|{"id": "bob@sandbox.test", "roles": ["roles^test-packages^users"]},\n                &|' \
    "$WORK/yuneta_agent.json" > "$WORK/yuneta_agent.bob.json"
sed -i -e "s|__AS_X__|$AS_X|" -e "s|__AS_Y__|$AS_Y|" "$WORK/yuneta_agent22.json"

#
#   main.sh <command> <service>: a command of a service of the main agent,
#   and half a second for agent22 to hear of it
#
cat > "$WORK/main.sh" <<'EOF2'
#!/bin/bash
echo "== $1"
timeout 10 "$(dirname "$0")/ycommand" -c "command-agent service=$2 command=$1" 2>&1
sleep 0.5
EOF2
#
#   restart.sh: the main agent ends in order, and starts with the other json
#
cat > "$WORK/restart.sh" <<'EOF2'
#!/bin/bash
WORK=$(dirname "$0")
listening() {
    ss -Hltn 2>/dev/null | grep -q ':1991 '
}
kill -INT "$(cat "$WORK/agent.pid")"
for i in $(seq 1 100); do
    listening || break
    sleep 0.1
done
sleep 1
cp "$WORK/yuneta_agent.bob.json" /yuneta/agent/yuneta_agent.json
cd /yuneta/agent || exit 1
./yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json > "$WORK/agent.bob.log" 2>&1 < /dev/null &
echo $! > "$WORK/agent.bob.pid"
for i in $(seq 1 100); do
    listening && break
    sleep 0.1
done
sleep 0.5
EOF2
chmod 0755 "$WORK/main.sh" "$WORK/restart.sh"

#
#   Each command is named by a number after `#`, which agent22 ignores, so
#   that two lines that send the same command can be told apart in its
#   output
#
ANA=ana@sandbox.test
ROLE="parent_ref=roles^test-packages^users child_ref=users^$ANA"
timeout 100 unshare -rmn --pid --fork --mount-proc bash -c "
    ip link set lo up || exit 1
    mount -t tmpfs none /yuneta || exit 1
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    mount --bind '$WORK/hosts' /etc/hosts || exit 1
    mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store/certs /yuneta/bin
    cp '$WORK/cc.crt' /yuneta/agent/certs/controlcenter.crt
    cp '$WORK/agent.crt' /yuneta/agent/certs/yuneta_agent.crt
    cp '$WORK/agent.key' /yuneta/agent/certs/yuneta_agent.key
    cp '$WORK/yuneta_agent' '$WORK/yuneta_agent.json' /yuneta/agent/
    cp '$WORK/yuneta_agent22' '$WORK/yuneta_agent22.json' /yuneta/agent/
    cd /yuneta/agent
    ulimit -c 0
    ./yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json > '$WORK/agent.log' 2>&1 &
    APID=\$!
    echo \$APID > '$WORK/agent.pid'
    for i in \$(seq 1 100); do
        ss -Hltn 2>/dev/null | grep -q ':1991 ' && break
        sleep 0.1
    done
    python3 -I '$WORK/control_center.py' '$WORK/cc.crt' '$WORK/cc.key' 19899 \
        'ASSERTION_KEY $WORK/as.key' \
        'DATA AS $ANA list-stored-packages #1' \
        'SH $WORK/main.sh \"create-user username=$ANA role=roles^test-packages^users\" authz' \
        'DATA AS $ANA list-stored-packages #2' \
        'SH $WORK/main.sh \"unlink-nodes $ROLE\" treedb_authzs' \
        'DATA AS $ANA list-stored-packages #3' \
        'SH $WORK/main.sh \"link-nodes $ROLE\" treedb_authzs' \
        'DATA AS $ANA list-stored-packages #4' \
        'SH $WORK/main.sh \"disable-user username=$ANA\" authz' \
        'DATA AS $ANA list-stored-packages #5' \
        'SH $WORK/main.sh \"enable-user username=$ANA\" authz' \
        'DATA AS $ANA list-stored-packages #6' \
        'SH $WORK/main.sh \"delete-user username=$ANA force=1\" authz' \
        'DATA AS $ANA list-stored-packages #7' \
        'DATA AS bob@sandbox.test list-stored-packages #8' \
        'SH $WORK/restart.sh' \
        'DATA AS bob@sandbox.test list-stored-packages #9' > '$WORK/cc.out' 2>&1 &
    CC=\$!
    sleep 0.5
    ./yuneta_agent22 --config-file=/yuneta/agent/yuneta_agent22.json > '$WORK/agent22.log' 2>&1 &
    A22PID=\$!
    wait \$CC
    echo \"control center exit code \$?\" >> '$WORK/cc.out'
    BOBPID=\$(cat '$WORK/agent.bob.pid')
    kill -INT \$A22PID \$BOBPID 2>/dev/null
    for i in \$(seq 1 150); do
        kill -0 \$BOBPID 2>/dev/null || kill -0 \$A22PID 2>/dev/null || break
        sleep 0.1
    done
    kill -0 \$BOBPID 2>/dev/null && echo 'the main agent did not end in 15 s' >> '$WORK/cc.out'
    kill -9 \$A22PID \$BOBPID 2>/dev/null
    wait \$A22PID
    echo \"agent22 exit code \$?\" >> '$WORK/cc.out'
    wait \$APID
    echo \"agent exit code \$?\" >> '$WORK/cc.out'
"

#
#   Check
#
cut -c1-400 "$WORK/cc.out" 2>/dev/null
failed=0
fail() {
    echo "TEST FAILED: $1"
    failed=1
}
result_of() {   # the result of the answer to a line: 0, -1, or nothing
    grep -F "LINE '$1': " "$WORK/cc.out" | head -1 | sed -n 's/.*"EV_MT_COMMAND_ANSWER", \(-\{0,1\}[0-9]*\),.*/\1/p'
}
refused() {     # number, when
    [ "$(result_of "AS $ANA list-stored-packages #$1")" = "-1" ] &&
        grep -F "DATA 'AS $ANA list-stored-packages #$1': " "$WORK/cc.out" | grep -qF '"reason": "no-permission"' ||
        fail "#$1 $2: agent22 did not refuse it with no-permission"
}
allowed() {     # number, when
    [ "$(result_of "AS $ANA list-stored-packages #$1")" = "0" ] || fail "#$1 $2: agent22 did not allow it"
}

grep -q "^control center exit code 0$" "$WORK/cc.out" || fail "the link to the control center did not live through the lines"
refused 1 "no such user"
allowed 2 "the user created with the role"
refused 3 "the role taken away"
allowed 4 "the role given again"
[ "$(result_of "AS $ANA list-stored-packages #5")" = "-1" ] &&
    grep -F "COMMENT 'AS $ANA list-stored-packages #5': " "$WORK/cc.out" | grep -qi "disabled" ||
    fail "#5 the user disabled: agent22 did not refuse the operator"
allowed 6 "the user enabled"
refused 7 "the user deleted"

[ "$(result_of "AS bob@sandbox.test list-stored-packages #8")" = "-1" ] || fail "#8 bob, unknown: agent22 did not refuse it"
[ "$(result_of "AS bob@sandbox.test list-stored-packages #9")" = "0" ] ||
    fail "#9 bob, a seed of the main agent restarted: agent22 did not allow it"

grep -q "^agent22 exit code 0$" "$WORK/cc.out" || fail "agent22 did not end in order (it died?)"
grep -q "^agent exit code 0$" "$WORK/cc.out" || fail "the main agent did not end in order (it died?)"
grep -q "^the main agent did not end" "$WORK/cc.out" && fail "the main agent restarted did not end in order"
for log in agent agent.bob agent22; do
    grep -aq "system memory not free" "$WORK/$log.log" && fail "$log ended with memory not free"
done
n=$(grep -a "ERROR" "$WORK/agent22.log" | grep -avc "No permission")
[ "$n" = "0" ] || fail "$n ERRORs in the log of agent22"
if [ $failed -ne 0 ]; then
    for log in agent agent.bob agent22; do
        echo "---- $log log (errors and warnings) ----"
        grep -aE "ERROR|WARNING" "$WORK/$log.log" | cut -c1-600 | tail -20
    done
    exit 1
fi
echo "TEST PASSED: agent22 follows the users and the roles of the main agent, with no restart"
exit 0
