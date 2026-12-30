#!/bin/bash
#
#   The whole path of the encryption at rest, between two nodes: a client
#   that encrypts its text with e2e.js of gobj-js, a yuno that keeps it in
#   an encrypted treedb, and a replica of the store in another node, with
#   the keys brought by export-store-key and import-store-key of the real
#   agents. See README.md.
#
#   Usage: run_test.sh <yuno binary> <yuneta_agent binary> <gobj-js>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

#
#   What it needs
#
HERE=$(dirname "$(readlink -f "$0")")
YUNO="$1"
AGENT="$2"
GOBJ_JS="$3"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent binary at '$AGENT' (built by yunetas build)"
[ -f "$GOBJ_JS/src/e2e.js" ] || skip "no gobj-js at '$GOBJ_JS' (git submodule update --init)"
[ -d "$GOBJ_JS/node_modules/@noble" ] || skip "gobj-js has no node_modules (npm install in '$GOBJ_JS')"
#   The node of nvm is in the PATH of a login shell only
NODE_BIN=$(command -v node || ls -d "$HOME"/.nvm/versions/node/*/bin/node 2>/dev/null | sort -V | tail -n 1)
[ -n "$NODE_BIN" ] || skip "no node (Node.js) on this machine"
"$NODE_BIN" -e 'process.exit(typeof WebSocket === "function" ? 0 : 1)' \
    || skip "this Node.js has no WebSocket (it is there from the version 22)"
command -v ip >/dev/null || skip "no 'ip' command to bring up the loopback of the sandbox"
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"

#
#   The two nodes, and what they share: the hands of their operators
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/node1" "$WORK/node2" "$WORK/shared" "$WORK/gobj-js/node_modules"
cp "$YUNO" "$WORK/notes"
cp "$AGENT" "$WORK/yuneta_agent"
cp "$HERE/client.mjs" "$HERE/node.sh" "$HERE/agent.json" "$WORK/"
cp "$NODE_BIN" "$WORK/node"
cp "$GOBJ_JS/package.json" "$WORK/gobj-js/"
cp -r "$GOBJ_JS/src" "$WORK/gobj-js/"
cp -r "$GOBJ_JS/node_modules/@noble" "$WORK/gobj-js/node_modules/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"
KEYS_FILE=/yuneta/agent/keys/notes.keys
echo "{\"global\": {\"notes.keys_file\": \"$KEYS_FILE\"}}" > "$WORK/master.json"
echo "{\"global\": {\"notes.keys_file\": \"$KEYS_FILE\", \"notes.master\": false}}" > "$WORK/replica.json"
cp "$WORK/replica.json" "$WORK/nokeys.json"

failed=0
fail() {
    echo "FAIL  $1"
    failed=1
}
run_node() {
    unshare -rmn --pid --fork --mount-proc bash "$WORK/node.sh" "$WORK" "$@"
    local rc=$?
    if [ $rc -eq 77 ]; then
        exit 77
    fi
    if [ $rc -ne 0 ]; then
        failed=1
    fi
}

#
#   The path
#
run_node node2 public
run_node node1 keys +yuno=master write -yuno
cp -a "$WORK/node1/store/notes" "$WORK/node2/store/notes" || fail "the store did not travel"
run_node node2 +yuno=nokeys nokeys -yuno import +yuno=replica read -yuno

#
#   Where nothing in clear must be
#
absent() {      # the file of the texts, what they are, where to look...
    local texts="$1" what="$2"
    shift 2
    if [ ! -s "$texts" ]; then
        fail "the client did not write $(basename "$texts")"
        return
    fi
    local found
    found=$(grep -rlaF -f "$texts" "$@")
    if [ -n "$found" ]; then
        fail "$what in clear in: $(echo "$found" | sed "s|$WORK/||" | tr '\n' ' ')"
    else
        echo "ok    $what: not in clear"
    fi
}
LOGS=("$WORK"/node?.*.log)
STORES=("$WORK/node1/store/notes" "$WORK/node2/store/notes")
absent "$WORK/shared/private.txt" "the private text, in the nodes and their logs" \
    "$WORK/node1" "$WORK/node2" "${LOGS[@]}"
absent "$WORK/shared/titles.txt" "the title of a note, in the stores" "${STORES[@]}"
echo "e2e:1:" > "$WORK/shared/e2e.txt"
absent "$WORK/shared/e2e.txt" "the encrypted text of the user, in the stores" "${STORES[@]}"
absent "$WORK/shared/store_keys.txt" "a key of the store, in the stores and the logs" \
    "${STORES[@]}" "${LOGS[@]}" "$WORK/node1/realms" "$WORK/node2/realms" "$WORK/shared/wrapped.json"
#   The four of them look where the records are
[ "$(find "$WORK/node1/store/notes" -name '*.json' -path '*/keys/*' -size +0 | wc -l)" -ge 3 ] ||
    fail "no file of records in the store of node 1"

#
#   What the logs say
#
for log in "${LOGS[@]}"; do
    name=$(basename "$log")
    if grep -aq "BAD gbuf_decref\|system memory not free" "$log"; then
        fail "$name: a bad decref, or memory not free"
    fi
    if [ "$name" = "node2.nokeys.log" ]; then
        grep -aq "Cannot read the file of keys of the store" "$log" ||
            fail "$name: the replica did not say that it has no keys"
    elif [[ "$name" != *.agent.log ]] && grep -aq "ERROR" "$log"; then
        fail "$name: an ERROR"
    fi
done
grep -aq "Value of an 'e2e' column is not encrypted by the client" "$WORK/node1.master.log" ||
    fail "the yuno did not say why it refused a private text in clear"

if [ $failed -ne 0 ]; then
    for log in "${LOGS[@]}"; do
        echo "---- $(basename "$log") (errors and warnings) ----"
        grep -aE "ERROR|WARNING" "$log" | cut -c1-600 | tail -20
    done
    echo "TEST FAILED"
    exit 1
fi
echo "TEST PASSED: only the end user reads the text, and a replica in another node reads the store"
exit 0
