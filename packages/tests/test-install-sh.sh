#!/bin/bash
#
#   Test of three parts of install.sh, taken from the script, under the same
#   `set -eu` and with sh. The script installs a package as root, so the
#   rest does not run here. Runs as a normal user.
#
#   - download(), the loop that continues a download that is cut: with the
#     real curl, against cutting-https-server.py.
#   - The check of the package against the SHA256SUMS of its release.
#   - The install, with stubs for apt-get, dpkg and dnf: it ends well only
#     when the node has the version of the package.
#
#   Copyright (c) 2026, ArtGins.
#
set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
INSTALL_SH="${HERE}/../../install.sh"
FAILED=0

if [ "$(id -u)" = "0" ]; then
    echo "FAIL - run it as a normal user: a line of install.sh with no stub would change this machine" >&2
    exit 1
fi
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
#   The check of the sha256: the part of the script, with a download() that
#   copies SHA256SUMS from a file, and fails with no file
#
{
    cat <<'EOF'
set -eu
REPO=artgins/yunetas
TAG=9.9.9
TMP="$1"
PKG="$1/yuneta-agent-9.9.9-1-amd64.deb"
JSON="$2"
download() {
    cp "$TMP/SUMS" "$2" 2>/dev/null
}
EOF
    sed -n '/^PKG_NAME=/,/^fi$/p' "$INSTALL_SH"
    echo 'echo went-on'
} > "${WORK}/sums.sh"
mkdir "${WORK}/sums"
echo "a package" > "${WORK}/sums/yuneta-agent-9.9.9-1-amd64.deb"
GOOD="$(sha256sum "${WORK}/sums/yuneta-agent-9.9.9-1-amd64.deb" | awk '{print $1}')"
WITH_SUMS='"https://github.com/artgins/yunetas/releases/download/9.9.9/SHA256SUMS"'

sums() {    # what expected-rc expected-text json content-of-SUMS [require]
    rm -f "${WORK}/sums/SUMS" "${WORK}/sums/SHA256SUMS"
    if [ -n "$5" ]; then
        printf '%s\n' "$5" > "${WORK}/sums/SUMS"
    fi
    out="$(YUNETA_REQUIRE_SHA256="${6:-0}" sh "${WORK}/sums.sh" "${WORK}/sums" "$4" 2>&1)"
    check "sha256: $1: exit $2" "$?" "$2"
    check "sha256: $1: says it" "$(printf '%s\n' "$out" | grep -cF -- "$3")" "1"
    check "sha256: $1: goes on only with 0" "$(printf '%s\n' "$out" | grep -c '^went-on$')" "$((1 - $2))"
}
sums "the right one" 0 "matches the SHA256SUMS" "$WITH_SUMS" \
    "$(printf 'aaaa  yuneta-agent-9.9.9-1-arm64.deb\n%s  yuneta-agent-9.9.9-1-amd64.deb' "$GOOD")"
sums "another one" 1 "does NOT have the sha256" "$WITH_SUMS" "aaaa  yuneta-agent-9.9.9-1-amd64.deb"
sums "no line of the package" 1 "has no line for" "$WITH_SUMS" "${GOOD}  yuneta-agent-9.9.9-1-arm64.deb"
sums "SHA256SUMS does not come" 1 "cannot download" "$WITH_SUMS" ""
sums "a release with no SHA256SUMS" 0 "WITHOUT a check" '"no-sums"' ""
sums "the same, and it is required" 1 "publishes no SHA256SUMS (YUNETA_REQUIRE_SHA256=1)" '"no-sums"' "" 1

#
#   The install. The stubs: `has` is the version of the node, and a tool
#   whose name is in FAILS fails and changes nothing
#
{
    cat <<'EOF'
set -eu
FAMILY="$1"
PKG=/nowhere/yuneta-agent-9.9.9-1.pkg
EOF
    sed -n '/^installed_version() {/,/^echo "\[✓\] Yuneta runtime installed/p' "$INSTALL_SH"
} > "${WORK}/install.sh"
mkdir "${WORK}/tools"
cat > "${WORK}/tools/tool" <<'EOF'
#!/bin/sh
name=$(basename "$0")
case "$name:$*" in
    apt-get:update*)
        exit 0
        ;;
    apt-get:*" -f "*)
        exit 0          # nothing is broken, so nothing to do
        ;;
    apt-get:*|dpkg:*|dnf:*)
        case " $FAILS " in
            *" $name "*)
                exit 100
                ;;
            *" $name-does-nothing "*)
                exit 0
                ;;
        esac
        echo "9.9.9-1" > "$HAS"
        ;;
    dpkg-deb:*|rpm:-qp*)
        echo "9.9.9-1"
        ;;
    dpkg-query:*Conffiles*)
        ;;
    dpkg-query:*)
        if [ ! -s "$HAS" ]; then
            exit 1
        fi
        echo "${STATUS:-installed} $(cat "$HAS")"
        ;;
    rpm:-q*)
        if [ ! -s "$HAS" ]; then
            echo "package yuneta-agent is not installed"
            exit 1
        fi
        cat "$HAS"
        ;;
esac
EOF
chmod 0755 "${WORK}/tools/tool"
for tool in apt-get dpkg dpkg-deb dpkg-query dnf rpm; do
    ln -s tool "${WORK}/tools/${tool}"
done

install() {    # what family fails has expected-rc [status]
    printf '%s' "$4" > "${WORK}/has"
    out="$(PATH="${WORK}/tools:${PATH}" FAILS="$3" HAS="${WORK}/has" STATUS="${6:-installed}" \
        sh "${WORK}/install.sh" "$2" 2>&1)"
    check "install: $1: exit $5" "$?" "$5"
    check "install: $1: 'installed' only with 0" \
        "$(printf '%s\n' "$out" | grep -c 'Yuneta runtime installed')" "$((1 - $5))"
}
install "a new node" debian "" "" 0
install "an upgrade" debian "" "9.9.8-1" 0
install "apt-get cannot take a file: dpkg does it" debian "apt-get" "9.9.8-1" 0
install "the preinst refuses, apt-get -f has nothing to do" debian "apt-get dpkg" "9.9.8-1" 1
check "install: it says the version of the node" "$(printf '%s\n' "$out" | grep -c 'The node has yuneta-agent 9.9.8-1')" "1"
install "the same on a new node" debian "apt-get dpkg" "" 1
install "half installed" debian "" "" 1 "half-configured"
install "waiting for the triggers" debian "" "" 0 "triggers-awaited"
install "a .rpm" rhel "" "9.9.8-1" 0
install "dnf has nothing to do, the node has a newer one" rhel "dnf-does-nothing" "9.10.0-1" 1
install "the same on a new node, .rpm" rhel "dnf-does-nothing" "" 1

#
#   The failures that are tried again are the same in the two programs that
#   download a package
#
failures() {    # function file: "22:408" is http 408, and a number alone an exit code of curl
    sed -n "/^$1() {/,/^}/p" "$2" | grep -E '^ *[0-9:*|]+\)$' | tr -d ' )*' | tr '|' '\n' |
        sed -e 's/^22:\(.\)/\1/' -e 's/:$//' | grep -vE '^(22)?$' | sort -n | paste -sd, -
}
check "install.sh and install-package try the same failures again" \
    "$(failures download "$INSTALL_SH")" \
    "$(failures failure_can_pass "${HERE}/../templates/install-package")"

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
