/****************************************************************************
 *          key_copies.c
 *
 *          The safe copies of the files of keys of the node, and the copies
 *          that this node keeps for other nodes (see key_copies.h)
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <limits.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include "key_copies.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define COPIES_DIR          ".copies"
#define HELD_DIR            ".held"
#define ASK_AGAIN           (24*60*60)      // seconds: a copy is asked for again
#define TRUST_COPY          (3*24*60*60)    // seconds: a copy that its holder did not confirm for so long is not safe
#define MAX_RETRY           (60*60*1000)    // milliseconds: the longest wait of a holder
#define ID_SIZE             (NAME_MAX*2 + 2)
#define MAX_IDS_SAID        5               // names of files in a row of key_copies_names()
#define TMP_NAME            ".tmp"          // of the file that save_json() writes: one is left by a power cut

/***************************************************************
 *              Structures
 ***************************************************************/
struct key_copies_s {
    hgobj gobj;
    char keys_dir[PATH_MAX];
    uint64_t retry_ms;
    json_t *records;    // {id: record}, id "<name>/<group>": neither can have a '/'
    BOOL records_loaded;    // the ones of the disk
    dev_t records_dev;      // the directory of keys that the records are of
    ino_t records_ino;
    BOOL not_saved_said;    // that they are not saved in another one, since the last look
    char not_loaded[PATH_MAX];  // what the last load could not read
    json_t *queues;     // {holder: {id: true}}: the copies to make
    json_t *waits;      // {holder: {until, wait, why, id, wrapped_for}}: its last copy was not made
    json_t *sent;       // {holder, node_id, id, fingerprint, wrapped_for, until}: waits for its answer
    uint64_t t_ask_again;
    uint64_t t_trust_ends;  // the first copy that is not safe any more, if nobody confirms it
    json_t *held_count; // {node_id: copies kept}
    dev_t held_dev;     // the directory of keys where they were counted
    ino_t held_ino;
    json_t *bad_names;  // {file: files of keys}: what the last look took no copy of, a directory of groups counts its files
    /*
     *  What the last look could not read, {id: {path, errno}}: id "" the directory of
     *  the keys, "<name>" the ones of the groups of a store, else the id of
     *  a file. What is known of them is of before.
     */
    json_t *not_read;
    json_t *not_read_before;    // during a look, the one of the look before: said
    json_t *groups_dirs;        // the directories of groups that the last look read, NULL: it did not read theirs
    json_t *by_command; // {id: directory}: deleted by a command, and their records do not say it yet
};

