/****************************************************************************
 *          test_fd_cache_limit.c
 *
 *  The descriptors a master tranger keeps open have a ceiling.
 *
 *  A descriptor was kept from the first write or read of its file until
 *  its topic was closed, two a key: a topic of N keys written, or loaded
 *  with a keyless list, held 2*N of them. Past the limit of open files the
 *  tranger closed those of the topic and went on (an ERROR, "TOO MANY OPEN
 *  FILES"), but whatever else opened a file in the process had failed
 *  before: the topic_var.json of a rowid create, an accept().
 *
 *  Now the descriptors kept, in all the topics of a tranger, are at most
 *  half of the soft limit of open files (counted when the tranger has
 *  opened the files it had room for, and never before an eighth of the
 *  ceiling): at the ceiling they are closed, and a closed file is opened
 *  again by its next write or read. The FILES are counted, not the keys:
 *  a key read across many files (a file a day) holds two descriptors a
 *  file, and up to 7.33.0-and-one a key was counted once, when it entered.
 *
 *  With a soft limit of 512 (256 descriptors):
 *      1. 400 keys are written: no EMFILE, and never more than half of the
 *         limit (plus the eighth between two counts) held.
 *      2. A keyless list loads the 400 keys: the same.
 *      3. Every key is written again, with an iterator open on one of
 *         them from before: its page has the two records, and a keyless
 *         list gets the two of every key, in their order (a file closed
 *         under a writer or a reader is the same file when opened again).
 *      4. A second topic, 12 keys of 60 day files each (1440 descriptors
 *         if all were kept): written, and loaded twice by a keyless list.
 *         No EMFILE, the ceiling held, every record in its order. Red
 *         before: 12 keys were under the ceiling of keys, and the load ran
 *         out ("TOO MANY OPEN FILES 3").
 *         The shutdown leaves no descriptor.
 *
 *  A FOLLOWER (a tranger that is not the master) has the same ceiling for
 *  the descriptors it opened by path, and keeps the ones an rt_disk feed
 *  reads a key through (checked to be the life of the key: `rd_fd_life`):
 *      5. A feed of the follower is handed a new record of 10 keys: their
 *         files stay open, as the life of each key.
 *      6. A keyless list of the follower loads the 400 keys, twice: no
 *         EMFILE, never more than the ceiling held on top of what it held,
 *         and the descriptors of the 10 keys are the same ones. Up to
 *         7.33.0 a follower kept two descriptors of every key it read: it
 *         ran out, logged "TOO MANY OPEN FILES 3" and closed them all,
 *         those of the feed too.
 *      7. One record more of the 10 keys reaches the feed.
 *      8. A feed on the topic of 12 keys of many files is handed a record
 *         of each: the two descriptors of that file of each key are its
 *         life. The follower loads the 12 keys twice (more than 1440
 *         descriptors if all were kept): no EMFILE, the ceiling held on
 *         top of what it held, the 24 descriptors of the lives the same
 *         ones, and one record more reaches the feed. Red before: a key
 *         with a life was not counted, whatever files it had, and the
 *         follower ran out.
 *         The shutdown leaves no descriptor.
 *
 *  A MASTER that feeds itself by disk (rt_disk, a configuration of tests)
 *  has those marks too:
 *      9. It writes a record of 40 of the 400 keys and of the 12 keys of
 *         many files, and reads their links; then it loads every key.
 *         What `rd_fd_life` says of a file is said of descriptors it
 *         keeps: the files closed at the ceiling took their mark. Red
 *         before: the marks of closed files stayed (harmless in a
 *         master, whose keys/<key>/ is what it wrote).
 *
 *  A process with MORE TRANGERS than the timeranger remembers the room of
 *  (8: the files each can open before its descriptors are counted):
 *     10. One tranger writes its 400 keys, and after each key nine others
 *         open their topic, write a record and close it. So the first one
 *         has lost its place at each of its opens, and takes the one of
 *         another: it must count again, not go on with the room of that
 *         one. No EMFILE, never more than half of the limit held (and the
 *         two of each of the others), and every record in its order.
 *
 *  The ceiling is of a tranger, so two of them can use up the limit. Then a
 *  file cannot be opened (EMFILE), and the tranger closes the descriptors
 *  of that topic and opens it again:
 *     11. A first tranger holds its 256 descriptors. A second one writes
 *         200 keys (400 descriptors): one ERROR, "TOO MANY OPEN FILES 2",
 *         and every record is written. Its topic is closed and opened
 *         again, and a keyless list loads the 200 keys: one ERROR,
 *         "TOO MANY OPEN FILES 3", and every record is read. It is done
 *         twice, the second time with one descriptor more in use: once the
 *         content of a record finds no descriptor, once its md2.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <sys/resource.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_fd_cache_limit"
#define DATABASE    "tr_fd_cache_limit"
#define TOPIC_NAME  "topic_fd_cache"
#define KEYS        400
#define SOFT_LIMIT  512
#define CEILING     (SOFT_LIMIT/2 + SOFT_LIMIT/16)  // descriptors: half of the limit, and an eighth of that between two counts
#define TOPIC_FILES "topic_fd_files"
#define FILE_KEYS   12
#define FILE_DAYS   60
#define MASTER_FEED_KEYS    40      // the keys a master fed by disk reads the links of
#define DAY1        946684800   // 2000-01-01
#define FEED_KEYS   10          // the keys the follower's feed is handed records of
#define DATABASE_LIGHT  "tr_fd_cache_limit_light"   // the directory of the light trangers
#define LIGHT_TRANGERS  9       // with the heavy one, more than the rooms remembered (8)
#define FIRST_KEYS      (SOFT_LIMIT/4)  // two descriptors each: the first tranger at its ceiling
#define SECOND_KEYS     200     // more than what is left holds, less than twice that

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE int records_of_key[KEYS];
PRIVATE int records_out_of_order = 0;
PRIVATE int records_unknown = 0;
PRIVATE int feed_records = 0;
PRIVATE int days_of_key[FILE_KEYS];

/***************************************************************
 *              Helpers
 ***************************************************************/
