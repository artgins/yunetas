/****************************************************************************
 *          tr2_promotion.c
 *
 *          Replicas that take the place of their stores (tr2_replica.h), all of
 *          them or none. See DESIGN-live-replica.md §8.
 *
 *          The files, in the directory of a node:
 *
 *              .promotion.json             the renames, while they are done
 *              .promotion.moved            the same list, when all of them are done
 *              <name>/promoted.new         what promoted.json is going to be
 *              <name>/promoted.json        where the store is, and its instant
 *
 *          All that needs room in the disk is written before the first rename: a
 *          disk that is full can only stop it when nothing changed. A crash in the
 *          middle goes on at the next start with the list, and each step can be done two
 *          times. With .promotion.json a rename that fails takes all of them back. With
 *          .promotion.moved only the marks are left, and no store is moved: its yuno can
 *          be using it. The list has the names of the files that the keeper had beside each
 *          store, and only those are removed: a person can move a store back at any moment.
 *
 *          The calls block: some renames, and an fsync() of each directory.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <dirent.h>
#include <sys/stat.h>

#include <gobj.h>
#include <helpers.h>
#include <kwid.h>

#include "tr2_copy.h"
#include "tr2_ship_base.h"
#include "tr2_replica.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define PROMOTION_FILE      ".promotion.json"
#define PROMOTION_MOVED_FILE ".promotion.moved"
#define PROMOTION_NEW_FILE  ".promotion.new"
#define PROMOTED_FILE       "promoted.json"
#define PROMOTED_NEW_FILE   "promoted.new"

#define NO_PROMOTION        "The replicas are not promoted: nothing changed"




                    /***************************
                     *      Tools
                     ***************************/




PRIVATE const char *text_of(json_t *jn_row, const char *field)
{
    const char *text = json_string_value(json_object_get(jn_row, field));
    return text? text: "";
}

/***************************************************************************
 *  Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int sync_directory(const char *path)
{
    int fd = open(path, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(fd < 0) {
        return -1;
    }
    int ret = fsync(fd);
    int err = errno;
    close(fd);
    errno = err;
    return ret;
}

PRIVATE int parent_of(const char *path, char *parent, size_t size)
{
    const char *name = strrchr(path, '/');
    if(!name || name == path || (size_t)(name - path) >= size) {
        errno = EINVAL;
        return -1;
    }
    size_t len = (size_t)(name - path);
    memmove(parent, path, len);
    parent[len] = 0;
    return 0;
}

/***************************************************************************
 *  Make a directory, and take it to the disk. Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int make_directory(const char *path)
{
    char dir[PATH_MAX];
    if(is_directory(path)) {
        return 0;
    }
    if(mkrdir(path, KEPT_MODE_DIR) < 0) {
        return -1;
    }
    snprintf(dir, sizeof(dir), "%s", path);
    while(sync_directory(dir) == 0 && parent_of(dir, dir, sizeof(dir)) == 0) {
        // up to the first one that is not of this user: it was there
    }
    return 0;
}

/***************************************************************************
 *  A rename that a power cut does not undo. Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int rename_for_ever(const char *from, const char *to)
{
    char from_parent[PATH_MAX];
    char to_parent[PATH_MAX];
    if(parent_of(from, from_parent, sizeof(from_parent)) < 0 || parent_of(to, to_parent, sizeof(to_parent)) < 0 ||
            rename(from, to) < 0) {
        return -1;
    }
    return (sync_directory(to_parent) < 0 || sync_directory(from_parent) < 0)? -1: 0;
}

/***************************************************************************
 *  1: it is there, 0: it is not, -1: nobody can see it, with errno
 ***************************************************************************/
PRIVATE int is_there(const char *path)
{
    struct stat st;
    if(lstat(path, &st) == 0) {
        return 1;
    }
    return (errno == ENOENT || errno == ENOTDIR)? 0: -1;
}

/***************************************************************************
 *  <node_directory>/<name>/<file>
 ***************************************************************************/
PRIVATE int file_of(char *path, size_t size, const char *node_directory, const char *name, const char *file)
{
    char base[PATH_MAX];
    if(tr2_join_path(base, sizeof(base), node_directory, name) < 0) {
        return -1;
    }
    return tr2_join_path(path, size, base, file);
}

