/****************************************************************************
 *          tr2restore.c
 *
 *          Restore a copy of a timeranger2 store, one made by copy-store or
 *          by copy_at of C_TRANGER (tranger2_open_copy()).
 *
 *          The copy is looked at first, each file of its list, and then its
 *          bytes are copied in a directory that must not exist: the store of
 *          before is moved away by hand, never overwritten. The new
 *          directory has its name only when it is whole and in the disk.
 *
 *          The manifest of the copy goes to stdout, one json document; what
 *          happens and the logs go to stderr.
 *          Exit code: 0 done (with --check, the copy is good), 1 not.
 *
 *          With --test=DIRECTORY it tests that the copy can be restored, and
 *          leaves nothing: it restores it in <DIRECTORY>/.restore-test,
 *          compares the bytes with the ones of the copy, opens the store and
 *          reads every record of its topics (not of an encrypted one: the
 *          keys are not here), and removes it. C_COPY_TESTER of the
 *          archive_keeper runs it. The result goes to stdout:
 *
 *          {"result", "error", "copy", "kind", "files", "bytes", "topics",
 *           "keys", "records", "seconds"}
 *
 *          result: "good", "encrypted" (the bytes are good, the records were
 *          not read), "bad", and "not_done": this machine could not do it (no
 *          room, no memory), and that says nothing of the copy.
 *          Exit code: 0 good or encrypted, 1 bad, 2 not done.
 *
 *          Copyright (c) 2026-2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <stdarg.h>
#include <limits.h>
#include <argp-standalone.h>
#include <time.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <syslog.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <linux/ioprio.h>

#include <gobj.h>
#include <helpers.h>
#include <kwid.h>
#include <timeranger2.h>

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define NAME        "tr2restore"
#define DOC         "Restore a copy of a timeranger2 store (copy-store of C_TRANGER) in " \
                    "DIRECTORY, that must not exist. COPY is <copy_directory>/<database>/<copy_id>. " \
                    "With --check, only look that the copy is good. With --test, restore it apart, " \
                    "compare it, read it, and remove what was restored."

#define VERSION     YUNETA_VERSION
#define SUPPORT     "<support at artgins.com>"
#define DATETIME    __DATE__ " " __TIME__

#define EXIT_ERROR  1
#define EXIT_NOT_DONE   2       // of --test

#define TEST_NAME       ".restore-test"         // in the directory of the tests, and with ".new" while it is restored
#define TEST_LOCK       ".restore-test.lock"
#define TEST_LOGS       1000                    // lines of log that a test writes
#define FREE_PERCENT    10
#define TEST_IO_SIZE    (256*1024)

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  Used by main to communicate with parse_opt.
 */
#define MIN_ARGS 1
#define MAX_ARGS 2
struct arguments {
    char *args[MAX_ARGS+1];     /* positional args */
    int check;
    char *test;                 // directory of the tests
    int free_percent;
};

/*
 *  A test of a copy
 */
typedef struct {
    const char *result;         // "good", "encrypted", "bad", "not_done"
    char error[PATH_MAX + 512];
    char restored[PATH_MAX];    // <DIRECTORY>/.restore-test
    char store[PATH_MAX];       // the files of the copy
    json_t *jn_manifest;
    char *bf;                   // two of TEST_IO_SIZE
    json_int_t files;           // compared
    json_int_t bytes;
    json_int_t topics;
    json_int_t keys;
    json_int_t records;
    json_int_t no_key;          // records not read, their key of the store is not here
} test_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void yuno_catch_signals(void);
static error_t parse_opt (int key, char *arg, struct argp_state *state);

/***************************************************************************
 *      Data
 ***************************************************************************/
const char *argp_program_version = NAME " " VERSION;
const char *argp_program_bug_address = SUPPORT;

/* Program documentation. */
static char doc[] = DOC;

/* A description of the arguments we accept. */
static char args_doc[] = "COPY DIRECTORY\n--check COPY\n--test=DIRECTORY [COPY]";

/*
 *  The options we understand.
 *  See https://www.gnu.org/software/libc/manual/html_node/Argp-Option-Vectors.html
 */
