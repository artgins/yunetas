#!/bin/bash
#
#   Test of download() of install.sh, the loop that continues a download
#   that is cut: with the real curl, against cutting-https-server.py.
#   install.sh installs a package as root, so only that function runs here,
#   taken from the script, under the same `set -eu` and with sh. Runs as a
#   normal user.
#
#   Copyright (c) 2026, ArtGins.
#
set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
INSTALL_SH="${HERE}/../../install.sh"
FAILED=0

for tool in curl python3 openssl; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "skip - no $tool on this machine: download() of install.sh is not checked"
        exit 0
    fi
done
if ! WORK="$(mktemp -d)" || [ -z "$WORK" ] || [ ! -d "$WORK" ]; then
    echo "FAIL - cannot create a work directory" >&2
    exit 1
fi
SERVER_PID=""
trap 'if [ -n "$SERVER_PID" ]; then kill "$SERVER_PID" 2>/dev/null; fi; rm -rf "$WORK"' EXIT

check() {
    local what="$1" got="$2" expected="$3"
    if [ -z "$got" ] || [ -z "$expected" ]; then
        echo "FAIL - $what: got '$got', expected '$expected' (an empty value proves nothing)"
        FAILED=1
    elif [ "$got" = "$expected" ]; then
        echo "ok   - $what"
    else
        echo "FAIL - $what: got '$got', expected '$expected'"
        FAILED=1
    fi
}

#
#   The two functions of install.sh, and a sleep that only writes its pause
#
{
    echo 'set -eu'
    sed -n '/^uptime_seconds() {/,/^}/p; /^download() {/,/^}/p' "$INSTALL_SH"
    echo 'if ! download "$1" "$2"; then exit 9; fi'
    echo 'echo went-on'
} > "${WORK}/download.sh"
check "install.sh has the two functions" "$(grep -cE '^(uptime_seconds|download)\(\) \{' "${WORK}/download.sh")" "2"
check "install.sh: the package and SHA256SUMS come with download()" \
    "$(grep -cE '! download "\$(ASSET|SUMS)_URL"' "$INSTALL_SH")" "2"
mkdir "${WORK}/stubs"
printf '#!/bin/sh\necho "$1" >> "%s"\n' "${WORK}/pauses" > "${WORK}/stubs/sleep"
chmod 0755 "${WORK}/stubs/sleep"

#
#   The server
#
head -c 1000000 /dev/urandom > "${WORK}/big"
if ! openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=localhost \
        -addext subjectAltName=DNS:localhost -keyout "${WORK}/key" -out "${WORK}/cert" 2>/dev/null; then
    echo "FAIL - openssl cannot make a certificate"
    exit 1
fi
cat "${WORK}/cert" "${WORK}/key" > "${WORK}/server.pem"
python3 "${HERE}/cutting-https-server.py" "${WORK}/server.pem" "${WORK}/big" "${WORK}/server.log" > "${WORK}/port" &
SERVER_PID=$!
for _ in $(seq 50); do
    if [ -s "${WORK}/port" ]; then
        break
    fi
    sleep 0.1
done
PORT="$(cat "${WORK}/port")"

run() {    # url
    rm -f "${WORK}/got" "${WORK}/pauses"
    : > "${WORK}/server.log"
    out="$(PATH="${WORK}/stubs:${PATH}" CURL_CA_BUNDLE="${WORK}/cert" no_proxy='*' \
        sh "${WORK}/download.sh" "$1" "${WORK}/got" 2>&1)"
    rc=$?
}
asked() {
    awk '{print $2}' "${WORK}/server.log" | paste -sd, -
}

run "https://localhost:${PORT}/cut/x.deb"
check "cut: exit 0" "$rc" "0"
check "cut: the script goes on" "$(echo "$out" | tail -n 1)" "went-on"
check "cut: the whole file" "$(cmp "${WORK}/big" "${WORK}/got" && echo same)" "same"
check "cut: each attempt continues" "$(asked)" "0,300000,600000,900000"
check "cut: says it" "$(echo "$out" | grep -c 'The download was cut: it continues at byte')" "3"

run "https://localhost:${PORT}/busy/x.deb"
check "503 twice: the whole file" "$(cmp "${WORK}/big" "${WORK}/got" && echo same)" "same"

run "https://localhost:${PORT}/extra/x.deb"
check "cut after the last byte: the whole file" "$(cmp "${WORK}/big" "${WORK}/got" && echo same)" "same"

run "https://localhost:${PORT}/gone/x.deb"
check "404: fails" "$rc" "9"
check "404: one request" "$(wc -l < "${WORK}/server.log")" "1"

run "https://localhost:${PORT}/norange/x.deb"
check "a server that does not continue: fails" "$rc" "9"

kill "$SERVER_PID"
wait "$SERVER_PID" 2>/dev/null
SERVER_PID=""
run "https://localhost:${PORT}/cut/x.deb"
check "no server: fails" "$rc" "9"
check "no server: the pauses of five attempts" "$(paste -sd, - < "${WORK}/pauses")" "10,20,30,40"

if [ "$FAILED" -ne 0 ]; then
    echo "FAILED"
    exit 1
fi
echo "PASSED"
