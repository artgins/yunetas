#
#   The real agent and the real control center, both started here, and an
#   operator of each: a websocket client written by hand, so the test needs
#   no package beyond python. See README.md.
#
#   Usage: client.py <work dir>        (inside the sandbox of run_test.sh)
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import json
import os
import signal
import struct
import subprocess
import sys
import time

HOST = "127.0.0.1"
AGENT_PORT = 1991
CC_PORT = 19997
WORK = sys.argv[1]
failures = []


def check(what, ok):
    print(("ok    " if ok else "FAIL  ") + what, flush=True)
    if not ok:
        failures.append(what)
    return ok


def start(binary, config, log):
    with open(os.path.join(WORK, log), "ab") as f:
        return subprocess.Popen(
            [binary, "--config-file=" + config], stdout=f, stderr=f, cwd="/yuneta/agent")


def stop(process, what):
    process.send_signal(signal.SIGINT)
    try:
        code = process.wait(20)
    except subprocess.TimeoutExpired:
        process.kill()
        code = "none in 20 s"
    check("%s ends in order: exit code %s" % (what, code), code == 0)


class Peer:
    """An operator of a yuno: `role` and `service` are what it talks to"""

    def __init__(self, port, role, service):
        self.port, self.role, self.service = port, role, service

    def routing(self, service):
        return {
            "dst_yuno": "", "dst_role": self.role, "dst_service": service,
            "src_yuno": "x", "src_role": "ycommand", "src_service": "ycommand",
            "user": "yuneta", "host": "sandbox",
        }

    async def open(self):
        for i in range(300):    # the yuno is starting: up to 30 s
            try:
                self.r, self.w = await asyncio.open_connection(HOST, self.port)
                break
            except OSError:
                await asyncio.sleep(0.1)
        else:
            raise SystemExit("nobody listened on %s:%d" % (HOST, self.port))
        key = base64.b64encode(os.urandom(16)).decode()
        self.w.write((
            "GET / HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (HOST, self.port, key)
        ).encode())
        head = await asyncio.wait_for(self.r.readuntil(b"\r\n\r\n"), 10)
        if b" 101 " not in head.split(b"\r\n")[0]:
            raise SystemExit("no websocket upgrade: %r" % head[:80])
        self.send("EV_IDENTITY_CARD", self.service, "__identity__", {
            "yuno_role": "ycommand", "yuno_id": "", "yuno_name": "x", "yuno_tag": "",
            "yuno_version": "1", "yuno_release": "1", "yuneta_version": "",
            "playing": False, "pid": os.getpid(), "watcher_pid": 0,
            "jwt": "", "username": "yuneta", "launch_id": 0, "yuno_startdate": "",
            "id": "sandbox", "realm_id": "", "required_services": [],
        })
        kw = await self.recv_event(("EV_IDENTITY_CARD_ACK",), 10)
        if not kw or kw.get("result") != 0:
            raise SystemExit("the session on %d was refused: %s" % (self.port, kw))
        return self

    def send(self, event, service, msg_type, kw):
        kw["__md_iev__"] = {"ievent_gate_stack": [self.routing(service)], "__msg_type__": msg_type}
        if msg_type == "__command__":
            kw["__md_iev__"]["command_stack"] = [{"command": kw["__command__"], "kw": {}}]
        payload = json.dumps({"event": event, "kw": kw}).encode()
        n = len(payload)
        if n < 126:
            hdr = bytes([0x81, 0x80 | n])
        else:
            hdr = bytes([0x81, 0x80 | 126]) + struct.pack(">H", n)
        mask = os.urandom(4)
        self.w.write(hdr + mask + bytes(c ^ mask[i % 4] for i, c in enumerate(payload)))

    async def recv_event(self, events, secs):
        """The kw of the next of `events`; None at the end or at the time"""
        end = time.monotonic() + secs
        while time.monotonic() < end:
            try:
                b = await asyncio.wait_for(self.r.readexactly(2), end - time.monotonic())
                n = b[1] & 0x7f
                if n == 126:
                    n = struct.unpack(">H", await self.r.readexactly(2))[0]
                elif n == 127:
                    n = struct.unpack(">Q", await self.r.readexactly(8))[0]
                payload = await self.r.readexactly(n)
            except (asyncio.TimeoutError, asyncio.IncompleteReadError, ConnectionError):
                return None
            if (b[0] & 0x0f) != 0x1:
                continue
            iev = json.loads(payload)
            if iev.get("event") in events:
                return iev.get("kw", {})
        return None

    async def ask(self, line, service=None, secs=10):
        kw = {"__command__": line}
        if service:
            kw["service"] = service
        self.send("EV_MT_COMMAND", self.service, "__command__", kw)
        return await self.recv_event(("EV_MT_COMMAND_ANSWER",), secs) or {}

    def close(self):
        self.w.close()


async def until(ask, done, secs):
    """What `ask` answers, as soon as it is `done`, or the last one"""
    end = time.monotonic() + secs
    while True:
        got = await ask()
        if done(got) or time.monotonic() >= end:
            return got
        await asyncio.sleep(0.2)


