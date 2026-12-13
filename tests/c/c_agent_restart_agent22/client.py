#
#   A peer of the agent's 1991 that asks restart-agent22, its frames
#   written by hand
#
#   Run by run_test.sh inside the sandbox, with the version that the
#   agent22 binary says of itself. The stub of systemctl reads the MainPID
#   of the unit from /yuneta/store/fake-systemctl/mainpid and writes each
#   restart down in /yuneta/store/fake-systemctl/calls. In order:
#
#   1. help and authzs list restart-agent22 (the command and its
#      permission).
#   2. The unit runs agent22 (MainPID 5555): the restart is queued, once,
#      with `restart --no-block yuneta_agent22.service`. The answer gives
#      the unit, the version of the binary on disk, and was_running true.
#   3. Nothing runs it (MainPID 0, no pid file of agent22): the restart
#      is queued (it starts the unit), was_running false.
#   4. MainPID 0 and the pid file of agent22 names a process whose cmdline
#      is an agent22 (argv[0] yuneta_agent22): refused, outside-unit, and
#      no restart (a start of the unit would meet it and fail).
#   5. The pid file names a process that is no agent22: agent22 does not
#      run, so the restart is queued.
#   6. A build-package job holds its lock (this peer holds it with flock):
#      refused, busy, no restart. With the lock free again it is queued.
#   7. The binary on disk is no agent22 (the main agent's binary, then
#      none): refused, not-agent22, no restart.
#   8. systemctl fails (exit 1): restart-failed, result -1.
#
#   The local peer is the user `yuneta` (root), so the refusal for a user
#   without the permission is not run here: it is the check of every
#   command with a permission (open-console).
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import fcntl
import json
import os
import shutil
import subprocess
import sys
import time

import websockets

URL = "ws://127.0.0.1:1991"
VERSION = sys.argv[1]
FAKE = "/yuneta/store/fake-systemctl"
AGENT22 = "/yuneta/agent/yuneta_agent22"
AGENT22_PID_FILE = "/yuneta/realms/agent/yuneta_agent22.pid"
LOCK = "/yuneta/agent/build-package/lock"
failures = []


def check(what, ok):
    print(("ok    " if ok else "FAIL  ") + what)
    if not ok:
        failures.append(what)


def routing(src_role):
    return {
        "dst_yuno": "", "dst_role": "yuneta_agent", "dst_service": "agent",
        "src_yuno": "", "src_role": src_role, "src_service": "cli",
        "user": "yuneta", "host": "sandbox",
    }


def card(role, pid):
    kw = {
        "yuno_role": role, "yuno_id": "", "yuno_name": "x", "yuno_tag": "",
        "yuno_version": "1", "yuno_release": "1", "yuneta_version": "",
        "playing": False, "pid": pid, "watcher_pid": 0,
        "jwt": "", "username": "yuneta", "launch_id": 0, "yuno_startdate": "",
        "id": "sandbox", "realm_id": "", "required_services": [],
        "__md_iev__": {
            "ievent_gate_stack": [routing(role)],
            "__msg_type__": "__identity__",
        },
    }
    return json.dumps({"event": "EV_IDENTITY_CARD", "kw": kw})


def command(cmd, kw_cmd):
    kw = {
        "__command__": cmd,
        "__md_iev__": {
            "ievent_gate_stack": [routing("ycommand")],
            "__msg_type__": "__command__",
            "command_stack": [{"command": cmd, "kw": {}}],
        },
    }
    kw.update(kw_cmd)
    return json.dumps({"event": "EV_MT_COMMAND", "kw": kw})


async def answers(ws, secs, until=None):
    got = []
    end = time.monotonic() + secs
    while time.monotonic() < end:
        try:
            frame = await asyncio.wait_for(ws.recv(), end - time.monotonic())
        except (asyncio.TimeoutError, websockets.ConnectionClosed):
            break
        iev = json.loads(frame)
        got.append(iev)
        if until and until(got):
            break
    return got


async def ask(ws, cmd, kw_cmd=None, secs=20):
    await ws.send(command(cmd, kw_cmd or {}))
    got = await answers(ws, secs, lambda g: g[-1].get("event") == "EV_MT_COMMAND_ANSWER")
    return got[-1]["kw"] if got and got[-1].get("event") == "EV_MT_COMMAND_ANSWER" else {}


async def connect():
    for i in range(300):    # the agent is starting: up to 30 s
        try:
            return await websockets.connect(URL, max_size=None)
        except OSError:
            await asyncio.sleep(0.1)
    raise SystemExit("the agent never listened on " + URL)


