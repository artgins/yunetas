#
#   The safe copies of the files of keys: a node, its holder (another node)
#   and their control center, the three real, started here. See README.md.
#
#   Usage: client.py <work dir>        (inside the sandbox of run_test.sh)
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import glob
import importlib.util
import json
import os
import signal
import stat
import subprocess
import sys
import time

WORK = sys.argv[1]
spec = importlib.util.spec_from_file_location("cc_client", os.path.join(WORK, "cc_client.py"))
cc_client = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cc_client)
check, Peer, until, stop = cc_client.check, cc_client.Peer, cc_client.until, cc_client.stop

#   Each agent has its own /yuneta, a directory of the sandbox
NODE, HOLDER = os.path.join(WORK, "node"), os.path.join(WORK, "holder")
PORTS = {NODE: 1991, HOLDER: 2991}
KEYS = "agent/keys"
WATCHES = "/proc/sys/user/max_inotify_watches"      # of the user namespace of the sandbox
seen_keys = set()


def start_agent(root):
    with open(root + ".log", "ab") as f:
        return subprocess.Popen(["unshare", "-m", "bash", "-c",
            "mount --bind '%s.hostname' /etc/hostname && mount --bind '%s' /yuneta && cd /yuneta/agent && "
            "exec ./yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json"
            % (root, root)], stdout=f, stderr=f)


async def operator(root):
    return await Peer(PORTS[root], "yuneta_agent", "agent").open()


def key_file(root, name, group=None):
    where = [root, KEYS] + ([name + ".groups", group + ".keys"] if group else [name + ".keys"])
    path = os.path.join(*where)
    with open(path) as f:
        text = f.read()
    seen_keys.update(json.loads(text)["keys"].values())
    return path, text


async def good(peer, line, what=None, **kw):
    r = await peer.ask(line, **kw)
    check("%s: %s" % (what or line, r.get("comment")), r.get("result") == 0)
    return r


async def refused(peer, line, text, what=None, **kw):
    r = await peer.ask(line, **kw)
    check("%s, refused: %s" % (what or line, r.get("comment")), r.get("result") == -1 and text in (r.get("comment") or ""))
    return r


async def status(peer, **kw):
    return (await peer.ask("encryption-status", **kw)).get("data") or {}


async def status_when(peer, what, ready, secs=15, **kw):
    data = await until(lambda: status(peer, **kw), lambda d: d and ready(d), secs)
    ok = check(what, bool(data) and ready(data))
    if not ok:      # what follows depends on it
        print(json.dumps({k: data.get(k) for k in ("holders", "keys", "deleted_keys", "to_do")}, indent=1))
        raise SystemExit(1)
    return data


def row_of(data, name):
    return ([row for row in data.get("keys", []) if row["name"] == name] or [{}])[0]


def safe(name, not_safe=0):
    return lambda d: row_of(d, name).get("not_safe") == not_safe


async def key_alerts(peer):
    r = await peer.ask("view-attrs gobj_name=__yuno__ attribute=alerts", "__yuno__")
    alerts = [a for of_a_gobj in (r.get("data") or {}).values() for a in of_a_gobj]
    return {a["id"]: a.get("detail", "") for a in alerts if a.get("why") == "store_key_without_copy"}


async def write_attr(peer, attribute, value):
    await good(peer, "write-attr gobj_name=agent attribute=%s value=%s" % (attribute, value), service="__yuno__")


