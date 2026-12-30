/****************************************************************************
 *          test_rows_without_content.c
 *
 *  An append writes the content of the record and then its md2 row. They are
 *  two files: in a power cut the row can reach the disk and the content not.
 *  Up to 7.35.0 nothing looked at that. The next append wrote its content at
 *  the end of the content file, inside what the rows with no content named,
 *  and from then on those rows read the content of OTHER records, with no
 *  error.
 *
 *  The power cut is made here with the files: the content is cut back, and
 *  its time of modification is left at or before the one of the md2, as an
 *  append leaves them. Key A has rows 1, 2 in 2000-01-01 and 3..12 in
 *  2000-01-02.
 *
 *      1. The last 3 contents of 2000-01-02 are lost, and a part of the one
 *         before them. A replica does not count the 4 rows (a WARNING) and
 *         writes nothing. A master cuts them (an ERROR with how many and
 *         their times). Four new appends are read each with its own
 *         content, by the iterator and by the list, and after a restart
 *         nothing is logged.
 *      2. The same with more rows lost than one block of the search (128),
 *         and an append before the restart.
 *      3. No row of 2000-01-02 has its content: the file has 0 rows, the
 *         other file of the key is read, and the next append is the first
 *         row.
 *      4. The content cut from OUTSIDE (it is newer than the md2): no row
 *         is cut, the list is refused, an append into the file is refused
 *         each time it is tried, and one into another file is not. With the
 *         content back, the append goes on and every record is its own.
 *      5. The content file missing: as 4, and not made by the refused
 *         append.
 *      6. Rows with no content that are not in order: not cut, a CRITICAL.
 *      7. The case 1 with the records encrypted.
 *      8. An old file, its md2 written more than an hour before the last md2
 *         of the key: a power cut does not reach it, and the open does not
 *         look at its content. A content cut from outside is found by the
 *         first late append into the file, which is refused.
 *      9. The size of the two files reached the disk and their last bytes
 *         did not: they are zeros. The last row is 32 zeros, and so is its
 *         content. Up to 7.44.5 such a row counted as good, and each load
 *         of the key failed. As 1, also in an old file as the one of 8.
 *     10. Only the content is zeros, all of it or its end, and the row is
 *         good. As 1.
 *     11. The two together, and with the records encrypted.
 *     12. The last record deleted, with its content zeroed: it is not one of
 *         those, nothing is cut.
 *     13. A file with its content compressed that took late records: its
 *         .json is a hole of the size of the compressed part, and then the
 *         late records. The hole is not a loss. Only the late records whose
 *         content was lost are cut, and none when the last row is of the
 *         compressed part: with no late record, also with a .json shorter
 *         than that part, where an append is refused. So it is when the md2
 *         has fewer rows than that part: up to 7.44.5 the record went inside
 *         it, and was read wrong.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>

#include <gobj.h>
#include <kwid.h>
#include <timeranger2.h>
#include <helpers.h>
#include <yev_loop.h>
#include <testing.h>

#define APP         "test_rows_without_content"
#define DATABASE    "tr_rows_without_content"
#define TOPIC_NAME  "topic_rows"
#define DAY1        946684800   // 2000-01-01
#define DAY         86400
#define FILE1       "2000-01-01"
#define FILE2       "2000-01-02"
#define ROW         32          // the on-disk md2 row: __t__, __tm__, __offset__, __size__

#define MSG_CUT     "Records lost in a power cut, the content of the last rows of the md2 file never reached the disk: the rows were cut"
#define MSG_LEFT    "Records lost in a power cut, the content of the last rows of the md2 file never reached the disk: a replica does not count them, the master cuts them at its open"
#define MSG_REFUSED "Cannot append record, the content file is shorter than what the rows of its md2 file name, or than its compressed part: the new record would be read wrong. Repair the file by hand"
#define MSG_ORDER   "md2 file of the key names contents past the end of its content file, and its rows are not in order: not cut, repair it by hand"
#define MSG_EMPTY   "md2 file of the key with no rows and a content file that is not empty: an append that was never acknowledged, the file is ignored"
#define MSG_RANGE   "Bad on-disk record: __offset__/__size__ out of range"
#define MSG_ONE     "Cannot load the history of the list's key"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE char path_root[PATH_MAX];
PRIVATE char path_database[PATH_MAX];
PRIVATE char path_keys[PATH_MAX];   // the file of keys of case 7
PRIVATE char got[4096];
PRIVATE const char *text = "";      // a field of each record: long enough to compress, in case 13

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
    snprintf(got + ln, sizeof(got) - ln, "%s%d", ln? " ": "",
        record? (int)kw_get_int(0, record, "v", 0, 0) : -1);
    JSON_DECREF(record)
    return 0;
}

PRIVATE json_t *startup(BOOL master, BOOL cipher)
{
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", LOG_OPT_TRACE_STACK,
        "filename_mask", "%Y-%m-%d"
    ), 0);
    if(tranger && cipher) {
        tranger2_set_keys_from_file(tranger, path_keys);
    }
    return tranger;
}

PRIVATE json_t *open_topic(json_t *tranger)
{
    return tranger2_open_topic(tranger, TOPIC_NAME, TRUE);
}

PRIVATE int append(json_t *tranger, int day, int v)
{
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, (uint64_t)(DAY1 + day*DAY + v), 0, &md,
        json_pack("{s:s, s:I, s:s, s:i}",
            "id", "A", "tm", (json_int_t)(DAY1 + day*DAY + v), "text", text, "v", v
        )
    );
}

PRIVATE void file_of_a(char *bf, size_t bfsize, const char *file_id, const char *ext)
{
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "%s.%s", file_id, ext);
    build_path(bf, bfsize, path_database, TOPIC_NAME, "keys", "A", name, NULL);
}

PRIVATE off_t size_of_a(const char *file_id, const char *ext)
{
    char path[PATH_MAX];
    struct stat st;
    file_of_a(path, sizeof(path), file_id, ext);
    return stat(path, &st) == 0? st.st_size : -1;
}

/*
 *  Rows 1, 2 in the first file, 3..`last` in the second
 */
