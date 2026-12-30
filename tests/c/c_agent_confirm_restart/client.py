#
#   A restart of the node that goes back by itself when nobody confirms it
#   (back_to and confirm_within of deactivate-snap, confirm-restart)
#
#   Run by run_test.sh inside the sandbox of c_agent_sandbox, whose client
#   gives the frames and the helpers (sandbox_client.py, a copy of it). The
#   yuno is status_teller, of c_agent_yuno_status. Each version of its
#   configuration makes a release of it, and find-new-yunos registers it. The
#   snap s1 holds the first one, 1.
#
#   1. Refused, with nothing done: confirm_within with no back_to, back_to
#      with no confirm_within or with too much, and a snap that is not there.
#      confirm-restart with nothing that waits.
#   2. A restart to the release 2 that waits: the answer and check-yunos say
#      it. Until its confirmation, another restart, the activation of another
#      snap and the end of s1 are refused, and nothing changes. Confirmed, it
#      stays after its time, and a second confirmation says that nothing waits.
#   3. To the release 3, not confirmed: at its time the node goes back to s1,
#      with the yuno busy. The release 1 runs, s1 is active, check-yunos and
#      list-alerts say it.
#   4. To the release 3 again: the alert is over. activate-snap of s1 goes
#      back before the time, with no alert.
#   5. deactivate-snap with no back_to: as always, and nothing of the ones
#      before is said. The node does not go back.
#   6. A restart waits (to the release 4), and the agent is stopped.
#   Then the agent is started again (--after-restart):
#   7. The wait goes on, with time to confirm. Nobody does: it goes back. And
#      a restart to the release 4 waits again when the agent is stopped.
#   Then the agent is started and stopped twice (--starts-again 1, 2), as one
#   that falls again and again: each start gives some time, and says it.
#   Then the agent is started again (--third-start):
#   7b. No more time: the node goes back at once, and not in 10 s. A restart
#      waits 10 minutes, and the agent is stopped. run_test.sh writes that the
#      agent started 10 times in that wait, as it does in a machine with no
#      clock of its own that starts each time at the same hour: the deadline
#      never comes.
#   Then the agent is started again (--too-many-starts):
#   7c. The node goes back at once, with minutes left.
#   8. In a wait the yuno says that its stores need an SDK that s1 has not:
#      at its time the node does not go back, and it is said. The same pid.
#   9. That snap is refused at once then.
#   Then the agent is started again (--after-another-restart):
#   10. The alert of 8 is there yet, until a restart that somebody asks for.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import importlib.util
import json
import os
import sys
import time

spec = importlib.util.spec_from_file_location(
    "sandbox_client", os.path.join(os.path.dirname(os.path.realpath(__file__)), "sandbox_client.py"))
sandbox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sandbox)
check, ask, alive = sandbox.check, sandbox.ask, sandbox.alive

YID = ""
WHY = "restart_not_confirmed"
STARTS_AGAIN = "the agent started again and again with nobody to confirm it"


def config(n):
    return base64.b64encode(json.dumps({
        "__version__": "%d" % n, "__description__": "sandbox", "global": {"n": n}
    }).encode()).decode()


async def confirm_state(ws):
    """The restart to confirm, and the row of the yuno, in check-yunos"""
    row, data = await sandbox.check_yunos(ws, YID, {})
    return data.get("restart_confirm"), row


async def running(ws, what, n, old_pid, secs=20):
    """The yuno runs with its configuration `n`, in another process"""
    end = time.monotonic() + secs
    row = {}
    while time.monotonic() < end:
        r = await ask(ws, "list-yunos", {"id": YID})
        row = (r.get("data") or [{}])[0]
        if row.get("yuno_running") and row.get("yuno_pid") not in (0, old_pid) \
                and row.get("yuno_release", "").endswith("-%d" % n):
            check("%s: the release %s runs" % (what, row["yuno_release"]), True)
            return row["yuno_pid"]
        await asyncio.sleep(0.05)
    check("%s: the release %d runs: %s, pid %s (before %s)" % (
        what, n, row.get("yuno_release"), row.get("yuno_pid"), old_pid), False)
    return row.get("yuno_pid")


