/****************************************************************************
 *          MAIN.C
 *
 *          Main of test_c_agent_webserver
 *          Tests how the agent reads the web server of the node
 *          (webserver.c): the directives of a configuration of nginx, the
 *          summary of a file, the files of a configuration directory, the
 *          paths of certificates they name, and the master process.
 *
 *          With arguments, it reads each file given and says its summary
 *          or its error, and tests nothing: a check of real configurations.
 *
 *          Copyright (c) 2026-2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#define APP "test_c_agent_webserver"

#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/prctl.h>
#include <sys/wait.h>

#include <yunetas.h>
#include "file_content.h"
#include "webserver.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define TMP_DIR     "/tmp/test_c_agent_webserver"
#define CONF_DIR    TMP_DIR "/conf"
#define STORE_DIR   "/yuneta/store/certs"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;

PRIVATE const char *vhost_text = "\
# a vhost of a SPA, as the projects write them\n\
server {\n\
    listen 80;\n\
    server_name app.example.com www.example.com;   # two names\n\
    return 301 https://$host$request_uri;\n\
}\n\
server {\n\
    listen 443 ssl;\n\
    http2 on;\n\
    server_name app.example.com;\n\
    ssl_certificate     \"/etc/letsencrypt/live/app.example.com/fullchain.pem\";\n\
    ssl_certificate_key \"/etc/letsencrypt/live/app.example.com/privkey.pem\";\n\
    ssl_trusted_certificate /yuneta/store/certs/app.example.com.chain;\n\
    root        /yuneta/gui/app.example.com;\n\
    add_header Content-Security-Policy \"default-src 'self'; img-src 'self' data:\";\n\
    location / {\n\
        try_files $uri $uri/ /index.html;\n\
    }\n\
    location ~* \"\\.(js|css)$\" {\n\
        expires 1y;\n\
        add_header Cache-Control 'public, max-age=31536000';\n\
    }\n\
    location /images/ {\n\
        alias /yuneta/gui/app.example.com/img/;\n\
    }\n\
    location /api/ {\n\
        proxy_pass http://127.0.0.1:1801;\n\
        proxy_set_header X-Real-IP ${remote_addr};\n\
    }\n\
}\n\
";

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void ok_or_fail(int cond, const char *name)
{
    if(cond) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        global_result += -1;
    }
}

PRIVATE BOOL list_is(json_t *jn_list, const char *expected[])
{
    size_t n = 0;
    while(expected[n]) {
        n++;
    }
    if(json_array_size(jn_list) != n) {
        return FALSE;
    }
    for(size_t i = 0; i < n; i++) {
        const char *s = json_string_value(json_array_get(jn_list, i));
        if(!s || strcmp(s, expected[i]) != 0) {
            return FALSE;
        }
    }
    return TRUE;
}

PRIVATE int write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if(!f) {
        return -1;
    }
    fputs(text, f);
    fclose(f);
    return 0;
}

/***************************************************************************
 *  1-2: the directives of a text, and its summary
 ***************************************************************************/