/***************************************************************************
 *  The list of a promotion that did not end. Return 1: it is in `path`, 0: there is none,
 *  -1: nobody can know, with errno
 ***************************************************************************/
PRIVATE int find_promotion(const char *node_directory, char *path, size_t size, BOOL *all_moved)
{
    const char *files[] = {PROMOTION_MOVED_FILE, PROMOTION_FILE};
    for(size_t i = 0; i < ARRAY_SIZE(files); i++) {
        int there = tr2_join_path(path, size, node_directory, files[i]) < 0? -1: is_there(path);
        if(there != 0) {
            *all_moved = i == 0? TRUE: FALSE;
            return there;
        }
    }
    return 0;
}

/***************************************************************************
 *  Return -1, with the cause in `why`
 ***************************************************************************/
PRIVATE int say_why(char *why, const char *msg, const char *path, int err)
{
    tr2_say_why(why, "%s: '%s'%s%s", msg, path, err? ": ": "", err? strerror(err): "");
    return -1;
}

PRIVATE void log_failed(hgobj gobj, const char *msg, const char *node_directory, const char *why)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", msg,
        "directory",    "%s", node_directory,
        "cause",        "%s", why,
        NULL
    );
}




                    /***************************
                     *      Can it be?
                     ***************************/




/***************************************************************************
 *  The nearest directory of a path that is there. Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int nearest_directory(const char *path, char *nearest, size_t size, struct stat *st)
{
    snprintf(nearest, size, "%s", path);
    while(1) {
        char *name = strrchr(nearest, '/');
        if(!name) {
            errno = ENOENT;
            return -1;
        }
        name[name == nearest? 1: 0] = 0;
        if(stat(nearest, st) == 0) {
            errno = ENOTDIR;
            return S_ISDIR(st->st_mode)? 0: -1;
        }
        if(errno != ENOENT || name == nearest) {
            return -1;
        }
    }
}

PRIVATE BOOL is_same_or_inside(const char *path, const char *directory)
{
    size_t len = strlen(directory);
    return (strncmp(path, directory, len) == 0 && (path[len] == 0 || path[len] == '/'))? TRUE: FALSE;
}

/***************************************************************************
 *  A path with no links in the part of it that is there. Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int real_place(const char *path, char *place, size_t size)
{
    char nearest[PATH_MAX];
    char real_nearest[PATH_MAX];
    struct stat st;
    if(nearest_directory(path, nearest, sizeof(nearest), &st) < 0 || !realpath(nearest, real_nearest)) {
        return -1;
    }
    const char *rest = path + strlen(nearest);
    return tr2_join_path(place, size, real_nearest, rest[0] == '/'? rest + 1: rest);
}

/***************************************************************************
 *  Is one of the two places the other one, or inside it?
 ***************************************************************************/
PRIVATE BOOL are_together(const char *path, const char *other)
{
    char place[PATH_MAX];
    char other_place[PATH_MAX];
    if(is_same_or_inside(path, other) || is_same_or_inside(other, path)) {
        return TRUE;
    }
    return (real_place(path, place, sizeof(place)) == 0 && real_place(other, other_place, sizeof(other_place)) == 0 &&
        (is_same_or_inside(place, other_place) || is_same_or_inside(other_place, place)))? TRUE: FALSE;
}

/***************************************************************************
 *  Is this SDK good to write that store?
 ***************************************************************************/
