#!/usr/bin/env python3
#
#   The peer of tests/c/c_agent_alerts: the alerts of a node (list-alerts) and
#   their emails, with the real agent, a yuno that says what it is told to say
#   (status_teller) and the real emailsender, with an account of no server.
#
#   0. The agent is degraded in this sandbox (no certificate for its 1993), and
#      it is in list-alerts too.
#   1. An alert of a yuno: in its row of check-yunos, whose verdict is ok, and
#      in list-alerts. With no alert_to there is no email.
#   2. alert_to written: the alert that lasts already has to be mailed.
#   3. No emailsender runs: the agent says it once (run_test.sh looks at the
#      log), and the email goes when an emailsender plays (it connects before,
#      with its queue closed). One that cannot write its queue refuses the
#      email: the agent says it once, the alert is not mailed, and the email
#      goes when the queue can be written.
#   4. The alert is over: another email.
#   5. Degraded and ok again before the email: one email says both.
#   6. The yuno dies: its watcher launches it again, and one email says it.
#      The alert that it had, and does not say again, is over.
#   7. The yuno's own alert, disk_low, with disk_alert_percent 101 and then 0.
#   8. The agent gets a certificate that expires in 5 days: it is not degraded
#      any more, and has the alert certificate_expires until its renewal.
#   9. An emailsender that is alive and does not answer (SIGSTOP): its alert is
#      not mailed after 10 s, and the email goes when it answers.
#   10. kill-yuno: an alert of the yuno is over, and nobody is told that it ended.
#      The yuno is degraded too, and it says that it is ok while it stops, with
#      its alert: that does not bring the alert back.
#   11. A yuno that is launched and does not connect (alert_not_connected, 4 s
#      here): one that ends by itself, one with a launch that fails, and one
#      that nobody knows how it ended. Each one is an alert `down`, and it is
#      over when the yuno connects, or with kill-yuno. With 0 there is no
#      alert, but the one of a launch that fails (up to 7.48.1, neither).
#      A launch that fails before there is a process has it too. disable-yuno
#      ends it, and says it.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#

import asyncio
import base64
import glob
import importlib.util
import json
import os
import shutil
import signal
import sys
import time

spec = importlib.util.spec_from_file_location(
    "sandbox_client", os.path.join(os.path.dirname(os.path.realpath(__file__)), "sandbox_client.py"))
sandbox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sandbox)
check, ask, alive = sandbox.check, sandbox.ask, sandbox.alive

HERE = os.path.dirname(os.path.realpath(__file__))
YID = ""        # status_teller
EID = ""        # emailsender


async def tell(ws, command):
    r = await ask(ws, "command-yuno id=%s service=status_teller command=%s" % (YID, command), {})
    check("%s: %s" % (command, r.get("comment")), r.get("result") == 0)


async def alerts(ws):
    """The alerts of the yunos. The agent has one of its own, checked apart:
    this sandbox has no certificate for its 1993"""
    r = await ask(ws, "list-alerts", {})
    return [row for row in r.get("data") or [] if row.get("yuno_id")]


async def alerts_when(ws, what, condition, secs=6):
    end = time.monotonic() + secs
    rows = await alerts(ws)
    while time.monotonic() < end and not condition(rows):
        await asyncio.sleep(0.05)
        rows = await alerts(ws)
    check("%s: %s" % (what, rows), condition(rows))
    return rows


async def emails(ws):
    """The emails in the queue of the emailsender (its server does not answer)"""
    r = await ask(ws, "command-yuno id=%s service=emailsender command=list-queues" % EID, {})
    return (r.get("data") or {}).get("emails_queue") or []


async def next_email(ws, what, n, texts, secs=10):
    """The email number `n` of the queue has `texts`, in their order"""
    end = time.monotonic() + secs
    queue = await emails(ws)
    while time.monotonic() < end and len(queue) < n:
        await asyncio.sleep(0.1)
        queue = await emails(ws)
    check("%s: %d emails, expected %d" % (what, len(queue), n), len(queue) == n)
    if len(queue) < n:
        raise SystemExit("no more checks without that email")
    email = queue[n - 1]
    body = email.get("body") or ""
    at = 0
    for text in texts:
        at = body.find(text, at)
        if at < 0:
            break
    check("%s: %s | %s" % (what, email.get("subject"), body.replace("\n", " / ")), at >= 0)
    check("%s: to %s" % (what, email.get("to")), email.get("to") == "ops@example.com")


