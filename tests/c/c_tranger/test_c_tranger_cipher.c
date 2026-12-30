/****************************************************************************
 *          test_c_tranger_cipher.c
 *
 *  Encryption at rest through C_TRANGER: its `keys_file` attribute and its
 *  `cipher-info` command.
 *
 *      - a C_TRANGER with a `keys_file`: `cipher-info` says that the store
 *        has keys and encrypts, with its key versions and never a key; a
 *        record added by command is not in clear in the content file, and
 *        a list by command reads it back;
 *      - the file of keys is rotated: the store has the key it read until
 *        `reload-keys`, then it writes with the new one and reads the
 *        records of both;
 *      - a C_TRANGER whose `keys_file` does not load: a CRITICAL at its
 *        `on_critical_error`, and its add-record is refused. The store
 *        writes no plain record because its keys were lost.
 *
 *      - a C_TRANGER with `groups_keys_dir` and `topic_groups`: the file
 *        of keys of a group is made at its first record
 *        (`groups_autocreate`), `cipher-info` names the group, and after
 *        the file is deleted and `reload-keys` its records are not read.
 *      - a C_TRANGER with `topic_groups` and no `groups_keys_dir`, and one
 *        whose group of a topic is not a name: a CRITICAL at its
 *        `on_critical_error`, and its add-record is refused. A record of
 *        a group is never written with the key of the store.
 *      - a store that encrypted, opened by a C_TRANGER whose config names
 *        no `keys_file`: said once at its start (a CRITICAL at its
 *        `on_critical_error` in a master, an ERROR in a replica), and not
 *        only at each record that is refused.
 *
 *  The first C_TRANGER is the yuno; the others are services of it, on
 *  other stores.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <limits.h>

#include <yunetas.h>
#include <testing.h>

#define APP         "test_c_tranger_cipher"

#define DATABASE    "tr_c_tranger_cipher"
#define DATABASE2   "tr_c_tranger_cipher2"
#define TOPIC_NAME  "topic_cipher"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000
#define MARK        "PLAINTEXT-MARK"
#define KEY_1       "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;

PRIVATE BOOL test_authz_checker(hgobj gobj, const char *authz, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return TRUE;
}

/***************************************************************
 *              Check helpers
 ***************************************************************/
PRIVATE void check_int(const char *name, json_int_t got, json_int_t expected)
{
    if(got != expected) {
        printf("FAIL %-60s got %lld expected %lld\n",
            name, (long long)got, (long long)expected);
        global_result += -1;
    } else {
        printf("ok   %-60s (%lld)\n", name, (long long)got);
    }
}

PRIVATE void check_bool(const char *name, BOOL got, BOOL expected)
{
    if((got?1:0) != (expected?1:0)) {
        printf("FAIL %-60s got %s expected %s\n",
            name, got?"TRUE":"FALSE", expected?"TRUE":"FALSE");
        global_result += -1;
    } else {
        printf("ok   %-60s (%s)\n", name, got?"TRUE":"FALSE");
    }
}

PRIVATE json_int_t command_result(hgobj gobj, const char *command, json_t *kw)
{
    json_t *r = gobj_command(gobj, command, kw, gobj);
    json_int_t result = kw_get_int(0, r, "result", -999, 0);
    JSON_DECREF(r)
    return result;
}

PRIVATE json_int_t add_record(hgobj gobj, int v)
{
    return command_result(gobj, "add-record", json_pack("{s:s, s:I, s:{s:s, s:I, s:s}}",
        "topic_name", TOPIC_NAME,
        "__t__", (json_int_t)(BASE_T + v),
        "record",
            "id", "A",
            "tm", (json_int_t)(BASE_T + v),
            "content", MARK
    ));
}

