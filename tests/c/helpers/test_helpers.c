/****************************************************************************
 *          test_helpers.c
 *
 *          Unit tests for split2() / split_free2() (string split helper).
 *          Includes a reentrancy regression: split2() must NOT clobber a
 *          caller's in-progress strtok() parse (the strtok -> strtok_r fix).
 *          And save_json_to_file(): a failure is never silent.
 *          And rmrdir() / rmrcontentdir() / mkrdir() with symbolic links,
 *          and with an entry that disappears during the walk, and with
 *          paths longer than PATH_MAX and deep trees.
 *          And open_file_to_write(): the mode of a new file, and of one that
 *          was there, which only loses permissions.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <signal.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <yunetas.h>

#define APP "test_helpers"

/***************************************************************************
 *      Data
 ***************************************************************************/
PRIVATE yev_loop_h yev_loop;
PRIVATE int global_result = 0;

/***************************************************************************
 *  Compare a split2() result against a NULL-terminated expected array,
 *  also checking the reported size. Frees the list with split_free2().
 ***************************************************************************/
PRIVATE void check_split(
    const char *str,
    const char *delim,
    const char **expected,   // NULL-terminated
    const char *name
)
{
    int expected_size = 0;
    while(expected[expected_size]) {
        expected_size++;
    }

    int list_size = 0;
    const char **list = split2(str, delim, &list_size);

    int ok = 1;
    if(list_size != expected_size) {
        ok = 0;
    } else {
        for(int i=0; i<expected_size; i++) {
            if(strcmp(list[i], expected[i]) != 0) {
                ok = 0;
                break;
            }
        }
    }

    if(ok) {
        printf("ok   %-40s size=%d\n", name, list_size);
    } else {
        printf("FAIL %-40s got size=%d\n", name, list_size);
        global_result += -1;
    }

    split_free2(list);
}

/***************************************************************************
 *  Basic splitting
 ***************************************************************************/
PRIVATE void test_split_basic(void)
{
    check_split("a,b,c", ",", (const char*[]){"a","b","c",NULL}, "basic comma split");
    check_split("abc", ",", (const char*[]){"abc",NULL}, "single token, no delim");
    check_split("a:b;c", ":;", (const char*[]){"a","b","c",NULL}, "multi-char delim set");
}

/***************************************************************************
 *  Empty strings are dropped (documented HACK in split2)
 ***************************************************************************/
PRIVATE void test_split_empties_excluded(void)
{
    check_split("a,,b", ",", (const char*[]){"a","b",NULL}, "drop empty between delims");
    check_split(",a,b,", ",", (const char*[]){"a","b",NULL}, "drop leading/trailing empty");
    check_split("", ",", (const char*[]){NULL}, "empty input -> empty list");
    check_split(",,,", ",", (const char*[]){NULL}, "all-delims -> empty list");
}

/***************************************************************************
 *  plist_size NULL must not crash
 ***************************************************************************/
PRIVATE void test_split_null_size_arg(void)
{
    const char **list = split2("a,b", ",", NULL);
    if(list && list[0] && strcmp(list[0],"a")==0 && list[1] && strcmp(list[1],"b")==0) {
        printf("ok   %-40s\n", "NULL list_size arg");
    } else {
        printf("FAIL %-40s\n", "NULL list_size arg");
        global_result += -1;
    }
    split_free2(list);
}

/***************************************************************************
 *  Reentrancy regression (the strtok -> strtok_r fix):
 *  a caller that is mid-strtok() must keep its parse intact across a
 *  split2() call. The OLD split2() used the global-state strtok()
 *  internally, so calling it between two strtok(NULL,...) steps clobbered
 *  the caller's parse pointer (left dangling into split2's freed scratch
 *  buffer). With strtok_r inside split2(), the caller's strtok() is untouched.
 *
 *  NOTE: this test uses the global strtok() ON PURPOSE to play the role of
 *  such a caller; it is not production code.
 ***************************************************************************/
PRIVATE void test_split_reentrancy(void)
{
    char outer[] = "x1,x2,x3";

    char *t1 = strtok(outer, ",");          // caller starts a GLOBAL strtok parse
    int n = 0;
    const char **inner = split2("a;b;c", ";", &n);  // ... and calls split2 mid-parse
    split_free2(inner);
    char *t2 = strtok(NULL, ",");           // must still yield "x2"
    char *t3 = strtok(NULL, ",");           // must still yield "x3"

    if(t1 && strcmp(t1,"x1")==0 &&
       t2 && strcmp(t2,"x2")==0 &&
       t3 && strcmp(t3,"x3")==0) {
        printf("ok   %-40s\n", "outer strtok survives split2");
    } else {
        printf("FAIL %-40s t1=%s t2=%s t3=%s\n", "outer strtok survives split2",
            t1?t1:"(null)", t2?t2:"(null)", t3?t3:"(null)");
        global_result += -1;
    }
}

/***************************************************************************
 *  A version has to compare as a version, and the arithmetic has to fit.
 *
 *  This was an `int` accumulating up to 1000^4, so a four-segment release
 *  with its revision -- "1.9.0.0-2" -- overflowed and came out NEGATIVE. The
 *  agent compares releases with this to decide which binary is the newest,
 *  and on a client node it read 1.9.0.0-2 as SMALLER than 1.7.1.0-2 and
 *  promoted the OLD one, re-appending it on every restart for eleven days.
 *  The store showed it plainly: 1.9.0.0 written at 13:46:25, 1.7.1.0 written
 *  back two seconds later.
 *
 *  The cases below are that node's real version chain.
 ***************************************************************************/
