#
#   The configuration of a yuno, asked of the real agent in a sandbox (run
#   by run_test.sh). The yuno is a logcenter that never runs.
#
#   1. view-yuno-config and edit-yuno-config answer, each with its event,
#      the configuration of the yuno, as view-config does: ONE record, with
#      its content.
#   2. The configuration is the one that the yuno NAMES (its name_version):
#      a newer one, installed and not given to the yuno, changes nothing.
#   3. Refused, each with its reason: a yuno that is not there, more than
#      one yuno, and a yuno whose configuration is not there.
#   4. A yuno whose role and name are 80 bytes or more has its
#      configuration. Up to 7.44.5 the agent looked for its first 79 bytes.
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


async def request(ws, cmd, event, kw_cmd, secs=10):
    #   The answer of a request of the agent is an event of its own
    await ws.send(command(cmd, kw_cmd))
    got = await answers(ws, secs,
        lambda g: g[-1].get("event") in (event, "EV_MT_COMMAND_ANSWER"))
    return got[-1]["kw"] if got and got[-1].get("event") == event else {}


def config64(version, mark):
    return base64.b64encode(json.dumps({
        "__version__": version,
        "__description__": "sandbox",
        "global": {"logcenter.from": mark},
    }).encode()).decode()


def told(answer):
    #   (version, mark) of the one record of the answer
    data = answer.get("data")
    if not isinstance(data, list) or len(data) != 1:
        return None
    content = data[0].get("zcontent") or {}
    return (data[0].get("id"), data[0].get("version"),
        (content.get("global") or {}).get("logcenter.from"))


REQUESTS = (
    ("view-yuno-config", "EV_VIEW_YUNO_CONFIG"),
    ("edit-yuno-config", "EV_EDIT_YUNO_CONFIG"),
)


async def main():
    ws, ack = await session()
    check("a session of ycommand on 1991", ack.get("result") == 0)

    #   The agent runs its enabled yunos once, some 3 s after it starts
    #   (timerStBoot is 0.1 s in agent.json): the yunos are created after it
    await asyncio.sleep(5)
    with open(YUNO_BINARY, "rb") as f:
        content64 = base64.b64encode(f.read()).decode()
    for cmd, kw in (
        ("create-realm", {"id": "w.prod.test", "realm_owner": "t", "realm_role": "prod",
            "realm_name": "w", "realm_env": "test", "bind_ip": "127.0.0.1"}),
        ("install-binary", {"id": "logcenter", "content64": content64}),
        ("create-config", {"id": "logcenter.x", "content64": config64("1", "one@example.com")}),
        ("create-config", {"id": "logcenter.y", "content64": config64("1", "other@example.com")}),
        ("create-yuno", {"realm_id": "w.prod.test", "yuno_role": "logcenter", "yuno_name": "x"}),
        ("create-yuno", {"realm_id": "w.prod.test", "yuno_role": "logcenter", "yuno_name": "y"}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check("%s: %s" % (cmd, r.get("comment")), r.get("result") == 0)

    one = ("logcenter.x", "1", "one@example.com")
    r = await request(ws, "view-config", "EV_VIEW_CONFIG", {"id": "logcenter.x"})
    check("view-config: %s" % (told(r),), r.get("result") == 0 and told(r) == one)
    for cmd, event in REQUESTS:
        r = await request(ws, cmd, event, {"yuno_name": "x"})
        check("%s, as view-config: %s %s" % (cmd, r.get("comment"), told(r)),
            r.get("result") == 0 and told(r) == one)

    r = await ask(ws, "create-config",
        {"id": "logcenter.x", "content64": config64("2", "two@example.com")})
    check("create-config, a newer one: %s" % r.get("comment"), r.get("result") == 0)
    for cmd, event in REQUESTS:
        r = await request(ws, cmd, event, {"yuno_name": "x"})
        check("%s with a newer one installed, the one of the yuno: %s" % (cmd, told(r)),
            r.get("result") == 0 and told(r) == one)

    r = await ask(ws, "delete-config", {"id": "logcenter.y", "force": True})
    check("delete-config of the other yuno: %s" % r.get("comment"), r.get("result") == 0)
    for cmd, event in REQUESTS:
        for kw, why in (
            ({"yuno_name": "nope"}, "Yuno not found"),
            ({"yuno_role": "logcenter"}, "Select only one yuno"),
            ({"yuno_name": "y"}, "Configuration 'logcenter.y' version '1' not found"),
        ):
            r = await request(ws, cmd, event, kw)
            check("%s refused: %s" % (cmd, r.get("comment")),
                r.get("result") == -1 and why in (r.get("comment") or "")
                and not r.get("data"))

    name = "n" * 80
    for cmd, kw in (
        ("create-config", {"id": "logcenter." + name, "content64": config64("1", "long@example.com")}),
        ("create-yuno", {"realm_id": "w.prod.test", "yuno_role": "logcenter", "yuno_name": name}),
    ):
        r = await ask(ws, cmd, kw)
        check("%s with a name of 80 bytes: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    for cmd, event in REQUESTS:
        r = await request(ws, cmd, event, {"yuno_name": name})
        check("%s of a name of 80 bytes: %s %s" % (cmd, r.get("comment"), told(r)),
            r.get("result") == 0 and told(r) == ("logcenter." + name, "1", "long@example.com"))
    await ws.close()


asyncio.run(main())
print("%d failure(s)" % len(failures))
sys.exit(1 if failures else 0)