PRIVATE void test_directives(void)
{
    char why[256] = "";
    json_t *jn = nginx_conf_directives(vhost_text, why, sizeof(why));
    ok_or_fail(jn != NULL, "1 a vhost with quotes, comments, regex and ${var} is read");

    json_t *found = NULL;
    size_t idx;
    json_t *d;
    json_array_foreach(jn, idx, d) {
        if(strcmp(json_string_value(json_object_get(d, "name")), "add_header") == 0) {
            found = d;
            break;
        }
    }
    const char *csp[] = {"Content-Security-Policy", "default-src 'self'; img-src 'self' data:", 0};
    ok_or_fail(found && list_is(json_object_get(found, "args"), csp),
        "1 a quoted arg keeps its ';' and its inner quotes, and has no outer quotes");
    const char *ctx[] = {"server", 0};
    ok_or_fail(found && list_is(json_object_get(found, "context"), ctx) &&
        json_integer_value(json_object_get(found, "line")) == 15,
        "1 its context is [server] and its line is 15");

    found = NULL;
    json_array_foreach(jn, idx, d) {
        if(strcmp(json_string_value(json_object_get(d, "name")), "proxy_set_header") == 0) {
            found = d;
        }
    }
    const char *var[] = {"X-Real-IP", "${remote_addr}", 0};
    const char *ctx2[] = {"server", "location", 0};
    ok_or_fail(found && list_is(json_object_get(found, "args"), var) &&
        list_is(json_object_get(found, "context"), ctx2),
        "1 ${remote_addr} is one word, in [server, location]");

    json_t *jn_sum = nginx_conf_summary(jn);
    const char *names[] = {"app.example.com", "www.example.com", 0};
    const char *listens[] = {"80", "443", 0};
    const char *certs[] = {"/etc/letsencrypt/live/app.example.com/fullchain.pem", 0};
    const char *keys[] = {"/etc/letsencrypt/live/app.example.com/privkey.pem", 0};
    const char *trusted[] = {"/yuneta/store/certs/app.example.com.chain", 0};
    const char *roots[] = {"/yuneta/gui/app.example.com", "/yuneta/gui/app.example.com/img/", 0};
    ok_or_fail(list_is(json_object_get(jn_sum, "server_names"), names), "2 server_names, each once");
    ok_or_fail(list_is(json_object_get(jn_sum, "listens"), listens), "2 listens: the first arg");
    ok_or_fail(list_is(json_object_get(jn_sum, "ssl_certificates"), certs) &&
        list_is(json_object_get(jn_sum, "ssl_certificate_keys"), keys) &&
        list_is(json_object_get(jn_sum, "ssl_trusted_certificates"), trusted),
        "2 the certificate, the key and the trusted certificate");
    ok_or_fail(list_is(json_object_get(jn_sum, "roots"), roots), "2 roots: root and alias");
    JSON_DECREF(jn_sum);
    JSON_DECREF(jn);

    /*
     *  Texts that are not well formed
     */
    struct {
        const char *text;
        const char *why;
    } bad[] = {
        {"server {\n listen 80;\n",                 "line 3: the block 'server' is not closed"},
        {"listen 80;\n}\n",                         "line 2: a '}' with no block"},
        {"server {\n listen 80\n}\n",               "line 3: the directive 'listen' has no ';' before '}'"},
        {"user yuneta",                             "line 1: the directive 'user' has no ';' at the end"},
        {"add_header X \"never closed;\n",          "line 1: a quote not closed"},
        {";\n",                                     "line 1: a ';' with no directive"},
        {"\n{\n",                                   "line 2: a '{' with no directive"},
    };
    for(size_t i = 0; i < ARRAY_SIZE(bad); i++) {
        why[0] = 0;
        jn = nginx_conf_directives(bad[i].text, why, sizeof(why));
        char name[512];
        snprintf(name, sizeof(name), "1 not well formed: '%s' (got '%s')", bad[i].why, why);
        ok_or_fail(jn == NULL && strcmp(why, bad[i].why) == 0, name);
        JSON_DECREF(jn);
    }

    jn = nginx_conf_directives("# only a comment\n\n", why, sizeof(why));
    ok_or_fail(jn && json_array_size(jn) == 0, "1 a text of comments: no directives");
    JSON_DECREF(jn);
}

/***************************************************************************
 *  3-4: the files of a configuration directory, and their certificates
 ***************************************************************************/