PRIVATE void test_version_cmp(void)
{
    /*
     *  Ordered pairs: the right one must compare NEWER than the left one.
     */
    struct { const char *older; const char *newer; const char *why; } pairs[] = {
        /*  The pair that cost eleven days on a client node  */
        {"1.7.1.0-2",   "1.9.0.0-2",    "four segments plus a revision"},
        /*  The rest of that same chain, in order  */
        {"1.5.3.0-2",   "1.5.4.0-2",    "chain"},
        {"1.5.4.0-2",   "1.6.5.0-2",    "chain"},
        {"1.6.8.0-2",   "1.7.0.0-2",    "chain"},
        {"1.7.0.0-2",   "1.7.1.0-2",    "chain"},
        {"1.8.0.0-2",   "1.8.1.0-2",    "chain"},
        {"1.8.1.0-2",   "1.9.0.0-2",    "chain"},
        /*  The revision orders within one release  */
        {"1.9.0.0-1",   "1.9.0.0-2",    "revision"},
        /*  Numbers, not strings: 10 comes after 9  */
        {"7.9.11",      "7.10.0",       "numeric, not lexicographic"},
        {"7.10.0-1",    "7.11.0-1",     "SDK chain"},
        /*  A segment over 999 -- ANY packing that weighs segments by 1000
            gets this backwards, whatever the width of the accumulator  */
        {"2.0.0",       "2.1000.0",     "segment above the packing base"},
        {"1.2000.0",    "2.0.0",        "a big minor is still a minor"},
        /*  Segments far past what an int64 packing could hold  */
        {"1.2.3.4.5.6.7.8",  "1.2.3.4.5.6.7.9",  "eight segments"},
        {0, 0, 0}
    };

    int failed = 0;
    for(int i = 0; pairs[i].older; i++) {
        if(!(version_cmp(pairs[i].newer, pairs[i].older) > 0)) {
            printf("FAIL %-40s %s should be NEWER than %s (%s)\n",
                "version_cmp ordering",
                pairs[i].newer, pairs[i].older, pairs[i].why
            );
            failed++;
        }
        /*  and the other way round, so it is a comparison and not a coin  */
        if(!(version_cmp(pairs[i].older, pairs[i].newer) < 0)) {
            printf("FAIL %-40s %s should be OLDER than %s (%s)\n",
                "version_cmp is symmetric",
                pairs[i].older, pairs[i].newer, pairs[i].why
            );
            failed++;
        }
    }

    /*
     *  Equal is equal, and a missing segment is a zero.
     */
    struct { const char *a; const char *b; const char *why; } equals[] = {
        {"1.9.0.0-2",   "1.9.0.0-2",    "identical"},
        {"7.11",        "7.11.0",       "missing segment counts as zero"},
        {"7.11.0",      "7.11.0.0.0",   "trailing zeros do not matter"},
        {"",            "",             "two empty versions"},
        {0, 0, 0}
    };
    for(int i = 0; equals[i].a; i++) {
        if(version_cmp(equals[i].a, equals[i].b) != 0) {
            printf("FAIL %-40s '%s' vs '%s' (%s)\n",
                "version_cmp equality", equals[i].a, equals[i].b, equals[i].why
            );
            failed++;
        }
    }

    /*
     *  An absent version is the oldest thing there is, and NULL must not
     *  crash: the agent reads these straight out of a treedb record.
     */
    if(!(version_cmp("1.0.0", "") > 0) || !(version_cmp("", "1.0.0") < 0)) {
        printf("FAIL %-40s\n", "version_cmp against an empty version");
        failed++;
    }
    if(!(version_cmp("1.0.0", 0) > 0) || !(version_cmp(0, "1.0.0") < 0) ||
            version_cmp(0, 0) != 0) {
        printf("FAIL %-40s\n", "version_cmp against NULL");
        failed++;
    }

    if(!failed) {
        printf("ok   %-40s\n", "version_cmp orders releases");
    } else {
        global_result += -1;
    }
}

/***************************************************************************
 *              Test
 *  HACK: return -1 to fail, 0 to ok
 ***************************************************************************/
/***************************************************************************
 *  save_json_to_file(): every failure leaves a trace. With create=FALSE a
 *  missing directory answered -1 and logged nothing.
 ***************************************************************************/
PRIVATE int s_errors = 0;

PRIVATE char s_last_error[4096];

PRIVATE int count_errors(void *h, int priority, const char *bf, size_t len)
{
    snprintf(s_last_error, sizeof(s_last_error), "%.*s", (int)len, bf);
    s_errors++;
    return 0;
}

/*
 *  __wrap_close(): the close() of the file `s_failing_close` (armed) fails
 *  with EIO, after closing it (as a close that loses delayed writes does)
 */
int __real_close(int fd);
int __wrap_close(int fd);
PRIVATE char s_failing_close[PATH_MAX] = "";

int __wrap_close(int fd)
{
    if(s_failing_close[0]) {
        char link[64], target[PATH_MAX];
        snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        ssize_t ln = readlink(link, target, sizeof(target) - 1);
        if(ln > 0) {
            target[ln] = 0;
            if(strcmp(target, s_failing_close) == 0) {
                s_failing_close[0] = 0;
                __real_close(fd);
                errno = EIO;
                return -1;
            }
        }
    }
    return __real_close(fd);
}

