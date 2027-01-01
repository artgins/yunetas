/****************************************************************************
 *          webserver.c
 *
 *          The web server of the node. See webserver.h.
 *
 *          It lives out of c_agent.c, which no test compiles, so that
 *          tests/c/c_agent_webserver can check the reading of a
 *          configuration.
 *
 *          Copyright (c) 2026-2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>
#include <unistd.h>
#include <dirent.h>
#include <pwd.h>
#include <fcntl.h>
#include <sys/stat.h>

#include "file_content.h"
#include "webserver.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define LETSENCRYPT_LIVE    "/etc/letsencrypt/live/"

enum {
    TOK_END     = 0,
    TOK_WORD    = 'w',
    TOK_SEMI    = ';',
    TOK_OPEN    = '{',
    TOK_CLOSE   = '}',
    TOK_ERROR   = -1,
};

/***************************************************************************
 *  The next token of the text at *pp, a word in `tok` (as long as the text
 *  at most). Counts the lines in *line, and gives the line where the token
 *  starts in *tok_line.
 ***************************************************************************/
PRIVATE int next_token(const char **pp, int *line, int *tok_line, char *tok)
{
    const char *p = *pp;

    for(;;) {
        while(*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            if(*p == '\n') {
                (*line)++;
            }
            p++;
        }
        if(*p == '#') {
            while(*p && *p != '\n') {
                p++;
            }
            continue;
        }
        break;
    }
    *tok_line = *line;

    if(!*p) {
        *pp = p;
        return TOK_END;
    }
    if(*p == ';' || *p == '{' || *p == '}') {
        int t = *p;
        *pp = p + 1;
        return t;
    }

    size_t n = 0;
    if(*p == '"' || *p == '\'') {
        char quote = *p++;
        while(*p && *p != quote) {
            if(*p == '\\' && p[1]) {
                p++;
                switch(*p) {
                    case 'n':
                        tok[n++] = '\n';
                        break;
                    case 't':
                        tok[n++] = '\t';
                        break;
                    case 'r':
                        tok[n++] = '\r';
                        break;
                    default:
                        tok[n++] = *p;
                        break;
                }
                p++;
                continue;
            }
            if(*p == '\n') {
                (*line)++;
            }
            tok[n++] = *p++;
        }
        if(*p != quote) {
            *pp = p;
            return TOK_ERROR;
        }
        p++;
        tok[n] = 0;
        *pp = p;
        return TOK_WORD;
    }

    while(*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != ';' && *p != '}') {
        if(*p == '{') {
            if(n > 0 && tok[n-1] == '$') {
                // ${name}: the braces are of the variable
                while(*p && *p != '}') {
                    tok[n++] = *p++;
                }
                if(*p == '}') {
                    tok[n++] = *p++;
                }
                continue;
            }
            break;
        }
        if(*p == '\\' && p[1]) {
            p++;
        }
        tok[n++] = *p++;
    }
    tok[n] = 0;
    *pp = p;
    return TOK_WORD;
}

/***************************************************************************
 *  The directives of a text of nginx
 ***************************************************************************/