PRIVATE int save_record(key_copies_t *kc, json_t *jn_record, BOOL sync);

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *text_of(json_t *jn, const char *key)
{
    const char *text = json_string_value(json_object_get(jn, key));
    return text? text : "";
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_int_t int_of(json_t *jn, const char *key)
{
    return json_integer_value(json_object_get(jn, key));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *id_of(const char *name, const char *group, char *bf, size_t bfsize)
{
    snprintf(bf, bfsize, "%s/%s", name, group);
    return bf;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL key_plain_name_ok(const char *name)
{
    if(empty_string(name) || name[0] == '.' || strlen(name) > 100) {
        return FALSE;
    }
    for(const char *p = name; *p; p++) {
        if(!(isalnum((unsigned char)*p) || *p == '.' || *p == '_' || *p == '-')) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL keys_names_ok(const char *name, const char *group)
{
    return key_plain_name_ok(name) && (empty_string(group) || tranger2_group_name_ok(group));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL fingerprint_ok(const char *fingerprint)
{
    size_t len = strlen(fingerprint);
    return len == 32 && strspn(fingerprint, "0123456789abcdef") == len;
}

/***************************************************************************
 *  The fingerprint that a person writes: in capitals it is the same
 ***************************************************************************/
PRIVATE const char *lower_fingerprint(const char *fingerprint, char *bf, size_t bfsize)
{
    snprintf(bf, bfsize, "%s", fingerprint? fingerprint : "");
    for(char *p = bf; *p; p++) {
        *p = (char)tolower((unsigned char)*p);
    }
    return bf;
}

/***************************************************************************
 *  A name of the disk as a json string, yours. One that is not UTF-8 has
 *  '?' in the bytes that are not ASCII: no command takes it, and it is said.
 ***************************************************************************/
PRIVATE json_t *name_of_disk(const char *filename, size_t len)
{
    json_t *jn_name = json_stringn(filename, len);
    if(jn_name) {
        return jn_name;
    }
    char name[NAME_MAX + 1];
    snprintf(name, sizeof(name), "%.*s", (int)len, filename);
    for(char *p = name; *p; p++) {
        if((unsigned char)*p >= 0x80) {
            *p = '?';
        }
    }
    return json_string(name);
}

/***************************************************************************
 *  Something that the look cannot read: what is known of it stays
 ***************************************************************************/
PRIVATE void note_not_read(key_copies_t *kc, const char *id, const char *path, int err)
{
    json_object_set_new(kc->not_read, id, json_pack("{s:s, s:i}",
        "path", path,
        "errno", err
    ));
}

/***************************************************************************
 *  A file of keys whose name is there, and nobody can read it. If its record
 *  says that it was deleted, it is back, and its copies are not to be deleted.
 *  `changed`: it is another one than its record says. In both cases nobody
 *  sees which keys it has: its record has no stamp until it is read.
 ***************************************************************************/
PRIVATE void note_file_not_read(key_copies_t *kc, const char *id, const char *path, int err, BOOL changed)
{
    json_t *jn_record = json_object_get(kc->records, id);
    json_object_del(jn_record, "by_command");
    if(int_of(jn_record, "deleted_t") > 0 || (changed && json_object_get(jn_record, "stamp"))) {
        json_object_set_new(jn_record, "deleted_t", json_integer(0));
        json_object_del(jn_record, "stamp");
        save_record(kc, jn_record, FALSE);  // Error already logged
    }
    note_not_read(kc, id, path, err);
}

/***************************************************************************
 *  Could the last look not see this file, or (`group` NULL) the directory of
 *  the groups of that store?
 ***************************************************************************/
PRIVATE BOOL is_not_read(key_copies_t *kc, const char *name, const char *group)
{
    char id[ID_SIZE];
    if(json_object_get(kc->not_read, "")) {
        return TRUE;
    }
    BOOL of_groups = !group || group[0];
    if(of_groups && json_object_get(kc->not_read, name)) {
        return TRUE;
    }
    return group && json_object_get(kc->not_read, id_of(name, group, id, sizeof(id)))? TRUE : FALSE;
}

/***************************************************************************
 *  The keys that a file has now, "" when it is not there, when it does not
 *  load, or when it changed and nobody can read it (no stamp): a copy of the
 *  ones of before is not a copy of it.
 ***************************************************************************/
PRIVATE const char *fingerprint_of_now(json_t *jn_record)
{
    if(int_of(jn_record, "deleted_t") > 0 || empty_string(text_of(jn_record, "stamp"))) {
        return "";
    }
    return text_of(jn_record, "fingerprint");
}

/***************************************************************************
 *  What this look could not read and the one before did, in one ERROR: a
 *  directory with no permission can have thousands of files
 ***************************************************************************/
PRIVATE void say_not_read_now(key_copies_t *kc)
{
    int files = 0;
    json_t *jn_first = NULL;
    const char *id; json_t *jn_not_read;
    json_object_foreach(kc->not_read, id, jn_not_read) {
        if(!json_object_get(kc->not_read_before, id)) {
            files++;
            jn_first = jn_first? jn_first : jn_not_read;
        }
    }
    if(jn_first) {
        gobj_log_error(kc->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read files of keys of the stores: no copy of them goes until they are read",
            "path",         "%s", text_of(jn_first, "path"),
            "files",        "%d", files,
            "errno",        "%d", (int)int_of(jn_first, "errno"),
            "serrno",       "%s", strerror((int)int_of(jn_first, "errno")),
            NULL
        );
    }
}

/***************************************************************************
 *  Something of the directories of the copies that cannot be read, the last
 *  errno says why
 ***************************************************************************/
PRIVATE void say_dir_not_read(hgobj gobj, const char *path)
{
    int err = errno;
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "Cannot read a directory of the keys of the stores",
        "path",         "%s", path,
        "errno",        "%d", err,
        "serrno",       "%s", strerror(err),
        NULL
    );
}

/***************************************************************************
 *  stat(): 1 it is there, 0 it is not, -1 nobody knows (errno). A directory
 *  with `r` and no `x` says its names and nothing of its files, and a link, the
 *  path or a directory of it, can go to a disk that is not mounted: they are
 *  not files deleted.
 ***************************************************************************/
PRIVATE int look_at_path(const char *path, struct stat *st)
{
    if(stat(path, st) == 0) {
        return 1;
    }
    int err = errno;
    if(err != ENOENT && err != ENOTDIR) {
        return -1;
    }

    /*
     *  The nearest directory of the path that has a name in the disk: if it is
     *  there, the next name is not in it. If it is not, it is a link, and with
     *  a file in its place nobody knows either.
     */
    char up[PATH_MAX];
    snprintf(up, sizeof(up), "%s", path);
    BOOL itself = TRUE;
    while(lstat(up, st) < 0) {
        if(errno != ENOENT && errno != ENOTDIR) {
            return -1;
        }
        char *slash = strrchr(up, '/');
        if(!slash || slash == up) {
            return 0;
        }
        *slash = 0;
        itself = FALSE;
    }
    if(!itself && stat(up, st) == 0 && S_ISDIR(st->st_mode)) {
        return 0;
    }
    errno = err;
    return -1;
}

/***************************************************************************
 *  The names in a directory that end in `suffix`, without it: the files, or
 *  the directories. An empty list when there is no directory, NULL when it
 *  cannot be read whole (logged). A link to a directory that is not there (a
 *  disk that is not mounted) cannot be read. Yours.
 *  With `jn_unknown` nothing is logged: it gets {name: errno} of the ones that
 *  nobody knows what they are, and the others are read, and {"": errno} of the
 *  directory when the return is NULL.
 ***************************************************************************/
PRIVATE json_t *read_names(hgobj gobj, const char *dir, const char *suffix, BOOL directories, json_t *jn_unknown)
{
    DIR *dp = opendir(dir);
    if(!dp) {
        struct stat st;
        int err = errno;
        if(look_at_path(dir, &st) == 0) {
            return json_array();
        }
        errno = err;
        if(jn_unknown) {
            json_object_set_new(jn_unknown, "", json_integer(errno));
        } else {
            say_dir_not_read(gobj, dir);
        }
        return NULL;
    }
    size_t suffix_len = strlen(suffix);
    json_t *jn_names = json_array();
    struct dirent *entry;
    while((errno = 0, entry = readdir(dp)) != NULL) {
        const char *filename = entry->d_name;
        size_t len = strlen(filename);
        if(filename[0] == '.' || len <= suffix_len ||
                strcmp(filename + len - suffix_len, suffix) != 0) {
            continue;
        }
        char path[PATH_MAX];
        if(!build_path(path, sizeof(path), dir, filename, NULL)) {
            continue;   // Error already logged
        }
        struct stat st;
        int there = look_at_path(path, &st);
        if(there < 0 && jn_unknown) {
            int err = errno;
            json_t *jn_name = name_of_disk(filename, len - suffix_len);
            json_object_set_new(jn_unknown, json_string_value(jn_name), json_integer(err));
            JSON_DECREF(jn_name)
        } else if(there < 0) {
            say_dir_not_read(gobj, path);
            JSON_DECREF(jn_names)
            closedir(dp);
            return NULL;
        } else if(there && (directories? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode))) {
            json_array_append_new(jn_names, name_of_disk(filename, len - suffix_len));
        }
    }
    if(errno != 0) {
        if(jn_unknown) {
            json_object_set_new(jn_unknown, "", json_integer(errno));
        } else {
            say_dir_not_read(gobj, dir);
        }
        JSON_DECREF(jn_names)
    }
    closedir(dp);
    return jn_names;
}

/***************************************************************************
 *  read_names() of the copies: with one that nobody knows what it is, NULL
 ***************************************************************************/
PRIVATE json_t *names_in(hgobj gobj, const char *dir, const char *suffix, BOOL directories)
{
    return read_names(gobj, dir, suffix, directories, NULL);
}

/***************************************************************************
 *  The path of a directory in another one, a json string (yours), NULL
 *  (logged) when it does not fit
 ***************************************************************************/
PRIVATE json_t *subdir_path(const char *dir, const char *name, const char *suffix)
{
    char dirname[NAME_MAX + 1];
    char path[PATH_MAX];
    snprintf(dirname, sizeof(dirname), "%s%s", name, suffix);
    if(!build_path(path, sizeof(path), dir, dirname, NULL)) {
        return NULL;    // Error already logged
    }
    return json_string(path);
}

/***************************************************************************
 *  Write a json in a file of the owner alone, in one step: it is there
 *  whole, or it is as it was. With `sync` it is in the disk at the return,
 *  what costs some milliseconds. Return 0 or -1 (logged).
 ***************************************************************************/
PRIVATE int save_json(hgobj gobj, const char *dir, const char *filename, json_t *jn, BOOL sync)
{
    char path[PATH_MAX];
    char tmp[PATH_MAX];
    if(!build_path(path, sizeof(path), dir, filename, NULL) ||
            !build_path(tmp, sizeof(tmp), dir, TMP_NAME, NULL) ||
            mkrdir(dir, 0700) < 0) {
        return -1;  // Error already logged
    }

    char *text = json2uglystr(jn);
    size_t len = text? strlen(text) : 0;
    int fd = text? open(tmp, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW, 0600) : -1;
    size_t done = 0;
    while(fd >= 0 && done < len) {
        ssize_t w = write(fd, text + done, len - done);
        if(w < 0) {
            if(errno == EINTR) {
                continue;
            }
            break;
        }
        done += (size_t)w;
    }
    BOOL good = fd >= 0 && done == len && (!sync || fsync(fd) == 0) && rename(tmp, path) == 0;
    int err = errno;
    if(fd >= 0) {
        close(fd);
    }
    GBMEM_FREE(text)
    if(good && sync) {
        /*
         *  The name too: "kept" is said to another node, that relies on it
         */
        int dir_fd = open(dir, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        good = dir_fd >= 0 && fsync(dir_fd) == 0;
        err = errno;
        if(dir_fd >= 0) {
            close(dir_fd);
        }
    } else if(!good && fd >= 0) {
        unlink(tmp);
    }
    if(!good) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write a file of the copies of the keys",
            "path",         "%s", path,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        return -1;
    }
    return 0;
}




                    /***************************
                     *  The keys of this node
                     ***************************/




/***************************************************************************
 *  The path of a file of keys, ended in `suffix` (".keys", ".gone")
 ***************************************************************************/
PRIVATE char *keys_path(
    key_copies_t *kc,
    const char *name,
    const char *group,
    const char *suffix,
    char *bf,
    size_t bfsize
)
{
    char filename[NAME_MAX + 1];
    char dirname[NAME_MAX + 1];
    if(empty_string(group)) {
        snprintf(filename, sizeof(filename), "%s%s", name, suffix);
        return build_path(bf, bfsize, kc->keys_dir, filename, NULL);
    }
    snprintf(dirname, sizeof(dirname), "%s.groups", name);
    snprintf(filename, sizeof(filename), "%s%s", group, suffix);
    return build_path(bf, bfsize, kc->keys_dir, dirname, filename, NULL);
}

/***************************************************************************
 *  The directory and the file name of a record
 ***************************************************************************/
PRIVATE int record_place(
    key_copies_t *kc,
    const char *name,
    const char *group,
    char *dir,
    size_t dir_size,
    char *filename,
    size_t filename_size
)
{
    char dirname[NAME_MAX + 1];
    snprintf(dirname, sizeof(dirname), "%s.groups", name);
    snprintf(filename, filename_size, "%s.json", empty_string(group)? name : group);
    if(!build_path(dir, dir_size, kc->keys_dir, COPIES_DIR, empty_string(group)? NULL : dirname, NULL)) {
        return -1;  // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  With no `sync`: a node can have thousands of files of keys, and a record
 *  that a power cut takes is made again from its file and its holders. What
 *  a person said is in no other place, so nothing is written over the records
 *  of a directory that was not read (a disk was mounted since the last look).
 ***************************************************************************/
PRIVATE int save_record(key_copies_t *kc, json_t *jn_record, BOOL sync)
{
    struct stat st;
    if(look_at_path(kc->keys_dir, &st) > 0 &&
            (st.st_dev != kc->records_dev || st.st_ino != kc->records_ino)) {
        if(!kc->not_saved_said) {
            kc->not_saved_said = TRUE;
            gobj_log_warning(kc->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "The directory of the keys of the stores is another one, and it is not read yet: nothing is written there",
                "keys_dir",     "%s", kc->keys_dir,
                NULL
            );
        }
        return -1;
    }
    char dir[PATH_MAX];
    char filename[NAME_MAX + 1];
    if(record_place(kc, text_of(jn_record, "name"), text_of(jn_record, "group"),
            dir, sizeof(dir), filename, sizeof(filename)) < 0) {
        return -1;  // Error already logged
    }
    return save_json(kc->gobj, dir, filename, jn_record, sync);
}

/***************************************************************************
 *  The record of keys that are no more, and nobody has a copy of
 ***************************************************************************/
PRIVATE void forget_record(key_copies_t *kc, const char *id)
{
    json_t *jn_record = json_object_get(kc->records, id);
    char dir[PATH_MAX];
    char filename[NAME_MAX + 1];
    char path[PATH_MAX];
    if(record_place(kc, text_of(jn_record, "name"), text_of(jn_record, "group"),
                dir, sizeof(dir), filename, sizeof(filename)) == 0 &&
            build_path(path, sizeof(path), dir, filename, NULL) &&
            unlink(path) < 0 && errno != ENOENT) {
        gobj_log_error(kc->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot delete the record of the copies of some keys",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    json_object_del(kc->records, id);
}

/***************************************************************************
 *  The names in a directory of the records, NULL when one of them, or the
 *  directory, cannot be read (errno and `not_loaded`, not logged). Yours.
 ***************************************************************************/
PRIVATE json_t *names_of_records(key_copies_t *kc, const char *dir, const char *suffix, BOOL directories)
{
    json_t *jn_unknown = json_object();
    json_t *jn_names = read_names(kc->gobj, dir, suffix, directories, jn_unknown);
    int err = 0;
    const char *name; json_t *jn_errno;
    json_object_foreach(jn_unknown, name, jn_errno) {
        err = (int)json_integer_value(jn_errno);
        snprintf(kc->not_loaded, sizeof(kc->not_loaded), "%s%s%s%s",
            dir, empty_string(name)? "" : "/", name, empty_string(name)? "" : suffix);
    }
    if(json_object_size(jn_unknown) > 0) {
        JSON_DECREF(jn_names)
    }
    JSON_DECREF(jn_unknown)
    errno = err;
    return jn_names;
}

/***************************************************************************
 *  The json of a record. NULL with errno 0: what the file has is not good, and
 *  with another errno: nobody can read it now (not logged). Yours.
 ***************************************************************************/
PRIVATE json_t *read_record(const char *path)
{
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        return NULL;
    }
    struct stat st;
    int err = fstat(fd, &st) < 0? errno : 0;
    char *bf = err == 0? gbmem_malloc((size_t)st.st_size + 1) : NULL;
    if(err == 0 && !bf) {
        err = ENOMEM;
    }
    size_t len = 0;
    while(err == 0 && len < (size_t)st.st_size) {
        ssize_t n = read(fd, bf + len, (size_t)st.st_size - len);
        if(n > 0) {
            len += (size_t)n;
        } else if(n == 0) {
            break;
        } else if(errno != EINTR) {
            err = errno;
        }
    }
    close(fd);
    json_t *jn_record = err == 0? json_loadb(bf, len, 0, NULL) : NULL;
    GBMEM_FREE(bf)
    errno = err;
    return jn_record;
}

/***************************************************************************
 *  The records of a directory, -1 when one of them, or the directory, cannot
 *  be read (errno and `not_loaded`, not logged). One that is not good is made
 *  again by the next look: its copies are asked for again, and one made by
 *  hand has to be confirmed again.
 ***************************************************************************/
PRIVATE int load_records(key_copies_t *kc, const char *dir)
{
    json_t *jn_names = names_of_records(kc, dir, ".json", FALSE);
    if(!jn_names) {
        return -1;
    }
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        char filename[NAME_MAX + 1];
        char path[PATH_MAX];
        snprintf(filename, sizeof(filename), "%s.json", json_string_value(jn_name));
        if(!build_path(path, sizeof(path), dir, filename, NULL)) {
            continue;   // Error already logged
        }
        json_t *jn_record = read_record(path);
        int err = jn_record? 0 : errno;
        if(err == ENOENT) {
            continue;   // it went meanwhile
        }
        if(err != 0) {
            snprintf(kc->not_loaded, sizeof(kc->not_loaded), "%s", path);
            JSON_DECREF(jn_names)
            errno = err;
            return -1;
        }
        const char *name = text_of(jn_record, "name");
        const char *group = text_of(jn_record, "group");
        if(!keys_names_ok(name, group) ||
                !json_is_object(json_object_get(jn_record, "copies")) ||
                !json_is_object(json_object_get(jn_record, "by_hand"))) {
            gobj_log_error(kc->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_JSON,
                "msg",          "%s", "The record of the copies of some keys is not good: made again",
                "path",         "%s", dir,
                "filename",     "%s", filename,
                NULL
            );
            JSON_DECREF(jn_record)
            continue;
        }
        if(empty_string(text_of(jn_record, "fingerprint"))) {
            json_object_del(jn_record, "stamp");    // it did not load: looked at again, the cause can be over
        }
        char id[ID_SIZE];
        json_object_set_new(kc->records, id_of(name, group, id, sizeof(id)), jn_record);
    }
    JSON_DECREF(jn_names)
    return 0;
}

/***************************************************************************
 *  The records of the disk: at the start, or at the first look that finds
 *  their directory, and again when the directory of the keys is another one.
 *  It can be in a disk that is mounted later, on a directory that is empty or
 *  that has old records, and a look writes over the ones that it does not
 *  know: what a person said is in no other place. The ones that are not in the
 *  new directory stay: their files are gone (file_is_gone()).
 *  Return -1 when they are there and cannot be read (errno and `not_loaded`,
 *  not logged).
 ***************************************************************************/
PRIVATE int load_all_records(key_copies_t *kc)
{
    struct stat st_keys;
    struct stat st;
    char dir[PATH_MAX];
    snprintf(kc->not_loaded, sizeof(kc->not_loaded), "%s", kc->keys_dir);
    int there = look_at_path(kc->keys_dir, &st_keys);
    if(there <= 0) {
        return there;
    }
    BOOL another = st_keys.st_dev != kc->records_dev || st_keys.st_ino != kc->records_ino;
    if(kc->records_loaded && !another) {
        return 0;
    }
    if(!build_path(dir, sizeof(dir), kc->keys_dir, COPIES_DIR, NULL)) {
        return -1;  // Error already logged
    }
    snprintf(kc->not_loaded, sizeof(kc->not_loaded), "%s", dir);
    there = look_at_path(dir, &st);
    if(there == 0) {
        kc->records_dev = st_keys.st_dev;   // it has none: the ones of memory are written there
        kc->records_ino = st_keys.st_ino;
    }
    if(there <= 0) {
        return there;
    }
    json_t *jn_stores = names_of_records(kc, dir, ".groups", TRUE);
    int ret = jn_stores? load_records(kc, dir) : -1;
    int err = errno;
    size_t idx; json_t *jn_store;
    json_array_foreach(jn_stores, idx, jn_store) {
        json_t *jn_dir = subdir_path(dir, json_string_value(jn_store), ".groups");
        if(ret == 0 && jn_dir && load_records(kc, json_string_value(jn_dir)) < 0) {
            err = errno;
            ret = -1;
        }
        JSON_DECREF(jn_dir)
    }
    JSON_DECREF(jn_stores)
    if(ret == 0) {
        if(kc->records_loaded) {
            gobj_log_warning(kc->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "The directory of the keys of the stores is another one: what it says of their copies is read",
                "hint",         "%s", "a disk was mounted there, or it is not mounted now",
                "keys_dir",     "%s", kc->keys_dir,
                NULL
            );
        }
        kc->records_loaded = TRUE;
        kc->records_dev = st_keys.st_dev;
        kc->records_ino = st_keys.st_ino;
    }
    errno = err;
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC key_copies_t *key_copies_open(hgobj gobj, const char *keys_dir, uint64_t retry_ms)
{
    key_copies_t *kc = gbmem_calloc(1, sizeof(key_copies_t));
    if(!kc) {
        return NULL;    // Error already logged
    }
    kc->gobj = gobj;
    snprintf(kc->keys_dir, sizeof(kc->keys_dir), "%s", keys_dir);
    kc->retry_ms = retry_ms > 0? retry_ms : 1;
    kc->records = json_object();
    kc->queues = json_object();
    kc->waits = json_object();
    kc->held_count = json_object();
    kc->bad_names = json_object();
    kc->not_read = json_object();
    kc->by_command = json_object();

    load_all_records(kc);   // if it cannot, the look says it and tries again
    return kc;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void key_copies_close(key_copies_t *kc)
{
    if(!kc) {
        return;
    }
    JSON_DECREF(kc->records)
    JSON_DECREF(kc->queues)
    JSON_DECREF(kc->waits)
    JSON_DECREF(kc->sent)
    JSON_DECREF(kc->held_count)
    JSON_DECREF(kc->bad_names)
    JSON_DECREF(kc->not_read)
    JSON_DECREF(kc->groups_dirs)
    JSON_DECREF(kc->by_command)
    GBMEM_FREE(kc)
}

/***************************************************************************
 *  A person can put a file with any name in the directory: one that no
 *  command takes has no copy, and it is said once. `file`: a file of keys, or
 *  a directory of the keys of groups with so many `files`.
 ***************************************************************************/
PRIVATE void add_bad_name(key_copies_t *kc, json_t *jn_bad, const char *file, size_t files)
{
    json_object_set_new(jn_bad, file, json_integer((json_int_t)files));
    if(!json_object_get(kc->bad_names, file)) {
        gobj_log_error(kc->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "No command takes the name of this file of keys: no copy of it is made. Rename it",
            "file",         "%s", file,
            "files",        "%d", (int)files,
            NULL
        );
    }
}

/***************************************************************************
 *  A file of keys of the disk in `jn_files`: {id: {name, group, stamp, t}}.
 *  The stamp changes when anything writes the file, or puts another one
 *  in its place.
 ***************************************************************************/
PRIVATE void add_file(key_copies_t *kc, json_t *jn_files, json_t *jn_bad, const char *name, const char *group)
{
    char path[PATH_MAX];
    char id[ID_SIZE];
    struct stat st;
    id_of(name, group, id, sizeof(id));
    BOOL good_name = keys_names_ok(name, group);
    int there = 0;
    if(good_name) {
        if(!keys_path(kc, name, group, ".keys", path, sizeof(path))) {
            return;     // Error already logged
        }
        there = look_at_path(path, &st);
        if(there < 0) {
            note_file_not_read(kc, id, path, errno, FALSE);
            return;
        }
    }
    if(good_name && !there) {
        if(!strchr(group, '?')) {
            return;     // deleted since the directory was read
        }
        good_name = FALSE;      // the '?' of name_of_disk(): it has another name in the disk
    }
    if(!good_name) {
        char file[ID_SIZE + 32];
        snprintf(file, sizeof(file), "%s%s%s.keys", name, empty_string(group)? "" : ".groups/", group);
        add_bad_name(kc, jn_bad, file, 1);
        return;
    }
    json_object_set_new(jn_files, id, json_pack("{s:s, s:s, s:o, s:I}",
        "name", name,
        "group", group,
        "stamp", json_sprintf("%lld.%09ld.%lld.%llu",
            (long long)st.st_ctim.tv_sec, (long)st.st_ctim.tv_nsec,
            (long long)st.st_size, (unsigned long long)st.st_ino),
        "t", (json_int_t)st.st_mtime
    ));
}

/***************************************************************************
 *  The files of keys of a directory, of a store or of its groups, in
 *  `jn_files`. Return how many there are, -1 when it cannot be read (noted).
 ***************************************************************************/
PRIVATE int add_files_of(key_copies_t *kc, json_t *jn_files, json_t *jn_bad, const char *dir, const char *name)
{
    char id[ID_SIZE];
    json_t *jn_unknown = json_object();
    json_t *jn_names = read_names(kc->gobj, dir, ".keys", FALSE, jn_unknown);
    if(!jn_names) {
        note_not_read(kc, name, dir, (int)int_of(jn_unknown, ""));   // "": the directory of the keys, else the groups of `name`
        JSON_DECREF(jn_unknown)
        return -1;
    }
    BOOL good_name = empty_string(name) || key_plain_name_ok(name);
    int files = (int)(json_array_size(jn_names) + json_object_size(jn_unknown));
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *file = json_string_value(jn_name);
        if(good_name) {
            add_file(kc, jn_files, jn_bad, empty_string(name)? file : name, empty_string(name)? "" : file);
        }
    }
    const char *file; json_t *jn_errno;
    json_object_foreach(jn_unknown, file, jn_errno) {
        char filename[NAME_MAX + 1];
        char path[PATH_MAX];
        snprintf(filename, sizeof(filename), "%s.keys", file);
        if(good_name && build_path(path, sizeof(path), dir, filename, NULL)) {
            id_of(empty_string(name)? file : name, empty_string(name)? "" : file, id, sizeof(id));
            note_file_not_read(kc, id, path, (int)json_integer_value(jn_errno), FALSE);
        }
    }
    JSON_DECREF(jn_names)
    JSON_DECREF(jn_unknown)
    return files;
}

/***************************************************************************
 *  The files of keys of the disk, NULL when their directory cannot be read.
 *  What cannot be read is noted, and it is not a file deleted. Yours.
 ***************************************************************************/
PRIVATE json_t *files_of_keys(key_copies_t *kc)
{
    json_t *jn_files = json_object();
    json_t *jn_bad = json_object();
    json_t *jn_unknown = json_object();
    json_t *jn_stores = NULL;
    if(add_files_of(kc, jn_files, jn_bad, kc->keys_dir, "") >= 0) {
        jn_stores = read_names(kc->gobj, kc->keys_dir, ".groups", TRUE, jn_unknown);
        if(!jn_stores) {
            note_not_read(kc, "", kc->keys_dir, (int)int_of(jn_unknown, ""));
        }
    }
    JSON_DECREF(kc->groups_dirs)
    if(!jn_stores) {
        json_object_update(kc->bad_names, jn_bad);  // said now, and not again
        JSON_DECREF(jn_bad)
        JSON_DECREF(jn_unknown)
        JSON_DECREF(jn_files)
        return NULL;
    }

    kc->groups_dirs = json_array();
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_stores, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        json_t *jn_dir = subdir_path(kc->keys_dir, name, ".groups");
        int files = jn_dir? add_files_of(kc, jn_files, jn_bad, json_string_value(jn_dir), name) : -1;
        if(files < 0) {
            JSON_DECREF(jn_dir)     // Error already logged
            continue;
        }
        if(!key_plain_name_ok(name) && (files > 0 || strchr(name, '?'))) {  // name_of_disk(): it is not read
            char dirname[NAME_MAX + 1];
            snprintf(dirname, sizeof(dirname), "%s.groups", name);
            add_bad_name(kc, jn_bad, dirname, (size_t)files);
        }
        json_array_append_new(kc->groups_dirs, jn_dir);
    }
    const char *name; json_t *jn_errno;
    json_object_foreach(jn_unknown, name, jn_errno) {
        json_t *jn_dir = subdir_path(kc->keys_dir, name, ".groups");
        if(jn_dir) {
            note_not_read(kc, name, json_string_value(jn_dir), (int)json_integer_value(jn_errno));
        }
        JSON_DECREF(jn_dir)
    }
    JSON_DECREF(jn_stores)
    JSON_DECREF(jn_unknown)
    JSON_DECREF(kc->bad_names)
    kc->bad_names = jn_bad;
    return jn_files;
}

/***************************************************************************
 *  No holder waits: its next copy goes now
 ***************************************************************************/
PRIVATE void end_waits(key_copies_t *kc)
{
    const char *holder; json_t *jn_wait;
    json_object_foreach(kc->waits, holder, jn_wait) {
        json_object_set_new(jn_wait, "until", json_integer(0));
        json_object_set_new(jn_wait, "wait", json_integer(0));
    }
}

/***************************************************************************
 *  The record of a file of keys that is seen the first time
 ***************************************************************************/
PRIVATE json_t *new_record(key_copies_t *kc, const char *id, const char *name, const char *group, json_int_t t)
{
    json_t *jn_record = json_pack("{s:s, s:s, s:s, s:I, s:I, s:I, s:{}, s:{}}",
        "name", name,
        "group", group,
        "fingerprint", "",
        "created_t", t,
        "changed_t", t,
        "deleted_t", (json_int_t)0,
        "copies",
        "by_hand"
    );
    json_object_set_new(kc->records, id, jn_record);
    return jn_record;
}

/***************************************************************************
 *  A file of keys that is there: its record says what it has. One that does
 *  not open stays as it was, and it is looked at again.
 ***************************************************************************/
PRIVATE void look_at_file(key_copies_t *kc, const char *id, json_t *jn_file)
{
    json_t *jn_record = json_object_get(kc->records, id);
    if(jn_record && int_of(jn_record, "deleted_t") == 0 &&
            strcmp(text_of(jn_record, "stamp"), text_of(jn_file, "stamp")) == 0) {
        return;     // as it was
    }

    const char *name = text_of(jn_file, "name");
    const char *group = text_of(jn_file, "group");
    char path[PATH_MAX];
    BOOL has_path = keys_path(kc, name, group, ".keys", path, sizeof(path))? TRUE : FALSE;  // Error already logged
    int fd = has_path? open(path, O_RDONLY|O_CLOEXEC) : -1;
    if(has_path && fd < 0) {
        note_file_not_read(kc, id, path, errno, TRUE);     // its stamp is another one
        return;
    }
    if(fd >= 0) {
        close(fd);
    }
    if(!jn_record) {
        jn_record = new_record(kc, id, name, group, int_of(jn_file, "t"));
    } else if(int_of(jn_record, "deleted_t") > 0) {
        json_object_set_new(jn_record, "deleted_t", json_integer(0));
        json_object_set_new(jn_record, "created_t", json_integer(int_of(jn_file, "t")));
    }
    json_object_del(jn_record, "by_command");

    json_t *jn_info = has_path? tranger2_keys_file_info(kc->gobj, path) : NULL;     // Error already logged
    const char *fingerprint = text_of(jn_info, "fingerprint");  // "": the file does not load
    if(strcmp(fingerprint, text_of(jn_record, "fingerprint")) != 0) {
        json_object_set_new(jn_record, "fingerprint", json_string(fingerprint));
        json_object_set_new(jn_record, "changed_t", json_integer(int_of(jn_file, "t")));
        end_waits(kc);
    }
    JSON_DECREF(jn_info)
    json_object_set(jn_record, "stamp", json_object_get(jn_file, "stamp"));
    save_record(kc, jn_record, FALSE);  // Error already logged
}

/***************************************************************************
 *  See the header. The mark that the delete leaves in the disk does not say
 *  it: it is there yet when keys are made again with that name. The record can
 *  be one that is not read yet: the next look that reads them says it there.
 ***************************************************************************/
PUBLIC void key_copies_deleted(key_copies_t *kc, const char *name, const char *group)
{
    char id[ID_SIZE];
    struct stat st;
    if(look_at_path(kc->keys_dir, &st) > 0) {   // if not, it is said as lost: nobody deletes its copies
        json_object_set_new(kc->by_command, id_of(name, group, id, sizeof(id)),
            json_sprintf("%lu %lu", (unsigned long)st.st_dev, (unsigned long)st.st_ino)
        );
    }
}

/***************************************************************************
 *  The records are read: the ones of the files that a command deleted say it.
 *  Not the ones of another directory, that has files with the same names.
 ***************************************************************************/
PRIVATE void note_deletes_by_command(key_copies_t *kc)
{
    char dir[64];
    snprintf(dir, sizeof(dir), "%lu %lu", (unsigned long)kc->records_dev, (unsigned long)kc->records_ino);
    const char *id; json_t *jn_dir;
    json_object_foreach(kc->by_command, id, jn_dir) {
        json_t *jn_record = json_object_get(kc->records, id);
        if(jn_record && strcmp(json_string_value(jn_dir), dir) == 0 && !json_object_get(kc->not_read, id)) {
            json_object_set_new(jn_record, "by_command", json_true());  // file_is_gone() saves it
        }
    }
    json_object_clear(kc->by_command);
}

/***************************************************************************
 *  The file of a record is not there: is it lost, or did somebody delete it?
 ***************************************************************************/
PRIVATE BOOL is_lost(json_t *jn_record)
{
    return int_of(jn_record, "deleted_t") > 0 && !json_is_true(json_object_get(jn_record, "by_command"))? TRUE : FALSE;
}

/***************************************************************************
 *  A file of keys that is not there any more. Its record stays while there
 *  are copies of it, or one on its way: its keys open the store, and somebody
 *  has them.
 ***************************************************************************/
PRIVATE void file_is_gone(key_copies_t *kc, const char *id)
{
    json_t *jn_record = json_object_get(kc->records, id);
    BOOL copies = json_object_size(json_object_get(jn_record, "copies")) > 0 ||
        json_object_size(json_object_get(jn_record, "by_hand")) > 0 ||
        (kc->sent && strcmp(text_of(kc->sent, "id"), id) == 0);
    if(int_of(jn_record, "deleted_t") == 0) {
        const char *name = text_of(jn_record, "name");
        const char *group = text_of(jn_record, "group");
        if(!json_is_true(json_object_get(jn_record, "by_command"))) {
            gobj_log_error(kc->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "A file of keys is not there, and delete-store-key did not delete it: its records are not read until it is back",
                "name",         "%s", name,
                "group",        "%s", group,
                "keys_dir",     "%s", kc->keys_dir,
                NULL
            );
        }
        json_object_set_new(jn_record, "deleted_t", json_integer((json_int_t)time(NULL)));
        if(copies) {
            save_record(kc, jn_record, FALSE);  // Error already logged
        }
    }
    if(!copies) {
        forget_record(kc, id);
    }
}

/***************************************************************************
 *  Is this copy in the holder of now: in its node, and wrapped for its key?
 *  The name of a holder that was lost can be the one of another node now.
 ***************************************************************************/
PRIVATE BOOL is_in_holder(json_t *jn_copy, json_t *jn_holder)
{
    return jn_copy && jn_holder &&
        strcmp(text_of(jn_copy, "node_id"), text_of(jn_holder, "node_id")) == 0 &&
        strcasecmp(text_of(jn_copy, "wrapped_for"), text_of(jn_holder, "fingerprint")) == 0;
}

/***************************************************************************
 *  Seconds that are left of `period` since `t`, 0: it is over. A `t` that
 *  is to come (the clock was set back) says nothing.
 ***************************************************************************/
PRIVATE json_int_t left_of(json_int_t t, json_int_t period, json_int_t now)
{
    return (t <= now && now - t < period)? t + period - now : 0;
}

/***************************************************************************
 *  The nearest of a time that is set and one in `seconds`
 ***************************************************************************/
PRIVATE void bring_near(uint64_t *deadline, json_int_t seconds)
{
    uint64_t t = start_msectimer((uint64_t)seconds * 1000);
    if(*deadline == 0 || t < *deadline) {
        *deadline = t;
    }
}

/***************************************************************************
 *  The copies to make for each holder. The one that was not made the last
 *  time goes last: it never stops the others.
 ***************************************************************************/
PRIVATE void make_queues(key_copies_t *kc, json_t *holders)
{
    json_int_t now = (json_int_t)time(NULL);

    kc->t_ask_again = 0;
    kc->t_trust_ends = 0;
    json_object_clear(kc->queues);
    const char *holder; json_t *jn_holder;
    json_object_foreach(holders, holder, jn_holder) {
        json_t *jn_queue = json_object();
        json_object_set_new(kc->queues, holder, jn_queue);
        const char *id; json_t *jn_record;
        json_object_foreach(kc->records, id, jn_record) {
            const char *fingerprint = text_of(jn_record, "fingerprint");
            if(int_of(jn_record, "deleted_t") > 0 || empty_string(fingerprint)) {
                continue;
            }
            BOOL not_read = is_not_read(kc, text_of(jn_record, "name"), text_of(jn_record, "group"));
            json_t *jn_copy = json_object_get(json_object_get(jn_record, "copies"), holder);
            json_int_t t = int_of(jn_copy, "t");
            BOOL good = is_in_holder(jn_copy, jn_holder) &&
                strcmp(text_of(jn_copy, "fingerprint"), fingerprint) == 0;
            if(good && left_of(t, TRUST_COPY, now) > 0) {
                bring_near(&kc->t_trust_ends, left_of(t, TRUST_COPY, now));
            }
            if(not_read) {
                continue;   // it would make the others wait
            }
            if(good && left_of(t, ASK_AGAIN, now) > 0) {
                bring_near(&kc->t_ask_again, left_of(t, ASK_AGAIN, now));
                continue;
            }
            json_object_set_new(jn_queue, id, json_true());
        }
        char last[ID_SIZE];
        snprintf(last, sizeof(last), "%s", text_of(json_object_get(kc->waits, holder), "id"));
        if(json_object_get(jn_queue, last)) {
            json_object_del(jn_queue, last);
            json_object_set_new(jn_queue, last, json_true());
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int key_copies_look(key_copies_t *kc, json_t *holders)
{
    kc->not_read_before = kc->not_read;
    kc->not_read = json_object();
    kc->not_saved_said = FALSE;
    json_t *jn_files = files_of_keys(kc);
    if(jn_files && load_all_records(kc) < 0) {
        note_not_read(kc, "", kc->not_loaded, errno);
        JSON_DECREF(jn_files)
    }
    if(jn_files) {
        note_deletes_by_command(kc);
    }
    const char *id; json_t *jn_file; void *n;
    json_object_foreach(jn_files, id, jn_file) {
        look_at_file(kc, id, jn_file);
    }
    json_object_foreach(kc->not_read, id, jn_file) {
        const char *slash = strchr(id, '/');
        char name[NAME_MAX + 1];
        snprintf(name, sizeof(name), "%.*s", slash? (int)(slash - id) : 0, id);
        if(slash && !json_object_get(kc->records, id) && keys_names_ok(name, slash + 1)) {
            new_record(kc, id, name, slash + 1, (json_int_t)time(NULL));    // it has no copy, and it has its alert
        }
    }
    json_t *jn_record;
    json_object_foreach_safe(kc->records, n, id, jn_record) {
        if(!json_object_get(jn_files, id) &&
                !is_not_read(kc, text_of(jn_record, "name"), text_of(jn_record, "group"))) {
            char id_[ID_SIZE];      // `id` is the key of the record that goes
            snprintf(id_, sizeof(id_), "%s", id);
            file_is_gone(kc, id_);
        }
    }
    JSON_DECREF(jn_files)

    say_not_read_now(kc);
    int not_read = (int)json_object_size(kc->not_read);
    if(not_read == 0 && json_object_size(kc->not_read_before) > 0) {
        gobj_log_info(kc->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "The files of keys of the stores are all read again",
            "path",         "%s", kc->keys_dir,
            NULL
        );
    }
    JSON_DECREF(kc->not_read_before)

    const char *holder; json_t *jn_wait;
    json_object_foreach_safe(kc->waits, n, holder, jn_wait) {
        if(!json_object_get(holders, holder)) {
            json_object_del(kc->waits, holder);
        }
    }
    make_queues(kc, holders);
    return not_read > 0? -1 : 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void key_copies_new_session(key_copies_t *kc)
{
    JSON_DECREF(kc->sent)
    end_waits(kc);
}

/***************************************************************************
 *  A copy was not made: its holder waits, each time longer. One WARNING
 *  until a copy is made. `wrapped_for`: the key of the copy that was sent,
 *  for its answer when it comes late, "" when none was.
 ***************************************************************************/
PRIVATE void copy_not_made(
    key_copies_t *kc,
    const char *holder,
    const char *id,
    const char *wrapped_for,
    const char *why
)
{
    json_t *jn_queue = json_object_get(kc->queues, holder);
    json_t *jn_record = json_object_get(kc->records, id);
    if(!jn_queue || int_of(jn_record, "deleted_t") > 0) {
        return;     // it is a holder no more, or the keys were deleted while their copy went
    }
    json_t *jn_wait = json_object_get(kc->waits, holder);
    json_int_t wait = int_of(jn_wait, "wait") * 2;
    wait = MIN(MAX(wait, (json_int_t)kc->retry_ms), MAX_RETRY);
    if(!jn_wait) {
        gobj_log_warning(kc->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "The copy of the keys of a store is not made: tried again",
            "holder",       "%s", holder,
            "name",         "%s", text_of(jn_record, "name"),
            "group",        "%s", text_of(jn_record, "group"),
            "cause",        "%s", why,
            NULL
        );
    }
    json_object_set_new(kc->waits, holder, json_pack("{s:I, s:I, s:s, s:s, s:s}",
        "until", (json_int_t)start_msectimer((uint64_t)wait),
        "wait", wait,
        "why", why,
        "id", id,
        "wrapped_for", wrapped_for
    ));
    json_object_set_new(jn_queue, id, json_true());     // the last one: it never stops the others
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *key_copies_next(key_copies_t *kc, json_t *holders, uint64_t answer_ms)
{
    if(kc->sent) {
        return NULL;
    }
    const char *holder; json_t *jn_holder;
    json_object_foreach(holders, holder, jn_holder) {
        json_int_t until = int_of(json_object_get(kc->waits, holder), "until");
        if(until > 0 && !test_msectimer((uint64_t)until)) {
            continue;
        }
        json_t *jn_queue = json_object_get(kc->queues, holder);
        void *iter;
        while((iter = json_object_iter(jn_queue)) != NULL) {
            char id[ID_SIZE];
            snprintf(id, sizeof(id), "%s", json_object_iter_key(iter));
            json_object_del(jn_queue, id);

            json_t *jn_record = json_object_get(kc->records, id);
            const char *name = text_of(jn_record, "name");
            const char *group = text_of(jn_record, "group");
            char path[PATH_MAX];
            if(!jn_record || int_of(jn_record, "deleted_t") > 0 ||
                    !keys_path(kc, name, group, ".keys", path, sizeof(path))) {
                continue;
            }
            json_t *jn_wrapped = tranger2_keys_file_wrap(kc->gobj, path, jn_holder);
            if(!jn_wrapped) {
                // Error already logged
                copy_not_made(kc, holder, id, "", "the keys could not be wrapped (see the log)");
                break;
            }
            kc->sent = json_pack("{s:s, s:s, s:s, s:s, s:s, s:I}",
                "holder", holder,
                "node_id", text_of(jn_holder, "node_id"),
                "id", id,
                "fingerprint", text_of(jn_wrapped, "keys_fingerprint"),
                "wrapped_for", text_of(jn_holder, "fingerprint"),
                "until", (json_int_t)start_msectimer(answer_ms)
            );
            return json_pack("{s:s, s:s, s:s, s:o}",
                "holder_id", text_of(jn_holder, "node_id"),
                "name", name,
                "group", group,
                "wrapped", jn_wrapped
            );
        }
    }
    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int key_copies_answer(key_copies_t *kc, json_t *holders, json_t *jn_answer)
{
    const char *node_id = text_of(jn_answer, "holder_id");
    const char *fingerprint = text_of(jn_answer, "keys_fingerprint");
    json_t *jn_result = json_object_get(jn_answer, "result");
    int result = json_is_integer(jn_result) && json_integer_value(jn_result) >= 0? 0 : -1;
    char id[ID_SIZE];
    id_of(text_of(jn_answer, "name"), text_of(jn_answer, "group"), id, sizeof(id));

    const char *holder = NULL;
    const char *name; json_t *jn_holder;
    json_object_foreach(holders, name, jn_holder) {
        if(strcmp(text_of(jn_holder, "node_id"), node_id) == 0) {
            holder = name;
            break;
        }
    }
    BOOL is_holder = holder? TRUE : FALSE;
    BOOL waited = kc->sent && strcmp(text_of(kc->sent, "id"), id) == 0 &&
        strcmp(text_of(kc->sent, "node_id"), node_id) == 0;
    char place[NAME_MAX];
    if(!is_holder && waited) {
        // It was deleted while the copy went: it can have the keys all the same
        snprintf(place, sizeof(place), "%s", text_of(kc->sent, "holder"));
        holder = place;
    }
    json_t *jn_record = json_object_get(kc->records, id);
    if(!holder || !jn_record) {
        return -1;
    }
    jn_holder = json_object_get(holders, holder);

    /*
     *  The key that the copy was wrapped for: the one of the holder can be
     *  another one since the copy went
     */
    json_t *jn_wait = json_object_get(kc->waits, holder);
    char wrapped_for[NAME_MAX];
    snprintf(wrapped_for, sizeof(wrapped_for), "%s",
        waited? text_of(kc->sent, "wrapped_for") :
        strcmp(text_of(jn_wait, "id"), id) == 0? text_of(jn_wait, "wrapped_for") : "");
    if(result < 0) {
        if(!waited) {
            return -1;
        }
        JSON_DECREF(kc->sent)
        json_t *jn_copies = json_object_get(jn_record, "copies");
        BOOL from_holder = !json_is_false(json_object_get(jn_answer, "delivered"));
        json_t *jn_copy = json_object_get(jn_copies, holder);
        if(from_holder && !empty_string(text_of(jn_copy, "fingerprint"))) {
            /*
             *  The holder does not keep these keys, so its copy is not good.
             *  The place stays: it can have the file yet, and who deletes the
             *  keys has to know it.
             */
            json_object_set_new(jn_copy, "fingerprint", json_string(""));
            save_record(kc, jn_record, FALSE);  // Error already logged
        }
        if(is_holder) {
            copy_not_made(kc, holder, id, wrapped_for, text_of(jn_answer, "comment"));
        }
        return 0;
    }

    /*
     *  An answer that came late is as good, when it is about the same keys,
     *  wrapped for the same key of the holder
     */
    if(empty_string(wrapped_for) || strcasecmp(text_of(jn_answer, "recipient_fingerprint"), wrapped_for) != 0 ||
            strcmp(fingerprint, waited? text_of(kc->sent, "fingerprint") : text_of(jn_record, "fingerprint")) != 0) {
        return -1;
    }
    if(waited) {
        JSON_DECREF(kc->sent)
    }
    if(is_holder && json_object_get(kc->waits, holder)) {
        json_object_del(kc->waits, holder);
        gobj_log_info(kc->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "The copies of the keys of the stores are made again",
            "holder",       "%s", holder,
            NULL
        );
    }
    json_t *jn_copy = json_pack("{s:s, s:s, s:s, s:s, s:I}",
        "node_id", node_id,
        "hostname", text_of(jn_answer, "holder_hostname"),
        "wrapped_for", wrapped_for,
        "fingerprint", fingerprint,
        "t", (json_int_t)time(NULL)
    );
    json_object_set_new(json_object_get(jn_record, "copies"), holder, jn_copy);
    save_record(kc, jn_record, FALSE);  // Error already logged
    if(is_in_holder(jn_copy, jn_holder) && strcmp(fingerprint, text_of(jn_record, "fingerprint")) == 0) {
        json_object_del(json_object_get(kc->queues, holder), id);   // a look can have put it there meanwhile
    }
    bring_near(&kc->t_ask_again, ASK_AGAIN);
    bring_near(&kc->t_trust_ends, TRUST_COPY);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL key_copies_no_answer(key_copies_t *kc)
{
    if(!kc->sent || !test_msectimer((uint64_t)int_of(kc->sent, "until"))) {
        return FALSE;
    }
    json_t *jn_sent = kc->sent;
    kc->sent = NULL;
    copy_not_made(kc, text_of(jn_sent, "holder"), text_of(jn_sent, "id"),
        text_of(jn_sent, "wrapped_for"), "no answer in time");
    JSON_DECREF(jn_sent)
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC uint64_t key_copies_deadline(key_copies_t *kc)
{
    if(kc->sent) {
        return (uint64_t)int_of(kc->sent, "until");     // nothing goes before
    }
    uint64_t deadline = kc->t_ask_again;
    const char *holder; json_t *jn_wait;
    json_object_foreach(kc->waits, holder, jn_wait) {
        uint64_t until = (uint64_t)int_of(jn_wait, "until");
        if(json_object_size(json_object_get(kc->queues, holder)) == 0) {
            continue;   // nothing to make
        }
        if(until > 0 && (!deadline || until < deadline)) {
            deadline = until;
        }
    }
    return deadline;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC uint64_t key_copies_trust_ends(key_copies_t *kc)
{
    return kc->t_trust_ends;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL key_copies_pending(key_copies_t *kc)
{
    const char *holder; json_t *jn_queue;
    json_object_foreach(kc->queues, holder, jn_queue) {
        if(json_object_size(jn_queue) > 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL key_copies_on_its_way(key_copies_t *kc)
{
    return kc->sent? TRUE : FALSE;
}

/***************************************************************************
 *  What a person says of the copy in `place` of a file of keys: 1 it is noted,
 *  0 there is nothing to say, -1 it is not noted: nobody knows which keys the
 *  file has now, or the record is not saved (logged). Then who calls puts the
 *  record as it was.
 ***************************************************************************/
PRIVATE int say_by_hand(key_copies_t *kc, json_t *jn_record, const char *place, BOOL gone, BOOL sync)
{
    json_t *jn_copies = json_object_get(jn_record, "copies");
    json_t *jn_by_hand = json_object_get(jn_record, "by_hand");
    if(gone) {
        if(!json_object_get(jn_copies, place) && !json_object_get(jn_by_hand, place)) {
            return 0;
        }
        json_object_del(jn_copies, place);
        json_object_del(jn_by_hand, place);
    } else {
        const char *fingerprint = fingerprint_of_now(jn_record);
        if(empty_string(fingerprint)) {
            return int_of(jn_record, "deleted_t") > 0? 0 : -1;
        }
        json_object_set_new(jn_by_hand, place, json_pack("{s:s, s:I}",
            "fingerprint", fingerprint,
            "t", (json_int_t)time(NULL)
        ));
    }
    return save_record(kc, jn_record, sync) < 0? -1 : 1;   // Error already logged
}

/***************************************************************************
 *  The records of many groups, saved with no fsync() each: all of them now
 ***************************************************************************/
PRIVATE int sync_records(key_copies_t *kc)
{
    char dir[PATH_MAX];
    if(!build_path(dir, sizeof(dir), kc->keys_dir, COPIES_DIR, NULL)) {
        return -1;  // Error already logged
    }
    int fd = open(dir, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    int ret = fd >= 0? syncfs(fd) : -1;
    int err = errno;
    if(fd >= 0) {
        close(fd);
    }
    if(ret < 0) {
        gobj_log_error(kc->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot flush the records of the copies of the keys",
            "path",         "%s", dir,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
    }
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int key_copies_by_hand(
    key_copies_t *kc,
    const char *name,
    const char *group,
    BOOL all_groups,
    const char *place,
    BOOL gone,
    int *not_noted
)
{
    int files = 0;
    *not_noted = 0;
    json_t *jn_before = json_object();  // {id: what its record said}
    const char *id; json_t *jn_record; void *n;
    json_object_foreach_safe(kc->records, n, id, jn_record) {
        if(strcmp(text_of(jn_record, "name"), name) != 0 ||
                (!all_groups && strcmp(text_of(jn_record, "group"), group) != 0)) {
            continue;
        }
        json_t *jn_said = json_pack("{s:o, s:o}",
            "copies", json_deep_copy(json_object_get(jn_record, "copies")),
            "by_hand", json_deep_copy(json_object_get(jn_record, "by_hand"))
        );
        int noted = say_by_hand(kc, jn_record, place, gone, !all_groups);
        if(noted < 0) {
            json_object_update(jn_record, jn_said);
            (*not_noted)++;
        }
        if(noted <= 0) {
            JSON_DECREF(jn_said)
            continue;
        }
        json_object_set_new(jn_before, id, jn_said);
        files++;
        if(int_of(jn_record, "deleted_t") > 0) {
            char id_[ID_SIZE];      // `id` is the key of the record that goes
            snprintf(id_, sizeof(id_), "%s", id);
            file_is_gone(kc, id_);  // with no copies left, its record goes
        }
    }
    if(all_groups && files > 0 && sync_records(kc) < 0) {
        // Error already logged. As before, and the command can be run again
        json_t *jn_said;
        json_object_foreach(jn_before, id, jn_said) {
            json_object_update(json_object_get(kc->records, id), jn_said);
        }
        *not_noted += files;
        files = 0;
    }
    JSON_DECREF(jn_before)
    return files;
}

/***************************************************************************
 *  Add the copies of one kind to a row, and say if one of them is safe
 ***************************************************************************/
PRIVATE BOOL add_copies(json_t *jn_rows, json_t *jn_copies, json_t *holders, BOOL by_hand, const char *fingerprint)
{
    BOOL safe = FALSE;
    json_int_t now = (json_int_t)time(NULL);
    const char *where; json_t *jn_copy;
    json_object_foreach(jn_copies, where, jn_copy) {
        BOOL holder = !by_hand && is_in_holder(jn_copy, json_object_get(holders, where));
        BOOL current = !empty_string(fingerprint) && strcmp(text_of(jn_copy, "fingerprint"), fingerprint) == 0;
        BOOL confirmed = by_hand || left_of(int_of(jn_copy, "t"), TRUST_COPY, now) > 0;
        if(current && confirmed && (by_hand || holder)) {
            safe = TRUE;
        }
        if(jn_rows) {
            json_array_append_new(jn_rows, json_pack("{s:s, s:b, s:b, s:b, s:b, s:s, s:s, s:I}",
                "where", where,
                "by_hand", by_hand,
                "holder", holder,
                "current", current,
                "confirmed", confirmed,
                "node_id", text_of(jn_copy, "node_id"),
                "hostname", text_of(jn_copy, "hostname"),
                "t", int_of(jn_copy, "t")
            ));
        }
    }
    return safe;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL copies_of(json_t *jn_record, json_t *holders, json_t *jn_rows)
{
    const char *fingerprint = fingerprint_of_now(jn_record);
    BOOL in_holders = add_copies(jn_rows, json_object_get(jn_record, "copies"), holders, FALSE, fingerprint);
    BOOL by_hand = add_copies(jn_rows, json_object_get(jn_record, "by_hand"), holders, TRUE, fingerprint);
    return in_holders || by_hand;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *row_of_record(json_t *jn_record, json_t *holders)
{
    json_t *jn_rows = json_array();
    BOOL safe = copies_of(jn_record, holders, jn_rows);
    return json_pack("{s:s, s:s, s:s, s:I, s:I, s:I, s:b, s:b, s:o}",
        "name", text_of(jn_record, "name"),
        "group", text_of(jn_record, "group"),
        "fingerprint", int_of(jn_record, "deleted_t") > 0?
            text_of(jn_record, "fingerprint") : fingerprint_of_now(jn_record),  // of a deleted one: which keys its copies are
        "created_t", int_of(jn_record, "created_t"),
        "changed_t", int_of(jn_record, "changed_t"),
        "deleted_t", int_of(jn_record, "deleted_t"),
        "lost", is_lost(jn_record),
        "safe", safe,
        "copies", jn_rows
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *key_copies_row(key_copies_t *kc, json_t *holders, const char *name, const char *group)
{
    char id[ID_SIZE];
    json_t *jn_record = json_object_get(kc->records, id_of(name, group, id, sizeof(id)));
    return jn_record? row_of_record(jn_record, holders) : NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *key_copies_rows(key_copies_t *kc, json_t *holders, const char *name, BOOL deleted)
{
    json_t *jn_rows = json_array();
    const char *id; json_t *jn_record;
    json_object_foreach(kc->records, id, jn_record) {
        BOOL is_deleted = int_of(jn_record, "deleted_t") > 0;
        if(is_deleted != deleted || (!deleted && empty_string(text_of(jn_record, "group"))) ||
                (!empty_string(name) && strcmp(text_of(jn_record, "name"), name) != 0)) {
            continue;
        }
        json_array_append_new(jn_rows, row_of_record(jn_record, holders));
    }
    return jn_rows;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *key_copies_groups_dirs(key_copies_t *kc)
{
    return json_incref(kc->groups_dirs);
}

/***************************************************************************
 *  `user` once in the list `key` of `jn_table`
 ***************************************************************************/
PRIVATE void add_user(json_t *jn_table, const char *key, const char *user)
{
    json_t *jn_list = json_object_get(jn_table, key);
    if(!jn_list) {
        jn_list = json_array();
        json_object_set_new(jn_table, key, jn_list);
    }
    size_t idx; json_t *jn_user;
    json_array_foreach(jn_list, idx, jn_user) {
        if(strcmp(json_string_value(jn_user), user) == 0) {
            return;
        }
    }
    json_array_append_new(jn_list, json_string(user));
}

/***************************************************************************
 *  A directory with no link and no `..` in its path, or its text with no
 *  repeated '/' when it is not there. The same directory gives the same text.
 ***************************************************************************/
PRIVATE const char *real_dir_of(const char *dir, char *bf, size_t bfsize)
{
    char text[PATH_MAX];
    if(!realpath(dir, text)) {
        size_t len = 0;
        for(const char *p = dir; *p && len < sizeof(text) - 1; p++) {
            if(*p != '/' || len == 0 || text[len - 1] != '/') {
                text[len++] = *p;
            }
        }
        text[len] = 0;
    }
    if(!build_path(bf, bfsize, text, NULL)) {
        bf[0] = 0;      // Error already logged
    }
    return bf;
}

/***************************************************************************
 *  Is `path` in the directory `real_dir`? Then `file` has its name there. A
 *  link to a file of the directory is that file.
 ***************************************************************************/
PRIVATE BOOL is_in_dir(const char *real_dir, const char *path, char *file, size_t file_size)
{
    char text[PATH_MAX];
    char parent[PATH_MAX];
    if(path[0] != '/' || !build_path(text, sizeof(text), path, NULL)) {
        return FALSE;   // of the directory where its yuno starts, or Error already logged
    }
    for(int i = 0; i < 2; i++) {
        char *slash = strrchr(text, '/');
        if(slash && slash != text) {
            *slash = 0;
            if(strcmp(real_dir_of(text, parent, sizeof(parent)), real_dir) == 0) {
                snprintf(file, file_size, "%s", slash + 1);
                return TRUE;
            }
        }
        if(!realpath(path, text)) {
            break;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A text of a configuration: a file of keys, or the directory of the groups
 *  of one. `key` is the name of the attribute that has it, with the name of
 *  its gobj before a dot in the `global` of a configuration. An application
 *  can have an attribute of its own for that path, so the text of any one
 *  that names a file of the directory is a use of it.
 ***************************************************************************/
PRIVATE void add_user_of_path(
    json_t *jn_users,
    const char *real_dir,
    const char *key,
    const char *path,
    const char *user,
    BOOL needed         // who has it opens its store, or its saved secrets, with it
)
{
    const char *dot = strrchr(key, '.');
    const char *attribute = dot? dot + 1 : key;
    BOOL is_keys_file = strcmp(attribute, "keys_file") == 0 ||
        strcmp(attribute, "persistent_attrs_keys_file") == 0;
    BOOL is_path_of_keys = is_keys_file || strcmp(attribute, "groups_keys_dir") == 0;
    if(empty_string(path) || strlen(path) >= PATH_MAX ||
            (!is_path_of_keys && !strstr(path, ".keys") && !strstr(path, ".groups"))) {
        return;
    }

    char file[NAME_MAX + 1];
    if(is_in_dir(real_dir, path, file, sizeof(file))) {
        const char *suffixes[] = {".keys", ".groups", 0};
        size_t len = strlen(file);
        for(int i = 0; suffixes[i]; i++) {
            size_t suffix_len = strlen(suffixes[i]);
            if(len > suffix_len && strcmp(file + len - suffix_len, suffixes[i]) == 0) {
                file[len - suffix_len] = 0;
                add_user(json_object_get(jn_users, "names"), file, user);
                if(i == 0 && is_keys_file && needed) {
                    add_user(json_object_get(jn_users, "needs"), file, user);
                }
                return;
            }
        }
    }
    if(is_path_of_keys) {
        add_user(json_object_get(jn_users, "outside"), path, user);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void walk_config(
    json_t *jn_users,
    const char *real_dir,
    const char *key,
    json_t *jn_config,
    const char *user
)
{
    if(json_is_string(jn_config)) {
        add_user_of_path(jn_users, real_dir, key, json_string_value(jn_config), user, TRUE);
    } else if(json_is_object(jn_config)) {
        const char *k; json_t *jn_value;
        json_object_foreach(jn_config, k, jn_value) {
            walk_config(jn_users, real_dir, k, jn_value, user);
        }
    } else if(json_is_array(jn_config)) {
        size_t idx; json_t *jn_value;
        json_array_foreach(jn_config, idx, jn_value) {
            walk_config(jn_users, real_dir, key, jn_value, user);
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *key_users_new(const char *keys_dir)
{
    char real_dir[PATH_MAX];
    return json_pack("{s:s, s:{}, s:{}, s:{}}",
        "keys_dir", real_dir_of(keys_dir, real_dir, sizeof(real_dir)),
        "names",
        "needs",
        "outside"
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void key_users_of_config(json_t *jn_users, json_t *jn_config, const char *user)
{
    walk_config(jn_users, text_of(jn_users, "keys_dir"), "", jn_config, user);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void key_users_of_store(json_t *jn_users, json_t *jn_store, const char *user)
{
    const char *attributes[] = {"keys_file", "groups_keys_dir", 0};
    for(int i = 0; attributes[i]; i++) {
        add_user_of_path(
            jn_users,
            text_of(jn_users, "keys_dir"),
            attributes[i],
            text_of(jn_store, attributes[i]),
            user,
            json_is_true(json_object_get(jn_store, "open"))
        );
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void key_users_of_secrets(json_t *jn_users, const char *keys_file, const char *user)
{
    add_user_of_path(
        jn_users, text_of(jn_users, "keys_dir"), "persistent_attrs_keys_file", keys_file, user, TRUE
    );
}

/***************************************************************************
 *  The counts of some keys (not yours), made the first time
 ***************************************************************************/
PRIVATE json_t *counts_of(json_t *jn_names, const char *name)
{
    json_t *jn_name = json_object_get(jn_names, name);
    if(!jn_name) {
        jn_name = json_pack("{s:i, s:i, s:i, s:i, s:i, s:i, s:[], s:[], s:[]}",
            "files", 0,
            "not_safe", 0,
            "not_loaded", 0,
            "not_read", 0,
            "deleted", 0,
            "lost", 0,
            "not_safe_ids",
            "deleted_ids",
            "lost_ids"
        );
        json_object_set_new(jn_names, name, jn_name);
    }
    return jn_name;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void add_count(json_t *jn_name, const char *count)
{
    json_object_set_new(jn_name, count, json_integer(int_of(jn_name, count) + 1));
}

/***************************************************************************
 *  Has a directory a record of a file of it, that is not of a deleted one?
 *  "": the one of the keys, else the one of the groups of that store
 ***************************************************************************/
PRIVATE BOOL has_records(key_copies_t *kc, const char *name)
{
    const char *id; json_t *jn_record;
    json_object_foreach(kc->records, id, jn_record) {
        if(int_of(jn_record, "deleted_t") == 0 && (empty_string(name) ||
                (!empty_string(text_of(jn_record, "group")) && strcmp(text_of(jn_record, "name"), name) == 0))) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *key_copies_names(key_copies_t *kc, json_t *holders)
{
    json_t *jn_names = json_object();
    const char *id; json_t *jn_record;
    json_object_foreach(kc->records, id, jn_record) {
        const char *name = text_of(jn_record, "name");
        const char *group = text_of(jn_record, "group");
        json_t *jn_name = counts_of(jn_names, name);
        BOOL not_read = is_not_read(kc, name, group);
        const char *said = "";
        json_t *jn_ids = NULL;
        if(int_of(jn_record, "deleted_t") > 0) {
            if(not_read) {
                continue;   // its directory cannot be read: nobody knows if it is back
            }
            BOOL lost = is_lost(jn_record);
            add_count(jn_name, lost? "lost" : "deleted");
            jn_ids = json_object_get(jn_name, lost? "lost_ids" : "deleted_ids");
        } else {
            add_count(jn_name, "files");
            if(!copies_of(jn_record, holders, NULL)) {
                add_count(jn_name, "not_safe");
                jn_ids = json_object_get(jn_name, "not_safe_ids");
                if(not_read) {
                    add_count(jn_name, "not_read");
                    said = " (its file cannot be read)";
                } else if(empty_string(text_of(jn_record, "fingerprint"))) {
                    add_count(jn_name, "not_loaded");
                    said = " (its file does not load)";
                }
            }
        }
        if(jn_ids && json_array_size(jn_ids) < MAX_IDS_SAID) {
            json_array_append_new(jn_ids, json_sprintf("%s%s%s%s",
                name, empty_string(group)? "" : ", group ", group, said));
        }
    }

    /*
     *  A directory that was never read: nobody knows its files, nor if they
     *  have a copy
     */
    json_t *jn_not_read;
    json_object_foreach(kc->not_read, id, jn_not_read) {
        if(strchr(id, '/') || has_records(kc, id)) {
            continue;
        }
        const char *what = empty_string(id)? "the directory of the keys" : id;
        json_t *jn_name = counts_of(jn_names, what);
        add_count(jn_name, "not_safe");
        add_count(jn_name, "not_read");
        json_array_append_new(json_object_get(jn_name, "not_safe_ids"), json_sprintf("%s%s (it cannot be read)",
            what, empty_string(id)? "" : ", the directory of its groups"));
    }
    return jn_names;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *key_copies_not_seen(key_copies_t *kc)
{
    json_t *jn_texts = json_array();
    int said = 0;
    const char *id; json_t *jn_not_read;
    json_object_foreach(kc->not_read, id, jn_not_read) {
        if(said == MAX_IDS_SAID) {
            json_array_append_new(jn_texts, json_sprintf(
                "and %d more that cannot be read", (int)json_object_size(kc->not_read) - said));
            break;
        }
        said++;
        json_array_append_new(jn_texts, json_sprintf(
            "%s cannot be read, and what is said here of its keys is of before: %s (%s)",
            empty_string(id)? "the directory of the keys" : strchr(id, '/')? "a file of keys" : "the directory of the keys of some groups",
            text_of(jn_not_read, "path"), strerror((int)int_of(jn_not_read, "errno"))));
    }
    const char *file; json_t *jn_files;
    json_object_foreach(kc->bad_names, file, jn_files) {
        if(strstr(file, ".groups/")) {
            json_array_append_new(jn_texts, json_sprintf(
                "a file of keys has a name that is of no group, and nobody makes a copy of it: %s. Rename it", file));
        } else {
            char files[64] = "";
            if(json_integer_value(jn_files) > 1) {
                snprintf(files, sizeof(files), " (files of keys: %d)", (int)json_integer_value(jn_files));
            }
            json_array_append_new(jn_texts, json_sprintf(
                "%s has a name that no command takes, and nobody makes a copy of it%s. Rename it: [A-Za-z0-9._-], 100 at most, not starting with '.'",
                file, files));
        }
    }
    return jn_texts;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL key_copies_unread(key_copies_t *kc, const char *name, const char *group)
{
    return is_not_read(kc, name, group);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC const char *key_copies_why(key_copies_t *kc, const char *holder)
{
    if(json_object_size(json_object_get(kc->queues, holder)) == 0 &&
            strcmp(text_of(kc->sent, "holder"), holder) != 0) {
        return "";  // the copy that was not made is not to be made any more
    }
    return text_of(json_object_get(kc->waits, holder), "why");
}




                    /***************************
                     *  The keys of other nodes
                     ***************************/




/***************************************************************************
 *  The directory of the copies of a file of keys of a node
 ***************************************************************************/
PRIVATE char *held_dir(
    key_copies_t *kc,
    const char *node_id,
    const char *name,
    const char *group,
    char *bf,
    size_t bfsize
)
{
    if(!key_plain_name_ok(node_id) || !keys_names_ok(name, group)) {
        return NULL;
    }
    char dirname[NAME_MAX + 1];
    char group_dirname[NAME_MAX + 1];
    snprintf(dirname, sizeof(dirname), "%s%s", name, empty_string(group)? ".keys" : ".groups");
    snprintf(group_dirname, sizeof(group_dirname), "%s.keys", group? group : "");
    return build_path(bf, bfsize, kc->keys_dir, HELD_DIR, node_id, dirname,
        empty_string(group)? NULL : group_dirname, NULL);
}

/***************************************************************************
 *  The time of the last ask for a copy, and which one is the last. A list of
 *  {fingerprint, last_t, last}. Yours, NULL (logged) when it cannot be read.
 ***************************************************************************/
PRIVATE json_t *held_files(key_copies_t *kc, const char *dir)
{
    json_t *jn_names = names_in(kc->gobj, dir, ".json", FALSE);
    if(!jn_names) {
        return NULL;    // Error already logged
    }
    json_t *jn_files = json_array();
    json_t *jn_last = NULL;
    struct timespec last = {0, 0};
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *fingerprint = json_string_value(jn_name);
        char filename[NAME_MAX + 1];
        char path[PATH_MAX];
        struct stat st;
        snprintf(filename, sizeof(filename), "%s.json", fingerprint);
        if(!fingerprint_ok(fingerprint) || !build_path(path, sizeof(path), dir, filename, NULL) ||
                stat(path, &st) < 0) {
            continue;
        }
        json_t *jn_file = json_pack("{s:s, s:I, s:b}",
            "fingerprint", fingerprint,
            "last_t", (json_int_t)st.st_mtim.tv_sec,
            "last", 0
        );
        json_array_append_new(jn_files, jn_file);
        if(!jn_last || st.st_mtim.tv_sec > last.tv_sec ||
                (st.st_mtim.tv_sec == last.tv_sec && st.st_mtim.tv_nsec > last.tv_nsec)) {
            jn_last = jn_file;
            last = st.st_mtim;
        }
    }
    if(jn_last) {
        json_object_set_new(jn_last, "last", json_true());
    }
    JSON_DECREF(jn_names)
    return jn_files;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *load_held(key_copies_t *kc, const char *dir, const char *fingerprint)
{
    char filename[NAME_MAX + 1];
    char path[PATH_MAX];
    snprintf(filename, sizeof(filename), "%s.json", fingerprint);
    if(!build_path(path, sizeof(path), dir, filename, NULL) || access(path, F_OK) != 0) {
        return NULL;
    }
    return load_json_from_file(kc->gobj, dir, filename, 0);
}

/***************************************************************************
 *  How many copies this node keeps for another one, and in `jn_row` (not
 *  owned, NULL: nobody asks) what its row says. -1 (logged) on error.
 ***************************************************************************/
PRIVATE int look_at_held_node(key_copies_t *kc, const char *node_id, json_t *jn_row)
{
    char node_dir[PATH_MAX];
    if(!build_path(node_dir, sizeof(node_dir), kc->keys_dir, HELD_DIR, node_id, NULL)) {
        return -1;  // Error already logged
    }
    json_t *jn_dirs = json_array();     // of the copies of each file of keys
    int keys = 0;
    int groups = 0;
    json_t *jn_keys = names_in(kc->gobj, node_dir, ".keys", TRUE);
    json_t *jn_stores = names_in(kc->gobj, node_dir, ".groups", TRUE);
    BOOL good = jn_keys && jn_stores;
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_keys, idx, jn_name) {
        json_array_append_new(jn_dirs, subdir_path(node_dir, json_string_value(jn_name), ".keys"));
        keys++;
    }
    json_array_foreach(jn_stores, idx, jn_name) {
        json_t *jn_dir = subdir_path(node_dir, json_string_value(jn_name), ".groups");
        json_t *jn_groups = jn_dir? names_in(kc->gobj, json_string_value(jn_dir), ".keys", TRUE) : NULL;
        good = good && jn_groups;
        size_t ig; json_t *jn_group;
        json_array_foreach(jn_groups, ig, jn_group) {
            json_array_append_new(jn_dirs,
                subdir_path(json_string_value(jn_dir), json_string_value(jn_group), ".keys"));
            groups++;
        }
        JSON_DECREF(jn_groups)
        JSON_DECREF(jn_dir)
    }
    JSON_DECREF(jn_keys)
    JSON_DECREF(jn_stores)

    int copies = 0;
    json_int_t last_t = 0;
    json_t *jn_last = NULL;     // {dir, fingerprint}
    json_t *jn_dir;
    json_array_foreach(jn_dirs, idx, jn_dir) {
        json_t *jn_files = held_files(kc, json_string_value(jn_dir));
        good = good && jn_files;
        size_t i; json_t *jn_file;
        json_array_foreach(jn_files, i, jn_file) {
            copies++;
            if(!jn_last || int_of(jn_file, "last_t") > last_t) {
                last_t = int_of(jn_file, "last_t");
                JSON_DECREF(jn_last)
                jn_last = json_pack("{s:O, s:O}",
                    "dir", jn_dir, "fingerprint", json_object_get(jn_file, "fingerprint"));
            }
        }
        JSON_DECREF(jn_files)
    }
    if(jn_row) {
        json_t *jn_held = jn_last? load_held(kc, text_of(jn_last, "dir"), text_of(jn_last, "fingerprint")) : NULL;
        json_object_set_new(jn_row, "node_id", json_string(node_id));
        json_object_set_new(jn_row, "hostname", json_string(text_of(jn_held, "hostname")));
        json_object_set_new(jn_row, "keys", json_integer(keys));
        json_object_set_new(jn_row, "groups", json_integer(groups));
        json_object_set_new(jn_row, "copies", json_integer(copies));
        json_object_set_new(jn_row, "last_t", json_integer(last_t));
        JSON_DECREF(jn_held)
    }
    JSON_DECREF(jn_last)
    JSON_DECREF(jn_dirs)
    return good? copies : -1;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int held_key_keep(
    key_copies_t *kc,
    const char *private_path,
    json_t *held,
    char *fingerprint,
    size_t fingerprint_size,
    char *why,
    size_t why_size
)
{
    hgobj gobj = kc->gobj;
    const char *node_id = text_of(held, "node_id");
    const char *name = text_of(held, "name");
    const char *group = text_of(held, "group");
    json_t *jn_wrapped = json_object_get(held, "wrapped");
    char dir[PATH_MAX];
    snprintf(fingerprint, fingerprint_size, "%s", "");
    snprintf(why, why_size, "%s", "");
    const char *cause = NULL;

    json_t *jn_public = access(private_path, F_OK) == 0? tranger2_wrap_public_key(gobj, private_path) : NULL;
    if(!jn_public) {
        cause = "this node has no wrap key (node-wrap-key makes it)";
    } else if(!json_is_object(jn_wrapped) ||
            json_dumpb(jn_wrapped, NULL, 0, JSON_COMPACT) > MAX_WRAPPED_KEYS) {
        cause = "it is no copy of keys, or it is too big";
    } else if(!held_dir(kc, node_id, name, group, dir, sizeof(dir))) {
        cause = "the names of its node, of its keys or of its group are not good";
    } else if(strcmp(text_of(jn_wrapped, "recipient_fingerprint"), text_of(jn_public, "fingerprint")) != 0) {
        cause = "it is wrapped for another key than the one of this node: node-wrap-key here, and add-key-holder again there";
    }
    JSON_DECREF(jn_public)

    json_t *jn_info = !cause? tranger2_wrapped_keys_info(gobj, jn_wrapped, private_path) : NULL;
    if(!jn_info && !cause) {
        cause = "it does not open with the wrap key of this node";  // Error already logged
    }
    if(cause) {
        snprintf(why, why_size, "%s", cause);
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "A copy of the keys of another node is not kept",
            "node",         "%s", node_id,
            "name",         "%s", name,
            "group",        "%s", group,
            "cause",        "%s", cause,
            NULL
        );
        return -1;
    }
    snprintf(fingerprint, fingerprint_size, "%s", text_of(jn_info, "fingerprint"));
    JSON_DECREF(jn_info)

    /*
     *  The one that is here is opened too: the node asks once a day to know
     *  that its copy is good, not that it was
     */
    char filename[NAME_MAX + 1];
    char path[PATH_MAX];
    snprintf(filename, sizeof(filename), "%s.json", fingerprint);
    if(!build_path(path, sizeof(path), dir, filename, NULL)) {
        snprintf(why, why_size, "%s", "its path is too long");    // Error already logged
        return -1;
    }
    json_t *jn_kept = load_held(kc, dir, fingerprint);
    BOOL is_kept = jn_kept? TRUE : FALSE;
    json_t *jn_kept_wrapped = json_object_get(jn_kept, "wrapped");
    if(jn_kept && strcmp(text_of(jn_kept_wrapped, "recipient_fingerprint"),
            text_of(jn_wrapped, "recipient_fingerprint")) == 0) {
        json_t *jn_kept_info = tranger2_wrapped_keys_info(gobj, jn_kept_wrapped, private_path);
        BOOL same = strcmp(text_of(jn_kept_info, "fingerprint"), fingerprint) == 0;
        JSON_DECREF(jn_kept_info)
        if(!same) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_OPERATIONAL,
                "msg",          "%s", "The copy that was here of the keys of another node is not good any more: the new one takes its place",
                "path",         "%s", path,
                NULL
            );
        }
        if(same) {
            JSON_DECREF(jn_kept)
            if(utimensat(AT_FDCWD, path, NULL, 0) < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot set the time of a copy of the keys of another node",
                    "path",         "%s", path,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
            }
            return 0;
        }
    }
    JSON_DECREF(jn_kept)

    struct stat st;
    if(look_at_path(kc->keys_dir, &st) > 0 && (st.st_dev != kc->held_dev || st.st_ino != kc->held_ino)) {
        json_object_clear(kc->held_count);      // of another disk
        kc->held_dev = st.st_dev;
        kc->held_ino = st.st_ino;
    }
    json_t *jn_count = json_object_get(kc->held_count, node_id);
    json_int_t count = jn_count? json_integer_value(jn_count) : look_at_held_node(kc, node_id, NULL);
    if(count < 0 || (!is_kept && count >= MAX_HELD_OF_NODE)) {
        cause = count < 0?
            "the copies of the node cannot be read" :   // Error already logged
            "there are too many copies of the node (delete-held-key)";
    } else {
        json_t *jn_held = json_pack("{s:s, s:s, s:s, s:s, s:s, s:I, s:O}",
            "node_id", node_id,
            "hostname", text_of(held, "hostname"),
            "name", name,
            "group", group,
            "keys_fingerprint", fingerprint,
            "t", (json_int_t)time(NULL),
            "wrapped", jn_wrapped
        );
        if(save_json(gobj, dir, filename, jn_held, TRUE) < 0) {
            cause = "it cannot be written";  // Error already logged
        }
        JSON_DECREF(jn_held)
    }
    if(cause) {
        snprintf(why, why_size, "%s", cause);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "A copy of the keys of another node is not kept",
            "node",         "%s", node_id,
            "name",         "%s", name,
            "group",        "%s", group,
            "cause",        "%s", cause,
            NULL
        );
        return -1;
    }
    json_object_set_new(kc->held_count, node_id, json_integer(count + (is_kept? 0 : 1)));
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INFO,
        "msg",          "%s", "Copy of the keys of another node kept",
        "node",         "%s", node_id,
        "hostname",     "%s", text_of(held, "hostname"),
        "name",         "%s", name,
        "group",        "%s", group,
        "keys_fingerprint", "%s", fingerprint,
        NULL
    );
    return 0;
}

/***************************************************************************
 *  The groups of a store of a node that have copies here. Yours, NULL
 *  (logged) when they cannot be read.
 ***************************************************************************/
PRIVATE json_t *held_groups(key_copies_t *kc, const char *node_id, const char *name)
{
    char dir[PATH_MAX];
    char dirname[NAME_MAX + 1];
    snprintf(dirname, sizeof(dirname), "%s.groups", name);
    return build_path(dir, sizeof(dir), kc->keys_dir, HELD_DIR, node_id, dirname, NULL)?
        names_in(kc->gobj, dir, ".keys", TRUE) : NULL;
}

/***************************************************************************
 *  The stores of a node with copies here, {name: true}, the ones that have
 *  only copies of their groups too. Yours, NULL (logged) when they cannot
 *  be read.
 ***************************************************************************/
PRIVATE json_t *held_names(key_copies_t *kc, const char *node_id)
{
    char dir[PATH_MAX];
    if(!build_path(dir, sizeof(dir), kc->keys_dir, HELD_DIR, node_id, NULL)) {
        return NULL;    // Error already logged
    }
    json_t *jn_names = json_object();
    const char *suffixes[] = {".keys", ".groups", 0};
    for(int i = 0; suffixes[i]; i++) {
        json_t *jn_list = names_in(kc->gobj, dir, suffixes[i], TRUE);
        if(!jn_list) {
            JSON_DECREF(jn_names)   // Error already logged
            return NULL;
        }
        size_t idx; json_t *jn_name;
        json_array_foreach(jn_list, idx, jn_name) {
            json_object_set_new(jn_names, json_string_value(jn_name), json_true());
        }
        JSON_DECREF(jn_list)
    }
    return jn_names;
}

/***************************************************************************
 *  A row for each copy of a file of keys. `groups` of its store have copies:
 *  with no copy of the keys of the store, its row says only that.
 ***************************************************************************/
PRIVATE int add_held_rows(
    key_copies_t *kc,
    json_t *jn_rows,
    const char *node_id,
    const char *name,
    const char *group,
    int groups
)
{
    char dir[PATH_MAX];
    if(!held_dir(kc, node_id, name, group, dir, sizeof(dir))) {
        return 0;   // no name of this file makes it
    }
    json_t *jn_files = held_files(kc, dir);
    if(!jn_files) {
        return -1;  // Error already logged
    }
    size_t idx; json_t *jn_file;
    json_array_foreach(jn_files, idx, jn_file) {
        json_t *jn_held = load_held(kc, dir, text_of(jn_file, "fingerprint"));
        json_array_append_new(jn_rows, json_pack("{s:s, s:s, s:s, s:s, s:s, s:I, s:I, s:O, s:i}",
            "node_id", node_id,
            "hostname", text_of(jn_held, "hostname"),
            "name", name,
            "group", group,
            "keys_fingerprint", text_of(jn_file, "fingerprint"),
            "t", int_of(jn_held, "t"),
            "last_t", int_of(jn_file, "last_t"),
            "last", json_object_get(jn_file, "last"),
            "groups", groups
        ));
        JSON_DECREF(jn_held)
    }
    if(json_array_size(jn_files) == 0 && groups > 0) {
        json_array_append_new(jn_rows, json_pack("{s:s, s:s, s:s, s:s, s:s, s:I, s:I, s:b, s:i}",
            "node_id", node_id,
            "hostname", "",
            "name", name,
            "group", "",
            "keys_fingerprint", "",
            "t", (json_int_t)0,
            "last_t", (json_int_t)0,
            "last", 0,
            "groups", groups
        ));
    }
    JSON_DECREF(jn_files)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *held_keys_list(key_copies_t *kc, const char *node_id, const char *name)
{
    json_t *jn_rows = json_array();
    char dir[PATH_MAX];
    size_t idx; json_t *jn_name;
    int ret = 0;

    if(empty_string(node_id)) {
        json_t *jn_nodes = build_path(dir, sizeof(dir), kc->keys_dir, HELD_DIR, NULL)?
            names_in(kc->gobj, dir, "", TRUE) : NULL;
        ret = jn_nodes? 0 : -1;
        json_array_foreach(jn_nodes, idx, jn_name) {
            json_t *jn_row = json_object();
            if(look_at_held_node(kc, json_string_value(jn_name), jn_row) < 0) {
                ret = -1;   // Error already logged
            }
            json_array_append_new(jn_rows, jn_row);
        }
        JSON_DECREF(jn_nodes)
    } else if(!empty_string(name)) {
        json_t *jn_groups = held_groups(kc, node_id, name);
        ret = jn_groups? 0 : -1;
        json_array_foreach(jn_groups, idx, jn_name) {
            ret += add_held_rows(kc, jn_rows, node_id, name, json_string_value(jn_name), 0);
        }
        JSON_DECREF(jn_groups)
    } else {
        json_t *jn_names = held_names(kc, node_id);
        ret = jn_names? 0 : -1;
        const char *store; json_t *jn_true;
        json_object_foreach(jn_names, store, jn_true) {
            json_t *jn_groups = held_groups(kc, node_id, store);
            int groups = (int)json_array_size(jn_groups);
            ret += jn_groups? 0 : -1;
            JSON_DECREF(jn_groups)
            ret += add_held_rows(kc, jn_rows, node_id, store, "", groups);
        }
        JSON_DECREF(jn_names)
    }
    if(ret < 0) {
        JSON_DECREF(jn_rows)    // Error already logged
        return NULL;
    }
    return jn_rows;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *held_key_load(
    key_copies_t *kc,
    const char *node_id,
    const char *name,
    const char *group,
    const char *keys_fingerprint
)
{
    char dir[PATH_MAX];
    char fingerprint[NAME_MAX + 1];
    lower_fingerprint(keys_fingerprint, fingerprint, sizeof(fingerprint));
    if(!held_dir(kc, node_id, name, group, dir, sizeof(dir)) ||
            (!empty_string(fingerprint) && !fingerprint_ok(fingerprint))) {
        return NULL;
    }
    if(!empty_string(fingerprint)) {
        return load_held(kc, dir, fingerprint);
    }
    json_t *jn_held = NULL;
    json_t *jn_files = held_files(kc, dir);
    size_t idx; json_t *jn_file;
    json_array_foreach(jn_files, idx, jn_file) {
        if(json_is_true(json_object_get(jn_file, "last"))) {
            jn_held = load_held(kc, dir, text_of(jn_file, "fingerprint"));
            break;
        }
    }
    JSON_DECREF(jn_files)
    return jn_held;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int held_key_delete(
    key_copies_t *kc,
    const char *node_id,
    const char *name,
    const char *group,
    const char *keys_fingerprint,
    int *failed
)
{
    char dir[PATH_MAX];
    if(!held_dir(kc, node_id, name, group, dir, sizeof(dir))) {
        return 0;
    }
    json_t *jn_files = held_files(kc, dir);
    if(!jn_files) {
        (*failed)++;    // Error already logged
        return 0;
    }
    int deleted = 0;
    size_t idx; json_t *jn_file;
    json_array_foreach(jn_files, idx, jn_file) {
        const char *fingerprint = text_of(jn_file, "fingerprint");
        if(!empty_string(keys_fingerprint) && strcasecmp(keys_fingerprint, fingerprint) != 0) {
            continue;
        }
        char filename[NAME_MAX + 1];
        char path[PATH_MAX];
        snprintf(filename, sizeof(filename), "%s.json", fingerprint);
        if(!build_path(path, sizeof(path), dir, filename, NULL)) {
            (*failed)++;    // Error already logged
        } else if(unlink(path) < 0) {
            (*failed)++;
            gobj_log_error(kc->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot delete a copy of the keys of another node",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        } else {
            deleted++;
        }
    }
    JSON_DECREF(jn_files)
    json_object_del(kc->held_count, node_id);

    char tmp[PATH_MAX];
    if(build_path(tmp, sizeof(tmp), dir, TMP_NAME, NULL)) {
        unlink(tmp);    // what a power cut left: there is none almost always
    }

    /*
     *  The directories with nothing left, up to the one of the node: rmdir()
     *  takes only an empty one
     */
    int levels = empty_string(group)? 2 : 3;
    for(int i = 0; i < levels && rmdir(dir) == 0; i++) {
        char *slash = strrchr(dir, '/');
        if(!slash) {
            break;
        }
        *slash = 0;
    }
    return deleted;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int held_keys_delete(key_copies_t *kc, const char *node_id, const char *name, int *failed)
{
    if(!key_plain_name_ok(node_id) || (!empty_string(name) && !key_plain_name_ok(name))) {
        return 0;
    }
    json_t *jn_names = empty_string(name)? held_names(kc, node_id) : json_pack("{s:b}", name, 1);
    if(!jn_names) {
        (*failed)++;        // Error already logged
    }
    int deleted = 0;
    const char *store; json_t *jn_true;
    json_object_foreach(jn_names, store, jn_true) {
        json_t *jn_groups = held_groups(kc, node_id, store);
        if(!jn_groups) {
            (*failed)++;    // Error already logged
        }
        size_t idx; json_t *jn_group;
        json_array_foreach(jn_groups, idx, jn_group) {
            deleted += held_key_delete(kc, node_id, store, json_string_value(jn_group), "", failed);
        }
        JSON_DECREF(jn_groups)
        deleted += held_key_delete(kc, node_id, store, "", "", failed);
    }
    JSON_DECREF(jn_names)
    return deleted;
}
