#!/usr/bin/env python3
###########################################################################
#   perf_replica.py
#
#   Benchmark of a live replica: a store that is written in one node and
#   followed in another one. It runs the program `perf_replica` three times
#   (the store, its sender and its keeper) and reads the line that each one
#   says each second. At the end the replica must be the store.
#
#   With --only it runs one side, to put the keeper in another machine: see
#   README.md.
#
#   Copyright (c) 2026, ArtGins.
###########################################################################
import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
import threading
import time

NODE = "perf_node"
STORE = "tr_perf_replica"
MARKER = ".perf_replica"     # in a directory that this benchmark can remove


#
#   Configuration of each process
#
def side(name, gclass, kw, children):
    return {"name": name, "gclass": gclass, "kw": kw, "children": children}


def config_of(role, args):
    kw = {"role": role}
    services = []
    if role == "store":
        kw.update({
            "path": f"{args.directory}/store/{STORE}",
            "journal_directory": "" if args.no_journal else f"{args.directory}/journals",
            "keys": args.keys,
            "rate": args.rate,
            "seconds": args.warm_up + args.seconds + 2,
        })
    elif role == "sender":
        services = [
            {
                "name": "replica_sender",
                "gclass": "C_REPLICA_SENDER",
                "autostart": True,
                "autoplay": True,
                "kw": {
                    "journal_directories": [f"{args.directory}/journals"],
                    "node_name": NODE,
                    "retry_period": 1,
                },
            },
            {
                "name": "__replica_side__",
                "gclass": "C_IOGATE",
                "autostart": False,
                "autoplay": False,
                "children": [side("output", "C_CHANNEL", {}, [
                    side("output", "C_PROT_TCP4H", {}, [
                        side("output", "C_TCP", {"url": args.url, "timeout_between_connections": 100}, []),
                    ]),
                ])],
            },
        ]
    else:
        services = [
            {
                "name": "archive_keeper",
                "gclass": "C_ARCHIVE_KEEPER",
                "autostart": True,
                "autoplay": True,
                "kw": {
                    "replicas_directory": f"{args.directory}/replicas",
                    "allowed_nodes": [NODE],
                    "require_client_certificate": False,
                    "min_free_percent": 1,
                },
            },
            {
                "name": "__input_side__",
                "gclass": "C_IOGATE",
                "autostart": False,
                "autoplay": False,
                "children": [
                    side("server_port", "C_TCP_S", {
                        "url": args.url,
                        "child_tree_filter": {
                            "kw": {"__gclass_name__": "C_CHANNEL", "__disabled__": False, "connected": False},
                        },
                    }, []),
                    side("input-1", "C_CHANNEL", {}, [
                        side("input-1", "C_PROT_TCP4H", {}, [
                            side("input-1", "C_TCP", {}, []),
                        ]),
                    ]),
                ],
            },
        ]
    return {"global": {f"perf_replica.{name}": value for name, value in kw.items()}, "services": services}