PUBLIC json_t *nginx_conf_directives(const char *text, char *why, size_t why_size)
{
    char *tok = gbmem_malloc(strlen(text) + 1);
    if(!tok) {
        snprintf(why, why_size, "%s", "no memory for the text");
        return NULL;
    }

    json_t *jn_directives = json_array();
    json_t *jn_context = json_array();
    json_t *cur = NULL;
    const char *p = text;
    int line = 1;
    BOOL failed = FALSE;

    for(;;) {
        int start_line = line;
        int t = next_token(&p, &line, &start_line, tok);
        if(t == TOK_WORD) {
            if(!cur) {
                cur = json_pack("{s:s, s:[], s:i, s:O}",
                    "name", tok,
                    "args",
                    "line", start_line,
                    "context", jn_context
                );
                if(!cur) {
                    snprintf(why, why_size, "line %d: a directive that is not utf8", start_line);
                    failed = TRUE;
                    break;
                }
                // the context copied, not shared: it changes after this one
                json_object_set_new(cur, "context", json_deep_copy(jn_context));
            } else {
                json_t *jn_arg = json_string(tok);
                if(!jn_arg) {
                    snprintf(why, why_size, "line %d: an argument that is not utf8", line);
                    failed = TRUE;
                    break;
                }
                json_array_append_new(json_object_get(cur, "args"), jn_arg);
            }

        } else if(t == TOK_SEMI) {
            if(!cur) {
                snprintf(why, why_size, "line %d: a ';' with no directive", line);
                failed = TRUE;
                break;
            }
            json_array_append_new(jn_directives, cur);
            cur = NULL;

        } else if(t == TOK_OPEN) {
            if(!cur) {
                snprintf(why, why_size, "line %d: a '{' with no directive", line);
                failed = TRUE;
                break;
            }
            json_array_append(jn_context, json_object_get(cur, "name"));
            json_array_append_new(jn_directives, cur);
            cur = NULL;

        } else if(t == TOK_CLOSE) {
            if(cur) {
                snprintf(why, why_size, "line %d: the directive '%s' has no ';' before '}'",
                    line, json_string_value(json_object_get(cur, "name")));
                failed = TRUE;
                break;
            }
            if(json_array_size(jn_context) == 0) {
                snprintf(why, why_size, "line %d: a '}' with no block", line);
                failed = TRUE;
                break;
            }
            json_array_remove(jn_context, json_array_size(jn_context) - 1);

        } else if(t == TOK_ERROR) {
            snprintf(why, why_size, "line %d: a quote not closed", start_line);
            failed = TRUE;
            break;

        } else {
            if(cur) {
                snprintf(why, why_size, "line %d: the directive '%s' has no ';' at the end",
                    line, json_string_value(json_object_get(cur, "name")));
                failed = TRUE;
            } else if(json_array_size(jn_context) > 0) {
                snprintf(why, why_size, "line %d: the block '%s' is not closed",
                    line, json_string_value(json_array_get(jn_context, json_array_size(jn_context) - 1)));
                failed = TRUE;
            }
            break;
        }
    }

    JSON_DECREF(cur)
    JSON_DECREF(jn_context)
    gbmem_free(tok);
    if(failed) {
        JSON_DECREF(jn_directives)
        return NULL;
    }
    return jn_directives;
}

/***************************************************************************
 *  `value` appended to `jn_list` when it is not there
 ***************************************************************************/
PRIVATE void append_once(json_t *jn_list, json_t *jn_value)
{
    size_t idx;
    json_t *jn_item;
    json_array_foreach(jn_list, idx, jn_item) {
        if(json_equal(jn_item, jn_value)) {
            return;
        }
    }
    json_array_append(jn_list, jn_value);
}

/***************************************************************************
 *  A summary of the directives of one file
 ***************************************************************************/
PUBLIC json_t *nginx_conf_summary(json_t *jn_directives)
{
    json_t *jn_summary = json_pack("{s:[], s:[], s:[], s:[], s:[], s:[], s:[], s:s}",
        "server_names",
        "listens",
        "ssl_certificates",
        "ssl_certificate_keys",
        "ssl_trusted_certificates",
        "roots",
        "includes",
        "pid", ""
    );

    struct {
        const char *directive;
        const char *key;
        BOOL first_only;
    } map[] = {
        {"server_name",             "server_names",             FALSE},
        {"listen",                  "listens",                  TRUE},
        {"ssl_certificate",         "ssl_certificates",         FALSE},
        {"ssl_certificate_key",     "ssl_certificate_keys",     FALSE},
        {"ssl_trusted_certificate", "ssl_trusted_certificates", FALSE},
        {"ssl_client_certificate",  "ssl_trusted_certificates", FALSE},
        {"root",                    "roots",                    FALSE},
        {"alias",                   "roots",                    FALSE},
        {"include",                 "includes",                 FALSE},
    };

    size_t idx;
    json_t *jn_directive;
    json_array_foreach(jn_directives, idx, jn_directive) {
        const char *name = json_string_value(json_object_get(jn_directive, "name"));
        json_t *jn_args = json_object_get(jn_directive, "args");
        if(strcmp(name, "pid") == 0 && json_array_size(jn_args) > 0) {
            json_object_set(jn_summary, "pid", json_array_get(jn_args, 0));
            continue;
        }
        for(size_t m = 0; m < ARRAY_SIZE(map); m++) {
            if(strcmp(name, map[m].directive) != 0) {
                continue;
            }
            json_t *jn_list = json_object_get(jn_summary, map[m].key);
            size_t ia;
            json_t *jn_arg;
            json_array_foreach(jn_args, ia, jn_arg) {
                append_once(jn_list, jn_arg);
                if(map[m].first_only) {
                    break;
                }
            }
        }
    }
    return jn_summary;
}

