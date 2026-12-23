/****************************************************************************
 *          perf_timeranger2.c
 *
 *          Benchmark of timeranger2 alone: the open of a store, the create
 *          of topics, the cost of a tm query, and the read path of an
 *          iterator (open, pages) as a master and as a replica.
 *
 *          Usage:  perf_timeranger2 [--small] [--rkey=<pattern>]
 *                                   [--rkey-compiled-max=<bytes>] [phase ...]
 *
 *          Phases (all of them when none is given):
 *            open     build a topic of KEYS x FILES md2 files x RECS rows,
 *                     then open it REOPEN times as a master and as a
 *                     replica (mean time of one open)
 *            create   create 10 topics, then raise the topic_version of
 *                     each of them (10 version changes)
 *            tm       1 key x 30 daily files x 20000 rows; a tm query of one
 *                     minute in the middle file ("tm_query_unmigrated": the
 *                     name it had when the tm markers existed, 7.25.5 to
 *                     7.25.22, kept so the reports chart one trend)
 *            rkey     a topic for each case, its keys made before the
 *                     timed part: the appends of RK_RECS records (RK_KEYS
 *                     keys) with a keyless rt_mem list open, with no rkey
 *                     and with a cheap one (^0+1$); RK_COSTLY_RECS appends
 *                     (RK_COSTLY_KEYS keys of 20 digits) with an anchored
 *                     costly one ((*NO_JIT)^(0+)+$); the first append of
 *                     RK_NEW_KEYS new keys of 255 bytes with an unanchored
 *                     costly one (RK_UNANCHORED); and the load of a live
 *                     list (tranger2_open_list()) of RK_LOAD_KEYS keys of
 *                     36 bytes with it. The records each list got are
 *                     counted, and a case that gets a wrong count fails.
 *                     A list that gave up on keys (not judged in their
 *                     time) or a load refused says so in its line
 *                     ("keys_not_judged", "refused", "complete": false):
 *                     its time is not a speed-up. --rkey=<pattern> puts
 *                     another pattern in place of RK_UNANCHORED (a study
 *                     of the worst case), and --rkey-compiled-max=1024
 *                     the cap C_TRANGER gives a peer's list.
 *            read     1 key x READ_FILES daily files x READ_RECS rows; then,
 *                     as a master and as a replica: the open (and close)
 *                     of an iterator, unfiltered and filtered (an index of
 *                     100 rows), and pages of 1 row (unfiltered and
 *                     filtered) and of 100 rows (mean time of one)
 *            keys     a topic of MK_KEYS keys of one record each: the first
 *                     append of each key, then, opened again, the first
 *                     load of a keyless list with no realtime (what a
 *                     treedb does with each topic when it opens), the mean
 *                     of MK_LOADS more loads, and one more append to each
 *                     key, in turn. Each line says the descriptors the
 *                     process holds open after it ("fds_open"): a master
 *                     keeps the files of the keys it wrote.
 *            batch    BT_RECS records of some 300 bytes to one key, as a queue
 *                     saves its messages: one by one (tranger2_append_record())
 *                     and in lists of 5, 20 and 100 (tranger2_append_records())
 *            compress 1 key x CZ_FILES daily files x CZ_RECS records of some
 *                     250 bytes, as a device sends them. The reads of the
 *                     topic as it is (all of it in order, pages of 1 row in
 *                     turn through the files, the open of the store), its
 *                     compression ("bytes_before", "bytes_after"), the same
 *                     reads of the compressed files, and the expansion.
 *          --small divides every size by 10 (for ctest: it checks that the
 *          benchmark builds and runs, its figures are not the reference).
 *
 *          Every result is one line of JSON on stdout:
 *            {"bench": "perf_timeranger2", "case": "<case>",
 *             "seconds": <s>, "ops": <n>, "us_per_op": <us>, ...}
 *          The first line says the version, the build and the sizes.
 *          The store lives in ~/tests_yuneta/perf_timeranger2 and is
 *          removed at the end.
 *
 *          The figures of a release are taken on the same machine with this
 *          benchmark linked against the timeranger2 of both releases, run
 *          alternated, and the medians compared (see README.md).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <dirent.h>
#include <fcntl.h>
#include <errno.h>

#include <yuneta_version.h>
#include <yuneta_config.h>
#include <gobj.h>
#include <kwid.h>
#include <helpers.h>
#include <timeranger2.h>
#include <testing.h>

/***************************************************************
 *              Constants
 ***************************************************************/
#define BENCH       "perf_timeranger2"
#define DATABASE    "perf_timeranger2"
#define DAY         86400
#define TM0         1700006400      // 2023-11-15 00:00:00 UTC

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int KEYS = 2000;
PRIVATE int FILES = 10;
PRIVATE int RECS = 20;
PRIVATE int REOPEN = 10;
PRIVATE int TM_FILES = 30;
PRIVATE int TM_RECS = 20000;
PRIVATE int READ_FILES = 10;
PRIVATE int READ_RECS = 1000;
PRIVATE int READ_OPS = 20000;
PRIVATE int RK_RECS = 200000;
PRIVATE int RK_KEYS = 100;
PRIVATE int RK_COSTLY_RECS = 200;
PRIVATE int RK_COSTLY_KEYS = 20;
PRIVATE int RK_NEW_KEYS = 200;
PRIVATE int RK_LOAD_KEYS = 3000;
PRIVATE int MK_KEYS = 4000;
PRIVATE int BT_RECS = 200000;  // batch: records of each case
PRIVATE int MK_LOADS = 10;
PRIVATE int CZ_FILES = 10;
PRIVATE int CZ_RECS = 20000;    // compress: records of a file
PRIVATE int CZ_PAGES = 20000;   // compress: pages of 1 row
/*
 *  Under the limits of a position, and costly at all of them: the worst
 *  found for timeranger2's judgement (rkey_judge())
 */
