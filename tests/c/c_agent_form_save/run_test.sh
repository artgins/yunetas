#!/bin/bash
#
#   A record of a treedb is saved from the form of gobj-ui, in a real browser,
#   through a real websocket, to the real agent. The agent is killed in the
#   middle of a save. See client.mjs.
#
#   Usage: run_test.sh <yuneta_agent binary>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2027, ArtGins.
#   All Rights Reserved.
#

#
#   What it needs
#
HERE=$(dirname "$(readlink -f "$0")")
BASE=$(readlink -f "$HERE/../../..")
APP="$BASE/kernel/js/gobj-ui/test-app"
AGENT="$1"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
NODE_BIN=$(command -v node || ls -d "$HOME"/.nvm/versions/node/*/bin/node 2>/dev/null | tail -1)
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -x "$NODE_BIN" ] || skip "no Node.js"
[ -f "$APP/form_save.html" ] || skip "no gobj-ui with its page form_save.html (git submodule update --init)"
[ -d "$APP/node_modules/playwright" ] || skip "the demo of gobj-ui is not installed (npm install in $APP)"
command -v ip >/dev/null || skip "no 'ip' command to bring up the loopback of the sandbox"
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

#
#   The page, of the gobj-ui of this checkout
#
if ! (cd "$APP" && "$NODE_BIN" node_modules/vite/bin/vite.js build --config vite.form_save.config.js \
        --outDir "$WORK/page" --emptyOutDir > "$WORK/build.out" 2>&1); then
    cat "$WORK/build.out"
    echo "TEST FAILED: the page is not built"
    exit 1
fi
cp -r "$APP/node_modules/playwright" "$WORK/playwright-0"
mkdir -p "$WORK/node_modules" && mv "$WORK/playwright-0" "$WORK/node_modules/playwright"
cp -r "$APP/node_modules/playwright-core" "$WORK/node_modules/"

#
#   Sandbox
#
cp "$AGENT" "$WORK/yuneta_agent"
cp "$NODE_BIN" "$WORK/nodejs"
cp "$HERE/client.mjs" "$HERE/agent.json" "$WORK/"
mkdir "$WORK/node"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"

timeout 120 unshare -rmn --pid --fork --mount-proc bash -c "
    ip link set lo up || exit 1
    mount --bind '$WORK/passwd' /etc/passwd || exit 1
    mount --bind '$WORK/group' /etc/group || exit 1
    mount --bind '$WORK/node' /yuneta || exit 1
    mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store/certs /yuneta/bin
    cp '$WORK/yuneta_agent' /yuneta/agent/yuneta_agent
    cp '$WORK/agent.json' /yuneta/agent/yuneta_agent.json
    ulimit -c 0
    cd /yuneta/agent && '$WORK/nodejs' '$WORK/client.mjs' '$WORK'
"
failed=$?

#
#   The log of the agent. The sandbox has no certificate, so its secure port
#   does not listen, and each start says it, with the words of its TLS backend
#
SECURE_PORT='^(TLS server without its TLS context: not listening, trying again|(SSL_CTX|mbedtls_x509)_[a-z_]*\(\) FAILED)$'
if grep -aq "system memory not free" "$WORK/agent.log"; then
    echo "TEST FAILED: the agent ended with memory not free"
    failed=1
fi
if grep -aE '^[^{]*(ERROR|CRITICAL)[^{]*: [{]' "$WORK/agent.log" | sed -E 's/.*"msg": "([^"]*)".*/\1/' |
        sort -u | grep -vE "$SECURE_PORT"; then
    echo "TEST FAILED: the agent logged the ERRORs of above"
    failed=1
fi
if [ $failed -ne 0 ]; then
    echo "---- the agent (errors and warnings) ----"
    grep -aE "ERROR|WARNING|CRITICAL" "$WORK/agent.log" | cut -c1-500 | tail -20
    echo "TEST FAILED"
    exit 1
fi
echo "TEST PASSED: a form keeps what was typed when its link drops, and saves it after"
exit 0
