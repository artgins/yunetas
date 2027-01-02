#!/usr/bin/env python3
#
#   test_power_cut: what timeranger2 says that is on the disk is there after a
#   power cut.
#
#   The power cut is real for the store: it lives in the disk of a virtual
#   machine, and the machine is killed (SIGKILL of QEMU) while it writes. The
#   pages that its kernel had not written go with its memory. See README.md.
#
#   Usage: run_test.py <power_cut_guest binary>
#   Exit 77 (skipped) when this machine cannot run it, saying why.
#
#   Copyright (c) 2027, ArtGins.
#   All Rights Reserved.
#
import os
import platform
import random
import re
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time

ROUNDS = 8              # power cuts
CONTROL_ROUNDS = 2      # the same, in a machine whose syncfs() lies
BOOT_SECS = 40
KERNEL = os.environ.get("YUNETA_TEST_KERNEL") or os.path.expanduser("~/.yuneta/test-kernel/vmlinuz")


def skip(why):
    print("SKIPPED: %s" % why)
    sys.exit(77)


#
#   The initramfs of the machine: the guest program as /init (cpio "newc")
#
def initramfs(path, program):
    with open(program, "rb") as f:
        content = f.read()

    def entry(name, mode, data=b""):
        name = name.encode() + b"\0"
        fields = [0, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(name), 0]
        head = b"070701" + b"".join(b"%08X" % x for x in fields) + name
        head += b"\0" * (-len(head) % 4)
        return head + data + b"\0" * (-len(data) % 4)

    with open(path, "wb") as f:
        f.write(entry("init", 0o100755, content))
        f.write(entry("TRAILER!!!", 0))


class Machine:
    def __init__(self, work, disk, synced, write, no_sync):
        append = "console=ttyS0 quiet panic=-1 pc_synced=%s pc_write=%d pc_no_sync=%d" % (
            ",".join("%d" % n for n in synced), write, no_sync)
        self.lines = []
        self.pending = b""
        self.process = subprocess.Popen(
            ["qemu-system-x86_64", "-accel", "kvm", "-m", "512", "-smp", "2", "-nographic", "-no-reboot",
                "-kernel", KERNEL, "-initrd", os.path.join(work, "initrd"), "-append", append,
                #   unsafe: a flush of the machine does not wait for the disk of this
                #   one. What the machine wrote is in the file all the same: only what
                #   its kernel did not write is lost
                "-drive", "file=%s,format=raw,if=virtio,cache=unsafe" % disk],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def read(self, secs):
        """The lines that came in that time; None at the end of the machine"""
        ready, _, _ = select.select([self.process.stdout], [], [], secs)
        if not ready:
            return []
        data = os.read(self.process.stdout.fileno(), 65536)
        if not data:
            return None
        *whole, self.pending = (self.pending + data).split(b"\n")
        lines = [re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", x.decode(errors="replace")).strip() for x in whole]
        self.lines += lines
        return lines

    def cut(self):
        self.process.send_signal(signal.SIGKILL)
        self.process.wait()


def synced_of(lines):
    found = [int(m.group(1)) for m in (re.search(r"^SYNCED (\d+)$", x) for x in lines) if m]
    return found[-1] if found else 0


def power_cut(work, disk, synced, no_sync):
    """A boot that checks the rounds before, writes one more and is cut. What it said that is on the disk"""
    machine = Machine(work, disk, synced, 1, no_sync)
    syncs = random.randint(1, 60)
    end = time.monotonic() + BOOT_SECS
    while sum(x.startswith("SYNCED") for x in machine.lines) < syncs:
        lines = machine.read(1)
        if lines is None or time.monotonic() > end or "FULL" in machine.lines:
            break
    #   Not at the moment of a sync: some appends go on with no sync
    later = time.monotonic() + random.random() * 0.03
    while time.monotonic() < later:
        if machine.read(max(0, later - time.monotonic())) is None:
            break
    machine.cut()
    while machine.read(0.2):
        pass
    return machine.lines, synced_of(machine.lines)


def last_boot(work, disk, synced, no_sync):
    machine = Machine(work, disk, synced, 0, no_sync)
    end = time.monotonic() + BOOT_SECS
    while machine.read(1) is not None:
        if time.monotonic() > end:
            break
    machine.cut()
    return machine.lines


def run(work, name, rounds, no_sync):
    """Every line of the boots, and how many records each round had on the disk"""
    disk = os.path.join(work, name + ".img")
    with open(disk, "wb") as f:
        f.truncate(512 * 1024 * 1024)
    subprocess.run(["mke2fs", "-q", "-t", "ext4", disk], check=True)
    synced = []
    boots = []
    for i in range(rounds):
        lines, n = power_cut(work, disk, synced, no_sync)
        boots.append(lines)
        synced.append(n)
    boots.append(last_boot(work, disk, synced, no_sync))
    os.unlink(disk)
    return boots, synced


def main():
    guest = sys.argv[1]
    if platform.machine() != "x86_64":
        skip("only for x86_64")
    for program in ("qemu-system-x86_64", "mke2fs"):
        if not shutil.which(program, path=os.environ.get("PATH", "") + ":/usr/sbin:/sbin"):
            skip("no %s" % program)
    os.environ["PATH"] += ":/usr/sbin:/sbin"
    if not os.access("/dev/kvm", os.R_OK | os.W_OK):
        skip("this user cannot use /dev/kvm")
    if not os.access(guest, os.X_OK):
        skip("no guest program at '%s'" % guest)
    if b"statically linked" not in subprocess.run(["file", "-b", guest], capture_output=True).stdout:
        skip("the guest program is not static (CONFIG_FULLY_STATIC)")
    if not os.access(KERNEL, os.R_OK):
        skip("no kernel that this user can read at %s. Make it: sudo install -D -m 0644 /boot/vmlinuz-$(uname -r) %s"
            % (KERNEL, KERNEL))

    work = tempfile.mkdtemp(prefix="power_cut.")
    failed = 0
    try:
        initramfs(os.path.join(work, "initrd"), guest)

        boots, synced = run(work, "good", ROUNDS, 0)
        print("on the disk before each cut: %s" % synced)
        for i, lines in enumerate(boots):
            for x in lines:
                if re.match(r"ROUND|CHECKED|BAD|THE |AN |CANNOT|ERROR|CRITICAL|WARNING|Kernel panic", x):
                    print("boot %d: %s" % (i, x[:400]))
            if not any(x == "CHECKED %d rounds: GOOD" % min(i, ROUNDS) for x in lines):
                print("FAIL  boot %d: what was on the disk is not there" % i)
                failed += 1
        if sum(n > 0 for n in synced) < ROUNDS - 1:
            print("FAIL  the machine did not write in time: nothing was tested")
            failed += 1

        #   The control: if nothing is synced, the cut has to lose records
        boots, synced = run(work, "control", CONTROL_ROUNDS, 1)
        print("control, said to be on the disk: %s" % synced)
        for x in boots[-1]:
            if x.startswith(("ROUND", "CHECKED", "CANNOT")):
                print("control: %s" % x)
        #   WRONG, and not "no GOOD": a machine that does not boot, or that does
        #   not open the store, says neither, and proves nothing
        if not any(x == "CHECKED %d rounds: WRONG" % CONTROL_ROUNDS for x in boots[-1]):
            print("FAIL  with no sync nothing was lost, or the last boot did not say it: these power cuts prove nothing")
            failed += 1
    finally:
        shutil.rmtree(work)

    print("TEST %s" % ("FAILED" if failed else "PASSED"))
    sys.exit(1 if failed else 0)


main()