PRIVATE int count_open_fds(void)    // -1: /proc/self/fd cannot be listed
{
    DIR *d = opendir("/proc/self/fd");
    if(!d) {
        return -1;
    }
    int n = 0;
    struct dirent *e;
    while((e = readdir(d))) {
        if(e->d_name[0] != '.') {
            n++;
        }
    }
    closedir(d);
    return n - 1;   // not the one of this listing
}

PRIVATE int append_one(json_t *tranger, int k, int seq)
{
    char key[32];
    char content[32];
    snprintf(key, sizeof(key), "key%04d", k);
    snprintf(content, sizeof(content), "%d", seq);
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, (uint64_t)(DAY1 + seq), 0, &md,
        json_pack("{s:s, s:I, s:s}", "id", key, "tm", (json_int_t)(DAY1 + seq), "content", content)
    );
}

/*
 *  The records of a key must come as 1, 2, ...
 */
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
    int k = -1;
    if(strlen(key) != 7 || strncmp(key, "key", 3) != 0) {
        records_unknown++;
    } else {
        k = atoi(key + 3);
        if(k < 0 || k >= KEYS) {
            records_unknown++;
            k = -1;
        }
    }
    if(k >= 0) {
        int seq = atoi(kw_get_str(0, jn_record, "content", "0", 0));
        if(seq != records_of_key[k] + 1) {
            records_out_of_order++;
        }
        records_of_key[k]++;
    }
    JSON_DECREF(jn_record)
    return 0;
}

/*
 *  A keyless list with no realtime: every key must give `per_key` records
 */
PRIVATE int load_all(json_t *tranger, const char *what, int per_key)
{
    int result = 0;
    memset(records_of_key, 0, sizeof(records_of_key));
    records_out_of_order = 0;
    records_unknown = 0;

    json_t *list = tranger2_open_list(
        tranger, TOPIC_NAME,
        json_pack("{s:I, s:I}",
            "to_rowid", (json_int_t)-1,     // no realtime
            "load_record_callback", (json_int_t)(uintptr_t)count_record
        ),
        json_object(), "", FALSE, ""
    );
    if(!list) {
        printf("%sERROR%s --> %s: the list did not open\n", On_Red BWhite, Color_Off, what);
        return -1;
    }
    if(json_object_get(list, "load_failed")) {
        printf("%sERROR%s --> %s: the list says load_failed\n", On_Red BWhite, Color_Off, what);
        result += -1;
    }
    tranger2_close_list(tranger, list);

    int wrong = 0;
    for(int k = 0; k < KEYS; k++) {
        if(records_of_key[k] != per_key) {
            wrong++;
        }
    }
    if(wrong || records_out_of_order || records_unknown) {
        printf("%sERROR%s --> %s: %d keys without their %d records, %d records out of order, %d of unknown keys\n",
            On_Red BWhite, Color_Off, what, wrong, per_key, records_out_of_order, records_unknown);
        result += -1;
    }
    return result;
}

/*
 *  The topic of many files: a record a day of each key, its content the day
 */
PRIVATE int append_day(json_t *tranger, int k, int day)
{
    char key[32];
    char content[32];
    snprintf(key, sizeof(key), "fk%02d", k);
    snprintf(content, sizeof(content), "%d", day);
    json_int_t t = (json_int_t)DAY1 + (json_int_t)(day - 1) * 86400;
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_FILES, (uint64_t)t, 0, &md,
        json_pack("{s:s, s:I, s:s}", "id", key, "tm", t, "content", content)
    );
}

PRIVATE int append_day_of_all(json_t *tranger, int day)
{
    for(int k = 0; k < FILE_KEYS; k++) {
        if(append_day(tranger, k, day) < 0) {
            printf("%sERROR%s --> the record of day %d of key %d not appended\n",
                On_Red BWhite, Color_Off, day, k);
            return -1;
        }
    }
    return 0;
}

/*
 *  The days of a key must come as 1, 2, ...
 */
PRIVATE int count_day(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record
)
{
    int k = (strlen(key) == 4 && strncmp(key, "fk", 2) == 0)? atoi(key + 2) : -1;
    if(k < 0 || k >= FILE_KEYS) {
        records_unknown++;
    } else {
        int day = atoi(kw_get_str(0, jn_record, "content", "0", 0));
        if(day != days_of_key[k] + 1) {
            records_out_of_order++;
        }
        days_of_key[k]++;
    }
    JSON_DECREF(jn_record)
    return 0;
}

/*
 *  A keyless list with no realtime of the topic of many files: every key
 *  must give its `days` records, a file each
 */
