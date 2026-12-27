#
#   The commands that a scenario of a load test uses, on the real agent in
#   a sandbox (run by run_test.sh). The agent runs a logcenter of the realm
#   w.prod.test (owner t), as a yuno of a test.
#
#   1. watch-yuno-stats node=1: besides the readings of the yuno, one of
#      the machine (kind node: cpus, cpu_percent from the second one,
#      memory, disks, the filesystem of the store) and one of the process
#      of the yuno (kind proc: its pid, its CPU, its bytes) every period. A
#      watch without node=1 gets neither. Another watch that joins between
#      two periods gets the last readings, and moves no rate of the others.
#   2. crash-yuno: refused with no id, a signal that is not SEGV/KILL/ABRT
#      and a yuno that is not there; with SEGV the yuno's process ends and
#      its watcher launches it again (a new pid).
#   3. check-store: a topic of the store (one of the agent's own treedb)
#      is checked by tr2check in a job; check-store-status says running,
#      then done with the result of tr2check. Refused: a path that is not
#      there, one level only, a directory that is no topic, a bad option, a
#      job name that is no number. With store_key the tool gets the files
#      of keys of that store: refused with a name that has no keys, and
#      with one that is a path.
#   4. delete-store: refused one level only, "..", a symbolic link on the
#      way, a reserved directory (certs/...), one whose realm is not at its
#      place (other/x/<realm>: no owner), a store of the realm
#      while its yuno runs, and one with a file open; deleted once the yuno
#      is stopped and the file closed (renamed at once, removed in the
#      background); a path not there is nothing to delete; a queue named
#      <role>^<name>-0 is the yuno's.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import glob
import json
import os
import sys
import time

import websockets

URL = "ws://127.0.0.1:1991"
YUNO_BINARY = sys.argv[1]
STORE = "/yuneta/store"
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


async def ask(ws, cmd, kw_cmd, secs=10):
    await ws.send(command(cmd, kw_cmd))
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
    got = await answers(ws, 10, lambda g: g[-1].get("event") == "EV_IDENTITY_CARD_ACK")
    ack = got[-1]["kw"] if got else {}
    return ws, ack


def alive(pid):
    try:
        with open("/proc/%d/stat" % pid) as f:
            return f.read().split(") ")[1].split()[0] != "Z"
    except OSError:
        return False


def reason(r):
    return (r.get("data") or {}).get("reason", "") if isinstance(r.get("data"), dict) else ""


async def yuno_row(ws, yid):
    r = await ask(ws, "list-yunos", {"id": yid})
    rows = r.get("data") or []
    return rows[0] if rows else {}


async def running_with_new_pid(ws, yid, old_pid, secs):
    for i in range(secs * 10):
        row = await yuno_row(ws, yid)
        if row.get("yuno_running") and row.get("yuno_pid") not in (0, old_pid):
            return row
        await asyncio.sleep(0.1)
    return None


def readings_of(got):
    """The readings of EV_YUNO_STATS frames: their data"""
    out = []
    for iev in got:
        if iev.get("event") == "EV_YUNO_STATS":
            out.append((iev.get("kw") or {}).get("data") or {})
    return out


