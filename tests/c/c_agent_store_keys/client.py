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
import shutil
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


#   The commands that read a file answer with an event of their own
ANSWERS = ("EV_MT_COMMAND_ANSWER", "EV_READ_FILE", "EV_READ_JSON", "EV_READ_BINARY_FILE")


async def ask(ws, line, secs=20, **kw_cmd):
    await ws.send(command(line, kw_cmd))
    got = await answers(ws, secs, lambda g: g[-1].get("event") in ANSWERS)
    return got[-1]["kw"] if got and got[-1].get("event") in ANSWERS else {}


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


def pieces_of(key):
    """The pieces of 32 characters of a key: a log can cut a long text or
    break it in lines, and a part of a key is a leak too. The private key of
    the node (ML-KEM-768 and X25519) has its public half inside, which the
    answers show: its secret parts are its first 1152 bytes and its last 32.
    """
    if len(key) == 64:
        secrets = [key]
    else:
        if len(key) != 3244:
            raise ValueError("a key of %d characters, not known here" % len(key))
        secrets = [key[:1536], key[3200:3232]]
    return [s[i:i + 32] for s in secrets for i in range(0, len(s), 32)]


def has_a_key(answer, keys):
    text = json.dumps(answer)
    return any(piece in text for key in keys for piece in pieces_of(key))


