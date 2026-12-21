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
5. `webserver_master()` gives `pid` 0 with no pid file, and for a pid that
   is not an nginx process.

## Run

```bash
ctest -R test_c_agent_webserver --output-on-failure --test-dir build
# Check real configurations (nothing is tested):
build/tests/c/c_agent_webserver/test_c_agent_webserver /yuneta/bin/nginx/conf/nginx.conf
```