/*  How many times the mark is in the content file of key A  */
PRIVATE int count_mark(const char *path_database)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_database, TOPIC_NAME, "keys", "A", "2000-01-01.json", NULL);
    off_t size = filesize(path);
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    char *p = gbmem_malloc(size + 1);
    if(fd < 0 || !p || read(fd, p, size) != size) {
        if(fd >= 0) {
            close(fd);
        }
        GBMEM_FREE(p)
        return -1;
    }
    close(fd);
    int count = 0;
    size_t mark_len = strlen(MARK);
    for(off_t i = 0; i + (off_t)mark_len <= size; i++) {
        if(memcmp(p + i, MARK, mark_len) == 0) {
            count++;
        }
    }
    gbmem_free(p);
    return count;
}

/*  The first byte of a file: the version of the frame of its first record  */
PRIVATE int first_byte(const char *path)
{
    uint8_t byte = 0;
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    ssize_t ln = fd < 0? -1: read(fd, &byte, 1);
    if(fd >= 0) {
        close(fd);
    }
    return ln == 1? byte: -1;
}

/*  Is the key of `version` of the file of keys `path` in `text`  */
PRIVATE BOOL has_the_key(const char *text, const char *path, const char *version)
{
    json_t *jn_keys = json_load_file(path, 0, NULL);
    const char *key = json_string_value(json_object_get(json_object_get(jn_keys, "keys"), version));
    check_int("the key to look for has 64 digits", key? (json_int_t)strlen(key): -1, 64);
    BOOL found = (!text || !key || strstr(text, key))? TRUE: FALSE;
    JSON_DECREF(jn_keys)
    return found;
}

PRIVATE void make_keys(const char *path)
{
    json_t *jn_info = tranger2_keys_file_create(0, path);
    check_bool("a file of keys is made", jn_info != NULL, TRUE);
    JSON_DECREF(jn_info)
}

