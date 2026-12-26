#
#   A control center for yuneta_agent22, as little as it takes: TLS (the
#   agent pins this certificate; no client certificate is asked), tcp4h
#   frames (a 4-byte length in network order, the header included) holding
#   ievents. It prints the runtime_from and the development_machine of the
#   identity card ("CARD runtime_from <value>", "CARD development_machine
#   <json>": None and null since 7.34.39, which sends neither), acks the card, sends each line of argv as a command
#   to agent22, and prints what came back for each, and whether the link
#   stayed up. The line FLOOD is a console that floods (`yes`) while the
#   control center does not read its link for 8 s (flood()): "FLOOD OK"
#   when agent22's memory stayed bounded and the console went on. The lines
#   FLOODPAD md / FLOODPAD hop open one with the request padded with 1 MB
#   (flood_pad()): "FLOODPAD <where> OK" when agent22's memory stayed
#   bounded, and the padding of its own was not in the frames of output.
#   A line "SH <command>" runs <command> with sh, in the sandbox, between
#   two commands (c_agent22_install_package changes the node with it). After
#   each answer to a command, a line "COMMENT <line>: <comment>" prints its
#   comment. The line "ASSERTION_KEY <pem>" gives the EC P-256 key that
#   signs the lines "AS <user> <command>": the command goes with the
#   operator assertion of <user> for agent22's node, as a control center
#   sends it (ES256, iss and kid `test-controlcenter`, aud = the id of the
#   identity card), signed with the openssl command. A line
#   "DATA <command>" also prints the data of the answer ("DATA <line>:
#   <json>"). A line "FETCH <file> <out>" takes a package with
#   read-built-package, chunk by chunk, one request at a time, as a deploy
#   center does, into the file <out> (fetch()). A line "READFLOOD <n>
#   <file>" sends <n> read-built-package of <file> at once and does not read
#   the link for 3 s, as a control center whose link to the node is slow
#   (read_flood()): "READFLOOD <file>: <a> answered, <b> busy, <c> other,
#   agent22 from <x> to <y> MB (peak)". The lines "FETCHFILE <path> <out>"
#   and "READFLOODFILE <n> <path>" do the same with read-file-chunk of a
#   file of the node (no sha256 in its answers). A line "READFLOODLIST <n>
#   <path> <dir>" is READFLOODFILE with a list-directory of <dir> sent
#   last, in the same burst: its line ends with ", then list-directory
#   <answered|busy|other>". A line
#   "KW <command> -- <json object>" sends <command> with the keys of the
#   object in its kw, as a client sends a parameter that holds spaces; it
#   takes DATA and AS before it like any command. A line "PUSH <file>
#   <name> <chunk>" uploads the local <file> into the store of agent22 as
#   <name> with upload-package, <chunk> bytes a request, one request at a
#   time, as a deploy center does (push()).
#
#   Usage: control_center.py <cert> <key> <port> <line>...
#   Exit 0 when the link lived through every line, 2 when the agent closed
#   it.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import json
import socket
import ssl
import struct
import sys
import time

ASSERTION_KEY = ""  # the line ASSERTION_KEY <pem>: the key that signs the lines AS <user> <command>
NODE = ""           # the id of agent22's identity card: the aud of an operator assertion


def send(s, event, kw):
    b = json.dumps({"event": event, "kw": kw}).encode()
    s.sendall(struct.pack("!I", len(b) + 4) + b)


def recv_exact(s, n):
    b = bytearray()     # a chunk of read-built-package is a frame of 11 MB
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c:
            raise ConnectionError("closed")
        b += c
    return bytes(b)


def recv(s, secs):
    s.settimeout(secs)
    n = struct.unpack("!I", recv_exact(s, 4))[0] - 4
    return json.loads(recv_exact(s, n))


def routing(dst_yuno, dst_role, dst_service):
    return {
        "dst_yuno": dst_yuno, "dst_role": dst_role, "dst_service": dst_service,
        "src_yuno": "cc", "src_role": "controlcenter", "src_service": "controlcenter",
        "user": "yuneta", "host": "sandbox",
    }


def command(line):
    return {
        "__command__": line,
        "__md_iev__": {
            "ievent_gate_stack": [routing("", "", "agent22")],
            "__msg_type__": "__command__",
            "command_stack": [{"command": line, "kw": {}}],
        },
    }


def b64url(b):
    import base64
    return base64.urlsafe_b64encode(b).rstrip(b"=").decode()


