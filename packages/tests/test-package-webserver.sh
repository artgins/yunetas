#!/bin/bash
#
#   Test of the web server in the scripts that make the packages:
#
#     1. The dependencies of the package are the libraries that nginx links,
#        read from the binary (webserver_depends of the .deb,
#        webserver_requires of the .rpm), with stubs for objdump, ldd and
#        dpkg-query.
#     2. The install says that the web server cannot run, and why, with stubs
#        for setpriv and logger.
#     3. The wait of the unit before each new start grows in the .deb. EL9
#        has a systemd that does not know the keys: the .rpm has none.
#
#   Nothing of this machine changes. Runs as a NORMAL user.
#
#   DEB=<path> and RPM=<path> test another copy of the two scripts that make
#   the packages.
#
#   Copyright (c) 2026, ArtGins.
#
set -u

if [ "$(id -u)" = "0" ]; then
    echo "FAIL - run it as a normal user, not as root" >&2
    exit 1
fi

HERE="$(cd "$(dirname "$0")" && pwd)"
DEB="${DEB:-${HERE}/../deb/make-yuneta-agent-deb.sh}"
RPM="${RPM:-${HERE}/../rpm/make-yuneta-agent-rpm.sh}"
if ! WORK="$(mktemp -d)" || [ -z "$WORK" ] || [ ! -d "$WORK" ]; then
    echo "FAIL - cannot create a work directory" >&2
    exit 1
fi
trap 'rm -rf "$WORK"' EXIT

STUBS="${WORK}/stubs"
FAILED=0
mkdir -p "$STUBS"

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

#
#   1. The dependencies
#
awk '/^webserver_depends\(\) \{/{f=1} f; f && /^\}/{exit}' "$DEB" > "${WORK}/depends.sh"
awk '/^webserver_requires\(\) \{/{f=1} f; f && /^\}/{exit}' "$RPM" > "${WORK}/requires.sh"
check ".deb: the function found" "$(grep -c '^webserver_depends()' "${WORK}/depends.sh")" "1"
check ".rpm: the function found" "$(grep -c '^webserver_requires()' "${WORK}/requires.sh")" "1"

# The libraries of the binary: NEEDED. The machine: LDD, PACKAGES, and
# DIVERTED, a path that dpkg also knows as a diversion of libc6. dpkg says it
# in the language of the machine
stub objdump 'for l in ${NEEDED:-}; do echo "  NEEDED               $l"; done'
stub ldd 'printf "%s\n" "${LDD:-}"'
stub dpkg-query 'if [ -n "${DIVERTED:-}" ] && [ "$2" = "$DIVERTED" ]; then
    if [ "${LC_ALL:-}" = "C" ]; then
        printf "diversion by libc6 from: %s\ndiversion by libc6 to: %s.usr-is-merged\n" "$2" "$2"
    else
        printf "desviado por libc6 de: %s\ndesviado por libc6 a: %s.usr-is-merged\n" "$2" "$2"
    fi
    exit 0
fi
printf "%s\n" "${PACKAGES:-}" | grep -F ": $2" | grep -E ": ([^ ]*,)?[^ ]*$" ||
    { echo "dpkg-query: no path found matching pattern $2" >&2; exit 1; }'

depends() {
    # The options of the script that has the function
    ( set -euo pipefail
      PATH="${STUBS}:${PATH}"
      . "${WORK}/depends.sh"
      if ! d="$(webserver_depends /nginx 2> "${WORK}/err")"; then
          echo "refused"
          exit 0
      fi
      echo "Depends: logrotate${d}" )
}

export NEEDED="libcrypt.so.1 libssl.so.3 libcrypto.so.3 libz.so.1 libc.so.6"
export LDD="	linux-vdso.so.1 (0x1)
	libcrypt.so.1 => /lib/x86_64-linux-gnu/libcrypt.so.1 (0x1)
	libssl.so.3 => /lib/x86_64-linux-gnu/libssl.so.3 (0x1)
	libcrypto.so.3 => /lib/x86_64-linux-gnu/libcrypto.so.3 (0x1)
	libz.so.1 => /lib/x86_64-linux-gnu/libz.so.1 (0x1)
	libzstd.so.1 => /lib/x86_64-linux-gnu/libzstd.so.1 (0x1)
	libc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x1)"

# Debian 13: ldd says /lib, dpkg knows /usr/lib, and a name has t64
export PACKAGES="libcrypt1:amd64: /usr/lib/x86_64-linux-gnu/libcrypt.so.1
libssl3t64:amd64: /usr/lib/x86_64-linux-gnu/libssl.so.3
libssl3t64:amd64: /usr/lib/x86_64-linux-gnu/libcrypto.so.3
zlib1g:amd64: /usr/lib/x86_64-linux-gnu/libz.so.1"
check ".deb: each library once, t64 with its old name, no libc, none of a library of a library" \
    "$(depends)" "Depends: logrotate, libcrypt1, libssl3t64 | libssl3, zlib1g"

