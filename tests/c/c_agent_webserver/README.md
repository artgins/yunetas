# c_agent_webserver test

Tests how the agent reads the web server of the node, on the agent's own
source (`yunos/c/yuno_agent/src/webserver.c`, compiled into the test). The
agent uses it for `webserver-status`, `list-webserver-confs` and the
`webserver` user of `info-certs` (7.34.48+).

## What it pins

1. `nginx_conf_directives()` reads a vhost with quoted args, comments, a
   regex location, `alias` and `${var}`. A quoted arg keeps its `;` and its
   inner quotes. Each directive has its line and its context. Seven texts
   that are not well formed give `NULL`, with the reason and the line.
2. `nginx_conf_summary()` lists the server names once each, the first arg
   of each `listen`, the certificate, the key, the trusted certificate and
   the roots.
3. `webserver_confs()` gives `nginx.conf` first and then `conf.d/*.conf`
   sorted. It skips other files and hidden files, gives the `pid` and the
   `sha256`, says why a file is not well formed, and does not read a link.
4. `webserver_cert_paths()` gives each path once, and for a path of
   `/etc/letsencrypt/live/<name>/` it adds `<store>/<name>.crt`.
5. `webserver_master()` gives `pid` 0 with no pid file, for a pid that
   is not an nginx process, and for a fifo, which it does not wait for.
   `webserver_master_of_pid()` finds a process with the name `nginx`, and
   gives `pid` 0 when it ends. `webserver_pid_file_is_trusted()` believes a
   pid file, but not in a directory of `yuneta-web` (looked at only when the
   test runs as root and that user exists). `webserver_master_is_managed()`
   takes a master of `yuneta-web` or of the user of the agent, and never one
   of root or of another user.
6. `gui_fqdn_ok()` takes a host name of `[a-z0-9.-]` of 200 bytes at most,
   and refuses ten others. `webserver_conf_name_ok()` takes `nginx.conf` and
   `conf.d/<[A-Za-z0-9._-]>.conf`, and refuses nine other names (a dot
   first, `..`, a subdirectory, a blank, another suffix, an absolute path).
7. `webserver_backup_name()`, `webserver_backups()` (newest first, of one
   file or of all, not the other files) and `webserver_prune_backups()`.
8. `write_file_atomically()` writes over a file in one step, with mode
   0644, and says why it fails.
9. `gui_entry_kind()` names the directory of a SPA, its previous
   versions, an unpack or a delete that did not end, and an upload in
   progress. A previous version of the SPA `a.com.prev-x` is not one of
   `a.com`.
10. `webserver_confs_serving()` gives the root and the alias of the vhost
    that serves the directory of a SPA, and the files not read. A root with
    a variable counts when it can lead to the directory, a relative one is
    taken from the directory of nginx, and the directory above does not
    count.

## Run

```bash
ctest -R test_c_agent_webserver --output-on-failure --test-dir build
# Check real configurations (nothing is tested):
build/tests/c/c_agent_webserver/test_c_agent_webserver /yuneta/bin/nginx/conf/nginx.conf
```
