#
#   The orderly stop of the yunos by the agent (timeout_orderly_stop)
#
#   Run by run_test.sh inside the sandbox of c_agent_sandbox, whose client
#   gives the frames and the helpers (sandbox_client.py, a copy of it). A
#   logcenter runs, and its process is held with SIGSTOP when it must not
#   end by itself: a SIGQUIT waits in it until a SIGCONT, a SIGKILL ends it.
#
#   1. timeout_orderly_stop 0 (the default): deactivate-snap all=1 and
#      disable-yuno kill a held yuno at once, as always.
#   2. With 3000: deactivate-snap answers at once and check-yunos says
#      restarting. A yuno held for 1 s ends by itself when it goes on, and it
#      is launched again then, before the 3 s.
#   3. A yuno that stays held lives 2 s after the order, and is killed at 3
#      s and launched again. check-yunos does not say restarting any more.
#   4. disable-yuno: the same, and nothing launches it.
#   5. kill-yuno: the same; it answers when the yuno left.
#   6. A stop that still waits when the agent ends leaves nothing behind
#      (run_test.sh: the memory of the agent).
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
import sys
import time

spec = importlib.util.spec_from_file_location(
    "sandbox_client", os.path.join(os.path.dirname(os.path.realpath(__file__)), "sandbox_client.py"))
sandbox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sandbox)
check, ask, alive = sandbox.check, sandbox.ask, sandbox.alive

YID = ""


async def row_of(ws):
    r = await ask(ws, "list-yunos", {"id": YID})
    rows = r.get("data") or []
    return rows[0] if rows else {}


async def restarting(ws):
    r = await ask(ws, "check-yunos", {})
    return (r.get("data") or {}).get("restarting")


async def running_again(ws, old_pid, secs):
    """The row of the yuno when it runs with a pid that is not old_pid"""
    end = time.monotonic() + secs
    while time.monotonic() < end:
        row = await row_of(ws)
        if row.get("yuno_running") and row.get("yuno_pid") not in (0, old_pid):
            return row
        await asyncio.sleep(0.05)
    return None


async def not_running(ws, secs):
    """Whether the agent says that the yuno does not run. Its processes end
    before the agent reads the close of its channel, and until then run-yuno
    refuses it: already running"""
    end = time.monotonic() + secs
    while time.monotonic() < end:
        if (await row_of(ws)).get("yuno_running") is False:
            return True
        await asyncio.sleep(0.05)
    return False


async def gone_at(pids, start, secs):
    """The seconds after `start` when none of the pids lives, None if they do"""
    while time.monotonic() < start + secs:
        if not any(alive(pid) for pid in pids):
            return time.monotonic() - start
        await asyncio.sleep(0.02)
    return None


def hold(row):
    os.kill(row["yuno_pid"], signal.SIGSTOP)
    return [row["yuno_pid"], row["watcher_pid"]]


async def set_timeout(ws, ms):
    r = await ask(ws, "command-agent service=__yuno__ command=write-attr gobj_name=agent "
        "attribute=timeout_orderly_stop value=%d" % ms, {})
    check("timeout_orderly_stop %d: %s" % (ms, r.get("comment")), r.get("result") == 0)


async def deactivate(ws, what):
    start = time.monotonic()
    r = await ask(ws, "deactivate-snap", {"all": True})
    took = time.monotonic() - start
    check("%s: deactivate-snap answers at once: %.2f s, %s" % (what, took, r.get("comment")),
        r.get("result") == 0 and took < 1)
    return start