# Debian 12: dpkg knows /lib for one of them
PACKAGES="libcrypt1:amd64: /lib/x86_64-linux-gnu/libcrypt.so.1
libssl3:amd64: /usr/lib/x86_64-linux-gnu/libssl.so.3
libssl3:amd64: /usr/lib/x86_64-linux-gnu/libcrypto.so.3
zlib1g:amd64: /lib/x86_64-linux-gnu/libz.so.1"
check ".deb: a package with no t64" "$(depends)" "Depends: logrotate, libcrypt1, libssl3, zlib1g"

# riscv64: nginx names the loader too, and ldd writes it with no arrow
check ".deb: the loader is of libc: not named, not refused" \
    "$(NEEDED="libz.so.1 libc.so.6 ld-linux-riscv64-lp64d.so.1"
       LDD="	linux-vdso.so.1 (0x1)
	libz.so.1 => /lib/riscv64-linux-gnu/libz.so.1 (0x1)
	libc.so.6 => /lib/riscv64-linux-gnu/libc.so.6 (0x1)
	/lib/ld-linux-riscv64-lp64d.so.1 (0x1)"
       PACKAGES="zlib1g:riscv64: /usr/lib/riscv64-linux-gnu/libz.so.1"
       depends)" "Depends: logrotate, zlib1g"

# dpkg answers the diversion of /lib, and the package is the one of /usr/lib
check ".deb: a diverted library, in the language of the machine: its package" \
    "$(export DIVERTED="/lib/x86_64-linux-gnu/libz.so.1" LC_ALL="es_ES.UTF-8"
       NEEDED="libz.so.1"
       PACKAGES="zlib1g:amd64: /usr/lib/x86_64-linux-gnu/libz.so.1"
       depends 2>/dev/null)" "Depends: logrotate, zlib1g"

PACKAGES="libcrypt1:amd64: /usr/lib/x86_64-linux-gnu/libcrypt.so.1
zlib1g:amd64: /usr/lib/x86_64-linux-gnu/libz.so.1"
check ".deb: a library of no package: refused" "$(depends)" "refused"
check ".deb: a library of no package: named" "$(grep -c '/libssl.so.3, a file of no package' "${WORK}/err")" "1"

LDD="	libcrypt.so.1 => /lib/x86_64-linux-gnu/libcrypt.so.1 (0x1)
	libssl.so.3 => not found"
check ".deb: a library that is not here: refused" "$(depends)" "refused"
check ".deb: a library that is not here: named" "$(grep -c 'needs libssl.so.3, and this machine' "${WORK}/err")" "1"

NEEDED=""
check ".deb: a binary that says no library: refused" "$(depends)" "refused"

NEEDED="libcrypt.so.2 libssl.so.3 libc.so.6"
check ".rpm: each library with the name that rpm gives it, no libc" \
    "$(PATH="${STUBS}:${PATH}"; . "${WORK}/requires.sh"; webserver_requires /nginx | tr -s ' ' | paste -sd'|' -)" \
    "Requires: libcrypt.so.2()(64bit)|Requires: libssl.so.3()(64bit)"
NEEDED=""
check ".rpm: a binary that says no library: refused" \
    "$(PATH="${STUBS}:${PATH}"; . "${WORK}/requires.sh"; webserver_requires /nginx 2>/dev/null || echo refused)" "refused"

check ".deb: the control has them" "$(grep -c '^Depends: .*logrotate\${WEBSERVER_DEPENDS}$' "$DEB")" "1"
check ".rpm: the spec has them" "$(grep -c '^\${WEBSERVER_REQUIRES}$' "$RPM")" "1"

#
#   2. The install says it
#
NGINX="${WORK}/nginx"
printf '#!/bin/sh\necho "nginx version: x" >&2\n' > "$NGINX"
chmod 0755 "$NGINX"
stub logger 'echo "logger $*"'
stub setpriv 'if [ -n "${LOADER:-}" ]; then printf "%s\\n" "$LOADER" >&2; exit 127; fi
while [ "$1" != "--" ]; do shift; done; shift; exec "$@"'

