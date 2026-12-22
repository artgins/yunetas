/****************************************************************************
 *          store_path.c
 *
 *          The paths of /yuneta/store that delete-store and check-store
 *          take. See store_path.h.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>

#include "store_path.h"

/***************************************************************************
 *  `s` is `dir` or a path inside it (not a sibling with the same prefix)
 ***************************************************************************/
PRIVATE BOOL is_inside(const char *s, const char *dir, size_t dir_len)
{
    return strncmp(s, dir, dir_len) == 0 && (s[dir_len] == '/' || s[dir_len] == 0);
}

/***************************************************************************
 *  See store_path.h
 ***************************************************************************/
PUBLIC char *store_path_resolve(
    char *bf,
    size_t bfsize,
    const char *store_dir,
    const char *path,
    int min_depth,
    json_t **jn_comment
)
{
    *jn_comment = NULL;
    if(empty_string(path)) {
        *jn_comment = json_string("what path? path=<directory under the store>");
        return NULL;
    }

    size_t store_len = strlen(store_dir);
    while(store_len > 1 && store_dir[store_len - 1] == '/') {
        store_len--;
    }
    const char *rel = path;
    if(*path == '/') {
        if(!is_inside(path, store_dir, store_len)) {
            *jn_comment = json_sprintf("'%s' is not in %.*s", path, (int)store_len, store_dir);
            return NULL;
        }
        rel = path + store_len;
        while(*rel == '/') {
            rel++;
        }
    }

    char rel_copy[PATH_MAX];
    if(snprintf(rel_copy, sizeof(rel_copy), "%s", rel) >= (int)sizeof(rel_copy)) {
        *jn_comment = json_string("the path is too long");
        return NULL;
    }
    size_t len = strlen(rel_copy);
    while(len > 0 && rel_copy[len - 1] == '/') {
        rel_copy[--len] = 0;    // a trailing slash names the same directory
    }

    int depth = 0;
    const char *p = rel_copy;
    while(TRUE) {
        const char *q = strchr(p, '/');
        size_t l = q? (size_t)(q - p) : strlen(p);
        if(l == 0 || (l == 1 && p[0] == '.') || (l == 2 && p[0] == '.' && p[1] == '.')) {
            *jn_comment = json_sprintf("'%s': a segment of the path is empty, '.' or '..'", path);
            return NULL;
        }
        depth++;
        if(!q) {
            break;
        }
        p = q + 1;
    }
    if(depth < min_depth) {
        *jn_comment = json_sprintf(
            "'%s': %d level(s) below the store, it must be at least %d", path, depth, min_depth);
        return NULL;
    }

    char store_copy[PATH_MAX];
    snprintf(store_copy, sizeof(store_copy), "%.*s", (int)store_len, store_dir);
    if(!build_path(bf, bfsize, store_copy, rel_copy, NULL)) {
        // Error already logged
        *jn_comment = json_string("the path is too long");
        return NULL;
    }
    return bf;
}

/***************************************************************************
 *  See store_path.h
 ***************************************************************************/
PUBLIC int store_path_walk(
    const char *store_dir,
    const char *abs_path,
    json_t **jn_comment
)
{
    *jn_comment = NULL;
    size_t store_len = strlen(store_dir);
    while(store_len > 1 && store_dir[store_len - 1] == '/') {
        store_len--;
    }
    if(!is_inside(abs_path, store_dir, store_len)) {
        *jn_comment = json_sprintf("'%s' is not in %.*s", abs_path, (int)store_len, store_dir);
        return -1;
    }

    char cur[PATH_MAX];
    if(snprintf(cur, sizeof(cur), "%s", abs_path) >= (int)sizeof(cur)) {
        *jn_comment = json_string("the path is too long");
        return -1;
    }
    /*
     *  Each component below the store, from the top: the store itself may
     *  be a link (a /yuneta/store on another disk), what is below it not
     */
    size_t i = store_len;
    while(cur[i] == '/') {
        i++;
    }
    while(cur[i]) {
        char *slash = strchr(cur + i, '/');
        if(slash) {
            *slash = 0;
        }
        struct stat st;
        if(lstat(cur, &st) != 0) {
            if(errno == ENOENT) {
                return 1;
            }
            *jn_comment = json_sprintf("'%s': %s", cur, strerror(errno));
            return -1;
        }
        if(S_ISLNK(st.st_mode)) {
            *jn_comment = json_sprintf("'%s' is a symbolic link", cur);
            return -1;
        }
        if(!S_ISDIR(st.st_mode)) {
            *jn_comment = json_sprintf("'%s' is not a directory", cur);
            return -1;
        }
        if(!slash) {
            break;
        }
        *slash = '/';
        i = (size_t)(slash - cur) + 1;
    }
    return 0;
}