#
#   One of the three processes
#
class Process:
    def __init__(self, role, args):
        self.role = role
        self.lines = []
        self.others = []
        path = f"{args.directory}/{role}.json"
        with open(path, "w", encoding="utf-8") as file:
            json.dump(config_of(role, args), file, indent=4)
        self.popen = subprocess.Popen(
            [args.program, f"--config-file={path}"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True
        )
        self.thread = threading.Thread(target=self.read, args=(args.verbose or args.only == "keeper",), daemon=True)
        self.thread.start()

    def read(self, show):
        for line in self.popen.stdout:
            if show:
                print(line, end="", flush=True)
            try:
                jn_line = json.loads(line)
            except ValueError:
                jn_line = None
            if isinstance(jn_line, dict) and "role" in jn_line:
                self.lines.append(jn_line)
            else:
                self.others.append(line)

    def last(self, field, default=None):
        return self.lines[-1].get(field, default) if self.lines else default

    def stop(self):
        if self.popen.poll() is None:
            self.popen.send_signal(signal.SIGTERM)
        try:
            self.popen.wait(60)
        except subprocess.TimeoutExpired:
            self.popen.kill()
            self.popen.wait()
        self.thread.join(5)
        return self.popen.returncode


#
#   Results
#
def say(**fields):
    print(json.dumps({"bench": "perf_replica", **fields}), flush=True)


def wait_for(what, seconds, processes, question):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if question():
            return True
        for process in processes:
            if process.popen.poll() is not None:
                say(error=f"the {process.role} ended before its time")
                return False
        time.sleep(0.2)
    say(error=f"{what}: not in {seconds} seconds")
    return False


def in_window(process, begin_ms, end_ms):
    return [line for line in process.lines if begin_ms <= line["now_ms"] <= end_ms]


def is_the_store(args):
    command = (f"diff -r '{args.directory}/store/{STORE}' "
               f"'{args.directory}/replicas/{NODE}/{STORE}/'tree-*/store")
    return subprocess.run(["sh", "-c", command], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0


def measure(args, processes):
    store = processes["store"]
    sender = processes.get("sender")
    everybody = list(processes.values())
    if not wait_for("the first record of each key", 120, everybody, lambda: store.last("records", 0) >= args.keys):
        return False
    time.sleep(args.warm_up)
    if sender and not wait_for("the first answer of the keeper", 60, everybody,
                               lambda: any(line["acks"] for line in sender.lines)):
        return False
    begin_ms = time.time()*1000
    if not wait_for("the end of the records", args.seconds + 60, everybody, lambda: store.last("done")):
        return False
    end_ms = begin_ms + args.seconds*1000

    lines = in_window(store, begin_ms, end_ms)
    written = lines[-1]["records"] - lines[0]["records"]
    window_s = (lines[-1]["now_ms"] - lines[0]["now_ms"])/1000
    say(case="load", keys=args.keys, records_per_second=round(written/window_s), seconds=round(window_s, 1),
        round_ms_max=round(max(line["round_ms"] for line in lines), 1),
        round_files_max=max(line["round_files"] for line in lines))
    for process in everybody:
        lines = in_window(process, begin_ms, end_ms)
        used = lines[-1]["cpu_s"] - lines[0]["cpu_s"]
        say(case=process.role, cpu_percent=round(100*used/((lines[-1]["now_ms"] - lines[0]["now_ms"])/1000), 1),
            rss_mb=max(line["rss_mb"] for line in lines), late_ms_max=max(line["late_ms"] for line in lines))
    if not sender:
        return True
    lines = in_window(sender, begin_ms, end_ms)
    acks = sum(line["acks"] for line in lines)
    behind_ms = max(line["behind_ms"] for line in lines)
    say(case="lag", acks=acks, ack_ms_mean=round(sum(line["ack_ms"] for line in lines)/acks) if acks else None,
        behind_ms_max=behind_ms)
    good = acks > 0
    if behind_ms > args.max_behind*1000:
        say(error=f"the replica was more than {args.max_behind} seconds behind its store")
        good = False

    begin = time.monotonic()
    good = wait_for("all of it in the keeper", 120, everybody, lambda: sender.last("even")) and good
    say(case="even", seconds=round(time.monotonic() - begin, 1))
    if args.only:
        say(case="end", seconds=round(time.monotonic() - begin, 1), store=f"{args.directory}/store/{STORE}")
        return good
    good = wait_for("the replica is the store", 120, everybody, lambda: is_the_store(args)) and good
    say(case="end", seconds=round(time.monotonic() - begin, 1), replica_is_the_store=good)
    return good


def roles_of(args):
    if args.no_journal:
        return ["store"]
    if args.only == "keeper":
        return ["keeper"]
    if args.only == "node":
        return ["sender", "store"]
    return ["keeper", "sender", "store"]


def prepare_directory(directory):
    """Empty the directory of the last run. One that this benchmark did not make is not touched"""
    marker = os.path.join(directory, MARKER)
    if os.path.isdir(directory) and os.listdir(directory):
        if not os.path.isfile(marker):
            sys.exit(f"{directory} is not empty and it is not of this benchmark, which removes what is there: "
                     "give another --directory")
        shutil.rmtree(directory)
    os.makedirs(directory, exist_ok=True)
    with open(marker, "w", encoding="utf-8") as f:
        f.write("perf_replica.py removes this directory\n")
    for name in ("store", "journals", "replicas"):
        os.makedirs(os.path.join(directory, name))


def main():
    parser = argparse.ArgumentParser(description="Benchmark of a live replica")
    parser.add_argument("--program", default=shutil.which("perf_replica") or
                        os.path.join(os.environ.get("YUNETAS_OUTPUTS", "/yuneta/development/yunetas/outputs"),
                                     "bin", "perf_replica"))
    parser.add_argument("--directory", default=os.path.expanduser("~/tests_yuneta/perf_replica"),
                        help="each run removes it and makes it again. One that is not empty must be of another run")
    parser.add_argument("--url", default="tcp://127.0.0.1:7971", help="of the keeper")
    parser.add_argument("--keys", type=int, default=10000)
    parser.add_argument("--rate", type=int, default=10000, help="records in each second")
    parser.add_argument("--warm-up", type=int, default=15)
    parser.add_argument("--seconds", type=int, default=60)
    parser.add_argument("--max-behind", type=int, default=10, help="seconds. With more, the benchmark fails")
    parser.add_argument("--no-journal", action="store_true", help="only the store, to know what the journal costs")
    parser.add_argument("--only", choices=("keeper", "node"),
                        help="one side: the keeper, until ctrl+c, or the node (the store and its sender)")
    parser.add_argument("--verbose", action="store_true", help="show the line that each process says each second")
    args = parser.parse_args()

    prepare_directory(args.directory)

    processes = {}
    good = False
    try:
        for role in roles_of(args):
            processes[role] = Process(role, args)
        if args.only == "keeper":
            processes["keeper"].popen.wait()
        else:
            good = measure(args, processes)
    except KeyboardInterrupt:
        good = args.only == "keeper"
    finally:
        for role in ("store", "sender", "keeper"):
            if role in processes and processes[role].stop() != 0:
                say(error=f"the {role} ended with {processes[role].popen.returncode}")
                good = False
        for process in processes.values():
            if not good:
                print(f"----- {process.role}\n" + "".join(process.others[-60:]))
        if good and not args.only:
            shutil.rmtree(args.directory, ignore_errors=True)
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
