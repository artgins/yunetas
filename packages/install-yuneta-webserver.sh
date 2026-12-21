#!/bin/bash
#
#   install-yuneta-webserver.sh -- the programs of root of the web server and
#   of the certificates (7.34.48+), on a node that does not install the
#   package
#
#   The .deb / .rpm of 7.34.48+ install two programs of root:
#
#     /usr/libexec/yuneta/yuneta-webserver   what the unit
#                 yuneta-webserver.service runs: nginx as the user of the
#                 agents when its configuration allows it, else as root.
#     /usr/libexec/yuneta/node-certs         the root half of the
#                 certificate commands of the agent (issue-cert,
#                 renew-certs, delete-cert, set-certbot-credentials, ...).
#
#   A node that builds from source keeps the package of its setup. Its unit
#   runs /yuneta/bin/yuneta-webserver, so nginx always runs as root, and it
#   has neither program. Then the agent refuses to write the configuration
#   of the web server, and its certificate commands do not run. This script
#   does by hand what the package does, and nothing else:
#
#     1. installs templates/yuneta-webserver and templates/node-certs as
#        /usr/libexec/yuneta/<name>, root's, 0755 (restorecon where SELinux
#        runs: /usr/libexec is bin_t). A program that differs from the one
#        of this checkout is replaced;
#     2. makes yuneta-webserver.service run /usr/libexec/yuneta/yuneta-webserver:
#        a drop-in
#        /etc/systemd/system/yuneta-webserver.service.d/zz-yuneta-webserver.conf,
#        unless the unit itself already does (the unit of the package of
#        7.34.48+). The drop-in also sets OOMPolicy=continue, as the unit of
#        the package does since 7.34.23;
#     3. says which user nginx runs as now, and which user it will run as
#        after a restart (`yuneta-webserver test`).
#
#   It does NOT restart the web server: a restart cuts the sites for a
#   moment. It says the command. Run it again after a pull of the SDK that
#   changes one of the two programs (the CHANGELOG says it).
#
#   IDEMPOTENT: each step writes only what differs. A second run changes
#   nothing and says so.
#
#   Usage:
#       sudo packages/install-yuneta-webserver.sh            install / check
#       sudo packages/install-yuneta-webserver.sh -n         say what it would do
#
#   Exit: 0 done (changed or not), 1 failed, 2 usage.
#
#   Copyright (c) 2026, ArtGins.
#
set -u

DRY_RUN=0
case "${1:-}" in
    "")
        ;;
    -n|--dry-run)
        DRY_RUN=1
        ;;
    -h|--help)
        sed -n '2,/^#   Copyright/p' "$0" | sed 's/^#\{1\} \{0,1\}//'
        exit 0
        ;;
    *)
        echo "usage: $0 [-n|--dry-run]" >&2
        exit 2
        ;;
esac

if [ "$(id -u)" != "0" ]; then
    echo "[-] Run it as root: the unit and /usr/libexec are root's" >&2
    exit 1
fi

TEMPLATES="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/templates"
PROGRAMS="yuneta-webserver node-certs"
DST_DIR="/usr/libexec/yuneta"
WEBSERVER="${DST_DIR}/yuneta-webserver"
UNIT="yuneta-webserver.service"
DROPIN_DIR="/etc/systemd/system/${UNIT}.d"
DROPIN="${DROPIN_DIR}/zz-yuneta-webserver.conf"
DROPIN_BODY="# Written by packages/install-yuneta-webserver.sh: what the package's unit
# carries since 7.34.48, for a node that builds from source.
[Service]
ExecStart=
ExecStart=${WEBSERVER} run
OOMPolicy=continue
"

for program in $PROGRAMS; do
    if [ ! -s "${TEMPLATES}/${program}" ]; then
        echo "[-] Missing ${TEMPLATES}/${program}: run this from a yunetas checkout of 7.34.48 or later" >&2
        exit 1
    fi
done

CHANGED=0
say() {
    echo "[i] $*"
}
act() {
    # A change: done, or only told in a dry run
    CHANGED=1
    if [ "$DRY_RUN" = "1" ]; then
        echo "[n] would: $*"
        return 1
    fi
    echo "[+] $*"
    return 0
}