def der_to_raw(der):
    """An ECDSA signature as openssl writes it (DER: a SEQUENCE of the
    INTEGERs r and s) as a JWS takes it: r and s, 32 bytes each"""
    def integer(i):
        if der[i] != 0x02:
            raise ValueError("not a DER INTEGER")
        n = der[i + 1]
        return int.from_bytes(der[i + 2:i + 2 + n], "big"), i + 2 + n
    if der[0] != 0x30 or der[1] >= 0x80:
        raise ValueError("not the DER SEQUENCE of a P-256 signature")
    r, i = integer(2)
    s, i = integer(i)
    return r.to_bytes(32, "big") + s.to_bytes(32, "big")


def assertion(user):
    """The operator assertion of `user` for agent22's node, signed as a
    control center signs it"""
    import subprocess
    now = int(time.time())
    head = b64url(json.dumps({"alg": "ES256", "typ": "JWT", "kid": "test-controlcenter"}).encode())
    body = b64url(json.dumps({
        "iss": "test-controlcenter", "sub": user, "aud": NODE, "iat": now, "exp": now + 60,
    }).encode())
    der = subprocess.run(
        ["openssl", "dgst", "-sha256", "-sign", ASSERTION_KEY],
        input=("%s.%s" % (head, body)).encode(), capture_output=True, check=True,
    ).stdout
    return "%s.%s.%s" % (head, body, b64url(der_to_raw(der)))


def fetch(s, name, out, request="read-built-package file=%s", label="FETCH"):
    """Take the package `name` of agent22 with read-built-package (or, with
    `request` "read-file-chunk path=%s", the file `name` of the node), chunk
    by chunk with the default length, one request at a time, into the file
    `out`. Each chunk must go on where the last ended, and say the size,
    mtime and sha256 of the first. Prints "<label> <name>: <n> chunks,
    <bytes> bytes, the biggest <bytes>, sha256 <sha256>", or "<label>
    <name> FAIL: <why>"."""
    import base64
    offset = 0
    chunks = 0
    biggest = 0
    first = None
    with open(out, "wb") as f:
        while True:
            send(s, "EV_MT_COMMAND", command((request % name) + " offset=%d" % offset))
            answer = None
            end = time.time() + 20
            try:
                while answer is None and time.time() < end:
                    g = recv(s, max(0.1, end - time.time()))
                    if g.get("event") == "EV_MT_COMMAND_ANSWER":
                        answer = g.get("kw") or {}
            except socket.timeout:
                pass
            if answer is None:
                print("%s %s FAIL: no answer at offset %d" % (label, name, offset))
                return
            if answer.get("result") != 0:
                print("%s %s FAIL: %s" % (label, name, answer.get("comment")))
                return
            d = answer.get("data") or {}
            if first is None:
                first = d
            if (d.get("size"), d.get("mtime"), d.get("sha256")) != \
                    (first.get("size"), first.get("mtime"), first.get("sha256")):
                print("%s %s FAIL: the size, mtime or sha256 changed at offset %d" % (label, name, offset))
                return
            b = base64.b64decode(d.get("content64", ""))
            if d.get("offset") != offset or len(b) != d.get("length"):
                print("%s %s FAIL: a chunk of %d bytes at %s, asked at %d, says %s bytes" % (
                    label, name, len(b), d.get("offset"), offset, d.get("length")))
                return
            f.write(b)
            offset += len(b)
            chunks += 1
            biggest = max(biggest, len(b))
            if d.get("eof"):
                break
            if not b:
                print("%s %s FAIL: an empty chunk at %d before the end" % (label, name, offset))
                return
    print("%s %s: %d chunks, %d bytes, the biggest %d, sha256 %s" % (
        label, name, chunks, offset, biggest, first.get("sha256")))


def push(s, path, name, chunk):
    """Upload the local file `path` into the store of agent22 as `name`
    with upload-package, `chunk` bytes a request, one request at a time.
    The bytes go in the kw (content64), as a client sends them. Prints
    "PUSH <name>: <n> chunks, <bytes> bytes, complete <c>, already_stored
    <a>, removed <list>", or "PUSH <name> FAIL at <offset>: <reason>:
    <comment>"."""
    import base64
    import hashlib
    with open(path, "rb") as f:
        data = f.read()
    sha = hashlib.sha256(data).hexdigest()
    offset = 0
    chunks = 0
    d = {}
    while True:
        part = data[offset:offset + chunk]
        kw = command("upload-package")
        kw.update({
            "file": name, "size": len(data), "sha256": sha, "offset": offset,
            "content64": base64.b64encode(part).decode(),
        })
        send(s, "EV_MT_COMMAND", kw)
        answer = None
        end = time.time() + 20
        try:
            while answer is None and time.time() < end:
                g = recv(s, max(0.1, end - time.time()))
                if g.get("event") == "EV_MT_COMMAND_ANSWER":
                    answer = g.get("kw") or {}
        except socket.timeout:
            pass
        if answer is None:
            print("PUSH %s FAIL at %d: no answer" % (name, offset))
            return
        d = answer.get("data") or {}
        if answer.get("result") != 0:
            print("PUSH %s FAIL at %d: %s: %s" % (name, offset, d.get("reason"), answer.get("comment")))
            return
        chunks += 1
        if d.get("complete"):
            break
        offset = d.get("received", 0)
    print("PUSH %s: %d chunks, %d bytes, complete %s, already_stored %s, removed %s" % (
        name, chunks, len(data), json.dumps(d.get("complete")), json.dumps(d.get("already_stored")),
        json.dumps(d.get("removed"))))


