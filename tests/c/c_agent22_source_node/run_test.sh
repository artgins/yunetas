#!/bin/bash
#
#   Run the real yuneta_agent22 in a sandbox, linked to the control center
#   of c_agent22_write_tty (control_center.py), and send it the commands of
#   DESIGN-build-projects.md: a deploy center has a node that builds from
#   source build its registered projects, takes their yunos, and runs the
#   suite of the SDK. The node of the sandbox is in sandbox.sh: real git
#   repositories, a fake yunetas.
#
#   Six phases run at once, each one with its agent22 and its node (a line
#   for the control center takes 2 s). What they pin, phase "projects":
#     1. Before any job, build-projects-status says idle and
#        list-built-yunos gives an empty list. Refused: jobs=300 and lines=0
#        (bad-parameter), a project that is not registered (unknown-project,
#        with the names), no registry (no-projects) and one that is no json
#        (bad-registry). None of them starts a job.
#     2. build-projects answers at once, with its projects in the order of
#        the registry and jobs cut to build_jobs. While it runs, the other
#        jobs are refused, busy, with data.job, and upgrade-agent is not.
#     3. The job goes on after a project that fails. Each case has its state,
#        its step and its reason: updated by two commits, as its remote and
#        with yunetas init first, no-directory, not-a-repository,
#        pull-failed (a changed file: detail says it), build-failed (with
#        the end of its output in log), no-yunos, pull-timeout, bad-name. It
#        runs with 10 more of niceness than the agent, and an oom_score_adj of
#        1000.
#   Phase "read":
#     4. list-built-yunos gives the manifest of each copy: only regular
#        files of outputs/yunos, with the size, the sha256 and the
#        --print-role of each one (null for a file that answers no json).
#        Two projects with a role in common have each one its own yuno.
#     5. read-built-yuno gives a yuno chunk by chunk, the bytes of the file.
#        Refused: another sha256 (changed), a role or a project that is not
#        in the list or that is a path (not-a-yuno), a bad offset, length or
#        sha256 (bad-parameter), and a copy that is a link (read-failed).
#   Phase "again":
#     6. A project that fails keeps its last copy, a new copy replaces the
#        old one whole, and pull=0 leaves the project at its commit. A project
#        that is not registered any more loses its copy.
#     7. build-projects-stop answers at once, and the job ends what it
#        launched and is failed, stopped, with its project. With no job it is
#        refused, not-running. A job killed with SIGKILL is job-lost.
#     8. agent22-read-built-packages lists and reads the yunos and starts
#        nothing. agent22-build-packages is the other way round.
#     9. With no kernel/ (a node of packages): package-node.
#   Phase "suite":
#    10. test-sdk-status says idle, and unknown-test for any test.
#    11. The job installs nothing when the agents on disk are of another
#        commit than the tree (other-sdk) or when the tree has changes
#        (dirty-tree).
#    12. While it builds, upgrade-agent and restart-agent are refused, busy.
#        While it tests, they are not, and the counts grow.
#    13. A job with tests that failed is done: its counts, failed_tests with
#        failed, timeout and not-run, and the output of each one with
#        test=<name>. yunetas test runs with 1024 open files, as in a shell.
#    14. A build that fails is build-failed, a ctest with no test no-tests.
#   Phase "stop", of test-sdk-stop:
#    15. With no job: not-running. In the middle of the build, that left a part
#        of the main agent on disk: the agent of before is back, whole. Of a
#        job killed with SIGKILL there, the next job puts it back.
#    16. In the middle of the tests: the job keeps its counts, and nothing of
#        it lives, not even a process that left its session and ignores the
#        SIGTERM.
#   Phase "development": a development machine refuses the eight commands.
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
for tool in openssl ip sha256sum git python3; do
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
#   The files of the sandbox
#
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$AGENT" "$WORK/yuneta_agent22"
cp "$CC_PY" "$HERE/sandbox.sh" "$WORK/"
printf 'yuneta:x:0:0:yuneta:/yuneta:/bin/bash\n' > "$WORK/passwd"
printf 'yuneta:x:0:yuneta\n' > "$WORK/group"
printf 'NAME="Test OS"\nID=testos\nVERSION_ID="1.0"\nPRETTY_NAME="Test OS 1.0"\n' > "$WORK/os-release"
#   The link's url is tcps://<machine>.<node_owner>.<__output_url__>
MACHINE=$(uname -m | tr _ -)
printf '127.0.0.1 localhost\n127.0.0.1 %s.sandbox.cc.test\n' "$MACHINE" > "$WORK/hosts"