for pk in deb rpm; do
    if [ "$pk" = "deb" ]; then
        src="$DEB"
    else
        src="$RPM"
    fi
    awk '/^# --- can the web server run on this node\? ---$/{f=1} f; f && /^fi$/{exit}' "$src" \
        | sed "s,/yuneta/bin/nginx/sbin/nginx,${NGINX},g" > "${WORK}/said.sh"
    check ".$pk: the question to the web server found" "$(grep -c '^if ' "${WORK}/said.sh")" "1"
    check ".$pk: the limit of time is of root, and nginx runs as yuneta with no terminal of root" \
        "$(tr -s ' \\\n' ' ' < "${WORK}/said.sh" | grep -cE 'exec timeout -k 2 10 setsid -w setpriv --reuid=yuneta --regid=yuneta --init-groups --reset-env -- [^ ]*nginx -v \) > "\$_web_file" 2>&1 < /dev/null')" "1"
    { echo "set -eu"; grep -m1 '^warn() {' "$src"; cat "${WORK}/said.sh"; echo "echo end"; } > "${WORK}/run.sh"

    LOADER="" PATH="${STUBS}:${PATH}" sh "${WORK}/run.sh" > "${WORK}/out" 2>&1
    check ".$pk, a web server that runs: nothing said" "$(cat "${WORK}/out")" "end"

    LOADER="nginx: libssl.so.3: cannot open shared object file" \
        PATH="${STUBS}:${PATH}" sh "${WORK}/run.sh" > "${WORK}/out" 2>&1
    check ".$pk, one that cannot run: the install goes on" "$(tail -n 1 "${WORK}/out")" "end"
    check ".$pk, one that cannot run: the cause said" \
        "$(grep -c 'WARNING: the web server cannot run on this node, .*libssl.so.3: cannot open' "${WORK}/out")" "1"

    LOADER="$(printf 'one\ntwo \033]0;title\007 three')" \
        PATH="${STUBS}:${PATH}" sh "${WORK}/run.sh" > "${WORK}/out" 2>&1
    check ".$pk, one that answers with control characters: only its text" \
        "$(sed -n 's/.*WARNING: the web server cannot run on this node, which serves NO web: //p' "${WORK}/out")" \
        "one two ]0;title three"

    LOADER='one \033]0;title\007 two' \
        PATH="${STUBS}:${PATH}" sh "${WORK}/run.sh" > "${WORK}/out" 2>&1
    check ".$pk, one that answers with an escape written as text: no escape on the terminal" \
        "$(sed -n 's/.*WARNING: the web server cannot run on this node, which serves NO web: //p' "${WORK}/out")" \
        "one 033]0;title007 two"

    # A program that does not end, leaves another one, and both keep the output
    printf '#!/bin/sh\ntrap "" TERM\nsleep 8 &\nsleep 8\nsleep 8\n' > "$NGINX"
    sed 's/timeout -k 2 10/timeout -k 1 1/' "${WORK}/run.sh" > "${WORK}/run3.sh"
    begin="$(date +%s)"
    LOADER="" PATH="${STUBS}:${PATH}" sh "${WORK}/run3.sh" > "${WORK}/out" 2>&1
    check ".$pk, one that does not end: the install goes on in time" \
        "$( [ "$(($(date +%s) - begin))" -lt 5 ] && tail -n 1 "${WORK}/out")" "end"
    check ".$pk, one that does not end: said" "$(grep -c 'serves NO web: exit code 137' "${WORK}/out")" "1"
    printf '#!/bin/sh\nwhile :; do echo 0123456789; done >&2\n' > "$NGINX"
    LOADER="" PATH="${STUBS}:${PATH}" sh "${WORK}/run3.sh" > "${WORK}/out" 2>&1
    check ".$pk, one that writes with no end: the install goes on" "$(tail -n 1 "${WORK}/out")" "end"
    check ".$pk, one that writes with no end: 500 characters at most" \
        "$( [ "$(sed -n 's/.*serves NO web: //p' "${WORK}/out" | wc -c)" -le 501 ] && echo short)" "short"
    printf '#!/bin/sh\necho "nginx version: x" >&2\n' > "$NGINX"

    { sed 's,^if \[ -x [^ ]* \],if [ -x /no/such/nginx ],' "${WORK}/run.sh"; } > "${WORK}/run2.sh"
    LOADER="x" PATH="${STUBS}:${PATH}" sh "${WORK}/run2.sh" > "${WORK}/out" 2>&1
    check ".$pk, a package with no web server: nothing said" "$(cat "${WORK}/out")" "end"
done

#
#   3. The wait of the unit
#
unit() {
    awk '/yuneta-webserver.service" <</{f=1; next} f && /^EOF$/{exit} f' "$1"
}
unit "$DEB" > "${WORK}/deb.service"
unit "$RPM" > "${WORK}/rpm.service"
check ".deb: the wait of the unit" \
    "$(grep -E '^Restart' "${WORK}/deb.service" | paste -sd' ' -)" \
    "Restart=on-failure RestartSec=2 RestartSteps=10 RestartMaxDelaySec=60"
check ".rpm: the wait of the unit" \
    "$(grep -E '^Restart' "${WORK}/rpm.service" | paste -sd' ' -)" "Restart=on-failure RestartSec=2"
for pk in deb rpm; do
    check ".$pk: no limit of starts" "$(grep -cE '^StartLimit' "${WORK}/$pk.service")" "0"
done

if [ "$FAILED" -ne 0 ]; then
    echo "FAILED"
    exit 1
fi
echo "All ok"