#define RK_UNANCHORED "(*NO_JIT)(?:[\\s\\S]?){9}(?:~?~?~?~?~?){40}(?!)|$"
PRIVATE const char *rk_unanchored = RK_UNANCHORED;
PRIVATE int rk_compiled_max = 0;    // --rkey-compiled-max: the cap of a peer's list (0: the default)

PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];
PRIVATE int records_seen = 0;

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int log_to_stderr(void *h, int priority, const char *bf, size_t len)
{
    fwrite(bf, 1, len, stderr);
    fputc('\n', stderr);
    return 0;
}

PRIVATE double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec/1e9;
}

PRIVATE void result_line(const char *name, double seconds, int ops, const char *extra)
{
    printf("{\"bench\": \"%s\", \"case\": \"%s\", \"seconds\": %.6f, \"ops\": %d, \"us_per_op\": %.3f%s%s}\n",
        BENCH,
        name,
        seconds,
        ops,
        ops > 0? seconds*1e6/ops : 0.0,
        extra? ", " : "",
        extra? extra : ""
    );
    fflush(stdout);
}

PRIVATE json_t *start_tranger(BOOL master)
{
    json_t *jn = json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", 0
    );
    return tranger2_startup(0, jn, 0);
}

PRIVATE json_t *create_topic(json_t *tranger, const char *name, int version)
{
    char v[32];
    snprintf(v, sizeof(v), "%d", version);
    return tranger2_create_topic(
        tranger,
        name,
        "id",
        "tm",
        json_pack("{s:s, s:i, s:i}",
            "filename_mask", "%Y-%m-%d",
            "xpermission", 02770,
            "rpermission", 0660
        ),
        sf_string_key,
        json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
        json_pack("{s:s}", "topic_version", v)
    );
}

PRIVATE int append(json_t *tranger, const char *topic, const char *key, json_int_t tm)
{
    md2_record_ex_t md;
    return tranger2_append_record(
        tranger,
        topic,
        (uint64_t)tm,   // __t__: the files are cut by it, one per day
        0,
        &md,
        json_pack("{s:s, s:I, s:s}", "id", key, "tm", tm, "content", "hello world")
    );
}

PRIVATE int count_record(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record
)
{
    records_seen++;
    JSON_DECREF(jn_record)
    return 0;
}

/***************************************************************************
 *  Appends to one key, one by one (batch 1) and in lists. The records are
 *  made in the timed part in both, as a caller makes them.
 ***************************************************************************/
PRIVATE int phase_batch(void)
{
    static const int sizes[] = {1, 5, 20, 100, 0};
    static char text[241];
    memset(text, 'x', sizeof(text) - 1);
    md2_record_ex_t md[100];

    for(int k = 0; sizes[k]; k++) {
        int size = sizes[k];
        rmrdir(path_database);
        json_t *tranger = start_tranger(TRUE);
        if(!tranger || !create_topic(tranger, "batch", 1)) {
            return -1;  // Error already logged
        }
        int done = 0;
        double t0 = now_s();
        while(done < BT_RECS) {
            if(size == 1) {
                if(tranger2_append_record(tranger, "batch", TM0, 0, md,
                        json_pack("{s:s, s:I, s:s}", "id", "key0", "tm", TM0 + done, "content", text)) < 0) {
                    return -1;  // Error already logged
                }
            } else {
                json_t *jn_records = json_array();
                for(int i = 0; i < size; i++) {
                    json_array_append_new(jn_records,
                        json_pack("{s:s, s:I, s:s}", "id", "key0", "tm", TM0 + done + i, "content", text));
                }
                if(tranger2_append_records(tranger, "batch", TM0, 0, md, jn_records) != size) {
                    return -1;  // Error already logged
                }
            }
            done += size;
        }
        double seconds = now_s() - t0;
        char name[64];
        snprintf(name, sizeof(name), "batch_appends_%d", size);
        result_line(name, seconds, done, NULL);
        tranger2_shutdown(tranger);
    }
    return 0;
}

PRIVATE int read_page(json_t *tranger, json_t *iterator, json_int_t from, size_t limit);

/***************************************************************************
 *  What a reader pays for the topic "compress": a load in order, records
 *  taken one here and one there, and the open of the store
 ***************************************************************************/
PRIVATE int compress_reads(const char *what)
{
    char name[64];
    int records = CZ_FILES * CZ_RECS;

    json_t *tranger = start_tranger(TRUE);
    double t0 = now_s();
    if(!tranger || !tranger2_open_topic(tranger, "compress", TRUE)) {
        return -1;  // Error already logged
    }
    snprintf(name, sizeof(name), "compress_open_%s", what);
    result_line(name, now_s() - t0, 1, NULL);

    records_seen = 0;
    t0 = now_s();
    json_t *iterator = tranger2_open_iterator(
        tranger, "compress", "key0", NULL, count_record, "load", BENCH, NULL, NULL
    );
    if(!iterator) {
        return -1;  // Error already logged
    }
    snprintf(name, sizeof(name), "compress_load_%s", what);
    result_line(name, now_s() - t0, records, NULL);
    if(records_seen != records) {
        printf("{\"bench\": \"%s\", \"error\": \"load of %d records gave %d\"}\n",
            BENCH, records, records_seen
        );
        return -1;
    }

    t0 = now_s();
    for(int i = 0; i < CZ_PAGES; i++) {
        json_int_t rowid = 1 + ((json_int_t)i * 7919) % records;
        if(read_page(tranger, iterator, rowid, 1) < 0) {
            return -1;  // Error already said
        }
    }
    snprintf(name, sizeof(name), "compress_page_1_%s", what);
    result_line(name, now_s() - t0, CZ_PAGES, NULL);
    tranger2_close_iterator(tranger, iterator);
    tranger2_shutdown(tranger);
    return 0;
}

