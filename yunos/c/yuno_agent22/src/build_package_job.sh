#!/bin/bash
#
#   The job of build-package (agent22): build the package of this node at a
#   tag, for a deploy center that takes it later with read-built-package.
#
#   agent22 carries this file in its binary (build_package_job.h, made from
#   it by embed_text.cmake), so the job's own checkout of the tag cannot
#   change it while it runs. At each build-package, agent22 writes it as
#   job.sh in /yuneta/agent/build-package/, with the `request` (job_id, tag,
#   jobs, net_timeout) and the first `status` beside it, runs it as a
#   daemon (a session of its own, stdio on /dev/null), and writes its `pid`
#   there. A restart of the agents does not stop the job: the units of the
#   agents stop their agent only (KillMode=process), as the yunos that the
#   agent runs live on.
#
#   The job gives way to the yunos of the node: a niceness of 10, and an
#   oom_score_adj of 1000, so that the kernel ends the build first when the
#   memory runs out, never a yuno. It compiles with `jobs` jobs at most
#   (when jobs is not 0), configure-libs.sh too: that script takes
#   MAKEFLAGS=-j$(nproc), and nproc gives OMP_NUM_THREADS, which the job
#   sets to jobs (up to 7.32.13 it took every core).
#   Each network step that the job runs (git fetch, git submodule update,
#   extrae.sh) lasts net_timeout seconds at most (build_net_timeout of
#   agent22, 0: no limit): a network that is down ends the job,
#   step-failed, instead of holding it, and build-package and upgrade-agent
#   with it, with no end (up to 7.32.13). configure-libs.sh also uses the
#   network (git submodule update, pip install), but it compiles for an
#   hour or more on a board, so no timeout of the job can bound it. There,
#   and in every git of the job, a transfer that stalls ends: git stops an
#   http(s) transfer that moves less than 1000 bytes per second for 120 s.
#   pip keeps its own limit: a read waits 15 s at most (its --timeout).
#
#   The job runs with umask 002: what it makes below /yuneta can be written
#   by the group yuneta, as the postinst of the package sets it, so another
#   user of the group can build in the same tree (up to 7.36.1 it had the 022
#   of the agents, and left directories closed to the group). Two things keep
#   the group out: the yunetas CLI, which is not below /yuneta, and the log
#   directory of nginx, which logrotate skips when the group can write in it.
#   The packagers set a umask of their own: the package is the same.
#
#   The steps, each named in `status` (key=value lines, rewritten whole):
#     1 check     the tree is clean: no file of the tree or of a submodule
#                 changed. A submodule that only points at another commit
#                 is no change (a step 2 cut after the checkout leaves
#                 that): step 2 moves it to the commit of the tag. Up to
#                 7.32.13 it was dirty-tree, until a person came
#     2 git       git fetch --tags, then the tag checked out with its
#                 submodules: a detached HEAD at the tag, whatever main is
#                 at (up to 7.32.11 the job pulled main, and main had to be
#                 at the tag: any later commit, a doc one too, stopped it)
#                 agent22 refuses a tag older than itself before the job.
#                 Then the yunetas CLI is upgraded from PyPI (pipx upgrade
#                 yunetas): steps 5 and 6 run it, and up to 7.34.2 the node
#                 kept the CLI it had. A failure of pipx is a WARNING and
#                 the job goes on; so is a CLI older than the __version__
#                 of utils/python/tui_yunetas at the tag. `status` gives
#                 both versions (cli_version, tag_cli_version)
#     3 config    .config is the release configuration (yunetas config diff)
#     4 ext-libs  ./extrae.sh && ./configure-libs.sh, only when the
#                 installed external libraries are not those of
#                 configure-libs.sh (its VERSION)
#     5 package   yunetas package -y (it makes outputs/ again)
#     6 projects  yunetas build of each registered project: the package
#                 made outputs/ again without their yunos. A project that
#                 does not build is a WARNING: the package is made, the
#                 other projects are built, and the job ends done with the
#                 project in projects_failed (up to 7.37.1 the job was
#                 failed, step-failed, and the projects after it were not
#                 built)
#
#   A failure ends the job with state=failed and a reason that a program
#   can read: dirty-tree, unknown-tag, config-not-release, stopped,
#   step-failed. With step-failed, error_line is the first line of the log of
#   that step that says an error (or what the job says of it), and in step 5
#   failed_part tells the build of the SDK (compile) from the builder of the
#   package (package), and with package the line is of the log of the builder.
#   It is the exit code of `yunetas package`, 3 or 4: it is empty with a CLI
#   up to 1.8.2, which answers 1 for both.
#
#   The job holds `lock` while it runs: agent22 takes it for an instant to
#   tell a job that runs from one that died.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