def read_flood(s, n, name, request="read-built-package file=%s", label="READFLOOD", tail=None):
    """The control center sends `n` read-built-package of the package
    `name` (8 MiB, the default length: an answer of 11 MB) at once, and does
    not read its link for 3 s, as a control center whose link to the node
    is slow. Then it reads the `n` answers: those with the chunk, those
    refused `busy`, and any other. Prints "READFLOOD <name>: <a> answered,
    <b> busy, <c> other, agent22 from <x> to <y> MB (peak)". A `tail`
    command is sent last, in the same burst: its answer is the last one
    (agent22 answers in order), and the line ends with ", then <command>
    <answered|busy|other>"."""
    pid = agent_pid()
    rss0 = rss_mb(pid)
    for i in range(n):
        send(s, "EV_MT_COMMAND", command((request % name) + " offset=0"))
    if tail:
        send(s, "EV_MT_COMMAND", command(tail))
    peak = rss0
    t0 = time.time()
    while time.time() - t0 < 3:
        time.sleep(0.2)
        rss = rss_mb(pid)
        if rss < 0:
            break
        peak = max(peak, rss)
    answered = 0
    busy = 0
    other = 0
    tail_got = "nothing"
    end = time.time() + 60
    try:
        while answered + busy + other < n and time.time() < end:
            g = recv(s, max(0.1, end - time.time()))
            if g.get("event") != "EV_MT_COMMAND_ANSWER":
                continue
            kw = g.get("kw") or {}
            if kw.get("result") == 0:
                answered += 1
            elif (kw.get("data") or {}).get("reason") == "busy":
                busy += 1
            else:
                other += 1
        while tail and tail_got == "nothing" and time.time() < end:
            g = recv(s, max(0.1, end - time.time()))
            if g.get("event") != "EV_MT_COMMAND_ANSWER":
                continue
            kw = g.get("kw") or {}
            if kw.get("result") == 0:
                tail_got = "answered"
            elif (kw.get("data") or {}).get("reason") == "busy":
                tail_got = "busy"
            else:
                tail_got = "other"
    except socket.timeout:
        pass
    print("%s %s: %d answered, %d busy, %d other, agent22 from %d to %d MB (peak)%s" % (
        label, name, answered, busy, other, rss0, peak,
        (", then %s %s" % (tail.split()[0], tail_got)) if tail else ""))


def agent_pid():
    """agent22 of the sandbox (a pid namespace of its own)"""
    import os
    for d in os.listdir("/proc"):
        if d.isdigit():
            try:
                with open("/proc/%s/comm" % d) as f:
                    if f.read().strip() == "yuneta_agent22":
                        return int(d)
            except OSError:
                pass
    return 0


def rss_mb(pid):
    try:
        with open("/proc/%d/status" % pid) as f:
            for line in f:
                if line.startswith("VmRSS:"):
                    return int(line.split()[1]) // 1024
    except OSError:
        pass
    return -1


def tty_bytes(s, secs, name, until=0):
    """What the console `name` writes up the link within `secs` (or until
    `until` bytes), and whether its EV_TTY_CLOSE came"""
    import base64
    n = 0
    closed = False
    end = time.time() + secs
    try:
        while time.time() < end and (not until or n < until):
            g = recv(s, max(0.1, end - time.time()))
            data = g.get("kw", {}).get("data") or {}
            if not isinstance(data, dict) or data.get("name") != name:
                continue
            if g.get("event") == "EV_TTY_DATA":
                n += len(base64.b64decode(data.get("content64") or ""))
            elif g.get("event") == "EV_TTY_CLOSE":
                closed = True
                break
    except socket.timeout:
        pass
    return n, closed


