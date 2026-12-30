/****************************************************************************
 *          random_store.h
 *
 *          A store with everything, and random writes in it: appends, late
 *          records, new keys, keys and topics deleted and made again, purges,
 *          compressions, wipes, backups, flags, json files, files of a treedb,
 *          and a file that the yuno writes by itself. For the tests that make
 *          a second store out of it (test_store_copy, test_store_journal):
 *          each one includes it, with its own data.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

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

#define KEY_1       "1111111111111111111111111111111111111111111111111111111111111111"
#define DAY1        946684800   // 2000-01-01
#define ONE_DAY     86400
#define N_DAYS      6
#define N_KEYS      120

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE char path_test[PATH_MAX];       // ~/tests_yuneta/<the one of the test>
PRIVATE char path_store[PATH_MAX];

PRIVATE const char *topics[] = {"tracks", "alarms", "volatile"};
enum { TRACKS = 0, ALARMS, VOLATILE };
PRIVATE uint32_t seed = 1;
PRIVATE int imported = 0;
PRIVATE int flagged = 0;
PRIVATE BOOL has_volatile = FALSE;

/*
 *  The keys that there are, and the first day that takes a record in each
 *  one (a purge took the ones before)
 */
#define N_TOPICS ARRAY_SIZE(topics)
PRIVATE BOOL has_key[N_TOPICS][N_KEYS];
PRIVATE int first_day[N_TOPICS][N_KEYS];

PRIVATE yev_loop_h yev_loop = 0;    // of the stores that are open from now

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int fail(const char *what, const char *why)
{
    printf("%sERROR%s --> %s: %s\n", On_Red BWhite, Color_Off, what, why);
    return -1;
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

/***************************************************************************
 *  A command in the directory of the test. Return its exit code
 ***************************************************************************/
PRIVATE int in_root(const char *command)
{
    char cmd[PATH_MAX + 1024];
    snprintf(cmd, sizeof(cmd), "cd '%s' && { %s; }", path_test, command);
    fflush(stdout);
    int status = system(cmd);
    return WIFEXITED(status)? WEXITSTATUS(status): -1;
}

/***************************************************************************
 *  A number from 0 to n-1, the same ones for a seed in every machine
 ***************************************************************************/
PRIVATE int pick(int n)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return (int)(seed % (uint32_t)n);
}

PRIVATE json_t *open_store(const char *path, const char *database, BOOL master, BOOL encrypted)
{
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path,
        "database", database,
        "master", master,
        "on_critical_error", 0,
        "filename_mask", "%Y-%m-%d"
    ), yev_loop);
    if(tranger && encrypted) {
        tranger2_set_keys(tranger, json_pack("{s:{s:s}}", "keys", "1", KEY_1));
    }
    return tranger;
}

PRIVATE json_t *create_topic(json_t *tranger, const char *topic_name)
{
    return tranger2_create_topic(
        tranger, topic_name, "id", "tm", NULL, sf_string_key, NULL, NULL
    );
}

PRIVATE int append(json_t *tranger, const char *topic_name, const char *key, uint64_t t)
{
    static char text[1200];
    memset(text, 'a' + pick(20), sizeof(text) - 1);
    text[100 + pick(1000)] = 0;
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, topic_name, t, 0, &md,
        json_pack("{s:s, s:I, s:s}", "id", key, "tm", (json_int_t)t, "text", text)
    );
}

/***************************************************************************
 *  The name of the key `n`. Two of them end as a file that is not whole yet
 ***************************************************************************/
PRIVATE void key_name(char *key, size_t size, int n)
{
    snprintf(key, size, "K%03d%s", n, n == 5? ".tmp": n == 6? ".new": "");
}

/***************************************************************************
 *  A record of the key `n`, in one of the days that it takes
 ***************************************************************************/
PRIVATE void append_to(json_t *tranger, int topic, int n, int day)
{
    char key[32];
    key_name(key, sizeof(key), n);
    day = MAX(day, first_day[topic][n]);
    append(tranger, topics[topic], key, DAY1 + (uint64_t)day*ONE_DAY + (uint64_t)pick(1000));
    has_key[topic][n] = TRUE;
}

