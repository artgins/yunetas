#!/bin/bash
#
#   Run the real yuneta_agent22 in a sandbox, linked to the control center
#   of c_agent22_write_tty (control_center.py), and send it build-package
#   and build-package-status: a deploy center has a node that builds from
#   source make its package at a tag. The node of the sandbox is in
#   sandbox.sh: a real git repository, a fake yunetas.
#
#   What it pins:
#     1. Before any job, build-package-status says idle. A tag that is not
#        digits and dots (none, "7..32", "v7.32.10") is refused (bad-tag),
#        and so are jobs=300 and lines=0 (bad-parameter).
#     2. build-package tag=TAG_NEXT (a version newer than this agent22)
#        starts the job as a daemon (`/bin/bash
#        /yuneta/agent/build-package/job.sh`: no data of the operator in
#        its command line) and answers at once with its job_id and pid. While it runs, build-package and
#        upgrade-agent are refused (busy), and build-package-status says
#        running at step 5 (package). Then done: the tree is at the tag
#        with a detached HEAD, the external libraries were built
#        (configure-libs.sh 1.1),
#        `yunetas package -y -j 3` (build_jobs of the json), `yunetas build
#        proj1 -j 3` and `yunetas build proj2 -j 3` ran, and the status gives
#        the package as list-built-packages gives it.
#     2b. A registered project that does not build does not end the job: it
#        ends done, with its package and the other project built, and
#        projects_failed names the project (build-failed; no-directory for
#        one whose directory is not there).
#     2c. check-projects: idle before any; it answers at once, and while its
#        job runs a second one is refused (busy). Its status gives the
#        projects in the order of the registry, one for each case (see
#        sandbox.sh): ahead 1, behind 1 and dirty; as its remote;
#        no-directory; not-a-repository; detached-head; no-upstream;
#        fetch-failed, with no password of the url; and fetch-timeout, in
#        the 3 s of build_net_timeout (two of them, so that the job lives
#        for the lines that need it running). A registry that is no json is failed,
#        bad-registry; a job that died is job-lost. It changes no file of a
#        project. It runs on a node of packages, not on a development
#        machine, and its permission is build-packages.
#     3. Each failure ends the job with its reason and step: unknown-tag,
#        dirty-tree, config-not-release, step-failed (the package step); a
#        job that says running, with no lock and no process, is job-lost.
#        A commit on main after the tag does not stop a job (done, at the
#        tag). A tag older than this agent22 (TAG_OLD) is refused before
#        any job (older-tag), and the tag of its own version (TAG_BASE)
#        builds, with its external libraries (1.0) built again.
#     3b. jobs is never more than build_jobs (3): jobs=6 runs with 3, and
#        jobs=2 with 2, and configure-libs.sh compiles with -j3 (its
#        MAKEFLAGS=-j$(nproc)). The job runs with an oom_score_adj of 1000
#        (what the fake yunetas reads of itself), and configure-libs.sh
#        with GIT_HTTP_LOW_SPEED_LIMIT 1000 and GIT_HTTP_LOW_SPEED_TIME 120
#        (pip keeps its own limit). With build_net_timeout 3, a git fetch
#        that hangs (origin is an ext:: transport that sleeps) ends the job
#        at step 2, step-failed, "did not end in 3 s". The job has umask
#        002 (what it makes, the group can write), 022 for pipx, and leaves
#        the log directory of nginx closed to the group.
#     3c. A submodule left at its old commit (a step 2 cut after the
#        checkout) is no change: the job ends done, with the submodule at
#        the commit of the tag. A changed file, or a new one, inside the
#        submodule is dirty-tree, at step 1, with the path of the
#        submodule in the log. A stash is no change either, also when
#        git status writes it (status.showStash, "# stash 1"): the job
#        ends done.
#     4. The refusals of read-built-package carry their reason
#        (not-a-package, bad-parameter). An operator with the role
#        agent22-read-built-packages has no permission to build-package
#        (no-permission); one with agent22-build-packages has to
#        build-package-status, and none to list-built-packages.
#     5. With no kernel/ (a node of packages): package-node.
#     5b. upgrade-agent keeps ONE copy of the old main agent, as
#        /yuneta/agent/backups/yuneta_agent, and no *.bak-* beside the
#        agents: 7.0.1 -> 7.0.2 keeps 7.0.1; another binary of 7.0.2 leaves
#        that copy as it is (it holds the release before); 7.0.2 -> 7.0.3
#        replaces it with 7.0.2.
#     6. A development machine (Agent22.development_machine true) does not
#        say so in its card (7.34.39+; it did from 7.32.10 to 7.34.38), and
#        refuses list-built-packages, read-built-package,
#        build-package and build-package-status (development-machine). Its
#        upgrade-agent keeps no copy of the old main agent.
#
#   Usage: run_test.sh <yuneta_agent22 binary>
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
CC_PY="$HERE/../c_agent22_write_tty/control_center.py"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
[ -x "$AGENT" ] || skip "no agent22 binary at '$AGENT' (built by yunetas build)"
[ -f "$CC_PY" ] || skip "no control center at '$CC_PY'"
for tool in openssl ip sha256sum git flock renice getent python3; do
    command -v $tool >/dev/null || skip "no '$tool' command"
done
unshare -rmn --pid --fork --mount-proc true 2>/dev/null || skip "unprivileged namespaces not allowed here"
[ -d /yuneta ] || skip "no /yuneta to mount the sandbox on"
[ -e /etc/os-release ] || skip "no /etc/os-release to mount the one of the test on"

