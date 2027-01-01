(files-outside-yuneta)=
# Files outside `/yuneta`

Yuneta keeps its files in `/yuneta`. The binaries, the configurations, the
stores and the logs of the yunos are all there. The `yuneta-agent` package
(`.deb` or `.rpm`) also puts a small set of files in the system directories,
and its install scripts change some system files. This page lists all of
them.

The set must stay small. Some sites do not let the user `yuneta` use `sudo`.
On such a site, the operator can install the package as root and do nothing
more. Each file outside `/yuneta` is a dependency on the administrator of the
machine, and each feature that needs root fails on such a site.

To see the list on a node, run one of these commands on that node:

```bash
# Debian / Ubuntu
dpkg -L yuneta-agent | grep -v '^/yuneta'
dpkg-query -W -f='${Conffiles}\n' yuneta-agent

# RHEL / Rocky / Alma
rpm -ql yuneta-agent | grep -v '^/yuneta'
rpm -qc yuneta-agent
```

The first command of each pair lists the files and the directories. The
second command lists the configuration files that an upgrade does not
replace.

(files-outside-yuneta-package)=
## Files in the package

The package contains no compiled binary outside `/yuneta`. The files below
are configuration files, systemd units, shell scripts, and two files of
license text.

| File | `.deb` | `.rpm` | Purpose |
|---|---|---|---|
| `/etc/profile.d/yuneta.sh` | conffile | config | Puts `/yuneta/bin` on the `PATH` of a login shell. |
| `/etc/sudoers.d/90-yuneta` | conffile | config | Gives the user `yuneta` `NOPASSWD: ALL`. |
| `/etc/init.d/yuneta_agent` | conffile | config | The SysV script. Under systemd, it drives the two agent units. |
| `/etc/letsencrypt/renewal-hooks/deploy/reload-certs` | conffile | config | The certbot hook. It copies the new certificates into `/yuneta/store/certs` and tells the agent. |
| `/etc/logrotate.d/yuneta` | conffile | config | Rotates the logs of the web server and `/var/log/yuneta/*.log`. |
| `/etc/fail2ban/filter.d/yuneta-nginx-probe.conf` | conffile | config | The fail2ban filter for clients that probe the web server. |
| `/etc/fail2ban/jail.d/yuneta-nginx.conf` | conffile | config | Two fail2ban jails, with `enabled = false`. `yuneta-fail2ban` turns them on in another file (see below). |
| `/etc/sysctl.d/99-yuneta-core.conf` | conffile | config | `kernel.core_pattern = /var/crash/core.%e` and the kernel limits. |
| `/etc/security/limits.d/99-yuneta-core.conf` | conffile | config | The limits of the user `yuneta`: `core`, `nofile` and `memlock`. |
| `/etc/yuneta/authorized_keys` | conffile | config | Only in a package built with SSH keys. |
| `/usr/lib/systemd/system/yuneta_agent.service` | file | file | The unit of the main agent. |
| `/usr/lib/systemd/system/yuneta_agent22.service` | file | file | The unit of `yuneta_agent22`, the second agent. |
| `/usr/lib/systemd/system/yuneta-webserver.service` | file | file | The unit of the web server (nginx). |
| `/usr/lib/systemd/system/yuneta-core-pattern.service` | file | no | Sets `core_pattern` again after apport (Ubuntu). |
| `/usr/lib/tmpfiles.d/yuneta-crash.conf` | file | file | Makes `/var/crash` writable by the group `yuneta` at each boot. |
| `/usr/libexec/yuneta/yuneta-node-uuid` | file | file | Script, run as root. It makes the node uuid from the hardware. |
| `/usr/libexec/yuneta/yuneta-agent-cert` | file | file | Script, run as root. It makes the certificate of the agent. |
| `/usr/libexec/yuneta/yuneta-node-label` | file | file | Script, run by hand. It prints the label of the box. |
| `/usr/libexec/yuneta/yuneta-label-print` | file | file | Script, run by `yuneta-node-label --print`. It sends a label to a Brother QL label printer through `/dev/bus/usb`. |
| `/usr/libexec/yuneta/yuneta-webserver` | file | file | Script, run as root by `yuneta-webserver.service` (7.34.48+). It starts nginx as the user `yuneta-web` (7.47.0+), or as `yuneta` or root when the configuration of nginx does not allow it (see [the user of the web server](#files-outside-yuneta-webserver-user)). |
| `/usr/libexec/yuneta/node-certs` | file | file | Script, run as root by the certificate commands of the agent (7.34.48+): `issue-cert`, `renew-certs`, `delete-cert`, `list-certbot-certs`, `set-certbot-account`, `set-certbot-credentials`. It checks the request that the agent wrote and runs certbot in a transient unit. It writes `/etc/yuneta/node-certs.conf`, `/etc/yuneta/certbot/<plugin>.ini`, `/var/lib/yuneta/node-certs/` and `/var/lib/yuneta/acme-webroot/` (the webroot challenge, root's, that the vhosts serve). |
| `/usr/libexec/yuneta/yuneta-fail2ban` | file | file | Script, run as root by the install (7.43.0+), and by hand. It enables the fail2ban jails of the web server and makes sure that their bans work. |
| `/usr/libexec/yuneta/install-probe-ban-escalation.sh` | file | file | Script, run by `yuneta-fail2ban`. The copy of `tools/fail2ban/` that root runs. |
| `/usr/libexec/yuneta/make-fail2ban-log-readable.sh` | file | file | Script, run by `yuneta-fail2ban`. The copy of `tools/fail2ban/` that root runs. |
| `/usr/libexec/yuneta/install-package` | file | file | Script, run as root by `install-package` and `install-stored-package` of `yuneta_agent22`, and by `yunetas install-stored-package`. It downloads a `yuneta-agent` package, or copies it from the store of packages of the node as `yuneta` (with `runuser`), checks it and installs it. |
| `/usr/share/doc/yuneta-agent/copyright` | file | no | The license. The `.rpm` puts it in `/usr/share/licenses/yuneta-agent/LICENSE.txt`. |
| `/usr/share/doc/yuneta-agent/THIRD-PARTY-NOTICES` | file | no | The licenses of the third-party code. The `.rpm` puts it in `/usr/share/licenses/yuneta-agent/`. |

The package also makes two directories: `/etc/yuneta` and `/var/crash`.

In the `.deb`, a "conffile" is a configuration file that dpkg does not
replace when the operator changed it. In the `.rpm`, "config" is a file
marked `%config(noreplace)`. When the operator changed such a file, rpm
writes the new version next to it as `.rpmnew`. Every file that the package
puts in `/etc` is in one of these two groups. Up to 7.31.28, the `.deb` did
not mark `sysctl.d/99-yuneta-core.conf` and `limits.d/99-yuneta-core.conf`.
Each upgrade replaced them and removed the changes of the operator.

The package of the benchmarks, `yuneta-perf` (7.37.2+), puts only its two files
of license text outside `/yuneta`: in `/usr/share/doc/yuneta-perf/` in the
`.deb`, and in `/usr/share/licenses/yuneta-perf/` in the `.rpm`. It has no
install scripts.

The scripts in `/usr/libexec/yuneta` run as root, so they are not in
`/yuneta`. The user `yuneta` owns `/yuneta`, and it must not be able to change
a script that root runs.

(files-outside-yuneta-install)=
## Changes that the install scripts make

The `postinst` (`.deb`) and `%post` (`.rpm`) scripts change these system
files and objects. These files are not in the package, so the package
manager does not remove them.

| What | `.deb` | `.rpm` |
|---|---|---|
| The user and the group `yuneta`, with `/home/yuneta`. | yes | yes |
| The user `yuneta` in a list of groups, only when the script makes the user or when `YUNETA_GROUPS` gives the list (see below). The default list contains `sudo` (`.deb`) or `wheel` (`.rpm`). | yes | yes |
| The user `yuneta` out of the group `root` (`gpasswd -d yuneta root`), unless `YUNETA_GROUPS` names `root` (see below). | no | yes |
| The system user and the group `yuneta-web`, for the web server (7.47.0+, see [below](#files-outside-yuneta-webserver-user)). It has no password, no shell, no home and no other group. Nothing removes it at the uninstall. | yes | yes |
| The group `nogroup`, if it does not exist. The bundled nginx uses it by default. | no | yes |
| The ports `1993/tcp`, `80/tcp` and `443/tcp` opened in the default zone of firewalld, if firewalld is installed. Nothing closes them at the uninstall. | no | yes |
| `/home/yuneta/.ssh/authorized_keys`, from `/etc/yuneta/authorized_keys`. | if present | if present |
| `/etc/yuneta/webserver` and `/etc/yuneta/webserver.pkgsave` removed. The packages up to 7.34.0 wrote them to name the web server, `nginx` or `openresty`. The install stops when the file says `openresty`. | yes | yes |
| `session required pam_limits.so` added to `/etc/pam.d/common-session` and `common-session-noninteractive`. | yes | no |
| `pam_limits.so` added to `/etc/pam.d/system-auth` and `password-auth`. | no | yes |
| `en_US.UTF-8` and `es_ES.UTF-8` enabled in `/etc/locale.gen`. | yes | no |
| `LANG=en_US.UTF-8` in `/etc/locale.conf`, if that file is empty. | no | yes |
| `enabled=0` in `/etc/default/apport`, if that file exists. | yes | no |
| `/var/crash` owned by `root:yuneta`, mode `0775`. | yes | yes |
| The kernel settings of `99-yuneta-core.conf`, applied at once with `sysctl`. | yes | yes |
| rsyslog enabled and started. | yes | yes |
| The units enabled: links in `/etc/systemd/system/`. | yes | yes |
| `/run/reboot-required`, a hint only. The install never reboots. | yes | yes |
| fail2ban, if it is installed: the jails of the web server on, and the service enabled and started (7.43.0+, see below). | yes | yes |
| SELinux local policy: a file-context rule `var_log_t` for `/yuneta/bin/nginx/logs`, when SELinux is enforcing and fail2ban is installed (7.43.0+). The uninstall removes it. | no | yes |
| SELinux local policy: a file-context rule `bin_t` for four files of `/yuneta` (see below), when SELinux is on. `%postun` removes the rules at a full uninstall. | no | yes |

`/yuneta` is outside the policy of SELinux, so SELinux labels its files
`default_t`, and systemd cannot start a `default_t` file (the unit fails
with `203/EXEC`). So the `%post` of the `.rpm` adds a local rule `bin_t`
(`semanage fcontext`) for each file of `/yuneta` that systemd starts, and
applies it (`restorecon`):

- `/yuneta/bin/yuneta-webserver`, started by `yuneta-webserver.service` up
  to 7.34.47. Since 7.34.48 the unit starts
  `/usr/libexec/yuneta/yuneta-webserver`, which the policy of SELinux labels
  `bin_t`. The rule stays for the file.
- `/yuneta/agent/yuneta_agent` and `/yuneta/agent/yuneta_agent22`, started
  by their units.
- `/yuneta/bin/restart-yuneta`, started by the certbot hook in a transient
  unit (after 7.31.29).

On an upgrade, the `%post` first asks `matchpathcon` for the label that
the policy gives these four files. If it is `bin_t` for all four, the
rules are in place, and the `%post` runs no `semanage` (each `semanage`
loads the whole policy). It runs `restorecon` in every case.

To see the rules and the labels on a node:

```bash
semanage fcontext -l -C | grep /yuneta
matchpathcon -n /yuneta/bin/yuneta-webserver /yuneta/agent/yuneta_agent \
    /yuneta/agent/yuneta_agent22 /yuneta/bin/restart-yuneta
ls -Z /yuneta/bin/yuneta-webserver /yuneta/agent/yuneta_agent \
    /yuneta/agent/yuneta_agent22 /yuneta/bin/restart-yuneta
ls -Z /usr/libexec/yuneta/
```

The `.deb` `preinst` moves a `/etc/logrotate.d/yuneta` that dpkg does not
own to `/etc/logrotate.d/yuneta.dpkg-bak`.

The groups of `yuneta` belong to the site. The install scripts add the
default list only when they make the user, at the first install. After that,
an upgrade adds no group. Up to 7.34.57 each upgrade added the default list
again, so a group that the administrator removed came back. A group that
came after the package, for example `docker`, got `yuneta` as a member too.
A member of `docker` can become root.

To add groups at an install or at an upgrade, give the list:

```bash
sudo YUNETA_GROUPS=dialout,docker apt install ./yuneta-agent-<version>.deb
sudo YUNETA_GROUPS=dialout,docker dnf install ./yuneta-agent-<version>.rpm
id yuneta    # the groups of yuneta
```

The `.rpm` packages up to 7.34.20 did not use the list. A bug put `yuneta`
in the group `root` in place of the groups of the list. The `%post` of the
packages after 7.34.20 takes `yuneta` out of `root` unless `YUNETA_GROUPS`
names `root`. A node that upgrades from one of those packages gets no group
of the default list. To add the groups that its yunos need, use
`YUNETA_GROUPS`. The `sudo` of `yuneta` does not change, because it comes
from `/etc/sudoers.d/90-yuneta`.

Two helpers in `/yuneta/bin` change the system. The packages do not run them. Two
others do, as root: an operator, and `install.sh` after each install (with
`--runtime-only`, only the first one):

- `install-certbot.sh` installs certbot from snap and makes the link
  `/usr/bin/certbot` to `/snap/bin/certbot`.
- `install-yuneta-dev-deps.sh` installs the developer packages of the distro,
  and installs the `yunetas` CLI with pipx into `/home/yuneta/.local/bin`
  (kconfiglib comes with it). On RHEL 9 and its clones no repo has pipx, so
  the script installs pipx too, with pip, into `/home/yuneta/.local`. When
  the CLI is installed already, the script reinstalls it at its last version
  (7.34.33+). It also removes a kconfiglib installed apart with pipx: the
  installation guide asked for one before the CLI carried it (CLI 1.3.0), and
  its scripts in `~/.local/bin` make every `pipx upgrade yunetas` warn.

(files-outside-yuneta-fail2ban)=
### fail2ban

The `.deb` and the `.rpm` run `/usr/libexec/yuneta/yuneta-fail2ban setup
--installing` when the install ends (7.43.0+). They run it again when fail2ban is
installed later. The `.deb` does this with a trigger of dpkg on
`/usr/bin/fail2ban-client` and `/usr/sbin/nft`, and the `.rpm` with a file
trigger on `/etc/fail2ban`. The program writes these files:

| File | What it does |
|---|---|
| `/etc/fail2ban/jail.d/zz-yuneta-nginx-enabled.conf` | Enables `yuneta-nginx-probe` and `nginx-botsearch`. After the first write, it belongs to the node. |
| `/etc/fail2ban/jail.d/zz-yuneta-nginx-escalation.conf` | The bans of `yuneta-nginx-probe` grow for an address that returns. |
| `/etc/fail2ban/fail2ban.d/yuneta-ban-history.conf` | fail2ban keeps 30 days of bans, for the file above. |
| `/etc/fail2ban/jail.d/zz-yuneta-cut-open-connections.conf` | Only where firewalld applies the bans (7.45.0+): each ban also cuts the connections that the address has open. After the first write, it belongs to the node. |
| `/etc/fail2ban/action.d/yuneta-cut-open-connections.conf` | The action of the file above (`ss -K`, then `conntrack -D`). It ends every connection of the address, of any port. The ones that no ban refuses open again. A newer package writes it again if it changed, unless the node made its own. |
| `/var/lib/yuneta/fail2ban/` | What the package put. It does not put the same thing a second time. |

On a node where `yuneta` is in the group `adm` and `/var/log/fail2ban.log` is
not `root:adm 0640`, it also changes the owner and the mode of that log. If
`/etc/logrotate.d/fail2ban`, a file of the package of fail2ban, has no line `create`, it
adds one there: `create 0640 root adm`. Then the next update of fail2ban can ask about that
file, or leave an `.rpmnew`.

An administrator can also run the program by hand. It then installs what is not
there (`fail2ban`, and `nftables`, or `iptables` and `conntrack`), and it puts `yuneta` in the
group `adm`:

```bash
sudo /usr/libexec/yuneta/yuneta-fail2ban setup
```

If a file of the node already names these jails, the program does not write the
first file. If the file `/etc/yuneta/no-fail2ban-setup` exists, it does nothing:

```bash
sudo mkdir -p /etc/yuneta
sudo touch /etc/yuneta/no-fail2ban-setup
```

The uninstall removes these files, but not one that the operator wrote, nor the
action if a file of the node names it. To see
the state of the jails:

```bash
sudo /usr/libexec/yuneta/yuneta-fail2ban check
```

(files-outside-yuneta-source-node)=
## A node that builds from source

A node that builds from source keeps the package of its setup, and does not
install the package of each release. Three scripts of `packages/` install by
hand, as root, the files that a newer package brings. Each one writes only
what differs, and `-n` tells what it changes without a change:

| Script | Files that it writes |
|---|---|
| `install-yuneta-node-uuid.sh` | `/usr/libexec/yuneta/yuneta-node-uuid`, and the drop-in `/etc/systemd/system/<unit>.service.d/yuneta-node-uuid.conf` of both agents. |
| `install-yuneta-agent-cert.sh` | `/usr/libexec/yuneta/yuneta-agent-cert`, and the drop-in `/etc/systemd/system/<unit>.service.d/zz-yuneta-agent-cert.conf` of both agents. |
| `install-yuneta-root-programs.sh` (7.34.52) | The system user `yuneta-web` (7.47.0). The other programs of root of the package: `/usr/libexec/yuneta/yuneta-webserver`, `node-certs`, `install-package`, `yuneta-node-label`, `yuneta-label-print` and `yuneta-fail2ban` (7.43.0) with its two scripts. It does not run `yuneta-fail2ban`. And the drop-in `/etc/systemd/system/yuneta-webserver.service.d/zz-yuneta-webserver.conf`, which makes the unit run and reload the first program, with `OOMPolicy=continue`. In 7.34.50 and 7.34.51 `install-yuneta-webserver.sh` and `install-yuneta-package-installer.sh` did this work. |

A script writes no drop-in when the unit of the package already does the
same. The build of the agent warns when one of these files is not the one of
the checkout.

(files-outside-yuneta-sudo)=
## What needs root at run time

The agents and the yunos run as the user `yuneta`. These features use
`sudo -n`. On a node where `yuneta` cannot use `sudo`, they fail, and the
rest of Yuneta works.

| Feature | Command | Without `sudo` |
|---|---|---|
| Certificate sync of the agent, every 15 minutes | `cert_sync_copy_cmd`: `/usr/bin/sudo -n /yuneta/store/certs/copy-certs.sh` | The copy fails and the agent logs a WARNING at each sync. The certbot hook runs as root and copies the certificates. To stop the sync, set `cert_sync_enabled` to `0` (with `write-attr` it takes effect at once). |
| `install-package` and `install-stored-package` of `yuneta_agent22`, and `yunetas install-stored-package` | `sudo -n /usr/libexec/yuneta/install-package start` | The node cannot install a package through the agent. Root must install it. |
| `install-package-status` of `yuneta_agent22` | `sudo -n /usr/libexec/yuneta/install-package journal <lines>` | The answer shows the error of `sudo` in place of the journal. |
| The certificate commands of the agent (7.34.48+) | `sudo -n /usr/libexec/yuneta/node-certs start`, `list`, `status`, `journal`, `set-email`, `set-credentials` | The node cannot make, renew or delete a certificate of certbot through the agent. `install-cert` needs no `sudo`. It logs an ERROR, because the agent cannot ask which names certbot has. The delete of a certificate that only the store has needs `force=1`, for the same reason. The answer first says if somebody uses it. |
| The changes of the configuration of the web server (7.34.48+) | `sudo -n /usr/libexec/yuneta/yuneta-webserver test-conf <path>` | The agent cannot test a change, so it changes nothing. |
| The reload of a web server of `yuneta-web` (7.47.0+): `reload-webserver`, a change of its configuration, and the certificate sync | `sudo -n /usr/libexec/yuneta/yuneta-webserver reload` | The web server continues with the old certificate or configuration, and the agent logs an ERROR. Root runs `systemctl reload yuneta-webserver`. |
| `upgrade-agent` of `yuneta_agent22` (source nodes only) | `sudo -n systemctl restart yuneta_agent.service` | The new binary is on disk, but the agent does not restart. |
| `restart-agent22` of `yuneta_agent` | `sudo -n systemctl restart --no-block yuneta_agent22.service` | `agent22` does not restart, and the command answers `restart-failed`. |
| `restart-agent` of `yuneta_agent22` | `sudo -n systemctl restart --no-block yuneta_agent.service` | The main agent does not restart, and the command answers `restart-failed`. |
| `restart-yuneta`, and the restart action of `logcenter` | `sudo -n systemctl restart yuneta_agent.service` | The script refuses and says so. |
| `ylabel`, the label of the box, run by hand | `sudo /usr/libexec/yuneta/yuneta-node-label --title <title> --print` | `sudo` asks for a password or refuses. Root runs `/usr/libexec/yuneta/yuneta-node-label --print`. |

The package gives `sudo` to `yuneta` with the file `/etc/sudoers.d/90-yuneta`
(`NOPASSWD: ALL`). The package also puts `yuneta` in the group `sudo` (or
`wheel`), but `yuneta` has no password, so the group alone does not give
`sudo`. The standard package keeps this design. A site that does not let
`yuneta` use `sudo` has two choices:

- The site removes `NOPASSWD: ALL` from `/etc/sudoers.d/90-yuneta`. The file
  is a configuration file of the package, so an upgrade keeps the change.
- ArtGins supplies a package made for that site.

On such a site, the features of the table above fail as the table says.

Such a site can give `sudo` for one feature only. For `install-package`,
`install-stored-package` and `install-package-status`, grant exactly the
program and its two subcommands:

```text
# /etc/sudoers.d/91-yuneta-install-package (edit it with visudo -f)
yuneta ALL=(root) NOPASSWD: /usr/libexec/yuneta/install-package start, /usr/libexec/yuneta/install-package journal *
```

The program checks every value that `yuneta` wrote, and it reads its own
data only from a directory of root. Do not grant `systemd-run`: its options
can run any command. This grant is still equivalent to root, because the
operator chooses the package, and the scripts of the package run as root.

(files-outside-yuneta-root-run)=
### Files of `/yuneta` that root runs

Removing `sudo` from `yuneta` does not make `yuneta` a privilege boundary
today. The user `yuneta` owns `/yuneta` (the install scripts give it all the
files, but the logs and the temporary files of the web server), and root runs
these files of `/yuneta`:

| File | Run as root by | When |
|---|---|---|
| The nginx under `/yuneta/bin/nginx/` | `/usr/libexec/yuneta/yuneta-webserver run`, from `yuneta-webserver.service`, only while the configuration of nginx needs root (7.34.48+). A vhost that reads `/etc/letsencrypt/live/` needs it. Up to 7.46.0 the certbot deploy hook also ran `nginx -s reload` as root. Up to 7.34.47 the unit ran `/yuneta/bin/yuneta-webserver`, and nginx always ran as root. | At each boot, and at each start of the unit. |
| `/yuneta/store/certs/copy-certs.sh` | The certbot deploy hook, and `sudo` from the agent's cert sync | After each renewal of a certificate, and every 15 minutes. |
| `/yuneta/bin/yuneta-webserver type` | `/etc/init.d/yuneta_agent status` | Each time root asks for the status. |
| `/yuneta/bin/yuneta-webserver quit` and `stop` | The `postinst` (`.deb`) and the `%post` (`.rpm`) | At each install and upgrade of the package. |

Root also works in two places of `yuneta` without running a file there:

- logrotate rotates `/yuneta/bin/nginx/logs/*.log` as root, with no `su`
  (`/etc/logrotate.d/yuneta`). The directory belongs to the user of the web
  server, `yuneta-web` or `yuneta`. The stanza has no `su` because a node can
  have one of three users there, and `postrotate` signals the master. Without
  `su`, logrotate skips a log whose directory a group other than root can
  write. Thus the directory stays setgid, but not writable by the group
  (7.34.7+). A new log has the owner, the group and the mode of the old one,
  so `webstats` reads it as a member of the group of the agents.
- A child that `setpriv` (or `su`) starts as `yuneta` keeps the
  controlling terminal of root when root runs the hook from a terminal.
  Where the kernel allows `TIOCSTI`, such a child can type into that
  terminal. The hook and `copy-certs.sh` start their children with
  `setsid`, so they have no terminal.

So `yuneta` can change a file that root runs later, and it gets the rights
of root. This breaks rule 5 below. The same is true for each member of the
group `yuneta`. The install scripts make every directory of `/yuneta` that
the group can enter writable by the group (7.34.6+), and `/yuneta/bin` is
one of them. To find these places on a node, run:

```bash
systemctl cat yuneta-webserver.service | grep -E '^(User|ExecStart)='
grep -n '/yuneta/' /etc/letsencrypt/renewal-hooks/deploy/reload-certs \
    /etc/init.d/yuneta_agent /etc/logrotate.d/yuneta
# The install scripts of the package
grep -n '/yuneta/bin/' /var/lib/dpkg/info/yuneta-agent.postinst   # Debian
rpm -q --scripts yuneta-agent | grep -n '/yuneta/bin/'             # RHEL
```

These files no longer run as root (after 7.31.29):

- `/yuneta/bin/check-certs-validity.sh`. `copy-certs.sh` runs it as
  `yuneta`.
- `/yuneta/bin/restart-yuneta` and `/yuneta/bin/ycommand`. The certbot
  hook runs them as `yuneta`: `ycommand` with `setpriv --reset-env`, in a
  session of its own (`setsid`), and `restart-yuneta` in a transient unit
  of its own (`systemd-run --uid=yuneta`), so that it outlives the unit
  of certbot.

`copy-certs.sh` opens the keys of `/etc/letsencrypt/live/` as root, and
`yuneta` compares them with its copies and writes only the files that
changed, in `/yuneta/store/certs/`. No key is written anywhere else. The
script checks the names of `certs.list` and the paths of the keys, and it
refuses a symbolic link in place of a destination directory.

The full fix is a task for a package without `sudo`, and it is designed:

- `copy-certs` becomes a program of the package, owned by root, in
  `/usr/libexec/yuneta/`, like `install-package`. It reads `certs.list`
  as data.
- No web server runs as root: each `ssl_certificate` line of a vhost reads
  `/yuneta/store/certs/`, not `/etc/letsencrypt/live/`, which only root can
  read. The web server then runs as `yuneta-web` (7.47.0+, see below).
- The SysV status, the install scripts and logrotate stop running or
  working as root in `/yuneta`.

(files-outside-yuneta-webserver-user)=
### The user of the web server (7.47.0+)

nginx runs as `yuneta-web`, a system user that only the web server uses. To
see the user of a node, and the reason when it is another one:

```bash
sudo /usr/libexec/yuneta/yuneta-webserver test     # "yuneta-web", or "yuneta", "root", "none" or "unknown" with a reason
ycommand -c 'webserver-status'                       # runs_as: the user of the server that runs now
journalctl -u yuneta-webserver -n 5 --no-pager
```

The web server is the part of a node that the Internet can reach. Up to
7.46.0 it ran as `yuneta` at best. That user has `sudo`, and it owns the
agents, the stores and the keys. Somebody who takes a process of nginx gets
the rights of its user. With `yuneta-web`, those rights are:

| `yuneta-web` can | `yuneta-web` cannot |
|---|---|
| Write its logs and its temporary files. | Write any other file of `/yuneta`. |
| Read the keys that the configuration of nginx names. | Read or list the other keys of the store. |
| Read what every user of the node can read: the SPAs, the configuration of nginx. | Read a file that is closed to the other users. |
| Open the ports 80 and 443 (`CAP_NET_BIND_SERVICE`). | Use `sudo` or any other way to become another user (`no_new_privs`). |

Do not run the nginx of `/yuneta` as root, by hand or in a script: neither
`sudo nginx -t` nor `sudo nginx -s reload`. Root then opens the logs and the
pid file in a directory of `yuneta-web`, and a link there can name any file of
the node. Use `yuneta-webserver test` and `yuneta-webserver reload`.

It can write any line in its logs. `webstats` counts those lines, and
fail2ban bans the addresses that they name. So put the addresses that a node
must not lose, for example the one of its control center, in `ignoreip` of
fail2ban.

#### To move a node to `yuneta-web`

An install or an upgrade of the package makes the user and restarts the web
server. On a node that builds from source, run
[`install-yuneta-root-programs.sh`](#installation-source-node-root-programs).
Then run `yuneta-webserver test`. If the answer is not `yuneta-web`, the
reason names one path:

| The reason | What to do |
|---|---|
| `yuneta-web cannot write in <path>, and yuneta can` | `<path>` is a cache or a directory of temporary files that the configuration puts in another place. Put it inside `/yuneta/bin/nginx/proxy_temp/`, which the program gives to `yuneta-web`. |
| `proxy_store writes in the directories of the sites` | `yuneta-web` does not write in a site. Use `proxy_cache`, or write in `proxy_store` a path inside `/yuneta/bin/nginx/proxy_temp/`. |
| `yuneta-web cannot read or use <path>, and yuneta can` | Open that path to the other users: `chmod -R o+rX <path>`. Each directory above it needs `o+x`. Then run `test` again, because it names one path each time. |
| `the path of the key <path> has a variable` | Write the path of the key in each vhost, with no variable. nginx opens such a key at each connection, so the program cannot know which key to open to `yuneta-web`. |
| `<file> runs as root a nginx that can be the one of /yuneta` | `<file>` is a hook of certbot, or a job of cron or of logrotate. Up to 7.46.0 the hook of the package ran `nginx -s reload`, and a package does not replace a hook that somebody changed. Use `/usr/libexec/yuneta/yuneta-webserver reload` in that file, or install the hook of the release (`reload-certs`). The program looks for `sbin/nginx` in the file, so a nginx of another place counts too. |
| `<path> is not a plain file with one name`, in `/yuneta/bin/nginx/logs/` | Move that link out of the directory. To keep the logs in another disk, see [below](#files-outside-yuneta-webserver-logs). |
| `<path> is a symbolic link: root gives no directory through a link` | `<path>` is `logs/` or a directory of temporary files. Put a directory in its place, and mount the other disk on it ([below](#files-outside-yuneta-webserver-logs)). |
| `another file system is mounted in <path>` | `<path>` is a directory inside `logs/` or inside a directory of temporary files. The program does not enter another file system. Mount the disk on the whole `logs/` ([below](#files-outside-yuneta-webserver-logs)). |
| `there is no user yuneta-web` | Run `sudo /usr/libexec/yuneta/yuneta-webserver add-user`, and restart the web server. |
| `yuneta-web is another name of a user` | The number of `yuneta-web` in `/etc/passwd` is also the number of another user. Give `yuneta-web` a number that only it has (`usermod -u`), and restart the web server. |
| `no setpriv` | Install the package `util-linux`. Without `setpriv`, nginx runs as root. |
| `<path> is a fifo` | Something made a fifo in `logs/`. nginx waits in it and does not start. Restart the web server, because the start removes it. |
| `nginx -t did not end in 60 s as <user>` | nginx waits for something, usually a name that no DNS server answers. Correct the name in the configuration. |
| `a signal killed nginx -t as <user>` | Look at the journal of the system. The kernel kills a program when the memory is full. |
| `the configuration names a log of /yuneta/bin/nginx/logs by its whole path` | This is not a defect. `test` cannot say more while the server runs as another user. Restart the web server, and run `test` again. |
| `cannot load certificate key "<path>"`, in a directory that is not `/yuneta/store/certs/private/` | Put the certificate in the store, and read it from there (see below). |
| `root: … "/etc/letsencrypt/live/<name>/…"` | Read the copy of the store. |
| `none: <an error of nginx that is not a permission>` | nginx does not start, because the configuration has an error, the disk is full or a port is in use. Root does not cure that. Correct what the line says. |
| `none: <path> goes through a directory that yuneta-web can change` | nginx does not start. Give that directory to `yuneta`, with no write permission for `yuneta-web` (see [below](#files-outside-yuneta-webserver-logs)). |
| `unknown: … names <path> by its whole path` | This is not a defect. The server runs as `yuneta-web` now, so the program does not open that log as another user. Restart the web server, and the journal says the user. |

A vhost reads its certificate from the store in this way:

```nginx
ssl_certificate     /yuneta/store/certs/app.example.com.crt;        # the fullchain
ssl_certificate_key /yuneta/store/certs/private/app.example.com.key;
```

`copy-certs.sh` keeps the copies current (see
[cert management](#cert_management)). The store has a copy of a certificate
only when its name is in `/yuneta/store/certs/certs.list`, or when that file
is not there. Then restart the web server, because a reload does not change
its user:

```bash
sudo systemctl restart yuneta-webserver
```

(files-outside-yuneta-webserver-logs)=
#### The logs in another disk

Keep the logs in `/yuneta/bin/nginx/logs/`, and mount the directory of the other
disk on it. A mount is not a link, so the program gives it to `yuneta-web`:

```bash
sudo systemctl stop yuneta-webserver
sudo rm /yuneta/bin/nginx/logs                                # only when it is a link
sudo install -d -o yuneta -g yuneta /yuneta/bin/nginx/logs /data/nginx-logs
echo '/data/nginx-logs /yuneta/bin/nginx/logs none bind 0 0' | sudo tee -a /etc/fstab
sudo mount /yuneta/bin/nginx/logs
sudo systemctl start yuneta-webserver
```

Do not give another directory to `yuneta-web`, for a log or for a cache, and
do not let its group write there. The program does not clean it, so no user with
more rights can write there. If nginx then cannot run as `yuneta-web`, it does not
start, and the answer of `test` is `none: <reason>`. A `reload` of a server that
runs as another user fails for the same reason.

There is one exception. If nginx runs as root with `user yuneta-web;`, nginx
itself gives each cache to that user. The program accepts it when `yuneta-web`
cannot write in the directories above the cache. Else that user can put a link
in place of the cache, and nginx gives it the directory of the link. For the same
reason, `reload` fails for such a server when its cache is inside `proxy_temp/`.
Restart it instead, because a start cleans that directory first.

A log can be in a directory inside `logs/`, for example
`access_log logs/app/access.log;`. The program gives those directories too.

#### How the program decides

`yuneta-webserver.service` runs `/usr/libexec/yuneta/yuneta-webserver run`,
a program of root. First it stops with `SIGKILL` every process of `yuneta-web`,
and nginx does not start while one of them lives. So do not use that user for
another program. It does not stop a process of a container that has the same
number. On a node with no systemd, a process of the web server can hide behind
such a container, so nginx then runs as `yuneta-web` or it does not start. The
journal says `while a container has processes with the number of yuneta-web`.
If the journal says `cannot stop the processes of yuneta-web`, stop them
by hand, or restart the machine. Then it tries three users, in this order:

1. `yuneta-web`. The program gives it the logs and the temporary files of
   nginx, and opens the keys that the configuration names. Then it runs
   `nginx -t -q` as that user. The test passes also when nginx cannot read
   the files that a vhost serves. Thus the program looks at them too: each
   `root`, `alias`, `auth_basic_user_file` and unix socket that `yuneta` can
   use and `yuneta-web` cannot is a reason to continue with the next user. So
   is each other reason of the table above. The program looks at the files for
   60 seconds at most, and `nginx -t` has 60 seconds too.
2. The user of the agents, the owner of `/yuneta/agent`: `yuneta` on a node.
   nginx ran as this user from 7.34.48 to 7.46.0. The program gives the logs
   and the temporary files to this user. The journal has the reason of
   step 1.
3. Root, when the test also fails as the user of the agents, and nginx says
   that it has no permission for something. The journal has the first error
   line of nginx. The program removes the empty directories inside the
   directories of temporary files, because the workers of a nginx of root
   cannot enter them. nginx makes them again.

So a configuration that worked before continues to work, with the user that
it can have. There are two exceptions, and the answer is then `none`:

- The test fails for a cause that is not a permission: an error of the
  configuration, a full disk, a port that is in use. Root does not cure it.
  Also, `yuneta-web` can cause it: it can fill the disk. So nginx does not
  start, and the journal has the line of nginx.
- nginx writes in a directory of `yuneta-web` that the program does not clean
  (see above).

A test that does not end in 60 seconds is not one of them. nginx then runs as
the user of the agents. nginx ignores its `user` directive when it is not
root, and warns about it.

The program gives these files to the user of nginx, and no other ones:

- `/yuneta/bin/nginx/logs/`, with its directories and its regular files. The
  group is always the group of the agents, so `webstats` and the agent read the
  logs.
- The directories of temporary files in `/yuneta/bin/nginx/`, with their
  content: `client_body_temp`, `proxy_temp`, `fastcgi_temp`, `uwsgi_temp`
  and `scgi_temp`. When nginx cannot enter them, a request with a large body
  fails with the error 500, although `nginx -t` passes.

It never follows a symbolic link, and it skips a file with more than one
name: a hard link can be a file of root in another directory.

Somebody who takes a process of nginx owns these directories, so the program
does not trust what it finds there. Before each start it takes them back from
`yuneta-web`, and removes what nginx never makes: a symbolic link, a fifo, a
socket, or a file with more than one name. If `yuneta-web` owns the directory,
the program removes the link of another user too, because `yuneta-web` can give
it the name of a log. It removes only the link, not the file that the link names.
It removes no directory. A directory with the name of a log stops the start of
nginx, so the program renames it to `<name>.not-a-log.<8 characters>`. So only
what `yuneta-web` cannot write decides that nginx runs as `yuneta` or as root: the
configuration, and the files of root that run nginx. If the journal has one of
these lines, and nobody of the node made these files, somebody took the web server
of the node:

```bash
journalctl -u yuneta-webserver | grep ATTENTION      # each line names five files, and says how many more there are
# ATTENTION: removed from /yuneta/bin/nginx/logs what nginx never makes. If nobody of this node put it there, ...
# ATTENTION: renamed in /yuneta/bin/nginx/logs what had the name of a log and was not one. If nobody of this node ...
```

While the server runs, `test`, `test-conf` and `reload` do not wait for a fifo in
`logs/`. They fail and name it. Restart the web server, and the start removes it.
A process of `yuneta-web` can stop or kill the commands that these three run as
that user. So each of those commands has a time limit that root keeps. A command
that gives no answer counts as a failure. The process cannot read such a command
or take control of it (`ptrace`), because the command has a capability that nginx
does not have, `CAP_AUDIT_WRITE`.

#### The keys that the web server reads

The program opens a key of `/yuneta/store/certs/private/` only when an
`ssl_certificate_key` of the configuration names it, or a directive of the same
kind, for example `proxy_ssl_certificate_key`. It does this work at each
start, reload and test. When you put a key there by hand, give it the mode
`0600`: until the next start or reload, the web server can read a file that is
open to every user.

| Path | Owner | Mode |
|---|---|---|
| `private/` | `yuneta:yuneta-web` | `0710`: the web server can enter it, but it cannot list it |
| A key that a vhost names | `yuneta:yuneta-web` | `0640` |
| Any other file of `private/` | `yuneta` | closed to the web server and to the other users |

A key that no vhost names any more closes at the next reload.
`copy-certs.sh` keeps the group and the mode of an open key when it renews
the certificate. If the program cannot close a file of `private/`, it says
which one, and closes the directory to the web server. To see the result:

```bash
ls -la /yuneta/store/certs/private/
# drwx--x---  yuneta yuneta-web  .
# -rw-r-----  yuneta yuneta-web  app.example.com.key      # a vhost names it
# -rw-------  yuneta yuneta      mqtt.example.com.key     # only a yuno uses it
```

#### Reload and test

| Command | What it does |
|---|---|
| `yuneta-webserver reload` (7.47.0+) | Opens the keys that the configuration names, tests the configuration, and sends `SIGHUP` to the master. Exit 0: reloaded. Exit 1: not reloaded, with the reason, and the server continues as it was. Exit 3: the web server does not run. |
| `yuneta-webserver test-conf <path of a nginx.conf>` | Runs `nginx -t` of that configuration, and gives the output and the exit code of nginx. The test runs as `yuneta-web` when that user owns `logs/`, which means that the last start was as `yuneta-web`. Else it runs as the user of the agents, also when the server runs as root. |
| `yuneta-webserver add-user` (7.47.0+) | Makes the user `yuneta-web` when it is not there. The install runs it. If the user was there, it warns when it has other groups, a shell, or members in its group. |

`systemctl reload yuneta-webserver`, the certbot hook and the agent use
`reload`. Use it too, and not `nginx -s reload`. A new vhost can name a key
that is still closed, and then nginx does not take the new configuration.

The older program `/yuneta/bin/yuneta-webserver` stays in the package. Its
`run` runs the new program. When `logs/` is of `yuneta-web`, its `stop` and `quit`
do not stop the server. They say what to use, and their exit code is 1:

```bash
sudo systemctl stop yuneta-webserver
sudo pkill -QUIT -o -x -u yuneta-web nginx      # only on a node with no systemd: the oldest nginx is the master
```

The agent cannot send a signal to a process of `yuneta-web`, so it runs
`reload` with `sudo -n`. It asks systemd which process is the master, because
`yuneta-web` can write the pid file. It tests a change of the configuration with
`test-conf` (`write-webserver-conf`). That test opens the keys of the new
configuration, and closes them again. The reload opens them when the change is
written. The test reads only what the user of the web server can read.

(files-outside-yuneta-runtime)=
## Files that the software uses at run time

The yunos are static binaries. Static glibc has no NSS and no system
resolver, so Yuneta reads these files itself:

- `/etc/passwd` and `/etc/group`, for users and groups.
- `/etc/resolv.conf` and `/etc/hosts`, for the DNS resolver.

The yunos also read these files. They do not write them:

- `/etc/hostname`, and `/etc/os-release` (or `/usr/lib/os-release`).
- `/usr/share/zoneinfo`, for time zones.
- The CA bundle of the system, for TLS. Yuneta tries
  `/etc/ssl/certs/ca-certificates.crt`, `/etc/pki/tls/certs/ca-bundle.crt`,
  `/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem`,
  `/etc/ssl/ca-bundle.pem` and `/etc/ssl/cert.pem`.
- `/var/lib/yuneta/last-deploy-hook-run`, read by the agent. The certbot hook
  writes it.
- `/var/log/fail2ban.log`, read by `webstats`. The attribute
  `fail2ban_log_path` changes the path, and an empty value turns it off.
- `/usr/bin/rsync`, run by `archive_sender`.

These files are written at run time:

- `/var/crash/core.<binary>`: the core dump of a yuno that crashes.
- `/var/log/yuneta/deploy-hook.log` and `copy-certs.log`: written by the
  certbot hook, as root. `copy-certs.sh` also appends a line to
  `copy-certs.log` when `logger` fails, as root.
- `/run/yuneta-copy-certs/lock`: the lock of `copy-certs.sh` (empty), in
  a directory that root makes with mode `0700`. The certbot hook and the
  agent's cert sync never run the script at the same time. No other user
  can open the lock, so no other user can hold it. The system clears
  `/run` at each boot. To see it:

  ```bash
  ls -ld /run/yuneta-copy-certs     # drwx------ root root
  ```
- `/var/lib/yuneta/install-package/`: written by
  `/usr/libexec/yuneta/install-package`, as root. It holds the URL (or the
  name of the package of the store) and the sha256 of the last install, its
  `result`, and the download (or the copy from the store) while the install
  runs. Root owns the directory, mode `0755`, so `yuneta` can read
  `result` but cannot change a file there.

(files-outside-yuneta-rules)=
## Rules for a change

These rules keep the list short and keep this page correct:

1. Put a new file in `/yuneta` when you can. A file outside `/yuneta` needs a
   reason that `/yuneta` cannot meet, for example a path that the system
   reads (`/etc/sysctl.d`) or a script that root runs.
2. If you add, remove or move a file outside `/yuneta`, update this page in
   the same commit. Do the same for a system change in an install script.
3. Mark every file that the package puts in `/etc`: list it in
   `DEBIAN/conffiles` (`packages/deb/make-yuneta-agent-deb.sh`) and mark it
   `%config(noreplace)` (`packages/rpm/make-yuneta-agent-rpm.sh`).
4. Do not add a feature that needs `sudo` when a feature without root can do
   the work. If a feature needs `sudo`, add it to the
   [table of root features](#files-outside-yuneta-sudo), with what happens
   without `sudo`.
5. Do not let `yuneta` write a file that root runs.