static struct argp_option options[] = {
/*-name-----------------key-----arg-----------------flags---doc-----------------group */
{"check",               'c',    0,                  0,      "Look that every file of the copy is there and is not shorter than its list says. Nothing is written.", 1},
{"test",                't',    "DIRECTORY",        0,      "Test that the copy can be restored: restore it in <DIRECTORY>/" TEST_NAME ", compare it with the copy, read every record of the store, and remove it. With no COPY, only remove what a test that was cut left there.", 2},
{"free-percent",        1,      "N",                0,      "With --test, the percent of the disk that must be free with the copy restored (default: 10).", 2},
{0}
};

/* Our argp parser. */
static struct argp argp = {
    options,
    parse_opt,
    args_doc,
    doc,
    0,
    0,
    0
};

/***************************************************************************
 *  Parse a single option
 ***************************************************************************/
static error_t parse_opt(int key, char *arg, struct argp_state *state)
{
    /*
     *  Get the input argument from argp_parse,
     *  which we know is a pointer to our arguments structure.
     */
    struct arguments *arguments_ = state->input;

    switch (key) {
    case 'c':
        arguments_->check = 1;
        break;

    case 't':
        arguments_->test = arg;
        break;

    case 1:
        {
            char *end = NULL;
            long percent = strtol(arg, &end, 10);
            if(!*arg || *end || percent < 0 || percent > 100) {
                argp_error(state, "--free-percent is a number from 0 to 100, not '%s'", arg);
            }
            arguments_->free_percent = (int)percent;
        }
        break;

    case ARGP_KEY_ARG:
        if (state->arg_num >= MAX_ARGS) {
            /* Too many arguments_. */
            argp_usage (state);
        }
        arguments_->args[state->arg_num] = arg;
        break;

    case ARGP_KEY_END:
        if(arguments_->test) {
            if(arguments_->check || state->arg_num > 1 || !arguments_->test[0]) {
                argp_usage (state);
            }
        } else if (state->arg_num != (arguments_->check? 1: 2)) {
            /* COPY and DIRECTORY, or --check and COPY */
            argp_usage (state);
        }
        break;

    default:
        return ARGP_ERR_UNKNOWN;
    }
    return 0;
}

/***************************************************************************
 *  Logs go to stderr: stdout carries only the json result
 ***************************************************************************/
PRIVATE char first_error[256];      // the cause: the ones after it come from it
PRIVATE int test_logs = -1;         // lines of log of a test. -1: it is no test, all are written

/*
 *  A store with a key that is not here says one line for each key, and the
 *  stderr of a test can be a file of the memory of who runs it
 */
PRIVATE BOOL has_room_for_log(void)
{
    if(test_logs < 0) {
        return TRUE;
    }
    if(test_logs < TEST_LOGS) {
        test_logs++;
        return TRUE;
    }
    if(test_logs == TEST_LOGS) {
        test_logs++;
        fprintf(stderr, "%s: more than %d lines of log, the next ones are not written\n", NAME, TEST_LOGS);
    }
    return FALSE;
}

PRIVATE int stderr_write(void *h, int priority, const char *bf, size_t len)
{
    if(priority <= LOG_ERR && !first_error[0]) {
        snprintf(first_error, sizeof(first_error), "%s", gobj_log_last_message());
    }
    if(len > 0 && has_room_for_log()) {
        fwrite(bf, 1, len, stderr);
        fputc('\n', stderr);
    }
    return 0;
}

PRIVATE int stderr_fwrite(void *h, int priority, const char *fmt, ...)
{
    if(!has_room_for_log()) {
        return 0;
    }
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    return 0;
}

/***************************************************************************
 *  What the copy is, for the person that restores it
 ***************************************************************************/
PRIVATE void say_copy(json_t *jn_manifest)
{
    char date[90] = "";
    time_t t = (time_t)kw_get_int(0, jn_manifest, "t", 0, 0);
    struct tm tm;
    if(gmtime_r(&t, &tm)) {
        strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%SZ", &tm);
    }
    const char *min_read_version = kw_get_str(0, jn_manifest, "min_read_version", "", 0);
    fprintf(stderr, "%s: a good copy of the store '%s' as it was at %s: %lld files, %lld bytes\n",
        NAME,
        kw_get_str(0, jn_manifest, "database", "", 0),
        date,
        (long long)kw_get_int(0, jn_manifest, "files", 0, 0),
        (long long)kw_get_int(0, jn_manifest, "bytes", 0, 0)
    );
    if(kw_get_bool(0, jn_manifest, "encrypted", 0, 0)) {
        fprintf(stderr, "%s: the store is encrypted: its keys are NOT in the copy\n", NAME);
    }
    if(!empty_string(min_read_version)) {
        fprintf(stderr, "%s: only a yuno of the SDK %s or of a later one can read it\n", NAME, min_read_version);
    }
}

