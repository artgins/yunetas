#!/bin/bash
#
#   Test of the user `yuneta` and its groups in the install scripts of the
#   packages: the block of the postinst (.deb) and of the %post (.rpm) runs
#   with stubs for id, getent, adduser, useradd, usermod, groupadd and
#   gpasswd. Nothing of this machine changes. Runs as a NORMAL user.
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
LOG="${WORK}/calls.log"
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

for c in adduser useradd usermod groupadd gpasswd passwd install; do
    stub "$c" "echo \"$c \$*\" >> '$LOG'"
done
stub id 'if [ "${USER_THERE:-0}" = "1" ]; then echo 1000; exit 0; fi; exit 1'
# The groups of this box: the ones of GROUPS_THERE, and root with its members
stub getent 'case " ${GROUPS_THERE:-} root " in
    *" $2 "*)
        if [ "$2" = "root" ]; then
            echo "root:x:0:${ROOT_MEMBERS:-}"
        else
            echo "$2:x:100:"
        fi
        exit 0
        ;;
esac
exit 2'

#
#   The block of each package: from the creation of the user to the
#   configurations of the agents
#
awk '/DEBIAN\/postinst" <</{p=1} p && /^info\(\) \{/{f=1} f && /^# Ensure agent configs exist/{exit} f' "$DEB" > "${WORK}/deb.sh"
awk '/^%post$/{p=1} p && /^info\(\) \{/{f=1} f && /^# Ensure agent configs exist/{exit} f' "$RPM" > "${WORK}/rpm.sh"
for pk in deb rpm; do
    check ".$pk: the block of the user and its groups found" "$(grep -c '^for grp in ' "${WORK}/$pk.sh")" "1"
done

post() {    # flavour; env: USER_THERE, GROUPS_THERE, ROOT_MEMBERS, YUNETA_GROUPS, ...
    : > "$LOG"
    if [ "$1" = "deb" ]; then
        { echo "set -eu"; echo "ACTION=configure"; cat "${WORK}/deb.sh"; } > "${WORK}/run.sh"
        PATH="${STUBS}:${PATH}" sh "${WORK}/run.sh" > "${WORK}/out" 2>&1
    else
        { echo "set -u"; cat "${WORK}/rpm.sh"; } > "${WORK}/run.sh"
        PATH="${STUBS}:${PATH}" bash --posix "${WORK}/run.sh" > "${WORK}/out" 2>&1
    fi
}

added() {
    local g
    g="$(sed -n 's/^usermod -aG \(.*\) yuneta$/\1/p' "$LOG" | paste -sd' ' -)"
    echo "${g:-none}"
}

for pk in deb rpm; do
    if [ "$pk" = "deb" ]; then
        admin="sudo"
    else
        admin="wheel"
    fi
    export GROUPS_THERE="adm $admin docker dialout"

    USER_THERE=0 post "$pk"
    check ".$pk, a new user: 0" "$?" "0"
    check ".$pk, a new user: made" "$(grep -cE '^(adduser|useradd) ' "$LOG")" "1"
    check ".$pk, a new user: in the groups of the list that exist" "$(added)" "adm $admin dialout docker"

    USER_THERE=1 post "$pk"
    check ".$pk, the user was there: 0" "$?" "0"
    check ".$pk, the user was there: not made" "$(grep -cE '^(adduser|useradd) ' "$LOG")" "0"
    check ".$pk, the user was there: in no group more" "$(added)" "none"
    check ".$pk, the user was there: said" "$(grep -c "groups of 'yuneta' stay as they are" "${WORK}/out")" "1"

    YUNETA_GROUPS="dialout,docker,plotter" USER_THERE=1 post "$pk"
    check ".$pk, the user was there, YUNETA_GROUPS: those groups" "$(added)" "dialout docker"

    YUNETA_GROUPS="dialout,plotter" YUNETA_CREATE_MISSING_GROUPS=1 USER_THERE=1 post "$pk"
    check ".$pk, YUNETA_CREATE_MISSING_GROUPS: the missing one made" "$(grep -c '^groupadd plotter$' "$LOG")" "1"

    YUNETA_GROUPS="dialout" USER_THERE=0 post "$pk"
    check ".$pk, a new user, YUNETA_GROUPS: only those groups" "$(added)" "dialout"
done

#
#   The .rpm takes yuneta out of the group root (the packages up to 7.34.20),
#   unless YUNETA_GROUPS names root
#
ROOT_MEMBERS="yuneta" USER_THERE=1 post rpm
check ".rpm, yuneta in the group root: out" "$(grep -c '^gpasswd -d yuneta root$' "$LOG")" "1"
ROOT_MEMBERS="yuneta" USER_THERE=1 YUNETA_GROUPS="root,adm" post rpm
check ".rpm, yuneta in the group root, YUNETA_GROUPS names root: stays" "$(grep -c '^gpasswd ' "$LOG")" "0"
ROOT_MEMBERS="other" USER_THERE=1 post rpm
check ".rpm, yuneta not in the group root: nothing to do" "$(grep -c '^gpasswd ' "$LOG")" "0"

if [ "$FAILED" -ne 0 ]; then
    echo "FAILED"
    exit 1
fi
echo "all ok"