DIR=$(dirname "$(readlink -f "$0")")
SRC=/yuneta/development/yunetas
STATUS="$DIR/status"
NGINX_LOGS=/yuneta/bin/nginx/logs
umask 002

#
#   One job at a time
#
exec 9>>"$DIR/lock"
if ! flock -w 30 9; then
    echo "another build-package job holds $DIR/lock" >> "$DIR/job.log"
    exit 1
fi
exec >> "$DIR/job.log" 2>&1 < /dev/null
renice -n 10 -p $$ > /dev/null     # the yunos of the node go first
if ! echo 1000 > /proc/$$/oom_score_adj; then
    echo "cannot raise the oom_score_adj of the job: the OOM killer may take a yuno before it"
fi

#
#   The request
#
JOB_ID=""
TAG=""
JOBS=""
NET_TIMEOUT=""
while IFS='=' read -r key value; do
    case "$key" in
        job_id)
            JOB_ID="$value"
            ;;
        tag)
            TAG="$value"
            ;;
        jobs)
            JOBS="$value"
            ;;
        net_timeout)
            NET_TIMEOUT="$value"
            ;;
    esac
done < "$DIR/request"
if ! [[ "$JOB_ID" =~ ^[0-9]{8}T[0-9]{6}Z$ && "$TAG" =~ ^[0-9]+(\.[0-9]+)*$ && "$JOBS" =~ ^[0-9]+$ &&
        "$NET_TIMEOUT" =~ ^[0-9]+$ ]]; then
    echo "bad request in $DIR/request: job_id '$JOB_ID', tag '$TAG', jobs '$JOBS', net_timeout '$NET_TIMEOUT'"
    exit 1
fi

#
#   The status
#
STATE=running
STEP=0
STEP_NAME=start
REASON=""
EXIT_CODE=""
STARTED_AT=$(date -u +%Y-%m-%dT%H:%M:%SZ)
ENDED_AT=""
PACKAGE=""
CLI_VERSION=""
TAG_CLI_VERSION=""
PROJECTS_FAILED=""      # <name>:<reason>, one blank between two
FAILED_PART=""          # of step 5: compile, package
ERROR_LINE=""
STEP_LOG=0              # where the log of the step starts, in bytes

write_status() {
    {
        echo "job_id=$JOB_ID"
        echo "tag=$TAG"
        echo "jobs=$JOBS"
        echo "state=$STATE"
        echo "step=$STEP"
        echo "step_name=$STEP_NAME"
        echo "reason=$REASON"
        echo "exit_code=$EXIT_CODE"
        echo "started_at=$STARTED_AT"
        echo "ended_at=$ENDED_AT"
        echo "package=$PACKAGE"
        echo "cli_version=$CLI_VERSION"
        echo "tag_cli_version=$TAG_CLI_VERSION"
        echo "projects_failed=$PROJECTS_FAILED"
        echo "failed_part=$FAILED_PART"
        echo "error_line=$ERROR_LINE"
    } > "$STATUS.tmp" && mv -f "$STATUS.tmp" "$STATUS"
}

start_step() {     # number, name
    STEP=$1
    STEP_NAME=$2
    STEP_LOG=$(stat -c %s "$DIR/job.log")
    echo
    echo "=== step $STEP: $STEP_NAME ($(date -u +%Y-%m-%dT%H:%M:%SZ))"
    write_status
}

end_job() {        # state, reason, exit code
    trap - TERM INT HUP
    STATE=$1
    REASON=$2
    EXIT_CODE=$3
    ENDED_AT=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    write_status
    echo
    echo "=== $STATE${REASON:+ ($REASON)} at step $STEP: $STEP_NAME ($ENDED_AT)"
    if [ "$STATE" = done ]; then
        exit 0
    fi
    exit 1
}

