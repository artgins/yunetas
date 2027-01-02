#
#   delete-store-key of keys that a running yuno uses
#
#   Run by run_test.sh inside the sandbox of c_agent_sandbox, whose client
#   gives the frames and the helpers (sandbox_client.py, a copy of it). The
#   yuno is status_teller, of c_agent_yuno_status: the path of the keys is in
#   its configuration, as the keys_file of a store.
#
#   1. The yuno runs: the keys are not deleted, with force=1 too. It has them
#      in memory and it would write with them records that nobody can read.
#      Up to 7.48.1 they were deleted, and only the answer said it.
#   2. The keys of a group go with the yuno running: reload-keys forgets them.
#   3. The yuno is not connected with the agent and its process lives, as after
#      a restart of the agent: the keys are not deleted.
#   4. The yuno is stopped: the keys go.
#
#   Copyright (c) 2027, ArtGins.
#   All Rights Reserved.
#
import asyncio
import base64
import glob
import importlib.util
import json
import os
import subprocess
import sys

spec = importlib.util.spec_from_file_location(
    "sandbox_client", os.path.join(os.path.dirname(os.path.realpath(__file__)), "sandbox_client.py"))
sandbox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sandbox)
check, ask = sandbox.check, sandbox.ask

ROLE = "status_teller"


async def order(ws, cmd, kw):
    r = await ask(ws, cmd, kw, secs=30)
    check("%s: %s" % (cmd, r.get("comment")), r.get("result") == 0)
    return r


async def main():
    ws, ack = await sandbox.session()
    check("a session of ycommand on 1991", ack.get("result") == 0)
    await asyncio.sleep(6)      # the agent runs its enabled yunos once, some 3 s after its start

    r = await order(ws, "create-store-key", {"name": "mydb"})
    path = (r.get("data") or {}).get("path") or ""
    check("the file of the keys: %s" % path, os.path.isfile(path))
    config = base64.b64encode(json.dumps({
        "__version__": "1", "__description__": "sandbox", "global": {"mydb.keys_file": path}
    }).encode()).decode()
    with open(sandbox.YUNO_BINARY, "rb") as f:
        binary = base64.b64encode(f.read()).decode()
    await order(ws, "create-realm", {"id": "a.prod.test", "realm_owner": "t", "realm_role": "prod",
        "realm_name": "a", "realm_env": "test", "bind_ip": "127.0.0.1"})
    await order(ws, "create-config", {"id": "%s.a" % ROLE, "content64": config})
    await order(ws, "install-binary", {"id": ROLE, "content64": binary})
    await order(ws, "create-yuno", {"id": "a", "realm_id": "a.prod.test", "yuno_role": ROLE, "yuno_name": "a"})
    row = await sandbox.run_and_wait(ws, "a")
    check("the yuno runs", row is not None)

    #   1. it runs
    r = await ask(ws, "delete-store-key", {"name": "mydb", "force": True})
    check("1. the keys of a yuno that runs are not deleted: %s" % r.get("comment"),
        r.get("result") == -1 and "%s^a" % ROLE in (r.get("comment") or "") and os.path.isfile(path))

    #   2. a group
    r = await order(ws, "create-store-key", {"name": "mydb", "group": "g1"})
    group_path = (r.get("data") or {}).get("path") or ""
    await order(ws, "delete-store-key", {"name": "mydb", "group": "g1", "force": True})
    check("2. the keys of a group go: %s" % group_path, group_path and not os.path.exists(group_path))

    #   3. not connected, and it lives: a process with its name and its configuration
    await order(ws, "kill-yuno", {"id": "a"})
    for i in range(100):
        if not sandbox.processes_named(ROLE):
            break
        await asyncio.sleep(0.1)
    bin_dir = glob.glob("/yuneta/realms/**/%s^a/bin" % ROLE, recursive=True)[0]
    alive = subprocess.Popen([ROLE, "-c", "import time; time.sleep(60)", bin_dir + "/1-x.json"], executable=sys.executable)
    for i in range(50):
        if sandbox.processes_named(ROLE):
            break
        await asyncio.sleep(0.1)
    r = await ask(ws, "list-yunos", {"id": "a"})
    check("3. the agent does not know it running", not (r.get("data") or [{}])[0].get("yuno_running"))
    r = await ask(ws, "delete-store-key", {"name": "mydb", "force": True})
    check("3. the keys of a yuno that lives are not deleted: %s" % r.get("comment"),
        r.get("result") == -1 and "%s^a" % ROLE in (r.get("comment") or "") and os.path.isfile(path))
    alive.kill()
    alive.wait()

    #   4. it is stopped
    await order(ws, "delete-store-key", {"name": "mydb", "force": True})
    check("4. the keys go with the yuno stopped", not os.path.exists(path))
    await ws.close()


asyncio.run(main())
if sandbox.failures:
    print("%d check(s) failed" % len(sandbox.failures))
    sys.exit(1)
sys.exit(0)
