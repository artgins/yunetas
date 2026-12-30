#!/bin/bash
#
#   Run the real yuneta_agent22 in a sandbox, linked to the control center
#   of c_agent22_write_tty (control_center.py), and send it the commands of
#   the store of packages: upload-package, list-stored-packages and
#   install-stored-package.
#
#   The sandbox is the one of c_agent22_install_package (a tmpfs on
#   /yuneta, so a node of packages, and on /var/lib; the real root program
#   on /usr/libexec/yuneta; stubs on sudo, systemd-run, systemctl and
#   journalctl), plus stubs of the package tools that agent22 asks for
#   versions: dpkg-deb and dpkg-query (or rpm, on a node of .rpm). A
#   package of the test is a small file whose first line is "Version: <v>",
#   and /yuneta/installed-version holds the version that the stubs say is
#   installed.
#
#   What it pins:
#     1. The store is empty at first. A package uploaded in chunks (PUSH,
#        one request at a time) is stored with its .sha256, and no upload
#        file is left. The same package again is already_stored, in one
#        request.
#     2. After an upload the store keeps the package uploaded and the one
#        of the version installed, and removes the others: with 7.34.18
#        installed, 7.34.19 then 7.34.20 uploaded, 7.34.19 is removed.
#        list-stored-packages gives both left, newest first, with their
#        versions and which one is installed, also when both are of the
#        same second.
#     3. The refusals of upload-package, each with its reason: bad-file,
#        bad-size, bad-sha256, no-upload, bad-offset (with the offset
#        expected), other-upload, bad-chunk (not base64, and more bytes
#        than are left), sha256-mismatch (the upload is dropped).
#     4. The permissions: upload-package and list-stored-packages need
#        upload-packages; install-stored-package needs install-package.
#     5. install-stored-package refuses another sha256 than the one of the
#        store (sha256-mismatch), a package not in the store (not-stored)
#        and a path (bad-file). With the right ones it writes only `file`
#        and `sha256` for the root program, which starts the unit with the
#        file in its state and no url. An install-package after it leaves
#        only the url. On a node that builds from source it is refused
#        (source-node), and upload-package still works there.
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
PROGRAM="$HERE/../../../packages/templates/install-package"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent22 binary at '$AGENT' (built by yunetas build)"
[ -f "$CC_PY" ] || skip "no control center at '$CC_PY'"
[ -x "$PROGRAM" ] || skip "no install-package program at '$PROGRAM'"
command -v openssl >/dev/null || skip "no 'openssl' command to make the certificates"
command -v ip >/dev/null || skip "no 'ip' command to bring up the loopback of the sandbox"
command -v runuser >/dev/null || skip "no 'runuser': the program refuses an install from the store without it"
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"
for f in /usr/bin/sudo /usr/bin/systemd-run /usr/bin/systemctl /usr/bin/journalctl; do
    [ -e "$f" ] || skip "no $f to put a stub on"
done
if command -v apt-get >/dev/null && [ -e /usr/bin/dpkg-deb ] && [ -e /usr/bin/dpkg-query ]; then
    FORMAT="deb"
elif command -v dnf >/dev/null && [ -e /usr/bin/rpm ]; then
    FORMAT="rpm"
else
    skip "neither apt-get + dpkg-deb + dpkg-query nor dnf + rpm"
fi
pkg_name() {    # version
    if [ "$FORMAT" = "deb" ]; then
        echo "yuneta-agent-$1-amd64.deb"
    else
        echo "yuneta-agent-$1.x86_64.rpm"
    fi
}

#
#   An agent built with ASan reserves terabytes of address space for its
#   shadow memory: under ulimit -v it cannot start, and the test would blame
#   the agent
#
export VMEM_LIMIT="ulimit -v 4000000"
if grep -aq "__asan_init" "$AGENT"; then
    VMEM_LIMIT=":"
    echo "an agent built with ASan: no ulimit -v"
fi