printable() {      # one line of printable ASCII, 300 bytes at most, as agent22 takes a value
    LC_ALL=C sed "s/\xe2\x80[\x98\x99]/'/g" | LC_ALL=C tr -cd ' -~' | cut -c 1-300
}

error_of_step() {  # the first line of its log that says an error: a compiler, make, git, a script
    local from=0
    if [ "$FAILED_PART" = package ]; then   # after the last command that the CLI says that it runs: the builder
        from=$(tail -c "+$((STEP_LOG + 1))" "$DIR/job.log" |
            LC_ALL=C grep -a -b "^Running '\./" | tail -n 1 | cut -d: -f1)
    fi
    tail -c "+$((STEP_LOG + ${from:-0} + 1))" "$DIR/job.log" |
        LC_ALL=C grep -a -i -m 1 -E '(^|[^[:alnum:]_])(error|fatal):|CMake Error|undefined reference to|: \*\*\* ' |
        printable
}

fail() {           # reason, what happened, exit code (default 1)
    if [ "$1" = step-failed ]; then
        ERROR_LINE=$(error_of_step)
        if [ -z "$ERROR_LINE" ]; then
            ERROR_LINE=$(printf '%s' "$2" | printable)
        fi
    fi
    echo "FAILED: $2"
    end_job failed "$1" "${3:-1}"
}

net() {            # what it is (for the log), then the command: a network step
    timeout -k 60 "$NET_TIMEOUT" "${@:2}"
    local rc=$?
    if [ $rc -eq 124 ]; then
        fail step-failed "$1 did not end in $NET_TIMEOUT s (build_net_timeout of agent22)"
    fi
    if [ $rc -ne 0 ]; then
        fail step-failed "$1 failed (exit $rc)"
    fi
}

#   The changes of the work tree of a repository (its directory, and the
#   prefix of its paths in the log), one line of git status --porcelain=v2
#   each. The line of a submodule with nothing staged (".M", "S...") is not
#   one: its commit is what step 2 moves, and its files are read in the
#   submodule itself. A header line ("# ...") is not one either: with
#   status.showStash git writes "# stash N", and a stash changes nothing
#   in the tree
tree_changes() {   # directory, prefix
    local status
    if ! status=$(git -C "$1" status --porcelain=v2); then
        return 1
    fi
    printf '%s\n' "$status" |
        awk -v prefix="$2" 'NF && $1 != "#" && !($1 ~ /^[12]$/ && $2 == ".M" && $3 ~ /^S/) {print prefix $0}'
}

trap 'fail stopped "the job got a signal: it was stopped" 143' TERM INT HUP

#
#   The environment of the owner of the agents: no login shell, and the
#   environment of agent22 is not the user's
#
home=$(getent passwd "$(id -u)" | cut -d: -f6)
if [ -n "$home" ]; then
    HOME=$home
    export HOME
fi
if [ -r /etc/profile.d/yuneta.sh ]; then
    . /etc/profile.d/yuneta.sh
fi
export PATH="$HOME/.local/bin:/yuneta/bin:/usr/local/bin:/usr/bin:/bin:$PATH"
JOBS_OPTION=()
JOBS_TEXT="the jobs of yunetas"
unset OMP_NUM_THREADS
if [ "$JOBS" -gt 0 ]; then
    JOBS_OPTION=(-j "$JOBS")
    JOBS_TEXT="jobs $JOBS"
    export OMP_NUM_THREADS="$JOBS"     # what nproc gives: configure-libs.sh compiles with -j$(nproc)
fi

#
#   A git transfer that stalls ends, in the steps that no timeout of the
#   job bounds too (configure-libs.sh): over http(s), under 1000 bytes per
#   second for 120 s. pip needs nothing: a read of it waits 15 s at most
#
export GIT_HTTP_LOW_SPEED_LIMIT=1000
export GIT_HTTP_LOW_SPEED_TIME=120

#
#   1 check
#
start_step 1 check
echo "build-package job $JOB_ID: tag $TAG, $JOBS_TEXT, in $SRC, as $(id -un)"
if ! cd "$SRC"; then
    fail step-failed "cannot enter $SRC"