/***************************************************************************
 *  `name` into the list of names `jn_names`, at its place in the order
 ***************************************************************************/
PRIVATE void insert_sorted(json_t *jn_names, const char *name)
{
    size_t idx;
    for(idx = 0; idx < json_array_size(jn_names); idx++) {
        if(strcmp(name, json_string_value(json_array_get(jn_names, idx))) < 0) {
            break;
        }
    }
    json_array_insert_new(jn_names, idx, json_string(name));
}

/***************************************************************************
 *  The row of one configuration file
 ***************************************************************************/
PRIVATE json_t *conf_row(hgobj gobj, const char *conf_dir, const char *name)
{
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), conf_dir, name, NULL)) {
        return NULL;    // Error already logged
    }

    json_t *row = json_pack("{s:s, s:s, s:I, s:I, s:s, s:s}",
        "name",     name,
        "path",     path,
        "size",     (json_int_t)0,
        "mtime",    (json_int_t)0,
        "sha256",   "",
        "error",    ""
    );
    if(!row) {
        return NULL;    // a name that is not utf8: left out
    }
    json_t *jn_empty = nginx_conf_summary(NULL);
    json_object_update(row, jn_empty);
    json_decref(jn_empty);

    struct stat st;
    if(lstat(path, &st) != 0) {
        json_object_set_new(row, "error", json_string(strerror(errno)));
        return row;
    }
    if(S_ISLNK(st.st_mode)) {
        json_object_set_new(row, "error", json_string("a symbolic link: not read"));
        return row;
    }
    json_object_set_new(row, "size", json_integer((json_int_t)st.st_size));
    json_object_set_new(row, "mtime", json_integer((json_int_t)st.st_mtime));

    char why[256] = "";
    size_t len = 0;
    char *text = read_file_content(gobj, path, &len, why, sizeof(why));
    if(!text) {
        json_object_set_new(row, "error", json_string(why));
        return row;
    }

    char hex[SHA256_HEX_LEN + 1];
    if(sha256_hex(text, len, hex, sizeof(hex)) == 0) {
        json_object_set_new(row, "sha256", json_string(hex));
    }

    if(strlen(text) != len) {
        json_object_set_new(row, "error", json_string("a NUL byte in the text: not read"));
        gbmem_free(text);
        return row;
    }
    json_t *jn_directives = nginx_conf_directives(text, why, sizeof(why));
    gbmem_free(text);
    if(!jn_directives) {
        json_object_set_new(row, "error", json_string(why));
        return row;
    }
    json_t *jn_summary = nginx_conf_summary(jn_directives);
    json_object_update(row, jn_summary);
    json_decref(jn_summary);
    json_decref(jn_directives);
    return row;
}

/***************************************************************************
 *  The configuration files of the web server
 ***************************************************************************/
PUBLIC json_t *webserver_confs(
    hgobj gobj,
    const char *conf_dir,
    char *why,
    size_t why_size
)
{
    struct stat st;
    if(stat(conf_dir, &st) != 0) {
        snprintf(why, why_size, "%s", strerror(errno));
        return NULL;
    }
    if(!S_ISDIR(st.st_mode)) {
        snprintf(why, why_size, "%s", "not a directory");
        return NULL;
    }

    json_t *jn_rows = json_array();
    json_t *row = conf_row(gobj, conf_dir, "nginx.conf");
    if(row) {
        json_array_append_new(jn_rows, row);
    }

    char confd[PATH_MAX];
    if(!build_path(confd, sizeof(confd), conf_dir, "conf.d", NULL)) {
        return jn_rows; // Error already logged
    }
    DIR *d = opendir(confd);
    if(!d) {
        return jn_rows; // no conf.d: only nginx.conf
    }
    json_t *jn_names = json_array();
    struct dirent *de;
    while((de = readdir(d)) != NULL) {
        size_t len = strlen(de->d_name);
        if(de->d_name[0] == '.' || len <= 5 || strcmp(de->d_name + len - 5, ".conf") != 0) {
            continue;
        }
        insert_sorted(jn_names, de->d_name);
    }
    closedir(d);

    size_t idx;
    json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        char name[NAME_MAX + 16];
        snprintf(name, sizeof(name), "conf.d/%s", json_string_value(jn_name));
        row = conf_row(gobj, conf_dir, name);
        if(row) {
            json_array_append_new(jn_rows, row);
        }
    }
    json_decref(jn_names);

    return jn_rows;
}