PRIVATE void test_confs(void)
{
    char why[256] = "";
    int ret = 0;
    ret += mkdir(TMP_DIR, 0700);
    ret += mkdir(CONF_DIR, 0700);
    ret += mkdir(CONF_DIR "/conf.d", 0700);
    ret += write_file(CONF_DIR "/nginx.conf",
        "user yuneta;\npid run/nginx.pid;\nhttp {\n include mime.types;\n include conf.d/*.conf;\n}\n");
    ret += write_file(CONF_DIR "/conf.d/b.example.com.conf", vhost_text);
    ret += write_file(CONF_DIR "/conf.d/a.broken.conf", "server {\n");
    ret += write_file(CONF_DIR "/conf.d/notes.txt", "not a conf\n");
    ret += write_file(CONF_DIR "/conf.d/.hidden.conf", "server {}\n");
    ret += symlink("/etc/passwd", CONF_DIR "/conf.d/link.conf");
    ok_or_fail(ret == 0, "3 the configuration directory is made");

    json_t *jn = webserver_confs(0, CONF_DIR, why, sizeof(why));
    const char *names[] = {"nginx.conf", "conf.d/a.broken.conf", "conf.d/b.example.com.conf", "conf.d/link.conf", 0};
    json_t *jn_names = json_array();
    size_t idx;
    json_t *row;
    json_array_foreach(jn, idx, row) {
        json_array_append(jn_names, json_object_get(row, "name"));
    }
    ok_or_fail(list_is(jn_names, names),
        "3 nginx.conf first, then conf.d/*.conf sorted: no other file, no hidden one");
    JSON_DECREF(jn_names);

    json_t *nginx_conf = json_array_get(jn, 0);
    ok_or_fail(strcmp(json_string_value(json_object_get(nginx_conf, "pid")), "run/nginx.pid") == 0 &&
        strlen(json_string_value(json_object_get(nginx_conf, "sha256"))) == 64 &&
        json_integer_value(json_object_get(nginx_conf, "size")) > 0,
        "3 nginx.conf: its pid, its sha256, its size");
    ok_or_fail(strcmp(json_string_value(json_object_get(json_array_get(jn, 1), "error")),
            "line 2: the block 'server' is not closed") == 0,
        "3 a file not well formed: its row says why");
    ok_or_fail(strcmp(json_string_value(json_object_get(json_array_get(jn, 3), "error")),
            "a symbolic link: not read") == 0,
        "3 a link is not read");
    ok_or_fail(json_array_size(json_object_get(json_array_get(jn, 2), "server_names")) == 2,
        "3 the vhost: its summary");

    /*
     *  4: the paths of certificates
     */
    json_t *jn_paths = webserver_cert_paths(jn, CONF_DIR, STORE_DIR);
    const char *paths[] = {
        "/etc/letsencrypt/live/app.example.com/fullchain.pem",
        STORE_DIR "/app.example.com.crt",
        "/etc/letsencrypt/live/app.example.com/privkey.pem",
        STORE_DIR "/app.example.com.chain",
        0
    };
    ok_or_fail(list_is(jn_paths, paths),
        "4 the paths named, and the store copy of a letsencrypt certificate, each once");
    JSON_DECREF(jn_paths);

    /*
     *  10: the vhosts that serve the directory of a SPA
     */
    json_t *jn_unread = json_array();
    json_t *jn_users = webserver_confs_serving(jn, "/yuneta/bin/nginx", "/yuneta/gui/app.example.com", jn_unread);
    const char *roots[] = {"/yuneta/gui/app.example.com", "/yuneta/gui/app.example.com/img/", 0};
    json_t *jn_roots = json_array();
    BOOL one_file = TRUE;
    json_array_foreach(jn_users, idx, row) {
        json_array_append(jn_roots, json_object_get(row, "root"));
        if(strcmp(json_string_value(json_object_get(row, "name")), "conf.d/b.example.com.conf") != 0) {
            one_file = FALSE;
        }
    }
    ok_or_fail(one_file && list_is(jn_roots, roots), "10 the root and the alias of the vhost that serves the SPA");
    const char *unread[] = {
        "conf.d/a.broken.conf (line 2: the block 'server' is not closed)",
        "conf.d/link.conf (a symbolic link: not read)",
        0
    };
    ok_or_fail(list_is(jn_unread, unread), "10 the files not read, with their reason");
    JSON_DECREF(jn_roots);
    JSON_DECREF(jn_users);
    JSON_DECREF(jn_unread);

    jn_users = webserver_confs_serving(jn, "/yuneta/bin/nginx", "/yuneta/gui/app.example", NULL);
    ok_or_fail(json_array_size(jn_users) == 0, "10 a name that is the start of another is not served by it");
    JSON_DECREF(jn_users);
    JSON_DECREF(jn);

    jn = webserver_confs(0, TMP_DIR "/missing", why, sizeof(why));
    ok_or_fail(jn == NULL && strcmp(why, "No such file or directory") == 0,
        "3 a directory that is not there: NULL and why");
    JSON_DECREF(jn);
}

/***************************************************************************
 *  5: the master process
 ***************************************************************************/
