#!/bin/bash
#
#   Test of packages/templates/yuneta-webserver against a fake root, with
#   stubs for nginx, setpriv, chown, stat and id. Runs as a NORMAL user,
#   never as root: the program takes its test root only from a user that is
#   not root. The stub of stat names another user as the owner of the agents,
#   so every file of the fake root is of "another user", and the stub of
#   chown writes down what root would give away. There is no user yuneta-web
#   here: what it can read, and the keys, need root and real users, and are
#   in test-yuneta-webserver-as-root.sh.
#
#   With a nginx of this machine (/yuneta/bin/nginx/sbin/nginx), one more
#   check runs the real server in the fake root.
#
#   PROGRAM=<path> tests another copy of the program.
#
#   Copyright (c) 2026-2027, ArtGins.
#
set -u

if [ "$(id -u)" = "0" ]; then
    echo "FAIL - run it as a normal user, not as root" >&2
    exit 1
fi

HERE="$(cd "$(dirname "$0")" && pwd)"
PROGRAM="${PROGRAM:-${HERE}/../templates/yuneta-webserver}"
if ! WORK="$(mktemp -d)" || [ -z "$WORK" ] || [ ! -d "$WORK" ]; then
    echo "FAIL - cannot create a work directory" >&2
    exit 1
fi
trap 'chmod -R u+rwX "$WORK" 2>/dev/null; rm -rf "$WORK"' EXIT

ROOT="${WORK}/root"
NGINX="${ROOT}/yuneta/bin/nginx"
STUBS="${WORK}/stubs"
LOG="${WORK}/calls.log"
ME="$(id -un)"
OTHER="nobody"      # a user that exists and owns nothing here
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

stub() {    # name body
    printf '#!/bin/sh\n%s\n' "$2" > "${STUBS}/$1"
    chmod 0755 "${STUBS}/$1"
}

DENIED="cannot load certificate: Permission denied"
reset() {    # the owner of the agents, the exit code of nginx -t, its error
    chmod -R u+rwX "$ROOT" 2>/dev/null
    rm -rf "$ROOT" "$STUBS"
    mkdir -p "${ROOT}/yuneta/agent" "${NGINX}/sbin" "${NGINX}/logs" "$STUBS"
    : > "$LOG"
    printf '#!/bin/sh\necho "nginx $*" >> "%s"\ncase " $* " in\n    *" -t "*)\n        if [ %s -ne 0 ]; then echo "nginx: [emerg] %s" >&2; fi\n        exit %s\n        ;;\nesac\n' \
        "$LOG" "$2" "${3:-$DENIED}" "$2" > "${NGINX}/sbin/nginx"
    chmod 0755 "${NGINX}/sbin/nginx"
    stub stat "echo '$1'"
    stub chown "for a in \"\$@\"; do last=\"\$a\"; echo \"chown \$PWD \$a\" >> '$LOG'; done"
    # no user yuneta-web, also on a node that has it
    stub id 'for a in "$@"; do if [ "$a" = "yuneta-web" ]; then exit 1; fi; done; exec /usr/bin/id "$@"'
    # setpriv: runs what is after "--"
    stub setpriv 'while [ $# -gt 0 ] && [ "$1" != "--" ]; do shift; done; shift; exec "$@"'
}

ws() {
    env YUNETA_WEBSERVER_TEST_ROOT="$ROOT" PATH="${STUBS}:/usr/sbin:/usr/bin:/sbin:/bin" sh "$PROGRAM" "$@" 2>&1
}

given() {    # is <directory> <name> in what chown was asked
    grep -c -x -F "chown $1 ./$2" "$LOG"
}