PRIVATE int load_days(json_t *tranger, const char *what, int days)
{
    int result = 0;
    memset(days_of_key, 0, sizeof(days_of_key));
    records_out_of_order = 0;
    records_unknown = 0;

    json_t *list = tranger2_open_list(
        tranger, TOPIC_FILES,
        json_pack("{s:I, s:I}",
            "to_rowid", (json_int_t)-1,     // no realtime
            "load_record_callback", (json_int_t)(uintptr_t)count_day
        ),
        json_object(), "", FALSE, ""
    );
    if(!list) {
        printf("%sERROR%s --> %s: the list did not open\n", On_Red BWhite, Color_Off, what);
        return -1;
    }
    if(json_object_get(list, "load_failed")) {
        printf("%sERROR%s --> %s: the list says load_failed\n", On_Red BWhite, Color_Off, what);
        result += -1;
    }
    tranger2_close_list(tranger, list);

    int wrong = 0;
    for(int k = 0; k < FILE_KEYS; k++) {
        if(days_of_key[k] != days) {
            wrong++;
        }
    }
    if(wrong || records_out_of_order || records_unknown) {
        printf("%sERROR%s --> %s: %d keys without their %d records, %d records out of order, %d of unknown keys\n",
            On_Red BWhite, Color_Off, what, wrong, days, records_out_of_order, records_unknown);
        result += -1;
    }
    return result;
}

/*
 *  A keyless list with no realtime of the 400 keys: `total` records, those
 *  of each key in their order
 */
PRIVATE int load_total(json_t *tranger, const char *what, int total)
{
    memset(records_of_key, 0, sizeof(records_of_key));
    records_out_of_order = 0;
    records_unknown = 0;

    json_t *list = tranger2_open_list(
        tranger, TOPIC_NAME,
        json_pack("{s:I, s:I}",
            "to_rowid", (json_int_t)-1,     // no realtime
            "load_record_callback", (json_int_t)(uintptr_t)count_record
        ),
        json_object(), "", FALSE, ""
    );
    if(!list) {
        printf("%sERROR%s --> %s: the list did not open\n", On_Red BWhite, Color_Off, what);
        return -1;
    }
    BOOL load_failed = json_object_get(list, "load_failed")? TRUE : FALSE;
    tranger2_close_list(tranger, list);

    int records = 0;
    for(int k = 0; k < KEYS; k++) {
        records += records_of_key[k];
    }
    if(load_failed || records != total || records_out_of_order || records_unknown) {
        printf("%sERROR%s --> %s: %d records of %d, %d out of order, %d of unknown keys%s\n",
            On_Red BWhite, Color_Off, what, records, total, records_out_of_order, records_unknown,
            load_failed? ", load_failed" : "");
        return -1;
    }
    return 0;
}

/*
 *  The descriptor a tranger keeps to read a file of a key of the topic of
 *  many files (`ext`: "md2" or "json"); 0 if it keeps none
 */
PRIVATE int day_fd_kept(json_t *tranger, int k, int day, const char *ext)
{
    char key[32];
    char filename[64];
    snprintf(key, sizeof(key), "fk%02d", k);
    time_t t = (time_t)DAY1 + (time_t)(day - 1) * 86400;
    struct tm tm_;
    gmtime_r(&t, &tm_);
    char file_id[32];
    strftime(file_id, sizeof(file_id), "%Y-%m-%d", &tm_);
    snprintf(filename, sizeof(filename), "%s.%s", file_id, ext);
    json_t *topic = tranger2_topic(tranger, TOPIC_FILES);
    return (int)json_integer_value(
        json_object_get(json_object_get(json_object_get(topic, "rd_fd_files"), key), filename)
    );
}

/*
 *  What `rd_fd_life` says of a file is said of the two descriptors kept to
 *  read it. Returns the files it says something of, -1 if one has no
 *  descriptor.
 */
PRIVATE int lives_with_descriptors(const char *topic_name, const char *what, json_t *tranger)
{
    json_t *topic = tranger2_topic(tranger, topic_name);
    json_t *rd_fd_files = json_object_get(topic, "rd_fd_files");
    int lives = 0;
    int orphans = 0;
    const char *key; json_t *life;
    json_object_foreach(json_object_get(topic, "rd_fd_life"), key, life) {
        const char *file_id; json_t *jn_ino;
        json_object_foreach(life, file_id, jn_ino) {
            char md2_name[NAME_MAX];
            char data_name[NAME_MAX];
            snprintf(md2_name, sizeof(md2_name), "%s.md2", file_id);
            snprintf(data_name, sizeof(data_name), "%s.json", file_id);
            json_t *files = json_object_get(rd_fd_files, key);
            lives++;
            if(json_integer_value(json_object_get(files, md2_name)) <= 0 ||
                    json_integer_value(json_object_get(files, data_name)) <= 0) {
                orphans++;
            }
        }
    }
    if(orphans) {
        printf("%sERROR%s --> %s, %s: %d of the %d files rd_fd_life knows the life of have no descriptor kept\n",
            On_Red BWhite, Color_Off, what, topic_name, orphans, lives);
        return -1;
    }
    return lives;
}

PRIVATE int expect_held(const char *what, int base)
{
    int held = count_open_fds() - base;
    if(held < 0 || held > CEILING) {
        printf("%sERROR%s --> %s: %d descriptors held, the most is %d\n",
            On_Red BWhite, Color_Off, what, held, CEILING);
        return -1;
    }
    return 0;
}

/*
 *  A keyless list with no realtime of the follower: the first FEED_KEYS
 *  keys must give `per_feed_key` records, the others 2
 */