PRIVATE BOOL is_sdk_good(const char *tree, char *needed, size_t size)
{
    const char *fields[] = {"min_read_version", "min_write_version"};
    char path[PATH_MAX];
    BOOL good = TRUE;
    json_t *jn_marker = tr2_join_path(path, sizeof(path), tree, MIN_SDK_MARKER) == 0? tr2_read_json_file(path): NULL;
    for(size_t i = 0; i < ARRAY_SIZE(fields); i++) {
        const char *version = text_of(jn_marker, fields[i]);
        if(version[0] && version_cmp(YUNETA_VERSION, version) < 0) {
            snprintf(needed, size, "%s", version);
            good = FALSE;
        }
    }
    JSON_DECREF(jn_marker)
    return good;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC BOOL tr2_is_good_promoted_path(const char *path)
{
    return (path && path[0] == '/' && path[1] && strlen(path) < PATH_MAX && path[strlen(path) - 1] != '/' &&
        !strstr(path, "//") && !strstr(path, "/."))? TRUE: FALSE;
}

/***************************************************************************
 *  Is `directory`, with no links in it, inside a store?
 ***************************************************************************/
PRIVATE BOOL is_in_a_store(const char *directory)
{
    char above[PATH_MAX];
    char path[PATH_MAX];
    struct stat st;
    snprintf(above, sizeof(above), "%s", directory);
    while(above[0]) {
        if(tr2_join_path(path, sizeof(path), above, "__timeranger2__.json") == 0 && lstat(path, &st) == 0) {
            return TRUE;
        }
        *strrchr(above, '/') = 0;
    }
    return FALSE;
}

/***************************************************************************
 *  Return 0, or -1 with the cause in `why`
 ***************************************************************************/
PRIVATE int look_at_row(const char *node_directory, json_t *jn_replicas, int idx, char *why)
{
    json_t *jn_row = json_array_get(jn_replicas, (size_t)idx);
    const char *from = text_of(jn_row, "path");
    const char *to = text_of(jn_row, "promoted_path");
    char nearest[PATH_MAX];
    char replicas_directory[PATH_MAX];
    char real_nearest[PATH_MAX];
    char real_replicas[PATH_MAX];
    char needed[32];
    struct stat st;
    struct stat st_to;
    if(!to[0]) {
        return say_why(why, "the configuration does not say to which directory it goes", text_of(jn_row, "name"), 0);
    }
    if(!tr2_is_good_promoted_path(to)) {
        return say_why(why, "the directory where it goes is not a good absolute path", to, 0);
    }
    for(int i = 0; i < idx; i++) {
        const char *other = text_of(json_array_get(jn_replicas, (size_t)i), "promoted_path");
        if(other[0] && are_together(to, other)) {
            return say_why(why, "another replica goes to the same directory", other, 0);
        }
    }
    if(!from[0] || lstat(from, &st) < 0 || !S_ISDIR(st.st_mode)) {
        return say_why(why, "its files are not there", from, 0);
    }
    if(lstat(to, &st_to) == 0) {
        return say_why(why, "there is something in the directory where it goes", to, 0);
    }
    if(errno != ENOENT || nearest_directory(to, nearest, sizeof(nearest), &st_to) < 0) {
        return say_why(why, "the directory where it goes cannot be made", to, errno);
    }
    if(access(nearest, W_OK|X_OK) < 0) {
        return say_why(why, "the directory where it goes cannot be made", to, errno);
    }
    if(st.st_dev != st_to.st_dev) {
        return say_why(why, "the directory where it goes is in another filesystem", to, 0);
    }
    if(parent_of(node_directory, replicas_directory, sizeof(replicas_directory)) < 0 ||
            !realpath(nearest, real_nearest) || !realpath(replicas_directory, real_replicas)) {
        return say_why(why, "the directory where it goes cannot be looked at", to, errno);
    }
    if(is_same_or_inside(real_nearest, real_replicas)) {
        return say_why(why, "the directory where it goes is inside the one of the replicas", to, 0);
    }
    if(is_in_a_store(real_nearest)) {
        return say_why(why, "the directory where it goes is inside another store", to, 0);
    }
    if(!is_sdk_good(from, needed, sizeof(needed))) {
        return say_why(why, "this SDK is too old for that store, it needs", needed, 0);
    }
    return 0;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_look_at_promotion(const char *node_directory, json_t *jn_replicas)
{
    int bad = 0;
    BOOL all_moved;
    char path[PATH_MAX];
    int other = find_promotion(node_directory, path, sizeof(path), &all_moved);
    int err = errno;
    int idx; json_t *jn_row;
    json_array_foreach(jn_replicas, idx, jn_row) {
        char why[TR2_SHIP_WHY_SIZE] = "";
        if(!text_of(jn_row, "cause")[0]) {
            if(other != 0) {
                say_why(why, other > 0? "another promotion of replicas of its node did not end":
                    "nobody can see if another promotion of its node did not end", path, other > 0? 0: err);
            } else {
                look_at_row(node_directory, jn_replicas, idx, why);
            }
            if(why[0]) {
                json_object_set_new(jn_row, "cause", json_string(why));
            }
        }
        bad += text_of(jn_row, "cause")[0]? 1: 0;
    }
    return bad;
}




                    /***************************
                     *      The promotion
                     ***************************/




/***************************************************************************
 *  Return 0, or -1 with the cause in `why`: some of them can be in their places
 ***************************************************************************/
PRIVATE int move_all(json_t *jn_replicas, char *why)
{
    int idx; json_t *jn_row;
    json_array_foreach(jn_replicas, idx, jn_row) {
        const char *from = text_of(jn_row, "path");
        const char *to = text_of(jn_row, "promoted_path");
        char parent[PATH_MAX];
        int has_from = is_there(from);
        int has_to = has_from < 0? -1: is_there(to);
        if(has_to < 0) {
            return say_why(why, "nobody can see where it is", has_from < 0? from: to, errno);
        }
        if(has_from == has_to) {
            return say_why(why, has_to? "there is something in the directory where it goes": "its files are not there",
                has_to? to: from, 0);
        }
        if(has_to) {
            continue;
        }
        if(parent_of(to, parent, sizeof(parent)) < 0 || make_directory(parent) < 0) {
            return say_why(why, "the directory where it goes cannot be made", to, errno);
        }
        if(rename_for_ever(from, to) < 0) {
            return say_why(why, "it cannot be moved to its place", to, errno);
        }
    }
    return 0;
}

/***************************************************************************
 *  All of them, also the ones that an older try left in their places. Return FALSE
 *  (logged): one of them cannot go back
 ***************************************************************************/
PRIVATE BOOL move_all_back(hgobj gobj, json_t *jn_replicas)
{
    BOOL all = TRUE;
    for(size_t i = json_array_size(jn_replicas); i > 0; i--) {
        json_t *jn_row = json_array_get(jn_replicas, i - 1);
        const char *from = text_of(jn_row, "path");
        const char *to = text_of(jn_row, "promoted_path");
        int has_from = is_there(from);
        int has_to = has_from == 0? is_there(to): 0;
        if(has_from == 1) {
            continue;
        }
        if(has_from == 0 && has_to == 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "The files of a replica are not in its place, nor where it goes: somebody took them",
                "replica",      "%s", from,
                "promoted_path","%s", to,
                NULL
            );
            continue;   // nothing of it can go back, and the other ones do not wait for it
        }
        if(has_from < 0 || has_to < 0 || rename_for_ever(to, from) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "A replica cannot go back to its place: its promotion goes on by itself",
                "replica",      "%s", from,
                "promoted_path","%s", to,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            all = FALSE;
        }
    }
    return all;
}

/***************************************************************************
 *  All of them are in their places: from now nobody moves them back, because their yuno
 *  can be using them. Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int say_all_moved(const char *node_directory)
{
    char from[PATH_MAX];
    char to[PATH_MAX];
    if(tr2_join_path(from, sizeof(from), node_directory, PROMOTION_FILE) < 0 ||
            tr2_join_path(to, sizeof(to), node_directory, PROMOTION_MOVED_FILE) < 0) {
        return -1;
    }
    if(rename_for_ever(from, to) < 0) {
        int err = errno;
        if(is_there(to) != 1) {
            errno = err;
            return -1;
        }
        // only its fsync() failed: with the other name, the next start finds all of them in their places too
    }
    return 0;
}

/***************************************************************************
 *  What is in the directory of a replica, but its marks: [name], yours. NULL: nobody can see it, with errno.
 *  A name that cannot be in a json is "?"
 ***************************************************************************/
PRIVATE json_t *files_left_in(const char *base)
{
    DIR *dir = opendir(base);
    if(!dir) {
        return NULL;
    }
    json_t *jn_names = json_array();
    int err;
    while(1) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        err = errno;
        if(!entry) {
            break;
        }
        const char *file = entry->d_name;
        if(strcmp(file, ".") != 0 && strcmp(file, "..") != 0 && strcmp(file, COPY_OWNER) != 0 &&
                strcmp(file, PROMOTED_FILE) != 0 && strncmp(file, OLD_PREFIX, strlen(OLD_PREFIX)) != 0) {
            json_t *jn_file = json_string(file);
            json_array_append_new(jn_names, jn_file? jn_file: json_string("?"));
        }
    }
    closedir(dir);
    if(err) {
        JSON_DECREF(jn_names)
        errno = err;
    }
    return jn_names;
}

