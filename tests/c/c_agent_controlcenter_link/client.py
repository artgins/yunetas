#
#   The agent's link to the control center IN session: a control center
#   written in python on 127.0.0.1:19898, and operators on the agent's 1991
#   that send command-agent and stats-agent to service=controlcenter.
#
#   The control center is as little as it takes: TLS (the agent pins this
#   certificate; no client certificate is asked), tcp4h frames (a 4-byte
#   length in network order, the header included) holding ievents. It acks
#   the identity card of the agent's link and answers each request with its
#   routing reversed, as a C_IEVENT_SRV does: the answer goes to the
#   `src_service` the request came from. The operators are websocket
#   clients written by hand, so the test needs no package beyond python.
#
#   1. Each line is answered with what the control center said. Up to
#      7.30.26 the request went up with the operator's channel of the agent
#      ("input-0") as its `src_service`, which is no service: the link
#      dropped the answer ("service of the event not found, event dropped")
#      and the operator waited for its timeout.
#   2. A user with a password and a role for the service `agent` only
#      (bob) sends an EV_MT_COMMAND_ANSWER and an EV_MT_STATS_ANSWER to
#      `agent` naming the link in `__md_iev__.agent_requester`: the control
#      center gets neither (after 58647f485 the agent sent both on, with its
#      own identity). Then three answers to a `dst_service` that is no
#      requester, and the control center one to an `agent_requester` that
#      is none: each is dropped with a WARNING of the agent (with a brake),
#      not an ERROR "child not found".
#   3. An operator asks the control center and leaves before the answer;
#      another session takes its channel of the agent (the same `input-N`)
#      and asks too: it gets its own answer, never the first one's.
#   A console the control center opens through the link (open-console,
#   write-tty, close-console), and a read-file: their open, output, close
#   and answer go up the link, as they did before the agent sent its
#   console events with EV_SEND_IEV.
#   A console the control center opens that floods (`yes`) while the
#   control center is away (does not read) three times
#   `console_pause_timeout` (3 s in agent.json): the console pauses for the
#   link, the agent's memory stays bounded, and the console waits for it
#   (the link opened it and is alone on it: it freezes only itself); when
#   the control center reads again the console goes on. A session that
#   joins it and does not read IS taken off (ONE WARNING): it would stop
#   the control center. Up to 7.30.26 the agent grew until it aborted;
#   before the fix the console was closed at the deadline.
#   A console the control center reads slowly but steadily over its TLS
#   link (the sandbox's loopback to the control center slowed down with
#   `tc`, and small send buffers), with a session joined that reads at
#   once: the link is not taken off, four deadlines long. Before the fix
#   the progress of a pause was C_TCP's txMsgs, never counted on TLS: the
#   link was taken off at its first deadline and the console closed.
#   4. The control center sends EV_PLAY_YUNO, then an order, EV_PAUSE_YUNO
#      and two bytes of the next order in one write, then 40 orders more:
#      both are refused (ack -1), every order is answered, the link and the
#      1991 stay. Up to 7.30.26 the pause stopped the link inside its own
#      action: SIGSEGV, or an agent nobody could reach any more.
#   A console the control center opens writes while the link is down: the
#   agent says it once (an INFO "requester gone"), not per chunk as up to
#   7.30.26, and the console writes up the link again when it reconnects.
#   Another one, paused for the link when it drops, is released at the
#   drop (the link's queue is gone with the connection), lives across the
#   10 s the link is down, and writes up the new connection. And the
#   console of a session that does not read, joined by the control center
#   just before its link drops, lives the 10 s the link is down: a link
#   that is down is no route that session freezes (before the fix the
#   session was taken off, and the console closed, within
#   console_pause_timeout of the join); when the session reads it writes
#   up the link too.
#   The alerts of the node (alerts_to_controlcenter): off, the agent tells
#   none, and its card says so. On, it sends all the ones that last, again at
#   each change and in each session, and an empty list when it is off again.
#   5. The control center sends orders while the agent stops (SIGINT).
#
#   Usage: client.py <cert> <key> <port>
#   Exit 0 when every check passed.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import json
import os
import signal
import ssl
import struct
import subprocess
import sys
import time

HOST = "127.0.0.1"
PORT = 1991
CC_ANSWER = "the control center answers"
HELD_ANSWER = "the answer of the session that left"
FORGED = "forged by a session"
failures = []
requests = []           # (event, src_service, agent_requester) the control center got
cards = []              # the identity cards of the agent's link
told_alerts = []        # (number of the session of the link, its alerts) of each EV_NODE_ALERTS
answers_up = []         # answers that reached the control center from the agent
held = []               # the routing of a request whose answer waits
cc_writer = []
cc_reading = None       # an asyncio.Event made in main(); cleared: the control center does not read
RSS_CAP_MB = 300        # a run that grows more is a failure, and stops there
RSS_BOUND_MB = 160      # what the agent may grow while the control center does not read
flood_answers = {}      # cc_order -> result of the orders the control center sends
pause_answers = {}      # cc_pause_order -> result of the orders sent around a pause
play_pause_acks = []    # (event, result, comment) of the agent's acks of a play / pause
link_frames = []        # (event, kw) of what comes back of a console or a request of the control center
FLOODING = ("t4", "tslow", "t6", "tj")    # consoles that flood: their output is counted, not kept
flood_bytes = {}        # console -> bytes of its output that reached the control center
FLOOD = 300             # orders the control center sends while the agent stops
SLOW_RATE = 100000      # bytes/s the control center takes of a console, over TLS (yes writes far faster)
PEER_POINTER = 1094795585     # 0x41414141: what a peer writes where the agent keeps a pointer


def check(what, ok):
    print(("ok    " if ok else "FAIL  ") + what, flush=True)
    if not ok:
        failures.append(what)