PRIVATE void test_save_json_to_file(void)
{
    char dir[PATH_MAX];
    build_path(dir, sizeof(dir), "/tmp", "test_helpers_no_such_dir", "sub", NULL);
    rmrdir("/tmp/test_helpers_no_such_dir");

    int errors_before = s_errors;
    int ret = save_json_to_file(
        0, dir, "x.json", 02770, 0660, 0,
        FALSE,  // do not create
        FALSE,
        json_pack("{s:i}", "a", 1)  // owned
    );
    if(ret == -1 && s_errors - errors_before == 1 && !is_directory(dir)) {
        printf("ok   %-40s\n", "save_json_to_file: missing dir is logged");
    } else {
        printf("FAIL %-40s ret=%d errors=%d\n", "save_json_to_file: missing dir is logged",
            ret, s_errors - errors_before);
        global_result += -1;
    }

    /*  ...and the ordinary save still works and logs nothing  */
    errors_before = s_errors;
    ret = save_json_to_file(
        0, dir, "x.json", 02770, 0660, 0,
        TRUE,   // create
        FALSE,
        json_pack("{s:i}", "a", 1)  // owned
    );
    json_t *back = load_json_from_file(0, dir, "x.json", 0);
    if(ret == 0 && s_errors == errors_before && json_integer_value(json_object_get(back, "a")) == 1) {
        printf("ok   %-40s\n", "save_json_to_file: create and read back");
    } else {
        printf("FAIL %-40s ret=%d\n", "save_json_to_file: create and read back", ret);
        global_result += -1;
    }
    JSON_DECREF(back)

    /*
     *  A close() that fails loses what was written: -1, and said. Up to
     *  7.25.4 its result was not looked at, and the save answered 0.
     */
    build_path(s_failing_close, sizeof(s_failing_close), dir, "x.json", NULL);
    errors_before = s_errors;
    ret = save_json_to_file(
        0, dir, "x.json", 02770, 0660, 0,
        TRUE,
        FALSE,
        json_pack("{s:i}", "a", 2)  // owned
    );
    if(ret == -1 && s_errors - errors_before == 1 &&
            strstr(s_last_error, "Cannot close json file")) {
        printf("ok   %-40s\n", "save_json_to_file: a failed close is -1");
    } else {
        printf("FAIL %-40s ret=%d errors=%d\n", "save_json_to_file: a failed close is -1",
            ret, s_errors - errors_before);
        global_result += -1;
    }
    s_failing_close[0] = 0;
    rmrdir("/tmp/test_helpers_no_such_dir");
}

/***************************************************************************
 *  rmrdir() / rmrcontentdir() never walk through a symbolic link.
 *
 *  Up to 7.25.4 both used stat(), which follows the link: a link to a
 *  directory was walked into and the TARGET's files were deleted (outside
 *  the tree being removed), and a dangling link made the walk fail.
 *  A link is removed as a link, never descended.
 ***************************************************************************/
#define RMR_BASE "/tmp/test_helpers_rmrdir"

PRIVATE void write_small_file(const char *path)
{
    FILE *f = fopen(path, "w");
    if(f) {
        fputs("keep me\n", f);
        fclose(f);
    }
}

PRIVATE int build_tree_with_links(const char *tree)
{
    char path[PATH_MAX];

    mkrdir(RMR_BASE "/outside", 02775);
    write_small_file(RMR_BASE "/outside/keep.txt");

    build_path(path, sizeof(path), tree, "sub", NULL);
    mkrdir(path, 02775);
    build_path(path, sizeof(path), tree, "sub", "file.txt", NULL);
    write_small_file(path);

    int ret = 0;
    build_path(path, sizeof(path), tree, "link_to_outside_dir", NULL);
    ret += symlink(RMR_BASE "/outside", path);
    build_path(path, sizeof(path), tree, "sub", "link_to_outside_file", NULL);
    ret += symlink(RMR_BASE "/outside/keep.txt", path);
    build_path(path, sizeof(path), tree, "dangling", NULL);
    ret += symlink(RMR_BASE "/no/such/target", path);
    return ret;
}

PRIVATE void check_outside_intact(const char *name)
{
    if(is_regular_file(RMR_BASE "/outside/keep.txt")) {
        printf("ok   %-40s\n", name);
    } else {
        printf("FAIL %-40s the file OUTSIDE the tree was deleted\n", name);
        global_result += -1;
    }
}

PRIVATE void test_rmrdir_symlinks(void)
{
    char tree[PATH_MAX];
    struct stat st;

    /*
     *  rmrdir() of a tree holding links
     */
    rmrdir(RMR_BASE);
    build_path(tree, sizeof(tree), RMR_BASE, "store", NULL);
    if(build_tree_with_links(tree) != 0) {
        printf("FAIL %-40s cannot build the tree\n", "rmrdir: tree with links");
        global_result += -1;
        return;
    }
    int errors_before = s_errors;
    int ret = rmrdir(tree);
    if(ret == 0 && lstat(tree, &st) != 0 && s_errors == errors_before) {
        printf("ok   %-40s\n", "rmrdir: tree with links removed");
    } else {
        printf("FAIL %-40s ret=%d errors=%d\n", "rmrdir: tree with links removed",
            ret, s_errors - errors_before);
        global_result += -1;
    }
    check_outside_intact("rmrdir: link target untouched");

    /*
     *  rmrdir() of a path that IS a link to a directory: the link goes
     */
    char link_path[PATH_MAX];
    build_path(link_path, sizeof(link_path), RMR_BASE, "link_itself", NULL);
    if(symlink(RMR_BASE "/outside", link_path) == 0) {
        ret = rmrdir(link_path);
        if(ret == 0 && lstat(link_path, &st) != 0 && is_directory(RMR_BASE "/outside")) {
            printf("ok   %-40s\n", "rmrdir: a link path removes the link");
        } else {
            printf("FAIL %-40s ret=%d\n", "rmrdir: a link path removes the link", ret);
            global_result += -1;
        }
        check_outside_intact("rmrdir: link path target untouched");
    }

    /*
     *  rmrcontentdir() of a tree holding links
     */
    build_tree_with_links(tree);
    errors_before = s_errors;
    ret = rmrcontentdir(tree);
    if(ret == 0 && is_directory(tree) && s_errors == errors_before) {
        char path[PATH_MAX];
        build_path(path, sizeof(path), tree, "dangling", NULL);
        if(lstat(path, &st) != 0) {
            printf("ok   %-40s\n", "rmrcontentdir: content with links removed");
        } else {
            printf("FAIL %-40s dangling link left\n", "rmrcontentdir: content with links removed");
            global_result += -1;
        }
    } else {
        printf("FAIL %-40s ret=%d errors=%d\n", "rmrcontentdir: content with links removed",
            ret, s_errors - errors_before);
        global_result += -1;
    }
    check_outside_intact("rmrcontentdir: link target untouched");

    rmrdir(RMR_BASE);
}