#
#   An agent22 built with ASan reserves terabytes of address space for its
#   shadow memory: under ulimit -v it cannot start
#
VMEM_LIMIT="ulimit -v 4000000"
if grep -aq "__asan_init" "$AGENT"; then
    VMEM_LIMIT=""
    echo "an agent22 built with ASan: no ulimit -v"
fi
export VMEM_LIMIT

#
#   The tags of the repository of the sandbox: TAG_BASE is the version of
#   this agent22, TAG_OLD an older one (refused) and TAG_NEXT a newer one
#
RUNNING=$("$AGENT" --version 2>/dev/null | awk 'NR == 1 {print $2}')
[[ "$RUNNING" =~ ^[0-9]+(\.[0-9]+)*$ ]] || skip "cannot read the version of '$AGENT' (--version)"
TAG_BASE=$RUNNING
TAG_NEXT=$(echo "$RUNNING" | awk -F. -v OFS=. '{$NF = $NF + 1; print}')
TAG_OLD="1.0.0"
export TAG_OLD TAG_BASE TAG_NEXT

SRC=/yuneta/development/yunetas
#   What check-projects must not change in proj1
PROJ1_STATE="(cd /yuneta/proj1 && cat f own .git/HEAD .git/refs/heads/main && sha256sum .git/index)"
PKG="yuneta-agent-$TAG_NEXT-1-amd64-testos-1.0.deb"
STATUS=/yuneta/agent/build-package/status
CHECK_STATUS=/yuneta/agent/check-projects/status
WAIT_CHECK="SH for i in \$(seq 1 200); do grep -q '\"state\": \"running\"' $CHECK_STATUS || break; sleep 0.1; done"
WAIT_JOB="SH for i in \$(seq 1 200); do grep -qx state=running $STATUS || break; sleep 0.1; done"

#
#   The files of the sandbox
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$AGENT" "$WORK/yuneta_agent22"
cp "$CC_PY" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"
printf 'NAME="Test OS"\nID=testos\nVERSION_ID="1.0"\nPRETTY_NAME="Test OS 1.0"\n' > "$WORK/os-release"
#   The link's url is tcps://<machine>.<node_owner>.<__output_url__>
MACHINE=$(uname -m | tr _ -)
printf '127.0.0.1 localhost\n127.0.0.1 %s.sandbox.cc.test\n' "$MACHINE" > "$WORK/hosts"

#   yunetas: `package` makes the package of the YUNETA_VERSION of the
#   tree, with its .sha256
#   (after /yuneta/package-secs seconds; it fails while
#   /yuneta/package-fails is there: with its number, and saying what the
#   real one says of that half), and writes the command line of the
#   job that runs it in /yuneta/job.cmdline; `build` builds nothing, and
#   fails for a project that /yuneta/build-fails names;
#   `config diff` answers 0 when .config is /yuneta/release.config, and 1
#   (naming the difference) when it is not, as the CLI does
cat > "$WORK/fake-yunetas" <<'EOF'
#!/bin/bash
echo "$*" >> /yuneta/yunetas.calls
case "$1" in
    package)
        tr '\0' ' ' < /proc/$PPID/cmdline >> /yuneta/job.cmdline
        echo >> /yuneta/job.cmdline
        cat /proc/$$/oom_score_adj >> /yuneta/job.oom
        echo "yunetas $(umask)" >> /yuneta/umasks
        if [ -f /yuneta/package-fails ]; then
            code=$(cat /yuneta/package-fails)
            echo "a line with no errors"
            if [ "$code" = 3 ]; then
                printf 'src/foo.c:12:5: error: \xe2\x80\x98x\xe2\x80\x99 undeclared\n'
                echo "make: *** [Makefile:20: all] Error 2"
            elif [ "$code" = 4 ]; then
                echo "tests/bar.c:3: warning: the text \"error: none\" of a build that ends well"
                echo "Running './make-yuneta-agent-deb.sh' in /yuneta/development/yunetas/packages/deb"
                echo "ERROR: no staging tree"
            fi
            exit "$code"
        fi
        if [ -f /yuneta/package-secs ]; then
            sleep "$(cat /yuneta/package-secs)"
        fi
        v=$(sed -n 's/^YUNETA_VERSION=//p' YUNETA_VERSION)
        name="yuneta-agent-$v-1-amd64-testos-1.0.deb"
        mkdir -p packages/deb/dist
        cd packages/deb/dist || exit 1
        if [ -f "$name" ]; then
            echo "fake yunetas package: already made: nothing to do"
            exit 0
        fi
        head -c 5000 /dev/urandom > "$name"
        sha256sum "$name" > "$name.sha256"
        echo "fake yunetas package: package done: $name"
        ;;
    build)
        echo "fake yunetas build: ${*:2}"
        if grep -qx "$2" /yuneta/build-fails 2>/dev/null; then
            exit 2
        fi
        ;;
    config)
        if [ "$2" != "diff" ]; then
            exit 2
        fi
        if cmp -s .config /yuneta/release.config; then
            echo "The .config is the one of the release."
            exit 0
        fi
        diff .config /yuneta/release.config
        exit 1
        ;;
    --version)
        cat /yuneta/cli-version
        ;;
    *)
        exit 1
        ;;
esac
EOF
cat > "$WORK/fake-pipx" <<'EOF'
#!/bin/bash
echo "$*" >> /yuneta/pipx.calls
echo "pipx $(umask)" >> /yuneta/umasks
if [ -f /yuneta/pipx-fails ]; then
    echo "fake pipx: no network"
    exit 1