PRIVATE int load_all_follower(json_t *tranger, const char *what, int per_feed_key)
{
    int result = 0;
    memset(records_of_key, 0, sizeof(records_of_key));
    records_out_of_order = 0;
    records_unknown = 0;

    json_t *list = tranger2_open_list(
        tranger, TOPIC_NAME,
        json_pack("{s:I, s:I}",
            "to_rowid", (json_int_t)-1,     // no realtime
            "load_record_callback", (json_int_t)(uintptr_t)count_record
        ),
        json_object(), "", FALSE, ""
    );
    if(!list) {
        printf("%sERROR%s --> %s: the list did not open\n", On_Red BWhite, Color_Off, what);
        return -1;
    }
    if(json_object_get(list, "load_failed")) {
        printf("%sERROR%s --> %s: the list says load_failed\n", On_Red BWhite, Color_Off, what);
        result += -1;
    }
    tranger2_close_list(tranger, list);

    int wrong = 0;
    for(int k = 0; k < KEYS; k++) {
        if(records_of_key[k] != (k < FEED_KEYS? per_feed_key : 2)) {
            wrong++;
        }
    }
    if(wrong || records_out_of_order || records_unknown) {
        printf("%sERROR%s --> %s: %d keys without their records, %d records out of order, %d of unknown keys\n",
            On_Red BWhite, Color_Off, what, wrong, records_out_of_order, records_unknown);
        result += -1;
    }
    return result;
}

PRIVATE int count_feed_record(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record_ex,
    json_t *jn_record
)
{
    feed_records++;
    JSON_DECREF(jn_record)
    return 0;
}

PRIVATE void drain(int turns)
{
    for(int i = 0; i < turns; i++) {
        yev_loop_run_once(yev_loop);
    }
}

/*
 *  The descriptor the follower keeps to read the md2 of the day file of a
 *  key; 0 if it keeps none
 */
PRIVATE int md2_fd_kept(json_t *tranger, int k)
{
    char key[32];
    snprintf(key, sizeof(key), "key%04d", k);
    json_t *topic = tranger2_topic(tranger, TOPIC_NAME);
    return (int)json_integer_value(
        json_object_get(
            json_object_get(json_object_get(topic, "rd_fd_files"), key),
            "2000-01-01.md2"
        )
    );
}

/*
 *  The descriptors a feed reads its keys through are the ones it had
 */