PRIVATE int compress_job(tranger2_compress_op_t op, const char *name)
{
    json_t *tranger = start_tranger(TRUE);
    if(!tranger || !tranger2_open_topic(tranger, "compress", TRUE)) {
        return -1;  // Error already logged
    }
    /*
     *  A file written a moment ago is left for another time
     */
    json_t *topic = tranger2_topic(tranger, "compress");
    struct timeval long_ago[2] = {{TM0, 0}, {TM0, 0}};
    for(int f = 0; f < CZ_FILES; f++) {
        char file[NAME_MAX];
        char path[PATH_MAX];
        time_t t = TM0 + (time_t)f*DAY;
        struct tm tm;
        gmtime_r(&t, &tm);
        strftime(file, sizeof(file), op == TRANGER2_EXPAND? "%Y-%m-%d.zjson": "%Y-%m-%d.json", &tm);
        if(!build_path(path, sizeof(path),
                kw_get_str(0, topic, "directory", "", KW_REQUIRED), "keys", "key0", file, NULL)) {
            return -1;  // Error already logged
        }
        if(utimes(path, long_ago) < 0) {
            printf("{\"bench\": \"%s\", \"error\": \"%s: %s\"}\n", BENCH, path, strerror(errno));
            return -1;
        }
    }

    double t0 = now_s();
    tranger2_compress_t *job = tranger2_open_compress(
        tranger, "compress", "key0", (uint64_t)time_in_seconds(), op
    );
    tranger2_compress_step(job, 0);
    double seconds = now_s() - t0;
    json_t *jn_report = tranger2_compress_report(job);
    tranger2_close_compress(job);

    int files = (int)kw_get_int(0, jn_report, "files", 0, KW_REQUIRED);
    char extra[128];
    snprintf(extra, sizeof(extra), "\"bytes_before\": %ld, \"bytes_after\": %ld",
        (long)kw_get_int(0, jn_report, "bytes_before", 0, KW_REQUIRED),
        (long)kw_get_int(0, jn_report, "bytes_after", 0, KW_REQUIRED)
    );
    JSON_DECREF(jn_report)
    result_line(name, seconds, CZ_FILES * CZ_RECS, extra);
    tranger2_shutdown(tranger);
    if(files != CZ_FILES) {
        printf("{\"bench\": \"%s\", \"error\": \"%s: %d files of %d\"}\n", BENCH, name, files, CZ_FILES);
        return -1;
    }
    return 0;
}

PRIVATE int phase_compress(void)
{
    rmrdir(path_database);
    json_t *tranger = start_tranger(TRUE);
    if(!tranger || !create_topic(tranger, "compress", 1)) {
        return -1;  // Error already logged
    }
    srandom(1);     // the same records in every run
    for(int f = 0; f < CZ_FILES; f++) {
        for(int i = 0; i < CZ_RECS; i++) {
            json_int_t t = TM0 + (json_int_t)f*DAY + i*4;
            md2_record_ex_t md;
            if(tranger2_append_record(tranger, "compress", (uint64_t)t, 0, &md,
                    json_pack("{s:s, s:I, s:s, s:f, s:f, s:f, s:i, s:i, s:i, s:b, s:s}",
                        "id", "key0",
                        "tm", t,
                        "event", "position",
                        "latitude", 40.0 + (double)(random() % 1000000) / 1e6,
                        "longitude", -3.0 - (double)(random() % 1000000) / 1e6,
                        "altitude", 600.0 + (double)(random() % 1000) / 10,
                        "speed", (int)(random() % 120),
                        "heading", (int)(random() % 360),
                        "satellites", (int)(4 + random() % 12),
                        "ignition", (int)(random() % 2),
                        "firmware", "device-a v1.2.3"
                    )) < 0) {
                return -1;  // Error already logged
            }
        }
    }
    tranger2_shutdown(tranger);

    if(compress_reads("plain") < 0 ||
            compress_job(TRANGER2_COMPRESS, "compress_files") < 0 ||
            compress_reads("compressed") < 0 ||
            compress_job(TRANGER2_EXPAND, "compress_expand") < 0) {
        return -1;  // Error already said
    }
    return 0;
}

/***************************************************************************
 *  A tm query of one minute in the middle file: the records it loads
 ***************************************************************************/
PRIVATE int tm_query(json_t *tranger, double *seconds)
{
    json_int_t middle = TM0 + (json_int_t)(TM_FILES/2)*DAY + DAY/2;
    records_seen = 0;
    double t0 = now_s();
    json_t *iterator = tranger2_open_iterator(
        tranger,
        "tm",
        "key0",
        json_pack("{s:I, s:I}", "from_tm", middle, "to_tm", middle + 59),
        count_record,
        "tm_query",
        BENCH,
        NULL,
        NULL
    );
    if(!iterator) {
        return -1;  // Error already logged
    }
    tranger2_close_iterator(tranger, iterator);
    *seconds = now_s() - t0;
    return records_seen;
}

/***************************************************************************
 *  The read path of one role (master or replica) on the topic "read":
 *  what a client of C_TRANGER pays to open an iterator and to pull a page
 ***************************************************************************/
PRIVATE int read_page(json_t *tranger, json_t *iterator, json_int_t from, size_t limit)
{
    json_t *page = tranger2_iterator_get_page(tranger, iterator, from, limit, FALSE);
    size_t n = json_array_size(json_object_get(page, "data"));
    JSON_DECREF(page)
    if(n != limit) {
        printf("{\"bench\": \"%s\", \"error\": \"page of %d rows from %d returned %d\"}\n",
            BENCH, (int)limit, (int)from, (int)n
        );
        return -1;
    }
    return 0;
}

PRIVATE json_t *read_iterator(json_t *tranger, const char *id, BOOL filtered)
{
    json_int_t middle = (json_int_t)READ_FILES*READ_RECS/2;
    return tranger2_open_iterator(
        tranger,
        "read",
        "key0",
        filtered?
            json_pack("{s:I, s:I}", "from_rowid", middle + 1, "to_rowid", middle + 100) :
            json_object(),
        NULL,
        id,
        BENCH,
        NULL,
        NULL
    );
}

