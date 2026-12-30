#!/usr/bin/env python3
#
#   Two jobs of agent22 on a node that builds from source, for a deploy
#   center:
#
#     build-projects    brings the registered projects up to date, builds
#                       them, and keeps a copy of the yunos of each one
#                       (list-built-yunos, read-built-yuno)
#     test-sdk          runs the suite of the SDK (`yunetas test`)
#
#   The contract of both, field by field, is DESIGN-build-projects.md.
#
#   agent22 carries this file in its binary (source_node_job.h, made from it
#   by embed_text.cmake). At each job, agent22 writes it as job.py in the
#   directory of the job (/yuneta/agent/build-projects or
#   /yuneta/agent/test-sdk), with the `request` (a json) and the first
#   `status` beside it, runs it as a daemon and writes its `pid` there:
#
#       /usr/bin/python3 -I job.py build-projects
#       /usr/bin/python3 -I job.py test-sdk
#
#   The files that the job writes in its directory:
#     status     a json, written whole (a temporary renamed over it) at each
#                step
#     job.log    the output of every command
#     lock       held while the job runs: agent22 takes it for an instant to
#                tell a job that runs from one that died
#     yunos/     of build-projects: <project>/manifest.json, and the yunos in
#                <project>/<job_id>/. The manifest is what counts: it names
#                its job_id, it is replaced in one rename when the new copy is
#                whole, and only then the old directory goes. So a reader
#                finds one copy or the other, never a part of each
#     failed/    of test-sdk: <n>.log, the output of the test <n> of
#                failed_tests
#     before/    of test-sdk, while it builds: the two agents on disk, as
#                they were
#
#   A SIGTERM stops the job (build-projects-stop, test-sdk-stop): it ends all
#   that it launched, and its status is failed, stopped.
#
#   Both give way to the yunos of the node, as build-package does: a niceness
#   of 10, and an oom_score_adj of 1000, so that the kernel ends the build
#   first when the memory runs out. Nobody is there to type a password: git
#   asks for none, and it ends an http(s) transfer that moves less than 1000
#   bytes per second for 120 s. The user and the password of a url never go
#   to the log.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

import collections
import ctypes
import fcntl
import hashlib
import json
import os
import pwd
import re
import resource
import selectors
import shlex
import shutil
import signal
import stat
import subprocess
import sys
import time

DIR = os.path.dirname(os.path.realpath(__file__))
STATUS = os.path.join(DIR, "status")
REQUEST = os.path.join(DIR, "request")
LOCK = os.path.join(DIR, "lock")
LOG = os.path.join(DIR, "job.log")
COPIES = os.path.join(DIR, "yunos")
FAILED = os.path.join(DIR, "failed")
BEFORE = os.path.join(DIR, "before")

SDK = "/yuneta/development/yunetas"
INSTALLED_YUNOS = os.path.join(SDK, "outputs", "yunos")
AGENTS = ("/yuneta/agent/yuneta_agent", "/yuneta/agent/yuneta_agent22")

LOCK_WAIT = 30              # s: agent22 holds the lock for an instant only
END_WAIT = 10               # s that the processes of a command have to end after their SIGTERM
KILL_WAIT = 5               # s to see them gone after their SIGKILL
PRINT_ROLE_WAIT = 10        # s that a yuno has to answer its --print-role
DETAIL_MAX = 300            # characters of the text of an error
LINE_MAX = 4096             # bytes of a line of a log: a longer one is cut
PROJECT_LOG_LINES = 40      # last lines of the command of a project that failed
PROJECT_LINE_MAX = 400      # characters of each one
TEST_OUTPUT_MAX = 8388608   # bytes kept of the output of a test that failed
TIMED_OUT = 124             # what run() gives for a command that did not end in time
SIGNALS = (signal.SIGTERM, signal.SIGINT, signal.SIGHUP)    # the ones that stop the job
PR_SET_CHILD_SUBREAPER = 36 # of linux/prctl.h

#   A name that is a directory and a word of a command line
SAFE_NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9._+-]*")

