/****************************************************************************
 *          test_store_copy.c
 *
 *  A coherent copy of a store that works, and its restore
 *  (tranger2_open_copy(), tranger2_restore_copy()).
 *
 *      1. A store that nobody writes: the files of the copy are the ones of
 *         the store, its restore is equal to the store and shares nothing
 *         with it, and it opens. The tree of the copy is refused as master.
 *      2. With RANDOM writes between each two units of the job: appends, late
 *         records, new keys, keys and topics deleted and made again, purges,
 *         compressions, wipes, backups, flags, json files, files of a treedb,
 *         and a file that the yuno writes by itself. The restore is, byte by
 *         byte, the store that there was at T1, with what came later out of
 *         it. Plain and encrypted, with the seeds of the list.
 *      3. The control of case 2: the same with what the store says of its
 *         removals dropped. The restore must NOT be the store.
 *      4. The copies too many go, and a copy deleted. No file is left.
 *      5. What is refused.
 *      6. The store closed in the middle: no copy, and the next job removes
 *         what was left.
 *      7. A copy that is not good is not restored: a file cut, a file that
 *         is missing or is a link, a list that is not its own, a path out of
 *         the tree.
 *      8. A file that the master cuts at its open, after the copy listed it.
 *      9. The program tr2restore.
 *     10. The disk does not confirm the copy (__wrap_syncfs()): there is no
 *         copy. It does not confirm its name: no older copy is removed.
 *     11. With an event loop, the loop writes the copy to the disk. The job
 *         closed meanwhile leaves no copy, and nothing in the loop.
 *     12. What the store does after a copy does not change it: a new schema
 *         of a treedb, and the cuts that the open of a topic makes in the
 *         files that a crash or a power cut left.
 *     13. A big topic renamed meanwhile is not the work of one slice. A name
 *         that readdir() gives twice (__wrap_readdir()). A directory with a
 *         name of digits, of somebody else, is not removed.
 *
 *  Each step of the job is ONE unit of work: the test makes the timer of the
 *  slice always over (__wrap_test_msectimer()).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <gobj.h>
#include <kwid.h>
#include <yev_loop.h>
#include <timeranger2.h>
#include <tr_treedb.h>
#include <helpers.h>
#include <testing.h>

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

#define APP         "test_store_copy"
#define DATABASE    "tr_store_copy"
#define KEY_1       "1111111111111111111111111111111111111111111111111111111111111111"
#define DAY1        946684800   // 2000-01-01
#define ONE_DAY     86400
#define N_DAYS      6
#define N_KEYS      120

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE char path_test[PATH_MAX];   // ~/tests_yuneta/store_copy
PRIVATE char path_store[PATH_MAX];
PRIVATE char path_copies[PATH_MAX];
PRIVATE char path_restored[PATH_MAX];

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

PRIVATE BOOL one_unit = FALSE;      // each step of the job does one unit
PRIVATE BOOL drop_removals = FALSE; // the control: the job is not told of them
PRIVATE int syncfs_to_fail = 0;     // the number of the syncfs() that fails, from now
PRIVATE const char *double_name = NULL;     // readdir() gives this name twice
PRIVATE yev_loop_h yev_loop = 0;    // of the stores that are open from now

/***************************************************************
 *              Prototypes
 ***************************************************************/
BOOL __real_test_msectimer(uint64_t value);
BOOL __wrap_test_msectimer(uint64_t value);
void __real_tr2_copy_note_replaced(const char *path);
void __wrap_tr2_copy_note_replaced(const char *path);
int __real_syncfs(int fd);
int __wrap_syncfs(int fd);
struct dirent *__real_readdir(DIR *dir);
struct dirent *__wrap_readdir(DIR *dir);

BOOL __wrap_test_msectimer(uint64_t value)
{
    return one_unit? TRUE: __real_test_msectimer(value);
}

void __wrap_tr2_copy_note_replaced(const char *path)
{
    if(!drop_removals) {
        __real_tr2_copy_note_replaced(path);
    }
}

int __wrap_syncfs(int fd)
{
    if(syncfs_to_fail > 0 && --syncfs_to_fail == 0) {
        errno = EIO;
        return -1;
    }
    return __real_syncfs(fd);
}

struct dirent *__wrap_readdir(DIR *dir)
{
    static struct dirent twice;
    static BOOL again = FALSE;
    if(again) {
        again = FALSE;
        return &twice;
    }
    struct dirent *entry = __real_readdir(dir);
    if(entry && double_name && strcmp(entry->d_name, double_name) == 0) {
        memcpy(&twice, entry, entry->d_reclen);
        again = TRUE;
    }
    return entry;
}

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
 *  A record of the key `n`, in one of the days that it takes
 ***************************************************************************/