fi
if ! command -v yunetas > /dev/null; then
    fail step-failed "no yunetas CLI in the PATH ($PATH)"
fi
if ! changes=$(tree_changes . ""); then
    fail step-failed "git cannot read the state of the tree"
fi
# shellcheck disable=SC2016 # $displaypath is of the shell of git submodule foreach
if ! submodules=$(git submodule foreach --quiet --recursive 'echo "$displaypath"'); then
    fail step-failed "git cannot list the submodules of the tree"
fi
while IFS= read -r path; do
    if [ -z "$path" ]; then
        continue
    fi
    if ! more=$(tree_changes "$path" "$path: "); then
        fail step-failed "git cannot read the state of the submodule $path"
    fi
    if [ -n "$more" ]; then
        changes+="${changes:+$'\n'}$more"
    fi
done <<< "$submodules"
if [ -n "$changes" ]; then
    echo "$changes" | head -20
    fail dirty-tree "the tree is not clean (git status --porcelain=v2 above, the lines of a submodule after its path)"
fi

#
#   2 git
#
start_step 2 git
net "git fetch --tags" git fetch --tags
if ! git rev-parse -q --verify "refs/tags/$TAG^{commit}" > /dev/null; then
    fail unknown-tag "the repository has no tag $TAG"
fi
if ! git checkout -q --detach "refs/tags/$TAG"; then
    fail step-failed "git checkout --detach $TAG failed"
fi
net "git submodule update --init --recursive" git submodule update --init --recursive
echo "the tree is at the tag $TAG ($(git rev-parse HEAD)), a detached HEAD:"
echo "to work on main again, git checkout main && git pull --recurse-submodules"
if [ -r ./yunetas-env.sh ]; then
    . ./yunetas-env.sh
fi
export PATH="$HOME/.local/bin:$PATH"

#
#   The yunetas CLI, upgraded from PyPI: steps 5 and 6 run it. Not a
#   failure of the job when it cannot: the CLI that the node has builds
#   too, and the WARNING says so
#
cli_version() {
    yunetas --version 2>/dev/null | head -n 1 | tr -d '[:space:]'
}
cli_before=$(cli_version)
TAG_CLI_VERSION=$(sed -n 's/^__version__ *= *"\([^"]*\)".*/\1/p' \
    utils/python/tui_yunetas/yunetas/__version__.py 2>/dev/null | head -n 1)
echo "yunetas CLI: ${cli_before:-none} before the upgrade, ${TAG_CLI_VERSION:-none} in the tag"
if ! command -v pipx > /dev/null; then
    echo "WARNING: no pipx in the PATH: the yunetas CLI is not upgraded"
else
    (umask 022; exec timeout -k 60 "$NET_TIMEOUT" pipx upgrade yunetas)
    rc=$?
    if [ $rc -eq 124 ]; then
        echo "WARNING: pipx upgrade yunetas did not end in $NET_TIMEOUT s: the job goes on with the CLI it has"
    elif [ $rc -ne 0 ]; then
        echo "WARNING: pipx upgrade yunetas failed (exit $rc): the job goes on with the CLI it has"
    fi
fi
CLI_VERSION=$(cli_version)
echo "yunetas CLI: ${CLI_VERSION:-none} after the upgrade"
if [ -n "$CLI_VERSION" ] && [ -n "$TAG_CLI_VERSION" ] && [ "$CLI_VERSION" != "$TAG_CLI_VERSION" ] &&
        [ "$(printf '%s\n%s\n' "$CLI_VERSION" "$TAG_CLI_VERSION" | sort -V | head -n 1)" = "$CLI_VERSION" ]; then
    echo "WARNING: the yunetas CLI $CLI_VERSION is older than $TAG_CLI_VERSION of the tag: PyPI has no $TAG_CLI_VERSION yet?"
fi
write_status

#
#   3 config
#
start_step 3 config
#   `yunetas config diff` (CLI 1.4.0+, kconfiglib inside it) compares the
#   .config with the release configuration, every option at its default:
#   0 the same, 1 different (each option named), 2 it cannot tell. Up to
#   7.34.10 the job ran the alldefconfig script of a separate `pipx install
#   kconfiglib` and compared the two files itself.
yunetas config diff
rc=$?
if [ $rc -eq 1 ]; then
    fail config-not-release ".config is not the release configuration (above): the job never changes it"