#   The user of the master of nginx, as the unit runs it now
running_user() {
    local pid
    pid="$(systemctl show -p MainPID --value "$UNIT" 2>/dev/null || true)"
    if [ -n "$pid" ] && [ "$pid" != "0" ]; then
        ps -o user= -p "$pid" 2>/dev/null || true
    fi
}

#
#   1. The programs, root's
#
for program in $PROGRAMS; do
    src="${TEMPLATES}/${program}"
    dst="${DST_DIR}/${program}"
    if [ -f "$dst" ] && cmp -s "$src" "$dst" &&
            [ "$(stat -c '%u:%g %a' "$dst")" = "0:0 755" ]; then
        say "$dst is current"
        continue
    fi
    if act "install $dst (root:root 0755)"; then
        install -d -o root -g root -m 0755 "$DST_DIR" || exit 1
        install -o root -g root -m 0755 "$src" "$dst" || exit 1
    fi
done
if command -v selinuxenabled >/dev/null 2>&1 && selinuxenabled &&
        command -v restorecon >/dev/null 2>&1 && [ -d "$DST_DIR" ]; then
    if [ "$DRY_RUN" = "0" ]; then
        restorecon -R "$DST_DIR" || exit 1
    fi
    say "SELinux label: $(ls -Zd "$DST_DIR" 2>&1 | awk '{print $1}')"
fi

#
#   2. The unit runs it
#
UNIT_CHANGED=0
if ! command -v systemctl >/dev/null 2>&1 || [ ! -d /run/systemd/system ]; then
    say "no systemd: whatever starts the web server must run '$WEBSERVER run'"
else
    # A unit that does not exist answers an empty path, and no error
    if ! fragment="$(systemctl show -p FragmentPath --value "$UNIT")"; then
        echo "[-] systemctl show $UNIT failed" >&2
        exit 1
    fi
    if [ -z "$fragment" ] || [ ! -f "$fragment" ]; then
        echo "[-] No unit $UNIT: this node did not install the package at its setup." >&2
        echo "    See doc.yuneta.io/installation, the web server of a node." >&2
        exit 1
    fi
    if grep -q "^ExecStart=${WEBSERVER} " "$fragment"; then
        say "$UNIT: its unit already runs $WEBSERVER ($fragment)"
        if [ -f "$DROPIN" ] && act "remove $DROPIN (the unit does it)"; then
            rm -f "$DROPIN" || exit 1
            if ! rmdir --ignore-fail-on-non-empty "$DROPIN_DIR"; then
                echo "[!] cannot remove $DROPIN_DIR: left there, empty" >&2
            fi
            UNIT_CHANGED=1
        fi
    elif [ -f "$DROPIN" ] && [ "$(cat "$DROPIN")" = "$(printf '%s' "$DROPIN_BODY")" ]; then
        say "$UNIT: drop-in is current ($DROPIN)"
    elif act "write $DROPIN"; then
        install -d -o root -g root -m 0755 "$DROPIN_DIR" || exit 1
        printf '%s' "$DROPIN_BODY" > "$DROPIN" || exit 1
        chmod 0644 "$DROPIN" || exit 1
        UNIT_CHANGED=1
    fi
    if [ "$UNIT_CHANGED" = "1" ]; then
        systemctl daemon-reload || exit 1
        say "systemctl daemon-reload"
    fi
    say "$UNIT runs: $(systemctl show -p ExecStart --value "$UNIT" | sed -n 's/.*argv\[\]=\([^;]*\);.*/\1/p' | head -n1)"
fi

#
#   3. Who runs nginx, now and after a restart
#
NOW="$(running_user)"
say "nginx runs now as: ${NOW:-(not running)}"
if [ "$DRY_RUN" = "1" ]; then
    if [ "$CHANGED" = "0" ]; then
        say "nothing would change"
    fi
    exit 0
fi
if [ ! -x "$WEBSERVER" ]; then
    echo "[-] $WEBSERVER is not there" >&2
    exit 1
fi
NEXT="$("$WEBSERVER" test)"
say "nginx would run as: ${NEXT}"
if [ "$UNIT_CHANGED" = "1" ] || { [ -n "$NOW" ] && [ "$NOW" != "${NEXT%%:*}" ]; }; then
    echo "[!] The web server runs as before until it restarts. The restart cuts"
    echo "    the sites for a moment:"
    echo "      sudo systemctl restart $UNIT"
fi
if [ "$CHANGED" = "0" ]; then
    say "Nothing changed"
fi
exit 0