/***************************************************************************
 *  What the keeper had to make the replica: its logs, and the files beside its store. Its names
 *  in the directory of the replica, yours. NULL: nobody can see it, with errno. An older tree is not
 *  in it (the keeper takes them out before): a person can put the store in <older tree>/store
 ***************************************************************************/
PRIVATE json_t *files_of_keeper(const char *base, const char *store)
{
    char tree[PATH_MAX];
    char parent[PATH_MAX];
    struct stat st;
    struct stat st_base;
    if(parent_of(store, tree, sizeof(tree)) < 0 || parent_of(tree, parent, sizeof(parent)) < 0 ||
            stat(parent, &st) < 0 || stat(base, &st_base) < 0) {
        return NULL;
    }
    if(st.st_ino != st_base.st_ino || st.st_dev != st_base.st_dev) {
        errno = EINVAL;     // not <base>/<tree>/<store>: the store can be one of the names
        return NULL;
    }
    json_t *jn_names = files_left_in(base);
    json_t *jn_beside = jn_names? files_left_in(tree): NULL;
    json_t *jn_files = jn_beside? json_array(): NULL;
    const char *tree_name = strrchr(tree, '/') + 1;
    int idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        if(strncmp(name, TREE_PREFIX, strlen(TREE_PREFIX)) != 0 && strcmp(name, tree_name) != 0 &&
                strcmp(name, PROMOTED_NEW_FILE) != 0) {
            json_array_append(jn_files, jn_name);
        }
    }
    json_array_foreach(jn_beside, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        if(strcmp(name, strrchr(store, '/') + 1) != 0) {
            json_array_append_new(jn_files, json_sprintf("%s/%s", tree_name, name));
        }
    }
    int err = errno;
    JSON_DECREF(jn_names)
    JSON_DECREF(jn_beside)
    errno = err;
    return jn_files;
}

