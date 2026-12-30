#!/bin/bash
#
#   restart-agent of the real agent22, in a sandbox
#
#   agent22 runs linked to the control center of c_agent22_write_tty
#   (control_center.py), in the sandbox of that test (user, mount, network
#   and pid namespaces, a tmpfs on /yuneta, a passwd where uid 0 is
#   `yuneta`). /usr/bin/sudo is a stub that runs its command, and
#   /usr/bin/systemctl a stub that answers `show -p MainPID` with the pid
#   written in /yuneta/store/fake-systemctl/mainpid (0 without it), writes
#   each restart down in /yuneta/store/fake-systemctl/calls and exits with
#   the code of /yuneta/store/fake-systemctl/restart-rc (0 without it).
#   /yuneta/agent/yuneta_agent is the real main agent binary: its
#   --print-role says its role and version. The lines SH of the control
#   center change the node between two commands.
#
#   What it pins:
#     1. help lists restart-agent (agent22 has no authzs: case 8 pins the
#        permission).
#     2. The unit runs the main agent: one `restart --no-block
#        yuneta_agent.service`, the version that the binary says,
#        was_running true.
#     3. Nothing runs it, or the pid file of the main agent names another
#        process: the restart is queued (a start), was_running false.
#     4. A main agent outside its unit (argv[0] `yuneta_agent`, its pid in
#        the pid file, MainPID 0): outside-unit, no restart.
#     5. The lock of build-package held: busy, no restart; queued once it
#        is free.
#     6. agent22's binary, or no file, as the main agent: not-agent.
#     7. systemctl fails: restart-failed.
#     8. An operator whose role is agent22-install-package has no
#        permission (no-permission); one whose role is
#        agent22-restart-agent has.
#     9. agent22 ends in order with no "system memory not free", and its
#        log has three "main agent: restart queued", two "main agent: start
#        queued" and one "sudo -n systemctl restart FAILED".
#
#   Usage: run_test.sh <yuneta_agent22 binary> <yuneta_agent binary>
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
CC_PY="$HERE/../c_agent22_write_tty/control_center.py"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT22" ] || skip "no agent22 binary at '$AGENT22' (built by yunetas build)"
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -f "$CC_PY" ] || skip "no control center at '$CC_PY'"
command -v openssl >/dev/null || skip "no 'openssl' command to make the certificates"
command -v ip >/dev/null || skip "no 'ip' command to bring up the loopback of the sandbox"
command -v flock >/dev/null || skip "no 'flock' command to hold the lock of build-package"
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"
for f in /usr/bin/sudo /usr/bin/systemctl; do
    [ -e "$f" ] || skip "no $f to put a stub on"
done

#
#   The version that the main agent says of itself: what restart-agent
#   answers
#
VERSION=$("$AGENT" --print-role 2>/dev/null | python3 -I -c 'import json,sys; print(json.load(sys.stdin)["version"])' 2>/dev/null)
[ -n "$VERSION" ] || skip "the agent binary does not say its version (--print-role)"

#
#   An agent22 built with ASan reserves terabytes of address space for its
#   shadow memory: under ulimit -v it cannot start
#
VMEM_LIMIT="ulimit -v 4000000;"
if grep -aq "__asan_init" "$AGENT22"; then
    VMEM_LIMIT=""
    echo "an agent22 built with ASan: no ulimit -v"
fi

#
#   Sandbox
#
S=/yuneta/store/fake-systemctl
PIDFILE=/yuneta/realms/agent/yuneta_agent.pid
LOCK=/yuneta/agent/build-package/lock
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$AGENT22" "$WORK/yuneta_agent22"
cp "$AGENT" "$WORK/yuneta_agent"
cp "$CC_PY" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"
#   The link's url is tcps://<machine>.<node_owner>.<__output_url__>
MACHINE=$(uname -m | tr _ -)
printf '127.0.0.1 localhost\n127.0.0.1 %s.sandbox.cc.test\n' "$MACHINE" > "$WORK/hosts"
printf '#!/bin/sh\nif [ "$1" = "-n" ]; then\n    shift\nfi\nexec "$@"\n' > "$WORK/sudo"
cat > "$WORK/systemctl" <<'EOF'
#!/bin/sh
S=/yuneta/store/fake-systemctl
case "$1" in
    show)
        if [ -f "$S/mainpid" ]; then
            cat "$S/mainpid"
        else
            echo 0
        fi
        ;;
    restart)
        echo "$*" >> "$S/calls"
        if [ -f "$S/restart-rc" ]; then
            exit "$(cat "$S/restart-rc")"
        fi
        exit 0
        ;;
    *)
        echo "unexpected: $*" >> "$S/calls"
        exit 1
        ;;