PRIVATE int expect_feed_fds_kept(const char *what, json_t *tranger, const int *fds)
{
    int lost = 0;
    for(int k = 0; k < FEED_KEYS; k++) {
        if(fds[k] <= 0 || md2_fd_kept(tranger, k) != fds[k]) {
            lost++;
        }
    }
    json_t *fd_life = json_object_get(tranger2_topic(tranger, TOPIC_NAME), "rd_fd_life");
    if(lost || json_object_size(fd_life) != FEED_KEYS) {
        printf("%sERROR%s --> %s: %d of the %d keys of the feed lost the descriptors it reads them through (%d lives known)\n",
            On_Red BWhite, Color_Off, what, lost, FEED_KEYS, (int)json_object_size(fd_life));
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A master that feeds itself by disk, with the soft limit of do_test()
 *  still on
 ***************************************************************************/
PRIVATE int do_test_master_feed(const char *path_root, int base)
{
    int result = 0;

    set_expected_results("fd cache: a master fed by disk, its files closed at the ceiling", NULL, NULL, NULL, 1);
    json_t *tm = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), yev_loop);
    if(!tm || !tranger2_open_topic(tm, TOPIC_FILES, TRUE) || !tranger2_open_topic(tm, TOPIC_NAME, TRUE)) {
        printf("%sERROR%s --> the master did not open\n", On_Red BWhite, Color_Off);
        if(tm) {
            tranger2_shutdown(tm);
        }
        return -1;
    }
    json_t *feed = tranger2_open_rt_disk(
        tm, TOPIC_FILES, "", NULL, count_feed_record, "rtFM", "", NULL
    );
    json_t *feed_keys = tranger2_open_rt_disk(
        tm, TOPIC_NAME, "", NULL, count_feed_record, "rtFK", "", NULL
    );
    if(!feed || !feed_keys) {
        printf("%sERROR%s --> the feed of the master did not open\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    drain(20);
    int base_open = count_open_fds();   // with what the master and its feeds hold, before any file of a key
    int day = FILE_DAYS + 3;    // the follower's test wrote two days more
    feed_records = 0;
    result += append_day_of_all(tm, day);
    drain(40);
    if(feed_records != FILE_KEYS) {
        printf("%sERROR%s --> the feed of the master was handed %d records of the keys of many files, expected %d\n",
            On_Red BWhite, Color_Off, feed_records, FILE_KEYS);
        result += -1;
    }
    feed_records = 0;
    /*
     *  The master read the link of each record: checked to be the life of
     *  its key, through descriptors it keeps
     */
    int lives = lives_with_descriptors(TOPIC_FILES, "after the master fed by disk read its links", tm);
    if(lives != FILE_KEYS) {
        printf("%sERROR%s --> the master fed by disk knows the life of %d files of the keys of many files, expected %d\n",
            On_Red BWhite, Color_Off, lives, FILE_KEYS);
        result += -1;
    }
    for(int k = FEED_KEYS; k < FEED_KEYS + MASTER_FEED_KEYS; k++) {
        if(append_one(tm, k, 3) < 0) {
            result += -1;
        }
        drain(2);
    }
    drain(40);
    if(feed_records != MASTER_FEED_KEYS) {
        printf("%sERROR%s --> the feed of the master was handed %d records of the 400 keys, expected %d\n",
            On_Red BWhite, Color_Off, feed_records, MASTER_FEED_KEYS);
        result += -1;
    }
    lives = lives_with_descriptors(TOPIC_NAME, "after the master fed by disk read its links", tm);
    if(lives != MASTER_FEED_KEYS) {
        printf("%sERROR%s --> the master fed by disk knows the life of %d files of the 400 keys, expected %d\n",
            On_Red BWhite, Color_Off, lives, MASTER_FEED_KEYS);
        result += -1;
    }

    /*
     *  The loads close them at the ceiling, and their mark with them
     */
    result += load_total(tm, "load of the 400 keys by the master fed by disk",
        4*FEED_KEYS + 3*MASTER_FEED_KEYS + 2*(KEYS - FEED_KEYS - MASTER_FEED_KEYS));
    result += load_days(tm, "first load of the master fed by disk", day);
    result += load_days(tm, "second load of the master fed by disk", day);
    /*  On top of the ceiling, the directory of each key a feed watches  */
    result += expect_held("after the loads of the master fed by disk",
        base_open + FILE_KEYS + MASTER_FEED_KEYS);
    if(lives_with_descriptors(TOPIC_FILES, "after the loads of the master fed by disk", tm) < 0 ||
            lives_with_descriptors(TOPIC_NAME, "after the loads of the master fed by disk", tm) < 0) {
        result += -1;
    }

    /*
     *  And the links of the next records are read
     */
    feed_records = 0;
    for(int k = FEED_KEYS; k < FEED_KEYS + MASTER_FEED_KEYS; k++) {
        if(append_one(tm, k, 4) < 0) {
            result += -1;
        }
        drain(2);
    }
    result += append_day_of_all(tm, day + 1);
    drain(40);
    if(feed_records != MASTER_FEED_KEYS + FILE_KEYS) {
        printf("%sERROR%s --> after the loads the feeds of the master were handed %d records, expected %d\n",
            On_Red BWhite, Color_Off, feed_records, MASTER_FEED_KEYS + FILE_KEYS);
        result += -1;
    }
    if(lives_with_descriptors(TOPIC_FILES, "after one record more of the master fed by disk", tm) < 0 ||
            lives_with_descriptors(TOPIC_NAME, "after one record more of the master fed by disk", tm) < 0) {
        result += -1;
    }
    result += load_days(tm, "third load of the master fed by disk", day + 1);
    result += load_total(tm, "last load of the 400 keys by the master fed by disk",
        4*FEED_KEYS + 4*MASTER_FEED_KEYS + 2*(KEYS - FEED_KEYS - MASTER_FEED_KEYS));
    if(feed_keys) {
        tranger2_close_rt_disk(tm, feed_keys);
    }
    if(feed) {
        tranger2_close_rt_disk(tm, feed);
    }
    drain(10);
    tranger2_shutdown(tm);
    drain(10);
    if(count_open_fds() != base) {
        printf("%sERROR%s --> %d descriptors left open by the shutdown of the master fed by disk\n",
            On_Red BWhite, Color_Off, count_open_fds() - base);
        result += -1;
    }
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  The follower and the topic of many files: `tf` is open, `tm` writes
 ***************************************************************************/
PRIVATE int do_test_follower_files(json_t *tm, json_t *tf)
{
    int result = 0;
    int day = FILE_DAYS + 1;

    set_expected_results("fd cache: a follower loads keys of many files", NULL, NULL, NULL, 1);
    if(!tranger2_open_topic(tm, TOPIC_FILES, TRUE) || !tranger2_open_topic(tf, TOPIC_FILES, TRUE)) {
        printf("%sERROR%s --> the topic of many files did not open\n", On_Red BWhite, Color_Off);
        return -1;
    }
    json_t *feed = tranger2_open_rt_disk(
        tf, TOPIC_FILES, "", NULL, count_feed_record, "rtFF", "", NULL
    );
    if(!feed) {
        printf("%sERROR%s --> the feed of the follower on the topic of many files did not open\n",
            On_Red BWhite, Color_Off);
        return -1;
    }
    drain(20);
    feed_records = 0;
    result += append_day_of_all(tm, day);
    drain(40);
    int life_fds[FILE_KEYS][2];
    int lost = 0;
    for(int k = 0; k < FILE_KEYS; k++) {
        life_fds[k][0] = day_fd_kept(tf, k, day, "md2");
        life_fds[k][1] = day_fd_kept(tf, k, day, "json");
        if(life_fds[k][0] <= 0 || life_fds[k][1] <= 0) {
            lost++;
        }
    }
    if(feed_records != FILE_KEYS || lost || lives_with_descriptors(TOPIC_FILES, "after the feed read", tf) != FILE_KEYS) {
        printf("%sERROR%s --> the feed was handed %d records of the %d keys of many files, %d without the descriptors of their life\n",
            On_Red BWhite, Color_Off, feed_records, FILE_KEYS, lost);
        result += -1;
    }

    int base_open = count_open_fds();   // with what the master, the feeds and their keys hold
    for(int i = 0; i < 2; i++) {
        result += load_days(tf, "load of the keys of many files by the follower", day);
        result += expect_held("after a load of the keys of many files by the follower", base_open);
        lost = 0;
        for(int k = 0; k < FILE_KEYS; k++) {
            if(day_fd_kept(tf, k, day, "md2") != life_fds[k][0] ||
                    day_fd_kept(tf, k, day, "json") != life_fds[k][1]) {
                lost++;
            }
        }
        if(lost || lives_with_descriptors(TOPIC_FILES, "after a load by the follower", tf) != FILE_KEYS) {
            printf("%sERROR%s --> %d of the %d keys of many files lost the descriptors of their life\n",
                On_Red BWhite, Color_Off, lost, FILE_KEYS);
            result += -1;
        }
    }

    feed_records = 0;
    result += append_day_of_all(tm, day + 1);
    drain(40);
    if(feed_records != FILE_KEYS) {
        printf("%sERROR%s --> after the loads the feed was handed %d records of the keys of many files, expected %d\n",
            On_Red BWhite, Color_Off, feed_records, FILE_KEYS);
        result += -1;
    }
    result += load_days(tf, "last load of the keys of many files by the follower", day + 1);
    tranger2_close_rt_disk(tf, feed);
    drain(10);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A follower, with the soft limit of do_test() still on
 ***************************************************************************/
PRIVATE int do_test_follower(const char *path_root, int base)
{
    int result = 0;

    set_expected_results("fd cache: a follower's feed keeps the files of its keys", NULL, NULL, NULL, 1);
    json_t *tm = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), yev_loop);
    json_t *tf = tm? tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path_root,
        "database", DATABASE,
        "master", 0,
        "on_critical_error", 0
    ), yev_loop) : NULL;
    BOOL opened = (tm && tf && tranger2_open_topic(tm, TOPIC_NAME, TRUE))? TRUE : FALSE;
    if(opened) {
        /*
         *  A feed is given, at its open, the files written in the second its
         *  follower read the topic: here only the keys of FEED_KEYS have a life
         */
        sleep(2);
        opened = tranger2_open_topic(tf, TOPIC_NAME, TRUE)? TRUE : FALSE;
    }
    if(!opened) {
        printf("%sERROR%s --> the master and the follower did not open\n", On_Red BWhite, Color_Off);
        if(tf) {
            tranger2_shutdown(tf);
        }
        if(tm) {
            tranger2_shutdown(tm);
        }
        return -1;
    }
    json_t *feed = tranger2_open_rt_disk(
        tf, TOPIC_NAME, "", NULL, count_feed_record, "rtFD", "", NULL
    );
    if(!feed) {
        printf("%sERROR%s --> the feed of the follower did not open\n", On_Red BWhite, Color_Off);
        result += -1;
    }
    drain(20);
    feed_records = 0;
    for(int k = 0; k < FEED_KEYS; k++) {
        if(append_one(tm, k, 3) < 0) {
            result += -1;
        }
    }
    drain(40);
    int feed_fds[FEED_KEYS];
    for(int k = 0; k < FEED_KEYS; k++) {
        feed_fds[k] = md2_fd_kept(tf, k);
    }
    if(feed_records != FEED_KEYS) {
        printf("%sERROR%s --> the feed was handed %d records, expected %d\n",
            On_Red BWhite, Color_Off, feed_records, FEED_KEYS);
        result += -1;
    }
    result += expect_feed_fds_kept("after the feed read its keys", tf, feed_fds);
    result += test_json(NULL);

    set_expected_results("fd cache: a follower loads the 400 keys", NULL, NULL, NULL, 1);
    int base_open = count_open_fds();   // with what the master, the feed and its keys hold
    result += load_all_follower(tf, "first load of the follower", 3);
    result += expect_held("after the first load of the follower", base_open);
    result += expect_feed_fds_kept("after the first load of the follower", tf, feed_fds);
    result += load_all_follower(tf, "second load of the follower", 3);
    result += expect_held("after the second load of the follower", base_open);
    result += expect_feed_fds_kept("after the second load of the follower", tf, feed_fds);
    result += test_json(NULL);

    set_expected_results("fd cache: the feed goes on, and the shutdown", NULL, NULL, NULL, 1);
    feed_records = 0;
    for(int k = 0; k < FEED_KEYS; k++) {
        if(append_one(tm, k, 4) < 0) {
            result += -1;
        }
    }
    drain(40);
    if(feed_records != FEED_KEYS) {
        printf("%sERROR%s --> after the loads the feed was handed %d records, expected %d\n",
            On_Red BWhite, Color_Off, feed_records, FEED_KEYS);
        result += -1;
    }
    result += expect_feed_fds_kept("after one record more", tf, feed_fds);
    result += load_all_follower(tf, "third load of the follower", 4);
    result += test_json(NULL);

    result += do_test_follower_files(tm, tf);

    set_expected_results("fd cache: the shutdown of the follower", NULL, NULL, NULL, 1);
    if(feed) {
        tranger2_close_rt_disk(tf, feed);
    }
    drain(10);
    tranger2_shutdown(tf);
    tranger2_shutdown(tm);
    drain(10);
    if(count_open_fds() != base) {
        printf("%sERROR%s --> %d descriptors left open by the shutdown of the follower\n",
            On_Red BWhite, Color_Off, count_open_fds() - base);
        result += -1;
    }
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A master with its topic TOPIC_NAME just created. NULL: said
 ***************************************************************************/
PRIVATE json_t *open_master_with_topic(const char *path, const char *database)
{
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i}",
        "path", path,
        "database", database,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK
    ), 0);
    if(!tranger) {
        printf("%sERROR%s --> the tranger %s did not start\n", On_Red BWhite, Color_Off, database);
        return NULL;
    }
    if(!tranger2_create_topic(
        tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key,
        json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
        0
    )) {
        printf("%sERROR%s --> the topic of %s was not created\n", On_Red BWhite, Color_Off, database);
        tranger2_shutdown(tranger);
        return NULL;
    }
    return tranger;
}

