#!/bin/bash
#
#   install-yuneta-root-programs.sh -- the programs of root of the package,
#   on a node that does not install the package
#
#   The .deb / .rpm install the programs of root of a node in
#   /usr/libexec/yuneta. A node that builds from source keeps the package of
#   its setup, so it has old copies of them, or none. This script installs
#   them from the checkout, as the package of this release does:
#
#     yuneta-webserver    what the unit yuneta-webserver.service runs (7.34.48):
#                         nginx as its own user yuneta-web (7.47.0), or as
#                         the user of the agents, when its configuration
#                         allows it, else as root
#     node-certs          the root half of the certificate commands of the
#                         agent (7.34.48): issue-cert, renew-certs, ...
#     install-package     the root half of `yunetas install-stored-package`,
#                         on a node with the mark allow-package-over-source
#                         (agent22 refuses a package on a source node)
#     yuneta-node-label, yuneta-label-print
#                         the label of a box, run by hand
#     yuneta-fail2ban     the jails of the web server in fail2ban (7.43.0),
#                         with install-probe-ban-escalation.sh and
#                         make-fail2ban-log-readable.sh of tools/fail2ban.
#                         The package runs it at the end of its install; here
#                         it is only installed: it says the command
#
#   Not yuneta-node-uuid nor yuneta-agent-cert: they make the identity of the
#   node, and their scripts (install-yuneta-node-uuid.sh,
#   install-yuneta-agent-cert.sh) run them too.
#
#   The steps:
#
#     1. each program as /usr/libexec/yuneta/<name>, root's, 0755
#        (restorecon where SELinux runs: /usr/libexec is bin_t). A program
#        that differs from the one of this checkout is replaced;
#     2. the system user yuneta-web, of the web server, when it is not there
#        (7.47.0), and the copy-certs.sh of this checkout in
#        /yuneta/store/certs, when the node has one: an older one closes
#        again the keys that the web server opened to yuneta-web. The hook
#        of certbot too, when the node has the one of an earlier package as
#        it came: up to 7.46.0 it ran `nginx -s reload` as root, and with it
#        the web server does not run as yuneta-web. A hook that somebody
#        changed stays, and the script says what to do;
#     3. yuneta-webserver.service runs /usr/libexec/yuneta/yuneta-webserver,
#        to start and to reload: a drop-in
#        /etc/systemd/system/yuneta-webserver.service.d/zz-yuneta-webserver.conf,
#        unless the unit itself already does (the unit of a package of
#        7.47.0+). The drop-in also sets OOMPolicy=continue, as the unit of
#        the package does since 7.34.23;
#     4. it says which user nginx runs as now, and after a restart
#        (`yuneta-webserver test`); whether the node takes a package (the
#        mark); and the tools of install-package that the node does not have.
#
#   It does NOT restart the web server (a restart cuts the sites for a
#   moment: it says the command), installs no package and changes no mark.
#   Run it again after a pull of the SDK that changes a program: the build of
#   the agent warns.
#
#   IDEMPOTENT: each step writes only what differs. A second run changes
#   nothing and says so.
#
#   Usage:
#       sudo packages/install-yuneta-root-programs.sh          install / check
#       sudo packages/install-yuneta-root-programs.sh -n       say what it would do
#
#   Exit: 0 done (changed or not), 1 failed, 2 usage.
#
#   Copyright (c) 2026-2027, ArtGins.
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