/***************************************************************************
 *  A segment that is the store of one yuno: "<role>^<name>" and then the
 *  end, '-', '.' or '_'
 ***************************************************************************/
PRIVATE BOOL segment_of_yuno(const char *seg, size_t seg_len, const char *role_name, size_t rn_len)
{
    if(seg_len < rn_len || strncmp(seg, role_name, rn_len) != 0) {
        return FALSE;
    }
    if(seg_len == rn_len) {
        return TRUE;
    }
    char c = seg[rn_len];
    return c == '-' || c == '.' || c == '_';
}

/***************************************************************************
 *  The realm id of a yuno record: a string, or the first of a list (the
 *  fkey of the agent's treedb), as an id or as "realms^<id>^yunos"
 ***************************************************************************/
PRIVATE void realm_of_yuno(json_t *jn_yuno, char *bf, size_t bfsize)
{
    *bf = 0;
    json_t *jn = json_object_get(jn_yuno, "realm_id");
    if(json_is_array(jn)) {
        jn = json_array_get(jn, 0);
    }
    const char *s = json_string_value(jn);
    if(empty_string(s)) {
        return;
    }
    const char *a = strchr(s, '^');
    if(!a) {
        snprintf(bf, bfsize, "%s", s);
        return;
    }
    a++;
    const char *b = strchr(a, '^');
    size_t l = b? (size_t)(b - a) : strlen(a);
    snprintf(bf, bfsize, "%.*s", (int)l, a);
}

/***************************************************************************
 *  See store_path.h
 ***************************************************************************/
PUBLIC BOOL store_path_is_reserved(const char *rel_path)
{
    static const char *reserved[] = {"agent", "certs", "packages", "backups", 0};
    const char *slash = strchr(rel_path, '/');
    size_t l = slash? (size_t)(slash - rel_path) : strlen(rel_path);
    for(int i = 0; reserved[i]; i++) {
        if(l == strlen(reserved[i]) && strncmp(rel_path, reserved[i], l) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The segment `n` (from 0) of a path: its start and length, or NULL
 ***************************************************************************/
PRIVATE const char *path_segment(const char *path, int n, size_t *len)
{
    const char *p = path;
    for(int i = 0; i < n && p; i++) {
        p = strchr(p, '/');
        if(p) {
            p++;
        }
    }
    if(!p || !*p) {
        return NULL;
    }
    const char *q = strchr(p, '/');
    *len = q? (size_t)(q - p) : strlen(p);
    return p;
}

/***************************************************************************
 *  See store_path.h
 ***************************************************************************/
PUBLIC json_t *store_path_owners(
    const char *rel_path,
    json_t *jn_yunos,
    json_t *jn_realm_owners
)
{
    json_t *jn_owners = json_array();
    size_t owner_len = 0, realm_seg_len = 0;
    const char *owner_seg = path_segment(rel_path, 1, &owner_len);
    const char *realm_seg = path_segment(rel_path, 2, &realm_seg_len);

    size_t idx;
    json_t *jn_yuno;
    json_array_foreach(jn_yunos, idx, jn_yuno) {
        char realm_id[NAME_MAX + 1];
        realm_of_yuno(jn_yuno, realm_id, sizeof(realm_id));
        const char *role = json_string_value(json_object_get(jn_yuno, "yuno_role"));
        const char *name = json_string_value(json_object_get(jn_yuno, "yuno_name"));
        char role_name[2 * NAME_MAX + 2] = "";
        if(!empty_string(role) && name) {
            snprintf(role_name, sizeof(role_name), "%s^%s", role, name);
        }
        size_t rn_len = strlen(role_name);

        /*
         *  The store of its realm: <service>/<owner>/<realm_id>/...
         */
        BOOL owns = FALSE;
        const char *realm_owner = empty_string(realm_id)? NULL :
            json_string_value(json_object_get(jn_realm_owners, realm_id));
        if(realm_seg && owner_seg && !empty_string(realm_owner) &&
                realm_seg_len == strlen(realm_id) && strncmp(realm_seg, realm_id, realm_seg_len) == 0 &&
                owner_len == strlen(realm_owner) && strncmp(owner_seg, realm_owner, owner_len) == 0) {
            owns = TRUE;
        }

        /*
         *  A store of its own, below the first level
         */
        for(int n = 1; !owns && rn_len > 0; n++) {
            size_t l;
            const char *seg = path_segment(rel_path, n, &l);
            if(!seg) {
                break;
            }
            owns = segment_of_yuno(seg, l, role_name, rn_len);
        }
        if(owns) {
            json_array_append(jn_owners, jn_yuno);
        }
    }
    return jn_owners;
}

/***************************************************************************
 *  The name of a process (its comm), "" when it cannot be read
 ***************************************************************************/
PRIVATE void process_name(const char *proc_dir, const char *spid, char *bf, size_t bfsize)
{
    *bf = 0;
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), proc_dir, spid, "comm", NULL)) {
        return; // Error already logged
    }
    FILE *fp = fopen(path, "r");
    if(!fp) {
        return; // the process ended
    }
    if(fgets(bf, (int)bfsize, fp)) {
        bf[strcspn(bf, "\n")] = 0;
    }
    fclose(fp);
}

