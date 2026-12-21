/****************************************************************************
 *          node_certs.c
 *
 *          The certificates of the node. See node_certs.h.
 *
 *          It lives out of c_agent.c, which no test compiles, so that
 *          tests/c/c_agent_node_certs can check the rows and their users.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

#include <ytls.h>
#include "node_certs.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define CERT_SUFFIX     ".crt"

/***************************************************************************
 *  Does `str` end with `suffix`, with something before it?
 ***************************************************************************/
PRIVATE BOOL has_suffix(const char *str, const char *suffix)
{
    size_t len = strlen(str);
    size_t suffix_len = strlen(suffix);
    return len > suffix_len && strcmp(str + len - suffix_len, suffix) == 0;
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
 *  The status of a certificate read, from its dates
 ***************************************************************************/
PRIVATE const char *cert_status(
    json_int_t not_before,
    json_int_t not_after,
    json_int_t days_remaining,
    time_t now,
    json_int_t warn_days
)
{
    if(not_after <= (json_int_t)now) {
        return "expired";
    }
    if(not_before > (json_int_t)now) {
        return "not-yet-valid";
    }
    if(days_remaining < warn_days) {
        return "expiring";
    }
    return "valid";
}

/***************************************************************************
 *  The key of a certificate read: match, mismatch, none or unreadable
 ***************************************************************************/
PRIVATE void set_key_of_row(hgobj gobj, json_t *row, const char *key_path)
{
    struct stat st;
    if(stat(key_path, &st) != 0) {
        int errno_ = errno;
        if(errno_ == ENOENT) {
            json_object_set_new(row, "key", json_string("none"));
        } else {
            json_object_set_new(row, "key", json_string("unreadable"));
            json_object_set_new(row, "key_path", json_string(key_path));
            json_object_set_new(row, "error", json_sprintf("key: %s", strerror(errno_)));
        }
        return;
    }
    json_object_set_new(row, "key_path", json_string(key_path));

    if(access(key_path, R_OK) != 0) {
        int errno_ = errno;
        json_object_set_new(row, "key", json_string("unreadable"));
        json_object_set_new(row, "error", json_sprintf("key: %s", strerror(errno_)));
        return;
    }

    json_t *jn_key = ytls_read_key_file(gobj, key_path, NULL);
    if(!jn_key) {
        // Error already logged
        json_object_set_new(row, "key", json_string("unreadable"));
        json_object_set_new(row, "error",
            json_string("key: no key that can be read, an encrypted one is not (see the log)")
        );
        return;
    }
    const char *key_spki = json_string_value(json_object_get(jn_key, "spki_sha256"));
    const char *cert_spki = json_string_value(json_object_get(row, "spki_sha256"));
    BOOL match = key_spki && cert_spki && !empty_string(cert_spki) && strcmp(key_spki, cert_spki) == 0;
    json_object_set_new(row, "key", json_string(match? "match" : "mismatch"));
    json_decref(jn_key);
}

/***************************************************************************
 *  A row with its defaults: nothing read yet. NULL for a name or a path
 *  that is not utf8.
 ***************************************************************************/
PRIVATE json_t *new_cert_row(const char *store, const char *name, const char *path)
{
    return json_pack(
        "{s:s, s:s, s:s, s:s, s:I, s:s, s:s, s:[], s:s, s:s, s:I, s:I, s:s, s:s, s:I,"
        " s:b, s:s, s:s, s:b, s:s, s:[], s:I, s:s}",
        "store",            store,
        "name",             name,
        "path",             path,
        "status",           "",
        "days_remaining",   (json_int_t)0,
        "expires",          "",
        "cn",               "",
        "dns_names",
        "subject",          "",
        "issuer",           "",
        "not_before",       (json_int_t)0,
        "not_after",        (json_int_t)0,
        "serial",           "",
        "spki_sha256",      "",
        "certs_in_file",    (json_int_t)0,
        "self_signed",      0,
        "key",              "",
        "key_path",         "",
        "chain",            0,
        "chain_path",       "",
        "used_by",
        "mtime",            (json_int_t)0,
        "error",            ""
    );
}

/***************************************************************************
 *  The row of the certificate file `name` of `dir`
 ***************************************************************************/
PRIVATE json_t *cert_row(
    hgobj gobj,
    const char *store,
    const char *dir,
    const char *key_dir,
    const char *name,
    time_t now,
    json_int_t warn_days
)
{
    char stem[NAME_MAX + 1];
    snprintf(stem, sizeof(stem), "%.*s",
        (int)(strlen(name) - strlen(CERT_SUFFIX)), name
    );
    // never cut: a name longer than NAME_MAX is no file, stat() says it
    char key_name[sizeof(stem) + sizeof(".chain")];
    char chain_name[sizeof(stem) + sizeof(".chain")];
    snprintf(key_name, sizeof(key_name), "%s.key", stem);
    snprintf(chain_name, sizeof(chain_name), "%s.chain", stem);

    char path[PATH_MAX];
    char key_path[PATH_MAX];
    char chain_path[PATH_MAX];
    if(!build_path(path, sizeof(path), dir, name, NULL) ||
            !build_path(key_path, sizeof(key_path), key_dir, key_name, NULL) ||
            !build_path(chain_path, sizeof(chain_path), dir, chain_name, NULL)) {
        return NULL;    // Error already logged
    }

    json_t *row = new_cert_row(store, stem, path);
    if(!row) {
        // a name that is not utf8
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "A certificate whose name or path is not utf8, left out",
            "dir",          "%s", dir,
            NULL
        );
        return NULL;
    }

    struct stat st;
    if(stat(chain_path, &st) == 0 && S_ISREG(st.st_mode)) {
        json_object_set_new(row, "chain", json_true());
        json_object_set_new(row, "chain_path", json_string(chain_path));
    }

    if(stat(path, &st) != 0 || access(path, R_OK) != 0) {
        int errno_ = errno;
        json_object_set_new(row, "status", json_string("unreadable"));
        json_object_set_new(row, "error", json_string(strerror(errno_)));
        if(stat(key_path, &st) == 0) {
            json_object_set_new(row, "key_path", json_string(key_path));
        }
        return row;
    }
    json_object_set_new(row, "mtime", json_integer((json_int_t)st.st_mtime));

    json_t *jn_cert = ytls_read_cert_file(gobj, path, NULL);
    if(!jn_cert) {
        // Error already logged
        json_object_set_new(row, "status", json_string("invalid"));
        json_object_set_new(row, "error", json_string("no certificate in the file (see the log)"));
        if(stat(key_path, &st) == 0) {
            json_object_set_new(row, "key_path", json_string(key_path));
        }
        return row;
    }
    json_object_update(row, jn_cert);
    json_decref(jn_cert);

    json_int_t not_before = json_integer_value(json_object_get(row, "not_before"));
    json_int_t not_after = json_integer_value(json_object_get(row, "not_after"));
    json_int_t days_remaining = (not_after - (json_int_t)now) / 86400;
    json_object_set_new(row, "days_remaining", json_integer(days_remaining));
    json_object_set_new(row, "status", json_string(
        cert_status(not_before, not_after, days_remaining, now, warn_days)
    ));

    time_t t = (time_t)not_after;
    struct tm tm;
    char expires[32] = "";
    if(gmtime_r(&t, &tm)) {
        strftime(expires, sizeof(expires), "%Y-%m-%d", &tm);
    }
    json_object_set_new(row, "expires", json_string(expires));

    const char *subject = json_string_value(json_object_get(row, "subject"));
    const char *issuer = json_string_value(json_object_get(row, "issuer"));
    json_object_set_new(row, "self_signed", json_boolean(
        !empty_string(subject) && issuer && strcmp(subject, issuer) == 0
    ));

    set_key_of_row(gobj, row, key_path);
    return row;
}

