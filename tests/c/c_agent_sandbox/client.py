#
#   A peer of the agent's 1991, its frames written by hand
#
#   Run by run_test.sh inside the sandbox. In order:
#
#   1. write-tty of a console that is not there, the kw with a gbuffer
#      (a serialized `__gbuffer___`, which the gate turns into a gbuffer of
#      the kw): the agent answers EV_TTY_CLOSE, and released that gbuffer
#      twice up to 7.30.17;
#   2. check-realm, dir-logs, dir-local-data and update-binary of an id
#      that is not there, with a gbuffer: released twice too;
#   3. list-yunos and command-yuno with a gbuffer of 200 KB: the filter
#      kept a reference of the gbuffer that nobody released (the gbmem audit
#      at the end of the agent, read by run_test.sh);
#   4. a yuno installed and run by the agent (logcenter), then identity
#      cards that the agent refuses, each naming a pid:
#        - an unknown yuno, the pid of a decoy process: the decoy lives;
#        - a second instance of the running yuno, the pid of a decoy: lives;
#        - a second instance of the running yuno, the pid of that yuno: it
#          is killed (a process of its own: what the SIGKILL is for);
#        - an unknown yuno, pid -1: nothing is killed. Up to 7.30.17 the
#          agent sent SIGKILL to the pid of every card it refused, and -1 is
#          every process of the user: this peer too (run_test.sh fails).
#      The yuno killed stays down: the agent sends its watcher a SIGQUIT
#      before the SIGKILL (since 7.34.22 a watcher relaunches a child ended
#      by SIGKILL), and a run-yuno runs it again.
#   5. a card the agent ACCEPTS, of a yuno registered and not running, with
#      pid -1 and watcher_pid -1: neither is recorded (a WARNING), and a
#      kill-yuno of it is refused (no pid). Up to 7.30.17 the agent recorded
#      the card's pids and kill-yuno sent SIGQUIT to pid -1.
#   6. trace-on-yuno and trace-off-yuno of the running logcenter: without
#      a level, or with one that is not global, trace-on-yuno is refused,
#      lists the global levels and sets nothing; with levels it sets them in
#      the yuno (its get-global-trace says them, a second call adds to them)
#      and `traced` is true; trace-off-yuno resets them all and `traced` is
#      false. Three times. Each answer of the yuno goes to the agent
#      (run_test.sh: no "a command of the agent to a yuno failed", and no
#      memory left). Up to 7.30.21 trace-on-yuno set the user levels of the
#      yuno's root gobj, which has none: nothing was traced. Up to 7.30.18
#      the command named no gobj (the yuno answered "gobj not found: ''"),
#      trace-off-yuno's answer reached this peer as a second answer, and
#      each call left the yunos found in the agent.
#
#   7. a crash of the running logcenter (SIGSEGV): its watcher relaunches
#      it, a run-yuno asked while the watcher waits launches nothing (the
#      watcher is a process of the yuno), and the agent registers the
#      relaunched one: one instance, and no "ALREADY living" beyond the two
#      cards of 4 (run_test.sh). It is the order of events of a relaunch by
#      the watcher that meets a launch by the agent. Then a SIGKILL from
#      outside the agent, the signal of the OOM killer: the same watcher
#      relaunches it (up to 7.34.21 it stayed down). Then kill-yuno force=1:
#      the agent stops its watcher first, and it stays down.
#   8. trace-on-yuno and trace-off-yuno of a yuno not connected (killed):
#      refused, naming it, and `traced` not touched; run again it has its
#      saved trace, and a trace-off then resets it. Up to 7.30.22
#      trace-off-yuno answered 0 and set traced false, and the yuno came
#      back traced.
#   9. delete-yuno whole=1 removes the trace the yuno saved (an emailsender:
#      logcenter's domain_dir is fixed in its binary): created again with
#      the same id, it traces nothing. Up to 7.30.22 the saved trace came
#      back in the new yuno.
#  10. delete-yuno yuno_release=<its only release> takes the whole yuno:
#      it removes the saved trace too. Up to 7.30.23 only whole=1 did, and
#      the trace came back in the yuno created again.
#  11. a run-yuno that plays keeps its requester for the answer of the play
#      of that launch only: a play-yuno, then a relaunch by the watcher
#      after a crash, answer nothing more to the session that ran it, nor to
#      one that took its channel. Up to 7.30.26 the relaunch answered that
#      run-yuno again, to whoever held the channel.
#  12. a run-yuno of a yuno that plays by itself (must_play true): the
#      session that ran it gets the answer of the run and the one of the
#      play, once (a relaunch by the watcher answers nothing more); a
#      session that leaves before the yuno reaches the agent (the yuno held
#      with SIGSTOP) gets nothing, and neither does the session that takes
#      its channel.
#
#  13. cert-sync: the copy command of agent.json writes down each run and
#      exits with the code written in /yuneta/store/fake-copy-rc (with
#      /yuneta/store/fake-copy-touch it also grows a .crt of the store).
#      75 is what copy-certs.sh exits with when another run holds its
#      lock: cert-sync-now says `busy`, not `copy-script-failed`, counts
#      no failure, and its comment says the result; busy with a .crt that
#      changed is `reloaded`. Two busy ticks and a free one: no INFO. The
#      third busy tick since the copy last ran past the lock: ONE WARNING;
#      a copy that fails (1) after it is `copy-script-failed`, keeps the
#      streak and says no "free again"; a free tick then: ONE INFO
#      (run_test.sh counts them). A copy that does not end (with
#      /yuneta/store/fake-copy-hang) is killed in cert_sync_copy_timeout, 4 s
#      here, and it is `copy-script-failed`: before, the agent waited for it
#      for ever. write-attr cert_sync_enabled=0 stops the
#      sync (cert-sync-now runs no copy and says so), =1 arms it again, and
#      write-attr cert_sync_interval_sec arms it with the new interval; a
#      change of the store before either write-attr is reloaded at the
#      next tick (the arm keeps the baseline of the last tick). A
#      busy run used to exit 0 (`no-change`), and a write-attr of either
#      attribute did nothing until the agent restarted.
#
#  14-18. See the comment of each one in main().
#  19. The grant of a role of a leaf follows the binary: the stored
#      agent-read is cut down to `help` and a realm is given a range; with
#      --after-restart (run_test.sh restarts the agent on the same store)
#      agent-read grants the commands of the binary again, and the range
#      was kept on disk. Up to 7.34.45 neither one came back. The same
#      with agent-deploy-configs-store, a child role that names commands.
#  20-25. See the comment of each one in main().
#
#   kill-yuno answers when the yuno left the agent, and its watcher ends
#   right after: until then a run-yuno is refused ("alive but not
#   connected"), so a kill waits for both. trace-on-yuno answers once it
#   sent the order, and the yuno saves its trace when it takes it: the file
#   is waited for.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import hashlib
import json
import os
import signal
import subprocess
import sys
import time

import websockets

URL = "ws://127.0.0.1:1991"
YUNO_BINARY = sys.argv[1]
OTHER_BINARY = sys.argv[2] if len(sys.argv) > 2 else ""  # a yuno whose domain_dir the agent gives
AFTER_RESTART = sys.argv[1:2] == ["--after-restart"]  # the second pass, see 19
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