#   The line that ctest writes when a test ends:
#   " 12/608 Test  #51: timeranger2/test_x ......***Failed    1.14 sec"
CTEST_RESULT = re.compile(r"\s*\d+/(\d+)\s+Test\s+#\d+:\s+(\S+)\s+\.*\s*(.*?)\s+([\d.]+) sec\b")
CTEST_START = re.compile(r"\s+Start\s+\d+: \S+$")
CTEST_END = re.compile(r"\d+% tests passed, ")


class Stopped(Exception):
    """The job got a signal"""


class Failed(Exception):
    """A step that failed: a word for a program, and a text for a person"""

    def __init__(self, reason, detail, log=()):
        super().__init__(detail)
        self.reason = reason
        self.detail = detail
        self.log = list(log)


def utc_now():
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


#
#   Texts: no user and password of a url, and ascii for the ones of a status
#
def hide_passwords(text):
    return re.sub(r"://[^/\s]*@", "://********@", text)


def error_text(text):
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    text = hide_passwords(" / ".join(lines[-3:]))
    text = "".join(c if " " <= c <= "~" else "?" for c in text)
    return text[:DETAIL_MAX]


#
#   The status
#
def write_json(path, value):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="ascii") as f:
        json.dump(value, f, indent=4)
        f.write("\n")
    os.chmod(tmp, 0o644)
    os.replace(tmp, path)


def end_job(status, state, reason="", detail=""):
    for signum in SIGNALS:      # it ends now: nothing to stop
        signal.signal(signum, signal.SIG_IGN)
    status["state"] = state
    status["reason"] = reason
    status["detail"] = detail
    status["ended_at"] = utc_now()
    write_json(STATUS, status)
    say(f"=== {state}{f' ({reason})' if reason else ''} {detail}")
    return 0 if state == "done" else 1


#
#   The log of the job, which is the standard output of this program
#
def say(text):
    sys.stdout.write(hide_passwords(text) + "\n")
    sys.stdout.flush()


#
#   A command: its output goes to the log line by line as it comes, and to
#   on_line(). It runs in a session of its own, so that a signal to the
#   session of the job does not reach it.
#
def adopt_orphans():
    """
    A process whose parent ends becomes a child of this job, and not of
    init. So the job finds all that it launched: a test can leave a daemon, or
    a process in a session of its own, that a signal to its group misses
    """
    if ctypes.CDLL(None, use_errno=True).prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0:
        say(f"prctl(PR_SET_CHILD_SUBREAPER) FAILED: {os.strerror(ctypes.get_errno())}")


def descendants():
    """The pids of the processes that this job launched, zombies out"""
    children = collections.defaultdict(list)
    for name in os.listdir("/proc"):
        if not name.isdigit():
            continue
        try:
            with open(f"/proc/{name}/stat", encoding="utf-8", errors="replace") as f:
                state, ppid = f.read().rpartition(")")[2].split()[:2]
        except OSError:
            continue        # it ended
        children[int(ppid)].append((int(name), state))
    pids = []
    parents = [os.getpid()]
    while parents:
        for pid, state in children[parents.pop()]:
            parents.append(pid)
            if state != "Z":
                pids.append(pid)
    return pids


def end_command(p):
    """End a command, and all that it launched"""
    for sig, wait in ((signal.SIGTERM, END_WAIT), (signal.SIGKILL, KILL_WAIT)):
        for pid in descendants():
            try:
                os.kill(pid, sig)
            except ProcessLookupError:
                pass
        end_at = time.monotonic() + wait
        while time.monotonic() < end_at:
            p.poll()
            if not descendants():
                return
            time.sleep(0.1)
    say(f"processes that a SIGKILL did not end: {descendants()}")