async def add_the_holder(node, holder):
    r = await good(holder, "node-wrap-key")
    recipient = r.get("data") or {}
    fingerprint = recipient.get("fingerprint", "")
    check("it says who it is: %s %s" % (recipient.get("node_id"), recipient.get("hostname")),
        recipient.get("node_id") and recipient.get("hostname") == "holder-box")

    mine = (await good(node, "node-wrap-key")).get("data") or {}
    await refused(node, "add-key-holder", "this node", "a node as its own holder",
        name="me", recipient=mine, fingerprint=mine.get("fingerprint"))
    await refused(node, "add-key-holder", "fingerprint", "with no fingerprint", name="box", recipient=recipient)
    other = ("0" if fingerprint[:1] != "0" else "1") + fingerprint[1:]
    await refused(node, "add-key-holder", "fingerprint", "with the fingerprint of another key",
        name="box", recipient=recipient, fingerprint=other)
    bare = {k: recipient.get(k) for k in ("alg", "public")}
    await refused(node, "add-key-holder", "node_id", "a recipient that does not say its node",
        name="box", recipient=bare, fingerprint=fingerprint)
    await refused(node, "add-key-holder", "name", "with a bad name", name="../x", recipient=recipient, fingerprint=fingerprint)
    data = await status(node)
    check("no holder was added: %s" % data.get("holders"), data.get("holders") == [])
    check("and the keys have no safe copy: %s" % data.get("to_do"),
        any("no holder" in text for text in data.get("to_do", [])))

    await good(node, "add-key-holder", name="box", recipient=recipient, fingerprint=fingerprint)
    await refused(node, "add-key-holder", "exists", "the same holder with another name",
        name="box2", recipient=recipient, fingerprint=fingerprint)
    return recipient


def held_files(node_id):
    return sorted(glob.glob(os.path.join(HOLDER, KEYS, ".held", node_id, "**", "*.json"), recursive=True))


def confirmed_ago(root, name, where, days):
    """The copy was confirmed so many days ago, in its record: with the agent stopped"""
    path = os.path.join(root, KEYS, ".copies", name + ".json")
    with open(path) as f:
        record = json.load(f)
    record["copies"][where]["t"] = int(time.time() - days * 24 * 3600)
    with open(path, "w") as f:
        json.dump(record, f)


