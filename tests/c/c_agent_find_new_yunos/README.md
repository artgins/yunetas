# c_agent_find_new_yunos test

Tests the rows of the agent's `find-new-yunos` command, on the agent's own
treedb schema and the agent's own source
(`yunos/c/yuno_agent/src/find_new_yunos.c`, compiled into the test).

`find-new-yunos` lists one `create-yuno` command for each yuno whose binary or
configuration has a newer version than the release it runs. The old release
stays the primary row until `deactivate-snap` promotes the new one. So
after a `find-new-yunos create=1` that was not promoted (a resumed upgrade),
the old row still matches. Up to 7.25.4 the preview listed that instance as
"would be created", and `create=1` failed on it with *"Yuno already exists"*.
Each row now says whether its instance at the new release exists.

## What it pins

1. A yuno whose new release is already registered is returned with
   `registered` true.
2. A yuno with a newer binary and nothing registered is returned with
   `registered` false, with the `create-yuno` command to run.
3. A yuno with nothing newer is not returned.
4. A `yuno_multiple` row is judged by its own id: another instance of the same
   role and name registered at the new release does not answer for it.
5. The fixture links each yuno to its realm, binary and configuration as
   `create-yuno` does, so a new release links a child whose fkey already
   names the yuno's id (the configuration it keeps, a binary installed later
   that inherited the ref): that logs nothing. Up to 7.25.4 it warned
   *"Parent ref already in child fkey, skipping duplicate"* on every
   `create-yuno` of a new release. A real duplicate (yuno_c linked twice to
   its binary) still warns, once: the strict FIFO of expected logs pins both.

6. What `create=1` runs (`find_new_yunos_preview()`, which
   `cmd_find_new_yunos` calls): only the rows not registered, yuno_b and
   yuno_m2. The preview keeps all four, the two registered marked *"already
   registered, pending promotion (deactivate-snap): ..."*.
7. The release name in `create-yuno`'s `NAME_MAX` buffer
   (`build_yuno_release_name()`): one that fits exactly, and one a byte
   longer, which is refused (logged) instead of cut. A cut name was stored
   as the pkey2 up to 7.25.4, and find-new-yunos offered that yuno again at
   every call.

8. The binary and the configuration at a version
   (`find_binary_version()`, `find_configuration_version()`, which
   `create-yuno` and `update-binary` look up): the instance of THAT version
   (role_b 2.0.0, not its primary 2.1.0), and none for a version not
   installed. Up to 7.28.9 a version that matched nothing gave the last
   instance listed.

9. What a restart of the node does with a running yuno (`restart_plan.c`):
   its launch signature holds the saved columns of its row, binary,
   configuration, realm and public services (no runtime, no hook), so
   running does not change it. The decision keeps an unchanged yuno,
   restarts a changed one, and stops one that is gone or disabled (a
   disabled yuno does not run).

10. The restart compares against the signature noted at the LAUNCH
    (`note_yuno_launch()`, which `run_yuno()` calls: it writes
    `bin/<role>^<name>.launch.json`, read back by
    `yuno_launched_signature()`, and none before a launch), not the treedb of when
    the restart begins: after an `update-config` of the version in use the
    treedb agrees with itself (the 7.28.11-7.29.1 comparison, "keep") while
    the noted launch does not ("restart"). A yuno with no launch noted is
    restarted. `must_play`, `traced`, `start_priority` and the `yunos` fkeys
    of the binary and configuration are left out of the signature: changing
    them keeps the yuno.

11. The shapes of a binary version `install-binary` warns of: the old
    `x.y.z.N` passes only with N `0` (`1.9.1.8` compares newer than
    `1.9.1-7.27.11`, and up to 7.29.1 it passed).

12. The launch file is what the yuno was launched with, exactly
    (`write_yuno_json_file()`, which also writes the configuration files the
    yuno is launched with): a configuration with a real of more than 12
    digits (`40.416775123456`), and one over 256 KB, are both kept by a
    restart right after the launch. Up to 7.29.2 the file went through
    `json2str()`, its reals at 12 digits, into a gbuffer of 256 KB: the
    first never compared equal and the second was cut and was not readable
    again, so those yunos were restarted at every restart of the node.

13. The highest version stays the newest record of its key
    (`save_highest_version_last()`, which `install-binary`, `update-binary`,
    `create-config` and `update-config` call after their write, 7.34.43+).
    For `role_h`: an install of the lower `4.9.0` and an update of the
    older `5.0.0` write `5.1.0` again, and an update of `5.1.0` writes
    nothing. For `role_h.name_h`: an update of `9` writes `10` again (the
    numbers compare as numbers). After a reload of the treedb (a stop and a
    start of the C_NODE, as `restart_nodes()` does) the primaries are
    `5.1.0` and `10`. The control `role_k`, the same writes with no call,
    gets `1.0.0`, the version written last. A version that does not compare
    in order (`1.0.9.8`, `x1`) is not compared: written last, it stays the
    primary of the reload. The case runs last, because it reloads.

## Run

`run_test.sh` runs the binary in a network namespace of its own. The agent does
not give a port that a process listens on, and the test expects the port 11102,
which a yuno of the node can have. If the system does not allow namespaces, the
test runs in the network of the node, and it fails when that port is taken.

```bash
ctest -R test_c_agent_find_new_yunos --output-on-failure --test-dir build
```