#   yunetas, the parts that the job runs, with the words of the real one:
#     pull    a real git pull --ff-only; REFUSED with a changed file
#     init    makes yunos/build
#     build   "installs" the yunos of /yuneta/roles/<project>: a script that
#             answers --print-role, then 5000 bytes. db_text answers no
#             json, and db_link is a link. It fails for the projects of
#             /yuneta/build-fails, and waits while /yuneta/hold-build is there
#     test    a build that fails while /yuneta/test-build-fails is there, and
#             then the output of ctest in /yuneta/ctest.out. It waits while
#             /yuneta/hold-build is there, and before the line "HOLD" of
#             that output while /yuneta/hold-test is there. While
#             /yuneta/cut-agent is there, its build leaves a part of the main
#             agent on disk; while /yuneta/stray is there, its tests leave a
#             process in a session of its own that ignores the SIGTERM
cat > "$WORK/fake-yunetas" <<'FAKE'
#!/bin/bash
echo "$*" >> /yuneta/yunetas.calls
echo "$1 nice $(nice) oom $(cat /proc/$$/oom_score_adj) files $(ulimit -Sn) base $YUNETAS_BASE" >> /yuneta/yunetas.limits
YUNOS=/yuneta/development/yunetas/outputs/yunos
hold() {
    echo $$ > /yuneta/hold.pid
    while [ -e "/yuneta/$1" ]; do
        sleep 0.1
    done
}
case "$1" in
    pull)
        cd "/yuneta/$2" || exit 1
        if [ -n "$(git status --porcelain)" ]; then
            printf '%s\n' "$2 (/yuneta/$2)" "    REFUSED: changes in tracked files:  M f" "" \
                "$2: REFUSED: changes in tracked files:  M f" "" "pull: 1 repository not pulled. Read why above."
            exit 1
        fi
        git pull --ff-only --recurse-submodules || exit 1
        ;;
    init)
        mkdir -p "/yuneta/$2/yunos/build"
        ;;
    build)
        hold hold-build
        if grep -qx "$2" /yuneta/build-fails 2>/dev/null; then
            for i in $(seq 1 60); do
                echo "compiling $i"
            done
            echo "c_x.c:1:1: error: no such thing"
            exit 1
        fi
        manifest="/yuneta/$2/yunos/build/install_manifest.txt"
        echo "/yuneta/development/yunetas/outputs/share/locale/es/x.mo" > "$manifest"
        for role in $(cat "/yuneta/roles/$2"); do
            rm -f "$YUNOS/$role"
            case "$role" in
                db_link)
                    ln -s db_one "$YUNOS/$role"
                    ;;
                db_text)
                    printf '#!/bin/sh\necho no json\n' > "$YUNOS/$role"
                    ;;
                *)
                    printf '#!/bin/sh\necho %s\nexit 0\n' \
                        "'{\"role\": \"$role\", \"version\": \"1.2.3\", \"build\": {\"static\": true}}'" > "$YUNOS/$role"
                    head -c 5000 /dev/urandom >> "$YUNOS/$role"
                    ;;
            esac
            chmod +x "$YUNOS/$role" 2>/dev/null
            printf '\n%s' "$YUNOS/$role" >> "$manifest"
        done
        echo "build done."
        ;;
    test)
        echo "Running 'make install'"
        if [ -e /yuneta/cut-agent ]; then
            rm /yuneta/agent/yuneta_agent
            echo "#!/bin/sh" > /yuneta/agent/yuneta_agent
        fi
        hold hold-build
        if [ -e /yuneta/test-build-fails ]; then
            echo "make: *** [all] Error 2"
            exit 1
        fi
        while IFS= read -r line; do
            if [ "$line" = HOLD ]; then
                if [ -e /yuneta/stray ]; then
                    setsid bash -c 'trap "" TERM; echo $$ > /yuneta/stray.pid; while :; do sleep 0.2; done' &
                    sleep 0.3
                fi
                hold hold-test
                continue
            fi
            printf '%s\n' "$line"
        done < /yuneta/ctest.out
        exit 1
        ;;
    *)
        exit 1
        ;;
esac
FAKE
#   What ctest writes. The last test that fails writes as many lines as a
#   long one, and the ones of ctest itself end the output of each
cat > "$WORK/ctest.out" <<'CTEST'
Test project /yuneta/development/yunetas/build
        Start 1: group/test_one
        Start 2: test_two
 1/7 Test #1: group/test_one ...................   Passed    0.10 sec
 2/7 Test #2: test_two .........................***Failed    1.25 sec
first line of test_two
FAIL: 1 is not 2

        Start 3: test_three
HOLD
 3/7 Test #3: test_three .......................***Skipped   0.01 sec
 4/7 Test #4: test_four ........................***Timeout  30.02 sec
test_four waits
        Start 5: test_five
 5/7 Test #5: test_five ........................***Exception: SegFault  0.20 sec
 6/7 Test #6: test_six .........................***Not Run   0.00 sec
 7/7 Test #7: test_seven .......................   Passed    0.30 sec

43% tests passed, 4 tests failed out of 7

Total Test time (real) =  32.00 sec
CTEST
printf '#!/bin/sh\nexit 1\n' > "$WORK/fake-systemctl"
printf '#!/bin/sh\necho "$*" >> "%s"\nexit 1\n' "$WORK/sudo.calls" > "$WORK/fake-sudo"
chmod +x "$WORK"/fake-*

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