async def new_release(ws, n):
    for cmd, kw in (
        ("create-config", {"id": "status_teller.x", "content64": config(n)}),
        ("find-new-yunos", {"create": True}),
    ):
        r = await ask(ws, cmd, kw)
        check("release %d: %s: %s" % (n, cmd, r.get("comment")), r.get("result") == 0)


async def restart_to_confirm(ws, what, within):
    r = await ask(ws, "deactivate-snap", {"back_to": "s1", "confirm_within": within, "ignore_busy": True})
    data = r.get("data") or {}
    check("%s: deactivate-snap: %s" % (what, r.get("comment")),
        r.get("result") == 0 and "confirm-restart in %d s" % within in r.get("comment", ""))
    check("%s: its answer: %s" % (what, data),
        data.get("state") == "waiting" and data.get("back_to") == "s1" and data.get("confirm_within") == within
        and data.get("asked_by") == "yuneta" and data.get("ended_at") == 0
        and abs(data.get("asked_at", 0) - time.time()) < 5
        and data.get("confirm_by") == data.get("asked_at") + within)


async def refused(ws, what, cmd, kw, text, result=-1):
    before = await confirm_state(ws)
    r = await ask(ws, cmd, kw)
    check("%s: refused: %s" % (what, r.get("comment")),
        r.get("result") == result and text in (r.get("comment") or ""))
    after = await confirm_state(ws)
    check("%s: nothing changed" % what,
        after[0] == before[0] and after[1].get("pid") == before[1].get("pid") and alive(after[1].get("pid", 0)))
    return r


async def state_when(ws, what, state, secs):
    end = time.monotonic() + secs
    while True:
        said, row = await confirm_state(ws)
        if (said or {}).get("state") == state or time.monotonic() > end:
            check("%s: %s" % (what, said), (said or {}).get("state") == state)
            return said or {}
        await asyncio.sleep(0.1)


async def snaps(ws):
    r = await ask(ws, "snaps", {})
    return {x.get("name"): x.get("active") for x in r.get("data") or []}


async def alert(ws, what, expected):
    """The detail of the alert of the node, "" when it has none"""
    end = time.monotonic() + 3
    while True:
        r = await ask(ws, "list-alerts", {})
        said = [x.get("detail") for x in r.get("data") or [] if x.get("why") == WHY]
        if (len(said) == 1 and expected and expected in said[0]) or (not said and not expected):
            check("%s: the alert: %s" % (what, said), True)
            return
        if time.monotonic() > end:
            check("%s: the alert: %s, expected %r" % (what, said, expected), False)
            return
        await asyncio.sleep(0.1)


async def tell(ws, command):
    r = await ask(ws, "command-yuno id=%s service=status_teller command=%s" % (YID, command), {})
    check("%s: %s" % (command, r.get("comment")), r.get("result") == 0)