/***************************************************************************
 *  The paths of certificates that the configuration names
 ***************************************************************************/
PUBLIC json_t *webserver_cert_paths(
    json_t *jn_confs,
    const char *conf_dir,
    const char *store_dir
)
{
    json_t *jn_paths = json_array();
    const char *keys[] = {"ssl_certificates", "ssl_certificate_keys", "ssl_trusted_certificates", 0};

    size_t idx;
    json_t *row;
    json_array_foreach(jn_confs, idx, row) {
        for(int k = 0; keys[k]; k++) {
            size_t ip;
            json_t *jn_path;
            json_array_foreach(json_object_get(row, keys[k]), ip, jn_path) {
                const char *p = json_string_value(jn_path);
                if(empty_string(p)) {
                    continue;
                }
                char full[PATH_MAX];
                if(p[0] != '/') {
                    if(!build_path(full, sizeof(full), conf_dir, p, NULL)) {
                        continue;   // Error already logged
                    }
                    p = full;
                }
                json_t *jn_full = json_string(p);
                append_once(jn_paths, jn_full);
                json_decref(jn_full);

                if(strncmp(p, LETSENCRYPT_LIVE, strlen(LETSENCRYPT_LIVE)) == 0) {
                    const char *name = p + strlen(LETSENCRYPT_LIVE);
                    const char *slash = strchr(name, '/');
                    if(slash && slash > name) {
                        char crt[PATH_MAX];
                        snprintf(crt, sizeof(crt), "%s/%.*s.crt",
                            store_dir, (int)(slash - name), name);
                        json_t *jn_crt = json_string(crt);
                        append_once(jn_paths, jn_crt);
                        json_decref(jn_crt);
                    }
                }
            }
        }
    }
    return jn_paths;
}

/***************************************************************************
 *  A small text file in `bf`, or FALSE. Only a plain file: the pid file is
 *  in a directory of the user of the web server, and the open of a fifo
 *  there stopped the agent.
 ***************************************************************************/
PRIVATE BOOL read_small(const char *path, char *bf, size_t bfsize)
{
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if(fd < 0) {
        return FALSE;
    }
    struct stat st;
    if(fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return FALSE;
    }
    size_t n = 0;
    while(n < bfsize - 1) {
        ssize_t r = read(fd, bf + n, bfsize - 1 - n);
        if(r < 0 && errno == EINTR) {
            continue;
        }
        if(r <= 0) {
            break;
        }
        n += (size_t)r;
    }
    close(fd);
    bf[n] = 0;
    return TRUE;
}

/***************************************************************************
 *  The comm and the ppid of a process (from /proc/<pid>/stat), and its
 *  start in clock ticks since the boot
 ***************************************************************************/
PRIVATE BOOL proc_stat(pid_t pid, char *comm, size_t comm_size, pid_t *ppid, unsigned long long *starttime)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    char bf[1024];
    if(!read_small(path, bf, sizeof(bf))) {
        return FALSE;
    }
    char *open = strchr(bf, '(');
    char *close = strrchr(bf, ')');
    if(!open || !close || close < open) {
        return FALSE;
    }
    snprintf(comm, comm_size, "%.*s", (int)(close - open - 1), open + 1);

    // after ')': state ppid pgrp session tty_nr tpgid flags minflt cminflt
    // majflt cmajflt utime stime cutime cstime priority nice num_threads
    // itrealvalue starttime
    char state;
    int ppid_;
    unsigned long long st = 0;
    if(sscanf(close + 2, "%c %d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu",
            &state, &ppid_, &st) != 3) {
        return FALSE;
    }
    *ppid = (pid_t)ppid_;
    *starttime = st;
    return TRUE;
}

