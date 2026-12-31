/****************************************************************************
 *          test_cipher_replica.c
 *
 *  A replica takes by itself the keys that its master writes with: at each
 *  notice of the master it looks at the file of keys and at the directory
 *  of the keys of the groups, and reads again what changed. A master and a
 *  replica of one store in this process, with two feeds in the replica: a
 *  topic with the keys of the store, and one with a group for each key.
 *
 *      1. the records of both topics come to the feeds.
 *      2. a rotation of the keys of the store that only the master is told
 *         of (tranger2_set_keys_from_file()): the first record with the new
 *         key comes to the feed. Up to 7.45.0 it was not read, now or later.
 *      3. a rotation of the keys of a group that only the master is told of
 *         (tranger2_forget_group()): the same.
 *      4. a group made after the replica was opened: the same.
 *      5. a file of keys that does not load: said once, and the replica
 *         goes on with the keys it has.
 *      6. a record whose key is not in the file of the replica: it is not
 *         given to the feed, the callback of
 *         tranger2_set_lost_record_callback() is told of it once, and
 *         tranger2_keys_info() says `reads_all` false with the version in
 *         `versions_lacking`. A feed of metadata only has the record, and
 *         tells nothing.
 *      7. the key comes to the file: the next record is read, and
 *         `reads_all` is true again.
 *      8. a replica with no feed has no notices: a record with a key made
 *         after it was opened makes it look at the file, and it reads the
 *         record.
 *      9. a store in clear: a record that cannot be read, because its bytes
 *         are not there, is told too. One of a key that the master deleted
 *         meanwhile is not: its delete is told.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_cipher_replica"
#define DATABASE    "tr_cipher_replica"
#define DATABASE_CLEAR  "tr_cipher_replica_clear"
#define TOPIC_STORE "topic_store"
#define TOPIC_GROUP "topic_group"
#define DAY1        946684800   // 2000-01-01

#define MSG_READ_AGAIN  "The file of keys changed: the replica of the store reads it again"
#define MSG_NOT_JSON    "The file of keys of the store is not json"
#define MSG_NOT_READ    "Cannot read the record, it is encrypted and it cannot be decrypted"
#define MSG_CUT         "Bad on-disk record: __offset__/__size__ out of range"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];
PRIVATE char path_keys[PATH_MAX];       // <root>/tr_cipher_replica_keys
PRIVATE char path_groups[PATH_MAX];     // <root>/tr_cipher_replica_keys/groups
PRIVATE char file_keys[PATH_MAX];       // the one of the replica, and of the master up to 5
PRIVATE char file_ahead[PATH_MAX];      // the one of the master from 6 on
PRIVATE char got[512];
PRIVATE char lost[512];
PRIVATE int metadatas = 0;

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
    snprintf(got + ln, sizeof(got) - ln, "%s%s@%d", ln? " ": "", key,
        record? (int)kw_get_int(0, record, "v", 0, 0): -1);
    JSON_DECREF(record)
    return 0;
}

PRIVATE int on_metadata(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    metadatas++;
    JSON_DECREF(record)
    return 0;
}

PRIVATE void on_lost_record(json_t *tranger, json_t *topic, const char *key, void *user_data)
{
    size_t ln = strlen(lost);
    snprintf(lost + ln, sizeof(lost) - ln, "%s%s/%s%s", ln? " ": "",
        tranger2_topic_name(topic), key, user_data == lost? "": "(another user_data)");
}

PRIVATE json_t *startup_clear(const char *database, BOOL master)
{
    return tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", database,
        "master", master?1:0,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), yev_loop);
}

PRIVATE json_t *startup(BOOL master)
{
    json_t *tranger = startup_clear(DATABASE, master);
    if(tranger) {
        if(tranger2_set_keys_from_file(tranger, file_keys) < 0 ||
                tranger2_set_groups_dir(tranger, path_groups, FALSE) < 0) {
            printf("%sERROR%s --> the keys were refused\n", On_Red BWhite, Color_Off);
        }
    }
    return tranger;
}

PRIVATE int append(json_t *tranger, const char *topic_name, const char *key, int v)
{
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, topic_name, (uint64_t)(DAY1 + v), 0, &md,
        json_pack("{s:s, s:I, s:i}", "id", key, "tm", (json_int_t)(DAY1 + v), "v", v)
    );
}

PRIVATE void drain(void)
{
    for(int i = 0; i < 20; i++) {
        yev_loop_run_once(yev_loop);
    }
}

PRIVATE const char *group_path(char *path, size_t size, const char *group)
{
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "%s.keys", group);
    build_path(path, size, path_groups, name, NULL);
    return path;
}

PRIVATE int keys_made(json_t *jn_info)   // owned
{
    int ret = jn_info? 0: -1;
    if(!jn_info) {
        printf("%sERROR%s --> a file of keys was not made\n", On_Red BWhite, Color_Off);
    }
    JSON_DECREF(jn_info)
    return ret;
}

/*  A file of keys (or any text) in the place of another, whole at once  */
PRIVATE int put_file(const char *path, const char *text)
{
    char tmp[PATH_MAX];
    build_path(tmp, sizeof(tmp), path_keys, "tmp", NULL);
    int fd = open(tmp, O_CREAT|O_TRUNC|O_WRONLY|O_CLOEXEC, 0600);
    size_t ln = strlen(text);
    BOOL written = fd >= 0 && write(fd, text, ln) == (ssize_t)ln;
    if(fd >= 0) {
        close(fd);
    }
    if(!written || rename(tmp, path) < 0) {
        printf("%sERROR%s --> cannot write %s\n", On_Red BWhite, Color_Off, path);
        return -1;
    }
    return 0;
}