esac
EOF
chmod 0755 "$WORK/sudo" "$WORK/systemctl"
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
cat > "$WORK/yuneta_agent22.json" <<'EOF'
{
    "global": {
        "controlcenter.__json_config_variables__": {
            "__output_url__": "cc.test:19899"
        },
        "authz.master": true,
        "authz.authz_service": "agent",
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
        ],
        "authz.initial_load": {
            "roles": [
                {
                    "id": "root",
                    "disabled": false,
                    "description": "Super-Owner of system",
                    "realm_id": "*",
                    "parent_role_id": "",
                    "service": "*",
                    "permission": "*"
                },
                {
                    "id": "agent22-install-package",
                    "disabled": false,
                    "description": "install-package of agent22, nothing else",
                    "realm_id": "*",
                    "parent_role_id": "",
                    "service": "agent22",
                    "permission": "install-package"
                },
                {
                    "id": "agent22-restart-agent",
                    "disabled": false,
                    "description": "restart-agent of agent22, nothing else: the main agent restarts with the binary on disk",
                    "realm_id": "*",
                    "parent_role_id": "",
                    "service": "agent22",
                    "permission": "restart-agent"
                },
                {
                    "id": "agent22-set-leaf",
                    "disabled": false,
                    "description": "set-leaf of agent22, nothing else",
                    "realm_id": "*",
                    "parent_role_id": "",
                    "service": "agent22",
                    "permission": "set-leaf"
                }
            ],
            "users": [
                {
                    "id": "controlcenter",
                    "roles": [
                        "roles^root^users"
                    ]
                },
                {
                    "id": "deployer@sandbox.test",
                    "roles": [
                        "roles^agent22-install-package^users"
                    ]
                },
                {
                    "id": "restarter@sandbox.test",
                    "roles": [
                        "roles^agent22-restart-agent^users"
                    ]
                },
                {
                    "id": "leafer@sandbox.test",
                    "roles": [
                        "roles^agent22-set-leaf^users"
                    ]
                }
            ]
        }
    },
    "environment": {
        "node_owner": "sandbox"
    }
}
EOF
sed -i -e "s|__AS_X__|$AS_X|" -e "s|__AS_Y__|$AS_Y|" "$WORK/yuneta_agent22.json"

#
#   The json files of the main agent that set-leaf meets: plain json with a
#   user linked, json with a comment of the loader, and one that writes
#   authz.initial_load in another case
#
cat > "$WORK/leaf-main.json" <<'LEAF_EOF'
{
    "global": {
        "authz.master": true,
        "Authz.initial_load": {
            "users": [
                {"id": "viewer@sandbox.test", "roles": ["roles^agent-read^users"]},
                {
                    "id": "deployer@sandbox.test",
                    "description": "kept",
                    "roles": ["roles^agent22-set-leaf^users", "roles^agent-deploy^users"]
                }
            ]
        }
    },
    "environment": {
        "node_owner": "none"
    }
}
LEAF_EOF
printf '{\n    "global": { #^^ a comment of the loader\n    }\n}\n' > "$WORK/leaf-bad.json"
printf '{"global": {"authz.initial_load": {"users": []}}}\n' > "$WORK/leaf-lower.json"