PRIVATE void log_not_taken_out(hgobj gobj, const char *base, const char *entry)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "Cannot take out what is left of a promoted replica: it keeps its disk",
        "directory",    "%s", base,
        "entry",        "%s", entry,
        "errno",        "%d", errno,
        "serrno",       "%s", strerror(errno),
        NULL
    );
}

/***************************************************************************
 *  Take out the files of the keeper, by their names in the list of the renames, and nothing more:
 *  what came later can be the store, that somebody moved back. The directories get the names that
 *  tr2_open_removal() removes. Return 0, or -1 (logged): some of them are still there
 ***************************************************************************/
PRIVATE int retire_files_of_keeper(hgobj gobj, const char *base, json_t *jn_row)
{
    char from[PATH_MAX];
    char to[PATH_MAX];
    char old[NAME_MAX + 1];
    struct stat st;
    int result = 0;
    int idx; json_t *jn_name;
    json_array_foreach(json_object_get(jn_row, "keeper_files"), idx, jn_name) {
        const char *file = json_string_value(jn_name);
        int ret = tr2_join_path(from, sizeof(from), base, file);
        if(ret == 0 && lstat(from, &st) < 0) {
            ret = errno == ENOENT || errno == ENOTDIR? 0: -1;       // an older try did it
        } else if(ret == 0 && !S_ISDIR(st.st_mode)) {
            ret = unlink(from);
        } else if(ret == 0) {
            snprintf(old, sizeof(old), OLD_PREFIX "promoted-%.200s", file);
            for(char *p = strchr(old, '/'); p; p = strchr(p, '/')) {
                *p = '-';
            }
            ret = tr2_join_path(to, sizeof(to), base, old) < 0? -1: rename(from, to);
        }
        if(ret < 0) {
            log_not_taken_out(gobj, base, file? file: "");
            result = -1;
        }
    }
    if(parent_of(text_of(jn_row, "path"), from, sizeof(from)) == 0 && strcmp(from, base) != 0 &&
            rmdir(from) < 0 && errno != ENOENT && errno != ENOTEMPTY && errno != EEXIST) {
        log_not_taken_out(gobj, base, from);
        result = -1;
    }
    return result;
}

/***************************************************************************
 *  The promotion is done all the same: its store can be here, and somebody has to look at it
 ***************************************************************************/
PRIVATE void say_what_is_left(hgobj gobj, const char *base, json_t *jn_row)
{
    json_t *jn_names = files_left_in(base);
    if(!jn_names) {
        log_not_taken_out(gobj, base, "");
    } else if(json_array_size(jn_names) > 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "The directory of a promoted replica has files that its keeper did not make: they stay",
            "directory",    "%s", base,
            "entry",        "%s", json_string_value(json_array_get(jn_names, 0)),
            "promoted_path","%s", text_of(jn_row, "promoted_path"),
            NULL
        );
    }
    JSON_DECREF(jn_names)
}