/***************************************************************************
 *  The result of a test, the first one that is said stays. Return -1
 ***************************************************************************/
PRIVATE int test_is(test_t *test, const char *result, const char *fmt, ...)
{
    if(!test->result) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(test->error, sizeof(test->error), fmt, ap);
        va_end(ap);
        test->result = result;
    }
    return -1;
}

/***************************************************************************
 *  Remove what a test left, in the directory of the tests
 ***************************************************************************/
PRIVATE int remove_tests(const char *directory)
{
    const char *names[] = {TEST_NAME, TEST_NAME ".new", NULL};
    char path[PATH_MAX];
    struct stat st;
    int ret = 0;
    for(int i = 0; names[i]; i++) {
        if(!build_path(path, sizeof(path), directory, names[i], NULL)) {
            return -1;  // Error already logged
        }
        if(lstat(path, &st) < 0 && errno == ENOENT) {
            continue;
        }
        if(rmrdir(path) < 0) {
            ret = -1;   // Error already logged
        }
    }
    return ret;
}

/***************************************************************************
 *  Read `size` bytes. Return the ones read, less than `size` only at the end
 *  of the file, or -1 with errno
 ***************************************************************************/
PRIVATE ssize_t read_whole(int fd, char *bf, size_t size, off_t offset)
{
    size_t had = 0;
    while(had < size) {
        ssize_t got = pread(fd, bf + had, size - had, offset + (off_t)had);
        if(got < 0 && errno == EINTR) {
            continue;
        }
        if(got < 0) {
            return -1;
        }
        if(got == 0) {
            break;
        }
        had += (size_t)got;
    }
    return (ssize_t)had;
}

/***************************************************************************
 *  The files of the disk, not the ones of the memory: what is in the page
 *  cache is dropped before the read, and after it, so a test does not take
 *  the memory of the others
 ***************************************************************************/
PRIVATE int open_from_disk(const char *path)
{
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd >= 0) {
        posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);   // an advice: its failure is only slower
        posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
    }
    return fd;
}

PRIVATE void close_from_disk(int fd)
{
    if(fd >= 0) {
        posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
        close(fd);
    }
}

/***************************************************************************
 *  A file of the restored tree has the bytes of the one of the copy, that can
 *  be longer than its list says
 ***************************************************************************/
PRIVATE BOOL compare_file_cb(
    hgobj gobj,
    void *user_data,
    wd_found_type type,
    char *fullpath,
    const char *directory,
    char *name,
    int level,
    wd_option opt
)
{
    test_t *test = user_data;
    char path[PATH_MAX];
    const char *rel = fullpath + strlen(test->restored);
    while(*rel == '/') {
        rel++;
    }
    if(!build_path(path, sizeof(path), test->store, rel, NULL)) {
        test_is(test, "not_done", "the path of a file is too long: %s", rel);
        return FALSE;
    }
    int copy = open_from_disk(path);
    int copy_errno = errno;
    int restored = open_from_disk(fullpath);
    int restored_errno = errno;
    if(copy < 0) {
        test_is(test, "bad", "a file of the copy cannot be read: %s: %s", rel, strerror(copy_errno));
    } else if(restored < 0) {
        test_is(test, "not_done", "a restored file cannot be read: %s: %s", rel, strerror(restored_errno));
    }
    off_t offset = 0;
    while(!test->result) {
        ssize_t want = read_whole(restored, test->bf, TEST_IO_SIZE, offset);
        if(want < 0) {
            test_is(test, "not_done", "a restored file cannot be read: %s: %s", rel, strerror(errno));
            break;
        }
        ssize_t have = read_whole(copy, test->bf + TEST_IO_SIZE, (size_t)want, offset);
        if(have < 0) {
            test_is(test, "bad", "a file of the copy cannot be read: %s: %s", rel, strerror(errno));
        } else if(have != want || memcmp(test->bf, test->bf + TEST_IO_SIZE, (size_t)want) != 0) {
            test_is(test, "bad", "a restored file is not the one of the copy: %s", rel);
        }
        offset += want;
        if(want < TEST_IO_SIZE) {
            break;
        }
    }
    close_from_disk(copy);
    close_from_disk(restored);
    test->files++;
    test->bytes += (json_int_t)offset;
    return test->result? FALSE: TRUE;
}

