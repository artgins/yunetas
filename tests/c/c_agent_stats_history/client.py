#
#   The history of the statistics of the agent (stats_history_period)
#
#   Run by run_test.sh inside the sandbox of c_agent_sandbox, whose client
#   gives the frames and the helpers (sandbox_client.py, a copy of it). The
#   yuno is status_teller, whose statistic `orders` counts its tell-busy. A
#   change of the period closes the store and opens it again: what is reduced
#   of the minute that goes on is written, and the test waits for no minute.
#
#   1. Off by default: both commands are refused and say why, and the agent
#      makes no store.
#   2. On: the store is made. After some readings the machine and the yuno
#      have a history: state, process and statistics of the yuno, and its
#      `orders` with the values that it had. stats_list reads the same.
#   3. What is asked wrong is refused, with nothing in the log.
#   4. A yuno disabled leaves the history; the machine goes on.
#   5. An operator who watches the yuno each second does not make more
#      readings in the history, that has one each 5 seconds.
#   6. Off again: refused, and the store stays.
#   7. A store that another process holds: the agent goes on, says it in the
#      log, in the answer and in list-alerts. With the store free, the agent
#      opens it by itself, and the alert is over.
#   Then the agent is started again (--after-restart): the period was saved,
#   and the history of before is read.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import fcntl
import glob
import importlib.util
import os
import subprocess
import sys
import time

spec = importlib.util.spec_from_file_location(
    "sandbox_client", os.path.join(os.path.dirname(os.path.realpath(__file__)), "sandbox_client.py"))
sandbox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sandbox)
check, ask = sandbox.check, sandbox.ask

STATS_LIST = "/yuneta/bin/stats_list"
STORES = "/yuneta/store/agent/**/stats_history"


async def set_period(ws, ms):
    r = await ask(ws, "write-attr", {"service": "__yuno__", "gobj": "agent",
        "attribute": "stats_history_period", "value": str(ms)})
    check("stats_history_period=%s: %s" % (ms, r.get("comment")), r.get("result") == 0)


async def refused(ws, what, cmd, kw, text):
    r = await ask(ws, cmd, kw)
    check("%s: refused: %s" % (what, r.get("comment")), r.get("result") == -1 and text in (r.get("comment") or ""))


async def points(ws, yid, variables, **kw):
    r = await ask(ws, "stats-history", dict(kw, id=yid, variables=variables))
    if r.get("result") != 0:
        check("stats-history %s: %s" % (variables, r.get("comment")), False)
        return []
    return r["data"]["points"]


def store():
    found = glob.glob(STORES, recursive=True)
    return found[0] if found else ""


