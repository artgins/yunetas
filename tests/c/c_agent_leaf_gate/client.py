#!/usr/bin/env python3
#
#   A peer of the 1991 of an agent with the gate of the commands on (a
#   closed leaf of a deploy center), and users with one role each: what
#   each one can run. See README.md.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import json
import os
import sys
import time

import websockets

URL = "ws://127.0.0.1:1991"
YUNO_BINARY = sys.argv[1]
NO_PERMISSION = -403

failures = []


def check(what, ok):
    print(("ok    " if ok else "FAIL  ") + what)
    if not ok:
        failures.append(what)


def routing(src_role, dst_service="agent"):
    return {
        "dst_yuno": "", "dst_role": "yuneta_agent", "dst_service": dst_service,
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


def command(line, service, kw_cmd):
    kw = {
        "__command__": line,
        "__md_iev__": {
            "ievent_gate_stack": [routing("ycommand")],
            "__msg_type__": "__command__",
            "command_stack": [{"command": line, "kw": {}}],
        },
    }
    kw.update(kw_cmd)
    if service != "agent":
        kw["service"] = service     # as ycommand -S <service>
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


async def ask(ws, line, dst_service="agent", **kw_cmd):
    await ws.send(command(line, dst_service, kw_cmd))
    got = await answers(ws, 10, lambda g: g[-1].get("event") == "EV_MT_COMMAND_ANSWER")
    return got[-1]["kw"] if got and got[-1].get("event") == "EV_MT_COMMAND_ANSWER" else {}


async def ask_tty(ws, line, event):
    """A command of a console: what comes until that event of the console"""
    await ws.send(command(line, "agent", {}))
    got = await answers(ws, 10, lambda g: g[-1].get("event") == event)
    return got[-1]["kw"] if got and got[-1].get("event") == event else {}


async def ask_stats(ws, line):
    """stats-yuno: the yuno answers with EV_MT_STATS_ANSWER, a refusal of
    the agent is the answer of a command"""
    await ws.send(command(line, "agent", {}))
    ends = ("EV_MT_STATS_ANSWER", "EV_MT_COMMAND_ANSWER")
    got = await answers(ws, 10, lambda g: g[-1].get("event") in ends)
    return got[-1]["kw"] if got and got[-1].get("event") in ends else {}


async def connect():
    for i in range(300):    # the agent is starting: up to 30 s
        try:
            return await websockets.connect(URL, max_size=None)
        except OSError:
            await asyncio.sleep(0.1)
    raise SystemExit("the agent never listened on " + URL)


async def session(username="yuneta", password=""):
    ws = await connect()
    await ws.send(card(username, password))
    got = await answers(ws, 10, lambda g: g[-1].get("event") == "EV_IDENTITY_CARD_ACK")
    ack = got[-1]["kw"] if got else {}
    return ws, ack


def refused(r):
    return r.get("result") == NO_PERMISSION


def runs(r):
    """The gate let it through: any answer but a refusal for the permission"""
    return bool(r) and r.get("result") != NO_PERMISSION


async def can_execute(ws, names):
    r = await ask(ws, "can-execute", commands=names)
    check("can-execute commands='%s': %s" % (names, r.get("comment")), r.get("result") == 0)
    return r.get("data") or {}


async def can_send(ws, inner_commands, params):
    """What can-execute says of command-yuno with those inner commands"""
    r = await ask(ws, ("can-execute commands=command-yuno inner_commands=%s %s" % (inner_commands, params)).rstrip())
    rows = (r.get("data") or {}).get("commands") or [{}]
    return [x["can_execute"] for x in rows[0].get("inner_commands") or []]


async def can_reset(ws, params):
    """What can-execute says of stats-yuno stats=__reset__"""
    r = await ask(ws, ("can-execute commands=stats-yuno stats=__reset__ " + params).rstrip())
    rows = (r.get("data") or {}).get("commands") or [{}]
    return rows[0].get("can_reset_stats")


async def wait_running(ws, running):
    for i in range(300):    # up to 30 s
        r = await ask(ws, "list-yunos yuno_role=logcenter")
        rows = r.get("data") or []
        if len(rows) == 1 and rows[0].get("yuno_running") is running:
            return True
        await asyncio.sleep(0.1)
    return False


async def run_a_yuno(root):
    """logcenter^x of a realm of the sandbox, connected to the agent"""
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
        r = await ask(root, cmd, **kw)
        check("root: %s: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    for i in range(300):    # up to 30 s
        r = await ask(root, "command-yuno yuno_role=logcenter service=__yuno__ command=get-global-trace")
        if r.get("result") == 0:
            return True
        await asyncio.sleep(0.1)
    return False


async def main():
    #   1. yuneta, a peer of the loopback, is root: it runs everything
    root, ack = await session()
    check("a session of yuneta (root), the gate on", ack.get("result") == 0)
    r = await ask(root, "list-yunos")
    check("root: list-yunos: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(root, "install-binary id=x content64=aGk=")
    check("root: install-binary passes the gate (a bad binary): %s" % r.get("comment"),
        runs(r) and r.get("result") == -1)
    for user in ("reader", "deployer", "center", "operator", "promoter", "configs", "console", "guarded", "scoped",
                 "cleaner", "counter", "nobody"):
        r = await ask(root, "command-agent service=authz command=set-user-pwd"
            " username=%s password=%s-secret" % (user, user))
        check("root: set-user-pwd of %s: %s" % (user, r.get("comment")), r.get("result") == 0)

    sessions = {}
    for user in ("reader", "deployer", "center", "operator", "promoter", "configs", "console", "guarded", "scoped",
                 "cleaner", "counter"):
        ws, ack = await session(user, user + "-secret")
        check("a session of %s with its password" % user, ack.get("result") == 0)
        sessions[user] = ws

    #   nobody has no role: it cannot even open a session
    ws, ack = await session("nobody", "nobody-secret")
    check("nobody (no role): its session is refused: %s" % ack.get("comment"),
        ack.get("result") == -1 and "has not authz" in (ack.get("comment") or ""))
    await ws.close()

    #   2. reader (agent-read): the reads, not what changes the node, nor
    #      the inner commands of other roles through command-agent
    ws = sessions["reader"]
    for line in ("help", "list-yunos", "list-binaries", "check-yunos", "snaps", "list-store-keys"):
        r = await ask(ws, line)
        check("reader: %s runs: %s" % (line, r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "get-global-trace", "__yuno__")
    check("reader: get-global-trace of __yuno__ runs: %s" % r.get("comment"), r.get("result") == 0)
    for line, dst in (("install-binary id=x content64=aGk=", "agent"),
                      ("read-file filename=/yuneta/agent/yuneta_agent.json", "agent"),
                      ("run-yuno id=nosuch", "agent"),
                      ("node-wrap-key", "agent"),
                      ("set-global-trace level=machine set=1", "__yuno__"),
                      ("command-agent service=authz command=users", "agent"),
                      ("stats-agent", "agent")):
        r = await ask(ws, line, dst)
        check("reader: %s refused: %s" % (line, r.get("comment")), refused(r))

    #   agent-read-copies (a child role of agent-read): command-yuno for the
    #   two lists of the copies of the stores, and for nothing else
    for line in ("service=archive_keeper command=list-copies", "service=copy_sender command=list-sources"):
        r = await ask(ws, "command-yuno id=nosuch " + line)
        check("reader: command-yuno %s passes (no yuno runs): %s" % (line, r.get("comment")),
            runs(r) and "Yuno not found" in (r.get("comment") or ""))
    for line in ("service=archive_keeper command=check-copy", "service=archive_keeper command=delete-copy",
                 "service=__yuno__ command=view-config"):
        r = await ask(ws, "command-yuno id=nosuch " + line)
        check("reader: command-yuno %s refused: %s" % (line, r.get("comment")), refused(r))

    #   3. deployer (agent-deploy only): what changes the node, not the
    #      reads of agent-read
    ws = sessions["deployer"]
    r = await ask(ws, "install-binary id=x content64=aGk=")
    check("deployer: install-binary passes the gate (a bad binary): %s" % r.get("comment"),
        runs(r) and r.get("result") == -1)
    #   it makes the private key of the node at its first call
    r = await ask(ws, "node-wrap-key")
    check("deployer: node-wrap-key runs (with no OpenSSL it says it): %s" % r.get("comment"),
        r.get("result") == 0 or "needs OpenSSL" in (r.get("comment") or ""))
    r = await ask(ws, "list-yunos")
    check("deployer: list-yunos refused (no agent-read): %s" % r.get("comment"), refused(r))
    r = await ask(ws, "command-yuno service=__root__ command=get-global-trace")
    check("deployer: command-yuno refused: %s" % r.get("comment"), refused(r))

    #   it stops a yuno to change it, and starts it again (7.42.3+)
    for line in ("kill-yuno id=nosuch", "run-yuno id=nosuch"):
        r = await ask(ws, line)
        check("deployer: %s passes the gate: %s" % (line, r.get("comment")), runs(r))
    r = await ask(ws, "disable-yuno id=nosuch")
    check("deployer: disable-yuno refused: %s" % r.get("comment"), refused(r))

    #   A snap goes through the commands of the treedb, which ask their own
    #   permissions: agent-deploy-store (a child role of agent-deploy) gives
    #   create and delete there, agent-read-store (of agent-read) read
    r = await ask(ws, "shoot-snap name=gate-test")
    check("deployer: shoot-snap runs: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(sessions["reader"], "snaps")
    check("reader: snaps shows it: %s" % [x.get("name") for x in r.get("data") or []],
        r.get("result") == 0 and "gate-test" in [x.get("name") for x in r.get("data") or []])
    r = await ask(sessions["reader"], "remove-snap name=gate-test")
    check("reader: remove-snap refused: %s" % r.get("comment"), refused(r))
    r = await ask(ws, "remove-snap name=gate-test")
    check("deployer: remove-snap runs: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "confirm-restart")
    check("deployer: confirm-restart passes the gate: %s" % r.get("comment"),
        r.get("result") == -1 and "no restart waits" in (r.get("comment") or ""))

    #   3b. promoter (two roles of the json file): the three commands of a
    #       promotion and nothing else
    ws = sessions["promoter"]
    for line in ("shoot-snap name=gate-promote", "find-new-yunos create=1", "deactivate-snap"):
        r = await ask(ws, line)
        check("promoter: %s passes: %s" % (line, r.get("comment")), runs(r))
    r = await ask(sessions["reader"], "snaps")
    check("promoter: its snap is there",
        "gate-promote" in [x.get("name") for x in r.get("data") or []])
    for line in ("install-binary id=x content64=aGk=", "activate-snap name=gate-promote",
                 "remove-snap name=gate-promote", "list-yunos"):
        r = await ask(ws, line)
        check("promoter: %s refused: %s" % (line, r.get("comment")), refused(r))
    #   back_to activates a snap: it asks that permission too
    r = await ask(ws, "deactivate-snap back_to=gate-promote confirm_within=5")
    check("promoter: deactivate-snap with back_to refused: %s" % r.get("comment"),
        r.get("result") == -403 and "no permission to 'activate-snap'" in (r.get("comment") or ""))

    #   3b2. configs (agent-deploy-configs, 7.45.0+): realms, configurations
    #        and the records of yunos, promoted with its snaps, and no binary
    ws = sessions["configs"]
    config64 = base64.b64encode(json.dumps({"__version__": "1", "__description__": "sandbox"}).encode()).decode()
    for line in ("create-realm id=c.prod.test realm_owner=t realm_role=prod realm_name=c realm_env=test"
                 " bind_ip=127.0.0.1",
                 "create-config id=nosuch.c content64=" + config64,
                 "shoot-snap name=gate-configs",
                 "deactivate-snap"):
        r = await ask(ws, line)
        check("configs: %s runs: %s" % (line.split(" content64")[0], r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "create-yuno realm_id=c.prod.test yuno_role=nosuch yuno_name=c")
    check("configs: create-yuno passes the gate (no binary of that role): %s" % r.get("comment"), runs(r))
    for line in ("install-binary id=x content64=aGk=", "run-yuno id=nosuch", "delete-config id=nosuch.c",
                 "activate-snap name=gate-configs", "open-console name=c process=cat cwd=/yuneta", "list-yunos"):
        r = await ask(ws, line)
        check("configs: %s refused: %s" % (line, r.get("comment")), refused(r))

    #   3b3. console (agent-console, 7.45.0+): it opens a console, types in
    #        it, lists and closes it. A console is a shell, so no other role
    #        gives it: not the ones of a deploy center either
    ws = sessions["console"]
    r = await ask(ws, "open-console name=c1 process=cat cwd=/yuneta")
    check("console: open-console runs: %s" % r.get("data"), r.get("result") == 0)
    r = await ask_tty(ws, "write-tty name=c1 content64=Ygo=", "EV_TTY_DATA")
    check("console: its keys reach the console, which answers", bool(r))
    r = await ask(ws, "list-consoles")
    check("console: list-consoles shows it: %s" % r.get("comment"),
        r.get("result") == 0 and "c1" in json.dumps(r.get("data")))
    for line in ("list-yunos", "install-binary id=x content64=aGk=", "run-yuno id=nosuch",
                 "command-yuno id=nosuch service=__yuno__ command=view-config"):
        r = await ask(ws, line)
        check("console: %s refused: %s" % (line, r.get("comment")), refused(r))
    r = await ask(sessions["center"], "open-console name=c2 process=cat cwd=/yuneta")
    check("center: open-console refused: %s" % r.get("comment"), refused(r))
    r = await ask(ws, "close-console name=c1")
    check("console: close-console runs: %s" % r.get("data"), r.get("result") == 0)

    #   3c. can-execute (7.42.3+): what the gate would say of each command,
    #       for the user that asks. Each answer is compared with the command
    #       itself; can-execute adds no ERROR of a refusal to the log
    #       (run_test.sh counts them)
    harmless = {
        "list-yunos": "list-yunos id=nosuch",
        "install-binary": "install-binary id=x content64=aGk=",
        "kill-yuno": "kill-yuno id=nosuch",
        "run-yuno": "run-yuno id=nosuch",
        "disable-yuno": "disable-yuno id=nosuch",
    }
    for user, granted in (
            ("reader", {"list-yunos"}),
            ("center", {"list-yunos", "install-binary", "kill-yuno", "run-yuno"})):
        ws = sessions[user]
        data = await can_execute(ws, ",".join(harmless))
        said = {x["command"] for x in data.get("commands") or [] if x["can_execute"]}
        check("%s: can-execute, the gate on, says %s" % (user, sorted(said)),
            data.get("username") == user and data.get("command_authz") is True
            and len(data["commands"]) == len(harmless) and said == granted)
        for name, line in harmless.items():
            r = await ask(ws, line)
            check("%s: %s does what can-execute said (%s): %s" % (
                user, name, name in said, r.get("comment")), runs(r) == (name in said))
    ws = sessions["center"]
    data = await can_execute(ws, "nosuch-command, LIST-YUNOS")
    check("center: can-execute of a command that the agent has not, and of a name in capitals: %s" % (
        data.get("commands"),), data.get("commands") == [
            {"command": "nosuch-command", "can_execute": False, "known": False},
            {"command": "LIST-YUNOS", "can_execute": True, "known": True}])
    data = await can_execute(ws, "")
    names = {x["command"]: x["can_execute"] for x in data.get("commands") or []}
    check("center: can-execute with no name: the %d commands of the agent, with no title" % len(names),
        len(names) > 100 and "" not in names and names.get("delete-yuno") is True
        and names.get("command-agent") is False)
    r = await ask(ws, "can-execute commands=command-yuno,COMMAND-YUNO,command-yuno inner_commands=help,help")
    rows = (r.get("data") or {}).get("commands") or []
    check("center: can-execute answers a repeated name once: %s" % (rows,),
        len(rows) == 1 and len(rows[0].get("inner_commands") or []) == 1)
    many = ",".join("c%d" % x for x in range(501))
    for line in ("commands=" + many, "commands=command-yuno inner_commands=" + many):
        r = await ask(ws, "can-execute " + line)
        check("center: can-execute of 501 names refused: %s" % r.get("comment"),
            r.get("result") == -1 and "too many names" in (r.get("comment") or "") and not r.get("data"))
    data = await can_execute(root, "command-agent,disable-yuno")
    check("root: can-execute: everything: %s" % (data.get("commands"),),
        [x["can_execute"] for x in data.get("commands") or []] == [True, True])
    r = await ask(sessions["deployer"], "can-execute commands=kill-yuno")
    check("deployer: can-execute refused (no agent-read): %s" % r.get("comment"), refused(r))

    #   4. operator (agent-operate and command-yuno of get-global-trace):
    #      the inner command decides
    ws = sessions["operator"]
    r = await ask(ws, "run-yuno id=nosuch")
    check("operator: run-yuno passes the gate: %s" % r.get("comment"), runs(r))
    r = await ask(ws, "command-yuno service=__root__ command=get-global-trace")
    check("operator: command-yuno of get-global-trace passes (no yuno runs): %s" % r.get("comment"),
        runs(r) and "Yuno not found" in (r.get("comment") or ""))
    r = await ask(ws, "command-yuno service=__root__ command=set-global-trace")
    check("operator: command-yuno of set-global-trace refused, naming it: %s" % r.get("comment"),
        refused(r) and "set-global-trace" in (r.get("comment") or ""))
    r = await ask(ws, "command-yuno service=__root__ command=GET-global-trace")
    check("operator: command-yuno of a name that is not plain (a capital) refused: %s" % r.get("comment"),
        refused(r) and "plain name" in (r.get("comment") or ""))
    r = await ask(ws, "install-binary id=x content64=aGk=")
    check("operator: install-binary refused: %s" % r.get("comment"), refused(r))

    #   5. guarded (command-yuno, with a deny by service) and scoped (a
    #      grant by service), with a yuno that runs: a service has several
    #      names in the yuno, the role names one. can-execute (7.44.5+)
    #      says it before, for the inner command and that name
    check("a yuno runs and answers root", await run_a_yuno(root))
    ws = sessions["guarded"]
    to_yuno = "command-yuno yuno_role=logcenter command=help"
    said = await can_send(ws, "help", "yuno_role=logcenter service=other")
    r = await ask(ws, to_yuno + " service=other")
    check("guarded: a service that is not denied: the yuno answers: %s" % r.get("comment"),
        runs(r) and "Service not found" in (r.get("comment") or ""))
    check("guarded: can-execute said so: %s" % said, said == [True])
    for name in ("service=logcenter", "service=LogCenter", "service=__yuno__", "service=__YUNO__",
                 "service=__root__", "service=__Root__", "service=x", "service=X",
                 "service=__default_service__", "", "service=Emailer"):
        said = await can_send(ws, "help", "yuno_role=logcenter " + name)
        r = await ask(ws, (to_yuno + " " + name).rstrip())
        check("guarded: %s refused: %s" % (name or "no service", r.get("comment")), refused(r))
        check("guarded: can-execute said so of %s: %s" % (name or "no service", said), said == [False])
    ws = sessions["scoped"]
    said = await can_send(ws, "help", "yuno_role=logcenter service=logcenter")
    r = await ask(ws, to_yuno + " service=logcenter")
    check("scoped: its service runs, and can-execute said so: %s" % said,
        r.get("result") == 0 and said == [True])
    for name in ("service=__yuno__", "service=x", ""):
        said = await can_send(ws, "help", "yuno_role=logcenter " + name)
        r = await ask(ws, (to_yuno + " " + name).rstrip())
        check("scoped: %s refused: %s" % (name or "no service", r.get("comment")), refused(r))
        check("scoped: can-execute said so of %s: %s" % (name or "no service", said), said == [False])

    #   5b. the statistics of that yuno (7.44.4+): who reads them cannot set
    #       them to zero, that is a permission of its own (reset-yuno-stats)
    stats = "stats-yuno yuno_role=logcenter"
    for user in ("reader", "counter"):
        r = await ask_stats(sessions[user], stats)
        check("%s: stats-yuno runs: %s" % (user, sorted(r.get("data") or {})[:3]),
            r.get("result") == 0 and "Error" in (r.get("data") or {}))
    for name in ("", "service=logcenter", "service=LogCenter", "service=__yuno__", "service=x",
                 "service=__default_service__"):
        said = await can_reset(sessions["reader"], "yuno_role=logcenter " + name)
        r = await ask_stats(sessions["reader"], (stats + " stats=__reset__ " + name).rstrip())
        check("reader: stats=__reset__ %s refused: %s" % (name or "(no service)", r.get("comment")),
            refused(r) and "reset-yuno-stats" in (r.get("comment") or ""))
        check("reader: can-execute said so of %s: %s" % (name or "(no service)", said), said is False)
    for name in ("", "service=logcenter"):
        said = await can_reset(sessions["counter"], "yuno_role=logcenter " + name)
        r = await ask_stats(sessions["counter"], (stats + " stats=__reset__ " + name).rstrip())
        check("counter: stats=__reset__ %s runs: %s" % (name or "(no service)", r.get("comment")),
            r.get("result") == 0 and "Error" in (r.get("data") or {}))
        check("counter: can-execute said so of %s: %s" % (name or "(no service)", said), said is True)
    for name in ("service=LogCenter", "service=__yuno__", "service=x", "service=__default_service__"):
        said = await can_reset(sessions["counter"], "yuno_role=logcenter " + name)
        r = await ask_stats(sessions["counter"], stats + " stats=__reset__ " + name)
        check("counter: stats=__reset__ %s refused: %s" % (name, r.get("comment")), refused(r))
        check("counter: can-execute said so of %s: %s" % (name, said), said is False)
    said = await can_reset(sessions["counter"], "id=nosuch")
    check("counter: can-execute of a yuno that is not there, with no service: %s" % said, said is False)
    r = await ask_stats(root, stats + " stats=__reset__")
    check("root: stats=__reset__ runs: %s" % r.get("comment"), r.get("result") == 0)

    #   5c. the summary of the errors: agent-read-log-summary (a child role
    #       of agent-read) shows it, agent-reset-log-counters sets it to
    #       zero, and each one does nothing else
    to_log = "command-yuno yuno_role=logcenter "
    log_params = "yuno_role=logcenter service=logcenter"
    said = await can_send(sessions["reader"], "display-summary,reset-counters,Display-summary", log_params)
    check("reader: can-execute of three inner commands, the last is not a plain name: %s" % said,
        said == [True, False, False])
    said = await can_send(root, "display-summary,reset-counters", log_params)
    check("root: can-execute of the two: %s" % said, said == [True, True])
    r = await ask(sessions["reader"], to_log + "service=logcenter command=display-summary")
    check("reader: display-summary runs: %s" % sorted(r.get("data") or {})[:3], r.get("result") == 0)
    for line in ("service=logcenter command=reset-counters", "service=logcenter command=tail",
                 "service=archive_keeper command=display-summary", "command=display-summary"):
        r = await ask(sessions["reader"], to_log + line)
        check("reader: command-yuno %s refused: %s" % (line, r.get("comment")), refused(r))
    r = await ask(sessions["cleaner"], to_log + "service=logcenter command=reset-counters")
    check("cleaner: reset-counters runs: %s" % r.get("comment"), r.get("result") == 0)
    for line in ("service=logcenter command=display-summary", "service=__yuno__ command=reset-counters"):
        r = await ask(sessions["cleaner"], to_log + line)
        check("cleaner: command-yuno %s refused: %s" % (line, r.get("comment")), refused(r))
    r = await ask(sessions["cleaner"], "list-yunos")
    check("cleaner: list-yunos refused: %s" % r.get("comment"), refused(r))

    #   6. center stops the yuno that runs and starts it again
    ws = sessions["center"]
    r = await ask(ws, "kill-yuno yuno_role=logcenter")
    check("center: kill-yuno of the yuno that runs: %s" % r.get("comment"), r.get("result") == 0)
    check("center: the yuno stopped", await wait_running(ws, False))
    said = [await can_send(sessions["guarded"], "help", "yuno_role=logcenter service=" + x) for x in ("other", "x")]
    check("guarded: can-execute says the same of a yuno that does not run: %s" % said,
        said == [[True], [False]])
    #   its channel is closed and its process can live some ms more: run-yuno
    #   launches no second one beside it. The sweep of the agent after the
    #   deactivate-snap of promoter can start it first ("already running")
    for i in range(300):    # up to 30 s
        r = await ask(ws, "run-yuno yuno_role=logcenter")
        if "alive but not connected" not in (r.get("comment") or ""):
            break
        await asyncio.sleep(0.1)
    check("center: run-yuno starts it again: %s" % r.get("comment"),
        r.get("result") == 0 or "already running" in (r.get("comment") or ""))
    check("center: the yuno runs", await wait_running(ws, True))

    #   7. a restart that nobody confirms: the agent goes back by itself, with
    #      the gate on too
    for line in ("shoot-snap name=gate-back", "deactivate-snap back_to=gate-back confirm_within=2"):
        r = await ask(ws, line)
        check("center: %s: %s" % (line, r.get("comment")), r.get("result") == 0)
    check("center: the one who asked is said: %s" % r.get("data"), (r.get("data") or {}).get("asked_by") == "center")
    for i in range(60):     # up to 6 s
        r = await ask(ws, "check-yunos")
        said = (r.get("data") or {}).get("restart_confirm") or {}
        if said.get("state") != "waiting":
            break
        await asyncio.sleep(0.1)
    check("center: not confirmed, it went back: %s" % said, said.get("state") == "went back")

    for ws in list(sessions.values()) + [root]:
        await ws.close()


asyncio.run(main())
if failures:
    print("%d check(s) failed" % len(failures))
    sys.exit(1)
sys.exit(0)
