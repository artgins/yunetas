/****************************************************************************
 *          test_start_sync.c
 *
 *  tranger2_start_sync(): the files that the store touched go to the disk
 *  without blocking, and the callback tells when they are there.
 *
 *      1. The first call is a syncfs() and answers 0. After an append it is
 *         on (1), a second call starts nothing (1), and the callback comes
 *         once, with the generation of the append. Then all is on the disk
 *         (0).
 *      2. Every file and directory of the store that changed is synced: the
 *         test does each thing that writes (a new topic, a new key, a late
 *         record and its marker, a flag of a row, an instance deleted, the
 *         json files, a backup, a delete of a key and of a topic, a purge,
 *         a file of a treedb), and compares what changed in the disk with
 *         the files whose fsync was asked. The feeds in disks/ are out.
 *      3. 100 keys, more than the run has in the kernel at once: all synced.
 *      4. What is written while a run is on is of the next one.
 *      5. A backup while a run is on: the files of the topic moved, and
 *         they are synced where they are.
 *      6. An fsync that fails: an ERROR, -1 in the callback, and the next
 *         call tries that file again.
 *      7. The callback starts another run, and shuts the tranger down.
 *      8. tranger2_sync() and tranger2_stop() end a run: no callback.
 *      9. A replica, a stopped master and a tranger with no loop.
 *
 *  The test sees each fsync in its own __wrap_yev_start_event() (--wrap).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <tr_treedb.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

/*
 *  A treedb with a column of files
 */
PRIVATE char schema_files[]= "\
{                                                                   \n\
    'id': 'treedb_files',                                           \n\
    'schema_version': 1,                                            \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'topic_name': 'items',                                  \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent','required']               \n\
                },                                                  \n\
                'image': {                                          \n\
                    'header': 'Image',                              \n\
                    'type': 'string',                               \n\
                    'flag': ['fkey','file','writable']              \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

#define APP         "test_start_sync"
#define DATABASE    "tr_start_sync"
#define TOPIC_NAME  "topic_sync"
#define DAY1        946684800   // 2000-01-01
#define ONE_DAY     86400
#define MANY_KEYS   100

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];

PRIVATE json_t *asked = NULL;       // {path: "file" | "directory"}: each fsync asked
PRIVATE const char *failing = NULL; // the fsync of the paths that end in it fails
PRIVATE int not_a_file[2];          // a pipe: its fsync() answers EINVAL

PRIVATE int callbacks = 0;
PRIVATE int cb_result = 99;
PRIVATE uint64_t cb_gen = 0;

typedef enum {
    ON_SYNCED_NOTHING = 0,
    ON_SYNCED_APPEND_AND_SYNC,
    ON_SYNCED_SHUTDOWN
} on_synced_t;
PRIVATE on_synced_t on_synced = ON_SYNCED_NOTHING;

/***************************************************************
 *              Prototypes
 ***************************************************************/
int __real_yev_start_event(yev_event_h yev_event);
int __wrap_yev_start_event(yev_event_h yev_event);

/***************************************************************************
 *  Every fsync that the store asks passes here
 ***************************************************************************/
int __wrap_yev_start_event(yev_event_h yev_event)
{
    if(yev_get_type(yev_event) == YEV_FSYNC_TYPE) {
        char link_path[64];
        char path[PATH_MAX];
        struct stat st;
        int fd = yev_get_fd(yev_event);
        snprintf(link_path, sizeof(link_path), "/proc/self/fd/%d", fd);
        ssize_t ln = readlink(link_path, path, sizeof(path) - 1);
        path[ln > 0? ln : 0] = 0;
        BOOL is_dir = (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode))? TRUE : FALSE;
        BOOL datasync = (yev_get_flag(yev_event) & YEV_FLAG_DATASYNC)? TRUE : FALSE;
        json_object_set_new(asked, path, json_string(
            is_dir == datasync? "BAD FLAG" : is_dir? "directory" : "file"
        ));
        size_t len = strlen(path);
        if(failing && len > strlen(failing) && strcmp(path + len - strlen(failing), failing) == 0) {
            yev_set_fd(yev_event, not_a_file[0]);
        }
    }
    return __real_yev_start_event(yev_event);
}

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE json_t *startup(BOOL master, yev_loop_h loop)
{
    return tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), loop);
}

PRIVATE json_t *create_topic(json_t *tranger, const char *topic_name)
{
    return tranger2_create_topic(
        tranger, topic_name, "id", "tm", NULL, sf_string_key, NULL, NULL
    );
}