async def main():
    ws, ack = await sandbox.session()
    check("a session of ycommand on 1991", ack.get("result") == 0)

    #   1. off
    await refused(ws, "1. off", "list-stats-history", {}, "stats_history_period is 0")
    await refused(ws, "1. off", "stats-history", {}, "stats_history_period is 0")
    check("1. no store", store() == "")

    await asyncio.sleep(6)      # the agent runs its enabled yunos once, some 3 s after its start
    with open(sandbox.YUNO_BINARY, "rb") as f:
        content64 = base64.b64encode(f.read()).decode()
    for cmd, kw in (
        ("create-realm", {"id": "w.prod.test", "realm_owner": "t", "realm_role": "prod",
            "realm_name": "w", "realm_env": "test", "bind_ip": "127.0.0.1"}),
        ("install-binary", {"id": "status_teller", "content64": content64}),
        ("create-config", {"id": "status_teller.x", "content64": base64.b64encode(
            b'{"__version__": "1", "__description__": "sandbox", "global": {}}').decode()}),
        ("create-yuno", {"realm_id": "w.prod.test", "yuno_role": "status_teller", "yuno_name": "x"}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check("%s: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "list-yunos", {"yuno_role": "status_teller"})
    yid = r["data"][0]["id"]
    check("the yuno runs", await sandbox.run_and_wait(ws, yid) is not None)

    #   2. on
    await set_period(ws, 1000)
    check("2. the store is made: %s" % store(), store() != "")
    r = await ask(ws, "list-stats-history", {})
    check("2. its period, its metrics: %s" % r.get("comment"),
        r.get("result") == 0 and r["data"]["period"] == 1000 and r["data"]["keep_days"] == {"minutes": 15, "hours": 400}
        and [m["id"] for m in r["data"]["metrics"]] == ["minutes", "hours"])
    await refused(ws, "2. nothing written yet", "list-stats-history", {"id": yid}, "no history yet")
    start = int(time.time())
    for i in range(3):
        r = await ask(ws, "command-yuno id=%s service=status_teller command=tell-busy" % yid, {})
        check("2. an order to the yuno", r.get("result") == 0)
        await asyncio.sleep(1)
    await asyncio.sleep(3)          # the yuno publishes its statistics each second
    await set_period(ws, 1500)      # closed, and opened again
    r = await ask(ws, "list-stats-history", {})
    check("2. who has a history: %s" % r["data"]["ids"], sorted(r["data"]["ids"]) == sorted(["__node__", yid]))
    r = await ask(ws, "list-stats-history", {"id": yid})
    names = (r.get("data") or {}).get("variables") or []
    check("2. the names of the yuno: %s" % names,
        r.get("result") == 0 and {"state.yuno_running", "state.yuno_playing", "app.orders"} <= set(names)
        and any(n.startswith("proc.") for n in names) and not any(n.startswith("cpu.") for n in names))
    check("2. its times: %s" % r["data"]["metrics"], all(m["rows"] >= 1 and m["from_t"] <= start + 10 and start <= m["to_t"] + 3600
        for m in r["data"]["metrics"]))
    r = await ask(ws, "list-stats-history", {"id": "__node__"})
    names = (r.get("data") or {}).get("variables") or []
    check("2. the names of the machine: %s" % names, len(names) > 5 and not any(n.startswith("proc.") for n in names))

    for metric in ("minutes", "hours"):
        last = await points(ws, yid, "app.orders", metric=metric, compute="last")
        check("2. %s: the orders at the end: %s" % (metric, last), last and last[-1]["values"] == {"app.orders": 3})
        for compute in ("min", "max"):
            up = await points(ws, yid, "state.*", metric=metric, compute=compute)
            check("2. %s: it ran all the time, and nobody played it: %s" % (metric, up),
                up and up[-1]["values"] == {"state.yuno_running": 1, "state.yuno_playing": 0})
    step = await points(ws, yid, "app.orders", compute="max", step=3600, **{"from": "-2h"})
    check("2. step: a point for each hour: %s" % step, 1 <= len(step) <= 2 and all(p["t"] % 3600 == 0 for p in step))
    machine = await points(ws, "", "")
    check("2. with no id, the machine: %d points" % len(machine), machine and len(machine[-1]["values"]) > 5)
    r = subprocess.run([STATS_LIST, "--path=" + store(), "--group=" + yid, "--metric=hours",
        "--variable=app.*,state.yuno_running", "--compute=max"], capture_output=True, text=True, timeout=10)
    lines = [line.split()[1:] for line in r.stdout.splitlines() if "  " in line]
    check("2. stats_list reads it while the agent writes: %s" % r.stdout.splitlines(), r.returncode == 0
        and sorted(lines[-2:]) == [["app.orders", "3"], ["state.yuno_running", "1"]])
    none = await points(ws, yid, "", to=str(start - 7200))
    check("2. nothing of before", none == [])

    #   3. asked wrong
    await refused(ws, "3. metric", "stats-history", {"metric": "days"}, "none of minutes, hours")
    await refused(ws, "3. compute", "stats-history", {"compute": "median"}, "none of average")
    await refused(ws, "3. max_points", "stats-history", {"max_points": 10001}, "from 1 to 10000")
    await refused(ws, "3. step", "stats-history", {"step": -1}, "not negative")
    await refused(ws, "3. from", "stats-history", {"from": "some day"}, "is no time")
    await refused(ws, "3. from", "stats-history", {"from": "-3600"}, "before 1970")
    first = await points(ws, yid, "app.orders", **{"from": "0"})
    check("3. from=0: the first record: %s" % first, len(first) >= 1)
    check("3. a yuno that is not there: no points", await points(ws, "nobody`x", "") == [])

    #   5. watched each second, before it is disabled (4)
    async def readings():       # of the yuno, in all its history: it runs in every one
        return sum(p["values"]["state.yuno_running"]
            for p in await points(ws, yid, "state.yuno_running", metric="hours", compute="sum"))
    await set_period(ws, 5000)
    before = await readings()
    r = await ask(ws, "watch-yuno-stats", {"ids": yid, "period": 1000, "__relays__": ["EV_YUNO_STATS"]})
    check("5. watched each second: %s" % r.get("comment"), r.get("result") == 0)
    await asyncio.sleep(11)
    r = await ask(ws, "watch-yuno-stats", {"ids": yid, "stop": True})
    check("5. no more: %s" % r.get("comment"), r.get("result") == 0)
    await set_period(ws, 1500)
    n = await readings() - before
    check("5. %s readings in 11 seconds, one each 5" % n, 2 <= n <= 4)

    #   4. disabled
    r = await ask(ws, "disable-yuno", {"id": yid}, secs=30)
    check("4. disable-yuno: %s" % r.get("comment"), r.get("result") == 0)
    await set_period(ws, 1000)
    rows = (await ask(ws, "list-stats-history", {"id": yid}))["data"]["metrics"][0]["rows"]
    rows_node = (await ask(ws, "list-stats-history", {"id": "__node__"}))["data"]["metrics"][0]["rows"]
    await asyncio.sleep(2.5)
    await set_period(ws, 1500)
    r = (await ask(ws, "list-stats-history", {"id": yid}))["data"]["metrics"][0]["rows"]
    check("4. a disabled yuno has no more records: %s, %s" % (rows, r), r == rows)
    r = (await ask(ws, "list-stats-history", {"id": "__node__"}))["data"]["metrics"][0]["rows"]
    check("4. the machine goes on: %s, %s" % (rows_node, r), r > rows_node)

    #   6. off
    await set_period(ws, 0)
    await refused(ws, "6. off", "stats-history", {}, "stats_history_period is 0")
    check("6. the store stays", store() != "")

    #   7. a store that does not open
    async def alerts():
        r = await ask(ws, "list-alerts", {})
        return [a.get("why") for a in r.get("data") or [] if "stats_history" in (a.get("why") or "")]
    with open(os.path.join(store(), "__timeranger2__.json")) as f:
        fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        await set_period(ws, 1100)
        await refused(ws, "7. held by another", "stats-history", {}, "did not open")
        r = await ask(ws, "list-yunos", {})
        check("7. the agent goes on", r.get("result") == 0)
        await asyncio.sleep(1.5)    # an alert is said in the next tick
        said = await alerts()
        check("7. the alert: %s" % said, said == ["stats_history_not_open"])
    for i in range(30):
        r = await ask(ws, "list-stats-history", {"id": yid})
        if r.get("result") == 0:
            break
        await asyncio.sleep(0.5)
    check("7. free: the agent opens it by itself: %s" % r.get("comment"), r.get("result") == 0)
    await asyncio.sleep(1.5)
    said = await alerts()
    check("7. the alert is over: %s" % said, said == [])


async def after_restart():
    ws, ack = await sandbox.session()
    r = await ask(ws, "list-stats-history", {})
    check("again: on, with its period: %s" % r.get("comment"), r.get("result") == 0 and r["data"]["period"] == 1100)
    yids = [i for i in r["data"]["ids"] if i != "__node__"]
    check("again: the history of before: %s" % yids, len(yids) == 1)
    last = await points(ws, yids[0], "app.orders", compute="max")
    check("again: %s" % last, any(p["values"] == {"app.orders": 3} for p in last))


asyncio.run(after_restart() if sandbox.AFTER_RESTART else main())
print("%d checks failed" % len(sandbox.failures))
sys.exit(1 if sandbox.failures else 0)