async def main():
    global YID
    ws, ack = await sandbox.session()
    check("a session of ycommand on 1991", ack.get("result") == 0)
    await asyncio.sleep(6)      # the agent runs its enabled yunos once, some 3 s after its start
    with open(sandbox.YUNO_BINARY, "rb") as f:
        content64 = base64.b64encode(f.read()).decode()
    config64 = base64.b64encode(json.dumps(
        {"__version__": "1", "__description__": "sandbox",
            "global": {"logcenter.from": "a@example.com", "logcenter.to": "b@example.com"}}).encode()).decode()
    for cmd, kw in (
        ("create-realm", {"id": "w.prod.test", "realm_owner": "t", "realm_role": "prod",
            "realm_name": "w", "realm_env": "test", "bind_ip": "127.0.0.1"}),
        ("install-binary", {"id": "logcenter", "content64": content64}),
        ("create-config", {"id": "logcenter.x", "content64": config64}),
        ("create-yuno", {"realm_id": "w.prod.test", "yuno_role": "logcenter", "yuno_name": "x"}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check(cmd, r.get("result") == 0)
    r = await ask(ws, "list-yunos", {"yuno_role": "logcenter"})
    YID = r["data"][0]["id"]
    row = await sandbox.run_and_wait(ws, YID)
    check("the logcenter runs", row is not None)
    if row is None:
        return

    #   1. the default
    check("1. no restart: check-yunos says restarting false", await restarting(ws) is False)
    pids = hold(row)
    start = await deactivate(ws, "1. timeout 0")
    took = await gone_at(pids, start, 2)
    check("1. timeout 0: a held yuno and its watcher are killed at once: %s" % took,
        took is not None and took < 1)
    row = await running_again(ws, pids[0], 15)
    check("1. timeout 0: launched again", row is not None)
    if row is None:
        return
    pids = hold(row)
    start = time.monotonic()
    r = await ask(ws, "disable-yuno", {"id": YID})
    took = await gone_at(pids, start, 2)
    check("1. timeout 0: disable-yuno kills a held yuno at once: %s" % took,
        r.get("result") == 0 and took is not None and took < 1)
    check("1. timeout 0: the agent says that it does not run", await not_running(ws, 10))
    r = await ask(ws, "enable-yuno", {"id": YID})
    check("1. enable-yuno", r.get("result") == 0)
    row = await sandbox.run_and_wait(ws, YID)
    check("1. it runs again", row is not None)
    if row is None:
        return

    #   2. it ends by itself in its time
    await set_timeout(ws, 3000)
    pids = hold(row)
    start = await deactivate(ws, "2. ends by itself")
    check("2. ends by itself: check-yunos says restarting", await restarting(ws) is True)
    await asyncio.sleep(max(0, start + 1 - time.monotonic()))
    check("2. ends by itself: held, it lives 1 s after the order", all(alive(pid) for pid in pids))
    os.kill(pids[0], signal.SIGCONT)
    took = await gone_at(pids, start, 5)
    check("2. ends by itself: it and its watcher ended before the 3 s: %s" % took,
        took is not None and took < 2.8)
    row = await running_again(ws, pids[0], 15)
    check("2. ends by itself: launched again", row is not None)
    check("2. ends by itself: check-yunos says restarting false", await restarting(ws) is False)
    if row is None:
        return

    #   3. it does not end
    pids = hold(row)
    start = await deactivate(ws, "3. does not end")
    await asyncio.sleep(max(0, start + 2 - time.monotonic()))
    check("3. does not end: it lives 2 s after the order", all(alive(pid) for pid in pids))
    check("3. does not end: check-yunos says restarting", await restarting(ws) is True)
    check("3. does not end: nothing launched beside it",
        sorted(sandbox.processes_named("logcenter")) == sorted(pids))
    took = await gone_at(pids, start, 6)
    check("3. does not end: killed at 3 s: %s" % took, took is not None and 2.8 < took < 5.5)
    row = await running_again(ws, pids[0], 15)
    check("3. does not end: launched again", row is not None)
    check("3. does not end: check-yunos says restarting false", await restarting(ws) is False)
    if row is None:
        return

    #   4. disable-yuno
    pids = hold(row)
    start = time.monotonic()
    r = await ask(ws, "disable-yuno", {"id": YID})
    check("4. disable-yuno answers at once: %s" % r.get("comment"),
        r.get("result") == 0 and time.monotonic() - start < 1)
    await asyncio.sleep(max(0, start + 2 - time.monotonic()))
    check("4. disable-yuno: it lives 2 s after the order", all(alive(pid) for pid in pids))
    took = await gone_at(pids, start, 6)
    check("4. disable-yuno: killed at 3 s: %s" % took, took is not None and 2.8 < took < 5.5)
    await asyncio.sleep(3)      # a watcher relaunches a crashed yuno 2 s after its end
    check("4. disable-yuno: nothing launches it", not sandbox.processes_named("logcenter"))
    r = await ask(ws, "enable-yuno", {"id": YID})
    row = await sandbox.run_and_wait(ws, YID)
    check("4. enabled and run again", r.get("result") == 0 and row is not None)
    if row is None:
        return

    #   5. kill-yuno
    pids = hold(row)
    start = time.monotonic()
    r = await ask(ws, "kill-yuno", {"id": YID}, secs=30)
    took = time.monotonic() - start
    check("5. kill-yuno answers when the yuno left, at 3 s: %.2f, %s" % (took, r.get("comment")),
        r.get("result") == 0 and 2.8 < took < 5.5)
    took = await gone_at(pids, start, 6)
    check("5. kill-yuno: it and its watcher are gone: %s" % took, took is not None)
    row = await sandbox.run_and_wait(ws, YID)
    check("5. it runs again", row is not None)
    if row is None:
        return

    #   6. a stop that waits when the agent ends
    await set_timeout(ws, 60000)
    hold(row)
    r = await ask(ws, "disable-yuno", {"id": YID})
    check("6. a stop left waiting", r.get("result") == 0)
    await ws.close()


asyncio.run(main())
if sandbox.failures:
    print("%d check(s) failed" % len(sandbox.failures))
    sys.exit(1)
sys.exit(0)