#   The same list as the check of yunos/c/yuno_agent/CMakeLists.txt
PROGRAMS="yuneta-webserver node-certs install-package yuneta-node-label yuneta-label-print yuneta-fail2ban"
F2B_PROGRAMS="install-probe-ban-escalation.sh make-fail2ban-log-readable.sh"
TEMPLATES="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/templates"
F2B_TOOLS="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../tools/fail2ban"
DST_DIR="/usr/libexec/yuneta"
WEBSERVER="${DST_DIR}/yuneta-webserver"
UNIT="yuneta-webserver.service"
DROPIN_DIR="/etc/systemd/system/${UNIT}.d"
DROPIN="${DROPIN_DIR}/zz-yuneta-webserver.conf"
DROPIN_BODY="# Written by packages/install-yuneta-root-programs.sh: what the package's unit
# carries since 7.34.48, for a node that builds from source.
[Service]
ExecStart=
ExecStart=${WEBSERVER} run
ExecReload=
ExecReload=${WEBSERVER} reload
OOMPolicy=continue
"
COPY_CERTS="/yuneta/store/certs/copy-certs.sh"
HOOK="/etc/letsencrypt/renewal-hooks/deploy/reload-certs"
#   The sha256 of the hooks of the earlier packages. A change of
#   templates/reload-certs adds the one that it replaces
#   (packages/tests/test-copy-certs.sh looks at it)
HOOKS_BEFORE="
1173ee7b8ebd91b59658cbca08acbfa4779c9b71d4c66d172dafc37fc18b3876
180531f9cbec0be03ef26591fb5994d6055f461fcd99c85917df692ad6302794
3d2d99761f9ed2bc2c1d31d0acf550a3db057add31064c0173e4901ff2df7d62
4f7932f755877d061062c8fdb8df975f57774f31cb2d7f3a9936ba0b111a1d45
52e67fee12e2f57c1687b7d349e4a10d9734b7ef0f241e3aa73256963e6baeda
67def5bdf00c03871cfacedcc6fac3b7641e295bd7d2dde60310f1653c271f10
7293728f775dd9bf7a94cd254b5ef542031c8a158e572da79633da3d53f03b67
829851567a61a49f956488d725f80702fa96e6310d4d5a835c86c5eeaa79b823
be7035186da3bc6cdfb1504d16817fa666d60a7a44b331fd68a7c9d199e50754
cd0cd0936e69c17684183f6f1c61b4029367d38a377c99a39a7b4b03596e94f1
d9813f52f54289db584f56c58030dca83dbe50ce60f6dcde2b4b9fd27d435776
e5501c1ca5473fc1ae6e9afd3b3ebc9458e876d2a76e76fc0cf1336a4e04054f
"
MARK="/etc/yuneta/allow-package-over-source"
SOURCE_DIR="/yuneta/development/yunetas"

for program in $PROGRAMS copy-certs.sh reload-certs; do
    if [ ! -s "${TEMPLATES}/${program}" ]; then
        echo "[-] Missing ${TEMPLATES}/${program}: run this from a yunetas checkout of 7.43.0 or later" >&2
        exit 1
    fi
done
for program in $F2B_PROGRAMS; do
    if [ ! -s "${F2B_TOOLS}/${program}" ]; then
        echo "[-] Missing ${F2B_TOOLS}/${program}: run this from a yunetas checkout of 7.43.0 or later" >&2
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

#   The hook of the node is one of an earlier package. A sha256 that could not
#   be made is an empty text, which is a line of HOOKS_BEFORE: no
is_hook_of_before() {
    local sum
    sum="$(sha256sum < "$HOOK" | cut -d' ' -f1)"
    [ "${#sum}" -eq 64 ] && printf '%s' "$HOOKS_BEFORE" | grep -qxF -- "$sum"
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
for program in $PROGRAMS $F2B_PROGRAMS; do
    src="${TEMPLATES}/${program}"
    case " $F2B_PROGRAMS " in
        *" $program "*)
            src="${F2B_TOOLS}/${program}"
            ;;
    esac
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
#   2. The user of the web server, and the copy of the certificates
#
if id -u yuneta-web >/dev/null 2>&1; then
    say "the user yuneta-web is there"
elif act "make the system user yuneta-web (the web server)"; then
    "$WEBSERVER" add-user || exit 1
fi
if [ ! -f "$COPY_CERTS" ] || [ -L "$COPY_CERTS" ]; then
    say "no $COPY_CERTS: this node copies no certificate of certbot"
elif cmp -s "${TEMPLATES}/copy-certs.sh" "$COPY_CERTS"; then
    say "$COPY_CERTS is current"
elif act "install $COPY_CERTS (of its user: a file of /yuneta)"; then
    # As the owner of the file: root writes nothing in /yuneta
    owner="$(stat -c %U "$COPY_CERTS")"
    if ! setsid -w setpriv --reuid="$owner" --regid="$(id -g "$owner")" --init-groups --reset-env -- \
            install -m 0755 /dev/stdin "$COPY_CERTS" < "${TEMPLATES}/copy-certs.sh"; then
        echo "[-] cannot write $COPY_CERTS as $owner" >&2
        exit 1
    fi
fi
if [ ! -f "$HOOK" ]; then
    say "no $HOOK: certbot tells nothing to this node"
elif cmp -s "${TEMPLATES}/reload-certs" "$HOOK"; then
    say "$HOOK is current"
elif is_hook_of_before; then
    if act "install $HOOK (the one there is of an earlier package, not changed)"; then
        # In a directory of its own, and then a rename: a full disk does not
        # leave the node with no hook, and certbot runs each file that it
        # finds in deploy/
        new="$(mktemp -d "$(dirname "$(dirname "$HOOK")")/.yuneta-XXXXXX")" || exit 1
        if ! install -o root -g root -m 0755 "${TEMPLATES}/reload-certs" "${new}/reload-certs" ||
                ! mv -f "${new}/reload-certs" "$HOOK"; then
            echo "[-] cannot install $HOOK: the one there stays" >&2
            rm -rf "$new"
            exit 1
        fi
        rmdir "$new"
    fi