PRIVATE int append(json_t *tranger, const char *topic_name, const char *key, uint64_t t)
{
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, topic_name, t, 0, &md,
        json_pack("{s:s, s:I, s:i}", "id", key, "tm", (json_int_t)t, "v", 1)
    );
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

PRIVATE void synced(json_t *tranger, uint64_t gen, int result, void *user_data)
{
    callbacks++;
    cb_result = result;
    cb_gen = gen;
    if(user_data != (void *)&callbacks) {
        printf("%sERROR%s --> the callback has other user data\n", On_Red BWhite, Color_Off);
        cb_result = 98;
    }
    on_synced_t todo = on_synced;
    on_synced = ON_SYNCED_NOTHING;
    if(todo == ON_SYNCED_APPEND_AND_SYNC) {
        append(tranger, TOPIC_NAME, "FROM_CALLBACK", DAY1);
        if(tranger2_start_sync(tranger, synced, user_data) != 1) {
            cb_result = 97;
        }
    } else if(todo == ON_SYNCED_SHUTDOWN) {
        tranger2_shutdown(tranger);
    }
}

PRIVATE int start_sync(json_t *tranger)
{
    return tranger2_start_sync(tranger, synced, &callbacks);
}

/***************************************************************************
 *  Run the loop until `n` callbacks came, two seconds at most
 ***************************************************************************/
PRIVATE void wait_callbacks(int n)
{
    uint64_t timeout = start_msectimer(2000);
    while(callbacks < n && !test_msectimer(timeout)) {
        yev_loop_run_once(yev_loop);
    }
    yev_loop_run_once(yev_loop);
}

PRIVATE void reset_asked(void)
{
    json_object_clear(asked);
    callbacks = 0;
    cb_result = 99;
    cb_gen = 0;
}

/***************************************************************************
 *  Each file and directory under `directory` changed since `since` must be
 *  one of the asked, and one that its owner can open. Return how many are
 *  not.
 ***************************************************************************/
