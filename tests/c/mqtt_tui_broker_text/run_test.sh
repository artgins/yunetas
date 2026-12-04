#!/bin/bash
#
#   mqtt_tui and the text of a broker: a broker written in python
#   (fake_broker.py) sends mqtt_tui a PUBLISH whose json payload holds C1
#   control characters and a DEL. mqtt_tui prints the message in its
#   terminal (a pty here) and none of them must reach it. Up to 7.33.0 they
#   did: json leaves them as they are, and a terminal can take a C1 control
#   as ESC + a letter (xterm: U+009B is ESC [).
#
#   The broker listens on 127.0.0.1:1810, so it runs in namespaces of its
#   own (user, mount, network): a loopback nobody else sees, and a passwd
#   where uid 0 is `yuneta` (mqtt_tui runs as yuneta only), with HOME in a
#   work dir.
#
#   Usage: run_test.sh <mqtt_tui binary>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

#
#   What it needs
#
HERE=$(dirname "$(readlink -f "$0")")
MQTT_TUI="$1"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$MQTT_TUI" ] || skip "no mqtt_tui binary at '$MQTT_TUI' (built by yunetas build)"
unshare -rmn true 2>/dev/null || skip "unprivileged namespaces not allowed here"

#
#   Sandbox
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$HERE/fake_broker.py" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"

timeout 50 unshare -rmn bash -c "
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    python3 -u -I '$WORK/fake_broker.py' '$MQTT_TUI' '$WORK'
"
rc=$?
if [ $rc -ne 0 ]; then
    echo "TEST FAILED: a control character of the broker reached the terminal of mqtt_tui (exit $rc)"
    exit 1
fi
echo "TEST PASSED: mqtt_tui printed the broker's message as text"
exit 0
