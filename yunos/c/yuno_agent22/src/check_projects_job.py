#!/usr/bin/env python3
#
#   The job of check-projects (agent22): what each registered project of
#   this node (~/.yuneta/projects.json, `yunetas register-project`) has
#   against its remote. A deploy center reads it before a build-package:
#   its step 6 builds the projects as they are on the disk.
#
#   agent22 carries this file in its binary (check_projects_job.h, made from
#   it by embed_text.cmake). At each check-projects, agent22 writes it as
#   job.py in /yuneta/agent/check-projects/, with the first `status` beside
#   it, runs it as a daemon and writes its `pid` there.
#
#       /usr/bin/python3 -I job.py <job_id> <net_timeout>
#
#   For each project, in the order of the registry: git fetch of the remote
#   of its branch, and then the branch, its commit, the commit of its
#   upstream, the commits ahead and behind, and whether the work tree has
#   changes. The fetch writes in .git only: no file of the work tree, no
#   branch and no index changes (--no-optional-locks: git status writes no
#   index either). It is the network step: it lasts net_timeout seconds at
#   most (build_net_timeout of agent22, 0: no limit), and git ends an
#   http(s) transfer that moves less than 1000 bytes per second for 120 s.
#   Nobody is there to type a password: git asks for none.
#
#   `status` is a json, written whole (a temporary renamed over it) at the
#   start and after each project. See new_status() and check_project().
#
#   The job holds `lock` while it runs: agent22 takes it for an instant to
#   tell a job that runs from one that died.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

import fcntl
import json
import os
import pwd
import re
import signal
import subprocess
import sys
import time

DIR = os.path.dirname(os.path.realpath(__file__))
STATUS = os.path.join(DIR, "status")
LOCK = os.path.join(DIR, "lock")
LOCK_WAIT = 30              # s: agent22 holds the lock for an instant only
END_WAIT = 10               # s that a git has to end after its SIGTERM
DETAIL_MAX = 300            # characters of the text of an error
TIMED_OUT = 124             # what git() gives for a git that did not end in time


class Stopped(Exception):
    """The job got a signal"""


def utc_now():
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def new_status(job_id):
    return {
        "job_id": job_id,
        "state": "running",         # running, done or failed
        "reason": "",               # of a job that failed: a word for a program
        "detail": "",               # and a text for a person
        "started_at": utc_now(),
        "ended_at": "",
        "projects": [],
    }


def write_status(status):
    tmp = STATUS + ".tmp"
    with open(tmp, "w", encoding="ascii") as f:
        json.dump(status, f, indent=4)
        f.write("\n")
    os.chmod(tmp, 0o644)
    os.replace(tmp, STATUS)


def end_job(status, state, reason="", detail=""):
    status["state"] = state
    status["reason"] = reason
    status["detail"] = detail
    status["ended_at"] = utc_now()
    write_status(status)
    return 0 if state == "done" else 1


#
#   The text of an error, for a person: its last lines, with no user and
#   password of a url
#
def error_text(text):
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    text = " / ".join(lines[-3:])
    text = re.sub(r"://[^/\s]*@", "://********@", text)
    text = "".join(c if " " <= c <= "~" else "?" for c in text)
    return text[:DETAIL_MAX]


def end_git(p):
    for sig in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(p.pid, sig)   # git and what it launched (ssh)
        except ProcessLookupError:
            pass
        try:
            p.communicate(timeout=END_WAIT)
            return
        except subprocess.TimeoutExpired:
            continue


def git(path, *args, timeout=None):
    """(exit code, output, text of its error) of a git in the directory path"""
    p = subprocess.Popen(
        ["git", "-C", path, "--no-optional-locks", *args],
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        encoding="utf-8", errors="replace", start_new_session=True
    )
    try:
        out, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        end_git(p)
        return TIMED_OUT, "", f"git {args[0]} did not end in {timeout} s (build_net_timeout of agent22)"
    except Stopped:
        end_git(p)
        raise
    return p.returncode, out.strip(), error_text(err)