/***************************************************************************
 *  See store_path.h
 ***************************************************************************/
PUBLIC json_t *store_path_open_by(
    const char *proc_dir,
    uid_t uid,
    const char *abs_path
)
{
    /*
     *  The links of /proc/<pid>/fd are real paths: with /yuneta/store a
     *  link to another disk, no one starts as abs_path does
     */
    char real_path[PATH_MAX];
    if(!realpath(abs_path, real_path)) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot resolve the path to look for its open files",
            "path",         "%s", abs_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return NULL;
    }
    json_t *jn_list = json_array();
    size_t real_len = strlen(real_path);

    DIR *dir = opendir(proc_dir);
    if(!dir) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot open the directory of the processes",
            "path",         "%s", proc_dir,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        JSON_DECREF(jn_list)
        return NULL;
    }
    struct dirent *dent;
    while((dent = readdir(dir))) {
        if(!isdigit((unsigned char)dent->d_name[0])) {
            continue;
        }
        char pid_path[PATH_MAX];
        if(!build_path(pid_path, sizeof(pid_path), proc_dir, dent->d_name, NULL)) {
            continue;   // Error already logged
        }
        struct stat st;
        if(stat(pid_path, &st) != 0 || st.st_uid != uid) {
            continue;   // ended, or another user's
        }
        char fd_path[PATH_MAX];
        if(!build_path(fd_path, sizeof(fd_path), pid_path, "fd", NULL)) {
            continue;   // Error already logged
        }
        DIR *fd_dir = opendir(fd_path);
        if(!fd_dir) {
            continue;   // ended meanwhile
        }
        struct dirent *fdent;
        while((fdent = readdir(fd_dir))) {
            if(!isdigit((unsigned char)fdent->d_name[0])) {
                continue;
            }
            char link_path[PATH_MAX];
            if(!build_path(link_path, sizeof(link_path), fd_path, fdent->d_name, NULL)) {
                continue;   // Error already logged
            }
            char target[PATH_MAX];
            ssize_t n = readlink(link_path, target, sizeof(target) - 1);
            if(n <= 0) {
                continue;   // closed meanwhile
            }
            target[n] = 0;
            if(strncmp(target, real_path, real_len) == 0 &&
                    (target[real_len] == '/' || target[real_len] == 0 || target[real_len] == ' ')) {
                char name[64];
                process_name(proc_dir, dent->d_name, name, sizeof(name));
                json_array_append_new(jn_list, json_pack("{s:i, s:s, s:s}",
                    "pid", atoi(dent->d_name),
                    "name", name,
                    "file", target
                ));
                break;  // one entry per process
            }
        }
        closedir(fd_dir);
    }
    closedir(dir);
    return jn_list;
}