async def session():
    ws = await connect()
    await ws.send(card("ycommand", os.getpid()))
    await answers(ws, 10, lambda g: g[-1].get("event") == "EV_IDENTITY_CARD_ACK")
    return ws


def write(path, text):
    with open(path, "w") as f:
        f.write(text)


def remove(path):
    try:
        os.unlink(path)
    except FileNotFoundError:
        pass


def restarts():
    try:
        with open(FAKE + "/calls") as f:
            return [line.strip() for line in f if line.strip()]
    except FileNotFoundError:
        return []


def reason(r):
    return (r.get("data") or {}).get("reason") if isinstance(r.get("data"), dict) else None


async def restart(ws, title, expect_result, expect_reason=None, expect_running=None, expect_call=True):
    before = len(restarts())
    r = await ask(ws, "restart-agent22")
    calls = restarts()
    comment = r.get("comment") or ""
    print("      %s: %s" % (title, comment))
    check("%s: result %s" % (title, expect_result), r.get("result") == expect_result)
    if expect_reason:
        check("%s: reason %s" % (title, expect_reason), reason(r) == expect_reason)
    if expect_running is not None:
        data = r.get("data") or {}
        check("%s: was_running %s" % (title, expect_running), data.get("was_running") is expect_running)
        check("%s: version %s" % (title, VERSION), data.get("version") == VERSION)
        check("%s: unit yuneta_agent22.service" % title, data.get("unit") == "yuneta_agent22.service")
    if expect_call:
        check("%s: one restart of the unit" % title,
              len(calls) == before + 1 and calls[-1] == "restart --no-block yuneta_agent22.service")
    else:
        check("%s: no restart of the unit" % title, len(calls) == before)
    return r


async def main():
    ws = await session()

    # 1. The command and its permission are listed
    r = await ask(ws, "help")
    check("help lists restart-agent22", "restart-agent22" in json.dumps(r))
    r = await ask(ws, "authzs")
    check("authzs lists the permission restart-agent22", "restart-agent22" in json.dumps(r))

    # 2. The unit runs agent22
    write(FAKE + "/mainpid", "5555\n")
    r = await restart(ws, "in its unit", 0, expect_running=True)
    check("in its unit: the comment names the version", VERSION in (r.get("comment") or ""))

    # 3. Nothing runs it
    write(FAKE + "/mainpid", "0\n")
    remove(AGENT22_PID_FILE)
    await restart(ws, "not running", 0, expect_running=False)

    # 4. An agent22 outside its unit
    outside = subprocess.Popen(["bash", "-c", "exec -a yuneta_agent22 sleep 300"])
    time.sleep(0.3)
    write(AGENT22_PID_FILE, "%d\n" % outside.pid)
    await restart(ws, "outside its unit", -1, expect_reason="outside-unit", expect_call=False)
    outside.kill()
    outside.wait()

    # 5. The pid file names a process that is no agent22
    other = subprocess.Popen(["sleep", "300"])
    write(AGENT22_PID_FILE, "%d\n" % other.pid)
    await restart(ws, "pid file of another process", 0, expect_running=False)
    other.kill()
    other.wait()
    remove(AGENT22_PID_FILE)

    # 6. A build-package job holds its lock
    write(FAKE + "/mainpid", "5555\n")
    fd = os.open(LOCK, os.O_RDWR | os.O_CREAT, 0o644)
    fcntl.flock(fd, fcntl.LOCK_EX)
    await restart(ws, "build-package runs", -1, expect_reason="busy", expect_call=False)
    fcntl.flock(fd, fcntl.LOCK_UN)
    os.close(fd)
    await restart(ws, "build-package ended", 0, expect_running=True)

    # 7. The binary on disk is no agent22
    shutil.copy2(AGENT22, AGENT22 + ".kept")
    shutil.copy2("/yuneta/agent/yuneta_agent", AGENT22)
    await restart(ws, "the main agent's binary on disk", -1, expect_reason="not-agent22", expect_call=False)
    remove(AGENT22)
    await restart(ws, "no binary on disk", -1, expect_reason="not-agent22", expect_call=False)
    os.rename(AGENT22 + ".kept", AGENT22)

    # 8. systemctl fails
    write(FAKE + "/restart-rc", "1\n")
    await restart(ws, "systemctl fails", -1, expect_reason="restart-failed", expect_call=True)
    remove(FAKE + "/restart-rc")

    await ws.close()
    if failures:
        print("%d check(s) FAILED" % len(failures))
        return 1
    return 0


sys.exit(asyncio.run(main()))