PRIVATE void test_master(void)
{
    json_t *jn = webserver_master(TMP_DIR "/no.pid");
    ok_or_fail(json_integer_value(json_object_get(jn, "pid")) == 0, "5 no pid file: pid 0");
    JSON_DECREF(jn);

    char pid[32];
    snprintf(pid, sizeof(pid), "%d\n", (int)getpid());
    write_file(TMP_DIR "/self.pid", pid);
    jn = webserver_master(TMP_DIR "/self.pid");
    ok_or_fail(json_integer_value(json_object_get(jn, "pid")) == 0,
        "5 a pid of a process that is not nginx: pid 0");
    JSON_DECREF(jn);

    /*
     *  The directory of the pid file is of the user of the web server. The
     *  open of a fifo waits for a writer: up to 7.46.0 the agent stopped.
     */
    ok_or_fail(mkfifo(TMP_DIR "/fifo.pid", 0600) == 0, "5 a fifo is made");
    jn = webserver_master(TMP_DIR "/fifo.pid");
    ok_or_fail(json_integer_value(json_object_get(jn, "pid")) == 0, "5 a fifo is not waited for: pid 0");
    JSON_DECREF(jn);

    ok_or_fail(webserver_pid_file_is_trusted(TMP_DIR "/self.pid"), "5 a pid file in a directory of this user: believed");
    ok_or_fail(webserver_pid_file_is_trusted(TMP_DIR "/no-dir/nginx.pid"), "5 no directory: nothing to believe");
    struct passwd *pw = yuneta_getpwnam(WEBSERVER_USER);
    if(pw && getuid() == 0) {
        ok_or_fail(mkdir(TMP_DIR "/web", 0755) == 0 && chown(TMP_DIR "/web", pw->pw_uid, pw->pw_gid) == 0,
            "5 a directory of yuneta-web is made");
        ok_or_fail(!webserver_pid_file_is_trusted(TMP_DIR "/web/nginx.pid"),
            "5 a pid file in a directory of yuneta-web: not believed");
    }

    /*
     *  A process with the name of nginx, by its pid and by its file
     */
    int ready[2];
    ok_or_fail(pipe(ready) == 0, "5 a pipe is made");
    pid_t child = fork();
    if(child == 0) {
        prctl(PR_SET_NAME, "nginx");
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if(write(ready[1], "x", 1) == 1) {
            pause();
        }
        _exit(0);
    }
    char c;
    ok_or_fail(child > 0 && read(ready[0], &c, 1) == 1, "5 a process named nginx runs");
    close(ready[0]);
    close(ready[1]);
    jn = webserver_master_of_pid(child);
    ok_or_fail(json_integer_value(json_object_get(jn, "pid")) == child &&
        json_integer_value(json_object_get(jn, "uid")) == getuid(), "5 the master by its pid");
    JSON_DECREF(jn);
    snprintf(pid, sizeof(pid), "%d\n", (int)child);
    write_file(TMP_DIR "/child.pid", pid);
    jn = webserver_master(TMP_DIR "/child.pid");
    ok_or_fail(json_integer_value(json_object_get(jn, "pid")) == child, "5 the master by its pid file");
    JSON_DECREF(jn);
    if(pw && getuid() == 0) {
        write_file(TMP_DIR "/web/nginx.pid", pid);
        jn = webserver_master(TMP_DIR "/web/nginx.pid");
        ok_or_fail(json_integer_value(json_object_get(jn, "pid")) == 0,
            "5 a nginx of another user in a pid file of yuneta-web: pid 0");
        JSON_DECREF(jn);
    }
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    jn = webserver_master_of_pid(child);
    ok_or_fail(json_integer_value(json_object_get(jn, "pid")) == 0, "5 a pid that is gone: pid 0");
    JSON_DECREF(jn);
}

/***************************************************************************
 *  5: the web servers that the agent manages
 ***************************************************************************/
