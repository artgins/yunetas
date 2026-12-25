#!/bin/bash
#
#   The node of the sandbox of c_agent22_build_package, inside the
#   namespaces that run_test.sh opens (user, mount, network, pid): a tmpfs
#   on /yuneta, the test's own passwd, group, hosts and os-release, and
#   stubs on systemctl and sudo (the node has its own main agent).
#   Then the control center (control_center.py) with the lines given, and
#   agent22.
#
#   Phase "source": a node that builds from source with a real git
#   repository: origin (a bare repository) has the tags TAG_OLD and
#   TAG_BASE on its first commit and TAG_NEXT on the second (run_test.sh
#   exports them: TAG_BASE is the version of the agent22 that runs, TAG_OLD
#   an older one, TAG_NEXT a newer one), and the sources are a clone of it
#   at TAG_BASE. TAG_NEXT moves the VERSION of configure-libs.sh (1.0 to
#   1.1). The repository has a submodule, sub: TAG_BASE has its commit
#   "one" and TAG_NEXT its commit "two". The fake configure-libs.sh says
#   its jobs (MAKEFLAGS=-j$(nproc), as the real one) and the bounds of the
#   network in its environment. The fake yunetas makes a package of the
#   target testos-1.0 with its .sha256 and builds nothing else; its
#   `config diff` compares .config with the release configuration.
#
#   Phase "development": the same node marked as a development machine
#   (Agent22.development_machine), with no repository.
#
#   Usage: sandbox.sh <work dir> <source|development> <line>...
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
cp "$WORK/fake-pipx" /yuneta/.local/bin/pipx
chmod +x /yuneta/.local/bin/*
echo 1.0.0 > /yuneta/cli-version
printf 'CONFIG_RELEASE=y\n# CONFIG_DEBUG_TRACK_MEMORY is not set\n' > /yuneta/release.config

#
#   The sources
#
if [ "$PHASE" = source ]; then
    #   configure-libs.sh says the jobs of make that the real one takes
    #   (MAKEFLAGS=-j$(nproc)), the bounds of its network steps and its
    #   umask, and makes the log directory of nginx, as the real one does
    write_configure() {
        printf '#!/bin/bash\nVERSION="%s"\necho "configure-libs $VERSION"\n' "$1" \
            > kernel/c/linux-ext-libs/configure-libs.sh
        cat >> kernel/c/linux-ext-libs/configure-libs.sh <<'EOF'
export MAKEFLAGS="-j$(nproc)"
echo "configure-libs MAKEFLAGS=$MAKEFLAGS"
echo "configure-libs net GIT_HTTP_LOW_SPEED_LIMIT=$GIT_HTTP_LOW_SPEED_LIMIT GIT_HTTP_LOW_SPEED_TIME=$GIT_HTTP_LOW_SPEED_TIME"
echo "configure-libs umask $(umask)"
mkdir -p /yuneta/bin/nginx/logs
echo "$VERSION" > VERSION_INSTALLED.txt
EOF
        chmod +x kernel/c/linux-ext-libs/configure-libs.sh
    }
    #   A submodule, sub: TAG_BASE has its commit "one", TAG_NEXT its
    #   commit "two". The job fetches with the HOME of the passwd
    #   (/yuneta): its .gitconfig lets git take a submodule of a local path
    printf '[protocol "file"]\n\tallow = always\n' > /yuneta/.gitconfig
    $G init -q --bare /yuneta/sub.git || exit 1
    mkdir -p /yuneta/subwork || exit 1
    (cd /yuneta/subwork && $G init -q && echo one > README && $G add README && $G commit -qm one &&
        $G push -q /yuneta/sub.git main && echo two > README && $G commit -qam two &&
        $G push -q /yuneta/sub.git main) || exit 1
    mkdir -p /yuneta/work/kernel/c/linux-ext-libs || exit 1
    cd /yuneta/work || exit 1
    $G init -q || exit 1
    $G -c protocol.file.allow=always submodule add -q /yuneta/sub.git sub || exit 1
    $G -C sub checkout -q --detach main~1 || exit 1
    echo kernel > kernel/README
    printf '.config\ndist/\nVERSION_INSTALLED.txt\n' > .gitignore
    printf 'YUNETAS_BASE=$(pwd)\nexport YUNETAS_BASE\n' > yunetas-env.sh
    printf '#!/bin/bash\necho extrae\n' > kernel/c/linux-ext-libs/extrae.sh
    chmod +x kernel/c/linux-ext-libs/extrae.sh
    write_configure 1.0
    echo "YUNETA_VERSION=$TAG_BASE" > YUNETA_VERSION
    $G add -A && $G commit -qm "$TAG_BASE" && $G tag "$TAG_BASE" && $G tag "$TAG_OLD" || exit 1
    $G init -q --bare /yuneta/origin.git || exit 1
    $G remote add origin /yuneta/origin.git && $G push -q origin main --tags || exit 1
    $G clone -q /yuneta/origin.git $SRC || exit 1
    $G -C $SRC -c protocol.file.allow=always submodule update -q --init || exit 1
    cp /yuneta/release.config $SRC/.config
    echo 1.0 > $SRC/kernel/c/linux-ext-libs/VERSION_INSTALLED.txt
    write_configure 1.1
    echo "YUNETA_VERSION=$TAG_NEXT" > YUNETA_VERSION
    $G -C sub checkout -q --detach main || exit 1
    $G add sub || exit 1
    #   The CLI of TAG_NEXT is 1.0.2: newer than the 1.0.1 that the fake
    #   pipx upgrades to. TAG_BASE names none
    mkdir -p utils/python/tui_yunetas/yunetas || exit 1
    echo '__version__ = "1.0.2"' > utils/python/tui_yunetas/yunetas/__version__.py
    $G add utils || exit 1
    $G commit -qam "$TAG_NEXT" && $G tag "$TAG_NEXT" && $G push -q origin main --tags || exit 1
    #   The registered projects: proj1 and proj2, clones of proj.git. For
    #   check-projects the test puts projects-all.json in the place of the
    #   registry, with a project for each case:
    #     proj1  one commit of its own, a changed file, and behind one that
    #            reached origin after its clone (only a fetch sees it)
    #     proj2  as its remote
    #     proj3  no directory       proj4  no repository
    #     proj5  a detached HEAD    proj6  a branch with no upstream
    #     proj7  a remote that refuses the connection, with a password in
    #            its url            proj8, proj9  a remote that never answers
    $G init -q --bare /yuneta/proj.git && mkdir /yuneta/projwork || exit 1
    (cd /yuneta/projwork && $G init -q && echo one > f && $G add f && $G commit -qm one &&
        $G push -q /yuneta/proj.git main) || exit 1
    for n in 1 5 6 7 8 9; do
        $G clone -q /yuneta/proj.git /yuneta/proj$n || exit 1
    done
    (cd /yuneta/projwork && echo two > f && $G commit -qam two && $G push -q /yuneta/proj.git main) || exit 1
    $G clone -q /yuneta/proj.git /yuneta/proj2 || exit 1
    (cd /yuneta/proj1 && echo own > own && $G add own && $G commit -qm own && echo changed >> f) || exit 1
    mkdir /yuneta/proj4
    $G -C /yuneta/proj5 checkout -q --detach || exit 1
    $G -C /yuneta/proj6 checkout -q -b local --no-track || exit 1
    $G -C /yuneta/proj7 remote set-url origin https://bob:hunter2@127.0.0.1:1/proj.git || exit 1
    for n in 8 9; do
        $G -C /yuneta/proj$n config protocol.ext.allow always || exit 1
        $G -C /yuneta/proj$n remote set-url origin 'ext::sleep 60' || exit 1
    done
    printf '{"projects": [{"name": "proj1", "path": "/yuneta/proj1"}, {"name": "proj2", "path": "/yuneta/proj2"}]}\n' \
        > /yuneta/.yuneta/projects.json
    python3 -I -c 'import json; print(json.dumps({"projects": [
        {"name": f"proj{n}", "path": f"/yuneta/proj{n}"} for n in range(1, 10)]}))' > /yuneta/projects-all.json
    echo 8 > /yuneta/package-secs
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
#   A job left running would hold the tmpfs: wait for it
for i in $(seq 1 100); do
    if ! grep -qx 'state=running' /yuneta/agent/build-package/status 2>/dev/null; then
        break
    fi
    sleep 0.1
done
cp /yuneta/job.cmdline "$WORK/job-$PHASE.cmdline" 2>/dev/null
cp /yuneta/job.oom "$WORK/job-$PHASE.oom" 2>/dev/null
cp /yuneta/yunetas.calls "$WORK/yunetas-$PHASE.calls" 2>/dev/null
cp /yuneta/pipx.calls "$WORK/pipx-$PHASE.calls" 2>/dev/null
cp /yuneta/umasks "$WORK/umasks-$PHASE" 2>/dev/null
stat -c '%A %n' /yuneta/bin/nginx/logs "$SRC/packages/deb/dist" > "$WORK/modes-$PHASE" 2>/dev/null
exit 0