async def goes_back(ws, what, pid, secs):
    said = await state_when(ws, what, "went back", secs)
    check("%s: at its time, and why: %s" % (what, said),
        said.get("why") == "not confirmed in time" and 0 <= said["ended_at"] - said["confirm_by"] <= 2)
    pid = await running(ws, what, 1, pid)
    check("%s: s1 is active" % what, (await snaps(ws)).get("s1") is True)
    await alert(ws, what, "the node went back to the snap 's1'")
    return pid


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
    row = await sandbox.run_and_wait(ws, YID)
    check("the yuno runs", row is not None)
    if row is None:
        return
    pid = row["yuno_pid"]
    for name in ("s1", "s2"):
        r = await ask(ws, "shoot-snap", {"name": name})
        check("shoot-snap %s: %s" % (name, r.get("comment")), r.get("result") == 0)
    await new_release(ws, 2)

    #   1. refused
    said, row = await confirm_state(ws)
    check("1. no restart to confirm: %s" % said, said == {})
    await refused(ws, "1. no back_to", "deactivate-snap", {"confirm_within": 10}, "confirm_within needs back_to")
    await refused(ws, "1. no confirm_within", "deactivate-snap", {"back_to": "s1"}, "back_to needs confirm_within")
    await refused(ws, "1. too much time", "deactivate-snap", {"back_to": "s1", "confirm_within": 86401},
        "from 1 to 86400")
    await refused(ws, "1. a snap that is not there", "deactivate-snap", {"back_to": "nosuch", "confirm_within": 10},
        "snap not found: 'nosuch'")
    await refused(ws, "1. confirm-restart", "confirm-restart", {}, "no restart waits for its confirmation")

    #   2. confirmed
    start = time.monotonic()
    await restart_to_confirm(ws, "2.", 8)
    pid = await running(ws, "2.", 2, pid)
    said, row = await confirm_state(ws)
    check("2. it waits: %s" % said, said.get("state") == "waiting")
    text = "waits for its confirmation"
    await refused(ws, "2. another restart", "deactivate-snap", {}, text)
    await refused(ws, "2. another restart to confirm", "deactivate-snap", {"back_to": "s2", "confirm_within": 5}, text)
    await refused(ws, "2. another snap", "activate-snap", {"name": "s2"}, text)
    await refused(ws, "2. the end of s1", "remove-snap", {"name": "s1"}, text)
    r = await ask(ws, "confirm-restart", {})
    check("2. confirm-restart: %s, %s" % (r.get("comment"), r.get("data")),
        r.get("result") == 0 and (r.get("data") or {}).get("state") == "confirmed"
        and abs(r["data"]["ended_at"] - time.time()) < 5)
    r = await refused(ws, "2. confirmed two times", "confirm-restart", {}, "the last one: confirmed")
    check("2. and its data says it: %s" % r.get("data"), (r.get("data") or {}).get("state") == "confirmed")
    await asyncio.sleep(max(0, start + 9.5 - time.monotonic()))
    said, row = await confirm_state(ws)
    check("2. after its time it stays: %s" % said, said.get("state") == "confirmed" and row.get("pid") == pid)
    await alert(ws, "2.", "")

    #   3. not confirmed
    await new_release(ws, 3)
    await restart_to_confirm(ws, "3.", 6)
    pid = await running(ws, "3.", 3, pid)
    await tell(ws, "tell-busy is_busy=1 why=job detail='a long one'")
    pid = await goes_back(ws, "3. not confirmed", pid, 8)

    #   4. back by hand
    await restart_to_confirm(ws, "4.", 60)
    pid = await running(ws, "4.", 3, pid)
    await alert(ws, "4. it is over", "")
    r = await ask(ws, "activate-snap", {"name": "s1"})
    check("4. activate-snap of s1: %s" % r.get("comment"), r.get("result") == 0)
    pid = await running(ws, "4. back by hand", 1, pid)
    said, row = await confirm_state(ws)
    check("4. it says how: %s" % said, said.get("state") == "went back" and said.get("why") == "activate-snap")
    await alert(ws, "4. back by hand", "")

    #   5. as always
    r = await ask(ws, "deactivate-snap", {})
    check("5. deactivate-snap: %s" % r.get("comment"),
        r.get("result") == 0 and "confirm" not in r.get("comment", "") and not r.get("data"))
    pid = await running(ws, "5.", 3, pid)
    said, row = await confirm_state(ws)
    check("5. nothing to confirm: %s" % said, said == {})

    #   6. it waits when the agent ends
    await new_release(ws, 4)
    await restart_to_confirm(ws, "6.", 10)
    await running(ws, "6.", 4, pid)
    await ws.close()


async def after_restart():
    global YID
    ws, ack = await sandbox.session()
    check("after the restart of the agent: a session", ack.get("result") == 0)
    r = await ask(ws, "list-yunos", {"yuno_role": "status_teller"})
    YID = r["data"][0]["id"]

    #   7. the wait goes on
    said, row = await confirm_state(ws)
    left = said.get("confirm_by", 0) - time.time()
    check("7. it waits yet, and there is time: %.1f s, %s" % (left, said),
        said.get("state") == "waiting" and 6 < left <= 10)
    pid = await running(ws, "7. the yuno that lived", 4, 0)
    pid = await goes_back(ws, "7. not confirmed", pid, 12)
    await restart_to_confirm(ws, "7. to the release 4 again", 10)
    await running(ws, "7. to the release 4 again", 4, pid)
    await ws.close()


async def starts_again(times):
    await find_yuno("start %d" % times)
    ws, ack = await sandbox.session()
    said, row = await confirm_state(ws)
    left = said.get("confirm_by", 0) - time.time()
    check("7b. start %d: it waits yet, with more time: %.1f s, %s" % (times, left, said),
        said.get("state") == "waiting" and said.get("extended") == times and 6 < left <= 10)
    await asyncio.sleep(2)      # the next start has less than the 10 s left
    await ws.close()