PRIVATE int read_role(BOOL master)
{
    const char *role = master? "master" : "replica";
    char name[64];
    json_int_t rows = (json_int_t)READ_FILES*READ_RECS;
    int opens = READ_OPS/10;
    int pages100 = READ_OPS/20;

    json_t *tranger = start_tranger(master);
    if(!tranger2_open_topic(tranger, "read", TRUE)) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }

    for(int filtered = 0; filtered <= 1; filtered++) {
        double t0 = now_s();
        for(int i = 0; i < opens; i++) {
            json_t *iterator = read_iterator(tranger, "open", filtered);
            if(!iterator) {
                tranger2_shutdown(tranger);
                return -1;  // Error already logged
            }
            tranger2_close_iterator(tranger, iterator);
        }
        snprintf(name, sizeof(name), "read_open%s_%s", filtered? "_filtered" : "", role);
        result_line(name, now_s() - t0, opens, NULL);
    }

    json_t *unfiltered = read_iterator(tranger, "unfiltered", FALSE);
    json_t *filtered = read_iterator(tranger, "filtered", TRUE);
    if(!unfiltered || !filtered) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }

    double t0 = now_s();
    for(int i = 0; i < READ_OPS; i++) {
        if(read_page(tranger, unfiltered, (i % rows) + 1, 1) < 0) {
            tranger2_shutdown(tranger);
            return -1;  // Error already printed
        }
    }
    snprintf(name, sizeof(name), "read_page1_%s", role);
    result_line(name, now_s() - t0, READ_OPS, NULL);

    t0 = now_s();
    for(int i = 0; i < READ_OPS; i++) {
        if(read_page(tranger, filtered, (i % 100) + 1, 1) < 0) {
            tranger2_shutdown(tranger);
            return -1;  // Error already printed
        }
    }
    snprintf(name, sizeof(name), "read_page1_filtered_%s", role);
    result_line(name, now_s() - t0, READ_OPS, NULL);

    t0 = now_s();
    for(int i = 0; i < pages100; i++) {
        if(read_page(tranger, unfiltered, ((json_int_t)i*100 % (rows - 100)) + 1, 100) < 0) {
            tranger2_shutdown(tranger);
            return -1;  // Error already printed
        }
    }
    snprintf(name, sizeof(name), "read_page100_%s", role);
    result_line(name, now_s() - t0, pages100, NULL);

    tranger2_close_iterator(tranger, unfiltered);
    tranger2_close_iterator(tranger, filtered);
    tranger2_shutdown(tranger);
    return 0;
}

/***************************************************************
 *              Phases
 ***************************************************************/
PRIVATE int phase_open(void)
{
    json_t *tranger = start_tranger(TRUE);
    if(!create_topic(tranger, "many", 1)) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }
    char key[64];
    double t0 = now_s();
    for(int k = 0; k < KEYS; k++) {
        snprintf(key, sizeof(key), "key%05d", k);
        for(int f = 0; f < FILES; f++) {
            for(int r = 0; r < RECS; r++) {
                if(append(tranger, "many", key, TM0 + (json_int_t)f*DAY + r*60) < 0) {
                    tranger2_shutdown(tranger);
                    return -1;  // Error already logged
                }
            }
        }
    }
    int n = KEYS*FILES*RECS;
    result_line("build_appends", now_s() - t0, n, NULL);
    tranger2_shutdown(tranger);

    /*
     *  The files with the time of their day, as a store in service has them
     */
    for(int k = 0; k < KEYS; k++) {
        for(int f = 0; f < FILES; f++) {
            time_t day = (time_t)(TM0 + (json_int_t)f*DAY);
            struct tm tm;
            struct timespec times[2] = {{day, 0}, {day, 0}};
            char name[32];
            char path[PATH_MAX];
            strftime(name, sizeof(name), "%Y-%m-%d.md2", gmtime_r(&day, &tm));
            snprintf(key, sizeof(key), "key%05d", k);
            build_path(path, sizeof(path), path_database, "many", "keys", key, name, NULL);
            if(utimensat(AT_FDCWD, path, times, 0) < 0) {
                printf("Cannot set the time of %s: %s\n", path, strerror(errno));
                return -1;
            }
        }
    }

    for(int master = 1; master >= 0; master--) {
        double sum = 0;
        for(int i = 0; i < REOPEN; i++) {
            t0 = now_s();
            tranger = start_tranger(master);
            if(!tranger2_open_topic(tranger, "many", TRUE)) {
                tranger2_shutdown(tranger);
                return -1;  // Error already logged
            }
            sum += now_s() - t0;
            tranger2_shutdown(tranger);
        }
        char extra[128];
        snprintf(extra, sizeof(extra), "\"keys\": %d, \"md2_files\": %d", KEYS, KEYS*FILES);
        result_line(master? "open_master" : "open_replica", sum/REOPEN, 1, extra);
    }
    return 0;
}

PRIVATE int phase_create(void)
{
    json_t *tranger = start_tranger(TRUE);
    char name[64];
    double t0 = now_s();
    for(int i = 0; i < 10; i++) {
        snprintf(name, sizeof(name), "topic%02d", i);
        if(!create_topic(tranger, name, 1)) {
            tranger2_shutdown(tranger);
            return -1;  // Error already logged
        }
    }
    result_line("create_topic", now_s() - t0, 10, NULL);
    tranger2_shutdown(tranger);

    tranger = start_tranger(TRUE);
    t0 = now_s();
    for(int i = 0; i < 10; i++) {
        snprintf(name, sizeof(name), "topic%02d", i);
        if(!create_topic(tranger, name, 2)) {
            tranger2_shutdown(tranger);
            return -1;  // Error already logged
        }
    }
    result_line("topic_version_change", now_s() - t0, 10, NULL);
    tranger2_shutdown(tranger);
    return 0;
}

