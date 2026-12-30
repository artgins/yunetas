#!/bin/bash
#
#   Test of packages/templates/yuneta-fail2ban against a fake root, with
#   stubs for fail2ban-client, systemctl, the firewalls, SELinux and the
#   package manager. Runs as a NORMAL user, never as root: the program takes
#   its test root only from a user that is not root.
#
#   The stub of fail2ban-client does what 1.1.0 does and matters here: one
#   jail that does not load refuses the whole configuration, a reload does
#   not give a new action to a running jail, and a ban whose command is not
#   there is counted and not applied.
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
PROGRAM="${PROGRAM:-${HERE}/../templates/yuneta-fail2ban}"
if ! WORK="$(mktemp -d)" || [ -z "$WORK" ] || [ ! -d "$WORK" ]; then
    echo "FAIL - cannot create a work directory" >&2
    exit 1
fi
trap 'rm -rf "$WORK"' EXIT

ROOT="${WORK}/root"
STUBS="${WORK}/stubs"
TOOLS="${WORK}/tools"
LIBEXEC="${WORK}/libexec"
FAKE="${WORK}/fake"             # the state of the fakes
LOG="${WORK}/calls.log"
OUT="${WORK}/out.log"
JAIL_D="${ROOT}/etc/fail2ban/jail.d"
ENABLED="${JAIL_D}/zz-yuneta-nginx-enabled.conf"
CUT_JAILS="${JAIL_D}/zz-yuneta-cut-open-connections.conf"
CUT_ACTION="${ROOT}/etc/fail2ban/action.d/yuneta-cut-open-connections.conf"
ACCESS_LOG="${ROOT}/yuneta/bin/nginx/logs/access.log"
STATE="${ROOT}/var/lib/yuneta/fail2ban"
FAILED=0

#
#   Only these tools of the machine: an nft or a dnf of its own would answer
#   for the ones that a case takes away
#
mkdir -p "$TOOLS"
for tool in awk basename bash cat chmod cmp cp date dirname env grep head install ls mkdir mktemp mv \
        paste rm rmdir sed seq sh sort tail touch tr wc; do
    if ! path="$(command -v "$tool")"; then
        echo "FAIL - no $tool in this machine" >&2
        exit 1
    fi
    ln -s "$path" "${TOOLS}/${tool}"
done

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
        sed 's/^/       | /' "$OUT"
        FAILED=1
    fi
}

stub() {    # path body
    printf '#!/bin/bash\necho "%s $*" >> "%s"\n%s\n' "$(basename "$1")" "$LOG" "$2" > "$1"
    chmod 0755 "$1"
}

there() {    # yes or no
    if [ -e "$1" ]; then
        echo yes
    else
        echo no
    fi
}

calls() {    # how many calls match the pattern
    grep -cE -- "$1" "$LOG"
}

said() {    # how many lines of the output have the text
    grep -cF -- "$1" "$OUT"
}

sum() {
    cat "$@" 2>&1 | cksum
}

f2b() {    # run the program; its exit in RC
    : > "$LOG"
    RC=0
    env YUNETA_FAIL2BAN_TEST_ROOT="$ROOT" PATH="${STUBS}:${TOOLS}" \
        "${LIBEXEC}/yuneta-fail2ban" "$@" > "$OUT" 2>&1 || RC=$?
}