PRIVATE void forget_keys(int topic)
{
    memset(has_key[topic], 0, sizeof(has_key[topic]));
    memset(first_day[topic], 0, sizeof(first_day[topic]));
}

PRIVATE void purge_key(json_t *tranger, int topic, int n, int days)
{
    char key[32];
    key_name(key, sizeof(key), n);
    if(has_key[topic][n] && days > first_day[topic][n]) {
        tranger2_delete_key_files(tranger, topics[topic], key, DAY1 + (uint64_t)days*ONE_DAY);
        first_day[topic][n] = days;
    }
}

/***************************************************************************
 *  A store with everything: old files, compressed ones, a purge, a backup.
 *  Not compressed: the first file compressed later writes the mark that an
 *  old SDK does not open the store.
 ***************************************************************************/
PRIVATE json_t *fill_random_store(BOOL encrypted, BOOL compressed)
{
    in_root("rm -rf store incoming; mkdir -p incoming/photos");
    imported = 0;
    flagged = 0;
    has_volatile = TRUE;
    json_t *tranger = open_store(path_test, "store", TRUE, encrypted);
    if(!tranger) {
        return NULL;
    }
    for(int topic = 0; topic < (int)N_TOPICS; topic++) {
        create_topic(tranger, topics[topic]);
        forget_keys(topic);
        for(int n = 0; n < N_KEYS; n += 2) {
            append_to(tranger, topic, n, pick(N_DAYS));
        }
    }
    for(int n = 0; n < 5; n++) {
        for(int i = 0; i < 40; i++) {
            append_to(tranger, TRACKS, n, i/10);
        }
    }
    tranger2_sync(tranger);
    in_root("find store -name '2000-*' -exec touch -d '2001-01-01' {} +");
    if(compressed) {
        json_t *jn_zip = tranger2_compress_key_files(tranger, "tracks", "K001", DAY1 + 2*ONE_DAY);
        JSON_DECREF(jn_zip)
    }
    purge_key(tranger, TRACKS, 2, 1);
    if(!tranger2_backup_topic(tranger, "alarms", 0, 0, TRUE, 0)) {
        return NULL;
    }
    forget_keys(ALARMS);
    treedb_open_db(tranger, "treedb_files", legalstring2json(schema_files, TRUE), "persistent");
    return tranger;
}

PRIVATE void close_store(json_t *tranger)
{
    treedb_close_db(tranger, "treedb_files");
    tranger2_shutdown(tranger);
}

/***************************************************************************
 *  A file of the treedb
 ***************************************************************************/
PRIVATE void import_file(json_t *tranger)
{
    char incoming[PATH_MAX];
    char path[PATH_MAX];
    char name[64];
    char pdf[128];
    snprintf(name, sizeof(name), "%d.pdf", ++imported);
    build_path(incoming, sizeof(incoming), path_test, "incoming", NULL);
    build_path(path, sizeof(path), incoming, "photos", name, NULL);
    int fd = open(path, O_CREAT|O_TRUNC|O_WRONLY, 0660);
    snprintf(pdf, sizeof(pdf), "%%PDF-1.4 the file %d of a treedb, %u", imported, seed);
    if(fd < 0 || write(fd, pdf, strlen(pdf)) < 0) {
        fail("the file to import", "cannot write it");
    }
    close(fd);
    json_t *jn_done = treedb_import_files(tranger, "treedb_files", incoming, "photos", FALSE, "tester");
    JSON_DECREF(jn_done)
    unlink(path);
}

/***************************************************************************
 *  The files of the key were written long ago: they can be compressed.
 *
 *  Each file gets a time of its own, one time. Two contents of a file that
 *  have the same size and the same time are the same file for a copy and for
 *  the base of a replica. No store makes two of them, but this function did,
 *  when every file got the same time: a file that went on after a compressed
 *  one, and that file expanded.
 ***************************************************************************/
