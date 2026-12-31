/****************************************************************************
 *          test_cipher_groups.c
 *
 *  The key of a GROUP: a set of keys of a store whose records are
 *  encrypted with a keyring of their own (tranger2_set_groups_dir()), on
 *  top of the keys of the store.
 *
 *      1. a topic whose group is "{key}" (a keyring for each key): the
 *         records of a key with a file of keys are group frames (their
 *         first byte is 2, and they are 39 bytes larger than the text),
 *         and are read back. A key with no file is LOCKED: its append is
 *         refused and nothing is written.
 *      2. after a restart that says nothing of the groups of the topic,
 *         the records are still read: a frame carries the id of its
 *         group, and the file of keys is found by it.
 *      3. the file of keys of a group is deleted (crypto-shredding): its
 *         records are not read any more, and the other group is.
 *      4. autocreate: the file of keys of a new group is made at its
 *         first record, with mode 0600.
 *         4b. A group whose keys were deleted with
 *         tranger2_keys_file_delete() is locked, with autocreate too:
 *         its keeper makes its keys again, with the version after the
 *         deleted ones.
 *      5. the group of a key said for the key, a key said to be of the
 *         store ("") in a topic with a group, and a resolver.
 *      6. the rotation of the key of a group: after
 *         tranger2_forget_group() the new records use the new version,
 *         and the records of both are read.
 *      7. a directory of groups that others can read, and a store with
 *         no keys, are refused.
 *      8. the wrap of a file of keys for a public key (X25519MLKEM768):
 *         no key is in clear in the wrap, another holder and changed
 *         bytes do not open it, its holder gets the same keys in a new
 *         file 0600, a file of keys is never replaced, and a store
 *         written with the keys is read with their opened copy. A public
 *         key has a fingerprint, and the keys are not wrapped for a
 *         public key that is not the one of the fingerprint said with
 *         it. The keys have a fingerprint too, the same before the wrap
 *         and after it.
 *         8b. Keys opened under a name whose keys were deleted: other
 *         keys with a deleted version are refused, a copy of the deleted
 *         ones is taken, and the next version goes after all of them.
 *      9. a group said in a tranger with no directory of groups: the
 *         appends of its keys are refused and nothing is written, never
 *         a frame of the store. With the directory they are written, and
 *         refused again when the directory is taken away.
 *     10. the way back to a plain store ("encrypt" false) with groups:
 *         the directory of the groups stays, the old records of a group
 *         are read, and the new ones are plain. At a restart too.
 *         10b. A topic created with sf_cipher_record encrypts in a store
 *         whose keys say "encrypt" false: the store knows the keys of
 *         its groups all the same, and does not make them again. When
 *         what it knows of a new group cannot be written, the first
 *         record of the group is refused.
 *     11. the names of the groups: tranger2_group_name_ok(), and a key
 *         that is a MAC or an email as the group of itself ("{key}").
 *     12. a refused append of a locked group makes no file and no key: a
 *         restart does not list a key that has no record.
 *     13. a directory of the groups that cannot be listed says so, and
 *         the records of a group not used yet are not read.
 *         13b. A file of keys that comes when the directory keeps the
 *         time it had when it was listed is found.
 *     14. a group whose keys the store used is not a new one: with
 *         autocreate and another directory (or its file taken away) it is
 *         locked, and a new group gets its keys. Other keys under a
 *         version that the store used are refused. What the store knows
 *         has no key, and names the group by its id.
 *     15. keys of the store that lack a version it was written with (an
 *         old copy) are taken with a WARNING, and tranger2_keys_info()
 *         says the versions.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_cipher_groups"
#define DATABASE    "tr_cipher_groups"
#define TOPIC_NAME  "topic_groups"
#define DAY1        946684800   // 2000-01-01
#define KEY_STORE   "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
#define MARK        "PLAINTEXT-MARK"

#define MSG_NOT_READ "Cannot read the record, it is encrypted and it cannot be decrypted"
#define MSG_LIST_REFUSED "Cannot load the history of the list's key"
#define MSG_NOT_APPENDED "Cannot append record, it must be encrypted and it cannot be: nothing written"
#define CAUSE_NO_GROUPS_DIR "its key is of a group, and the store has no directory of the keys of the groups (tranger2_set_groups_dir): a record of a group is never written with the key of the store"
#define CAUSE_GROUP_GONE "the keys of its group were deleted, so the group is locked: only its keeper makes new ones (create-store-key of the agent)"
#define CAUSE_NO_KEY "the store has not the key of the record (tranger2_set_keys), or the group of the record is locked"
#define CAUSE_GROUP_LOST "the store used the keys of its group, and their file is not in the directory of the groups: bring it back, no other keys are made in its place"
#define MSG_OTHER_GROUP_KEYS "These are not the keys of this group: a version of them is another key than the one the store used. Refused"
#define MSG_GROUP_NOT_NOTED "Cannot write what the store knows of the keys of a group: if their file is lost, other keys can be made in its place"
#define MSG_CANNOT_LIST_GROUPS "Cannot list the directory of the keys of the groups: the records of a group not used yet are not read"
#define MSG_GROUPS_ONLY_READ "The store does not encrypt any more: the keys of its groups only read"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];
PRIVATE char path_groups[PATH_MAX];
PRIVATE char got[512];

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int on_record(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    size_t ln = strlen(got);
    if(!record) {
        snprintf(got + ln, sizeof(got) - ln, "%s%s@NULL", ln? " ": "", key);
        return 0;
    }
    snprintf(got + ln, sizeof(got) - ln, "%s%s@%d", ln? " ": "", key,
        (int)kw_get_int(0, record, "v", 0, 0));
    JSON_DECREF(record)
    return 0;
}

PRIVATE json_t *startup(BOOL encrypt, BOOL groups, BOOL autocreate)
{
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), 0);
    if(tranger && encrypt) {
        tranger2_set_keys(tranger, json_pack("{s:{s:s}}", "keys", "1", KEY_STORE));
    }
    if(tranger && groups) {
        if(tranger2_set_groups_dir(tranger, path_groups, autocreate) < 0) {
            printf("%sERROR%s --> the directory of the groups was refused\n", On_Red BWhite, Color_Off);
        }
    }
    return tranger;
}

PRIVATE int append(json_t *tranger, const char *key, int v)
{
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, (uint64_t)(DAY1 + v), 0, &md,
        json_pack("{s:s, s:I, s:i, s:s}",
            "id", key, "tm", (json_int_t)(DAY1 + v), "v", v, "text", MARK)
    );
}

PRIVATE const char *content_path(char *path, size_t size, const char *key)
{
    build_path(path, size, path_database, TOPIC_NAME, "keys", key, "2000-01-01.json", NULL);
    return path;
}

PRIVATE const char *group_path(char *path, size_t size, const char *group)
{
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "%s.keys", group);
    build_path(path, size, path_groups, name, NULL);
    return path;
}

PRIVATE int make_group(const char *group)
{
    char path[PATH_MAX];
    json_t *jn_info = tranger2_keys_file_create(0, group_path(path, sizeof(path), group));
    int ret = jn_info? 0: -1;
    JSON_DECREF(jn_info)
    return ret;
}

/*  The first byte of the content file of a key, -1 when it has none  */
PRIVATE int first_byte(const char *key)
{
    char path[PATH_MAX];
    unsigned char byte = 0;
    int fd = open(content_path(path, sizeof(path), key), O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        return -1;
    }
    ssize_t ln = read(fd, &byte, 1);
    close(fd);
    return ln == 1? byte: -1;
}

PRIVATE long content_size(const char *key)
{
    char path[PATH_MAX];
    content_path(path, sizeof(path), key);
    return access(path, F_OK) == 0? (long)filesize(path): 0;
}