/***************************************************************************
 *  The certificates of a directory
 ***************************************************************************/
PUBLIC json_t *certs_of_dir(
    hgobj gobj,
    const char *store,
    const char *dir,
    const char *key_dir,
    time_t now,
    json_int_t warn_days,
    char *why,
    size_t why_size
)
{
    DIR *d = opendir(dir);
    if(!d) {
        snprintf(why, why_size, "%s", strerror(errno));
        return NULL;
    }

    json_t *jn_names = json_array();
    struct dirent *de;
    while((de = readdir(d)) != NULL) {
        if(de->d_name[0] == '.' || !has_suffix(de->d_name, CERT_SUFFIX)) {
            continue;
        }
        insert_sorted(jn_names, de->d_name);
    }
    closedir(d);

    json_t *jn_rows = json_array();
    size_t idx;
    json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        char path[PATH_MAX];
        struct stat st;
        if(build_path(path, sizeof(path), dir, name, NULL) &&
                stat(path, &st) == 0 && !S_ISREG(st.st_mode)) {
            continue;   // a directory, a fifo: not a certificate file
        }
        json_t *row = cert_row(gobj, store, dir, key_dir, name, now, warn_days);
        if(row) {
            json_array_append_new(jn_rows, row);
        }
    }
    json_decref(jn_names);

    return jn_rows;
}