#
#   nginx passes its test as the owner: the temporary directories of the
#   workers of the old root master go to the owner, with what they hold
#
reset "$OTHER" 0
mkdir -p "${NGINX}/client_body_temp" "${NGINX}/proxy_temp/1/00" "${NGINX}/conf" "${WORK}/outside/1"
: > "${NGINX}/proxy_temp/1/00/0000000001"
: > "${WORK}/a-file-of-root"
ln "${WORK}/a-file-of-root" "${NGINX}/proxy_temp/1/hard"
ln -s "${WORK}/a-file-of-root" "${NGINX}/proxy_temp/1/soft"
ln -s "${WORK}/outside" "${NGINX}/uwsgi_temp"
: > "${NGINX}/logs/error.log"
out="$(ws run)"
check "run as the owner: exit 0" "$?" "0"
check "run as the owner: said" \
    "$(echo "$out" | grep -c "nginx runs as ${OTHER}, not as yuneta-web: there is no user yuneta-web$")" "1"
check "run as the owner: nginx started" "$(grep -c -x 'nginx -g daemon off;' "$LOG")" "1"
check "run as the owner: client_body_temp given" "$(given "$NGINX" client_body_temp)" "1"
check "run as the owner: proxy_temp given" "$(given "$NGINX" proxy_temp)" "1"
check "run as the owner: its levels given" \
    "$(given "${NGINX}/proxy_temp" 1) $(given "${NGINX}/proxy_temp/1" 00)" "1 1"
check "run as the owner: a file left there given" "$(given "${NGINX}/proxy_temp/1/00" 0000000001)" "1"
check "run as the owner: a hard link not given" "$(grep -c '/hard$' "$LOG")" "0"
check "run as the owner: a symbolic link not given" "$(grep -c '/soft$' "$LOG")" "0"
check "run as the owner: a link in place of a temporary directory not followed" \
    "$(grep -c -e 'outside' -e 'uwsgi_temp' "$LOG")" "0"
check "run as the owner: chown never follows a link" "$(grep -c -- ' -h$' "$LOG")" \
    "$(grep -c -- " ${OTHER}:$(id -gn "$OTHER")\$" "$LOG")"
check "run as the owner: the rest of the prefix not given" "$(grep -c -e './conf$' -e './sbin$' "$LOG")" "0"
check "run as the owner: a log given" "$(grep -c '/error.log$' "$LOG")" "1"
check "run as the owner: given before nginx starts" \
    "$(grep -n -e 'proxy_temp$' -e 'daemon off' "$LOG" | head -n 1 | grep -c 'proxy_temp$')" "1"

#
#   The temporary directories are of the owner already: nothing to give
#
reset "$ME" 0
mkdir -p "${NGINX}/client_body_temp" "${NGINX}/proxy_temp/1/00"
ws run > /dev/null
check "of the owner already: no chown" "$(grep -c '^chown' "$LOG")" "0"
check "of the owner already: nginx started" "$(grep -c -x 'nginx -g daemon off;' "$LOG")" "1"
check "of the owner already: the levels stay" "$( [ -d "${NGINX}/proxy_temp/1/00" ] && echo there)" "there"

#
#   `test` runs while a nginx serves, maybe with the workers of another
#   user: it takes nothing from them
#
reset "$OTHER" 0
mkdir -p "${NGINX}/client_body_temp" "${NGINX}/proxy_temp/1/00"
out="$(ws test)"
check "test: the user said" "$out" "${OTHER}: there is no user yuneta-web"
check "test: the temporary directories stay" "$(grep -c '_temp' "$LOG")" "0"
check "test: their levels stay" "$( [ -d "${NGINX}/proxy_temp/1/00" ] && echo there)" "there"

#
#   nginx does not pass its test as the owner: it runs as root, and the empty
#   levels that a nginx of the owner left (0700) go; nginx makes them again
#
reset "$OTHER" 1
mkdir -p "${NGINX}/client_body_temp" "${NGINX}/proxy_temp/1/00" "${NGINX}/proxy_temp/2/00" "${WORK}/outside/1"
: > "${NGINX}/proxy_temp/2/00/kept"
ln -s "${WORK}/outside" "${NGINX}/uwsgi_temp"
out="$(ws run)"
check "run as root: said with the reason" \
    "$(echo "$out" | grep -c 'nginx runs as root: nginx: \[emerg\] cannot load certificate: Permission denied$')" "1"