def reverse(md):
    """The routing of an answer: the request's, its source made its destination"""
    md = json.loads(json.dumps(md))
    top = md["ievent_gate_stack"][0]
    top["dst_yuno"], top["dst_role"], top["dst_service"] = (
        top.get("src_yuno", ""), top.get("src_role", ""), top.get("src_service", ""))
    top["src_yuno"], top["src_role"], top["src_service"] = "cc", "controlcenter", "controlcenter"
    md["__msg_type__"] = "__answer__"
    return md


def tcp4h(iev):
    b = json.dumps(iev).encode()
    return struct.pack("!I", len(b) + 4) + b


def cc_answer(event, md, comment):
    answer = "EV_MT_COMMAND_ANSWER" if event == "EV_MT_COMMAND" else "EV_MT_STATS_ANSWER"
    return tcp4h({"event": answer, "kw": {"result": 0, "comment": comment,
        "schema": None, "data": None, "__md_iev__": reverse(md)}})


async def control_center(r, w, in_session):
    cc_writer.append(w)
    while True:
        await cc_reading.wait()
        try:
            n = struct.unpack("!I", await r.readexactly(4))[0] - 4
            iev = json.loads(await r.readexactly(n))
        except (asyncio.IncompleteReadError, ConnectionError, ssl.SSLError):
            return
        event = iev.get("event")
        md = iev.get("kw", {}).get("__md_iev__", {})
        if event == "EV_TTY_DATA" and data_name(iev.get("kw", {})) in FLOODING:
            name = data_name(iev["kw"])
            flood_bytes[name] = flood_bytes.get(name, 0) + len(
                (iev["kw"].get("data") or {}).get("content64") or "") * 3 // 4
            continue
        if event == "EV_IDENTITY_CARD":
            cards.append(iev.get("kw", {}))
            ack = {"result": 0, "comment": "", "data": {}, "__md_iev__": reverse(md)}
            if len(cc_writer) > 1:      # in its first session it is an old one
                ack["takes_node_alerts"] = True
            w.write(tcp4h({"event": "EV_IDENTITY_CARD_ACK", "kw": ack}))
            in_session.set()
        elif event in ("EV_MT_COMMAND", "EV_MT_STATS"):
            top = md.get("ievent_gate_stack", [{}])[0]
            requests.append((event, top.get("src_service"), md.get("agent_requester")))
            if "hold-me" in (iev["kw"].get("__command__") or iev["kw"].get("__stats__") or ""):
                held.append((event, md))
                continue
            while held:
                h_event, h_md = held.pop(0)
                w.write(cc_answer(h_event, h_md, HELD_ANSWER))
            w.write(cc_answer(event, md, CC_ANSWER))
        elif "cc_order" in md:
            flood_answers[md["cc_order"]] = iev.get("kw", {}).get("result")
        elif "cc_pause_order" in md:
            pause_answers[md["cc_pause_order"]] = iev.get("kw", {}).get("result")
        elif "cc_link_order" in md or event in ("EV_TTY_OPEN", "EV_TTY_DATA", "EV_TTY_CLOSE"):
            #   The events of a console carry only the routing of the
            #   request that opened it, not the marker of the control center
            link_frames.append((event, iev.get("kw", {})))
        elif event == "EV_NODE_ALERTS":
            #   A control center closes the channel of a frame with no routing
            if not md.get("ievent_gate_stack"):
                print("EV_NODE_ALERTS with no routing: channel closed", flush=True)
                w.close()
                continue
            told_alerts.append((len(cc_writer), iev.get("kw", {}).get("alerts")))
        elif event in ("EV_PLAY_YUNO_ACK", "EV_PAUSE_YUNO_ACK"):
            kw = iev.get("kw", {})
            play_pause_acks.append((event, kw.get("result"), kw.get("comment")))
        else:
            answers_up.append((event, iev.get("kw", {}).get("comment")))


def routing(src_role, dst_service="agent"):
    return {
        "dst_yuno": "", "dst_role": "yuneta_agent", "dst_service": dst_service,
        "src_yuno": "", "src_role": src_role, "src_service": "cli",
        "user": "yuneta", "host": "sandbox",
    }


def card(username="yuneta", password=""):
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
    return {"event": "EV_IDENTITY_CARD", "kw": kw}


def command(line, dst_service="agent"):
    return {"event": "EV_MT_COMMAND", "kw": {
        "__command__": line,
        "__md_iev__": {
            "ievent_gate_stack": [routing("ycommand", dst_service)],
            "__msg_type__": "__command__",
            "command_stack": [{"command": line, "kw": {}}],
        },
    }}


def forged_answer(event, dst_service, agent_requester=None, temp=None):
    md = {
        "ievent_gate_stack": [routing("ycommand", dst_service)],
        "__msg_type__": "__answer__",
    }
    if agent_requester is not None:
        md["agent_requester"] = agent_requester
    kw = {"result": 0, "comment": FORGED, "schema": None, "data": None, "__md_iev__": md}
    if temp is not None:
        kw["__temp__"] = temp
    return {"event": event, "kw": kw}


def cc_frame(event, md_extra=None, temp=None, result=0):
    """What the control center sends to the agent (dst_service `agent`)"""
    md = {
        "ievent_gate_stack": [{
            "dst_yuno": "", "dst_role": "yuneta_agent", "dst_service": "agent",
            "src_yuno": "cc", "src_role": "controlcenter", "src_service": "controlcenter"}],
        "__msg_type__": "__answer__",
    }
    md.update(md_extra or {})
    kw = {"result": result, "comment": "of the control center", "schema": None, "data": None,
        "__md_iev__": md}
    if temp is not None:
        kw["__temp__"] = temp
    return tcp4h({"event": event, "kw": kw})


def cc_order(n, mark="cc_order"):
    """An order of the control center to the agent"""
    return tcp4h({"event": "EV_MT_COMMAND", "kw": {
        "__command__": "list-yunos",
        "__md_iev__": {
            "ievent_gate_stack": [{
                "dst_yuno": "", "dst_role": "yuneta_agent", "dst_service": "agent",
                "src_yuno": "cc", "src_role": "controlcenter", "src_service": "controlcenter",
                "user": "yuneta", "host": "cc"}],
            "__msg_type__": "__command__",
            mark: n,
        }}})