def run(args, cwd, timeout=None, on_line=None):
    """(exit code, the last lines of its output)"""
    last = collections.deque(maxlen=PROJECT_LOG_LINES)

    def take(raw):
        line = hide_passwords(raw[:LINE_MAX].decode("utf-8", errors="replace").rstrip("\r"))
        line = line.rsplit("\r", 1)[-1]     # a line that a progress draws again
        sys.stdout.write(line + "\n")
        sys.stdout.flush()
        last.append(line[:PROJECT_LINE_MAX])
        if on_line:
            on_line(line)

    say(f"--- {shlex.join(args)} ({cwd})")
    end_at = time.monotonic() + timeout if timeout else None
    with subprocess.Popen(
        args, cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        start_new_session=True
    ) as p:
        try:
            fd = p.stdout.fileno()
            os.set_blocking(fd, False)
            pending = b""
            with selectors.DefaultSelector() as selector:
                selector.register(fd, selectors.EVENT_READ)
                while True:
                    ready = selector.select(1)
                    data = os.read(fd, 65536) if ready else None
                    if data == b"":
                        break
                    if data is None:
                        #   Nothing in this second. A command that ended can
                        #   leave a daemon with its output open: go on
                        if p.poll() is not None:
                            break
                    else:
                        *lines, pending = (pending + data).split(b"\n")
                        for line in lines:
                            take(line)
                        if len(pending) > LINE_MAX:
                            take(pending)
                            pending = b""
                    if end_at and time.monotonic() > end_at:
                        end_command(p)
                        return TIMED_OUT, list(last)
            if pending:
                take(pending)
            #   Its output is closed: it ends now, or it closed it to go on
            while True:
                try:
                    p.wait(timeout=1)
                    break
                except subprocess.TimeoutExpired:
                    if end_at and time.monotonic() > end_at:
                        end_command(p)
                        return TIMED_OUT, list(last)
        except BaseException:
            end_command(p)
            raise
    return p.returncode, list(last)


def git(path, *args):
    """(exit code, output) of a git that only reads"""
    p = subprocess.run(
        ["git", "-C", path, "--no-optional-locks", *args],
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        encoding="utf-8", errors="replace", check=False
    )
    return p.returncode, p.stdout.strip()


def print_role(path):
    """The json of `<yuno> --print-role`, or None"""
    try:
        p = subprocess.run(
            [path, "--print-role"], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, timeout=PRINT_ROLE_WAIT, check=False
        )
        role = json.loads(p.stdout)
    except (OSError, ValueError, subprocess.TimeoutExpired):
        return None
    return role if isinstance(role, dict) else None


def read_match(path, regex):
    """The first group of regex in a file of the SDK, or an empty string"""
    try:
        with open(os.path.join(SDK, path), encoding="utf-8", errors="replace") as f:
            m = re.search(regex, f.read(), re.MULTILINE)
    except OSError as e:
        say(f"cannot read a file of the SDK: {e}")
        return ""
    return m.group(1) if m else ""


#######################################################################
#   build-projects
#######################################################################
def registered_projects(home):
    """The (name, path) of the registry of the yunetas CLI, or an exception"""
    try:
        with open(os.path.join(home, ".yuneta", "projects.json"), encoding="utf-8") as f:
            registry = json.load(f)
    except FileNotFoundError:
        return []
    projects = []
    for project in registry["projects"]:
        name, path = project["name"], project["path"]
        if not isinstance(name, str) or not isinstance(path, str):
            raise TypeError("the name or the path of a project is not a string")
        projects.append((name, path))
    return projects


def new_project(name, path):
    return {
        "name": name,
        "path": path,
        "state": "waiting",         # waiting, running, done or failed
        "step": "",                 # pull, init, build or copy
        "pull": "",                 # not_asked, updated, up_to_date or failed
        "build": "",                # done, failed or not_done
        "branch": "",
        "commit_before": "",
        "commit_after": "",
        "commits": None,
        "yunos": 0,
        "reason": "",
        "detail": "",
        "log": [],
    }


#
#   What `yunetas pull` says of a project that it did not bring: the text
#   after its last REFUSED or FAILED, or the end of its output
#
def pull_error(lines):
    for line in reversed(lines):
        m = re.search(r"\b(?:REFUSED|FAILED): (.*)", line)
        if m:
            return error_text(m.group(1))
    return error_text("\n".join(lines))


def pull_project(project, net_timeout):
    path = project["path"]
    project["step"] = "pull"
    rc, last = run(["yunetas", "pull", project["name"]], path, timeout=net_timeout or None)
    if rc == TIMED_OUT:
        project["pull"] = "failed"
        raise Failed("pull-timeout", f"yunetas pull did not end in {net_timeout} s (build_net_timeout of agent22)", last)
    if rc != 0:
        project["pull"] = "failed"
        raise Failed("pull-failed", pull_error(last), last)
    project["commit_after"] = git(path, "rev-parse", "--verify", "HEAD")[1]
    if project["commit_after"] == project["commit_before"]:
        project["pull"] = "up_to_date"
        project["commits"] = 0
        return
    project["pull"] = "updated"
    rc, count = git(path, "rev-list", "--count", f"{project['commit_before']}..{project['commit_after']}")
    if rc == 0 and count.isdigit():
        project["commits"] = int(count)