/***************************************************************************
 *  The list of the renames, and the marks that were not used. Return -1 (logged): the
 *  list is still there
 ***************************************************************************/
PRIVATE int forget_promotion(hgobj gobj, const char *node_directory, json_t *jn_replicas)
{
    const char *files[] = {PROMOTION_FILE, PROMOTION_MOVED_FILE, PROMOTION_NEW_FILE};
    char path[PATH_MAX];
    for(size_t i = 0; i < ARRAY_SIZE(files); i++) {
        struct stat st;
        BOOL has_path = tr2_join_path(path, sizeof(path), node_directory, files[i]) == 0? TRUE: FALSE;
        if(has_path && lstat(path, &st) < 0 && errno == ENOENT) {
            continue;   // a disk that is read only now says another thing in its unlink()
        }
        if(!has_path || unlink(path) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "The list of the renames of a promotion cannot be removed",
                "directory",    "%s", node_directory,
                "file",         "%s", files[i],
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            if(strcmp(files[i], PROMOTION_NEW_FILE) != 0) {
                return -1;
            }
        }
    }
    sync_directory(node_directory);
    int idx; json_t *jn_row;
    json_array_foreach(jn_replicas, idx, jn_row) {
        if(file_of(path, sizeof(path), node_directory, text_of(jn_row, "name"), PROMOTED_NEW_FILE) == 0) {
            unlink(path);
        }
    }
    return 0;
}

/***************************************************************************
 *  With its list in the disk. The stores in their places and a mark that cannot be made
 *  is PROMOTION_NO_MARK (logged). Each one but PROMOTION_DONE has the cause in `why`
 ***************************************************************************/
typedef enum {
    PROMOTION_DONE = 0,
    PROMOTION_UNDONE,
    PROMOTION_CUT,          // some stores are in their places, or its list stays: it goes on
    PROMOTION_NO_MARK
} promotion_t;