/***************************************************************************
 *  A heavy tranger that loses its room at each of its opens
 ***************************************************************************/
PRIVATE int do_test_many_trangers(const char *path_root, int base)
{
    int result = 0;
    char path_heavy[PATH_MAX];
    char path_light[PATH_MAX];
    build_path(path_heavy, sizeof(path_heavy), path_root, DATABASE, NULL);
    build_path(path_light, sizeof(path_light), path_root, DATABASE_LIGHT, NULL);
    rmrdir(path_heavy);
    rmrdir(path_light);
    mkrdir(path_light, 02770);

    json_t *starts = json_array();
    for(int i = 0; i < LIGHT_TRANGERS + 1; i++) {
        json_array_append_new(starts, json_pack("{s:s}", "msg", "Creating __timeranger2__.json"));
        json_array_append_new(starts, json_pack("{s:s}", "msg", "Creating topic"));
    }
    set_expected_results("fd cache: ten trangers in turn", starts, NULL, NULL, 1);

    json_t *lights[LIGHT_TRANGERS] = {0};
    json_t *heavy = open_master_with_topic(path_root, DATABASE);
    BOOL opened = heavy? TRUE : FALSE;
    for(int i = 0; opened && i < LIGHT_TRANGERS; i++) {
        char database[NAME_MAX];
        snprintf(database, sizeof(database), "light%d", i);
        lights[i] = open_master_with_topic(path_light, database);
        opened = lights[i]? TRUE : FALSE;
    }
    if(!opened) {
        result += -1;
    }

    int base_open = count_open_fds();
    int most = 0;
    for(int k = 0; opened && result == 0 && k < KEYS; k++) {
        if(append_one(heavy, k, 1) < 0) {
            printf("%sERROR%s --> ten trangers: the record of key %d not appended\n",
                On_Red BWhite, Color_Off, k);
            result += -1;
        }
        for(int i = 0; i < LIGHT_TRANGERS; i++) {
            tranger2_close_topic(lights[i], TOPIC_NAME);
            if(!tranger2_open_topic(lights[i], TOPIC_NAME, TRUE) ||
                    append_one(lights[i], 0, k + 1) < 0) {
                printf("%sERROR%s --> ten trangers: the record %d of the light %d not appended\n",
                    On_Red BWhite, Color_Off, k + 1, i);
                result += -1;
            }
        }
        int held = count_open_fds() - base_open;
        if(held > most) {
            most = held;
        }
    }
    if(opened && (most < SOFT_LIMIT/4 || most > SOFT_LIMIT/2 + 2*LIGHT_TRANGERS)) {
        printf("%sERROR%s --> ten trangers: %d descriptors held, expected up to %d (and more than %d)\n",
            On_Red BWhite, Color_Off, most, SOFT_LIMIT/2 + 2*LIGHT_TRANGERS, SOFT_LIMIT/4);
        result += -1;
    }

    if(opened) {
        result += load_all(heavy, "the heavy of ten trangers", 1);
    }
    for(int i = 0; i < LIGHT_TRANGERS; i++) {
        if(opened) {
            result += load_total(lights[i], "a light of ten trangers", KEYS);
        }
        if(lights[i]) {
            tranger2_shutdown(lights[i]);
        }
    }
    if(heavy) {
        tranger2_shutdown(heavy);
    }
    if(count_open_fds() != base) {
        printf("%sERROR%s --> ten trangers: %d descriptors left open by the shutdowns\n",
            On_Red BWhite, Color_Off, count_open_fds() - base);
        result += -1;
    }
    result += test_json(NULL);
    rmrdir(path_light);
    return result;
}

