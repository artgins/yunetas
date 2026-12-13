#!/bin/bash
#
#   restart-agent22 of the real agent, in a sandbox
#
#   The agent's 1991/1993 and its pid file are fixed in the binary, so it
#   runs in namespaces of its own (user, mount, network, pid): a tmpfs on
#   /yuneta, a passwd where uid 0 is `yuneta`, and a loopback nobody else
#   sees. /usr/bin/sudo is a stub that runs its command, and
#   /usr/bin/systemctl a stub that answers `show -p MainPID` with the pid
#   written in /yuneta/store/fake-systemctl/mainpid (0 without it), writes
#   each restart down in /yuneta/store/fake-systemctl/calls and exits with
#   the code of /yuneta/store/fake-systemctl/restart-rc (0 without it).
#   /yuneta/agent/yuneta_agent22 is the real agent22 binary: its
#   --print-role says its role and version. client.py asks restart-agent22
#   in each case; then the agent is stopped in order, and its log must have
#   no "system memory not free" (the gbmem audit of an orderly end), two
#   "agent22: restart queued", two "agent22: start queued" and one "sudo -n
#   systemctl restart FAILED".
#
#   Usage: run_test.sh <yuneta_agent binary> <yuneta_agent22 binary>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

#
#   What it needs
#
HERE=$(dirname "$(readlink -f "$0")")
AGENT="$1"
AGENT22="$2"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$AGENT22" ] || skip "no agent22 binary at '$AGENT22' (built by yunetas build)"
python3 -c "import websockets" 2>/dev/null || skip "python3 without the websockets module"
command -v ip >/dev/null || skip "no 'ip' command to bring up the loopback of the sandbox"
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"
for f in /usr/bin/sudo /usr/bin/systemctl; do
    [ -e "$f" ] || skip "no $f to put a stub on"
done

#
#   The version that agent22 says of itself: what restart-agent22 answers
#
VERSION=$("$AGENT22" --print-role 2>/dev/null | python3 -c 'import json,sys; print(json.load(sys.stdin)["version"])' 2>/dev/null)
[ -n "$VERSION" ] || skip "the agent22 binary does not say its version (--print-role)"

#
#   Sandbox
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$AGENT" "$WORK/yuneta_agent"
cp "$AGENT22" "$WORK/yuneta_agent22"
cp "$HERE/client.py" "$HERE/agent.json" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"
printf '#!/bin/sh\nif [ "$1" = "-n" ]; then\n    shift\nfi\nexec "$@"\n' > "$WORK/sudo"
cat > "$WORK/systemctl" <<'EOF'
#!/bin/sh
S=/yuneta/store/fake-systemctl
case "$1" in
    show)
        if [ -f "$S/mainpid" ]; then
            cat "$S/mainpid"
        else
            echo 0
        fi
        ;;
    restart)
        echo "$*" >> "$S/calls"
        if [ -f "$S/restart-rc" ]; then
            exit "$(cat "$S/restart-rc")"
        fi
        exit 0
        ;;
    *)
        echo "unexpected: $*" >> "$S/calls"
        exit 1
        ;;
esac
EOF
chmod 0755 "$WORK/sudo" "$WORK/systemctl"

unshare -rmn --pid --fork --mount-proc bash -c "
    ip link set lo up || exit 1
    mount -t tmpfs none /yuneta || exit 1
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    mount --bind '$WORK/sudo' /usr/bin/sudo || exit 1
    mount --bind '$WORK/systemctl' /usr/bin/systemctl || exit 1
    mkdir -p /yuneta/agent/certs /yuneta/agent/build-package /yuneta/realms/agent /yuneta/store/certs /yuneta/store/fake-systemctl /yuneta/bin
    cp '$WORK/yuneta_agent' /yuneta/agent/yuneta_agent
    cp '$WORK/yuneta_agent22' /yuneta/agent/yuneta_agent22
    cp '$WORK/agent.json' /yuneta/agent/yuneta_agent.json
    cd /yuneta/agent
    ulimit -c 0
    ./yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json > '$WORK/agent.log' 2>&1 &
    APID=\$!
    python3 -I '$WORK/client.py' '$VERSION'
    echo \"client exit code \$?\" > '$WORK/client.rc'
    kill -INT \$APID 2>/dev/null
    for i in \$(seq 1 150); do
        kill -0 \$APID 2>/dev/null || break
        sleep 0.1
    done
    if kill -0 \$APID 2>/dev/null; then
        echo 'the agent did not end in 15 s' >> '$WORK/client.rc'
        kill -9 \$APID
    fi
    wait \$APID
    echo \"agent exit code \$?\" >> '$WORK/client.rc'
"

#
#   Check
#
cat "$WORK/client.rc" 2>/dev/null
failed=0
if ! grep -q "^client exit code 0$" "$WORK/client.rc" 2>/dev/null; then
    echo "TEST FAILED: a case of the peer failed (see above)"
    failed=1
fi
if ! grep -q "^agent exit code 0$" "$WORK/client.rc" 2>/dev/null; then
    echo "TEST FAILED: the agent did not end in order"
    failed=1
fi
if grep -aq "system memory not free" "$WORK/agent.log"; then
    blocks=$(grep -ac '"msg": "mem-not-free"' "$WORK/agent.log")
    echo "TEST FAILED: the agent ended with memory not free ($blocks blocks)"
    failed=1
fi
expect_count() {
    local n
    n=$(grep -ac "$1" "$WORK/agent.log")
    if [ "$n" != "$2" ]; then
        echo "TEST FAILED: $n x \"$1\" in the log of the agent, expected $2"
        failed=1
    fi
}
expect_count '"agent22: restart queued"' 2
expect_count '"agent22: start queued"' 2
expect_count '"sudo -n systemctl restart FAILED"' 1
if [ $failed -ne 0 ]; then
    echo "---- agent log (errors and warnings) ----"
    grep -aE "ERROR|WARNING" "$WORK/agent.log" | cut -c1-600 | tail -40
    exit 1
fi
echo "TEST PASSED: restart-agent22 restarts the unit of agent22, starts it when it does not run, and refuses each case it must"
exit 0
