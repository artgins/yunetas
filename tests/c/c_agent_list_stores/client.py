#
#   The stores of the node with their copies (list-stores of the agent)
#
#   Run by run_test.sh inside the sandbox of c_agent_sandbox, whose client
#   gives the frames and the helpers (sandbox_client.py, a copy of it). The
#   yuno is status_teller, that opens the stores that it is told to.
#
#   1. The stores of the agent are in the list, with no yuno_id. A yuno that
#      never ran is `unknown`. Once it runs with no store, it has no row.
#   2. A store of a C_TRANGER with copy_directory is `no-copy`, one with no
#      copy_directory too, and one with no C_TRANGER is `cannot`. Each one
#      says why. The one with a journal, for a live replica, says where.
#   3. copy-store: the store is `copied`, with what its manifest says.
#   4. A copy that cannot start: `no-copy`, and the cause.
#   5. The filters. The agent made a copy of its own treedb: it has the
#      `copy_directory` and the `copy_at` in the `global` of its json.
#   6. A yuno of an SDK before 7.41.0, played by this client: `unknown`, and
#      it says why. A store that is not an absolute path is not taken.
#   7. The yuno does not run: its stores stay, and none is open. The copies
#      are read from the disk: with the copy removed, `no-copy`. A store
#      whose directory was removed leaves the list.
#   Then the agent is started again (--after-restart), with the yunos
#   disabled: the list is the same. The yuno runs and opens nothing: its
#   stores are not open, and the last copy is still known. With the yuno
#   deleted, they leave the list.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import importlib.util
import json
import os
import shutil
import sys
import time

spec = importlib.util.spec_from_file_location(
    "sandbox_client", os.path.join(os.path.dirname(os.path.realpath(__file__)), "sandbox_client.py"))
sandbox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sandbox)
check, ask = sandbox.check, sandbox.ask

TELLER = "/yuneta/store/teller/"
COPIES = "/yuneta/copies"
JOURNALS = "/yuneta/store/journals"
OWN = "tranger_treedb_yuneta_agent"
FIELDS = sorted(["state", "yuno_id", "yuno_role", "yuno_name", "path", "why", "why_code", "last_copy_id", "last_copy_t",
    "last_copy_files", "last_copy_bytes", "last_try", "last_try_t", "last_try_cause", "copy_directory", "copy_at",
    "copies_kept", "journal_directory", "encrypted", "running", "open", "database", "gobj", "yuneta_version", "seen_t"])


async def stores(ws, **kw):
    """The answer, and the rows by path. The ones with no path, by their yuno"""
    r = await ask(ws, "list-stores", kw)
    rows = r.get("data") or []
    if r.get("result") != 0 or any(sorted(row) != FIELDS for row in rows):
        check("list-stores %s: each row has all its fields: %s" % (kw, r), False)
    return {row["path"] or row["yuno_name"]: row for row in rows}


async def until(ws, what, ready, **kw):
    """The yuno tells its status in its next tick, one a second"""
    for i in range(50):
        rows = await stores(ws, **kw)
        if ready(rows):
            break
        await asyncio.sleep(0.2)
    check("%s: %s" % (what, {k: (r["state"], r["why"], r["last_try"], r["last_try_cause"], r["open"])
        for k, r in rows.items() if r["yuno_id"]}), ready(rows))
    return rows


async def own_store(ws):
    """The treedb of the agent. Its copy goes 10 seconds after the first start"""
    for i in range(150):
        rows = await stores(ws, yuno_role="yuneta_agent")
        own = [r for r in rows.values() if r["gobj"] == OWN][0]
        if own["state"] == "copied":
            break
        await asyncio.sleep(0.2)
    return own


async def teller(ws, yid, cmd, service="status_teller", **kw):
    r = await ask(ws, "command-yuno id=%s service=%s command=%s %s" % (yid, service, cmd,
        " ".join("%s=%s" % i for i in kw.items())), {})
    return r