PRIVATE void test_managed(void)
{
    static const struct {
        int pid;
        int uid;
        const char *user;
        uid_t agent_uid;
        BOOL managed;
        const char *what;
    } cases[] = {
        {10, 1000, "yuneta",       1000, TRUE,  "5 managed: the user of the agent"},
        {10, 990,  WEBSERVER_USER, 1000, TRUE,  "5 managed: yuneta-web"},
        {10, 0,    "root",         1000, FALSE, "5 not managed: root"},
        {10, 0,    WEBSERVER_USER, 1000, FALSE, "5 not managed: uid 0, whatever its name"},
        {10, 33,   "www-data",     1000, FALSE, "5 not managed: another user"},
        {10, -1,   "",             1000, FALSE, "5 not managed: a user that is not read"},
        {0,  990,  WEBSERVER_USER, 1000, FALSE, "5 not managed: it does not run"},
        {0,  0,    0,              0,    FALSE, 0}
    };
    for(int i=0; cases[i].what; i++) {
        json_t *jn = json_pack("{s:i, s:i, s:s}",
            "pid", cases[i].pid, "uid", cases[i].uid, "user", cases[i].user);
        ok_or_fail(webserver_master_is_managed(jn, cases[i].agent_uid) == cases[i].managed, cases[i].what);
        JSON_DECREF(jn);
    }
    ok_or_fail(!webserver_master_is_managed(NULL, 1000), "5 not managed: no master");
}

/***************************************************************************
 *  6-8: what the writes of the configuration use
 ***************************************************************************/
PRIVATE void test_write_helpers(void)
{
    char why[256];
    const char *good[] = {"nginx.conf", "conf.d/app.example.com.conf", "conf.d/a_b-c.conf", 0};
    const char *bad[] = {"", "mime.types", "conf.d/.hidden.conf", "conf.d/../x.conf", "conf.d/a/b.conf",
        "conf.d/a b.conf", "conf.d/x.conf.bak", "/etc/nginx.conf", "conf.d/.conf", 0};
    BOOL ok = TRUE;
    for(int i = 0; good[i]; i++) {
        if(!webserver_conf_name_ok(good[i], why, sizeof(why))) {
            printf("     refused: %s (%s)\n", good[i], why);
            ok = FALSE;
        }
    }
    for(int i = 0; bad[i]; i++) {
        if(webserver_conf_name_ok(bad[i], why, sizeof(why))) {
            printf("     taken: %s\n", bad[i]);
            ok = FALSE;
        }
    }
    ok_or_fail(ok, "6 the names of the files that the agent writes: nginx.conf and conf.d/<[A-Za-z0-9._-]>.conf");

    char long_fqdn[256];
    memset(long_fqdn, 'a', 201);
    long_fqdn[201] = 0;
    const char *fqdns_ok[] = {"app.example.com", "a-b.example.io", "x", 0};
    const char *fqdns_bad[] = {"", "../etc", ".hidden", "-a.com", "a.com.", "A.com", "a/b", "a b", "a..b", long_fqdn, 0};
    ok = TRUE;
    for(int i = 0; fqdns_ok[i]; i++) {
        if(!gui_fqdn_ok(fqdns_ok[i], why, sizeof(why))) {
            printf("     refused: %s (%s)\n", fqdns_ok[i], why);
            ok = FALSE;
        }
    }
    for(int i = 0; fqdns_bad[i]; i++) {
        if(gui_fqdn_ok(fqdns_bad[i], why, sizeof(why))) {
            printf("     taken: %.40s\n", fqdns_bad[i]);
            ok = FALSE;
        }
    }
    ok_or_fail(ok, "6 the fqdn of a SPA: [a-z0-9.-], 200 bytes at most, no dot or dash first, no dot last, no '..'");

    char bf[NAME_MAX + 1];
    webserver_backup_name("conf.d/app.conf", "20261221T101500.123Z", bf, sizeof(bf));
    ok_or_fail(strcmp(bf, "conf.d+app.conf@20261221T101500.123Z") == 0, "7 the name of a backup");

    int ret = 0;
    ret += mkdir(TMP_DIR, 0700);
    ret += mkdir(TMP_DIR "/b", 0700);
    const char *stamps[] = {"20261221T100000.000Z", "20261221T100001.000Z", "20261221T100002.000Z", 0};
    for(int i = 0; stamps[i]; i++) {
        char path[PATH_MAX];
        webserver_backup_name("conf.d/app.conf", stamps[i], bf, sizeof(bf));
        snprintf(path, sizeof(path), "%s/%s", TMP_DIR "/b", bf);
        ret += write_file_atomically(path, stamps[i], strlen(stamps[i]), why, sizeof(why));
    }
    webserver_backup_name("nginx.conf", "20261221T090000.000Z", bf, sizeof(bf));
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", TMP_DIR "/b", bf);
    ret += write_file_atomically(path, "x", 1, why, sizeof(why));
    ret += write_file(TMP_DIR "/b/notes.txt", "not a backup");
    ok_or_fail(ret == 0, "7 backups made with write_file_atomically()");

    json_t *jn = webserver_backups(TMP_DIR "/b", "conf.d/app.conf");
    ok_or_fail(json_array_size(jn) == 3 &&
        strcmp(json_string_value(json_object_get(json_array_get(jn, 0), "stamp")), "20261221T100002.000Z") == 0 &&
        strcmp(json_string_value(json_object_get(json_array_get(jn, 0), "name")), "conf.d/app.conf") == 0,
        "7 the backups of one file, newest first, with its name");
    JSON_DECREF(jn);
    jn = webserver_backups(TMP_DIR "/b", NULL);
    ok_or_fail(json_array_size(jn) == 4, "7 the backups of every file, not the other files");
    JSON_DECREF(jn);

    ok_or_fail(webserver_prune_backups(TMP_DIR "/b", "conf.d/app.conf", 2) == 1, "7 prune to 2: one removed");
    jn = webserver_backups(TMP_DIR "/b", "conf.d/app.conf");
    ok_or_fail(json_array_size(jn) == 2 &&
        strcmp(json_string_value(json_object_get(json_array_get(jn, 1), "stamp")), "20261221T100001.000Z") == 0,
        "7 the oldest went, the two newest stay");
    JSON_DECREF(jn);
    jn = webserver_backups(TMP_DIR "/b", "nginx.conf");
    ok_or_fail(json_array_size(jn) == 1, "7 the backups of another file are not touched");
    JSON_DECREF(jn);

    /*
     *  8: a file written in one step
     */
    ret = write_file_atomically(TMP_DIR "/w.conf", "one", 3, why, sizeof(why));
    ret += write_file_atomically(TMP_DIR "/w.conf", "two two", 7, why, sizeof(why));
    size_t len = 0;
    char *text = read_file_content(0, TMP_DIR "/w.conf", &len, why, sizeof(why));
    struct stat st;
    stat(TMP_DIR "/w.conf", &st);
    ok_or_fail(ret == 0 && text && len == 7 && strcmp(text, "two two") == 0 && (st.st_mode & 0777) == 0644,
        "8 written over in one step, mode 0644");
    GBMEM_FREE(text);
    ok_or_fail(write_file_atomically(TMP_DIR "/no/such/dir.conf", "x", 1, why, sizeof(why)) < 0 &&
        strstr(why, "cannot create") != NULL,
        "8 a directory that is not there: -1 and why");

    if(is_directory(TMP_DIR)) {
        rmrdir(TMP_DIR);
    }
}

