#
#   A snap of a node where two realms share a role
#
#   Run by run_test.sh inside the sandbox of c_agent_sandbox, whose client
#   gives the frames and the helpers (sandbox_client.py, a copy of it). The
#   yuno is status_teller, of c_agent_yuno_status. Its second version is the
#   same binary with the bytes of its version changed.
#
#   A snap marks the newest version of each binary, and not the one that each
#   yuno runs. Up to 7.48.0 the yuno that ran another one did not start with
#   the snap active ("primary binary not found").
#
#   1. Two realms, a and b, run the version 1. The realm a goes to the version
#      2, and b stays: the two run.
#   2. The snap of b is shot now. b goes to the version 2. Back with
#      activate-snap: b runs the version 1, and a goes on with the 2, in the
#      same process.
#   3. The end of the way back: the bad release of b is deleted, and
#      deactivate-snap leaves b in the version 1.
#   4. The same, by itself: nobody confirms (back_to), and b runs the 1.
#   5. The configuration of b has a newer version, that nobody promoted, when
#      the snap is shot and the agent loads its treedb again. Back: b runs with
#      its first configuration. Up to 7.48.0 it ran with none.
#   6. What only a yuno of a snap runs with is not deleted with no force: the
#      version 1 of the binary, in 2, and the configuration 1, in 5. Nobody
#      runs them then, and the snap did not mark them. Up to 7.48.1 they were
#      deleted, and that snap did not start the yuno.
#   7. check-yunos of a realm that does not exist is an error. Up to 7.48.1 it
#      said "0 yunos checked, all ok".
#
#   Copyright (c) 2027, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import importlib.util
import json
import os
import re
import sys
import time

spec = importlib.util.spec_from_file_location(
    "sandbox_client", os.path.join(os.path.dirname(os.path.realpath(__file__)), "sandbox_client.py"))
sandbox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sandbox)
check, ask = sandbox.check, sandbox.ask

ROLE = "status_teller"


def config(n):
    return base64.b64encode(json.dumps({
        "__version__": "%d" % n, "__description__": "sandbox", "global": {"n": n}
    }).encode()).decode()


async def order(ws, what, cmd, kw, secs=30):
    r = await ask(ws, cmd, kw, secs=secs)
    check("%s: %s: %s" % (what, cmd, r.get("comment")), r.get("result") == 0)
    return r


async def running(ws, what, yid, release, secs=20):
    """The yuno runs, and with that release. Its pid"""
    end = time.monotonic() + secs
    row = {}
    while time.monotonic() < end:
        r = await ask(ws, "list-yunos", {"id": yid})
        row = (r.get("data") or [{}])[0]
        if row.get("yuno_running") and row.get("yuno_release") == release:
            said, data = await sandbox.check_yunos(ws, yid, {})
            if not data.get("restarting") and said.get("running_release") == release:
                check("%s: %s runs %s" % (what, yid, release), True)
                return row.get("yuno_pid")
        await asyncio.sleep(0.05)
    check("%s: %s runs %s: running=%s, release=%s" % (
        what, yid, release, row.get("yuno_running"), row.get("yuno_release")), False)
    return 0


async def has_config(ws, what, yid, n):
    """The yuno was launched with its configuration `n`, and not with none"""
    r = await ask(ws, "command-yuno id=%s service=__yuno__ command=view-config" % yid, {})
    check("%s: %s has its configuration %d: %s" % (what, yid, n, (r.get("data") or {}).get("global")),
        ((r.get("data") or {}).get("global") or {}).get("n") == n)


async def refused(ws, what, cmd, kw, text):
    r = await ask(ws, cmd, kw, secs=30)
    check("%s: %s %s is refused: %s" % (what, cmd, kw, r.get("comment")),
        r.get("result") == -1 and text in (r.get("comment") or ""))