PRIVATE promotion_t do_promotion(
    hgobj gobj,
    const char *node_directory,
    json_t *jn_replicas,
    BOOL all_moved,
    char *why
)
{
    if(!all_moved) {
        int ret = move_all(jn_replicas, why);
        if(ret == 0 && say_all_moved(node_directory) < 0) {
            ret = say_why(why, "it cannot be written that they are in their places", node_directory, errno);
        }
        if(ret < 0) {
            return (move_all_back(gobj, jn_replicas) && forget_promotion(gobj, node_directory, jn_replicas) == 0)?
                PROMOTION_UNDONE: PROMOTION_CUT;
        }
    }

    int failed = 0;
    int idx; json_t *jn_row;
    json_array_foreach(jn_replicas, idx, jn_row) {
        const char *name = text_of(jn_row, "name");
        const char *path = text_of(jn_row, "path");
        const char *promoted_path = text_of(jn_row, "promoted_path");
        char base[PATH_MAX];
        char from[PATH_MAX];
        char to[PATH_MAX];
        struct stat st;
        BOOL has_paths = (tr2_join_path(base, sizeof(base), node_directory, name) == 0 &&
            tr2_join_path(from, sizeof(from), base, PROMOTED_NEW_FILE) == 0 &&
            tr2_join_path(to, sizeof(to), base, PROMOTED_FILE) == 0)? TRUE: FALSE;
        if(is_there(path) == 1 && (is_there(promoted_path) == 0 || rmdir(promoted_path) == 0)) {   // rmdir(): it was empty
            say_why(why, "a store is in the directory of its replica again: move it to its place", promoted_path, 0);
            log_failed(gobj, "A promoted store is not in its place: its promotion does not go on", node_directory, why);
            failed++;
            continue;
        }
        BOOL retired = (has_paths &&
            retire_files_of_keeper(gobj, base, jn_row) == 0)? TRUE: FALSE;      // before the mark, that takes it to the disk too
        if(has_paths && lstat(to, &st) == 0) {
            if(retired) {
                say_what_is_left(gobj, base, jn_row);
            }
            continue;
        }
        if(!has_paths || rename_for_ever(from, to) < 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "The mark of a promoted replica cannot be made: it is tried again",
                "directory",    "%s", node_directory,
                "replica",      "%s", name,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
            if(failed == 0) {
                say_why(why, "the stores are in their places, but the mark of a promoted replica cannot be made", node_directory, 0);
            }
            failed++;
            continue;
        }
        if(retired) {
            say_what_is_left(gobj, base, jn_row);
        }
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "A replica has the place of its store now",
            "directory",    "%s", node_directory,
            "replica",      "%s", name,
            "promoted_path","%s", promoted_path,
            NULL
        );
    }
    if(failed > 0) {
        return PROMOTION_NO_MARK;
    }
    forget_promotion(gobj, node_directory, NULL);   // Error already logged. With the marks, its list does nothing more
    return PROMOTION_DONE;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_promote_replicas(hgobj gobj, const char *node_directory, json_t *jn_replicas, char *why)
{
    char path[PATH_MAX];
    char new_path[PATH_MAX];
    int idx; json_t *jn_row;
    why[0] = 0;
    if(tr2_look_at_promotion(node_directory, jn_replicas) > 0) {
        json_array_foreach(jn_replicas, idx, jn_row) {
            if(text_of(jn_row, "cause")[0]) {
                tr2_say_why(why, "%s: %s", text_of(jn_row, "name"), text_of(jn_row, "cause"));
                break;
            }
        }
        log_failed(gobj, NO_PROMOTION, node_directory, why);
        return -1;
    }

    /*
     *  What needs room in the disk
     */
    int ret = 0;
    promotion_t promotion = PROMOTION_UNDONE;
    json_int_t now = (json_int_t)time_in_seconds();
    json_t *jn_renames = json_array();
    json_array_foreach(jn_replicas, idx, jn_row) {
        const char *name = text_of(jn_row, "name");
        json_t *jn_promoted = json_pack("{s:s, s:I, s:s, s:O?, s:O?, s:O?, s:O?}",
            "promoted_path", text_of(jn_row, "promoted_path"),
            "promoted_t", now,
            "origin", text_of(jn_row, "origin"),
            "epoch", json_object_get(jn_row, "epoch"),
            "round", json_object_get(jn_row, "round"),
            "t", json_object_get(jn_row, "t"),
            "encrypted", json_object_get(jn_row, "encrypted")
        );
        if(ret == 0 && (file_of(path, sizeof(path), node_directory, name, PROMOTED_NEW_FILE) < 0 ||
                (unlink(path) < 0 && errno != ENOENT) ||
                tr2_write_json_file(path, jn_promoted, KEPT_MODE_FILE, TRUE) < 0)) {
            ret = say_why(why, "it cannot be written where the replica is", path, errno);
        }
        JSON_DECREF(jn_promoted)
        json_t *jn_files = tr2_join_path(path, sizeof(path), node_directory, name) < 0? NULL:
            files_of_keeper(path, text_of(jn_row, "path"));
        if(ret == 0 && !jn_files) {
            ret = say_why(why, "its directory cannot be read", path, errno);
        }
        json_array_append_new(jn_renames, json_pack("{s:s, s:s, s:s, s:o}",
            "name", name,
            "path", text_of(jn_row, "path"),
            "promoted_path", text_of(jn_row, "promoted_path"),
            "keeper_files", jn_files? jn_files: json_array()
        ));
    }
    json_t *jn_promotion = json_pack("{s:I, s:O}", "t", now, "replicas", jn_renames);
    if(ret == 0 && (tr2_join_path(path, sizeof(path), node_directory, PROMOTION_FILE) < 0 ||
            tr2_join_path(new_path, sizeof(new_path), node_directory, PROMOTION_NEW_FILE) < 0 ||
            (unlink(new_path) < 0 && errno != ENOENT) ||
            tr2_write_json_file(new_path, jn_promotion, KEPT_MODE_FILE, TRUE) < 0 ||
            rename_for_ever(new_path, path) < 0)) {
        ret = say_why(why, "it cannot be written where the replicas are", node_directory, errno);
    }
    JSON_DECREF(jn_promotion)
    if(ret == 0) {
        promotion = do_promotion(gobj, node_directory, jn_renames, FALSE, why);
    } else if(forget_promotion(gobj, node_directory, jn_renames) < 0) {
        promotion = PROMOTION_CUT;
    }
    JSON_DECREF(jn_renames)
    if(promotion == PROMOTION_UNDONE) {
        log_failed(gobj, NO_PROMOTION, node_directory, why);
    } else if(promotion == PROMOTION_CUT) {
        char cause[TR2_SHIP_WHY_SIZE];
        snprintf(cause, sizeof(cause), "%s", why);
        tr2_say_why(why, "it is cut in the middle, and it goes on by itself: %s", cause);
        log_failed(gobj, "The promotion of the replicas is cut in the middle: it goes on by itself", node_directory, why);
    }
    return (promotion == PROMOTION_UNDONE || promotion == PROMOTION_CUT)? -1: 0;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_go_on_with_promotion(hgobj gobj, const char *node_directory, json_t *jn_names, char *why)
{
    char path[PATH_MAX];
    BOOL all_moved = FALSE;
    promotion_t promotion = PROMOTION_CUT;
    json_t *jn_promotion = NULL;
    why[0] = 0;
    int there = find_promotion(node_directory, path, sizeof(path), &all_moved);
    if(there == 0) {
        return 0;
    }
    if(there < 0) {
        say_why(why, "nobody can see if there is a list of renames", path, errno);
    } else {
        jn_promotion = tr2_read_json_file(path);
        if(!jn_promotion && errno != EBADMSG) {
            say_why(why, "the list of its renames cannot be read", path, errno);
        }
    }
    json_t *jn_renames = json_object_get(jn_promotion, "replicas");
    BOOL good = json_array_size(jn_renames) > 0? TRUE: FALSE;
    int idx; json_t *jn_row;
    json_array_foreach(jn_renames, idx, jn_row) {
        if(!tr2_is_plain_name(text_of(jn_row, "name")) || text_of(jn_row, "path")[0] != '/' ||
                text_of(jn_row, "promoted_path")[0] != '/') {
            good = FALSE;
        }
    }
    if(good) {
        json_array_foreach(jn_renames, idx, jn_row) {
            json_array_append(jn_names, json_object_get(jn_row, "name"));
        }
        promotion = do_promotion(gobj, node_directory, jn_renames, all_moved, why);
    } else if(!why[0]) {
        say_why(why, "the list of its renames is damaged", path, 0);
    }
    JSON_DECREF(jn_promotion)
    if(promotion == PROMOTION_DONE) {
        return 1;
    }
    log_failed(gobj, promotion == PROMOTION_UNDONE? NO_PROMOTION: "A promotion that a stop cut cannot go on",
        node_directory, why);
    return promotion == PROMOTION_UNDONE? 0: -1;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_promoted_replica(const char *node_directory, const char *name)
{
    char path[PATH_MAX];
    int there = (!tr2_is_plain_name(name) || file_of(path, sizeof(path), node_directory, name, PROMOTED_FILE) < 0)? 0:
        is_there(path);
    if(there <= 0) {
        errno = there < 0? errno: 0;
        return NULL;
    }
    json_t *jn_promoted = tr2_read_json_file(path);
    if(!json_is_object(jn_promoted)) {
        JSON_DECREF(jn_promoted)
        jn_promoted = json_object();    // damaged: it is promoted all the same
    }
    json_t *jn_names = tr2_join_path(path, sizeof(path), node_directory, name) == 0? files_left_in(path): NULL;
    json_object_set_new(jn_promoted, "files_left", json_boolean(!jn_names || json_array_size(jn_names) > 0));
    JSON_DECREF(jn_names)
    return jn_promoted;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_delete_replica(hgobj gobj, const char *node_directory, const char *name)
{
    char from[PATH_MAX];
    char to[PATH_MAX];
    char old[NAME_MAX];
    BOOL all_moved;
    snprintf(old, sizeof(old), OLD_PREFIX "%llu-%d",
        (unsigned long long)time_in_milliseconds_monotonic(), (int)getpid());
    int promotion = find_promotion(node_directory, from, sizeof(from), &all_moved);
    if(promotion > 0) {
        errno = EBUSY;      // its mark can be the next step of that promotion
    }
    if(promotion != 0 || !tr2_is_plain_name(name) || tr2_join_path(from, sizeof(from), node_directory, name) < 0 ||
            tr2_join_path(to, sizeof(to), node_directory, old) < 0 || rename_for_ever(from, to) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot delete a replica",
            "directory",    "%s", node_directory,
            "replica",      "%s", name,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return -1;
    }
    return 0;
}