PRIVATE int phase_tm(void)
{
    json_t *tranger = start_tranger(TRUE);
    if(!create_topic(tranger, "tm", 1)) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }
    double t0 = now_s();
    for(int f = 0; f < TM_FILES; f++) {
        for(int r = 0; r < TM_RECS; r++) {
            if(append(tranger, "tm", "key0", TM0 + (json_int_t)f*DAY + r*(DAY/TM_RECS)) < 0) {
                tranger2_shutdown(tranger);
                return -1;  // Error already logged
            }
        }
    }
    result_line("tm_build_appends", now_s() - t0, TM_FILES*TM_RECS, NULL);
    tranger2_shutdown(tranger);

    char extra[128];
    double seconds;
    tranger = start_tranger(TRUE);
    if(!tranger2_open_topic(tranger, "tm", TRUE)) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }
    int n = tm_query(tranger, &seconds);
    if(n < 0) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }
    snprintf(extra, sizeof(extra), "\"records\": %d, \"md2_rows\": %d", n, TM_FILES*TM_RECS);
    result_line("tm_query_unmigrated", seconds, 1, extra);

    tranger2_shutdown(tranger);
    return 0;
}

/***************************************************************************
 *  What encryption at rest costs: the same appends and the same load of
 *  one key, in a plain store and in a store with keys. A database of its
 *  own: a store that encrypted keeps its marker.
 ***************************************************************************/
PRIVATE int cipher_role(int mode)    // 0 plain, 1 the key of the store, 2 the key of a group
{
    BOOL encrypted = mode > 0;
    char database[NAME_MAX];
    char path[PATH_MAX];
    snprintf(database, sizeof(database), "%s_cipher", DATABASE);
    build_path(path, sizeof(path), path_root, database, NULL);
    rmrdir(path);

    const char *role = mode == 2? "group": (encrypted? "encrypted": "plain");
    char groups_path[PATH_MAX];
    snprintf(database, sizeof(database), "%s_cipher.groups", DATABASE);
    build_path(groups_path, sizeof(groups_path), path_root, database, NULL);
    rmrdir(groups_path);
    snprintf(database, sizeof(database), "%s_cipher", DATABASE);
    char name[64];
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", database,
        "master", 1,
        "on_critical_error", 0
    ), 0);
    if(!tranger) {
        return -1;  // Error already logged
    }
    if(encrypted) {
        if(tranger2_set_keys(tranger, json_pack("{s:{s:s}}",
                "keys",
                    "1", "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
                )) < 0) {
            tranger2_shutdown(tranger);
            return -1;  // Error already logged
        }
    }
    if(mode == 2) {
        mkrdir(groups_path, 0700);
        if(tranger2_set_groups_dir(tranger, groups_path, TRUE) < 0 ||
                tranger2_set_topic_group(tranger, "cipher", "{key}") < 0) {
            tranger2_shutdown(tranger);
            return -1;  // Error already logged
        }
    }
    if(!create_topic(tranger, "cipher", 1)) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }
    int files = 10;
    int recs = TM_RECS;
    double t0 = now_s();
    for(int f = 0; f < files; f++) {
        for(int r = 0; r < recs; r++) {
            if(append(tranger, "cipher", "key0", TM0 + (json_int_t)f*DAY + r*(DAY/recs)) < 0) {
                tranger2_shutdown(tranger);
                return -1;  // Error already logged
            }
        }
    }
    snprintf(name, sizeof(name), "cipher_appends_%s", role);
    result_line(name, now_s() - t0, files*recs, NULL);

    records_seen = 0;
    t0 = now_s();
    json_t *list = tranger2_open_list(
        tranger, "cipher",
        json_pack("{s:I, s:I}",
            "to_rowid", (json_int_t)-1,
            "load_record_callback", (json_int_t)(uintptr_t)count_record
        ),
        json_object(), "", FALSE, ""
    );
    double seconds = now_s() - t0;
    if(list) {
        tranger2_close_list(tranger, list);
    }
    tranger2_shutdown(tranger);
    rmrdir(path);
    rmrdir(groups_path);
    if(!list || records_seen != files*recs) {
        printf("{\"bench\": \"%s\", \"case\": \"cipher_load_%s\", \"records_seen\": %d, \"expected\": %d}\n",
            BENCH, role, records_seen, files*recs);
        return -1;
    }
    snprintf(name, sizeof(name), "cipher_load_%s", role);
    result_line(name, seconds, files*recs, NULL);
    return 0;
}

/***************************************************************************
 *  The same appends over many keys in turn. Each key has its file, and
 *  each file its data key: this is the case of a store of devices, and
 *  what it measures is the cache of the data keys (tr2_cipher.c). With a
 *  cache too small for the files in use, each append derives its data key
 *  and builds its cipher again.
 ***************************************************************************/
#define CIPHER_KEYS 500

PRIVATE int cipher_many_keys(BOOL encrypted)
{
    char database[NAME_MAX];
    char path[PATH_MAX];
    snprintf(database, sizeof(database), "%s_cipher", DATABASE);
    build_path(path, sizeof(path), path_root, database, NULL);
    rmrdir(path);

    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", database,
        "master", 1,
        "on_critical_error", 0
    ), 0);
    if(!tranger) {
        return -1;  // Error already logged
    }
    if(encrypted) {
        if(tranger2_set_keys(tranger, json_pack("{s:{s:s}}",
                "keys",
                    "1", "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
                )) < 0) {
            tranger2_shutdown(tranger);
            return -1;  // Error already logged
        }
    }
    if(!create_topic(tranger, "cipher", 1)) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }

    /*
     *  The first record of each key is not timed: it makes its directory
     *  and its files
     */
    char key[32];
    for(int k = 0; k < CIPHER_KEYS; k++) {
        snprintf(key, sizeof(key), "key%04d", k);
        if(append(tranger, "cipher", key, TM0) < 0) {
            tranger2_shutdown(tranger);
            return -1;  // Error already logged
        }
    }
    int recs = 10*TM_RECS;
    double t0 = now_s();
    for(int r = 0; r < recs; r++) {
        snprintf(key, sizeof(key), "key%04d", r % CIPHER_KEYS);
        if(append(tranger, "cipher", key, TM0 + 1 + r/CIPHER_KEYS) < 0) {
            tranger2_shutdown(tranger);
            return -1;  // Error already logged
        }
    }
    double seconds = now_s() - t0;
    tranger2_shutdown(tranger);
    rmrdir(path);
    result_line(encrypted? "cipher_appends_keys_encrypted": "cipher_appends_keys_plain", seconds, recs, NULL);
    return 0;
}

