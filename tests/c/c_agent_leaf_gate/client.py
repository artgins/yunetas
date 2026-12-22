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
import json
import os
import sys
import time

import websockets

URL = "ws://127.0.0.1:1991"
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


def command(line, service):
    kw = {
        "__command__": line,
        "__md_iev__": {
            "ievent_gate_stack": [routing("ycommand")],
            "__msg_type__": "__command__",
            "command_stack": [{"command": line, "kw": {}}],
        },
    }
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


async def ask(ws, line, dst_service="agent"):
    await ws.send(command(line, dst_service))
    got = await answers(ws, 10, lambda g: g[-1].get("event") == "EV_MT_COMMAND_ANSWER")
    return got[-1]["kw"] if got and got[-1].get("event") == "EV_MT_COMMAND_ANSWER" else {}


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


async def main():
    #   1. yuneta, a peer of the loopback, is root: it runs everything
    root, ack = await session()
    check("a session of yuneta (root), the gate on", ack.get("result") == 0)
    r = await ask(root, "list-yunos")
    check("root: list-yunos: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(root, "install-binary id=x content64=aGk=")
    check("root: install-binary passes the gate (a bad binary): %s" % r.get("comment"),
        runs(r) and r.get("result") == -1)
    for user in ("reader", "deployer", "operator", "promoter", "nobody"):
        r = await ask(root, "command-agent service=authz command=set-user-pwd"
            " username=%s password=%s-secret" % (user, user))
        check("root: set-user-pwd of %s: %s" % (user, r.get("comment")), r.get("result") == 0)

    sessions = {}
    for user in ("reader", "deployer", "operator", "promoter"):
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
    for line in ("help", "list-yunos", "list-binaries", "check-yunos", "snaps"):
        r = await ask(ws, line)
        check("reader: %s runs: %s" % (line, r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "get-global-trace", "__yuno__")
    check("reader: get-global-trace of __yuno__ runs: %s" % r.get("comment"), r.get("result") == 0)
    for line, dst in (("install-binary id=x content64=aGk=", "agent"),
                      ("read-file filename=/yuneta/agent/yuneta_agent.json", "agent"),
                      ("run-yuno id=nosuch", "agent"),
                      ("set-global-trace level=machine set=1", "__yuno__"),
                      ("command-agent service=authz command=users", "agent"),
                      ("stats-agent", "agent")):
        r = await ask(ws, line, dst)
        check("reader: %s refused: %s" % (line, r.get("comment")), refused(r))

    #   3. deployer (agent-deploy only): what changes the node, not the
    #      reads of agent-read
    ws = sessions["deployer"]
    r = await ask(ws, "install-binary id=x content64=aGk=")
    check("deployer: install-binary passes the gate (a bad binary): %s" % r.get("comment"),
        runs(r) and r.get("result") == -1)
    r = await ask(ws, "list-yunos")
    check("deployer: list-yunos refused (no agent-read): %s" % r.get("comment"), refused(r))
    r = await ask(ws, "command-yuno service=__root__ command=get-global-trace")
    check("deployer: command-yuno refused: %s" % r.get("comment"), refused(r))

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

    for ws in list(sessions.values()) + [root]:
        await ws.close()


asyncio.run(main())
if failures:
    print("%d check(s) failed" % len(failures))
    sys.exit(1)
sys.exit(0)
