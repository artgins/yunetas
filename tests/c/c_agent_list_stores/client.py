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
#   K. encryption-status, with the keys of the stores: a store encrypted with
#      the keys that the file has now, with older ones (rotate-store-key and
#      no reload-keys), with none (its yuno is stopped), the plain ones and
#      the ones that take no keys, who uses each file of keys, and what is
#      left to do. No secret is saved.
#   6. A yuno of an SDK before 7.41.0, played by this client: `unknown`, and
#      it says why. A store that is not an absolute path is not taken.
#   7. The yuno does not run: its stores stay, and none is open. The copies
#      are read from the disk: with the copy removed, `no-copy`. A store
#      whose directory was removed leaves the list.
#   Then the agent is started again (--after-restart), with the yunos
#   disabled: the list is the same. The yuno runs and opens nothing: its
#   stores are not open, and the last copy is still known.
#   S. The secret that the yuno saves, in encryption-status: in clear, then
#      encrypted once the yuno has persistent_attrs_keys_file, then with other
#      keys in that file (it is not loaded, and it is said), and with its own
#      again. Never the secret.
#   With the yuno deleted, all of it leaves.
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


async def encryption_until(ws, what, ready, **kw):
    """The data of encryption-status, its stores by path. The yuno says its
    stores in its next tick"""
    for i in range(50):
        r = await ask(ws, "encryption-status", kw)
        data = r.get("data") or {}
        by_path = {row["path"] or row["yuno"]: row for row in data.get("stores", [])}
        if r.get("result") == 0 and ready(data, by_path):
            break
        await asyncio.sleep(0.2)
    else:
        check("%s: %s" % (what, r), False)
    check(what, True)
    return data, by_path