/***************************************************************************
 *  An entry that disappears during the walk (another process removed it
 *  between readdir() and lstat()) is already gone: that is what the walk
 *  wants, so the walk goes on, and nothing fails without a log.
 *  Up to 7.25.4 the stat() of the walk returned -1 on ENOENT with no
 *  log, and every level above answered -1 as "Error already logged".
 *
 *  This test binary is linked with -Wl,--wrap=lstat (see CMakeLists.txt):
 *  the lstat() of s_vanish_path removes that path first, once.
 ***************************************************************************/
PRIVATE char s_vanish_path[PATH_MAX] = "";

int __real_lstat(const char *path, struct stat *st);
int __wrap_lstat(const char *path, struct stat *st);

int __wrap_lstat(const char *path, struct stat *st)
{
    if(*s_vanish_path && strcmp(path, s_vanish_path) == 0) {
        s_vanish_path[0] = 0;
        char cmd[PATH_MAX + 16];
        snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
        if(system(cmd) != 0) {
            printf("FAIL cannot remove %s\n", path);
            global_result += -1;
        }
    }
    return __real_lstat(path, st);
}

PRIVATE void make_vanish_tree(const char *tree)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), tree, "sub", NULL);
    mkrdir(path, 02775);
    build_path(path, sizeof(path), tree, "sub", "file.txt", NULL);
    write_small_file(path);
    build_path(path, sizeof(path), tree, "file1.txt", NULL);
    write_small_file(path);
    build_path(path, sizeof(path), tree, "file2.txt", NULL);
    write_small_file(path);
}

PRIVATE void check_vanish(const char *name, int ret, int errors, BOOL gone_ok)
{
    if(ret == 0 && errors == 0 && gone_ok) {
        printf("ok   %-40s\n", name);
    } else {
        printf("FAIL %-40s ret=%d errors=%d\n", name, ret, errors);
        global_result += -1;
    }
}

PRIVATE void test_rmrdir_entry_vanishes(void)
{
    char tree[PATH_MAX];
    struct stat st;
    const char *vanishing[] = {"file1.txt", "sub", 0};

    rmrdir(RMR_BASE);
    build_path(tree, sizeof(tree), RMR_BASE, "vanish", NULL);

    for(int i=0; vanishing[i]; i++) {
        char name[128];

        make_vanish_tree(tree);
        build_path(s_vanish_path, sizeof(s_vanish_path), tree, vanishing[i], NULL);
        int errors_before = s_errors;
        int ret = rmrdir(tree);
        snprintf(name, sizeof(name), "rmrdir: %s disappears in the walk", vanishing[i]);
        check_vanish(name, ret, s_errors - errors_before, lstat(tree, &st) != 0);

        make_vanish_tree(tree);
        build_path(s_vanish_path, sizeof(s_vanish_path), tree, vanishing[i], NULL);
        errors_before = s_errors;
        ret = rmrcontentdir(tree);
        snprintf(name, sizeof(name), "rmrcontentdir: %s disappears", vanishing[i]);
        char path[PATH_MAX];
        build_path(path, sizeof(path), tree, "file2.txt", NULL);
        check_vanish(name, ret, s_errors - errors_before,
            is_directory(tree) && lstat(path, &st) != 0);
        rmrdir(tree);
    }
    s_vanish_path[0] = 0;

    rmrdir(RMR_BASE);
}

/***************************************************************************
 *  mkrdir() over a path that exists and is not a directory must fail,
 *  and say so. Up to 7.25.4 the check was `stat() != 0 && !S_ISDIR()`,
 *  which is never true, so it answered 0 with no directory there.
 ***************************************************************************/