async def email_with(ws, what, first, texts, secs=10):
    """An email of the queue, from the number `first`, has `texts`"""
    end = time.monotonic() + secs
    bodies = []
    while time.monotonic() < end:
        bodies = [email.get("body") or "" for email in (await emails(ws))[first - 1:]]
        if any(all(text in body for text in texts) for body in bodies):
            check("%s: an email with %s" % (what, texts), True)
            return
        await asyncio.sleep(0.1)
    check("%s: an email with %s: %s" % (what, texts, bodies), False)


async def install(ws, role, binary, config):
    content64 = base64.b64encode(open(binary, "rb").read()).decode()
    for cmd, kw in (
        ("install-binary", {"id": role, "content64": content64}),
        ("create-config", {"id": role + ".x", "content64": base64.b64encode(json.dumps(config).encode()).decode()}),
        ("create-yuno", {"realm_id": "w.prod.test", "yuno_role": role, "yuno_name": "x"}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check("%s: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "list-yunos", {"yuno_role": role})
    yid = r["data"][0]["id"]
    running = await sandbox.run_and_wait(ws, yid)
    check("%s runs" % role, running is not None)
    return yid, running


async def write_agent(ws, attribute, value):
    r = await ask(ws, "command-agent service=__yuno__ command=write-attr gobj_name=agent "
        "attribute=%s value=%d" % (attribute, value), {})
    check("11. %s=%d: %s" % (attribute, value, r.get("comment")), r.get("result") == 0)


async def launch(ws, what, n, attrs):
    """update-config and run-yuno. The answer of run-yuno waits for a yuno that does not come:
    it goes on a session of its own"""
    config = {"__version__": "1", "__description__": "sandbox", "global": dict(attrs, n=n)}
    r = await ask(ws, "update-config", {"id": "status_teller.x",
        "content64": base64.b64encode(json.dumps(config).encode()).decode()})
    check("%s: update-config: %s" % (what, r.get("comment")), r.get("result") == 0)
    await asyncio.sleep(1.2)        # the launch before is over: timeout_expiration, 1 s here
    other, ack = await sandbox.session()
    await other.send(sandbox.command("run-yuno", {"id": YID}))
    return other


async def never_connects(ws):
    def one(detail):
        return lambda rows: [(r.get("kind"), r.get("why")) for r in rows] == [("down", "not_connected")] \
            and rows[0].get("yuno") == "status_teller^x" and detail in rows[0].get("detail", "")

    await write_agent(ws, "timeout_expiration", 1000)
    await write_agent(ws, "alert_not_connected", 4000)

    #   It ends by itself
    n = len(await emails(ws))
    start = time.monotonic()
    other = await launch(ws, "11. it ends", 11, {"C_STATUS_TELLER.end_at_start": "zero"})
    await alerts_when(ws, "11. it ended by itself",
        one("it was launched and did not connect: it ended by itself with exit code 0. "
            "Its last error: It cannot go on: exiting"), secs=10)
    check("11. not before its time: %.1f s" % (time.monotonic() - start), time.monotonic() - start >= 4)
    await other.close()
    await email_with(ws, "11. the email", n + 1, ["Started:", "status_teller^x: down (not_connected)"])

    #   It connects
    other = await launch(ws, "11. it runs", 12, {})
    await alerts_when(ws, "11. over when it connects", lambda rows: rows == [])
    await email_with(ws, "11. over", n + 1, ["Over:", "status_teller^x: down (not_connected)"])
    await other.close()
    await asyncio.sleep(5)
    rows = await alerts(ws)
    check("11. a yuno that connected has no alert after its time: %s" % rows, rows == [])
    r = await ask(ws, "kill-yuno", {"id": YID}, secs=30)
    check("11. kill-yuno: %s" % r.get("comment"), r.get("result") == 0)
    end = time.monotonic() + 10
    while sandbox.processes_named("status_teller") and time.monotonic() < end:
        await asyncio.sleep(0.1)

    #   Its launch fails: there is nothing to wait for
    r = await ask(ws, "list-binaries", {"id": "status_teller"})
    binary = (r.get("data") or [{}])[0].get("binary")
    os.rename(binary, binary + ".good")

    def program(text):
        with open(binary, "w") as f:
            f.write(text)
        os.chmod(binary, 0o755)

    program("#!/bin/sh\nexit 3\n")
    other = await launch(ws, "11. a launch that fails", 13, {})
    await alerts_when(ws, "11. a launch that fails", one("its launch failed. It ended before its start"), secs=3)
    await other.close()
    r = await ask(ws, "kill-yuno", {"id": YID}, secs=30)
    check("11. kill-yuno of one that does not live: %s" % r.get("comment"), r.get("result") == -1)
    await alerts_when(ws, "11. kill-yuno ends its alert", lambda rows: rows == [], secs=2)

    #   Its launch fails before there is a process: its directory is a file
    bin_dir = glob.glob("/yuneta/realms/**/status_teller^%s/bin" % YID, recursive=True)[0]
    os.rename(bin_dir, bin_dir + ".good")
    with open(bin_dir, "w") as f:
        f.write("not a directory")
    other = await launch(ws, "11. it cannot be launched", 131, {})
    await alerts_when(ws, "11. it cannot be launched", one("it cannot be launched: the log of the agent has the cause"),
        secs=3)
    await other.close()
    os.unlink(bin_dir)
    os.rename(bin_dir + ".good", bin_dir)

    #   Nobody wrote how it ended. The alert that lasts keeps its text: it is ended before
    await write_agent(ws, "alert_not_connected", 0)
    os.unlink(binary)
    os.rename(binary + ".good", binary)
    other = await launch(ws, "11. it runs again", 14, {})
    await alerts_when(ws, "11. over again", lambda rows: rows == [])
    await other.close()
    r = await ask(ws, "kill-yuno", {"id": YID}, secs=30)
    check("11. kill-yuno again: %s" % r.get("comment"), r.get("result") == 0)
    end = time.monotonic() + 10
    while sandbox.processes_named("status_teller") and time.monotonic() < end:
        await asyncio.sleep(0.1)
    os.rename(binary, binary + ".good")
    program("#!/bin/sh\nexit 0\n")

    #   With 0, no alert
    other = await launch(ws, "11. with no alert", 15, {})
    await asyncio.sleep(5)
    rows = await alerts(ws)
    check("11. alert_not_connected 0: no alert: %s" % rows, rows == [])
    await other.close()
    program("#!/bin/sh\nexit 3\n")
    other = await launch(ws, "11. a launch that fails, with 0", 151, {})
    await alerts_when(ws, "11. a launch that fails, with 0", one("its launch failed. It ended before its start"), secs=3)
    await other.close()
    await ask(ws, "kill-yuno", {"id": YID}, secs=30)
    await alerts_when(ws, "11. kill-yuno ends it, with 0", lambda rows: rows == [], secs=2)
    program("#!/bin/sh\nexit 0\n")

    await write_agent(ws, "alert_not_connected", 4000)
    n = len(await emails(ws))
    other = await launch(ws, "11. no end known", 16, {})
    await alerts_when(ws, "11. no end known",
        one("it was launched and did not connect in 4 s, and its end is not known"), secs=8)
    await other.close()
    await email_with(ws, "11. no end known", n + 1, ["Started:", "status_teller^x: down (not_connected)"])
    n = len(await emails(ws))
    r = await ask(ws, "disable-yuno", {"id": YID}, secs=30)
    check("11. disable-yuno: %s" % r.get("comment"), r.get("result") == 0)
    await email_with(ws, "11. disable-yuno ends its alert", n + 1, ["Over:", "status_teller^x: down (not_connected)"])
    os.unlink(binary)
    os.rename(binary + ".good", binary)


async def main(teller, emailsender):
    global YID, EID
    ws, ack = await sandbox.session()
    check("a session of ycommand on 1991", ack.get("result") == 0)
    await asyncio.sleep(6)      # the agent runs its enabled yunos once, some 3 s after its start
    r = await ask(ws, "create-realm", {"id": "w.prod.test", "realm_owner": "t", "realm_role": "prod",
        "realm_name": "w", "realm_env": "test", "bind_ip": "127.0.0.1"})
    check("create-realm: %s" % r.get("comment"), r.get("result") == 0)
    YID, running = await install(ws, "status_teller", teller,
        {"__version__": "1", "__description__": "sandbox", "global": {"n": 1}})

    #   0. The agent's own
    r = await ask(ws, "list-alerts", {})
    own = [row for row in r.get("data") or [] if not row.get("yuno_id")]
    check("0. the agent says its own fault: %s" % own,
        [(row.get("kind"), row.get("why")) for row in own] == [("degraded", "no_tls_context")])

    #   1. An alert, and nobody to say it
    await alerts_when(ws, "1. nothing to look at", lambda rows: rows == [])
    await tell(ws, "tell-alert is_alert=1 why=disk_low about=/data detail='less than 10% free'")
    rows = await alerts_when(ws, "1. the alert", lambda rows: len(rows) == 1)
    row = rows[0] if rows else {}
    check("1. its row", (row.get("yuno_id"), row.get("yuno"), row.get("kind"), row.get("why"), row.get("id"),
        row.get("detail"), row.get("mailed")) ==
        (YID, "status_teller^x", "alert", "disk_low", "/data", "less than 10% free", False))
    check("1. since: %s" % row.get("since"), abs(row.get("since", 0) - time.time()) < 5)
    row, data = await sandbox.check_yunos(ws, YID, {})
    check("1. check-yunos: verdict %s, alerts %s" % (row.get("verdict"), row.get("alerts")),
        row.get("verdict") == "ok" and [a.get("why") for a in row.get("alerts") or []] == ["disk_low"])

    #   2 and 3. alert_to, with no emailsender; then it comes
    r = await ask(ws, "command-agent service=__yuno__ command=write-attr gobj_name=agent "
        "attribute=alert_to value=ops@example.com", {})
    check("2. alert_to: %s" % r.get("comment"), r.get("result") == 0)
    await asyncio.sleep(4)      # alert_delay is 3 s
    rows = await alerts(ws)
    check("3. not mailed yet", len(rows) == 1 and rows[0].get("mailed") is False)
    EID, row = await install(ws, "emailsender", emailsender, {"__version__": "1", "__description__": "sandbox",
        "global": {"emailsender.url": "smtps://127.0.0.1:1", "emailsender.from": "node@example.com",
            "emailsender.username": "node", "emailsender.password": "x"}})
    epid = row["yuno_pid"]
    await asyncio.sleep(0.5)
    rows = await alerts(ws)
    check("3. an emailsender that does not play takes no email", len(rows) == 1 and rows[0].get("mailed") is False)
    r = await ask(ws, "play-yuno", {"id": EID}, secs=30)
    check("3. play-yuno: %s" % r.get("comment"), r.get("result") == 0)
    keys = glob.glob("/yuneta/**/emails_queue/keys", recursive=True)    # in the 3 s of alert_delay
    check("3. the queue of the emailsender: %s" % keys, len(keys) == 1)
    os.rename(keys[0], keys[0] + ".away")
    open(keys[0], "w").close()
    await asyncio.sleep(9.5)        # two emails refused, 5 s between them
    rows = await alerts(ws)
    check("3. an email that is not queued: not mailed", len(rows) == 1 and rows[0].get("mailed") is False)
    os.unlink(keys[0])
    os.rename(keys[0] + ".away", keys[0])
    await next_email(ws, "3. the email of its start", 1,
        ["Started:", "status_teller^x: alert (disk_low): less than 10% free"])
    rows = await alerts(ws)
    check("3. mailed", len(rows) == 1 and rows[0].get("mailed") is True)

    #   4. Over
    await tell(ws, "tell-alert is_alert=0 why=disk_low about=/data")
    await alerts_when(ws, "4. over", lambda rows: rows == [])
    await next_email(ws, "4. the email of its end", 2,
        ["Over:", "status_teller^x: alert (disk_low)", ", over "])

    #   5. Degraded and ok again
    await tell(ws, "tell-health is_health=degraded why=db_down detail='no database'")
    await alerts_when(ws, "5. degraded", lambda rows: [r.get("kind") for r in rows] == ["degraded"])
    await tell(ws, "tell-health is_health=ok")
    await alerts_when(ws, "5. ok", lambda rows: rows == [])
    await next_email(ws, "5. one email of both", 3,
        ["Started, and over now:", "status_teller^x: degraded (db_down): no database"])

    #   6. It dies with an alert, and its watcher launches it again
    await tell(ws, "tell-alert is_alert=1 why=job_stuck")
    await next_email(ws, "6. an alert", 4, ["Started:", "alert (job_stuck)"])
    os.kill(running["yuno_pid"], signal.SIGKILL)
    await alerts_when(ws, "6. down", lambda rows: "down" in [r.get("kind") for r in rows])
    await alerts_when(ws, "6. it runs again", lambda rows: rows == [])
    await next_email(ws, "6. one email", 5,
        ["Started, and over now:", "status_teller^x: down (link_closed)", "Over:", "alert (job_stuck)"])

    #   7. A disk with little room
    async def disk_alert_percent(value):
        r = await ask(ws, "command-yuno id=%s service=__yuno__ command=write-attr gobj_name=x "
            "attribute=disk_alert_percent value=%d" % (YID, value), {})
        check("7. disk_alert_percent %d: %s" % (value, r.get("comment")), r.get("result") == 0)

    await disk_alert_percent(101)
    rows = await alerts_when(ws, "7. disk_low", lambda rows: [r.get("why") for r in rows] == ["disk_low"])
    check("7. its text", rows and rows[0]["detail"].startswith("less than 101% free in the filesystem of /yuneta, of "))
    await asyncio.sleep(2.5)        # some ticks of the yuno
    rows = await alerts(ws)
    check("7. it lasts", [r.get("why") for r in rows] == ["disk_low"])
    await disk_alert_percent(0)
    await alerts_when(ws, "7. over", lambda rows: rows == [])

    #   8. The certificate of the agent
    async def certificate(days, expected):
        for ext in ("key", "crt"):
            shutil.copy(os.path.join(HERE, "days%d.%s" % (days, ext)), "/yuneta/agent/certs/yuneta_agent." + ext)
        r = await ask(ws, "command-agent service=__yuno__ command=reload-certs", {})
        check("8. reload-certs: %s" % r.get("comment"), r.get("result") == 0)
        end = time.monotonic() + 5
        while time.monotonic() < end:   # an alert is told in the next tick of the yuno
            r = await ask(ws, "list-alerts", {})
            own = [row for row in r.get("data") or [] if not row.get("yuno_id")]
            if [row.get("why") for row in own] == expected:
                break
            await asyncio.sleep(0.1)
        return own

    own = await certificate(5, ["certificate_expires"])
    check("8. it expires in 5 days: %s" % own, [(row.get("kind"), row.get("why")) for row in own] ==
        [("alert", "certificate_expires")] and "CN" in own[0]["detail"] and " expires on 20" in own[0]["detail"])
    await asyncio.sleep(2.5)
    r = await ask(ws, "list-alerts", {})
    check("8. it lasts", "certificate_expires" in [row.get("why") for row in r.get("data") or []])
    own = await certificate(365, [])
    check("8. renewed: %s" % own, own == [])

    #   9. An emailsender that does not answer
    n = len(await emails(ws))
    os.kill(epid, signal.SIGSTOP)
    await tell(ws, "tell-alert is_alert=1 why=nobody_answers")
    await alerts_when(ws, "9. in an email", lambda rows: [r.get("mailed") for r in rows] == [True])
    await alerts_when(ws, "9. no answer: not mailed", lambda rows: [r.get("mailed") for r in rows] == [False], secs=12)
    os.kill(epid, signal.SIGCONT)
    await email_with(ws, "9. it answers", n + 1, ["Started:", "alert (nobody_answers)"])
    await alerts_when(ws, "9. mailed", lambda rows: [r.get("mailed") for r in rows] == [True], secs=10)
    await tell(ws, "tell-alert is_alert=0 why=nobody_answers")
    await email_with(ws, "9. over", n + 1, ["Over:", "alert (nobody_answers)"])

    #   10. Stopped by the agent
    n = len(await emails(ws))
    await tell(ws, "tell-alert is_alert=1 why=job_stuck")
    await tell(ws, "tell-health is_health=degraded why=db_down")
    await email_with(ws, "10. an alert", n + 1, ["Started:", "alert (job_stuck)", "degraded (db_down)"])
    n = len(await emails(ws))
    r = await ask(ws, "kill-yuno", {"id": YID}, secs=30)
    check("10. kill-yuno: %s" % r.get("comment"), r.get("result") == 0)
    end = time.monotonic() + 10
    while sandbox.processes_named("status_teller") and time.monotonic() < end:
        await asyncio.sleep(0.1)
    check("10. it ended", not sandbox.processes_named("status_teller"))
    await asyncio.sleep(0.5)
    rows = await alerts(ws)
    check("10. what it said while it stopped starts no alert: %s" % rows, rows == [])
    await email_with(ws, "10. over", n + 1, ["Over:", "alert (job_stuck)"])
    last = [email.get("body") or "" for email in (await emails(ws))[n:]]
    check("10. nobody is told that it ended, nor a start: %s" % last,
        not any("down (" in body or "Started" in body for body in last))

    await never_connects(ws)

    r = await ask(ws, "kill-yuno", {"id": EID}, secs=30)
    check("kill-yuno of the emailsender: %s" % r.get("comment"), r.get("result") == 0)
    await ws.close()


try:
    asyncio.run(asyncio.wait_for(main(*sys.argv[1:]), 170))
except asyncio.TimeoutError:
    check("the client ends in 170 s", False)
if sandbox.failures:
    print("%d check(s) failed" % len(sandbox.failures))
    sys.exit(1)
sys.exit(0)
