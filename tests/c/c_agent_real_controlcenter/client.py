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
import socket
import struct
import subprocess
import sys
import time

HOST = "127.0.0.1"
AGENT_PORT = 1991
CC_PORT = 19997
LOGCENTER_PORT = 1992
WORK = sys.argv[1]
failures = []
udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)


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
        elif n < 65536:
            hdr = bytes([0x81, 0x80 | 126]) + struct.pack(">H", n)
        else:       # a binary
            hdr = bytes([0x81, 0x80 | 127]) + struct.pack(">Q", n)
        mask = os.urandom(4)
        key = int.from_bytes((mask * (n // 4 + 1))[:n], "big")
        self.w.write(hdr + mask + (int.from_bytes(payload, "big") ^ key).to_bytes(n, "big"))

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

    async def ask(self, line, service=None, secs=10, **parameters):
        kw = dict(parameters, __command__=line)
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


#
#   The errors of the node
#
async def run_logcenter(agent):
    """The real logcenter, as a yuno of the agent"""
    with open("/yuneta/agent/logcenter", "rb") as f:
        binary64 = base64.b64encode(f.read()).decode()
    config64 = base64.b64encode(json.dumps({
        "__version__": "1", "__description__": "sandbox",
        "global": {
            "logcenter.from": "a@example.com", "logcenter.to": "b@example.com",
            "logcenter.log_errors_period": 1000, "logcenter.send_summary_disabled": True,
        },
    }).encode()).decode()
    for cmd, kw in (
        ("create-realm", {"id": "w.prod.test", "realm_owner": "t", "realm_role": "prod",
            "realm_name": "w", "realm_env": "test", "bind_ip": "127.0.0.1"}),
        ("install-binary", {"id": "logcenter", "content64": binary64}),
        ("create-config", {"id": "logcenter.x", "content64": config64}),
        ("create-yuno", {"realm_id": "w.prod.test", "yuno_role": "logcenter", "yuno_name": "x",
            "must_play": True}),
        ("run-yuno", {"yuno_role": "logcenter"}),
    ):
        r = await agent.ask(cmd, secs=30, **kw)
        check("%s: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    # run-yuno of a must_play yuno answers twice: its run, and its play. Not
    # read here, the second one is taken as the answer of the next command
    r = await agent.recv_event(("EV_MT_COMMAND_ANSWER",), 30) or {}
    check("its play: %s" % r.get("comment"), r.get("result") == 0)


async def counted_errors(agent):
    """The yuno answers its statistics with an event of their own, and a
    refusal of the agent is the answer of a command"""
    agent.send("EV_MT_COMMAND", agent.service, "__command__",
        {"__command__": "stats-yuno yuno_role=logcenter"})
    r = await agent.recv_event(("EV_MT_STATS_ANSWER", "EV_MT_COMMAND_ANSWER"), 10) or {}
    data = r.get("data")
    return data.get("Error") if isinstance(data, dict) else None


sequence = 0


def log_error(msg):
    """An ERROR of a yuno of the node, as its udp log handler sends it"""
    global sequence
    body = json.dumps({"process": "gate^one", "msgset": "Test", "msg": msg})
    frame = "3%08X%s" % (sequence, body)
    sequence += 1
    frame += "%08X" % (sum(frame.encode()) & 0xFFFFFFFF)
    udp.sendto(frame.encode() + b"\0", (HOST, LOGCENTER_PORT))


async def told_error(cc, msg, secs):
    """The EV_NODE_ERRORS with that error, None if it does not come"""
    end = time.monotonic() + secs
    while time.monotonic() < end:
        kw = await cc.recv_event(("EV_NODE_ERRORS",), end - time.monotonic())
        if kw and msg in [e.get("msg") for e in kw.get("errors", [])]:
            return kw
    return None


async def errors_of_the_node(agent, cc, known):
    await run_logcenter(agent)
    got = await counted_errors(agent)
    check("logcenter plays: %s errors" % got, got == 0)
    cc.send("EV_NODE_ERRORS", "controlcenter", "__subscribing__", {
        "__config__": {}, "__global__": {}, "__filter__": {}})

    log_error("nobody tells it")
    kw = await told_error(cc, "nobody tells it", 4)
    check("log_errors_to_controlcenter off: nothing told: %s" % kw, kw is None)
    got = await counted_errors(agent)
    check("and logcenter counted it: %s" % got, got == 1)

    await write_attr(agent, "agent", "log_errors_to_controlcenter", 1)
    for i in range(3):
        log_error("it failed")
    kw = await told_error(cc, "it failed", 10) or {}
    row = ([e for e in kw.get("errors", []) if e.get("msg") == "it failed"] or [{}])[0]
    check("on: the control center publishes the error of its node: %s" % kw,
        kw.get("node_id") == known.get("id") and kw.get("hostname") == known.get("hostname") and
        [row.get(k) for k in ("yuno", "level", "msgset", "count")] == ["gate^one", "ERROR", "Test", 3])


CERT = "certificate_expires"    # the throwaway certificate of the sandbox: it lasts all the time
DISK = "disk_low"


async def alert_over_waits_for_its_email(agent, cc):
    """The alert of a yuno that is disabled is over at once for the control
    center, and it waits in the agent for its email. The agent does not look
    at it again and again meanwhile. The yuno plays: disable-yuno sends it its
    pause, and that is no ERROR in the log of the agent (run_test.sh)."""
    await write_attr(agent, "agent", "alert_delay", 120000)
    await write_attr(agent, "agent", "alert_to", "nobody@example.com")
    r = await agent.ask("command-yuno yuno_role=logcenter service=__yuno__ command=write-attr "
        "gobj_name=__yuno__ attribute=disk_alert_percent value=101")
    check("disk_alert_percent=101 of logcenter: %s" % r.get("comment"), r.get("result") == 0)
    got = await until(lambda: node_alerts(cc), lambda a: says(a, CERT, DISK, DISK), 20)
    check("the alert of a yuno: %s" % got, says(got, CERT, DISK, DISK))
    r = await agent.ask("disable-yuno yuno_role=logcenter", secs=30)
    check("disable-yuno: %s" % r.get("comment"), r.get("result") == 0)
    got = await until(lambda: node_alerts(cc), lambda a: says(a, CERT, DISK), 10)
    check("it is over with disable-yuno: %s" % got, says(got, CERT, DISK))
    await asyncio.sleep(2)

    log = os.path.join(WORK, "agent.log")
    begin = os.path.getsize(log)
    r = await agent.ask("set-global-trace level=timer set=1", "__yuno__")
    check("set-global-trace: %s" % r.get("comment"), r.get("result") == 0)
    await asyncio.sleep(4)
    r = await agent.ask("set-global-trace level=timer set=0", "__yuno__")
    check("set-global-trace, off: %s" % r.get("comment"), r.get("result") == 0)
    with open(log, "rb") as f:
        f.seek(begin)
        ticks = [line for line in f if b'"cc_alerts"' in line]
    check("nothing to tell, and the agent does not look: %d times" % len(ticks), len(ticks) == 0)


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

        await errors_of_the_node(agent, cc, known[0] if known else {})
        n = len(await agents(cc))
        check("the link is still there after the errors: %d" % n, n == 1)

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
        got = await until(lambda: counted_errors(agent), lambda n: n is not None, 20)
        check("logcenter is back in its agent: %s errors" % got, got == 4)
        log_error("it failed again")
        kw = await told_error(cc, "it failed again", 10)
        check("and its errors are told: %s" % kw, kw is not None)
        await alert_over_waits_for_its_email(agent, cc)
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


if __name__ == "__main__":   # c_agent_key_copies takes its helpers
    asyncio.run(main())