/***************************************************************************
 *  Can every file of the copy be read? A restore that failed does not say
 *  if it was the copy or the new files
 ***************************************************************************/
PRIVATE BOOL read_file_cb(
    hgobj gobj,
    void *user_data,
    wd_found_type type,
    char *fullpath,
    const char *directory,
    char *name,
    int level,
    wd_option opt
)
{
    test_t *test = user_data;
    int fd = open_from_disk(fullpath);
    off_t offset = 0;
    ssize_t got = -1;
    while(fd >= 0 && (got = read_whole(fd, test->bf, TEST_IO_SIZE, offset)) == TEST_IO_SIZE) {
        offset += got;
    }
    if(fd < 0 || got < 0) {
        test_is(test, "bad", "a file of the copy cannot be read: %s: %s", fullpath, strerror(errno));
    }
    close_from_disk(fd);
    return test->result? FALSE: TRUE;
}

/***************************************************************************
 *  A record that is read
 ***************************************************************************/
PRIVATE int read_record_cb(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,       // iterator, don't own
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record      // must be owned
)
{
    test_t *test = (test_t *)(size_t)json_integer_value(json_object_get(list, "test"));
    test->records++;
    JSON_DECREF(record)
    return 0;
}

/***************************************************************************
 *  Did a load fail because the key that encrypted a record is not here? Any
 *  other failure is of the copy
 ***************************************************************************/
PRIVATE BOOL is_for_no_key(test_t *test, json_t *tranger)
{
    json_t *jn_info = tranger2_keys_info(tranger);
    json_int_t no_key = kw_get_int(0, jn_info, "not_read`no_key", 0, KW_REQUIRED);
    JSON_DECREF(jn_info)
    if(no_key <= test->no_key) {
        return FALSE;
    }
    test->no_key = no_key;
    first_error[0] = 0;     // it is no error of the copy
    return TRUE;
}

/***************************************************************************
 *  Every record of a topic. Return -1: it says the result
 ***************************************************************************/
PRIVATE int read_topic(test_t *test, json_t *tranger, const char *topic_name)
{
    json_t *topic = tranger2_open_topic(tranger, topic_name, FALSE);
    if(!topic) {
        return test_is(test, "bad", "a topic of the restored store cannot be opened: %s: %s", topic_name, first_error);
    }

    /*
     *  What is read is what was restored, and nothing else of the disk
     */
    char directory[PATH_MAX];
    if(!build_path(directory, sizeof(directory), test->restored, topic_name, NULL)) {
        return test_is(test, "not_done", "the path of a topic is too long: %s", topic_name);
    }
    if(strcmp(kw_get_str(0, topic, "directory", "", KW_REQUIRED), directory) != 0) {
        return test_is(test, "bad", "a topic of the restored store is of another directory: %s", topic_name);
    }
    test->topics++;
    json_t *jn_keys = tranger2_list_keys(tranger, topic_name);
    size_t idx; json_t *jn_key;
    json_array_foreach(jn_keys, idx, jn_key) {
        const char *key = json_string_value(jn_key);
        json_t *iterator = tranger2_open_iterator(
            tranger,
            topic_name,
            key,
            json_object(),          // owned
            read_record_cb,
            NULL,                   // iterator id: the key
            NAME,                   // creator
            NULL,                   // data
            json_pack("{s:I}", "test", (json_int_t)(size_t)test)    // extra
        );
        test->keys++;
        BOOL good = (iterator && !json_is_true(json_object_get(iterator, "load_failed")))? TRUE: FALSE;
        if(iterator) {
            tranger2_close_iterator(tranger, iterator);
        }
        if(!good && !is_for_no_key(test, tranger)) {
            test_is(test, "bad", "the records of a key of the restored store cannot be read: %s, key '%s': %s",
                topic_name, key, first_error);
            break;
        }
    }
    JSON_DECREF(jn_keys)
    tranger2_close_topic(tranger, topic_name);
    return test->result? -1: 0;
}

/***************************************************************************
 *  The restored store opens, and its records are read
 ***************************************************************************/