#
#   The lines of the control center: each command is named by a number
#   after `#`, which the agent ignores, so that two lines that send the same
#   command can be told apart in its output
#
timeout 140 unshare -rmn --pid --fork --mount-proc bash -c "
    ip link set lo up || exit 1
    mount -t tmpfs none /yuneta || exit 1
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    mount --bind '$WORK/hosts' /etc/hosts || exit 1
    mount --bind '$WORK/sudo' /usr/bin/sudo || exit 1
    mount --bind '$WORK/systemctl' /usr/bin/systemctl || exit 1
    mkdir -p /yuneta/agent/certs /yuneta/agent/build-package /yuneta/realms/agent /yuneta/store $S /yuneta/bin
    cp '$WORK/cc.crt' /yuneta/agent/certs/controlcenter.crt
    cp '$WORK/agent.crt' /yuneta/agent/certs/yuneta_agent.crt
    cp '$WORK/agent.key' /yuneta/agent/certs/yuneta_agent.key
    cp '$WORK/yuneta_agent22' /yuneta/agent/yuneta_agent22
    cp '$WORK/yuneta_agent' /yuneta/agent/yuneta_agent
    cp '$WORK/yuneta_agent22.json' /yuneta/agent/yuneta_agent22.json
    cd /yuneta/agent
    ulimit -c 0
    python3 -I '$WORK/control_center.py' '$WORK/cc.crt' '$WORK/cc.key' 19899 \
        'help' \
        'SH echo 1 > $S/mainpid' \
        'DATA restart-agent #1' \
        'SH echo 0 > $S/mainpid' \
        'DATA restart-agent #2' \
        'SH echo 1 > $PIDFILE' \
        'DATA restart-agent #3' \
        'SH bash -c \"exec -a yuneta_agent sleep 60\" >/dev/null 2>&1 & echo \$! > $PIDFILE' \
        'DATA restart-agent #4' \
        'SH kill \$(cat $PIDFILE); rm -f $PIDFILE' \
        'SH echo 1 > $S/mainpid' \
        'SH flock $LOCK sleep 5 >/dev/null 2>&1 & sleep 0.5' \
        'DATA restart-agent #5' \
        'SH sleep 3' \
        'DATA restart-agent #6' \
        'SH mv /yuneta/agent/yuneta_agent /yuneta/agent/yuneta_agent.real; cp /yuneta/agent/yuneta_agent22 /yuneta/agent/yuneta_agent' \
        'DATA restart-agent #7' \
        'SH rm -f /yuneta/agent/yuneta_agent' \
        'DATA restart-agent #8' \
        'SH mv /yuneta/agent/yuneta_agent.real /yuneta/agent/yuneta_agent; echo 1 > $S/restart-rc' \
        'DATA restart-agent #9' \
        'SH rm -f $S/restart-rc' \
        'ASSERTION_KEY $WORK/as.key' \
        'DATA AS deployer@sandbox.test restart-agent #10' \
        'DATA AS restarter@sandbox.test restart-agent #11' \
        'DATA AS deployer@sandbox.test set-leaf command_authz=true' \
        'SH cp $WORK/leaf-main.json /yuneta/agent/yuneta_agent.json' \
        'DATA AS leafer@sandbox.test set-leaf command_authz=true users=[{\"id\":\"deployer@sandbox.test\",\"roles\":[\"roles^agent-deploy^users\",\"roles^agent-read^users\"]},{\"id\":\"new@sandbox.test\",\"roles\":[\"roles^agent-read^users\",\"roles^agent-deploy-configs^users\"]}]' \
        'SH cp /yuneta/agent/yuneta_agent.json $WORK/leaf-after.json; cp /yuneta/agent/yuneta_agent.json.pre-set-leaf $WORK/leaf-backup.json' \
        'DATA AS leafer@sandbox.test set-leaf command_authz=true users=[{\"id\":\"x@sandbox.test\",\"roles\":[\"roles^root^users\"]}]' \
        'DATA AS leafer@sandbox.test set-leaf command_authz=true users=[{\"id\":\"w@sandbox.test\",\"roles\":[\"roles^agent-console^users\"]}]' \
        'DATA AS leafer@sandbox.test set-leaf command_authz=true users=[{\"id\":\"deployer@sandbox.test\",\"roles\":[\"roles^agent-read^users\"],\"credentials\":[]}]' \
        'DATA AS leafer@sandbox.test set-leaf command_authz=true roles=[{\"id\":\"root\",\"service\":\"agent\",\"permission\":\"command-yuno\",\"parameters\":{\"command\":[\"help\"]}}] users=[{\"id\":\"y@sandbox.test\",\"roles\":[\"roles^root^users\"]}]' \
        'DATA AS leafer@sandbox.test set-leaf command_authz=true roles=[{\"id\":\"leaf-test\",\"service\":\"agent\",\"permission\":\"command-yuno\",\"parameters\":{\"command\":[\"help\"]}}] users=[{\"id\":\"z@sandbox.test\",\"roles\":[\"roles^leaf-test^users\"]}]' \
        'SH cp $WORK/leaf-bad.json /yuneta/agent/yuneta_agent.json' \
        'DATA AS leafer@sandbox.test set-leaf command_authz=false' \
        'SH cp $WORK/leaf-lower.json /yuneta/agent/yuneta_agent.json' \
        'DATA AS leafer@sandbox.test set-leaf command_authz=0' \
        'SH cp $S/calls $WORK/calls' \
        'help' > '$WORK/cc.out' 2>&1 &
    CC=\$!
    sleep 0.5
    ($VMEM_LIMIT exec ./yuneta_agent22 --config-file=/yuneta/agent/yuneta_agent22.json) > '$WORK/agent.log' 2>&1 &
    APID=\$!
    wait \$CC
    echo \"control center exit code \$?\" >> '$WORK/cc.out'
    kill -INT \$APID 2>/dev/null
    for i in \$(seq 1 150); do
        kill -0 \$APID 2>/dev/null || break
        sleep 0.1
    done
    if kill -0 \$APID 2>/dev/null; then
        echo 'the agent did not end in 15 s' >> '$WORK/cc.out'
        kill -9 \$APID
    fi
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
comment_of() {
    grep -F "COMMENT '$1': " "$WORK/cc.out" | head -1
}
data_of() {
    grep -F "DATA '$1': " "$WORK/cc.out" | head -1 | sed "s/^DATA '[^']*': //"
}
refused() {     # line, reason
    [ "$(result_of "$1")" = "-1" ] && data_of "$1" | grep -qF "\"reason\": \"$2\"" ||
        fail "'$1' was not refused with reason '$2'"
}
queued() {      # line, was_running (true|false)
    [ "$(result_of "$1")" = "0" ] &&
        data_of "$1" | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
assert d == {"unit": "yuneta_agent.service", "version": sys.argv[1], "was_running": sys.argv[2] == "true"}, d
' "$VERSION" "$2" || fail "'$1' did not queue the restart with was_running $2"
}