else
    echo "[!] $HOOK (the hook of certbot, a configuration of this node) is not the"
    echo "    one of this checkout, and somebody changed it. Look at the difference, and"
    echo "    install it:"
    echo "      diff $HOOK ${TEMPLATES}/reload-certs"
    echo "      sudo install -m 0755 ${TEMPLATES}/reload-certs $HOOK"
    echo "    While it runs the nginx of /yuneta as root (nginx -s reload), the web"
    echo "    server does not run as yuneta-web."
fi

#
#   3. The unit of the web server runs its program
#
UNIT_CHANGED=0
HAS_UNIT=0
if ! command -v systemctl >/dev/null 2>&1 || [ ! -d /run/systemd/system ]; then
    say "no systemd: whatever starts the web server must run '$WEBSERVER run'"
else
    # A unit that does not exist answers an empty path, and no error
    if ! fragment="$(systemctl show -p FragmentPath --value "$UNIT")"; then
        echo "[-] systemctl show $UNIT failed" >&2
        exit 1
    fi
    if [ -z "$fragment" ] || [ ! -f "$fragment" ]; then
        say "$UNIT: no such unit on this node (see doc.yuneta.io/installation): the unit is left alone"
    else
        HAS_UNIT=1
        if grep -q "^ExecStart=${WEBSERVER} " "$fragment" &&
                grep -q "^ExecReload=${WEBSERVER} " "$fragment"; then
            say "$UNIT: its unit already runs $WEBSERVER ($fragment)"
            if [ -f "$DROPIN" ] && act "remove $DROPIN (the unit does it)"; then
                rm -f "$DROPIN" || exit 1
                if ! rmdir --ignore-fail-on-non-empty "$DROPIN_DIR"; then
                    echo "[!] cannot remove $DROPIN_DIR: left there, empty" >&2
                fi
                UNIT_CHANGED=1
            fi
        elif [ -f "$DROPIN" ] &&
                [ "$(grep -v '^#' "$DROPIN")" = "$(printf '%s' "$DROPIN_BODY" | grep -v '^#')" ]; then
            # Only its comment may differ: the one of install-yuneta-webserver.sh (7.34.50)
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
fi

#
#   4. What the operator must know
#
if [ "$HAS_UNIT" = "1" ]; then
    NOW="$(running_user)"
    say "nginx runs now as: ${NOW:-(not running)}"
    if [ "$DRY_RUN" = "0" ]; then
        NEXT="$("$WEBSERVER" test)"
        say "nginx would run as: ${NEXT}"
        if [ "$UNIT_CHANGED" = "1" ] || { [ -n "$NOW" ] && [ "$NOW" != "${NEXT%%:*}" ]; }; then
            echo "[!] The web server runs as before until it restarts. The restart cuts"
            echo "    the sites for a moment:"
            echo "      sudo systemctl restart $UNIT"
        fi
    fi
fi

if [ -d "${SOURCE_DIR}/kernel" ] && [ -e "${SOURCE_DIR}/.git" ]; then
    if [ -e "$MARK" ]; then
        say "this node builds from source and has $MARK:"
        say "  'yunetas install-stored-package' installs a package here (rebuild everything after it)"
    else
        say "this node builds from source, with no $MARK: it takes no package"
    fi
fi
if command -v fail2ban-client >/dev/null 2>&1; then
    say "fail2ban: to see that its bans work: sudo ${DST_DIR}/yuneta-fail2ban check"
    say "          to set up the jails of the web server: sudo ${DST_DIR}/yuneta-fail2ban setup"
fi
missing=""
for tool in systemd-run runuser curl; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        missing="${missing} ${tool}"
    fi
done
if ! { command -v dpkg-deb && command -v apt-get; } >/dev/null 2>&1 &&
        ! { command -v rpm && command -v dnf; } >/dev/null 2>&1; then
    missing="${missing} (dpkg-deb with apt-get, or rpm with dnf)"
fi
if [ -n "$missing" ]; then
    echo "[!] tools that install-package needs and this node does not have:${missing}"
fi

if [ "$CHANGED" = "0" ]; then
    say "Nothing changed"
elif [ "$DRY_RUN" = "1" ]; then
    say "nothing was changed (dry run)"
fi
exit 0