fi
if [ "$*" = "upgrade yunetas" ]; then
    echo 1.0.1 > /yuneta/cli-version
    echo "fake pipx: yunetas is 1.0.1"
fi
EOF
#   Main agents for upgrade-agent: each one says its role and its version
#   (--print-role). 7.0.2b is another binary of the release 7.0.2
for v in 7.0.1 7.0.2 7.0.3; do
    printf '#!/bin/sh\necho %s\n' "'{\"role\": \"yuneta_agent\", \"version\": \"$v\"}'" > "$WORK/fake-agent-$v"
done
cp "$WORK/fake-agent-7.0.2" "$WORK/fake-agent-7.0.2b"
echo '# another build of 7.0.2' >> "$WORK/fake-agent-7.0.2b"
UP_702="upgrade-agent content64=$(base64 -w0 "$WORK/fake-agent-7.0.2")"
UP_702B="upgrade-agent content64=$(base64 -w0 "$WORK/fake-agent-7.0.2b")"
UP_703="upgrade-agent content64=$(base64 -w0 "$WORK/fake-agent-7.0.3")"
SH_702="/yuneta/agent/backups/yuneta_agent --print-role | grep -q 7.0.1 && /yuneta/agent/yuneta_agent --print-role | grep -q 7.0.2"
SH_702B="/yuneta/agent/backups/yuneta_agent --print-role | grep -q 7.0.1 && cmp -s /yuneta/agent/yuneta_agent $WORK/fake-agent-7.0.2b"
SH_703="/yuneta/agent/backups/yuneta_agent --print-role | grep -q 7.0.2 && /yuneta/agent/yuneta_agent --print-role | grep -q 7.0.3 && ! ls /yuneta/agent | grep -q bak- && ! ls -A /yuneta/agent/upgrade | grep -q ."
SH_DEV="test ! -e /yuneta/agent/backups && /yuneta/agent/yuneta_agent --print-role | grep -q 7.0.2 && ! ls -A /yuneta/agent/upgrade | grep -q ."
#   The machine of the sandbox has no unit of the main agent. The real
#   systemctl answers from inside the namespaces with some systemd (252; 257
#   refuses): agent22 got the pid of the main agent of the node, and asked
#   sudo to restart it. sudo writes down who calls it: nobody must
printf '#!/bin/sh\nexit 1\n' > "$WORK/fake-systemctl"
printf '#!/bin/sh\necho "$*" >> "%s"\nexit 1\n' "$WORK/sudo.calls" > "$WORK/fake-sudo"
chmod +x "$WORK"/fake-*
cp "$HERE/sandbox.sh" "$WORK/"

openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=yuneta_agent.yuneta.io" \
    -addext "subjectAltName=DNS:yuneta_agent.yuneta.io" \
    -keyout "$WORK/cc.key" -out "$WORK/cc.crt" 2>/dev/null || skip "openssl cannot make a certificate"
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=agent" \
    -keyout "$WORK/agent.key" -out "$WORK/agent.crt" 2>/dev/null || skip "openssl cannot make a certificate"
#   The key of the operator assertions (control_center.py signs them), and
#   its public half as a JWK: x and y are the last 64 bytes of the DER
openssl ecparam -name prime256v1 -genkey -noout -out "$WORK/as.key" 2>/dev/null \
    || skip "openssl cannot make an EC P-256 key"
