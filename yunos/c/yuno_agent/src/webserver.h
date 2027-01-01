/****************************************************************************
 *          webserver.h
 *
 *          The web server of the node (nginx), as the agent sees it: the
 *          directives of its configuration files, a summary of each file,
 *          and its master process read from /proc. For the commands
 *          webserver-status and list-webserver-confs, and for the users
 *          that info-certs names. Nothing here runs as root or changes a
 *          file.
 *
 *          Copyright (c) 2026-2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <sys/types.h>
#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Prototypes
 ***************************************************************/
/*
 *  The directives of a text in the syntax of nginx, in order, a list of
 *  {"name", "args": [...], "line", "context": [...]}: `context` names the
 *  blocks that hold the directive ("http", "server", "location"), outer
 *  first. A block directive (`server {`) is listed too, with its args.
 *  Words, quoted strings ('...' and "...", with \\ escapes), comments
 *  (# to the end of the line), `;`, `{` and `}` are read as nginx reads
 *  them. A variable `${name}` stays in its word.
 *
 *  NULL when the text is not well formed (a quote or a block not closed, a
 *  `}` with no block, a directive with no `;` at the end), with the reason
 *  and the line in `why`. Nothing is logged: the text is the operator's.
 */
PUBLIC json_t *nginx_conf_directives(const char *text, char *why, size_t why_size);

/*
 *  A summary of the directives of one file: lists of the args of the
 *  directives that an operator looks for, each value once, in order:
 *      server_names    server_name
 *      listens         the first arg of listen
 *      ssl_certificates, ssl_certificate_keys, ssl_trusted_certificates
 *                      ssl_certificate, ssl_certificate_key, and
 *                      ssl_trusted_certificate with ssl_client_certificate
 *      roots           root and alias
 *      includes        include
 *      pid             the arg of pid, or ""
 */
PUBLIC json_t *nginx_conf_summary(json_t *jn_directives);

/*
 *  The configuration files of the web server whose configuration directory
 *  is `conf_dir`: `nginx.conf` and each `conf.d/<name>.conf`, sorted by name.
 *  A row: {"name" (relative to conf_dir), "path", "size", "mtime",
 *  "sha256", the keys of nginx_conf_summary(), "error"}. A file that is not
 *  read, or not well formed, has its reason in `error`.
 *
 *  NULL when `conf_dir` cannot be read, with the reason in `why`.
 */
PUBLIC json_t *webserver_confs(
    hgobj gobj,
    const char *conf_dir,
    char *why,
    size_t why_size
);

/*
 *  The paths of certificates that the rows of webserver_confs() name
 *  (ssl_certificate, ssl_certificate_key, ssl_trusted_certificate), a list
 *  of strings, for add_cert_users(). A path of `/etc/letsencrypt/live/<name>/`
 *  brings also `<store_dir>/<name>.crt`: the copy of that certificate in
 *  the store, renewed with it. A relative path is taken from `conf_dir`.
 */
PUBLIC json_t *webserver_cert_paths(
    json_t *jn_confs,       // not owned
    const char *conf_dir,
    const char *store_dir
);

/*
 *  The master process of the web server, from its pid file: {"pid",
 *  "uid", "user", "started" (unix time), "workers"}. "pid" is 0 when the
 *  pid file is not there, does not hold a pid, or its process is gone or is
 *  not nginx: then the web server does not run. Also when the pid file
 *  cannot be believed (webserver_pid_file_is_trusted()) and the process is
 *  not of WEBSERVER_USER: another nginx of the node is not this web server.
 */
PUBLIC json_t *webserver_master(const char *pid_file);

/*
 *  The same, by its pid: "pid" is 0 when no process has it, or when it is
 *  not nginx
 */
PUBLIC json_t *webserver_master_of_pid(pid_t pid);

/*
 *  Can the pid file be believed? FALSE when its directory is of
 *  WEBSERVER_USER: whoever took a process of nginx can empty the file, or
 *  write another pid there. Then the pid is asked to systemd.
 */
PUBLIC BOOL webserver_pid_file_is_trusted(const char *pid_file);

/*
 *  Does the agent, of uid `agent_uid`, manage the web server whose master
 *  is `jn_master` (the answer of webserver_master())? TRUE when it runs as
 *  WEBSERVER_USER, the user that the package makes for it, or as the user
 *  of the agent. Never when it runs as root, or as somebody else: who
 *  writes the configuration of a nginx of root is root. FALSE when it does
 *  not run.
 */
