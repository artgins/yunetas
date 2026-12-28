#!/bin/bash
#
#   The node of the sandbox of c_agent22_source_node, inside the namespaces
#   that run_test.sh opens (user, mount, network, pid): a tmpfs on /yuneta,
#   the test's own passwd, group, hosts and os-release, and stubs on
#   systemctl and sudo (the node has its own main agent). Then the control
#   center (control_center.py) with the lines given, and agent22.
#
#   Every phase but "development": a node that builds from source. The SDK is a real git
#   repository with one commit, and its outputs/ says that it installed that
#   commit. The registered projects are clones of /yuneta/proj.git, with a
#   case each:
#     proj1     behind two commits, builds: db_one, db_two and db_text (the
#               last one answers no json to --print-role), and it also
#               installs a link (db_link) and a file that is no yuno
#     proj2     as its remote, with no yunos/build: yunetas init comes first.
#               It has a db_one of its own, that takes the place of the one of
#               proj1 in outputs/yunos
#     proj3     no directory            proj4  no repository
#     proj5     a changed file          proj6  its build fails
#     proj7     it installs no yuno     proj8  a remote that never answers
#     bad name  a name with a blank
#   run_test.sh puts registry-all.json, and others, in the place of the
#   registry of the CLI.
#
#   The fake yunetas (run_test.sh) does a real git pull, and "builds" with
#   the file `roles` of the project.
#
#   Phase "development": the same node marked as a development machine
#   (Agent22.development_machine), with no repository.
#
#   Usage: sandbox.sh <work dir> <phase> <line>...
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

WORK=$1
PHASE=$2
shift 2
umask 022       # the one of the agents in a node
SRC=/yuneta/development/yunetas
G="git -c user.name=test -c user.email=test@sandbox.test -c init.defaultBranch=main"

#
#   The machine
#
ip link set lo up || exit 1
mount -t tmpfs none /yuneta || exit 1
for f in passwd group hosts os-release; do
    mount --bind "$WORK/$f" "/etc/$f" || exit 1
done
for f in systemctl sudo; do
    if [ -e "/usr/bin/$f" ]; then
        mount --bind "$WORK/fake-$f" "/usr/bin/$f" || exit 1
    fi
done
mkdir -p /yuneta/agent/certs /yuneta/realms/agent /yuneta/store /yuneta/bin /yuneta/.local/bin /yuneta/.yuneta
cp "$WORK/fake-yunetas" /yuneta/.local/bin/yunetas
chmod +x /yuneta/.local/bin/yunetas

if [ "$PHASE" != development ]; then
    #
    #   The SDK
    #
    $G init -q $SRC && cd $SRC || exit 1
    mkdir -p kernel outputs/yunos outputs/lib outputs/include || exit 1
    echo kernel > kernel/README
    echo "YUNETA_VERSION=9.8.7" > YUNETA_VERSION
    printf 'outputs/\nbuild/\n' > .gitignore
    $G add -A && $G commit -qm sdk || exit 1
    COMMIT=$(git rev-parse HEAD)
    echo "$COMMIT clean" > outputs/lib/yuneta_sdk_commit.stamp
    printf '#define YUNETA_VERSION "9.8.7"\n' > outputs/include/yuneta_version.h
    #   Two agents on disk that say this commit, for test-sdk
    for a in yuneta_agent yuneta_agent22; do
        printf '#!/bin/sh\necho %s\n' \
            "'{\"role\": \"$a\", \"version\": \"9.8.7\", \"build\": {\"sdk_commit\": \"$COMMIT\", \"sdk_dirty\": false}}'" \
            > "/yuneta/$a.right"
        chmod +x "/yuneta/$a.right"
    done
    cp /yuneta/yuneta_agent.right /yuneta/agent/yuneta_agent

    #
    #   The projects
    #
    $G init -q --bare /yuneta/proj.git && $G init -q /yuneta/projwork && cd /yuneta/projwork || exit 1
    mkdir yunos && echo one > f && printf 'yunos/build/\n' > .gitignore && $G add -A && $G commit -qm one &&
        $G push -q /yuneta/proj.git main || exit 1
    $G clone -q /yuneta/proj.git /yuneta/proj1 || exit 1
    for m in two three; do
        echo $m > f && $G commit -qam $m || exit 1
    done
    $G push -q /yuneta/proj.git main || exit 1
    for n in 2 5 6 7 8; do
        $G clone -q /yuneta/proj.git /yuneta/proj$n || exit 1
    done
    mkdir /yuneta/proj4
    echo changed >> /yuneta/proj5/f
    $G -C /yuneta/proj8 config protocol.ext.allow always || exit 1
    $G -C /yuneta/proj8 remote set-url origin 'ext::sleep 61' || exit 1
    for n in 1 5 6 7 8; do
        mkdir -p /yuneta/proj$n/yunos/build || exit 1
    done
    mkdir /yuneta/roles
    echo "db_one db_two db_text db_link" > /yuneta/roles/proj1
    echo "db_other db_one" > /yuneta/roles/proj2
    echo "" > /yuneta/roles/proj7
    echo "proj6" > /yuneta/build-fails
    python3 -I - <<'PY'
import json
names = [f"proj{n}" for n in range(1, 9)]
def registry(path, projects):
    with open(path, "w") as f:
        json.dump({"projects": [{"name": n, "path": f"/yuneta/{n}"} for n in projects]}, f)
registry("/yuneta/registry-all.json", names + ["bad name"])
registry("/yuneta/registry-two.json", ["proj1", "proj2"])
registry("/yuneta/registry-one.json", ["proj2"])
PY
else
    mkdir -p $SRC/kernel $SRC/.git
fi

#
#   agent22 and its control center
#
cp "$WORK/cc.crt" /yuneta/agent/certs/controlcenter.crt
cp "$WORK/agent.crt" /yuneta/agent/certs/yuneta_agent.crt
cp "$WORK/agent.key" /yuneta/agent/certs/yuneta_agent.key
cp "$WORK/yuneta_agent22" /yuneta/agent/yuneta_agent22
cp "$WORK/yuneta_agent22-$PHASE.json" /yuneta/agent/yuneta_agent22.json
cd /yuneta/agent || exit 1
ulimit -c 0
OUT="$WORK/cc-$PHASE.out"
python3 -I "$WORK/control_center.py" "$WORK/cc.crt" "$WORK/cc.key" 19899 "$@" > "$OUT" 2>&1 &
CC=$!
sleep 0.5
#   VMEM_LIMIT is run_test.sh's: "ulimit -v 4000000", or empty under ASan
(eval "$VMEM_LIMIT"; exec ./yuneta_agent22 --config-file=/yuneta/agent/yuneta_agent22.json) > "$WORK/agent-$PHASE.log" 2>&1 &
APID=$!
wait $CC
echo "control center exit code $?" >> "$OUT"
kill -INT $APID 2>/dev/null
for i in $(seq 1 150); do
    if ! kill -0 $APID 2>/dev/null; then
        break
    fi
    sleep 0.1
done
if kill -0 $APID 2>/dev/null; then
    echo "the agent did not end in 15 s" >> "$OUT"
    kill -9 $APID
fi
wait $APID
echo "agent exit code $?" >> "$OUT"
cp /yuneta/yunetas.calls "$WORK/yunetas-$PHASE.calls" 2>/dev/null
cp /yuneta/yunetas.limits "$WORK/yunetas-$PHASE.limits" 2>/dev/null
exit 0
