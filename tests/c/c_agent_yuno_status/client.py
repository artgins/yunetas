#
#   What a yuno says of itself to the agent: busy and health
#
#   Run by run_test.sh inside the sandbox of c_agent_sandbox, whose client
#   gives the frames and the helpers (sandbox_client.py, a copy of it). The
#   yuno is status_teller, which says what its commands tell it.
#
#   0. install-binary keeps in the row of the binary how it was built, and the
#      command print-role of the yuno says the same.
#   1. A yuno that says nothing: not busy, health ok, verdict ok. A ycommand
#      is not a yuno: it says nothing to the agent (run_test.sh looks at the
#      log of the agent).
#   2. Busy: check-yunos says it, with its code and its text. kill-yuno (with
#      force=1 too), deactivate-snap all=1 and activate-snap are refused at
#      once, name the yuno, and it goes on with the same pid.
#   3. A deactivate-snap that keeps the busy yuno is not refused, and the yuno
#      is busy after it. With its configuration changed it is refused.
#   4. ignore_busy=1 restarts it; the new one is not busy.
#   5. Degraded: the verdict, its cause, its count; and ok again.
#   6. Two gobjs busy: the first said is shown until it ends, then the other.
#      One destroyed with its work said is forgotten, and a brother of it with
#      the same name is not.
#   7. disable-yuno is refused too, and the yuno is not disabled. kill-yuno
#      ignore_busy=1 kills it.
#   8. disable-yuno ignore_busy=1 stops a busy yuno, and it is enabled again.
#   9. Its loop blocked for some seconds: the watcher says it, and the yuno
#      says the end of it. With restart_loop_blocked the watcher ends it, and
#      launches it again: verdict restarted. run_test.sh looks at the logs.
#   10. The oldest SDK of its stores. The yuno reads a store that an SDK
#      7.37 compressed, which says no version: it says 7.36.0 then, and not at
#      its next start. The binary of the snap meets it: activate-snap goes on. A later one: refused at once, nothing done, with
#      the yuno, its SDK and the one it needs; and also with a new process
#      that does not say it. A text that is no version is ignored.
#   11. The default service of the yuno does not start (a required attribute is
#      empty), and does not play (its mt_play says -1). The yuno runs and is
#      not playing, the verdict is "not playing", and it is degraded with the
#      cause. With the attribute written, a play-yuno plays it: verdict ok.
#   12. How it ended, in check-yunos: nothing while it lives and has not
#      ended; "killed" by its watcher in case 9, "stopped" by kill-yuno in case
#      7. Here, a yuno that ends at its start with 0: "exited", with its two
#      ERRORs. With -1: its watcher launches it again and says it, until it is
#      stopped. A binary that ends before it has a watcher: "not launched". So
#      is one whose start does not end: the agent kills it in timeout_run_yuno,
#      says so to the run-yuno, and answers to everybody again (before, it
#      waited for ever). The next launch forgets all of it.
#   Then the agent is started again (--after-restart): the yuno, alive and
#   busy, says it on its new link. The snap is still refused, and
#   ignore_min_sdk=1 activates it.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import importlib.util
import json
import os
import signal
import subprocess
import sys
import time

spec = importlib.util.spec_from_file_location(
    "sandbox_client", os.path.join(os.path.dirname(os.path.realpath(__file__)), "sandbox_client.py"))
sandbox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sandbox)
check, ask, alive = sandbox.check, sandbox.ask, sandbox.alive

YID = ""


async def tell(ws, command):
    r = await ask(ws, "command-yuno id=%s service=status_teller command=%s" % (YID, command), {})
    check("%s: %s" % (command, r.get("comment")), r.get("result") == 0)


async def row_when(ws, what, condition, secs=5):
    """The row of the yuno in check-yunos when it meets the condition"""
    end = time.monotonic() + secs
    row, data = {}, {}
    while time.monotonic() < end:
        row, data = await sandbox.check_yunos(ws, YID, {})
        if row and condition(row):
            check("%s: %s" % (what, status_of(row)), True)
            return row, data
        await asyncio.sleep(0.05)
    check("%s: %s" % (what, status_of(row)), False)
    return row, data


def status_of(row):
    return {k: v for k, v in row.items() if k.startswith(("busy", "health", "verdict"))}