/***************************************************************************
 *  Every string of a json, as the keys of `jn_set`
 ***************************************************************************/
PRIVATE void collect_strings(json_t *jn, json_t *jn_set)
{
    if(json_is_string(jn)) {
        json_object_set_new(jn_set, json_string_value(jn), json_true());

    } else if(json_is_object(jn)) {
        const char *key;
        json_t *jn_value;
        json_object_foreach(jn, key, jn_value) {
            collect_strings(jn_value, jn_set);
        }

    } else if(json_is_array(jn)) {
        size_t idx;
        json_t *jn_value;
        json_array_foreach(jn, idx, jn_value) {
            collect_strings(jn_value, jn_set);
        }
    }
}

/***************************************************************************
 *  The users of the certificates
 ***************************************************************************/
PUBLIC void add_cert_users(
    json_t *jn_rows,        // not owned
    json_t *jn_config,      // not owned
    const char *user
)
{
    json_t *jn_set = json_object();
    collect_strings(jn_config, jn_set);

    const char *path_keys[] = {"path", "key_path", "chain_path", 0};

    size_t idx;
    json_t *row;
    json_array_foreach(jn_rows, idx, row) {
        BOOL used = FALSE;
        for(int i = 0; path_keys[i] && !used; i++) {
            const char *p = json_string_value(json_object_get(row, path_keys[i]));
            if(!empty_string(p) && json_object_get(jn_set, p)) {
                used = TRUE;
            }
        }
        if(!used) {
            continue;
        }
        json_t *jn_used_by = json_object_get(row, "used_by");
        BOOL already = FALSE;
        size_t iu;
        json_t *jn_user;
        json_array_foreach(jn_used_by, iu, jn_user) {
            if(strcmp(json_string_value(jn_user), user) == 0) {
                already = TRUE;
                break;
            }
        }
        if(!already) {
            json_array_append_new(jn_used_by, json_string(user));
        }
    }

    json_decref(jn_set);
}

/***************************************************************************
 *  `user` once in the used_by of `row`
 ***************************************************************************/
PRIVATE void add_user_once(json_t *row, const char *user)
{
    json_t *jn_used_by = json_object_get(row, "used_by");
    size_t iu;
    json_t *jn_user;
    json_array_foreach(jn_used_by, iu, jn_user) {
        if(strcmp(json_string_value(jn_user), user) == 0) {
            return;
        }
    }
    json_array_append_new(jn_used_by, json_string(user));
}

/***************************************************************************
 *  The certificates that a configuration names and that are not there
 ***************************************************************************/
PUBLIC void add_missing_certs(
    json_t *jn_rows,        // not owned
    json_t *jn_config,      // not owned
    const char *user,
    const char *store,
    const char *dir
)
{
    json_t *jn_set = json_object();
    collect_strings(jn_config, jn_set);

    size_t dir_len = strlen(dir);
    while(dir_len > 1 && dir[dir_len-1] == '/') {
        dir_len--;
    }

    const char *str;
    json_t *jn_value;
    json_object_foreach(jn_set, str, jn_value) {
        if(strncmp(str, dir, dir_len) != 0 || str[dir_len] != '/') {
            continue;
        }
        const char *name = str + dir_len + 1;
        if(!*name || strchr(name, '/') || name[0] == '.' || !has_suffix(name, CERT_SUFFIX)) {
            continue;   // a file of the top of the directory, *.crt
        }

        json_t *found = NULL;
        size_t idx;
        json_t *row;
        json_array_foreach(jn_rows, idx, row) {
            if(strcmp(json_string_value(json_object_get(row, "path")), str) == 0) {
                found = row;
                break;
            }
        }
        if(found) {
            if(strcmp(json_string_value(json_object_get(found, "status")), "missing") == 0) {
                add_user_once(found, user);
            }
            continue;   // a file of the directory: its row has its users
        }

        struct stat st;
        if(stat(str, &st) == 0 || errno != ENOENT) {
            continue;   // there (or not readable): certs_of_dir() said it
        }

        char stem[NAME_MAX + 1];
        snprintf(stem, sizeof(stem), "%.*s", (int)(strlen(name) - strlen(CERT_SUFFIX)), name);
        json_t *new_row = new_cert_row(store, stem, str);
        if(!new_row) {
            continue;   // not utf8: no row of a file that is not there
        }
        json_object_set_new(new_row, "status", json_string("missing"));
        json_object_set_new(new_row, "error", json_string("named by a configuration, not on disk"));
        add_user_once(new_row, user);
        json_array_append_new(jn_rows, new_row);
    }

    json_decref(jn_set);
}
