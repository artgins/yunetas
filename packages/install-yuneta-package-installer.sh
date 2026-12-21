#!/bin/bash
#
#   install-yuneta-package-installer.sh -- the program of root that installs
#   a yuneta-agent package, on a node that does not install the package
#
#   The .deb / .rpm install /usr/libexec/yuneta/install-package (see
#   templates/install-package): the root half of install-package and
#   install-stored-package of yuneta_agent22, and of
#   `yunetas install-stored-package`. A node that builds from source keeps
#   the package of its setup, so it has an old copy of the program or none.
#
#   On such a node agent22 refuses a package by itself. The one that installs
#   a package there is `yunetas install-stored-package`, and only when the
#   node has the mark allow-package-over-source (`yunetas node-marks`). Then
#   it runs this program with `sudo -n`. This script does by hand what the
#   package does, and nothing else:
#
#     1. installs templates/install-package as
#        /usr/libexec/yuneta/install-package, root's, 0755 (restorecon where
#        SELinux runs: /usr/libexec is bin_t). A program that differs from
#        the one of this checkout is replaced;
#     2. says whether the node takes a package (the mark), and which tools
#        that the program needs are missing (systemd-run, runuser, curl, and
#        dpkg-deb with apt-get, or rpm with dnf).
#
#   It installs no package and changes no mark. Run it again after a pull of
#   the SDK that changes the program: the build of yuneta_agent22 warns.
#
#   IDEMPOTENT: it writes only what differs. A second run changes nothing and
#   says so.
#
#   Usage:
#       sudo packages/install-yuneta-package-installer.sh       install / check
#       sudo packages/install-yuneta-package-installer.sh -n    say what it would do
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
    echo "[-] Run it as root: /usr/libexec is root's" >&2
    exit 1
fi

SRC="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/templates/install-package"
DST_DIR="/usr/libexec/yuneta"
DST="${DST_DIR}/install-package"
MARK="/etc/yuneta/allow-package-over-source"
SOURCE_DIR="/yuneta/development/yunetas"

if [ ! -s "$SRC" ]; then
    echo "[-] Missing $SRC: run this from a yunetas checkout" >&2
    exit 1
fi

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

#
#   1. The program, root's
#
if [ -f "$DST" ] && cmp -s "$SRC" "$DST" &&
        [ "$(stat -c '%u:%g %a' "$DST")" = "0:0 755" ]; then
    say "$DST is current"
elif act "install $DST (root:root 0755)"; then
    install -d -o root -g root -m 0755 "$DST_DIR" || exit 1
    install -o root -g root -m 0755 "$SRC" "$DST" || exit 1
fi
if command -v selinuxenabled >/dev/null 2>&1 && selinuxenabled &&
        command -v restorecon >/dev/null 2>&1 && [ -e "$DST" ]; then
    if [ "$DRY_RUN" = "0" ]; then
        restorecon -R "$DST_DIR" || exit 1
    fi
    say "SELinux label: $(ls -Z "$DST" 2>&1 | awk '{print $1}')"
fi

#
#   2. Whether the node takes a package, and the tools of the program
#
if [ -d "${SOURCE_DIR}/kernel" ] && [ -e "${SOURCE_DIR}/.git" ]; then
    if [ -e "$MARK" ]; then
        say "this node builds from source and has $MARK:"
        say "  'yunetas install-stored-package' installs a package here (rebuild everything after it)"
    else
        say "this node builds from source, with no $MARK:"
        say "  a package is refused here ('yunetas node-marks set allow-package-over-source' to allow it)"
    fi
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