def flood(s):
    """The control center opens a console that floods (`yes`) and does not
    read its link for 8 s: agent22's memory stays bounded and the console
    waits for it (its flow control); then it reads, and the console goes
    on. Up to 7.30.26 agent22 grew until it aborted."""
    pid = agent_pid()
    rss0 = rss_mb(pid)
    send(s, "EV_MT_COMMAND", command("open-console name=f1 process=yes cwd=/yuneta"))
    n, closed = tty_bytes(s, 2, "f1", 100000)
    if n == 0:
        print("FLOOD FAIL: the console wrote nothing up the link")
        return
    ok = True
    peak = rss0
    t0 = time.time()
    while time.time() - t0 < 8:
        time.sleep(0.25)
        rss = rss_mb(pid)
        if rss < 0:
            break
        peak = max(peak, rss)
        if peak - rss0 > 300:
            break
    print("FLOOD: agent22 from %d to %d MB (peak)" % (rss0, peak))
    if rss_mb(pid) < 0:
        print("FLOOD FAIL: agent22 died")
        return
    if peak - rss0 >= 160:
        print("FLOOD FAIL: agent22 grew %d MB while the link was not read" % (peak - rss0))
        ok = False
    n, closed = tty_bytes(s, 15, "f1", 5000000)
    if closed or n < 5000000:
        print("FLOOD FAIL: when the link is read again the console does not go on: %d bytes%s" % (
            n, ", closed" if closed else ""))
        ok = False
    send(s, "EV_MT_COMMAND", command("close-console name=f1"))
    n, closed = tty_bytes(s, 15, "f1")
    if not closed:
        print("FLOOD FAIL: close-console did not close it")
        return
    if ok:
        print("FLOOD OK")


PAD = 1000000       # bytes the control center pads its request with


def flood_pad(s, where):
    """The control center opens a console that floods (`yes`) with its
    request padded with 1 MB -- a key of its own in __md_iev__ ("md"), or
    the `host` of its hop ("hop") -- and does not read its link for 6 s:
    agent22's memory stays bounded. The key of its own is not kept by the
    console's route, so the output comes in small frames; a padded hop
    makes every frame 1 MB, and the console pauses on the bytes waiting
    (console_pause_tx_bytes). Before the fix agent22 kept the whole
    __md_iev__, copied it into every chunk, and paused at 256 messages
    whatever their size."""
    name = "pad" + where
    kw = command("open-console name=%s process=yes cwd=/yuneta" % name)
    if where == "md":
        kw["__md_iev__"]["padding"] = "x" * PAD
    else:
        kw["__md_iev__"]["ievent_gate_stack"][0]["host"] = "x" * PAD
    pid = agent_pid()
    rss0 = rss_mb(pid)
    send(s, "EV_MT_COMMAND", kw)
    peak = rss0
    t0 = time.time()
    while time.time() - t0 < 6:
        time.sleep(0.25)
        rss = rss_mb(pid)
        if rss < 0:
            break
        peak = max(peak, rss)
        if peak - rss0 > 300:
            break
    print("FLOODPAD %s: agent22 from %d to %d MB (peak)" % (where, rss0, peak))
    if rss_mb(pid) < 0:
        print("FLOODPAD %s FAIL: agent22 died" % where)
        return
    ok = True
    if peak - rss0 >= 25:
        print("FLOODPAD %s FAIL: agent22 grew %d MB while the link was not read" % (where, peak - rss0))
        ok = False
    sizes = []
    end = time.time() + 20
    try:
        while time.time() < end and len(sizes) < 30:
            s.settimeout(max(0.1, end - time.time()))
            n = struct.unpack("!I", recv_exact(s, 4))[0] - 4
            g = json.loads(recv_exact(s, n))
            data = g.get("kw", {}).get("data") or {}
            if g.get("event") == "EV_TTY_DATA" and isinstance(data, dict) and data.get("name") == name:
                sizes.append(n)
    except socket.timeout:
        pass
    print("FLOODPAD %s: %d frames of output, the biggest %d bytes" % (where, len(sizes), max(sizes or [0])))
    if len(sizes) < 30:
        print("FLOODPAD %s FAIL: when the link is read the console does not go on" % where)
        ok = False
    if where == "md" and max(sizes or [0]) >= 16384:
        print("FLOODPAD md FAIL: the padding of the request travels in every frame")
        ok = False
    send(s, "EV_MT_COMMAND", command("close-console name=%s" % name))
    n, closed = tty_bytes(s, 15, name)
    if not closed:
        print("FLOODPAD %s FAIL: close-console did not close it" % where)
        return
    if ok:
        print("FLOODPAD %s OK" % where)


