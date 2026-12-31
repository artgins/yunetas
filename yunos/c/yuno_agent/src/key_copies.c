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
    json_t *queues;     // {holder: {id: true}}: the copies to make
    json_t *waits;      // {holder: {until, wait, why, id}}: its last copy was not made
    json_t *sent;       // {holder, id, fingerprint, until}: waits for its answer
    uint64_t t_ask_again;
    uint64_t t_trust_ends;  // the first copy that is not safe any more, if nobody confirms it
    json_t *held_count; // {node_id: copies kept}
    json_t *bad_names;  // {id: true}: files of keys that the last look took no copy of
    BOOL unread;        // the last look could not read the files of keys
};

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
 *  The names in a directory that end in `suffix`, without it: the files, or
 *  the directories. An empty list when there is no directory, NULL (logged)
 *  when it cannot be read. Yours.
 ***************************************************************************/
PRIVATE json_t *names_in(hgobj gobj, const char *dir, const char *suffix, BOOL directories)
{
    DIR *dp = opendir(dir);
    if(!dp) {
        if(errno == ENOENT) {
            return json_array();
        }
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read a directory of the keys of the stores",
            "path",         "%s", dir,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return NULL;
    }
    size_t suffix_len = strlen(suffix);
    json_t *jn_names = json_array();
    struct dirent *entry;
    while((entry = readdir(dp)) != NULL) {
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
        if(directories? is_directory(path) : is_regular_file(path)) {
            json_array_append_new(jn_names, json_stringn(filename, len - suffix_len));
        }
    }
    closedir(dp);
    return jn_names;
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
 *  a person said is in no other place.
 ***************************************************************************/
PRIVATE int save_record(key_copies_t *kc, json_t *jn_record, BOOL sync)
{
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
 *  The records of a directory. One that does not load is made again by the
 *  next look: its copies are asked for again, and one made by hand has to be
 *  confirmed again.
 ***************************************************************************/
PRIVATE void load_records(key_copies_t *kc, const char *dir)
{
    json_t *jn_names = names_in(kc->gobj, dir, ".json", FALSE);
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        char filename[NAME_MAX + 1];
        snprintf(filename, sizeof(filename), "%s.json", json_string_value(jn_name));
        json_t *jn_record = load_json_from_file(kc->gobj, dir, filename, 0);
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
        char id[ID_SIZE];
        json_object_set_new(kc->records, id_of(name, group, id, sizeof(id)), jn_record);
    }
    JSON_DECREF(jn_names)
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

    char dir[PATH_MAX];
    if(build_path(dir, sizeof(dir), keys_dir, COPIES_DIR, NULL)) {
        load_records(kc, dir);
        json_t *jn_stores = names_in(gobj, dir, ".groups", TRUE);
        size_t idx; json_t *jn_store;
        json_array_foreach(jn_stores, idx, jn_store) {
            char dirname[NAME_MAX + 1];
            char groups_dir[PATH_MAX];
            snprintf(dirname, sizeof(dirname), "%s.groups", json_string_value(jn_store));
            if(build_path(groups_dir, sizeof(groups_dir), dir, dirname, NULL)) {
                load_records(kc, groups_dir);
            }
        }
        JSON_DECREF(jn_stores)
    }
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
    GBMEM_FREE(kc)
}

/***************************************************************************
 *  A file of keys of the disk in `jn_files`: {id: {name, group, stamp, t}}.
 *  The stamp changes when anything writes the file, or puts another one
 *  in its place. A person can put a file with any name in the directory: one
 *  that no command takes has no copy, and it is said once (`jn_bad`).
 ***************************************************************************/
PRIVATE void add_file(key_copies_t *kc, json_t *jn_files, json_t *jn_bad, const char *name, const char *group)
{
    char path[PATH_MAX];
    char id[ID_SIZE];
    struct stat st;
    id_of(name, group, id, sizeof(id));
    if(!keys_names_ok(name, group)) {
        json_object_set_new(jn_bad, id, json_true());
        if(!json_object_get(kc->bad_names, id)) {
            gobj_log_error(kc->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "No command takes the name of this file of keys: no copy of it is made. Rename it",
                "name",         "%s", name,
                "group",        "%s", group,
                NULL
            );
        }
        return;
    }
    if(!keys_path(kc, name, group, ".keys", path, sizeof(path)) || stat(path, &st) < 0) {
        return;     // Error already logged, or deleted since the directory was read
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
 *  The files of keys of the disk, NULL (logged) when a directory of them
 *  cannot be read: a file that is not seen is not a file deleted. Yours.
 ***************************************************************************/
PRIVATE json_t *files_of_keys(key_copies_t *kc)
{
    json_t *jn_names = names_in(kc->gobj, kc->keys_dir, ".keys", FALSE);
    json_t *jn_stores = jn_names? names_in(kc->gobj, kc->keys_dir, ".groups", TRUE) : NULL;
    json_t *jn_files = jn_stores? json_object() : NULL;
    json_t *jn_bad = json_object();

    size_t idx; json_t *jn_name;
    if(jn_files) {
        json_array_foreach(jn_names, idx, jn_name) {
            add_file(kc, jn_files, jn_bad, json_string_value(jn_name), "");
        }
        json_array_foreach(jn_stores, idx, jn_name) {
            const char *name = json_string_value(jn_name);
            char dirname[NAME_MAX + 1];
            char dir[PATH_MAX];
            snprintf(dirname, sizeof(dirname), "%s.groups", name);
            json_t *jn_groups = build_path(dir, sizeof(dir), kc->keys_dir, dirname, NULL)?
                names_in(kc->gobj, dir, ".keys", FALSE) : NULL;
            if(!jn_groups) {
                JSON_DECREF(jn_files)   // Error already logged
                break;
            }
            size_t ig; json_t *jn_group;
            json_array_foreach(jn_groups, ig, jn_group) {
                add_file(kc, jn_files, jn_bad, name, json_string_value(jn_group));
            }
            JSON_DECREF(jn_groups)
        }
    }
    JSON_DECREF(jn_names)
    JSON_DECREF(jn_stores)
    if(jn_files) {
        JSON_DECREF(kc->bad_names)
        kc->bad_names = jn_bad;
    } else {
        JSON_DECREF(jn_bad)
    }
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
 *  A file of keys that is there: its record says what it has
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
    if(!jn_record) {
        jn_record = json_pack("{s:s, s:s, s:s, s:I, s:I, s:I, s:{}, s:{}}",
            "name", name,
            "group", group,
            "fingerprint", "",
            "created_t", int_of(jn_file, "t"),
            "changed_t", int_of(jn_file, "t"),
            "deleted_t", (json_int_t)0,
            "copies",
            "by_hand"
        );
        json_object_set_new(kc->records, id, jn_record);
    } else if(int_of(jn_record, "deleted_t") > 0) {
        json_object_set_new(jn_record, "deleted_t", json_integer(0));
        json_object_set_new(jn_record, "created_t", json_integer(int_of(jn_file, "t")));
    }

    char path[PATH_MAX];
    json_t *jn_info = keys_path(kc, name, group, ".keys", path, sizeof(path))?
        tranger2_keys_file_info(kc->gobj, path) : NULL;     // Error already logged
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
 *  A file of keys that is not there any more. Its record stays while there
 *  are copies of it: its keys open the store, and somebody has them.
 ***************************************************************************/
PRIVATE void file_is_gone(key_copies_t *kc, const char *id)
{
    json_t *jn_record = json_object_get(kc->records, id);
    if(int_of(jn_record, "deleted_t") == 0) {
        const char *name = text_of(jn_record, "name");
        const char *group = text_of(jn_record, "group");
        char mark[PATH_MAX];
        if(keys_path(kc, name, group, ".gone", mark, sizeof(mark)) && access(mark, F_OK) != 0) {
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
        if(json_object_size(json_object_get(jn_record, "copies")) > 0 ||
                json_object_size(json_object_get(jn_record, "by_hand")) > 0) {
            save_record(kc, jn_record, FALSE);  // Error already logged
            return;
        }
    }
    if(json_object_size(json_object_get(jn_record, "copies")) == 0 &&
            json_object_size(json_object_get(jn_record, "by_hand")) == 0) {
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
        strcmp(text_of(jn_copy, "wrapped_for"), text_of(jn_holder, "fingerprint")) == 0;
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
            json_t *jn_copy = json_object_get(json_object_get(jn_record, "copies"), holder);
            json_int_t t = int_of(jn_copy, "t");
            BOOL good = is_in_holder(jn_copy, jn_holder) &&
                strcmp(text_of(jn_copy, "fingerprint"), fingerprint) == 0;
            if(good && left_of(t, TRUST_COPY, now) > 0) {
                bring_near(&kc->t_trust_ends, left_of(t, TRUST_COPY, now));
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
    kc->t_ask_again = 0;
    kc->t_trust_ends = 0;
    json_t *jn_files = files_of_keys(kc);
    kc->unread = jn_files? FALSE : TRUE;
    if(!jn_files) {
        return -1;  // Error already logged
    }
    const char *id; json_t *jn_file; void *n;
    json_object_foreach(jn_files, id, jn_file) {
        look_at_file(kc, id, jn_file);
    }
    json_t *jn_record;
    json_object_foreach_safe(kc->records, n, id, jn_record) {
        if(!json_object_get(jn_files, id)) {
            char id_[ID_SIZE];      // `id` is the key of the record that goes
            snprintf(id_, sizeof(id_), "%s", id);
            file_is_gone(kc, id_);
        }
    }
    JSON_DECREF(jn_files)

    const char *holder; json_t *jn_wait;
    json_object_foreach_safe(kc->waits, n, holder, jn_wait) {
        if(!json_object_get(holders, holder)) {
            json_object_del(kc->waits, holder);
        }
    }
    make_queues(kc, holders);
    return 0;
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
 *  until a copy is made.
 ***************************************************************************/
PRIVATE void copy_not_made(key_copies_t *kc, const char *holder, const char *id, const char *why)
{
    json_t *jn_wait = json_object_get(kc->waits, holder);
    json_int_t wait = int_of(jn_wait, "wait") * 2;
    wait = MIN(MAX(wait, (json_int_t)kc->retry_ms), MAX_RETRY);
    if(!jn_wait) {
        json_t *jn_record = json_object_get(kc->records, id);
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
    json_object_set_new(kc->waits, holder, json_pack("{s:I, s:I, s:s, s:s}",
        "until", (json_int_t)start_msectimer((uint64_t)wait),
        "wait", wait,
        "why", why,
        "id", id
    ));
    json_t *jn_queue = json_object_get(kc->queues, holder);
    if(jn_queue) {
        json_object_set_new(jn_queue, id, json_true());     // the last one: it never stops the others
    }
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
                copy_not_made(kc, holder, id, "the keys could not be wrapped (see the log)");
                break;
            }
            kc->sent = json_pack("{s:s, s:s, s:s, s:s, s:I}",
                "holder", holder,
                "node_id", text_of(jn_holder, "node_id"),
                "id", id,
                "fingerprint", text_of(jn_wrapped, "keys_fingerprint"),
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
    json_t *jn_record = json_object_get(kc->records, id);
    if(!holder || !jn_record) {
        return -1;
    }
    BOOL waited = kc->sent && strcmp(text_of(kc->sent, "id"), id) == 0 &&
        strcmp(text_of(kc->sent, "node_id"), node_id) == 0;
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
        copy_not_made(kc, holder, id, text_of(jn_answer, "comment"));
        return 0;
    }

    /*
     *  An answer that came late is as good, when it is about the same keys
     */
    if(strcmp(fingerprint, waited? text_of(kc->sent, "fingerprint") : text_of(jn_record, "fingerprint")) != 0) {
        return -1;
    }
    if(waited) {
        JSON_DECREF(kc->sent)
    }
    if(json_object_get(kc->waits, holder)) {
        json_object_del(kc->waits, holder);
        gobj_log_info(kc->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_OPERATIONAL,
            "msg",          "%s", "The copies of the keys of the stores are made again",
            "holder",       "%s", holder,
            NULL
        );
    }
    json_object_set_new(json_object_get(jn_record, "copies"), holder, json_pack("{s:s, s:s, s:s, s:s, s:I}",
        "node_id", node_id,
        "hostname", text_of(jn_answer, "holder_hostname"),
        "wrapped_for", text_of(jn_holder, "fingerprint"),
        "fingerprint", fingerprint,
        "t", (json_int_t)time(NULL)
    ));
    save_record(kc, jn_record, FALSE);  // Error already logged
    if(strcmp(fingerprint, text_of(jn_record, "fingerprint")) == 0) {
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
    copy_not_made(kc, text_of(jn_sent, "holder"), text_of(jn_sent, "id"), "no answer in time");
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
 *  What a person says of the copy in `place` of a file of keys. FALSE: there
 *  is nothing to say.
 ***************************************************************************/
PRIVATE BOOL say_by_hand(key_copies_t *kc, json_t *jn_record, const char *place, BOOL gone, BOOL sync)
{
    json_t *jn_copies = json_object_get(jn_record, "copies");
    json_t *jn_by_hand = json_object_get(jn_record, "by_hand");
    if(gone) {
        if(!json_object_get(jn_copies, place) && !json_object_get(jn_by_hand, place)) {
            return FALSE;
        }
        json_object_del(jn_copies, place);
        json_object_del(jn_by_hand, place);
    } else {
        const char *fingerprint = text_of(jn_record, "fingerprint");
        if(int_of(jn_record, "deleted_t") > 0 || empty_string(fingerprint)) {
            return FALSE;
        }
        json_object_set_new(jn_by_hand, place, json_pack("{s:s, s:I}",
            "fingerprint", fingerprint,
            "t", (json_int_t)time(NULL)
        ));
    }
    save_record(kc, jn_record, sync);   // Error already logged
    return TRUE;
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
    BOOL gone
)
{
    int files = 0;
    const char *id; json_t *jn_record; void *n;
    json_object_foreach_safe(kc->records, n, id, jn_record) {
        if(strcmp(text_of(jn_record, "name"), name) != 0 ||
                (!all_groups && strcmp(text_of(jn_record, "group"), group) != 0) ||
                !say_by_hand(kc, jn_record, place, gone, !all_groups)) {
            continue;
        }
        files++;
        if(int_of(jn_record, "deleted_t") > 0) {
            char id_[ID_SIZE];      // `id` is the key of the record that goes
            snprintf(id_, sizeof(id_), "%s", id);
            file_is_gone(kc, id_);  // with no copies left, its record goes
        }
    }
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
    const char *fingerprint = int_of(jn_record, "deleted_t") > 0? "" : text_of(jn_record, "fingerprint");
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
    return json_pack("{s:s, s:s, s:s, s:I, s:I, s:I, s:b, s:o}",
        "name", text_of(jn_record, "name"),
        "group", text_of(jn_record, "group"),
        "fingerprint", text_of(jn_record, "fingerprint"),
        "created_t", int_of(jn_record, "created_t"),
        "changed_t", int_of(jn_record, "changed_t"),
        "deleted_t", int_of(jn_record, "deleted_t"),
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
    json_t *jn_dirs = json_array();
    json_t *jn_stores = names_in(kc->gobj, kc->keys_dir, ".groups", TRUE);  // NULL is logged
    size_t idx; json_t *jn_store;
    json_array_foreach(jn_stores, idx, jn_store) {
        json_t *jn_dir = subdir_path(kc->keys_dir, json_string_value(jn_store), ".groups");
        if(jn_dir) {
            json_array_append_new(jn_dirs, jn_dir);     // else Error already logged
        }
    }
    JSON_DECREF(jn_stores)
    return jn_dirs;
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
 *  A text of a configuration: a file of keys, or the directory of the groups
 *  of one. `key` is the name of the attribute that has it, with the name of
 *  its gobj before a dot in the `global` of a configuration.
 ***************************************************************************/
PRIVATE void add_user_of_path(
    json_t *jn_users,
    const char *keys_dir,
    const char *key,
    const char *path,
    const char *user
)
{
    size_t dir_len = strlen(keys_dir);
    while(dir_len > 1 && keys_dir[dir_len - 1] == '/') {
        dir_len--;
    }
    size_t len = strlen(path);
    while(len > 1 && path[len - 1] == '/') {
        len--;
    }
    const char *suffixes[] = {".keys", ".groups", 0};
    if(len > dir_len + 1 && strncmp(path, keys_dir, dir_len) == 0 && path[dir_len] == '/') {
        const char *name = path + dir_len + 1;
        size_t name_len = len - dir_len - 1;
        for(int i = 0; suffixes[i]; i++) {
            size_t suffix_len = strlen(suffixes[i]);
            if(name_len > suffix_len && !memchr(name, '/', name_len) &&
                    strncmp(name + name_len - suffix_len, suffixes[i], suffix_len) == 0) {
                json_t *jn_name = json_stringn(name, name_len - suffix_len);
                if(jn_name) {
                    add_user(json_object_get(jn_users, "names"), json_string_value(jn_name), user);
                }
                JSON_DECREF(jn_name)
                return;
            }
        }
    }
    const char *dot = strrchr(key, '.');
    const char *attribute = dot? dot + 1 : key;
    if(len > 0 && (strcmp(attribute, "keys_file") == 0 || strcmp(attribute, "groups_keys_dir") == 0)) {
        add_user(json_object_get(jn_users, "outside"), path, user);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void walk_config(
    json_t *jn_users,
    const char *keys_dir,
    const char *key,
    json_t *jn_config,
    const char *user
)
{
    if(json_is_string(jn_config)) {
        add_user_of_path(jn_users, keys_dir, key, json_string_value(jn_config), user);
    } else if(json_is_object(jn_config)) {
        const char *k; json_t *jn_value;
        json_object_foreach(jn_config, k, jn_value) {
            walk_config(jn_users, keys_dir, k, jn_value, user);
        }
    } else if(json_is_array(jn_config)) {
        size_t idx; json_t *jn_value;
        json_array_foreach(jn_config, idx, jn_value) {
            walk_config(jn_users, keys_dir, key, jn_value, user);
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void key_users_of_config(json_t *jn_users, const char *keys_dir, json_t *jn_config, const char *user)
{
    const char *tables[] = {"names", "outside", 0};
    for(int i = 0; tables[i]; i++) {
        if(!json_object_get(jn_users, tables[i])) {
            json_object_set_new(jn_users, tables[i], json_object());
        }
    }
    walk_config(jn_users, keys_dir, "", jn_config, user);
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
        json_t *jn_name = json_object_get(jn_names, name);
        if(!jn_name) {
            jn_name = json_pack("{s:i, s:i, s:i, s:[], s:[]}",
                "files", 0,
                "not_safe", 0,
                "deleted", 0,
                "not_safe_ids",
                "deleted_ids"
            );
            json_object_set_new(jn_names, name, jn_name);
        }
        const char *count = "files";
        json_t *jn_ids = NULL;
        if(int_of(jn_record, "deleted_t") > 0) {
            count = "deleted";
            jn_ids = json_object_get(jn_name, "deleted_ids");
        } else if(!copies_of(jn_record, holders, NULL)) {
            json_object_set_new(jn_name, "not_safe", json_integer(int_of(jn_name, "not_safe") + 1));
            jn_ids = json_object_get(jn_name, "not_safe_ids");
        }
        json_object_set_new(jn_name, count, json_integer(int_of(jn_name, count) + 1));
        if(jn_ids && json_array_size(jn_ids) < MAX_IDS_SAID) {
            BOOL bad_file = int_of(jn_record, "deleted_t") == 0 && empty_string(text_of(jn_record, "fingerprint"));
            json_array_append_new(jn_ids, json_sprintf("%s%s%s%s",
                name, empty_string(group)? "" : ", group ", group, bad_file? " (its file does not load)" : ""));
        }
    }
    return jn_names;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *key_copies_not_seen(key_copies_t *kc)
{
    json_t *jn_texts = json_array();
    if(kc->unread) {
        json_array_append_new(jn_texts, json_sprintf(
            "the directory of the keys cannot be read, and what is said here of the keys is of before: %s (see the log)",
            kc->keys_dir));
    }
    const char *id; json_t *jn_true;
    json_object_foreach(kc->bad_names, id, jn_true) {
        const char *slash = strchr(id, '/');
        json_array_append_new(jn_texts, json_sprintf(
            "a file of keys has a name that no command takes, and nobody makes a copy of it: %.*s%s%s. Rename it: [A-Za-z0-9._-], 100 at most, not starting with '.'",
            slash? (int)(slash - id) : (int)strlen(id), id,
            slash && slash[1]? ", group " : "", slash? slash + 1 : ""));
    }
    return jn_texts;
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
    if(!held_dir(kc, node_id, name, group, dir, sizeof(dir)) ||
            (!empty_string(keys_fingerprint) && !fingerprint_ok(keys_fingerprint))) {
        return NULL;
    }
    if(!empty_string(keys_fingerprint)) {
        return load_held(kc, dir, keys_fingerprint);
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
    const char *keys_fingerprint
)
{
    char dir[PATH_MAX];
    if(!held_dir(kc, node_id, name, group, dir, sizeof(dir))) {
        return 0;
    }
    json_t *jn_files = held_files(kc, dir);
    if(!jn_files) {
        return -1;  // Error already logged
    }
    int deleted = 0;
    BOOL good = TRUE;
    size_t idx; json_t *jn_file;
    json_array_foreach(jn_files, idx, jn_file) {
        const char *fingerprint = text_of(jn_file, "fingerprint");
        if(!empty_string(keys_fingerprint) && strcmp(keys_fingerprint, fingerprint) != 0) {
            continue;
        }
        char filename[NAME_MAX + 1];
        char path[PATH_MAX];
        snprintf(filename, sizeof(filename), "%s.json", fingerprint);
        if(!build_path(path, sizeof(path), dir, filename, NULL)) {
            good = FALSE;   // Error already logged
        } else if(unlink(path) < 0) {
            good = FALSE;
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
    return good? deleted : -1;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int held_keys_delete(key_copies_t *kc, const char *node_id, const char *name)
{
    if(!key_plain_name_ok(node_id) || (!empty_string(name) && !key_plain_name_ok(name))) {
        return 0;
    }
    json_t *jn_names = empty_string(name)? held_names(kc, node_id) : json_pack("{s:b}", name, 1);
    int deleted = 0;
    BOOL good = jn_names? TRUE : FALSE;     // Error already logged
    const char *store; json_t *jn_true;
    json_object_foreach(jn_names, store, jn_true) {
        json_t *jn_groups = held_groups(kc, node_id, store);
        good = good && jn_groups;           // Error already logged
        size_t idx; json_t *jn_group;
        json_array_foreach(jn_groups, idx, jn_group) {
            int n = held_key_delete(kc, node_id, store, json_string_value(jn_group), "");
            good = good && n >= 0;          // Error already logged
            deleted += MAX(n, 0);
        }
        JSON_DECREF(jn_groups)
        int n = held_key_delete(kc, node_id, store, "", "");
        good = good && n >= 0;              // Error already logged
        deleted += MAX(n, 0);
    }
    JSON_DECREF(jn_names)
    return good? deleted : -1;
}