def cc_command(cmd, kw_cmd):
    """A command of the control center to the agent, with its parameters
    in the kw; what comes back of it carries `cc_link_order`"""
    kw = {
        "__command__": cmd,
        "__md_iev__": {
            "ievent_gate_stack": [{
                "dst_yuno": "", "dst_role": "yuneta_agent", "dst_service": "agent",
                "src_yuno": "cc", "src_role": "controlcenter", "src_service": "controlcenter",
                "user": "yuneta", "host": "cc"}],
            "__msg_type__": "__command__",
            "cc_link_order": cmd,
        }}
    kw.update(kw_cmd)
    return tcp4h({"event": "EV_MT_COMMAND", "kw": kw})


async def link_frames_until(done, secs):
    end = time.monotonic() + secs
    while not done() and time.monotonic() < end:
        await asyncio.sleep(0.02)
    return done()


def link_events(event):
    return [kw for e, kw in link_frames if e == event]


def cc_play_pause(event):
    """EV_PLAY_YUNO / EV_PAUSE_YUNO of the control center: an event the
    link takes itself (a public event of every C_IEVENT_CLI)"""
    return tcp4h({"event": event, "kw": {
        "__md_iev__": {
            "ievent_gate_stack": [{
                "dst_yuno": "", "dst_role": "yuneta_agent", "dst_service": "agent",
                "src_yuno": "cc", "src_role": "controlcenter", "src_service": "controlcenter",
                "user": "yuneta", "host": "cc"}],
            "__msg_type__": "__message__",
        }}})


def agent_pid():
    """The agent of the sandbox (a pid namespace of its own)"""
    for d in os.listdir("/proc"):
        if d.isdigit():
            try:
                with open("/proc/%s/comm" % d) as f:
                    if f.read().strip() == "yuneta_agent":
                        return int(d)
            except OSError:
                pass
    return 0


class Peer:
    """A websocket client written by hand: no third-party package"""

    async def open(self):
        for i in range(300):    # the agent is starting: up to 30 s
            try:
                self.r, self.w = await asyncio.open_connection(HOST, PORT)
                break
            except OSError:
                await asyncio.sleep(0.1)
        else:
            raise SystemExit("the agent never listened on %s:%d" % (HOST, PORT))
        key = base64.b64encode(os.urandom(16)).decode()
        self.w.write((
            "GET / HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (HOST, PORT, key)
        ).encode())
        head = await asyncio.wait_for(self.r.readuntil(b"\r\n\r\n"), 10)
        if b" 101 " not in head.split(b"\r\n")[0]:
            raise SystemExit("no websocket upgrade: %r" % head[:80])
        return self

    @staticmethod
    def frame(opcode, payload):
        n = len(payload)
        b0 = 0x80 | opcode
        if n < 126:
            hdr = bytes([b0, 0x80 | n])
        elif n < 65536:
            hdr = bytes([b0, 0x80 | 126]) + struct.pack(">H", n)
        else:
            hdr = bytes([b0, 0x80 | 127]) + struct.pack(">Q", n)
        mask = os.urandom(4)
        return hdr + mask + bytes(c ^ mask[i % 4] for i, c in enumerate(payload))

    def send(self, iev):
        self.w.write(self.frame(0x1, json.dumps(iev).encode()))

    async def recv(self, secs):
        """The next text frame as json; None at a Close, at the end or at the time"""
        try:
            b = await asyncio.wait_for(self.r.readexactly(2), secs)
            n = b[1] & 0x7f
            if n == 126:
                n = struct.unpack(">H", await self.r.readexactly(2))[0]
            elif n == 127:
                n = struct.unpack(">Q", await self.r.readexactly(8))[0]
            payload = await self.r.readexactly(n)
        except (asyncio.TimeoutError, asyncio.IncompleteReadError, ConnectionError):
            return None
        if (b[0] & 0x0f) != 0x1:
            return None
        return json.loads(payload)

    async def answers(self, secs):
        """Every answer (command or stats) that comes within `secs`"""
        got = []
        end = time.monotonic() + secs
        while time.monotonic() < end:
            iev = await self.recv(end - time.monotonic())
            if iev is None:
                break
            if iev.get("event") in ("EV_MT_COMMAND_ANSWER", "EV_MT_STATS_ANSWER"):
                got.append(iev["kw"])
        return got

    async def ask(self, line, secs=5, dst_service="agent"):
        self.send(command(line, dst_service))
        end = time.monotonic() + secs
        while time.monotonic() < end:
            iev = await self.recv(end - time.monotonic())
            if iev is None:
                return None
            if iev.get("event") in ("EV_MT_COMMAND_ANSWER", "EV_MT_STATS_ANSWER"):
                return iev["kw"]
        return None

    async def closed(self, secs):
        """TRUE when the agent ends the connection within `secs`"""
        end = time.monotonic() + secs
        while time.monotonic() < end:
            try:
                data = await asyncio.wait_for(self.r.read(65536), end - time.monotonic())
            except asyncio.TimeoutError:
                return False
            except ConnectionError:
                return True
            if not data:
                return True
        return False

    def close(self):
        self.w.close()


async def session(username="yuneta", password=""):
    p = await Peer().open()
    p.send(card(username, password))
    end = time.monotonic() + 10
    while time.monotonic() < end:
        iev = await p.recv(end - time.monotonic())
        if iev is None:
            break
        if iev.get("event") == "EV_IDENTITY_CARD_ACK":
            return p if iev["kw"].get("result") == 0 else None
    return None


def rss_mb(pid):
    try:
        with open("/proc/%d/status" % pid) as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return int(line.split()[1]) // 1024
    except OSError:
        pass
    return -1


def data_name(kw):
    data = kw.get("data")
    return data.get("name") if isinstance(data, dict) else None


def tty_events(event, name):
    return [kw for kw in link_events(event) if data_name(kw) == name]


async def console_routes(op, name):
    r = (await op.ask("list-consoles")) or {}
    console = (r.get("data") or {}).get(name)
    return None if console is None else list((console.get("routes") or {}))