def main():
    global ASSERTION_KEY, NODE
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(sys.argv[1], sys.argv[2])
    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("127.0.0.1", int(sys.argv[3])))
    ls.listen(1)
    ls.settimeout(40)
    s = ctx.wrap_socket(ls.accept()[0], server_side=True)

    card = recv(s, 10)
    print("got", card["event"])
    print("CARD runtime_from %s" % card["kw"].get("runtime_from"))
    print("CARD development_machine %s" % json.dumps(card["kw"].get("development_machine")))
    NODE = card["kw"].get("id", "")
    hop = card["kw"]["__md_iev__"]["ievent_gate_stack"][0]
    send(s, "EV_IDENTITY_CARD_ACK", {
        "result": 0,
        "data": {},
        "__md_iev__": {
            "ievent_gate_stack": [
                routing(hop.get("src_yuno", ""), hop.get("src_role", ""), hop.get("src_service", ""))
            ],
            "__msg_type__": "__answer__",
        },
    })
    time.sleep(0.5)

    for line in sys.argv[4:]:
        if line == "FLOOD":
            flood(s)
            continue
        if line.startswith("FLOODPAD "):
            flood_pad(s, line.split()[1])
            continue
        if line.startswith("SH "):
            import subprocess
            # The child writes to our stdout file: what we buffered goes first
            sys.stdout.flush()
            rc = subprocess.call(["sh", "-c", line[3:]])
            print("SH %r: exit %d" % (line[3:], rc))
            continue
        if line.startswith("FETCH "):
            fetch(s, *line.split()[1:3])
            continue
        if line.startswith("PUSH "):
            path, name, chunk = line.split()[1:4]
            push(s, path, name, int(chunk))
            continue
        if line.startswith("FETCHFILE "):
            path, out = line.split()[1:3]
            fetch(s, path, out, "read-file-chunk path=%s", "FETCHFILE")
            continue
        if line.startswith("READFLOOD "):
            n, name = line.split()[1:3]
            read_flood(s, int(n), name)
            continue
        if line.startswith("READFLOODFILE "):
            n, path = line.split()[1:3]
            read_flood(s, int(n), path, "read-file-chunk path=%s", "READFLOODFILE")
            continue
        if line.startswith("READFLOODLIST "):
            n, path, dir_ = line.split()[1:4]
            read_flood(s, int(n), path, "read-file-chunk path=%s", "READFLOODLIST",
                       tail="list-directory path=%s" % dir_)
            continue
        show_data = False
        if line.startswith("DATA "):
            show_data = True
            line = line[5:]
        if line.startswith("ASSERTION_KEY "):
            ASSERTION_KEY = line.split(" ", 1)[1]
            continue
        extra = {}
        if line.startswith("KW ") or line.startswith("AS ") and " KW " in line:
            head, js = line.split(" -- ", 1)
            extra = json.loads(js)
            line_cmd = head.replace("KW ", "", 1)
        else:
            line_cmd = line
        if line_cmd.startswith("AS "):
            user, cmd = line_cmd.split(" ", 2)[1:]
            kw = command(cmd)
            kw["__operator_assertion__"] = assertion(user)
        else:
            kw = command(line_cmd)
        kw.update(extra)
        send(s, "EV_MT_COMMAND", kw)
        got = []
        # What comes in 2 s. A machine with load can answer later: a command
        # with an answer waits for it, and write-tty has none
        end = time.time() + 2
        last = time.time() + 30
        answered = kw["__command__"].startswith("write-tty")
        try:
            while time.time() < (end if answered else last):
                got.append(recv(s, max(0.1, (end if answered else last) - time.time())))
                if got[-1].get("event") == "EV_MT_COMMAND_ANSWER":
                    answered = True
        except socket.timeout:
            pass
        except (ConnectionError, ssl.SSLError, OSError) as e:
            print("LINE %r: the link was closed (%s)" % (line, e))
            return 2
        shown = []
        for g in got:
            kw = g.get("kw", {})
            shown.append([g.get("event"), kw.get("result"),
                (kw.get("data") or {}).get("name") if g.get("event") == "EV_TTY_CLOSE" else None])
        print("LINE %r: %s" % (line, json.dumps(shown)))
        for g in got:
            if g.get("event") == "EV_MT_COMMAND_ANSWER":
                print("COMMENT %r: %s" % (line, (g.get("kw", {}) or {}).get("comment")))
                if show_data:
                    print("DATA %r: %s" % (line, json.dumps((g.get("kw", {}) or {}).get("data"))))
    print("LINK ALIVE")
    s.close()
    return 0


sys.exit(main())