PRIVATE int read_store(test_t *test, const char *directory)
{
    first_error[0] = 0;
    json_t *tranger = tranger2_startup(0, json_pack("{s:s, s:s}",
        "path", directory,
        "database", TEST_NAME
    ), 0);
    if(!tranger) {
        return test_is(test, "bad", "the restored store cannot be opened: %s", first_error);
    }
    json_t *jn_topics = tranger2_list_topic_names(tranger);
    if(!jn_topics) {
        test_is(test, "not_done", "the topics of the restored store cannot be listed: %s", first_error);
    }
    size_t idx; json_t *jn_topic;
    json_array_foreach(jn_topics, idx, jn_topic) {
        const char *topic_name = json_string_value(jn_topic);
        char topic_directory[PATH_MAX];
        if(!build_path(topic_directory, sizeof(topic_directory), test->restored, topic_name, NULL)) {
            test_is(test, "not_done", "the path of a topic is too long: %s", topic_name);
            break;
        }
        if(!file_exists(topic_directory, "topic_desc.json")) {
            continue;   // a directory of the store that is no topic
        }
        if(read_topic(test, tranger, topic_name) < 0) {
            break;
        }
    }
    JSON_DECREF(jn_topics)

    if(!test->result && test->no_key > 0) {
        test->result = "encrypted";     // it has records of when it encrypted, and its manifest says that it does not
    }
    tranger2_shutdown(tranger);
    return test->result? -1: 0;
}

/***************************************************************************
 *  Is there room for the copy in the directory of the tests?
 ***************************************************************************/
PRIVATE int look_at_room(test_t *test, const char *directory, int free_percent)
{
    struct statvfs vfs;
    if(statvfs(directory, &vfs) < 0) {
        return test_is(test, "not_done", "the directory of the tests cannot be read: %s: %s", directory, strerror(errno));
    }
    double bytes = (double)kw_get_int(0, test->jn_manifest, "bytes", 0, 0);
    double files = (double)kw_get_int(0, test->jn_manifest, "files", 0, 0);
    double total = (double)vfs.f_blocks*(double)vfs.f_frsize;
    double left = (double)vfs.f_bavail*(double)vfs.f_frsize - bytes;
    double inodes = (double)vfs.f_favail - files;   // some filesystems have no number of inodes, and say 0
    if(left < 0 || left*100 < total*free_percent ||
            (vfs.f_files > 0 && (inodes < 0 || inodes*100 < (double)vfs.f_files*free_percent))) {
        return test_is(test, "not_done",
            "no room: the copy has %.0f bytes and %.0f files, and %d%% of the disk of the tests must stay free",
            bytes, files, free_percent);
    }
    return 0;
}

/***************************************************************************
 *  The test. What it says is in `test`
 ***************************************************************************/
