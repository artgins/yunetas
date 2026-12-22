#!/bin/bash
#
#   Test of packages/templates/node-certs against a fake root, with stubs
#   for certbot, setpriv, setsid, chown, systemctl and systemd-run. Runs as
#   a NORMAL user, never as root: the program takes its test root only from
#   a user that is not root.
#
#   PROGRAM=<path> tests another copy of the program.
#
#   Copyright (c) 2026, ArtGins.
#
set -u

if [ "$(id -u)" = "0" ]; then
    echo "FAIL - run it as a normal user, not as root" >&2
    exit 1
fi

HERE="$(cd "$(dirname "$0")" && pwd)"
PROGRAM="${PROGRAM:-${HERE}/../templates/node-certs}"
if ! WORK="$(mktemp -d)" || [ -z "$WORK" ] || [ ! -d "$WORK" ]; then
    echo "FAIL - cannot create a work directory" >&2
    exit 1
fi
trap 'rm -rf "$WORK"' EXIT

ROOT="${WORK}/root"
STUBS="${WORK}/stubs"
LOG="${WORK}/calls.log"
STORE="${ROOT}/yuneta/store/certs"
LIST="${STORE}/certs.list"
REQUEST="${ROOT}/yuneta/agent/node-certs/request"
STATE="${ROOT}/var/lib/yuneta/node-certs"
ME="$(id -un)"
FAILED=0

#
#   Helpers
#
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

stub() {    # path body
    printf '#!/bin/sh\necho "%s $*" >> "%s"\n%s\n' "$(basename "$1")" "$LOG" "$2" > "$1"
    chmod 0755 "$1"
}

