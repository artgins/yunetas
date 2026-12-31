/****************************************************************************
 *          test_compress.c
 *
 *          The compressed files of a key (tranger2_open_compress(),
 *          DESIGN-compression.md).
 *
 *          The rule is that nobody who reads the store sees a difference. So
 *          each case takes a picture of all that a reader gets (every page of
 *          an iterator, forward and backward, with the metadata), does its
 *          work, and compares the picture: in the same process, and after a
 *          new open of the store.
 *
 *      1. Compress. The old files with something to gain are compressed, the
 *         one of today and the small ones are not. A second pass does nothing.
 *      2. A late record in a compressed file. It is read, it is in the store
 *         after a new open, and its small .json stays. When it grows, the next
 *         pass merges it.
 *      3. The content of a deleted record is wiped in a compressed file.
 *      4. What a crash leaves: the content in the two files, files with no
 *         end. The open of a master and the next pass clean it.
 *      5. Expand: the bytes of the store are the ones it had.
 *      6. A follower that had the files open before they were compressed, and
 *         a late record after it. And a record that the master wipes: the
 *         follower skips it.
 *      7. The purge and the archive take a compressed file.
 *      8. A damaged block: its records are not read (logged), the others are.
 *      9. The job in slices, with a file that is written meanwhile: it is left
 *         for the next pass.
 *     10. A disk that gets full (RLIMIT_FSIZE, in a child): the job stops, the
 *         store is as it was.
 *     11. What is refused.
 *     12. An encrypted store: no text in the files, no record without the
 *         keys. Expanded, each record is encrypted again.
 *     13. The same with a key of a group.
 *     14. A store whose records were plain before it had keys.
 *     15. What happens to the store while a job is in the middle of a file: a
 *         record of it is wiped, a late record arrives when it is expanded,
 *         another job wants it, the keys are read again, the topic is closed
 *         and opened.
 *     16. A follower that has only the file of the late records open, and the
 *         master expands it. And a hole whose compressed file is not there.
 *     17. A store with keys only to read ("encrypt": false): what is plain is
 *         compressed plain, what has encrypted records is encrypted.
 *     18. A wipe that failed (a full disk) is done by the next one, and so is
 *         the one of a record that was deleted with no wipe. The mark of
 *         its row reaches the disk before the new file has its name.
 *     19. A row with no content, and the files that the report says are left.
 *     20. The keys of a compressed file are the ones of its records, whatever
 *         the group of the key is now: they go away with the group that they
 *         were written with, and only with it. A file with records of two
 *         groups is left as it is, and one of plain records is of the store.
 *     21. A pass that is repeated looks again at an old file that got late
 *         records: one that had nothing to gain, one that was not there, and
 *         the ones that got them while a pass was at work. It does not look
 *         again at a file that is left for good, and it does at one that was
 *         left for a key that comes back.
 *     22. A content that a crash left in the two files goes away also when a
 *         late record came after it, with a small content too. A wipe does
 *         not write in the hole of a tail, and one that did not come to its
 *         end is finished. The records of a few bytes with keys.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/resource.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_compress"
#define TOPIC_NAME  "tracks"
#define DAY         86400
#define DAY1        946684800   // 2000-01-01
#define KEY_1       "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
#define SECRET      "the-secret-of-the-record"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char database[NAME_MAX] = "store";

/*  The title of a check, with the kind of the store  */
#define WHAT(text) (snprintf(what, sizeof(what), "%s, %s", kind, text), what)

typedef enum {PLAIN, KEYS, GROUPS} cipher_t;
PRIVATE cipher_t cipher = PLAIN;

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int fail(const char *what, const char *why)
{
    printf("%sERROR%s --> %s: %s\n", On_Red BWhite, Color_Off, what, why);
    return -1;
}

PRIVATE int expect_int(const char *what, json_int_t got, json_int_t expected)
{
    if(got != expected) {
        printf("%sERROR%s --> %s: %" JSON_INTEGER_FORMAT ", expected %" JSON_INTEGER_FORMAT "\n",
            On_Red BWhite, Color_Off, what, got, expected);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  A command on the directory of the keys. Return its exit code
 ***************************************************************************/
PRIVATE json_t *min_sdk(void)       // the log of the first compressed file of a store
{
    return json_pack("[{s:s}]",
        "msg", "An SDK older than this cannot open the store from now on"
    );
}

PRIVATE int in_keys(const char *command)
{
    char cmd[PATH_MAX + 1024];
    snprintf(cmd, sizeof(cmd), "cd '%s/%s/%s/keys' && { %s; }", path_root, database, TOPIC_NAME, command);
    int status = system(cmd);
    return WIFEXITED(status)? WEXITSTATUS(status): -1;
}

/***************************************************************************
 *  The files were written long ago
 ***************************************************************************/
PRIVATE void age_files(void)
{
    in_keys("find . -name '*.json' -exec touch -d '2001-01-01' {} +");
}

PRIVATE json_t *open_store(BOOL master)
{
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", database,
        "master", master,
        "on_critical_error", 0,
        "filename_mask", "%Y-%m-%d"
    ), 0);
    if(tranger && cipher != PLAIN) {
        tranger2_set_keys(tranger, json_pack("{s:{s:s}}", "keys", "1", KEY_1));
    }
    if(tranger && cipher == GROUPS) {
        char path[PATH_MAX];
        build_path(path, sizeof(path), path_root, "groups", NULL);
        tranger2_set_groups_dir(tranger, path, TRUE);
        tranger2_set_key_group(tranger, TOPIC_NAME, "A", "people-A");
    }
    return tranger;
}

PRIVATE int add(json_t *tranger, const char *key, uint64_t t, int v, const char *text)
{
    md2_record_ex_t md;
    return tranger2_append_record(tranger, TOPIC_NAME, t, (uint16_t)(v % 5), &md,
        json_pack("{s:s, s:I, s:i, s:s}",
            "id", key, "tm", (json_int_t)(t - (uint64_t)(v % 3)), "v", v, "text", text));
}

/***************************************************************************
 *  A new store. Key "A": three days of 400 records, one record larger than a
 *  block, and a day with the times mixed. Key "B": two small files. Both have
 *  a record of today.
 ***************************************************************************/
PRIVATE json_t *new_store(void)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_root, database, NULL);
    rmrdir(path);
    build_path(path, sizeof(path), path_root, "groups", NULL);
    rmrdir(path);
    mkdir(path, 0700);

    json_t *tranger = open_store(TRUE);
    tranger2_create_topic(
        tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key,
        json_pack("{s:s, s:I}", "id", "", "tm", (json_int_t)0), 0);
    static char text[100*1024];
    int v = 0;
    for(int day = 0; day < 3; day++) {
        for(int i = 0; i < 400; i++, v++) {
            size_t ln = (size_t)((i * 37) % 600);
            if(day == 1 && i == 200) {
                ln = sizeof(text) - 1;
            }
            memset(text, 'a' + v % 20, ln);
            text[ln] = 0;
            if(ln > sizeof(SECRET)) {
                memcpy(text, SECRET, strlen(SECRET));
            }
            uint64_t t = (uint64_t)(DAY1 + day * DAY + (day == 2? (i * 7) % 400: i));
            add(tranger, "A", t, v, text);
        }
    }
    add(tranger, "B", DAY1, 1, "small");
    add(tranger, "B", DAY1 + DAY, 2, "small");
    add(tranger, "A", 0, v, "today");
    add(tranger, "B", 0, 3, "today");
    age_files();
    return tranger;
}

/***************************************************************************
 *  All that a reader gets
 ***************************************************************************/