#
#   A project against its remote. What cannot be known is null. `error` is
#   a word for a program, `error_detail` a text for a person:
#
#     no-directory      the path of the registry is not a directory
#     not-a-repository  it has no git repository
#     git-failed        a git command failed (no commit yet, a repository of
#                       another user)
#     detached-head     no branch is checked out: nothing to compare with
#     no-upstream       the branch follows no branch of a remote
#     fetch-failed      git fetch failed: remote_commit, ahead and behind
#     fetch-timeout     are those of the last fetch that worked
#
def check_project(name, path, net_timeout):
    project = {
        "name": name,
        "path": path,
        "branch": "",
        "commit": "",
        "remote_commit": "",
        "ahead": None,
        "behind": None,
        "dirty": None,
        "error": "",
        "error_detail": "",
    }

    def failed(error, detail):
        project["error"] = error
        project["error_detail"] = detail
        return project

    if not os.path.isdir(path):
        return failed("no-directory", "the path of the registry is not a directory")
    if not os.path.exists(os.path.join(path, ".git")):
        return failed("not-a-repository", "no .git in the directory of the project")

    rc, commit, err = git(path, "rev-parse", "--verify", "HEAD")
    if rc != 0:
        return failed("git-failed", err)
    project["commit"] = commit

    #   The changes not committed: changed files, new files that .gitignore
    #   does not name, and a submodule at another commit
    rc, changes, err = git(path, "status", "--porcelain")
    if rc != 0:
        return failed("git-failed", err)
    project["dirty"] = bool(changes)

    rc, branch, err = git(path, "symbolic-ref", "-q", "--short", "HEAD")
    if rc != 0:
        return failed("detached-head", "no branch is checked out")
    project["branch"] = branch

    rc, remote, err = git(path, "config", "--get", f"branch.{branch}.remote")
    if rc != 0:
        return failed("no-upstream", f"the branch {branch} follows no branch of a remote")

    rc, _, err = git(
        path, "fetch", "--quiet", "--no-recurse-submodules", "--", remote,
        timeout=net_timeout if net_timeout > 0 else None
    )
    if rc == TIMED_OUT:
        failed("fetch-timeout", err)
    elif rc != 0:
        failed("fetch-failed", err or f"git fetch ended with {rc}")

    rc, remote_commit, err = git(path, "rev-parse", "--verify", "@{upstream}")
    if rc != 0:
        if project["error"]:
            return project
        return failed("no-upstream", err)
    project["remote_commit"] = remote_commit

    rc, counts, err = git(path, "rev-list", "--left-right", "--count", "HEAD...@{upstream}")
    if rc != 0:
        if project["error"]:
            return project
        return failed("git-failed", err)
    ahead, behind = counts.split()
    project["ahead"] = int(ahead)
    project["behind"] = int(behind)
    return project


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


def take_lock():
    """The lock, held while the job runs: a file open, or None"""
    lock = open(LOCK, "a", encoding="ascii")
    for _ in range(LOCK_WAIT * 10):
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return lock
        except BlockingIOError:
            time.sleep(0.1)
    return None


def on_signal(signum, _frame):
    raise Stopped(f"the job got the signal {signum}")


def main():
    job_id = sys.argv[1]
    net_timeout = int(sys.argv[2])

    os.umask(0o002)             # the group yuneta can write what the fetch writes
    lock = take_lock()
    if lock is None:
        return 1                # another job runs: `status` is its own
    status = new_status(job_id)
    for signum in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(signum, on_signal)

    try:
        os.nice(10)             # the yunos of the node go first
        home = pwd.getpwuid(os.getuid()).pw_dir
        os.environ.update({
            "HOME": home,
            "PATH": "/usr/local/bin:/usr/bin:/bin",
            "LC_ALL": "C",
            "GIT_TERMINAL_PROMPT": "0",
            "SSH_ASKPASS_REQUIRE": "never",
            "GIT_HTTP_LOW_SPEED_LIMIT": "1000",
            "GIT_HTTP_LOW_SPEED_TIME": "120",
        })
        write_status(status)
        try:
            projects = registered_projects(home)
        except (OSError, ValueError, KeyError, TypeError) as e:
            return end_job(status, "failed", "bad-registry",
                           error_text(f"cannot read ~/.yuneta/projects.json: {type(e).__name__}: {e}"))
        for name, path in projects:
            status["projects"].append(check_project(name, path, net_timeout))
            write_status(status)
    except Stopped as e:
        return end_job(status, "failed", "stopped", str(e))
    except Exception as e:      # pylint: disable=broad-except
        return end_job(status, "failed", "job-error", error_text(f"{type(e).__name__}: {e}"))
    return end_job(status, "done")


if __name__ == "__main__":
    sys.exit(main())
