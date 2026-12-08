#!/bin/bash
#
#   Run the real yuneta_agent22 in a sandbox, linked to the control center
#   of c_agent22_write_tty (control_center.py), and send it list-directory
#   and read-file-chunk: the file browser of the console, over every
#   directory and file that the user of the agents can read (permission
#   read-files).
#
#   The sandbox is the one of c_agent22_write_tty (user, mount, network and
#   pid namespaces, a tmpfs on /yuneta), with a tree of files in
#   /yuneta/files: a text file, a file of 9 MiB, an empty one, a
#   subdirectory, a link to the text file, a broken link, a fifo, a name
#   with a space and a name that is not UTF-8.
#
#   What it pins:
#     1. list-directory gives the entries of one directory, sorted, with
#        their type, size, mode, owner and group, the target of a link and
#        what that is ("broken" when nothing), a name that is not UTF-8 with
#        '?' and name_not_utf8; its path is the realpath of the one asked.
#        A file, a relative path and a path that is not there are refused.
#     2. read-file-chunk gives the bytes of a regular file from an offset,
#        follows a link, gives 0 bytes and eof at the end of a file. A fifo,
#        a device, a directory, a broken link, an offset past the end and a
#        length of 0 are refused, and the fifo does not hold agent22. A path
#        with a space goes in the kw.
#     3. 24 reads of 8 MiB at once, the link not read for 3 s: one to three
#        are answered, the rest are refused busy, agent22 grows less than
#        120 MB, and the busy refusals are one WARNING. FETCHFILE then takes
#        the file of 9 MiB in 2 chunks, and its bytes are the file's. A
#        list-directory sent after 8 reads, in the same burst, is refused
#        busy too (7.34.5; up to 7.34.4 it was answered, however much the
#        link held).
#     4. An operator whose role is agent22-install-package has no
#        permission to them; one whose role is agent22-read-files has.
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
command -v mkfifo >/dev/null || skip "no 'mkfifo' command"
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"
[ -c /dev/null ] || skip "no /dev/null, the device the test asks to read"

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
#   The files
#
F=/yuneta/files
BIG=$F/big.bin      # 9 MiB + 123 bytes

#
#   Sandbox
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$AGENT" "$WORK/yuneta_agent22"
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
                    "id": "agent22-read-files",
                    "disabled": false,
                    "description": "list-directory and read-file-chunk of agent22, nothing else",
                    "realm_id": "*",
                    "parent_role_id": "",
                    "service": "agent22",
                    "permission": "read-files"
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
                        "roles^agent22-read-files^users"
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
    mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store /yuneta/bin
    mkdir -p $F/sub || exit 1
    cd $F || exit 1
    printf 'hello\n' > a.txt
    chmod 0640 a.txt
    head -c 9437307 /dev/urandom > big.bin
    : > empty
    printf 'x\n' > sub/x
    ln -s a.txt link-to-a
    ln -s /nonexistent broken
    mkfifo fifo
    printf 'spaced\n' > 'with space.txt'
    printf 'not utf8\n' > \"\$(printf 'bad\\377name')\"
    sha256sum big.bin | cut -d' ' -f1 > '$WORK/expected.txt'
    cp '$WORK/cc.crt' /yuneta/agent/certs/controlcenter.crt
    cp '$WORK/agent.crt' /yuneta/agent/certs/yuneta_agent.crt
    cp '$WORK/agent.key' /yuneta/agent/certs/yuneta_agent.key
    cp '$WORK/yuneta_agent22' /yuneta/agent/yuneta_agent22
    cp '$WORK/yuneta_agent22.json' /yuneta/agent/yuneta_agent22.json
    cd /yuneta/agent
    ulimit -c 0
    python3 -I '$WORK/control_center.py' '$WORK/cc.crt' '$WORK/cc.key' 19899 \
        'DATA list-directory path=$F' \
        'DATA list-directory path=$F/sub/..' \
        'list-directory path=$F/a.txt' \
        'list-directory path=yuneta/files' \
        'list-directory path=/yuneta/nothere' \
        'DATA read-file-chunk path=$F/a.txt' \
        'DATA read-file-chunk path=$F/link-to-a' \
        'DATA read-file-chunk path=$F/a.txt offset=2 length=3' \
        'DATA read-file-chunk path=$F/empty' \
        'read-file-chunk path=$F/fifo' \
        'read-file-chunk path=/dev/null' \
        'read-file-chunk path=$F/sub' \
        'read-file-chunk path=$F/broken' \
        'read-file-chunk path=$F/a.txt offset=7' \
        'read-file-chunk path=$F/a.txt length=0' \
        'DATA KW read-file-chunk -- {\"path\": \"$F/with space.txt\"}' \
        'READFLOODFILE 24 $BIG' \
        'FETCHFILE $BIG $WORK/fetched' \
        'READFLOODLIST 8 $BIG $F' \
        'ASSERTION_KEY $WORK/as.key' \
        'AS deployer@sandbox.test list-directory path=$F' \
        'AS deployer@sandbox.test read-file-chunk path=$F/a.txt' \
        'AS reader@sandbox.test list-directory path=$F' \
        'AS reader@sandbox.test read-file-chunk path=$F/a.txt' \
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
#   1. list-directory
[ "$(result_of "list-directory path=$F")" = "0" ] || fail "list-directory did not answer 0"
data_of "list-directory path=$F" | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
assert d["path"] == "/yuneta/files" and d["total"] == 9 and d["truncated"] is False, d
names = [e["name"] for e in d["entries"]]
assert names == ["a.txt", "bad?name", "big.bin", "broken", "empty", "fifo", "link-to-a", "sub",
                 "with space.txt"], names