async def flood_not_read_by_the_link(op):
    """A console of the control center floods (`yes`) and the control
    center is away (it does not read) longer than console_pause_timeout"""
    pid = agent_pid()
    w = cc_writer[-1]
    rss0 = rss_mb(pid)
    w.write(cc_command("open-console", {"name": "t4", "process": "yes", "cwd": "/yuneta"}))
    await w.drain()
    await link_frames_until(lambda: flood_bytes.get("t4"), 5)
    cc_reading.clear()
    peak = rss0
    t0 = time.monotonic()
    while time.monotonic() - t0 < 9:   # three times console_pause_timeout
        await asyncio.sleep(0.25)
        rss = rss_mb(pid)
        if rss < 0:
            break
        peak = max(peak, rss)
        if peak - rss0 > RSS_CAP_MB:
            break
    routes = await console_routes(op, "t4")
    print("flood by the link: the agent from %d to %d MB (peak)" % (rss0, peak), flush=True)
    check("flood by the link: the agent lives",
        rss_mb(pid) > 0 and ((await op.ask("help cmd=list-yunos")) or {}).get("result") == 0)
    check("flood by the link: the agent's memory stays bounded: +%d MB (bound %d MB)" % (
            peak - rss0, RSS_BOUND_MB),
        peak - rss0 < RSS_BOUND_MB)
    check("flood by the link: the console waits for the control center away 9 s: %s" % routes,
        routes is not None and len(routes) == 1)
    n_bytes = flood_bytes.get("t4", 0)
    cc_reading.set()
    check("flood by the link: it writes up the link again when the control center reads",
        await link_frames_until(lambda: flood_bytes.get("t4", 0) > n_bytes + 1000000, 15))

    #   A session that joins it and does not read is taken off: it would
    #   stop the control center
    s = await session()
    check("flood by the link: a session to join it", s is not None)
    if s is None:
        return
    s.send(command("open-console name=t4 process=yes cwd=/yuneta"))
    end = time.monotonic() + 20
    routes = None
    while time.monotonic() < end:
        await asyncio.sleep(0.5)
        routes = await console_routes(op, "t4")
        if routes is not None and len(routes) == 1:
            break
    check("flood by the link: the session that joined and does not read is taken off: %s" % routes,
        routes is not None and len(routes) == 1)
    s.close()
    w = cc_writer[-1]
    w.write(cc_command("close-console", {"name": "t4"}))
    check("flood by the link: close-console finds it, and its close goes up the link",
        await link_frames_until(lambda: tty_events("EV_TTY_CLOSE", "t4"), 10))


def slow_link(on):
    """What the agent sends to the control center (the sandbox's loopback,
    to port 19898) at SLOW_RATE, as a link far away: a token bucket on a
    band of its own, so nothing else is slowed. "" when done."""
    if on:
        cmds = (
            "tc qdisc add dev lo root handle 1: prio bands 4",
            # 100 KB/s and latency 1s: slow, but a socket write completes well
            # within console_pause_timeout (3 s here). At 30 KB/s a drop of the
            # bucket (latency 500ms) and TCP's retransmission backoff, or a deep
            # bucket (10s), held the link still past the deadline on a loaded machine
            "tc qdisc add dev lo parent 1:4 handle 40: tbf rate %dbit burst 16kb latency 1s" % (
                SLOW_RATE * 8),
            "tc filter add dev lo protocol ip parent 1:0 prio 1 u32 match ip dport 19898 0xffff flowid 1:4",
        )
    else:
        cmds = ("tc qdisc del dev lo root",)
    for c in cmds:
        r = subprocess.run(c.split(), capture_output=True, text=True)
        if r.returncode != 0:
            return "%s: %s" % (c, r.stderr.strip())
    return ""


async def slow_reader_on_the_link(op):
    """The control center reads its console slowly but steadily over TLS,
    while a session that joined it reads at once: the link is not taken
    off. Up to the fix the progress of a pause was the transport's
    txMsgs, never counted on TLS: the link was taken off at its first
    deadline and the console closed."""
    w = cc_writer[-1]
    w.write(cc_command("open-console", {"name": "tslow", "process": "yes", "cwd": "/yuneta"}))
    await w.drain()
    await link_frames_until(lambda: flood_bytes.get("tslow"), 5)
    s = await session()
    check("slow link: a session that joins and reads", s is not None)
    if s is None:
        return
    s.send(command("open-console name=tslow process=yes cwd=/yuneta"))
    got = [0]

    async def spectator():
        while True:
            iev = await s.recv(30)
            if iev is None:
                return
            if iev.get("event") == "EV_TTY_DATA":
                got[0] += 1

    task = asyncio.ensure_future(spectator())
    slow = slow_link(True)
    check("slow link: the link to the control center slowed down (tc): %s" % slow, slow == "")
    n0 = flood_bytes.get("tslow", 0)
    t0 = time.monotonic()
    await asyncio.sleep(12)     # four times console_pause_timeout
    elapsed = time.monotonic() - t0
    n_bytes = flood_bytes.get("tslow", 0) - n0
    routes = await console_routes(op, "tslow")
    slow_link(False)
    print("slow link: the control center took %d bytes in %.1f s, the session %d frames" % (
        n_bytes, elapsed, got[0]), flush=True)
    check("slow link: the control center got its output slowly but steadily (%d B/s)" % (
            n_bytes / elapsed),
        0 < n_bytes / elapsed < 2 * SLOW_RATE)
    check("slow link: the console and both its routes stay: %s" % routes,
        routes is not None and len(routes) == 2)
    task.cancel()
    s.close()
    w = cc_writer[-1]
    w.write(cc_command("close-console", {"name": "tslow"}))
    check("slow link: its close goes up the link",
        await link_frames_until(lambda: tty_events("EV_TTY_CLOSE", "tslow"), 30))