def card(role, pid, yuno_id="", yuno_name="x", yuno_release="1", realm_id="", watcher_pid=0):
    kw = {
        "yuno_role": role, "yuno_id": yuno_id, "yuno_name": yuno_name, "yuno_tag": "",
        "yuno_version": "1", "yuno_release": yuno_release, "yuneta_version": "",
        "playing": False, "pid": pid, "watcher_pid": watcher_pid,
        "jwt": "", "username": "yuneta", "launch_id": 0, "yuno_startdate": "",
        "id": "sandbox", "realm_id": realm_id, "required_services": [],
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


def gbuffer(size):
    return {"label": "", "data": base64.b64encode(b"g" * size).decode()}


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


async def agent_read_commands(ws):
    """The commands that the stored role agent-read grants (19)"""
    r = await ask(ws, "command-agent service=treedb_authzs command=get-node topic_name=roles"
        " node_id=agent-read", {})
    data = r.get("data") or {}
    return (data.get("parameters") or {}).get("command") or []


async def configs_store_permissions(ws):
    """The permissions that the stored agent-deploy-configs-store grants (19)"""
    r = await ask(ws, "command-agent service=treedb_authzs command=get-node topic_name=roles"
        " node_id=agent-deploy-configs-store", {})
    return [x.get("permission") for x in (r.get("data") or {}).get("permissions") or []]


async def connect():
    for i in range(300):    # the agent is starting: up to 30 s
        try:
            return await websockets.connect(URL, max_size=None)
        except OSError:
            await asyncio.sleep(0.1)
    raise SystemExit("the agent never listened on " + URL)


async def session(role="ycommand", **kw):
    ws = await connect()
    await ws.send(card(role, os.getpid(), **kw))
    got = await answers(ws, 10, lambda g: g[-1].get("event") == "EV_IDENTITY_CARD_ACK")
    ack = got[-1]["kw"] if got else {}
    return ws, ack


def processes_named(name):
    pids = []
    for d in os.listdir("/proc"):
        if not d.isdigit():
            continue
        try:
            with open("/proc/%s/cmdline" % d, "rb") as f:
                argv0 = f.read().split(b"\0")[0].decode(errors="replace")
        except OSError:
            continue
        if os.path.basename(argv0) == name and alive(int(d)):
            pids.append(int(d))
    return pids


def alive(pid):
    try:
        with open("/proc/%d/stat" % pid) as f:
            return f.read().split(") ")[1].split()[0] != "Z"
    except OSError:
        return False


async def run_and_wait(ws, yid):
    """run-yuno, then wait until the yuno answers a command (connected)"""
    r = await ask(ws, "run-yuno", {"id": yid}, secs=30)
    if r.get("result") != 0:
        print("run-yuno %s: %s" % (yid, r.get("comment")))
        return None
    for i in range(300):    # up to 30 s
        r = await ask(ws, "command-yuno id=%s service=__root__ command=get-global-trace" % yid, {})
        if r.get("result") == 0:
            r = await ask(ws, "list-yunos", {"id": yid})
            rows = r.get("data") or []
            return rows[0] if rows else None
        await asyncio.sleep(0.1)
    return None


async def kill_and_wait(ws, yid, row, force=False):
    """kill-yuno of the yuno of `row` (list-yunos), and wait until it and
    its watcher are gone. kill-yuno answers when the yuno left the agent;
    its watcher ends right after (its child ended with 0), and until then a
    run-yuno is refused ("alive but not connected"), as it must be while a
    process of the yuno lives. With `force`, kill-yuno force=1: SIGKILL,
    after a SIGQUIT to the watcher"""
    pid = row.get("yuno_pid") or 0
    watcher_pid = row.get("watcher_pid") or 0
    kw = {"id": yid}
    how = "kill-yuno"
    if force:
        kw["force"] = True
        how = "kill-yuno force=1"
    r = await ask(ws, "kill-yuno", kw, secs=30)
    check("%s %s: %s" % (how, yid, r.get("comment")), r.get("result") == 0)
    for i in range(100):
        r = await ask(ws, "list-yunos", {"id": yid})
        rows = r.get("data") or []
        if not alive(pid) and (watcher_pid <= 1 or not alive(watcher_pid)) and \
                rows and not rows[0].get("yuno_running"):
            return
        await asyncio.sleep(0.1)
    check("%s %s: it and its watcher ended" % (how, yid), False)


async def saved(path):
    """trace-on-yuno answers once it sent the order to the yuno, which
    saves its trace when it takes it: wait for the file, up to 10 s"""
    for i in range(100):
        if os.path.exists(path):
            return True
        await asyncio.sleep(0.1)
    return False


async def must_play_true(ws, yid):
    """Run the yuno, play it (must_play true now), and kill it"""
    running = await run_and_wait(ws, yid)
    check("must_play: the yuno runs", running is not None)
    if running is None:
        return
    r = await ask(ws, "play-yuno", {"id": yid}, secs=30)
    check("must_play: play-yuno: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "list-yunos", {"id": yid})
    rows = r.get("data") or []
    check("must_play: true", bool(rows) and rows[0].get("must_play") is True)
    await kill_and_wait(ws, yid, running)


async def playing_again(ws, yid, old_pid, secs=15):
    """The row of the yuno when it plays with a pid that is not `old_pid`"""
    for i in range(secs * 10):
        r = await ask(ws, "list-yunos", {"id": yid})
        rows = r.get("data") or []
        if rows and rows[0].get("yuno_playing") and rows[0].get("yuno_pid") not in (0, old_pid):
            return rows[0]
        await asyncio.sleep(0.1)
    return None


def command_answers(got):
    return [g["kw"].get("comment") or "" for g in got if g.get("event") == "EV_MT_COMMAND_ANSWER"]


async def play_answer_once(ws, yid):
    """The session that ran it gets the answer of the run and the one of the
    play; the relaunch by its watcher answers nothing more"""
    a, ack = await session()
    check("play answer: a session", ack.get("result") == 0)
    await a.send(command("run-yuno", {"id": yid}))
    got = await answers(a, 30, lambda g: any("to play" in c for c in command_answers(g)))
    comments = command_answers(got)
    check("play answer: the session that ran it gets the answer of the run: %s" % comments,
        len([c for c in comments if "to run" in c]) == 1)
    check("play answer: and the answer of the play, once: %s" % comments,
        len([c for c in comments if "to play" in c]) == 1)
    played = await playing_again(ws, yid, 0)
    check("play answer: the yuno plays", played is not None)
    if played is None:
        await a.close()
        return
    os.kill(played["yuno_pid"], signal.SIGSEGV)
    again = await playing_again(ws, yid, played["yuno_pid"])
    check("play answer: relaunched by its watcher, and played", again is not None)
    got = await answers(a, 3)
    check("play answer: nothing more to the session that ran it: %s" % command_answers(got),
        not command_answers(got))
    await kill_and_wait(ws, yid, again or played)
    await a.close()


def parent_name(pid):
    """The name of the parent of `pid`, "" when gone"""
    try:
        with open("/proc/%d/stat" % pid) as f:
            ppid = int(f.read().split(") ")[1].split()[1])
        with open("/proc/%d/comm" % ppid) as f:
            return f.read().strip()
    except (OSError, ValueError, IndexError):
        return ""


async def stop_processes_of(name, secs):
    """SIGSTOP every process named `name` as it appears, within `secs`
    (until 0.5 s after the first one): its pids. Not the one the agent
    launches: the agent waits for it to put the watcher in the background
    and end, and a stopped one would hold the agent"""
    stopped = []
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for pid in processes_named(name):
            if pid not in stopped and parent_name(pid) != "yuneta_agent":
                os.kill(pid, signal.SIGSTOP)
                stopped.append(pid)
                end = min(end, time.monotonic() + 0.5)
        await asyncio.sleep(0.002)
    return stopped


async def play_answer_not_to_another_session(ws, yid):
    """The session that ran it leaves before the yuno reaches the agent, and
    another session takes its channel: the play answers nobody. On a busy
    machine the yuno can reach the agent before its SIGSTOP: then it is
    killed and run again, up to 5 times"""
    for attempt in range(5):
        a, ack = await session()
        check("play answer, session gone: a session", ack.get("result") == 0)
        await a.send(command("run-yuno", {"id": yid}))
        stopped = await stop_processes_of("logcenter", 5)
        r = await ask(ws, "list-yunos", {"id": yid})
        rows = r.get("data") or []
        in_time = bool(stopped) and bool(rows) and not rows[0].get("yuno_running")
        if in_time or attempt == 4:
            break
        print("play answer, session gone: the yuno reached the agent first, again")
        for pid in stopped:
            os.kill(pid, signal.SIGCONT)
        played = await playing_again(ws, yid, 0)
        if played:
            await kill_and_wait(ws, yid, played)
        await a.close()
    check("play answer, session gone: the yuno stopped before it reached the agent: %s" % stopped, in_time)
    await a.close()
    await asyncio.sleep(0.5)
    b, ack = await session()     # it takes the channel of the one that left
    check("play answer, session gone: another session", ack.get("result") == 0)
    for pid in stopped:
        os.kill(pid, signal.SIGCONT)
    played = await playing_again(ws, yid, 0)
    check("play answer, session gone: the yuno plays", played is not None)
    got = await answers(b, 3)
    plays = [c for c in command_answers(got) if "to play" in c]
    check("play answer, session gone: no answer of the play to the session that took the channel: %s" % plays,
        not plays)
    if played:
        await kill_and_wait(ws, yid, played)
    await b.close()


async def check_yunos(ws, yid, kw_cmd):
    """The row of the yuno `yid` in the answer of check-yunos, and its data"""
    r = await ask(ws, "check-yunos", kw_cmd)
    data = r.get("data") or {}
    rows = [x for x in data.get("yunos") or [] if x.get("id") == yid]
    return (rows[0] if rows and r.get("result") == 0 else {}), data


async def refused_card(role, pid, **kw):
    ws = await connect()
    await ws.send(card(role, pid, **kw))
    await answers(ws, 2)
    await ws.close()
    await asyncio.sleep(0.5)


async def main():
    ws, ack = await session()
    check("a session of ycommand on 1991", ack.get("result") == 0)
    r = await ask(ws, "check-binaries-status", {})
    check("check-binaries-status before any job: refused: %s" % r.get("comment"), r.get("result") == -1)
    booted = time.monotonic() + 6

    #   1. write-tty of a console that is not there
    for i in range(3):
        await ws.send(command("write-tty", {
            "name": "no_such_console", "content64": "aGk=", "__gbuffer___": gbuffer(10)
        }))
    got = await answers(ws, 10, lambda g: len(g) >= 3)
    check("write-tty of an absent console: 3 x EV_TTY_CLOSE",
        [x.get("event") for x in got] == ["EV_TTY_CLOSE"] * 3)

    #   2. the commands that read a node by its id
    for cmd in ("check-realm", "dir-logs", "dir-local-data", "update-binary"):
        r = await ask(ws, cmd, {"id": "nope", "content64": "aGk=", "__gbuffer___": gbuffer(10)})
        check(cmd + " of an id that is not there: refused", r.get("result") == -1)

    #   3. the filters
    for i in range(3):
        r = await ask(ws, "list-yunos", {"__gbuffer___": gbuffer(200*1024)})
        check("list-yunos with a gbuffer of 200 KB", r.get("result") == 0)
        r = await ask(ws, "command-yuno", {"command": "help", "__gbuffer___": gbuffer(200*1024)})
        check("command-yuno with a gbuffer of 200 KB: no yuno", r.get("result") == -1)

    #   4. a yuno of the agent. The agent runs its enabled yunos once, some
    #   3 s after it starts (timerStBoot is 0.1 s in agent.json): the yuno is
    #   created after that, so that only this peer runs it
    await asyncio.sleep(max(0, booted - time.monotonic()))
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
        r = await ask(ws, cmd, kw, secs=30)
        check(cmd, r.get("result") == 0)

    yuno = None
    for i in range(300):    # the yuno is starting: up to 30 s
        r = await ask(ws, "list-yunos", {"yuno_role": "logcenter"})
        rows = r.get("data") or []
        if rows and rows[0].get("yuno_running") and rows[0].get("yuno_pid"):
            yuno = rows[0]
            break
        await asyncio.sleep(0.1)
    check("logcenter runs, its pid known to the agent", yuno is not None)
    if yuno is None:
        return
    realm_id = yuno["realm_id"][0] if isinstance(yuno["realm_id"], list) else yuno["realm_id"]

    same_yuno = {"yuno_id": yuno["id"], "yuno_name": yuno["yuno_name"],
        "yuno_release": yuno["yuno_release"], "realm_id": realm_id}

    decoy = subprocess.Popen(["sleep", "600"])
    await refused_card("evil_role", decoy.pid, yuno_id="4242")
    check("a card of an unknown yuno: the decoy of its pid lives", alive(decoy.pid))

    await refused_card("logcenter", decoy.pid, **same_yuno)
    check("a second card of the running yuno: the decoy of its pid lives", alive(decoy.pid))
    decoy.kill()
    decoy.wait()

    await refused_card("logcenter", yuno["yuno_pid"], **same_yuno)
    check("a second card of the running yuno, its own pid: killed", not alive(yuno["yuno_pid"]))

    #   The agent killed it with SIGKILL, after a SIGQUIT to its watcher, so
    #   the watcher does not relaunch it: the yuno is down until it is run
    #   again. Then run-yuno: its new pid is recorded
    for i in range(100):    # up to 10 s
        r = await ask(ws, "list-yunos", {"yuno_role": "logcenter", "yuno_name": "x"})
        rows = r.get("data") or []
        if rows and not rows[0].get("yuno_running"):
            break
        await asyncio.sleep(0.1)
    check("the killed logcenter is down", bool(rows) and not rows[0].get("yuno_running"))
    await asyncio.sleep(3)  # a watcher relaunches a crashed yuno 2 s after its end
    check("its watcher does not relaunch a yuno that the agent killed",
        not processes_named("logcenter"))
    r = await ask(ws, "list-yunos", {"yuno_role": "logcenter", "yuno_name": "x"})
    rows = r.get("data") or []
    check("nor the agent", bool(rows) and not rows[0].get("yuno_running"))
    relaunched = await run_and_wait(ws, yuno["id"])
    check("logcenter run again, its new pid recorded",
        relaunched is not None and relaunched.get("yuno_pid") not in (0, yuno["yuno_pid"]))
    if relaunched:
        #   6. trace-on-yuno and trace-off-yuno of the running logcenter
        yid = relaunched["id"]

        async def global_traces():
            #   in the command line: a `service` in the kw would route it to that service of the agent
            r = await ask(ws, "command-yuno id=%s service=__root__ command=get-global-trace" % yid, {})
            data = r.get("data")
            return sorted(data) if isinstance(data, list) else data

        async def traced():
            r = await ask(ws, "list-yunos", {"id": yid})
            rows = r.get("data") or []
            return rows[0].get("traced") if rows else None

        before = await global_traces()
        check("the global traces of the logcenter before: %s" % before, before == [])
        r = await ask(ws, "trace-on-yuno", {"id": yid})
        check("trace-on-yuno without level: refused, the global levels listed: %s" % r.get("comment"),
            r.get("result") == -1 and '"machine"' in json.dumps(r.get("data")))
        r = await ask(ws, "trace-on-yuno", {"id": yid, "level": "machine,no_such_level"})
        check("trace-on-yuno of a level that is not global: refused: %s" % r.get("comment"),
            r.get("result") == -1 and '"ev_kw"' in json.dumps(r.get("data")))
        check("nothing was set by the refused ones", await global_traces() == [] and await traced() is False)
        for i in range(3):
            r = await ask(ws, "trace-on-yuno", {"id": yid, "level": "machine,ev_kw"})
            check("trace-on-yuno level=machine,ev_kw: %s" % r.get("comment"), r.get("result") == 0)
            r = await ask(ws, "trace-on-yuno", {"id": yid, "level": "commands"})
            check("trace-on-yuno level=commands, on a traced yuno: %s" % r.get("comment"), r.get("result") == 0)
            on = await global_traces()
            check("the yuno traces machine, ev_kw and commands: %s" % on,
                on == ["commands", "ev_kw", "machine"])
            check("traced is true", await traced() is True)
            r = await ask(ws, "trace-off-yuno", {"id": yid})
            check("trace-off-yuno: %s" % r.get("comment"), r.get("result") == 0)
            off = await global_traces()
            check("the yuno traces nothing: %s" % off, off == [])
            check("traced is false", await traced() is False)

        #   7. a crash: its watcher relaunches it, and a run-yuno that comes
        #      while the watcher waits launches nothing; the agent registers
        #      the relaunched one, with no "ALREADY living" (run_test.sh)
        old_pid = relaunched["yuno_pid"]
        os.kill(old_pid, signal.SIGSEGV)
        await asyncio.sleep(1.0)    # the watcher waits 2 s before its first relaunch
        r = await ask(ws, "run-yuno", {"id": yid}, secs=35)
        comment = r.get("comment") or ""
        check("run-yuno while the watcher relaunches: nothing launched: %s" % comment,
            r.get("result") == -1 and "alive but not connected" in comment)
        crashed = relaunched
        relaunched = None
        for i in range(150):    # up to 15 s
            r = await ask(ws, "list-yunos", {"id": yid})
            rows = r.get("data") or []
            if rows and rows[0].get("yuno_running") and rows[0].get("yuno_pid") not in (0, old_pid):
                relaunched = rows[0]
                break
            await asyncio.sleep(0.1)
        check("relaunched by the same watcher, its new pid recorded",
            relaunched is not None and relaunched.get("watcher_pid") == crashed.get("watcher_pid"))
        if relaunched:
            check("one instance: its watcher and its child",
                sorted(processes_named("logcenter")) ==
                    sorted([relaunched["watcher_pid"], relaunched["yuno_pid"]]))

            #   check-yunos: the relaunch by the watcher is a restart (a new
            #   pid of the same launch). With since= after it, the yuno is ok.
            row, data = await check_yunos(ws, yid, {"realm_id": "w.prod.test"})
            check("check-yunos after a crash: restarted, 1 restart, its release runs: %s" % row,
                row.get("verdict") == "restarted" and row.get("restarts") == 1
                and row.get("running_release") == row.get("expected_release") != ""
                and row.get("started_at", 0) > 0 and row.get("pid") == relaunched["yuno_pid"])
            check("check-yunos: the counts add up to the yunos checked, not all ok: %s" % {
                k: data.get(k) for k in ("all_ok", "checked", "counts")},
                sum((data.get("counts") or {}).values()) == data.get("checked") and data.get("all_ok") is False)
            await asyncio.sleep(1.1)
            row, data = await check_yunos(ws, yid, {"realm_id": "w.prod.test", "since": int(time.time())})
            check("check-yunos since= after the restart: ok, no open: %s" % row,
                row.get("verdict") == "ok" and row.get("opens") == 0 and row.get("restarts") == 0)

            #   A SIGKILL from outside the agent, the signal of the OOM
            #   killer: the same watcher relaunches it. Up to 7.34.21 the
            #   watcher took it for a kill on purpose and the yuno stayed down
            killed = relaunched
            os.kill(killed["yuno_pid"], signal.SIGKILL)
            relaunched = None
            for i in range(150):    # up to 15 s
                r = await ask(ws, "list-yunos", {"id": yid})
                rows = r.get("data") or []
                if rows and rows[0].get("yuno_running") and \
                        rows[0].get("yuno_pid") not in (0, killed["yuno_pid"]):
                    relaunched = rows[0]
                    break
                await asyncio.sleep(0.1)
            check("a SIGKILL from outside: relaunched by the same watcher",
                relaunched is not None and relaunched.get("watcher_pid") == killed.get("watcher_pid"))
            if relaunched:
                row, data = await check_yunos(ws, yid, {})
                check("check-yunos after a second restart of the same launch: 2 restarts: %s" % row,
                    row.get("verdict") == "restarted" and row.get("restarts") == 2)

        if relaunched:
            #   kill-yuno force=1: the agent sends the watcher a SIGQUIT
            #   before the SIGKILL, and the yuno stays down
            await kill_and_wait(ws, yid, relaunched, force=True)
            await asyncio.sleep(3)  # a watcher relaunches 2 s after the end
            check("kill-yuno force=1: its watcher does not relaunch it",
                not processes_named("logcenter"))
            r = await ask(ws, "list-yunos", {"id": yid})
            rows = r.get("data") or []
            check("kill-yuno force=1: down for the agent too",
                bool(rows) and not rows[0].get("yuno_running"))

        #   8. trace-on-yuno and trace-off-yuno of a yuno not connected to
        #      the agent: nothing reaches it, the answer says so, and
        #      `traced` is not touched. The yuno keeps its saved trace and
        #      has it again at its next start; a trace-off then resets it.
        #      Up to 7.30.22 trace-off-yuno answered 0 and set traced false,
        #      and the trace came back with the yuno.
        running = await run_and_wait(ws, yid)
        check("logcenter run again, connected", running is not None)
        if running:
            r = await ask(ws, "trace-on-yuno", {"id": yid, "level": "machine,ev_kw"})
            check("trace-on-yuno level=machine,ev_kw: %s" % r.get("comment"), r.get("result") == 0)
            check("traced is true", await traced() is True)
            await kill_and_wait(ws, yid, running)
            r = await ask(ws, "trace-off-yuno", {"id": yid})
            comment = r.get("comment") or ""
            check("trace-off-yuno of the stopped yuno: not reached: %s" % comment,
                r.get("result") == -1 and "not connected" in comment and yid in comment)
            check("traced is still true", await traced() is True)
            r = await ask(ws, "trace-on-yuno", {"id": yid, "level": "commands"})
            comment = r.get("comment") or ""
            check("trace-on-yuno of the stopped yuno: not reached: %s" % comment,
                r.get("result") == -1 and "not connected" in comment)
            check("traced is still true, after the refused trace-on", await traced() is True)
            running = await run_and_wait(ws, yid)
            check("logcenter run again, connected", running is not None)
            if running:
                on = await global_traces()
                check("the yuno has its saved trace again: %s" % on, on == ["ev_kw", "machine"])
                r = await ask(ws, "trace-off-yuno", {"id": yid})
                check("trace-off-yuno of the running yuno: %s" % r.get("comment"), r.get("result") == 0)
                check("traced is false", await traced() is False)
                off = await global_traces()
                check("the yuno traces nothing: %s" % off, off == [])
                await kill_and_wait(ws, yid, running)

        #   11. A run-yuno that plays (play=1, the default) keeps its
        #       requester for the answer of the play: it goes with the first
        #       open of that launch, and only then. The yuno does not play
        #       by itself (must_play false), a play-yuno plays it, and its
        #       watcher relaunches it after a crash: neither the session that
        #       ran it, nor one that took its channel, gets an answer then.
        #       Up to 7.30.26 the relaunch answered that run-yuno again, to
        #       whoever held the channel.
        for leaves in (False, True):
            how = "the session that ran it leaves" if leaves else "the session that ran it stays"
            a, ack = await session()
            check("%s: a session" % how, ack.get("result") == 0)
            r = await ask(a, "run-yuno", {"id": yid}, secs=30)
            check("%s: run-yuno: %s" % (how, r.get("comment")), r.get("result") == 0)
            played = None
            for i in range(100):
                r = await ask(ws, "list-yunos", {"id": yid})
                rows = r.get("data") or []
                if rows and rows[0].get("yuno_running") and rows[0].get("yuno_pid"):
                    played = rows[0]
                    break
                await asyncio.sleep(0.1)
            check("%s: the yuno runs, not playing (must_play false)" % how,
                played is not None and not played.get("yuno_playing") and not played.get("must_play"))
            if played is None:
                await a.close()
                continue
            r = await ask(a, "play-yuno", {"id": yid}, secs=30)
            check("%s: play-yuno: %s" % (how, r.get("comment")), r.get("result") == 0)
            listener = a
            if leaves:
                await a.close()
                await asyncio.sleep(0.5)
                listener, ack = await session()     # it takes the channel of the one that left
                check("%s: another session" % how, ack.get("result") == 0)
            os.kill(played["yuno_pid"], signal.SIGSEGV)
            again = None
            for i in range(150):    # up to 15 s: its watcher waits 2 s
                r = await ask(ws, "list-yunos", {"id": yid})
                rows = r.get("data") or []
                if rows and rows[0].get("yuno_playing") and rows[0].get("yuno_pid") not in (0, played["yuno_pid"]):
                    again = rows[0]
                    break
                await asyncio.sleep(0.1)
            check("%s: relaunched by its watcher, and played (must_play true now)" % how, again is not None)
            got = await answers(listener, 3)
            unasked = [g["kw"].get("comment") for g in got if g.get("event") == "EV_MT_COMMAND_ANSWER"]
            check("%s: no answer to a session that asked nothing: %s" % (how, unasked), not unasked)
            r = await ask(ws, "pause-yuno", {"id": yid}, secs=30)
            check("%s: pause-yuno (must_play false again): %s" % (how, r.get("comment")), r.get("result") == 0)
            if again:
                await kill_and_wait(ws, yid, again)
            await listener.close()

        #   12. A run-yuno of a yuno that plays by itself (must_play true):
        #       the answer of its play goes to the session that ran it, once,
        #       and only while that session holds its channel. A session
        #       that leaves before the yuno reaches the agent (the yuno
        #       stopped meanwhile, SIGSTOP) gets nothing, nor does the one
        #       that takes its channel.
        await must_play_true(ws, yid)
        await play_answer_once(ws, yid)
        await play_answer_not_to_another_session(ws, yid)
        r = await ask(ws, "list-yunos", {"id": yid})
        rows = r.get("data") or []
        check("must_play is still true: %s" % (rows[0].get("must_play") if rows else None),
            bool(rows) and rows[0].get("must_play") is True)

    #   9. delete-yuno whole=1 removes the trace the yuno saved: a yuno
    #      created again with the same id starts with none. Up to 7.30.22
    #      the saved trace survived the delete and came back in the new
    #      yuno, with `traced` false. (Not logcenter: its domain_dir is
    #      fixed in its binary, the agent does not know where it saves.)
    if OTHER_BINARY:
        with open(OTHER_BINARY, "rb") as f:
            other64 = base64.b64encode(f.read()).decode()
        oid = "sandbox_other"
        orole = os.path.basename(OTHER_BINARY)
        for cmd, kw in (
            ("install-binary", {"id": orole, "content64": other64}),
            ("create-config", {"id": orole + ".z", "content64": config64}),
            ("create-yuno", {"id": oid, "realm_id": "w.prod.test", "yuno_role": orole, "yuno_name": "z"}),
        ):
            r = await ask(ws, cmd, kw, secs=30)
            check(cmd + " " + orole + ": %s" % r.get("comment"), r.get("result") == 0)
        saved_trace = "/yuneta/realms/t/w.prod.test/%s^%s/data/C_YUNO-z-persistent-attrs.json" % (orole, oid)
        running = await run_and_wait(ws, oid)
        check(orole + " runs, connected", running is not None)
        if running:
            r = await ask(ws, "trace-on-yuno", {"id": oid, "level": "machine"})
            check("trace-on-yuno of " + orole + ": %s" % r.get("comment"), r.get("result") == 0)
            check("its trace is saved in " + saved_trace, await saved(saved_trace))
            await kill_and_wait(ws, oid, running)
            r = await ask(ws, "delete-yuno", {"id": oid, "whole": True})
            check("delete-yuno whole=1: %s" % r.get("comment"), r.get("result") == 0)
            check("its saved trace is removed", not os.path.exists(saved_trace))
            r = await ask(ws, "create-yuno",
                {"id": oid, "realm_id": "w.prod.test", "yuno_role": orole, "yuno_name": "z"})
            check("create-yuno again, the same id: %s" % r.get("comment"), r.get("result") == 0)
            running = await run_and_wait(ws, oid)
            check(orole + " created again runs, connected", running is not None)
            if running:
                r = await ask(ws, "command-yuno id=%s service=__root__ command=get-global-trace" % oid, {})
                check("the yuno created again traces nothing: %s" % r.get("data"), r.get("data") == [])
                r = await ask(ws, "list-yunos", {"id": oid})
                rows = r.get("data") or []
                check("and traced is false", bool(rows) and rows[0].get("traced") is False)
                await kill_and_wait(ws, oid, running)

        #   10. delete-yuno yuno_release=<its only release> takes the whole
        #       yuno, so it removes the trace the yuno saved too. Up to
        #       7.30.23 only whole=1 removed it, and the saved trace came
        #       back in a yuno created again with the same id.
        running = await run_and_wait(ws, oid)
        check(orole + " runs again, connected", running is not None)
        if running:
            r = await ask(ws, "trace-on-yuno", {"id": oid, "level": "machine"})
            check("trace-on-yuno of " + orole + " again: %s" % r.get("comment"), r.get("result") == 0)
            check("its trace is saved again in " + saved_trace, await saved(saved_trace))
            await kill_and_wait(ws, oid, running)
            release = running.get("yuno_release") or ""
            r = await ask(ws, "list-yunos", {"id": oid})
            check("it has one release only: %s" % release,
                len(r.get("data") or []) == 1 and release != "")
            r = await ask(ws, "delete-yuno", {"id": oid, "yuno_release": release})
            check("delete-yuno yuno_release=%s, its only one: %s" % (release, r.get("comment")),
                r.get("result") == 0)
            r = await ask(ws, "list-yunos", {"id": oid})
            check("the yuno is gone", not (r.get("data") or []))
            check("its saved trace is removed, deleted by its only release", not os.path.exists(saved_trace))
            r = await ask(ws, "create-yuno",
                {"id": oid, "realm_id": "w.prod.test", "yuno_role": orole, "yuno_name": "z"})
            check("create-yuno again after the delete by release: %s" % r.get("comment"), r.get("result") == 0)
            running = await run_and_wait(ws, oid)
            check(orole + " created again runs, connected", running is not None)
            if running:
                r = await ask(ws, "command-yuno id=%s service=__root__ command=get-global-trace" % oid, {})
                check("the yuno created again after the delete by release traces nothing: %s" % r.get("data"),
                    r.get("data") == [])
                await kill_and_wait(ws, oid, running)

    #   5. a card the agent accepts, of a yuno registered and not running,
    #      that says pid -1: the pid is not recorded, and the kill-yuno that
    #      follows signals nothing. Up to 7.30.17 the agent kept the pid of
    #      the card, and kill-yuno sent SIGQUIT to every process of the user.
    r = await ask(ws, "create-config", {"id": "logcenter.y", "content64": config64})
    check("create-config of a second logcenter", r.get("result") == 0)
    r = await ask(ws, "create-yuno", {"realm_id": "w.prod.test", "yuno_role": "logcenter", "yuno_name": "y"})
    check("create-yuno of a second logcenter, not run", r.get("result") == 0)

    #   The release is "<version of the binary>-<version of the configuration>",
    #   and it has to fit in NAME_MAX. Up to 7.29.2 it was stored cut, and
    #   find-new-yunos offered that yuno at each call, for ever
    long_version = "9" * 250
    long64 = base64.b64encode(json.dumps({"__version__": long_version, "__description__": "sandbox"}).encode()).decode()
    r = await ask(ws, "create-config", {"id": "logcenter.long", "content64": long64})
    check("create-config with a version of 250 characters: %s" % (r.get("comment") or "")[:80], r.get("result") == 0)
    r = await ask(ws, "create-yuno", {"realm_id": "w.prod.test", "yuno_role": "logcenter", "yuno_name": "long"})
    check("create-yuno of a release that does not fit: refused, and why: %s" % (r.get("comment") or "")[:80],
        r.get("result") == -1 and "release name too long" in (r.get("comment") or "") and
        long_version in (r.get("comment") or ""))
    r = await ask(ws, "list-yunos-instances", {"yuno_name": "long"})
    check("and no yuno of it is stored: %s" % len(r.get("data") or []), not r.get("data"))
    r = await ask(ws, "delete-config", {"id": "logcenter.long"})
    check("delete-config of it: %s" % r.get("comment"), r.get("result") == 0)

    r = await ask(ws, "list-yunos", {"yuno_role": "logcenter", "yuno_name": "y"})
    rows = r.get("data") or []
    check("the second logcenter is registered and not running", len(rows) == 1 and not rows[0].get("yuno_running"))
    if len(rows) == 1:
        other = rows[0]
        ws2 = await connect()
        await ws2.send(card("logcenter", -1, yuno_id=other["id"], yuno_name="y",
            yuno_release=other["yuno_release"], realm_id=realm_id, watcher_pid=-1))
        got = await answers(ws2, 10, lambda g: g[-1].get("event") == "EV_IDENTITY_CARD_ACK")
        check("the card of the second logcenter, pid -1: accepted",
            bool(got) and got[-1]["kw"].get("result") == 0)
        await asyncio.sleep(0.5)
        r = await ask(ws, "list-yunos", {"yuno_role": "logcenter", "yuno_name": "y"})
        rows = r.get("data") or []
        check("its pid -1 is not recorded",
            len(rows) == 1 and rows[0].get("yuno_pid") == 0 and rows[0].get("watcher_pid") == 0)
        r = await ask(ws, "kill-yuno", {"id": other["id"]})
        check("kill-yuno of it: refused, no process to signal", r.get("result") == -1)
        await asyncio.sleep(0.5)
        check("kill-yuno of it: this peer lives", True)
        await ws2.close()

    await refused_card("evil_role", -1, yuno_id="4243")
    check("a card of pid -1: this peer lives", True)

    #   13. cert-sync: busy is not a failure, a long one is said once, and
    #       write-attr of cert_sync_enabled / cert_sync_interval_sec acts
    def copy_rc(rc):
        with open("/yuneta/store/fake-copy-rc", "w") as f:
            f.write("%d\n" % rc)

    def copy_runs():
        try:
            with open("/yuneta/store/copy-runs") as f:
                return len(f.readlines())
        except OSError:
            return 0

    async def sync_now(rc, expected, what, secs=10):
        copy_rc(rc)
        r = await ask(ws, "cert-sync-now", {}, secs)
        result = (r.get("data") or {}).get("result")
        check("cert-sync-now, %s: %s, said in the comment: %s" % (what, expected, r.get("comment")),
            r.get("result") == 0 and result == expected
            and (r.get("comment") or "").endswith("cert-sync tick done: " + expected))

    async def status():
        r = await ask(ws, "cert-sync-status", {})
        return r.get("data") or {}

    async def write_attr(attribute, value):
        r = await ask(ws, "write-attr",     # a command of the yuno, as ycommand -S __yuno__
            {"service": "__yuno__", "gobj": "agent", "attribute": attribute, "value": value})
        check("write-attr %s=%s: %s" % (attribute, value, r.get("comment")), r.get("result") == 0)

    for i in range(2):
        await sync_now(75, "busy", "the lock of the copy taken, %d of 2" % (i + 1))
    st = await status()
    check("cert-sync-status: busy_ticks 2, no failure: %s" % st,
        st.get("last_result") == "busy" and st.get("busy_ticks") == 2 and st.get("failures") == 0)
    await sync_now(0, "no-change", "free after a short streak (no INFO)")
    check("cert-sync-status: busy_ticks 0", (await status()).get("busy_ticks") == 0)

    for i in range(3):
        await sync_now(75, "busy", "the lock taken, %d of 3 (the WARNING at the third)" % (i + 1))
    await sync_now(1, "copy-script-failed", "a failure after a streak (no INFO)")
    st = await status()
    check("cert-sync-status: a failure keeps the streak, busy_ticks 3, one failure: %s" % st,
        st.get("busy_ticks") == 3 and st.get("failures") == 1)
    await sync_now(75, "busy", "the lock taken again (no second WARNING)")
    await sync_now(0, "no-change", "the lock free again (the INFO)")
    check("cert-sync-status: busy_ticks 0 again", (await status()).get("busy_ticks") == 0)

    open("/yuneta/store/fake-copy-touch", "w").close()
    await sync_now(75, "reloaded", "busy, but a .crt changed")
    os.remove("/yuneta/store/fake-copy-touch")
    await sync_now(1, "copy-script-failed", "a copy that fails")
    check("cert-sync-status: two failures", (await status()).get("failures") == 2)

    open("/yuneta/store/fake-copy-hang", "w").close()
    start = time.monotonic()
    await sync_now(0, "copy-script-failed", "a copy that does not end", secs=30)
    elapsed = time.monotonic() - start
    os.remove("/yuneta/store/fake-copy-hang")
    check("a copy that does not end: killed in cert_sync_copy_timeout (%.1f s)" % elapsed, 4 <= elapsed < 20)
    check("a copy that does not end: nothing of it lives", not processes_named("sleep"))
    check("cert-sync-status: three failures", (await status()).get("failures") == 3)

    await write_attr("cert_sync_enabled", "0")
    runs = copy_runs()
    r = await ask(ws, "cert-sync-now", {})
    check("cert-sync-now, disabled by write-attr: said: %s" % r.get("comment"),
        (r.get("comment") or "").endswith("nothing done, cert_sync_enabled is 0"))
    check("cert-sync-now, disabled by write-attr: no copy run", copy_runs() == runs)
    check("cert-sync-status, disabled by write-attr: enabled false", (await status()).get("enabled") is False)
    #   The store changes while the sync is off (a hook that copied, and
    #   whose reload failed): the first tick after it is on again reloads
    with open("/yuneta/store/certs/sandbox.crt", "a") as f:
        f.write("changed while off\n")
    await write_attr("cert_sync_enabled", "1")
    await sync_now(0, "reloaded", "enabled again by write-attr, the store changed while off")
    check("cert-sync-now, enabled again: the copy ran", copy_runs() == runs + 1)
    await sync_now(0, "no-change", "nothing changed since")
    #   The store changes between two ticks, then a write-attr of the
    #   interval arms the timer again: the next tick reloads
    with open("/yuneta/store/certs/sandbox.crt", "a") as f:
        f.write("changed between two ticks\n")
    await write_attr("cert_sync_interval_sec", "60")
    check("cert-sync-status: interval_sec 60 after write-attr", (await status()).get("interval_sec") == 60)
    await sync_now(0, "reloaded", "the store changed before a write-attr of the interval")

    #   14. The id of a yuno is a key of the whole node (REALMS.md 7.6):
    #       create-yuno refuses an id that another yuno holds, of another
    #       realm or another name, and names that yuno. A new release of the
    #       same yuno (the path of find-new-yunos create=1) is accepted. Up
    #       to 7.34.38 an id of another realm or name was taken when its
    #       release was another one: a second release of the id, of the
    #       other realm and name, that a deactivate-snap would promote over
    #       the first.
    def config_of(version):
        return base64.b64encode(json.dumps(
            {"__version__": version, "__description__": "sandbox"}).encode()).decode()

    def held_by_g(row):
        return "w.prod.test" in json.dumps(row.get("realm_id")) and row.get("yuno_name") == "g"

    gid = "sandbox_g"
    for cmd, kw in (
        ("create-realm", {"id": "v.prod.test", "realm_owner": "t", "realm_role": "prod",
            "realm_name": "v", "realm_env": "test", "bind_ip": "127.0.0.1"}),
        ("create-config", {"id": "logcenter.g", "content64": config_of("1")}),
        ("create-config", {"id": "logcenter.h", "content64": config_of("2")}),
        ("create-yuno", {"id": gid, "realm_id": "w.prod.test", "yuno_role": "logcenter",
            "yuno_name": "g"}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check("14. %s: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    for realm_id, what in (("v.prod.test", "another realm and name"), ("w.prod.test", "another name")):
        r = await ask(ws, "create-yuno",
            {"id": gid, "realm_id": realm_id, "yuno_role": "logcenter", "yuno_name": "h"})
        check("create-yuno of the id %s with %s: refused, naming the yuno that holds it: %s" % (
            gid, what, r.get("comment")),
            r.get("result") == -1 and "w.prod.test" in (r.get("comment") or ""))
    r = await ask(ws, "create-config", {"id": "logcenter.g", "content64": config_of("2")})
    check("create-config of logcenter.g at version 2: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "create-yuno", {"id": gid, "realm_id": "w.prod.test", "yuno_role": "logcenter",
        "yuno_name": "g", "name_version": "2"})
    check("create-yuno of a new release of the same yuno: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "list-yunos-instances", {"id": gid})
    rows = r.get("data") or []
    check("the id %s has two releases, both of w.prod.test and g: %s" % (
        gid, [(x.get("realm_id"), x.get("yuno_name"), x.get("yuno_release")) for x in rows]),
        len(rows) == 2 and all(held_by_g(x) for x in rows))
    r = await ask(ws, "delete-yuno", {"id": gid, "whole": True})
    check("delete-yuno %s whole=1: %s" % (gid, r.get("comment")), r.get("result") == 0)

    #   15. The sha256 of a binary: install-binary records the one of the
    #       bytes it got, and check-binaries hashes the files again, in a
    #       job, and compares. A binary changed on disk is told apart.
    async def check_binaries(kw_cmd):
        r = await ask(ws, "check-binaries", kw_cmd)
        if r.get("result") != 0:
            return r, {}
        for i in range(300):    # up to 30 s
            st = await ask(ws, "check-binaries-status", {})
            data = st.get("data") or {}
            if data.get("state") == "done":
                return r, data
            await asyncio.sleep(0.1)
        return r, {}

    with open(YUNO_BINARY, "rb") as f:
        sent_sha256 = hashlib.sha256(f.read()).hexdigest()
    r = await ask(ws, "list-binaries", {"id": "logcenter"})
    rows = r.get("data") or []
    check("15. install-binary recorded the sha256 of the bytes sent: %s" % [x.get("sha256") for x in rows],
        len(rows) == 1 and rows[0].get("sha256") == sent_sha256)
    installed = rows[0].get("binary") if rows else ""

    r, data = await check_binaries({"id": "logcenter"})
    results = data.get("results") or []
    check("check-binaries id=logcenter: done, all equal, the hash on disk is the one sent: %s %s" % (
        r.get("comment"), {k: data.get(k) for k in ("state", "total", "counts", "all_equal")}),
        r.get("result") == 0 and data.get("all_equal") is True and len(results) == 1
        and results[0].get("disk_sha256") == sent_sha256 and data.get("bytes", 0) > 4*1024*1024)

    if installed:
        with open(installed, "rb") as f:
            original = f.read()
        tmp = installed + ".sandbox"
        with open(tmp, "wb") as f:
            f.write(original + b"changed")
        os.chmod(tmp, 0o755)
        os.replace(tmp, installed)  # a new file: the running yuno keeps its own
        r, data = await check_binaries({"id": "logcenter", "version": rows[0].get("version")})
        results = data.get("results") or []
        check("check-binaries of a binary changed on disk: it differs: %s" % {
            k: data.get(k) for k in ("state", "counts", "all_equal")},
            data.get("all_equal") is False and (data.get("counts") or {}).get("differ") == 1
            and len(results) == 1 and results[0].get("equal") is False
            and results[0].get("disk_sha256") == hashlib.sha256(original + b"changed").hexdigest())
        with open(tmp, "wb") as f:
            f.write(original)
        os.chmod(tmp, 0o755)
        os.replace(tmp, installed)

    r = await ask(ws, "check-binaries", {"id": "no_such_role"})
    check("check-binaries of a role not installed: refused: %s" % r.get("comment"), r.get("result") == -1)

    #   16. The highest version stays the newest record of its id: a
    #       create-config of a version lower than the highest writes the
    #       highest again, and says it, so the reload of deactivate-snap
    #       keeps it as the primary. Up to 7.34.42 the version written last
    #       was the primary after a reload, here "1".
    r = await ask(ws, "create-config", {"id": "logcenter.k", "content64": config_of("2")})
    check("16. create-config of logcenter.k at version 2: nothing written again: %s" % r.get("comment"),
        r.get("result") == 0 and "written again" not in (r.get("comment") or ""))
    r = await ask(ws, "create-config", {"id": "logcenter.k", "content64": config_of("1")})
    check("create-config of logcenter.k at the lower version 1: version 2 written again: %s" % r.get("comment"),
        r.get("result") == 0 and "Version 2 written again" in (r.get("comment") or ""))
    r = await ask(ws, "deactivate-snap", {}, secs=60)
    check("deactivate-snap, a reload of the treedb: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "list-configs", {"id": "logcenter.k"})
    rows = r.get("data") or []
    check("after the reload the primary of logcenter.k is version 2: %s" % [x.get("version") for x in rows],
        len(rows) == 1 and rows[0].get("version") == "2")

    #   17. A delete that a snap stops is refused with its cause, and the
    #       agent logs it as a WARNING, not as an ERROR with a stack
    #       (run_test.sh counts it). Up to 7.34.43 it was an ERROR, and the
    #       cause came into the answer only because of it.
    r = await ask(ws, "shoot-snap", {"name": "sandbox17"}, secs=30)
    check("17. shoot-snap sandbox17: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "delete-config", {"id": "logcenter.k"})
    comment = r.get("comment") or ""
    check("delete-config of logcenter.k, held by the snap: refused with the cause: %s" % comment,
        r.get("result") == -1 and
        "Cannot delete 'logcenter.k' of topic 'configurations': a snapshot still holds it" in comment)

    #   18. The ports of a realm (7.34.45+): create-realm refuses a bad
    #       range_ports and keeps a good one (list-realms gives it); a public
    #       service of a yuno of that realm takes the first port of its range;
    #       update-realm range_ports=[] clears it. list-listening-ports all=1
    #       gives the 1991 of the agent, which no yuno holds. (No yuno of the
    #       sandbox listens: none plays.)
    r = await ask(ws, "create-realm", {"id": "x.prod.test", "realm_owner": "t", "realm_role": "prod",
        "realm_name": "x", "realm_env": "test", "range_ports": [[12201, 12200]]})
    check("18. create-realm with a range whose first port is above its last: refused: %s" % r.get("comment"),
        r.get("result") == -1 and "has its first port above its last" in (r.get("comment") or ""))
    r = await ask(ws, "create-realm", {"id": "x.prod.test", "realm_owner": "t", "realm_role": "prod",
        "realm_name": "x", "realm_env": "test", "range_ports": [[12200, 12201]]})
    check("create-realm x.prod.test with range_ports [[12200, 12201]]: %s" % r.get("comment"),
        r.get("result") == 0)
    r = await ask(ws, "list-realms", {"id": "x.prod.test"})
    rows = r.get("data") or []
    check("list-realms gives its range_ports: %s" % [x.get("range_ports") for x in rows],
        len(rows) == 1 and rows[0].get("range_ports") == [[12200, 12201]])
    if OTHER_BINARY:
        for cmd, kw in (
            ("create-config", {"id": "emailsender.e", "content64": config64}),
            ("create-yuno", {"id": "sandbox_e", "realm_id": "x.prod.test", "yuno_role": "emailsender",
                "yuno_name": "e"}),
        ):
            r = await ask(ws, cmd, kw, secs=30)
            check("%s: %s" % (cmd, r.get("comment")), r.get("result") == 0)
        r = await ask(ws, "list-public-services", {})
        rows = [x for x in (r.get("data") or []) if x.get("yuno_name") == "e"]
        check("the public service of sandbox_e has the first port of the realm's range: %s" % [
            (x.get("service"), x.get("port"), x.get("url")) for x in rows],
            len(rows) == 1 and rows[0].get("port") == 12200 and rows[0].get("url") == "ws://127.0.0.1:12200")
    #   The name of a service comes from the --print-role of a binary: it is
    #   a key of its service_descriptor, also with a backtick, the delimiter
    #   of the kw paths. Up to 7.34.57 it was read as a path, and the
    #   service had no description, schema nor connector.
    odd = {
        "role": "oddservice", "name": "", "alias": "", "version": "1", "date": "", "description": "sandbox",
        "yuneta_version": "7", "tag": "", "required_services": [], "public_services": ["a`b"],
        "service_descriptor": {"a`b": {"description": "an odd name", "schema": "ws", "connector": {}}},
    }
    #   Launched (--start), it lives and never connects with the agent (25)
    script = """#!/bin/bash
if [[ " $* " == *" --start "* ]]; then
    (exec -a oddservice python3 -c 'import signal, time
signal.signal(signal.SIGQUIT, signal.SIG_DFL)
time.sleep(300)' "$@") </dev/null >/dev/null 2>&1 &
    exit 0
fi
cat <<'EOF'
%s
EOF
""" % json.dumps(odd)
    for cmd, kw in (
        ("install-binary", {"id": "oddservice", "content64": base64.b64encode(script.encode()).decode()}),
        ("create-config", {"id": "oddservice.o", "content64": config64}),
        ("create-yuno", {"id": "sandbox_o", "realm_id": "x.prod.test", "yuno_role": "oddservice",
            "yuno_name": "o", "must_play": False, "yuno_disabled": True}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check("%s: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "list-public-services", {})
    rows = [x for x in (r.get("data") or []) if x.get("yuno_name") == "o"]
    check("a public service with a backtick in its name has its descriptor: %s" % [
        (x.get("service"), x.get("description"), x.get("schema"), x.get("url")) for x in rows],
        len(rows) == 1 and rows[0].get("service") == "a`b" and rows[0].get("description") == "an odd name"
        and rows[0].get("schema") == "ws")

    r = await ask(ws, "update-realm", {"id": "x.prod.test", "range_ports": []})
    check("update-realm range_ports=[]: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "list-realms", {"id": "x.prod.test"})
    rows = r.get("data") or []
    check("list-realms gives the empty range: %s" % [x.get("range_ports") for x in rows],
        len(rows) == 1 and rows[0].get("range_ports") == [])
    for cmd, kw, lister, key in (
        ("update-realm", {"range_ports": [[12200, 12201]], "bind_ip": "127.0.0.77"}, "list-realms", "bind_ip"),
        ("update-public-service", {"ip": "127.0.0.77"}, "list-public-services", "ip"),
    ):
        r = await ask(ws, cmd, kw)
        check("%s with no id is refused: %s" % (cmd, r.get("comment")),
            r.get("result") == -1 and "needs an id" in (r.get("comment") or ""))
        r = await ask(ws, lister, {})
        rows = r.get("data") or []
        check("%s with no id changes none of the %d: %s" % (cmd, len(rows), [x.get(key) for x in rows]),
            len(rows) > 0 and all(x.get(key) != "127.0.0.77" for x in rows))
    r = await ask(ws, "list-listening-ports", {"all": True})
    rows = r.get("data") or []
    check("list-listening-ports all=1: the 1991 of the agent, held by no yuno: %s" % [
        (x.get("yuno_id"), x.get("proto"), x.get("port"), x.get("process")) for x in rows],
        r.get("result") == 0 and any(
            x.get("proto") == "tcp" and x.get("port") == 1991 and x.get("yuno_id") == ""
            and x.get("process") == "yuneta_agent" for x in rows))

    #   20. can-execute with the gate of the commands off (7.42.3+): it says
    #       that the gate is off, not only a yes (test_c_agent_leaf_gate has
    #       it with the gate on). Before the 19: its restart is the last
    r = await ask(ws, "can-execute", {"commands": "kill-yuno,nosuch-command"})
    check("20. can-execute, the gate off: %s" % r.get("comment"),
        r.get("result") == 0 and "gate of the commands is off" in (r.get("comment") or "")
        and r.get("data") == {"username": "yuneta", "command_authz": False, "commands": [
            {"command": "kill-yuno", "can_execute": True, "known": True},
            {"command": "nosuch-command", "can_execute": False, "known": False}]})
    r = await ask(ws, "can-execute commands=command-yuno,stats-yuno inner_commands=help stats=__reset__"
        " service=logcenter", {})
    check("20. can-execute of an inner command and of a reset, the gate off: %s" % (r.get("data"),),
        (r.get("data") or {}).get("commands") == [
            {"command": "command-yuno", "can_execute": True, "known": True,
                "inner_commands": [{"command": "help", "can_execute": True}]},
            {"command": "stats-yuno", "can_execute": True, "known": True, "can_reset_stats": True}])

    #   21. delete-realm removes the directory of the realm (7.42.4+)
    await delete_realm_and_directory(ws)

    #   22. A yuno created after a snap, and a delete of its release (and of
    #       its config, by its version) with that snap active: the snap does
    #       not have the id, so the treedb has its instance and no primary.
    #       The delete is refused and names the snap, with no ERROR in the
    #       log (run_test.sh). Up to 7.44.5 it failed with "node not found"
    #       and an ERROR with a stack. With no snap active it is deleted.
    r = await ask(ws, "shoot-snap", {"name": "sandbox22"}, secs=30)
    check("22. shoot-snap sandbox22: %s" % r.get("comment"), r.get("result") == 0)
    nid = "sandbox_n"
    for cmd, kw in (
        ("create-config", {"id": "logcenter.n", "content64": config64}),
        ("create-yuno", {"id": nid, "realm_id": "w.prod.test", "yuno_role": "logcenter",
            "yuno_name": "n", "yuno_disabled": True}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check("22. %s after the snap: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    r = await ask(ws, "list-yunos", {"id": nid})
    rows = r.get("data") or []
    release = rows[0].get("yuno_release") if rows else ""
    r = await ask(ws, "list-configs", {"id": "logcenter.n"})
    rows = r.get("data") or []
    version = rows[0].get("version") if rows else ""
    r = await ask(ws, "activate-snap", {"name": "sandbox22"}, secs=60)
    check("22. activate-snap sandbox22: %s" % r.get("comment"), r.get("result") == 0)
    for cmd, kw, what in (
        ("delete-yuno", {"id": nid, "yuno_release": release}, "yuno 'sandbox_n'"),
        ("delete-config", {"id": "logcenter.n", "version": version}, "configuration 'logcenter.n'"),
    ):
        r = await ask(ws, cmd, kw)
        check("22. %s %s with the snap active: refused, naming the snap: %s" % (cmd, kw, r.get("comment")),
            r.get("result") == -1 and (r.get("comment") or "").endswith(
                ": cannot delete %s: the active snap does not have it. "
                "Deactivate the snap first (deactivate-snap)" % what))
    r = await ask(ws, "deactivate-snap", {}, secs=60)
    check("22. deactivate-snap: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "delete-yuno", {"id": nid, "yuno_release": release})
    check("22. delete-yuno with no snap active: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "list-yunos-instances", {"id": nid})
    check("22. the yuno is gone", not (r.get("data") or []))

    #   23. The names that build a path, and the columns of the agent.
    await names_and_columns_of_the_agent(ws)

    #   24. The public services of a deleted yuno.
    await services_of_a_deleted_yuno(ws, config64)

    #   25. The yunos created after a snap.
    await yunos_out_of_a_snap(ws, config64)

    #   19. What a role of a leaf grants follows the binary (7.34.46+). The
    #       seeds create a role that is missing and never rewrite one that
    #       is present, so the stored agent-read is cut down here to `help`
    #       and a range is given to a realm. run_test.sh restarts the agent
    #       on the same store and runs this peer again (--after-restart).
    commands = await agent_read_commands(ws)
    check("19. agent-read, seeded in a new store, has list-listening-ports: %d commands" % len(commands),
        "list-listening-ports" in commands)
    r = await ask(ws, "command-agent service=treedb_authzs command=update-node topic_name=roles",
        {"record": {"id": "agent-read", "parameters": {"command": ["help"]}}})
    check("update-node of the stored agent-read, its commands cut down to help: %s" % r.get("comment"),
        r.get("result") == 0)
    commands = await agent_read_commands(ws)
    check("the stored agent-read grants only help: %s" % commands, commands == ["help"])
    permissions = await configs_store_permissions(ws)
    check("19. agent-deploy-configs-store grants the commands of its snaps: %s" % permissions,
        "__execute_command__" in permissions)
    r = await ask(ws, "command-agent service=treedb_authzs command=update-node topic_name=roles",
        {"record": {"id": "agent-deploy-configs-store", "permissions": [{"permission": "create"}]}})
    permissions = await configs_store_permissions(ws)
    check("the stored agent-deploy-configs-store grants only create: %s" % permissions,
        r.get("result") == 0 and permissions == ["create"])
    r = await ask(ws, "update-realm", {"id": "x.prod.test", "range_ports": [[12300, 12301]]})
    check("update-realm x.prod.test range_ports=[[12300, 12301]]: %s" % r.get("comment"),
        r.get("result") == 0)

    await ws.close()


async def names_and_columns_of_the_agent(ws):
    """A name of a realm, and the id and the name of a yuno, are ONE name of
    a file: create-realm, update-realm and create-yuno refuse any other. Up to 7.44.5 they
    took it, and the agent wrote the files of the yuno outside of the
    directory of its realm. A create-yuno that says a column the agent keeps
    in memory (yuno_running, yuno_pid, _channel_gobj) changes none: up to
    7.44.5 the yuno had what the peer said"""
    realm = {"id": "n.prod.test", "realm_owner": "t", "realm_role": "prod",
        "realm_name": "n", "realm_env": "test", "bind_ip": "127.0.0.1"}
    for key, value in (
        ("realm_owner", "../../t"), ("realm_owner", ".."), ("realm_role", "a/b"),
        ("realm_name", 'n"x'), ("realm_env", "te`st"), ("id", "$(n)"), ("realm_name", "n\nx"),
    ):
        r = await ask(ws, "create-realm", dict(realm, **{key: value}))
        check("23. create-realm %s=%r: refused, naming it: %s" % (key, value, r.get("comment")),
            r.get("result") == -1 and ("wrong %s" % key) in (r.get("comment") or ""))
    r = await ask(ws, "list-realms", {})
    ids = [x.get("id") for x in r.get("data") or []]
    check("23. no realm of a wrong name was created: %s" % ids,
        "n.prod.test" not in ids and "$(n)" not in ids)

    r = await ask(ws, "update-realm", {"id": "w.prod.test", "realm_name": "../y"})
    check("23. update-realm realm_name='../y': refused, naming it: %s" % r.get("comment"),
        r.get("result") == -1 and "wrong realm_name" in (r.get("comment") or ""))
    r = await ask(ws, "list-realms", {"id": "w.prod.test"})
    names = [x.get("realm_name") for x in r.get("data") or []]
    check("23. the realm has the name it had: %s" % names, names == ["w"])

    yuno = {"id": "sandbox_p", "realm_id": "w.prod.test", "yuno_role": "logcenter",
        "yuno_name": "p", "yuno_disabled": True}
    config = base64.b64encode(json.dumps(
        {"__version__": "1", "__description__": "sandbox"}).encode()).decode()
    for name in ("p", "p'q"):
        r = await ask(ws, "create-config", {"id": "logcenter.%s" % name, "content64": config})
        check("23. create-config logcenter.%s: %s" % (name, r.get("comment")), r.get("result") == 0)
    for key, value in (("id", "../../p"), ("id", ".."), ("yuno_name", "../../p"), ("yuno_name", "p'q")):
        r = await ask(ws, "create-yuno", dict(yuno, **{key: value}))
        check("23. create-yuno %s=%r: refused, naming it: %s" % (key, value, r.get("comment")),
            r.get("result") == -1 and ("wrong %s" % key) in (r.get("comment") or ""))

    r = await ask(ws, "create-yuno", dict(yuno, yuno_running=True, yuno_playing=True, yuno_pid=1,
        watcher_pid=1, _channel_gobj=4096, yuno_multiple=True))
    check("23. create-yuno that says columns of the agent: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "list-yunos", {"id": "sandbox_p"})
    rows = r.get("data") or []
    said = {k: rows[0].get(k) for k in
        ("yuno_running", "yuno_playing", "yuno_pid", "watcher_pid", "yuno_multiple")} if rows else {}
    check("23. the columns of the agent are its own, one that is saved is taken: %s" % said,
        said == {"yuno_running": False, "yuno_playing": False, "yuno_pid": 0, "watcher_pid": 0,
            "yuno_multiple": True})
    r = await ask(ws, "delete-yuno", {"id": "sandbox_p", "whole": True})
    check("23. delete-yuno sandbox_p: %s" % r.get("comment"), r.get("result") == 0)


async def services_of_a_deleted_yuno(ws, config64):
    """delete-yuno deletes the public services of the yuno too, when no
    release of it is left, and their ports are free again. Up to 7.44.5 the
    rows stayed, so each yuno deleted took a port of its realm for ever. One
    that a snap holds stays, the answer says it, and the yuno is deleted"""
    r = await ask(ws, "update-realm", {"id": "x.prod.test", "range_ports": [[12400, 12401]]})
    check("24. update-realm x.prod.test range_ports=[[12400, 12401]]: %s" % r.get("comment"),
        r.get("result") == 0)
    r = await ask(ws, "create-config", {"id": "oddservice.r", "content64": config64}, secs=30)
    check("24. create-config oddservice.r: %s" % r.get("comment"), r.get("result") == 0)
    yuno = {"id": "sandbox_r", "realm_id": "x.prod.test", "yuno_role": "oddservice",
        "yuno_name": "r", "yuno_disabled": True}

    async def services():
        r = await ask(ws, "list-public-services", {})
        return [x for x in (r.get("data") or []) if x.get("yuno_name") == "r"]

    async def release():
        r = await ask(ws, "list-yunos", {"id": "sandbox_r"})
        rows = r.get("data") or []
        return rows[0].get("yuno_release") if rows else ""

    #   Three times in a range of two ports: up to 7.44.5 the third
    #   create-yuno was refused with "no free port"
    for by_release in (False, True, False):
        r = await ask(ws, "create-yuno", yuno, secs=30)
        rows = await services()
        check("24. create-yuno sandbox_r: %s, port %s" % (r.get("comment"), [x.get("port") for x in rows]),
            r.get("result") == 0 and [x.get("port") for x in rows] == [12400])
        how = {"yuno_release": await release()} if by_release else {"whole": True}
        r = await ask(ws, "delete-yuno", dict(how, id="sandbox_r"))
        check("24. delete-yuno sandbox_r %s: %s" % (how, r.get("comment")),
            r.get("result") == 0
            and (r.get("comment") or "").endswith("1 yunos deleted, and 1 public services"))
        rows = await services()
        check("24. its public service is gone: %s" % rows, rows == [])

    #   A row that an old agent left, held by a snap: the yuno created again
    #   with that id takes it, and its delete leaves it
    r = await ask(ws, "command-agent service=treedb_yuneta_agent command=create-node "
        "topic_name=public_services", {"record": {"service": "a`b", "realm_id": "x.prod.test",
            "yuno_role": "oddservice", "yuno_name": "r", "yuno_id": "sandbox_r", "schema": "ws",
            "port": 12401}})
    check("24. a public service with no yuno: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "shoot-snap", {"name": "sandbox24"}, secs=30)
    check("24. shoot-snap sandbox24: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "create-yuno", yuno, secs=30)
    rows = await services()
    check("24. create-yuno takes the row with its port: %s, %s" % (
        r.get("comment"), [x.get("port") for x in rows]),
        r.get("result") == 0 and [x.get("port") for x in rows] == [12401])
    r = await ask(ws, "delete-yuno", {"id": "sandbox_r", "whole": True})
    check("24. delete-yuno, a snap holds the service: %s" % r.get("comment"),
        r.get("result") == 0 and "1 yunos deleted, and 0 public services. 1 public services stay"
        in (r.get("comment") or ""))
    rows = await services()
    check("24. the service stays with its port: %s" % [x.get("port") for x in rows],
        [x.get("port") for x in rows] == [12401])
    r = await ask(ws, "delete-public-service", {"id": rows[0].get("id") if rows else "none", "force": True})
    check("24. delete-public-service force=1: %s" % r.get("comment"),
        r.get("result") == 0 and await services() == [])


async def delete_of_a_launched_yuno(ws, yid, snap):
    """A yuno launched whose process lives and does not connect (the
    oddservice of 22): delete-yuno refuses it, by its id and as one of the
    yunos out of a snap, until kill-yuno stops it, also when nobody waits for
    it any more. Up to 7.44.5 it was deleted, and nothing could stop its
    process"""
    async def write_agent(attribute, value):
        r = await ask(ws, "command-agent service=__yuno__ command=write-attr gobj_name=agent "
            "attribute=%s value=%d" % (attribute, value), {})
        check("25. %s=%d: %s" % (attribute, value, r.get("comment")), r.get("result") == 0)

    await write_agent("timeout_expiration", 1000)
    await write_agent("alert_not_connected", 0)
    r = await ask(ws, "enable-yuno", {"id": yid})
    check("25. enable-yuno %s: %s" % (yid, r.get("comment")), r.get("result") == 0)
    a, ack = await session()    # the answer of a run waits for the connection
    await a.send(command("run-yuno", {"id": yid}))
    pids = []
    for i in range(100):
        pids = processes_named("oddservice")
        if pids:
            break
        await asyncio.sleep(0.1)
    check("25. %s lives: %s" % (yid, pids), len(pids) == 1)
    await asyncio.sleep(1.5)    # its launch is forgotten: timeout_expiration
    for kw in ({"id": yid, "whole": True}, {"out_of_snap": snap}):
        r = await ask(ws, "delete-yuno", kw)
        check("25. delete-yuno %s of a yuno launched and not connected is refused: %s" % (kw, r.get("comment")),
            r.get("result") == -1 and "'%s', it has a process that is not connected with the agent" % yid in
            (r.get("comment") or ""))
    r = await ask(ws, "kill-yuno", {"id": yid})
    check("25. kill-yuno %s: %s" % (yid, r.get("comment")), r.get("result") == 0)
    for i in range(100):
        if not processes_named("oddservice"):
            break
        await asyncio.sleep(0.1)
    check("25. %s ended" % yid, not processes_named("oddservice"))
    r = await ask(ws, "disable-yuno", {"id": yid})
    check("25. disable-yuno %s: %s" % (yid, r.get("comment")), r.get("result") == 0)
    await a.close()
    await write_agent("timeout_expiration", 30000)
    await write_agent("alert_not_connected", 600000)


async def yunos_out_of_a_snap(ws, config64):
    """list-yunos-out-of-snap lists the yunos that a snap does not have, the
    ones created after it, and delete-yuno out_of_snap=<snap> deletes them,
    each one whole. None goes when one of them runs, or with a snap active"""
    async def out(name):
        r = await ask(ws, "list-yunos-out-of-snap", {"name": name})
        return r, sorted(x.get("id") for x in (r.get("data") or []))

    async def every_yuno():
        r = await ask(ws, "list-yunos", {})
        return sorted(x.get("id") for x in (r.get("data") or []))

    before = await every_yuno()
    r = await ask(ws, "shoot-snap", {"name": "sandbox25"}, secs=30)
    check("25. shoot-snap sandbox25: %s" % r.get("comment"), r.get("result") == 0)
    r, ids = await out("sandbox25")
    check("25. no yuno is out of the snap just shot: %s" % r.get("comment"),
        r.get("result") == 0 and ids == [] and (r.get("comment") or "").endswith(
            "0 yunos out of the snap 'sandbox25', which has %d" % len(before)))
    r = await ask(ws, "delete-yuno", {"out_of_snap": "sandbox25"})
    check("25. delete-yuno out_of_snap with none out: %s" % r.get("comment"),
        r.get("result") == 0 and "0 yunos deleted" in (r.get("comment") or ""))

    for cmd, kw in (
        ("create-config", {"id": "logcenter.s", "content64": config64}),
        ("create-yuno", {"id": "sandbox_r", "realm_id": "x.prod.test", "yuno_role": "oddservice",
            "yuno_name": "r", "yuno_disabled": True}),
        ("create-yuno", {"id": "sandbox_s", "realm_id": "w.prod.test", "yuno_role": "logcenter",
            "yuno_name": "s"}),
    ):
        r = await ask(ws, cmd, kw, secs=30)
        check("25. %s %s: %s" % (cmd, kw["id"], r.get("comment")), r.get("result") == 0)
    r, ids = await out("sandbox25")
    check("25. the two yunos created after the snap are out of it: %s" % ids,
        r.get("result") == 0 and ids == ["sandbox_r", "sandbox_s"])
    r, ids = await out("nosuch")
    check("25. a snap that is not there: %s" % r.get("comment"),
        r.get("result") == -1 and "Snap name not found: 'nosuch'" in (r.get("comment") or ""))
    r, ids = await out("")
    check("25. no name of a snap: %s" % r.get("comment"),
        r.get("result") == -1 and "What snap?" in (r.get("comment") or ""))

    #   Refused, and nothing is deleted
    for kw, why in (
        ({"out_of_snap": "sandbox25", "id": "sandbox_r"}, "or id, not both"),
        ({"out_of_snap": "sandbox25", "realm_id": "x.prod.test"}, "or realm_id, not both"),
        ({"out_of_snap": "sandbox25", "yuno_disabled": True}, "or yuno_disabled, not both"),
        ({"out_of_snap": "nosuch"}, "Snap name not found: 'nosuch'"),
    ):
        r = await ask(ws, "delete-yuno", kw)
        check("25. delete-yuno %s is refused: %s" % (kw, r.get("comment")),
            r.get("result") == -1 and (r.get("comment") or "").endswith(why))
    running = await run_and_wait(ws, "sandbox_s")
    check("25. sandbox_s runs", running is not None)
    r = await ask(ws, "delete-yuno", {"out_of_snap": "sandbox25"})
    check("25. delete-yuno out_of_snap with one that runs is refused: %s" % r.get("comment"),
        r.get("result") == -1 and (r.get("comment") or "").endswith(
            "Cannot delete yuno 'sandbox_s', it's running"))
    if running:
        await kill_and_wait(ws, "sandbox_s", running)
    await delete_of_a_launched_yuno(ws, "sandbox_r", "sandbox25")
    r = await ask(ws, "disable-yuno", {"id": "sandbox_s"})
    check("25. disable-yuno sandbox_s: %s" % r.get("comment"), r.get("result") == 0)
    check("25. no yuno was deleted", await every_yuno() == sorted(before + ["sandbox_r", "sandbox_s"]))

    #   With the snap active the agent does not have them: listed, not deleted
    r = await ask(ws, "activate-snap", {"name": "sandbox25"}, secs=60)
    check("25. activate-snap sandbox25: %s" % r.get("comment"), r.get("result") == 0)
    check("25. with the snap active list-yunos does not have them", await every_yuno() == before)
    r, ids = await out("sandbox25")
    check("25. with the snap active they are listed: %s" % ids, ids == ["sandbox_r", "sandbox_s"])
    r = await ask(ws, "delete-yuno", {"out_of_snap": "sandbox25"})
    check("25. with the snap active the delete is refused: %s" % r.get("comment"),
        r.get("result") == -1 and "a snap is active" in (r.get("comment") or ""))
    r = await ask(ws, "deactivate-snap", {}, secs=60)
    check("25. deactivate-snap: %s" % r.get("comment"), r.get("result") == 0)

    #   A later snap holds one of them: it stays, and the other one goes
    r = await ask(ws, "delete-yuno", {"id": "sandbox_r", "whole": True})
    check("25. delete-yuno sandbox_r: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "shoot-snap", {"name": "sandbox25b"}, secs=30)
    check("25. shoot-snap sandbox25b: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "create-yuno", {"id": "sandbox_r", "realm_id": "x.prod.test",
        "yuno_role": "oddservice", "yuno_name": "r", "yuno_disabled": True}, secs=30)
    check("25. create-yuno sandbox_r again: %s" % r.get("comment"), r.get("result") == 0)
    r = await ask(ws, "delete-yuno", {"out_of_snap": "sandbox25"})
    ids = [x.get("id") for x in (r.get("data") or [])]
    check("25. the one that a later snap holds stays: %s, %s" % (r.get("comment"), ids),
        r.get("result") == -1 and "1 yunos deleted, and 1 public services (0 stay, with their ports). "
            "1 yunos not deleted: " in (r.get("comment") or "")
        and ids == ["sandbox_s"])
    r = await ask(ws, "delete-yuno", {"out_of_snap": "sandbox25", "force": True})
    check("25. with force=1 it goes: %s" % r.get("comment"),
        r.get("result") == 0 and "1 yunos deleted" in (r.get("comment") or "") and not r.get("data"))
    check("25. the yunos of the snap stay", await every_yuno() == before)


async def delete_realm_and_directory(ws):
    """delete-realm removes /yuneta/realms/<owner>/<realm>, with what the
    yunos deleted before left there, and says it. A link in it is removed as
    a link. record_only=1 keeps the directory; a refused delete too, one that
    another realm has, and so
    does a realm whose owner is not a directory name. Up to 7.42.3 the
    directory always stayed"""
    async def realm(name, owner="t"):
        record = {"id": name + ".prod.test", "realm_owner": owner,
            "realm_role": "prod", "realm_name": name, "realm_env": "test"}
        if owner == "t":
            r = await ask(ws, "create-realm", record)
        else:   # create-realm refuses it (23): the record of an old agent
            r = await ask(ws, "command-agent service=treedb_yuneta_agent command=create-node "
                "topic_name=realms", {"record": record})
        check("21. create-realm %s.prod.test of the owner %s: %s" % (name, owner, r.get("comment")),
            r.get("result") == 0)
        return "/yuneta/realms/%s/%s.prod.test" % (owner, name)

    async def exists(name):
        r = await ask(ws, "list-realms", {"id": name + ".prod.test"})
        return len(r.get("data") or []) == 1

    def fill(path):
        os.makedirs(path + "/logcenter^1/data")
        with open(path + "/logcenter^1/data/attrs.json", "w") as f:
            f.write("{}")

    async def delete(what, name, result, said, **kw):
        r = await ask(ws, "delete-realm", dict(kw, id=name + ".prod.test"))
        comment = r.get("comment") or ""
        check("21. %s: %s" % (what, comment), r.get("result") == result and comment.endswith(": " + said))

    outside = "/yuneta/outside_the_realm"
    os.mkdir(outside)
    with open(outside + "/file", "w") as f:
        f.write("x")

    path = await realm("d")
    fill(path)
    os.symlink(outside, path + "/logcenter^1/link")
    await delete("delete-realm, and its directory", "d", 0, '1 realms deleted, and the directory: ["%s"]' % path)
    check("21. the realm and its directory are gone", not await exists("d") and not os.path.lexists(path))
    check("21. the owner's directory and what a link named stay",
        os.path.isdir("/yuneta/realms/t/w.prod.test") and os.path.exists(outside + "/file"))

    path = await realm("d")
    check("21. a realm created again starts with nothing", not os.path.lexists(path))
    await delete("delete-realm with no directory", "d", 0, "1 realms deleted")

    path = await realm("d")
    fill(path)
    await delete("delete-realm record_only=1", "d", 0,
        '1 realms deleted, the record only (record_only=1), the directory stays: ["%s"]' % path, record_only=True)
    check("21. record_only=1: the realm is gone and its directory stays",
        not await exists("d") and os.path.exists(path + "/logcenter^1/data/attrs.json"))

    path = await realm("u", "..")
    fill(path)
    await delete("delete-realm of the owner '..'", "u", -1, "1 realms deleted, 1 of them with a directory "
        'the agent did not remove (see the log): remove it by hand: ["u.prod.test"]')
    check("21. a directory out of /yuneta/realms is not removed", os.path.isdir("/yuneta/u.prod.test"))

    #   Two realms with one directory: their names join in the same way
    path = "/yuneta/realms/t/a.b.c.d"
    for rid, name, role in (("one", "a.b", "c"), ("two", "a", "b.c")):
        r = await ask(ws, "create-realm", {"id": rid + ".prod.test", "realm_owner": "t",
            "realm_role": role, "realm_name": name, "realm_env": "d"})
        check("21. create-realm %s of %s: %s" % (rid, path, r.get("comment")), r.get("result") == 0)
    fill(path)
    await delete("delete-realm of a directory that another realm has", "one", 0,
        '1 realms deleted; this directory stays, another realm has it too: ["%s"]' % path)
    check("21. the directory of the other realm stays", os.path.exists(path + "/logcenter^1/data/attrs.json"))
    await delete("delete-realm of the last realm of that directory", "two", 0,
        '1 realms deleted, and the directory: ["%s"]' % path)
    check("21. the directory is gone with its last realm", not os.path.lexists(path))

    r = await ask(ws, "delete-realm", {"id": "w.prod.test", "force": True})
    check("21. delete-realm of a realm with yunos is refused, and its directory stays: %s" % r.get("comment"),
        r.get("result") == -1 and "Cannot delete realm" in (r.get("comment") or "")
        and os.path.isdir("/yuneta/realms/t/w.prod.test"))


async def after_restart():
    """19, after the restart of the agent on the same store: agent-read
    grants the commands of the binary again, and the range of the realm was
    kept on disk (range_ports persistent: schema_version 29 of the agent)"""
    ws, ack = await session()
    check("after the restart: a session of ycommand on 1991", ack.get("result") == 0)
    commands = await agent_read_commands(ws)
    check("19. after the restart agent-read grants the commands of the binary again: %d commands" % len(
        commands), "list-listening-ports" in commands and "help" in commands and len(commands) > 1)
    permissions = await configs_store_permissions(ws)
    check("19. ... and agent-deploy-configs-store the ones of the binary: %s" % permissions,
        permissions == ["create", "update", "__execute_command__"])
    r = await ask(ws, "list-realms", {"id": "x.prod.test"})
    rows = r.get("data") or []
    check("after the restart list-realms gives the range kept on disk: %s" % [
        x.get("range_ports") for x in rows],
        len(rows) == 1 and rows[0].get("range_ports") == [[12300, 12301]])
    await ws.close()


if __name__ == "__main__":  # c_agent_orderly_stop takes the functions of this file
    asyncio.run(after_restart() if AFTER_RESTART else main())
    if failures:
        print("%d check(s) failed" % len(failures))
        sys.exit(1)
    sys.exit(0)