/*  How many times the mark of a plain record is in the content file of a key  */
PRIVATE int count_mark(const char *key)
{
    char path[PATH_MAX];
    content_path(path, sizeof(path), key);
    long size = content_size(key);
    if(size <= 0) {
        return 0;
    }
    char *p = gbmem_malloc((size_t)size);
    if(!p) {
        return -1;
    }
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    ssize_t ln = (fd >= 0)? read(fd, p, (size_t)size): -1;
    if(fd >= 0) {
        close(fd);
    }
    int count = 0;
    size_t mark_len = strlen(MARK);
    for(ssize_t i = 0; i + (ssize_t)mark_len <= ln; i++) {
        if(memcmp(p + i, MARK, mark_len) == 0) {
            count++;
        }
    }
    gbmem_free(p);
    return count;
}

PRIVATE int expect(const char *what, const char *found, const char *expected)
{
    if(strcmp(found, expected) != 0) {
        printf("%sERROR%s --> %s: [%s], expected [%s]\n",
            On_Red BWhite, Color_Off, what, found, expected);
        return -1;
    }
    return 0;
}

PRIVATE int expect_int(const char *what, long found, long expected)
{
    if(found != expected) {
        printf("%sERROR%s --> %s: %ld, expected %ld\n",
            On_Red BWhite, Color_Off, what, found, expected);
        return -1;
    }
    return 0;
}

/*  The list of one key, forward: what it hands. `expected` NULL: the list
 *  is refused, because a record of the key cannot be read  */
PRIVATE int check_key(json_t *tranger, const char *key, const char *what, const char *expected)
{
    got[0] = 0;
    json_t *match_cond = json_pack("{s:s, s:I, s:b, s:I}",
        "key", key,
        "to_rowid", (json_int_t)1000000,   // no realtime
        "backward", 0,
        "load_record_callback", (json_int_t)(uintptr_t)on_record
    );
    json_t *list = tranger2_open_list(tranger, TOPIC_NAME, match_cond, json_object(), "", FALSE, "");
    if(!list) {
        if(expected) {
            printf("%sERROR%s --> %s: list REFUSED\n", On_Red BWhite, Color_Off, what);
            return -1;
        }
        return 0;
    }
    if(!expected) {
        printf("%sERROR%s --> %s: the list was opened: [%s]\n", On_Red BWhite, Color_Off, what, got);
        tranger2_close_list(tranger, list);
        return -1;
    }
    int result = expect(what, got, expected);
    tranger2_close_list(tranger, list);
    return result;
}

PRIVATE json_t *new_store_with(BOOL groups, BOOL autocreate)
{
    rmrdir(path_database);
    rmrdir(path_groups);
    mkrdir(path_groups, 0700);
    json_t *tranger = startup(TRUE, groups, autocreate);
    if(!tranger || !tranger2_create_topic(
            tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key,
            json_pack("{s:s, s:I, s:I, s:s}",
                "id", "", "tm", (json_int_t)0, "v", (json_int_t)0, "text", ""),
            0)) {
        printf("%sERROR%s --> cannot create the store\n", On_Red BWhite, Color_Off);
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        return NULL;
    }
    return tranger;
}

PRIVATE json_t *new_store(BOOL autocreate)
{
    return new_store_with(TRUE, autocreate);
}

PRIVATE json_t *reopen(BOOL groups)
{
    json_t *tranger = startup(TRUE, groups, FALSE);
    if(tranger) {
        tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    }
    return tranger;
}

PRIVATE json_t *not_read(void)
{
    return json_pack("[{s:s}, {s:s}]", "msg", MSG_NOT_READ, "msg", MSG_LIST_REFUSED);
}

/***************************************************************************
 *  1, 2, 3. A keyring for each key; a restart; a group shredded
 ***************************************************************************/