PRIVATE int phase_cipher(void)
{
    if(cipher_role(0) < 0) {
        return -1;  // Error already logged
    }
    if(cipher_role(1) < 0) {
        return -1;  // Error already logged
    }
    if(cipher_role(2) < 0) {
        return -1;  // Error already logged
    }
    if(cipher_many_keys(FALSE) < 0) {
        return -1;  // Error already logged
    }
    return cipher_many_keys(TRUE);
}

PRIVATE int phase_read(void)
{
    json_t *tranger = start_tranger(TRUE);
    if(!create_topic(tranger, "read", 1)) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }
    for(int f = 0; f < READ_FILES; f++) {
        for(int r = 0; r < READ_RECS; r++) {
            if(append(tranger, "read", "key0", TM0 + (json_int_t)f*DAY + r*(DAY/READ_RECS)) < 0) {
                tranger2_shutdown(tranger);
                return -1;  // Error already logged
            }
        }
    }
    tranger2_shutdown(tranger);

    if(read_role(TRUE) < 0) {
        return -1;  // Error already logged or printed
    }
    return read_role(FALSE);
}

/***************************************************************************
 *  One record of each of the keys of a case, before its timed part: the
 *  creation of a key is not what is measured
 ***************************************************************************/
PRIVATE int rkey_make_keys(json_t *tranger, const char *topic, int keys, int digits)
{
    for(int k = 0; k < keys; k++) {
        char key[NAME_MAX];
        snprintf(key, sizeof(key), "%0*d", digits, k);
        if(append(tranger, topic, key, TM0) < 0) {
            return -1;  // Error already logged
        }
    }
    return 0;
}

/***************************************************************************
 *  The appends of `n` records with a keyless rt_mem list open, with its
 *  `rkey` (NULL: none), keys of `digits` digits cycling over `keys`, each
 *  case in a topic of its own. `expected`: the records the list must get
 *  (-1: not checked)
 ***************************************************************************/
