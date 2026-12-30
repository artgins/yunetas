#!/bin/bash
#
#   One node of test_c_encryption_whole_path, in the namespaces that
#   run_test.sh made for it: its directory is mounted on /yuneta, and the
#   real agent and the yuno of the notes run there.
#
#   Usage: node.sh <work directory> <node> <what runs, in order...>
#       +yuno=<config>  start the yuno of the notes with <config>.json
#       -yuno           stop it in order
#       <step>          a step of client.mjs
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
WORK="$1"
NODE="$2"
shift 2

ip link set lo up || exit 1
mount --bind "$WORK/passwd" /etc/passwd || exit 1
mount --bind "$WORK/group" /etc/group || exit 1
mount --bind "$WORK/$NODE" /yuneta || exit 1
mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store/certs/private /yuneta/bin \
    /yuneta/store/notes_authzs

failed=0

#
#   Start and stop
#
stop_program() {    # name pid
    kill -INT "$2" 2>/dev/null
    for _ in $(seq 1 150); do
        kill -0 "$2" 2>/dev/null || break
        sleep 0.1
    done
    if kill -0 "$2" 2>/dev/null; then
        echo "FAIL  $NODE: $1 did not end in 15 s"
        failed=1
        kill -9 "$2"
    fi
    wait "$2"
    local rc=$?
    if [ $rc -ne 0 ]; then
        echo "FAIL  $NODE: $1 ended with the code $rc"
        failed=1
    fi
}

cd /yuneta/agent || exit 1
"$WORK/yuneta_agent" --config-file="$WORK/agent.json" >> "$WORK/$NODE.agent.log" 2>&1 &
AGENT_PID=$!
YUNO_PID=""

for what in "$@"; do
    case "$what" in
        +yuno=*)
            "$WORK/notes" --config-file="$WORK/${what#+yuno=}.json" \
                >> "$WORK/$NODE.${what#+yuno=}.log" 2>&1 &
            YUNO_PID=$!
            ;;
        -yuno)
            stop_program "the yuno" "$YUNO_PID"
            ;;
        *)
            "$WORK/node" "$WORK/client.mjs" "$what" "$WORK/shared" "$WORK/gobj-js"
            rc=$?
            if [ $rc -eq 77 ]; then
                kill -9 "$AGENT_PID"
                exit 77
            fi
            if [ $rc -ne 0 ]; then
                failed=1
            fi
            ;;
    esac
done
stop_program "the agent" "$AGENT_PID"

exit $failed