async def check_wraps(ws, keys, seen_keys):
    """The wrap of the keys for a public key. False if this agent has none"""
    r = await ask(ws, "import-store-key", name="early", wrapped={"wrap": 1})
    check("import-store-key in a node with no wrap key: refused", r.get("result") == -1)
    r = await ask(ws, "node-wrap-key")
    if "needs OpenSSL" in (r.get("comment") or ""):
        print("SKIPPED, the wrap of the keys: %s" % r.get("comment"))
        return False
    public = r.get("data") or {}
    private_path = os.path.join(KEYS_DIR, ".wrap", "node.private")
    check("node-wrap-key: the public key of the node",
        r.get("result") == 0 and public.get("alg") == "X25519MLKEM768" and
        len(public.get("public", "")) > 1000 and "private" not in public)
    fingerprint = public.get("fingerprint", "")
    check("node-wrap-key: the fingerprint of the public key, 32 hex digits",
        len(fingerprint) == 32 and all(c in "0123456789abcdef" for c in fingerprint))
    check("its private key is a file of its owner alone, in a directory of its owner alone",
        os.path.isfile(private_path) and stat.S_IMODE(os.stat(private_path).st_mode) == 0o600 and
        stat.S_IMODE(os.stat(os.path.dirname(private_path)).st_mode) == 0o700)
    with open(private_path) as f:
        seen_keys.append(json.load(f)["private"])
    check("the answer has not the private key", not has_a_key(r, seen_keys))
    r = await ask(ws, "node-wrap-key")
    check("node-wrap-key again: the same public key", (r.get("data") or {}) == public)

    r = await ask(ws, "export-store-key", name="mydb")
    check("export-store-key with no recipient: refused", r.get("result") == -1)
    r = await ask(ws, "export-store-key", name="mydb", fingerprint=fingerprint,
        recipient={"alg": "X25519MLKEM768", "public": "AAAA"})
    check("export-store-key for a bad public key: refused", r.get("result") == -1)
    r = await ask(ws, "export-store-key", name="nokeys", recipient=public, fingerprint=fingerprint)
    check("export-store-key of no keys: refused", r.get("result") == -1)

    #
    #   The public key is the one of the fingerprint that its node says,
    #   or the keys are not wrapped. The fingerprint is a parameter of its
    #   own: the one that comes inside the recipient proves nothing.
    #
    bare = {"alg": public.get("alg"), "public": public.get("public")}
    r = await ask(ws, "export-store-key", name="mydb", recipient=public)
    check("export-store-key with no fingerprint: refused, it says which one to give",
        r.get("result") == -1 and "fingerprint" in (r.get("comment") or "") and not r.get("data"))
    other = ("0" if fingerprint[:1] != "0" else "1") + fingerprint[1:]
    r = await ask(ws, "export-store-key", name="mydb", recipient=bare, fingerprint=other)
    check("export-store-key with the fingerprint of another key: refused, nothing wrapped",
        r.get("result") == -1 and "fingerprint" in (r.get("comment") or "") and not r.get("data"))
    r = await ask(ws, "export-store-key", name="mydb", recipient=public, fingerprint=other)
    check("the fingerprint inside the recipient does not count: refused",
        r.get("result") == -1 and not r.get("data"))
    r = await ask(ws, "export-store-key", name="mydb", recipient=bare, fingerprint=fingerprint.upper())
    check("export-store-key with the fingerprint in capitals: the same key",
        r.get("result") == 0 and (r.get("data") or {}).get("wrap") == 1)

    r = await ask(ws, "list-store-keys")
    listed = {row.get("name"): row for row in (r.get("data") or [])}
    keys_fingerprint = listed.get("mydb", {}).get("fingerprint", "")
    check("list-store-keys: the fingerprint of the keys, 32 hex digits",
        len(keys_fingerprint) == 32 and all(c in "0123456789abcdef" for c in keys_fingerprint))

    r = await ask(ws, "export-store-key", name="mydb", recipient=bare, fingerprint=fingerprint)
    wrapped = r.get("data") or {}
    check("export-store-key: the keys, wrapped",
        r.get("result") == 0 and wrapped.get("wrap") == 1 and
        wrapped.get("alg") == "X25519MLKEM768+AES-256-GCM" and wrapped.get("data"))
    check("the wrap says who it is for and the fingerprint of its keys",
        wrapped.get("recipient_fingerprint") == fingerprint and
        wrapped.get("keys_fingerprint") == keys_fingerprint)
    check("the wrap has no key in clear", not has_a_key(r, seen_keys))

    changed = dict(wrapped)
    changed["data"] = ("B" if wrapped["data"][8] == "A" else "A").join(
        [wrapped["data"][:8], wrapped["data"][9:]])
    r = await ask(ws, "import-store-key", name="mydb2", wrapped=changed)
    check("import-store-key of a changed wrap: refused, nothing made",
        r.get("result") == -1 and not os.path.exists(os.path.join(KEYS_DIR, "mydb2.keys")))
    r = await ask(ws, "import-store-key", name="mydb", wrapped=wrapped)
    check("import-store-key over keys that exist: refused", r.get("result") == -1)
    check("and they did not change", keys_of("mydb") == keys)
    r = await ask(ws, "import-store-key", name="mydb2", wrapped=wrapped)
    check("import-store-key: the keys are made",
        r.get("result") == 0 and (r.get("data") or {}).get("versions") == [1, 2])
    check("import-store-key answers the fingerprint of the exported keys",
        (r.get("data") or {}).get("fingerprint") == keys_fingerprint)
    check("they are the exported ones, in a file of its owner alone",
        keys_of("mydb2") == keys and
        stat.S_IMODE(os.stat(os.path.join(KEYS_DIR, "mydb2.keys")).st_mode) == 0o600)
    check("the answer has no key", not has_a_key(r, seen_keys))
    return True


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
    check("the control: a part of a key in an answer is seen",
        has_a_key({"comment": "x" + key1[32:]}, seen_keys) and
        not has_a_key({"comment": "x" + key1[1:32]}, seen_keys))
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
    check("nothing else is left in the directory",
        [name for name in os.listdir(KEYS_DIR) if name != ".copies"] == ["mydb.keys"])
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
        rows.get("mydb", {}).get("current") == 2 and
        rows.get("mydb", {}).get("groups") == 0)
    check("the row of a file that does not load says so", "error" in rows.get("broken", {}))
    check("the list has no key", not has_a_key(r, seen_keys))
    r = await ask(ws, "rotate-store-key", name="broken")
    check("rotate-store-key of a file that does not load: refused, the file as it was",
        r.get("result") == -1 and
        open(os.path.join(KEYS_DIR, "broken.keys")).read() == "not json")

    #
    #   The commands that answer a file of the node do not answer the keys,
    #   by no road: the path, one with "..", a link from another directory
    #
    link_path = "/yuneta/agent/link_to_keys"
    os.symlink(KEYS_DIR, link_path)
    for cmd in ["read-file", "read-json", "read-binary-file"]:
        for filename in [path, KEYS_DIR + "/../keys/mydb.keys", link_path + "/mydb.keys"]:
            r = await ask(ws, cmd, filename=filename)
            check("%s %s: refused, no key" % (cmd, filename),
                (r.get("result") or 0) < 0 and "not allowed" in (r.get("comment") or "") and
                not has_a_key(r, seen_keys))
    os.unlink(link_path)
    #   ... nor out of its directory: the name says what it is
    for name in ["elsewhere.keys", ".keys.tmp.1", "node.private"]:
        away = "/yuneta/agent/" + name
        shutil.copy(path, away)
        for cmd in ["read-file", "read-json", "read-binary-file"]:
            r = await ask(ws, cmd, filename=away)
            check("%s %s: refused, no key" % (cmd, away),
                (r.get("result") or 0) < 0 and not has_a_key(r, seen_keys))
        os.unlink(away)
    plain_path = "/yuneta/agent/not_a_key.json"
    with open(plain_path, "w") as f:
        f.write('{"plain": 1}')
    r = await ask(ws, "read-json", filename=plain_path)
    check("read-json of another file of the agent: answered", r.get("result") == 0)
    os.unlink(plain_path)

    #
    #   A name that is a link is not the file: rotate would leave the old
    #   file to who has its path, delete would leave the keys
    #
    os.symlink(path, os.path.join(KEYS_DIR, "linked.keys"))
    r = await ask(ws, "rotate-store-key", name="linked")
    check("rotate-store-key of a link: refused", r.get("result") == -1)
    r = await ask(ws, "delete-store-key", name="linked", force=True)
    check("delete-store-key of a link: refused, the keys as they were",
        r.get("result") == -1 and os.path.islink(os.path.join(KEYS_DIR, "linked.keys")) and
        keys_of("mydb") == keys)
    os.unlink(os.path.join(KEYS_DIR, "linked.keys"))

    #
    #   What a process that died left while it wrote a file of keys, and the
    #   one of a process that lives
    #
    dead = os.path.join(KEYS_DIR, ".keys.tmp.%d" % 2**30)   # past the last pid of linux
    alive = os.path.join(KEYS_DIR, ".keys.tmp.%d" % os.getpid())
    for tmp in [dead, alive]:
        with open(tmp, "w") as f:
            f.write("keys")
    r = await ask(ws, "create-store-key", name="other")
    check("a file of keys left by a process that died: deleted at the next write",
        r.get("result") == 0 and not os.path.exists(dead))
    check("the one of a process that lives: not touched", os.path.exists(alive))
    #   ... but an old one is not of that process: its pid was given again
    os.utime(alive, (time.time() - 3600, time.time() - 3600))
    r = await ask(ws, "rotate-store-key", name="other")
    check("an old one, whose pid is of another process now: deleted",
        r.get("result") == 0 and not os.path.exists(alive))
    r = await ask(ws, "delete-store-key", name="other", force=True)
    check("delete-store-key of a store with no groups: nothing said of groups",
        r.get("result") == 0 and "GROUPS" not in (r.get("comment") or ""))
    os.unlink(os.path.join(KEYS_DIR, "other.gone"))

    #
    #   The keys of the groups of a store
    #
    gdir = os.path.join(KEYS_DIR, "mydb.groups")
    gpath = os.path.join(gdir, "dev1.keys")
    for group in ["../x", ".hidden", "a/b"]:
        r = await ask(ws, "create-store-key", name="mydb", group=group)
        check("create-store-key group=%r: refused" % group, r.get("result") == -1)
    check("no directory of groups was made by a refused group", not os.path.exists(gdir))

    r = await ask(ws, "create-store-key", name="mydb", group="dev1")
    data = r.get("data") or {}
    check("create-store-key of a group: done", r.get("result") == 0)
    check("its answer: the path, the group, the directory of the groups",
        data.get("path") == gpath and data.get("group") == "dev1" and
        data.get("groups_keys_dir") == gdir and data.get("current") == 1)
    check("the directory of the groups is of its owner alone (0700)",
        os.path.isdir(gdir) and stat.S_IMODE(os.stat(gdir).st_mode) == 0o700)
    check("the file of the group is of its owner alone (0600)",
        os.path.isfile(gpath) and stat.S_IMODE(os.stat(gpath).st_mode) == 0o600)
    with open(gpath) as f:
        gkey1 = json.load(f)["keys"]["1"]
    seen_keys.append(gkey1)
    check("the key of the group is not a key of the store", gkey1 not in (key1, key2))
    check("the answer has no key", not has_a_key(r, seen_keys))

    r = await ask(ws, "create-store-key", name="mydb", group="dev1")
    check("create-store-key of a group that exists: refused", r.get("result") == -1)

    r = await ask(ws, "rotate-store-key", name="mydb", group="dev1")
    with open(gpath) as f:
        gkeys = json.load(f)
    seen_keys.append(gkeys["keys"].get("2", ""))
    check("rotate-store-key of a group: its version 2, the key 1 kept",
        r.get("result") == 0 and (r.get("data") or {}).get("current") == 2 and
        gkeys["keys"].get("1") == gkey1 and len(gkeys["keys"].get("2", "")) == 64)
    check("its answer names the group, not only the store",
        "group dev1 of mydb" in (r.get("comment") or "") and
        (r.get("data") or {}).get("group") == "dev1")
    check("the keys of the store did not change", keys_of("mydb") == keys)

    r = await ask(ws, "list-store-keys", name="mydb")
    rows = r.get("data") or []
    check("list-store-keys name=mydb: its groups",
        r.get("result") == 0 and len(rows) == 1 and rows[0].get("group") == "dev1" and
        rows[0].get("name") == "mydb" and rows[0].get("path") == gpath and
        rows[0].get("versions") == [1, 2])
    check("the list of the groups has no key", not has_a_key(r, seen_keys))
    r = await ask(ws, "list-store-keys", name="nogroups")
    check("list-store-keys of a store with no groups: an empty list",
        r.get("result") == 0 and r.get("data") == [])
    r = await ask(ws, "list-store-keys")
    check("list-store-keys with no name lists the stores, not the groups",
        {row.get("name") for row in (r.get("data") or [])} == {"mydb", "broken"})

    r = await ask(ws, "delete-store-key", name="mydb", group="dev1")
    check("delete-store-key of a group with no force: refused",
        r.get("result") == -1 and os.path.isfile(gpath))
    r = await ask(ws, "delete-store-key", name="mydb", group="dev1", force=True)
    check("delete-store-key of a group force=1: its file is gone, the keys of the store stay",
        r.get("result") == 0 and not os.path.exists(gpath) and os.path.isfile(path))
    check("its answer names the group, and says that a running yuno goes on WRITING with its keys",
        "group dev1 of mydb" in (r.get("comment") or "") and "WRITING" in (r.get("comment") or "") and
        "reload-keys" in (r.get("comment") or ""))

    check("and that the group stays locked, with groups_autocreate too",
        "groups_autocreate" in (r.get("comment") or ""))
    gone = os.path.join(gdir, "dev1.gone")
    mark = json.load(open(gone)) if os.path.isfile(gone) else {}
    check("the delete leaves a mark with the last version, the fingerprints and no key, of its owner alone",
        sorted(mark) == ["fingerprints", "last_version"] and mark["last_version"] == 2 and
        sorted(mark["fingerprints"]) == ["1", "2"] and
        stat.S_IMODE(os.stat(gone).st_mode) == 0o600)
    r = await ask(ws, "list-store-keys", name="mydb")
    check("the mark is not listed as a group", r.get("result") == 0 and r.get("data") == [])
    r = await ask(ws, "create-store-key", name="mydb", group="dev1")
    check("create-store-key of a deleted group: the version after the deleted ones",
        r.get("result") == 0 and (r.get("data") or {}).get("versions") == [3])
    r = await ask(ws, "delete-store-key", name="mydb", group="dev1", force=True)
    check("and it is deleted again", r.get("result") == 0 and not os.path.exists(gpath))

    #
    #   A group named as a key of a topic: with the group "{key}" the store
    #   makes <key>.keys by itself, so the agent names every group that the
    #   store can make (tranger2_group_name_ok()), to rotate it and to
    #   delete it. The name of a store stays of [A-Za-z0-9._-].
    #
    for group in ["AA:BB:CC:01", "user@example.com", "tenant 1", "g" * 247]:
        kpath = os.path.join(gdir, group + ".keys")
        r = await ask(ws, "create-store-key", name="mydb", group=group)
        check("create-store-key group=%r: done" % group,
            r.get("result") == 0 and os.path.isfile(kpath) and
            (r.get("data") or {}).get("group") == group)
        r = await ask(ws, "rotate-store-key", name="mydb", group=group)
        check("rotate-store-key group=%r: its version 2" % group,
            r.get("result") == 0 and (r.get("data") or {}).get("current") == 2)
        r = await ask(ws, "list-store-keys", name="mydb")
        check("list-store-keys name=mydb names the group %r" % group,
            [row.get("group") for row in (r.get("data") or [])] == [group])
        r = await ask(ws, "delete-store-key", name="mydb", group=group, force=True)
        check("delete-store-key group=%r force=1: its file is gone" % group,
            r.get("result") == 0 and not os.path.exists(kpath))
    r = await ask(ws, "create-store-key", name="my:db")
    check("create-store-key name='my:db': refused, the name of a store is of [A-Za-z0-9._-]",
        r.get("result") == -1 and not os.path.exists(os.path.join(KEYS_DIR, "my:db.keys")))

    #   Four keys of stores and groups, and the private one of the node
    expected = 5 if await check_wraps(ws, keys, seen_keys) else 4
    check("the test has seen %d keys: %d" % (expected, len(seen_keys)), len(seen_keys) == expected)

    r = await ask(ws, "delete-store-key", name="mydb")
    check("delete-store-key with no force: refused, the file stays",
        r.get("result") == -1 and "force" in (r.get("comment") or "") and os.path.isfile(path))
    for group in ["left1", "left2"]:
        await ask(ws, "create-store-key", name="mydb", group=group)
    r = await ask(ws, "delete-store-key", name="mydb", force=True)
    check("delete-store-key force=1: the file is gone",
        r.get("result") == 0 and not os.path.exists(path))
    check("its answer says that the keys of its two groups are still there",
        "KEYS OF 2 GROUPS" in (r.get("comment") or "") and
        os.path.isfile(os.path.join(gdir, "left1.keys")))
    r = await ask(ws, "list-store-keys")
    rows = {row.get("name"): row for row in (r.get("data") or [])}
    check("list-store-keys: the store with no keys of its own and two groups",
        rows.get("mydb", {}).get("groups") == 2 and "error" in rows.get("mydb", {}))
    for group in ["left1", "left2"]:
        await ask(ws, "delete-store-key", name="mydb", group=group, force=True)
    r = await ask(ws, "list-store-keys")
    check("with its groups deleted too it is not listed",
        "mydb" not in {row.get("name") for row in (r.get("data") or [])})
    r = await ask(ws, "create-store-key", name="mydb")
    r = await ask(ws, "delete-store-key", name="mydb", force=True)
    check("its answer says that a running yuno goes on WRITING with the deleted keys",
        "WRITING" in (r.get("comment") or "") and "stop the yuno" in (r.get("comment") or ""))
    r = await ask(ws, "delete-store-key", name="mydb", force=True)
    check("delete-store-key of no keys: refused", r.get("result") == -1)

    await ws.close()
    with open(sys.argv[1], "w") as f:
        f.write("\n".join(piece for key in seen_keys for piece in pieces_of(key)) + "\n")

    if failures:
        print("%d checks failed" % len(failures))
        return 1
    return 0


sys.exit(asyncio.run(main()))