async def refused(ws, what, cmd, kw):
    start = time.monotonic()
    r = await ask(ws, cmd, kw)
    data = r.get("data") or []
    check("%s: refused at once: %s" % (what, r.get("comment")),
        r.get("result") == -1 and "ignore_busy=1" in (r.get("comment") or "") and time.monotonic() - start < 1)
    check("%s: the busy yuno is named: %s" % (what, data),
        len(data) == 1 and data[0].get("id") == YID and data[0].get("yuno_role") == "status_teller"
        and data[0].get("yuno_name") == "x" and data[0].get("busy_why") == "job")


async def snap_refused(ws, what):
    start = time.monotonic()
    r = await ask(ws, "activate-snap", {"name": "s1", "ignore_busy": True})
    data = r.get("data") or []
    check("%s: activate-snap refused at once: %s" % (what, r.get("comment")),
        r.get("result") == -1 and "ignore_min_sdk=1" in (r.get("comment") or "") and time.monotonic() - start < 1)
    check("%s: the yuno, its SDK and the one it needs: %s" % (what, data),
        len(data) == 1 and data[0].get("id") == YID and data[0].get("yuno_role") == "status_teller"
        and data[0].get("yuno_name") == "x" and data[0].get("min_sdk_version") == "99.0.0"
        and data[0].get("yuno_disabled") is False
        and data[0].get("yuneta_version", "").count(".") == 2 and data[0].get("role_version"))


async def activated(ws, what, cmd, kw):
    """Restart by a snap: the new pid, and whether s1 is the active one"""
    r = await ask(ws, "list-yunos", {"id": YID})
    old_pid = r["data"][0]["yuno_pid"]
    r = await ask(ws, cmd, dict(kw, all=True))
    check("%s: %s" % (what, r.get("comment")), r.get("result") == 0)
    check("%s: the yuno is launched again" % what, await running_again(ws, old_pid) is not None)
    r = await ask(ws, "snaps", {})
    return [x.get("active") for x in r.get("data") or []]


async def running_again(ws, old_pid, secs=15):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        r = await ask(ws, "list-yunos", {"id": YID})
        rows = r.get("data") or []
        if rows and rows[0].get("yuno_running") and rows[0].get("yuno_pid") not in (0, old_pid):
            return rows[0]
        await asyncio.sleep(0.05)
    return None


async def run_when_gone(ws):
    """The process ends before the agent sees that its link closed: run-yuno needs both"""
    for i in range(100):
        r = await ask(ws, "list-yunos", {"id": YID})
        if not sandbox.processes_named("status_teller") and not (r.get("data") or [{}])[0].get("yuno_running"):
            break
        await asyncio.sleep(0.1)
    return await sandbox.run_and_wait(ws, YID)


def config(n, attrs={}, **yuno):
    return base64.b64encode(json.dumps({
        "__version__": "1", "__description__": "sandbox", "global": dict(attrs, n=n), "yuno": yuno
    }).encode()).decode()