fi
if [ $rc -ne 0 ]; then
    fail step-failed "cannot compare .config with the release configuration (yunetas config diff exited $rc; it needs the CLI 1.4.0 or newer: pipx upgrade yunetas)"
fi
echo ".config is the release configuration"

#
#   4 ext-libs
#
start_step 4 ext-libs
EXT="$SRC/kernel/c/linux-ext-libs"
required=$(sed -n 's/^VERSION="\([^"]*\)".*/\1/p' "$EXT/configure-libs.sh" | head -1)
installed=$(sed -n '/[^[:space:]]/{s/^[[:space:]]*//;s/[[:space:]]*$//;p;q}' "$EXT/VERSION_INSTALLED.txt" 2>/dev/null)
if [ -z "$required" ]; then
    fail step-failed "no VERSION=\"...\" in $EXT/configure-libs.sh"
fi
if [ "$installed" = "$required" ]; then
    echo "the external libraries are those of configure-libs.sh ($required): nothing to do"
else
    echo "the external libraries are ${installed:-not built}, configure-libs.sh wants $required"
    net "./extrae.sh" env -C "$EXT" ./extrae.sh
    if ! (cd "$EXT" && ./configure-libs.sh); then
        fail step-failed "./configure-libs.sh failed"
    fi
    if [ -d "$NGINX_LOGS" ] && ! chmod g-w "$NGINX_LOGS"; then
        echo "WARNING: cannot close $NGINX_LOGS to the group: logrotate skips the logs of nginx"
    fi
fi

#
#   5 package
#
start_step 5 package
yunetas package -y "${JOBS_OPTION[@]}"
rc=$?
case $rc in
    3)
        FAILED_PART=compile
        ;;
    4)
        FAILED_PART=package
        ;;
esac
if [ $rc -ne 0 ]; then
    fail step-failed "yunetas package ended with $rc" $rc
fi
version=$(sed -n 's/^YUNETA_VERSION=//p' YUNETA_VERSION | head -1)
for f in $(ls -t "packages/deb/dist/yuneta-agent-$version-"*.deb "packages/rpm/dist/yuneta-agent-$version-"*.rpm 2>/dev/null); do
    if [ -f "$f.sha256" ]; then
        PACKAGE=$(basename "$f")
        break
    fi
done
if ! [[ "$PACKAGE" =~ ^[A-Za-z0-9._+~-]+$ ]]; then
    PACKAGE=""
    FAILED_PART=package
    fail step-failed "yunetas package ended well, but dist/ has no package of $version with its .sha256"
fi
echo "the package: $PACKAGE"
write_status

#
#   6 projects
#
start_step 6 projects
projects=$(python3 -I - "$HOME/.yuneta/projects.json" <<'PY'
import json
import re
import sys

try:
    with open(sys.argv[1], encoding="utf-8") as f:
        registry = json.load(f)
except FileNotFoundError:
    sys.exit(0)
for project in registry.get("projects", []):
    name = project.get("name", "")
    if re.match(r"^[A-Za-z0-9._-]+$", name):
        print(name + "\t" + project.get("path", ""))
PY
)
rc=$?
if [ $rc -ne 0 ]; then
    fail step-failed "cannot read the registered projects in $HOME/.yuneta/projects.json"
fi
project_failed() {     # name, reason, what happened
    echo "WARNING: $3. The package is made and the job goes on: outputs/ has no yunos of $1"
    PROJECTS_FAILED+="${PROJECTS_FAILED:+ }$1:$2"
    write_status
}
if [ -z "$projects" ]; then
    echo "no registered project"
else
    #   One build for each project, in the order of the registry: one that
    #   fails does not stop the next ones
    while IFS=$'\t' read -r project path; do
        if [ ! -d "$path" ]; then
            project_failed "$project" no-directory "the project $project has no directory '$path'"
            continue
        fi
        yunetas build "$project" "${JOBS_OPTION[@]}" < /dev/null
        rc=$?
        if [ $rc -ne 0 ]; then
            project_failed "$project" build-failed "yunetas build $project ended with $rc"
        fi
    done <<< "$projects"
fi

end_job done "" 0
