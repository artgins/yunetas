#!/bin/bash
#
#   Run the real yuneta_agent22 in a sandbox, linked to the control center
#   of c_agent22_write_tty (control_center.py), and send it
#   list-built-packages and read-built-package: the packages that `yunetas
#   package` made on a node that builds from source, which a deploy center
#   takes through the control center.
#
#   The sandbox is the one of c_agent22_write_tty (user, mount, network and
#   pid namespaces; a tmpfs on /yuneta that holds kernel/ and .git in
#   /yuneta/development/yunetas, so this node builds from source), plus an
#   os-release of its own (ID testos, VERSION_ID 1.0: the target is
#   testos-1.0) and packages in packages/deb/dist and packages/rpm/dist.
#
#   What it pins:
#     1. list-built-packages lists, newest first, the packages named after
#        the target of the node, each a regular file with the .sha256 that
#        names it: a .deb and a .rpm. It does not list the one the builder
#        made by hand (no target in its name, no .sha256), one of another
#        target, a link, one whose .sha256 names another file. Its comment
#        says that others are there.
#     2. FETCH takes a package of 9 MiB with read-built-package, chunk by
#        chunk, one request at a time, as a deploy center does: 2 chunks,
#        the biggest 8 MiB, and the bytes are the file's. Before it, 24
#        reads of 8 MiB at once, with the link not read for 3 s: one to
#        three are answered (what the sockets take), the rest are refused
#        busy while the link holds an answer, agent22 grows less than
#        120 MB, and the busy refusals are one WARNING.
#     3. A chunk from an offset gives those bytes; at the end, 0 bytes and
#        eof; past the end, a length over 8 MiB or of 0, a path, a link, a
#        name of the builder, of another target, a .sha256 that names
#        another file, or a file that is not there, are refused.
#     4. An operator whose role is agent22-install-package has no
#        permission to them; one whose role is agent22-read-built-packages
#        has.
#     5. With no kernel/ (a node that runs from a package), both are
#        refused.
#
#   Usage: run_test.sh <yuneta_agent22 binary>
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
CC_PY="$HERE/../c_agent22_write_tty/control_center.py"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent22 binary at '$AGENT' (built by yunetas build)"
[ -f "$CC_PY" ] || skip "no control center at '$CC_PY'"
command -v openssl >/dev/null || skip "no 'openssl' command to make the certificates"
command -v ip >/dev/null || skip "no 'ip' command to bring up the loopback of the sandbox"
command -v sha256sum >/dev/null || skip "no 'sha256sum' command"
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"
[ -e /etc/os-release ] || skip "no /etc/os-release to mount the one of the test on"

#
#   An agent22 built with ASan reserves terabytes of address space for its
#   shadow memory: under ulimit -v it cannot start
#
VMEM_LIMIT="ulimit -v 4000000;"
if grep -aq "__asan_init" "$AGENT"; then
    VMEM_LIMIT=""
    echo "an agent22 built with ASan: no ulimit -v"
fi

#
#   The packages
#
A="yuneta-agent-7.32.9-1-amd64-testos-1.0.deb"          # 9 MiB + 123 bytes, newest
B="yuneta-agent-7.32.8-1-amd64-testos-1.0.deb"          # 1000 bytes
R="yuneta-agent-7.32.9-1.el9.x86_64-testos-1.0.rpm"     # in packages/rpm/dist, oldest
PLAIN="yuneta-agent-7.32.9-1-amd64.deb"                 # the builder's name, no .sha256
OTHER="yuneta-agent-7.32.9-1-amd64-otheros-2.deb"       # another target, with its .sha256
LINK="yuneta-agent-7.32.7-1-amd64-testos-1.0.deb"       # a link to /etc/passwd, with a .sha256
WRONG="yuneta-agent-7.32.6-1-amd64-testos-1.0.deb"      # its .sha256 names another file
GONE="yuneta-agent-7.32.5-1-amd64-testos-1.0.deb"       # not there
SRC=/yuneta/development/yunetas
DEB=$SRC/packages/deb/dist
RPM=$SRC/packages/rpm/dist

