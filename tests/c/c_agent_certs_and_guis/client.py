#!/usr/bin/env python3
#
#   A peer of the 1991 of an agent whose node-certs, sudo, nginx
#   configuration and disk of SPAs are the test's: what the commands of the
#   certificates and of the SPAs answer when one of them fails. See
#   README.md.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import hashlib
import io
import json
import os
import subprocess
import sys
import tarfile
import time

import websockets

URL = "ws://127.0.0.1:1991"
FAKE = "/yuneta/fake"
STORE = "/yuneta/store/certs"
GUI = "/yuneta/gui"
CONF = "/yuneta/bin/nginx/conf"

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


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def mode(name):
    write(FAKE + "/mode", name)


def jobs():
    try:
        with open(FAKE + "/jobs", encoding="utf-8") as f:
            return f.read()
    except FileNotFoundError:
        return ""


def make_cert(path, cn, days):
    """A self-signed certificate, its key thrown away"""
    subprocess.run(
        ["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
         "-nodes", "-keyout", "/dev/null", "-out", path, "-days", str(days), "-subj", "/CN=" + cn],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def b64_of(path):
    with open(path, "rb") as f:
        return base64.b64encode(f.read()).decode()


def bundle(files, level=9):
    bf = io.BytesIO()
    with tarfile.open(fileobj=bf, mode="w:gz", compresslevel=level) as tar:
        for name, size in files:
            info = tarfile.TarInfo(name)
            info.size = size
            tar.addfile(info, io.BytesIO(bytes(size)))
    return bf.getvalue()


async def upload(ws, fqdn, data, size=None):
    return await ask(ws, "upload-gui", fqdn=fqdn, sha256=hashlib.sha256(data).hexdigest(),
        size=len(data) if size is None else size, offset=0, content64=base64.b64encode(data).decode())


def comment(r):
    return r.get("comment") or ""


def store_has(name):
    return os.path.exists("%s/%s.crt" % (STORE, name))


def no_users():
    write(CONF + "/nginx.conf", "events {}\nhttp {\n    include conf.d/*.conf;\n}\n")
    for name in os.listdir(CONF + "/conf.d"):
        os.unlink(CONF + "/conf.d/" + name)


async def certificates(ws):
    make_cert(FAKE + "/site.pem", "site.example", 60)
    make_cert(STORE + "/own.example.crt", "own.example", 60)
    make_cert(STORE + "/other.example.crt", "other.example", 60)
    make_cert(STORE + "/third.example.crt", "third.example", 60)
    write(FAKE + "/lineages", "site.example\twebroot\t%s\nlost.example\twebroot\t\n" %
        b64_of(FAKE + "/site.pem"))
    no_users()

    #   1. A certificate of certbot that is not read is not an expired one
    mode("ok")
    r = await ask(ws, "list-certbot-certs")
    rows = {row["name"]: row for row in (r.get("data") or [])}
    site = rows.get("site.example", {})
    lost = rows.get("lost.example", {})
    check("list-certbot-certs: %s" % comment(r), r.get("result") == 0 and len(rows) == 2)
    check("a certificate that is read: its days: %s" % site.get("days_remaining"),
        site.get("days_remaining") in (59, 60) and site.get("error") == "")
    check("one that is not read: no days, and why: %s, %s" % (lost.get("days_remaining"), lost.get("error")),
        lost.get("days_remaining", 0) is None and lost.get("not_after", 0) is None and bool(lost.get("error")))
    check("the comment counts it", "1 of them not read" in comment(r))

    #   2. node-certs fails: the list is not empty, it is not known
    mode("fail")
    r = await ask(ws, "list-certbot-certs")
    check("node-certs fails: list-certbot-certs says it: %s" % comment(r),
        r.get("result") == -1 and "a password is required" in comment(r))
    r = await ask(ws, "delete-cert name=own.example")
    check("node-certs fails: delete-cert deletes nothing: %s" % comment(r),
        r.get("result") == -1 and "a password is required" in comment(r) and store_has("own.example"))
    check("and says that nobody uses it", "nobody uses own.example" in comment(r))
    write(CONF + "/conf.d/own.conf",
        "server {\n    listen 443 ssl;\n    server_name own.example;\n"
        "    ssl_certificate %s/own.example.crt;\n"
        "    ssl_certificate_key %s/private/own.example.key;\n}\n" % (STORE, STORE))
    r = await ask(ws, "delete-cert name=own.example")
    check("node-certs fails and nginx uses it: delete-cert names the user: %s" % comment(r),
        r.get("result") == -1 and "webserver" in comment(r) and store_has("own.example"))
    no_users()
    r = await ask(ws, "delete-cert name=third.example force=1")
    check("node-certs fails: force=1 deletes one that only the store has: %s" % comment(r),
        r.get("result") == 0 and not store_has("third.example"))
    r = await ask(ws, "install-cert name=other.example crt64=bm90LWEtY2VydGlmaWNhdGU= "
        "key64=bm90LWEtcHJpdmF0ZS1rZXk= replace=1")
    check("install-cert of a text that is no certificate: %s" % comment(r), r.get("result") == -1)

    #   3. node-certs does not end: the agent does not wait for it
    mode("hang")
    t0 = time.monotonic()
    r = await ask(ws, "list-certbot-certs", secs=40)
    secs = time.monotonic() - t0
    check("node-certs does not end: an answer in %.1f s: %s" % (secs, comment(r)),
        r.get("result") == -1 and secs < 10 and "did not end" in comment(r))
    mode("ok")

    #   4. nginx reads the lineage of certbot itself, with no copy in the store
    write(CONF + "/conf.d/site.conf",
        "server {\n    listen 443 ssl;\n    server_name site.example;\n"
        "    ssl_certificate /etc/letsencrypt/live/site.example/fullchain.pem;\n"
        "    ssl_certificate_key /etc/letsencrypt/live/site.example/privkey.pem;\n}\n")
    r = await ask(ws, "delete-cert name=site.example")
    check("delete-cert of a lineage that nginx reads: refused: %s" % comment(r),
        r.get("result") == -1 and "webserver" in comment(r) and "site.example" not in jobs())
    r = await ask(ws, "delete-cert name=site.example force=1")
    check("with force=1 the job starts: %s" % comment(r),
        r.get("result") == 0 and "action=delete\ncert_name=site.example\n" in jobs())

    #   5. A file of nginx that is not read: who uses a certificate is not known
    no_users()
    write(CONF + "/conf.d/broken.conf",
        "server {\n    ssl_certificate %s/own.example.crt;\n" % STORE)
    r = await ask(ws, "info-certs")
    check("info-certs names the file that is not read: %s" % comment(r), "broken.conf" in comment(r))
    r = await ask(ws, "delete-cert name=own.example")
    check("delete-cert with a file of nginx not read: refused: %s" % comment(r),
        r.get("result") == -1 and "broken.conf" in comment(r) and store_has("own.example"))
    r = await ask(ws, "delete-cert name=own.example force=1")
    check("with force=1 it is deleted: %s" % comment(r),
        r.get("result") == 0 and not store_has("own.example"))
    no_users()
    r = await ask(ws, "delete-cert name=other.example")
    check("one that nobody uses is deleted: %s" % comment(r),
        r.get("result") == 0 and not store_has("other.example"))


async def guis(ws):
    #   6. The disk of the SPAs (64 MB in this sandbox)
    left = GUI + "/.upload-left.example.tar.gz"
    now = GUI + "/.upload-now.example.tar.gz"
    write(left, "x")
    write(now, "x")
    old = time.time() - 7200
    os.utime(left, (old, old))
    r = await upload(ws, "app.example", bundle([("index.html", 10), ("assets/app.js", 1000)]))
    check("upload-gui of a bundle: %s" % comment(r),
        r.get("result") == 0 and os.path.exists(GUI + "/app.example/index.html"))
    #   yuneta and its group write under /yuneta, the others only read
    modes = [oct(os.stat(GUI + "/app.example" + name).st_mode & 0o7777)
        for name in ("", "/assets", "/index.html", "/assets/app.js")]
    check("the modes of the SPA, its directory, a file: %s" % modes,
        modes == ["0o2775", "0o2775", "0o664", "0o664"])
    check("an upload left two hours ago is removed, one of now stays",
        not os.path.exists(left) and os.path.exists(now))
    os.unlink(now)

    free = os.statvfs(GUI).f_bavail
    r = await upload(ws, "big.example", bundle([("index.html", 10)]), size=100*1024*1024)
    check("a bundle that does not fit: refused with its first part: %s" % comment(r),
        r.get("result") == -1 and "no room" in comment(r))
    r = await upload(ws, "bomb.example", bundle([("index.html", 10), ("zeros", 100*1024*1024)]))
    check("a bundle that does not fit when it is unpacked: refused: %s" % comment(r),
        r.get("result") == -1 and "unpacked, it is over" in comment(r))

    #   Many small files take more disk than their bytes: each one takes a
    #   block and an inode
    r = await upload(ws, "small.example", bundle([("f%05d" % i, 1) for i in range(19000)], 1))
    check("19000 files of 1 byte, 74 MB of blocks: refused before the unpack: %s" % comment(r),
        r.get("result") == -1 and "can take" in comment(r) and "over the room of the disk" in comment(r))
    r = await upload(ws, "many.example", bundle([("f%05d" % i, 0) for i in range(20001)], 1))
    check("20001 empty files: refused: %s" % comment(r),
        r.get("result") == -1 and "over 20000 files and directories" in comment(r))
    check("many.example is not in place", not os.path.exists(GUI + "/many.example"))
    os.makedirs(GUI + "/filler")
    for i in range(21000):
        os.close(os.open(GUI + "/filler/%d" % i, os.O_CREAT | os.O_WRONLY))
    r = await upload(ws, "inodes.example", bundle([("f%05d" % i, 0) for i in range(8000)], 1))
    check("8000 empty files, with fewer inodes than that but the reserve: refused: %s" % comment(r),
        r.get("result") == -1 and "inodes" in comment(r))
    subprocess.run(["rm", "-rf", GUI + "/filler", GUI + "/many.example", GUI + "/inodes.example"], check=True)
    left = sorted(name for name in os.listdir(GUI) if name.startswith("."))
    check("nothing of the five stays in the disk: %s" % left,
        not left and os.statvfs(GUI).f_bavail == free)

    #   A previous version that is not removed is logged (run_test.sh
    #   counts it): the oldest one holds a mount point
    for i in range(3):
        os.makedirs(GUI + "/.app.example.prev-20260101T00000%d.000Z/assets" % i)
    subprocess.run(["mount", "-t", "tmpfs", "none", GUI + "/.app.example.prev-20260101T000000.000Z/assets"],
        check=True)
    r = await upload(ws, "app.example", bundle([("index.html", 20)]))
    check("a second bundle of the SPA: %s" % comment(r),
        r.get("result") == 0 and os.path.getsize(GUI + "/app.example/index.html") == 20)


async def main():
    os.makedirs(FAKE, exist_ok=True)
    mode("ok")
    ws, ack = await session()
    check("a session of yuneta", ack.get("result") == 0)
    await certificates(ws)
    await guis(ws)
    await ws.close()


asyncio.run(main())
if failures:
    print("%d check(s) failed" % len(failures))
    sys.exit(1)
sys.exit(0)