/***************************************************************************
 *              Test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    global_result = 0;
    json_t *r;

    const char *home = getenv("HOME");
    char path_root[PATH_MAX];
    char path_database[PATH_MAX];
    char path_database2[PATH_MAX];
    char path_keys[PATH_MAX];
    char path_no_keys[PATH_MAX];
    build_path(path_root, sizeof(path_root), home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    build_path(path_database2, sizeof(path_database2), path_root, DATABASE2, NULL);
    build_path(path_keys, sizeof(path_keys), path_root, DATABASE ".keys", NULL);
    build_path(path_no_keys, sizeof(path_no_keys), path_root, DATABASE ".nokeys", NULL);
    rmrdir(path_database);
    rmrdir(path_database2);
    unlink(path_keys);
    unlink(path_no_keys);

    int fd = open(path_keys, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC, 0600);
    const char *text = "{\"keys\": {\"1\": \"" KEY_1 "\"}}";
    if(fd < 0 || write(fd, text, strlen(text)) != (ssize_t)strlen(text)) {
        printf("%s: FAIL (key file)\n", APP);
        return -1;
    }
    close(fd);

    if(register_c_tranger() != 0 || register_c_timer() != 0 || register_c_qiogate() != 0) {
        printf("%s: FAIL (register gclasses)\n", APP);
        return -1;
    }

    /*-------------------------------------------------*
     *      A C_TRANGER with its keys
     *-------------------------------------------------*/
    set_expected_results("cipher: a store with a keys_file", NULL, NULL, NULL, 1);
    hgobj yuno = gobj_create_yuno(
        "tranger",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i, s:s}",
            "path", path_root,
            "database", DATABASE,
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK,
            "keys_file", path_keys
        )
    );
    if(!yuno) {
        printf("%s: FAIL (gobj_create_yuno)\n", APP);
        return -1;
    }
    check_int("create-topic", command_result(yuno, "create-topic",
        json_pack("{s:s}", "topic_name", TOPIC_NAME)), 0);
    check_int("add-record", add_record(yuno, 1), 0);
    check_int("add-record", add_record(yuno, 2), 0);
    check_int("the records are not in clear in the content file", count_mark(path_database), 0);

    r = gobj_command(yuno, "cipher-info", json_object(), yuno);
    json_t *jn_data = kw_get_dict(0, r, "data", 0, 0);
    check_int("cipher-info", kw_get_int(0, r, "result", -999, 0), 0);
    check_bool("cipher-info: the store has keys", kw_get_bool(0, jn_data, "keys", 0, 0), TRUE);
    check_bool("cipher-info: it encrypts", kw_get_bool(0, jn_data, "encrypt", 0, 0), TRUE);
    check_bool("cipher-info: it has the marker", kw_get_bool(0, jn_data, "required", 0, 0), TRUE);
    check_int("cipher-info: the current version", kw_get_int(0, jn_data, "current", 0, 0), 1);
    char *answer = json_dumps(r, JSON_COMPACT);
    check_bool("cipher-info: no key in the answer", has_the_key(answer, path_keys, "1"), FALSE);
    if(answer) {
        gbmem_free(answer);
    }
    JSON_DECREF(r)

    r = gobj_command(yuno, "open-list",
        json_pack("{s:s, s:s, s:s, s:b}",
            "list_id", "all", "topic_name", TOPIC_NAME, "key", "A", "return_data", 1), yuno);
    check_int("open-list", kw_get_int(0, r, "result", -999, 0), 0);
    json_t *jn_records = kw_get_list(0, r, "data", 0, 0);
    check_int("its 2 records", json_array_size(jn_records), 2);
    check_bool("read back in clear",
        strcmp(kw_get_str(0, json_array_get(jn_records, 0), "content", "", 0), MARK) == 0, TRUE);
    JSON_DECREF(r)

    /*
     *  The rotation: the store has the key it read until reload-keys
     */
    json_t *jn_rotated = tranger2_keys_file_rotate(0, path_keys);
    check_int("the file of keys is rotated", kw_get_int(0, jn_rotated, "current", 0, 0), 2);
    JSON_DECREF(jn_rotated)
    r = gobj_command(yuno, "cipher-info", json_object(), yuno);
    check_int("before reload-keys the store has the version 1",
        kw_get_int(0, kw_get_dict(0, r, "data", 0, 0), "current", 0, 0), 1);
    JSON_DECREF(r)
    r = gobj_command(yuno, "reload-keys", json_object(), yuno);
    check_int("reload-keys", kw_get_int(0, r, "result", -999, 0), 0);
    check_int("after it the store has the version 2",
        kw_get_int(0, kw_get_dict(0, r, "data", 0, 0), "current", 0, 0), 2);
    answer = json_dumps(r, JSON_COMPACT);
    check_bool("reload-keys: the key 1 is not in the answer", has_the_key(answer, path_keys, "1"), FALSE);
    check_bool("reload-keys: the key 2 is not in the answer", has_the_key(answer, path_keys, "2"), FALSE);
    if(answer) {
        gbmem_free(answer);
    }
    JSON_DECREF(r)
    check_int("add-record with the new key", add_record(yuno, 3), 0);
    r = gobj_command(yuno, "open-list",
        json_pack("{s:s, s:s, s:s, s:b}",
            "list_id", "all2", "topic_name", TOPIC_NAME, "key", "A", "return_data", 1), yuno);
    check_int("the records of both keys are read", json_array_size(kw_get_list(0, r, "data", 0, 0)), 3);
    JSON_DECREF(r)
    check_int("no record is in clear in the content file", count_mark(path_database), 0);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      A C_TRANGER whose keys do not load
     *-------------------------------------------------*/
    set_expected_results("cipher: a keys_file that does not load",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Cannot read the file of keys of the store",
            "msg", "The keys of the store do not load: its encrypted records are not read and its appends are refused",
            "msg", "Cannot append record, it must be encrypted and it cannot be: nothing written",
            "msg", "Cannot read the file of keys of the store"
        ), NULL, NULL, 1
    );
    hgobj tranger2 = gobj_create_service(
        "tranger2",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i, s:s}",
            "path", path_root,
            "database", DATABASE2,
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK,
            "keys_file", path_no_keys
        ),
        yuno
    );
    if(!tranger2) {
        printf("%s: FAIL (the second C_TRANGER)\n", APP);
        return -1;
    }
    check_int("create-topic", command_result(tranger2, "create-topic",
        json_pack("{s:s}", "topic_name", TOPIC_NAME)), 0);
    check_bool("add-record with no keys: refused", add_record(tranger2, 1) < 0, TRUE);
    char path_content[PATH_MAX];
    build_path(path_content, sizeof(path_content),
        path_database2, TOPIC_NAME, "keys", "A", "2000-01-01.json", NULL);
    check_bool("nothing was written", access(path_content, F_OK) != 0 || filesize(path_content) == 0, TRUE);
    r = gobj_command(tranger2, "reload-keys", json_object(), tranger2);
    check_int("reload-keys of a file that does not load: refused", kw_get_int(0, r, "result", -999, 0), -1);
    JSON_DECREF(r)
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      A C_TRANGER with groups: a keyring for each key
     *-------------------------------------------------*/
    set_expected_results("cipher: the keys of the groups", NULL, NULL, NULL, 1);
    char path_database3[PATH_MAX];
    char path_groups[PATH_MAX];
    char path_group_a[PATH_MAX];
    build_path(path_database3, sizeof(path_database3), path_root, DATABASE "3", NULL);
    build_path(path_groups, sizeof(path_groups), path_root, DATABASE ".groups", NULL);
    build_path(path_group_a, sizeof(path_group_a), path_groups, "A.keys", NULL);
    rmrdir(path_database3);
    rmrdir(path_groups);
    mkrdir(path_groups, 0700);
    hgobj tranger3 = gobj_create_service(
        "tranger3",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i, s:s, s:s, s:b, s:{s:s, s:s}}",
            "path", path_root,
            "database", DATABASE "3",
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK,
            "keys_file", path_keys,
            "groups_keys_dir", path_groups,
            "groups_autocreate", 1,
            "topic_groups",
                TOPIC_NAME, "{key}",
                "topic_with_a_typo", "tenant1"
        ),
        yuno
    );
    if(!tranger3) {
        printf("%s: FAIL (the third C_TRANGER)\n", APP);
        return -1;
    }
    check_int("create-topic", command_result(tranger3, "create-topic",
        json_pack("{s:s}", "topic_name", TOPIC_NAME)), 0);
    check_int("add-record of the key A", add_record(tranger3, 1), 0);
    check_bool("the file of keys of its group was made", access(path_group_a, F_OK) == 0, TRUE);
    check_int("the record is not in clear", count_mark(path_database3), 0);
    r = gobj_command(tranger3, "cipher-info", json_object(), tranger3);
    jn_data = kw_get_dict(0, r, "data", 0, 0);
    check_int("cipher-info: one group in memory", json_array_size(kw_get_list(0, jn_data, "groups", 0, 0)), 1);
    check_bool("cipher-info: the directory of the groups",
        strcmp(kw_get_str(0, jn_data, "groups_dir", "", 0), path_groups) == 0, TRUE);
    json_t *jn_topic_groups = json_pack("[{s:s, s:s, s:b}, {s:s, s:s, s:b}]",
        "topic", TOPIC_NAME, "group", "{key}", "open", 1,
        "topic", "topic_with_a_typo", "group", "tenant1", "open", 0);
    check_bool("cipher-info: the group of each topic, and the topic that is not open",
        json_equal(json_object_get(jn_data, "topic_groups"), jn_topic_groups), TRUE);
    JSON_DECREF(jn_topic_groups)
    JSON_DECREF(r)
    r = gobj_command(tranger3, "open-list",
        json_pack("{s:s, s:s, s:s, s:b}",
            "list_id", "g1", "topic_name", TOPIC_NAME, "key", "A", "return_data", 1), tranger3);
    check_int("the record of the group is read", json_array_size(kw_get_list(0, r, "data", 0, 0)), 1);
    JSON_DECREF(r)
    global_result += test_json(NULL);

    /*
     *  The keys of the group are deleted: after reload-keys its records
     *  are not read, and its appends are refused, with autocreate too
     */
    set_expected_results("cipher: a group whose keys were deleted",
        json_pack("[{s:s}, {s:s}]",
            "msg", "Cannot read the record, it is encrypted and it cannot be decrypted",
            "msg", "Cannot append record, it must be encrypted and it cannot be: nothing written"
        ), NULL, NULL, 1
    );
    check_int("the keys of the group are deleted", tranger2_keys_file_delete(0, path_group_a), 0);
    check_int("reload-keys", command_result(tranger3, "reload-keys", json_object()), 0);
    r = gobj_command(tranger3, "open-list",
        json_pack("{s:s, s:s, s:s, s:b}",
            "list_id", "g2", "topic_name", TOPIC_NAME, "key", "A", "return_data", 1), tranger3);
    check_bool("the records of the group are not read any more",
        kw_get_int(0, r, "result", 0, 0) < 0 || json_array_size(kw_get_list(0, r, "data", 0, 0)) == 0, TRUE);
    JSON_DECREF(r)
    check_bool("add-record of a deleted group: refused", add_record(tranger3, 2) < 0, TRUE);
    check_bool("and no new keys", access(path_group_a, F_OK) != 0, TRUE);
    global_result += test_json(NULL);

    /*
     *  An old copy of the file of keys: taken, and the answer says the
     *  version that it lacks
     */
    set_expected_results("cipher: reload-keys of an old copy of the keys", NULL, NULL, NULL, 1);
    char path_keys3[PATH_MAX];
    char copy_keys[3*PATH_MAX];
    build_path(path_keys3, sizeof(path_keys3), path_root, DATABASE "3.keys", NULL);
    snprintf(copy_keys, sizeof(copy_keys), "cp -p '%s' '%s'", path_keys, path_keys3);
    check_int("a copy of the keys", system(copy_keys), 0);
    json_t *jn_rotated3 = tranger2_keys_file_rotate(0, path_keys3);
    json_int_t new_version = kw_get_int(0, jn_rotated3, "current", 0, 0);
    JSON_DECREF(jn_rotated3)
    gobj_write_str_attr(tranger3, "keys_file", path_keys3);
    check_int("reload-keys after a rotation", command_result(tranger3, "reload-keys", json_object()), 0);
    check_int("the old copy again", system(copy_keys), 0);
    r = gobj_command(tranger3, "reload-keys", json_object(), tranger3);
    check_int("reload-keys of the old copy: taken", kw_get_int(0, r, "result", -999, 0), 0);
    check_bool("and its answer says it", strstr(kw_get_str(0, r, "comment", "", 0), "LACK") != NULL, TRUE);
    json_t *jn_lacking = kw_get_list(0, kw_get_dict(0, r, "data", 0, 0), "versions_lacking", 0, 0);
    check_int("with one version", json_array_size(jn_lacking), 1);
    check_int("the new one", json_integer_value(json_array_get(jn_lacking, 0)), new_version);
    JSON_DECREF(r)
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      Groups asked for with no directory for their keys
     *-------------------------------------------------*/
    set_expected_results("cipher: topic_groups with no groups_keys_dir",
        json_pack("[{s:s}, {s:s}, {s:s}]",
            "msg", "topic_groups needs groups_keys_dir, the directory of the keys of the groups",
            "msg", "The groups of the store cannot be set: its appends are refused",
            "msg", "Cannot append record, it must be encrypted and it cannot be: nothing written"
        ), NULL, NULL, 1
    );
    char path_database4[PATH_MAX];
    build_path(path_database4, sizeof(path_database4), path_root, DATABASE "4", NULL);
    rmrdir(path_database4);
    hgobj tranger4 = gobj_create_service(
        "tranger4",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i, s:s, s:{s:s}}",
            "path", path_root,
            "database", DATABASE "4",
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK,
            "keys_file", path_keys,
            "topic_groups",
                TOPIC_NAME, "{key}"
        ),
        yuno
    );
    if(!tranger4) {
        printf("%s: FAIL (the fourth C_TRANGER)\n", APP);
        return -1;
    }
    check_int("create-topic", command_result(tranger4, "create-topic",
        json_pack("{s:s}", "topic_name", TOPIC_NAME)), 0);
    check_bool("add-record of a group with no directory of groups: refused",
        add_record(tranger4, 1) < 0, TRUE);
    build_path(path_content, sizeof(path_content),
        path_database4, TOPIC_NAME, "keys", "A", "2000-01-01.json", NULL);
    check_bool("nothing was written, with the key of the store neither",
        access(path_content, F_OK) != 0 || filesize(path_content) == 0, TRUE);
    global_result += test_json(NULL);

    /*
     *  A reload-keys loads the keys of the store. The group is still
     *  missing, so the appends stay refused: they went to the key of the
     *  store, with an answer 0
     */
    set_expected_results("cipher: reload-keys of a store whose groups are missing",
        json_pack("[{s:s}, {s:s}]",
            "msg", "topic_groups needs groups_keys_dir, the directory of the keys of the groups",
            "msg", "Cannot append record, it must be encrypted and it cannot be: nothing written"
        ), NULL, NULL, 1
    );
    check_int("reload-keys: the groups cannot be set", command_result(tranger4, "reload-keys", json_object()), -1);
    check_bool("add-record after it: refused", add_record(tranger4, 1) < 0, TRUE);
    check_bool("nothing was written after it",
        access(path_content, F_OK) != 0 || filesize(path_content) == 0, TRUE);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      A group of a topic that is not a name
     *-------------------------------------------------*/
    set_expected_results("cipher: topic_groups with a group that is not a name",
        json_pack("[{s:s}, {s:s}, {s:s}]",
            "msg", "topic_groups: the group of a topic is a name, a string that is not empty",
            "msg", "The groups of the store cannot be set: its appends are refused",
            "msg", "Cannot append record, it must be encrypted and it cannot be: nothing written"
        ), NULL, NULL, 1
    );
    char path_database5[PATH_MAX];
    build_path(path_database5, sizeof(path_database5), path_root, DATABASE "5", NULL);
    rmrdir(path_database5);
    hgobj tranger5 = gobj_create_service(
        "tranger5",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i, s:s, s:s, s:{s:i}}",
            "path", path_root,
            "database", DATABASE "5",
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK,
            "keys_file", path_keys,
            "groups_keys_dir", path_groups,
            "topic_groups",
                TOPIC_NAME, 5
        ),
        yuno
    );
    if(!tranger5) {
        printf("%s: FAIL (the fifth C_TRANGER)\n", APP);
        return -1;
    }
    check_int("create-topic", command_result(tranger5, "create-topic",
        json_pack("{s:s}", "topic_name", TOPIC_NAME)), 0);
    check_bool("add-record with a group that is not a name: refused", add_record(tranger5, 1) < 0, TRUE);
    build_path(path_content, sizeof(path_content),
        path_database5, TOPIC_NAME, "keys", "A", "2000-01-01.json", NULL);
    check_bool("nothing was written", access(path_content, F_OK) != 0 || filesize(path_content) == 0, TRUE);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      A queue has one topic: a group said for another name.
     *      The yuno of this test is a C_TRANGER, which has not the
     *      EV_TIMEOUT_PERIODIC that the timer of the queue asks a C_YUNO
     *      for: a WARNING at its subscription and one at its end. Nor has
     *      it the EV_YUNO_HEALTH of a gate that cannot open its queue.
     *-------------------------------------------------*/
    char path_database9[PATH_MAX];
    build_path(path_database9, sizeof(path_database9), path_root, DATABASE "9", NULL);
    for(int typo=0; typo<2; typo++) {
        rmrdir(path_database9);
        set_expected_results("cipher: the topic_groups of a queue",
            typo? json_pack("[{s:s}, {s:s, s:s}, {s:s}, {s:s, s:s}, {s:s}, {s:s, s:s}]",
                "msg", "event NOT in output event list",
                "msg", "topic_groups names a topic that is not the topic_name of the queue: the queue is not opened",
                "topic", "gate_mesages",
                "msg", "Queue cannot be opened, its config is bad: the gate refuses messages",
                "msg", "Event NOT DEFINED in state",
                "event", "EV_YUNO_HEALTH",
                "msg", "event NOT in output event list",
                "msg", "Event NOT DEFINED in state",
                "event", "EV_YUNO_HEALTH"
            ): json_pack("[{s:s}, {s:s}]",
                "msg", "event NOT in output event list",
                "msg", "event NOT in output event list"
            ), NULL, NULL, 1
        );
        hgobj queue = gobj_create_service(
            "queue9",
            C_QIOGATE,
            json_pack("{s:s, s:s, s:s, s:i, s:s, s:s, s:b, s:{s:s}}",
                "tranger_path", path_root,
                "tranger_database", DATABASE "9",
                "topic_name", "gate_messages",
                "exitOnError", 0,
                "keys_file", path_keys,
                "groups_keys_dir", path_groups,
                "groups_autocreate", 1,
                "topic_groups",
                    typo? "gate_mesages" : "gate_messages", "tenant1"
            ),
            yuno
        );
        if(!queue) {
            printf("%s: FAIL (the C_QIOGATE)\n", APP);
            return -1;
        }
        gobj_start(queue);
        check_bool(typo?
            "a queue with a group for another topic: its store is not made" :
            "a queue with a group for its topic: its store is made",
            is_directory(path_database9), typo? FALSE : TRUE);
        gobj_stop(queue);
        gobj_destroy(queue);
        global_result += test_json(NULL);
    }

    /*-------------------------------------------------*
     *      Faults of the start that reload-keys ends: no file of keys,
     *      and a directory of the groups that is not of its owner alone
     *-------------------------------------------------*/
    char path_database8[PATH_MAX];
    char path_keys8[PATH_MAX];
    build_path(path_database8, sizeof(path_database8), path_root, DATABASE "8", NULL);
    build_path(path_keys8, sizeof(path_keys8), path_root, DATABASE "8.keys", NULL);
    build_path(path_content, sizeof(path_content),
        path_database8, TOPIC_NAME, "keys", "A", "2000-01-01.json", NULL);
    for(int fault=0; fault<2; fault++) {
        rmrdir(path_database8);
        rmrdir(path_groups);
        unlink(path_keys8);
        mkrdir(path_groups, 0700);
        if(fault == 0) {
            set_expected_results("cipher: reload-keys gives the groups to a store that started with no keys",
                json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
                    "msg", "Cannot read the file of keys of the store",
                    "msg", "The keys of the store do not load: its encrypted records are not read and its appends are refused",
                    "msg", "The groups need the keys of the store: give them first (tranger2_set_keys)",
                    "msg", "The groups of the store cannot be set: its appends are refused",
                    "msg", "Cannot append record, it must be encrypted and it cannot be: nothing written"
                ), NULL, NULL, 1
            );
        } else {
            set_expected_results("cipher: reload-keys gives the groups to a store whose directory was refused",
                json_pack("[{s:s}, {s:s}, {s:s}]",
                    "msg", "The directory of the keys of the groups must be of its owner alone (0700): refused",
                    "msg", "The groups of the store cannot be set: its appends are refused",
                    "msg", "Cannot append record, it must be encrypted and it cannot be: nothing written"
                ), NULL, NULL, 1
            );
            make_keys(path_keys8);
            chmod(path_groups, 0755);
        }
        hgobj tranger8 = gobj_create_service(
            fault == 0? "tranger8a": "tranger8b",
            C_TRANGER,
            json_pack("{s:s, s:s, s:b, s:i, s:s, s:s, s:b, s:{s:s}}",
                "path", path_root,
                "database", DATABASE "8",
                "master", 1,
                "on_critical_error", LOG_OPT_TRACE_STACK,
                "keys_file", path_keys8,
                "groups_keys_dir", path_groups,
                "groups_autocreate", 1,
                "topic_groups",
                    TOPIC_NAME, "{key}"
            ),
            yuno
        );
        if(!tranger8) {
            printf("%s: FAIL (the eighth C_TRANGER)\n", APP);
            return -1;
        }
        check_int("create-topic", command_result(tranger8, "create-topic",
            json_pack("{s:s}", "topic_name", TOPIC_NAME)), 0);
        check_bool("add-record after the fault: refused", add_record(tranger8, 1) < 0, TRUE);
        if(fault == 0) {
            make_keys(path_keys8);
        } else {
            chmod(path_groups, 0700);
        }
        check_int("reload-keys, the fault is over", command_result(tranger8, "reload-keys", json_object()), 0);
        check_int("add-record: taken", add_record(tranger8, 1), 0);
        check_bool("with the keys of its group", access(path_group_a, F_OK) == 0, TRUE);
        check_int("and its frame is the one of a group (version 2)", first_byte(path_content), 2);
        gobj_destroy(tranger8);
        global_result += test_json(NULL);
    }
    unlink(path_keys8);
    rmrdir(path_database8);
    rmrdir(path_groups);

    /*-------------------------------------------------*
     *      A store that encrypted, and a config with no keys_file
     *-------------------------------------------------*/
    char path_database6[PATH_MAX];
    build_path(path_database6, sizeof(path_database6), path_root, DATABASE "6", NULL);
    rmrdir(path_database6);
    set_expected_results("cipher: the setup of a store that encrypted", NULL, NULL, NULL, 0);
    json_t *encrypted_store = tranger2_startup(0,
        json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root,
            "database", DATABASE "6",
            "master", 1,
            "on_critical_error", 0
        ), 0);
    check_int("the store gets its keys", tranger2_set_keys_from_file(encrypted_store, path_keys), 0);
    tranger2_shutdown(encrypted_store);
    discard_expected_results();

    set_expected_results("cipher: an encrypted store and no keys_file",
        json_pack("[{s:s}, {s:s}, {s:s}]",
            "msg", "The store is encrypted and this yuno has no keys_file: its encrypted records are not read and its appends are refused",
            "msg", "Cannot append record, it must be encrypted and it cannot be: nothing written",
            "msg", "The store is encrypted and this yuno has no keys_file: its encrypted records are not read"
        ), NULL, NULL, 1
    );
    hgobj tranger6 = gobj_create_service(
        "tranger6",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root,
            "database", DATABASE "6",
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK
        ),
        yuno
    );
    if(!tranger6) {
        printf("%s: FAIL (the sixth C_TRANGER)\n", APP);
        return -1;
    }
    check_int("create-topic", command_result(tranger6, "create-topic",
        json_pack("{s:s}", "topic_name", TOPIC_NAME)), 0);
    check_bool("add-record in an encrypted store with no keys_file: refused", add_record(tranger6, 1) < 0, TRUE);
    gobj_destroy(tranger6);

    hgobj tranger7 = gobj_create_service(
        "tranger7",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root,
            "database", DATABASE "6",
            "master", 0,
            "on_critical_error", LOG_OPT_TRACE_STACK
        ),
        yuno
    );
    if(!tranger7) {
        printf("%s: FAIL (the seventh C_TRANGER)\n", APP);
        return -1;
    }
    gobj_destroy(tranger7);
    global_result += test_json(NULL);
    rmrdir(path_database6);

    unlink(path_keys);
    return global_result;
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

    unsigned long memory_check_list[] = {0}; // WARNING: list ended with 0
    set_memory_check_list(memory_check_list);

    gobj_start_up(
        argc, argv,
        NULL,               // jn_global_settings
        NULL,               // persistent_attrs
        command_parser,     // global_command_parser (C_TRANGER has no mt_command_parser)
        NULL,               // global_stats_parser
        test_authz_checker, // global_authz_checker: every permission
        NULL                // global_authentication_parser
    );
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    /*
     *  Errors only: this test's yuno IS the C_TRANGER, so every answer that
     *  names the yuno warns that it has no `yuno_role_plus_name` (see
     *  test_c_tranger)
     */
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_ERROR, 0);

    int result = do_test();

    gobj_end();

    size_t leaked = get_cur_system_memory();
    if(leaked != 0) {
        printf("%s: FAIL system memory not free: %zu\n", APP, leaked);
        print_track_mem();
        result += -1;
    }

    printf("\n%s: %s\n", APP, result==0? "PASS" : "FAIL");
    return test_exit_code(result);
}