async def find_yuno(what):
    global YID
    ws, ack = await sandbox.session()
    check("%s: a session" % what, ack.get("result") == 0)
    r = await ask(ws, "list-yunos", {"yuno_role": "status_teller"})
    YID = r["data"][0]["id"]
    await ws.close()


async def third_start():
    #   7b. no more time
    await find_yuno("7b. the third start")
    ws, ack = await sandbox.session()
    said = await state_when(ws, "7b. it goes back at once", "went back", 8)
    check("7b. before the time of one more wait, and why: %s" % said, said.get("extended") == 2
        and said.get("why") == STARTS_AGAIN and said["ended_at"] - said["confirm_by"] < 10)
    pid = await running(ws, "7b.", 1, 0)
    check("7b. s1 is active", (await snaps(ws)).get("s1") is True)
    await alert(ws, "7b.", STARTS_AGAIN + ": the node went back to the snap 's1'")
    await restart_to_confirm(ws, "7b. to the release 4 again", 600)
    await running(ws, "7b. to the release 4 again", 4, pid)
    await ws.close()


async def too_many_starts():
    #   7c. no more time, whatever the clock says
    await find_yuno("7c. too many starts")
    ws, ack = await sandbox.session()
    said = await state_when(ws, "7c. it goes back at once", "went back", 8)
    check("7c. with time left, and why: %s" % said, said.get("starts") == 10 and said.get("extended") == 0
        and said.get("why") == STARTS_AGAIN and said["confirm_by"] - said["ended_at"] > 500)
    pid = await running(ws, "7c.", 1, 0)
    await alert(ws, "7c.", STARTS_AGAIN + ": the node went back to the snap 's1'")

    #   8. it cannot go back
    await restart_to_confirm(ws, "8.", 6)
    pid = await running(ws, "8.", 4, pid)
    await alert(ws, "8. it is over", "")
    await tell(ws, "tell-min-sdk sdk=99.0.0")
    said = await state_when(ws, "8. it does not go back", "cannot go back", 8)
    check("8. why: %s" % said.get("why"), "too old for their stores" in said.get("why", ""))
    await asyncio.sleep(1)
    said, row = await confirm_state(ws)
    check("8. the same process, and s1 is not active", row.get("pid") == pid and alive(pid)
        and (await snaps(ws)).get("s1") is False)
    await alert(ws, "8.", "cannot go back to the snap 's1': the snap has 1 yuno(s)")

    #   9. refused at once
    r = await refused(ws, "9. a snap too old", "deactivate-snap", {"back_to": "s1", "confirm_within": 5},
        "too old for their stores")
    check("9. the yuno and its SDK: %s" % r.get("data"),
        len(r.get("data") or []) == 1 and r["data"][0].get("min_sdk_version") == "99.0.0"
        and "ignore_min_sdk" not in r.get("comment"))
    await ws.close()


async def after_another_restart():
    ws, ack = await sandbox.session()
    check("after another restart of the agent: a session", ack.get("result") == 0)

    #   10. the alert of case 8 is there yet
    await alert(ws, "10. after a restart of the agent", "cannot go back to the snap 's1': the snap has 1 yuno(s)")
    said, row = await confirm_state(ws)
    check("10. how it ended: %s" % said, said.get("state") == "cannot go back")
    r = await ask(ws, "deactivate-snap", {})
    check("10. deactivate-snap: %s" % r.get("comment"), r.get("result") == 0)
    await alert(ws, "10. over with a restart that somebody asks for", "")
    await ws.close()


if sys.argv[1:2] == ["--after-another-restart"]:
    asyncio.run(after_another_restart())
elif sys.argv[1:2] == ["--starts-again"]:
    asyncio.run(starts_again(int(sys.argv[2])))
elif sys.argv[1:2] == ["--third-start"]:
    asyncio.run(third_start())
elif sys.argv[1:2] == ["--too-many-starts"]:
    asyncio.run(too_many_starts())
else:
    asyncio.run(after_restart() if sandbox.AFTER_RESTART else main())
if sandbox.failures:
    print("%d check(s) failed" % len(sandbox.failures))
    sys.exit(1)
sys.exit(0)