async def encryption(ws, yid):
    path = "/yuneta/agent/keys/teller.keys"
    data, by_path = await encryption_until(ws, "K. nothing is encrypted", lambda d, s: len(s) >= 6)
    check("K. no keys: %s" % data["keys"], data["keys"] == [] and data["holders"] == [] and data["held"] == [])
    check("K. nothing to do: %s" % data["to_do"], data["to_do"] == [])
    check("K. no secret is saved: %s %s" % (data["secrets"], data["secrets_not_said"]),
        data["secrets"] == [] and data["secrets_not_said"] == ["status_teller^y"])
    states = {p: (row["state"], row["keys"], row["why"]) for p, row in by_path.items()}
    check("K. its stores: %s" % states, states[TELLER + "a"][:2] == ("plain", "")
        and states[TELLER + "c"][0] == "cannot" and "no C_TRANGER" in states[TELLER + "c"][2]
        and states["status_teller^y"][0] == "unknown"
        and [row["state"] for row in by_path.values() if row["yuno"].startswith("yuneta_agent^")][0] == "plain")
    node = data["node"]
    check("K. the node: %s" % node, node["node_id"] and node["hostname"] and not node["keeps_store_keys"]
        and not node["controlcenter"] and node["wrap_fingerprint"] == "" and node["store_keys_dir"] == "/yuneta/agent/keys")

    r = await ask(ws, "create-store-key", {"name": "teller"})
    check("K. create-store-key: %s" % r.get("comment"), r.get("result") == 0)
    data, by_path = await encryption_until(ws, "K. keys that nobody uses", lambda d, s: len(d["keys"]) == 1)
    check("K. what is left to do: %s" % data["to_do"],
        any("no configuration of this node names the keys teller" in text for text in data["to_do"])
        and any("no safe copy (1): teller." in text and "no holder" in text for text in data["to_do"]))

    r = await teller(ws, yid, "open-store", store_name="k", store_keys=path)
    check("K. open-store k: %s" % r.get("comment"), r.get("result") == 0)
    data, by_path = await encryption_until(ws, "K. an encrypted store with the keys of now",
        lambda d, s: s.get(TELLER + "k", {}).get("keys") == "current")
    k, key = by_path[TELLER + "k"], data["keys"][0]
    check("K. the store: %s" % k, k["state"] == "encrypted" and k["yuno"] == "status_teller^x" and k["yuno_id"] == yid
        and k["keys_file"] == path and k["why"] == "" and k["running"])
    check("K. the keys: %s" % key, key["name"] == "teller" and key["used_by"] == ["status_teller^x"]
        and key["current"] == 1 and key["versions"] == 1 and len(key["fingerprint"]) == 32
        and not key["safe"] and key["not_safe"] == 1 and key["groups"] == 0 and key["copies"] == []
        and abs(key["changed_t"] - time.time()) < 60 and key["created_t"] <= key["changed_t"])
    check("K. somebody uses them: %s" % data["to_do"], not any("no configuration" in text for text in data["to_do"]))
    rows = await stores(ws, id=yid)
    check("K. list-stores has the columns of always, and says it: %s" % rows[TELLER + "k"], rows[TELLER + "k"]["encrypted"])

    r = await ask(ws, "rotate-store-key", {"name": "teller"})
    check("K. rotate-store-key: %s" % r.get("comment"), r.get("result") == 0)
    data, by_path = await encryption_until(ws, "K. with other keys than its file",
        lambda d, s: s[TELLER + "k"]["keys"] == "changed")
    check("K. it says so: %s" % data["to_do"], any("reload-keys" in text and TELLER + "k" in text for text in data["to_do"])
        and data["keys"][0]["versions"] == 2)
    r = await teller(ws, yid, "reload-keys", service="k")
    check("K. reload-keys: %s" % r.get("comment"), r.get("result") == 0)
    data, by_path = await encryption_until(ws, "K. and with the keys of now again",
        lambda d, s: s[TELLER + "k"]["keys"] == "current")
    check("K. nothing of reload-keys is left: %s" % data["to_do"], not any("reload-keys" in t for t in data["to_do"]))
    r = await ask(ws, "list-store-keys", {})
    row = (r.get("data") or [{}])[0]
    check("K. list-store-keys: %s" % row, row.get("used_by") == ["status_teller^x"] and row.get("safe") is False
        and row.get("copies") == [] and row.get("changed_t", 0) >= row.get("created_t", 0) > 0)
    r = await ask(ws, "confirm-store-key-copy", {"name": "teller", "where": "usb-1"})
    check("K. confirm-store-key-copy: %s" % r.get("comment"), r.get("result") == 0)
    data, by_path = await encryption_until(ws, "K. with a copy made by hand", lambda d, s: d["keys"][0]["safe"])
    #   An agent with no OpenSSL has no holder: it says to make the copies by hand, always
    to_do = [text for text in data["to_do"] if not text.startswith("this agent has no OpenSSL: it sends no copy")]
    check("K. nothing to do: %s %s" % (data["keys"], data["to_do"]), to_do == []
        and [(c["where"], c["by_hand"], c["current"]) for c in data["keys"][0]["copies"]] == [("usb-1", True, True)])

    #   Keys out of the directory of the keys: nobody makes a copy of them
    shutil.copy(path, "/yuneta/agent/away.keys")
    r = await teller(ws, yid, "open-store", store_name="o", store_keys="/yuneta/agent/away.keys")
    check("K. open-store o: %s" % r.get("comment"), r.get("result") == 0)
    data, by_path = await encryption_until(ws, "K. a store with keys of another directory",
        lambda d, s: s.get(TELLER + "o", {}).get("keys") == "current")
    check("K. it says so: %s" % data["to_do"],
        any("/yuneta/agent/away.keys" in text and "status_teller^x" in text for text in data["to_do"]))
    r = await ask(ws, "encryption-status", {"name": "../x"})
    check("K. a bad name: %s" % r.get("comment"), r.get("result") == -1)


async def restart(ws, yid, what):
    r = await ask(ws, "list-yunos", {"id": yid})
    await sandbox.kill_and_wait(ws, yid, r["data"][0])
    check("S. %s: and runs" % what, await sandbox.run_and_wait(ws, yid) is not None)