async def main():
    ws, ack = await sandbox.session()
    check("a session of ycommand on 1991", ack.get("result") == 0)
    await asyncio.sleep(6)      # the agent runs its enabled yunos once, some 3 s after its start

    with open(sandbox.YUNO_BINARY, "rb") as f:
        binary1 = f.read()
    versions = set(re.findall(rb"1\.0\.0-\d+\.\d+\.\d+", binary1))
    check("the version of the binary: %s" % versions, len(versions) == 1)
    v1 = versions.pop()
    v2 = b"2" + v1[1:]
    binary2 = binary1.replace(v1, v2)
    v1, v2 = v1.decode(), v2.decode()

    #   1. two realms, one role
    for realm in ("a", "b"):
        await order(ws, "1.", "create-realm", {"id": "%s.prod.test" % realm, "realm_owner": "t", "realm_role": "prod",
            "realm_name": realm, "realm_env": "test", "bind_ip": "127.0.0.1"})
        await order(ws, "1.", "create-config", {"id": "%s.%s" % (ROLE, realm), "content64": config(1)})
    await order(ws, "1.", "install-binary", {"id": ROLE, "content64": base64.b64encode(binary1).decode()})
    for realm in ("a", "b"):
        await order(ws, "1.", "create-yuno", {"id": realm, "realm_id": "%s.prod.test" % realm,
            "yuno_role": ROLE, "yuno_name": realm})
        row = await sandbox.run_and_wait(ws, realm)
        check("1. %s runs" % realm, row is not None)
    await order(ws, "1.", "install-binary", {"id": ROLE, "content64": base64.b64encode(binary2).decode()})
    await order(ws, "1.", "create-yuno", {"id": "a", "realm_id": "a.prod.test", "yuno_role": ROLE, "yuno_name": "a",
        "role_version": v2, "name_version": "1"})
    await order(ws, "1.", "deactivate-snap", {})
    pid_a = await running(ws, "1.", "a", v2 + "-1")
    await running(ws, "1.", "b", v1 + "-1")

    #   2. back, by hand
    await order(ws, "2.", "shoot-snap", {"name": "pre-b"})
    await order(ws, "2.", "create-yuno", {"id": "b", "realm_id": "b.prod.test", "yuno_role": ROLE, "yuno_name": "b",
        "role_version": v2, "name_version": "1"})
    await order(ws, "2.", "deactivate-snap", {})
    await running(ws, "2. the deploy", "b", v2 + "-1")
    await refused(ws, "6.", "delete-binary", {"id": ROLE, "version": v1}, "the yuno %s^b of the snap 'pre-b'" % ROLE)
    await order(ws, "2.", "activate-snap", {"name": "pre-b"})
    await running(ws, "2. back", "b", v1 + "-1")
    check("2. a goes on in its process", await running(ws, "2. back", "a", v2 + "-1") == pid_a)

    #   3. the end of the way back
    await order(ws, "3.", "delete-yuno", {"id": "b", "yuno_release": v2 + "-1"})
    await order(ws, "3.", "deactivate-snap", {})
    await running(ws, "3.", "b", v1 + "-1")
    check("3. a goes on in its process", await running(ws, "3.", "a", v2 + "-1") == pid_a)

    #   4. back, by itself
    await order(ws, "4.", "create-yuno", {"id": "b", "realm_id": "b.prod.test", "yuno_role": ROLE, "yuno_name": "b",
        "role_version": v2, "name_version": "1"})
    await order(ws, "4.", "deactivate-snap", {"back_to": "pre-b", "confirm_within": 4})
    await running(ws, "4. the deploy", "b", v2 + "-1")
    end = time.monotonic() + 10
    while time.monotonic() < end:
        said, data = await sandbox.check_yunos(ws, "b", {})
        if (data.get("restart_confirm") or {}).get("state") == "went back":
            break
        await asyncio.sleep(0.1)
    await running(ws, "4. nobody confirmed", "b", v1 + "-1")
    await order(ws, "4.", "delete-yuno", {"id": "b", "yuno_release": v2 + "-1"})
    await order(ws, "4.", "deactivate-snap", {})
    await running(ws, "4. the end", "b", v1 + "-1")

    #   5. a newer configuration that nobody promoted
    await order(ws, "5.", "create-config", {"id": "%s.b" % ROLE, "content64": config(2)})
    await order(ws, "5.", "deactivate-snap", {})     # the treedb is loaded again: its primary is the new one
    await running(ws, "5. not promoted", "b", v1 + "-1")
    await order(ws, "5.", "shoot-snap", {"name": "pre-c"})
    await order(ws, "5.", "create-yuno", {"id": "b", "realm_id": "b.prod.test", "yuno_role": ROLE, "yuno_name": "b",
        "role_version": v1, "name_version": "2"})
    await order(ws, "5.", "deactivate-snap", {})
    await running(ws, "5. the deploy", "b", v1 + "-2")
    await has_config(ws, "5. the deploy", "b", 2)
    await refused(ws, "6.", "delete-config", {"id": "%s.b" % ROLE, "version": "1"}, "the yuno %s^b of the snap" % ROLE)
    await order(ws, "5.", "activate-snap", {"name": "pre-c"})
    await running(ws, "5. back", "b", v1 + "-1")
    await has_config(ws, "5. back", "b", 1)

    #   6. with no snap that needs it
    await order(ws, "6.", "deactivate-snap", {})
    await running(ws, "6.", "b", v1 + "-2")
    for snap in ("pre-b", "pre-c"):
        await order(ws, "6.", "remove-snap", {"name": snap})
    await order(ws, "6. nobody needs it", "delete-config", {"id": "%s.b" % ROLE, "version": "1"})

    #   7. a realm that is not there
    await refused(ws, "7.", "check-yunos", {"realm_id": "c.prod.test"}, "realm not found: 'c.prod.test'")
    r = await ask(ws, "check-yunos", {"realm_id": "b.prod.test"})
    data = r.get("data") or {}
    check("7. check-yunos of a realm: %s" % r.get("comment"), r.get("result") == 0 and data.get("checked") == 1)
    await ws.close()


asyncio.run(main())
if sandbox.failures:
    print("%d check(s) failed" % len(sandbox.failures))
    sys.exit(1)
sys.exit(0)