PRIVATE int copy_file_of_keys(const char *from, const char *to)
{
    char text[8*1024];
    int fd = open(from, O_RDONLY|O_CLOEXEC);
    ssize_t ln = fd >= 0? read(fd, text, sizeof(text) - 1): -1;
    if(fd >= 0) {
        close(fd);
    }
    if(ln <= 0) {
        printf("%sERROR%s --> cannot read %s\n", On_Red BWhite, Color_Off, from);
        return -1;
    }
    text[ln] = 0;
    return put_file(to, text);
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

/*  What the replica says of its keys: "<reads_all> <versions_lacking>"  */
PRIVATE int expect_keys(json_t *tranger, const char *what, const char *expected)
{
    char text[256];
    json_t *jn_info = tranger2_keys_info(tranger);
    json_t *jn_lacking = json_object_get(jn_info, "versions_lacking");
    char *lacking = jn_lacking? json2uglystr(jn_lacking): NULL;
    snprintf(text, sizeof(text), "%s %s",
        json_is_true(json_object_get(jn_info, "reads_all"))? "true": "false",
        lacking? lacking: "none"
    );
    GBMEM_FREE(lacking)
    JSON_DECREF(jn_info)
    return expect(what, text, expected);
}

PRIVATE json_t *create_topic(json_t *tranger, const char *topic_name)
{
    return tranger2_create_topic(
        tranger, topic_name, "id", "tm", NULL, sf_string_key,
        json_pack("{s:s, s:I, s:I}", "id", "", "tm", (json_int_t)0, "v", (json_int_t)0),
        0
    );
}

/*  The records of a key, read by a replica with no feed: "<v> <v>"  */
PRIVATE int expect_records(json_t *tranger, const char *what, const char *key, const char *expected)
{
    char text[256] = {0};
    json_t *jn_data = json_array();
    json_t *iterator = tranger2_open_iterator(
        tranger, TOPIC_STORE, key, NULL, NULL, "all", "", jn_data, NULL
    );
    int idx; json_t *jn_record;
    json_array_foreach(jn_data, idx, jn_record) {
        size_t ln = strlen(text);
        snprintf(text + ln, sizeof(text) - ln, "%s%d", ln? " ": "",
            (int)kw_get_int(0, jn_record, "v", -1, 0));
    }
    if(iterator) {
        tranger2_close_iterator(tranger, iterator);
    }
    JSON_DECREF(jn_data)
    return expect(what, text, expected);
}

/*  The last record of a key loses its end  */
PRIVATE int cut_content(const char *key)
{
    char path[PATH_MAX];
    struct stat st;
    build_path(path, sizeof(path), path_root, DATABASE_CLEAR, TOPIC_STORE, "keys", key, "2000-01-01.json", NULL);
    if(stat(path, &st) < 0 || truncate(path, st.st_size - 5) < 0) {
        printf("%sERROR%s --> cannot cut %s\n", On_Red BWhite, Color_Off, path);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A replica of a store in clear
 ***************************************************************************/
PRIVATE int test_clear_store(void)
{
    int result = 0;
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_root, DATABASE_CLEAR, NULL);
    rmrdir(path);

    set_expected_results("9. a store in clear", NULL, NULL, NULL, 0);
    json_t *tm = startup_clear(DATABASE_CLEAR, TRUE);
    if(tm) {
        create_topic(tm, TOPIC_STORE);
    }
    json_t *tf = tm? startup_clear(DATABASE_CLEAR, FALSE): NULL;
    json_t *rt = NULL;
    if(tf && tranger2_open_topic(tf, TOPIC_STORE, TRUE)) {
        tranger2_set_lost_record_callback(tf, on_lost_record, lost);
        rt = tranger2_open_rt_disk(tf, TOPIC_STORE, "", NULL, on_record, "store", "", NULL);
    }
    if(!rt) {
        printf("%sERROR%s --> cannot open the store in clear\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    discard_expected_results();

    if(rt) {
        set_expected_results("9. a record of a store in clear that cannot be read",
            json_pack("[{s:s}]", "msg", MSG_CUT), NULL, NULL, 1
        );
        got[0] = 0;
        lost[0] = 0;
        drain();
        result += append(tm, TOPIC_STORE, "C", 1);
        drain();
        result += append(tm, TOPIC_STORE, "C", 2);
        result += cut_content("C");
        drain();
        result += expect("9. only the good record", got, "C@1");
        result += expect("9. the callback is told", lost, TOPIC_STORE "/C");
        result += test_json(NULL);

        set_expected_results("9. a record of a key deleted since", NULL, NULL, NULL, 1);
        lost[0] = 0;
        result += append(tm, TOPIC_STORE, "D", 1);
        drain();
        result += append(tm, TOPIC_STORE, "D", 2);
        result += tranger2_delete_key(tm, TOPIC_STORE, "D");
        drain();
        result += expect("9. the callback is not told", lost, "");
        result += test_json(NULL);

        /*
         *  In the middle of a delete: the files of the key are gone, and the
         *  link to its new record is still there for the follower
         */
        set_expected_results("9. a record of a key that is being deleted", NULL, NULL, NULL, 1);
        result += append(tm, TOPIC_STORE, "E", 1);
        drain();
        result += append(tm, TOPIC_STORE, "E", 2);
        build_path(path, sizeof(path), path_root, DATABASE_CLEAR, TOPIC_STORE, "keys", "E", NULL);
        result += rmrdir(path);
        drain();
        result += expect("9. the callback is not told of it", lost, "");
        result += test_json(NULL);
        build_path(path, sizeof(path), path_root, DATABASE_CLEAR, NULL);
        tranger2_close_rt_disk(tf, rt);
    }
    if(tf) {
        tranger2_shutdown(tf);
    }
    if(tm) {
        tranger2_shutdown(tm);
    }
    drain();
    rmrdir(path);
    return result;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    char path[PATH_MAX];

    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    build_path(path_keys, sizeof(path_keys), path_root, DATABASE "_keys", NULL);
    build_path(path_groups, sizeof(path_groups), path_keys, "groups", NULL);
    build_path(file_keys, sizeof(file_keys), path_keys, "store.json", NULL);
    build_path(file_ahead, sizeof(file_ahead), path_keys, "ahead.json", NULL);
    mkrdir(path_root, 02770);
    rmrdir(path_database);
    rmrdir(path_keys);
    mkrdir(path_groups, 0700);

    /*-------------------------------------*
     *  1. Master, replica and two feeds
     *-------------------------------------*/
    set_expected_results("1. setup", NULL, NULL, NULL, 0);
    result += keys_made(tranger2_keys_file_create(0, file_keys));
    result += keys_made(tranger2_keys_file_create(0, group_path(path, sizeof(path), "A")));
    json_t *tm = startup(TRUE);
    if(!tm || !create_topic(tm, TOPIC_STORE) || !create_topic(tm, TOPIC_GROUP)) {
        printf("%sERROR%s --> cannot create the store\n", On_Red BWhite, Color_Off);
        if(tm) {
            tranger2_shutdown(tm);
        }
        return -1;
    }
    result += tranger2_set_topic_group(tm, TOPIC_GROUP, "{key}");
    discard_expected_results();

    set_expected_results("1. the records come to the feeds of a replica", NULL, NULL, NULL, 1);
    json_t *tf = startup(FALSE);
    if(!tf || !tranger2_open_topic(tf, TOPIC_STORE, TRUE) || !tranger2_open_topic(tf, TOPIC_GROUP, TRUE)) {
        printf("%sERROR%s --> cannot open the replica\n", On_Red BWhite, Color_Off);
        if(tf) {
            tranger2_shutdown(tf);
        }
        tranger2_shutdown(tm);
        return -1;
    }
    tranger2_set_lost_record_callback(tf, on_lost_record, lost);
    json_t *rt_store = tranger2_open_rt_disk(tf, TOPIC_STORE, "", NULL, on_record, "store", "", NULL);
    json_t *rt_group = tranger2_open_rt_disk(tf, TOPIC_GROUP, "", NULL, on_record, "group", "", NULL);
    if(!rt_store || !rt_group) {
        printf("%sERROR%s --> cannot open the feeds\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    drain();
    result += append(tm, TOPIC_STORE, "S", 1);
    result += append(tm, TOPIC_GROUP, "A", 1);
    drain();
    result += expect("1. the first records", got, "S@1 A@1");
    result += expect_keys(tf, "1. the keys of the replica", "true none");
    result += test_json(NULL);

    /*-------------------------------------*
     *  2. The keys of the store
     *-------------------------------------*/
    set_expected_results("2. a rotation of the keys of the store, told only to the master",
        json_pack("[{s:s}]", "msg", MSG_READ_AGAIN), NULL, NULL, 1
    );
    got[0] = 0;
    result += keys_made(tranger2_keys_file_rotate(0, file_keys));
    result += tranger2_set_keys_from_file(tm, file_keys);
    result += append(tm, TOPIC_STORE, "S", 2);
    drain();
    result += append(tm, TOPIC_STORE, "S", 3);
    drain();
    result += expect("2. the records with the new key", got, "S@2 S@3");
    result += expect_keys(tf, "2. the keys of the replica", "true none");
    result += test_json(NULL);

    /*-------------------------------------*
     *  3. The keys of a group
     *-------------------------------------*/
    set_expected_results("3. a rotation of the keys of a group, told only to the master",
        NULL, NULL, NULL, 1
    );
    got[0] = 0;
    result += keys_made(tranger2_keys_file_rotate(0, group_path(path, sizeof(path), "A")));
    tranger2_forget_group(tm, "A");
    result += append(tm, TOPIC_GROUP, "A", 2);
    drain();
    result += append(tm, TOPIC_GROUP, "A", 3);
    drain();
    result += expect("3. the records with the new key of the group", got, "A@2 A@3");
    result += test_json(NULL);

    /*-------------------------------------*
     *  4. A new group
     *-------------------------------------*/
    set_expected_results("4. a group made after the replica was opened", NULL, NULL, NULL, 1);
    got[0] = 0;
    result += keys_made(tranger2_keys_file_create(0, group_path(path, sizeof(path), "B")));
    result += append(tm, TOPIC_GROUP, "B", 1);
    drain();
    result += append(tm, TOPIC_GROUP, "A", 4);
    drain();
    result += expect("4. the records of the new group, and of the other", got, "B@1 A@4");
    result += test_json(NULL);

    /*-------------------------------------*
     *  5. A file that does not load
     *-------------------------------------*/
    result += copy_file_of_keys(file_keys, file_ahead);
    set_expected_results("5. a file of keys that does not load",
        json_pack("[{s:s}]", "msg", MSG_NOT_JSON), NULL, NULL, 1
    );
    got[0] = 0;
    result += put_file(file_keys, "{\"keys\": ");
    result += append(tm, TOPIC_STORE, "S", 4);
    drain();
    result += append(tm, TOPIC_STORE, "S", 5);
    drain();
    result += expect("5. the records, with the keys it has", got, "S@4 S@5");
    result += test_json(NULL);

    /*-------------------------------------*
     *  6. A record with a key it has not
     *-------------------------------------*/
    set_expected_results("6. a record with a key that the file has not",
        json_pack("[{s:s}, {s:s}]", "msg", MSG_READ_AGAIN, "msg", MSG_NOT_READ), NULL, NULL, 1
    );
    json_t *rt_metadata = tranger2_open_rt_disk(
        tf, TOPIC_STORE, "", json_pack("{s:b}", "only_md", 1), on_metadata, "metadata", "", NULL
    );
    if(!rt_metadata) {
        printf("%sERROR%s --> cannot open the feed of metadata\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    drain();
    got[0] = 0;
    metadatas = 0;
    result += copy_file_of_keys(file_ahead, file_keys);     // a good file again
    result += append(tm, TOPIC_STORE, "S", 6);
    drain();
    result += expect("6. no record lost up to now", lost, "");
    result += expect_keys(tf, "6. the keys of the replica before", "true none");
    result += keys_made(tranger2_keys_file_rotate(0, file_ahead));
    result += tranger2_set_keys_from_file(tm, file_ahead);
    result += append(tm, TOPIC_STORE, "S", 7);
    drain();
    result += expect("6. the record is not given", got, "S@6");
    result += expect("6. the callback is told once", lost, TOPIC_STORE "/S");
    result += expect("6. the metadata is given", metadatas == 2? "2": "not 2", "2");
    result += expect_keys(tf, "6. the keys of the replica", "false [3]");
    result += test_json(NULL);

    /*-------------------------------------*
     *  7. The key comes
     *-------------------------------------*/
    set_expected_results("7. the key comes to the file of the replica",
        json_pack("[{s:s}]", "msg", MSG_READ_AGAIN), NULL, NULL, 1
    );
    got[0] = 0;
    result += copy_file_of_keys(file_ahead, file_keys);
    result += append(tm, TOPIC_STORE, "S", 8);
    drain();
    result += expect("7. the next record", got, "S@8");
    result += expect("7. no other record lost", lost, TOPIC_STORE "/S");
    result += expect_keys(tf, "7. the keys of the replica", "true none");
    result += test_json(NULL);

    /*-------------------------------------*
     *  8. A replica with no feed
     *-------------------------------------*/
    set_expected_results("8. a new key, in a replica with no feed",
        json_pack("[{s:s}]", "msg", MSG_READ_AGAIN), NULL, NULL, 1
    );
    json_t *tn = startup(FALSE);
    result += keys_made(tranger2_keys_file_rotate(0, file_ahead));
    result += tranger2_set_keys_from_file(tm, file_ahead);
    result += append(tm, TOPIC_STORE, "N", 9);
    result += copy_file_of_keys(file_ahead, file_keys);
    if(!tn || !tranger2_open_topic(tn, TOPIC_STORE, TRUE)) {
        printf("%sERROR%s --> cannot open the replica with no feed\n", On_Red BWhite, Color_Off);
        result += -1;
    } else {
        result += expect_records(tn, "8. the record with the new key", "N", "9");
        result += expect_keys(tn, "8. the keys of the replica", "true none");
    }
    if(tn) {
        tranger2_shutdown(tn);
    }
    result += test_json(NULL);

    /*-------------------------------------*
     *  Shutdown
     *-------------------------------------*/
    set_expected_results("shutdown", NULL, NULL, NULL, 1);
    tranger2_close_rt_disk(tf, rt_store);
    tranger2_close_rt_disk(tf, rt_group);
    tranger2_close_rt_disk(tf, rt_metadata);
    tranger2_shutdown(tf);
    tranger2_shutdown(tm);
    drain();
    result += test_json(NULL);
    rmrdir(path_database);
    rmrdir(path_keys);

    result += test_clear_store();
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
    }
    return test_exit_code(result);
}