#
#   Sandbox
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$AGENT" "$WORK/yuneta_agent22"
cp "$CC_PY" "$WORK/"
cp "$PROGRAM" "$WORK/install-package"
mkdir -p "$WORK/libexec"
cp "$PROGRAM" "$WORK/libexec/install-package"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"
#   The link's url is tcps://<machine>.<node_owner>.<__output_url__>
MACHINE=$(uname -m | tr _ -)
printf '127.0.0.1 localhost\n127.0.0.1 %s.sandbox.cc.test\n' "$MACHINE" > "$WORK/hosts"
printf '#!/bin/sh\nif [ "$1" = "-n" ]; then\n    shift\nfi\nexec "$@"\n' > "$WORK/sudo"
printf '#!/bin/sh\necho "$*" >> /yuneta/systemd-run.log\n' > "$WORK/systemd-run"
printf '#!/bin/sh\nexit 0\n' > "$WORK/systemctl"
printf '#!/bin/sh\necho "journalctl $*"\n' > "$WORK/journalctl"
cat > "$WORK/dpkg-deb" <<'EOF'
#!/bin/sh
if [ "$1" = "-f" ] && [ "$3" = "Version" ]; then
    sed -n 's/^Version: //p' "$2" | head -n 1
    exit 0
fi
exit 2
EOF
cat > "$WORK/dpkg-query" <<'EOF'
#!/bin/sh
if [ -f /yuneta/installed-version ]; then
    printf 'install ok installed|%s\n' "$(cat /yuneta/installed-version)"
    exit 0
fi
exit 1
EOF
cat > "$WORK/rpm" <<'EOF'
#!/bin/sh
case "$1" in
    -qp)
        sed -n 's/^Version: //p' "$4" | head -n 1
        exit 0
        ;;
    -q)
        if [ ! -f /yuneta/installed-version ]; then
            exit 1
        fi
        if [ "$2" != "--quiet" ]; then
            cat /yuneta/installed-version
        fi
        exit 0
        ;;
esac
exit 2
EOF
chmod 0755 "$WORK/sudo" "$WORK/systemd-run" "$WORK/systemctl" "$WORK/journalctl" \
    "$WORK/dpkg-deb" "$WORK/dpkg-query" "$WORK/rpm"
if [ "$FORMAT" = "deb" ]; then
    TOOL_STUBS="dpkg-deb dpkg-query"
else
    TOOL_STUBS="rpm"
fi

#   The packages: a first line with the version, then 5000 bytes
for v in 7.34.18-1 7.34.19-1 7.34.20-1; do
    {
        printf 'Version: %s\n' "$v"
        head -c 5000 /dev/zero | tr '\0' 'x'
    } > "$WORK/$(pkg_name "$v")"