PRIVATE int build_store(int last, BOOL cipher)
{
    rmrdir(path_database);
    set_expected_results("rows without content: setup", NULL, NULL, NULL, 0);
    json_t *tranger = startup(TRUE, cipher);
    int ret = 0;
    if(!tranger || !tranger2_create_topic(
        tranger, TOPIC_NAME, "id", "tm", NULL, sf_string_key | (cipher? sf_cipher_record : 0),
        json_pack("{s:s, s:I, s:I}", "id", "", "tm", (json_int_t)0, "v", (json_int_t)0),
        0
    )) {
        ret = -1;
    }
    for(int v = 1; v <= last && ret == 0; v++) {
        ret = append(tranger, v <= 2? 0: 1, v);
    }
    tranger2_shutdown(tranger);
    discard_expected_results();    // the setup logs are not what is tested
    if(ret < 0) {
        printf("%sERROR%s --> cannot create the store\n", On_Red BWhite, Color_Off);
    }
    return ret;
}

/*
 *  The row `row` (from 1) of a md2 file, as it is on disk: where its content
 *  starts and ends
 */
PRIVATE int row_of(const char *file_id, int row, uint64_t *offset, uint64_t *end)
{
    char path[PATH_MAX];
    file_of_a(path, sizeof(path), file_id, "md2");
    uint64_t fields[4];
    int fd = open(path, O_RDONLY);
    ssize_t ln = fd < 0? -1 : pread(fd, fields, sizeof(fields), (off_t)(row - 1)*ROW);
    if(fd >= 0) {
        close(fd);
    }
    if(ln != ROW) {
        printf("%sERROR%s --> cannot read the row %d of %s\n", On_Red BWhite, Color_Off, row, path);
        return -1;
    }
    *offset = ntohll(fields[2]);
    *end = ntohll(fields[2]) + ntohll(fields[3]);
    return 0;
}

/*
 *  Cut the content of the second file to `size`. Its time of modification is
 *  the one of the md2 (a power cut), or one second after it (a cut from
 *  outside)
 */
PRIVATE int cut_content(uint64_t size, BOOL from_outside)
{
    char path[PATH_MAX];
    char path_md2[PATH_MAX];
    struct stat st;
    file_of_a(path, sizeof(path), FILE2, "json");
    file_of_a(path_md2, sizeof(path_md2), FILE2, "md2");
    if(truncate(path, (off_t)size) < 0 || stat(path_md2, &st) < 0) {
        printf("%sERROR%s --> cannot cut %s\n", On_Red BWhite, Color_Off, path);
        return -1;
    }
    struct timespec times[2] = {st.st_mtim, st.st_mtim};
    if(from_outside) {
        times[1].tv_sec++;
    }
    return utimensat(AT_FDCWD, path, times, 0);
}

/*
 *  Write zeros from `from` to the end of a file of the key
 */