async def main():
    p_cc = cc_client.start("/yuneta/agent/controlcenter", "/yuneta/agent/controlcenter.json", "cc.log")
    p_node = p_holder = None
    try:
        cc = await Peer(cc_client.CC_PORT, "controlcenter", "controlcenter").open()
        await good(cc, "open-enrollment minutes=5 max_nodes=2")
        p_node, p_holder = start_agent(NODE), start_agent(HOLDER)
        node, holder = await operator(NODE), await operator(HOLDER)
        r = await node.ask("node-wrap-key")
        if "needs OpenSSL" in (r.get("comment") or ""):     # the copies go wrapped for their holder
            print("SKIPPED, the copies of the keys: %s" % r.get("comment"))
            raise SystemExit(77)
        here = await until(lambda: cc_client.agents(cc), lambda a: len(a) == 2, 20)
        check("the two nodes are in session: %d" % len(here), len(here) == 2)
        node_id = (await status(node)).get("node", {}).get("node_id")
        holder_id = (await status(holder)).get("node", {}).get("node_id")
        check("they are two nodes: %s %s" % (node_id, holder_id), node_id and holder_id and node_id != holder_id)

        #
        #   1. The holder. It takes no copy until its keep_store_keys is on
        #
        data = await status(node)
        check("1. a configuration names keys that are not here: %s" % data["to_do"],
            any("the keys mydb are not here" in text and "yuneta_agent" in text for text in data["to_do"]))
        await good(node, "create-store-key", name="mydb")
        key_file(NODE, "mydb")
        data = await status(node)
        check("1. they are, and it is known who names them: %s %s" % (row_of(data, "mydb"), data["to_do"]),
            row_of(data, "mydb").get("used_by") == ["yuneta_agent"] and not any("are not here" in text for text in data["to_do"]))
        recipient = await add_the_holder(node, holder)
        data = await status_when(node, "1. the holder is off, and the node says it",
            lambda d: "keep_store_keys" in ([h["why"] for h in d["holders"]] or [""])[0])
        check("1. its holder: %s" % data["holders"], [(h["name"], h["node_id"], h["hostname"], h["copies"], h["missing"])
            for h in data["holders"]] == [("box", holder_id, "holder-box", 0, 1)])
        check("1. and what is left to do: %s" % data["to_do"],
            any("mydb" in text and "keep_store_keys" in text for text in data["to_do"]))
        alerts = await until(lambda: key_alerts(node), lambda a: "mydb" in a, 10)
        check("1. with the time of its alert: %s" % alerts, "keep_store_keys" in alerts.get("mydb", ""))
        await write_attr(holder, "keep_store_keys", 1)
        data = await status_when(node, "1. it is on: the copy is safe, with no command", safe("mydb"))
        row = row_of(data, "mydb")
        check("1. its copy: %s" % row.get("copies"), [(c["where"], c["holder"], c["current"], c["by_hand"], c["node_id"], c["hostname"])
            for c in row.get("copies", [])] == [("box", True, True, False, holder_id, "holder-box")])
        check("1. the holder: %s" % data["holders"], [(h["copies"], h["missing"], h["why"]) for h in data["holders"]] == [(1, 0, "")])
        alerts = await until(lambda: key_alerts(node), lambda a: not a, 5)
        check("1. the alert is over: %s" % alerts, alerts == {})

        #
        #   2. What the holder has
        #
        files = held_files(node_id)
        check("2. a file in the holder, of its owner alone: %s" % files,
            len(files) == 1 and stat.S_IMODE(os.stat(files[0]).st_mode) == 0o600)
        r = await good(holder, "list-held-keys")
        rows = r.get("data") or []
        check("2. of one node: %s" % rows, [(x["node_id"], x["hostname"], x["keys"], x["copies"]) for x in rows]
            == [(node_id, "node-box", 1, 1)])
        r = await good(holder, "list-held-keys", node_id=node_id)
        rows = r.get("data") or []
        check("2. of its keys: %s" % rows, [(x["name"], x["group"], x["keys_fingerprint"], x["last"]) for x in rows]
            == [("mydb", "", row.get("fingerprint"), True)])
        check("2. the holder says them in its status too", len((await status(holder)).get("held", [])) == 1)

        #
        #   3. The keys change: with a command, by hand, and of a group
        #
        await good(node, "rotate-store-key", name="mydb")
        key_file(NODE, "mydb")
        data = await status_when(node, "3. after rotate-store-key the copy is of the new keys", safe("mydb"))
        check("3. two versions: %s" % row_of(data, "mydb"), row_of(data, "mydb").get("versions") == 2)
        check("3. the holder keeps the ones of before too: %d" % len(held_files(node_id)), len(held_files(node_id)) == 2)

        await write_attr(holder, "keep_store_keys", 0)
        await good(node, "rotate-store-key", name="mydb")
        key_file(NODE, "mydb")
        data = await status_when(node, "3. the holder keeps no more, and its place is not forgotten: it has the old ones",
            lambda d: "keep_store_keys" in d["holders"][0]["why"] and
                [(c["where"], c["current"]) for c in row_of(d, "mydb")["copies"]] == [("box", False)])
        check("3. there is no safe copy then", row_of(data, "mydb")["not_safe"] == 1)
        await write_attr(holder, "keep_store_keys", 1)
        await status_when(node, "3. it keeps them again", safe("mydb"))
        n_held = len(held_files(node_id))

        path, text = key_file(NODE, "mydb")
        with open(os.path.join(NODE, KEYS, "copied.keys"), "w", opener=lambda p, f: os.open(p, f, 0o600)) as f:
            f.write(text)
        await until(lambda: asyncio.sleep(0, len(held_files(node_id))), lambda n: n == n_held + 1, 10)
        check("3. a file of keys that came by hand has its copy, with no command: %d" % len(held_files(node_id)),
            len(held_files(node_id)) == n_held + 1)

        await good(node, "create-store-key", name="mydb", group="AA:BB")
        key_file(NODE, "mydb", "AA:BB")
        data = await status_when(node, "3. a group", lambda d: row_of(d, "mydb").get("groups") == 1 and
            safe("mydb")(d), name="mydb")
        check("3. with its row: %s" % data.get("groups"), [(g["group"], g["safe"]) for g in data.get("groups", [])]
            == [("AA:BB", True)])
        path, text = key_file(NODE, "mydb", "AA:BB")
        with open(path.replace("AA:BB", ".tmp"), "w", opener=lambda p, f: os.open(p, f, 0o600)) as f:
            f.write(text)
        os.rename(path.replace("AA:BB", ".tmp"), path.replace("AA:BB", "AA:CC"))
        held = await until(lambda: asyncio.sleep(0, held_files(node_id)), lambda n: any("AA:CC" in f for f in n), 10)
        check("3. and a group whose file its yuno makes by itself: %d" % len(held), any("AA:CC" in f for f in held))

        #
        #   4. A copy made by hand
        #
        await refused(node, "confirm-store-key-copy", "is a holder", "4. a holder confirmed by hand", name="mydb", where="box")
        await refused(node, "confirm-store-key-copy", "no such keys", "4. no keys", name="nokeys", where="usb-1")
        await good(node, "confirm-store-key-copy", name="mydb", groups=1, where="usb-1")
        data = await status(node)
        places = {c["where"]: c["current"] for c in row_of(data, "mydb").get("copies", [])}
        check("4. two places: %s" % places, places == {"box": True, "usb-1": True})
        await good(node, "rotate-store-key", name="mydb")
        key_file(NODE, "mydb")
        data = await status_when(node, "4. after a rotation only the holder has them", lambda d: safe("mydb")(d) and
            {c["where"]: c["current"] for c in row_of(d, "mydb")["copies"]} == {"box": True, "usb-1": False})

        #
        #   4b. The system has no more watches: a new directory is not watched,
        #       and it is said
        #
        with open(WATCHES) as f:
            watches = f.read()
        with open(WATCHES, "w") as f:
            f.write("0")
        await good(node, "create-store-key", name="mydb2")
        await good(node, "create-store-key", name="mydb2", group="AA")
        key_file(NODE, "mydb2")
        key_file(NODE, "mydb2", "AA")
        data = await status_when(node, "4. a directory with no watch", lambda d: safe("mydb2")(d) and
            any("mydb2.groups is not watched" in text for text in d["to_do"]))
        with open(WATCHES, "w") as f:
            f.write(watches)

        #
        #   5. The node starts again, and the control center: nothing is asked
        #      by a person
        #
        node.close()
        stop(p_node, "the agent of the node")
        p_node = start_agent(NODE)
        node = await operator(NODE)
        data = await status_when(node, "5. the node knows its copies after a start, and watches every directory",
            lambda d: safe("mydb")(d) and not any("is not watched" in text for text in d["to_do"]))
        cc.close()
        stop(p_cc, "the control center")
        await good(node, "create-store-key", name="later")
        key_file(NODE, "later")
        data = await status_when(node, "5. with no control center there is no copy, and it says why", lambda d:
            any("later" in text and "no session with the control center" in text for text in d["to_do"]))
        alerts = await until(lambda: key_alerts(node), lambda a: "later" in a, 10)
        check("5. with its alert: %s" % alerts, "no session with the control center" in alerts.get("later", ""))
        p_cc = cc_client.start("/yuneta/agent/controlcenter", "/yuneta/agent/controlcenter.json", "cc.log")
        cc = await Peer(cc_client.CC_PORT, "controlcenter", "controlcenter").open()
        data = await status_when(node, "5. it is back, and the copy is made", safe("later"), secs=60)

        #   The holder goes away. A copy that it confirmed almost three days ago
        #   is safe yet, and one of some more is not
        holder.close()
        stop(p_holder, "the agent of the holder")
        p_holder = None
        for days, is_safe in ((2.9, True), (3.1, False)):
            node.close()
            stop(p_node, "the agent of the node")
            confirmed_ago(NODE, "mydb", "box", days)
            p_node = start_agent(NODE)
            node = await operator(NODE)
            data = await status_when(node, "5. the holder is not there since %s days, and it says why" % days,
                lambda d: "not connected" in d["holders"][0]["why"])
            row = row_of(data, "mydb")
            check("5. safe: %s %s" % (row.get("safe"), row.get("copies")), row.get("safe") is is_safe and
                [(c["current"], c["confirmed"]) for c in row["copies"] if c["where"] == "box"] == [(True, is_safe)])
            check("5. the holder: %s" % data["holders"], data["holders"][0]["missing"] == (0 if is_safe else 1))
            check("5. and it is left to do: %s" % data["to_do"],
                any(("does not confirm" if is_safe else "no safe copy (1): mydb") in text for text in data["to_do"]))
        alerts = await until(lambda: key_alerts(node), lambda a: "mydb" in a, 10)
        check("5. a copy that was safe stops being it, and there is an alert: %s" % alerts,
            list(alerts) == ["mydb"] and "not connected" in alerts["mydb"])
        p_holder = start_agent(HOLDER)
        holder = await operator(HOLDER)
        data = await status_when(node, "5. the holder is back, and it confirms them",
            lambda d: safe("mydb")(d) and d["holders"][0]["why"] == "", secs=60)

        #
        #   6. The keys of the node are lost: they come back from the holder
        #
        path, text = key_file(NODE, "mydb")
        os.unlink(path)
        data = await status_when(node, "6. the file is lost, and its copies are known",
            lambda d: "mydb" in [x["name"] for x in d["deleted_keys"]], name="mydb")
        check("6. nobody deleted it, and its copies must stay: %s" % data["to_do"], data["deleted_keys"][0]["lost"] is True and
            any("nobody deleted them" in text for text in data["to_do"]) and
            not any("deleted keys of mydb" in text for text in data["to_do"]))
        r = await good(node, "node-wrap-key")
        mine = r.get("data") or {}
        await refused(holder, "export-held-key", "fingerprint", "6. with no fingerprint",
            node_id=node_id, name="mydb", recipient=mine)
        await refused(holder, "export-held-key", "no copy here", "6. of other keys",
            node_id=node_id, name="nokeys", recipient=mine, fingerprint=mine.get("fingerprint"))
        r = await good(holder, "export-held-key", node_id=node_id, name="mydb", recipient=mine, fingerprint=mine.get("fingerprint"))
        await good(node, "import-store-key", name="mydb", wrapped=r.get("data"))
        check("6. they are the keys of before", json.loads(key_file(NODE, "mydb")[1]) == json.loads(text))
        await status_when(node, "6. and safe again", safe("mydb"))

        #
        #   6b. A file whose name no command takes, and a directory that cannot
        #       be read: it is said, and nothing else changes
        #
        odd = os.path.join(NODE, KEYS, "my keys.keys")
        with open(odd, "w", opener=lambda p, f: os.open(p, f, 0o600)) as f:
            f.write(text)
        data = await status_when(node, "6. a file with a name that no command takes",
            lambda d: any("my keys.keys has a name" in text for text in d["to_do"]))
        check("6. nobody has a copy of it", not any("my keys" in f for f in held_files(node_id)))
        os.unlink(odd)
        await status_when(node, "6. and it is not said when it is gone", lambda d: not any("Rename it" in text for text in d["to_do"]))
        keys_dir = os.path.join(NODE, KEYS)
        os.rename(keys_dir, keys_dir + ".moved")
        with open(keys_dir, "w"):       # a file: the directory of the keys cannot be read
            pass
        data = await status(node)
        os.unlink(keys_dir)
        os.rename(keys_dir + ".moved", keys_dir)
        check("6. the directory cannot be read, and the keys are as before: %s" % data.get("to_do"),
            any("cannot be read" in text for text in data["to_do"]) and row_of(data, "mydb").get("safe") is True)
        await status_when(node, "6. it is read again", lambda d: safe("mydb")(d) and
            not any("cannot be read" in text for text in d["to_do"]))
        check("6. the holder says that it is open to all: %s" % (await status(holder)).get("to_do"),
            any("enable_command_authz" in text for text in (await status(holder)).get("to_do", [])))

        #
        #   7. The keys are deleted: who has a copy opens their records yet
        #
        r = await good(node, "delete-store-key", name="later", force=1)
        check("7. its answer says where the copies are", "COPIES" in r["comment"] and "box" in r["comment"])
        data = await status_when(node, "7. deleted keys with a copy", lambda d: "later" in [x["name"] for x in d["deleted_keys"]])
        check("7. it is left to do: %s" % data["to_do"], any("deleted keys of later" in text for text in data["to_do"]) and
            data["deleted_keys"][0]["lost"] is False)
        await refused(holder, "delete-held-key", "force=1", "7. with no force", node_id=node_id, name="later")
        await good(holder, "delete-held-key", node_id=node_id, name="later", force=1)
        check("7. its file is gone", not any("/later." in f for f in held_files(node_id)))
        await good(node, "confirm-store-key-copy", name="later", where="box", gone=1)
        data = await status_when(node, "7. nothing is left of them", lambda d: d["deleted_keys"] == []
            and not any("later" in text for text in d["to_do"]))

        #
        #   8. A copy that does not come from the control center is not taken,
        #      and the node with no holder
        #
        before = held_files(node_id)
        with open(before[0]) as f:
            held = json.load(f)
        holder.send("EV_STORE_KEY_COPY", "agent", "__message__", {
            "node_id": "intruder", "hostname": "x", "name": "mydb", "group": "", "wrapped": held["wrapped"]})
        await asyncio.sleep(1)
        check("8. a peer gives a copy: not kept", not os.path.exists(os.path.join(HOLDER, KEYS, ".held", "intruder")))
        await good(node, "delete-key-holder", name="box")
        data = await status(node)
        check("8. with no holder no copy is safe: %s" % data["to_do"], data["holders"] == []
            and row_of(data, "mydb").get("safe") is False and [c["holder"] for c in row_of(data, "mydb")["copies"]
            if c["where"] == "box"] == [False])
        await refused(node, "delete-key-holder", "no holder", "8. again", name="box")
        r = await good(holder, "list-held-keys", "8. the keys of the node that are in the holder", node_id=node_id)
        check("8. with how many groups each store has: %s" % r["data"],
            {(x["name"], x["groups"]) for x in r["data"]} == {("mydb", 2), ("mydb2", 1), ("copied", 0)})
        for what, kw in (("no name", {"groups": 1}), ("a group", {"name": "mydb", "groups": 1, "group": "AA:BB"}),
                ("a name", {"name": "mydb", "whole_node": 1}), ("both", {"groups": 1, "whole_node": 1})):
            await refused(holder, "delete-held-key", "whole_node=1 with no name", "8. " + what, node_id=node_id, force=1, **kw)
        tmp = os.path.join(HOLDER, KEYS, ".held", node_id, "mydb.keys", ".tmp")
        with open(tmp, "w"):            # what a power cut leaves
            pass
        await good(holder, "delete-held-key", "8. the keys of a store and of its groups",
            node_id=node_id, name="mydb", groups=1, force=1)
        check("8. they are gone, and nothing else: %s" % held_files(node_id), len(held_files(node_id)) == 3 and
            sorted(os.listdir(os.path.join(HOLDER, KEYS, ".held", node_id))) == ["copied.keys", "mydb2.groups", "mydb2.keys"])
        await good(holder, "delete-held-key", "8. every copy of the node", node_id=node_id, whole_node=1, force=1)
        check("8. nothing of it is left", not os.path.exists(os.path.join(HOLDER, KEYS, ".held", node_id)))
        await refused(holder, "delete-held-key", "no copy here", "8. again", node_id=node_id, whole_node=1, force=1)
        await good(node, "add-key-holder", "8. another node with the name of the old holder", name="box",
            recipient=dict(recipient, node_id="another-node"), fingerprint=recipient["fingerprint"])
        data = await status(node)
        check("8. the copies of the old one are not its copies: %s" % row_of(data, "mydb").get("copies"),
            row_of(data, "mydb").get("safe") is False and data["holders"][0]["copies"] == 0)
        await good(node, "delete-key-holder", name="box")
        await good(node, "add-key-holder", "8. the old holder, with another wrap key", name="box",
            recipient=dict(mine, node_id=holder_id), fingerprint=mine["fingerprint"])
        data = await status_when(node, "8. it does not open the new ones, and it says so",
            lambda d: "not kept" not in d["holders"][0]["why"] and d["holders"][0]["why"] not in ("", "it is on its way"))
        check("8. nor are its old copies good: %s %s" % (data["holders"], row_of(data, "mydb").get("copies")),
            row_of(data, "mydb").get("safe") is False and data["holders"][0]["copies"] == 0)
        node.close()
        holder.close()
        cc.close()
    finally:
        for p, what in ((p_node, "the agent of the node"), (p_holder, "the agent of the holder"), (p_cc, "the control center")):
            if p:
                stop(p, what)
        with open(os.path.join(WORK, "seen_keys"), "w") as f:
            f.write("".join(key[i:i + 32] + "\n" for key in sorted(seen_keys) for i in range(0, len(key), 32)))
    for f in cc_client.failures:
        print("FAILED: " + f, flush=True)
    raise SystemExit(1 if cc_client.failures else 0)


asyncio.run(main())