#define WEBSERVER_USER  "yuneta-web"
PUBLIC BOOL webserver_master_is_managed(
    json_t *jn_master,      // not owned
    uid_t agent_uid
);

/*
 *  Is `name` a configuration file that the agent writes: `nginx.conf`, or
 *  `conf.d/<name>.conf` with a name of [A-Za-z0-9._-] that does not start
 *  with a dot? FALSE with the reason in `why`.
 */
PUBLIC BOOL webserver_conf_name_ok(const char *name, char *why, size_t why_size);

/*
 *  The name of the backup of the file `name` made at `stamp` (a UTC time,
 *  `YYYYmmddTHHMMSS.mmmZ`): the `/` of `name` written as `+`, then `@` and
 *  the stamp. `conf.d/app.conf` at 20261221T101500.123Z is
 *  `conf.d+app.conf@20261221T101500.123Z`. The names sort as the times.
 */
PUBLIC void webserver_backup_name(const char *name, const char *stamp, char *bf, size_t bfsize);

/*
 *  The backups of `backups_dir`, newest first, of the file `name` or of
 *  every file (`name` NULL or empty): {"name", "backup", "path", "stamp",
 *  "size", "mtime"}. Other files of the directory are not listed. An empty
 *  list when the directory is not there.
 */
PUBLIC json_t *webserver_backups(const char *backups_dir, const char *name);

/*
 *  Remove the oldest backups of `name` past the `keep` newest. Returns how
 *  many it removed.
 */
PUBLIC int webserver_prune_backups(const char *backups_dir, const char *name, int keep);

/*
 *  Write `len` bytes to `path` in one step: a temporary file in the same
 *  directory, written, synced and renamed over `path` (mode 0644). The
 *  directory must exist. -1 with the reason in `why`, and no file changed.
 */
PUBLIC int write_file_atomically(
    const char *path,
    const char *content,
    size_t len,
    char *why,
    size_t why_size
);

/*
 *  Is `fqdn` the name of a directory of a SPA (/yuneta/gui/<fqdn>): a host
 *  name of [a-z0-9.-], 200 bytes at most (so the names made from it fit
 *  in NAME_MAX), no dot or dash first, no dot last, no '..'?
 *  FALSE with the reason in `why`.
 */
PUBLIC BOOL gui_fqdn_ok(const char *fqdn, char *why, size_t why_size);

/*
 *  What the name `entry` of the directory of the SPAs is for the SPA
 *  `fqdn`:
 *      "live"      <fqdn>, the version that the web server serves
 *      "previous"  .<fqdn>.prev-<stamp>, a version that rollback-gui puts back
 *      "new"       .<fqdn>.new-<stamp>, an unpack that did not end
 *      "deleting"  .<fqdn>.deleting-<stamp>, a delete that did not end
 *      "upload"    .upload-<fqdn>.tar.gz, an upload in progress
 *  NULL for a name of another SPA, or of nothing. <stamp> is the one of the
 *  agent, `YYYYmmddTHHMMSS.mmmZ`, so `.a.com.prev-x.prev-<stamp>` (a version
 *  of the SPA `a.com.prev-x`) is not a version of `a.com`.
 */
PUBLIC const char *gui_entry_kind(const char *entry, const char *fqdn);

/*
 *  The vhosts that serve the directory `dir` (of a SPA, <gui_dir>/<fqdn>):
 *  from the rows of webserver_confs(), a list of {"name", "root"}, one for
 *  each `root` or `alias` that is `dir` or a directory in it. A relative one
 *  is taken from `prefix_dir`, the directory of nginx, as nginx does. One
 *  with a variable counts when its text before the variable can lead to
 *  `dir` (`/yuneta/gui/$host`). A directory above `dir` does not count. The
 *  names of the rows that were not read (an `error`), or with a root too long,
 *  go to `jn_unread` (if not NULL): what they serve is not known.
 */
PUBLIC json_t *webserver_confs_serving(
    json_t *jn_confs,
    const char *prefix_dir,
    const char *dir,
    json_t *jn_unread
);

#ifdef __cplusplus
}
#endif