PRIVATE json_t *picture(json_t *tranger)
{
    json_t *jn_picture = json_object();
    const char *keys[] = {"A", "B", NULL};
    for(int i = 0; keys[i]; i++) {
        json_t *iterator = tranger2_open_iterator(
            tranger, TOPIC_NAME, keys[i], NULL, NULL, "picture", "", NULL, NULL);
        for(int backward = 0; backward < 2; backward++) {
            json_t *jn_rows = json_array();
            json_int_t total = (json_int_t)tranger2_iterator_size(iterator);
            for(json_int_t from = 1; from <= total; from += 100) {
                json_t *page = tranger2_iterator_get_page(tranger, iterator, from, 100, backward);
                json_array_extend(jn_rows, json_object_get(page, "data"));
                JSON_DECREF(page)
            }
            json_object_set_new(jn_picture, backward? (i? "B back": "A back"): (i? "B": "A"), jn_rows);
        }
        tranger2_close_iterator(tranger, iterator);
    }
    return jn_picture;
}

/***************************************************************************
 *  Does a reader get `before`, in this open and in a new one? `before` is
 *  owned. The store is closed and opened: use the tranger returned.
 ***************************************************************************/
PRIVATE json_t *check_picture(const char *what, json_t *tranger, json_t *before, int *result)
{
    json_t *jn_logs = NULL;
    if(in_keys("ls A/*.new 2>/dev/null >&2") == 0) {
        const char *msg = "File of a compression that did not finish removed: the content is where it was";
        jn_logs = json_pack("[{s:s}, {s:s}]", "msg", msg, "msg", msg);
    }
    set_expected_results(what, jn_logs, NULL, NULL, 1);
    json_t *now = picture(tranger);
    if(json_array_size(json_object_get(now, "A")) < 1000 || !json_equal(now, before)) {
        *result += fail(what, "the reader does not get the same");
    }
    JSON_DECREF(now)
    tranger2_shutdown(tranger);
    tranger = open_store(TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    now = picture(tranger);
    if(!json_equal(now, before)) {
        *result += fail(what, "the reader does not get the same after a new open");
    }
    JSON_DECREF(now)
    JSON_DECREF(before)
    *result += test_json(NULL);
    set_expected_results("work", NULL, NULL, NULL, 0);
    return tranger;
}

/***************************************************************************
 *  Compress, or expand, all up to today. `files`: how many are expected
 ***************************************************************************/
PRIVATE int run(const char *what, json_t *tranger, BOOL expand, int files, int files_left)
{
    int result = 0;
    uint64_t now = time_in_seconds();
    json_t *jn_report = expand?
        tranger2_expand_key_files(tranger, TOPIC_NAME, "", now):
        tranger2_compress_key_files(tranger, TOPIC_NAME, "", now);
    result += expect_int(what, kw_get_int(0, jn_report, "files", -1, 0), files);
    result += expect_int(what, kw_get_int(0, jn_report, "files_left", -1, 0), files_left);
    result += expect_int(what, kw_get_bool(0, jn_report, "finished", 0, 0), TRUE);
    json_int_t before = kw_get_int(0, jn_report, "bytes_before", 0, 0);
    json_int_t after = kw_get_int(0, jn_report, "bytes_after", 0, 0);
    if(files && (expand? after <= before: after * 2 >= before)) {
        result += fail(what, "the sizes are not the ones expected");
    }
    JSON_DECREF(jn_report)
    return result;
}

/***************************************************************************
 *  Cases 1 to 5, for each kind of store
 ***************************************************************************/
PRIVATE int test_store(const char *kind)
{
    int result = 0;
    char what[256];

    set_expected_results("work", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    in_keys("rm -rf ../../saved; cp -a . ../../saved");

    /*  1  */
    json_t *before = picture(tranger);
    result += run(WHAT("1. compress"), tranger, FALSE, 3, 0);
    result += expect_int(WHAT("1. the files of A"), in_keys(
        "[ $(ls A/*.zjson | wc -l) = 3 -a $(ls A/*.json | wc -l) = 1 -a $(ls B/*.zjson 2>/dev/null | wc -l) = 0 ]"), 0);
    if(cipher != PLAIN) {
        result += expect_int(WHAT("12. no text in the files"),
            in_keys("grep -rq -e '" SECRET "' -e aaaaaaaa ."), 1);
    }
    tranger = check_picture(WHAT("1. compressed"), tranger, before, &result);
    result += run(WHAT("1. again"), tranger, FALSE, 0, 0);

    /*  2  */
    static char text[1024];
    memset(text, 'z', sizeof(text) - 1);
    result += expect_int(WHAT("2. a late record"), add(tranger, "A", DAY1 + 500, 5000, "late"), 0);
    before = picture(tranger);
    result += expect_int(WHAT("2. it is read"),
        kw_get_int(0, json_array_get(json_object_get(before, "A"), 400), "v", -1, 0), 5000);
    tranger = check_picture(WHAT("2. a late record"), tranger, before, &result);
    age_files();
    result += run(WHAT("2. a small tail stays"), tranger, FALSE, 0, 0);
    for(int i = 0; i < 200; i++) {
        result += add(tranger, "A", DAY1 + 501 + (uint64_t)i, 5001 + i, text);
    }
    before = picture(tranger);
    result += run(WHAT("2. written now"), tranger, FALSE, 0, 1);
    age_files();
    result += run(WHAT("2. merged"), tranger, FALSE, 1, 0);
    result += expect_int(WHAT("2. one file"), in_keys("[ ! -e A/2000-01-01.json ]"), 0);
    tranger = check_picture(WHAT("2. merged"), tranger, before, &result);

    /*  3  */
    result += expect_int(WHAT("3. a record is wiped"),
        tranger2_delete_instance(tranger, TOPIC_NAME, "A", DAY1 + 77, 78, TRUE), 0);
    result += expect_int(WHAT("3. in a compressed file"), in_keys("[ -e A/2000-01-01.zjson -a ! -e A/2000-01-01.json ]"), 0);
    before = picture(tranger);
    tranger = check_picture(WHAT("3. a record is wiped"), tranger, before, &result);

    /*  4  */
    in_keys("cp -a ../../saved/A/2000-01-02.json A/; echo x > A/2000-01-02.zjson.new; echo x > A/2000-01-03.json.new");
    before = picture(tranger);
    tranger = check_picture(WHAT("4. what a crash leaves"), tranger, before, &result);
    result += expect_int(WHAT("4. files with no end"), in_keys("ls A/*.new 2>/dev/null >&2"), 2);
    result += run(WHAT("4. the next pass"), tranger, FALSE, 0, 0);
    result += expect_int(WHAT("4. the file twice"), in_keys("[ -e A/2000-01-02.json ]"), 1);

    /*  5  */
    before = picture(tranger);
    result += run(WHAT("5. expand"), tranger, TRUE, 3, 0);
    result += expect_int(WHAT("5. no compressed file"), in_keys("ls A/*.zjson 2>/dev/null >&2"), 2);
    if(cipher == PLAIN) {
        result += expect_int(WHAT("5. the same bytes"), in_keys(
            "cmp A/2000-01-02.json ../../saved/A/2000-01-02.json && cmp A/2000-01-03.json ../../saved/A/2000-01-03.json"), 0);
    } else {
        result += expect_int(WHAT("12. no text after the expansion"),
            in_keys("grep -rq -e '" SECRET "' -e aaaaaaaa ."), 1);
    }
    tranger = check_picture(WHAT("5. expanded"), tranger, before, &result);

    if(cipher != PLAIN) {
        /*  12. With no keys nothing is read  */
        age_files();
        result += run(WHAT("12. compressed again"), tranger, FALSE, 3, 0);
        tranger2_shutdown(tranger);
        cipher_t cipher_ = cipher;
        cipher = PLAIN;
        tranger = open_store(TRUE);
        tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
        json_t *now = picture(tranger);
        int idx; json_t *jn_record;
        json_array_foreach(json_object_get(now, "A"), idx, jn_record) {
            if(json_object_get(jn_record, "v")) {
                result += fail(WHAT("12. with no keys"), "a record is read");
                break;
            }
        }
        JSON_DECREF(now)
        cipher = cipher_;
    }
    tranger2_shutdown(tranger);
    discard_expected_results();
    return result;
}

/***************************************************************************
 *  The metadata of a row of key "A", to read it alone
 ***************************************************************************/
PRIVATE void md_of_row(json_t *tranger, json_int_t rowid, md2_record_ex_t *md)
{
    json_t *iterator = tranger2_open_iterator(
        tranger, TOPIC_NAME, "A", json_pack("{s:I, s:I}", "from_rowid", rowid, "to_rowid", rowid),
        NULL, "one row", "", NULL, NULL);
    json_t *page = tranger2_iterator_get_page(tranger, iterator, 1, 1, FALSE);
    json_t *jn_md = json_object_get(json_array_get(json_object_get(page, "data"), 0), "__md_tranger__");
    memset(md, 0, sizeof(*md));
    md->rowid = (uint64_t)kw_get_int(0, jn_md, "i_rowid", 0, 0);
    md->__t__ = (uint64_t)kw_get_int(0, jn_md, "t", 0, 0);
    md->__tm__ = (uint64_t)kw_get_int(0, jn_md, "tm", 0, 0);
    md->__offset__ = (uint64_t)kw_get_int(0, jn_md, "offset", 0, 0);
    md->__size__ = (uint64_t)kw_get_int(0, jn_md, "size", 0, 0);
    JSON_DECREF(page)
    tranger2_close_iterator(tranger, iterator);
}

/***************************************************************************
 *  The "v" of the record of that metadata, -1 when it is not read
 ***************************************************************************/
PRIVATE json_int_t read_v(json_t *tranger, md2_record_ex_t *md)
{
    json_t *jn_record = tranger2_read_record_content(
        tranger, tranger2_topic(tranger, TOPIC_NAME), "A", md);
    json_int_t v = jn_record? kw_get_int(0, jn_record, "v", -1, 0): -1;
    JSON_DECREF(jn_record)
    return v;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_follower(void)
{
    int result = 0;
    set_expected_results("setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    discard_expected_results();
    set_expected_results("6. a follower", min_sdk(), NULL, NULL, 1);
    json_t *follower = open_store(FALSE);
    tranger2_open_topic(follower, TOPIC_NAME, FALSE);
    json_t *before = picture(follower);     // its files are open now
    result += run("6. compress", tranger, FALSE, 3, 0);
    json_t *now = picture(follower);
    if(!json_equal(now, before)) {
        result += fail("6. a follower", "it does not get the same");
    }
    JSON_DECREF(now)

    /*
     *  A late record: the md2 kept is the same file, the content is not
     */
    result += add(tranger, "A", DAY1 + 500, 5000, "late");
    md2_record_ex_t md;
    md_of_row(tranger, 401, &md);
    result += expect_int("6. a late record", read_v(follower, &md), 5000);

    /*
     *  A record that the master wipes: the follower has the old file open,
     *  and its iterators skip the record
     */
    result += expect_int("6. a record is wiped",
        tranger2_delete_instance(tranger, TOPIC_NAME, "A", DAY1 + 77, 78, TRUE), 0);
    const char *pages[] = {"A", "A back", NULL};
    for(int i = 0; pages[i]; i++) {
        json_t *jn_rows = json_object_get(before, pages[i]);
        size_t idx; json_t *jn_row;
        json_array_foreach(jn_rows, idx, jn_row) {
            if(kw_get_int(0, jn_row, "v", -1, 0) == 77) {
                json_array_remove(jn_rows, idx);
                break;
            }
        }
    }
    now = picture(follower);
    if(json_array_size(json_object_get(now, "A")) != 1200 || !json_equal(now, before)) {
        result += fail("6. a record is wiped", "the follower does not skip it, and only it");
    }
    JSON_DECREF(now)

    JSON_DECREF(before)
    tranger2_shutdown(follower);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_purge(void)
{
    int result = 0;
    char archive[PATH_MAX];
    build_path(archive, sizeof(archive), path_root, "archive", NULL);
    rmrdir(archive);
    mkdir(archive, 0770);

    set_expected_results("setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    discard_expected_results();
    set_expected_results("7. the purge", min_sdk(), NULL, NULL, 1);
    result += run("7. compress", tranger, FALSE, 3, 0);
    result += expect_int("7. archived",
        tranger2_archive_key_files(tranger, TOPIC_NAME, "A", DAY1 + DAY, archive), 400);
    char cmd[2*PATH_MAX + 200];
    snprintf(cmd, sizeof(cmd),
        "[ $(find '%s' -name '2000-01-01.zjson' | wc -l) = 1 -a $(find '%s' -name '2000-01-01.md2' | wc -l) = 1 ]",
        archive, archive);
    if(system(cmd) != 0) {
        result += fail("7. the archive", "it has not the compressed file");
    }
    result += expect_int("7. purged",
        tranger2_delete_key_files(tranger, TOPIC_NAME, "A", DAY1 + 2*DAY), 400);
    result += expect_int("7. only the third day", in_keys("[ \"$(ls A/*.zjson)\" = A/2000-01-03.zjson ]"), 0);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_damaged_block(void)
{
    int result = 0;
    set_expected_results("8. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    result += run("8. compress", tranger, FALSE, 3, 0);
    tranger2_shutdown(tranger);
    in_keys("printf 'XXXXXXXX' | dd of=A/2000-01-01.zjson bs=1 seek=300 conv=notrunc 2>/dev/null");
    tranger = open_store(TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    json_t *now = picture(tranger);
    int good = 0;
    int idx; json_t *jn_record;
    json_array_foreach(json_object_get(now, "A"), idx, jn_record) {
        good += json_object_get(jn_record, "v")? 1: 0;
    }
    if(good >= 1201 || good < 801) {
        printf("8. records read: %d\n", good);
        result += fail("8. a damaged block", "the others are not read, or it is");
    }
    JSON_DECREF(now)
    result += run("8. it is not expanded", tranger, TRUE, 2, 1);
    result += expect_int("8. it stays", in_keys("[ -e A/2000-01-01.zjson -a ! -e A/2000-01-01.json ]"), 0);
    tranger2_shutdown(tranger);
    discard_expected_results();
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_slices(void)
{
    int result = 0;
    set_expected_results("setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    discard_expected_results();
    set_expected_results("9. slices", min_sdk(), NULL, NULL, 1);
    tranger2_compress_t *job = tranger2_open_compress(
        tranger, TOPIC_NAME, "A", time_in_seconds(), TRANGER2_COMPRESS_NEW);
    int slices = 0;
    while(tranger2_compress_step(job, 1) > 0) {
        if(slices == 0) {
            result += add(tranger, "A", DAY1 + 3*DAY - 1, 6000, "written meanwhile");
        }
        slices++;
    }
    json_t *jn_report = tranger2_compress_report(job);
    result += expect_int("9. files", kw_get_int(0, jn_report, "files", -1, 0), 2);
    result += expect_int("9. failed", kw_get_bool(0, jn_report, "failed", 0, 0), FALSE);
    JSON_DECREF(jn_report)
    tranger2_close_compress(job);
    if(slices < 1) {
        result += fail("9. slices", "the job ended in one");
    }
    age_files();
    json_t *before = picture(tranger);
    job = tranger2_open_compress(tranger, TOPIC_NAME, "", time_in_seconds(), TRANGER2_COMPRESS_NEW);
    tranger2_compress_step(job, 0);
    jn_report = tranger2_compress_report(job);
    result += expect_int("9. the next pass", kw_get_int(0, jn_report, "files", -1, 0), 1);
    JSON_DECREF(jn_report)
    tranger2_close_compress(job);
    result += test_json(NULL);
    tranger = check_picture("9. slices", tranger, before, &result);

    /*  A job that is closed in the middle  */
    in_keys("cp -a A/2000-01-01.zjson ../../one.zjson");
    result += run("9. expand", tranger, TRUE, 3, 0);
    age_files();
    job = tranger2_open_compress(tranger, TOPIC_NAME, "A", time_in_seconds(), TRANGER2_COMPRESS);
    tranger2_compress_step(job, 1);
    tranger2_close_compress(job);
    result += expect_int("9. closed in the middle", in_keys("ls A/*.new 2>/dev/null >&2"), 2);
    tranger2_shutdown(tranger);
    discard_expected_results();
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_full_disk(void)
{
    fflush(stdout);
    pid_t pid = fork();
    if(pid == 0) {
        int result = 0;
        signal(SIGXFSZ, SIG_IGN);
        set_expected_results("10. setup", NULL, NULL, NULL, 0);
        json_t *tranger = new_store();
        json_t *before = picture(tranger);
        discard_expected_results();

        set_expected_results("10. a full disk", json_pack("[{s:s}]",
            "msg", "Compression of the files of a topic stopped, a file cannot be written: the content is where it was"
        ), NULL, NULL, 1);
        struct rlimit rl;
        getrlimit(RLIMIT_FSIZE, &rl);
        struct rlimit full = {2000, rl.rlim_max};
        setrlimit(RLIMIT_FSIZE, &full);
        json_t *jn_report = tranger2_compress_key_files(tranger, TOPIC_NAME, "", time_in_seconds());
        setrlimit(RLIMIT_FSIZE, &rl);
        result += expect_int("10. failed", kw_get_bool(0, jn_report, "failed", 0, 0), TRUE);
        JSON_DECREF(jn_report)
        result += test_json(NULL);
        result += expect_int("10. nothing is left", in_keys("ls A/*.new A/*.zjson 2>/dev/null >&2"), 2);
        tranger = check_picture("10. a full disk", tranger, before, &result);
        tranger2_shutdown(tranger);
        discard_expected_results();
        fflush(stdout);
        _exit(test_exit_code(result));
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return expect_int("10. the child", WIFEXITED(status)? WEXITSTATUS(status): -1, 0);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_refused(void)
{
    int result = 0;
    set_expected_results("11. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    tranger2_create_topic(
        tranger, "queue", "id", "tm", json_pack("{s:s}", "filename_mask", "queue"), sf_string_key,
        json_pack("{s:s}", "id", ""), 0);
    json_t *follower = open_store(FALSE);
    tranger2_open_topic(follower, TOPIC_NAME, FALSE);
    discard_expected_results();

    const char *msg = "Cannot compress or expand the old files of a topic";
    uint64_t now = time_in_seconds();
    set_expected_results("11. refused", json_pack("[{s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", msg, "msg", msg, "msg", msg, "msg", msg), NULL, NULL, 1);
    json_t *jn_reports[] = {
        tranger2_compress_key_files(tranger, TOPIC_NAME, "", now + 2*DAY),
        tranger2_compress_key_files(tranger, TOPIC_NAME, "nobody", now),
        tranger2_compress_key_files(tranger, "queue", "", now),
        tranger2_compress_key_files(follower, TOPIC_NAME, "", now)
    };
    for(int i = 0; i < 4; i++) {
        if(jn_reports[i]) {
            result += fail("11. refused", "it was not");
            JSON_DECREF(jn_reports[i])
        }
    }
    result += test_json(NULL);
    set_expected_results("11. end", NULL, NULL, NULL, 0);
    tranger2_shutdown(follower);
    tranger2_shutdown(tranger);
    discard_expected_results();
    return result;
}

/***************************************************************************
 *  A store that was plain, and has keys now
 ***************************************************************************/
PRIVATE int test_keys_later(void)
{
    int result = 0;
    cipher = PLAIN;
    set_expected_results("14. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    result += run("14. compress", tranger, FALSE, 3, 0);
    tranger2_shutdown(tranger);
    cipher = KEYS;
    tranger = open_store(TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    static char text[1024];
    memset(text, 'z', sizeof(text) - 1);
    for(int i = 0; i < 200; i++) {
        result += add(tranger, "A", DAY1 + 501 + (uint64_t)i, 5001 + i, text);
    }
    age_files();
    json_t *before = picture(tranger);
    result += run("14. merged", tranger, FALSE, 1, 0);
    result += expect_int("14. no text in that file",
        in_keys("grep -q -e '" SECRET "' -e zzzzzzzz A/2000-01-01.zjson"), 1);
    tranger = check_picture("14. keys later", tranger, before, &result);
    before = picture(tranger);
    result += run("14. expand", tranger, TRUE, 3, 0);
    tranger = check_picture("14. expanded", tranger, before, &result);
    tranger2_shutdown(tranger);
    discard_expected_results();
    cipher = PLAIN;
    return result;
}

/***************************************************************************
 *  Records of 1000 letters with no order: they take their time to compress,
 *  so a slice of a millisecond does not end the file
 ***************************************************************************/
PRIVATE int add_letters(json_t *tranger, int first, int records)
{
    int result = 0;
    static char text[1001];
    static unsigned seed = 7;
    for(int i = first; i < first + records; i++) {
        for(size_t j = 0; j < sizeof(text) - 1; j++) {
            text[j] = (char)('a' + rand_r(&seed) % 26);
        }
        result += add(tranger, "A", DAY1 + (uint64_t)i, i, text);
    }
    return result;
}

/***************************************************************************
 *  A new store with a file that takes several slices
 ***************************************************************************/
PRIVATE json_t *new_big_store(void)
{
    tranger2_shutdown(new_store());
    in_keys("rm -rf A B");
    json_t *tranger = open_store(TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    add_letters(tranger, 0, 2000);
    add(tranger, "A", 0, 2001, "today");
    age_files();
    return tranger;
}

/***************************************************************************
 *  The rest of a job
 ***************************************************************************/
PRIVATE int end_job(const char *what, tranger2_compress_t *job, int files, int files_left)
{
    int result = 0;
    while(tranger2_compress_step(job, 1) > 0) {
    }
    json_t *jn_report = tranger2_compress_report(job);
    result += expect_int(what, kw_get_int(0, jn_report, "files", -1, 0), files);
    result += expect_int(what, kw_get_int(0, jn_report, "files_left", -1, 0), files_left);
    result += expect_int(what, (json_int_t)json_array_size(json_object_get(jn_report, "left")), files_left);
    result += expect_int(what, kw_get_bool(0, jn_report, "failed", 0, 0), FALSE);
    JSON_DECREF(jn_report)
    tranger2_close_compress(job);
    return result;
}

/***************************************************************************
 *  A job with a file in hand, in the middle
 ***************************************************************************/
PRIVATE tranger2_compress_t *begin_job(
    const char *what, json_t *tranger, tranger2_compress_op_t op, int *result
)
{
    tranger2_compress_t *job = tranger2_open_compress(
        tranger, TOPIC_NAME, "", time_in_seconds(), op);
    int more;
    do {
        more = tranger2_compress_step(job, 1);  // a slow slice can end before the file is made
    } while(more > 0 && in_keys("ls A/*.new >/dev/null 2>&1") != 0);
    *result += expect_int(what, more, 1);
    return job;
}

PRIVATE int test_crossed(const char *kind)
{
    int result = 0;
    char what[256];
    set_expected_results("work", NULL, NULL, NULL, 0);
    json_t *tranger = new_big_store();
    json_t *before = picture(tranger);

    /*
     *  Two jobs: the second one leaves the file, and its close takes nothing
     *  away from the first one
     */
    tranger2_compress_t *job = begin_job(WHAT("15. compress"), tranger, TRANGER2_COMPRESS, &result);
    tranger2_compress_t *other = tranger2_open_compress(
        tranger, TOPIC_NAME, "", time_in_seconds(), TRANGER2_COMPRESS);
    result += end_job(WHAT("15. another job"), other, 0, 1);
    if(cipher != PLAIN) {
        /*  The keys are read again, and the ones of the groups  */
        result += tranger2_set_keys(tranger, json_pack("{s:{s:s}}", "keys", "1", KEY_1));
        result += expect_int(WHAT("15. the job left the file"), in_keys("ls A/*.new >/dev/null 2>&1"), 2);
        tranger2_compress_step(job, 2);
        result += tranger2_forget_group(tranger, "");
    }
    /*  The topic is closed and opened  */
    tranger2_compress_step(job, 2);
    tranger2_close_topic(tranger, TOPIC_NAME);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    result += end_job(WHAT("15. compressed"), job, 1, 0);
    result += expect_int(WHAT("15. compressed"), in_keys("[ -e A/2000-01-01.zjson -a ! -e A/2000-01-01.json ]"), 0);
    tranger = check_picture(WHAT("15. two jobs, keys, close"), tranger, before, &result);

    /*
     *  A record is wiped while the job joins the late records
     */
    result += add_letters(tranger, 5000, 1000);
    age_files();
    job = begin_job(WHAT("15. join"), tranger, TRANGER2_COMPRESS, &result);
    result += expect_int(WHAT("15. a record is wiped"),
        tranger2_delete_instance(tranger, TOPIC_NAME, "A", DAY1 + 9, 10, TRUE), 0);
    before = picture(tranger);
    result += expect_int(WHAT("15. a record is wiped"), (json_int_t)json_array_size(json_object_get(before, "A")), 3000);
    age_files();
    result += end_job(WHAT("15. joined"), job, 1, 0);
    result += expect_int(WHAT("15. joined"), in_keys("[ -e A/2000-01-01.zjson -a ! -e A/2000-01-01.json ]"), 0);
    tranger = check_picture(WHAT("15. a record is wiped"), tranger, before, &result);

    /*
     *  A late record while the job expands the file
     */
    job = begin_job(WHAT("15. expand"), tranger, TRANGER2_EXPAND, &result);
    result += add(tranger, "A", DAY1 + 6000, 6000, "late");
    result += expect_int(WHAT("15. a late record"), in_keys("ls A/*.new >/dev/null 2>&1"), 2);
    before = picture(tranger);
    result += end_job(WHAT("15. not expanded"), job, 0, 1);
    tranger = check_picture(WHAT("15. a late record"), tranger, before, &result);
    age_files();
    before = picture(tranger);
    result += run(WHAT("15. expanded"), tranger, TRUE, 1, 0);
    result += expect_int(WHAT("15. expanded"), in_keys("[ ! -e A/2000-01-01.zjson -a -e A/2000-01-01.json ]"), 0);
    tranger = check_picture(WHAT("15. expanded"), tranger, before, &result);

    tranger2_shutdown(tranger);
    discard_expected_results();
    return result;
}

/***************************************************************************
 *  The descriptors that this process has open
 ***************************************************************************/
PRIVATE int open_descriptors(void)
{
    int n = 0;
    DIR *dir = opendir("/proc/self/fd");
    while(dir && readdir(dir)) {
        n++;
    }
    if(dir) {
        closedir(dir);
    }
    return n;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_follower_of_tail(void)
{
    int result = 0;
    set_expected_results("setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    discard_expected_results();
    set_expected_results("16. a follower of the late records", min_sdk(), NULL, NULL, 1);
    result += run("16. compress", tranger, FALSE, 3, 0);
    result += add(tranger, "A", DAY1 + 500, 5000, "late");
    age_files();
    json_t *follower = open_store(FALSE);
    tranger2_open_topic(follower, TOPIC_NAME, FALSE);
    md2_record_ex_t late, old;
    md_of_row(tranger, 401, &late);
    md_of_row(tranger, 7, &old);
    result += expect_int("16. the late record", read_v(follower, &late), 5000);
    result += run("16. expand", tranger, TRUE, 3, 0);
    result += expect_int("16. an old one", read_v(follower, &old), 6);
    json_t *before = picture(tranger);
    json_t *now = picture(follower);
    if(!json_equal(now, before)) {
        result += fail("16. a follower", "it does not get the same");
    }
    JSON_DECREF(now)
    JSON_DECREF(before)
    result += test_json(NULL);

    /*
     *  A record that was wiped reads as an empty one, also with a row taken
     *  before the wipe
     */
    set_expected_results("16. a wiped record", NULL, NULL, NULL, 1);
    result += tranger2_delete_instance(tranger, TOPIC_NAME, "A", DAY1, 1, TRUE);
    result += tranger2_delete_instance(tranger, TOPIC_NAME, "A", DAY1 + 6, 7, TRUE);
    json_t *jn_record = tranger2_read_record_content(
        tranger, tranger2_topic(tranger, TOPIC_NAME), "A", &old);
    if(!jn_record || json_object_get(jn_record, "v")) {
        result += fail("16. a wiped record", "it is not an empty one");
    }
    JSON_DECREF(jn_record)
    result += test_json(NULL);

    /*
     *  Somebody took the compressed file away
     */
    set_expected_results("16. no compressed file", json_pack("[{s:s}]",
        "msg", "Cannot read the record, its content was compressed and the compressed file is not there"
    ), NULL, NULL, 1);
    age_files();
    result += run("16. compress again", tranger, FALSE, 3, 0);
    result += add(tranger, "A", DAY1 + 501, 5001, "late");
    result += add(tranger, "A", DAY1 + 502, 5002, "late");
    tranger2_close_topic(tranger, TOPIC_NAME);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);

    /*
     *  A late record that was wiped, read with a row of before: each read
     *  opened the compressed file again (up to 7.44.5)
     */
    md_of_row(tranger, 403, &late);
    result += tranger2_delete_instance(tranger, TOPIC_NAME, "A", DAY1 + 502, 403, TRUE);
    read_v(tranger, &late);
    int descriptors = open_descriptors();
    for(int i = 0; i < 5; i++) {
        read_v(tranger, &late);
    }
    result += expect_int("16. descriptors after five reads of a late record that was wiped",
        open_descriptors(), descriptors);
    tranger2_close_topic(tranger, TOPIC_NAME);      // and the compressed file
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);

    md_of_row(tranger, 402, &late);
    md_of_row(follower, 8, &old);
    in_keys("rm A/2000-01-01.zjson");
    result += expect_int("16. the late record", read_v(tranger, &late), 5001);
    result += expect_int("16. a lost one", read_v(tranger, &old), -1);
    tranger2_shutdown(follower);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_keys_to_read(void)
{
    int result = 0;
    cipher = KEYS;
    set_expected_results("17. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    json_t *jn_only_read = json_pack("{s:{s:s}, s:b}", "keys", "1", KEY_1, "encrypt", FALSE);
    result += tranger2_set_keys(tranger, json_incref(jn_only_read));
    static char text[1024];
    memset(text, 'y', sizeof(text) - 1);
    for(int i = 0; i < 100; i++) {
        result += add(tranger, "A", DAY1 + 2*DAY + 500 + (uint64_t)i, 5000 + i, text);
        result += add(tranger, "B", DAY1 + 2*DAY + (uint64_t)i, 5000 + i, text);
    }
    age_files();
    json_t *before = picture(tranger);
    result += run("17. compress", tranger, FALSE, 4, 0);
    result += expect_int("17. what was plain is plain",
        in_keys("[ $(od -An -tu1 -j10 -N1 B/2000-01-03.zjson) = 0 ]"), 0);
    result += expect_int("17. what was encrypted is encrypted",
        in_keys("[ $(od -An -tu1 -j10 -N1 A/2000-01-02.zjson) = 1 -a $(od -An -tu1 -j10 -N1 A/2000-01-03.zjson) = 1 ]"), 0);
    json_t *now = picture(tranger);
    if(!json_equal(now, before)) {
        result += fail("17. keys only to read", "the reader does not get the same");
    }
    JSON_DECREF(now)
    result += run("17. expand", tranger, TRUE, 4, 0);
    result += expect_int("17. the encrypted records are encrypted",
        in_keys("grep -q -e '" SECRET "' A/2000-01-02.json A/2000-01-03.json"), 1);
    now = picture(tranger);
    if(!json_equal(now, before)) {
        result += fail("17. keys only to read", "the reader does not get the same after the expansion");
    }
    JSON_DECREF(now)
    JSON_DECREF(before)
    JSON_DECREF(jn_only_read)
    tranger2_shutdown(tranger);
    discard_expected_results();
    cipher = PLAIN;
    return result;
}

/***************************************************************************
 *  The steps of a wipe: the name of each file synced with fdatasync(), and
 *  the one that each rename() gives. An fdatasync() fails when asked to.
 ***************************************************************************/
PRIVATE char steps[256];
PRIVATE BOOL sync_fails = FALSE;

PRIVATE void note_step(const char *what, const char *path)
{
    const char *name = strrchr(path, '/');
    size_t len = strlen(steps);
    snprintf(steps + len, sizeof(steps) - len, "%s%s %s", len? ", ": "", what, name? name + 1: path);
}

int __real_fdatasync(int fd);
int __wrap_fdatasync(int fd);
int __wrap_fdatasync(int fd)
{
    char link_path[64];
    char path[PATH_MAX] = "";
    snprintf(link_path, sizeof(link_path), "/proc/self/fd/%d", fd);
    if(readlink(link_path, path, sizeof(path) - 1) < 0) {
        path[0] = 0;
    }
    note_step("sync", path);
    if(sync_fails) {
        errno = EIO;
        return -1;
    }
    return __real_fdatasync(fd);
}

int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to)
{
    note_step("rename", to);
    return __real_rename(from, to);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_wipe_again(void)
{
    fflush(stdout);
    pid_t pid = fork();
    if(pid == 0) {
        int result = 0;
        signal(SIGXFSZ, SIG_IGN);
        set_expected_results("18. setup", NULL, NULL, NULL, 0);
        json_t *tranger = new_store();
        for(int i = 0; i < 300; i++) {
            result += add(tranger, "C", DAY1 + (uint64_t)i, i,
                i == 0? "to-be-wiped-1": i == 1? "to-be-wiped-2": "a record that stays where it is");
        }
        age_files();
        result += run("18. compress", tranger, FALSE, 4, 0);
        discard_expected_results();

        set_expected_results("18. a full disk", json_pack("[{s:s}]",
            "msg", "Cannot wipe the content of a record, it is compressed and its file cannot be written again"
        ), NULL, NULL, 1);
        struct rlimit rl;
        getrlimit(RLIMIT_FSIZE, &rl);
        struct rlimit full = {200, rl.rlim_max};    // the row has room, the content has not
        setrlimit(RLIMIT_FSIZE, &full);
        int ret = tranger2_delete_instance(tranger, TOPIC_NAME, "C", DAY1, 1, TRUE);
        setrlimit(RLIMIT_FSIZE, &rl);
        result += expect_int("18. a full disk", ret, -1);
        result += test_json(NULL);

        set_expected_results("18. the mark cannot be synced", json_pack("[{s:s, s:s}]",
            "msg", "Cannot wipe the content of a record, it is compressed and its file cannot be written again",
            "cause", "the md2 file cannot be synced"
        ), NULL, NULL, 1);
        in_keys("cp -a C/2000-01-01.zjson ../../one.zjson");
        sync_fails = TRUE;
        result += expect_int("18. the mark cannot be synced",
            tranger2_delete_instance(tranger, TOPIC_NAME, "C", DAY1, 1, TRUE), -1);
        sync_fails = FALSE;
        result += expect_int("18. the file is as it was",
            in_keys("cmp -s C/2000-01-01.zjson ../../one.zjson && [ ! -e C/2000-01-01.zjson.new ]"), 0);
        result += test_json(NULL);

        set_expected_results("18. again", NULL, NULL, NULL, 1);
        steps[0] = 0;
        result += expect_int("18. again",
            tranger2_delete_instance(tranger, TOPIC_NAME, "C", DAY1, 1, TRUE), 0);
        if(strcmp(steps, "sync 2000-01-01.md2, rename 2000-01-01.zjson") != 0) {
            result += fail("18. the mark reaches the disk before the new content", steps);
        }
        in_keys("cp -a C/2000-01-01.zjson ../../one.zjson");
        result += expect_int("18. a third time",
            tranger2_delete_instance(tranger, TOPIC_NAME, "C", DAY1, 1, TRUE), 0);
        result += expect_int("18. a third time writes nothing",
            in_keys("cmp -s C/2000-01-01.zjson ../../one.zjson"), 0);
        result += expect_int("18. deleted, with no wipe",
            tranger2_delete_instance(tranger, TOPIC_NAME, "C", DAY1 + 1, 2, FALSE), 0);
        result += expect_int("18. and wiped",
            tranger2_delete_instance(tranger, TOPIC_NAME, "C", DAY1 + 1, 2, TRUE), 0);
        json_t *before = picture(tranger);
        result += run("18. expand", tranger, TRUE, 4, 0);
        result += expect_int("18. nothing of them is left", in_keys("grep -rq to-be-wiped ."), 1);
        result += expect_int("18. the others are", in_keys("[ $(grep -ao 'stays where' C/2000-01-01.json | wc -l) = 298 ]"), 0);
        result += expect_int("18. a file that is not compressed",
            tranger2_delete_instance(tranger, TOPIC_NAME, "C", DAY1 + 1, 2, TRUE), 0);
        result += test_json(NULL);
        tranger = check_picture("18. wiped", tranger, before, &result);
        tranger2_shutdown(tranger);
        discard_expected_results();
        fflush(stdout);
        _exit(test_exit_code(result));
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return expect_int("18. the child", WIFEXITED(status)? WEXITSTATUS(status): -1, 0);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_left(void)
{
    int result = 0;
    set_expected_results("19. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    result += run("19. compress", tranger, FALSE, 3, 0);
    discard_expected_results();
    set_expected_results("19. a row with no content", json_pack("[{s:s}]",
        "msg", "Cannot read the record, its content is compressed and its block cannot be read"
    ), NULL, NULL, 1);
    md2_record_ex_t md;
    md_of_row(tranger, 400, &md);
    result += expect_int("19. the last row", read_v(tranger, &md), 399);
    md.__offset__ += md.__size__;
    md.__size__ = 0;
    result += expect_int("19. a row with no content", read_v(tranger, &md), -1);
    result += test_json(NULL);

    set_expected_results("19. a short content", NULL, NULL, NULL, 0);
    result += run("19. expand", tranger, TRUE, 3, 0);
    tranger2_shutdown(tranger);
    in_keys("truncate -s 5000 A/2000-01-01.json; touch -d '2000-06-01' A/2000-01-01.md2");
    age_files();    // a content newer than its md2 was cut by hand: no row is taken away
    tranger = open_store(TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    json_t *jn_report = tranger2_compress_key_files(tranger, TOPIC_NAME, "", time_in_seconds());
    result += expect_int("19. files", kw_get_int(0, jn_report, "files", -1, 0), 2);
    result += expect_int("19. files left", kw_get_int(0, jn_report, "files_left", -1, 0), 1);
    json_t *jn_left = json_array_get(json_object_get(jn_report, "left"), 0);
    if(strcmp(kw_get_str(0, jn_left, "file_id", "", 0), "2000-01-01") != 0) {
        result += fail("19. files left", "it is not said which one");
    }
    JSON_DECREF(jn_report)
    tranger2_shutdown(tranger);
    discard_expected_results();
    return result;
}

/***************************************************************************
 *  How many records of "A" a reader gets
 ***************************************************************************/
PRIVATE json_int_t records_of_a(json_t *tranger)
{
    json_t *now = picture(tranger);
    json_int_t n = (json_int_t)json_array_size(json_object_get(now, "A"));
    JSON_DECREF(now)
    return n;
}

PRIVATE int test_groups_change(void)
{
    int result = 0;
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_root, "groups", "people-A.keys", NULL);

    /*
     *  Written with the keys of a group, and the key is of another one now
     */
    cipher = GROUPS;
    set_expected_results("work", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    json_t *before = picture(tranger);
    result += tranger2_set_key_group(tranger, TOPIC_NAME, "A", "people-other");
    result += run("20. compress", tranger, FALSE, 3, 0);
    result += expect_int("20. the records", records_of_a(tranger), 1201);
    result += tranger2_delete_instance(tranger, TOPIC_NAME, "A", DAY1 + 7, 8, TRUE);
    result += expect_int("20. a wipe", in_keys("[ -e A/2000-01-01.zjson ]"), 0);
    in_keys("rm -rf ../../saved; cp -a . ../../saved");
    result += tranger2_keys_file_delete(0, path);
    result += tranger2_forget_group(tranger, "");
    result += expect_int("20. the keys of the group are deleted", records_of_a(tranger), 0);
    JSON_DECREF(before)
    tranger2_shutdown(tranger);
    discard_expected_results();

    /*
     *  Plain records, and the key has a group now: the group is not theirs
     */
    cipher = PLAIN;
    set_expected_results("work", NULL, NULL, NULL, 0);
    tranger2_shutdown(new_store());
    cipher = GROUPS;
    tranger = open_store(TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    before = picture(tranger);
    result += run("20. compress plain records", tranger, FALSE, 3, 0);
    result += expect_int("20. encrypted", in_keys("grep -rq aaaaaaaa A/*.zjson"), 1);
    result += expect_int("20. no keys are made for the group", access(path, F_OK), -1);
    tranger = check_picture("20. plain records", tranger, before, &result);
    tranger2_shutdown(tranger);
    discard_expected_results();

    /*
     *  Written with the key of the store, and the key has a group now
     */
    cipher = KEYS;
    set_expected_results("work", NULL, NULL, NULL, 0);
    tranger2_shutdown(new_store());
    cipher = GROUPS;
    tranger = open_store(TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    before = picture(tranger);
    result += run("20. compress", tranger, FALSE, 3, 0);
    tranger = check_picture("20. a group came later", tranger, before, &result);
    before = picture(tranger);
    result += run("20. expand", tranger, TRUE, 3, 0);
    tranger = check_picture("20. a group came later, expanded", tranger, before, &result);

    /*
     *  Late records with the keys of the group in a compressed file of the
     *  store, and the two in one file that is not compressed yet ("C")
     */
    age_files();
    result += run("20. compress again", tranger, FALSE, 3, 0);
    static char text[1024];
    memset(text, 'x', sizeof(text) - 1);
    for(int i = 0; i < 200; i++) {
        result += add(tranger, "A", DAY1 + 500 + (uint64_t)i, 5000 + i, text);
        if(i % 100 == 0) {
            result += tranger2_set_key_group(tranger, TOPIC_NAME, "C", i? "people-C": "");
        }
        result += add(tranger, "C", DAY1 + (uint64_t)i, i, text);
    }
    age_files();
    before = picture(tranger);
    set_expected_results("20. two groups", json_pack("[{s:s}, {s:s}]",
        "msg", "File of a key not compressed: it is left as it is",
        "msg", "File of a key not compressed: it is left as it is"
    ), NULL, NULL, 1);
    result += run("20. late records of the group, and a new file of two", tranger, FALSE, 0, 2);
    result += expect_int("20. nothing changed", in_keys("[ -e A/2000-01-01.zjson -a -e A/2000-01-01.json ]"), 0);
    result += test_json(NULL);
    set_expected_results("work", NULL, NULL, NULL, 0);
    in_keys("rm -rf C");
    tranger = check_picture("20. two groups", tranger, before, &result);

    tranger2_shutdown(tranger);
    discard_expected_results();
    cipher = PLAIN;
    return result;
}

/***************************************************************************
 *  A pass that is repeated: how many files it compresses
 ***************************************************************************/
PRIVATE int pass_and_left(const char *what, json_t *tranger, int files, int files_left)
{
    age_files();
    tranger2_compress_t *job = tranger2_open_compress(
        tranger, TOPIC_NAME, "", time_in_seconds(), TRANGER2_COMPRESS_NEW);
    return end_job(what, job, files, files_left);
}

PRIVATE int pass(const char *what, json_t *tranger, int files)
{
    return pass_and_left(what, tranger, files, 0);
}

PRIVATE int test_looked_at_again(void)
{
    int result = 0;
    set_expected_results("21. setup", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    result += pass("21. the first pass", tranger, 3);
    result += pass("21. nothing new", tranger, 0);

    static char text[1024];
    memset(text, 'x', sizeof(text) - 1);
    for(int i = 0; i < 100; i++) {
        result += add(tranger, "B", DAY1 + 100 + (uint64_t)i, i, text);
    }
    result += pass("21. a small file that grew", tranger, 1);
    for(int i = 0; i < 100; i++) {
        result += add(tranger, "B", DAY1 - 5*DAY + (uint64_t)i, i, text);
    }
    result += pass("21. a day that was not there", tranger, 1);
    for(int i = 0; i < 100; i++) {
        result += add(tranger, "A", DAY1 + 1000 + (uint64_t)i, i, text);
    }
    result += pass("21. late records in a compressed file", tranger, 1);
    result += pass("21. nothing new", tranger, 0);
    tranger2_shutdown(tranger);

    /*
     *  Late records in the middle of a pass, in a file that it looked at
     *  already and in a day that it does not know
     */
    tranger = new_store();
    age_files();
    tranger2_compress_t *job = tranger2_open_compress(
        tranger, TOPIC_NAME, "A", time_in_seconds(), TRANGER2_COMPRESS_NEW);
    while(tranger2_compress_step(job, 1) > 0 && in_keys("[ -e A/2000-01-01.zjson ]") != 0) {
    }
    result += expect_int("21. the pass goes on", in_keys("[ -e A/2000-01-03.zjson ]") != 0, TRUE);
    for(int i = 0; i < 100; i++) {
        result += add(tranger, "A", DAY1 + 1000 + (uint64_t)i, i, text);
        result += add(tranger, "A", DAY1 - 5*DAY + (uint64_t)i, i, text);
    }
    while(tranger2_compress_step(job, 1) > 0) {
    }
    tranger2_close_compress(job);
    result += pass("21. late records in the middle of a pass", tranger, 2);
    result += pass("21. nothing new", tranger, 0);
    tranger2_shutdown(tranger);
    discard_expected_results();

    /*
     *  The file of a group whose keys are not here, and they come back. And
     *  one of two groups, that is left once.
     */
    cipher = GROUPS;
    set_expected_results("work", NULL, NULL, NULL, 0);
    tranger = new_store();
    for(int i = 0; i < 100; i++) {
        result += add(tranger, "A", DAY1 - 5*DAY + (uint64_t)i, i, text);
    }
    char path[PATH_MAX];
    char away[PATH_MAX];
    build_path(path, sizeof(path), path_root, "groups", "people-A.keys", NULL);
    build_path(away, sizeof(away), path_root, "groups", "away", NULL);
    result += rename(path, away);
    result += tranger2_forget_group(tranger, "");
    set_expected_results("21. no keys", json_pack("[{s:s}, {s:s}, {s:s}, {s:s}]",
        "msg", "File of a key not compressed: it is left as it is",
        "msg", "File of a key not compressed: it is left as it is",
        "msg", "File of a key not compressed: it is left as it is",
        "msg", "File of a key not compressed: it is left as it is"
    ), NULL, NULL, 1);
    result += pass_and_left("21. the keys of the group are not here", tranger, 0, 4);
    result += pass_and_left("21. the same, it is said once", tranger, 0, 4);
    result += test_json(NULL);
    set_expected_results("work", NULL, NULL, NULL, 0);
    result += rename(away, path);
    result += pass("21. the keys are back, and nobody says it", tranger, 4);
    tranger2_shutdown(tranger);
    discard_expected_results();
    cipher = PLAIN;
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int test_twice_and_short(void)
{
    int result = 0;
    cipher = KEYS;
    set_expected_results("work", NULL, NULL, NULL, 0);
    json_t *tranger = new_store();
    in_keys("cp -p A/2000-01-01.json ../../saved.json");
    result += run("22. compress", tranger, FALSE, 3, 0);
    tranger2_shutdown(tranger);
    in_keys("mv ../../saved.json A/2000-01-01.json");
    tranger = open_store(TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    result += add(tranger, "A", DAY1 + 500, 5000, "late");
    age_files();
    json_t *before = picture(tranger);
    result += run("22. the content twice, and a late record", tranger, FALSE, 1, 0);
    result += expect_int("22. one file", in_keys("[ -e A/2000-01-01.zjson -a ! -e A/2000-01-01.json ]"), 0);
    tranger = check_picture("22. the content twice", tranger, before, &result);

    /*  A wipe in the compressed content, with a late record after it  */
    result += add(tranger, "A", DAY1 + 501, 5001, "late");
    json_int_t blocks = in_keys("exit $(stat -c %b A/2000-01-01.json)");
    result += tranger2_delete_instance(tranger, TOPIC_NAME, "A", DAY1 + 100, 101, TRUE);
    result += expect_int("22. a wipe takes nothing of the hole", in_keys("exit $(stat -c %b A/2000-01-01.json)"), blocks);

    /*  The content twice, of two blocks of the disk  */
    static char text[500];
    memset(text, 'x', sizeof(text) - 1);
    for(int i = 0; i < 12; i++) {
        result += add(tranger, "S", DAY1 + (uint64_t)i, i, text);
    }
    age_files();
    in_keys("cp -p S/2000-01-01.json ../../saved.json");
    result += run("22. a small content", tranger, FALSE, 1, 0);
    tranger2_shutdown(tranger);
    in_keys("mv ../../saved.json S/2000-01-01.json");
    tranger = open_store(TRUE);
    tranger2_open_topic(tranger, TOPIC_NAME, FALSE);
    result += add(tranger, "S", DAY1 + 500, 5000, "late");
    age_files();
    result += run("22. a small content twice, and a late record", tranger, FALSE, 1, 0);
    result += expect_int("22. one file", in_keys("[ -e S/2000-01-01.zjson -a ! -e S/2000-01-01.json ]"), 0);

    /*  A wipe that did not come to its end, before the compression  */
    static char big[20000];
    memset(big, 'w', sizeof(big) - 1);
    result += add(tranger, "W", DAY1, 1, big);
    for(int i = 1; i < 12; i++) {
        result += add(tranger, "W", DAY1 + (uint64_t)i, i, text);
    }
    result += tranger2_delete_instance(tranger, TOPIC_NAME, "W", DAY1, 1, FALSE);
    in_keys("dd if=/dev/zero of=W/2000-01-01.json bs=100 count=1 conv=notrunc 2>/dev/null");
    age_files();
    result += run("22. half a wipe", tranger, FALSE, 1, 0);
    result += tranger2_delete_instance(tranger, TOPIC_NAME, "W", DAY1, 1, TRUE);
    result += run("22. half a wipe, expanded", tranger, TRUE, 5, 0);
    result += expect_int("22. nothing is left of it", in_keys(
        "[ $(head -c 20000 W/2000-01-01.json | tr -d '\\0' | wc -c) = 0 ]"), 0);

    /*  Records of a few bytes, with the key of the store  */
    const char *topic_name = "short";
    tranger2_create_topic(tranger, topic_name, "i", "", NULL, sf_int_key, json_pack("{s:i}", "i", 0), 0);
    for(int i = 0; i < 1000; i++) {
        md2_record_ex_t md;
        result += tranger2_append_record(tranger, topic_name, DAY1 + (uint64_t)i, 0, &md, json_pack("{s:i}", "i", 1));
    }
    in_keys("find ../../short -name '*.json' -exec touch -d '2001-01-01' {} +");
    for(int expand = 0; expand < 2; expand++) {
        json_t *jn_report = expand?
            tranger2_expand_key_files(tranger, topic_name, "", time_in_seconds()):
            tranger2_compress_key_files(tranger, topic_name, "", time_in_seconds());
        result += expect_int("22. records of a few bytes", kw_get_int(0, jn_report, "files", -1, 0), 1);
        result += expect_int("22. records of a few bytes", kw_get_int(0, jn_report, "files_left", -1, 0), 0);
        JSON_DECREF(jn_report)
    }
    json_t *jn_keys = tranger2_list_keys(tranger, topic_name);
    json_t *iterator = tranger2_open_iterator(
        tranger, topic_name, json_string_value(json_array_get(jn_keys, 0)), NULL, NULL, "short", "", NULL, NULL);
    JSON_DECREF(jn_keys)
    json_t *page = tranger2_iterator_get_page(tranger, iterator, 1, 1000, FALSE);
    result += expect_int("22. they are read", (json_int_t)json_array_size(json_object_get(page, "data")), 1000);
    JSON_DECREF(page)
    tranger2_close_iterator(tranger, iterator);

    tranger2_shutdown(tranger);
    discard_expected_results();
    cipher = PLAIN;
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;
    const char *home = getenv("HOME");
    if(!build_path(path_root, sizeof(path_root), home? home: "/tmp", "tests_yuneta", "tr_compress", NULL)) {
        return -1;
    }
    mkrdir(path_root, 02770);

    result += test_store("plain");
    result += test_follower();
    result += test_purge();
    result += test_damaged_block();
    result += test_slices();
    result += test_full_disk();
    result += test_refused();
    result += test_crossed("plain");
    result += test_follower_of_tail();
    result += test_wipe_again();
    result += test_left();
    cipher = KEYS;
    result += test_store("keys");
    result += test_crossed("keys");
    cipher = GROUPS;
    result += test_store("groups");
    result += test_crossed("groups");
    result += test_keys_later();
    result += test_keys_to_read();
    result += test_groups_change();
    result += test_looked_at_again();
    result += test_twice_and_short();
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