check "run as root: nginx started" "$(grep -c -x 'nginx -g daemon off;' "$LOG")" "1"
check "run as root: no temporary directory given" "$(grep -c '_temp' "$LOG")" "0"
check "run as root: the empty levels gone" "$( [ -e "${NGINX}/proxy_temp/1" ] && echo there || echo gone)" "gone"
check "run as root: a level that holds a file stays" "$( [ -e "${NGINX}/proxy_temp/2/00/kept" ] && echo there)" "there"
check "run as root: the temporary directories stay" \
    "$( [ -d "${NGINX}/client_body_temp" ] && [ -d "${NGINX}/proxy_temp" ] && echo there)" "there"
check "run as root: a link not followed" "$( [ -d "${WORK}/outside/1" ] && echo there)" "there"

#
#   The test fails as the owner for what is not a permission: root does not
#   cure it, so nginx does not start as root
#
FULL="open() \\\"${NGINX}/logs/access.log\\\" failed (28: No space left on device)"
reset "$OTHER" 1 "$FULL"
out="$(ws run)"
check "a full disk: exit 1" "$?" "1"
check "a full disk: said" \
    "$(echo "$out" | grep -c 'nginx does not start: nginx: \[emerg\] open() .* failed (28: No space left on device)$')" "1"
check "a full disk: nginx not started" "$(grep -c 'daemon off' "$LOG")" "0"
check "a full disk: test" "$(ws test | cut -d: -f1)" "none"
reset "$OTHER" 137 "killed"
check "a test that a signal kills: said as it is, and not root" "$(ws test)" \
    "none: a signal killed nginx -t as ${OTHER}"

#
#   The real nginx: a request body that needs a temporary file. A directory
#   with no permission is what the 0700 of another user is to it. The stub
#   of chown gives the permission back, as the real chown of root does.
#
REAL="/yuneta/bin/nginx/sbin/nginx"
if [ -x "$REAL" ] && command -v curl >/dev/null 2>&1; then
    reset "$OTHER" 0
    PORT="$(python3 -c 'import socket
s = [socket.socket(), socket.socket()]
for x in s:
    x.bind(("127.0.0.1", 0))
print(s[0].getsockname()[1], s[1].getsockname()[1])')"
    FRONT="${PORT% *}"
    BACK="${PORT#* }"
    mkdir -p "${NGINX}/conf"
    cat > "${NGINX}/conf/nginx.conf" <<EOF
worker_processes 1;
events { worker_connections 64; }
http {
    client_max_body_size 10m;
    server { listen 127.0.0.1:${FRONT}; location / { proxy_pass http://127.0.0.1:${BACK}; } }
    server { listen 127.0.0.1:${BACK}; location / { return 200; } }
}
EOF
    printf '#!/bin/sh\nexec "%s" -p "%s/" "$@"\n' "$REAL" "$NGINX" > "${NGINX}/sbin/nginx"
    stub chown 'shift 2; exec chmod 0700 "$@"'
    mkdir -p "${NGINX}/client_body_temp"
    chmod 0000 "${NGINX}/client_body_temp"
    ws run > "${WORK}/real.log" &
    for _i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
        if curl -s -o /dev/null "http://127.0.0.1:${FRONT}/"; then
            break
        fi
        sleep 0.2
    done
    head -c 1000000 /dev/zero > "${WORK}/body"
    check "real nginx: a body of 1 MB" \
        "$(curl -s -o /dev/null -w '%{http_code}' --data-binary "@${WORK}/body" "http://127.0.0.1:${FRONT}/")" "200"
    "${NGINX}/sbin/nginx" -s stop > /dev/null 2>&1
    wait
else
    echo "skip - no nginx or no curl on this machine: the real server is not checked"
fi

if [ "$FAILED" -ne 0 ]; then
    echo "FAILED"
    exit 1
fi
echo "all ok"