/***************************************************************************
 *  The master process of the web server, by its pid file
 ***************************************************************************/
PUBLIC json_t *webserver_master(const char *pid_file)
{
    char bf[64];
    if(!read_small(pid_file, bf, sizeof(bf))) {
        bf[0] = 0;
    }
    json_t *jn_master = webserver_master_of_pid((pid_t)atoi(bf));
    if(!webserver_pid_file_is_trusted(pid_file)) {
        /*
         *  WEBSERVER_USER wrote this pid: of its own process, or of the
         *  nginx of somebody else
         */
        const char *user = json_string_value(json_object_get(jn_master, "user"));
        if(!user || strcmp(user, WEBSERVER_USER) != 0) {
            JSON_DECREF(jn_master)
            return webserver_master_of_pid(0);
        }
    }
    return jn_master;
}

/***************************************************************************
 *  Is the directory of the pid file of somebody else than the web server?
 ***************************************************************************/
PUBLIC BOOL webserver_pid_file_is_trusted(const char *pid_file)
{
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", pid_file);
    char *slash = strrchr(dir, '/');
    if(!slash) {
        return TRUE;
    }
    *slash = 0;
    struct stat st;
    if(stat(dir, &st) != 0) {
        return TRUE;    // no directory, no pid file: nothing to believe
    }
    struct passwd *pw = yuneta_getpwuid(st.st_uid);
    return !(pw && pw->pw_name && strcmp(pw->pw_name, WEBSERVER_USER) == 0);
}

/***************************************************************************
 *  The master process of the web server, by its pid
 ***************************************************************************/
PUBLIC json_t *webserver_master_of_pid(pid_t pid)
{
    json_t *jn_master = json_pack("{s:I, s:I, s:s, s:I, s:I}",
        "pid",      (json_int_t)0,
        "uid",      (json_int_t)-1,
        "user",     "",
        "started",  (json_int_t)0,
        "workers",  (json_int_t)0
    );

    char comm[64];
    pid_t ppid;
    unsigned long long starttime;
    if(pid <= 0 || !proc_stat(pid, comm, sizeof(comm), &ppid, &starttime) ||
            strcmp(comm, "nginx") != 0) {
        return jn_master;
    }

    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
    char status[4096];
    long uid = -1;
    if(read_small(path, status, sizeof(status))) {
        char *u = strstr(status, "\nUid:");
        if(u) {
            uid = strtol(u + 5, NULL, 10);
        }
    }

    json_int_t started = 0;
    char stat_all[8192];
    if(read_small("/proc/stat", stat_all, sizeof(stat_all))) {
        char *b = strstr(stat_all, "\nbtime ");
        long ticks = sysconf(_SC_CLK_TCK);
        if(b && ticks > 0) {
            started = (json_int_t)strtoll(b + 7, NULL, 10) + (json_int_t)(starttime / (unsigned long long)ticks);
        }
    }

    json_int_t workers = 0;
    DIR *d = opendir("/proc");
    if(d) {
        struct dirent *de;
        while((de = readdir(d)) != NULL) {
            if(!all_numbers(de->d_name)) {
                continue;
            }
            char wcomm[64];
            pid_t wppid;
            unsigned long long wst;
            if(proc_stat((pid_t)atoi(de->d_name), wcomm, sizeof(wcomm), &wppid, &wst) &&
                    wppid == pid && strcmp(wcomm, "nginx") == 0) {
                workers++;
            }
        }
        closedir(d);
    }

    const char *user = "";
    if(uid >= 0) {
        struct passwd *pw = yuneta_getpwuid((uid_t)uid);
        if(pw && pw->pw_name) {
            user = pw->pw_name;
        }
    }

    json_object_set_new(jn_master, "pid", json_integer((json_int_t)pid));
    json_object_set_new(jn_master, "uid", json_integer((json_int_t)uid));
    json_object_set_new(jn_master, "user", json_string(user));
    json_object_set_new(jn_master, "started", json_integer(started));
    json_object_set_new(jn_master, "workers", json_integer(workers));
    return jn_master;
}

/***************************************************************************
 *  A web server that the agent manages
 ***************************************************************************/