PRIVATE int rkey_appends(
    json_t *tranger,
    const char *name,
    const char *rkey,
    int n,
    int keys,
    int digits,
    int expected
)
{
    if(!create_topic(tranger, name, 1) || rkey_make_keys(tranger, name, keys, digits) < 0) {
        return -1;  // Error already logged
    }
    json_t *list = tranger2_open_rt_mem(
        tranger, name, "",
        rkey? json_pack("{s:s}", "rkey", rkey) : json_object(),
        count_record, name, "", NULL
    );
    if(!list) {
        return -1;  // Error already logged
    }

    records_seen = 0;
    double t0 = now_s();
    for(int i = 0; i < n; i++) {
        char key[NAME_MAX];
        snprintf(key, sizeof(key), "%0*d", digits, i % keys);
        if(append(tranger, name, key, TM0 + 1 + i) < 0) {
            tranger2_close_rt_mem(tranger, list);
            return -1;  // Error already logged
        }
    }
    double seconds = now_s() - t0;
    tranger2_close_rt_mem(tranger, list);

    char extra[64];
    snprintf(extra, sizeof(extra), "\"records_seen\": %d", records_seen);
    result_line(name, seconds, n, extra);
    if(expected >= 0 && records_seen != expected) {
        printf("{\"bench\": \"%s\", \"case\": \"%s\", \"result\": \"FAILED\", \"records_seen\": %d, \"expected\": %d}\n",
            BENCH, name, records_seen, expected);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The first append of RK_NEW_KEYS new keys of 255 bytes with a keyless
 *  rt_mem list open whose rkey is RK_UNANCHORED: what a writer pays for
 *  each new key, once for each list
 ***************************************************************************/
PRIVATE int rkey_first_appends(json_t *tranger)
{
    const char *name = "first_append_rt_rkey_unanchored";
    if(!create_topic(tranger, name, 1)) {
        return -1;  // Error already logged
    }
    json_t *match_cond = json_pack("{s:s}", "rkey", rk_unanchored);
    if(rk_compiled_max > 0) {
        json_object_set_new(match_cond, "rkey_compiled_max", json_integer(rk_compiled_max));
    }
    json_t *list = tranger2_open_rt_mem(
        tranger, name, "", match_cond,
        count_record, name, "", NULL
    );
    if(!list) {
        return -1;  // Error already logged
    }
    records_seen = 0;
    double t0 = now_s();
    for(int i = 0; i < RK_NEW_KEYS; i++) {
        char key[NAME_MAX + 1];
        memset(key, 'a', 251);
        snprintf(key + 251, sizeof(key) - 251, "%04d", i);
        if(append(tranger, name, key, TM0 + i) < 0) {
            tranger2_close_rt_mem(tranger, list);
            return -1;  // Error already logged
        }
    }
    double seconds = now_s() - t0;
    int not_judged = (int)json_array_size(json_object_get(list, "rkey_unjudged_keys"));
    tranger2_close_rt_mem(tranger, list);

    /*
     *  RK_UNANCHORED matches every key (|$): a list that judged them all
     *  got them all. One that gave up on keys says so, and its time is not
     *  a speed-up: it did less
     */
    char extra[128];
    snprintf(extra, sizeof(extra), "\"records_seen\": %d, \"keys_not_judged\": %d, \"complete\": %s",
        records_seen, not_judged, not_judged? "false" : "true");
    result_line(name, seconds, RK_NEW_KEYS, extra);
    if(rk_unanchored == (const char *)RK_UNANCHORED && !not_judged && records_seen != RK_NEW_KEYS) {
        printf("{\"bench\": \"%s\", \"case\": \"%s\", \"result\": \"FAILED\", \"records_seen\": %d, \"expected\": %d}\n",
            BENCH, name, records_seen, RK_NEW_KEYS);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The load of a live keyless list of RK_LOAD_KEYS keys of 36 bytes whose
 *  rkey is RK_UNANCHORED (tranger2_open_list()): its time, and whether it
 *  was refused (the budget of the load)
 ***************************************************************************/
PRIVATE int rkey_load(json_t *tranger)
{
    const char *name = "load_rt_rkey_unanchored";
    if(!create_topic(tranger, name, 1) || rkey_make_keys(tranger, name, RK_LOAD_KEYS, 36) < 0) {
        return -1;  // Error already logged
    }
    records_seen = 0;
    double t0 = now_s();
    json_t *match_cond = json_pack("{s:s, s:I}",
        "rkey", rk_unanchored,
        "load_record_callback", (json_int_t)(uintptr_t)count_record
    );
    if(rk_compiled_max > 0) {
        json_object_set_new(match_cond, "rkey_compiled_max", json_integer(rk_compiled_max));
    }
    json_t *list = tranger2_open_list(
        tranger, name, match_cond, json_object(), name, FALSE, ""
    );
    double seconds = now_s() - t0;
    int not_judged = 0;
    if(list) {
        not_judged = (int)json_array_size(json_object_get(list, "rkey_unjudged_keys"));
        tranger2_close_list(tranger, list);
    }

    char extra[160];
    snprintf(extra, sizeof(extra),
        "\"keys\": %d, \"refused\": %d, \"keys_not_judged\": %d, \"records_seen\": %d, \"complete\": %s",
        RK_LOAD_KEYS, list? 0 : 1, not_judged, records_seen, (list && !not_judged)? "true" : "false");
    result_line(name, seconds, 1, extra);
    if(rk_unanchored == (const char *)RK_UNANCHORED && list && !not_judged && records_seen != RK_LOAD_KEYS) {
        printf("{\"bench\": \"%s\", \"case\": \"%s\", \"result\": \"FAILED\", \"records_seen\": %d, \"expected\": %d}\n",
            BENCH, name, records_seen, RK_LOAD_KEYS);
        return -1;
    }
    return 0;
}

PRIVATE int phase_rkey(void)
{
    json_t *tranger = start_tranger(TRUE);
    int ret = 0;
    ret += rkey_appends(tranger, "append_rt_no_rkey", NULL, RK_RECS, RK_KEYS, 10, RK_RECS);
    ret += rkey_appends(tranger, "append_rt_rkey", "^0+1$", RK_RECS, RK_KEYS, 10, RK_RECS/RK_KEYS);
    ret += rkey_appends(tranger, "append_rt_rkey_costly", "(*NO_JIT)^(0+)+$",
        RK_COSTLY_RECS, RK_COSTLY_KEYS, 20, RK_COSTLY_RECS/RK_COSTLY_KEYS);
    ret += rkey_first_appends(tranger);
    ret += rkey_load(tranger);
    tranger2_shutdown(tranger);
    return ret < 0? -1 : 0;
}

/***************************************************************************
 *  The descriptors the process holds open
 ***************************************************************************/
PRIVATE int open_fds(void)
{
    int n = 0;
    DIR *dir = opendir("/proc/self/fd");
    if(!dir) {
        return -1;  // counted as -1 in the line: the figure is not a verdict
    }
    struct dirent *entry;
    while((entry = readdir(dir))) {
        if(entry->d_name[0] != '.') {
            n++;
        }
    }
    closedir(dir);
    return n - 1;   // not the one of this listing
}

/***************************************************************************
 *  One load of a keyless list with no realtime: every record of the topic
 ***************************************************************************/
PRIVATE int keys_load(json_t *tranger, double *seconds)
{
    records_seen = 0;
    double t0 = now_s();
    json_t *list = tranger2_open_list(
        tranger, "keys",
        json_pack("{s:I, s:I}",
            "to_rowid", (json_int_t)-1,     // no realtime
            "load_record_callback", (json_int_t)(uintptr_t)count_record
        ),
        json_object(), "", FALSE, ""
    );
    *seconds = now_s() - t0;
    if(!list) {
        return -1;  // Error already logged
    }
    tranger2_close_list(tranger, list);
    if(records_seen != MK_KEYS) {
        printf("{\"bench\": \"%s\", \"case\": \"keys_load\", \"result\": \"FAILED\", \"records_seen\": %d, \"expected\": %d}\n",
            BENCH, records_seen, MK_KEYS);
        return -1;
    }
    return 0;
}

PRIVATE int keys_appends(json_t *tranger, json_int_t tm)
{
    char key[32];
    for(int k = 0; k < MK_KEYS; k++) {
        snprintf(key, sizeof(key), "key%07d", k);
        if(append(tranger, "keys", key, tm) < 0) {
            return -1;  // Error already logged
        }
    }
    return 0;
}

PRIVATE int phase_keys(void)
{
    /*
     *  A master keeps two files open for each key it wrote
     */
    if(raise_open_files_limit() < 0) {
        return -1;  // Error already printed
    }

    char extra[64];
    int fds0 = open_fds();
    json_t *tranger = start_tranger(TRUE);
    if(!create_topic(tranger, "keys", 1)) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }
    double t0 = now_s();
    if(keys_appends(tranger, TM0) < 0) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }
    snprintf(extra, sizeof(extra), "\"fds_open\": %d", open_fds() - fds0);
    result_line("keys_first_append", now_s() - t0, MK_KEYS, extra);
    tranger2_shutdown(tranger);

    tranger = start_tranger(TRUE);
    double seconds;
    if(keys_load(tranger, &seconds) < 0) {
        tranger2_shutdown(tranger);
        return -1;
    }
    snprintf(extra, sizeof(extra), "\"fds_open\": %d", open_fds() - fds0);
    result_line("keys_load_first", seconds, MK_KEYS, extra);

    double sum = 0;
    for(int r = 0; r < MK_LOADS; r++) {
        if(keys_load(tranger, &seconds) < 0) {
            tranger2_shutdown(tranger);
            return -1;
        }
        sum += seconds;
    }
    snprintf(extra, sizeof(extra), "\"fds_open\": %d", open_fds() - fds0);
    result_line("keys_load", sum/MK_LOADS, MK_KEYS, extra);

    t0 = now_s();
    if(keys_appends(tranger, TM0 + 1) < 0) {
        tranger2_shutdown(tranger);
        return -1;  // Error already logged
    }
    snprintf(extra, sizeof(extra), "\"fds_open\": %d", open_fds() - fds0);
    result_line("keys_append_each", now_s() - t0, MK_KEYS, extra);

    tranger2_shutdown(tranger);
    return 0;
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

    gobj_start_up(argc, argv, NULL, NULL, NULL, NULL, NULL, NULL);
    /*
     *  The logs to stderr: stdout is the JSON lines, one each
     */
    gobj_log_register_handler("stderr", 0, log_to_stderr, 0);
    gobj_log_add_handler("stderr", "stderr", LOG_OPT_UP_WARNING, 0);

    BOOL do_open = FALSE, do_create = FALSE, do_tm = FALSE, do_read = FALSE, do_rkey = FALSE, any = FALSE;
    BOOL do_keys = FALSE;
    BOOL do_cipher = FALSE;
    BOOL do_batch = FALSE;
    BOOL do_compress = FALSE;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "--small") == 0) {
            KEYS /= 10;
            TM_RECS /= 10;
            REOPEN = 3;
            READ_RECS /= 10;
            READ_OPS /= 10;
            RK_RECS /= 10;
            RK_LOAD_KEYS /= 10;
            MK_KEYS /= 10;
            BT_RECS /= 10;
            MK_LOADS = 3;
            CZ_RECS /= 10;
            CZ_PAGES /= 10;
        } else if(strcmp(argv[i], "open") == 0) {
            do_open = TRUE;
            any = TRUE;
        } else if(strcmp(argv[i], "create") == 0) {
            do_create = TRUE;
            any = TRUE;
        } else if(strcmp(argv[i], "tm") == 0) {
            do_tm = TRUE;
            any = TRUE;
        } else if(strcmp(argv[i], "read") == 0) {
            do_read = TRUE;
            any = TRUE;
        } else if(strcmp(argv[i], "rkey") == 0) {
            do_rkey = TRUE;
            any = TRUE;
        } else if(strcmp(argv[i], "keys") == 0) {
            do_keys = TRUE;
            any = TRUE;
        } else if(strcmp(argv[i], "cipher") == 0) {
            do_cipher = TRUE;
            any = TRUE;
        } else if(strcmp(argv[i], "batch") == 0) {
            do_batch = TRUE;
            any = TRUE;
        } else if(strcmp(argv[i], "compress") == 0) {
            do_compress = TRUE;
            any = TRUE;
        } else if(strncmp(argv[i], "--rkey=", 7) == 0) {
            rk_unanchored = argv[i] + 7;
        } else if(strncmp(argv[i], "--rkey-compiled-max=", 20) == 0) {
            rk_compiled_max = atoi(argv[i] + 20);
        } else {
            printf("Usage: %s [--small] [--rkey=<pattern>] [--rkey-compiled-max=<bytes>] [open] [create] [tm] [read] [rkey] [keys] [cipher] [batch] [compress]\n", argv[0]);
            gobj_end();
            return -1;
        }
    }
    if(!any) {
        do_open = do_create = do_tm = do_read = do_rkey = do_keys = do_cipher = do_batch = do_compress = TRUE;
    }

    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    json_t *jn_pattern = json_string(rk_unanchored);
    char *rk_pattern_json = json_dumps(jn_pattern, JSON_ENCODE_ANY);
    JSON_DECREF(jn_pattern)

