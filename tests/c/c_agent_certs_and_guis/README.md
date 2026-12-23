# c_agent_certs_and_guis test

Runs the real agent (`yunos/c/yuno_agent/build/yuneta_agent`) in the sandbox
of `c_agent_sandbox` (namespaces of its own: a tmpfs on `/yuneta`, a
`/etc/passwd` where uid 0 is `yuneta`, a loopback nobody else sees), and asks
it for the commands of the certificates and of the SPAs when one of the
things that they need fails. The sandbox also has these parts:

| Part | What it is |
|---|---|
| `/usr/bin/sudo` | `sudo`: runs the program with no root. |
| `/usr/libexec/yuneta/node-certs` | `node-certs`: no certbot. The file `/yuneta/fake/mode` says if it answers (`ok`), fails (`fail`) or does not end (`hang`). |
| `/yuneta/bin/nginx/conf` | The configuration files of nginx, which `client.py` writes. No nginx runs. |
| `/yuneta/gui` | A tmpfs of 64 MB and 30000 inodes, the disk of the SPAs. |

`agent.json` gives the programs 2 seconds
(`"agent.timeout_shell_command": 2000`). `client.py` speaks to the agent's
`1991` and makes the certificates with `openssl`.

## What it pins

1. `list-certbot-certs`: a certificate that is read has its days left. One
   that is not read has null in `days_remaining` and `not_after`, the reason
   in `error`, and the comment counts it. Up to 7.34.57 it had 0 days left.
2. `node-certs` fails: `list-certbot-certs` answers -1 with its text (up to
   7.34.57, `0 certificates of certbot`), and `delete-cert` deletes nothing.
   Its answer names who uses the certificate, or says that nobody does. With
   `force=1` it deletes one that only the store has.
3. `node-certs` does not end: the answer comes in 2 seconds. Up to 7.34.57
   the agent waited the 25 seconds that the stand-in takes.
4. nginx names `/etc/letsencrypt/live/<name>/` and the store has no copy:
   `delete-cert` is refused, and `force=1` starts the job. Up to 7.34.57 the
   job started.
5. A file of nginx is not well formed: `info-certs` names it, and
   `delete-cert` is refused, but not with `force=1`. A certificate that nobody
   uses is deleted.
6. `upload-gui`: a bundle goes in place, and an upload of another SPA left
   two hours ago is removed. The group writes in what is published: the
   directories are `2775` and the files `664`. A bundle that does not fit in the disk is
   refused with its first part, and one that does not fit when it is unpacked
   is refused too. So is one of 19000 files of 1 byte (they take 74 MB of
   blocks), one of 20001 files, and one with more files than the inodes that
   the disk has free. Nothing of the five stays in the disk.
7. A previous version that is not removed (it holds a mount point) is logged
   once: *"A directory of the agent is not removed whole"*.

At the end the agent is stopped in order (SIGINT). Its log must have no
*"BAD gbuf_decref()"* and no *"system memory not free"*. The audit of the
commands must have the `crt64` of `install-cert` and not its `key64`.

Run it with ctest, or by hand with another agent:

```bash
ctest --test-dir build -R test_c_agent_certs_and_guis --output-on-failure
bash tests/c/c_agent_certs_and_guis/run_test.sh yunos/c/yuno_agent/build/yuneta_agent
```
