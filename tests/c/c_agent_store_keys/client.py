#!/usr/bin/env python3
#
#   A peer of the 1991 of an agent: the commands of the keys of the
#   encrypted stores (list-store-keys, create-store-key, rotate-store-key,
#   delete-store-key). See README.md.
#
#   Usage: client.py <file where the keys read from the disk are written>
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import json
import os
import stat
import sys
import time

import websockets

URL = "ws://127.0.0.1:1991"
KEYS_DIR = "/yuneta/agent/keys"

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


def card(username, password):
    kw = {
        "yuno_role": "ycommand", "yuno_id": "", "yuno_name": "x", "yuno_tag": "",
        "yuno_version": "1", "yuno_release": "1", "yuneta_version": "",
        "playing": False, "pid": os.getpid(), "watcher_pid": 0,
        "jwt": "", "username": username, "launch_id": 0, "yuno_startdate": "",
        "id": "sandbox", "realm_id": "", "required_services": [],
        "__md_iev__": {
            "ievent_gate_stack": [routing("ycommand")],
            "__msg_type__": "__identity__",
        },
    }
    if password:
        kw["password"] = password
    return json.dumps({"event": "EV_IDENTITY_CARD", "kw": kw})


def command(line, kw_cmd):
    kw = {
        "__command__": line,
        "__md_iev__": {
            "ievent_gate_stack": [routing("ycommand")],
            "__msg_type__": "__command__",
            "command_stack": [{"command": line, "kw": {}}],
        },
    }
    kw.update(kw_cmd)
    return json.dumps({"event": "EV_MT_COMMAND", "kw": kw})


async def answers(ws, secs, until):
    got = []
    end = time.monotonic() + secs
    while time.monotonic() < end:
        try:
            frame = await asyncio.wait_for(ws.recv(), end - time.monotonic())
        except (asyncio.TimeoutError, websockets.ConnectionClosed):
            break
        got.append(json.loads(frame))
        if until(got):
            break
    return got


async def ask(ws, line, secs=20, **kw_cmd):
    await ws.send(command(line, kw_cmd))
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
    await ws.send(card("yuneta", ""))
    got = await answers(ws, 10, lambda g: g[-1].get("event") == "EV_IDENTITY_CARD_ACK")
    return ws, got[-1]["kw"] if got else {}


def keys_of(name):
    with open(os.path.join(KEYS_DIR, name + ".keys")) as f:
        return json.load(f)


def has_a_key(answer, keys):
    text = json.dumps(answer)
    return any(key in text for key in keys)


async def main():
    seen_keys = []
    ws, ack = await session()
    check("the session opens", ack.get("result", -1) == 0)

    r = await ask(ws, "list-store-keys")
    check("list-store-keys with no directory: an empty list",
        r.get("result") == 0 and r.get("data") == [])

    for name in ["", "../x", ".hidden", "a/b", "a b"]:
        r = await ask(ws, "create-store-key", name=name)
        check("create-store-key name=%r: refused" % name, r.get("result") == -1)
    check("no file was made by a refused name",
        not os.path.isdir(KEYS_DIR) or os.listdir(KEYS_DIR) == [])

    r = await ask(ws, "create-store-key", name="mydb")
    data = r.get("data") or {}
    path = os.path.join(KEYS_DIR, "mydb.keys")
    check("create-store-key: done", r.get("result") == 0)
    check("its answer: the path, version 1, it encrypts",
        data.get("path") == path and data.get("current") == 1 and
        data.get("versions") == [1] and data.get("encrypt") is True)
    check("the directory of the keys is of its owner alone (0700)",
        stat.S_IMODE(os.stat(KEYS_DIR).st_mode) == 0o700)
    check("the file is of its owner alone (0600)",
        os.path.isfile(path) and stat.S_IMODE(os.stat(path).st_mode) == 0o600)
    keys = keys_of("mydb")
    key1 = keys["keys"]["1"]
    seen_keys.append(key1)
    check("the file has one key of 64 hex digits",
        list(keys["keys"]) == ["1"] and len(key1) == 64 and
        all(c in "0123456789abcdef" for c in key1))
    check("the answer has no key", not has_a_key(r, seen_keys))

    r = await ask(ws, "create-store-key", name="mydb")
    check("create-store-key of a name that exists: refused, and said",
        r.get("result") == -1 and "exist" in (r.get("comment") or ""))
    check("the keys are the same", keys_of("mydb")["keys"]["1"] == key1)

    r = await ask(ws, "rotate-store-key", name="nokeys")
    check("rotate-store-key of no keys: refused", r.get("result") == -1)

    r = await ask(ws, "rotate-store-key", name="mydb")
    data = r.get("data") or {}
    keys = keys_of("mydb")
    key2 = keys["keys"].get("2", "")
    seen_keys.append(key2)
    check("rotate-store-key: version 2 is the current one",
        r.get("result") == 0 and data.get("current") == 2 and data.get("versions") == [1, 2])
    check("the file keeps the key 1, has a new key 2, and names 2",
        keys["keys"].get("1") == key1 and len(key2) == 64 and key2 != key1 and
        keys.get("current") == 2)
    check("the file is still of its owner alone",
        stat.S_IMODE(os.stat(path).st_mode) == 0o600)
    check("nothing else is left in the directory", os.listdir(KEYS_DIR) == ["mydb.keys"])
    check("the answer has no key", not has_a_key(r, seen_keys))

    with open(os.path.join(KEYS_DIR, "broken.keys"), "w") as f:
        f.write("not json")
    os.chmod(os.path.join(KEYS_DIR, "broken.keys"), 0o600)
    r = await ask(ws, "list-store-keys")
    rows = {row.get("name"): row for row in (r.get("data") or [])}
    check("list-store-keys: the two files", r.get("result") == 0 and set(rows) == {"mydb", "broken"})
    check("the row of the keys: path, versions, current",
        rows.get("mydb", {}).get("path") == path and
        rows.get("mydb", {}).get("versions") == [1, 2] and
        rows.get("mydb", {}).get("current") == 2)
    check("the row of a file that does not load says so", "error" in rows.get("broken", {}))
    check("the list has no key", not has_a_key(r, seen_keys))
    r = await ask(ws, "rotate-store-key", name="broken")
    check("rotate-store-key of a file that does not load: refused, the file as it was",
        r.get("result") == -1 and
        open(os.path.join(KEYS_DIR, "broken.keys")).read() == "not json")

    r = await ask(ws, "delete-store-key", name="mydb")
    check("delete-store-key with no force: refused, the file stays",
        r.get("result") == -1 and "force" in (r.get("comment") or "") and os.path.isfile(path))
    r = await ask(ws, "delete-store-key", name="mydb", force=True)
    check("delete-store-key force=1: the file is gone",
        r.get("result") == 0 and not os.path.exists(path))
    r = await ask(ws, "delete-store-key", name="mydb", force=True)
    check("delete-store-key of no keys: refused", r.get("result") == -1)

    await ws.close()
    with open(sys.argv[1], "w") as f:
        f.write("\n".join(seen_keys) + "\n")

    if failures:
        print("%d checks failed" % len(failures))
        return 1
    return 0


sys.exit(asyncio.run(main()))