e = {x["name"]: x for x in d["entries"]}
assert e["a.txt"]["type"] == "file" and e["a.txt"]["size"] == 6 and e["a.txt"]["mode"] == "0640", e["a.txt"]
assert e["a.txt"]["owner"] == "yuneta" and e["a.txt"]["group"] == "yuneta" and e["a.txt"]["mtime"] > 0, e["a.txt"]
assert e["big.bin"]["size"] == 9437307, e["big.bin"]
assert e["sub"]["type"] == "directory", e["sub"]
assert e["fifo"]["type"] == "fifo", e["fifo"]
assert e["link-to-a"]["type"] == "link" and e["link-to-a"]["target"] == "a.txt", e["link-to-a"]
assert e["link-to-a"]["target_type"] == "file", e["link-to-a"]
assert e["broken"]["target"] == "/nonexistent" and e["broken"]["target_type"] == "broken", e["broken"]
assert e["bad?name"].get("name_not_utf8") is True and e["bad?name"]["type"] == "file", e["bad?name"]
assert "name_not_utf8" not in e["a.txt"], e["a.txt"]
' || fail "list-directory does not give the entries of the directory, sorted, with what each is"
data_of "list-directory path=$F/sub/.." | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
assert d["path"] == "/yuneta/files" and d["total"] == 9, d
' || fail "list-directory of sub/.. is not given as the realpath"
refused "list-directory path=$F/a.txt" "Not a directory"
refused "list-directory path=yuneta/files" "path must be an absolute path"
refused "list-directory path=/yuneta/nothere" "No such file or directory"
#   2. read-file-chunk
for L in "read-file-chunk path=$F/a.txt" "read-file-chunk path=$F/link-to-a"; do
    data_of "$L" | python3 -I -c '