PRIVATE void test_mkrdir_not_a_directory(void)
{
    rmrdir(RMR_BASE);
    mkrdir(RMR_BASE, 02775);
    write_small_file(RMR_BASE "/a_file");

    int errors_before = s_errors;
    int ret = mkrdir(RMR_BASE "/a_file", 02775);
    if(ret == -1 && s_errors - errors_before == 1) {
        printf("ok   %-40s\n", "mkrdir: a file in place of the dir");
    } else {
        printf("FAIL %-40s ret=%d errors=%d\n", "mkrdir: a file in place of the dir",
            ret, s_errors - errors_before);
        global_result += -1;
    }

    /*  the log names the real cause: ENOTDIR, not a stale errno  */
    char enotdir[64];
    snprintf(enotdir, sizeof(enotdir), "\"errno\": %d,", ENOTDIR);
    if(strstr(s_last_error, enotdir)) {
        printf("ok   %-40s\n", "mkrdir: the log says ENOTDIR");
    } else {
        printf("FAIL %-40s %s\n", "mkrdir: the log says ENOTDIR", s_last_error);
        global_result += -1;
    }

    /*  ...also for a file in the MIDDLE of the path  */
    errno = ENOENT;
    errors_before = s_errors;
    ret = mkrdir(RMR_BASE "/a_file/sub", 02775);
    if(ret == -1 && s_errors - errors_before == 1 && strstr(s_last_error, enotdir)) {
        printf("ok   %-40s\n", "mkrdir: a file in the middle, ENOTDIR");
    } else {
        printf("FAIL %-40s ret=%d errors=%d %s\n", "mkrdir: a file in the middle, ENOTDIR",
            ret, s_errors - errors_before, s_last_error);
        global_result += -1;
    }

    /*  a dangling link where the directory goes: -1 and logged, never 0  */
    if(symlink(RMR_BASE "/no/such/target", RMR_BASE "/dangling") != 0) {
        printf("FAIL %-40s cannot create the link\n", "mkrdir: a dangling link");
        global_result += -1;
    }
    errors_before = s_errors;
    ret = mkrdir(RMR_BASE "/dangling", 02775);
    if(ret == -1 && s_errors - errors_before == 1) {
        printf("ok   %-40s\n", "mkrdir: a dangling link is an error");
    } else {
        printf("FAIL %-40s ret=%d errors=%d\n", "mkrdir: a dangling link is an error",
            ret, s_errors - errors_before);
        global_result += -1;
    }

    /*  a link to a directory is a directory for mkdir -p  */
    if(symlink(RMR_BASE, RMR_BASE "/link_to_base") != 0) {
        printf("FAIL %-40s cannot create the link\n", "mkrdir: through a link to a dir");
        global_result += -1;
    }
    errors_before = s_errors;
    ret = mkrdir(RMR_BASE "/link_to_base/sub", 02775);
    if(ret == 0 && is_directory(RMR_BASE "/sub") && s_errors == errors_before) {
        printf("ok   %-40s\n", "mkrdir: through a link to a dir");
    } else {
        printf("FAIL %-40s ret=%d\n", "mkrdir: through a link to a dir", ret);
        global_result += -1;
    }
    rmrdir(RMR_BASE);
}

/***************************************************************************
 *  A tree whose paths are longer than PATH_MAX, and a deep tree.
 *
 *  Up to now build_path() dropped the name of an entry that did not fit,
 *  and the walk went into the same directory again, forever: a crash
 *  (stack overflow) on a tree deeper than PATH_MAX. Now it is refused
 *  with a log. And mkrdir() of a path longer than PATH_MAX cut it
 *  without a word and answered 0: now it is refused with a log.
 ***************************************************************************/
#define DEEP_BASE "/tmp/test_helpers_deep"

/*
 *  Build `levels` directories of names of `name_len` chars, with fds
 *  (a path of the whole tree does not fit in PATH_MAX)
 */
PRIVATE void make_deep_tree(const char *root, int levels, int name_len)
{
    mkdir(root, 0775);
    int fd = open(root, O_RDONLY|O_DIRECTORY);
    char name[NAME_MAX];
    memset(name, 'd', (size_t)name_len);
    name[name_len] = 0;
    for(int i=0; i<levels && fd >= 0; i++) {
        mkdirat(fd, name, 0775);
        int fd2 = openat(fd, name, O_RDONLY|O_DIRECTORY);
        close(fd);
        fd = fd2;
    }
    if(fd >= 0) {
        int f = openat(fd, "leaf.txt", O_CREAT|O_WRONLY, 0664);
        if(f >= 0) {
            close(f);
        }
        close(fd);
    }
}

/*
 *  Remove what rmrdir() refused, with fds (the test's own cleanup)
 */
