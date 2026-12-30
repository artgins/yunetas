#!/bin/bash
#
#   ycommand and the answers of the agent's own requests (read-file,
#   read-binary-file, edit-config...): a peer written in python
#   (fake_agent.py) sends ycommand some it did not ask, and answers the
#   ones it asks. ycommand must act on the asked ones only. Up to 7.30.26
#   it wrote the content of any in ~/.yuneta/configs/.
#
#   The peer listens on 127.0.0.1:1991, so it runs in namespaces of its own
#   (user, mount, network): a loopback nobody else sees, and a passwd where
#   uid 0 is `yuneta` (ycommand runs as yuneta only), with HOME in a work
#   dir.
#
#   Usage: run_test.sh <ycommand binary> <ystats binary>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

#
#   What it needs
#
HERE=$(dirname "$(readlink -f "$0")")
YCOMMAND="$1"
YSTATS="$2"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$YCOMMAND" ] || skip "no ycommand binary at '$YCOMMAND' (built by yunetas build)"
[ -x "$YSTATS" ] || skip "no ystats binary at '$YSTATS' (built by yunetas build)"
unshare -rmn true 2>/dev/null || skip "unprivileged namespaces not allowed here"

#
#   Sandbox
#
#   In memory when it can: ycommand writes its history at each line, and a disk
#   that other tests keep busy stopped it for seconds
#
TMP=/dev/shm
if [ ! -w "$TMP" ]; then
    TMP=${TMPDIR:-/tmp}
fi
WORK=$(mktemp -d -p "$TMP")
trap 'rm -rf "$WORK"' EXIT
cp "$HERE/fake_agent.py" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"

timeout 220 unshare -rmn bash -c "
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    python3 -u -I '$WORK/fake_agent.py' '$YCOMMAND' '$WORK' '$YSTATS'
"
rc=$?
if [ $rc -ne 0 ]; then
    echo "TEST FAILED: ycommand acted on an answer it did not ask, or not on one it asked (exit $rc)"
    exit 1
fi
echo "TEST PASSED: ycommand acted only on the answers of the requests it made"
exit 0