PRIVATE void append_to(json_t *tranger, int topic, int n, int day)
{
    char key[32];
    snprintf(key, sizeof(key), "K%03d", n);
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
    snprintf(key, sizeof(key), "K%03d", n);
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
PRIVATE json_t *fill_store(BOOL encrypted, BOOL compressed)
{
    in_root("rm -rf store copies restored restored.new reference incoming; mkdir -p copies incoming/photos");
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
 *  The files of the key were written long ago: they can be compressed
 ***************************************************************************/
PRIVATE void age_key(const char *key)
{
    static const char *extensions[] = {"json", "zjson", "md2"};
    struct timespec times[2] = {{.tv_sec = DAY1 + 365*ONE_DAY}, {.tv_sec = DAY1 + 365*ONE_DAY}};
    for(int day = 0; day < N_DAYS; day++) {
        for(size_t i = 0; i < ARRAY_SIZE(extensions); i++) {
            char name[64];
            char path[PATH_MAX];
            snprintf(name, sizeof(name), "2000-01-%02d.%s", day + 1, extensions[i]);
            build_path(path, sizeof(path), path_store, "tracks", "keys", key, name, NULL);
            utimensat(AT_FDCWD, path, times, 0);    // not every day has a file
        }
    }
}

/***************************************************************************
 *  One of the things that a yuno does to its store. With `t1_done` the ones
 *  that write in a row that exists are out: the copy shows them, by contract.
 ***************************************************************************/
PRIVATE void random_write(json_t *tranger, BOOL t1_done)
{
    char key[32];
    int topic = pick(2);
    int n = pick(N_KEYS);
    snprintf(key, sizeof(key), "K%03d", n);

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
        snprintf(key, sizeof(key), "K%03d", n);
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

/***************************************************************************
 *  The store as it is now, with what a copy has not taken out
 ***************************************************************************/
PRIVATE void take_reference(void)
{
    in_root(
        "rm -rf reference; cp -a store reference; rm -rf reference/*/disks/* reference/*/.deleted_key.*;"
        "find reference -type f '(' -name '*.new' -o -name '*.tmp' ')' -delete"
    );
}

PRIVATE json_t *run_copy(json_t *tranger, int copies_kept, tranger2_copy_op_t op)
{
    tranger2_copy_t *job = tranger2_open_copy(tranger, path_copies, copies_kept, op);
    if(!job) {
        return NULL;
    }
    while(tranger2_copy_step(job, 5) > 0) {
    }
    json_t *jn_report = tranger2_copy_report(job);
    tranger2_close_copy(job);
    return jn_report;
}

PRIVATE void copy_path(json_t *jn_report, char *path, size_t size)
{
    build_path(path, size, path_copies, "store", kw_get_str(0, jn_report, "copy_id", "", 0), NULL);
}

PRIVATE int restore(json_t *jn_report)
{
    char path[PATH_MAX];
    copy_path(jn_report, path, sizeof(path));
    in_root("rm -rf restored restored.new");
    json_t *jn_manifest = tranger2_restore_copy(0, path, path_restored);
    int ret = jn_manifest? 0: -1;
    JSON_DECREF(jn_manifest)
    return ret;
}

/***************************************************************************
 *  Case 1
 ***************************************************************************/
PRIVATE int test_quiet_store(void)
{
    int result = 0;
    char path[PATH_MAX];
    set_expected_results("1. a store that nobody writes",
        json_pack("[{s:s}]",
            "msg", "Cannot startup TimeRanger as master in the copy of a store, its files are the ones of that store: restore the copy"
        ), NULL, NULL, 1
    );
    json_t *tranger = fill_store(FALSE, TRUE);
    take_reference();
    json_t *jn_report = run_copy(tranger, 1, TRANGER2_COPY);
    result += expect_int("1. finished", kw_get_bool(0, jn_report, "finished", 0, 0), TRUE);
    result += expect_int("1. failed", kw_get_bool(0, jn_report, "failed", 0, 0), FALSE);
    result += expect_int("1. rounds", (long)kw_get_int(0, jn_report, "rounds", 0, 0), 1);

    copy_path(jn_report, path, sizeof(path));
    json_t *jn_manifest = tranger2_restore_copy(0, path, NULL);
    result += expect_int("1. the copy is good", jn_manifest? 0: -1, 0);
    result += expect_int("1. its files", (long)kw_get_int(0, jn_manifest, "files", 0, 0),
        (long)kw_get_int(0, jn_report, "files", 0, 0));
    result += expect_int("1. its SDK", empty_string(kw_get_str(0, jn_manifest, "sdk", "", 0)), FALSE);
    result += expect_int("1. what can read it",
        strcmp(kw_get_str(0, jn_manifest, "min_read_version", "", 0), "7.36.0"), 0);  // it has a compressed file
    JSON_DECREF(jn_manifest)

    result += expect_int("1. the files of the copy are the ones of the store",
        in_root("cd copies/store/*/store && test \"$(find . -type f -links 1 | wc -l)\" = 0"), 0);
    result += expect_int("1. the restore", restore(jn_report), 0);
    result += expect_int("1. it is the store", in_root("diff -r reference restored"), 0);
    result += expect_int("1. it shares no file",
        in_root("test \"$(find restored -type f -links +1 | wc -l)\" = 0"), 0);

    json_t *in_copy = open_store(path, "store", TRUE, FALSE);
    result += expect_int("1. the tree of a copy, as master", in_copy? 1: 0, 0);
    in_copy = open_store(path, "store", FALSE, FALSE);
    result += expect_int("1. the tree of a copy, as replica", in_copy? 1: 0, 1);
    if(in_copy) {
        tranger2_shutdown(in_copy);
    }

    json_t *restored = open_store(path_test, "restored", TRUE, FALSE);
    json_t *topic = restored? tranger2_topic(restored, "tracks"): NULL;
    json_t *topic_live = tranger2_topic(tranger, "tracks");
    result += expect_int("1. the records of the restore",
        (long)tranger2_topic_size(restored, "tracks"), (long)tranger2_topic_size(tranger, "tracks"));
    result += expect_int("1. it has records", tranger2_topic_size(tranger, "tracks") > 100, TRUE);
    result += expect_int("1. it takes an append",
        topic && topic_live? append(restored, "tracks", "K001", DAY1): -1, 0);
    if(restored) {
        tranger2_shutdown(restored);
    }
    result += expect_int("1. and the store and the copy have not got it", in_root("diff -r reference/tracks/keys store/tracks/keys"), 0);
    JSON_DECREF(jn_report)
    close_store(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Cases 2 and 3. Return 0: the restore is the store of T1, 1: it is not,
 *  -1: there is no restore
 ***************************************************************************/
PRIVATE int copy_with_writes(uint32_t with_seed, int often, BOOL encrypted, BOOL show, int *prounds)
{
    uint64_t t0 = time_in_milliseconds_monotonic();
    seed = with_seed;
    json_t *tranger = fill_store(encrypted, with_seed != 7);
    if(!tranger) {
        return fail("the store", "cannot make it");
    }

    one_unit = TRUE;
    BOOL t1_done = FALSE;
    tranger2_copy_t *job = tranger2_open_copy(tranger, path_copies, 1, TRANGER2_COPY);
    if(!job) {
        return fail("the copy", "refused");
    }
    while(tranger2_copy_step(job, 1) > 0) {
        if(!t1_done) {
            json_t *jn_now = tranger2_copy_report(job);
            const char *step = kw_get_str(0, jn_now, "step", "", 0);
            if(strcmp(step, "list") == 0) {
                t1_done = TRUE;
                take_reference();
            }
            JSON_DECREF(jn_now)
        }
        if(pick(100) < often) {
            one_unit = FALSE;
            random_write(tranger, t1_done);
            one_unit = TRUE;
        }
    }
    one_unit = FALSE;
    for(int i = 0; i < 30; i++) {
        random_write(tranger, t1_done);
    }
    json_t *jn_report = tranger2_copy_report(job);
    tranger2_close_copy(job);
    *prounds = (int)kw_get_int(0, jn_report, "rounds", 0, 0);

    int ret = 0;
    if(!t1_done || kw_get_bool(0, jn_report, "failed", 0, 0) || restore(jn_report) < 0) {
        ret = -1;
    } else {
        ret = in_root(show? "diff -r reference restored": "diff -r reference restored >/dev/null")? 1: 0;
    }
    if(show) {
        char *report = json2uglystr(jn_report);
        printf("  %lu ms, seed %u, writes %d%%%s: %s\n",
            (unsigned long)(time_in_milliseconds_monotonic() - t0), with_seed, often,
            encrypted? ", encrypted": "", report);
        GBMEM_FREE(report)
    }
    JSON_DECREF(jn_report)
    close_store(tranger);
    return ret;
}

PRIVATE int test_with_writes(void)
{
    static const struct {
        uint32_t seed;
        int often;
        BOOL encrypted;
    } runs[] = {
        {1, 4, FALSE}, {7, 5, FALSE}, {8, 5, TRUE}, {9, 6, FALSE}, {2, 8, TRUE}
    };
    int result = 0;
    int min_rounds = 100;
    int max_rounds = 0;
    int rounds = 0;
    set_expected_results("2. a store that is written meanwhile", NULL, NULL, NULL, 1);
    for(size_t i = 0; i < ARRAY_SIZE(runs); i++) {
        int ret = copy_with_writes(runs[i].seed, runs[i].often, runs[i].encrypted, TRUE, &rounds);
        result += expect_int("2. the restore is the store of T1", ret, 0);
        min_rounds = MIN(min_rounds, rounds);
        max_rounds = MAX(max_rounds, rounds);
    }
    result += expect_int("2. a copy with few rounds", min_rounds < 5, TRUE);
    result += expect_int("2. a copy that needs them all", max_rounds, 10);
    result += test_json(NULL);

    set_expected_results("3. the control: the removals are not told", NULL, NULL, NULL, 1);
    drop_removals = TRUE;
    int ret = copy_with_writes(7, 5, FALSE, FALSE, &rounds);
    drop_removals = FALSE;
    result += expect_int("3. the restore is not the store", ret, 1);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Cases 4, 5 and 6
 ***************************************************************************/
PRIVATE int test_copies(void)
{
    int result = 0;
    char path[PATH_MAX];

    /*----------------------------------*/
    set_expected_results("4. the copies too many", NULL, NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, TRUE);
    char ids[4][32];
    for(int i = 0; i < 4; i++) {
        json_t *jn_report = run_copy(tranger, i < 3? 0: 2, TRANGER2_COPY);
        snprintf(ids[i], sizeof(ids[i]), "%s", kw_get_str(0, jn_report, "copy_id", "", 0));
        JSON_DECREF(jn_report)
        json_t *jn_copies = tranger2_list_copies(0, path_copies, "store");
        result += expect_int("4. the copies", (long)json_array_size(jn_copies), i < 3? i + 1: 2);
        result += expect_int("4. a new mark", in_root("test -f copies/.ready/store && "
            "! test copies/.ready/store -ef old_mark && ln -f copies/.ready/store old_mark"), 0);
        if(i == 3) {
            result += expect_int("4. the last but one", strcmp(ids[2],
                kw_get_str(0, json_array_get(jn_copies, 0), "copy_id", "", 0)), 0);
            result += expect_int("4. the last", strcmp(ids[3],
                kw_get_str(0, json_array_get(jn_copies, 1), "copy_id", "", 0)), 0);
        }
        JSON_DECREF(jn_copies)
    }
    result += expect_int("4. no file is left",
        in_root("test \"$(ls -A copies/store | wc -l)\" = 3"), 0);
    result += expect_int("4. a delete", tranger2_delete_copy(0, path_copies, "store", ids[2]), 0);
    json_t *jn_copies = tranger2_list_copies(0, path_copies, "store");
    result += expect_int("4. it is not in the list", (long)json_array_size(jn_copies), 1);
    JSON_DECREF(jn_copies)
    json_t *jn_clean = run_copy(tranger, 0, TRANGER2_COPY_CLEAN);
    result += expect_int("4. the clean ends", kw_get_bool(0, jn_clean, "finished", 0, 0), TRUE);
    result += expect_int("4. it makes no copy", kw_get_str(0, jn_clean, "copy_id", "x", 0)[0], 0);
    JSON_DECREF(jn_clean)
    result += expect_int("4. nor is its files",
        in_root("test \"$(ls -A copies/store | wc -l)\" = 2"), 0);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("5. what is refused",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Cannot copy the store, copy_directory is not an absolute path",
            "msg", "Cannot copy the store, copy_directory cannot be resolved: it must exist",
            "msg", "Cannot copy the store, copy_directory is inside its directory, or holds it",
            "msg", "Cannot copy the store, copy_directory is inside its directory, or holds it",
            "msg", "Cannot copy the store, only its master can",
            "msg", "Cannot copy the store, a copy of it is on",
            "msg", "Cannot copy the store, the copies of this directory are of another store: give each store its copy_directory",
            "msg", "Cannot delete a copy of a store, its id is not good"
        ), NULL, NULL, 1
    );
    result += expect_int("5. relative", tranger2_open_copy(tranger, "copies", 1, TRANGER2_COPY)? 1: 0, 0);
    build_path(path, sizeof(path), path_test, "nowhere", NULL);
    result += expect_int("5. it is not there", tranger2_open_copy(tranger, path, 1, TRANGER2_COPY)? 1: 0, 0);
    build_path(path, sizeof(path), path_store, "tracks", NULL);
    result += expect_int("5. inside", tranger2_open_copy(tranger, path, 1, TRANGER2_COPY)? 1: 0, 0);
    result += expect_int("5. it holds it", tranger2_open_copy(tranger, path_test, 1, TRANGER2_COPY)? 1: 0, 0);
    json_t *replica = open_store(path_test, "store", FALSE, FALSE);
    result += expect_int("5. a replica", tranger2_open_copy(replica, path_copies, 1, TRANGER2_COPY)? 1: 0, 0);
    tranger2_shutdown(replica);
    tranger2_copy_t *job = tranger2_open_copy(tranger, path_copies, 1, TRANGER2_COPY);
    result += expect_int("5. two at once", tranger2_open_copy(tranger, path_copies, 1, TRANGER2_COPY)? 1: 0, 0);
    tranger2_close_copy(job);
    in_root("mkdir -p other");
    build_path(path, sizeof(path), path_test, "other", NULL);
    json_t *other = open_store(path, "store", TRUE, FALSE);
    result += expect_int("5. another store", tranger2_open_copy(other, path_copies, 1, TRANGER2_COPY)? 1: 0, 0);
    tranger2_shutdown(other);
    in_root("rm -rf other");
    result += expect_int("5. a bad id", tranger2_delete_copy(0, path_copies, "store", "../store"), -1);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("6. the store closed in the middle",
        json_pack("[{s:s}]",
            "msg", "Cannot copy the store, it is closed, or its master is another one"
        ), NULL, NULL, 1
    );
    one_unit = TRUE;
    job = tranger2_open_copy(tranger, path_copies, 1, TRANGER2_COPY);
    for(int i = 0; i < 100; i++) {
        tranger2_copy_step(job, 1);
    }
    result += expect_int("6. it was on", in_root("ls -d copies/store/.new-* >/dev/null"), 0);
    one_unit = FALSE;
    close_store(tranger);
    while(tranger2_copy_step(job, 1) > 0) {
    }
    json_t *jn_report = tranger2_copy_report(job);
    result += expect_int("6. it failed", kw_get_bool(0, jn_report, "failed", 0, 0), TRUE);
    result += expect_int("6. it says why", kw_get_str(0, jn_report, "comment", "", 0)[0] != 0, TRUE);
    result += expect_int("6. no copy", kw_get_str(0, jn_report, "copy_id", "x", 0)[0], 0);
    JSON_DECREF(jn_report)
    tranger2_close_copy(job);
    result += expect_int("6. nothing is left, and the copy of before is there",
        in_root("test \"$(ls -A copies/store | wc -l)\" = 2"), 0);

    in_root("mkdir -p copies/store/.new-1/store/a; echo x > copies/store/.new-1/store/a/b");  // a yuno that died
    tranger = open_store(path_test, "store", TRUE, FALSE);
    jn_report = run_copy(tranger, 1, TRANGER2_COPY);
    result += expect_int("6. the next one is good", kw_get_bool(0, jn_report, "failed", 1, 0), FALSE);
    result += expect_int("6. and what was left is gone",
        in_root("test \"$(ls -A copies/store | wc -l)\" = 2"), 0);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("7. a copy that is not good",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", "Cannot restore the copy of a store, the directory exists: move it away",
            "msg", "Copy of a store not good, a file is shorter than its list says, or is not a file",
            "msg", "Copy of a store not good, a file of its list cannot be read",
            "msg", "Copy of a store not good, a file of its list cannot be read",
            "msg", "Copy of a store not good, a file of its list cannot be read",
            "msg", "Copy of a store not good, its list is not the one of its manifest",
            "msg", "Copy of a store not good, its list has a path that is not of a store",
            "msg", "Copy of a store not good, its list is damaged",
            "msg", "It is not a copy of a store, or it is not whole: no manifest"
        ), NULL, NULL, 1
    );
    result += expect_int("7. a good one", restore(jn_report), 0);
    copy_path(jn_report, path, sizeof(path));
    result += expect_int("7. over a directory",
        tranger2_restore_copy(0, path, path_restored)? 1: 0, 0);
    in_root("cd copies/store/*/ && cp files.jsonl ../../good");
    in_root("cd copies/store/*/store/tracks/keys/K001 && cp 2000-01-04.md2 ../../../../../../cut && "
        "truncate -s -1 ../../../../../../cut && mv 2000-01-04.md2 ../../../../../../whole && "
        "mv ../../../../../../cut 2000-01-04.md2");
    result += expect_int("7. a file cut", restore(jn_report), -1);
    in_root("cd copies/store/*/store/tracks/keys/K001 && rm 2000-01-04.md2");
    result += expect_int("7. a file that is missing", restore(jn_report), -1);
    in_root("ln -s \"$PWD/copies/whole\" \"$(echo copies/store/*/store/tracks/keys/K001)/2000-01-04.md2\"");
    result += expect_int("7. a link in the place of a file", restore(jn_report), -1);
    in_root("mv -f copies/whole \"$(echo copies/store/*/store/tracks/keys/K001)/2000-01-04.md2\"");
    in_root("cd copies/store/*/store/tracks/keys && mv K001 ../../../../../away && ln -s ../../../../../away K001");
    result += expect_int("7. a link in the place of a directory", restore(jn_report), -1);
    in_root("cd copies/store/*/store/tracks/keys && rm K001 && mv ../../../../../away K001");
    in_root("cd copies/store/*/ && grep -v K001 ../../good > files.jsonl");
    result += expect_int("7. another list", restore(jn_report), -1);
    in_root("cd copies/store/*/ && { echo '[\"tracks/../../../x\",1,1]'; cat ../../good; } > files.jsonl");
    result += expect_int("7. a path out of the tree", restore(jn_report), -1);
    in_root("cd copies/store/*/ && head -c -5 ../../good > files.jsonl");
    result += expect_int("7. a list cut", restore(jn_report), -1);
    in_root("cd copies/store/*/ && mv ../../good files.jsonl");
    result += expect_int("7. nothing is left of them", in_root("ls -d restored* >/dev/null 2>&1"), 2);
    result += expect_int("7. good again", restore(jn_report), 0);
    in_root("rm copies/store/*/manifest.json");
    result += expect_int("7. with no manifest", restore(jn_report), -1);
    result += test_json(NULL);

    JSON_DECREF(jn_report)
    tranger2_shutdown(tranger);
    return result;
}

/***************************************************************************
 *  Case 8
 ***************************************************************************/
PRIVATE int test_repair(void)
{
    int result = 0;
    set_expected_results("8. a file cut by the master at its open", json_pack("[{s:s}]",
        "msg", "md2 file of the key ends in a part of a row: an append that was never acknowledged was cut back"
    ), NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, TRUE);
    close_store(tranger);
    in_root("rm -rf copies/*; printf 12345 >> \"$(ls store/tracks/keys/K004/*.md2 | tail -1)\"");
    tranger = open_store(path_test, "store", TRUE, FALSE);

    one_unit = TRUE;
    BOOL cut = FALSE;
    BOOL t1_done = FALSE;
    tranger2_copy_t *job = tranger2_open_copy(tranger, path_copies, 1, TRANGER2_COPY);
    while(job && tranger2_copy_step(job, 1) > 0) {
        one_unit = FALSE;
        if(!cut && in_root("ls copies/store/.new-*/store/tracks/keys/K004/*.md2 >/dev/null 2>&1") == 0) {
            cut = TRUE;
            tranger2_topic(tranger, "tracks");
            result += expect_int("8. one more record", append(tranger, "alarms", "K000", DAY1), 0);
        }
        json_t *jn_now = tranger2_copy_report(job);
        if(!t1_done && strcmp(kw_get_str(0, jn_now, "step", "", 0), "list") == 0) {
            t1_done = TRUE;
            take_reference();
        }
        JSON_DECREF(jn_now)
        one_unit = TRUE;
    }
    one_unit = FALSE;
    json_t *jn_report = tranger2_copy_report(job);
    tranger2_close_copy(job);
    result += expect_int("8. it was cut", cut && t1_done, TRUE);
    result += expect_int("8. the restore", restore(jn_report), 0);
    result += expect_int("8. it is the store", in_root("diff -r reference restored"), 0);
    JSON_DECREF(jn_report)
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 9
 ***************************************************************************/
PRIVATE int test_program(void)
{
    int result = 0;
    set_expected_results("9. tr2restore", json_array(), NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, FALSE);
    in_root("rm -rf copies/*");
    json_t *jn_report = run_copy(tranger, 1, TRANGER2_COPY);
    JSON_DECREF(jn_report)
    close_store(tranger);
    take_reference();

    result += expect_int("9. --check", in_root(
        TR2RESTORE_BIN " --check copies/store/[0-9]* 2>said >manifest && grep -q 'a good copy' said && "
        "grep -q '\"copy_id\"' manifest && test ! -e restored"), 0);
    result += expect_int("9. nobody else can write in the copy", in_root(
        "test -s \"$(ls copies/store/[0-9]*/files.jsonl)\" && test -z \"$(find copies -type f -perm /002)\""), 0);
    result += expect_int("9. the restore", in_root(
        TR2RESTORE_BIN " copies/store/[0-9]* restored >/dev/null 2>&1 && diff -r reference restored"), 0);
    result += expect_int("9. the modes", in_root(
        "test \"$(cd store && find . -path '*/disks/*' -prune -o -name '*.lock' -prune -o -printf '%P %m\\n' | sort)\" = "
        "\"$(cd restored && find . -path '*/disks/*' -prune -o -name '*.lock' -prune -o -printf '%P %m\\n' | sort)\""), 0);
    result += expect_int("9. over a store that is there", in_root(
        TR2RESTORE_BIN " copies/store/[0-9]* restored >manifest 2>said"), 1);
    result += expect_int("9. it says it", in_root(
        "grep -q 'move it away' said && test ! -s manifest && diff -r reference restored"), 0);
    in_root("rm -rf restored; truncate -s -1 \"$(ls copies/store/*/store/tracks/keys/K001/*.md2 | head -1)\"");
    result += expect_int("9. a copy not good", in_root(
        TR2RESTORE_BIN " --check copies/store/[0-9]* >/dev/null 2>&1"), 1);
    result += expect_int("9. it writes nothing", in_root(
        TR2RESTORE_BIN " copies/store/[0-9]* restored >/dev/null 2>&1 || ls -d restored* >/dev/null 2>&1"), 2);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 10
 ***************************************************************************/
PRIVATE int test_disk_fails(void)
{
    int result = 0;
    set_expected_results("10. the disk does not confirm", json_pack("[{s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", "Cannot sync the copy of a store to its disk",
        "msg", "Cannot copy the store, the copy cannot be synced to its disk",
        "msg", "Cannot sync the copy of a store to its disk",
        "msg", "The copy of the store is whole, but its name cannot be synced to the disk: no older copy is removed"
    ), NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, FALSE);
    in_root("rm -rf copies/*");
    json_decref(run_copy(tranger, 1, TRANGER2_COPY));

    syncfs_to_fail = 1;
    json_t *jn_report = run_copy(tranger, 1, TRANGER2_COPY);
    result += expect_int("10. the files", kw_get_bool(0, jn_report, "failed", 0, 0), TRUE);
    result += expect_int("10. the copy of before stays", in_root("test $(ls -A copies/store | wc -l) = 2"), 0);
    JSON_DECREF(jn_report)

    syncfs_to_fail = 2;
    jn_report = run_copy(tranger, 1, TRANGER2_COPY);
    result += expect_int("10. the name", kw_get_bool(0, jn_report, "failed", 0, 0), FALSE);
    result += expect_int("10. the two copies stay", in_root("test $(ls -A copies/store | wc -l) = 3"), 0);
    result += expect_int("10. it is good", restore(jn_report), 0);
    JSON_DECREF(jn_report)

    json_decref(run_copy(tranger, 1, TRANGER2_COPY));
    result += expect_int("10. the next one removes both", in_root("test $(ls -A copies/store | wc -l) = 2"), 0);
    close_store(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 11
 ***************************************************************************/
PRIVATE int test_with_loop(void)
{
    int result = 0;
    set_expected_results("11. the loop writes the copy", NULL, NULL, NULL, 1);
    if(yev_loop_create(0, 2024, 10, 0, &yev_loop) < 0) {
        return fail("11. the loop", "not created");
    }
    json_t *tranger = fill_store(FALSE, FALSE);
    in_root("rm -rf copies/*");

    for(int close_it=1; close_it>=0; close_it--) {
        int waits = 0;
        int more = 1;
        syncfs_to_fail = 1;
        tranger2_copy_t *job = tranger2_open_copy(tranger, path_copies, 1, TRANGER2_COPY);
        while(job && more > 0 && !(close_it && waits > 0)) {
            more = tranger2_copy_step(job, 5);
            json_t *jn_now = tranger2_copy_report(job);
            if(strcmp(kw_get_str(0, jn_now, "step", "", 0), "sync") == 0) {
                waits++;
                result += expect_int("11. a step does not block", tranger2_copy_step(job, 5), 1);
                if(!close_it) {
                    yev_loop_run_once(yev_loop);
                }
            }
            JSON_DECREF(jn_now)
        }
        json_t *jn_report = tranger2_copy_report(job);
        tranger2_close_copy(job);
        result += expect_int("11. the loop had work", waits > 0, TRUE);
        result += expect_int("11. no syncfs()", syncfs_to_fail, 1);
        syncfs_to_fail = 0;     // the restore calls it
        if(close_it) {
            result += expect_int("11. no copy", in_root("ls -d copies/store/[0-9]* >/dev/null 2>&1"), 2);
            yev_loop_run_once(yev_loop);
        } else {
            result += expect_int("11. the copy", kw_get_bool(0, jn_report, "failed", 0, 0), FALSE);
            result += expect_int("11. the restore", restore(jn_report), 0);
            result += expect_int("11. nothing is left", in_root("test $(ls -A copies/store | wc -l) = 2"), 0);
        }
        JSON_DECREF(jn_report)
    }
    close_store(tranger);
    yev_loop_run_once(yev_loop);
    yev_loop_destroy(yev_loop);
    yev_loop = 0;
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 12
 ***************************************************************************/
PRIVATE int test_later_changes(void)
{
    int result = 0;

    /*----------------------------------*/
    set_expected_results("12. a new schema after the copy", NULL, NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, FALSE);
    in_root("rm -rf copies/*");
    json_t *jn_report = run_copy(tranger, 1, TRANGER2_COPY);
    take_reference();
    for(int version = 2; version <= 3; version++) {
        treedb_close_db(tranger, "treedb_files");
        json_t *jn_schema = legalstring2json(schema_files, TRUE);
        json_object_set_new(jn_schema, "schema_version", json_integer(version));
        if(version == 3) {
            json_t *jn_topic = json_array_get(json_object_get(jn_schema, "topics"), 0);
            json_object_del(json_object_get(jn_topic, "cols"), "image");
        }
        treedb_open_db(tranger, "treedb_files", jn_schema, "persistent");
        result += expect_int("12. the store has it", in_root(
            "cmp -s store/treedb_files.treedb_schema.json reference/treedb_files.treedb_schema.json"), 1);
        result += expect_int("12. the restore", restore(jn_report), 0);
        result += expect_int("12. it is the store of the copy", in_root("diff -r reference restored"), 0);
    }
    JSON_DECREF(jn_report)
    close_store(tranger);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("12. the cuts of the open after the copy", json_pack("[{s:s}, {s:s}]",
        "msg", "Records lost in a power cut, the content of the last rows of the md2 file never reached the disk: the rows were cut",
        "msg", "md2 file of the key ends in a part of a row: an append that was never acknowledged was cut back"
    ), NULL, NULL, 1);
    in_root("rm -rf copies/*; printf 12345 >> store/tracks/keys/K004/2000-01-04.md2");
    in_root("cd store/tracks/keys/K003 && truncate -s -20 2000-01-04.json && touch -d 2001-01-01 2000-01-04.json "
        "&& touch -d 2001-01-02 2000-01-04.md2");
    tranger = open_store(path_test, "store", TRUE, FALSE);
    jn_report = run_copy(tranger, 1, TRANGER2_COPY);
    take_reference();
    result += expect_int("12. two files of its own", in_root(
        "test $(find copies/store/*/store/tracks/keys -name '*.md2' -links 1 | wc -l) = 2"), 0);
    tranger2_open_topic(tranger, "tracks", TRUE);
    result += expect_int("12. the files were cut", in_root(
        "cmp -s store/tracks/keys/K004/2000-01-04.md2 reference/tracks/keys/K004/2000-01-04.md2 || "
        "cmp -s store/tracks/keys/K003/2000-01-04.md2 reference/tracks/keys/K003/2000-01-04.md2"), 1);
    result += expect_int("12. the restore", restore(jn_report), 0);
    result += expect_int("12. it is the store of the copy", in_root("diff -r reference restored"), 0);
    JSON_DECREF(jn_report)
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("12. a cut of a topic that was open in the copy", json_pack("[{s:s}]",
        "msg", "Records lost in a power cut, the content of the last rows of the md2 file never reached the disk: the rows were cut"
    ), NULL, NULL, 1);
    in_root("rm -rf copies/* restored");
    tranger2_close_topic(tranger, "tracks");
    in_root("cd store/tracks/keys/K002 && truncate -s -20 2000-01-04.json && touch -d 2001-01-02 2000-01-04.json "
        "&& touch -d 2001-01-01 2000-01-04.md2");
    tranger2_open_topic(tranger, "tracks", TRUE);       // it does not cut it: the content is newer
    jn_report = run_copy(tranger, 1, TRANGER2_COPY);
    take_reference();
    tranger2_close_topic(tranger, "tracks");
    in_root("touch store/tracks/keys/K002/2000-01-04.md2");
    tranger2_open_topic(tranger, "tracks", TRUE);
    result += expect_int("12. the file was cut", in_root(
        "cmp -s store/tracks/keys/K002/2000-01-04.md2 reference/tracks/keys/K002/2000-01-04.md2"), 1);
    result += expect_int("12. the restore", restore(jn_report), 0);
    result += expect_int("12. it is the store of the copy", in_root("diff -r reference restored"), 0);
    JSON_DECREF(jn_report)
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  Case 13
 ***************************************************************************/
PRIVATE int test_walks(void)
{
    int result = 0;

    /*----------------------------------*/
    set_expected_results("13. a big topic is renamed", json_pack("[{s:s}]",
        "msg", "Cannot delete a copy of a store, there is no copy with that id"
    ), NULL, NULL, 1);
    json_t *tranger = fill_store(FALSE, FALSE);
    in_root("rm -rf copies/*; mkdir -p copies/store/2020; echo mine > copies/store/2020/file");
    tranger2_copy_t *job = tranger2_open_copy(tranger, path_copies, 1, TRANGER2_COPY);
    one_unit = TRUE;
    BOOL renamed = FALSE;
    BOOL t1_done = FALSE;
    while(job && tranger2_copy_step(job, 1) > 0) {
        json_t *jn_now = tranger2_copy_report(job);
        const char *step = kw_get_str(0, jn_now, "step", "", 0);
        if(!renamed && strcmp(step, "walk") == 0) {
            renamed = TRUE;
            tranger2_backup_topic(tranger, "tracks", 0, 0, TRUE, 0);
        }
        if(!t1_done && strcmp(step, "list") == 0) {
            t1_done = TRUE;
            one_unit = FALSE;
            take_reference();
        }
        JSON_DECREF(jn_now)
    }
    one_unit = FALSE;
    json_t *jn_report = tranger2_copy_report(job);
    tranger2_close_copy(job);
    result += expect_int("13. more than a round", kw_get_int(0, jn_report, "rounds", 0, 0) > 1, TRUE);
    result += expect_int("13. the restore", restore(jn_report), 0);
    result += expect_int("13. it is the store", in_root("diff -r reference restored"), 0);
    JSON_DECREF(jn_report)
    for(int i = 0; i < 4; i++) {
        json_decref(run_copy(tranger, 0, TRANGER2_COPY));
    }
    json_t *jn_copies = tranger2_list_copies(0, path_copies, "store");
    result += expect_int("13. the copies", (long)json_array_size(jn_copies), 5);
    JSON_DECREF(jn_copies)
    json_decref(run_copy(tranger, 1, TRANGER2_COPY));
    result += expect_int("13. it is not a copy", tranger2_delete_copy(0, path_copies, "store", "2020"), -1);
    result += expect_int("13. the directory of somebody else", in_root(
        "test $(ls -A copies/store | wc -l) = 3 && grep -q mine copies/store/2020/file"), 0);
    result += test_json(NULL);

    /*----------------------------------*/
    set_expected_results("13. a name comes twice", NULL, NULL, NULL, 1);
    const char *names[] = {"K003", "2000-01-02.md2", "topic_desc.json"};
    for(size_t i = 0; i < ARRAY_SIZE(names); i++) {
        double_name = names[i];
        jn_report = run_copy(tranger, 1, TRANGER2_COPY);
        double_name = NULL;
        take_reference();
        result += expect_int(names[i], kw_get_bool(0, jn_report, "failed", 0, 0), FALSE);
        result += expect_int("13. the restore", restore(jn_report), 0);
        result += expect_int("13. it is the store", in_root("diff -r reference restored"), 0);
        JSON_DECREF(jn_report)
    }
    close_store(tranger);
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

    /*
     *  The INFOs of the writes are not of this test
     */
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);

    build_path(path_test, sizeof(path_test), getenv("HOME"), "tests_yuneta", DATABASE, NULL);
    build_path(path_store, sizeof(path_store), path_test, "store", NULL);
    build_path(path_copies, sizeof(path_copies), path_test, "copies", NULL);
    build_path(path_restored, sizeof(path_restored), path_test, "restored", NULL);
    mkrdir(path_test, 02770);
    helper_quote2doublequote(schema_files);

    int result = test_quiet_store();
    result += test_with_writes();
    result += test_copies();
    result += test_repair();
    result += test_program();
    result += test_disk_fails();
    result += test_with_loop();
    result += test_later_changes();
    result += test_walks();
    if(result == 0) {
        rmrdir(path_test);
    }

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