PRIVATE void remove_at(int parent_fd, const char *name, int depth)
{
    if(depth > 200) {
        return;
    }
    int fd = openat(parent_fd, name, O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    if(fd < 0) {
        unlinkat(parent_fd, name, 0);
        return;
    }
    DIR *dir = fdopendir(fd);
    if(!dir) {
        close(fd);
        return;
    }
    struct dirent *de;
    while((de = readdir(dir)) != NULL) {
        if(strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        remove_at(dirfd(dir), de->d_name, depth + 1);
    }
    closedir(dir);
    unlinkat(parent_fd, name, AT_REMOVEDIR);
}

PRIVATE void check_ok(BOOL ok, const char *name)
{
    if(ok) {
        printf("ok   %-40s\n", name);
    } else {
        printf("FAIL %-40s\n", name);
        global_result += -1;
    }
}

PRIVATE void test_rmrdir_deep_tree(void)
{
    remove_at(AT_FDCWD, DEEP_BASE, 0);

    /*
     *  50 levels of 100 chars: 5 000 chars, more than PATH_MAX
     */
    make_deep_tree(DEEP_BASE, 50, 100);
    int errors_before = s_errors;
    int ret = rmrdir(DEEP_BASE);
    check_ok(ret == -1 && s_errors > errors_before && is_directory(DEEP_BASE),
        "rmrdir: path > PATH_MAX refused, logged");
    check_ok(strstr(s_last_error, "Path too long") != NULL,
        "rmrdir: the log says the path is too long");

    errors_before = s_errors;
    ret = rmrcontentdir(DEEP_BASE);
    check_ok(ret == -1 && s_errors > errors_before && is_directory(DEEP_BASE),
        "rmrcontentdir: path > PATH_MAX refused");
    remove_at(AT_FDCWD, DEEP_BASE, 0);

    /*
     *  300 levels of 2 chars (900 chars): walked and removed whole
     */
    make_deep_tree(DEEP_BASE, 300, 2);
    errors_before = s_errors;
    ret = rmrdir(DEEP_BASE);
    struct stat st;
    check_ok(ret == 0 && s_errors == errors_before && lstat(DEEP_BASE, &st) != 0,
        "rmrdir: a tree of 300 levels removed");

    make_deep_tree(DEEP_BASE, 300, 2);
    errors_before = s_errors;
    ret = rmrcontentdir(DEEP_BASE);
    check_ok(ret == 0 && s_errors == errors_before && is_directory(DEEP_BASE) &&
        rmdir(DEEP_BASE) == 0,
        "rmrcontentdir: 300 levels, the root stays");
    remove_at(AT_FDCWD, DEEP_BASE, 0);

    /*
     *  1 100 levels of 1 char (2 200 chars, it fits): deeper than the walk
     *  goes (1 024), refused with a log, no crash
     */
    make_deep_tree(DEEP_BASE, 1100, 1);
    errors_before = s_errors;
    ret = rmrdir(DEEP_BASE);
    check_ok(ret == -1 && s_errors > errors_before && is_directory(DEEP_BASE),
        "rmrdir: a tree of 1100 levels refused, logged");
    printf("     (%s)\n", strstr(s_last_error, "Tree too deep")? "tree too deep":
        "stopped before: no more open files");
    if(system("rm -rf " DEEP_BASE) != 0) {
        printf("FAIL cannot remove %s\n", DEEP_BASE);
        global_result += -1;
    }

    /*
     *  mkrdir() of a path of 5 000 chars
     */
    char p[6000];
    int n = snprintf(p, sizeof(p), "%s/m", DEEP_BASE);
    while(n < 5000) {
        n += snprintf(p + n, sizeof(p) - (size_t)n, "/%s",
            "dddddddddddddddddddddddddddddddddddddddddddddddddd");
    }
    errors_before = s_errors;
    ret = mkrdir(p, 02775);
    check_ok(ret == -1 && s_errors - errors_before == 1 && !is_directory(DEEP_BASE),
        "mkrdir: path > PATH_MAX refused, logged");
    remove_at(AT_FDCWD, DEEP_BASE, 0);
}

/***************************************************************************
 *  open_file_to_write(): a new file has the mode given. One that was there
 *  is written from its start and only loses permissions: a private file of
 *  its user is not opened to the others, and what is no regular file (a
 *  fifo here, /dev/null for root) keeps its mode
 ***************************************************************************/
PRIVATE void test_open_file_to_write(void)
{
    static const struct {
        const char *name;
        mode_t before;      // 0: the file is not there
        int given;
        mode_t after;
    } cases[] = {
        {"open_file_to_write: a new file",                  0,      0644,   0644},
        {"open_file_to_write: a file that all can write",   0666,   0644,   0644},
        {"open_file_to_write: a private file",              0600,   0664,   0600},
        {"open_file_to_write: bits of both sides",          0646,   0660,   0640},
    };
    char path[PATH_MAX];
    struct stat st;

    snprintf(path, sizeof(path), "/tmp/test_helpers_open_%d", (int)getpid());
    for(size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        unlink(path);
        if(cases[i].before) {
            write_small_file(path);
            chmod(path, cases[i].before);
        }
        FILE *file = open_file_to_write(path, cases[i].given);
        if(file) {
            fputs("x", file);
            fclose(file);
        }
        check_ok(
            file && stat(path, &st) == 0 && st.st_size == 1 && (st.st_mode & 07777) == cases[i].after,
            cases[i].name
        );
    }
    unlink(path);

    check_ok(mkfifo(path, 0600) == 0 && chmod(path, 0666) == 0, "open_file_to_write: make a fifo");
    FILE *file = open_file_to_write(path, 0600);
    if(file) {
        fclose(file);
    }
    check_ok(
        file && stat(path, &st) == 0 && (st.st_mode & 07777) == 0666,
        "open_file_to_write: what is no regular file keeps its mode"
    );
    unlink(path);
}

/***************************************************************************
 *  find_files_with_suffix_array() lists regular files only: never a
 *  symbolic link, never a directory. Up to 7.25.4 the DT_UNKNOWN path
 *  (filesystems that give no d_type) used stat() and listed a link to a
 *  file, while the d_type path did not. On this test's filesystem the
 *  d_type path runs; the test guards the contract both paths now share.
 ***************************************************************************/
PRIVATE void test_find_files_with_suffix(void)
{
    rmrdir(RMR_BASE);
    mkrdir(RMR_BASE "/dir.md2", 02775);
    write_small_file(RMR_BASE "/a.md2");
    write_small_file(RMR_BASE "/b.json");
    int ret = symlink(RMR_BASE "/a.md2", RMR_BASE "/link.md2");
    ret += symlink(RMR_BASE "/none", RMR_BASE "/dangling.md2");

    dir_array_t da;
    find_files_with_suffix_array(0, RMR_BASE, ".md2", &da);
    if(ret == 0 && da.count == 1 && strcmp(da.items[0], "a.md2") == 0) {
        printf("ok   %-40s\n", "find_files_with_suffix: regular only");
    } else {
        printf("FAIL %-40s count=%d\n", "find_files_with_suffix: regular only", (int)da.count);
        global_result += -1;
    }
    dir_array_free(&da);
    rmrdir(RMR_BASE);
}

/***************************************************************************
 *  gbuffer_base64_to_binary() decodes base64_len chars, not up to a '\0'.
 *  Up to 7.25.4 the length was ignored: a slice of a longer text (the
 *  value of content64='...' inside a command line) failed on the quote.
 ***************************************************************************/
PRIVATE void test_base64_slice(void)
{
    const char *text = "content64='QUJD' id=x";
    const char *slice = text + strlen("content64='");
    gbuffer_t *gbuf = gbuffer_base64_to_binary(slice, 4);
    if(gbuf && gbuffer_leftbytes(gbuf) == 3 &&
            memcmp(gbuffer_cur_rd_pointer(gbuf), "ABC", 3) == 0) {
        printf("ok   %-40s\n", "base64: a slice of a text is decoded");
    } else {
        printf("FAIL %-40s\n", "base64: a slice of a text is decoded");
        global_result += -1;
    }
    GBUFFER_DECREF(gbuf)

    gbuf = gbuffer_base64_to_binary("QUI=", 4);
    if(gbuf && gbuffer_leftbytes(gbuf) == 2 &&
            memcmp(gbuffer_cur_rd_pointer(gbuf), "AB", 2) == 0) {
        printf("ok   %-40s\n", "base64: padding at the end of the slice");
    } else {
        printf("FAIL %-40s\n", "base64: padding at the end of the slice");
        global_result += -1;
    }
    GBUFFER_DECREF(gbuf)
}

/***************************************************************************
 *  What the base64 decoder takes and what it refuses, text by text: it
 *  reads the value of a char in a table (up to 7.33.0 it searched the
 *  alphabet for each one), and must answer as it did.
 ***************************************************************************/
PRIVATE void test_base64_vectors(void)
{
    static const struct {
        const char *name;
        const char *b64;
        size_t b64_len;
        const char *bin;    // NULL: refused
        size_t bin_len;
    } vectors[] = {
        {"empty",                       "", 0,                      "", 0},
        {"every char of the alphabet",
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", 64,
            "\x00\x10\x83\x10\x51\x87\x20\x92\x8b\x30\xd3\x8f\x41\x14\x93\x51"
            "\x55\x97\x61\x96\x9b\x71\xd7\x9f\x82\x18\xa3\x92\x59\xa7\xa2\x9a"
            "\xab\xb2\xdb\xaf\xc3\x1c\xb3\xd3\x5d\xb7\xe3\x9e\xbb\xf3\xdf\xbf", 48},
        {"one pad",                     "QUI=", 4,                  "AB", 2},
        {"two pads",                    "QQ==", 4,                  "A", 1},
        {"whitespace anywhere",         " Q\tU\nJ\rD\v\f ", 11,     "ABC", 3},
        {"whitespace between the pads", "QQ= \n=\t ", 8,            "A", 1},
        {"a NUL ends the text",         "QUJD\0QUJD", 9,            "ABC", 3},
        {"a NUL ends it: not a quantum","QUJ\0D", 5,                NULL, 0},
        {"a quote",                     "QUJD'", 5,                 NULL, 0},
        {"url-safe '-'",                "QUJ-", 4,                  NULL, 0},
        {"url-safe '_'",                "QUJ_", 4,                  NULL, 0},
        {"a byte over 127",             "QUJ\xc3", 4,               NULL, 0},
        {"a non-breaking space (0xa0)", "QUJD\xa0", 5,              NULL, 0},
        {"a control char (0x1f)",       "QUJD\x1f", 5,              NULL, 0},
        {"one char",                    "Q", 1,                     NULL, 0},
        {"two chars, no pads",          "QQ", 2,                    NULL, 0},
        {"three chars, no pad",         "QUI", 3,                   NULL, 0},
        {"a pad in the first place",    "=QUJ", 4,                  NULL, 0},
        {"a pad in the second place",   "Q===", 4,                  NULL, 0},
        {"one pad where two are due",   "QQ=", 3,                   NULL, 0},
        {"text after the pad",          "QUI=Q", 5,                 NULL, 0},
        {"bits left after one pad",     "QUJ=", 4,                  NULL, 0},
        {"bits left after two pads",    "QR==", 4,                  NULL, 0},
    };

    /*  Each refusal is a WARNING, and there are thousands below: not on the output  */
    gobj_log_del_handler("stdout");

    for(size_t i=0; i<ARRAY_SIZE(vectors); i++) {
        char name[80];
        snprintf(name, sizeof(name), "base64: %s", vectors[i].name);
        gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(
            0, vectors[i].b64, vectors[i].b64_len
        );
        BOOL ok;
        if(vectors[i].bin) {
            ok = gbuf && gbuffer_leftbytes(gbuf) == vectors[i].bin_len &&
                memcmp(gbuffer_cur_rd_pointer(gbuf), vectors[i].bin, vectors[i].bin_len) == 0;
        } else {
            ok = gbuf? FALSE : TRUE;
        }
        if(ok) {
            printf("ok   %-40s\n", name);
        } else {
            printf("FAIL %-40s\n", name);
            global_result += -1;
        }
        GBUFFER_DECREF(gbuf)
    }

    /*
     *  Every text of 4 chars made of 6 of the alphabet and 10 others (16^4):
     *  decoded only when its chars are of the alphabet and its pads are in
     *  their place, and then to the bytes that encode back to it. Of the
     *  6, only '+' and '/' leave bits after the last byte of a padded text.
     */
    static const char chars[16] = {
        'A', 'Q', 'g', 'w', '+', '/', '=', ' ', '\n', '-', '_', '\0', '\x7f', '\x80', '\xff', '@'
    };
    int wrong = 0;
    for(int n=0; n<16*16*16*16; n++) {
        char text[4] = {chars[n & 15], chars[(n>>4) & 15], chars[(n>>8) & 15], chars[(n>>12) & 15]};
        /*  what the text must decode to, said without the decoder  */
        char clean[4];
        int n_clean = 0;
        int n_pad = 0;
        BOOL valid = TRUE;
        BOOL ended = FALSE;
        for(int k=0; k<4 && valid && !ended; k++) {
            char c = text[k];
            if(c == '\0') {
                ended = TRUE;
            } else if(c == ' ' || c == '\n') {
                continue;
            } else if(c == '=') {
                n_pad++;
            } else if(c == 'A' || c == 'Q' || c == 'g' || c == 'w' || c == '+' || c == '/') {
                if(n_pad) {
                    valid = FALSE;
                }
                clean[n_clean++] = c;
            } else {
                valid = FALSE;
            }
        }
        size_t bin_len = 0;
        if(valid) {
            if(n_clean == 0 && n_pad == 0) {
                bin_len = 0;
            } else if(n_clean == 4 && n_pad == 0) {
                bin_len = 3;
            } else if(n_clean == 3 && n_pad == 1) {
                bin_len = 2;
            } else if(n_clean == 2 && n_pad == 2) {
                bin_len = 1;
            } else {
                valid = FALSE;
            }
        }
        gbuffer_t *gbuf = gbuffer_base64_to_binary_from_peer(0, text, 4);
        if(gbuf && valid && gbuffer_leftbytes(gbuf) == bin_len) {
            /*  the bytes encode back to the clean text, or their last bits were not zero  */
            gbuffer_t *gbuf_b64 = gbuffer_binary_to_base64(gbuffer_cur_rd_pointer(gbuf), bin_len);
            if(!gbuf_b64 || gbuffer_leftbytes(gbuf_b64) != (bin_len? 4:0) ||
                    memcmp(gbuffer_cur_rd_pointer(gbuf_b64), clean, n_clean) != 0) {
                wrong++;
            }
            GBUFFER_DECREF(gbuf_b64)
        } else if(gbuf) {
            wrong++;
        } else if(valid) {
            /*  well formed and refused: only for bits left after the last byte  */
            char last = n_pad? clean[n_clean - 1] : 'A';
            if(last != '+' && last != '/') {
                wrong++;
            }
        }
        GBUFFER_DECREF(gbuf)
    }
    if(wrong == 0) {
        printf("ok   %-40s\n", "base64: the 65536 texts of 4 chars");
    } else {
        printf("FAIL %-40s wrong=%d\n", "base64: the 65536 texts of 4 chars", wrong);
        global_result += -1;
    }

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
}

/***************************************************************************
 *  get_os_info(): every key there, a string; uname always answers on
 *  Linux, so kernel and machine are never empty; this machine has an
 *  os-release, so its pretty_name is not empty either.
 ***************************************************************************/
PRIVATE void test_get_os_info(void)
{
    int failed = 0;
    json_t *jn_os = get_os_info();
    const char *keys[] = {"id", "name", "version_id", "pretty_name", "kernel", "machine", 0};
    for(int i=0; keys[i]; i++) {
        if(!json_is_string(json_object_get(jn_os, keys[i]))) {
            printf("FAIL %-40s %s\n", "get_os_info has every key", keys[i]);
            failed++;
        }
    }
    const char *nonempty[] = {"kernel", "machine", "pretty_name", 0};
    for(int i=0; nonempty[i]; i++) {
        const char *v = json_string_value(json_object_get(jn_os, nonempty[i]));
        if(!v || !*v) {
            printf("FAIL %-40s %s\n", "get_os_info says", nonempty[i]);
            failed++;
        }
    }
    const char *pretty = json_string_value(json_object_get(jn_os, "pretty_name"));
    if(pretty && (strchr(pretty, '"') || strchr(pretty, '\''))) {
        printf("FAIL %-40s %s\n", "get_os_info strips the quotes", pretty);
        failed++;
    }
    JSON_DECREF(jn_os)

    if(!failed) {
        printf("ok   %-40s\n", "get_os_info");
    } else {
        global_result += -1;
    }
}

PRIVATE int do_test(void)
{
    test_save_json_to_file();
    test_open_file_to_write();
    test_rmrdir_symlinks();
    test_rmrdir_entry_vanishes();
    test_mkrdir_not_a_directory();
    test_rmrdir_deep_tree();
    test_find_files_with_suffix();
    test_base64_slice();
    test_base64_vectors();
    test_split_basic();
    test_split_empties_excluded();
    test_split_null_size_arg();
    test_split_reentrancy();
    test_version_cmp();
    test_get_os_info();

    return global_result;
}

/***************************************************************************
 *                      Main
 ***************************************************************************/
int main(int argc, char *argv[])
{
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

    unsigned long memory_check_list[] = {0}; // WARNING: list ended with 0
    set_memory_check_list(memory_check_list);

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);

    gobj_start_up(
        argc,
        argv,
        NULL,   // jn_global_settings
        NULL,   // persistent_attrs
        NULL,   // global_command_parser
        NULL,   // global_stats_parser
        NULL,   // global_authz_checker
        NULL    // global_authentication_parser
    );

    /*--------------------------------*
     *      Log handlers
     *--------------------------------*/
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("count_errors", 0, count_errors, 0);
    gobj_log_add_handler("count_errors", "count_errors", LOG_OPT_UP_ERROR, 0);

    /*--------------------------------*
     *  Create the event loop
     *--------------------------------*/
    yev_loop_create(
        0,
        2024,
        10,
        NULL,
        &yev_loop
    );

    /*--------------------------------*
     *      Test
     *--------------------------------*/
    int result = do_test();

    /*--------------------------------*
     *  Stop the event loop
     *--------------------------------*/
    yev_loop_stop(yev_loop);
    yev_loop_destroy(yev_loop);

    gobj_end();

    if(get_cur_system_memory()!=0) {
        printf("%sERROR --> %s%s\n", On_Red BWhite, "system memory not free", Color_Off);
        print_track_mem();
        result += -1;
    }
    if(result<0) {
        printf("<-- %sTEST FAILED%s: %s\n", On_Red BWhite, Color_Off, APP);
    } else {
        printf("\n%s: PASS\n", APP);
    }
    return test_exit_code(result);
}