#
#   1. Node and process readings
#
async def node_readings(ws, yid, pid):
    w, _ = await session()
    p, _ = await session()
    r = await ask(w, "watch-yuno-stats",
        {"ids": yid, "period": 1000, "node": True, "__relays__": ["EV_YUNO_STATS"]})
    check("watch-yuno-stats node=1: %s" % r.get("comment"),
        r.get("result") == 0 and (r.get("data") or {}).get("node") is True)
    r = await ask(p, "watch-yuno-stats", {"ids": yid, "period": 1000, "__relays__": ["EV_YUNO_STATS"]})
    check("watch-yuno-stats without node: %s" % r.get("comment"),
        r.get("result") == 0 and (r.get("data") or {}).get("node") is False)

    got_w, got_p = await asyncio.gather(answers(w, 4.5), answers(p, 4.5))
    rw = readings_of(got_w)
    rp = readings_of(got_p)

    nodes = [x.get("data") or {} for x in rw if x.get("kind") == "node"]
    procs = [x for x in rw if x.get("kind") == "proc"]
    check("node readings come each period (%d)" % len(nodes), len(nodes) >= 3)
    if nodes:
        first, last = nodes[0], nodes[-1]
        check("node: cpus %s" % first.get("cpus"), (first.get("cpus") or 0) > 0)
        check("node: the first one has no cpu_percent", first.get("cpu_percent") is None)
        check("node: a later one has cpu_percent %s" % last.get("cpu_percent"),
            isinstance(last.get("cpu_percent"), (int, float)))
        check("node: memory %s MB" % last.get("mem_total_mb"), (last.get("mem_total_mb") or 0) > 0)
        check("node: disks", isinstance(last.get("disks"), dict))
        store = last.get("store") or {}
        check("node: the filesystem of the store %s" % store.get("path"), store.get("path") == STORE)
    check("proc readings of the yuno (%d)" % len(procs), len(procs) >= 3)
    if procs:
        first = procs[0].get("data") or {}
        last = procs[-1].get("data") or {}
        check("proc: of yuno %s, pid %s" % (procs[0].get("yuno_id"), first.get("pid")),
            procs[0].get("yuno_id") == yid and first.get("pid") == pid)
        check("proc: the first one has no cpu_percent", first.get("cpu_percent") is None)
        check("proc: a later one has cpu_percent %s" % last.get("cpu_percent"),
            isinstance(last.get("cpu_percent"), (int, float)))
        check("proc: rss_kb %s" % last.get("rss_kb"), (last.get("rss_kb") or 0) > 0)
        check("proc: write_bytes %s" % last.get("write_bytes"), isinstance(last.get("write_bytes"), int))
    check("the readings of the yuno still come", any(x.get("kind") == "state" for x in rw))
    check("a watch without node=1 gets no node or proc reading",
        rp and not any(x.get("kind") in ("node", "proc") for x in rp))

    #   A watch that joins (or is renewed) gets the last figures at once:
    #   the agent takes no sample for it, so the next rate of `w` is still
    #   measured over its whole period (up to 7.34.57: from that sample)
    same = 0
    for i in range(3):
        got = await answers(w, 3, lambda g: readings_of(g[-1:]) and readings_of(g[-1:])[0].get("kind") == "proc")
        last = {x.get("kind"): x.get("data") for x in readings_of(got)}
        await asyncio.sleep(0.6)
        await p.send(command("watch-yuno-stats",
            {"ids": yid, "period": 1000, "node": True, "__relays__": ["EV_YUNO_STATS"]}))
        got = await answers(p, 3, lambda g: readings_of(g[-1:]) and readings_of(g[-1:])[0].get("kind") == "proc")
        joined = {x.get("kind"): x.get("data") for x in readings_of(got)}
        if last.get("proc") and all(joined.get(k) == last.get(k) for k in ("node", "proc")):
            same += 1
        else:
            print("      last   %s\n      joined %s" % (last, joined))
        await ask(p, "watch-yuno-stats", {"stop": 1})
    check("a watch that joins gets the last readings of the period (%d of 3)" % same, same == 3)

    for x in (w, p):
        await ask(x, "watch-yuno-stats", {"stop": 1})
        await x.close()


#
#   2. crash-yuno
#
async def crash(ws, yid, row):
    r = await ask(ws, "crash-yuno", {})
    check("crash-yuno with no id: refused (%s)" % reason(r), r.get("result") == -1 and reason(r) == "no-id")
    r = await ask(ws, "crash-yuno", {"id": yid, "signal": "TERM"})
    check("crash-yuno signal=TERM: refused (%s)" % reason(r),
        r.get("result") == -1 and reason(r) == "bad-signal")
    r = await ask(ws, "crash-yuno", {"id": "nope"})
    check("crash-yuno of a yuno not there: refused (%s)" % reason(r),
        r.get("result") == -1 and reason(r) == "not-found")

    old_pid = row.get("yuno_pid") or 0
    r = await ask(ws, "crash-yuno", {"id": yid, "signal": "SEGV"})
    check("crash-yuno SEGV: %s" % r.get("comment"),
        r.get("result") == 0 and (r.get("data") or {}).get("watcher") is True)
    for i in range(100):
        if not alive(old_pid):
            break
        await asyncio.sleep(0.1)
    check("the process of the yuno ended", not alive(old_pid))
    new_row = await running_with_new_pid(ws, yid, old_pid, 30)
    check("its watcher launched it again: pid %s" % (new_row or {}).get("yuno_pid"), new_row is not None)
    return new_row