async def secrets(ws, yid):
    path, word = "/yuneta/agent/keys/words.keys", "xyzzy-plugh"

    async def state_is(what, state, keys_file):
        data, by_path = await encryption_until(ws, "S. %s: %s" % (what, state),
            lambda d, s: [row["state"] for row in d["secrets"]] == [state])
        row = data["secrets"][0]
        check("S. %s: %s" % (what, row), row == {"yuno": "status_teller^x", "yuno_id": yid, "service": "status_teller",
            "attribute": "secret_word", "state": state, "keys_file": keys_file, "running": True})
        check("S. %s: never the secret" % what, word not in json.dumps(data))
        return data

    r = await teller(ws, yid, "save-secret", word=word)
    check("S. save-secret: %s" % r.get("comment"), r.get("result") == 0)
    data = await state_is("with no file of keys", "plain", "")
    check("S. nothing to do with it: %s" % data["to_do"], not any("secret" in t for t in data["to_do"]))
    r = await ask(ws, "encryption-status", {})
    check("S. the comment: %s" % r["comment"], "0 saved secrets encrypted, 0 of them locked, 1 in clear" in r["comment"])

    config = {"__version__": "1", "__description__": "sandbox", "global": {}, "yuno": {"persistent_attrs_keys_file": path}}
    r = await ask(ws, "update-config", {"id": "status_teller.x",
        "content64": base64.b64encode(json.dumps(config).encode()).decode()})
    check("S. update-config: %s" % r.get("comment"), r.get("result") == 0)
    data = (await ask(ws, "encryption-status", {}))["data"]
    check("S. keys that are not made yet: %s" % data["to_do"],
        any("the keys words are not here" in t and "status_teller^x" in t for t in data["to_do"]))
    r = await ask(ws, "create-store-key", {"name": "words"})
    check("S. create-store-key: %s" % r.get("comment"), r.get("result") == 0)
    await restart(ws, yid, "with a file of keys")
    data = await state_is("with a file of keys", "encrypted", path)
    check("S. who uses the keys: %s" % data["keys"],
        [k["used_by"] for k in data["keys"] if k["name"] == "words"] == [["status_teller^x"]])
    check("S. nothing to do: %s" % data["to_do"], not any("secret_word" in t or "not here" in t for t in data["to_do"]))
    r = await teller(ws, yid, "save-secret")
    check("S. it was loaded: %s" % r.get("comment"), word in r["comment"])

    shutil.copy(path, "/yuneta/agent/words.away")
    shutil.copy("/yuneta/agent/keys/teller.keys", path)
    await restart(ws, yid, "with other keys")
    data = await state_is("with other keys", "locked", path)
    check("S. it is said: %s" % data["to_do"], any("status_teller^x has the secret secret_word" in t and path in t for t in data["to_do"]))
    r = await teller(ws, yid, "save-secret")
    check("S. it was not loaded: %s" % r.get("comment"), "it had ''" in r["comment"])

    shutil.copy("/yuneta/agent/words.away", path)
    await restart(ws, yid, "with its keys again")
    await state_is("with its keys again", "encrypted", path)
    r = await teller(ws, yid, "save-secret")
    check("S. it is loaded again: %s" % r.get("comment"), word in r["comment"])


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

    await encryption(ws, yid)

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
    data, by_path = await encryption_until(ws, "K. the encrypted store of a yuno that does not run",
        lambda d, s: s[TELLER + "k"]["keys"] == "not said")
    check("K. nobody has it open: %s" % by_path[TELLER + "k"], "nobody has it open" in by_path[TELLER + "k"]["why"]
        and not by_path[TELLER + "k"]["running"] and data["keys"][0]["used_by"] == ["status_teller^x"])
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
    await secrets(ws, yid)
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
    data = (await ask(ws, "encryption-status", {}))["data"]
    check("again: nor saved secrets: %s" % data["secrets"], data["secrets"] == [])


asyncio.run(after_restart() if sandbox.AFTER_RESTART else main())
print("%d checks failed" % len(sandbox.failures))
sys.exit(1 if sandbox.failures else 0)