reset() {    # the content of certs.list (with printf), or none
    rm -rf "$ROOT" "$STUBS"
    mkdir -p "$STUBS" "$(dirname "$REQUEST")" "${STORE}/private" "$STATE" "${ROOT}/etc/yuneta" \
        "${ROOT}/usr/bin" "${ROOT}/etc/letsencrypt/renewal-hooks/deploy" "${ROOT}/etc/letsencrypt/renewal"
    : > "$LOG"
    stub "${ROOT}/usr/bin/certbot" "exit \${CERTBOT_RC:-0}"
    stub "${ROOT}/etc/letsencrypt/renewal-hooks/deploy/reload-certs" ':'
    stub "${STUBS}/setsid" 'shift; exec "$@"'
    stub "${STUBS}/setpriv" 'while [ $# -gt 0 ] && [ "$1" != "--" ]; do shift; done; shift; exec "$@"'
    stub "${STUBS}/chown" ':'
    stub "${STUBS}/systemctl" ':'
    stub "${STUBS}/systemd-run" ':'
    printf 'email=admin@example.com\n' > "${ROOT}/etc/yuneta/node-certs.conf"
    if [ $# -gt 0 ]; then
        printf "$1" > "$LIST"
    fi
}

nc() {
    env YUNETA_NODE_CERTS_TEST_ROOT="$ROOT" PATH="${STUBS}:/usr/sbin:/usr/bin:/sbin:/bin" sh "$PROGRAM" "$@" 2>&1
}

job() {    # action name: the request checked by `start`, and then the body of its unit
    if [ "$1" = "delete" ]; then
        : > "${ROOT}/etc/letsencrypt/renewal/$2.conf"
    fi
    printf 'action=%s\ncert_name=%s\ndomains=%s\nchallenge=webroot\nstaging=0\ndry_run=%s\n' \
        "$1" "$2" "$2" "${DRY_RUN:-0}" > "$REQUEST"
    nc start > "${WORK}/start.log"
    nc run > "${WORK}/run.log"
}

list() {    # certs.list, its lines joined with '|'
    if [ -e "$LIST" ]; then
        tr '\n' '|' < "$LIST"
    else
        echo "none"
    fi
}

#
#   issue: the name goes in certs.list, unless it is there as a whole name
#
reset 'www.example.com\n'
job issue example.com
check "issue: started" "$(grep -cE '^started yuneta-node-certs-[0-9]{14}$' "${WORK}/start.log")" "1"
check "issue: ok" "$(grep -cE '^ok issue example.com ' "${STATE}/result")" "1"
check "issue: certbot asked for it" "$(grep -c '^certbot certonly .*--cert-name example.com .*-d example.com$' "$LOG")" "1"
check "issue: a name inside another one is added" "$(list)" "www.example.com|example.com|"
check "issue: the hook run" "$(grep -c '^reload-certs' "$LOG")" "1"
check "issue: certs.list written as the user of the agents" \
    "$(grep -c "^setpriv --reuid=${ME} --regid=${ME} --init-groups --reset-env -- sh -c" "$LOG")" "1"

reset 'my-app.example.com\nexample.com\n'
job issue app.example.com
check "issue: a name after a dash is added" "$(list)" "my-app.example.com|example.com|app.example.com|"

reset 'www.example.com example.com\n'
job issue example.com
check "issue: a name of a line of several is there" "$(list)" "www.example.com example.com|"

reset '# example.com\nother.org\n'
job issue example.com
check "issue: a name in a comment is not there" "$(list)" "# example.com|other.org|example.com|"

reset 'example.com\r\nother.org\r\n'
job issue example.com
check "issue: a name before a CR is there" "$(grep -c 'example.com' "$LIST")" "1"

reset 'other.org'
job issue example.com
check "issue: a last line with no end is not joined" "$(list)" "other.org|example.com|"

reset ''
job issue example.com
check "issue: an empty certs.list (every certificate) stays empty" "$(stat -c %s "$LIST")" "0"

reset
job issue example.com
check "issue: no certs.list, none made" "$(list)" "none"

reset 'other.org\n'
DRY_RUN=1 job issue example.com
check "issue: a dry run changes nothing" "$(list)" "other.org|"

reset 'other.org\n'
CERTBOT_RC=1 job issue example.com
check "issue: failed" "$(grep -cE '^failed issue example.com: certbot exit 1 ' "${STATE}/result")" "1"
check "issue: failed, nothing added" "$(list)" "other.org|"

#
#   delete: only that name goes
#
reset '# ours\nwww.example.com\nexample.com\napi.example.com  example.com\tb.org\nmy-example.com\n'
for f in example.com.crt example.com.chain private/example.com.key www.example.com.crt; do
    : > "${STORE}/$f"
done
job delete example.com
check "delete: ok" "$(grep -cE '^ok delete example.com ' "${STATE}/result")" "1"
check "delete: only the whole name goes" "$(list)" "# ours|www.example.com|api.example.com b.org|my-example.com|"
check "delete: its copies gone" "$(ls "${STORE}/private" "$STORE" | grep -c '^example.com')" "0"
check "delete: the copy of another one stays" "$( [ -e "${STORE}/www.example.com.crt" ] && echo there)" "there"
check "delete: no temporary file left" "$(ls "$STORE" | grep -c 'tmp')" "0"

reset 'www.example.com\n'
job delete example.com
check "delete: a name that is not in the list" "$(list)" "www.example.com|"

reset 'example.com\n'
job delete example.com
check "delete: the last name leaves a comment, not an empty list" "$(grep -c '^# no certificate is copied' "$LIST")" "1"
check "delete: the last name gone" "$(grep -c 'example.com' "$LIST")" "0"

reset ''
job delete example.com
check "delete: an empty certs.list stays empty" "$(stat -c %s "$LIST")" "0"

reset 'example.com\n'
CERTBOT_RC=1 job delete example.com
check "delete: failed, the list as it was" "$(list)" "example.com|"

#
#   start refuses what is not a name, a domain or a file of the agent
#
reset 'example.com\n'
for bad in '../x' '.x' 'a b' 'x;y'; do
    printf 'action=delete\ncert_name=%s\n' "$bad" > "$REQUEST"
    check "start: the name '$bad' refused" "$(nc start | grep -c '^refused: ')" "1"
done
rm -f "$REQUEST"
printf 'action=renew\n' > "${WORK}/request"
ln -s "${WORK}/request" "$REQUEST"
check "start: a link refused" "$(nc start | grep -c '^refused: no request')" "1"
check "start: no unit for a refused request" "$(grep -c '^systemd-run' "$LOG")" "0"

if [ "$FAILED" -ne 0 ]; then
    echo "FAILED"
    exit 1
fi
echo "all ok"