#
#   3. check-store
#
async def check_store(ws):
    r = await ask(ws, "check-store", {"path": "nothing/here"})
    check("check-store of a path not there: refused (%s)" % reason(r),
        r.get("result") == -1 and reason(r) == "not-found")
    r = await ask(ws, "check-store", {"path": "certs"})
    check("check-store one level only: refused (%s)" % reason(r),
        r.get("result") == -1 and reason(r) == "bad-path")

    topics = sorted(glob.glob(STORE + "/agent/*/authzs/users"))
    check("a topic of the agent's own treedb to check", bool(topics))
    if not topics:
        return
    topic = topics[0]
    rel = topic[len(STORE) + 1:]
    r = await ask(ws, "check-store", {"path": os.path.dirname(rel)})
    check("check-store of a directory that is no topic: refused (%s)" % reason(r),
        r.get("result") == -1 and reason(r) == "not-a-topic")
    r = await ask(ws, "check-store", {"path": rel, "seq_scope": "nope"})
    check("check-store seq_scope=nope: refused (%s)" % reason(r),
        r.get("result") == -1 and reason(r) == "bad-option")

    r = await ask(ws, "check-store", {"path": rel, "store_key": "not_there"})
    check("check-store with keys that are not there: refused (%s)" % reason(r),
        r.get("result") == -1 and reason(r) == "no-keys")
    r = await ask(ws, "check-store", {"path": rel, "store_key": "../x"})
    check("check-store with keys that are a path: refused (%s)" % reason(r),
        r.get("result") == -1 and reason(r) == "bad-option")
    for kw in ({"name": "ckstore"}, {"name": "ckstore", "group": "g1"}):
        r = await ask(ws, "create-store-key", kw)
        check("create-store-key %s: %s" % (kw, r.get("comment")), r.get("result") == 0)

    for absolute in (False, True):
        kw = {"path": topic if absolute else rel, "list_max": 1}
        if absolute:
            kw["store_key"] = "ckstore"
        r = await ask(ws, "check-store", kw)
        data = r.get("data") or {}
        job = data.get("job", "")
        check("check-store (%s path): %s" % ("an absolute" if absolute else "a relative", r.get("comment")),
            r.get("result") == 0 and job.isdigit() and data.get("path") == topic)
        state = {}
        for i in range(200):    # up to 20 s
            s = await ask(ws, "check-store-status", {"job": job} if absolute else {})
            state = s.get("data") or {}
            if state.get("state") != "running":
                break
            await asyncio.sleep(0.1)
        result = (state.get("result") or {})
        check("check-store-status: %s, tr2check said %s of %s records" % (
                state.get("state"), result.get("result"), result.get("records")),
            state.get("state") == "done" and result.get("result") in ("PASS", "FAIL") and
            (result.get("records") or 0) > 0)
        check("its options say the keys: %s" % (state.get("options") or {}).get("store_key"),
            (state.get("options") or {}).get("store_key") == kw.get("store_key", ""))

    r = await ask(ws, "check-store-status", {"job": "../x"})
    check("check-store-status of a job that is no number: refused (%s)" % reason(r),
        r.get("result") == -1 and reason(r) == "bad-job")
    r = await ask(ws, "check-store-status", {"job": "123"})
    check("check-store-status of a job not there: refused (%s)" % reason(r),
        r.get("result") == -1 and reason(r) == "not-found")