reset() {    # a node of Debian 13, with the package and fail2ban running
    rm -rf "$ROOT" "$STUBS" "$FAKE" "$LIBEXEC"
    mkdir -p "$STUBS" "$FAKE/run" "$LIBEXEC" "$JAIL_D" "${ROOT}/etc/fail2ban/filter.d" \
        "${ROOT}/etc/fail2ban/action.d" "${ROOT}/etc/yuneta" "${ROOT}/run/systemd/system" \
        "$(dirname "$ACCESS_LOG")" "${ROOT}/var/log"
    : > "$LOG"
    : > "$ACCESS_LOG"
    : > "${ROOT}/var/log/fail2ban.log"
    : > "${ROOT}/etc/fail2ban/filter.d/yuneta-nginx-probe.conf"
    printf '[yuneta-nginx-probe]\nenabled = false\n[nginx-botsearch]\nenabled = false\n' \
        > "${JAIL_D}/yuneta-nginx.conf"
    printf '[sshd]\nenabled = true\n' > "${JAIL_D}/defaults-debian.conf"
    install -m 0755 "$PROGRAM" "${LIBEXEC}/yuneta-fail2ban"
    echo nftables > "$FAKE/action"
    : > "$FAKE/firewall"
    echo enabled > "$FAKE/state"
    echo enabled > "$FAKE/preset"
    echo "yuneta adm" > "$FAKE/groups"

    #
    #   fail2ban-client
    #
    cat > "${STUBS}/fail2ban-client" <<STUB
#!/bin/bash
echo "fail2ban-client \$*" >> "$LOG"
FAKE="$FAKE"; JAIL_D="$JAIL_D"; ACCESS_LOG="$ACCESS_LOG"; CUT_JAILS="$CUT_JAILS"; CUT_ACTION="$CUT_ACTION"
STUB
    cat >> "${STUBS}/fail2ban-client" <<'STUB'
configured() {
    cat "$JAIL_D"/*.conf | awk '
        /^\[/ { jail = substr($0, 2, length($0) - 2) }
        /^enabled *= *true/ { on[jail] = 1 }
        /^enabled *= *false/ { on[jail] = 0 }
        END { for (jail in on) { if (on[jail]) { print jail } } }' | sort
}
loads() {
    if grep -q '^broken' "$JAIL_D"/*.conf; then
        echo "ERROR Errors in jail 'broken'." >&2
        return 1
    fi
    if [ -e "$CUT_JAILS" ] && { [ ! -e "$CUT_ACTION" ] || [ -e "$FAKE/cut-refused" ]; }; then
        echo "ERROR Unable to read action 'yuneta-cut-open-connections'" >&2
        return 1
    fi
    if configured | grep -v '^sshd$' | grep -q . && [ ! -e "$ACCESS_LOG" ]; then
        echo "ERROR Have not found any log file" >&2
        return 1
    fi
}
actions() {    # the node's, and the one that the file of the cut adds
    if [ ! -e "$CUT_JAILS" ]; then
        cat "$FAKE/action"
    elif [ -e "$FAKE/own-action-wins" ]; then       # it is in jail.local
        cat "$FAKE/action"
    elif [ -e "$FAKE/own-action-lost" ]; then       # it is in jail.d/a.conf
        echo "firewallcmd-rich-rules yuneta-cut-open-connections"
    else
        echo "$(cat "$FAKE/action") yuneta-cut-open-connections"
    fi
}
apply() {    # the bans of a jail, when the command of its action is there
    if command -v nft >/dev/null; then
        while read -r ip; do
            echo "addr-set-$1 { $ip }" >> "$FAKE/firewall"
        done < "$FAKE/run/$1.banned"
    fi
}
start_jail() {
    actions > "$FAKE/run/$1.actions"
    touch "$FAKE/run/$1.banned"
    apply "$1"
}
case "$1" in
    -t)
        loads || exit 255
        echo "OK: configuration test is successful"
        ;;
    -d)
        loads || exit 255
        for jail in $(configured); do
            echo "['add', '$jail', 'auto']"
            for action in $(actions); do
                echo "['set', '$jail', 'addaction', '$action']"
            done
        done
        ;;
    ping)
        [ -e "$FAKE/running" ] || exit 255
        ;;
    reload)
        [ -e "$FAKE/running" ] || exit 255
        loads || exit 255
        if [ "${2:-}" = "--restart" ]; then
            start_jail "$3"
            exit 0
        fi
        for file in "$FAKE"/run/*.actions; do
            jail="$(basename "$file" .actions)"
            if [ -e "$file" ] && ! configured | grep -qx "$jail"; then
                rm -f "$FAKE/run/$jail."*
            fi
        done
        for jail in $(configured); do
            if [ ! -e "$FAKE/run/$jail.actions" ]; then
                start_jail "$jail"
            fi
        done
        ;;
    status)
        [ -e "$FAKE/running" ] && [ -e "$FAKE/run/$2.actions" ] || exit 255
        ;;
    get)
        [ -e "$FAKE/running" ] && [ -e "$FAKE/run/$2.actions" ] || exit 255
        case "$3" in
            actions)
                echo "The jail $2 has the following actions:"
                tr ' ' ',' < "$FAKE/run/$2.actions" | sed 's/,/, /g'
                ;;
            banip)
                cat "$FAKE/run/$2.banned"
                ;;
            logpath)
                echo '`- /yuneta/bin/nginx/logs/access.log'
                ;;
        esac
        ;;
esac
exit 0
STUB
    chmod 0755 "${STUBS}/fail2ban-client"

    #
    #   The rest of the machine
    #
    stub "${STUBS}/systemctl" "FAKE='$FAKE'"'
case "$1" in
    is-active)
        case "$3" in
            fail2ban)
                [ -e "$FAKE/running" ]
                ;;
            firewalld)
                [ -e "$FAKE/firewalld-runs" ]
                ;;
        esac
        exit $?
        ;;
    show)
        case "$3" in
            UnitFileState)
                cat "$FAKE/state"
                ;;
            UnitFilePreset)
                cat "$FAKE/preset"
                ;;
        esac
        ;;
    enable)
        echo enabled > "$FAKE/state"
        if [ "$2" = "--now" ]; then
            touch "$FAKE/running"
            fail2ban-client reload
        fi
        ;;
esac'
    stub "${STUBS}/nft" "cat '$FAKE/firewall'"
    stub "$FAKE/conntrack" ':'
    stub "${STUBS}/ss" ':'
    stub "${STUBS}/apt-get" "FAKE='$FAKE'; STUBS='$STUBS'"'
for name in "$@"; do
    case "$name" in
        nftables)
            mv "$FAKE/nft" "$STUBS/nft"
            ;;
        conntrack)
            mv "$FAKE/conntrack" "$STUBS/conntrack"
            ;;
        fail2ban)
            mv "$FAKE/fail2ban-client" "$STUBS/fail2ban-client"
            touch "$FAKE/running"
            fail2ban-client reload
            ;;
    esac
done'
    printf '#!/bin/bash\ncase "$1" in\n    -nG)\n        cat "%s"\n        ;;\n    *)\n        echo 1000\n        ;;\nesac\n' \
        "$FAKE/groups" > "${STUBS}/id"
    chmod 0755 "${STUBS}/id"
    stub "${LIBEXEC}/install-probe-ban-escalation.sh" "if [ \"\${1:-}\" = '--remove' ]; then rm -f '${JAIL_D}/zz-yuneta-nginx-escalation.conf'; else echo '# escalation' > '${JAIL_D}/zz-yuneta-nginx-escalation.conf'; fi"
    stub "${LIBEXEC}/make-fail2ban-log-readable.sh" ':'
    touch "$FAKE/running"
    PATH="${STUBS}:${TOOLS}" fail2ban-client reload
}

#
#   1. A first install
#
reset
f2b setup --installing
check "first install: exit" "$RC" "0"
check "first install: the two jails run" \
    "$(there "$FAKE/run/yuneta-nginx-probe.actions") $(there "$FAKE/run/nginx-botsearch.actions")" "yes yes"
check "first install: the path of the log is literal" \
    "$(grep -c '^logpath = /yuneta/bin/nginx/logs/access.log$' "$ENABLED")" "2"
check "first install: the bans grow" "$(calls '^install-probe-ban-escalation.sh')" "1"
check "first install: yuneta can read the log" "$(calls '^make-fail2ban-log-readable.sh')" "1"
check "first install: what it put is noted" "$(ls "$STATE" | paste -sd ' ')" "escalation jails log service"
BEFORE="$(sum "$JAIL_D"/*)"
f2b setup --installing
check "an upgrade: exit" "$RC" "0"
check "an upgrade changes no file" "$(sum "$JAIL_D"/*)" "$BEFORE"
check "an upgrade restarts no jail" "$(calls 'reload --restart')" "0"
f2b check
check "check: right" "$RC" "0"
check "check changes nothing" "$(calls 'fail2ban-client reload|systemctl enable|apt-get')" "0"

#
#   2. No access.log
#
reset
rm "$ACCESS_LOG"
f2b setup --installing
check "no access.log: exit" "$RC" "0"
check "no access.log: made" "$(there "$ACCESS_LOG")" "yes"
reset
printf '[nginx-botsearch]\nenabled = true\n[yuneta-nginx-probe]\nenabled = true\n' > "$ENABLED"
rm "$ACCESS_LOG"
f2b setup
check "no access.log and a jail on: corrected" "$RC $(there "$ACCESS_LOG")" "0 yes"

#
#   3. The node has its own word on the jails
#
reset
printf '[yuneta-nginx-probe]\nenabled = true\nignoreip = 192.0.2.0/24\n' > "$ENABLED"
BEFORE="$(sum "$ENABLED")"
f2b setup
check "a file of the node: exit" "$RC" "0"
check "a file of the node stays as it is" "$(sum "$ENABLED")" "$BEFORE"
check "a file of the node: the other jail stays off" "$(there "$FAKE/run/nginx-botsearch.actions")" "no"
reset
printf '[yuneta-nginx-probe]\nenabled = true\n[nginx-botsearch]\nenabled = true\n' > "${JAIL_D}/zz-own.conf"
f2b setup
check "jails on in another file: no file is added" "$RC $(there "$ENABLED")" "0 no"
check "jails on in another file: they run" "$(there "$FAKE/run/nginx-botsearch.actions")" "yes"
reset
printf '[nginx-botsearch]\nenabled = false\n' > "${JAIL_D}/own.conf"
f2b setup --installing
check "a jail off in another file: no file is added" "$RC $(there "$ENABLED") $(said 'the node keeps off')" "0 no 1"

#
#   4. A configuration that does not load
#
reset
printf 'broken\n' > "${JAIL_D}/broken.conf"
f2b setup --installing
check "a broken configuration: exit" "$RC" "1"
check "a broken configuration: no file is added" "$(there "$ENABLED")" "no"
check "a broken configuration: fail2ban is not touched" "$(calls 'reload|systemctl enable')" "0"

#
#   5. The ban command is not there
#
reset
mv "${STUBS}/nft" "$FAKE/nft"
echo 192.0.2.55 > "$FAKE/run/sshd.banned"
f2b setup --installing
check "no nft, in an install: exit" "$RC" "3"
check "no nft, in an install: said" "$(said 'WARNING: the ban actions need a command of nftables')" "1"
check "no nft, in an install: no package manager" "$(calls '^apt-get')" "0"
check "no nft, in an install: the jails are on" "$(there "$FAKE/run/yuneta-nginx-probe.actions")" "yes"
f2b check
check "no nft: check fails" "$RC" "1"
f2b setup
check "no nft, by hand: exit" "$RC" "0"
check "no nft, by hand: installed" "$(calls '^apt-get install -y -q nftables$')" "1"
check "no nft, by hand: the old ban is applied" "$(grep -c 'addr-set-sshd { 192.0.2.55 }' "$FAKE/firewall")" "1"
check "only the jail with bans is restarted" "$(calls 'reload --restart')" "1"

#
#   6. A running jail with another action than its configuration
#
reset
f2b setup
echo "nftables yuneta-cut-open-connections" > "$FAKE/action"
mv "$FAKE/conntrack" "${STUBS}/conntrack"
f2b check
check "another action: check fails" "$RC" "1"
f2b setup
check "another action: exit" "$RC" "0"
check "another action: the three jails are restarted" "$(calls 'reload --restart')" "3"

#
#   7. firewalld
#
reset
rm "$FAKE/running"
echo disabled > "$FAKE/state"
echo disabled > "$FAKE/preset"
echo firewallcmd-rich-rules > "$FAKE/action"
stub "${STUBS}/firewall-cmd" ':'
f2b setup --installing
check "firewalld stopped: exit" "$RC" "3"
check "firewalld stopped: fail2ban enabled, not started" "$(cat "$FAKE/state") $(there "$FAKE/running")" "enabled no"
touch "$FAKE/firewalld-runs"
f2b setup --installing
check "firewalld runs: the next install starts fail2ban" "$RC $(there "$FAKE/running")" "0 yes"

#
#   7b. A ban of firewalld also cuts the connections that are open
#
firewalld_node() {
    reset
    echo firewallcmd-rich-rules > "$FAKE/action"
    stub "${STUBS}/firewall-cmd" ':'
    touch "$FAKE/firewalld-runs"
    PATH="${STUBS}:${TOOLS}" fail2ban-client reload --restart sshd
}
both_files() {
    echo "$(there "$CUT_JAILS") $(there "$CUT_ACTION")"
}
f2b check
check "the cut: nftables cuts by itself, nothing is added" "$(both_files)" "no no"
firewalld_node
f2b setup --installing
check "the cut, an install with no conntrack: said, nothing added" \
    "$RC $(both_files) $(said 'That needs conntrack') $(calls '^apt-get')" "0 no no 1 0"
f2b check
check "the cut, not there: check says it, and it is no error" "$RC $(said 'do not cut the connections')" "0 1"
f2b setup
check "the cut, by hand: conntrack installed" "$RC $(calls '^apt-get install -y -q conntrack$')" "0 1"
check "the cut, by hand: the two files" "$(both_files)" "yes yes"
check "the cut, by hand: after the ban action, in the jails that run" \
    "$(cat "$FAKE"/run/*.actions | sort | uniq -c | sed 's/^ *//')" "3 firewallcmd-rich-rules yuneta-cut-open-connections"
firewalld_node
mv "$FAKE/conntrack" "${STUBS}/conntrack"
rm "${STUBS}/ss"
f2b setup --installing
check "the cut, an install with no ss: said, nothing added" \
    "$RC $(both_files) $(said 'That needs iproute2')" "0 no no 1"
stub "${STUBS}/ss" ':'
f2b setup --installing
check "the cut, an install with conntrack: exit and files" "$RC $(both_files)" "0 yes yes"
rm "${STUBS}/ss"
f2b check
check "the cut, ss is taken away: check says it" "$RC $(said 'need a command of iproute2')" "1 1"
stub "${STUBS}/ss" ':'
BEFORE="$(sum "$JAIL_D"/* "$CUT_ACTION")"
f2b setup --installing
check "the cut, an upgrade: no file changes, no jail restarts" \
    "$RC $(sum "$JAIL_D"/* "$CUT_ACTION") $(calls 'reload --restart')" "0 $BEFORE 0"
sed -i 's/^actionstop =$/actionstop = old/' "$CUT_ACTION"
f2b setup --installing
check "the cut, a newer package corrects its action" "$RC $(sum "$JAIL_D"/* "$CUT_ACTION")" "0 $BEFORE"
rm "$CUT_JAILS"
f2b setup --installing
check "the cut, taken away: an install does not put it" "$RC $(both_files)" "0 no yes"
f2b setup
check "the cut, taken away: setup by hand puts it" "$RC $(both_files)" "0 yes yes"
f2b remove
check "the cut, remove: the two files go" "$RC $(both_files)" "0 no no"
#   The files of the node, with no mark of ours, are the node's
firewalld_node
mv "$FAKE/conntrack" "${STUBS}/conntrack"
printf '[Definition]\nactionban = own\n' > "$CUT_ACTION"
printf '[DEFAULT]\naction = own\n' > "$CUT_JAILS"
BEFORE="$(sum "$CUT_JAILS" "$CUT_ACTION")"
f2b setup
check "the cut, files of the node: they stay" "$RC $(sum "$CUT_JAILS" "$CUT_ACTION")" "0 $BEFORE"
f2b remove
check "the cut, remove: the files of the node stay" "$(sum "$CUT_JAILS" "$CUT_ACTION")" "$BEFORE"
#   The node has an action of its own: ours would do nothing, or take it away
for own in wins lost; do
    firewalld_node
    mv "$FAKE/conntrack" "${STUBS}/conntrack"
    echo "firewallcmd-rich-rules sendmail-whois" > "$FAKE/action"
    touch "$FAKE/own-action-$own"
    PATH="${STUBS}:${TOOLS}" fail2ban-client reload --restart sshd
    f2b setup --installing
    check "the cut, an own action that $own: the jails stay, and it is said" \
        "$RC $(both_files) $(said "This node has an 'action' of its own")" "0 no yes 1"
    check "the cut, an own action that $own: it goes on" \
        "$(cat "$FAKE"/run/*.actions | sort | uniq -c | sed 's/^ *//')" "3 firewallcmd-rich-rules sendmail-whois"
    f2b setup --installing
    check "the cut, an own action that $own: an upgrade does not say it again" "$RC $(said "of its own")" "0 0"
done
firewalld_node
mv "$FAKE/conntrack" "${STUBS}/conntrack"
f2b setup
printf '[other]\naction = yuneta-cut-open-connections\n' > "${JAIL_D}/own.conf"
f2b remove
check "the cut, remove: an action that the node names stays" "$(both_files) $(said 'names it')" "no yes 1"
#   fail2ban refuses the configuration with the file of ours: that is not an
#   'action' of the node, and the next setup tries again
firewalld_node
mv "$FAKE/conntrack" "${STUBS}/conntrack"
touch "$FAKE/cut-refused"
f2b setup --installing
check "the cut, a configuration refused with it: an error, and nothing stays" \
    "$RC $(both_files) $(said 'refuses its configuration with') $(said "of its own")" "1 no no 1 0"
rm "$FAKE/cut-refused"
f2b setup --installing
check "the cut, after that: it is put" "$RC $(both_files)" "0 yes yes"

#
#   7c. The command of the cut, with no network (test-fail2ban-cut.sh runs it
#   on real connections)
#
cut_command() {     # what ss writes to stderr, what conntrack writes, its exit, the address
    stub "${STUBS}/ss" "echo an-open-socket; printf '%s' '$1' >&2"
    stub "${STUBS}/conntrack" "echo '$2' >&2; exit $3"
    : > "$LOG"
    RC=0
    local address="${4-2001:db8::7}" command
    command="$(sed -n '/^actionban = /,/^actionunban/p' "$CUT_ACTION" \
        | sed -e 's/^actionban = //' -e '/^actionunban/d')"
    env PATH="${STUBS}:${TOOLS}" sh -c "${command//<ip>/"$address"}" > "$OUT" 2>&1 || RC=$?
}
NONE="conntrack v1.4.8 (conntrack-tools): 0 flow entries have been deleted."
cut_command "" "conntrack v1.4.8 (conntrack-tools): 2 flow entries have been deleted." 0
check "the command of the cut: ss first, then conntrack" "$RC $(tr '\n' '|' < "$LOG")" \
    "0 ss -K -H -t dst [2001:db8::7]|conntrack -D -s 2001:db8::7|"
check "the command of the cut: nothing said" "$(wc -c < "$OUT")" "0"
cut_command "" "$NONE" 1
check "the command of the cut, no connection open: no error" "$RC $(wc -c < "$OUT")" "0 0"
cut_command "SOCK_DESTROY answers: Operation not permitted" "$NONE" 1
check "the command of the cut, ss cannot close: an error, and conntrack runs" \
    "$RC $(said 'ss -K: SOCK_DESTROY answers') $(calls '^conntrack')" "1 1 1"
cut_command "" "conntrack v1.4.8 (conntrack-tools): Operation failed: Operation not permitted" 1
check "the command of the cut, conntrack fails: an error" "$RC $(said 'Operation failed')" "1 1"
for address in "" "0.0.0.0/0" "::/0" "10.0.0.0/8" "192.0.2.7 or src 0.0.0.0/0" "a.host" \
        $'192.0.2.7\na.host'; do
    cut_command "" "$NONE" 1 "$address"
    check "the command of the cut, '$address': an error, and nothing is closed" \
        "$RC $(said 'its open connections stay') $(wc -c < "$LOG")" "1 1 0"
done
for address in "192.0.2.7" "192.0.2.0/24" "2001:db8::/64" "::ffff:192.0.2.7"; do
    cut_command "" "$NONE" 1 "$address"
    check "the command of the cut, $address: closed" "$RC $(tr '\n' '|' < "$LOG")" \
        "0 ss -K -H -t dst [$address]|conntrack -D -s $address|"
done

#
#   8. What the operator takes away
#
reset
f2b setup --installing
rm "$ENABLED" "${JAIL_D}/zz-yuneta-nginx-escalation.conf"
f2b setup --installing
check "jails taken away: exit" "$RC" "0"
check "jails taken away: an install does not put them" "$(there "$ENABLED")" "no"
check "escalation taken away: an install does not put it" "$(calls '^install-probe-ban-escalation.sh')" "0"
f2b setup
check "jails taken away: setup by hand puts them" "$RC $(there "$ENABLED")" "0 yes"
check "escalation taken away: setup by hand puts it" "$(calls '^install-probe-ban-escalation.sh')" "1"
rm "$FAKE/running"
f2b setup --installing
check "stopped by the operator: an install leaves it" "$RC $(there "$FAKE/running")" "0 no"
reset
rm "$FAKE/running"
echo disabled > "$FAKE/state"
f2b setup --installing
check "disabled before the package: an install leaves it" "$RC $(there "$FAKE/running")" "0 no"
echo masked > "$FAKE/state"
f2b setup
check "masked: setup by hand leaves it" "$RC $(there "$FAKE/running")" "0 no"

#
#   9. The mark, no fail2ban, no systemd
#
reset
touch "${ROOT}/etc/yuneta/no-fail2ban-setup"
f2b setup
check "the mark: nothing done" "$RC $(there "$ENABLED") $(there "$STATE")" "0 no no"
reset
mv "${STUBS}/fail2ban-client" "$FAKE/fail2ban-client"
rm "$FAKE/running"
f2b setup --installing
check "no fail2ban, in an install: nothing done" "$RC $(there "$ENABLED") $(calls '^apt-get')" "0 no 0"
f2b setup
check "no fail2ban, by hand: installed and set up" "$RC $(there "$ENABLED")" "0 yes"
reset
rmdir "${ROOT}/run/systemd/system"
f2b setup --installing
check "no systemd: nothing done" "$RC $(there "$ENABLED")" "0 no"

#
#   10. The groups of yuneta are the operator's
#
reset
echo "yuneta" > "$FAKE/groups"
f2b setup --installing
check "yuneta not in adm: an install does not add it" "$RC $(calls '^make-fail2ban-log-readable.sh')" "0 0"
f2b setup
check "yuneta not in adm: setup by hand adds it" "$RC $(calls '^make-fail2ban-log-readable.sh')" "0 1"

#
#   11. The files of the node
#
reset
NODE="${WORK}/node"
rm -rf "$NODE"
mkdir -p "$NODE/jail.d" "$NODE/action.d"
printf '[yuneta-nginx-probe]\nenabled = true\nignoreip = 192.0.2.0/24\n' > "$NODE/jail.d/zz-yuneta-nginx-enabled.conf"
printf '[Definition]\n' > "$NODE/action.d/own.local"
f2b setup --node-files "$NODE"
check "files of the node: exit" "$RC" "0"
check "files of the node: installed" "$(grep -c 192.0.2.0 "$ENABLED") $(there "${ROOT}/etc/fail2ban/action.d/own.local")" "1 yes"
BEFORE="$(sum "$ENABLED")"
printf 'broken\n' > "$NODE/jail.d/zz-yuneta-nginx-enabled.conf"
printf '[own]\n' > "$NODE/jail.d/own.conf"
f2b setup --node-files "$NODE"
check "files that do not load: exit" "$RC" "1"
check "files that do not load: the previous ones are back" "$(sum "$ENABLED")" "$BEFORE"
check "files that do not load: the new ones go" "$(there "${JAIL_D}/own.conf")" "no"
check "files that do not load: no copy is left" "$(ls "$JAIL_D" | grep -c '\.bak-')" "0"
rm "$NODE/jail.d/own.conf"
ln -s /etc/passwd "$NODE/jail.d/own.conf"
f2b setup --node-files "$NODE"
check "a link is refused" "$RC $(there "${JAIL_D}/own.conf")" "1 no"
f2b setup --node-files "${WORK}/nothere"
check "no directory: usage" "$RC" "2"
f2b setup --installing --node-files "$NODE"
check "--installing with files of the node: usage" "$RC" "2"
f2b
check "no command: usage" "$RC" "2"

#
#   12. SELinux
#
reset
stub "${STUBS}/getenforce" 'echo Enforcing'
stub "${STUBS}/matchpathcon" 'echo system_u:object_r:default_t:s0'
stub "${STUBS}/semanage" ':'
stub "${STUBS}/restorecon" ':'
f2b setup --installing
check "SELinux: the logs are labelled" "$RC $(calls '^semanage fcontext -a -t var_log_t') $(calls '^restorecon -R')" "0 1 1"
stub "${STUBS}/matchpathcon" 'echo system_u:object_r:var_log_t:s0'
f2b setup --installing
check "SELinux: the rule is written one time" "$RC $(calls '^semanage')" "0 0"

#
#   13. The removal of the package
#
f2b remove
check "remove: exit" "$RC" "0"
check "remove: the jails, the escalation and the state go" \
    "$(there "$ENABLED") $(there "${JAIL_D}/zz-yuneta-nginx-escalation.conf") $(there "$(dirname "$STATE")")" "no no no"
check "remove: the rule of SELinux goes" "$(calls '^semanage fcontext -d')" "1"
check "remove: sshd stays, the web jails go" \
    "$(there "$FAKE/run/sshd.actions") $(there "$FAKE/run/yuneta-nginx-probe.actions")" "yes no"
reset
printf '[yuneta-nginx-probe]\nenabled = true\n' > "$ENABLED"
f2b remove
check "remove: a file of the node stays, and it is said" \
    "$(there "$ENABLED") $(said 'keeps the jail yuneta-nginx-probe on')" "yes 1"
reset
stub "${STUBS}/getenforce" 'echo Enforcing'
stub "${STUBS}/matchpathcon" 'echo system_u:object_r:default_t:s0'
stub "${STUBS}/semanage" ':'
stub "${STUBS}/restorecon" ':'
f2b setup --installing
check "remove, fail2ban purged before: there is something to take away" \
    "$(there "${JAIL_D}/zz-yuneta-nginx-escalation.conf")" "yes"
mv "${STUBS}/fail2ban-client" "$FAKE/fail2ban-client"
f2b remove
check "remove, fail2ban purged before: the escalation and the rule of SELinux go" \
    "$RC $(there "${JAIL_D}/zz-yuneta-nginx-escalation.conf") $(there "${ROOT}/etc/fail2ban/fail2ban.d/yuneta-ban-history.conf") $(calls '^semanage fcontext -d')" \
    "0 no no 1"

if [ "$FAILED" -ne 0 ]; then
    echo "FAILED"
    exit 1
fi
echo "all ok"