async def node_alerts(cc):
    """The alerts of the nodes, as the control center says them of itself"""
    r = await cc.ask("view-attrs gobj_name=__yuno__ attribute=alerts", "__yuno__")
    alerts = [a for of_a_gobj in (r.get("data") or {}).values() for a in of_a_gobj]
    return sorted(a.get("detail", "") for a in alerts if a.get("why") == "node_alert")


async def agents(cc):
    return (await cc.ask("list-agents")).get("data") or []


async def nodes(cc):
    return (await cc.ask("list-nodes")).get("data") or []


async def write_attr(agent, gobj_name, attribute, value):
    r = await agent.ask("write-attr gobj_name=%s attribute=%s value=%s" % (
        gobj_name, attribute, value), "__yuno__")
    check("%s=%s: %s" % (attribute, value, r.get("comment")), r.get("result") == 0)


CERT = "certificate_expires"    # the throwaway certificate of the sandbox: it lasts all the time
DISK = "disk_low"


def says(alerts, *whys):
    return len(alerts) == len(whys) and all(
        any("(%s)" % why in a for a in alerts) for why in whys)


async def main():
    p_cc = start("/yuneta/agent/controlcenter", "/yuneta/agent/controlcenter.json", "cc.log")
    p_agent = None
    try:
        cc = await Peer(CC_PORT, "controlcenter", "controlcenter").open()
        r = await cc.ask("open-enrollment minutes=5 max_nodes=1")
        check("open-enrollment: %s" % r.get("comment"), r.get("result") == 0)

        #
        #   The node comes in by its key
        #
        p_agent = start("/yuneta/agent/yuneta_agent", "/yuneta/agent/yuneta_agent.json", "agent.log")
        agent = await Peer(AGENT_PORT, "yuneta_agent", "agent").open()
        here = await until(lambda: agents(cc), lambda got: len(got) == 1, 20)
        check("the agent is in session: %d" % len(here), len(here) == 1)
        known = await nodes(cc)
        check("its node was accepted by its key: %s" % [n.get("state") for n in known],
            [n.get("state") for n in known] == ["accepted"])
        host = known[0].get("hostname") if known else ""

        #
        #   A command goes down by the link, and its answer comes back
        #
        r = await cc.ask("command-agent agent_id=%s service=agent cmd2agent=ping" % host)
        check("command-agent, what the control center says: %s" % r.get("comment"), r.get("result") == 0)
        r = await cc.recv_event(("EV_MT_COMMAND_ANSWER",), 10) or {}
        check("command-agent, what the agent answers: %s" % r.get("comment"),
            r.get("result") == 0 and str(r.get("comment")).startswith("yuneta_agent^"))

        #
        #   The alerts of the node
        #
        got = await node_alerts(cc)
        check("alerts_to_controlcenter off: nothing told: %s" % got, got == [])
        await write_attr(agent, "agent", "alerts_to_controlcenter", 1)
        #   The agent looks at its certificates some 10 s after its start
        got = await until(lambda: node_alerts(cc), lambda a: says(a, CERT), 30)
        check("on: the control center says the alert of its node: %s" % got,
            says(got, CERT) and got[0].startswith("node '%s': yuneta_agent^" % host))
        await write_attr(agent, "__yuno__", "disk_alert_percent", 101)
        got = await until(lambda: node_alerts(cc), lambda a: says(a, CERT, DISK), 10)
        check("a new one: %s" % got, says(got, CERT, DISK))
        await write_attr(agent, "__yuno__", "disk_alert_percent", 0)
        got = await until(lambda: node_alerts(cc), lambda a: says(a, CERT), 10)
        check("it is over: %s" % got, says(got, CERT))
        n = len(await agents(cc))
        check("the link is still there: %d" % n, n == 1)

        #
        #   The node leaves and comes back
        #
        agent.close()
        stop(p_agent, "the agent")
        p_agent = None
        await until(lambda: agents(cc), lambda a: not a, 5)
        got = await node_alerts(cc)
        check("the node is gone: nobody said that its alert is over: %s" % got, says(got, CERT))
        p_agent = start("/yuneta/agent/yuneta_agent", "/yuneta/agent/yuneta_agent.json", "agent.log")
        agent = await Peer(AGENT_PORT, "yuneta_agent", "agent").open()
        here = await until(lambda: agents(cc), lambda a: len(a) == 1, 20)
        check("the node is back: %d" % len(here), len(here) == 1)
        await write_attr(agent, "__yuno__", "disk_alert_percent", 101)
        got = await until(lambda: node_alerts(cc), lambda a: says(a, CERT, DISK), 30)
        check("and tells its alerts, the attribute was saved: %s" % got, says(got, CERT, DISK))
        await write_attr(agent, "agent", "alerts_to_controlcenter", 0)
        got = await until(lambda: node_alerts(cc), lambda a: not a, 10)
        check("off: the control center says none: %s" % got, got == [])
        agent.close()
        cc.close()
    finally:
        if p_agent:
            stop(p_agent, "the agent")
        stop(p_cc, "the control center")
    for f in failures:
        print("FAILED: " + f, flush=True)
    raise SystemExit(1 if failures else 0)


asyncio.run(main())