PRIVATE int zeros_to_the_end(const char *file_id, const char *ext, uint64_t from)
{
    char path[PATH_MAX];
    file_of_a(path, sizeof(path), file_id, ext);
    off_t size = size_of_a(file_id, ext);
    if(truncate(path, (off_t)from) < 0 || truncate(path, size) < 0) {
        printf("%sERROR%s --> cannot write zeros in %s\n", On_Red BWhite, Color_Off, path);
        return -1;
    }
    return 0;
}

/*
 *  The two files of the second day were written a minute before the machine
 *  started: the boot after a power cut. Or, with `old`, two hours ago.
 */
PRIVATE int written_before(BOOL old)
{
    struct timespec now, up;
    clock_gettime(CLOCK_REALTIME, &now);
    clock_gettime(CLOCK_BOOTTIME, &up);
    now.tv_sec -= old? 2*3600: up.tv_sec + 60;
    struct timespec times[2] = {now, now};
    char path_md2[PATH_MAX];
    char path[PATH_MAX];
    file_of_a(path_md2, sizeof(path_md2), FILE2, "md2");
    file_of_a(path, sizeof(path), FILE2, "json");
    if(utimensat(AT_FDCWD, path_md2, times, 0) < 0 || utimensat(AT_FDCWD, path, times, 0) < 0) {
        printf("%sERROR%s --> cannot set the times of %s\n", On_Red BWhite, Color_Off, path);
        return -1;
    }
    return 0;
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

PRIVATE int expect_int(const char *what, json_int_t found, json_int_t expected)
{
    if(found != expected) {
        printf("%sERROR%s --> %s: %ld, expected %ld\n",
            On_Red BWhite, Color_Off, what, (long)found, (long)expected);
        return -1;
    }
    return 0;
}

/*
 *  The list of the key, and each row by its rowid: "" when it is refused
 */
PRIVATE const char *load(json_t *tranger)
{
    got[0] = 0;
    json_t *list = tranger2_open_list(tranger, TOPIC_NAME, json_pack("{s:s, s:I, s:I}",
        "key", "A",
        "to_rowid", (json_int_t)1000000,   // no realtime
        "load_record_callback", (json_int_t)(uintptr_t)on_record
    ), json_object(), "", FALSE, "");
    if(!list) {
        got[0] = 0;
        return got;
    }
    tranger2_close_list(tranger, list);
    return got;
}

PRIVATE const char *pages(json_t *tranger)
{
    static char bf[4096];
    bf[0] = 0;
    json_t *iterator = tranger2_open_iterator(
        tranger, TOPIC_NAME, "A", json_object(), NULL, "it", "", NULL, NULL
    );
    if(iterator) {
        json_t *page = tranger2_iterator_get_page(tranger, iterator, 1, 1000, FALSE);
        int idx; json_t *record;
        json_array_foreach(json_object_get(page, "data"), idx, record) {
            size_t ln = strlen(bf);
            snprintf(bf + ln, sizeof(bf) - ln, "%s%d", ln? " ": "",
                (int)kw_get_int(0, record, "v", 0, 0));
        }
        JSON_DECREF(page)
        tranger2_close_iterator(tranger, iterator);
    }
    return bf;
}

PRIVATE const char *numbers(int from, int to, const char *more)
{
    static char bf[4096];
    bf[0] = 0;
    for(int v = from; v <= to; v++) {
        size_t ln = strlen(bf);
        snprintf(bf + ln, sizeof(bf) - ln, "%s%d", ln? " ": "", v);
    }
    size_t ln = strlen(bf);
    snprintf(bf + ln, sizeof(bf) - ln, "%s%s", empty_string(more)? "": " ", more);
    return bf;
}

/***************************************************************************
 *  1, 2 and 7: the last contents are lost. The file has the rows 3..last,
 *  and keeps the content of 3..kept and a part of the next one
 ***************************************************************************/
PRIVATE int test_tail_lost(const char *case_name, int last, int kept, BOOL cipher)
{
    int result = 0;
    char test[128];
    uint64_t offset, end;
    if(build_store(last, cipher) < 0 || row_of(FILE2, kept - 2 + 1, &offset, &end) < 0 ||
            cut_content(offset + 5, FALSE) < 0) {
        return -1;
    }
    off_t md2_size = (last - 2)*ROW;

    snprintf(test, sizeof(test), "%s: a replica", case_name);
    set_expected_results(test, json_pack("[{s:s}]", "msg", MSG_LEFT), NULL, NULL, 1);
    json_t *tranger = startup(FALSE, cipher);
    open_topic(tranger);
    result += expect(test, load(tranger), numbers(1, kept, ""));
    result += expect_int("the md2 is not touched", size_of_a(FILE2, "md2"), md2_size);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    snprintf(test, sizeof(test), "%s: the master", case_name);
    set_expected_results(test,
        json_pack("[{s:s, s:i, s:i, s:I, s:I}]",
            "msg", MSG_CUT,
            "rows_lost", last - kept,
            "rows_kept", kept - 2,
            "first_lost_t", (json_int_t)(DAY1 + DAY + kept + 1),
            "last_lost_t", (json_int_t)(DAY1 + DAY + last)
        ), NULL, NULL, 1);
    tranger = startup(TRUE, cipher);
    open_topic(tranger);
    result += test_json(NULL);

    set_expected_results(test, NULL, NULL, NULL, 1);
    result += expect_int("the md2 is cut", size_of_a(FILE2, "md2"), (kept - 2)*ROW);
    result += expect(test, load(tranger), numbers(1, kept, ""));

    /*
     *  As many appends as rows were lost: they take the place the lost
     *  rows named
     */
    for(int v = 1001; v <= 1004; v++) {
        result += expect_int("append", append(tranger, 1, v), 0);
    }
    snprintf(test, sizeof(test), "%s: new appends", case_name);
    result += expect(test, load(tranger), numbers(1, kept, "1001 1002 1003 1004"));
    result += expect(test, pages(tranger), numbers(1, kept, "1001 1002 1003 1004"));
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    snprintf(test, sizeof(test), "%s: after a restart", case_name);
    set_expected_results(test, NULL, NULL, NULL, 1);
    tranger = startup(TRUE, cipher);
    open_topic(tranger);
    result += expect(test, load(tranger), numbers(1, kept, "1001 1002 1003 1004"));
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  3: no row of the file has its content
 ***************************************************************************/
PRIVATE int test_file_lost(void)
{
    int result = 0;
    if(build_store(12, FALSE) < 0 || cut_content(0, FALSE) < 0) {
        return -1;
    }
    set_expected_results("3. the whole file lost",
        json_pack("[{s:s, s:i, s:i}]", "msg", MSG_CUT, "rows_lost", 10, "rows_kept", 0),
        NULL, NULL, 1);
    json_t *tranger = startup(TRUE, FALSE);
    open_topic(tranger);
    result += expect_int("3. the md2 has no rows", size_of_a(FILE2, "md2"), 0);
    result += expect("3. the other file", load(tranger), "1 2");
    result += expect_int("3. append", append(tranger, 1, 1001), 0);
    result += expect("3. after the append", load(tranger), "1 2 1001");
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    set_expected_results("3. after a restart", NULL, NULL, NULL, 1);
    tranger = startup(TRUE, FALSE);
    open_topic(tranger);
    result += expect("3. after a restart", load(tranger), "1 2 1001");
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  4 and 5: the content cut, or removed, from outside
 ***************************************************************************/
PRIVATE int test_from_outside(const char *case_name, BOOL missing, BOOL old)
{
    int result = 0;
    char test[128];
    char path[PATH_MAX];
    char path_saved[PATH_MAX];
    uint64_t offset, end;
    if(build_store(12, FALSE) < 0 || row_of(FILE2, 8, &offset, &end) < 0) {
        return -1;
    }
    file_of_a(path, sizeof(path), FILE2, "json");
    build_path(path_saved, sizeof(path_saved), path_root, "saved.json", NULL);
    if(copyfile(path, path_saved, 0660, TRUE) < 0) {
        printf("%sERROR%s --> cannot copy %s\n", On_Red BWhite, Color_Off, path);
        return -1;
    }
    if(missing) {
        unlink(path);
    } else if(cut_content(end, TRUE) < 0) {
        return -1;
    }
    if(old) {
        /*  FILE2 is not the last file of the key, which has the time of now  */
        char path_md2[PATH_MAX];
        struct timespec times[2] = {{time(NULL) - 2*3600, 0}, {time(NULL) - 2*3600, 0}};
        file_of_a(path_md2, sizeof(path_md2), FILE2, "md2");
        utimensat(AT_FDCWD, path_md2, times, 0);
        set_expected_results("8. setup", NULL, NULL, NULL, 0);
        json_t *setup = startup(TRUE, FALSE);
        open_topic(setup);
        result += expect_int("a record in a later file", append(setup, 2, 2000), 0);
        tranger2_shutdown(setup);
        discard_expected_results();
    }

    snprintf(test, sizeof(test), "%s: open", case_name);
    set_expected_results(test, NULL, NULL, NULL, 1);
    json_t *tranger = startup(TRUE, FALSE);
    open_topic(tranger);
    result += expect_int("the md2 is not cut", size_of_a(FILE2, "md2"), 10*ROW);
    result += test_json(NULL);

    snprintf(test, sizeof(test), "%s: appends refused", case_name);
    set_expected_results(test,
        json_pack("[{s:s},{s:s}]", "msg", MSG_REFUSED, "msg", MSG_REFUSED), NULL, NULL, 1);
    off_t content_size = size_of_a(FILE2, "json");
    result += expect_int("append", append(tranger, 1, 1001), -1);
    result += expect_int("append again", append(tranger, 1, 1001), -1);
    result += expect_int("the content is not touched", size_of_a(FILE2, "json"), content_size);
    result += expect_int("the md2 is not touched", size_of_a(FILE2, "md2"), 10*ROW);
    result += expect_int("append into another file", append(tranger, 2, 2001), 0);
    result += test_json(NULL);

    if(!missing) {
        snprintf(test, sizeof(test), "%s: the list", case_name);
        set_expected_results(test,
            json_pack("[{s:s},{s:s}]", "msg", MSG_RANGE, "msg", MSG_ONE), NULL, NULL, 1);
        result += expect(test, load(tranger), "");
        result += test_json(NULL);
    }

    snprintf(test, sizeof(test), "%s: the content put back", case_name);
    set_expected_results(test, NULL, NULL, NULL, 1);
    int fd = open(path, O_WRONLY|O_CREAT|O_TRUNC, 0660);
    int fd_saved = open(path_saved, O_RDONLY);
    char bf[8*1024];
    ssize_t ln = read(fd_saved, bf, sizeof(bf));
    if(ln <= 0 || write(fd, bf, (size_t)ln) != ln) {
        printf("%sERROR%s --> cannot put back %s\n", On_Red BWhite, Color_Off, path);
        result += -1;
    }
    close(fd);
    close(fd_saved);
    unlink(path_saved);
    result += expect_int("append", append(tranger, 1, 1001), 0);
    result += expect(test, load(tranger), numbers(1, 12, old? "1001 2000 2001": "1001 2001"));
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  6: rows with no content that no power cut left
 ***************************************************************************/
PRIVATE int test_not_in_order(void)
{
    int result = 0;
    uint64_t offset, end;
    if(build_store(12, FALSE) < 0 || row_of(FILE2, 6, &offset, &end) < 0 ||
            cut_content(end, FALSE) < 0) {
        return -1;
    }
    /*
     *  The rows 8 and 9 change their places
     */
    char path[PATH_MAX];
    char rows[2*ROW];
    char swapped[2*ROW];
    struct stat st;
    file_of_a(path, sizeof(path), FILE2, "md2");
    int fd = open(path, O_RDWR);
    if(fd < 0 || fstat(fd, &st) < 0 || pread(fd, rows, sizeof(rows), 7*ROW) != sizeof(rows)) {
        printf("%sERROR%s --> cannot read %s\n", On_Red BWhite, Color_Off, path);
        return -1;
    }
    memcpy(swapped, rows + ROW, ROW);
    memcpy(swapped + ROW, rows, ROW);
    if(pwrite(fd, swapped, sizeof(swapped), 7*ROW) != sizeof(swapped)) {
        result += -1;
    }
    close(fd);

    set_expected_results("6. rows not in order", json_pack("[{s:s},{s:s}]",
        "msg", MSG_ORDER,
        "msg", MSG_REFUSED
    ), NULL, NULL, 1);
    json_t *tranger = startup(TRUE, FALSE);
    open_topic(tranger);
    result += expect_int("6. the md2 is not cut", size_of_a(FILE2, "md2"), 10*ROW);
    result += expect_int("6. append", append(tranger, 1, 1001), -1);
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  9, 10 and 11: the files have their size, and zeros at their end. The
 *  second file has the rows 3..12. The last `rows` rows are zeros, with
 *  their contents. The `contents` rows before them are good, and only their
 *  contents are zeros (of the first of them, all but its first bytes).
 ***************************************************************************/
PRIVATE int test_zeros(const char *case_name, int rows, int contents, BOOL old, BOOL cipher)
{
    int result = 0;
    char test[128];
    uint64_t offset, end;
    int kept = 12 - rows - contents;
    if(build_store(12, cipher) < 0) {
        return -1;
    }
    if(old) {
        /*  FILE2 is not the last file of the key, which has the time of now  */
        set_expected_results("zeros: setup", NULL, NULL, NULL, 0);
        json_t *setup = startup(TRUE, cipher);
        open_topic(setup);
        result += expect_int("a record in a later file", append(setup, 2, 2000), 0);
        tranger2_shutdown(setup);
        discard_expected_results();
    }
    if(row_of(FILE2, kept - 2 + 1, &offset, &end) < 0 ||
            zeros_to_the_end(FILE2, "json", contents? offset + 5: offset) < 0 ||
            zeros_to_the_end(FILE2, "md2", (uint64_t)(10 - rows)*ROW) < 0 ||
            written_before(old) < 0) {
        return -1;
    }

    snprintf(test, sizeof(test), "%s: a replica", case_name);
    json_t *jn_expected = json_pack("[{s:s}]", "msg", MSG_LEFT);
    if(kept == 2) {     // no row of the file is left
        json_array_append_new(jn_expected, json_pack("{s:s}", "msg", MSG_EMPTY));
    }
    set_expected_results(test, jn_expected, NULL, NULL, 1);
    json_t *tranger = startup(FALSE, cipher);
    open_topic(tranger);
    result += expect(test, load(tranger), numbers(1, kept, old? "2000": ""));
    result += expect_int("the md2 is not touched", size_of_a(FILE2, "md2"), 10*ROW);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    snprintf(test, sizeof(test), "%s: the master", case_name);
    jn_expected = json_pack("[{s:s, s:i, s:i, s:I, s:I}]",
        "msg", MSG_CUT,
        "rows_lost", rows + contents,
        "rows_kept", kept - 2,
        "first_lost_t", (json_int_t)(contents? DAY1 + DAY + kept + 1: 0),
        "last_lost_t", (json_int_t)(contents? DAY1 + DAY + 12 - rows: 0)
    );
    if(kept == 2) {
        json_array_append_new(jn_expected, json_pack("{s:s}", "msg", MSG_EMPTY));
    }
    set_expected_results(test, jn_expected, NULL, NULL, 1);
    tranger = startup(TRUE, cipher);
    open_topic(tranger);
    result += test_json(NULL);

    set_expected_results(test, NULL, NULL, NULL, 1);
    result += expect_int("the md2 is cut", size_of_a(FILE2, "md2"), (kept - 2)*ROW);
    result += expect(test, load(tranger), numbers(1, kept, old? "2000": ""));
    for(int v = 1001; v <= 1004; v++) {
        result += expect_int("append", append(tranger, 1, v), 0);
    }
    const char *more = old? "1001 1002 1003 1004 2000": "1001 1002 1003 1004";
    snprintf(test, sizeof(test), "%s: new appends", case_name);
    result += expect(test, load(tranger), numbers(1, kept, more));
    result += expect(test, pages(tranger), numbers(1, kept, more));
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    /*
     *  Every content is good now: a start of the machine is not a loss
     */
    result += written_before(old);
    snprintf(test, sizeof(test), "%s: after a restart", case_name);
    set_expected_results(test, NULL, NULL, NULL, 1);
    tranger = startup(TRUE, cipher);
    open_topic(tranger);
    result += expect(test, load(tranger), numbers(1, kept, more));
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  12: the last record was deleted, and its content zeroed
 ***************************************************************************/
PRIVATE int test_last_deleted(const char *case_name, BOOL cipher)
{
    int result = 0;
    if(build_store(12, cipher) < 0) {
        return -1;
    }
    set_expected_results(case_name, NULL, NULL, NULL, 1);
    json_t *tranger = startup(TRUE, cipher);
    open_topic(tranger);
    result += expect_int("delete the last record",
        tranger2_delete_instance(tranger, TOPIC_NAME, "A", (uint64_t)(DAY1 + DAY + 12), 10, TRUE), 0);
    tranger2_shutdown(tranger);
    result += written_before(FALSE);

    tranger = startup(TRUE, cipher);
    open_topic(tranger);
    result += expect_int("the md2 is not cut", size_of_a(FILE2, "md2"), 10*ROW);
    result += expect(case_name, load(tranger), numbers(1, 11, ""));
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  13: the second file is compressed with its rows 3..12, and then it takes
 *  the late records 13..15
 ***************************************************************************/
typedef enum {
    LATE_ZEROS = 0,     // the contents of 14 and 15 are zeros
    LATE_CUT,           // they are past the end of the .json
    LATE_ROW,           // and the row 15 is of zeros too
    HOLE_ONLY,          // no late record reached the disk, the .json is only the hole
    HOLE_ROW,           // and the row 13 is of zeros
    HOLE_SHORT,         // and the .json is shorter than the compressed part
    HOLE_SHORT_ROWS     // that too, and longer than its rows: the md2 lost two of the compressed part
} compressed_case_t;

PRIVATE int test_compressed(const char *case_name, compressed_case_t what, BOOL cipher)
{
    int result = 0;
    char test[128];
    char long_text[1024];
    memset(long_text, 'x', sizeof(long_text) - 1);
    long_text[sizeof(long_text) - 1] = 0;
    text = long_text;
    int built = build_store(12, cipher);
    text = "";
    if(built < 0) {
        return -1;
    }
    set_expected_results("compressed: setup", NULL, NULL, NULL, 0);
    json_t *setup = startup(TRUE, cipher);
    open_topic(setup);
    result += written_before(TRUE);     // a file written a moment ago is not compressed
    json_t *jn_report = tranger2_compress_key_files(setup, TOPIC_NAME, "A", (uint64_t)time(NULL));
    JSON_DECREF(jn_report)
    result += expect_int("the .json is gone, the content is compressed", size_of_a(FILE2, "json"), -1);
    for(int v = 13; v <= 15; v++) {
        result += expect_int("a late record", append(setup, 1, v), 0);
    }
    tranger2_shutdown(setup);
    discard_expected_results();

    /*
     *  `kept` is the last record kept, `rows` the rows of the md2 at the open
     */
    int kept = 13;
    int rows = 13;
    uint64_t offset, end, offset_late, end_late;
    if(row_of(FILE2, 11, &offset, &end) < 0 || row_of(FILE2, 12, &offset_late, &end_late) < 0) {
        return -1;
    }
    switch(what) {
    case LATE_ZEROS:
        result += zeros_to_the_end(FILE2, "json", offset_late + 5);
        break;
    case LATE_CUT:
        result += cut_content(offset_late + 5, FALSE);
        break;
    case LATE_ROW:
        result += zeros_to_the_end(FILE2, "json", offset_late);
        result += zeros_to_the_end(FILE2, "md2", 12*ROW);
        break;
    case HOLE_ONLY:
    case HOLE_ROW:
    case HOLE_SHORT:
    case HOLE_SHORT_ROWS:
        {
            char path[PATH_MAX];
            kept = what == HOLE_SHORT_ROWS? 10: 12;
            rows = what == HOLE_ROW? 11: kept - 2;
            file_of_a(path, sizeof(path), FILE2, "md2");
            if(truncate(path, rows*ROW) < 0) {
                result += -1;
            }
            if(what == HOLE_ROW) {
                result += zeros_to_the_end(FILE2, "md2", 10*ROW);
            }
            uint64_t cut_at = what == HOLE_SHORT? offset - 20: offset;
            if(what == HOLE_SHORT_ROWS && row_of(FILE2, rows, &offset, &cut_at) < 0) {
                return -1;
            }
            result += cut_content(cut_at, FALSE);
        }
        break;
    }
    result += written_before(FALSE);
    BOOL some_lost = rows != kept - 2;
    BOOL refused = (what == HOLE_SHORT || what == HOLE_SHORT_ROWS)? TRUE: FALSE;

    snprintf(test, sizeof(test), "%s: a replica", case_name);
    set_expected_results(test,
        some_lost? json_pack("[{s:s}]", "msg", MSG_LEFT): NULL, NULL, NULL, 1);
    json_t *tranger = startup(FALSE, cipher);
    open_topic(tranger);
    result += expect(test, load(tranger), numbers(1, kept, ""));
    result += expect_int("the md2 is not touched", size_of_a(FILE2, "md2"), rows*ROW);
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    snprintf(test, sizeof(test), "%s: the master", case_name);
    set_expected_results(test,
        some_lost? json_pack("[{s:s, s:i, s:i}]",
            "msg", MSG_CUT,
            "rows_lost", rows - (kept - 2),
            "rows_kept", kept - 2
        ): NULL, NULL, NULL, 1);
    tranger = startup(TRUE, cipher);
    open_topic(tranger);
    result += test_json(NULL);

    BOOL not_read = what == HOLE_SHORT_ROWS && geteuid() != 0;      // root reads any file
    snprintf(test, sizeof(test), "%s: the records", case_name);
    set_expected_results(test,
        not_read? json_pack("[{s:s}, {s:s}, {s:s}]",
            "msg", "The size of a compressed content cannot be read: all of it is taken as compressed",
            "msg", "Cannot append record, the size of the compressed part of its content file cannot be read",
            "msg", MSG_REFUSED
        ):
        refused? json_pack("[{s:s}]", "msg", MSG_REFUSED): NULL, NULL, NULL, 1);
    result += expect_int("the md2", size_of_a(FILE2, "md2"), (kept - 2)*ROW);
    result += expect(test, load(tranger), numbers(1, kept, ""));
    if(not_read) {
        char path[PATH_MAX];
        file_of_a(path, sizeof(path), FILE2, "zjson");
        chmod(path, 0);
        result += expect_int("append, the .zjson cannot be read", append(tranger, 1, 1001), -1);
        chmod(path, 0660);
    }
    result += expect_int("append", append(tranger, 1, 1001), refused? -1: 0);
    const char *more = refused? "": "1001";
    result += expect(test, load(tranger), numbers(1, kept, more));
    tranger2_shutdown(tranger);
    result += test_json(NULL);

    result += written_before(FALSE);
    snprintf(test, sizeof(test), "%s: after a restart", case_name);
    set_expected_results(test, NULL, NULL, NULL, 1);
    tranger = startup(TRUE, cipher);
    open_topic(tranger);
    result += expect(test, load(tranger), numbers(1, kept, more));
    result += expect(test, pages(tranger), numbers(1, kept, more));
    tranger2_shutdown(tranger);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int do_test(void)
{
    int result = 0;

    const char *home = getenv("HOME");
    build_path(path_root, sizeof(path_root), home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    build_path(path_keys, sizeof(path_keys), path_root, "tr_rows_without_content.keys", NULL);

    result += test_tail_lost("1. the last contents lost", 12, 8, FALSE);
    result += test_tail_lost("2. many contents lost", 402, 100, FALSE);
    result += test_file_lost();
    result += test_from_outside("4. cut from outside", FALSE, FALSE);
    result += test_from_outside("5. missing", TRUE, FALSE);
    result += test_from_outside("8. an old file, cut from outside", FALSE, TRUE);
    result += test_not_in_order();
    result += test_zeros("9. a row of zeros", 1, 0, FALSE, FALSE);
    result += test_zeros("9. rows of zeros in an old file", 2, 1, TRUE, FALSE);
    result += test_zeros("10. a content of zeros", 0, 1, FALSE, FALSE);
    result += test_zeros("10. contents of zeros", 0, 10, FALSE, FALSE);
    result += test_zeros("11. rows and contents of zeros", 3, 4, FALSE, FALSE);
    result += test_last_deleted("12. the last record deleted", FALSE);
    result += test_compressed("13. late contents of zeros", LATE_ZEROS, FALSE);
    result += test_compressed("13. late contents cut", LATE_CUT, FALSE);
    result += test_compressed("13. a late row of zeros", LATE_ROW, FALSE);
    result += test_compressed("13. only the hole", HOLE_ONLY, FALSE);
    result += test_compressed("13. only the hole, and a row of zeros", HOLE_ROW, FALSE);
    result += test_compressed("13. a short hole", HOLE_SHORT, FALSE);
    result += test_compressed("13. a short hole, longer than the rows", HOLE_SHORT_ROWS, FALSE);

    unlink(path_keys);
    json_t *jn_keys = tranger2_keys_file_create(0, path_keys);
    if(!jn_keys) {
        printf("%sERROR%s --> 7: cannot make the file of keys\n", On_Red BWhite, Color_Off);
        result += -1;
    } else {
        JSON_DECREF(jn_keys)
        result += test_tail_lost("7. encrypted", 12, 8, TRUE);
        result += test_zeros("11. a row of zeros, encrypted", 1, 0, FALSE, TRUE);
        result += test_zeros("11. rows and contents of zeros, encrypted", 3, 4, FALSE, TRUE);
        result += test_last_deleted("12. the last record deleted, encrypted", TRUE);
        result += test_compressed("13. late contents of zeros, encrypted", LATE_ZEROS, TRUE);
        result += test_compressed("13. only the hole, encrypted", HOLE_ONLY, TRUE);
    }
    unlink(path_keys);

    rmrdir(path_database);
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