PRIVATE void test_copy(test_t *test, const char *copy, const char *directory, int free_percent)
{
    test->bf = gbmem_malloc(2*TEST_IO_SIZE);
    if(!test->bf ||
            !build_path(test->restored, sizeof(test->restored), directory, TEST_NAME, NULL) ||
            !build_path(test->store, sizeof(test->store), copy, "store", NULL)) {
        test_is(test, "not_done", "%s", first_error);
        return;
    }
    test->jn_manifest = tranger2_restore_copy(0, copy, NULL);
    if(!test->jn_manifest) {
        test_is(test, "bad", "%s", first_error);
        return;
    }
    say_copy(test->jn_manifest);
    if(look_at_room(test, directory, free_percent) < 0) {
        return;
    }
    json_t *jn_restored = tranger2_restore_copy(0, copy, test->restored);
    if(!jn_restored) {
        walk_dir_tree(0, test->store, NULL, WD_RECURSIVE|WD_HIDDENFILES|WD_MATCH_REGULAR_FILE, read_file_cb, test);
        test_is(test, "not_done", "%s", first_error);   // no file of the copy says it is bad
        return;
    }
    JSON_DECREF(jn_restored)

    if(walk_dir_tree(0, test->restored, NULL, WD_RECURSIVE|WD_HIDDENFILES|WD_MATCH_REGULAR_FILE, compare_file_cb, test) < 0) {
        test_is(test, "not_done", "%s", first_error);
    }
    if(!test->result && (test->files != kw_get_int(0, test->jn_manifest, "files", 0, 0) ||
            test->bytes != kw_get_int(0, test->jn_manifest, "bytes", 0, 0))) {
        test_is(test, "bad", "the restored files are not the ones that the manifest of the copy says");
    }
    if(test->result || strcmp(kw_get_str(0, test->jn_manifest, "kind", "store", 0), "store") != 0) {
        return;     // a directory has no records
    }
    if(kw_get_bool(0, test->jn_manifest, "encrypted", 0, 0)) {
        test->result = "encrypted";
        return;
    }
    const char *min_read_version = kw_get_str(0, test->jn_manifest, "min_read_version", "", 0);
    if(!empty_string(min_read_version) && version_cmp(YUNETA_VERSION, min_read_version) < 0) {
        test_is(test, "not_done", "only the SDK %s or a later one can read it, and this one is %s",
            min_read_version, YUNETA_VERSION);
        return;
    }
    read_store(test, directory);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_inside(const char *path, const char *directory)
{
    char real_path[PATH_MAX];
    char real_directory[PATH_MAX];
    if(!realpath(path, real_path) || !realpath(directory, real_directory)) {
        return FALSE;   // what is not there is said later
    }
    size_t len = strlen(real_directory);
    return (strncmp(real_path, real_directory, len) == 0 &&
        (real_path[len] == 0 || real_path[len] == '/'))? TRUE: FALSE;
}

/***************************************************************************
 *  A copy is only read: a test writes nothing inside it, and does not remove
 *  it as what a test of before left. Return NULL, or why not
 ***************************************************************************/
PRIVATE const char *bad_directory(const char *directory, const char *copy)
{
    if(!copy) {
        return NULL;
    }
    if(is_inside(directory, copy)) {
        return "the directory of the tests is inside the copy";
    }
    const char *names[] = {TEST_NAME, TEST_NAME ".new", NULL};
    char path[PATH_MAX];
    for(int i = 0; names[i]; i++) {
        if(!build_path(path, sizeof(path), directory, names[i], NULL)) {
            return "the path of the directory of the tests is too long";    // Error already logged
        }
        if(is_inside(copy, path)) {
            return "the copy is where a test restores one, and it is removed there, in the directory of the tests";
        }
    }
    return NULL;
}

/***************************************************************************
 *  --test. Return the exit code
 ***************************************************************************/
PRIVATE int run_test(const char *copy, const char *directory, int free_percent)
{
    test_t test = {0};
    char lock_path[PATH_MAX];
    int lock = -1;
    time_t begin_t = time(NULL);

    /*
     *  Behind the ones that work, for the processor and for the disk. If the
     *  kernel refuses it, the test is done all the same
     */
    setpriority(PRIO_PROCESS, 0, 10);
    syscall(SYS_ioprio_set, IOPRIO_WHO_PROCESS, 0, IOPRIO_PRIO_VALUE(IOPRIO_CLASS_IDLE, 0));

    const char *bad = bad_directory(directory, copy);
    if(!bad && build_path(lock_path, sizeof(lock_path), directory, TEST_LOCK, NULL)) {
        lock = open(lock_path, O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC, 0660);
    }
    if(bad) {
        test_is(&test, "not_done", "%s: %s", bad, directory);
    } else if(lock < 0) {
        test_is(&test, "not_done", "the directory of the tests cannot be written: %s: %s", directory, strerror(errno));
    } else if(flock(lock, LOCK_EX|LOCK_NB) < 0) {
        test_is(&test, "not_done", "another test works in '%s'", directory);
        close(lock);
        lock = -1;
    } else if(remove_tests(directory) < 0) {
        test_is(&test, "not_done", "what a test of before left cannot be removed: %s", first_error);
    }
    if(!test.result && copy) {
        test_copy(&test, copy, directory, free_percent);
    }
    if(!test.result) {
        test.result = "good";
    }
    if(lock >= 0) {
        first_error[0] = 0;
        if(remove_tests(directory) < 0) {
            fprintf(stderr, "%s: what this test restored stays in '%s': %s\n", NAME, directory, first_error);
        }
        close(lock);
    }

    const char *kind = copy? "store": "";
    if(test.jn_manifest) {      // NULL: the copy is not good, or nobody read it
        kind = kw_get_str(0, test.jn_manifest, "kind", kind, 0);
    }
    json_t *jn_result = json_pack("{s:s, s:s, s:s, s:s, s:I, s:I, s:I, s:I, s:I, s:I}",
        "result", test.result,
        "error", test.error,
        "copy", copy? copy: "",
        "kind", kind,
        "files", test.files,
        "bytes", test.bytes,
        "topics", test.topics,
        "keys", test.keys,
        "records", test.records,
        "seconds", (json_int_t)(time(NULL) - begin_t)
    );
    char *s = jn_result? json_dumps(jn_result, JSON_INDENT(4)): NULL;
    if(s) {
        printf("%s\n", s);
        GBMEM_FREE(s)
    }
    fprintf(stderr, "%s: %s%s%s\n", NAME, test.result, test.error[0]? ": ": "", test.error);
    JSON_DECREF(jn_result)
    JSON_DECREF(test.jn_manifest)
    GBMEM_FREE(test.bf)
    return strcmp(test.result, "bad") == 0? EXIT_ERROR: strcmp(test.result, "not_done") == 0? EXIT_NOT_DONE: 0;
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
    struct arguments arguments;

    /*
     *  Default values
     */
    memset(&arguments, 0, sizeof(arguments));
    arguments.free_percent = FREE_PERCENT;

    /*
     *  Parse arguments
     */
    argp_parse(&argp, argc, argv, 0, 0, &arguments);

    /*----------------------------------*
     *      Startup gobj system
     *----------------------------------*/
    sys_malloc_fn_t malloc_func;
    sys_free_fn_t free_func;

    gbmem_get_json_allocators(
        &malloc_func,
        &free_func
    );

    json_set_alloc_funcs(
        malloc_func,
        free_func
    );

#ifndef CONFIG_BUILD_TYPE_RELEASE
    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);
#endif

    uint64_t MEM_MAX_SYSTEM_MEMORY = free_ram_in_kb() * 1024LL;
    MEM_MAX_SYSTEM_MEMORY /= 100LL;
    MEM_MAX_SYSTEM_MEMORY *= 90LL;  // 90% of the free memory: the list of the directories of a store of many keys

    gbmem_setup(
        MEM_MAX_SYSTEM_MEMORY,  // max_block, largest memory block
        MEM_MAX_SYSTEM_MEMORY   // max_system_memory, maximum system memory
    );
    gobj_start_up(
        argc,
        argv,
        NULL, // jn_global_settings
        NULL, // persistent_attrs
        NULL, // global_command_parser
        NULL, // global_stats_parser
        NULL, // global_authz_checker
        NULL  // global_authentication_parser
    );

    yuno_catch_signals();

    /*--------------------------------*
     *      Log handlers
     *--------------------------------*/
    gobj_log_register_handler("stderr", 0, stderr_write, stderr_fwrite);
    gobj_log_add_handler("stderr", "stderr", LOG_OPT_UP_WARNING, 0);

    if(arguments.test) {
        test_logs = 0;
        int test_exit_code = run_test(arguments.args[0], arguments.test, arguments.free_percent);
        gobj_end();
        return test_exit_code;
    }

    /*
     *  First the whole copy, so a bad one writes nothing
     */
    int exit_code = EXIT_ERROR;
    json_t *jn_manifest = tranger2_restore_copy(0, arguments.args[0], NULL);
    if(jn_manifest) {
        say_copy(jn_manifest);
        if(!arguments.check) {
            JSON_DECREF(jn_manifest)
            jn_manifest = tranger2_restore_copy(0, arguments.args[0], arguments.args[1]);
        }
    }
    if(jn_manifest) {
        exit_code = 0;
        if(!arguments.check) {
            fprintf(stderr, "%s: restored in '%s'\n", NAME, arguments.args[1]);
        }
        char *s = json_dumps(jn_manifest, JSON_INDENT(4));
        if(s) {
            printf("%s\n", s);
            GBMEM_FREE(s)
        }
        JSON_DECREF(jn_manifest)
    } else {
        // Error already logged
        fprintf(stderr, "%s: %s\n", NAME, arguments.check?
            "the copy is not good": "NOT restored, there is no new directory");
    }

    gobj_end();

    return exit_code;
}

/***************************************************************************
 *      Signal handlers
 ***************************************************************************/
PRIVATE void quit_sighandler(int sig)
{
    exit(EXIT_ERROR);
}

PRIVATE void yuno_catch_signals(void)
{
    struct sigaction sigIntHandler;

    signal(SIGPIPE, SIG_IGN);

    memset(&sigIntHandler, 0, sizeof(sigIntHandler));
    sigIntHandler.sa_handler = quit_sighandler;
    sigemptyset(&sigIntHandler.sa_mask);
    sigIntHandler.sa_flags = SA_NODEFER|SA_RESTART;
    sigaction(SIGQUIT, &sigIntHandler, NULL);
    sigaction(SIGINT, &sigIntHandler, NULL);    // ctrl+c
    sigaction(SIGTERM, &sigIntHandler, NULL);
}