/***************************************************************************
 *  9-10: the names of a SPA, and the roots that serve its directory
 ***************************************************************************/
PRIVATE void test_spa_helpers(void)
{
    struct {
        const char *entry;
        const char *fqdn;
        const char *kind;
    } names[] = {
        {"a.com",                                       "a.com",            "live"},
        {".a.com.prev-20261221T101500.123Z",            "a.com",            "previous"},
        {".a.com.new-20261221T101500.123Z",             "a.com",            "new"},
        {".a.com.deleting-20261221T101500.123Z",        "a.com",            "deleting"},
        {".upload-a.com.tar.gz",                        "a.com",            "upload"},
        {".a.com.prev-x.prev-20261221T101500.123Z",     "a.com",            NULL},
        {".a.com.prev-x.prev-20261221T101500.123Z",     "a.com.prev-x",     "previous"},
        {".a.com.prev-2026",                            "a.com",            NULL},
        {".a.com.prev-20261221T101500.123",             "a.com",            NULL},
        {".a.com.old-20261221T101500.123Z",             "a.com",            NULL},
        {"a.com.old",                                   "a.com",            NULL},
        {"b.a.com",                                     "a.com",            NULL},
        {".ba.com.prev-20261221T101500.123Z",           "a.com",            NULL},
        {".upload-a.com.old.tar.gz",                    "a.com",            NULL},
        {".upload-a.com.tar.gz.part",                   "a.com",            NULL},
        {"",                                            "a.com",            NULL},
    };
    BOOL ok = TRUE;
    for(size_t i = 0; i < ARRAY_SIZE(names); i++) {
        const char *kind = gui_entry_kind(names[i].entry, names[i].fqdn);
        if((kind == NULL) != (names[i].kind == NULL) || (kind && strcmp(kind, names[i].kind) != 0)) {
            printf("     %s of %s: %s, not %s\n", names[i].entry, names[i].fqdn,
                kind? kind : "NULL", names[i].kind? names[i].kind : "NULL");
            ok = FALSE;
        }
    }
    ok_or_fail(ok, "9 the names of a SPA: live, previous, new, deleting, upload; not those of another SPA");

    json_t *jn_confs = json_pack("[{s:s, s:s, s:[s, s, s, s, s, s, s]}]",
        "name", "conf.d/x.conf",
        "error", "",
        "roots",
            "/yuneta/gui/$host",
            "html",
            "/yuneta/gui//c.com/",
            "/yuneta/gui",
            "/yuneta/gui/c.com.old",
            "/yuneta/gui/c.com/$lang",
            "/yuneta/gui/c.comx$y"
    );
    struct {
        const char *dir;
        const char *roots[5];
        const char *what;
    } cases[] = {
        {"/yuneta/gui/c.com",
            {"/yuneta/gui/$host", "/yuneta/gui//c.com/", "/yuneta/gui/c.com/$lang", 0},
            "10 a variable that can lead to it, its path with '//' and a '/' at the end, a variable inside it; "
            "not the directory above, not a longer name"},
        {"/yuneta/bin/nginx/html",
            {"html", 0},
            "10 a relative root is taken from the directory of nginx"},
    };
    for(size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        json_t *jn_users = webserver_confs_serving(jn_confs, "/yuneta/bin/nginx", cases[i].dir, NULL);
        json_t *jn_roots = json_array();
        size_t idx;
        json_t *row;
        json_array_foreach(jn_users, idx, row) {
            json_array_append(jn_roots, json_object_get(row, "root"));
        }
        ok_or_fail(list_is(jn_roots, cases[i].roots), cases[i].what);
        JSON_DECREF(jn_roots);
        JSON_DECREF(jn_users);
    }
    JSON_DECREF(jn_confs);
}