async def told_until(done, secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        if told_alerts and done(*told_alerts[-1]):
            return True
        await asyncio.sleep(0.05)
    return False


async def write_attr(op, gobj_name, attribute, value):
    r = await op.ask("command-agent service=__yuno__ command=write-attr gobj_name=%s attribute=%s value=%s" % (
        gobj_name, attribute, value))
    check("%s=%s: %s" % (attribute, value, (r or {}).get("comment")), bool(r) and r.get("result") == 0)


def whys(alerts):
    return sorted(a.get("why") for a in alerts)


#   The certificate of the sandbox is of 2 days: its alert lasts all the time
CERT = ["certificate_expires"]
CERT_AND_DISK = ["certificate_expires", "disk_low"]


async def tells_nothing_to_an_old_control_center(op):
    """In the first session of the link: the ack does not say
    takes_node_alerts, and such a control center closes the channel of an
    event it does not know (one WARNING, run_test.sh)"""
    check("the card says that the node does not tell its alerts: %s" % cards[-1].get("tells_alerts"),
        cards[-1].get("tells_alerts") is False)
    await write_attr(op, "agent", "alerts_to_controlcenter", 1)
    await asyncio.sleep(2)
    await write_attr(op, "__yuno__", "disk_alert_percent", 101)
    await asyncio.sleep(3)
    check("an old control center is told nothing: %s" % told_alerts, told_alerts == [])


async def tells_its_alerts(op):
    """In the second session of the link, with a control center that takes them"""
    n = len(cc_writer)
    check("the card says that the node tells its alerts: %s" % cards[-1].get("tells_alerts"),
        cards[-1].get("tells_alerts") is True)
    ok = await told_until(lambda s, a: s == n and whys(a) == CERT_AND_DISK, 5)
    check("the alerts that last are told: %s" % told_alerts, ok)
    row = ([a for a in told_alerts[-1][1] if a.get("why") == "disk_low"] if told_alerts else [{}])[0]
    check("its yuno, its kind and its text, and nobody's address: %s" % row,
        row.get("yuno", "").startswith("yuneta_agent^") and row.get("kind") == "alert"
        and row.get("detail", "").startswith("less than 101% free")
        and sorted(row) == ["detail", "gobj", "id", "kind", "since", "why", "yuno"])
    await write_attr(op, "__yuno__", "disk_alert_percent", 0)
    ok = await told_until(lambda s, a: whys(a) == CERT, 5)
    check("one is over: it is not in the list: %s" % told_alerts[1:], ok)
    await write_attr(op, "__yuno__", "disk_alert_percent", 101)
    ok = await told_until(lambda s, a: whys(a) == CERT_AND_DISK, 5)
    check("again: %s" % told_alerts[2:], ok)
    check("each change once: %d" % len(told_alerts), len(told_alerts) == 3)
    await write_attr(op, "agent", "alerts_to_controlcenter", 0)
    ok = await told_until(lambda s, a: a == [], 5)
    check("off: an empty list is told: %s" % told_alerts[3:], ok)
    n = len(told_alerts)
    await write_attr(op, "__yuno__", "disk_alert_percent", 0)
    await asyncio.sleep(3)
    check("off: nothing told: %d, %d" % (n, len(told_alerts)), len(told_alerts) == n)


async def link_lost_alerts(op):
    """The alerts link_lost of the agent itself, about its link with the control center"""
    r = (await op.ask("list-alerts")) or {}
    return [a for a in r.get("data") or [] if a.get("why") == "link_lost"]


async def console_while_the_link_is_down(op, in_session):
    """A console of the control center writes while its link is down, and
    another one floods and is paused for the link when it drops. And the
    control center joins the console of a session that does not read just
    before its link drops: a link that is down is no route frozen by that
    session, so the console waits for it as long as the link is down
    (before the fix the session was taken off, and its console and process
    with it, within console_pause_timeout of the join)"""
    owner = await session()
    check("joined by the link: a session that opens a console and does not read", owner is not None)
    if owner is None:
        return
    owner.send(command("open-console name=tj process=yes cwd=/yuneta"))
    end = time.monotonic() + 10
    owner_paused = False
    while time.monotonic() < end and not owner_paused:
        await asyncio.sleep(0.2)
        r = (await op.ask("list-consoles")) or {}
        owner_paused = any(rt.get("pause") for rt in
            (((r.get("data") or {}).get("tj") or {}).get("routes") or {}).values())
    check("joined by the link: the session holds its console paused", owner_paused)
    w = cc_writer[-1]
    w.write(cc_command("open-console", {"name": "t5", "process": "bash", "cwd": "/yuneta"}))
    w.write(cc_command("write-tty", {"name": "t5", "content64": base64.b64encode(
        b"while true; do echo TICK; sleep 0.01; done\n").decode()}))
    await link_frames_until(lambda: "TICK" in b"".join(
        base64.b64decode((kw.get("data") or {}).get("content64") or "")
        for kw in tty_events("EV_TTY_DATA", "t5")).decode(errors="replace"), 5)
    w.write(cc_command("open-console", {"name": "t6", "process": "yes", "cwd": "/yuneta"}))
    await link_frames_until(lambda: flood_bytes.get("t6"), 5)
    cc_reading.clear()
    w.write(cc_command("open-console", {"name": "tj", "process": "yes", "cwd": "/yuneta"}))
    #   The link holds t6 paused (its queue fills while the control center
    #   does not read), and joined tj. Waited for, not slept: under ctest -j8
    #   one second was not always enough for yes to fill the queue
    await asyncio.sleep(1)
    end = time.monotonic() + 10
    paused_before = []
    while True:
        r = (await op.ask("list-consoles")) or {}
        paused_before = [n for n, rt in (((r.get("data") or {}).get("t6") or {}).get("routes") or {}).items()
            if rt.get("pause")]
        if paused_before or time.monotonic() >= end:
            break
        await asyncio.sleep(0.2)
    tj_before = await console_routes(op, "tj")
    in_session.clear()
    n_links = len(cc_writer)
    w.close()
    cc_reading.set()
    await asyncio.sleep(1.5)
    #   The link dropped, and its queue with it: the pause of t6 is released
    #   (no drain of that queue will ever come)
    r = (await op.ask("list-consoles")) or {}
    paused_after = [n for n, rt in (((r.get("data") or {}).get("t6") or {}).get("routes") or {}).items()
        if rt.get("pause")]
    check("console paused when the link dropped: paused before the drop: %s" % paused_before,
        len(paused_before) == 1)
    check("console paused when the link dropped: released at the drop: %s" % paused_after,
        paused_after == [])
    #   The alert link_lost comes timeout_link_lost (4 s) after the drop, not
    #   before, and it is over when the link is in session again
    before = await link_lost_alerts(op)
    end = time.monotonic() + 7
    lost = []
    while not lost and not in_session.is_set() and time.monotonic() < end:
        await asyncio.sleep(0.2)
        lost = await link_lost_alerts(op)
    check("link lost: no alert before its time: %s" % before, before == [])
    check("link lost: the agent says it of itself: %s" % lost,
        len(lost) == 1 and not in_session.is_set() and lost[0].get("id") == "controlcenter"
        and lost[0].get("yuno_id") == "" and lost[0].get("kind") == "alert"
        and "no session with 'controlcenter' since" in lost[0].get("detail", ""))
    #   The link connects again after its timeout_between_connections (10 s)
    try:
        await asyncio.wait_for(in_session.wait(), 30)
    except asyncio.TimeoutError:
        pass
    check("console while the link is down: the link connects again",
        in_session.is_set() and len(cc_writer) == n_links + 1)
    end = time.monotonic() + 5
    while lost and time.monotonic() < end:
        await asyncio.sleep(0.2)
        lost = await link_lost_alerts(op)
    check("link lost: over when the link is in session again: %s" % lost, lost == [])
    tj_after = await console_routes(op, "tj")
    check("joined by the link: the link joined the console of the session: %s" % tj_before,
        tj_before is not None and len(tj_before) == 2)
    check("joined by the link: the console lives the 10 s the link is down, with both routes: %s" % (
            tj_after),
        tj_after is not None and len(tj_after) == 2)
    n_data = len(tty_events("EV_TTY_DATA", "t5"))
    check("console while the link is down: it writes up the link again",
        await link_frames_until(lambda: len(tty_events("EV_TTY_DATA", "t5")) > n_data, 5))

    #   The link writes again (it is open): the session that opened tj reads
    async def owner_reads():
        while True:
            if await owner.recv(30) is None:
                return

    owner_task = asyncio.ensure_future(owner_reads())
    w = cc_writer[-1]
    w.write(cc_command("close-console", {"name": "t5"}))
    check("console while the link is down: its close goes up the link",
        await link_frames_until(lambda: tty_events("EV_TTY_CLOSE", "t5"), 5))
    #   The console that was paused for the link when it dropped (longer
    #   than console_pause_timeout): it lives, and writes up the new link
    routes = await console_routes(op, "t6")
    check("console paused when the link dropped: it lives: %s" % routes,
        routes is not None and len(routes) == 1)
    n_bytes = flood_bytes.get("t6", 0)
    check("console paused when the link dropped: it writes up the link again",
        await link_frames_until(lambda: flood_bytes.get("t6", 0) > n_bytes, 5))
    w.write(cc_command("close-console", {"name": "t6"}))
    check("console paused when the link dropped: close-console finds it",
        await link_frames_until(lambda: tty_events("EV_TTY_CLOSE", "t6"), 10))
    #   The session reads: the console goes on, and up the link that joined it
    n_bytes = flood_bytes.get("tj", 0)
    check("joined by the link: when the session reads, the console writes up the link too",
        await link_frames_until(lambda: flood_bytes.get("tj", 0) > n_bytes + 100000, 15))
    w.write(cc_command("close-console", {"name": "tj"}))
    check("joined by the link: close-console finds it",
        await link_frames_until(lambda: tty_events("EV_TTY_CLOSE", "tj"), 10))
    owner_task.cancel()
    owner.close()


async def main():
    # Made here, in the loop of asyncio.run(): on Python 3.9 (RHEL 9) an Event
    # made at import time is bound to another loop, and its first wait() fails.
    global cc_reading
    cc_reading = asyncio.Event()
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(sys.argv[1], sys.argv[2])
    cc_reading.set()
    in_session = asyncio.Event()
    server = await asyncio.start_server(
        lambda r, w: control_center(r, w, in_session), "127.0.0.1", int(sys.argv[3]), ssl=ctx)

    op = await session()
    check("a session of ycommand on 1991", op is not None)
    if op is None:
        return

    #   The link connects at once, or after its timeout_between_connections
    try:
        await asyncio.wait_for(in_session.wait(), 30)
    except asyncio.TimeoutError:
        pass
    check("the agent's link to the control center in session", in_session.is_set())
    if not in_session.is_set():
        return
    #   The card says whether the gate of the commands is on (7.34.40+): off
    #   here, so a deploy center sees an open node
    check("the card of the link says command_authz false, and the os: %s" % (
        [{k: c.get(k) for k in ("command_authz", "os")} for c in cards[:1]]),
        bool(cards) and cards[0].get("command_authz") is False and bool(cards[0].get("os")))
    await asyncio.sleep(0.5)    # the agent took the ack

    #   1. Answered with what the control center said
    for line in ("command-agent service=controlcenter command=list-yunos",
                 "stats-agent service=controlcenter"):
        r = await op.ask(line)
        check("%s: answered with what the control center said: %s" % (
                line, (r or {}).get("comment")),
            bool(r) and r.get("result") == 0 and r.get("comment") == CC_ANSWER)
    print("requests the control center got (event, src_service, agent_requester): %s" % requests,
        flush=True)
    check("the control center got both requests", len(requests) == 2)

    #   2. Answers a session sends to the agent
    r = await op.ask("command-agent service=authz command=create-user"
        " username=bob role=roles^operator^users password=bob-secret")
    check("create-user bob: %s" % (r or {}).get("comment"), bool(r) and r.get("result") == 0)
    bob = await session("bob", "bob-secret")
    check("a session of bob (a password, a role for the service agent only)", bob is not None)
    if bob is None:
        return
    #   The first of each kind carries a `__temp__` of bob's own, where the
    #   agent keeps a pointer: the WARNING of the first reads it (up to
    #   7.30.26 the agent took bob's number for a gobj and died)
    bob.send(forged_answer("EV_MT_COMMAND_ANSWER", "agent", "controlcenter", temp=[PEER_POINTER]))
    bob.send(forged_answer("EV_MT_STATS_ANSWER", "agent", "controlcenter"))
    bob.send(forged_answer("EV_MT_COMMAND_ANSWER", "nosuch", temp=[PEER_POINTER]))
    bob.send(forged_answer("EV_MT_COMMAND_ANSWER", "nosuch"))
    bob.send(forged_answer("EV_MT_STATS_ANSWER", "nosuch"))
    #   An empty dst_service names no requester either (up to 7.30.26 an
    #   ERROR "name NULL" with a stack per answer)
    bob.send(forged_answer("EV_MT_COMMAND_ANSWER", ""))
    bob.send(forged_answer("EV_MT_STATS_ANSWER", ""))
    cc_writer[-1].write(tcp4h({"event": "EV_MT_COMMAND_ANSWER", "kw": {
        "result": 0, "comment": "to nobody", "schema": None, "data": None,
        "__md_iev__": {
            "ievent_gate_stack": [{
                "dst_yuno": "", "dst_role": "yuneta_agent", "dst_service": "agent",
                "src_yuno": "cc", "src_role": "controlcenter", "src_service": "controlcenter"}],
            "__msg_type__": "__answer__",
            "agent_requester": "nosuch",
        }}}))
    r = await bob.ask("help cmd=list-yunos")
    check("the agent still answers bob", bool(r) and r.get("result") == 0)
    await asyncio.sleep(0.5)
    check("the control center got none of bob's answers: %s" % answers_up,
        not any(c == FORGED for e, c in answers_up))

    #   The control center sends what only a yuno sends (the acks of play /
    #   pause: its link has no channel, so they came from no yuno), and
    #   readings and publications with a `__temp__` of its own (up to
    #   7.30.26 the agent took its number for a gobj and died; an ack with
    #   no `__temp__` gave ERRORs with a stack)
    for event in ("EV_PLAY_YUNO_ACK", "EV_PAUSE_YUNO_ACK"):
        cc_writer[-1].write(cc_frame(event))
        cc_writer[-1].write(cc_frame(event, result=-1))
        cc_writer[-1].write(cc_frame(event, temp=[PEER_POINTER]))
    cc_writer[-1].write(cc_frame("EV_MT_STATS_ANSWER",
        {"agent_watch": {"yuno_id": "1", "kind": "app", "service": "", "route": ""}},
        temp=[PEER_POINTER]))
    cc_writer[-1].write(cc_frame("EV_MT_COMMAND_ANSWER",
        {"agent_publish": {"yuno_id": "1", "service": "__yuno__", "pid": 1, "stop": False}},
        temp={"channel_gobj": PEER_POINTER}))
    r = await bob.ask("help cmd=list-yunos")
    check("the agent lives after the frames with a __temp__ of the control center",
        bool(r) and r.get("result") == 0)

    #   Bob answers to its own channel with a single hop: the agent pops its
    #   own, and has no route back (up to 7.30.26 a WARNING and six ERRORs
    #   per answer, and the answer sent with no route)
    n = len(requests)
    r = await bob.ask("command-agent service=controlcenter command=list-yunos")
    check("command-agent of bob answered", bool(r) and r.get("result") == 0)
    bob_channel = requests[-1][2] if len(requests) > n else None
    check("the channel of bob: %s" % bob_channel, bool(bob_channel))
    bob.send(forged_answer("EV_MT_COMMAND_ANSWER", bob_channel or "nosuch"))
    bob.send(forged_answer("EV_MT_STATS_ANSWER", bob_channel or "nosuch"))
    r = await bob.ask("help cmd=list-yunos")
    check("the agent still answers bob after its one-hop answers", bool(r) and r.get("result") == 0)

    #   3. A session leaves before its answer; another takes its channel:
    #   command-agent, and stats-agent
    for held_line, line in (
        ("command-agent service=controlcenter command=hold-me",
            "command-agent service=controlcenter command=list-yunos"),
        ("stats-agent service=controlcenter stats=hold-me",
            "stats-agent service=controlcenter"),
    ):
        a = await session()
        check("%s: a session that will leave" % held_line, a is not None)
        if a is None:
            return
        n = len(requests)
        n_held = len(held)
        a.send(command(held_line))
        end = time.monotonic() + 5
        while len(requests) == n and time.monotonic() < end:
            await asyncio.sleep(0.05)
        check("%s: the control center holds the answer of the session that leaves" % held_line,
            len(held) == n_held + 1)
        a.w.write(Peer.frame(0x8, struct.pack(">H", 1000)))
        check("%s: the agent ends the connection of the session that left" % held_line,
            await a.closed(10))
        a.close()
        # The agent ends its side first (after_tx): it frees the channel when it
        # sees this end closed
        await asyncio.sleep(0.5)
        b = await session()
        check("%s: a session after it" % held_line, b is not None)
        if b is None:
            return
        b.send(command(line))
        got = await b.answers(2)
        first, second = requests[-2][2], requests[-1][2]
        check("%s: the second session took the channel of the first: %s, %s" % (
                held_line, first, second),
            bool(first) and first == second)
        check("%s: the second session gets its own answer, not the first one's: %s" % (
                held_line, [g.get("comment") for g in got]),
            len(got) == 1 and got[0].get("comment") == CC_ANSWER)
        b.w.write(Peer.frame(0x8, struct.pack(">H", 1000)))
        check("%s: the agent ends the connection of the second session" % held_line,
            await b.closed(10))
        b.close()
        await asyncio.sleep(0.5)    # as above: the next one takes it

    r = await op.ask("help cmd=command-agent")
    check("the agent still answers", bool(r) and r.get("result") == 0)

    #   A console that the control center opens, and a request of the
    #   agent's: what they send back goes up the link, as before
    w = cc_writer[-1]
    w.write(cc_command("open-console", {"name": "t3", "process": "cat", "cwd": "/yuneta"}))
    check("console by the link: its open goes up the link",
        await link_frames_until(lambda: link_events("EV_TTY_OPEN"), 5))
    w.write(cc_command("write-tty", {"name": "t3",
        "content64": base64.b64encode(b"hello link\n").decode()}))

    def tty_text():
        return b"".join(base64.b64decode((kw.get("data") or {}).get("content64") or "")
            for kw in link_events("EV_TTY_DATA")).decode(errors="replace")

    check("console by the link: what it writes goes up the link",
        await link_frames_until(lambda: "hello link" in tty_text(), 5))
    w.write(cc_command("close-console", {"name": "t3"}))
    check("console by the link: its close goes up the link",
        await link_frames_until(lambda: link_events("EV_TTY_CLOSE"), 5))
    w.write(cc_command("read-file", {"filename": "/yuneta/agent/yuneta_agent.json"}))
    check("read-file by the link: answered up the link with EV_READ_FILE",
        await link_frames_until(lambda: [kw for kw in link_events("EV_READ_FILE")
            if kw.get("result") == 0 and kw.get("data")], 5))
    print("what came back of the control center's console and request: %s" % [
        (e, kw.get("result"), kw.get("comment"), (kw.get("data") or {}).get("name") if isinstance(kw.get("data"), dict) else None)
        for e, kw in link_frames], flush=True)

    #   A console of the control center that floods while it does not read
    await flood_not_read_by_the_link(op)
    #   A console the control center reads slowly over its TLS link
    await slow_reader_on_the_link(op)

    #   4. The control center plays and pauses the agent through its link.
    #   Only a yuno's agent may play or pause it: the link to the control
    #   center refuses both (ack -1) and the agent goes on as it was. Up to
    #   7.30.26 the pause reached the agent's mt_pause, which stops that same
    #   link inside its own action and closes the treedbs: with an order, the
    #   pause and two more bytes in one write the agent died (SIGSEGV in
    #   C_PROT_TCP4H); otherwise its 1991 and the link were closed for good
    w = cc_writer[-1]
    n_links = len(cc_writer)
    w.write(cc_play_pause("EV_PLAY_YUNO"))
    end = time.monotonic() + 5
    while not play_pause_acks and time.monotonic() < end:
        await asyncio.sleep(0.01)
    tail = cc_order(1, "cc_pause_order")
    try:
        w.write(cc_order(0, "cc_pause_order") + cc_play_pause("EV_PAUSE_YUNO") + tail[:2])
        await w.drain()
        await asyncio.sleep(0.2)
        w.write(tail[2:] + b"".join(cc_order(i, "cc_pause_order") for i in range(2, 42)))
        await w.drain()
    except (ConnectionError, ssl.SSLError):
        pass
    end = time.monotonic() + 10
    while (len(pause_answers) < 42 or len(play_pause_acks) < 2) and time.monotonic() < end:
        await asyncio.sleep(0.01)
    print("acks of play / pause: %s" % play_pause_acks, flush=True)
    check("the play and the pause of the control center refused (ack -1): %s" % (
            [(e, r_) for e, r_, c in play_pause_acks]),
        [(e, r_) for e, r_, c in play_pause_acks] ==
            [("EV_PLAY_YUNO_ACK", -1), ("EV_PAUSE_YUNO_ACK", -1)])
    check("the orders around the pause are answered: %d of 42" % len(pause_answers),
        len(pause_answers) == 42 and all(v == 0 for v in pause_answers.values()))
    r = await op.ask("help cmd=list-yunos")
    check("the agent still answers its operator after the pause", bool(r) and r.get("result") == 0)
    o2 = await session()
    check("the agent's 1991 still takes a session after the pause", o2 is not None)
    if o2 is not None:
        o2.close()
    check("the link to the control center stays (no new connection): %d" % len(cc_writer),
        len(cc_writer) == n_links)

    await tells_nothing_to_an_old_control_center(op)

    #   A console of the control center that writes while the link is down
    await console_while_the_link_is_down(op, in_session)

    await tells_its_alerts(op)

    #   5. The control center sends orders while the agent stops: the first
    #   half one by one, each answered; then a SIGINT to the agent, and the
    #   rest at once. The agent pauses (its treedbs closed) before it stops,
    #   and the loop goes on: up to 7.30.26 the link stayed in session, and
    #   an order read the treedb freed (SIGSEGV).
    w = cc_writer[-1]
    for i in range(FLOOD // 2):
        w.write(cc_order(i))
        end = time.monotonic() + 5
        while i not in flood_answers and time.monotonic() < end:
            await asyncio.sleep(0.005)
    check("the orders before the stop are answered: %d of %d" % (
            len(flood_answers), FLOOD // 2),
        len(flood_answers) == FLOOD // 2 and all(v == 0 for v in flood_answers.values()))
    pid = agent_pid()
    check("the agent's pid: %d" % pid, pid > 0)
    if pid > 0:
        os.kill(pid, signal.SIGINT)
    for i in range(FLOOD // 2, FLOOD):
        try:
            w.write(cc_order(i))
            await w.drain()
        except (ConnectionError, ssl.SSLError):
            break
        await asyncio.sleep(0.001)
    end = time.monotonic() + 15
    while pid > 0 and time.monotonic() < end and os.path.exists("/proc/%d" % pid):
        await asyncio.sleep(0.05)
    print("orders answered: %d of %d" % (len(flood_answers), FLOOD), flush=True)
    check("no answer to an order never sent",
        all(0 <= k < FLOOD for k in flood_answers))

    for p in (op, bob):
        p.close()
    server.close()


asyncio.run(main())
if failures:
    print("%d check(s) failed" % len(failures))
    sys.exit(1)
sys.exit(0)