#
#   4. delete-store
#
async def delete_store(ws, yid, row):
    realm_store = STORE + "/testdb/t/w.prod.test"
    queue = STORE + "/queues/q1/logcenter^x-0"
    for d in (realm_store + "/tracks/raw_tracks", queue, STORE + "/certs/private",
            STORE + "/other/x/w.prod.test", STORE + "/certs/t/w.prod.test"):
        os.makedirs(d, exist_ok=True)
    for d in (realm_store + "/tracks/raw_tracks", queue):
        with open(d + "/data.bin", "wb") as f:
            f.write(b"x" * 4096)
    if not os.path.islink(STORE + "/testdb/t/link"):
        os.symlink(STORE + "/certs", STORE + "/testdb/t/link")

    for path, why in (
        ("testdb", "bad-path"),
        ("testdb/../certs", "bad-path"),
        ("testdb/t/link/private", "bad-path"),
        ("certs/private", "reserved"),
        ("certs/t/w.prod.test", "reserved"),
        ("other/x/w.prod.test", "no-owner"),
        ("testdb/t/w.prod.test", "owner-running"),
    ):
        r = await ask(ws, "delete-store", {"path": path})
        check("delete-store %s: refused (%s)" % (path, reason(r)),
            r.get("result") == -1 and reason(r) == why)
    check("certs/private is still there", os.path.isdir(STORE + "/certs/private"))

    #   The yuno stopped, and its watcher gone
    pid = row.get("yuno_pid") or 0
    watcher = row.get("watcher_pid") or 0
    r = await ask(ws, "kill-yuno", {"id": yid}, secs=30)
    check("kill-yuno: %s" % r.get("comment"), r.get("result") == 0)
    for i in range(100):
        now = await yuno_row(ws, yid)
        if not alive(pid) and (watcher <= 1 or not alive(watcher)) and not now.get("yuno_running"):
            break
        await asyncio.sleep(0.1)

    f = open(realm_store + "/tracks/raw_tracks/data.bin", "rb")
    r = await ask(ws, "delete-store", {"path": "testdb/t/w.prod.test"})
    check("delete-store with a file open: refused (%s): %s" % (reason(r), r.get("comment")),
        r.get("result") == -1 and reason(r) == "open-files")
    f.close()

    r = await ask(ws, "delete-store", {"path": "testdb/t/w.prod.test"})
    data = r.get("data") or {}
    check("delete-store of the store of the realm: %s" % r.get("comment"),
        r.get("result") == 0 and data.get("deleted") is True and data.get("owners") == [yid])
    check("the directory is gone at once", not os.path.exists(realm_store))
    trash = data.get("trash", "")
    for i in range(100):
        if trash and not os.path.exists(trash):
            break
        await asyncio.sleep(0.1)
    check("its files are removed in the background", bool(trash) and not os.path.exists(trash))

    r = await ask(ws, "delete-store", {"path": "testdb/t/w.prod.test"})
    check("delete-store of a path not there: nothing to delete",
        r.get("result") == 0 and (r.get("data") or {}).get("deleted") is False)

    r = await ask(ws, "delete-store", {"path": queue})
    check("delete-store of the queue of the yuno (<role>^<name>-0, absolute path): %s" % r.get("comment"),
        r.get("result") == 0 and (r.get("data") or {}).get("deleted") is True)
    check("the queue is gone", not os.path.exists(queue))


async def main():
    ws, ack = await session()
    check("a session of ycommand on 1991", ack.get("result") == 0)

    #   The agent runs its enabled yunos once, some 3 s after it starts
    #   (timerStBoot is 0.1 s in agent.json): the yuno is created after it
    await asyncio.sleep(6)
    with open(YUNO_BINARY, "rb") as f:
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
        ("run-yuno", {"yuno_role": "logcenter"}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check(cmd, r.get("result") == 0)

    row = None
    for i in range(300):    # the yuno is starting: up to 30 s
        r = await ask(ws, "list-yunos", {"yuno_role": "logcenter"})
        rows = r.get("data") or []
        if rows and rows[0].get("yuno_running") and rows[0].get("yuno_pid"):
            row = rows[0]
            break
        await asyncio.sleep(0.1)
    check("logcenter runs, its pid known to the agent", row is not None)
    if row is None:
        return
    yid = row["id"]

    await node_readings(ws, yid, row["yuno_pid"])
    row = await crash(ws, yid, row)
    await check_store(ws)
    if row:
        await delete_store(ws, yid, row)
    await ws.close()


asyncio.run(main())
print("%d failure(s)" % len(failures))
sys.exit(1 if failures else 0)