/***************************************************************************
 *  With arguments: read each file and say its summary or its error
 ***************************************************************************/
PRIVATE int check_files(int argc, char *argv[])
{
    int errors = 0;
    for(int i = 1; i < argc; i++) {
        char why[256] = "";
        size_t len = 0;
        char *text = read_file_content(0, argv[i], &len, why, sizeof(why));
        json_t *jn = text? nginx_conf_directives(text, why, sizeof(why)) : NULL;
        if(!jn) {
            printf("ERROR %s: %s\n", argv[i], why);
            errors++;
        } else {
            json_t *jn_sum = nginx_conf_summary(jn);
            char *s = json_dumps(json_object_get(jn_sum, "server_names"), JSON_COMPACT);
            printf("ok    %s: %d directives, server_names %s\n", argv[i], (int)json_array_size(jn), s);
            gbmem_free(s);  // json_dumps() allocates with the json allocators: gbmem
            JSON_DECREF(jn_sum);
        }
        JSON_DECREF(jn);
        if(text) {
            gbmem_free(text);
        }
    }
    return errors? -1 : 0;
}

/***************************************************************************
 *
 ***************************************************************************/
int main(int argc, char *argv[])
{
    gbmem_setup(0, 0);
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);
    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    if(argc > 1) {
        int ret = check_files(argc, argv);
        gobj_end();
        return ret;
    }

    if(is_directory(TMP_DIR)) {
        rmrdir(TMP_DIR);
    }
    test_directives();
    test_confs();
    test_master();
    test_managed();
    if(is_directory(TMP_DIR)) {
        rmrdir(TMP_DIR);
    }
    test_write_helpers();
    if(is_directory(TMP_DIR)) {
        rmrdir(TMP_DIR);
    }
    test_spa_helpers();

    gobj_end();
    if(get_cur_system_memory() != 0) {
        printf("FAIL system memory not free: %lu\n", (unsigned long)get_cur_system_memory());
        print_track_mem();
        global_result += -1;
    }

    printf("\n%s: %s\n", APP, global_result == 0 ? "PASS" : "FAIL");
    return global_result == 0 ? 0 : -1;
}