grep -q "^control center exit code 0$" "$WORK/cc.out" || fail "the link to the control center did not live through the lines"
#   1. help (its comment takes several lines of the output)
grep -q "^- restart-agent  " "$WORK/cc.out" || fail "help does not list restart-agent"
#   2. the unit runs it
queued "restart-agent #1" true
#   3. nothing runs it; the pid file names another process
queued "restart-agent #2" false
queued "restart-agent #3" false
#   4. outside its unit
refused "restart-agent #4" "outside-unit"
#   5. the lock of build-package
refused "restart-agent #5" "busy"
queued "restart-agent #6" true
#   6. the binary on disk is not a main agent
refused "restart-agent #7" "not-agent"
refused "restart-agent #8" "not-agent"
#   7. systemctl fails
refused "restart-agent #9" "restart-failed"
#   8. the permission
refused "AS deployer@sandbox.test restart-agent #10" "no-permission"
queued "AS restarter@sandbox.test restart-agent #11" true
#   9. set-leaf (7.34.40+): the permission, then the gate and the users
#      written in the json of the main agent with a copy of the old one
#      (7.34.41+: the roles of a user that the json has are added to its own),
#      and the restart queued. A json with a comment, and one that writes
#      authz.initial_load in another case, are refused and not touched.
refused "AS deployer@sandbox.test set-leaf command_authz=true" "no-permission"
LEAF='AS leafer@sandbox.test set-leaf command_authz=true users=[{"id":"deployer@sandbox.test","roles":["roles^agent-deploy^users","roles^agent-read^users"]},{"id":"new@sandbox.test","roles":["roles^agent-read^users","roles^agent-deploy-configs^users"]}]'
[ "$(result_of "$LEAF")" = "0" ] || fail "set-leaf command_authz=true was not done: $(comment_of "$LEAF")"
python3 -I - "$WORK/leaf-after.json" "$WORK/leaf-backup.json" "$WORK/leaf-main.json" <<'PY' || fail "set-leaf did not write the gate and the users, or kept no copy"
import json, sys
after = json.load(open(sys.argv[1]))
assert after["yuno"]["enable_command_authz"] is True, after
users = after["global"]["Authz.initial_load"]["users"]
assert [u["id"] for u in users] == ["viewer@sandbox.test", "deployer@sandbox.test", "new@sandbox.test"], users
#   7.34.41+: a user that the json has keeps its links and its keys, and gets
#   the roles given that it has not
assert users[1]["roles"] == [
    "roles^agent22-set-leaf^users", "roles^agent-deploy^users", "roles^agent-read^users"
], users[1]
assert users[1]["description"] == "kept", users[1]
assert users[2]["roles"] == ["roles^agent-read^users", "roles^agent-deploy-configs^users"], users[2]
assert after["global"]["authz.master"] is True and after["environment"]["node_owner"] == "none", after
assert json.load(open(sys.argv[2])) == json.load(open(sys.argv[3]))
PY
refused 'AS leafer@sandbox.test set-leaf command_authz=true users=[{"id":"x@sandbox.test","roles":["roles^root^users"]}]' "bad-seeds"
#   a console is a shell of the node: its role is not one that a leaf takes
refused 'AS leafer@sandbox.test set-leaf command_authz=true users=[{"id":"w@sandbox.test","roles":["roles^agent-console^users"]}]' "bad-seeds"
refused 'AS leafer@sandbox.test set-leaf command_authz=true users=[{"id":"deployer@sandbox.test","roles":["roles^agent-read^users"],"credentials":[]}]' "bad-seeds"
refused 'AS leafer@sandbox.test set-leaf command_authz=true roles=[{"id":"root","service":"agent","permission":"command-yuno","parameters":{"command":["help"]}}] users=[{"id":"y@sandbox.test","roles":["roles^root^users"]}]' "bad-seeds"
[ "$(result_of 'AS leafer@sandbox.test set-leaf command_authz=true roles=[{"id":"leaf-test","service":"agent","permission":"command-yuno","parameters":{"command":["help"]}}] users=[{"id":"z@sandbox.test","roles":["roles^leaf-test^users"]}]')" = "0" ] || fail "set-leaf with a leaf- role and a user linked to it was not done"
refused "AS leafer@sandbox.test set-leaf command_authz=false" "bad-json"
refused "AS leafer@sandbox.test set-leaf command_authz=0" "initial-load-case"
#   The restarts that reached systemctl: #1, #2, #3, #6, #9 (failed), #11,
#   and the two of set-leaf
n=$(grep -cxF "restart --no-block yuneta_agent.service" "$WORK/calls" 2>/dev/null)
[ "$n" = "8" ] || fail "$n restarts of yuneta_agent.service reached systemctl, expected 8"
grep -v -xF "restart --no-block yuneta_agent.service" "$WORK/calls" 2>/dev/null | grep -q . &&
    fail "systemctl got something else: $(grep -v -xF "restart --no-block yuneta_agent.service" "$WORK/calls")"
#   9. the end, and the log
grep -q "^LINE 'help': \[\[\"EV_MT_COMMAND_ANSWER\", 0, null\]\]$" "$WORK/cc.out" || fail "the help at the end was not answered"
grep -q "^agent exit code 0$" "$WORK/cc.out" || fail "the agent did not end in order (it died?)"
grep -aq "system memory not free" "$WORK/agent.log" && fail "the agent ended with memory not free"
expect_count() {
    local n
    n=$(grep -ac "$1" "$WORK/agent.log")
    if [ "$n" != "$2" ]; then
        fail "$n x \"$1\" in the log of agent22, expected $2"
    fi
}
expect_count '"main agent: restart queued"' 3
expect_count '"main agent: start queued"' 2
expect_count '"sudo -n systemctl restart FAILED"' 1
if [ $failed -ne 0 ]; then
    echo "---- agent22 log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    exit 1
fi
echo "TEST PASSED: restart-agent restarts the unit of the main agent, starts it when it does not run, and refuses each case it must"
exit 0