PRIVATE void age_key(const char *key)
{
    static long aged = 0;
    static const char *extensions[] = {"json", "zjson", "md2"};
    struct timespec times[2] = {{.tv_sec = DAY1 + 365*ONE_DAY}, {.tv_sec = DAY1 + 365*ONE_DAY}};
    for(int day = 0; day < N_DAYS; day++) {
        for(size_t i = 0; i < ARRAY_SIZE(extensions); i++) {
            char name[64];
            char path[PATH_MAX];
            snprintf(name, sizeof(name), "2000-01-%02d.%s", day + 1, extensions[i]);
            build_path(path, sizeof(path), path_store, "tracks", "keys", key, name, NULL);
            struct stat st;
            if(stat(path, &st) < 0 || st.st_mtim.tv_sec == times[1].tv_sec) {
                continue;   // not every day has a file, and this one is old already
            }
            times[0].tv_nsec = times[1].tv_nsec = ++aged;
            utimensat(AT_FDCWD, path, times, 0);
        }
    }
}

/***************************************************************************
 *  One of the things that a yuno does to its store. With `t1_done` the ones
 *  that write in a row that exists are out: a copy shows them, by contract.
 ***************************************************************************/
PRIVATE void random_write(json_t *tranger, BOOL t1_done)
{
    char key[32];
    int topic = pick(2);
    int n = pick(N_KEYS);
    key_name(key, sizeof(key), n);

    int op = pick(100);
    if(op < 40) {
        append_to(tranger, topic, n, pick(N_DAYS));
    } else if(op < 50) {
        for(int i = pick(40); i > 0; i--) {
            append_to(tranger, topic, pick(N_KEYS), pick(N_DAYS));
        }
    } else if(op < 58) {
        if(has_key[topic][n]) {
            tranger2_delete_key(tranger, topics[topic], key);
            has_key[topic][n] = FALSE;
            first_day[topic][n] = 0;
        }
        if(pick(2)) {
            append_to(tranger, topic, n, pick(N_DAYS));
        }
    } else if(op < 66) {
        for(int i = 0; i < 10; i++) {
            purge_key(tranger, topic, pick(N_KEYS), 1 + pick(3));
        }
    } else if(op < 71) {
        n = pick(5);
        key_name(key, sizeof(key), n);
        int day = pick(N_DAYS);
        for(int i = 0; i < 10; i++) {
            append_to(tranger, TRACKS, n, day);
        }
        age_key(key);
        json_t *jn_report = pick(3)?
            tranger2_compress_key_files(tranger, "tracks", key, DAY1 + N_DAYS*ONE_DAY):
            tranger2_expand_key_files(tranger, "tracks", key, DAY1 + N_DAYS*ONE_DAY);
        JSON_DECREF(jn_report)
    } else if(op < 75) {
        if(has_volatile) {
            tranger2_delete_topic(tranger, "volatile");
            forget_keys(VOLATILE);
        }
        has_volatile = pick(4)? TRUE: FALSE;
        if(has_volatile) {
            create_topic(tranger, "volatile");
            for(int i = 0; i < 10; i++) {
                append_to(tranger, VOLATILE, pick(N_KEYS), 0);
            }
        }
    } else if(op < 78) {
        tranger2_backup_topic(tranger, "alarms", 0, 0, TRUE, 0);
        forget_keys(ALARMS);
    } else if(op < 81) {
        tranger2_write_topic_var(tranger, topics[topic], json_pack("{s:i}", "x", pick(1000)));
    } else if(op < 85) {
        import_file(tranger);
    } else if(op < 86) {
        char path[PATH_MAX];
        build_path(path, sizeof(path), path_store, "saved_schemas/own.json", NULL);
        snprintf(key, sizeof(key), "%d", pick(1000000));
        char command[200];
        snprintf(command, sizeof(command), "mkdir -p store/saved_schemas; "
            "echo %s > store/saved_schemas/own.json.new; "
            "mv store/saved_schemas/own.json.new store/saved_schemas/own.json", key);
        in_root(command);       // a file that the yuno writes by itself, as C_TREEDB does
        tranger2_file_replaced(path);
    } else if(op < 88) {
        json_t *jn_gone = treedb_gc_files(tranger, "treedb_files", FALSE);
        JSON_DECREF(jn_gone)
    } else if(!t1_done) {
        snprintf(key, sizeof(key), "F%d", ++flagged);
        append(tranger, "tracks", key, DAY1);
        if(pick(2)) {
            tranger2_set_user_flag(tranger, "tracks", key, DAY1, 1, 1, TRUE);
        } else {
            tranger2_delete_instance(tranger, "tracks", key, DAY1, 1, TRUE);
        }
    }
}