done
P18=$(pkg_name 7.34.18-1)
P19=$(pkg_name 7.34.19-1)
P20=$(pkg_name 7.34.20-1)
PX=$(pkg_name 9.9.9-1)
PY=$(pkg_name 9.9.8-1)
SHA18=$(sha256sum "$WORK/$P18" | cut -c1-64)
SHA19=$(sha256sum "$WORK/$P19" | cut -c1-64)
SHA20=$(sha256sum "$WORK/$P20" | cut -c1-64)
SHA_ABCDEF=$(printf 'abcdef' | sha256sum | cut -c1-64)
SHA_ZERO=$(head -c 64 /dev/zero | tr '\0' '0')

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
                    "id": "agent22-upload-packages",
                    "disabled": false,
                    "description": "upload-package and list-stored-packages of agent22, nothing else",
                    "realm_id": "*",
                    "parent_role_id": "",
                    "service": "agent22",
                    "permission": "upload-packages"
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
                    "id": "installer@sandbox.test",
                    "roles": [
                        "roles^agent22-install-package^users"
                    ]
                },
                {
                    "id": "uploader@sandbox.test",
                    "roles": [
                        "roles^agent22-upload-packages^users"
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

kw() {    # file size sha256 offset content64: the json of a chunk
    printf '{"file": "%s", "size": %s, "sha256": "%s", "offset": %s, "content64": "%s"}' "$@"
}
L_BAD_FILE="DATA KW upload-package -- $(kw "../$PX" 3 "$SHA_ZERO" 0 YWJj)"
L_BAD_SIZE="DATA KW upload-package -- $(kw "$PX" 0 "$SHA_ZERO" 0 YWJj)"
L_BAD_SHA="DATA KW upload-package -- $(kw "$PX" 3 xyz 0 YWJj)"
L_NO_UPLOAD="DATA KW upload-package -- $(kw "$PX" 6 "$SHA_ABCDEF" 3 ZGVm)"
L_START="DATA KW upload-package -- $(kw "$PX" 6 "$SHA_ABCDEF" 0 YWJj)"
L_BAD_OFFSET="DATA KW upload-package -- $(kw "$PX" 6 "$SHA_ABCDEF" 1 ZGVm)"
L_OTHER="DATA KW upload-package -- $(kw "$PY" 6 "$SHA_ABCDEF" 3 ZGVm)"
L_NOT_B64="DATA KW upload-package -- $(kw "$PX" 6 "$SHA_ABCDEF" 3 '%%%%')"
L_TOO_MANY="DATA KW upload-package -- $(kw "$PX" 6 "$SHA_ABCDEF" 3 ZGVmZw==)"
L_MISMATCH="DATA KW upload-package -- $(kw "$PX" 3 "$SHA_ZERO" 0 YWJj)"
L_ORDER_1='DATA KW list-stored-packages -- {"order": 1}'
L_ORDER_2='DATA KW list-stored-packages -- {"order": 2}'
L_INSTALL="AS installer@sandbox.test install-stored-package file=$P20 sha256=$SHA20"
L_SOURCE="install-stored-package file=$P20 sha256=$SHA20"
L_URL="install-package url=https://example.com/$P20 sha256=$SHA20"

LINES=(
    "ASSERTION_KEY $WORK/as.key"
    "DATA list-stored-packages"
    "PUSH $WORK/$P18 $P18 2048"
    "SH ls -A /yuneta/agent/packages | sed 's/^/STORE1 /'"
    "SH sed 's/^/SHA1 /' /yuneta/agent/packages/$P18.sha256"
    "PUSH $WORK/$P18 $P18 1000"
    "SH echo 7.34.18-1 > /yuneta/installed-version"
    "PUSH $WORK/$P19 $P19 4096"
    "PUSH $WORK/$P20 $P20 100000"
    "SH ls -A /yuneta/agent/packages | sed 's/^/STORE2 /'"
    "DATA AS uploader@sandbox.test list-stored-packages"
    "SH cd /yuneta/agent/packages && touch -d @1700000000.1 $P18 && touch -d @1700000000.9 $P20"
    "$L_ORDER_1"
    "SH cd /yuneta/agent/packages && touch -d @1700000000.9 $P18 && touch -d @1700000000.1 $P20"
    "$L_ORDER_2"
    "$L_BAD_FILE"
    "$L_BAD_SIZE"
    "$L_BAD_SHA"
    "$L_NO_UPLOAD"
    "$L_START"
    "$L_BAD_OFFSET"
    "$L_OTHER"
    "$L_NOT_B64"
    "$L_TOO_MANY"
    "$L_MISMATCH"
    "SH ls -A /yuneta/agent/packages | sed 's/^/STORE3 /'"
    "AS installer@sandbox.test list-stored-packages"
    "AS installer@sandbox.test upload-package file=$P18 size=1 sha256=$SHA18 content64=YQ=="
    "AS uploader@sandbox.test install-stored-package file=$P20 sha256=$SHA20"
    "DATA install-stored-package file=$P20 sha256=$SHA18"
    "DATA install-stored-package file=$P19 sha256=$SHA19"
    "DATA install-stored-package file=../$P20 sha256=$SHA20"
    "$L_INSTALL"
    "SH ls -A /yuneta/agent/install-package | sed 's/^/DATA FILE /'"
    "SH sed 's/^/STATE FILE /' /var/lib/yuneta/install-package/file"
    "SH ls -A /var/lib/yuneta/install-package | sed 's/^/STATE ENTRY /'"
    "SH sed 's/^/UNIT ARGS /' /yuneta/systemd-run.log"
    "$L_URL"
    "SH ls -A /yuneta/agent/install-package | sed 's/^/DATA2 FILE /'"
    "SH mkdir -p /yuneta/development/yunetas/kernel /yuneta/development/yunetas/.git"
    "DATA $L_SOURCE"
    "PUSH $WORK/$P20 $P20 100000"
    "help"
)

cat > "$WORK/inner.sh" <<'EOF'
#   Run inside the namespaces: $WORK, $TOOL_STUBS and $VMEM_LIMIT come in the
#   environment, the lines of the control center as arguments
ip link set lo up || exit 1
mount -t tmpfs none /yuneta || exit 1
mount -t tmpfs none /var/lib || exit 1
mount --bind "$WORK/passwd" /etc/passwd || exit 1
mount --bind "$WORK/group" /etc/group || exit 1
mount --bind "$WORK/hosts" /etc/hosts || exit 1
if [ -d /usr/libexec/yuneta ]; then
    mount --bind "$WORK/libexec" /usr/libexec/yuneta || exit 1
else
    mount -t tmpfs none /usr/libexec || exit 1
    mkdir -p /usr/libexec/yuneta || exit 1
    mount --bind "$WORK/libexec" /usr/libexec/yuneta || exit 1
fi
for f in sudo systemd-run systemctl journalctl $TOOL_STUBS; do
    mount --bind "$WORK/$f" "/usr/bin/$f" || exit 1
done
mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store /yuneta/bin
cp "$WORK/cc.crt" /yuneta/agent/certs/controlcenter.crt
cp "$WORK/agent.crt" /yuneta/agent/certs/yuneta_agent.crt
cp "$WORK/agent.key" /yuneta/agent/certs/yuneta_agent.key
cp "$WORK/yuneta_agent22" /yuneta/agent/yuneta_agent22
cp "$WORK/yuneta_agent22.json" /yuneta/agent/yuneta_agent22.json
cd /yuneta/agent || exit 1
ulimit -c 0
python3 -I "$WORK/control_center.py" "$WORK/cc.crt" "$WORK/cc.key" 19899 "$@" > "$WORK/cc.out" 2>&1 &
CC=$!
sleep 0.5
($VMEM_LIMIT; exec ./yuneta_agent22 --config-file=/yuneta/agent/yuneta_agent22.json) > "$WORK/agent.log" 2>&1 &
APID=$!
wait $CC
echo "control center exit code $?" >> "$WORK/cc.out"
kill -INT $APID 2>/dev/null
for i in $(seq 1 150); do
    kill -0 $APID 2>/dev/null || break
    sleep 0.1
done
if kill -0 $APID 2>/dev/null; then
    echo 'the agent did not end in 15 s' >> "$WORK/cc.out"
    kill -9 $APID
fi
wait $APID
echo "agent exit code $?" >> "$WORK/cc.out"
EOF

WORK="$WORK" TOOL_STUBS="$TOOL_STUBS" timeout 120 unshare -rmn --pid --fork --mount-proc \
    bash "$WORK/inner.sh" "${LINES[@]}"

#
#   Check
#
cat "$WORK/cc.out" 2>/dev/null
failed=0
fail() {
    echo "TEST FAILED: $1"
    failed=1
}
result_of() {   # the result of the answer to a line: 0, -1, or nothing
    grep -F "LINE '${1#DATA }': " "$WORK/cc.out" | head -1 |
        sed -n 's/.*"EV_MT_COMMAND_ANSWER", \(-\{0,1\}[0-9]*\),.*/\1/p'
}
comment_of() {
    grep -F "COMMENT '${1#DATA }': " "$WORK/cc.out" | head -1
}
data_of() {
    grep -F "DATA '${1#DATA }': " "$WORK/cc.out" | head -1 | sed "s/^DATA '[^']*': //"
}
reason_of() {
    data_of "$1" | python3 -I -c 'import json, sys; print((json.load(sys.stdin) or {}).get("reason"))'
}
refused() {     # line, the reason
    [ "$(result_of "$1")" = "-1" ] && [ "$(reason_of "$1")" = "$2" ] ||
        fail "'$1' was not refused with the reason $2"
}
denied() {      # line, the permission
    [ "$(result_of "$1")" = "-1" ] && comment_of "$1" | grep -qF -- "No permission to '$2'" ||
        fail "'$1' was not refused for the permission $2"
}

grep -q "^control center exit code 0$" "$WORK/cc.out" || fail "the link to the control center did not live through the lines"

#   1. an upload, then the same again
[ "$(data_of "DATA list-stored-packages")" = "[]" ] || fail "the store is not empty at first"
grep -qx "PUSH $P18: 3 chunks, 5019 bytes, complete true, already_stored false, removed \[\]" "$WORK/cc.out" ||
    fail "the upload of $P18 in 3 chunks did not store it"
[ "$(grep -c '^STORE1 ' "$WORK/cc.out")" = "2" ] && grep -qx "STORE1 $P18" "$WORK/cc.out" &&
    grep -qx "STORE1 $P18.sha256" "$WORK/cc.out" ||
    fail "the store does not hold just the package and its .sha256 (an upload file left?)"
grep -qx "SHA1 $SHA18  $P18" "$WORK/cc.out" || fail "the .sha256 is not the line of sha256sum"
grep -qx "PUSH $P18: 1 chunks, 5019 bytes, complete true, already_stored true, removed \[\]" "$WORK/cc.out" ||
    fail "the same package again was not already_stored in one request"

#   2. the store keeps the one uploaded and the one installed
grep -qx "PUSH $P19: 2 chunks, 5019 bytes, complete true, already_stored false, removed \[\]" "$WORK/cc.out" ||
    fail "the upload of $P19 removed something, or did not store it"
grep -qx "PUSH $P20: 1 chunks, 5019 bytes, complete true, already_stored false, removed \[\"$P19\"\]" "$WORK/cc.out" ||
    fail "the upload of $P20 did not remove $P19 (neither uploaded nor installed)"
[ "$(grep -c '^STORE2 ' "$WORK/cc.out")" = "4" ] && ! grep -q "^STORE2 $P19" "$WORK/cc.out" ||
    fail "the store does not hold $P18 and $P20 with their .sha256"
L_LIST="DATA AS uploader@sandbox.test list-stored-packages"
[ "$(result_of "$L_LIST")" = "0" ] || fail "list-stored-packages of an operator with upload-packages did not run"
[ "$(data_of "$L_LIST" | python3 -I -c '
import json, sys
print(" ".join("%s:%s:%s" % (p["file"], p["version"], p["installed"]) for p in json.load(sys.stdin)))
')" = "$P20:7.34.20-1:False $P18:7.34.18-1:True" ] ||
    fail "list-stored-packages does not give $P20 then $P18, with their versions and the one installed"

#   Two mtimes of one second, in both orders: one of the two is not the
#   order of the directory
files_of() {
    data_of "$1" | python3 -I -c 'import json, sys; print(" ".join(p["file"] for p in json.load(sys.stdin)))'
}
[ "$(files_of "$L_ORDER_1")" = "$P20 $P18" ] && [ "$(files_of "$L_ORDER_2")" = "$P18 $P20" ] ||
    fail "list-stored-packages does not give the newest first when the two are of the same second"

#   3. the refusals of upload-package
refused "$L_BAD_FILE" bad-file
refused "$L_BAD_SIZE" bad-size
refused "$L_BAD_SHA" bad-sha256
refused "$L_NO_UPLOAD" no-upload
[ "$(result_of "$L_START")" = "0" ] && data_of "$L_START" | grep -q '"received": 3, "complete": false' ||
    fail "the first chunk of an upload was not taken"
refused "$L_BAD_OFFSET" bad-offset
data_of "$L_BAD_OFFSET" | grep -q '"expected_offset": 3' || fail "bad-offset does not say the offset expected"
refused "$L_OTHER" other-upload
refused "$L_NOT_B64" bad-chunk
refused "$L_TOO_MANY" bad-chunk
refused "$L_MISMATCH" sha256-mismatch
[ "$(grep -c '^STORE3 ' "$WORK/cc.out")" = "4" ] || fail "a refused or dropped upload left a file in the store"

#   4. the permissions
denied "AS installer@sandbox.test list-stored-packages" upload-packages
denied "AS installer@sandbox.test upload-package file=$P18 size=1 sha256=$SHA18 content64=YQ==" upload-packages
denied "AS uploader@sandbox.test install-stored-package file=$P20 sha256=$SHA20" install-package

#   5. install-stored-package
refused "DATA install-stored-package file=$P20 sha256=$SHA18" sha256-mismatch
refused "DATA install-stored-package file=$P19 sha256=$SHA19" not-stored
refused "DATA install-stored-package file=../$P20 sha256=$SHA20" bad-file
[ "$(result_of "$L_INSTALL")" = "0" ] || fail "install-stored-package of an operator with install-package did not start"
comment_of "$L_INSTALL" | grep -qE "installing $P20 of the store in the unit yuneta-install-package-[0-9]{14}\. " ||
    fail "the answer does not name the package and the unit"
[ "$(grep -c '^DATA FILE ' "$WORK/cc.out")" = "2" ] && grep -qx "DATA FILE file" "$WORK/cc.out" &&
    grep -qx "DATA FILE sha256" "$WORK/cc.out" ||
    fail "agent22 must write only file and sha256 in /yuneta/agent/install-package"
grep -qx "STATE FILE $P20" "$WORK/cc.out" || fail "the root program did not take the file into its state"
[ "$(grep -c '^STATE ENTRY ' "$WORK/cc.out")" = "2" ] && ! grep -qx "STATE ENTRY url" "$WORK/cc.out" ||
    fail "the state of the root program is not just file and sha256"
grep -qE "^UNIT ARGS --unit=yuneta-install-package-[0-9]{14} .* /usr/libexec/yuneta/install-package run$" "$WORK/cc.out" ||
    fail "the unit does not run '/usr/libexec/yuneta/install-package run'"
[ "$(result_of "$L_URL")" = "0" ] || fail "install-package after install-stored-package did not start"
[ "$(grep -c '^DATA2 FILE ' "$WORK/cc.out")" = "2" ] && grep -qx "DATA2 FILE url" "$WORK/cc.out" ||
    fail "install-package did not leave just url and sha256 (the file of before is still there?)"
refused "DATA $L_SOURCE" source-node
grep -qx "PUSH $P20: 1 chunks, 5019 bytes, complete true, already_stored true, removed \[\]" "$WORK/cc.out" ||
    fail "upload-package on a node that builds from source did not answer already_stored"

grep -q "^LINE 'help': \[\[\"EV_MT_COMMAND_ANSWER\", 0, null\]\]$" "$WORK/cc.out" || fail "the help at the end was not answered"
grep -q "^agent exit code 0$" "$WORK/cc.out" || fail "the agent did not end in order (it died?)"
grep -aq "system memory not free" "$WORK/agent.log" && fail "the agent ended with memory not free"
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    exit 1
fi
echo "TEST PASSED: upload-package stores a package in chunks and keeps the one uploaded and the one installed, list-stored-packages lists them, each refusal has its reason, the permissions are upload-packages and install-package, and install-stored-package hands the root program the file of the store"
exit 0