PUBLIC BOOL webserver_master_is_managed(
    json_t *jn_master,      // not owned
    uid_t agent_uid
)
{
    json_int_t pid = json_integer_value(json_object_get(jn_master, "pid"));
    json_t *jn_uid = json_object_get(jn_master, "uid");
    if(pid <= 0 || !json_is_integer(jn_uid)) {
        return FALSE;
    }
    json_int_t uid = json_integer_value(jn_uid);
    if(uid == (json_int_t)agent_uid) {
        return TRUE;
    }
    const char *user = json_string_value(json_object_get(jn_master, "user"));
    return uid > 0 && user && strcmp(user, WEBSERVER_USER) == 0;
}

/***************************************************************************
 *  A configuration file that the agent writes
 ***************************************************************************/
PUBLIC BOOL webserver_conf_name_ok(const char *name, char *why, size_t why_size)
{
    if(empty_string(name)) {
        snprintf(why, why_size, "%s", "what name? nginx.conf or conf.d/<name>.conf");
        return FALSE;
    }
    if(strcmp(name, "nginx.conf") == 0) {
        return TRUE;
    }
    const char *prefix = "conf.d/";
    size_t len = strlen(name);
    if(strncmp(name, prefix, strlen(prefix)) != 0 || len <= strlen(prefix) + 5 ||
            strcmp(name + len - 5, ".conf") != 0) {
        snprintf(why, why_size, "'%.*s' is not nginx.conf or conf.d/<name>.conf",
            utf8_prefix_len(name, 80), name);
        return FALSE;
    }
    const char *base = name + strlen(prefix);
    if(base[0] == '.' || strstr(base, "..")) {
        snprintf(why, why_size, "'%.*s': the name starts with a dot or has '..'",
            utf8_prefix_len(name, 80), name);
        return FALSE;
    }
    for(const char *p = base; *p; p++) {
        if(!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                (*p >= '0' && *p <= '9') || *p == '.' || *p == '_' || *p == '-')) {
            snprintf(why, why_size, "'%.*s': a name of [A-Za-z0-9._-] only",
                utf8_prefix_len(name, 80), name);
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  The name of a backup
 ***************************************************************************/
PUBLIC void webserver_backup_name(const char *name, const char *stamp, char *bf, size_t bfsize)
{
    size_t n = 0;
    for(const char *p = name; *p && n + 1 < bfsize; p++) {
        bf[n++] = (*p == '/')? '+' : *p;
    }
    bf[n] = 0;
    snprintf(bf + n, bfsize - n, "@%s", stamp);
}

/***************************************************************************
 *  The backups of a directory, newest first
 ***************************************************************************/
PUBLIC json_t *webserver_backups(const char *backups_dir, const char *name)
{
    json_t *jn_names = json_array();
    char prefix[NAME_MAX + 2] = "";
    if(!empty_string(name)) {
        webserver_backup_name(name, "", prefix, sizeof(prefix));  // "<flat name>@"
    }

    DIR *d = opendir(backups_dir);
    if(d) {
        struct dirent *de;
        while((de = readdir(d)) != NULL) {
            const char *at = strrchr(de->d_name, '@');
            if(de->d_name[0] == '.' || !at || at == de->d_name || !at[1]) {
                continue;
            }
            if(*prefix && strncmp(de->d_name, prefix, strlen(prefix)) != 0) {
                continue;
            }
            insert_sorted(jn_names, de->d_name);
        }
        closedir(d);
    }

    json_t *jn_backups = json_array();
    for(size_t i = json_array_size(jn_names); i > 0; i--) {
        const char *backup = json_string_value(json_array_get(jn_names, i - 1));
        const char *at = strrchr(backup, '@');
        char file_name[NAME_MAX + 1];
        snprintf(file_name, sizeof(file_name), "%.*s", (int)(at - backup), backup);
        for(char *p = file_name; *p; p++) {
            if(*p == '+') {
                *p = '/';
            }
        }
        char path[PATH_MAX];
        if(!build_path(path, sizeof(path), backups_dir, backup, NULL)) {
            continue;   // Error already logged
        }
        struct stat st;
        if(lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        json_t *row = json_pack("{s:s, s:s, s:s, s:s, s:I, s:I}",
            "name",     file_name,
            "backup",   backup,
            "path",     path,
            "stamp",    at + 1,
            "size",     (json_int_t)st.st_size,
            "mtime",    (json_int_t)st.st_mtime
        );
        if(row) {
            json_array_append_new(jn_backups, row);
        }
    }
    json_decref(jn_names);
    return jn_backups;
}

/***************************************************************************
 *  Remove the oldest backups of a file
 ***************************************************************************/
PUBLIC int webserver_prune_backups(const char *backups_dir, const char *name, int keep)
{
    int removed = 0;
    json_t *jn_backups = webserver_backups(backups_dir, name);
    for(size_t i = (size_t)(keep > 0? keep : 0); i < json_array_size(jn_backups); i++) {
        const char *path = json_string_value(json_object_get(json_array_get(jn_backups, i), "path"));
        if(unlink(path) == 0) {
            removed++;
        }
    }
    json_decref(jn_backups);
    return removed;
}

/***************************************************************************
 *  Write a file in one step
 ***************************************************************************/
PUBLIC int write_file_atomically(
    const char *path,
    const char *content,
    size_t len,
    char *why,
    size_t why_size
)
{
    char tmp[PATH_MAX];
    if(snprintf(tmp, sizeof(tmp), "%s.tmp-%d", path, (int)getpid()) >= (int)sizeof(tmp)) {
        snprintf(why, why_size, "%s", "the path is too long");
        return -1;
    }
    int fd = open(tmp, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW, 0644);
    if(fd < 0) {
        snprintf(why, why_size, "cannot create %s: %s", tmp, strerror(errno));
        return -1;
    }
    size_t done = 0;
    while(done < len) {
        ssize_t w = write(fd, content + done, len - done);
        if(w < 0) {
            if(errno == EINTR) {
                continue;
            }
            snprintf(why, why_size, "cannot write %s: %s", tmp, strerror(errno));
            close(fd);
            unlink(tmp);
            return -1;
        }
        done += (size_t)w;
    }
    if(fchmod(fd, 0644) != 0 || fsync(fd) != 0) {
        snprintf(why, why_size, "cannot sync %s: %s", tmp, strerror(errno));
        close(fd);
        unlink(tmp);
        return -1;
    }
    close(fd);
    if(rename(tmp, path) != 0) {
        snprintf(why, why_size, "cannot move %s into place: %s", tmp, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The name of a directory of a SPA
 ***************************************************************************/
PUBLIC BOOL gui_fqdn_ok(const char *fqdn, char *why, size_t why_size)
{
    size_t len = fqdn? strlen(fqdn) : 0;
    if(len == 0 || len > 200) {
        // 200: the names made from it (.upload-<fqdn>.tar.gz, .<fqdn>.prev-<time>) fit in NAME_MAX
        snprintf(why, why_size, "%s", "a fqdn of 1 to 200 bytes");
        return FALSE;
    }
    if(fqdn[0] == '.' || fqdn[0] == '-' || fqdn[len-1] == '.' || strstr(fqdn, "..")) {
        snprintf(why, why_size, "'%.*s': a dot or a dash first, a dot last, or '..'",
            utf8_prefix_len(fqdn, 80), fqdn);
        return FALSE;
    }
    for(const char *p = fqdn; *p; p++) {
        if(!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '-')) {
            snprintf(why, why_size, "'%.*s': a fqdn of [a-z0-9.-] only", utf8_prefix_len(fqdn, 80), fqdn);
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  Is `s` a stamp of the agent: YYYYmmddTHHMMSS.mmmZ?
 ***************************************************************************/
PRIVATE BOOL agent_stamp_ok(const char *s)
{
    const char *shape = "dddddddd" "T" "dddddd" "." "ddd" "Z";
    if(strlen(s) != strlen(shape)) {
        return FALSE;
    }
    for(size_t i = 0; shape[i]; i++) {
        if(shape[i] == 'd') {
            if(s[i] < '0' || s[i] > '9') {
                return FALSE;
            }
        } else if(s[i] != shape[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  What a name of the directory of the SPAs is for the SPA `fqdn`
 ***************************************************************************/
PUBLIC const char *gui_entry_kind(const char *entry, const char *fqdn)
{
    if(empty_string(entry) || empty_string(fqdn)) {
        return NULL;
    }
    if(strcmp(entry, fqdn) == 0) {
        return "live";
    }
    size_t flen = strlen(fqdn);
    if(entry[0] == '.' && strncmp(entry + 1, fqdn, flen) == 0) {
        static const struct {
            const char *infix;
            const char *kind;
        } stamped[] = {
            {".prev-",      "previous"},
            {".new-",       "new"},
            {".deleting-",  "deleting"},
        };
        const char *rest = entry + 1 + flen;
        for(size_t i = 0; i < ARRAY_SIZE(stamped); i++) {
            size_t ilen = strlen(stamped[i].infix);
            if(strncmp(rest, stamped[i].infix, ilen) == 0 && agent_stamp_ok(rest + ilen)) {
                return stamped[i].kind;
            }
        }
    }
    const char *upload = ".upload-";
    size_t ulen = strlen(upload);
    if(strncmp(entry, upload, ulen) == 0 && strncmp(entry + ulen, fqdn, flen) == 0 &&
            strcmp(entry + ulen + flen, ".tar.gz") == 0) {
        return "upload";
    }
    return NULL;
}

/***************************************************************************
 *  `path` with no repeated '/' and no '/' at the end (but "/" stays).
 *  FALSE when it does not fit in `bf`.
 ***************************************************************************/
PRIVATE BOOL normal_path(const char *path, char *bf, size_t bfsize)
{
    if(strlen(path) >= bfsize) {
        return FALSE;
    }
    size_t n = 0;
    for(const char *p = path; *p; p++) {
        if(*p == '/' && n > 0 && bf[n-1] == '/') {
            continue;
        }
        bf[n++] = *p;
    }
    while(n > 1 && bf[n-1] == '/') {
        n--;
    }
    bf[n] = 0;
    return TRUE;
}

/***************************************************************************
 *  Does the root `root` (normal) serve the directory `dir` (normal)?
 ***************************************************************************/
PRIVATE BOOL root_serves_dir(const char *root, const char *dir)
{
    size_t dlen = strlen(dir);
    const char *var = strchr(root, '$');
    if(var) {
        size_t n = (size_t)(var - root);
        if(n <= dlen) {
            return strncmp(root, dir, n) == 0;
        }
        return strncmp(root, dir, dlen) == 0 && root[dlen] == '/';
    }
    return strncmp(root, dir, dlen) == 0 && (root[dlen] == 0 || root[dlen] == '/');
}

/***************************************************************************
 *  The vhosts that serve a directory
 ***************************************************************************/
PUBLIC json_t *webserver_confs_serving(
    json_t *jn_confs,
    const char *prefix_dir,
    const char *dir,
    json_t *jn_unread
)
{
    json_t *jn_users = json_array();
    char ndir[PATH_MAX];
    if(empty_string(dir) || !normal_path(dir, ndir, sizeof(ndir))) {
        return jn_users;
    }

    size_t idx;
    json_t *row;
    json_array_foreach(jn_confs, idx, row) {
        const char *name = json_string_value(json_object_get(row, "name"));
        const char *error = json_string_value(json_object_get(row, "error"));
        if(!empty_string(error)) {
            if(jn_unread) {
                json_array_append_new(jn_unread, json_sprintf("%s (%s)", name? name : "?", error));
            }
            continue;
        }
        size_t ir;
        json_t *jn_root;
        json_array_foreach(json_object_get(row, "roots"), ir, jn_root) {
            const char *root = json_string_value(jn_root);
            if(empty_string(root)) {
                continue;
            }
            char full[PATH_MAX];
            char nroot[PATH_MAX];
            const char *path = root;
            if(root[0] != '/' && root[0] != '$') {
                if(!build_path(full, sizeof(full), prefix_dir, root, NULL)) {
                    path = NULL;    // Error already logged
                } else {
                    path = full;
                }
            }
            if(!path || !normal_path(path, nroot, sizeof(nroot))) {
                if(jn_unread) {
                    json_array_append_new(jn_unread, json_sprintf("%s (a root too long)", name? name : "?"));
                }
                continue;
            }
            if(root_serves_dir(nroot, ndir)) {
                json_array_append_new(jn_users, json_pack("{s:s, s:s}",
                    "name", name? name : "?",
                    "root", root
                ));
            }
        }
    }
    return jn_users;
}