PRIVATE int changed_and_not_synced(const char *directory, const struct timespec *since, int *changed)
{
    int missing = 0;
    DIR *dir = opendir(directory);
    if(!dir) {
        printf("%sERROR%s --> cannot open %s\n", On_Red BWhite, Color_Off, directory);
        return 1;
    }
    struct dirent *entry;
    while((entry = readdir(dir)) != NULL) {
        char path[PATH_MAX];
        struct stat st;
        if(strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if(strcmp(entry->d_name, ".") == 0) {
            snprintf(path, sizeof(path), "%s", directory);
        } else {
            build_path(path, sizeof(path), directory, entry->d_name, NULL);
        }
        if(lstat(path, &st) < 0) {
            continue;
        }
        if(S_ISDIR(st.st_mode) && strcmp(entry->d_name, ".") != 0) {
            if(strcmp(entry->d_name, "disks") != 0) {
                missing += changed_and_not_synced(path, since, changed);
            }
            continue;
        }
        if(st.st_ctim.tv_sec < since->tv_sec || (st.st_ctim.tv_sec == since->tv_sec &&
                st.st_ctim.tv_nsec < since->tv_nsec)) {
            continue;
        }
        (*changed)++;
        if(!(st.st_mode & S_IRUSR)) {   // root opens it all the same, a yuno does not
            printf("%sERROR%s --> its owner cannot open it to sync it (mode %o): %s\n",
                On_Red BWhite, Color_Off, (unsigned)(st.st_mode & 07777), path);
            missing++;
        }
        const char *how = json_string_value(json_object_get(asked, path));
        if(!how || strcmp(how, S_ISDIR(st.st_mode)? "directory" : "file") != 0) {
            printf("%sERROR%s --> changed and not synced (%s): %s\n",
                On_Red BWhite, Color_Off, how? how : "not asked", path);
            missing++;
        }
    }
    closedir(dir);
    return missing;
}

PRIVATE void now_and_a_bit(struct timespec *since)
{
    usleep(20*1000);    // the times of a file have the resolution of a tick
    clock_gettime(CLOCK_REALTIME, since);
    usleep(20*1000);
}

/***************************************************************************
 *  Case 2
 ***************************************************************************/
PRIVATE int every_write_is_synced(json_t *tranger)
{
    int result = 0;
    char path[PATH_MAX];

    /*
     *  What the writes below need, on the disk before them
     */
    create_topic(tranger, "topic_to_backup");
    append(tranger, "topic_to_backup", "B", DAY1);
    create_topic(tranger, "topic_to_delete");
    append(tranger, "topic_to_delete", "D", DAY1);
    append(tranger, TOPIC_NAME, "KEY_TO_DELETE", DAY1);
    for(int day = 0; day < 4; day++) {
        append(tranger, TOPIC_NAME, "KEY_TO_PURGE", DAY1 + day*ONE_DAY);
    }
    append(tranger, TOPIC_NAME, "LATE", DAY1 + 100);
    append(tranger, TOPIC_NAME, "FLAG", DAY1);
    append(tranger, TOPIC_NAME, "INSTANCE", DAY1);
    tranger2_sync(tranger);

    struct timespec since;
    now_and_a_bit(&since);
    reset_asked();

    create_topic(tranger, "topic_new");
    append(tranger, "topic_new", "N", DAY1);
    append(tranger, TOPIC_NAME, "A", DAY1 + 10*ONE_DAY);
    append(tranger, TOPIC_NAME, "LATE", DAY1);
    tranger2_set_user_flag(tranger, TOPIC_NAME, "FLAG", DAY1, 1, 1, TRUE);
    tranger2_delete_instance(tranger, TOPIC_NAME, "INSTANCE", DAY1, 1, TRUE);
    tranger2_write_topic_var(tranger, TOPIC_NAME, json_pack("{s:i}", "x", 1));
    tranger2_write_topic_cols(tranger, "topic_new",
        json_pack("{s:{s:s, s:s, s:s, s:[s]}}",
            "id", "id", "id", "header", "Id", "type", "string", "flag", "persistent"
        )
    );
    append(tranger, "topic_to_backup", "B2", DAY1);     // and the topic moves with it
    if(!tranger2_backup_topic(tranger, "topic_to_backup", 0, 0, TRUE, 0)) {
        result += expect_int("2. the backup", -1, 0);
    }
    append(tranger, "topic_to_backup", "B", DAY1);
    result += expect_int("2. the delete of a key",
        tranger2_delete_key(tranger, TOPIC_NAME, "KEY_TO_DELETE"), 0);
    result += expect_int("2. the delete of a topic",
        tranger2_delete_topic(tranger, "topic_to_delete"), 0);
    result += expect_int("2. the purge",
        tranger2_delete_key_files(tranger, TOPIC_NAME, "KEY_TO_PURGE", DAY1 + 2*ONE_DAY), 2);

    build_path(path, sizeof(path), path_root, "sync_incoming", "photos", NULL);
    mkrdir(path, 02770);
    build_path(path, sizeof(path), path_root, "sync_incoming", "photos", "one.pdf", NULL);
    int fd = open(path, O_CREAT|O_TRUNC|O_WRONLY, 0660);
    const char pdf[] = "%PDF-1.4 a file of a treedb";
    if(fd < 0 || write(fd, pdf, strlen(pdf)) < 0) {
        result += expect_int("2. the file to import", errno, 0);
    }
    close(fd);
    build_path(path, sizeof(path), path_root, "sync_incoming", NULL);
    helper_quote2doublequote(schema_files);
    treedb_open_db(tranger, "treedb_files", legalstring2json(schema_files, TRUE), "persistent");
    json_t *imported = treedb_import_files(tranger, "treedb_files", path, "photos", FALSE, "tester");
    result += expect_int("2. the file of a treedb",
        (long)json_integer_value(json_object_get(imported, "imported")), 1);
    JSON_DECREF(imported)

    result += expect_int("2. it is on", start_sync(tranger), 1);
    wait_callbacks(1);
    result += expect_int("2. the callback", callbacks, 1);
    result += expect_int("2. its result", cb_result, 0);

    int changed = 0;
    result += expect_int("2. changed and not synced",
        changed_and_not_synced(path_database, &since, &changed), 0);
    if(changed < 40) {
        printf("%sERROR%s --> 2. only %d changed: the test sees nothing\n",
            On_Red BWhite, Color_Off, changed);
        result += -1;
    }

    treedb_close_db(tranger, "treedb_files");
    build_path(path, sizeof(path), path_root, "sync_incoming", NULL);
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
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    set_expected_results("setup", NULL, NULL, NULL, 0);
    json_t *tranger = startup(TRUE, yev_loop);
    if(!tranger || !create_topic(tranger, TOPIC_NAME)) {
        printf("%sERROR%s --> cannot create the store\n", On_Red BWhite, Color_Off);
        return -1;
    }
    discard_expected_results();

    /*----------------------------------*/
    set_expected_results("1. an append, on the disk", NULL, NULL, NULL, 1);
    result += expect_int("1. the first call", start_sync(tranger), 0);
    result += expect_int("1. nothing written", start_sync(tranger), 0);
    append(tranger, TOPIC_NAME, "A", DAY1);
    uint64_t gen = tranger2_write_gen();
    result += expect_int("1. it is on", start_sync(tranger), 1);
    result += expect_int("1. it is on already", start_sync(tranger), 1);
    result += expect_int("1. no callback inside the call", callbacks, 0);
    wait_callbacks(1);
    result += expect_int("1. one callback", callbacks, 1);
    result += expect_int("1. its result", cb_result, 0);
    result += expect_int("1. its generation", (long)cb_gen, (long)gen);
    result += expect_int("1. all is on the disk", start_sync(tranger), 0);
    result += expect_int("1. for the other call too", tranger2_sync(tranger), 1);
    result += expect_int("1. and it knows", tranger2_sync(tranger), 0);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("2. every write is synced", NULL, NULL, NULL, 0);
    result += every_write_is_synced(tranger);
    discard_expected_results();     // the INFOs of the topics and the treedb

    /*----------------------------------*/
    set_expected_results("3. many keys", NULL, NULL, NULL, 1);
    struct timespec since;
    now_and_a_bit(&since);
    reset_asked();
    for(int i = 0; i < MANY_KEYS; i++) {
        char key[32];
        snprintf(key, sizeof(key), "MANY_%d", i);
        append(tranger, TOPIC_NAME, key, DAY1);
    }
    start_sync(tranger);
    wait_callbacks(1);
    result += expect_int("3. the callback", callbacks, 1);
    result += expect_int("3. its result", cb_result, 0);
    int changed = 0;
    result += expect_int("3. changed and not synced",
        changed_and_not_synced(path_database, &since, &changed), 0);
    result += expect_int("3. the files", changed, MANY_KEYS*3 + 1);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("4. written while a run is on", NULL, NULL, NULL, 1);
    reset_asked();
    append(tranger, TOPIC_NAME, "A", DAY1);
    gen = tranger2_write_gen();
    result += expect_int("4. it is on", start_sync(tranger), 1);
    append(tranger, TOPIC_NAME, "A", DAY1);
    wait_callbacks(1);
    result += expect_int("4. up to the first", (long)cb_gen, (long)gen);
    json_object_clear(asked);
    result += expect_int("4. the second", start_sync(tranger), 1);
    wait_callbacks(2);
    result += expect_int("4. up to the second", (long)cb_gen, (long)gen + 1);
    result += expect_int("4. its content and its row", (long)json_object_size(asked), 2);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("5. a backup while a run is on", NULL, NULL, NULL, 0);
    for(int i = 0; i < MANY_KEYS; i++) {
        char key[32];
        snprintf(key, sizeof(key), "MOVED_%d", i);
        append(tranger, "topic_new", key, DAY1);
    }
    reset_asked();
    result += expect_int("5. it is on", start_sync(tranger), 1);
    tranger2_backup_topic(tranger, "topic_new", 0, 0, TRUE, 0);
    wait_callbacks(1);
    result += expect_int("5. its result", cb_result, 0);
    int synced_keys = 0;
    for(int i = 0; i < MANY_KEYS; i++) {
        char key[32];
        char before[PATH_MAX];
        char after[PATH_MAX];
        snprintf(key, sizeof(key), "MOVED_%d", i);
        build_path(before, sizeof(before), path_database, "topic_new", "keys", key, "2000-01-01.md2", NULL);
        build_path(after, sizeof(after), path_database, "topic_new.bak", "keys", key, "2000-01-01.md2", NULL);
        if(json_object_get(asked, before) || json_object_get(asked, after)) {
            synced_keys++;
        }
    }
    result += expect_int("5. the keys of the topic moved", synced_keys, MANY_KEYS);
    discard_expected_results();     // the INFOs of the backup

    /*----------------------------------*/
    set_expected_results("6. a fsync that fails",
        json_pack("[{s:s}, {s:s}]",
            "msg", "Cannot sync a file of the store to its disk",
            "msg", "The store is not whole in its disk: files not synced"
        ),
        NULL, NULL, 1
    );
    start_sync(tranger);    // what the case before left
    wait_callbacks(2);
    reset_asked();
    append(tranger, TOPIC_NAME, "A", DAY1);
    failing = "A/2000-01-01.md2";
    result += expect_int("6. it is on", start_sync(tranger), 1);
    wait_callbacks(1);
    failing = NULL;
    result += expect_int("6. its result", cb_result, -1);
    json_object_clear(asked);
    result += expect_int("6. tried again", start_sync(tranger), 1);
    wait_callbacks(2);
    result += expect_int("6. its result now", cb_result, 0);
    build_path(path, sizeof(path), path_database, TOPIC_NAME, "keys", "A", "2000-01-01.md2", NULL);
    result += expect_int("6. only that file", (long)json_object_size(asked), 1);
    result += expect_int("6. that one", json_object_get(asked, path)? 1 : 0, 1);
    result += test_json(NULL);

    set_expected_results("6. written while a run that fails is on",
        json_pack("[{s:s}, {s:s}]",
            "msg", "Cannot sync a file of the store to its disk",
            "msg", "The store is not whole in its disk: files not synced"
        ),
        NULL, NULL, 1
    );
    reset_asked();
    append(tranger, TOPIC_NAME, "A", DAY1);
    failing = "A/2000-01-01.md2";
    result += expect_int("6. it is on again", start_sync(tranger), 1);
    failing = NULL;
    append(tranger, TOPIC_NAME, "A", DAY1);     // the fsync that fails can have it
    gen = tranger2_write_gen();
    wait_callbacks(1);
    result += expect_int("6. it failed", cb_result, -1);
    result += expect_int("6. up to the last append, not to the start", (long)cb_gen, (long)gen);
    start_sync(tranger);    // what is left
    wait_callbacks(2);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("7. another run from the callback", NULL, NULL, NULL, 1);
    reset_asked();
    append(tranger, TOPIC_NAME, "A", DAY1);
    on_synced = ON_SYNCED_APPEND_AND_SYNC;
    start_sync(tranger);
    wait_callbacks(2);
    result += expect_int("7. two callbacks", callbacks, 2);
    result += expect_int("7. the last result", cb_result, 0);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("8. a run ended by the other calls", NULL, NULL, NULL, 1);
    reset_asked();
    for(int i = 0; i < MANY_KEYS; i++) {
        char key[32];
        snprintf(key, sizeof(key), "MANY_%d", i);
        append(tranger, TOPIC_NAME, key, DAY1);
    }
    result += expect_int("8. it is on", start_sync(tranger), 1);
    result += expect_int("8. the sync that blocks", tranger2_sync(tranger), 1);
    result += expect_int("8. nothing left", start_sync(tranger), 0);
    append(tranger, TOPIC_NAME, "A", DAY1);
    result += expect_int("8. it is on again", start_sync(tranger), 1);
    tranger2_stop(tranger);
    wait_callbacks(1);
    result += expect_int("8. no callback", callbacks, 0);
    result += expect_int("9. a stopped master", start_sync(tranger), 0);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("7. a shutdown from the callback", NULL, NULL, NULL, 1);
    reset_asked();
    tranger = startup(TRUE, yev_loop);
    start_sync(tranger);
    tranger2_topic(tranger, TOPIC_NAME);
    for(int i = 0; i < MANY_KEYS; i++) {
        char key[32];
        snprintf(key, sizeof(key), "MANY_%d", i);
        append(tranger, TOPIC_NAME, key, DAY1);
    }
    on_synced = ON_SYNCED_SHUTDOWN;
    result += expect_int("7. it is on", start_sync(tranger), 1);
    wait_callbacks(1);
    result += expect_int("7. one callback, and it is down", callbacks, 1);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("9. a replica, and a tranger with no loop", NULL, NULL, NULL, 1);
    reset_asked();
    tranger = startup(TRUE, 0);
    tranger2_topic(tranger, TOPIC_NAME);
    json_t *replica = startup(FALSE, 0);
    append(tranger, TOPIC_NAME, "A", DAY1);
    result += expect_int("9. a replica", start_sync(replica), 0);
    result += expect_int("9. no loop", start_sync(tranger), 0);
    append(tranger, TOPIC_NAME, "A", DAY1);
    result += expect_int("9. no loop, again", start_sync(tranger), 0);
    result += expect_int("9. it was synced", tranger2_sync(tranger), 0);
    result += expect_int("9. no fsync asked", (long)json_object_size(asked), 0);
    tranger2_shutdown(replica);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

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

    asked = json_object();
    if(pipe(not_a_file) < 0) {
        printf("%sERROR%s --> no pipe\n", On_Red BWhite, Color_Off);
        return -1;
    }
    yev_loop_create(0, 2024, 10, NULL, &yev_loop);

    int result = do_test();

    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);
    close(not_a_file[0]);
    close(not_a_file[1]);
    JSON_DECREF(asked)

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