#   The json of agent22, for each phase
python3 -I - "$WORK" "$AS_X" "$AS_Y" <<'PY'
import json, sys
work, x, y = sys.argv[1:4]
def role(name, permission):
    return {"id": name, "disabled": False, "description": permission, "realm_id": "*",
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
                role("agent22-read-built-packages", "read-built-packages"),
                role("agent22-build-packages", "build-packages"),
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
for phase in ("projects", "read", "again", "suite", "stop", "development"):
    config["global"]["Agent22.development_machine"] = phase == "development"
    with open(f"{work}/yuneta_agent22-{phase}.json", "w") as f:
        json.dump(config, f, indent=4)
PY

PHASES="projects read again suite stop development"
SRC=/yuneta/development/yunetas
# What a job of agent22 has, whatever the priority this test was run with
JOB_NICE=$(( $(nice) + 10 > 19 ? 19 : $(nice) + 10 ))
JOB=/yuneta/agent/build-projects
REGISTRY=/yuneta/.yuneta/projects.json
wait_job() {    # directory of the job
    echo "SH for i in \$(seq 1 300); do grep -q '\"state\": *\"running\"' /yuneta/agent/$1/status || break; sleep 0.1; done"
}
WAIT_BUILD=$(wait_job build-projects)
WAIT_TEST=$(wait_job test-sdk)
#   A line of SH that waits for a text in the status of a job
until_status() {    # directory of the job, extended regex
    echo "SH for i in \$(seq 1 100); do grep -Eq '$2' /yuneta/agent/$1/status && exit 0; sleep 0.1; done; exit 1"
}

#
#   The phases run at once: each one has its namespaces and its files
#   of $WORK
#
timeout 300 unshare -rmn --pid --fork --mount-proc bash "$WORK/sandbox.sh" "$WORK" projects \
    'DATA build-projects-status lines=10' \
    'DATA list-built-yunos' \
    'DATA build-projects pull=0' \
    "SH echo '{' > $REGISTRY" \
    'DATA build-projects pull=1' \
    "SH cp /yuneta/registry-all.json $REGISTRY" \
    'DATA build-projects jobs=300' \
    'DATA build-projects projects=proj1,nope,proj2' \
    'DATA build-projects-status lines=0' \
    "SH test ! -e $JOB && touch /yuneta/hold-build" \
    'DATA build-projects jobs=9' \
    "$(until_status build-projects '"step": "build"')" \
    'DATA build-projects-status lines=11' \
    'DATA build-projects jobs=2' \
    'DATA test-sdk' \
    'DATA check-projects' \
    'DATA build-package tag=999.9.9' \
    'DATA upgrade-agent' \
    'SH rm /yuneta/hold-build' \
    "$WAIT_BUILD" \
    'DATA build-projects-status lines=60' \
    "SH rm -rf $SRC/kernel" \
    'DATA build-projects jobs=3' \
    'DATA list-built-yunos project=proj1' \
    'help' &

timeout 300 unshare -rmn --pid --fork --mount-proc bash "$WORK/sandbox.sh" "$WORK" read \
    "SH cp /yuneta/registry-two.json $REGISTRY" \
    'DATA build-projects' \
    "$WAIT_BUILD" \
    'DATA list-built-yunos project=proj2' \
    'DATA list-built-yunos project=proj6' \
    'DATA list-built-yunos project=../yunos' \
    'DATA list-built-yunos project=' \
    "SH cp $JOB/yunos/proj1/*Z/db_one $WORK/db_one && ! cmp -s $SRC/outputs/yunos/db_one $WORK/db_one && ls -A $JOB/yunos/proj1 | wc -l > $WORK/proj1.entries" \
    'DATA read-built-yuno project=proj1 role=db_one length=2000' \
    'DATA read-built-yuno project=proj1 role=db_one length=2000 offset=2000' \
    'DATA read-built-yuno project=proj1 role=db_one offset=4000' \
    'DATA read-built-yuno project=proj1 role=db_one offset=999999' \
    'DATA read-built-yuno project=proj1 role=db_one length=9000000' \
    'DATA read-built-yuno project=proj1 role=db_one sha256=abc' \
    "DATA read-built-yuno project=proj1 role=db_one sha256=$(printf '0%.0s' $(seq 1 64))" \
    'DATA read-built-yuno project=proj1 role=db_link' \
    'DATA read-built-yuno project=proj1 role=../manifest.json' \
    'DATA read-built-yuno project=../yunos/proj1 role=db_one' \
    'DATA read-built-yuno project=proj9 role=db_one' \
    "SH cd $JOB/yunos/proj1/*Z && mv db_two away && ln -s away db_two" \
    'DATA read-built-yuno project=proj1 role=db_two' \
    'help' &

timeout 300 unshare -rmn --pid --fork --mount-proc bash "$WORK/sandbox.sh" "$WORK" again \
    "SH cp /yuneta/registry-two.json $REGISTRY" \
    'DATA build-projects' \
    "$WAIT_BUILD" \
    "SH echo proj1 > /yuneta/build-fails && cat $JOB/yunos/proj1/manifest.json > $WORK/proj1.manifest" \
    'DATA build-projects projects=proj1' \
    "$WAIT_BUILD" \
    'DATA build-projects-status lines=61' \
    "SH cmp $JOB/yunos/proj1/manifest.json $WORK/proj1.manifest && test -e $JOB/yunos/proj1/*Z/db_one" \
    'SH rm /yuneta/build-fails && cd /yuneta/projwork && echo four > f && git -c user.name=t -c user.email=t@t commit -qam four && git push -q /yuneta/proj.git main' \
    'DATA build-projects projects=proj1 pull=0' \
    "$WAIT_BUILD" \
    'DATA build-projects-status lines=62' \
    "SH test \$(ls -d $JOB/yunos/proj1/*Z | wc -l) = 1 && ! cmp -s $JOB/yunos/proj1/manifest.json $WORK/proj1.manifest" \
    'SH touch /yuneta/hold-build' \
    'DATA build-projects pull=0 jobs=1' \
    "$(until_status build-projects '"step": "build"')" \
    'DATA build-projects-stop' \
    "$WAIT_BUILD" \
    'DATA build-projects-status lines=63' \
    'SH ! kill -0 $(cat /yuneta/hold.pid)' \
    'DATA build-projects-stop' \
    'DATA build-projects pull=0 jobs=2 projects=proj2' \
    "$(until_status build-projects '"step": "build"')" \
    "SH kill -9 \$(cat $JOB/pid); sleep 0.5" \
    'DATA build-projects-status lines=64' \
    "SH rm /yuneta/hold-build; cp /yuneta/registry-one.json $REGISTRY" \
    "ASSERTION_KEY $WORK/as.key" \
    'DATA AS reader@sandbox.test build-projects' \
    'DATA AS reader@sandbox.test list-built-yunos' \
    'DATA AS builder@sandbox.test read-built-yuno project=proj1 role=db_one' \
    'DATA AS builder@sandbox.test build-projects' \
    "$WAIT_BUILD" \
    "SH ls $JOB/yunos > $WORK/projects.copies" \
    'help' &

timeout 300 unshare -rmn --pid --fork --mount-proc bash "$WORK/sandbox.sh" "$WORK" suite \
    'DATA test-sdk-status lines=10' \
    'DATA test-sdk-status test=test_two' \
    'DATA test-sdk jobs=300' \
    "SH cp $WORK/ctest.out /yuneta/ctest.out && cp /yuneta/registry-two.json $REGISTRY" \
    'DATA test-sdk jobs=1' \
    "$WAIT_TEST" \
    'DATA test-sdk-status lines=11' \
    'SH mv /yuneta/yuneta_agent22.right /yuneta/agent/yuneta_agent22' \
    "SH touch $SRC/stray" \
    'DATA test-sdk jobs=2' \
    "$WAIT_TEST" \
    'DATA test-sdk-status lines=12' \
    "SH rm $SRC/stray && test ! -e /yuneta/yunetas.calls && touch /yuneta/hold-build /yuneta/hold-test" \
    'DATA test-sdk' \
    "$(until_status test-sdk '"step": "build"')" \
    'DATA test-sdk-status lines=13' \
    'DATA upgrade-agent' \
    'DATA restart-agent' \
    'DATA build-projects' \
    'DATA test-sdk serial=0' \
    'SH rm /yuneta/hold-build' \
    "$(until_status test-sdk '"failed": 1')" \
    'DATA test-sdk-status lines=14' \
    'DATA test-sdk-status test=test_two lines=20' \
    'DATA upgrade-agent content64=' \
    'DATA check-projects' \
    'SH rm /yuneta/hold-test' \
    "$WAIT_TEST" \
    'DATA test-sdk-status lines=15' \
    'DATA test-sdk-status test=test_two lines=1000' \
    'DATA test-sdk-status test=test_four' \
    'DATA test-sdk-status test=test_six' \
    'DATA test-sdk-status test=group/test_one' \
    'SH touch /yuneta/test-build-fails' \
    'DATA test-sdk serial=1' \
    "$WAIT_TEST" \
    'DATA test-sdk-status lines=16' \
    'SH rm /yuneta/test-build-fails; echo "Test project /x" > /yuneta/ctest.out; echo "No tests were found!!!" >> /yuneta/ctest.out' \
    'DATA test-sdk jobs=3' \
    "$WAIT_TEST" \
    'DATA test-sdk-status lines=17' \
    'help' &

timeout 300 unshare -rmn --pid --fork --mount-proc bash "$WORK/sandbox.sh" "$WORK" stop \
    'DATA test-sdk-stop' \
    "SH mv /yuneta/yuneta_agent22.right /yuneta/agent/yuneta_agent22 && cp /yuneta/agent/yuneta_agent /yuneta/whole && touch /yuneta/hold-build /yuneta/cut-agent" \
    'DATA test-sdk jobs=1' \
    'SH for i in $(seq 1 100); do cmp -s /yuneta/whole /yuneta/agent/yuneta_agent || exit 0; sleep 0.1; done; exit 1' \
    'DATA test-sdk-stop' \
    "$WAIT_TEST" \
    'DATA test-sdk-status lines=18' \
    'SH cmp /yuneta/whole /yuneta/agent/yuneta_agent && test -x /yuneta/agent/yuneta_agent && test ! -e /yuneta/agent/test-sdk/before' \
    'DATA test-sdk jobs=1' \
    'SH for i in $(seq 1 100); do cmp -s /yuneta/whole /yuneta/agent/yuneta_agent || exit 0; sleep 0.1; done; exit 1' \
    'SH kill -9 $(cat /yuneta/agent/test-sdk/pid); sleep 0.5; ! cmp -s /yuneta/whole /yuneta/agent/yuneta_agent' \
    "SH rm /yuneta/hold-build /yuneta/cut-agent; cp $WORK/ctest.out /yuneta/ctest.out && touch /yuneta/hold-test /yuneta/stray" \
    'DATA test-sdk jobs=2 serial=1' \
    "$(until_status test-sdk '"failed": 1')" \
    'SH cmp /yuneta/whole /yuneta/agent/yuneta_agent' \
    'DATA test-sdk-status lines=20' \
    'SH for i in $(seq 1 50); do kill -0 $(cat /yuneta/stray.pid) && exit 0; sleep 0.1; done; exit 1' \
    'DATA test-sdk-stop' \
    'DATA build-projects-stop' \
    "$WAIT_TEST" \
    'DATA test-sdk-status lines=19' \
    'SH ! kill -0 $(cat /yuneta/stray.pid)' \
    'SH ! kill -0 $(cat /yuneta/hold.pid)' \
    "SH rm -rf $SRC/kernel" \
    'DATA test-sdk-stop' \
    'help' &

timeout 120 unshare -rmn --pid --fork --mount-proc bash "$WORK/sandbox.sh" "$WORK" development \
    'DATA build-projects' \
    'DATA build-projects-status' \
    'DATA list-built-yunos' \
    'DATA read-built-yuno project=proj1 role=db_one' \
    'DATA test-sdk' \
    'DATA test-sdk-status' \
    'DATA build-projects-stop' \
    'DATA test-sdk-stop' \
    'help' &
wait

#
#   Check
#
for phase in $PHASES; do
    echo "---- control center, phase $phase ----"
    cut -c1-300 "$WORK/cc-$phase.out" 2>/dev/null
done
failed=0
fail() {
    echo "TEST FAILED: $1"
    failed=1
}
#   A line that a phase sends more than once: N=2 is its second answer
result_of() {   # the result of the answer to a line: 0, -1, or nothing
    grep -F "LINE '$1': " "$OUT" | sed -n "${N:-1}p" | sed -n 's/.*"EV_MT_COMMAND_ANSWER", \(-\{0,1\}[0-9]*\),.*/\1/p'
}
data_of() {
    grep -F "DATA '$1': " "$OUT" | sed -n "${N:-1}p" | sed "s/^DATA '[^']*': //"
}
#   data_has <line> <python expression on d, the data>: it must be true.
#   The expression is one of this file's (eval), never data of the agent.
data_has() {
    data_of "$1" | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
p = {x["name"]: x for x in d.get("projects", []) if isinstance(x, dict)} if isinstance(d, dict) else {}
if not eval(sys.argv[1]):
    print("    data of the line:", json.dumps(d)[:3000])
    sys.exit(1)
' "$2" || fail "'$1': its data does not hold $2"
}
started() {     # line
    [ "$(result_of "$1")" = "0" ] || fail "'$1' did not start its job"
    data_has "$1" "d['state'] == 'running' and d['pid'] > 0 and len(d['job_id']) == 16"
}
refused() {     # line, reason
    [ "$(result_of "$1")" = "-1" ] || fail "'$1' was not refused"
    data_has "$1" "d['reason'] == '$2'"
}
stopping() {    # line
    [ "$(result_of "$1")" = "0" ] || fail "'$1' did not stop the job"
    data_has "$1" "d['state'] == 'running' and d['pid'] > 0 and len(d['job_id']) == 16"
}
busy() {        # line, the job that runs
    refused "$1" busy
    data_has "$1" "d['job'] == '$2'"
}
sh_ok() {       # a piece of a line SH
    grep "^SH " "$OUT" | grep -F -- "$1" | grep -q ": exit 0$" || fail "not true: $1"
}

#   Phase projects
OUT="$WORK/cc-projects.out"
data_has "build-projects-status lines=10" "d == {'state': 'idle', 'projects': [], 'log': []}"
[ "$(result_of "list-built-yunos")" = "0" ] || fail "list-built-yunos with no copy is an error"
data_has "list-built-yunos" "d == []"
refused "build-projects pull=0" no-projects
refused "build-projects pull=1" bad-registry
refused "build-projects jobs=300" bad-parameter
refused "build-projects projects=proj1,nope,proj2" unknown-project
data_has "build-projects projects=proj1,nope,proj2" "d['unknown'] == ['nope'] and d['registered'][0] == 'proj1' and len(d['registered']) == 9"
refused "build-projects-status lines=0" bad-parameter
sh_ok "test ! -e $JOB"
#   The job
started "build-projects jobs=9"
data_has "build-projects jobs=9" "d['jobs'] == 3 and d['pull'] is True and d['projects'] == ['proj%d' % n for n in range(1, 9)] + ['bad name']"
data_has "build-projects-status lines=11" "d['state'] == 'running' and p['proj1']['state'] == 'running' and p['proj1']['step'] == 'build' and p['proj1']['pull'] == 'updated' and p['proj2']['state'] == 'waiting' and p['proj2']['step'] == '' and len(p) == 9"
busy "build-projects jobs=2" build-projects
busy "test-sdk" build-projects
busy "check-projects" build-projects
busy "build-package tag=999.9.9" build-projects
[ "$(result_of "upgrade-agent")" = "-1" ] || fail "upgrade-agent with no content64 was not refused"
grep -F "COMMENT 'upgrade-agent': " "$OUT" | grep -q "No data in content64" || fail "upgrade-agent is busy while build-projects runs"
LAST="build-projects-status lines=60"
data_has "$LAST" "d['state'] == 'done' and d['reason'] == '' and d['ended_at'] and d['pull'] is True and d['jobs'] == 3 and d['sdk_version'] == '9.8.7' and len(d['sdk_commit']) == 40"
data_has "$LAST" "(lambda q: q['state'] == 'done' and q['step'] == '' and q['pull'] == 'updated' and q['commits'] == 2 and q['build'] == 'done' and q['yunos'] == 3 and q['branch'] == 'main' and q['commit_before'] != q['commit_after'] and len(q['commit_after']) == 40 and q['log'] == [])(p['proj1'])"
data_has "$LAST" "(lambda q: q['state'] == 'done' and q['pull'] == 'up_to_date' and q['commits'] == 0 and q['yunos'] == 2 and q['commit_before'] == q['commit_after'])(p['proj2'])"
data_has "$LAST" "(lambda q: q['state'] == 'failed' and q['reason'] == 'no-directory' and q['build'] == 'not_done' and q['pull'] == '')(p['proj3'])"
data_has "$LAST" "p['proj4']['reason'] == 'not-a-repository'"
data_has "$LAST" "(lambda q: q['state'] == 'failed' and q['reason'] == 'pull-failed' and q['step'] == 'pull' and q['pull'] == 'failed' and q['build'] == 'not_done' and q['detail'] == 'changes in tracked files:  M f' and q['log'])(p['proj5'])"
data_has "$LAST" "(lambda q: q['state'] == 'failed' and q['reason'] == 'build-failed' and q['step'] == 'build' and q['build'] == 'failed' and len(q['log']) == 40 and q['log'][-1] == 'c_x.c:1:1: error: no such thing')(p['proj6'])"
data_has "$LAST" "(lambda q: q['reason'] == 'no-yunos' and q['step'] == 'copy' and q['build'] == 'done')(p['proj7'])"
data_has "$LAST" "(lambda q: q['reason'] == 'pull-timeout' and 'did not end in 3 s' in q['detail'])(p['proj8'])"
data_has "$LAST" "p['bad name']['reason'] == 'bad-name'"
grep -qx "init proj2" "$WORK/yunetas-projects.calls" || fail "proj2, with no yunos/build, had no yunetas init"
grep -qx "init proj1" "$WORK/yunetas-projects.calls" && fail "proj1 has yunos/build, and yunetas init ran"
grep -qx "build proj1 -j 3" "$WORK/yunetas-projects.calls" || fail "yunetas build did not run with -j 3 (build_jobs)"
grep -q "^build nice $JOB_NICE oom 1000 files [0-9]* base $SRC$" "$WORK/yunetas-projects.limits" ||
    fail "the build does not give way to the yunos: $(grep -m1 "^build" "$WORK/yunetas-projects.limits")"
refused "build-projects jobs=3" package-node
refused "list-built-yunos project=proj1" package-node

#   Phase read: the list
OUT="$WORK/cc-read.out"
data_has "list-built-yunos project=" "[m['project'] for m in d] == ['proj1', 'proj2']"
data_has "list-built-yunos project=" "(lambda m: [y['role'] for y in m['yunos']] == ['db_one', 'db_text', 'db_two'] and m['target'] == 'testos-1.0' and m['machine'] == '$(uname -m)' and m['branch'] == 'main' and m['dirty'] is False and m['sdk_version'] == '9.8.7' and m['built_at'])(d[0])"
data_has "list-built-yunos project=" "[y['print_role'] and y['print_role']['role'] for y in d[0]['yunos']] == ['db_one', None, 'db_two']"
SHA=$(sha256sum "$WORK/db_one" | cut -c1-64)
data_has "list-built-yunos project=" "d[0]['yunos'][0]['sha256'] == '$SHA' and d[0]['yunos'][0]['size'] == $(stat -c %s "$WORK/db_one")"
data_has "list-built-yunos project=proj2" "[m['project'] for m in d] == ['proj2'] and [y['role'] for y in d[0]['yunos']] == ['db_one', 'db_other'] and d[0]['yunos'][0]['sha256'] != '$SHA'"
sh_ok "! cmp -s $SRC/outputs/yunos/db_one $WORK/db_one"
data_has "list-built-yunos project=proj6" "d == []"
data_has "list-built-yunos project=../yunos" "d == []"
[ "$(cat "$WORK/proj1.entries")" = "2" ] || fail "the copy of proj1 is not one directory and its manifest"
#   The read
for line in "length=2000" "length=2000 offset=2000" "offset=4000"; do
    data_of "read-built-yuno project=proj1 role=db_one $line" |
        python3 -I -c 'import base64, json, sys; sys.stdout.buffer.write(base64.b64decode(json.load(sys.stdin)["content64"]))'
done > "$WORK/db_one.read"
cmp "$WORK/db_one.read" "$WORK/db_one" || fail "the chunks of read-built-yuno are not the yuno"
data_has "read-built-yuno project=proj1 role=db_one length=2000" "d['eof'] is False and d['length'] == 2000 and d['sha256'] == '$SHA' and d['mtime'] > 0"
data_has "read-built-yuno project=proj1 role=db_one offset=4000" "d['eof'] is True and d['offset'] == 4000 and d['size'] == 4000 + d['length']"
refused "read-built-yuno project=proj1 role=db_one offset=999999" bad-parameter
refused "read-built-yuno project=proj1 role=db_one length=9000000" bad-parameter
refused "read-built-yuno project=proj1 role=db_one sha256=abc" bad-parameter
refused "read-built-yuno project=proj1 role=db_one sha256=$(printf '0%.0s' $(seq 1 64))" changed
refused "read-built-yuno project=proj1 role=db_link" not-a-yuno
refused "read-built-yuno project=proj1 role=../manifest.json" not-a-yuno
refused "read-built-yuno project=../yunos/proj1 role=db_one" not-a-yuno
refused "read-built-yuno project=proj9 role=db_one" not-a-yuno
refused "read-built-yuno project=proj1 role=db_two" read-failed

#   Phase again: a project that fails keeps its copy; a new one replaces it whole
OUT="$WORK/cc-again.out"
started "build-projects projects=proj1"
data_has "build-projects-status lines=61" "d['state'] == 'done' and list(p) == ['proj1'] and p['proj1']['reason'] == 'build-failed' and p['proj1']['pull'] == 'up_to_date'"
sh_ok "cmp $JOB/yunos/proj1/manifest.json $WORK/proj1.manifest && test -e"
data_has "build-projects-status lines=62" "p['proj1']['state'] == 'done' and p['proj1']['pull'] == 'not_asked' and p['proj1']['commits'] == 0 and p['proj1']['commit_before'] == p['proj1']['commit_after'] and d['pull'] is False"
sh_ok "! cmp -s $JOB/yunos/proj1/manifest.json"
#   A job that is stopped, and one that dies
stopping "build-projects-stop"
N=2 refused "build-projects-stop" not-running
data_has "build-projects-status lines=63" "d['state'] == 'failed' and d['reason'] == 'stopped' and p['proj1']['state'] == 'failed' and p['proj1']['reason'] == 'stopped' and p['proj2']['state'] == 'waiting'"
sh_ok '! kill -0 $(cat /yuneta/hold.pid)'
data_has "build-projects-status lines=64" "d['state'] == 'failed' and d['reason'] == 'job-lost' and p['proj2']['state'] == 'running'"
#   The permissions
refused "AS reader@sandbox.test build-projects" no-permission
data_has "AS reader@sandbox.test list-built-yunos" "[m['project'] for m in d] == ['proj1', 'proj2']"
refused "AS builder@sandbox.test read-built-yuno project=proj1 role=db_one" no-permission
started "AS builder@sandbox.test build-projects"
[ "$(cat "$WORK/projects.copies")" = "proj2" ] || fail "proj1 is not registered any more, and its copy is there"

#   Phase suite
OUT="$WORK/cc-suite.out"
data_has "test-sdk-status lines=10" "d == {'state': 'idle', 'failed_tests': [], 'log': []}"
refused "test-sdk-status test=test_two" unknown-test
refused "test-sdk jobs=300" bad-parameter
started "test-sdk jobs=1"
data_has "test-sdk-status lines=11" "d['state'] == 'failed' and d['reason'] == 'other-sdk' and d['step'] == 'check' and d['build'] == '' and '/yuneta/agent/yuneta_agent22' in d['detail'] and d['sdk_version'] == '9.8.7'"
data_has "test-sdk-status lines=12" "d['state'] == 'failed' and d['reason'] == 'dirty-tree' and 'stray' in d['detail']"
sh_ok "test ! -e /yuneta/yunetas.calls"
started "test-sdk"
data_has "test-sdk" "d['jobs'] == 3 and d['serial'] is False"
data_has "test-sdk-status lines=13" "d['state'] == 'running' and d['step'] == 'build' and d['build'] == '' and d['total'] == 0"
busy "upgrade-agent" test-sdk
busy "restart-agent" test-sdk
busy "build-projects" test-sdk
busy "test-sdk serial=0" test-sdk
data_has "test-sdk-status lines=14" "d['state'] == 'running' and d['step'] == 'test' and d['build'] == 'done' and d['total'] == 7 and d['passed'] == 1 and d['failed'] == 1 and d['skipped'] == 0"
data_has "test-sdk-status test=test_two lines=20" "d['log'] == ['first line of test_two', 'FAIL: 1 is not 2', '']"
grep -F "COMMENT 'upgrade-agent content64=': " "$OUT" | grep -q "No data in content64" || fail "upgrade-agent is busy while the tests run"
busy "check-projects" test-sdk
data_has "test-sdk-status lines=15" "d['state'] == 'done' and d['reason'] == '' and (d['total'], d['passed'], d['failed'], d['skipped']) == (7, 2, 4, 1)"
data_has "test-sdk-status lines=15" "[(t['name'], t['result'], t['seconds']) for t in d['failed_tests']] == [('test_two', 'failed', 1.25), ('test_four', 'timeout', 30.02), ('test_five', 'failed', 0.2), ('test_six', 'not-run', 0.0)]"
data_has "test-sdk-status lines=15" "len(d['log']) == 15 and '43% tests passed, 4 tests failed out of 7' in d['log']"
data_has "test-sdk-status test=test_two lines=1000" "d['log'] == ['first line of test_two', 'FAIL: 1 is not 2', '']"
data_has "test-sdk-status test=test_four" "d['log'] == ['test_four waits']"
data_has "test-sdk-status test=test_six" "d['log'] == []"
refused "test-sdk-status test=group/test_one" unknown-test
grep -qx "test -j 3" "$WORK/yunetas-suite.calls" || fail "yunetas test did not run with -j 3 (build_jobs)"
grep -q "^test nice $JOB_NICE oom 1000 files 1024 base $SRC$" "$WORK/yunetas-suite.limits" ||
    fail "the limits of yunetas test: $(head -1 "$WORK/yunetas-suite.limits")"
grep -qx "test -j 3 --serial" "$WORK/yunetas-suite.calls" || fail "serial=1 did not run yunetas test --serial"
data_has "test-sdk-status lines=16" "d['state'] == 'failed' and d['reason'] == 'build-failed' and d['build'] == 'failed' and d['total'] == 0 and d['failed_tests'] == [] and d['serial'] is True and 'Error 2' in d['detail']"
data_has "test-sdk-status lines=17" "d['state'] == 'failed' and d['reason'] == 'no-tests' and d['build'] == 'done'"

#   Phase stop
OUT="$WORK/cc-stop.out"
refused "test-sdk-stop" not-running
sh_ok "cmp -s /yuneta/whole /yuneta/agent/yuneta_agent || exit 0"
N=2 stopping "test-sdk-stop"
data_has "test-sdk-status lines=18" "d['state'] == 'failed' and d['reason'] == 'stopped' and d['step'] == 'build' and d['total'] == 0 and any('the one of before is back' in l for l in d['log'])"
sh_ok "cmp /yuneta/whole /yuneta/agent/yuneta_agent && test -x"
sh_ok "kill -9"
sh_ok "cmp /yuneta/whole /yuneta/agent/yuneta_agent'"
data_has "test-sdk-status lines=20" "d['step'] == 'test' and any('a job that died left /yuneta/agent/yuneta_agent not whole' in l for l in d['log'])"
sh_ok 'do kill -0 $(cat /yuneta/stray.pid) && exit 0'
N=3 stopping "test-sdk-stop"
refused "build-projects-stop" not-running
data_has "test-sdk-status lines=19" "d['state'] == 'failed' and d['reason'] == 'stopped' and d['step'] == 'test' and d['total'] == 7 and d['passed'] == 1 and d['failed'] == 1 and d['failed_tests'][0]['name'] == 'test_two'"
sh_ok '! kill -0 $(cat /yuneta/stray.pid)'
sh_ok '! kill -0 $(cat /yuneta/hold.pid)'
N=4 refused "test-sdk-stop" package-node

#   Phase development
OUT="$WORK/cc-development.out"
for line in "build-projects" "build-projects-status" "list-built-yunos" \
        "read-built-yuno project=proj1 role=db_one" "test-sdk" "test-sdk-status" \
        "build-projects-stop" "test-sdk-stop"; do
    refused "$line" development-machine
done

#   The errors that some lines make on purpose: a registry
#   that is no json, and a copy that is a link
EXPECTED_ERRORS="registry of projects is not|Cannot load json file|JSON data INVALID|json_loadfd|is not the regular file of its manifest"
for phase in $PHASES; do
    OUT="$WORK/cc-$phase.out"
    grep -q "^control center exit code 0$" "$OUT" || fail "phase $phase: the link to the control center did not live through the lines"
    grep -q "^LINE 'help': \[\[\"EV_MT_COMMAND_ANSWER\", 0, null\]\]$" "$OUT" || fail "phase $phase: the help at the end was not answered"
    grep -q "^agent exit code 0$" "$OUT" || fail "phase $phase: the agent did not end in order (it died?)"
    grep -aq "system memory not free" "$WORK/agent-$phase.log" && fail "phase $phase: the agent ended with memory not free"
    errors=$(grep -aE "ERROR|CRITICAL" "$WORK/agent-$phase.log" | grep -avE "$EXPECTED_ERRORS")
    [ -z "$errors" ] || fail "phase $phase: the agent logged errors: $(echo "$errors" | cut -c1-600 | head -5)"
done
[ ! -e "$WORK/sudo.calls" ] || fail "agent22 called sudo: $(cat "$WORK/sudo.calls")"
if [ $failed -ne 0 ]; then
    for phase in $PHASES; do
        echo "---- agent log, phase $phase (errors and warnings) ----"
        grep -aE "ERROR|WARNING|CRITICAL" "$WORK/agent-$phase.log" | cut -c1-600 | tail -20
    done
    exit 1
fi
echo "TEST PASSED: build-projects pulls, builds and copies the yunos of the registered projects, one that fails does not stop the next ones and keeps its last copy; list-built-yunos and read-built-yuno give the copies and nothing else; a job that is stopped ends all that it launched, and leaves the agents whole; test-sdk tests only the SDK that the node has, and gives its counts, the tests that failed and their output; the jobs refuse each other with data.job; a node of packages and a development machine refuse"
exit 0