#ifdef CONFIG_DEBUG_TRACK_MEMORY
    int track_memory = 1;
#else
    int track_memory = 0;
#endif
    printf("{\"bench\": \"%s\", \"yuneta_version\": \"%s\", \"track_memory\": %d, "
        "\"keys\": %d, \"files\": %d, \"recs\": %d, \"reopen\": %d, "
        "\"tm_files\": %d, \"tm_recs\": %d, "
        "\"read_files\": %d, \"read_recs\": %d, \"read_ops\": %d, "
        "\"rk_recs\": %d, \"rk_keys\": %d, \"rk_costly_recs\": %d, \"rk_costly_keys\": %d, "
        "\"rk_new_keys\": %d, \"rk_load_keys\": %d, \"mk_keys\": %d, \"mk_loads\": %d, \"rk_unanchored\": %s}\n",
        BENCH, YUNETA_VERSION, track_memory,
        KEYS, FILES, RECS, REOPEN, TM_FILES, TM_RECS,
        READ_FILES, READ_RECS, READ_OPS,
        RK_RECS, RK_KEYS, RK_COSTLY_RECS, RK_COSTLY_KEYS, RK_NEW_KEYS, RK_LOAD_KEYS,
        MK_KEYS, MK_LOADS,
        rk_pattern_json? rk_pattern_json : "null"
    );
    if(rk_pattern_json) {
        gbmem_free(rk_pattern_json);
    }

    int ret = 0;
    if(do_open && ret == 0) {
        ret = phase_open();
    }
    if(do_create && ret == 0) {
        ret = phase_create();
    }
    if(do_tm && ret == 0) {
        ret = phase_tm();
    }
    if(do_read && ret == 0) {
        ret = phase_read();
    }
    if(do_rkey && ret == 0) {
        ret = phase_rkey();
    }
    if(do_keys && ret == 0) {
        ret = phase_keys();
    }
    if(do_cipher && ret == 0) {
        ret = phase_cipher();
    }
    if(do_batch && ret == 0) {
        ret = phase_batch();
    }
    if(do_compress && ret == 0) {
        ret = phase_compress();
    }
    rmrdir(path_database);

    gobj_end();

    if(ret < 0) {
        printf("{\"bench\": \"%s\", \"result\": \"FAILED\"}\n", BENCH);
        return -1;
    }
    return 0;
}