/***************************************************************************
 *  Two trangers that use up the limit: what the second one does when it
 *  cannot open a file. `one_more`: with one descriptor more in use
 ***************************************************************************/
PRIVATE int do_test_no_descriptors_left(const char *path_root, int base, BOOL one_more)
{
    int result = 0;
    const char *what = one_more? "no descriptors left, one more in use" : "no descriptors left";
    char path_first[PATH_MAX];
    char path_light[PATH_MAX];
    build_path(path_first, sizeof(path_first), path_root, DATABASE, NULL);
    build_path(path_light, sizeof(path_light), path_root, DATABASE_LIGHT, NULL);
    rmrdir(path_first);
    rmrdir(path_light);
    mkrdir(path_light, 02770);

    set_expected_results(what,
        json_pack("[{s:s},{s:s},{s:s},{s:s},{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic",
            "msg", "TOO MANY OPEN FILES 2",
            "msg", "TOO MANY OPEN FILES 3"
        ),
        NULL, NULL, 1
    );

    int fd = one_more? dup(STDOUT_FILENO) : -1;
    json_t *first = open_master_with_topic(path_root, DATABASE);
    json_t *second = first? open_master_with_topic(path_light, "second") : NULL;
    if(!second || (one_more && fd < 0)) {
        result += -1;
    }
    for(int k = 0; result == 0 && k < FIRST_KEYS; k++) {
        result += append_one(first, k, 1);
    }
    for(int k = 0; result == 0 && k < SECOND_KEYS; k++) {
        if(append_one(second, k, 1) < 0) {
            printf("%sERROR%s --> %s: the record of key %d not appended\n",
                On_Red BWhite, Color_Off, what, k);
            result += -1;
        }
    }
    if(result == 0) {
        tranger2_close_topic(second, TOPIC_NAME);
        if(!tranger2_open_topic(second, TOPIC_NAME, TRUE)) {
            result += -1;
        } else {
            result += load_total(second, what, SECOND_KEYS);
        }
    }

    if(second) {
        tranger2_shutdown(second);
    }
    if(first) {
        tranger2_shutdown(first);
    }
    if(fd >= 0) {
        close(fd);
    }
    if(count_open_fds() != base) {
        printf("%sERROR%s --> %s: %d descriptors left open by the shutdowns\n",
            On_Red BWhite, Color_Off, what, count_open_fds() - base);
        result += -1;
    }
    result += test_json(NULL);
    rmrdir(path_light);
    return result;
}