async def main():
    ws, ack = await sandbox.session()
    check("a session of ycommand on 1991", ack.get("result") == 0)
    await asyncio.sleep(6)      # the agent runs its enabled yunos once, some 3 s after its start

    #   1.
    rows = await stores(ws)
    mine = [r for r in rows.values() if r["yuno_id"] == "" and r["yuno_role"] == "yuneta_agent"]
    check("1. the stores of the agent: %s" % [r["path"] for r in mine], len(mine) == len(rows) >= 1 and all(
        r["running"] and r["open"] and r["gobj"] and r["yuneta_version"]
        and os.path.isdir(r["path"]) and not r["encrypted"] for r in mine))
    check("1. only its treedb has a copy_directory, the one of its json: %s" % [
        (r["gobj"], r["state"], r["copy_directory"], r["copies_kept"], r["copy_at"]) for r in mine],
        [(r["copy_directory"], r["copies_kept"], r["copy_at"]) for r in mine if r["gobj"] == OWN]
        == [(COPIES, 2, "00:00")] and all(
        r["state"] == "no-copy" and r["copy_directory"] == "" for r in mine if r["gobj"] != OWN))
    with open(sandbox.YUNO_BINARY, "rb") as f:
        content64 = base64.b64encode(f.read()).decode()
    config = {"content64": base64.b64encode(
        b'{"__version__": "1", "__description__": "sandbox", "global": {}}').decode()}
    for cmd, kw in (
        ("create-realm", {"id": "w.prod.test", "realm_owner": "t", "realm_role": "prod",
            "realm_name": "w", "realm_env": "test", "bind_ip": "127.0.0.1"}),
        ("install-binary", {"id": "status_teller", "content64": content64}),
        ("create-config", dict(config, id="status_teller.x")),
        ("create-config", dict(config, id="status_teller.y")),
        ("create-yuno", {"realm_id": "w.prod.test", "yuno_role": "status_teller", "yuno_name": "x"}),
        ("create-yuno", {"realm_id": "w.prod.test", "yuno_role": "status_teller", "yuno_name": "y"}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check("%s: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "list-yunos", {"yuno_role": "status_teller"})
    ids = {y["yuno_name"]: y for y in r["data"]}
    yid = ids["x"]["id"]
    rows = await stores(ws, yuno_role="status_teller")
    check("1. never ran: %s" % rows, sorted(rows) == ["x", "y"] and all(
        r["state"] == "unknown" and "it does when it runs" in r["why"] and r["why_code"] == "not_said" and not r["running"]
        and r["yuneta_version"] == "" for r in rows.values()))
    check("the yuno runs", await sandbox.run_and_wait(ws, yid) is not None)
    await until(ws, "1. it runs with no store: no row", lambda rows: rows == {}, id=yid)

    #   2.
    os.mkdir(JOURNALS)
    for cmd, name, kw in (("open-store", "a", {"store_copies": COPIES, "store_journals": JOURNALS}),
            ("open-store", "b", {}), ("open-bare-store", "c", {})):
        r = await teller(ws, yid, cmd, store_name=name, **kw)
        check("2. %s %s: %s" % (cmd, name, r.get("comment")), r.get("result") == 0)
    rows = await until(ws, "2. three stores", lambda rows: len(rows) == 3, id=yid)
    a, b, c = (rows.get(TELLER + x) or {} for x in "abc")
    check("2. a: %s" % a, a.get("state") == "no-copy" and "nobody asked" in a["why"] and a["why_code"] == "no_time" and a["gobj"] == "a"
        and a["database"] == "a" and a["copy_directory"] == COPIES and a["copies_kept"] == 1 and a["copy_at"] == ""
        and a["journal_directory"] == JOURNALS and os.path.isdir(JOURNALS + "/a")
        and a["running"] and a["open"] and a["last_try"] == "" and a["yuneta_version"]
        and abs(a["seen_t"] - time.time()) < 10)
    check("2. b: %s" % b, b.get("state") == "no-copy" and "no copy_directory" in b["why"] and b["why_code"] == "no_directory"
        and b["journal_directory"] == "")
    check("2. c: %s" % c, c.get("state") == "cannot" and c["gobj"] == "" and "no C_TRANGER" in c["why"] and c["why_code"] == "no_tranger"
        and c["journal_directory"] == "")

    #   3.
    r = await teller(ws, yid, "copy-store", service="a")
    check("3. copy-store: %s" % r.get("comment"), r.get("result") == 0)
    rows = await until(ws, "3. copied", lambda rows: rows[TELLER + "a"]["last_try"] == "ok", id=yid)
    a = rows[TELLER + "a"]
    with open("%s/a/%s/manifest.json" % (COPIES, a["last_copy_id"])) as f:
        manifest = json.load(f)
    check("3. what its manifest says: %s" % a, a["state"] == "copied" and a["why"] == "" and a["why_code"] == ""
        and a["last_copy_t"] == manifest["t"] and a["last_copy_files"] == manifest["files"] > 0
        and a["last_copy_bytes"] == manifest["bytes"] > 0 and abs(a["last_try_t"] - time.time()) < 15)

    #   4.
    r = await teller(ws, yid, "open-store", store_name="d", store_copies="/yuneta/not-there")
    check("4. open-store d: %s" % r.get("comment"), r.get("result") == 0)
    r = await teller(ws, yid, "copy-store", service="d")
    check("4. copy-store is refused: %s" % r.get("comment"), r.get("result") == -1)
    rows = await until(ws, "4. it failed",
        lambda rows: (rows.get(TELLER + "d") or {}).get("last_try") == "failed", id=yid)
    d = rows[TELLER + "d"]
    check("4. and its cause: %s" % d, d["state"] == "no-copy" and "failed" in d["why"]
        and d["why_code"] == "failed" and d["last_try_cause"])

    #   5.
    own = await own_store(ws)
    check("5. the agent copied its own treedb, with no command: %s" % own, own["state"] == "copied"
        and own["last_try"] == "ok" and own["last_copy_files"] > 0 and os.path.isdir(
        "%s/%s/%s/store" % (COPIES, own["database"], own["last_copy_id"])))
    rows = await stores(ws, id=yid, no_copy=1)
    check("5. no_copy: %s" % sorted(rows), sorted(rows) == [TELLER + x for x in "bcd"])
    r = await ask(ws, "list-stores", {})
    check("5. its comment: %s" % r.get("comment"), "%d stores" % (4 + len(mine)) in r["comment"]
        and "%d with no copy" % (3 + len(mine) - 1) in r["comment"] and "1 yunos that do not say" in r["comment"])
    for kw, n in (({"yuno_name": "x"}, 4), ({"realm_id": "w.prod.test"}, 5), ({"realm_id": "other"}, 0),
            ({"yuno_role": "yuneta_agent"}, len(mine)), ({"id": "9999"}, 0)):
        rows = await stores(ws, **kw)
        check("5. %s: %d" % (kw, len(rows)), len(rows) == n)

    #   6.
    y = ids["y"]
    old = json.loads(sandbox.card("status_teller", os.getpid(), yuno_id=y["id"], yuno_name="y",
        yuno_release=y["yuno_release"], realm_id="w.prod.test"))
    old["kw"]["yuneta_version"] = "7.40.0"
    ws_old = await sandbox.connect()
    await ws_old.send(json.dumps(old))
    got = await sandbox.answers(ws_old, 10, lambda g: g[-1].get("event") == "EV_IDENTITY_CARD_ACK")
    check("6. the card of an old yuno is accepted", got and got[-1]["kw"].get("result") == 0)
    rows = await stores(ws, id=y["id"])
    check("6. an old SDK: %s" % rows, list(rows) == ["y"] and rows["y"]["state"] == "unknown"
        and rows["y"]["yuneta_version"] == "7.40.0" and "before 7.41.0" in rows["y"]["why"]
        and rows["y"]["why_code"] == "old_yuno" and rows["y"]["running"])
    status = {"busy": False, "health": "ok", "alerts": [], "min_sdk_version": "", "stores": {
        "not/absolute": {"database": "z"}, TELLER + "b": {"database": 7, "copy_directory": ["x"],
            "journal_directory": "not/absolute"}}}
    status["__md_iev__"] = {"ievent_gate_stack": [sandbox.routing("status_teller")]}
    await ws_old.send(json.dumps({"event": "EV_YUNO_STATUS", "kw": status}))
    rows = await until(ws, "6. what is no path is not taken", lambda rows: list(rows) == [TELLER + "b"], id=y["id"])
    check("6. what has another type is empty: %s" % rows, rows[TELLER + "b"]["database"] == ""
        and rows[TELLER + "b"]["copy_directory"] == "" and rows[TELLER + "b"]["journal_directory"] == ""
        and rows[TELLER + "b"]["state"] == "cannot")
    status["stores"] = {TELLER + "b": {"database": "b", "gobj": "b", "copy_directory": COPIES, "copy_at": "03:00"}}
    await ws_old.send(json.dumps({"event": "EV_YUNO_STATUS", "kw": status}))
    rows = await until(ws, "6. its first copy has a time", lambda rows: rows[TELLER + "b"]["copy_at"], id=y["id"])
    check("6. the time that did not come: %s" % rows, rows[TELLER + "b"]["state"] == "no-copy"
        and rows[TELLER + "b"]["why_code"] == "first_pending" and "did not come" in rows[TELLER + "b"]["why"])
    await ws_old.close()

    #   7.
    for i in ids.values():
        r = await ask(ws, "disable-yuno", {"id": i["id"]}, secs=30)
        check("7. disable-yuno: %s" % r.get("comment"), r.get("result") == 0)
    shutil.rmtree(TELLER + "d")
    rows = await until(ws, "7. it does not run", lambda rows: not any(r["running"] for r in rows.values()), id=yid)
    check("7. its stores, none of them open: %s" % sorted(rows), not any(r["open"] for r in rows.values())
        and TELLER + "a" in rows and TELLER + "c" in rows and TELLER + "d" not in rows)
    a = rows[TELLER + "a"]
    check("7. the copy is still read: %s" % a, a["state"] == "copied" and a["last_copy_id"])
    shutil.rmtree("%s/a/%s" % (COPIES, a["last_copy_id"]))
    a = (await stores(ws, id=yid))[TELLER + "a"]
    check("7. the copy was removed: %s" % a, a["state"] == "no-copy" and a["last_copy_id"] == ""
        and a["last_try"] == "ok")


async def after_restart():
    ws, ack = await sandbox.session()
    r = await ask(ws, "list-yunos", {"yuno_role": "status_teller"})
    yid = [y["id"] for y in r["data"] if y["yuno_name"] == "x"][0]
    rows = await stores(ws, id=yid)
    a = rows.get(TELLER + "a") or {}
    check("again: the stores of before: %s" % rows, TELLER + "c" in rows and a.get("last_try") == "ok"
        and a["journal_directory"] == JOURNALS and a["yuneta_version"] and not a["running"] and not a["open"] and a["seen_t"] > 0)
    await asyncio.sleep(6)
    r = await ask(ws, "enable-yuno", {"id": yid}, secs=30)
    check("again: enable-yuno: %s" % r.get("comment"), r.get("result") == 0)
    check("again: the yuno runs", await sandbox.run_and_wait(ws, yid) is not None)
    rows = await until(ws, "again: it runs, and opened none",
        lambda rows: rows[TELLER + "a"]["running"] and not any(r["open"] for r in rows.values()), id=yid)
    check("again: the last copy is known", rows[TELLER + "a"]["last_try"] == "ok")
    own = await own_store(ws)
    check("again: the copy of the treedb of the agent: %s" % own, own["state"] == "copied"
        and own["copy_directory"] == COPIES)
    r = await ask(ws, "disable-yuno", {"id": yid}, secs=30)
    check("again: disable-yuno: %s" % r.get("comment"), r.get("result") == 0)
    for i in range(50):
        r = await ask(ws, "delete-yuno", {"id": yid, "whole": 1}, secs=30)
        if r.get("result") == 0:
            break
        await asyncio.sleep(0.2)
    check("again: delete-yuno: %s" % r.get("comment"), r.get("result") == 0)
    rows = await stores(ws, id=yid)
    check("again: a yuno that is deleted has no stores: %s" % rows, rows == {})


asyncio.run(after_restart() if sandbox.AFTER_RESTART else main())
print("%d checks failed" % len(sandbox.failures))
sys.exit(1 if sandbox.failures else 0)