AS_XY=$(openssl ec -in "$WORK/as.key" -pubout -outform DER 2>/dev/null | tail -c 64 | python3 -I -c '
import base64, sys
b = sys.stdin.buffer.read()
print(base64.urlsafe_b64encode(b[:32]).rstrip(b"=").decode(), base64.urlsafe_b64encode(b[32:]).rstrip(b"=").decode())
')
read -r AS_X AS_Y <<< "$AS_XY"
[ -n "$AS_Y" ] || skip "openssl cannot write the public half of the EC key"

#   The json of agent22, for the two phases
python3 -I - "$WORK" "$AS_X" "$AS_Y" <<'PY'
import json, sys
work, x, y = sys.argv[1:4]
def role(name, permission, description):
    return {"id": name, "disabled": False, "description": description, "realm_id": "*",
            "parent_role_id": "", "service": "agent22", "permission": permission}
config = {
    "global": {
        "controlcenter.__json_config_variables__": {"__output_url__": "cc.test:19899"},
        "authz.master": True,
        "authz.authz_service": "agent",
        "Authz.assertion_jwks": [{"kid": "test-controlcenter", "kty": "EC", "crv": "P-256",
                                  "alg": "ES256", "use": "sig", "x": x, "y": y}],
        "authz.initial_load": {
            "roles": [
                {"id": "root", "disabled": False, "description": "Super-Owner of system",
                 "realm_id": "*", "parent_role_id": "", "service": "*", "permission": "*"},
                role("agent22-read-built-packages", "read-built-packages",
                     "list-built-packages and read-built-package of agent22, nothing else"),
                role("agent22-build-packages", "build-packages",
                     "build-package and build-package-status of agent22, nothing else"),
            ],
            "users": [
                {"id": "controlcenter", "roles": ["roles^root^users"]},
                {"id": "reader@sandbox.test", "roles": ["roles^agent22-read-built-packages^users"]},
                {"id": "builder@sandbox.test", "roles": ["roles^agent22-build-packages^users"]},
            ],
        },
        "Agent22.build_jobs": 3,
        "Agent22.build_net_timeout": 3,
    },
    "environment": {"node_owner": "sandbox"},
}
with open(f"{work}/yuneta_agent22-source.json", "w") as f:
    json.dump(config, f, indent=4)
del config["global"]["Agent22.build_jobs"]
del config["global"]["Agent22.build_net_timeout"]
config["global"]["Agent22.development_machine"] = True
with open(f"{work}/yuneta_agent22-development.json", "w") as f:
    json.dump(config, f, indent=4)
PY

#
#   Phase 1: a node that builds from source. The two phases run at once:
#   each one has its namespaces and its files of $WORK
#
timeout 300 unshare -rmn --pid --fork --mount-proc bash "$WORK/sandbox.sh" "$WORK" source \
    'DATA build-package-status lines=10' \
    'DATA build-package' \
    'DATA build-package tag=7..32' \
    'DATA build-package tag=v7.32.10' \
    "DATA build-package tag=$TAG_NEXT jobs=300" \
    'DATA build-package-status lines=0' \
    "DATA build-package tag=$TAG_NEXT" \
    "DATA build-package tag=$TAG_NEXT jobs=4" \
    'DATA upgrade-agent' \
    'DATA build-package-status lines=11' \
    "$WAIT_JOB" \
    'DATA build-package-status lines=60' \
    'DATA list-built-packages' \
    "SH test \"\$(git -C $SRC rev-parse HEAD)\" = \"\$(git -C $SRC rev-parse '$TAG_NEXT^{commit}')\" && ! git -C $SRC symbolic-ref -q HEAD" \
    "SH grep -qx 1.1 $SRC/kernel/c/linux-ext-libs/VERSION_INSTALLED.txt" \
    'SH rm /yuneta/package-secs' \
    'DATA build-package tag=999.9.9' \
    "$WAIT_JOB" \
    'DATA build-package-status lines=12' \
    "SH touch $SRC/stray" \
    "DATA build-package tag=$TAG_NEXT jobs=5" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=13' \
    "SH rm $SRC/stray && touch /yuneta/pipx-fails && echo proj1 > /yuneta/build-fails && cd /yuneta/work && git -c user.name=t -c user.email=t@t commit -q --allow-empty -m after && git push -q origin main" \
    "DATA build-package tag=$TAG_NEXT jobs=6" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=14' \
    "SH grep -q 'WARNING: pipx upgrade yunetas failed (exit 1): the job goes on' /yuneta/agent/build-package/job.log && rm /yuneta/pipx-fails /yuneta/build-fails" \
    "SH git -C $SRC/sub checkout -q --detach HEAD~1 && mv /yuneta/proj2 /yuneta/proj2.away" \
    "DATA build-package tag=$TAG_NEXT jobs=11" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=22' \
    "SH test \"\$(git -C $SRC/sub rev-parse HEAD)\" = \"\$(git -C $SRC rev-parse '$TAG_NEXT:sub')\"" \
    "SH mv /yuneta/proj2.away /yuneta/proj2 && echo changed >> $SRC/sub/README" \
    "DATA build-package tag=$TAG_NEXT jobs=12" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=23' \
    "SH git -C $SRC/sub checkout -q -- README && touch $SRC/sub/stray" \
    "DATA build-package tag=$TAG_NEXT jobs=13" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=24' \
    "SH rm $SRC/sub/stray" \
    "SH git config --file /yuneta/.gitconfig status.showStash true && echo stashed >> $SRC/kernel/README && git -C $SRC -c user.name=t -c user.email=t@t stash -q && echo stashed >> $SRC/sub/README && git -C $SRC/sub -c user.name=t -c user.email=t@t stash -q" \
    "DATA build-package tag=$TAG_NEXT jobs=14" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=25' \
    "SH git -C $SRC stash drop -q && git -C $SRC/sub stash drop -q && git config --file /yuneta/.gitconfig --unset status.showStash" \
    "SH echo CONFIG_DEBUG_TRACK_MEMORY=y >> $SRC/.config" \
    "DATA build-package tag=$TAG_NEXT jobs=7" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=15' \
    "SH cp /yuneta/release.config $SRC/.config && echo 3 > /yuneta/package-fails" \
    "DATA build-package tag=$TAG_NEXT jobs=2" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=16' \
    "SH echo 4 > /yuneta/package-fails" \
    "DATA build-package tag=$TAG_NEXT jobs=2" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=26' \
    "SH echo 1 > /yuneta/package-fails" \
    "DATA build-package tag=$TAG_NEXT jobs=2" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=27' \
    "SH rm /yuneta/package-fails" \
    "DATA build-package tag=$TAG_OLD jobs=9" \
    "DATA build-package tag=$TAG_BASE jobs=9" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=17' \
    "SH grep -qx 1.0 $SRC/kernel/c/linux-ext-libs/VERSION_INSTALLED.txt && test \"\$(git -C $SRC rev-parse HEAD)\" = \"\$(git -C $SRC rev-parse '$TAG_BASE^{commit}')\"" \
    "SH git -C $SRC config protocol.ext.allow always && git -C $SRC remote set-url origin 'ext::sleep 60'" \
    "DATA build-package tag=$TAG_NEXT jobs=1" \
    "$WAIT_JOB" \
    'DATA build-package-status lines=21' \
    "SH git -C $SRC remote set-url origin /yuneta/origin.git" \
    'DATA check-projects-status' \
    "SH cp /yuneta/projects-all.json /yuneta/.yuneta/projects.json && $PROJ1_STATE > /yuneta/proj1.before" \
    'DATA check-projects' \
    'DATA check-projects' \
    'DATA check-projects-status' \
    "$WAIT_CHECK" \
    'DATA check-projects-status' \
    "SH $PROJ1_STATE | cmp - /yuneta/proj1.before" \
    "SH echo '{' > /yuneta/.yuneta/projects.json" \
    'DATA check-projects' \
    "$WAIT_CHECK" \
    'DATA check-projects-status' \
    "SH printf '{\"job_id\": \"20260101T000000Z\", \"state\": \"running\", \"reason\": \"\", \"projects\": []}' > $CHECK_STATUS" \
    'DATA check-projects-status' \
    "SH printf 'job_id=20260101T000000Z\\ntag=$TAG_NEXT\\njobs=0\\nstate=running\\nstep=2\\nstep_name=git\\nreason=\\nexit_code=\\nstarted_at=2026-01-01T00:00:00Z\\nended_at=\\npackage=\\n' > $STATUS" \
    'DATA build-package-status lines=18' \
    'DATA read-built-package file=nothere.deb' \
    "DATA read-built-package file=$PKG length=0" \
    "ASSERTION_KEY $WORK/as.key" \
    "DATA AS reader@sandbox.test build-package tag=$TAG_NEXT" \
    'DATA AS builder@sandbox.test build-package-status lines=19' \
    'DATA AS builder@sandbox.test list-built-packages' \
    'DATA AS reader@sandbox.test check-projects' \
    'DATA AS builder@sandbox.test check-projects-status' \
    "SH cp $WORK/fake-agent-7.0.1 /yuneta/agent/yuneta_agent" \
    "DATA $UP_702" \
    "SH $SH_702" \
    "DATA $UP_702B" \
    "SH $SH_702B" \
    "DATA $UP_703" \
    "SH $SH_703" \
    "SH rm -rf $SRC/kernel" \
    "DATA build-package tag=$TAG_NEXT jobs=10" \
    'DATA build-package-status lines=20' \
    'DATA check-projects' \
    "$WAIT_CHECK" \
    'DATA upgrade-agent content64=AA' \
    'help' &

#
#   Phase 2: a development machine
#
timeout 120 unshare -rmn --pid --fork --mount-proc bash "$WORK/sandbox.sh" "$WORK" development \
    'DATA list-built-packages' \
    'DATA read-built-package file=x.deb' \
    "DATA build-package tag=$TAG_NEXT" \
    'DATA build-package-status' \
    'DATA check-projects' \
    'DATA check-projects-status' \
    "SH cp $WORK/fake-agent-7.0.1 /yuneta/agent/yuneta_agent" \
    "DATA $UP_702" \
    "SH $SH_DEV" \
    'help' &
wait

#
#   Check
#
for phase in source development; do
    echo "---- control center, phase $phase ----"
    cut -c1-300 "$WORK/cc-$phase.out" 2>/dev/null
done
failed=0
fail() {
    echo "TEST FAILED: $1"
    failed=1
}
OUT="$WORK/cc-source.out"
result_of() {   # the result of the answer to a line: 0, -1, or nothing
    grep -F "LINE '$1': " "$OUT" | head -1 | sed -n 's/.*"EV_MT_COMMAND_ANSWER", \(-\{0,1\}[0-9]*\),.*/\1/p'
}
data_of() {
    grep -F "DATA '$1': " "$OUT" | head -1 | sed "s/^DATA '[^']*': //"
}
#   data_has <line> <python expression on d, the data>: it must be true.
#   The expression is one of this file's (eval), never data of the agent.
data_has() {
    data_of "$1" | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
if not eval(sys.argv[1]):
    print("    data of the line:", json.dumps(d)[:600])
    sys.exit(1)
' "$2" || fail "'$1': its data does not hold $2"
}
#   The same for the <n>th time that a line was sent (from 1)
nth_has() {     # line, n, expression
    local data
    data=$(grep -F "DATA '$1': " "$OUT" | sed -n "$2p" | sed "s/^DATA '[^']*': //")
    printf '%s\n' "$data" | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
if not eval(sys.argv[1]):
    print("    data of the line:", json.dumps(d)[:3000])
    sys.exit(1)
' "$3" || fail "'$1' (time $2): its data does not hold $3"
}
nth_result() {  # line, n
    grep -F "LINE '$1': " "$OUT" | sed -n "$2p" | sed -n 's/.*"EV_MT_COMMAND_ANSWER", \(-\{0,1\}[0-9]*\),.*/\1/p'
}
refused() {     # line, reason
    [ "$(result_of "$1")" = "-1" ] || fail "'$1' was not refused"
    data_has "$1" "d['reason'] == '$2'"
}
ended() {       # line of the status, state, reason, step
    data_has "$1" "d['state'] == '$2' and d.get('reason', '') == '$3' and d['step'] == $4"
}

#   Phase 1
grep -q "^control center exit code 0$" "$OUT" || fail "the link to the control center did not live through the lines"
grep -q "^CARD runtime_from None$" "$OUT" || fail "the card still says runtime_from"
grep -q "^CARD development_machine null$" "$OUT" || fail "the card still says development_machine"
#   1. idle, the refusals of the parameters
data_has "build-package-status lines=10" "d == {'state': 'idle'}"
refused "build-package" bad-tag
refused "build-package tag=7..32" bad-tag
refused "build-package tag=v7.32.10" bad-tag
refused "build-package tag=$TAG_NEXT jobs=300" bad-parameter
refused "build-package-status lines=0" bad-parameter
#   2. the job
[ "$(result_of "build-package tag=$TAG_NEXT")" = "0" ] || fail "build-package tag=$TAG_NEXT did not start"
data_has "build-package tag=$TAG_NEXT" "d['state'] == 'running' and d['tag'] == '$TAG_NEXT' and d['jobs'] == 3 and d['pid'] > 0"
JOB_ID=$(data_of "build-package tag=$TAG_NEXT" | python3 -I -c 'import json, sys; print(json.load(sys.stdin)["job_id"])')
[ "$(head -1 "$WORK/job-source.cmdline" 2>/dev/null)" = "/bin/bash /yuneta/agent/build-package/job.sh " ] ||
    fail "the job does not run as '/bin/bash /yuneta/agent/build-package/job.sh', with nothing of the operator in its command line"
refused "build-package tag=$TAG_NEXT jobs=4" busy
refused "upgrade-agent" busy
data_has "build-package-status lines=11" "d['state'] == 'running' and d['step'] == 5 and d['step_name'] == 'package'"
data_has "build-package-status lines=60" "d['state'] == 'done' and d['step'] == 6 and d['step_name'] == 'projects' and d['exit_code'] == 0 and d['file'] == '$PKG' and d['job_id'] == '$JOB_ID'"
data_has "build-package-status lines=60" "'configure-libs 1.1' in d['log'] and any(l.startswith('=== done at step 6: projects') for l in d['log'])"
data_has "build-package-status lines=60" "'configure-libs MAKEFLAGS=-j3' in d['log']"
data_has "build-package-status lines=60" "'configure-libs net GIT_HTTP_LOW_SPEED_LIMIT=1000 GIT_HTTP_LOW_SPEED_TIME=120' in d['log']"
data_has "list-built-packages" "[p['file'] for p in d] == ['$PKG']"
STATUS_PKG=$(data_of "build-package-status lines=60" | python3 -I -c 'import json, sys; d = json.load(sys.stdin); print(d["size"], d["mtime"], d["sha256"])')
LIST_PKG=$(data_of "list-built-packages" | python3 -I -c 'import json, sys; d = json.load(sys.stdin)[0]; print(d["size"], d["mtime"], d["sha256"])')
[ -n "$STATUS_PKG" ] && [ "$STATUS_PKG" = "$LIST_PKG" ] || fail "the status does not give the package as list-built-packages does"
grep -q "^SH 'grep -qx 1.1 $SRC/kernel/c/linux-ext-libs/VERSION_INSTALLED.txt': exit 0$" "$OUT" ||
    fail "the external libraries of $TAG_NEXT (1.1) were not built"
grep "^SH 'test " "$OUT" | grep -F "$TAG_NEXT^{commit}" | grep -q ": exit 0$" ||
    fail "the job did not leave the tree at the tag $TAG_NEXT with a detached HEAD"
grep -qx "package -y -j 3" "$WORK/yunetas-source.calls" || fail "yunetas package did not run with -j 3 (build_jobs)"
[ "$(grep "^build " "$WORK/yunetas-source.calls" | head -2 | tr '\n' ',')" = "build proj1 -j 3,build proj2 -j 3," ] ||
    fail "the registered projects were not built, in order, with -j 3"
data_has "build-package-status lines=60" "d['projects_failed'] == []"
#   2b. a project that does not build
data_has "build-package-status lines=14" "d['state'] == 'done' and d['projects_failed'] == [{'name': 'proj1', 'reason': 'build-failed'}]"
data_has "build-package-status lines=14" "'fake yunetas build: proj2 -j 3' in d['log']"
data_has "build-package-status lines=22" "d['state'] == 'done' and d['projects_failed'] == [{'name': 'proj2', 'reason': 'no-directory'}]"
#   2c. check-projects
nth_has "check-projects-status" 1 "d == {'state': 'idle', 'projects': []}"
[ "$(nth_result "check-projects" 1)" = "0" ] || fail "check-projects did not start"
nth_has "check-projects" 1 "d['state'] == 'running' and d['pid'] > 0 and d['job_id']"
[ "$(nth_result "check-projects" 2)" = "-1" ] || fail "a second check-projects was not refused while the job runs"
nth_has "check-projects" 2 "d['reason'] == 'busy'"
nth_has "check-projects-status" 2 "d['state'] == 'running'"
nth_has "check-projects-status" 3 "d['state'] == 'done' and d['reason'] == '' and d['ended_at'] and [p['name'] for p in d['projects']] == ['proj%d' % n for n in range(1, 10)]"
project_is() {  # n, expression on p, the project
    nth_has "check-projects-status" 3 "[p for p in d['projects'] if p['name'] == 'proj$1' and p['path'] == '/yuneta/proj$1' and ($2)]"
}
project_is 1 "p['branch'] == 'main' and p['ahead'] == 1 and p['behind'] == 1 and p['dirty'] is True and p['error'] == '' and len(p['commit']) == 40 and len(p['remote_commit']) == 40 and p['commit'] != p['remote_commit']"
project_is 2 "p['branch'] == 'main' and p['ahead'] == 0 and p['behind'] == 0 and p['dirty'] is False and p['error'] == '' and p['commit'] == p['remote_commit']"
project_is 3 "p['error'] == 'no-directory' and p['commit'] == '' and p['ahead'] is None and p['dirty'] is None"
project_is 4 "p['error'] == 'not-a-repository'"
project_is 5 "p['error'] == 'detached-head' and p['branch'] == '' and len(p['commit']) == 40 and p['dirty'] is False"
project_is 6 "p['error'] == 'no-upstream' and p['branch'] == 'local'"
project_is 7 "p['error'] == 'fetch-failed' and p['error_detail'] and 'hunter2' not in p['error_detail'] and p['behind'] == 0 and p['commit'] == p['remote_commit']"
project_is 8 "p['error'] == 'fetch-timeout' and 'did not end in 3 s' in p['error_detail'] and p['behind'] == 0"
grep -F "| cmp - /yuneta/proj1.before" "$OUT" | grep -q ": exit 0$" || fail "check-projects changed proj1"
nth_has "check-projects-status" 4 "d['state'] == 'failed' and d['reason'] == 'bad-registry' and d['detail']"
nth_has "check-projects-status" 5 "d['state'] == 'failed' and d['reason'] == 'job-lost'"
grep -qx "upgrade yunetas" "$WORK/pipx-source.calls" || fail "the job did not run pipx upgrade yunetas"
grep -qx -- "--version" "$WORK/yunetas-source.calls" || fail "the job did not ask the version of the yunetas CLI"
data_has "build-package-status lines=60" "d['cli_version'] == '1.0.1' and d['tag_cli_version'] == '1.0.2'"
data_has "build-package-status lines=60" "any('WARNING: the yunetas CLI 1.0.1 is older than 1.0.2 of the tag' in l for l in d['log'])"
#   3. the failures
ended "build-package-status lines=12" failed unknown-tag 2
ended "build-package-status lines=13" failed dirty-tree 1
data_has "build-package tag=$TAG_NEXT jobs=6" "d['jobs'] == 3"
data_has "build-package-status lines=14" "d['state'] == 'done' and d['step'] == 6 and d['file'] == '$PKG' and d['jobs'] == 3"
grep -F "grep -q 'WARNING: pipx upgrade yunetas failed (exit 1)" "$OUT" | grep -q ": exit 0$" ||
    fail "a failure of pipx did not leave its WARNING in the log of a job that ends done"
data_has "build-package-status lines=22" "d['state'] == 'done' and d['step'] == 6 and d['file'] == '$PKG'"
grep "^SH 'test " "$OUT" | grep -F "$TAG_NEXT:sub" | grep -q ": exit 0$" ||
    fail "a job did not move the submodule that pointed at its old commit to the commit of the tag $TAG_NEXT"
ended "build-package-status lines=23" failed dirty-tree 1
data_has "build-package-status lines=23" "any(l.startswith('sub: ') and l.endswith(' README') for l in d['log'])"
ended "build-package-status lines=24" failed dirty-tree 1
data_has "build-package-status lines=24" "any(l == 'sub: ? stray' for l in d['log'])"
data_has "build-package-status lines=25" "d['state'] == 'done' and d['step'] == 6 and d['file'] == '$PKG'"
grep -F "SH 'git -C $SRC stash drop" "$OUT" | grep -q ": exit 0$" ||
    fail "the job of lines=25 did not run with a stash in the tree and in sub"
ended "build-package-status lines=15" failed config-not-release 3
ended "build-package-status lines=16" failed step-failed 5
data_has "build-package-status lines=16" "d['exit_code'] == 3 and d['jobs'] == 2"
#   3e. which half of step 5 failed, and its first error; a CLI that does not tell
data_has "build-package-status lines=16" "d['failed_part'] == 'compile' and d['error_line'] == 'src/foo.c:12:5: error: \\'x\\' undeclared'"
ended "build-package-status lines=26" failed step-failed 5
data_has "build-package-status lines=26" "d['failed_part'] == 'package' and d['error_line'] == 'ERROR: no staging tree'"
ended "build-package-status lines=27" failed step-failed 5
data_has "build-package-status lines=27" "d['failed_part'] == '' and d['error_line'] == 'yunetas package ended with 1'"
refused "build-package tag=$TAG_OLD jobs=9" older-tag
data_has "build-package tag=$TAG_OLD jobs=9" "d.get('running_version') == '$TAG_BASE'"
data_has "build-package-status lines=17" "d['state'] == 'done' and d['step'] == 6 and d['file'] == 'yuneta-agent-$TAG_BASE-1-amd64-testos-1.0.deb' and d['tag'] == '$TAG_BASE'"
data_has "build-package-status lines=17" "d['tag_cli_version'] == '' and d['failed_part'] == '' and d['error_line'] == ''"
grep "^SH 'grep -qx 1.0 " "$OUT" | grep -F "$TAG_BASE^{commit}" | grep -q ": exit 0$" ||
    fail "the job of the tag $TAG_BASE (the version of this agent22) did not leave the tree at $TAG_BASE with its external libraries (1.0)"
ended "build-package-status lines=21" failed step-failed 2
data_has "build-package-status lines=21" "any('git fetch --tags did not end in 3 s (build_net_timeout of agent22)' in l for l in d['log'])"
data_has "build-package-status lines=21" "'did not end in 3 s' in d['error_line'] and d['failed_part'] == ''"
[ "$(head -1 "$WORK/job-source.oom" 2>/dev/null)" = "1000" ] ||
    fail "the job does not run with an oom_score_adj of 1000 (the fake yunetas read '$(head -1 "$WORK/job-source.oom" 2>/dev/null)')"
#   The umask of the job: 002, but for the CLI; the logs of nginx stay closed
data_has "build-package-status lines=60" "'configure-libs umask 0002' in d['log']"
[ "$(sort -u "$WORK/umasks-source" 2>/dev/null | tr '\n' ' ')" = "pipx 0022 yunetas 0002 " ] ||
    fail "the job does not run yunetas with umask 002 and pipx with 022: '$(sort -u "$WORK/umasks-source" 2>/dev/null | tr '\n' ' ')'"
grep -q "^d....w..*/packages/deb/dist$" "$WORK/modes-source" 2>/dev/null ||
    fail "a directory that the job made cannot be written by the group: '$(cat "$WORK/modes-source" 2>/dev/null)'"
grep -q "^d....-..*/bin/nginx/logs$" "$WORK/modes-source" 2>/dev/null ||
    fail "the log directory of nginx can be written by the group: '$(cat "$WORK/modes-source" 2>/dev/null)'"
ended "build-package-status lines=18" failed job-lost 2
#   4. reasons of read-built-package, the permission
refused "read-built-package file=nothere.deb" not-a-package
refused "read-built-package file=$PKG length=0" bad-parameter
refused "AS reader@sandbox.test build-package tag=$TAG_NEXT" no-permission
[ "$(result_of "AS builder@sandbox.test build-package-status lines=19")" = "0" ] ||
    fail "build-package-status of an operator with agent22-build-packages did not run"
refused "AS builder@sandbox.test list-built-packages" no-permission
refused "AS reader@sandbox.test check-projects" no-permission
[ "$(result_of "AS builder@sandbox.test check-projects-status")" = "0" ] ||
    fail "check-projects-status of an operator with agent22-build-packages did not run"
#   5. a node of packages
refused "build-package tag=$TAG_NEXT jobs=10" package-node
refused "build-package-status lines=20" package-node
refused "upgrade-agent content64=AA" package-node
[ "$(nth_result "check-projects" 4)" = "0" ] || fail "check-projects did not start on a node of packages"
#   5b. upgrade-agent: one copy of the old main agent, in backups/
[ ! -e "$WORK/sudo.calls" ] || fail "agent22 called sudo: $(cat "$WORK/sudo.calls")"
[ "$(result_of "$UP_702")" = "0" ] || fail "upgrade-agent 7.0.1 -> 7.0.2 did not answer 0"
data_has "$UP_702" "d['backup'] == '/yuneta/agent/backups/yuneta_agent' and not d['backup_was_there'] and d['old_version'] == '7.0.1' and d['new_version'] == '7.0.2'"
grep -qF "SH '$SH_702': exit 0" "$OUT" || fail "upgrade-agent 7.0.1 -> 7.0.2 did not keep 7.0.1 in backups/"
data_has "$UP_702B" "d['backup_was_there'] and d['old_version'] == '7.0.2' and d['new_version'] == '7.0.2'"
grep -qF "SH '$SH_702B': exit 0" "$OUT" || fail "another binary of 7.0.2 replaced the copy of the release before"
data_has "$UP_703" "not d['backup_was_there'] and d['old_version'] == '7.0.2' and d['new_version'] == '7.0.3'"
grep -qF "SH '$SH_703': exit 0" "$OUT" || fail "upgrade-agent 7.0.2 -> 7.0.3 did not keep 7.0.2 alone in backups/"
grep -q "^LINE 'help': \[\[\"EV_MT_COMMAND_ANSWER\", 0, null\]\]$" "$OUT" || fail "the help at the end was not answered"
grep -q "^agent exit code 0$" "$OUT" || fail "the agent did not end in order (it died?)"

#   Phase 2
OUT="$WORK/cc-development.out"
grep -q "^control center exit code 0$" "$OUT" || fail "phase 2: the link to the control center did not live through the lines"
grep -q "^CARD development_machine null$" "$OUT" || fail "the card of a development machine still says development_machine"
refused "list-built-packages" development-machine
refused "read-built-package file=x.deb" development-machine
refused "build-package tag=$TAG_NEXT" development-machine
[ "$(result_of "$UP_702")" = "0" ] || fail "phase 2: upgrade-agent did not answer 0"
data_has "$UP_702" "d['backup'] == '' and not d['backup_was_there']"
grep -qF "SH '$SH_DEV': exit 0" "$OUT" || fail "a development machine kept a copy of the old main agent"
refused "build-package-status" development-machine
refused "check-projects" development-machine
refused "check-projects-status" development-machine
grep -q "^agent exit code 0$" "$OUT" || fail "phase 2: the agent did not end in order (it died?)"

for phase in source development; do
    grep -aq "system memory not free" "$WORK/agent-$phase.log" && fail "phase $phase: the agent ended with memory not free"
    ne=$(grep -ac "ERROR" "$WORK/agent-$phase.log")
    [ "$ne" = "0" ] || fail "phase $phase: the agent logged $ne ERROR(s)"
done
if [ $failed -ne 0 ]; then
    for phase in source development; do
        echo "---- agent log, phase $phase (errors and warnings) ----"
        grep -aE "ERROR|WARNING" "$WORK/agent-$phase.log" | cut -c1-600 | tail -20
    done
    exit 1
fi
echo "TEST PASSED: build-package starts its job as a daemon and answers at once; the job checks out the tag (a detached HEAD, whatever main is at), builds the external libraries that changed, the package and the registered projects; a project that does not build is in projects_failed and does not end the job; check-projects gives what each project has against its remote; a tag older than this agent22 is refused (older-tag); each failure has its reason and step; a running job makes build-package and upgrade-agent busy; a node of packages and a development machine refuse; upgrade-agent keeps one copy of the old main agent in backups/, none on a development machine"
exit 0