async def service_not_playing(ws, attr, bad, good, said):
    """The yuno is launched with `attr` = `bad`, and then it is written with `good` and played"""
    what = "11. %s=%r" % (attr, bad)
    r = await ask(ws, "update-config", {"id": "status_teller.x",
        "content64": config(4, {"C_STATUS_TELLER." + attr: bad})})
    check("%s: update-config: %s" % (what, r.get("comment")), r.get("result") == 0)
    running = await run_when_gone(ws)
    check("%s: the yuno runs" % what, running is not None)
    r = await ask(ws, "play-yuno", {"id": YID}, secs=5)     # up to 7.42.3 answered by timeout
    check("%s: play-yuno answers at once that it does not play: %s" % (what, r.get("comment")),
        r.get("result") == -1 and "(1 raised, 1 reached), 1 NOT playing: check-yunos says why" in r.get("comment", ""))
    row, data = await row_when(ws, what, lambda r: r["health"] == "degraded")
    check("%s: the verdict is not playing: %s" % (what, data.get("counts")),
        row.get("verdict") == "not playing" and row.get("yuno_running") is True
        and data.get("counts", {}).get("not playing") == 1 and data.get("all_ok") is False)
    check("%s: the cause: %s" % (what, row.get("health_detail")),
        row.get("health_why") == "default_service_not_playing" and said in row.get("health_detail", ""))
    r = await ask(ws, "list-yunos", {"id": YID})
    y = (r.get("data") or [{}])[0]
    check("%s: list-yunos: it runs and does not play" % what,
        y.get("yuno_running") is True and y.get("yuno_playing") is False)
    r = await ask(ws, "command-yuno id=%s service=__yuno__ command=write-attr gobj_name=status_teller "
        "attribute=%s value=%s" % (YID, attr, good), {})
    check("%s: write-attr: %s" % (what, r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "play-yuno", {"id": YID})
    check("%s: play-yuno: %s" % (what, r.get("comment")), r.get("result") == 0)
    row, data = await row_when(ws, "%s: played" % what, lambda r: r["verdict"] == "ok")
    check("%s: nothing left of the fault" % what, row.get("health") == "ok" and row.get("health_why") == ""
        and row.get("yuno_playing") is True)
    r = await ask(ws, "pause-yuno", {"id": YID})      # must_play false: the next run does not play it
    check("%s: pause-yuno: %s" % (what, r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "kill-yuno", {"id": YID}, secs=30)
    check("%s: kill-yuno: %s" % (what, r.get("comment")), r.get("result") == 0)


def end_of(row):
    return {k: v for k, v in row.items() if k.startswith("end")}


NO_END = {"end": "", "end_at": 0, "end_exit_code": 0, "end_signal": 0, "end_relaunch": False,
    "end_relaunches": 0, "end_last_error": "", "end_errors": []}


async def launched_with(ws, what, content64):
    """update-config and run-yuno of a yuno that never connects: on a session of its own, nobody
    waits for the answer. The agent holds a launch for timeout_expiration, 1 s here"""
    r = await ask(ws, "update-config", {"id": "status_teller.x", "content64": content64})
    check("%s: update-config: %s" % (what, r.get("comment")), r.get("result") == 0)
    await asyncio.sleep(1.2)
    launched = int(time.time())
    other, ack = await sandbox.session()
    await other.send(sandbox.command("run-yuno", {"id": YID}))
    return launched, other


async def how_it_ended(ws):
    r = await ask(ws, "command-agent service=__yuno__ command=write-attr gobj_name=agent "
        "attribute=timeout_expiration value=1000", {})
    check("12. timeout_expiration: %s" % r.get("comment"), r.get("result") == 0)

    #   By itself, with 0
    started = int(time.time())
    launched, other = await launched_with(ws, "12. exit 0", config(6, {"C_STATUS_TELLER.end_at_start": "zero"}))
    row, data = await row_when(ws, "12. exit 0", lambda r: r["end"] == "exited")
    check("12. exit 0: %s" % end_of(row), row.get("verdict") == "not running"
        and row.get("end_exit_code") == 0 and row.get("end_signal") == 0
        and row.get("end_relaunch") is False and row.get("end_relaunches") == 0
        and row.get("end_last_error") == "It cannot go on: exiting")
    check("12. exit 0: when it was launched and when it ended",
        started <= launched <= row.get("launched_at", 0) <= row.get("end_at", 0) <= time.time())
    errors = row.get("end_errors") or []
    first = errors[0] if errors else {}
    check("12. exit 0: its two ERRORs, the oldest first", [e.get("msg") for e in errors] ==
        ["The cause of the end", "It cannot go on: exiting"])
    check("12. exit 0: the facts of the first: %s" % sorted(first), first.get("path") == "/yuneta/store/certs/none.crt"
        and first.get("gclass") == "C_STATUS_TELLER" and first.get("timestamp")
        and len(first.get("long_text", "")) == 256 and "node_uuid" not in first and "pid" not in first)
    check("12. exit 0: a password in an ERROR is not shown: %s" % first.get("peer_said"),
        "password=" in first.get("peer_said", "") and "secret-of-the-test" not in json.dumps(row))
    await other.close()

    #   By itself, with -1: launched again, until its watcher is stopped
    launched, other = await launched_with(ws, "12. exit -1", config(7, {"C_STATUS_TELLER.end_at_start": "negative"}))
    row, data = await row_when(ws, "12. exit -1", lambda r: r["end_exit_code"] == -1)
    check("12. exit -1: launched again: %s" % end_of(row), row.get("end") == "exited"
        and row.get("end_relaunch") is True and row.get("end_relaunches") == 0)
    row, data = await row_when(ws, "12. exit -1 again", lambda r: r["end_relaunches"] == 1)
    check("12. exit -1 again: only its own ERRORs", [e.get("msg") for e in row.get("end_errors") or []] ==
        ["The cause of the end", "It cannot go on: exiting"])
    watchers = sandbox.processes_named("status_teller")
    check("12. only its watcher lives, waiting: %s" % watchers, len(watchers) == 1)
    for pid in watchers:
        os.kill(pid, signal.SIGQUIT)
    row, data = await row_when(ws, "12. stopped while it waits", lambda r: r["end"] == "stopped")
    check("12. not launched again: %s" % end_of(row), row.get("end_relaunch") is False
        and row.get("end_relaunches") == 1 and row.get("end_errors") == [] and row.get("end_last_error") == "")
    await other.close()

    #   Before it has a watcher
    r = await ask(ws, "list-binaries", {"id": "status_teller"})
    binary = (r.get("data") or [{}])[0].get("binary")
    os.rename(binary, binary + ".good")
    with open(binary, "w") as f:
        f.write("#!/bin/sh\nexit 3\n")
    os.chmod(binary, 0o755)
    launched, other = await launched_with(ws, "12. not launched", config(8))
    row, data = await row_when(ws, "12. not launched", lambda r: r["end"] == "not launched")
    check("12. not launched: %s" % end_of(row), row.get("verdict") == "not running"
        and row.get("end_exit_code") == 3 and row.get("end_at", 0) >= launched
        and row.get("end_last_error", "").startswith("It ended before its start"))
    await other.close()

    #   A start that does not end: killed in timeout_run_yuno, 4 s here
    with open(binary, "w") as f:
        f.write("#!/bin/sh\nsleep 300 &\nsleep 300\n")
    start = time.monotonic()
    launched, other = await launched_with(ws, "12. a start that hangs", config(8))
    got = await sandbox.answers(other, 20, lambda g: g[-1].get("event") == "EV_MT_COMMAND_ANSWER")
    r = got[-1].get("kw") or {} if got else {}
    check("12. a start that hangs: run-yuno says it: %s" % r.get("comment"), r.get("result") == -1
        and "1 yuno(s) not launched: their start FAILED" in (r.get("comment") or ""))
    check("12. a start that hangs: in its time (%.1f s)" % (time.monotonic() - start),
        4 <= time.monotonic() - start < 15)
    row, data = await row_when(ws, "12. a start that hangs", lambda r: r["end"] == "not launched")
    os.rename(binary + ".good", binary)
    check("12. a start that hangs: %s" % end_of(row), row.get("verdict") == "not running"
        and row.get("end_exit_code") == -1 and row.get("end_at", 0) >= launched + 4
        and "timeout_run_yuno" in row.get("end_last_error", ""))
    check("12. a start that hangs: nothing of it lives", not sandbox.processes_named("sleep"))
    await other.close()

    #   And well again
    r = await ask(ws, "command-agent service=__yuno__ command=write-attr gobj_name=agent "
        "attribute=timeout_expiration value=30000", {})
    check("12. timeout_expiration back: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "update-config", {"id": "status_teller.x", "content64": config(9)})
    check("12. update-config: %s" % r.get("comment"), r.get("result") == 0)
    await asyncio.sleep(1.2)
    check("12. it runs again", await run_when_gone(ws) is not None)
    row, data = await row_when(ws, "12. well again", lambda r: r["verdict"] == "ok")
    check("12. its end is forgotten: %s" % end_of(row), end_of(row) == NO_END)
    r = await ask(ws, "kill-yuno", {"id": YID}, secs=30)
    check("12. kill-yuno: %s" % r.get("comment"), r.get("result") == 0)


async def main():
    global YID
    ws, ack = await sandbox.session()
    check("a session of ycommand on 1991", ack.get("result") == 0)
    await asyncio.sleep(6)      # the agent runs its enabled yunos once, some 3 s after its start
    with open(sandbox.YUNO_BINARY, "rb") as f:
        content64 = base64.b64encode(f.read()).decode()
    for cmd, kw in (
        ("create-realm", {"id": "w.prod.test", "realm_owner": "t", "realm_role": "prod",
            "realm_name": "w", "realm_env": "test", "bind_ip": "127.0.0.1"}),
        ("install-binary", {"id": "status_teller", "content64": content64}),
        ("create-config", {"id": "status_teller.x", "content64": config(1)}),
        ("create-yuno", {"realm_id": "w.prod.test", "yuno_role": "status_teller", "yuno_name": "x"}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check("%s: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "list-yunos", {"yuno_role": "status_teller"})
    YID = r["data"][0]["id"]
    running = await sandbox.run_and_wait(ws, YID)
    check("the yuno runs", running is not None)

    #   0. How its binary was built: the row of the binary, and the yuno itself
    r = await ask(ws, "list-binaries", {"id": "status_teller"})
    build = (r.get("data") or [{}])[0].get("build") or {}
    check("0. the row of the binary has its build: %s" % build,
        build.get("compiler") and build.get("glibc") and isinstance(build.get("static"), bool)
        and len(build.get("sdk_commit", "")) == 40)
    r = await ask(ws, "command-yuno id=%s service=__yuno__ command=print-role" % YID, {})
    check("0. print-role of the yuno says the same", (r.get("data") or {}).get("build") == build)
    if running is None:
        return
    pid = running["yuno_pid"]

    row, data = await sandbox.check_yunos(ws, YID, {})
    check("12. it has not ended: %s" % end_of(row), end_of(row) == NO_END
        and time.time() - 60 < row.get("launched_at", 0) <= time.time())

    #   1. nothing said
    row, data = await row_when(ws, "1. nothing said", lambda r: r["verdict"] == "ok" and r["health"] == "ok")
    check("1. not busy, health ok", row.get("busy") is False and row.get("health") == "ok"
        and row.get("busy_since") == 0 and row.get("health_since") == 0)
    check("1. no yuno degraded", data.get("counts", {}).get("degraded") == 0)

    for i in range(3):
        r = subprocess.run(["/yuneta/bin/ycommand", "-c", "list-yunos"], capture_output=True, text=True, timeout=10)
        check("1. a ycommand", r.returncode == 0 and "status_teller" in r.stdout)

    #   2. busy
    r = await ask(ws, "shoot-snap", {"name": "s1"})
    check("2. shoot-snap: %s" % r.get("comment"), r.get("result") == 0)
    await tell(ws, "tell-busy is_busy=1 why=job detail='building the package'")
    row, data = await row_when(ws, "2. busy", lambda r: r["busy"] is True)
    check("2. busy: its code, its text, its time, and the verdict stays ok",
        row.get("busy_why") == "job" and row.get("busy_detail") == "building the package"
        and abs(row.get("busy_since", 0) - time.time()) < 10 and row.get("verdict") == "ok")
    await refused(ws, "2. kill-yuno", "kill-yuno", {"id": YID})
    await refused(ws, "2. kill-yuno force=1", "kill-yuno", {"id": YID, "force": True})
    await refused(ws, "2. deactivate-snap all=1", "deactivate-snap", {"all": True})
    await refused(ws, "2. activate-snap", "activate-snap", {"name": "s1"})
    r = await ask(ws, "snaps", {})
    snaps = [(x.get("name"), x.get("active")) for x in r.get("data") or []]
    check("2. the snap is not active: %s" % snaps, snaps == [("s1", False)])
    check("2. it goes on with the same pid", alive(pid))

    #   3. a restart that keeps it
    r = await ask(ws, "deactivate-snap", {})
    check("3. a deactivate-snap that keeps the busy yuno: accepted: %s" % r.get("comment"), r.get("result") == 0)
    await asyncio.sleep(1)
    row, data = await row_when(ws, "3. kept, and still busy", lambda r: r["busy"] is True)
    check("3. the same pid", row.get("pid") == pid)
    r = await ask(ws, "update-config", {"id": "status_teller.x", "content64": config(2)})
    check("3. update-config: %s" % r.get("comment"), r.get("result") == 0)
    await refused(ws, "3. deactivate-snap with its configuration changed", "deactivate-snap", {})
    check("3. it goes on with the same pid", alive(pid))

    #   4. ignore_busy
    r = await ask(ws, "deactivate-snap", {"ignore_busy": True})
    check("4. deactivate-snap ignore_busy=1: %s" % r.get("comment"), r.get("result") == 0)
    again = await running_again(ws, pid)
    check("4. launched again", again is not None)
    if again is None:
        return
    pid = again["yuno_pid"]
    row, data = await row_when(ws, "4. the new one is not busy", lambda r: r["busy"] is False)

    #   5. health
    await tell(ws, "tell-health is_health=degraded why=db_down detail='no answer of the database'")
    row, data = await row_when(ws, "5. degraded", lambda r: r["verdict"] == "degraded")
    check("5. degraded: its code, its text, its time",
        row.get("health") == "degraded" and row.get("health_why") == "db_down"
        and row.get("health_detail") == "no answer of the database"
        and abs(row.get("health_since", 0) - time.time()) < 10)
    check("5. counted, not all ok: %s" % data.get("counts"),
        data.get("counts", {}).get("degraded") == 1 and data.get("all_ok") is False)
    await tell(ws, "tell-health is_health=ok")
    row, data = await row_when(ws, "5. ok again", lambda r: r["verdict"] == "ok")
    check("5. nothing left of the fault", row.get("health_why") == "" and row.get("health_since") == 0)

    #   6. two gobjs
    await tell(ws, "tell-busy is_busy=1 why=first")
    await tell(ws, "tell-busy is_busy=1 why=second by_child=1")
    await row_when(ws, "6. the first said is shown", lambda r: r["busy_why"] == "first")
    await tell(ws, "tell-busy is_busy=0")
    await row_when(ws, "6. then the other", lambda r: r["busy_why"] == "second")
    await tell(ws, "tell-busy is_busy=1 why=third by_brother=1")
    await asyncio.sleep(2.5)    # past two ticks of the yuno, which look for the gobjs that are gone
    await tell(ws, "end-child")
    await row_when(ws, "6. destroyed with its work said: its brother of the same name, yet",
        lambda r: r["busy_why"] == "third")
    await tell(ws, "tell-busy is_busy=0 by_brother=1")
    await row_when(ws, "6. nobody is busy", lambda r: r["busy"] is False)

    #   7. kill-yuno
    await tell(ws, "tell-busy is_busy=1 why=job")
    await row_when(ws, "7. busy", lambda r: r["busy"] is True)
    await refused(ws, "7. disable-yuno", "disable-yuno", {"id": YID})
    r = await ask(ws, "list-yunos", {"id": YID})
    check("7. it is not disabled", (r.get("data") or [{}])[0].get("yuno_disabled") is False)
    r = await ask(ws, "kill-yuno", {"id": YID, "ignore_busy": True}, secs=30)
    check("7. kill-yuno ignore_busy=1: %s" % r.get("comment"), r.get("result") == 0)
    row, data = await row_when(ws, "7. it does not run, and is not busy", lambda r: r["verdict"] == "not running")
    check("7. no health of a yuno that does not run", row.get("busy") is False and row.get("health") == "")
    row, data = await row_when(ws, "7. how it ended", lambda r: r["end"] != "")
    check("7. it was stopped: %s" % end_of(row), row.get("end") == "stopped" and row.get("end_signal") == 0
        and row.get("end_exit_code") == 0 and row.get("end_relaunch") is False and row.get("end_errors") == [])

    #   8. disable-yuno
    running = await run_when_gone(ws)
    check("8. it runs again", running is not None)
    await tell(ws, "tell-busy is_busy=1 why=job")
    await row_when(ws, "8. busy", lambda r: r["busy"] is True)
    r = await ask(ws, "disable-yuno", {"id": YID, "ignore_busy": True}, secs=30)
    check("8. disable-yuno ignore_busy=1: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "enable-yuno", {"id": YID})
    check("8. enable-yuno: %s" % r.get("comment"), r.get("result") == 0)

    #   9. the loop blocked
    r = await ask(ws, "update-config", {"id": "status_teller.x", "content64": config(3, timeout_loop_blocked=1000)})
    check("9. update-config: %s" % r.get("comment"), r.get("result") == 0)
    running = await run_when_gone(ws)
    check("9. it runs again", running is not None)
    started = int(time.time())
    pid = running["yuno_pid"]
    await asyncio.sleep(5)          # the first look of the watcher after its first tick
    await tell(ws, "block-loop seconds=7")
    await asyncio.sleep(9)
    row, data = await row_when(ws, "9. blocked for 7 s, it goes on", lambda r: r["verdict"] == "ok")
    check("9. with the same pid", row.get("pid") == pid)
    r = await ask(ws, "command-yuno id=%s service=__yuno__ command=view-attrs gobj_name=x "
        "attribute=loop_longest_delay_ms" % YID, {})
    delay = (r.get("data") or {}).get("C_YUNO^x")
    check("9. loop_longest_delay_ms: %s" % delay, isinstance(delay, int) and 5900 < delay < 9000)
    r = await ask(ws, "command-yuno id=%s service=__yuno__ command=write-attr gobj_name=x "
        "attribute=restart_loop_blocked value=1" % YID, {})
    check("9. restart_loop_blocked: %s" % r.get("comment"), r.get("result") == 0)
    await asyncio.sleep(1.5)        # its next tick tells it to the watcher
    await tell(ws, "block-loop seconds=60")
    again = await running_again(ws, pid, secs=20)
    check("9. blocked for more: launched again", again is not None)
    row, data = await sandbox.check_yunos(ws, YID, {"since": started})
    check("9. the verdict: %s" % status_of(row), row.get("verdict") == "restarted" and row.get("restarts") == 1)
    check("9. why: %s" % end_of(row), row.get("end") == "killed" and row.get("end_signal") == signal.SIGABRT
        and row.get("end_relaunch") is True and row.get("end_relaunches") == 0
        and row.get("end_last_error") == "The event loop of the yuno is blocked")

    #   10. the oldest SDK of its stores
    check("10. nothing said: %r" % row.get("min_sdk_version"), row.get("min_sdk_version") == "")
    r = await ask(ws, "command-yuno id=%s service=status_teller command=read-compressed-store" % YID, {})
    check("10. read-compressed-store: %s" % r.get("comment"),
        r.get("result") == 0 and r.get("comment") == "before the read: ''")
    row, data = await row_when(ws, "10. said", lambda r: r["min_sdk_version"] == "7.36.0")
    active = await activated(ws, "10. activate-snap", "activate-snap", {"name": "s1"})
    check("10. s1 is active: %s" % active, active == [True])
    active = await activated(ws, "10. deactivate-snap", "deactivate-snap", {})
    check("10. s1 is not active: %s" % active, active == [False])
    await tell(ws, "tell-min-sdk sdk=99.0.0")
    await tell(ws, "tell-min-sdk sdk=7.36.0")
    row, data = await row_when(ws, "10. it only goes up", lambda r: r["min_sdk_version"] == "99.0.0")
    await snap_refused(ws, "10. an SDK that the binary has not")
    r = await ask(ws, "snaps", {})
    active = [x.get("active") for x in r.get("data") or []]
    check("10. s1 is not active after it: %s" % active, active == [False])
    row, data = await sandbox.check_yunos(ws, YID, {})
    check("10. the same pid", alive(row.get("pid")))
    r = await ask(ws, "kill-yuno", {"id": YID}, secs=30)
    check("10. kill-yuno: %s" % r.get("comment"), r.get("result") == 0)

    #   11. its default service does not start, or does not play
    await service_not_playing(ws, "needed_text", "", "x", "the service status_teller did not start")
    await service_not_playing(ws, "refuse_play", True, 0, "the service status_teller did not play")
    r = await ask(ws, "update-config", {"id": "status_teller.x", "content64": config(5)})
    check("11. update-config: %s" % r.get("comment"), r.get("result") == 0)

    #   12. how it ended
    await how_it_ended(ws)

    #   For the second start of the agent
    running = await run_when_gone(ws)
    check("it runs again", running is not None)
    await tell(ws, "tell-min-sdk sdk='999999 (a text)'")
    row, data = await sandbox.check_yunos(ws, YID, {})
    check("10. the new process says no version, and the text is ignored: %s" % row.get("min_sdk_version"),
        row.get("min_sdk_version") == "99.0.0")
    await snap_refused(ws, "10. a new process that does not say it")
    await tell(ws, "tell-busy is_busy=1 why=job detail='a long one'")
    await row_when(ws, "busy when the agent stops", lambda r: r["busy"] is True)
    await ws.close()


async def after_restart():
    global YID
    ws, ack = await sandbox.session()
    check("after the restart of the agent: a session", ack.get("result") == 0)
    r = await ask(ws, "list-yunos", {"yuno_role": "status_teller"})
    YID = r["data"][0]["id"]
    row, data = await row_when(ws, "after the restart of the agent it says that it is busy",
        lambda r: r["busy"] is True and r["busy_detail"] == "a long one", secs=20)
    await snap_refused(ws, "after the restart of the agent")
    active = await activated(ws, "ignore_min_sdk=1", "activate-snap",
        {"name": "s1", "ignore_busy": True, "ignore_min_sdk": True})
    check("s1 is active: %s" % active, active == [True])
    await ws.close()


asyncio.run(after_restart() if sandbox.AFTER_RESTART else main())
if sandbox.failures:
    print("%d check(s) failed" % len(sandbox.failures))
    sys.exit(1)
sys.exit(0)