PRIVATE int test_groups_by_key(void)
{
    int result = 0;

    set_expected_results("1. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(FALSE);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("1. the records of a group, and a locked group",
        json_pack("[{s:s}]", "msg", MSG_NOT_APPENDED), NULL, NULL, 1
    );
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += make_group("A");
    result += make_group("C");
    result += (append(tranger, "A", 1) < 0)? -1: 0;
    result += (append(tranger, "A", 2) < 0)? -1: 0;
    result += (append(tranger, "C", 1) < 0)? -1: 0;
    if(append(tranger, "B", 1) == 0) {
        printf("%sERROR%s --> 1: the append of a locked group was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_int("1. first byte of a group frame", first_byte("A"), 2);
    result += expect_int("1. nothing written for the locked group", content_size("B"), 0);

    /*
     *  A group frame has 40 bytes more than the text, and no NUL after it
     */
    json_t *jn_record = json_pack("{s:s, s:I, s:i, s:s}",
        "id", "C", "tm", (json_int_t)(DAY1 + 1), "v", 1, "text", MARK);
    char *text = json_dumps(jn_record, JSON_COMPACT);
    JSON_DECREF(jn_record)
    result += expect_int("1. size of a group frame", content_size("C"), (long)strlen(text) + 40);
    gbmem_free(text);

    result += check_key(tranger, "A", "1. the group A", "A@1 A@2");
    result += check_key(tranger, "C", "1. the group C", "C@1");

    json_t *jn_info = tranger2_keys_info(tranger);
    result += expect_int("1. groups in memory", (long)json_array_size(json_object_get(jn_info, "groups")), 2);
    JSON_DECREF(jn_info)
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("2. a restart that says nothing of the groups reads them", NULL, NULL, NULL, 1);
    tranger = reopen(TRUE);
    result += check_key(tranger, "A", "2. the group A", "A@1 A@2");
    result += check_key(tranger, "C", "2. the group C", "C@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("2. without the directory of the groups they are not read",
        not_read(), NULL, NULL, 1);
    tranger = reopen(FALSE);
    result += check_key(tranger, "A", "2. the group A, no directory", NULL);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("3. a group whose keys were deleted is not read, the other is",
        not_read(), NULL, NULL, 1);
    char path[PATH_MAX];
    unlink(group_path(path, sizeof(path), "A"));
    tranger = reopen(TRUE);
    result += check_key(tranger, "A", "3. the shredded group", NULL);
    result += check_key(tranger, "C", "3. the other group", "C@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  4. autocreate
 ***************************************************************************/
PRIVATE int test_autocreate(void)
{
    int result = 0;

    set_expected_results("4. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(TRUE);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("4. the keys of a new group are made at its first record",
        json_pack("[{s:s, s:s}]", "msg", "Keys of a group created at its first record", "group", "dev1"),
        NULL, NULL, 1
    );
    /*
     *  With autocreate the master makes the directory too
     */
    rmrdir(path_groups);
    result += tranger2_set_groups_dir(tranger, path_groups, TRUE);
    struct stat dir_st;
    if(stat(path_groups, &dir_st) < 0 || (dir_st.st_mode & 0777) != 0700) {
        printf("%sERROR%s --> 4: the directory of the groups was not made 0700\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += (append(tranger, "dev1", 1) < 0)? -1: 0;
    result += (append(tranger, "dev1", 2) < 0)? -1: 0;
    char path[PATH_MAX];
    struct stat st;
    if(stat(group_path(path, sizeof(path), "dev1"), &st) < 0 || (st.st_mode & 07777) != 0600) {
        printf("%sERROR%s --> 4: the file of keys of the group is not 0600\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += check_key(tranger, "dev1", "4. the group", "dev1@1 dev1@2");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  4b. A group whose keys were deleted (tranger2_keys_file_delete()) is
 *  locked, with autocreate too: a new key under the same id and version
 *  acknowledged each new record behind a history that no list loads. Its
 *  keeper makes its keys again, with the version after the deleted ones.
 ***************************************************************************/
PRIVATE int test_deleted_group(void)
{
    int result = 0;
    char path[PATH_MAX];
    char mark_path[PATH_MAX];
    struct stat st;

    set_expected_results("4b. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(TRUE);
    if(!tranger) {
        return -1;
    }
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += (append(tranger, "A", 1) < 0)? -1: 0;
    result += (append(tranger, "C", 1) < 0)? -1: 0;
    group_path(path, sizeof(path), "A");
    json_t *jn_info = tranger2_keys_file_rotate(0, path);
    JSON_DECREF(jn_info)
    result += tranger2_forget_group(tranger, "A");
    result += (append(tranger, "A", 2) < 0)? -1: 0;     // with the version 2
    discard_expected_results();

    long size = content_size("A");
    set_expected_results("4b. a deleted group is locked, with autocreate too",
        json_pack("[{s:s, s:s}, {s:s, s:s}, {s:s}, {s:s, s:s}]",
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_GROUP_GONE,
            "msg", MSG_NOT_READ, "cause", CAUSE_NO_KEY,
            "msg", MSG_LIST_REFUSED,
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_GROUP_GONE
        ), NULL, NULL, 1
    );
    result += expect_int("4b. the delete", tranger2_keys_file_delete(0, path), 0);
    result += expect_int("4b. the file of keys is gone", access(path, F_OK), -1);
    build_path(mark_path, sizeof(mark_path), path_groups, "A.gone", NULL);
    if(stat(mark_path, &st) < 0 || (st.st_mode & 07777) != 0600) {
        printf("%sERROR%s --> 4b: no mark of the deleted group, or not 0600\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *jn_mark = json_load_file(mark_path, 0, NULL);
    json_t *jn_fps = json_object_get(jn_mark, "fingerprints");
    if(json_object_size(jn_mark) != 2 || json_object_size(jn_fps) != 2 ||
            kw_get_int(0, jn_mark, "last_version", 0, 0) != 2 ||
            json_string_length(json_object_get(jn_fps, "1")) != 32 ||
            json_string_length(json_object_get(jn_fps, "2")) != 32) {
        printf("%sERROR%s --> 4b: the mark is not the last version and the two fingerprints\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_mark)
    result += tranger2_forget_group(tranger, NULL);     // reload-keys
    if(append(tranger, "A", 3) == 0) {
        printf("%sERROR%s --> 4b: the append of a deleted group was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_int("4b. nothing written", content_size("A"), size);
    result += expect_int("4b. and no new keys", access(path, F_OK), -1);
    result += check_key(tranger, "A", "4b. the deleted group", NULL);
    result += check_key(tranger, "C", "4b. the other group", "C@1");
    tranger2_shutdown(tranger);
    tranger = startup(TRUE, TRUE, TRUE);                // and after a restart
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    if(append(tranger, "A", 4) == 0) {
        printf("%sERROR%s --> 4b: the append after a restart was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);

    set_expected_results("4b. its keeper makes its keys again",
        json_pack("[{s:s, s:s, s:i}, {s:s}]",
            "msg", MSG_NOT_READ, "cause", CAUSE_NO_KEY, "key_version", 1,
            "msg", MSG_LIST_REFUSED
        ), NULL, NULL, 1
    );
    jn_info = tranger2_keys_file_create(0, path);
    result += expect_int("4b. the version after the deleted ones",
        (long)kw_get_int(0, jn_info, "current", 0, 0), 3);
    result += expect_int("4b. and only that key",
        (long)json_array_size(json_object_get(jn_info, "versions")), 1);
    JSON_DECREF(jn_info)
    /*  An old record says that its key is not here, not that it changed  */
    result += check_key(tranger, "A", "4b. the old records", NULL);
    /*  The old records out of the way, the key starts again  */
    result += tranger2_delete_key(tranger, TOPIC_NAME, "A");
    result += (append(tranger, "A", 5) < 0)? -1: 0;
    result += check_key(tranger, "A", "4b. the new records", "A@5");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("4b. deleted twice, and what cannot be deleted",
        json_pack("[{s:s}]", "msg", "Cannot delete the file of keys, it does not exist"), NULL, NULL, 1
    );
    result += expect_int("4b. the second delete", tranger2_keys_file_delete(0, path), 0);
    result += expect_int("4b. of a file that is not there", tranger2_keys_file_delete(0, path), -1);
    jn_info = tranger2_keys_file_create(0, path);
    result += expect_int("4b. the versions never go back",
        (long)kw_get_int(0, jn_info, "current", 0, 0), 4);
    JSON_DECREF(jn_info)
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  5. Who says the group of a key
 ***************************************************************************/
PRIVATE int resolver(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    char *bf,
    size_t bfsize,
    void *user_data
)
{
    if(strncmp(key, "r-", 2) == 0) {
        snprintf(bf, bfsize, "%s", (const char *)user_data);
        return 0;
    }
    return -1;
}

PRIVATE int test_who_says_the_group(void)
{
    int result = 0;

    set_expected_results("5. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(FALSE);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("5. a key map, a key of the store, a resolver", NULL, NULL, NULL, 1);
    result += make_group("tenant1");
    result += make_group("tenant2");
    result += make_group("resolved");

    result += tranger2_set_key_group(tranger, TOPIC_NAME, "K1", "tenant1");
    result += tranger2_set_group_resolver(tranger, resolver, "resolved");
    result += (append(tranger, "K1", 1) < 0)? -1: 0;    // said for the key
    result += (append(tranger, "K2", 1) < 0)? -1: 0;    // nobody says: of the store
    result += (append(tranger, "r-1", 1) < 0)? -1: 0;   // the resolver
    result += expect_int("5. K1: a group frame", first_byte("K1"), 2);
    result += expect_int("5. K2: a frame of the store", first_byte("K2"), 1);
    result += expect_int("5. r-1: a group frame", first_byte("r-1"), 2);

    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "tenant2");
    result += tranger2_set_key_group(tranger, TOPIC_NAME, "K4", "");
    result += (append(tranger, "K3", 1) < 0)? -1: 0;    // the group of the topic
    result += (append(tranger, "K4", 1) < 0)? -1: 0;    // said to be of the store
    result += expect_int("5. K3: a group frame", first_byte("K3"), 2);
    result += expect_int("5. K4: a frame of the store", first_byte("K4"), 1);

    result += check_key(tranger, "K1", "5. K1", "K1@1");
    result += check_key(tranger, "K2", "5. K2", "K2@1");
    result += check_key(tranger, "K3", "5. K3", "K3@1");
    result += check_key(tranger, "K4", "5. K4", "K4@1");
    result += check_key(tranger, "r-1", "5. r-1", "r-1@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  tenant1 is deleted: only K1 is lost
     */
    set_expected_results("5. only the keys of the deleted group are lost", not_read(), NULL, NULL, 1);
    char path[PATH_MAX];
    unlink(group_path(path, sizeof(path), "tenant1"));
    tranger = reopen(TRUE);
    result += check_key(tranger, "K1", "5. K1, its group deleted", NULL);
    result += check_key(tranger, "K3", "5. K3", "K3@1");
    result += check_key(tranger, "K2", "5. K2", "K2@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  6. The rotation of the key of a group
 ***************************************************************************/
PRIVATE int test_group_rotation(void)
{
    int result = 0;

    set_expected_results("6. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(FALSE);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("6. the key of a group is rotated", NULL, NULL, NULL, 1);
    char path[PATH_MAX];
    result += make_group("G");
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "G");
    result += (append(tranger, "A", 1) < 0)? -1: 0;

    json_t *jn_info = tranger2_keys_file_rotate(0, group_path(path, sizeof(path), "G"));
    result += expect_int("6. the file has the version 2", (long)kw_get_int(0, jn_info, "current", 0, 0), 2);
    JSON_DECREF(jn_info)
    result += tranger2_forget_group(tranger, "G");
    result += (append(tranger, "A", 2) < 0)? -1: 0;

    jn_info = tranger2_keys_info(tranger);
    result += expect_int("6. the group in memory has the version 2",
        (long)kw_get_int(0, json_array_get(json_object_get(jn_info, "groups"), 0), "current", 0, 0), 2);
    JSON_DECREF(jn_info)
    result += check_key(tranger, "A", "6. the records of both versions", "A@1 A@2");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  7. What is refused
 ***************************************************************************/
PRIVATE int test_refused(void)
{
    int result = 0;

    set_expected_results("7. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(FALSE);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();

    set_expected_results("7. refused directories of groups",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "The groups need the keys of the store: give them first (tranger2_set_keys)",
            "msg", "The directory of the keys of the groups must be of its owner alone (0700): refused",
            "msg", "The directory of the keys of the groups is not a directory",
            "msg", "Cannot set the group of a topic: no topic, or a name that is not one of a file"
        ), NULL, NULL, 1
    );
    tranger = startup(FALSE, FALSE, FALSE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    if(tranger2_set_groups_dir(tranger, path_groups, FALSE) == 0) {
        result += -1;
    }
    tranger2_set_keys(tranger, json_pack("{s:{s:s}}", "keys", "1", KEY_STORE));
    chmod(path_groups, 0750);
    if(tranger2_set_groups_dir(tranger, path_groups, FALSE) == 0) {
        result += -1;
    }
    chmod(path_groups, 0700);
    if(tranger2_set_groups_dir(tranger, "/nonexistent-dir-of-groups", FALSE) == 0) {
        result += -1;
    }
    if(tranger2_set_topic_group(tranger, TOPIC_NAME, "../escape") == 0) {
        result += -1;
    }
    if(result < 0) {
        printf("%sERROR%s --> 7: something that must be refused was taken\n", On_Red BWhite, Color_Off);
    }
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

#if defined(CONFIG_HAVE_OPENSSL)
/***************************************************************************
 *  8b. Keys opened under a name whose keys were deleted
 ***************************************************************************/
PRIVATE json_t *wrapped_keys_of(const char *path, json_t *jn_public)
{
    json_t *jn_wrapped = tranger2_keys_file_wrap(0, path, jn_public);
    if(!jn_wrapped) {
        printf("%sERROR%s --> 8b: the keys were not wrapped\n", On_Red BWhite, Color_Off);
    }
    return jn_wrapped;
}

PRIVATE int test_unwrap_over_deleted(void)
{
    int result = 0;
    char path[PATH_MAX];
    char other_path[PATH_MAX];
    char private1[PATH_MAX];

    set_expected_results("8b. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(FALSE);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    group_path(path, sizeof(path), "D");
    group_path(other_path, sizeof(other_path), "other");
    build_path(private1, sizeof(private1), path_groups, "holder1.private", NULL);
    json_t *jn_public = tranger2_wrap_keypair_create(0, private1);
    json_t *jn_info = tranger2_keys_file_create(0, path);
    JSON_DECREF(jn_info)
    json_t *jn_old_copy = wrapped_keys_of(path, jn_public);         // the version 1
    jn_info = tranger2_keys_file_rotate(0, path);
    JSON_DECREF(jn_info)
    json_t *jn_full_copy = wrapped_keys_of(path, jn_public);        // the versions 1 and 2
    jn_info = tranger2_keys_file_create(0, other_path);
    JSON_DECREF(jn_info)
    json_t *jn_other = wrapped_keys_of(other_path, jn_public);      // another version 1
    result += expect_int("8b. the delete", tranger2_keys_file_delete(0, path), 0);
    discard_expected_results();

    set_expected_results("8b. other keys with a deleted version are refused",
        json_pack("[{s:s, s:s}]",
            "msg", "Other keys were deleted under this name with the same version: these ones cannot take it",
            "version", "1"
        ), NULL, NULL, 1
    );
    jn_info = tranger2_keys_file_unwrap(0, jn_other, private1, path);
    if(jn_info || access(path, F_OK) == 0) {
        printf("%sERROR%s --> 8b: other keys took the name of the deleted ones\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    result += test_json(NULL);

    set_expected_results("8b. a copy of the deleted keys is taken", NULL, NULL, NULL, 1);
    jn_info = tranger2_keys_file_unwrap(0, jn_old_copy, private1, path);
    result += expect_int("8b. the old copy", (long)kw_get_int(0, jn_info, "current", 0, 0), 1);
    JSON_DECREF(jn_info)
    jn_info = tranger2_keys_file_rotate(0, path);
    result += expect_int("8b. its next version goes after the deleted ones",
        (long)kw_get_int(0, jn_info, "current", 0, 0), 3);
    JSON_DECREF(jn_info)
    result += expect_int("8b. the second delete", tranger2_keys_file_delete(0, path), 0);
    jn_info = tranger2_keys_file_unwrap(0, jn_full_copy, private1, path);
    result += expect_int("8b. the full copy", (long)kw_get_int(0, jn_info, "current", 0, 0), 2);
    JSON_DECREF(jn_info)
    result += test_json(NULL);

    JSON_DECREF(jn_old_copy)
    JSON_DECREF(jn_full_copy)
    JSON_DECREF(jn_other)
    JSON_DECREF(jn_public)
    return result;
}

/***************************************************************************
 *  8. The wrap of a file of keys for a public key
 ***************************************************************************/
PRIVATE BOOL same_file_json(const char *path1, const char *path2)
{
    json_t *jn1 = json_load_file(path1, 0, NULL);
    json_t *jn2 = json_load_file(path2, 0, NULL);
    BOOL same = (jn1 && jn2 && json_equal(jn1, jn2))? TRUE: FALSE;
    JSON_DECREF(jn1)
    JSON_DECREF(jn2)
    return same;
}

PRIVATE int test_wrap(void)
{
    int result = 0;
    char keys_path[PATH_MAX];
    char copy_path[PATH_MAX];
    char private1[PATH_MAX];
    char private2[PATH_MAX];

    set_expected_results("8. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(FALSE);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();

    group_path(keys_path, sizeof(keys_path), "wrapped-origin");
    group_path(copy_path, sizeof(copy_path), "wrapped-copy");
    build_path(private1, sizeof(private1), path_groups, "holder1.private", NULL);
    build_path(private2, sizeof(private2), path_groups, "holder2.private", NULL);

    set_expected_results("8. keys wrapped for a holder are opened by it alone",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Cannot create the file of keys, it exists",
            "msg", "The public key is not the one of its fingerprint: the keys are not wrapped for it",
            "msg", "The wrapped keys are for another holder: its fingerprint is not the one of this private key",
            "msg", "The wrapped keys do not open: they are not for this private key, or their bytes changed",
            "msg", "The wrapped keys do not open: they are not for this private key, or their bytes changed",
            "msg", "The wrapped keys are not the keys of their fingerprint: nothing made",
            "msg", "The wrapped keys are for another holder: its fingerprint is not the one of this private key",
            "msg", "Cannot create the file of keys, it exists"
        ), NULL, NULL, 1
    );
    json_t *jn_public1 = tranger2_wrap_keypair_create(0, private1);
    json_t *jn_public2 = tranger2_wrap_keypair_create(0, private2);
    json_t *jn_again = tranger2_wrap_keypair_create(0, private1);     // it exists
    struct stat st;
    if(!jn_public1 || !jn_public2 || jn_again ||
            stat(private1, &st) < 0 || (st.st_mode & 07777) != 0600 ||
            json_object_get(jn_public1, "private")) {
        printf("%sERROR%s --> 8: the key pairs\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_again)
    json_t *jn_read = tranger2_wrap_public_key(0, private1);
    if(!json_equal(jn_read, jn_public1)) {
        printf("%sERROR%s --> 8: the public key of a private file\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_read)

    json_t *jn_info = tranger2_keys_file_create(0, keys_path);
    JSON_DECREF(jn_info)
    jn_info = tranger2_keys_file_rotate(0, keys_path);
    JSON_DECREF(jn_info)

    json_t *jn_wrapped = tranger2_keys_file_wrap(0, keys_path, jn_public1);
    if(!jn_wrapped) {
        printf("%sERROR%s --> 8: the keys were not wrapped\n", On_Red BWhite, Color_Off);
        return -1;
    }

    /*
     *  The fingerprints: of a public key, and of the keys. The public key
     *  of the first holder said with the fingerprint of the second one is
     *  not the key of that fingerprint: nothing is wrapped for it.
     */
    const char *fp1 = json_string_value(json_object_get(jn_public1, "fingerprint"));
    const char *fp2 = json_string_value(json_object_get(jn_public2, "fingerprint"));
    if(!fp1 || !fp2 || strlen(fp1) != 32 || strlen(fp2) != 32 || strcmp(fp1, fp2) == 0) {
        printf("%sERROR%s --> 8: the fingerprints of the public keys\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    json_t *jn_other = json_deep_copy(jn_public1);
    json_object_set(jn_other, "fingerprint", json_object_get(jn_public2, "fingerprint"));
    jn_info = tranger2_keys_file_wrap(0, keys_path, jn_other);
    if(jn_info) {
        printf("%sERROR%s --> 8: keys were wrapped for a key that is not the one of its fingerprint\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    JSON_DECREF(jn_other)

    jn_info = tranger2_keys_file_info(0, keys_path);
    char keys_fp[64];
    snprintf(keys_fp, sizeof(keys_fp), "%s", kw_get_str(0, jn_info, "fingerprint", "", 0));
    JSON_DECREF(jn_info)
    result += expect_int("8. the fingerprint of the keys: 32 hex digits", (long)strlen(keys_fp), 32);
    result += expect("8. the wrap says the fingerprint of its keys",
        kw_get_str(0, jn_wrapped, "keys_fingerprint", "", 0), keys_fp);
    result += expect("8. the wrap says who it is for",
        kw_get_str(0, jn_wrapped, "recipient_fingerprint", "", 0), fp1? fp1: "");
    /*
     *  No key of the file is in the wrap
     */
    json_t *jn_keys = json_load_file(keys_path, 0, NULL);
    char *wrapped_text = json_dumps(jn_wrapped, JSON_COMPACT);
    const char *version;
    json_t *jn_key;
    json_object_foreach(json_object_get(jn_keys, "keys"), version, jn_key) {
        if(strstr(wrapped_text, json_string_value(jn_key))) {
            printf("%sERROR%s --> 8: a key is in clear in the wrap\n", On_Red BWhite, Color_Off);
            result += -1;
        }
    }
    gbmem_free(wrapped_text);
    JSON_DECREF(jn_keys)

    /*  Another holder: said by the fingerprint of the wrap, and by its tag  */
    jn_info = tranger2_keys_file_unwrap(0, jn_wrapped, private2, copy_path);
    if(jn_info || access(copy_path, F_OK) == 0) {
        printf("%sERROR%s --> 8: another holder opened the wrap\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    json_t *jn_no_hint = json_deep_copy(jn_wrapped);
    json_object_del(jn_no_hint, "recipient_fingerprint");
    jn_info = tranger2_keys_file_unwrap(0, jn_no_hint, private2, copy_path);
    if(jn_info || access(copy_path, F_OK) == 0) {
        printf("%sERROR%s --> 8: another holder opened the wrap that does not say who it is for\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    JSON_DECREF(jn_no_hint)

    /*  Changed bytes  */
    json_t *jn_changed = json_deep_copy(jn_wrapped);
    char *data = gbmem_strdup(json_string_value(json_object_get(jn_changed, "data")));
    data[8] = (data[8] == 'A')? 'B': 'A';
    json_object_set_new(jn_changed, "data", json_string(data));
    gbmem_free(data);
    jn_info = tranger2_keys_file_unwrap(0, jn_changed, private1, copy_path);
    if(jn_info || access(copy_path, F_OK) == 0) {
        printf("%sERROR%s --> 8: a changed wrap was opened\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    JSON_DECREF(jn_changed)

    /*  Keys that are not the ones of the fingerprint the wrap says  */
    json_t *jn_other_keys = json_deep_copy(jn_wrapped);
    json_object_set_new(jn_other_keys, "keys_fingerprint", json_string("00112233445566778899aabbccddeeff"));
    jn_info = tranger2_keys_file_unwrap(0, jn_other_keys, private1, copy_path);
    if(jn_info || access(copy_path, F_OK) == 0) {
        printf("%sERROR%s --> 8: keys that are not the ones of their fingerprint were made\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    JSON_DECREF(jn_other_keys)

    /*
     *  A holder that keeps the wrap: what it has, opened in memory, and the
     *  same keys wrapped again for another one, nothing in clear in the disk
     */
    if(tranger2_check_wrap_public_key(0, jn_public2) != 0) {
        printf("%sERROR%s --> 8: the public key of a holder is not taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    jn_info = tranger2_wrapped_keys_info(0, jn_wrapped, private2);
    if(jn_info) {
        printf("%sERROR%s --> 8: another holder read what a wrap has\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    jn_info = tranger2_wrapped_keys_info(0, jn_wrapped, private1);
    result += expect("8. what a wrap has: the fingerprint of its keys",
        kw_get_str(0, jn_info, "fingerprint", "", 0), keys_fp);
    result += expect_int("8. what a wrap has: current", (long)kw_get_int(0, jn_info, "current", 0, 0), 2);
    if(json_object_get(jn_info, "keys")) {
        printf("%sERROR%s --> 8: what a wrap has says a key\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    json_t *jn_rewrapped = tranger2_wrapped_keys_rewrap(0, jn_wrapped, private1, jn_public2);
    result += expect("8. wrapped again: the same keys",
        kw_get_str(0, jn_rewrapped, "keys_fingerprint", "", 0), keys_fp);
    if(access(copy_path, F_OK) == 0) {
        printf("%sERROR%s --> 8: a wrap opened in memory made a file\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    jn_info = tranger2_keys_file_unwrap(0, jn_rewrapped, private2, copy_path);
    if(!jn_info || !same_file_json(keys_path, copy_path)) {
        printf("%sERROR%s --> 8: the keys wrapped again are not the same ones for their new holder\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    unlink(copy_path);
    JSON_DECREF(jn_info)
    JSON_DECREF(jn_rewrapped)

    /*  Its holder  */
    jn_info = tranger2_keys_file_unwrap(0, jn_wrapped, private1, copy_path);
    result += expect_int("8. the opened keys: current", (long)kw_get_int(0, jn_info, "current", 0, 0), 2);
    result += expect("8. the opened keys have the fingerprint of the wrapped ones",
        kw_get_str(0, jn_info, "fingerprint", "", 0), keys_fp);
    JSON_DECREF(jn_info)
    if(!same_file_json(keys_path, copy_path) ||
            stat(copy_path, &st) < 0 || (st.st_mode & 07777) != 0600) {
        printf("%sERROR%s --> 8: the opened keys are not the wrapped ones, in a file 0600\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }

    /*  A file of keys is never replaced  */
    jn_info = tranger2_keys_file_unwrap(0, jn_wrapped, private1, copy_path);
    if(jn_info) {
        printf("%sERROR%s --> 8: an unwrap replaced a file of keys\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)

    JSON_DECREF(jn_wrapped)
    JSON_DECREF(jn_public1)
    JSON_DECREF(jn_public2)
    result += test_json(NULL);

    /*
     *  A store written with the keys is read with their opened copy. A new
     *  store: the one of before has other keys, and it refuses these.
     */
    set_expected_results("8. setup", NULL, NULL, NULL, 0);
    rmrdir(path_database);
    tranger = startup(FALSE, FALSE, FALSE);
    result += tranger2_set_keys_from_file(tranger, keys_path);
    tranger2_create_topic(
        tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key,
        json_pack("{s:s, s:I, s:I, s:s}",
            "id", "", "tm", (json_int_t)0, "v", (json_int_t)0, "text", ""),
        0
    );
    discard_expected_results();

    set_expected_results("8. a store is read with the opened copy of its keys", NULL, NULL, NULL, 1);
    result += (append(tranger, "W", 1) < 0)? -1: 0;
    tranger2_shutdown(tranger);
    tranger = startup(FALSE, FALSE, FALSE);
    result += tranger2_set_keys_from_file(tranger, copy_path);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    result += check_key(tranger, "W", "8. the record", "W@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}
#endif

/***************************************************************************
 *  9. A group said, and no directory of groups
 ***************************************************************************/
PRIVATE int test_group_without_directory(void)
{
    int result = 0;

    set_expected_results("9. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store_with(FALSE, FALSE);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("9. a group and no directory of groups: refused, never a frame of the store",
        json_pack("[{s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}]",
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_NO_GROUPS_DIR,
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_NO_GROUPS_DIR,
            "msg", "Keys of a group created at its first record", "group", "A",
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_NO_GROUPS_DIR
        ), NULL, NULL, 1
    );
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += tranger2_set_key_group(tranger, TOPIC_NAME, "K", "tenant1");
    result += tranger2_set_key_group(tranger, TOPIC_NAME, "S", "");
    if(append(tranger, "A", 1) == 0) {
        printf("%sERROR%s --> 9: the append of a group of the topic was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    if(append(tranger, "K", 1) == 0) {
        printf("%sERROR%s --> 9: the append of a group of the key was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_int("9. nothing written for A", content_size("A"), 0);
    result += expect_int("9. nothing written for K", content_size("K"), 0);

    /*
     *  A key said to be of the store has no group: it needs no directory
     */
    result += (append(tranger, "S", 1) < 0)? -1: 0;
    result += expect_int("9. S: a frame of the store", first_byte("S"), 1);

    /*
     *  With the directory the group is written; without it again, refused
     */
    result += tranger2_set_groups_dir(tranger, path_groups, TRUE);
    result += (append(tranger, "A", 1) < 0)? -1: 0;
    result += expect_int("9. A: a group frame", first_byte("A"), 2);
    long size = content_size("A");
    result += tranger2_set_groups_dir(tranger, "", FALSE);
    if(append(tranger, "A", 2) == 0) {
        printf("%sERROR%s --> 9: the append was taken after the directory was taken away\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_int("9. nothing more written for A", content_size("A"), size);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  10. The way back to a plain store, with groups
 ***************************************************************************/
PRIVATE int test_way_back_with_groups(void)
{
    int result = 0;

    set_expected_results("10. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(TRUE);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("10. keys that do not encrypt: the groups stay, and only read",
        json_pack("[{s:s, s:s}, {s:s}]",
            "msg", "Keys of a group created at its first record", "group", "dev1",
            "msg", MSG_GROUPS_ONLY_READ
        ), NULL, NULL, 1
    );
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += (append(tranger, "dev1", 1) < 0)? -1: 0;
    result += expect_int("10. a group frame", first_byte("dev1"), 2);
    result += expect_int("10. no plain record yet", count_mark("dev1"), 0);

    result += tranger2_set_keys(tranger, json_pack("{s:b, s:{s:s}}",
        "encrypt", 0, "keys", "1", KEY_STORE));
    json_t *jn_info = tranger2_keys_info(tranger);
    if(json_is_true(json_object_get(jn_info, "encrypt")) || !json_object_get(jn_info, "groups_dir")) {
        printf("%sERROR%s --> 10: the store encrypts, or it lost its directory of groups\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    result += check_key(tranger, "dev1", "10. the record of the group is read", "dev1@1");
    result += (append(tranger, "dev1", 2) < 0)? -1: 0;
    result += expect_int("10. the new record is plain", count_mark("dev1"), 1);
    result += check_key(tranger, "dev1", "10. the record of the group and the plain one", "dev1@1 dev1@2");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("10. at a restart with keys that do not encrypt", NULL, NULL, NULL, 1);
    tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root, "database", DATABASE, "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK, "filename_mask", "%Y-%m-%d"), 0);
    result += tranger2_set_keys(tranger, json_pack("{s:b, s:{s:s}}",
        "encrypt", 0, "keys", "1", KEY_STORE));
    result += tranger2_set_groups_dir(tranger, path_groups, FALSE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += check_key(tranger, "dev1", "10. both records after the restart", "dev1@1 dev1@2");
    result += (append(tranger, "dev1", 3) < 0)? -1: 0;
    result += expect_int("10. two plain records", count_mark("dev1"), 2);
    result += check_key(tranger, "dev1", "10. the three records", "dev1@1 dev1@2 dev1@3");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  10b. A topic that encrypts by itself in a store whose keys only read.
 *  Up to 7.44.5 the keys of its groups were not noted: with their file
 *  lost, others were made in its place.
 ***************************************************************************/
PRIVATE int test_groups_known_in_plain_store(void)
{
    int result = 0;
    char path[PATH_MAX];

    set_expected_results("10b. setup", NULL, NULL, NULL, 0);
    rmrdir(path_database);
    rmrdir(path_groups);
    mkrdir(path_groups, 0700);
    json_t *tranger = startup(FALSE, FALSE, FALSE);
    result += tranger2_set_keys(tranger, json_pack("{s:b, s:{s:s}}",
        "encrypt", 0, "keys", "1", KEY_STORE));
    result += tranger2_set_groups_dir(tranger, path_groups, TRUE);
    if(!tranger2_create_topic(
            tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key|sf_cipher_record,
            json_pack("{s:s, s:I, s:I, s:s}",
                "id", "", "tm", (json_int_t)0, "v", (json_int_t)0, "text", ""),
            0)) {
        printf("%sERROR%s --> 10b: cannot create the store\n", On_Red BWhite, Color_Off);
        tranger2_shutdown(tranger);
        return -1;
    }
    discard_expected_results();

    set_expected_results("10b. the keys of a group are not made again",
        json_pack("[{s:s, s:s}, {s:s, s:s}]",
            "msg", "Keys of a group created at its first record", "group", "dev1",
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_GROUP_LOST
        ), NULL, NULL, 1
    );
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += expect_int("10b. append", append(tranger, "dev1", 1), 0);
    result += expect_int("10b. a group frame", first_byte("dev1"), 2);
    result += unlink(group_path(path, sizeof(path), "dev1"));
    result += tranger2_forget_group(tranger, "dev1");
    result += expect_int("10b. append with the file lost", append(tranger, "dev1", 2), -1);
    result += expect_int("10b. and no new keys", access(path, F_OK), -1);
    result += test_json(NULL);

    char known[PATH_MAX];
    build_path(known, sizeof(known), path_database, ".timeranger2.groups", NULL);
    result += chmod(known, 0500);
    if(access(known, W_OK) == 0) {
        printf("10b. SKIPPED: this user writes a directory of mode 0500\n");
        tranger2_shutdown(tranger);
        return result;
    }
    set_expected_results("10b. what it knows of a new group cannot be written",
        json_pack("[{s:s, s:s}, {s:s}, {s:s, s:s}]",
            "msg", "Keys of a group created at its first record", "group", "dev2",
            "msg", MSG_GROUP_NOT_NOTED,
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_NO_KEY
        ), NULL, NULL, 1
    );
    result += expect_int("10b. the first record of a group", append(tranger, "dev2", 1), -1);
    result += expect_int("10b. nothing written", content_size("dev2"), 0);
    result += chmod(known, 0700);
    result += expect_int("10b. the next append", append(tranger, "dev2", 1), 0);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  11. The names of the groups
 ***************************************************************************/
PRIVATE int test_group_names(void)
{
    int result = 0;
    char long_name[NAME_MAX + 1];

    static const struct {
        const char *name;
        BOOL good;
    } names[] = {
        {"dev-17",              TRUE},
        {"tenant 1",            TRUE},
        {"AA:BB:CC:01",         TRUE},
        {"user@example.com",    TRUE},
        {"a.b",                 TRUE},
        {"",                    FALSE},
        {".hidden",             FALSE},
        {"..",                  FALSE},
        {"a/b",                 FALSE},
        {"/abs",                FALSE},
        {0, 0}
    };
    for(int i = 0; names[i].name; i++) {
        if(tranger2_group_name_ok(names[i].name) != names[i].good) {
            printf("%sERROR%s --> 11: tranger2_group_name_ok(\"%s\") is not %s\n",
                On_Red BWhite, Color_Off, names[i].name, names[i].good? "TRUE": "FALSE");
            result += -1;
        }
    }
    if(tranger2_group_name_ok(NULL)) {
        printf("%sERROR%s --> 11: tranger2_group_name_ok(NULL)\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    /*
     *  Room for ".keys" in the name of its file
     */
    memset(long_name, 'g', sizeof(long_name));
    long_name[NAME_MAX - 8] = 0;
    result += expect_int("11. the longest name", tranger2_group_name_ok(long_name), TRUE);
    long_name[NAME_MAX - 8] = 'g';
    long_name[NAME_MAX - 7] = 0;
    result += expect_int("11. a name too long", tranger2_group_name_ok(long_name), FALSE);

    set_expected_results("11. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(TRUE);
    if(!tranger) {
        return -1;
    }
    discard_expected_results();

    set_expected_results("11. keys that are a MAC and an email, each one its group",
        json_pack("[{s:s, s:s}, {s:s, s:s}]",
            "msg", "Keys of a group created at its first record", "group", "AA:BB:CC:01",
            "msg", "Keys of a group created at its first record", "group", "user@example.com"
        ), NULL, NULL, 1
    );
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += (append(tranger, "AA:BB:CC:01", 1) < 0)? -1: 0;
    result += (append(tranger, "user@example.com", 1) < 0)? -1: 0;
    char path[PATH_MAX];
    result += expect_int("11. the file of keys of the MAC",
        access(group_path(path, sizeof(path), "AA:BB:CC:01"), F_OK), 0);
    result += expect_int("11. the file of keys of the email",
        access(group_path(path, sizeof(path), "user@example.com"), F_OK), 0);
    result += expect_int("11. a group frame", first_byte("AA:BB:CC:01"), 2);
    result += check_key(tranger, "AA:BB:CC:01", "11. the MAC", "AA:BB:CC:01@1");
    result += check_key(tranger, "user@example.com", "11. the email", "user@example.com@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  14. The keys of a group that the store used are lost, or are others
 ***************************************************************************/
PRIVATE int test_lost_keys_of_group(void)
{
    int result = 0;
    char path[PATH_MAX];
    char away[PATH_MAX + 8];
    char known[PATH_MAX];
    char command[3*PATH_MAX];

    set_expected_results("14. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(TRUE);
    if(!tranger) {
        return -1;
    }
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += (append(tranger, "A", 1) < 0)? -1: 0;
    result += (append(tranger, "C", 1) < 0)? -1: 0;
    tranger2_shutdown(tranger);
    snprintf(away, sizeof(away), "%s.away", path_groups);
    rmrdir(away);
    result += rename(path_groups, away);
    discard_expected_results();

    set_expected_results("14. another directory of the groups: a group that the store used is not made again",
        json_pack("[{s:s, s:s}, {s:s, s:s}]",
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_GROUP_LOST,
            "msg", "Keys of a group created at its first record", "group", "B"
        ), NULL, NULL, 1
    );
    tranger = startup(TRUE, TRUE, TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    long size = content_size("A");
    if(append(tranger, "A", 2) == 0) {
        printf("%sERROR%s --> 14: the append of a group with lost keys was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_int("14. nothing written", content_size("A"), size);
    result += expect_int("14. and no new keys", access(group_path(path, sizeof(path), "A"), F_OK), -1);
    result += (append(tranger, "B", 1) < 0)? -1: 0;     // a new group is made
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("14. its directory again", NULL, NULL, NULL, 1);
    rmrdir(path_groups);
    result += rename(away, path_groups);
    tranger = startup(TRUE, TRUE, TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += (append(tranger, "A", 2) < 0)? -1: 0;
    result += check_key(tranger, "A", "14. the good keys", "A@1 A@2");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("14. other keys under the version that the store used are refused",
        json_pack("[{s:s, s:s}, {s:s, s:s}, {s:s, s:s}, {s:s}, {s:s}]",
            "msg", MSG_OTHER_GROUP_KEYS, "group", "A",
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_NO_KEY,
            "msg", MSG_OTHER_GROUP_KEYS, "group", "A",
            "msg", MSG_NOT_READ,
            "msg", MSG_LIST_REFUSED
        ), NULL, NULL, 1
    );
    unlink(group_path(path, sizeof(path), "A"));
    json_t *jn_info = tranger2_keys_file_create(0, path);
    JSON_DECREF(jn_info)
    tranger = startup(TRUE, TRUE, TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    size = content_size("A");
    if(append(tranger, "A", 3) == 0) {
        printf("%sERROR%s --> 14: a record was written with other keys\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += expect_int("14. nothing written with other keys", content_size("A"), size);
    result += check_key(tranger, "A", "14. other keys", NULL);
    result += check_key(tranger, "C", "14. the other group", "C@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  What the store knows: a file for each group, named by its id
     */
    build_path(known, sizeof(known), path_database, ".timeranger2.groups", NULL);
    snprintf(command, sizeof(command), "test \"$(ls '%s' | wc -l)\" = 3", known);
    result += expect_int("14. a file for each group that the store used", system(command), 0);
    snprintf(command, sizeof(command), "grep -q -E '\"[0-9a-f]{64}\"' '%s'/*.json", known);
    result += expect_int("14. and no key in them", WEXITSTATUS(system(command)), 1);
    return result;
}

/***************************************************************************
 *  14b. What the store knows of a new group cannot be written: its first
 *  record is refused, and the next append tries again. Up to 7.44.5 it was
 *  written: with the file of keys lost, others were made in its place.
 ***************************************************************************/
PRIVATE int test_group_not_noted(void)
{
    int result = 0;
    char known[PATH_MAX];

    set_expected_results("14b. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(TRUE);
    if(!tranger) {
        return -1;
    }
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    build_path(known, sizeof(known), path_database, ".timeranger2.groups", NULL);
    rmrdir(known);
    mkrdir(known, 0700);
    result += chmod(known, 0500);
    BOOL can_write = access(known, W_OK) == 0? TRUE: FALSE;     // root writes it all the same
    discard_expected_results();
    if(can_write) {
        printf("14b. SKIPPED: this user writes a directory of mode 0500\n");
        tranger2_shutdown(tranger);
        return result;
    }

    set_expected_results("14b. what it knows of a new group cannot be written: its first record is refused",
        json_pack("[{s:s}, {s:s}, {s:s, s:s}]",
            "msg", "Keys of a group created at its first record",
            "msg", MSG_GROUP_NOT_NOTED,
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_NO_KEY
        ), NULL, NULL, 1
    );
    result += expect_int("14b. the first record of a group", append(tranger, "dev1", 1), -1);
    result += expect_int("14b. nothing written", content_size("dev1"), 0);
    result += test_json(NULL);

    set_expected_results("14b. the next append tries again", NULL, NULL, NULL, 1);
    result += chmod(known, 0700);
    result += expect_int("14b. append", append(tranger, "dev1", 1), 0);
    char command[2*PATH_MAX];
    snprintf(command, sizeof(command), "test \"$(ls '%s' | wc -l)\" = 1", known);
    result += expect_int("14b. what it knows is written", system(command), 0);
    result += check_key(tranger, "dev1", "14b. the group", "dev1@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  15. Keys of the store that lack a version it was written with
 ***************************************************************************/
PRIVATE int test_lacking_versions(void)
{
    int result = 0;
    char old_copy[PATH_MAX];
    char command[3*PATH_MAX];

    set_expected_results("15. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(FALSE);
    if(!tranger) {
        return -1;
    }
    tranger2_shutdown(tranger);
    rmrdir(path_database);
    group_path(old_copy, sizeof(old_copy), "old-copy");
    char keys_path[PATH_MAX];
    group_path(keys_path, sizeof(keys_path), "of-the-store");
    json_t *jn_info = tranger2_keys_file_create(0, keys_path);
    JSON_DECREF(jn_info)
    snprintf(command, sizeof(command), "cp -p '%s' '%s'", keys_path, old_copy);
    result += system(command);
    jn_info = tranger2_keys_file_rotate(0, keys_path);
    JSON_DECREF(jn_info)
    tranger = startup(FALSE, FALSE, FALSE);
    result += tranger2_set_keys_from_file(tranger, keys_path);
    jn_info = tranger2_keys_info(tranger);
    if(json_object_get(jn_info, "versions_lacking")) {
        printf("%sERROR%s --> 15: the good keys lack nothing\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(jn_info)
    discard_expected_results();

    set_expected_results("15. an old copy of the keys is taken, and said",
        json_pack("[{s:s, s:s}]",
            "msg", "The keys of this store lack versions it was written with: the records of those versions are not read",
            "versions", "[2]"
        ), NULL, NULL, 1
    );
    result += expect_int("15. the old copy", tranger2_set_keys_from_file(tranger, old_copy), 0);
    jn_info = tranger2_keys_info(tranger);
    json_t *jn_lacking = json_object_get(jn_info, "versions_lacking");
    result += expect_int("15. one version", (long)json_array_size(jn_lacking), 1);
    result += expect_int("15. the version 2", (long)json_integer_value(json_array_get(jn_lacking, 0)), 2);
    JSON_DECREF(jn_info)
    result += expect_int("15. the good keys again", tranger2_set_keys_from_file(tranger, keys_path), 0);
    jn_info = tranger2_keys_info(tranger);
    result += expect_int("15. nothing lacks",
        (long)json_array_size(json_object_get(jn_info, "versions_lacking")), 0);
    JSON_DECREF(jn_info)
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
/***************************************************************************
 *  12. A refused append of a locked group makes no key
 ***************************************************************************/
PRIVATE int test_no_ghost_key(void)
{
    int result = 0;
    char path[PATH_MAX];

    set_expected_results("12. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(FALSE);
    if(!tranger) {
        return -1;
    }
    result += make_group("C");
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += (append(tranger, "C", 1) < 0)? -1: 0;
    discard_expected_results();

    set_expected_results("12. the append of a group with no keys is refused",
        json_pack("[{s:s, s:s, s:s}]",
            "msg", MSG_NOT_APPENDED, "cause", CAUSE_NO_KEY, "key", "A"
        ), NULL, NULL, 1
    );
    if(append(tranger, "A", 1) == 0) {
        printf("%sERROR%s --> 12: the append of a locked group was taken\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += test_json(NULL);
    result += expect_int("12. no content file", access(content_path(path, sizeof(path), "A"), F_OK), -1);
    build_path(path, sizeof(path), path_database, TOPIC_NAME, "keys", "A", NULL);
    result += expect_int("12. no directory of the key", access(path, F_OK), -1);
    tranger2_shutdown(tranger);

    set_expected_results("12. a restart lists only the key with records", NULL, NULL, NULL, 1);
    tranger = reopen(TRUE);
    json_t *jn_keys = tranger2_list_keys(tranger, TOPIC_NAME);
    result += expect_int("12. the keys", (long)json_array_size(jn_keys), 1);
    JSON_DECREF(jn_keys)
    result += check_key(tranger, "C", "12. the group with keys", "C@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  13. A directory of the groups that cannot be listed
 ***************************************************************************/
PRIVATE int test_unlistable_groups(void)
{
    int result = 0;
    char away[PATH_MAX];
    build_path(away, sizeof(away), path_root, DATABASE ".groups.away", NULL);
    rmrdir(away);

    set_expected_results("13. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(FALSE);
    if(!tranger) {
        return -1;
    }
    result += make_group("A");
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += (append(tranger, "A", 1) < 0)? -1: 0;
    tranger2_shutdown(tranger);
    tranger = reopen(TRUE);
    discard_expected_results();

    set_expected_results("13. a directory that went away",
        json_pack("[{s:s, s:s}, {s:s}, {s:s}]",
            "msg", MSG_CANNOT_LIST_GROUPS, "path", path_groups,
            "msg", MSG_NOT_READ,
            "msg", MSG_LIST_REFUSED
        ), NULL, NULL, 1
    );
    if(rename(path_groups, away) < 0) {
        printf("%sERROR%s --> 13: cannot move the directory\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += check_key(tranger, "A", "13. the group, no directory", NULL);
    result += test_json(NULL);

    set_expected_results("13. and that came back", NULL, NULL, NULL, 1);
    if(rename(away, path_groups) < 0) {
        printf("%sERROR%s --> 13: cannot move the directory back\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    result += check_key(tranger, "A", "13. the group again", "A@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *  13b. The file of keys of a group comes in the tick of the last change of
 *  its directory: the directory keeps the time it had when it was listed
 *  (the clock of the times of the files moves by ticks, Linux up to 6.12).
 *  Up to 7.45.0 the group was not found until another change. A time ahead
 *  of the clock is as recent as one of its last tick, whatever this machine
 *  takes.
 ***************************************************************************/
PRIVATE int test_group_in_the_same_tick(void)
{
    int result = 0;
    char path[PATH_MAX];
    char away[PATH_MAX];
    struct timespec times[2];
    build_path(away, sizeof(away), path_root, DATABASE ".A.keys", NULL);

    set_expected_results("13b. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store(FALSE);
    if(!tranger) {
        return -1;
    }
    result += make_group("A");
    result += tranger2_set_topic_group(tranger, TOPIC_NAME, "{key}");
    result += (append(tranger, "A", 1) < 0)? -1: 0;
    tranger2_shutdown(tranger);
    tranger = reopen(TRUE);
    discard_expected_results();

    set_expected_results("13b. the file of keys is not there", not_read(), NULL, NULL, 1);
    clock_gettime(CLOCK_REALTIME, &times[0]);
    times[0].tv_sec += 60;
    times[1] = times[0];
    result += expect_int("13b. away", rename(group_path(path, sizeof(path), "A"), away), 0);
    result += expect_int("13b. the time", utimensat(AT_FDCWD, path_groups, times, 0), 0);
    result += check_key(tranger, "A", "13b. the group, no file", NULL);
    result += test_json(NULL);

    set_expected_results("13b. it comes, and the directory has the same time", NULL, NULL, NULL, 1);
    result += expect_int("13b. back", rename(away, path), 0);
    result += expect_int("13b. the time again", utimensat(AT_FDCWD, path_groups, times, 0), 0);
    result += check_key(tranger, "A", "13b. the group", "A@1");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    return result;
}

/***************************************************************************
 *              Test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    build_path(path_groups, sizeof(path_groups), path_root, DATABASE ".groups", NULL);

    result += test_groups_by_key();
    result += test_autocreate();
    result += test_deleted_group();
    result += test_who_says_the_group();
    result += test_group_rotation();
    result += test_refused();
#if defined(CONFIG_HAVE_OPENSSL)
    result += test_wrap();
    result += test_unwrap_over_deleted();
#else
    printf("8. SKIPPED: the wrap of the keys needs OpenSSL\n");
#endif
    result += test_group_without_directory();
    result += test_way_back_with_groups();
    result += test_groups_known_in_plain_store();
    result += test_group_names();
    result += test_no_ghost_key();
    result += test_unlistable_groups();
    result += test_group_in_the_same_tick();
    result += test_lost_keys_of_group();
    result += test_group_not_noted();
    result += test_lacking_versions();

    rmrdir(path_groups);
    return result;
}

/***************************************************************************
 *              Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;
    gbmem_get_json_allocators(&malloc_func, &free_func);
    json_set_alloc_funcs(malloc_func, free_func);

    unsigned long memory_check_list[] = {0, 0};
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    int result = do_test();

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);

    gobj_end();

    if(get_cur_system_memory() != 0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }

    if(result < 0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("<-- %sTEST OK%s: %s\n", On_Green BWhite, Color_Off, APP);
    }
    return test_exit_code(result);
}
