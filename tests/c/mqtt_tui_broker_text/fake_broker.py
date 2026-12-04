#
#   A broker of mqtt_tui that sends it a PUBLISH whose json payload holds
#   control characters that json leaves as they are: the C1 controls
#   U+0080..U+009F (U+009B is ESC [ for xterm, U+009D is ESC ]) and DEL.
#
#   Run by run_test.sh inside a network namespace of its own. A MQTT v3.1.1
#   broker written by hand on 127.0.0.1:1810 accepts the CONNECT of
#   mqtt_tui, which runs in a pty with HOME in the work dir, and publishes
#   one message to it.
#
#   mqtt_tui must print the message with each of those characters as its
#   \u00XX (the same json), and the rest of the text as it is (an accent).
#   Up to 7.33.0 they went raw to the terminal.
#
#   Usage: fake_broker.py <mqtt_tui binary> <work dir>
#   Exit 0 when every check passed.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import fcntl
import json
import os
import pty
import socket
import struct
import sys
import termios

HOST = "127.0.0.1"
PORT = 1810
MQTT_TUI = sys.argv[1]
WORK = sys.argv[2]
HOME = os.path.join(WORK, "home")
MESSAGE = {"a": "x\u009b2Jy\x7f", "title": "\u009d0;pwned\u009c", "accent": "año"}
PAYLOAD = json.dumps(MESSAGE, ensure_ascii=False).encode()
failures = []
sent = {}


def loopback_up():
    """the loopback of the network namespace this runs in is down: up, as `ip link set lo up`"""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        flags = struct.unpack("16sH", fcntl.ioctl(s, 0x8913, struct.pack("16sH", b"lo", 0)))[1]
        fcntl.ioctl(s, 0x8914, struct.pack("16sH", b"lo", flags | 1))    # SIOCSIFFLAGS, IFF_UP


def check(what, ok):
    print(("ok    " if ok else "FAIL  ") + what, flush=True)
    if not ok:
        failures.append(what)


async def broker(r, w):
    try:
        await r.readexactly(2)      # the CONNECT: its first bytes are enough
    except (asyncio.IncompleteReadError, ConnectionError):
        return
    await asyncio.sleep(0.3)
    w.write(bytes([0x20, 0x02, 0x00, 0x00]))    # CONNACK, accepted
    await asyncio.sleep(0.5)
    topic = b"t/a"
    body = struct.pack(">H", len(topic)) + topic + PAYLOAD
    w.write(bytes([0x30, len(body)]) + body)    # PUBLISH, qos 0
    await w.drain()
    sent["publish"] = True
    await asyncio.sleep(5)


async def main():
    os.makedirs(HOME, exist_ok=True)
    loopback_up()
    server = await asyncio.start_server(broker, HOST, PORT)
    master, slave = pty.openpty()

    def controlling_tty():
        os.setsid()
        fcntl.ioctl(0, termios.TIOCSCTTY, 0)

    p = await asyncio.create_subprocess_exec(
        MQTT_TUI, "-q", "mqttv311", "-i", "c1",
        stdin=slave, stdout=slave, stderr=slave,
        env=dict(os.environ, HOME=HOME), preexec_fn=controlling_tty)
    os.close(slave)
    os.set_blocking(master, False)
    out = b""
    for _ in range(200):
        await asyncio.sleep(0.1)
        try:
            out += os.read(master, 65536)
        except OSError:
            pass
        if b'"accent"' in out and out.rstrip().endswith(b"> \x1b[24G"):
            break
    p.kill()
    await p.wait()
    server.close()

    check("the broker published its message", "publish" in sent)
    check("mqtt_tui printed the message", b'"topic": "t/a"' in out and b'"accent"' in out)
    check("no C1 control of the payload reached the terminal",
        b"\xc2\x9b" not in out and b"\xc2\x9d" not in out and b"\xc2\x9c" not in out)
    check("nor a DEL", b"\x7f" not in out)
    check("each is shown as its \\u00XX, the same json",
        b'"a": "x\\u009B2Jy\\u007F"' in out and b'"title": "\\u009D0;pwned\\u009C"' in out)
    check("the rest of the text is as the broker sent it", "año".encode() in out)
    if failures:
        print("---- mqtt_tui said ----")
        print(repr(out.decode(errors="replace")))


asyncio.run(main())
if failures:
    print("%d check(s) failed" % len(failures))
    sys.exit(1)
sys.exit(0)