#
#   The yunos that the project installs: the regular files of outputs/yunos
#   that its last `make install` wrote (as installed_yuno_roles() of the CLI)
#
def installed_yunos(path):
    roles = []
    try:
        with open(os.path.join(path, "yunos", "build", "install_manifest.txt"),
                  encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except FileNotFoundError:
        return []
    for line in lines:
        directory, role = os.path.split(line.strip())
        if directory != INSTALLED_YUNOS or not SAFE_NAME.fullmatch(role) or role in roles:
            continue
        try:
            if stat.S_ISREG(os.lstat(os.path.join(INSTALLED_YUNOS, role)).st_mode):
                roles.append(role)
        except FileNotFoundError:
            continue
    return sorted(roles)


def copy_yuno(role, directory):
    """The copy of a yuno, and its entry of the manifest"""
    source = os.path.join(INSTALLED_YUNOS, role)
    target = os.path.join(directory, role)
    sha256 = hashlib.sha256()
    size = 0
    with open(source, "rb") as src, open(target, "xb") as dst:
        while True:
            data = src.read(1048576)
            if not data:
                break
            sha256.update(data)
            dst.write(data)
            size += len(data)
        mtime = int(os.fstat(src.fileno()).st_mtime)
    os.chmod(target, 0o755)
    os.utime(target, (mtime, mtime))
    return {
        "role": role,
        "size": size,
        "mtime": mtime,
        "sha256": sha256.hexdigest(),
        "print_role": print_role(target),
    }


def node_target():
    """<ID>-<VERSION_ID> of the os-release, as yunetas names a package"""
    values = {}
    for path in ("/etc/os-release", "/usr/lib/os-release"):
        try:
            with open(path, encoding="utf-8", errors="replace") as f:
                for line in f:
                    key, _, value = line.strip().partition("=")
                    values[key] = value.strip("\"'")
            break
        except OSError:
            continue
    return f"{values.get('ID', '')}-{values.get('VERSION_ID', '')}"


def remove_tree(path):
    if os.path.islink(path) or not os.path.isdir(path):
        os.unlink(path)
    else:
        shutil.rmtree(path)


def copy_project(project, status):
    project["step"] = "copy"
    write_json(STATUS, status)
    roles = installed_yunos(project["path"])
    if not roles:
        raise Failed("no-yunos", "the project installs no yuno in outputs/yunos")
    home = os.path.join(COPIES, project["name"])
    directory = os.path.join(home, status["job_id"])
    try:
        os.makedirs(directory)
        yunos = [copy_yuno(role, directory) for role in roles]
        rc, changes = git(project["path"], "status", "--porcelain")
    except BaseException as e:
        shutil.rmtree(directory, ignore_errors=True)
        if isinstance(e, OSError):
            raise Failed("copy-failed", error_text(str(e))) from e
        raise
    manifest = {
        "project": project["name"],
        "job_id": status["job_id"],
        "built_at": utc_now(),
        "branch": project["branch"],
        "commit": project["commit_after"],
        "dirty": bool(changes) if rc == 0 else None,
        "sdk_version": status["sdk_version"],
        "sdk_commit": status["sdk_commit"],
        "machine": os.uname().machine,
        "target": node_target(),
        "yunos": yunos,
    }
    #   A signal waits: with the manifest in its place, the new copy stays
    held = signal.pthread_sigmask(signal.SIG_BLOCK, SIGNALS)
    try:
        write_json(os.path.join(home, "manifest.json"), manifest)
    except OSError as e:
        shutil.rmtree(directory, ignore_errors=True)
        raise Failed("copy-failed", error_text(str(e))) from e
    finally:
        signal.pthread_sigmask(signal.SIG_SETMASK, held)
    project["yunos"] = len(yunos)
    say(f"{project['name']}: a copy of {len(yunos)} yunos in {directory}")
    for name in os.listdir(home):       # the copy before, and what a job that died left
        if name not in ("manifest.json", status["job_id"]):
            remove_tree(os.path.join(home, name))


def build_project(project, status, request):
    name, path = project["name"], project["path"]
    if not SAFE_NAME.fullmatch(name):
        raise Failed("bad-name", "the name of the project is not letters, digits and ._+-")
    if not os.path.isdir(path):
        raise Failed("no-directory", "the path of the registry is not a directory")
    rc, commit = git(path, "rev-parse", "--verify", "HEAD")
    if not os.path.exists(os.path.join(path, ".git")) or rc != 0:
        raise Failed("not-a-repository", "no git repository with a commit in the directory of the project")
    project["commit_before"] = project["commit_after"] = commit
    project["branch"] = git(path, "symbolic-ref", "-q", "--short", "HEAD")[1]

    if request["pull"]:
        project["step"] = "pull"
        write_json(STATUS, status)
        pull_project(project, request["net_timeout"])
    else:
        project["pull"] = "not_asked"
        project["commits"] = 0

    if not os.path.isdir(os.path.join(path, "yunos", "build")):
        project["step"] = "init"
        write_json(STATUS, status)
        rc, last = run(["yunetas", "init", name], path)
        if rc != 0:
            raise Failed("init-failed", f"yunetas init {name} failed (exit {rc})", last)

    project["step"] = "build"
    write_json(STATUS, status)
    rc, last = run(["yunetas", "build", name, "-j", str(request["jobs"])], path)
    if rc != 0:
        project["build"] = "failed"
        raise Failed("build-failed", f"yunetas build {name} failed (exit {rc})", last)
    project["build"] = "done"
    copy_project(project, status)


def job_build_projects(status, request, home):
    try:
        registry = registered_projects(home)
    except (OSError, ValueError, KeyError, TypeError) as e:
        return end_job(status, "failed", "bad-registry",
                       error_text(f"cannot read ~/.yuneta/projects.json: {type(e).__name__}: {e}"))
    #   The SDK that a project links is the one installed in outputs/, and
    #   not the one of the tree, that a git pull can have moved since
    status["sdk_version"] = read_match("outputs/include/yuneta_version.h",
                                       r'^#define\s+YUNETA_VERSION\s+"([^"]*)"')
    status["sdk_commit"] = read_match("outputs/lib/yuneta_sdk_commit.stamp", r"^([0-9a-f]+) ")
    status["projects"] = [new_project(name, path) for name, path in registry if name in request["projects"]]
    write_json(STATUS, status)

    for project in status["projects"]:
        say(f"\n=== {project['name']} ({project['path']}) {utc_now()}")
        project["state"] = "running"
        write_json(STATUS, status)
        try:
            build_project(project, status, request)
            project["state"] = "done"
            project["step"] = ""
        except Failed as e:
            project["state"] = "failed"
            project["reason"] = e.reason
            project["detail"] = e.detail
            project["log"] = e.log
            if not project["build"]:
                project["build"] = "not_done"
            say(f"FAILED: {project['name']}: {e.reason}: {e.detail}")
        except Stopped as e:
            project["state"] = "failed"
            project["reason"] = "stopped"
            project["detail"] = str(e)
            if not project["build"]:
                project["build"] = "not_done"
            raise
        write_json(STATUS, status)

    names = [name for name, _ in registry]
    if os.path.isdir(COPIES):
        for name in os.listdir(COPIES):
            if name not in names:
                say(f"{name} is not registered now: its copy is removed")
                remove_tree(os.path.join(COPIES, name))
    return end_job(status, "done")


#######################################################################
#   test-sdk
#######################################################################
class Suite:
    """What ctest says, line by line, in the status"""

    def __init__(self, status):
        self.status = status
        self.output = None          # the file of the test that failed last
        self.left = 0

    def end_output(self):
        if self.output:
            self.output.close()
            self.output = None

    def line(self, line):
        m = CTEST_RESULT.match(line)
        if m:
            self.end_output()
            self.result(int(m.group(1)), m.group(2), m.group(3), float(m.group(4)))
            return
        if CTEST_START.match(line) or CTEST_END.match(line):
            self.end_output()
            return
        if self.output:
            text = line + "\n"
            if len(text) > self.left:
                self.output.write("(cut here)\n")
                self.end_output()
                return
            self.left -= len(text)
            self.output.write(text)
            self.output.flush()     # a reader sees it while the suite goes on

    def result(self, total, name, text, seconds):
        status = self.status
        if not status["total"]:
            status["build"] = "done"
            status["step"] = "test"
        status["total"] = total
        if "Not Run (Disabled)" in text or "Skipped" in text:
            status["skipped"] += 1
        elif text.startswith("Passed"):
            status["passed"] += 1
        else:
            result = "failed"
            if "Not Run" in text:
                result = "not-run"
            elif "Timeout" in text:
                result = "timeout"
            status["failed"] += 1
            path = os.path.join(FAILED, f"{len(status['failed_tests'])}.log")
            status["failed_tests"].append({"name": name, "result": result, "seconds": seconds})
            self.output = open(path, "w", encoding="utf-8")     # pylint: disable=consider-using-with
            self.left = TEST_OUTPUT_MAX
        write_json(STATUS, status)


def check_sdk_is_the_installed_one(status):
    """yunetas test installs the SDK of the tree: it must be the one that the node has"""
    rc, changes = git(SDK, "status", "--porcelain")
    if rc != 0 or not status["sdk_commit"]:
        raise Failed("job-error", f"git cannot read {SDK}")
    if changes:
        say(changes)
        lines = changes.splitlines()
        raise Failed("dirty-tree", error_text(f"{SDK} has {len(lines)} changes: {', '.join(lines[:3])}"))
    for agent in AGENTS:
        build = (print_role(agent) or {}).get("build", {})
        if build.get("sdk_commit") != status["sdk_commit"] or build.get("sdk_dirty"):
            raise Failed("other-sdk", error_text(
                f"the tree is at {status['sdk_commit'][:9]}, and {agent} is of "
                f"{(build.get('sdk_commit') or 'an unknown commit')[:9]}"
                f"{' with changes' if build.get('sdk_dirty') else ''}: build-package first"))


#
#   `yunetas test` installs the SDK of the tree, the agents too: a build that
#   is cut in the middle of the copy of an agent leaves a part of it on disk,
#   and the node has no agent at its next start. The one of before is kept as
#   a second name of its file: the install makes a new file, it does not write
#   in the old one.
#
def keep_agents():
    shutil.rmtree(BEFORE, ignore_errors=True)
    os.makedirs(BEFORE)
    for agent in AGENTS:
        os.link(agent, os.path.join(BEFORE, os.path.basename(agent)))


def put_agents_back(status):
    for agent in AGENTS:
        build = (print_role(agent) or {}).get("build", {})
        if build.get("sdk_commit") != status["sdk_commit"]:
            os.replace(os.path.join(BEFORE, os.path.basename(agent)), agent)
            say(f"{agent} was not whole: the one of before is back")


#
#   A job that was killed in its build (SIGKILL, a restart of the machine) put
#   nothing back: its copies are there yet. Only the agent that does not
#   answer is changed: somebody can have installed another one meanwhile.
#
def put_agents_of_a_dead_job_back():
    for agent in AGENTS:
        before = os.path.join(BEFORE, os.path.basename(agent))
        if os.path.exists(before) and not print_role(agent) and print_role(before):
            os.replace(before, agent)
            say(f"a job that died left {agent} not whole: the one of before is back")


def job_test_sdk(status, request, _home):
    put_agents_of_a_dead_job_back()

    status["sdk_version"] = read_match("YUNETA_VERSION", r"^YUNETA_VERSION=(\S+)")
    rc, commit = git(SDK, "rev-parse", "--verify", "HEAD")
    status["sdk_commit"] = commit if rc == 0 else ""
    shutil.rmtree(FAILED, ignore_errors=True)
    os.makedirs(FAILED)

    #   The suite passes with the limit of a login shell. The unit of the
    #   agent has millions
    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    if soft == resource.RLIM_INFINITY or soft > 1024:
        resource.setrlimit(resource.RLIMIT_NOFILE, (1024, hard))

    suite = Suite(status)
    try:
        status["step"] = "check"
        write_json(STATUS, status)
        check_sdk_is_the_installed_one(status)

        keep_agents()
        status["step"] = "build"
        write_json(STATUS, status)
        args = ["yunetas", "test", "-j", str(request["jobs"])]
        if request["serial"]:
            args.append("--serial")
        #   ctest starts: "Test project <dir>", before its first result
        def on_line(line):
            if line.startswith("Test project ") and status["step"] == "build":
                status["build"] = "done"
                status["step"] = "test"
                write_json(STATUS, status)
                #   From here an upgrade-agent can change the agents
                shutil.rmtree(BEFORE, ignore_errors=True)
            suite.line(line)
        rc, last = run(args, SDK, on_line=on_line)
    except Failed as e:
        return end_job(status, "failed", e.reason, e.detail)
    finally:
        suite.end_output()
        if status["step"] == "build":
            put_agents_back(status)
        shutil.rmtree(BEFORE, ignore_errors=True)

    #   The exit code of `yunetas test` says a build that failed, not a test
    if status["step"] != "test":
        status["build"] = "failed"
        return end_job(status, "failed", "build-failed",
                       f"yunetas test did not get to the tests (exit {rc}): " + error_text("\n".join(last)))
    if not status["total"]:
        return end_job(status, "failed", "no-tests", "ctest ran no test: " + error_text("\n".join(last)))
    return end_job(status, "done", detail=(
        f"{status['passed']} passed, {status['failed']} failed, {status['skipped']} skipped "
        f"of {status['total']}"))


#######################################################################
#   Main
#######################################################################
def take_lock():
    """The lock, held while the job runs: a file open, or None"""
    lock = open(LOCK, "a", encoding="ascii")    # pylint: disable=consider-using-with
    for _ in range(LOCK_WAIT * 10):
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return lock
        except BlockingIOError:
            time.sleep(0.1)
    return None


def on_signal(signum, _frame):
    #   One time: the end of the command that runs must not be cut
    for sig in SIGNALS:
        signal.signal(sig, signal.SIG_IGN)
    raise Stopped(f"the job got the signal {signum}")


def main():
    jobs = {"build-projects": job_build_projects, "test-sdk": job_test_sdk}
    job = jobs[sys.argv[1]]

    os.umask(0o002)             # the group yuneta can write what a build writes
    #   With the lock, agent22 can send a stop: it waits until on_signal()
    signal.pthread_sigmask(signal.SIG_BLOCK, SIGNALS)
    lock = take_lock()
    if lock is None:
        return 1                # another job runs: `status` is its own
    with open(STATUS, encoding="utf-8") as f:
        status = json.load(f)   # the first one, of agent22: every field is there
    fd = os.open(LOG, os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o644)
    os.dup2(fd, 1)
    os.dup2(fd, 2)
    os.close(fd)
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    for signum in SIGNALS:
        signal.signal(signum, on_signal)

    try:
        signal.pthread_sigmask(signal.SIG_UNBLOCK, SIGNALS)
        adopt_orphans()
        os.nice(10)             # the yunos of the node go first
        try:
            with open("/proc/self/oom_score_adj", "w", encoding="ascii") as f:
                f.write("1000")
        except OSError as e:
            say(f"cannot raise the oom_score_adj of the job: {e}")
        home = pwd.getpwuid(os.getuid()).pw_dir
        os.environ.update({
            "HOME": home,
            "PATH": f"{home}/.local/bin:/yuneta/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin",
            "LC_ALL": "C.UTF-8",
            "COLUMNS": "250",               # the yunetas CLI folds its lines
            "PYTHONUNBUFFERED": "1",
            "YUNETAS_BASE": SDK,
            "GIT_TERMINAL_PROMPT": "0",
            "SSH_ASKPASS_REQUIRE": "never",
            "GIT_HTTP_LOW_SPEED_LIMIT": "1000",
            "GIT_HTTP_LOW_SPEED_TIME": "120",
        })
        with open(REQUEST, encoding="utf-8") as f:
            request = json.load(f)
        say(f"{sys.argv[1]} job {status['job_id']}, jobs {request['jobs']}, as {pwd.getpwuid(os.getuid()).pw_name}")
        return job(status, request, home)
    except Stopped as e:
        return end_job(status, "failed", "stopped", str(e))
    except Exception as e:      # pylint: disable=broad-except
        return end_job(status, "failed", "job-error", error_text(f"{type(e).__name__}: {e}"))


if __name__ == "__main__":
    sys.exit(main())