import base64, json, sys
d = json.load(sys.stdin)
assert base64.b64decode(d["content64"]) == b"hello\n", d
assert d["offset"] == 0 and d["length"] == 6 and d["size"] == 6 and d["eof"] is True and d["mtime"] > 0, d
' || fail "'$L' does not give the bytes of the file"
done
data_of "read-file-chunk path=$F/a.txt offset=2 length=3" | python3 -I -c '
import base64, json, sys
d = json.load(sys.stdin)
assert base64.b64decode(d["content64"]) == b"llo" and d["offset"] == 2 and d["length"] == 3, d
assert d["eof"] is False, d
' || fail "a chunk from offset 2 does not give the bytes 2 to 4"
data_of "read-file-chunk path=$F/empty" | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
assert d["content64"] == "" and d["length"] == 0 and d["size"] == 0 and d["eof"] is True, d
' || fail "an empty file does not give 0 bytes and eof"
refused "read-file-chunk path=$F/fifo" "is a fifo: only a regular file is read"
refused "read-file-chunk path=/dev/null" "is a char-device: only a regular file is read"
refused "read-file-chunk path=$F/sub" "is a directory: only a regular file is read"
refused "read-file-chunk path=$F/broken" "No such file or directory"
refused "read-file-chunk path=$F/a.txt offset=7" "offset 7 is past the end"
refused "read-file-chunk path=$F/a.txt length=0" "length must be 1 to 8388608"
data_of "KW read-file-chunk -- {\"path\": \"$F/with space.txt\"}" | python3 -I -c '
import base64, json, sys
d = json.load(sys.stdin)
assert base64.b64decode(d["content64"]) == b"spaced\n" and d["path"] == "/yuneta/files/with space.txt", d
' || fail "a path with a space, in the kw, was not read"
#   3. many reads at once, then the fetch
FLOOD=$(grep "^READFLOODFILE $BIG: " "$WORK/cc.out" | head -1 | sed -n \
    's/^READFLOODFILE [^:]*: \([0-9]*\) answered, \([0-9]*\) busy, \([0-9]*\) other, agent22 from \(-\{0,1\}[0-9]*\) to \(-\{0,1\}[0-9]*\) MB (peak)$/\1 \2 \3 \4 \5/p')
read -r F_ANSWERED F_BUSY F_OTHER F_RSS0 F_PEAK <<< "$FLOOD"
if [ -z "$F_PEAK" ]; then
    fail "the 24 reads at once gave no READFLOODFILE line"
else
    if [ "$F_ANSWERED" -lt 1 ] || [ "$F_ANSWERED" -gt 3 ] || [ "$((F_ANSWERED + F_BUSY))" != "24" ] || [ "$F_OTHER" != "0" ]; then
        fail "24 reads at once: $F_ANSWERED answered, $F_BUSY busy, $F_OTHER other (1 to 3 answered, the rest busy)"
    fi
    if [ "$((F_PEAK - F_RSS0))" -ge 120 ]; then
        fail "agent22 grew $((F_PEAK - F_RSS0)) MB with 24 reads at once and its link not read"
    fi
fi
n=$(grep -ac "read-file-chunk refused (busy)" "$WORK/agent.log")
[ "$n" = "1" ] || fail "$n WARNINGs of read-file-chunk refused busy, expected 1 (once a window)"
SHA_BIG=$(cat "$WORK/expected.txt")
grep -qxF "FETCHFILE $BIG: 2 chunks, 9437307 bytes, the biggest 8388608, sha256 None" "$WORK/cc.out" ||
    fail "the file of 9 MiB was not taken in 2 chunks, the biggest 8 MiB"
[ "$(sha256sum "$WORK/fetched" 2>/dev/null | cut -d' ' -f1)" = "$SHA_BIG" ] ||
    fail "the bytes taken are not the file's"
grep "^READFLOODLIST $BIG: " "$WORK/cc.out" | grep -q ", then list-directory busy$" ||
    fail "a list-directory behind 8 reads, with the link not read, was not refused busy"
#   4. the permission
refused "AS deployer@sandbox.test list-directory path=$F" "No permission to 'read-files'"
refused "AS deployer@sandbox.test read-file-chunk path=$F/a.txt" "No permission to 'read-files'"
[ "$(result_of "AS reader@sandbox.test list-directory path=$F")" = "0" ] ||
    fail "list-directory of an operator with agent22-read-files did not run"
[ "$(result_of "AS reader@sandbox.test read-file-chunk path=$F/a.txt")" = "0" ] ||
    fail "read-file-chunk of an operator with agent22-read-files did not run"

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
echo "TEST PASSED: list-directory gives the entries of one directory, sorted, with what each is; read-file-chunk gives the bytes of a regular file chunk by chunk (8 MiB at most), refuses a fifo, a device and a directory without opening them for reading; both refuse a request while the link holds an answer (busy); the permission is read-files"
exit 0