#
#   Sandbox
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$AGENT" "$WORK/yuneta_agent22"
cp "$CC_PY" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"
printf 'NAME="Test OS"\nID=testos\nVERSION_ID="1.0"\nPRETTY_NAME="Test OS 1.0"\n' > "$WORK/os-release"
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
                    "id": "agent22-read-built-packages",
                    "disabled": false,
                    "description": "list-built-packages and read-built-package of agent22, nothing else",
                    "realm_id": "*",
                    "parent_role_id": "",
                    "service": "agent22",
                    "permission": "read-built-packages"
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
                    "id": "reader@sandbox.test",
                    "roles": [
                        "roles^agent22-read-built-packages^users"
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

timeout 120 unshare -rmn --pid --fork --mount-proc bash -c "
    ip link set lo up || exit 1
    mount -t tmpfs none /yuneta || exit 1
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    mount --bind '$WORK/hosts' /etc/hosts || exit 1
    mount --bind '$WORK/os-release' /etc/os-release || exit 1
    mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store /yuneta/bin
    mkdir -p $SRC/kernel $SRC/.git $DEB $RPM
    cd $DEB || exit 1
    head -c 9437307 /dev/urandom > $A
    seq 1 400 | head -c 1000 > $B
    head -c 3000 /dev/urandom > $PLAIN
    head -c 2000 /dev/urandom > $OTHER
    head -c 1500 /dev/urandom > $WRONG
    ln -s /etc/passwd $LINK
    for f in $A $B $OTHER; do
        sha256sum \$f > \$f.sha256
    done
    sha256sum /etc/passwd | sed 's| .*|  $LINK|' > $LINK.sha256
    sha256sum $WRONG | sed 's| .*|  $B|' > $WRONG.sha256
    touch -d '2026-12-01 10:00' $A
    touch -d '2026-11-30 10:00' $B
    cd $RPM || exit 1
    head -c 500 /dev/urandom > $R
    sha256sum $R > $R.sha256
    touch -d '2026-11-29 10:00' $R
    for f in $DEB/$A $DEB/$B $RPM/$R; do
        echo \"\$(basename \$f) \$(stat -c %s \$f) \$(sha256sum \$f | cut -d' ' -f1)\"
    done > '$WORK/expected.txt'
    cp '$WORK/cc.crt' /yuneta/agent/certs/controlcenter.crt
    cp '$WORK/agent.crt' /yuneta/agent/certs/yuneta_agent.crt
    cp '$WORK/agent.key' /yuneta/agent/certs/yuneta_agent.key
    cp '$WORK/yuneta_agent22' /yuneta/agent/yuneta_agent22
    cp '$WORK/yuneta_agent22.json' /yuneta/agent/yuneta_agent22.json
    cd /yuneta/agent
    ulimit -c 0
    python3 -I '$WORK/control_center.py' '$WORK/cc.crt' '$WORK/cc.key' 19899 \
        'DATA list-built-packages' \
        'READFLOOD 24 $A' \
        'FETCH $A $WORK/fetched' \
        'DATA read-built-package file=$B offset=10 length=20' \
        'DATA read-built-package file=$B offset=1000' \
        'read-built-package file=$B offset=1001' \
        'read-built-package file=$A length=8388609' \
        'read-built-package file=$A length=0' \
        'read-built-package file=../../../../../etc/passwd' \
        'read-built-package file=$DEB/$A' \
        'read-built-package file=$LINK' \
        'read-built-package file=$PLAIN' \
        'read-built-package file=$OTHER' \
        'read-built-package file=$WRONG' \
        'read-built-package file=$GONE' \
        'ASSERTION_KEY $WORK/as.key' \
        'AS deployer@sandbox.test list-built-packages' \
        'AS deployer@sandbox.test read-built-package file=$B' \
        'AS reader@sandbox.test list-built-packages' \
        'AS reader@sandbox.test read-built-package file=$B length=10' \
        'SH rm -rf $SRC/kernel' \
        'list-built-packages' \
        'read-built-package file=$B' \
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
refused() {     # line, a part of the comment
    [ "$(result_of "$1")" = "-1" ] && comment_of "$1" | grep -qF -- "$2" ||
        fail "'$1' was not refused with '$2'"
}

grep -q "^control center exit code 0$" "$WORK/cc.out" || fail "the link to the control center did not live through the lines"
grep -q "^CARD runtime_from source$" "$WORK/cc.out" || fail "the node of the sandbox does not build from source"
#   1. the list
[ "$(result_of list-built-packages)" = "0" ] || fail "list-built-packages did not answer 0"
comment_of list-built-packages | grep -qF "3 package(s) of testos-1.0 made by \`yunetas package\`, other yuneta-agent files not listed" ||
    fail "the comment of list-built-packages does not count 3 packages and the others"
data_of list-built-packages > "$WORK/list.json"
python3 -I - "$WORK/list.json" "$WORK/expected.txt" <<'PY' || fail "list-built-packages does not give the packages, newest first, with their size and sha256"
import json, sys
got = json.load(open(sys.argv[1]))
want = [line.split() for line in open(sys.argv[2])]
assert [p["file"] for p in got] == [w[0] for w in want], [p["file"] for p in got]
for p, w in zip(got, want):
    assert p["size"] == int(w[1]) and p["sha256"] == w[2] and p["mtime"] > 0, p
PY
#   2. many reads at once, the link not read: one goes, the rest are busy
FLOOD=$(grep "^READFLOOD $A: " "$WORK/cc.out" | head -1 | sed -n \
    's/^READFLOOD [^:]*: \([0-9]*\) answered, \([0-9]*\) busy, \([0-9]*\) other, agent22 from \(-\{0,1\}[0-9]*\) to \(-\{0,1\}[0-9]*\) MB (peak)$/\1 \2 \3 \4 \5/p')
read -r F_ANSWERED F_BUSY F_OTHER F_RSS0 F_PEAK <<< "$FLOOD"
if [ -z "$F_PEAK" ]; then
    fail "the 24 reads at once gave no READFLOOD line"
else
    if [ "$F_ANSWERED" -lt 1 ] || [ "$F_ANSWERED" -gt 3 ] || [ "$((F_ANSWERED + F_BUSY))" != "24" ] || [ "$F_OTHER" != "0" ]; then
        fail "24 reads at once: $F_ANSWERED answered, $F_BUSY busy, $F_OTHER other (1 to 3 answered, the rest busy)"
    fi
    if [ "$((F_PEAK - F_RSS0))" -ge 120 ]; then
        fail "agent22 grew $((F_PEAK - F_RSS0)) MB with 24 reads at once and its link not read"
    fi
fi
n=$(grep -ac "read-built-package refused (busy)" "$WORK/agent.log")
[ "$n" = "1" ] || fail "$n WARNINGs of read-built-package refused busy, expected 1 (once a window)"
#   2. the fetch
SHA_A=$(sed -n 1p "$WORK/expected.txt" | cut -d' ' -f3)
grep -qxF "FETCH $A: 2 chunks, 9437307 bytes, the biggest 8388608, sha256 $SHA_A" "$WORK/cc.out" ||
    fail "the package of 9 MiB was not taken in 2 chunks, the biggest 8 MiB"
[ "$(sha256sum "$WORK/fetched" 2>/dev/null | cut -d' ' -f1)" = "$SHA_A" ] ||
    fail "the bytes taken are not the package's"
#   3. a chunk, the end, the refusals
L="read-built-package file=$B offset=10 length=20"
WANT64=$(seq 1 400 | head -c 1000 | tail -c +11 | head -c 20 | base64 -w0)
data_of "$L" | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
assert d["content64"] == sys.argv[1] and d["offset"] == 10 and d["length"] == 20, d
assert d["size"] == 1000 and d["eof"] is False, d
' "$WANT64" || fail "a chunk from offset 10 does not give the bytes 10 to 29"
data_of "read-built-package file=$B offset=1000" | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
assert d["content64"] == "" and d["length"] == 0 and d["eof"] is True, d
' || fail "a read at the end does not give 0 bytes and eof"
refused "read-built-package file=$B offset=1001" "offset 1001 is past the end"
refused "read-built-package file=$A length=8388609" "length must be 1 to 8388608"
refused "read-built-package file=$A length=0" "length must be 1 to 8388608"
refused "read-built-package file=../../../../../etc/passwd" "not the name of a package"
refused "read-built-package file=$DEB/$A" "not the name of a package"
refused "read-built-package file=$LINK" "not a regular file"
refused "read-built-package file=$PLAIN" "not the name of a package"
refused "read-built-package file=$OTHER" "not the name of a package"
refused "read-built-package file=$WRONG" "its .sha256 is not the line of sha256sum that names it"
refused "read-built-package file=$GONE" "it is not in packages/<deb|rpm>/dist"
#   4. the permission
refused "AS deployer@sandbox.test list-built-packages" "No permission to 'read-built-packages'"
refused "AS deployer@sandbox.test read-built-package file=$B" "No permission to 'read-built-packages'"
[ "$(result_of "AS reader@sandbox.test list-built-packages")" = "0" ] ||
    fail "list-built-packages of an operator with agent22-read-built-packages did not run"
[ "$(result_of "AS reader@sandbox.test read-built-package file=$B length=10")" = "0" ] ||
    fail "read-built-package of an operator with agent22-read-built-packages did not run"
#   5. a node of packages
[ "$(grep -cF "COMMENT 'list-built-packages': " "$WORK/cc.out")" = "2" ] &&
    grep -F "COMMENT 'list-built-packages': " "$WORK/cc.out" | sed -n 2p | grep -qF "this node runs from a package" ||
    fail "list-built-packages on a node with no sources was not refused"
grep -F "COMMENT 'read-built-package file=$B': " "$WORK/cc.out" | tail -1 | grep -qF "this node runs from a package" ||
    fail "read-built-package on a node with no sources was not refused"

grep -q "^LINE 'help': \[\[\"EV_MT_COMMAND_ANSWER\", 0, null\]\]$" "$WORK/cc.out" || fail "the help at the end was not answered"
grep -q "^agent exit code 0$" "$WORK/cc.out" || fail "the agent did not end in order (it died?)"
grep -aq "system memory not free" "$WORK/agent.log" && fail "the agent ended with memory not free"
ne=$(grep -ac "ERROR" "$WORK/agent.log")
[ "$ne" = "0" ] || fail "the agent logged $ne ERROR(s)"
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    exit 1
fi
echo "TEST PASSED: list-built-packages lists the packages of the target of the node with their .sha256, newest first; read-built-package gives them chunk by chunk (8 MiB at most), refuses a read while the link holds an answer (busy), and refuses any other file; the permission is read-built-packages; a node of packages refuses both"
exit 0
