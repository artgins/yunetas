# timeranger2_power_cut

What timeranger2 says that is on the disk is there after a power cut.

The power cut is real for the store. The store is in the disk of a virtual machine, and the test kills the machine (`SIGKILL` of
QEMU) while it writes. The pages that the kernel of the machine had not written go with its memory. The next boot reads the
store. The machine has one program, `power_cut_guest`, which is its `/init`. It boots in one second.

## What it pins

1. Eight power cuts, one after another, in the same store. Each round makes a topic and appends records until the cut. There are new
   keys all the time, and a new file of each key every 8 records. So the names and the directories have to reach the disk too.
2. The guest says by its serial line up to what record the store is on the disk. The even rounds use `tranger2_sync()`. The odd ones
   use `tranger2_start_sync()`, as [`sync_ms`](../../../docs/doc.yuneta.io/api/gclass/data.md) does, and append while it goes on.
3. After each cut, every record that the store said that it had on the disk is there, with its key, its time and its text. This is
   asked again for all the rounds at each boot.
4. What was not synced can be lost, and the store says it (*"Records lost in a power cut"*). No record is there cut or changed.
5. The store goes on: it takes a record in each topic after the cut.
6. The control: two rounds more in a machine whose `syncfs()` writes nothing and says that it did. There the records must be lost.
   If they are not, or if the last boot does not say it, these power cuts prove nothing, and the test fails.

With `tr2_sync_touch()` changed to forget the content files of some keys, the odd rounds lose their records.

## What it does not test

A disk with a cache of its own that loses what it said that it wrote. What the machine wrote to its disk is never lost here.

## What it needs

The test is skipped (exit 77, with the reason) without one of these:

- An x86_64 machine, `qemu-system-x86_64`, `mke2fs`, and `/dev/kvm` for the user.
- A build with `CONFIG_FULLY_STATIC`.
- A kernel that the user can read. The ones of `/boot` are only for root in some distributions. Make a copy:

```bash
sudo install -D -m 0644 /boot/vmlinuz-$(uname -r) ~/.yuneta/test-kernel/vmlinuz
```

Another path goes in the variable `YUNETA_TEST_KERNEL`.

## Run

```bash
ctest -R test_power_cut --output-on-failure --test-dir build
```