/***************************************************************************
 *  do_test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    char path_root[PATH_MAX];
    char path_database[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    /*
     *  The test lowers its soft limit and keeps its hard one. With a hard
     *  limit above fs.nr_open Linux refuses that (EPERM): a shell of the
     *  console of an agent started with LimitNOFILE=infinity has one. So
     *  the hard limit comes down to fs.nr_open first, as a yuno does at its
     *  start.
     */
    if(cap_open_files_limit_to_nr_open(0, NULL, NULL) < 0) {
        printf("%sERROR%s --> the hard limit of open files cannot be lowered to fs.nr_open: %s\n",
            On_Red BWhite, Color_Off, strerror(errno));
        return -1;
    }

    struct rlimit rl_saved;
    if(getrlimit(RLIMIT_NOFILE, &rl_saved) < 0 || rl_saved.rlim_cur < SOFT_LIMIT) {
        printf("%sERROR%s --> the soft limit of open files is under %d, or cannot be read\n",
            On_Red BWhite, Color_Off, SOFT_LIMIT);
        return -1;
    }
    struct rlimit rl = rl_saved;
    rl.rlim_cur = SOFT_LIMIT;
    if(setrlimit(RLIMIT_NOFILE, &rl) < 0) {
        printf("%sERROR%s --> setrlimit(RLIMIT_NOFILE, soft %d) failed: %s\n",
            On_Red BWhite, Color_Off, SOFT_LIMIT, strerror(errno));
        return -1;
    }
    int base = count_open_fds();

    set_expected_results(
        "fd cache: 400 keys written under a limit of 512 files",
        json_pack("[{s:s},{s:s}]",
            "msg", "Creating __timeranger2__.json",
            "msg", "Creating topic"
        ),
        NULL, NULL, 1
    );
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", 1,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), 0);
    if(!tranger || !tranger2_create_topic(
        tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key,
        json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
        0
    )) {
        if(tranger) {
            tranger2_shutdown(tranger);
        }
        setrlimit(RLIMIT_NOFILE, &rl_saved);
        return -1;
    }
    int base_open = count_open_fds();   // with what the tranger and its topic hold
    for(int k = 0; k < KEYS; k++) {
        if(append_one(tranger, k, 1) < 0) {
            printf("%sERROR%s --> the first record of key %d not appended\n",
                On_Red BWhite, Color_Off, k);
            result += -1;
            break;
        }
        if((k % 50) == 49) {
            result += expect_held("while the keys are written", base_open);
        }
    }
    result += expect_held("after the keys are written", base_open);
    result += test_json(NULL);

    set_expected_results("fd cache: a keyless list loads the 400 keys", NULL, NULL, NULL, 1);
    result += load_all(tranger, "first load", 1);
    result += expect_held("after the first load", base_open);
    result += test_json(NULL);

    set_expected_results("fd cache: files closed under a writer and a reader", NULL, NULL, NULL, 1);
    json_t *it = tranger2_open_iterator(
        tranger, TOPIC_NAME, "key0000", json_object(), NULL, "pager", "", NULL, NULL
    );
    json_t *page = tranger2_iterator_get_page(tranger, it, 1, 100, FALSE);
    if(kw_get_int(0, page, "total_rows", -1, 0) != 1) {
        printf("%sERROR%s --> the iterator of key0000 does not see its record\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(page)
    for(int k = 0; k < KEYS; k++) {
        if(append_one(tranger, k, 2) < 0) {
            printf("%sERROR%s --> the second record of key %d not appended\n",
                On_Red BWhite, Color_Off, k);
            result += -1;
            break;
        }
    }
    result += expect_held("after the keys are written again", base_open);
    page = tranger2_iterator_get_page(tranger, it, 1, 100, FALSE);
    json_t *data = json_object_get(page, "data");
    if(kw_get_int(0, page, "total_rows", -1, 0) != 2 || json_array_size(data) != 2 ||
            strcmp(kw_get_str(0, json_array_get(data, 0), "content", "", 0), "1") != 0 ||
            strcmp(kw_get_str(0, json_array_get(data, 1), "content", "", 0), "2") != 0) {
        printf("%sERROR%s --> the iterator of key0000 does not page its two records\n",
            On_Red BWhite, Color_Off);
        result += -1;
    }
    JSON_DECREF(page)
    tranger2_close_iterator(tranger, it);
    result += load_all(tranger, "second load", 2);
    result += expect_held("after the second load", base_open);
    result += test_json(NULL);

    set_expected_results(
        "fd cache: 12 keys of 60 files each",
        json_pack("[{s:s}]", "msg", "Creating topic"),
        NULL, NULL, 1
    );
    if(!tranger2_create_topic(
        tranger, TOPIC_FILES, "id", "tm", NULL, sf_string_key,
        json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
        0
    )) {
        printf("%sERROR%s --> the topic of many files not created\n", On_Red BWhite, Color_Off);
        result += -1;
    } else {
        for(int day = 1; day <= FILE_DAYS; day++) {
            if(append_day_of_all(tranger, day) < 0) {
                result += -1;
                break;
            }
        }
        result += expect_held("after the keys of many files are written", base_open);
        result += load_days(tranger, "first load of the keys of many files", FILE_DAYS);
        result += expect_held("after the first load of the keys of many files", base_open);
        result += load_days(tranger, "second load of the keys of many files", FILE_DAYS);
        result += expect_held("after the second load of the keys of many files", base_open);
    }
    result += test_json(NULL);

    set_expected_results("fd cache: shutdown", NULL, NULL, NULL, 1);
    tranger2_shutdown(tranger);
    if(count_open_fds() != base) {
        printf("%sERROR%s --> %d descriptors left open by the shutdown\n",
            On_Red BWhite, Color_Off, count_open_fds() - base);
        result += -1;
    }
    result += test_json(NULL);

    result += do_test_follower(path_root, base);
    result += do_test_master_feed(path_root, base);
    result += do_test_many_trangers(path_root, base);
    result += do_test_no_descriptors_left(path_root, base, FALSE);
    result += do_test_no_descriptors_left(path_root, base, TRUE);

    setrlimit(RLIMIT_NOFILE, &rl_saved);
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
