/****************************************************************************
 *          test_replica_promotion.c
 *
 *          Replicas that take the place of their stores: tr2_look_at_promotion(),
 *          tr2_promote_replicas(), tr2_go_on_with_promotion(),
 *          tr2_promoted_replica() and tr2_delete_replica(). What comes before
 *          it, the end of what a replica has, is in test_store_replica.
 *
 *          The replicas are made by hand: they have the files of one, and not its
 *          content.
 *
 *          1. What does not let a replica be promoted, one cause in each case. With
 *             one of them the other replicas are not promoted either.
 *          2. A promotion of three, and what is left of them.
 *          3. A crash before each call that changes the disk: the state of that
 *             moment is copied, and later each one goes on as at a start. All the
 *             replicas are in their place, or none.
 *          4. Each one of those calls fails, one time and for ever. A rename that fails
 *             when another one cannot go back, and a mark that cannot be made: it goes
 *             on later.
 *          5. A list of renames that is damaged, and a replica that is deleted.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <dirent.h>
#include <limits.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <gobj.h>
#include <kwid.h>
#include <helpers.h>
#include <testing.h>
#include <timeranger2.h>
#include <tr2_ship.h>
#include <tr2_replica.h>

#define APP             "test_replica_promotion"
#define NOT_PROMOTED    "The replicas are not promoted: nothing changed"
#define PROMOTED        "A replica has the place of its store now"
#define CANNOT_GO_ON    "A promotion that a stop cut cannot go on"
#define CANNOT_GO_BACK  "A replica cannot go back to its place: its promotion goes on by itself"
#define SOMEBODY_TOOK   "The files of a replica are not in its place, nor where it goes: somebody took them"
#define NOT_IN_PLACE    "A promoted store is not in its place: its promotion does not go on"
#define NOT_TAKEN_OUT   "Cannot take out what is left of a promoted replica: it keeps its disk"
#define THEY_STAY       "The directory of a promoted replica has more than its marks: it stays, and it can be the store"
#define NO_MARK         "The mark of a promoted replica cannot be made: it is tried again"
#define NOT_DELETED     "Cannot delete a replica"
#define CUT_IN_THE_MIDDLE "it is cut in the middle, and it goes on by itself: "
#define N_REPLICAS      3
#define MAX_CALLS       200

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE char path_test[PATH_MAX];
PRIVATE char path_kept[PATH_MAX];       // the directory of the replicas
PRIVATE char path_node[PATH_MAX];
PRIVATE const char *names[N_REPLICAS] = {"one", "two", "three"};
PRIVATE const char *places[N_REPLICAS] = {"new/a/one", "place/two", "new/deep/3"};

/*
 *  The calls that change the disk
 */
PRIVATE BOOL count_calls = FALSE;
PRIVATE int calls = 0;
PRIVATE BOOL copy_each_one = FALSE;     // to `crash/<n>`, before the call
PRIVATE int fail_from = 0;              // 1: the first one. 0: none
PRIVATE int fail_to = 0;
PRIVATE BOOL can_unlink = FALSE;        // it does not fail
PRIVATE const char *no_rename = NULL;   // the end of a path: nothing is renamed to it
PRIVATE const char *no_rename_from = NULL;  // nor from this one
PRIVATE const char *no_look = NULL;     // nobody can see what is there
PRIVATE const char *no_unlink = NULL;   // nobody can remove it
PRIVATE BOOL no_readdir = FALSE;        // a directory that opens, and cannot be read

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
        printf("%sERROR%s --> %s: %ld, expected %ld\n", On_Red BWhite, Color_Off, what, found, expected);
        return -1;
    }
    return 0;
}

PRIVATE int in_root(const char *command)
{
    char cmd[PATH_MAX + 1024];
    snprintf(cmd, sizeof(cmd), "cd '%s' && { %s; }", path_test, command);
    fflush(stdout);
    int status = system(cmd);
    return WIFEXITED(status)? WEXITSTATUS(status): -1;
}

/***************************************************************************
 *  Before a call that changes the disk. Return FALSE: it fails
 ***************************************************************************/
PRIVATE BOOL can_call(BOOL is_unlink)
{
    if(!count_calls) {
        return TRUE;
    }
    count_calls = FALSE;
    calls++;
    if(copy_each_one) {
        char command[200];
        snprintf(command, sizeof(command), "mkdir crash/%d && cp -a kept new place crash/%d", calls, calls);
        if(in_root(command) != 0) {
            fail("a copy", command);
        }
    }
    count_calls = TRUE;
    if(fail_from > 0 && calls >= fail_from && calls <= fail_to && !(is_unlink && can_unlink)) {
        errno = EIO;
        return FALSE;
    }
    return TRUE;
}

PRIVATE BOOL ends_with(const char *path, const char *end)
{
    size_t len = end? strlen(end): 0;
    return (len > 0 && strlen(path) > len && strcmp(path + strlen(path) - len, end) == 0)? TRUE: FALSE;
}

int __real_lstat(const char *path, struct stat *st);
int __wrap_lstat(const char *path, struct stat *st);
int __wrap_lstat(const char *path, struct stat *st)
{
    if(ends_with(path, no_look)) {
        errno = EACCES;
        return -1;
    }
    return __real_lstat(path, st);
}

int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to)
{
    if(ends_with(to, no_rename) || ends_with(from, no_rename_from)) {
        errno = ENOSPC;
        return -1;
    }
    return can_call(FALSE)? __real_rename(from, to): -1;
}

int __real_unlink(const char *path);
int __wrap_unlink(const char *path);
int __wrap_unlink(const char *path)
{
    if(ends_with(path, no_unlink)) {
        errno = EIO;
        return -1;
    }
    return can_call(TRUE)? __real_unlink(path): -1;
}

int __wrap_fsync(int fd);
int __wrap_fsync(int fd)
{
    return can_call(FALSE)? 0: -1;       // no test takes the power of its machine
}

struct dirent *__real_readdir(DIR *dir);
struct dirent *__wrap_readdir(DIR *dir);
struct dirent *__wrap_readdir(DIR *dir)
{
    if(no_readdir) {
        errno = EIO;
        return NULL;
    }
    return __real_readdir(dir);
}

int __real_mkdir(const char *path, mode_t mode);
PRIVATE uint64_t time_stopped = 0;     // the milliseconds of a clock that does not go on

uint64_t __real_time_in_milliseconds_monotonic(void);
uint64_t __wrap_time_in_milliseconds_monotonic(void);
uint64_t __wrap_time_in_milliseconds_monotonic(void)
{
    return time_stopped? time_stopped: __real_time_in_milliseconds_monotonic();
}

int __wrap_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode)
{
    return can_call(FALSE)? __real_mkdir(path, mode): -1;
}

/***************************************************************************
 *  Three replicas, with the leftovers of their work
 ***************************************************************************/
PRIVATE void make_replicas(void)
{
    in_root("chmod -R u+w . 2>/dev/null; rm -rf kept new place other crash; mkdir -p kept/node new place other crash");
    for(int i = 0; i < N_REPLICAS; i++) {
        char command[1000];
        snprintf(command, sizeof(command),
            "b=kept/node/%s; mkdir -p $b/tree-%d/store/tracks/keys/K1 $b/log $b/.part-1798000001/store && "
            "echo '{\"directory\": \"/store/%s\"}' > $b/store.json && echo '{}' > $b/replica.json && "
            "echo x > $b/log/00000007.log && echo x > $b/tree-%d/files.jsonl && echo '{}' > $b/tree-%d/manifest.json && "
            "echo %s > $b/tree-%d/store/tracks/keys/K1/2000-01-01.json",
            names[i], i + 1, names[i], i + 1, i + 1, names[i], i + 1);
        if(in_root(command) != 0) {
            fail("the replicas", command);
        }
    }
}

PRIVATE json_t *rows_to_promote(void)
{
    json_t *jn_rows = json_array();
    for(int i = 0; i < N_REPLICAS; i++) {
        json_array_append_new(jn_rows, json_pack("{s:s, s:o, s:o, s:i, s:i, s:I}",
            "name", names[i],
            "path", json_sprintf("%s/%s/tree-%d/store", path_node, names[i], i + 1),
            "promoted_path", json_sprintf("%s/%s", path_test, places[i]),
            "epoch", 1798000000,
            "round", 10 + i,
            "t", (json_int_t)1798000000123
        ));
    }
    return jn_rows;
}

/***************************************************************************
 *  How many replicas are in their place, whole. -1: one is in the two places, or in none
 ***************************************************************************/
PRIVATE int in_their_place(void)
{
    int n = 0;
    for(int i = 0; i < N_REPLICAS; i++) {
        char command[600];
        snprintf(command, sizeof(command),
            "a=kept/node/%s/tree-%d/store; b=%s; f=tracks/keys/K1/2000-01-01.json; "
            "if test -d $a && test ! -e $b; then test \"$(cat $a/$f)\" = %s && exit 10; "
            "elif test ! -e $a && test -d $b; then test \"$(cat $b/$f)\" = %s && exit 11; fi; exit 12",
            names[i], i + 1, places[i], names[i], names[i]);
        int ret = in_root(command);
        if(ret != 10 && ret != 11) {
            return -1;
        }
        n += ret - 10;
    }
    return n;
}

PRIVATE int promoted(void)
{
    int n = 0;
    for(int i = 0; i < N_REPLICAS; i++) {
        json_t *jn_promoted = tr2_promoted_replica(path_node, names[i]);
        char place[PATH_MAX];
        build_path(place, sizeof(place), path_test, places[i], NULL);
        if(jn_promoted && strcmp(kw_get_str(0, jn_promoted, "promoted_path", "", KW_REQUIRED), place) == 0 &&
                kw_get_int(0, jn_promoted, "round", 0, KW_REQUIRED) == 10 + i &&
                kw_get_int(0, jn_promoted, "epoch", 0, KW_REQUIRED) == 1798000000 &&
                kw_get_int(0, jn_promoted, "t", 0, KW_REQUIRED) == 1798000000123 &&
                kw_get_int(0, jn_promoted, "promoted_t", 0, KW_REQUIRED) > 1798000000 - 366*86400) {
            n++;
        }
        JSON_DECREF(jn_promoted)
    }
    return n;
}

PRIVATE int with_files_left(void)
{
    int n = 0;
    for(int i = 0; i < N_REPLICAS; i++) {
        json_t *jn_promoted = tr2_promoted_replica(path_node, names[i]);
        n += json_is_true(json_object_get(jn_promoted, "files_left"))? 1: 0;
        JSON_DECREF(jn_promoted)
    }
    return n;
}

PRIVATE BOOL has_list(void)
{
    return in_root("test -e kept/node/.promotion.json || test -e kept/node/.promotion.moved") == 0? TRUE: FALSE;
}

PRIVATE int nothing_is_left(const char *what)
{
    return expect_int(what, in_root("test ! -e kept/node/.promotion.json && test ! -e kept/node/.promotion.new && "
        "test ! -e kept/node/.promotion.moved && "
        "test -z \"$(ls kept/node/*/promoted.new 2>/dev/null)\""), 0);
}

/***************************************************************************
 *  What a person, or its yuno, does with the store of "two" when it is in its place, and its promotion
 *  did not end: none of them loses the store
 ***************************************************************************/
PRIVATE const struct {
    const char *what;
    const char *command;
    BOOL waits;             // it is where the replica had it, and nothing is in its place
    BOOL stays;             // the directory of the replica has something that its keeper did not make
    int stores;             // how many there are in the end
} moves[] = {
    {"nobody touched it", "true",
        FALSE, FALSE, 1},
    {"a copy of it is in its replica", "mkdir -p kept/node/two/tree-2 && cp -a place/two kept/node/two/tree-2/store",
        FALSE, TRUE, 2},
    {"it is in another tree of its replica", "mkdir kept/node/two/tree-9 && mv place/two kept/node/two/tree-9/store",
        FALSE, TRUE, 1},
    {"it is in its replica with a name that is not UTF-8", "mv place/two kept/node/two/$(printf 'se\\361al')",
        FALSE, TRUE, 1},
    {"it is in its replica with its new name", "mkdir -p kept/node/two/tree-2 && mv place/two kept/node/two/tree-2/",
        FALSE, TRUE, 1},
    {"it is in its replica as a tree", "rm -rf kept/node/two/tree-2 && mv place/two kept/node/two/tree-2",
        FALSE, TRUE, 1},
    {"it is where its replica had it", "mkdir -p kept/node/two/tree-2 && mv place/two kept/node/two/tree-2/store",
        TRUE, FALSE, 1},
    {"it is in its replica, and its yuno made another one", "mkdir -p kept/node/two/tree-2 && "
        "mv place/two kept/node/two/tree-2/store && mkdir place/two && "
        "touch place/two/__timeranger2__.json",
        FALSE, TRUE, 1},
    {"only what it has went back", "mkdir -p kept/node/two/tree-2/store && mv place/two/* kept/node/two/tree-2/store/",
        TRUE, FALSE, 1},
    {"its directory was made again", "mkdir -p kept/node/two/tree-2 && cp -a place/two kept/node/two/tree-2/ && "
        "rm -r place/two && mkdir place/two",
        FALSE, TRUE, 1},
    {"its yuno moved it", "mv place/two place/other",
        FALSE, FALSE, 1},
};

/***************************************************************************
 *  A promotion that waits says where the store has to go, and then it ends
 ***************************************************************************/
PRIVATE int put_it_in_its_place(const char *what)
{
    int result = 0;
    char why[TR2_SHIP_WHY_SIZE];
    result += expect_int(what, tr2_go_on_with_promotion(0, path_node, NULL, why), -1);
    result += expect_int(what, strncmp(why, "a store is in the directory of its replica again: move it to its place: ", 72), 0);
    result += expect_int(what, in_root("mv -T kept/node/two/tree-2/store place/two"), 0);
    return result;
}

PRIVATE int stores_of_two(void)     // in any place
{
    return in_root("exit $(find kept new place other -path '*/tracks/keys/K1/2000-01-01.json' | xargs grep -lx two | wc -l)");
}

PRIVATE void remove_what_is_out(const char *name)    // as the keeper does
{
    tr2_removal_t *removal = tr2_open_removal(0, path_node, name);
    while(removal && tr2_removal_step(removal, 100) == TR2_SHIP_BUSY) {
    }
    tr2_close_removal(removal);
}

/***************************************************************
 *              Cases
 ***************************************************************/
PRIVATE int test_causes(void)
{
    static const struct {
        const char *what;
        const char *command;
        const char *place;          // of the second one. "": as it is
        const char *cause;
    } cases[] = {
        {"all is good", "true", "", ""},
        {"no place", "true", NULL, "the configuration does not say to which directory it goes: 'two'"},
        {"a relative place", "true", "place/two", "the directory where it goes is not a good absolute path"},
        {"a place with ..", "true", "ROOT/place/../two", "the directory where it goes is not a good absolute path"},
        {"a place with a / at its end", "true", "ROOT/place/two/", "the directory where it goes is not a good absolute path"},
        {"the place of another one", "true", "ROOT/new/a/one", "another replica goes to the same directory"},
        {"inside the place of another one", "true", "ROOT/new/a/one/two", "another replica goes to the same directory"},
        {"over the place of another one", "true", "ROOT/new/a", "another replica goes to the same directory"},
        {"inside the place of another one by a link", "ln -s ../new other/link", "ROOT/other/link/a/one/two",
            "another replica goes to the same directory"},
        {"over the place of another one by a link", "ln -s ../new other/link", "ROOT/other/link/a", "another replica goes to the same directory"},
        {"near the place of another one by a link", "ln -s ../new other/link", "ROOT/other/link/a/one2", ""},
        {"its place has a store", "mkdir place/two", "", "there is something in the directory where it goes"},
        {"its place is a file", "touch place/two", "", "there is something in the directory where it goes"},
        {"its place is a link to nothing", "ln -s nothing place/two", "", "there is something in the directory where it goes"},
        {"its place is under a file", "rmdir place; touch place", "", "the directory where it goes cannot be made"},
        {"its place cannot be written", "chmod 555 place", "", "the directory where it goes cannot be made"},
        {"its place is of the replicas", "true", "ROOT/kept/x/two", "the directory where it goes is inside the one of the replicas"},
        {"its place is in a store", "mkdir place/a; touch place/__timeranger2__.json", "ROOT/place/a/b/two",
            "the directory where it goes is inside another store"},
        {"its place is in a store by a link", "touch other/__timeranger2__.json; rmdir place; ln -s other place", "",
            "the directory where it goes is inside another store"},
        {"its place is of the replicas by a link", "rmdir place; ln -s kept place", "", "the directory where it goes is inside the one of the replicas"},
        {"its files are not there", "rm -r kept/node/two/tree-2/store", "", "its files are not there"},
        {"its files are a link", "mv kept/node/two/tree-2/store other/x; ln -s ../../../../other/x kept/node/two/tree-2/store", "", "its files are not there"},
        {"a store of a new SDK", "echo '{\"min_read_version\": \"7.36.0\", \"min_write_version\": \"99.0.0\"}' > "
            "kept/node/two/tree-2/store/__timeranger2__.min_sdk", "", "this SDK is too old for that store, it needs: '99.0.0'"},
        {"a store of this SDK", "echo '{\"min_read_version\": \"7.36.0\", \"min_write_version\": \"7.36.0\"}' > "
            "kept/node/two/tree-2/store/__timeranger2__.min_sdk", "", ""},
        {"another filesystem", "true", "/dev/shm/test_replica_promotion/two", "the directory where it goes is in another filesystem"},
    };
    int result = 0;
    char why[TR2_SHIP_WHY_SIZE];
    for(size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        char title[200];
        BOOL good = cases[i].cause[0]? FALSE: TRUE;
        snprintf(title, sizeof(title), "1. %s", cases[i].what);
        set_expected_results(title, good? NULL: json_pack("[{s:s}]", "msg", NOT_PROMOTED), NULL, NULL, 1);
        make_replicas();
        result += expect_int("1. the case", in_root(cases[i].command), 0);
        json_t *jn_rows = rows_to_promote();
        json_t *jn_row = json_array_get(jn_rows, 1);
        if(!cases[i].place) {
            json_object_del(jn_row, "promoted_path");
        } else if(strncmp(cases[i].place, "ROOT", 4) == 0) {
            json_object_set_new(jn_row, "promoted_path", json_sprintf("%s%s", path_test, cases[i].place + 4));
        } else if(cases[i].place[0]) {
            json_object_set_new(jn_row, "promoted_path", json_string(cases[i].place));
        }
        in_root("ls -lR kept new place other > before");
        int bad = tr2_look_at_promotion(path_node, jn_rows);
        const char *cause = kw_get_str(0, jn_row, "cause", "", 0);
        if(!good && strncmp(cause, "the directory where it goes is in another", 41) != 0 && access("/dev/shm", W_OK) != 0 &&
                strstr(cases[i].what, "another filesystem")) {
            printf("  no other filesystem here\n");
        } else {
            result += expect_int("1. how many cannot", bad, good? 0: 1);
            if(strncmp(cause, cases[i].cause, strlen(cases[i].cause)) != 0 || (good && cause[0])) {
                result += fail(cases[i].what, cause);
            }
        }
        if(!good) {
            result += expect_int("1. it is not promoted", tr2_promote_replicas(0, path_node, jn_rows, why), -1);
            if(strncmp(why, "two: ", 5) != 0 || strncmp(why + 5, cause, strlen(why) - 5) != 0) {
                result += fail("1. why", why);
            }
        }
        result += expect_int("1. nothing changed", in_root("ls -lR kept new place other | cmp - before"), 0);
        JSON_DECREF(jn_rows)
        in_root("test -L place || chmod 755 place");
        result += test_json(NULL);
    }
    return result;
}

PRIVATE int remove_the_rest(const char *directory, const char *name)
{
    tr2_removal_t *removal = tr2_open_removal(0, directory, name);
    tr2_ship_t ret = TR2_SHIP_BUSY;
    while(removal && ret == TR2_SHIP_BUSY) {
        ret = tr2_removal_step(removal, 1);
    }
    tr2_close_removal(removal);
    return ret == TR2_SHIP_DONE? 0: -1;
}

PRIVATE int test_promotion(void)
{
    int result = 0;
    char why[TR2_SHIP_WHY_SIZE];
    set_expected_results("2. a promotion",
        json_pack("[{s:s}, {s:s}, {s:s}]", "msg", PROMOTED, "msg", PROMOTED, "msg", PROMOTED), NULL, NULL, 1);
    make_replicas();
    json_t *jn_rows = rows_to_promote();
    result += expect_int("2. there was none", tr2_go_on_with_promotion(0, path_node, NULL, why), 0);
    result += expect_int("2. no cause of it", why[0], 0);
    result += expect_int("2. no mark", promoted(), 0);
    result += expect_int("2. they are promoted", tr2_promote_replicas(0, path_node, jn_rows, why), 0);
    result += expect_int("2. no cause", why[0], 0);
    result += expect_int("2. in their place", in_their_place(), N_REPLICAS);
    result += expect_int("2. their marks", promoted(), N_REPLICAS);
    result += nothing_is_left("2. what the promotion needed");
    result += expect_int("2. there is nothing to go on with", tr2_go_on_with_promotion(0, path_node, NULL, why), 0);
    for(int i = 0; i < N_REPLICAS; i++) {
        result += remove_the_rest(path_node, names[i]);
    }
    result += expect_int("2. what is left", in_root("test \"$(cd kept/node; ls -A * | tr '\\n' ' ')\" = "
        "'one: promoted.json store.json  three: promoted.json store.json  two: promoted.json store.json '"), 0);
    result += expect_int("2. and the stores are there", in_their_place(), N_REPLICAS);
    JSON_DECREF(jn_rows)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A start after a stop in the middle
 ***************************************************************************/
PRIVATE int go_on(const char *what)
{
    int result = 0;
    char why[TR2_SHIP_WHY_SIZE];
    int ret = tr2_go_on_with_promotion(0, path_node, NULL, why);
    int n = in_their_place();
    result += expect_int(what, ret == 0 || ret == 1, 1);
    if(ret == 0 && n == 0) {
        json_t *jn_rows = rows_to_promote();    // the person asks for it again
        result += expect_int(what, promoted(), 0);
        result += expect_int(what, tr2_promote_replicas(0, path_node, jn_rows, why), 0);
        JSON_DECREF(jn_rows)
    }
    result += expect_int(what, in_their_place(), N_REPLICAS);
    result += expect_int(what, promoted(), N_REPLICAS);
    result += nothing_is_left(what);
    if(result < 0) {
        printf("    it returned %d, and %d were in their place\n", ret, n);
    }
    return result;
}

PRIVATE int test_each_crash(void)
{
    int result = 0;
    char why[TR2_SHIP_WHY_SIZE];
    char command[200];
    gobj_log_del_handler("test_capture");
    set_expected_results("3. a crash before each call", NULL, NULL, NULL, 1);
    make_replicas();
    json_t *jn_rows = rows_to_promote();
    calls = 0;
    copy_each_one = TRUE;
    count_calls = TRUE;
    result += expect_int("3. the promotion", tr2_promote_replicas(0, path_node, jn_rows, why), 0);
    result += expect_int("3. nothing is left of the replicas", with_files_left(), 0);
    count_calls = FALSE;
    copy_each_one = FALSE;
    int all = calls;
    int before = 0;
    for(int i = 1; i <= all; i++) {
        snprintf(command, sizeof(command), "rm -rf kept new place; cp -a crash/%d/* .", i);
        in_root(command);
        before += has_list()? 0: 1;
        snprintf(command, sizeof(command), "3. a crash before the call %d", i);
        result += go_on(command);
        result += expect_int("3. what is left of the replicas", with_files_left(), 0);
    }
    printf("  %d calls, %d with no list of renames in the disk\n", all, before);
    result += expect_int("3. there are many", all > 40 && before > 5 && before < all - 20, 1);
    JSON_DECREF(jn_rows)
    result += test_json(NULL);

    /*
     *  And somebody moves a store before the next start
     */
    set_expected_results("3. a crash, and then a person", NULL, NULL, NULL, 1);
    int moved = 0;
    for(int i = 1; i <= all; i++) {
        for(size_t m = 0; m < ARRAY_SIZE(moves); m++) {
            snprintf(command, sizeof(command), "rm -rf kept new place other; mkdir other; cp -a crash/%d/* .", i);
            in_root(command);
            if(in_root("test -d place/two/tracks && test -e kept/node/.promotion.moved") != 0) {
                break;      // it did not get there
            }
            moved++;
            snprintf(command, sizeof(command), "3. a crash before the call %d, and then: %s", i, moves[m].what);
            result += expect_int(command, in_root(moves[m].command), 0);
            if(moves[m].waits) {
                result += put_it_in_its_place(command);
            }
            result += expect_int(command, tr2_go_on_with_promotion(0, path_node, NULL, why), 1);
            result += expect_int(command, promoted(), N_REPLICAS);
            result += expect_int(command, with_files_left(), moves[m].stays? 1: 0);
            remove_what_is_out("two");
            result += expect_int(command, stores_of_two(), moves[m].stores);
        }
    }
    printf("  %d times somebody moved it\n", moved);
    result += expect_int("3. there are many moves", moved > 100, 1);
    result += test_json(NULL);
    return result;
}

PRIVATE int test_each_failure(void)
{
    int result = 0;
    char why[TR2_SHIP_WHY_SIZE];
    char what[200];
    int failed = 0;
    int half = 0;
    set_expected_results("4. each call fails", NULL, NULL, NULL, 1);
    for(int i = 0; i < 3*MAX_CALLS; i++) {
        BOOL for_ever = i % 3? TRUE: FALSE;
        can_unlink = i % 3 == 2? TRUE: FALSE;
        fail_from = 1 + i/3;
        fail_to = for_ever? INT_MAX: fail_from;
        make_replicas();
        json_t *jn_rows = rows_to_promote();
        calls = 0;
        count_calls = TRUE;
        int ret = tr2_promote_replicas(0, path_node, jn_rows, why);
        count_calls = FALSE;
        JSON_DECREF(jn_rows)
        BOOL is_over = calls < fail_from? TRUE: FALSE;
        fail_from = fail_to = 0;
        snprintf(what, sizeof(what), "4. the call %d fails%s%s", 1 + i/3,
            for_ever? ", and all the next ones": "", can_unlink? " but unlink()": "");
        int n = in_their_place();
        BOOL is_cut = has_list();
        if(ret < 0) {
            failed++;
            half += n != 0? 1: 0;
            result += expect_int(what, why[0] != 0, 1);
            result += expect_int(what, n == 0 || is_cut, 1);
            result += expect_int(what, strncmp(why, CUT_IN_THE_MIDDLE, strlen(CUT_IN_THE_MIDDLE)) == 0, is_cut);
            if(!for_ever) {
                result += expect_int(what, n, 0);       // all of them came back
                result += expect_int(what, is_cut, 0);
            }
        } else {
            result += expect_int(what, n, N_REPLICAS);
            result += expect_int(what, promoted() == N_REPLICAS || is_cut, 1);
        }
        result += go_on(what);
        if(is_over) {
            break;
        }
    }
    printf("  %d failed, and %d of them could not go back\n", failed, half);
    result += expect_int("4. there are many", failed > 20 && half > 0, 1);
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  A promoted replica with no mark must not be opened: its store is not there
 ***************************************************************************/
PRIVATE int test_no_mark(void)
{
    int result = 0;
    char why[TR2_SHIP_WHY_SIZE];
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);
    set_expected_results("5. a mark that cannot be made",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", PROMOTED, "msg", NO_MARK, "msg", PROMOTED,
            "msg", NO_MARK, "msg", CANNOT_GO_ON, "msg", PROMOTED),
        NULL, NULL, 1);
    make_replicas();
    json_t *jn_rows = rows_to_promote();
    no_rename = "/two/promoted.json";
    result += expect_int("5. the stores are in their place", tr2_promote_replicas(0, path_node, jn_rows, why), 0);
    result += expect_int("5. in their place", in_their_place(), N_REPLICAS);
    result += expect_int("5. two marks", promoted(), N_REPLICAS - 1);
    result += expect_int("5. it is not done", tr2_go_on_with_promotion(0, path_node, NULL, why), -1);
    result += expect_int("5. why", strncmp(why, "the stores are in their places, but ", 36), 0);
    no_rename = NULL;
    result += expect_int("5. its yuno moved it", in_root("mv new/deep/3 other/3"), 0);
    result += expect_int("5. it is done", tr2_go_on_with_promotion(0, path_node, NULL, why), 1);
    result += expect_int("5. the marks", promoted(), N_REPLICAS);
    result += expect_int("5. nobody touched it", in_root("test -d other/3/tracks && test ! -e new/deep/3"), 0);
    result += nothing_is_left("5. what the promotion needed");
    JSON_DECREF(jn_rows)
    result += test_json(NULL);

    set_expected_results("5. no mark at all",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", NO_MARK, "msg", NO_MARK, "msg", NO_MARK,
            "msg", NO_MARK, "msg", NO_MARK, "msg", NO_MARK, "msg", CANNOT_GO_ON,
            "msg", PROMOTED, "msg", PROMOTED, "msg", PROMOTED),
        NULL, NULL, 1);
    make_replicas();
    jn_rows = rows_to_promote();
    no_rename = "/promoted.json";
    result += expect_int("5. again, in their place", tr2_promote_replicas(0, path_node, jn_rows, why), 0);
    result += expect_int("5. no mark", promoted(), 0);
    result += expect_int("5. the first one moves", in_root("mv new/a/one other/one"), 0);
    result += expect_int("5. it is not done either", tr2_go_on_with_promotion(0, path_node, NULL, why), -1);
    result += expect_int("5. no other one goes back", in_root("test -d place/two/tracks && test -d new/deep/3/tracks"), 0);
    no_rename = NULL;
    result += expect_int("5. now it is", tr2_go_on_with_promotion(0, path_node, NULL, why), 1);
    result += expect_int("5. all the marks", promoted(), N_REPLICAS);
    result += expect_int("5. each one where it was",
        in_root("test -d other/one/tracks && test ! -e new/a/one && test -d place/two/tracks && test -d new/deep/3/tracks"), 0);
    result += nothing_is_left("5. and what it needed");
    JSON_DECREF(jn_rows)
    result += test_json(NULL);

    /*
     *  Two stores are where they were before the promotion, and their places have nothing
     */
    set_expected_results("5. somebody took two stores back to their replicas",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", PROMOTED, "msg", NO_MARK, "msg", PROMOTED,
            "msg", NOT_IN_PLACE, "msg", NOT_IN_PLACE, "msg", CANNOT_GO_ON,
            "msg", PROMOTED),
        NULL, NULL, 1);
    make_replicas();
    jn_rows = rows_to_promote();
    no_rename = "/two/promoted.json";
    result += expect_int("5. once more, in their place", tr2_promote_replicas(0, path_node, jn_rows, why), 0);
    no_rename = NULL;
    result += expect_int("5. two go back", in_root("mkdir kept/node/two/tree-2 && mv place/two kept/node/two/tree-2/store && "
        "mkdir kept/node/one/tree-1 && mv new/a/one kept/node/one/tree-1/store"), 0);
    result += expect_int("5. it does not go on", tr2_go_on_with_promotion(0, path_node, NULL, why), -1);
    result += expect_int("5. what to do", strncmp(why,
        "a store is in the directory of its replica again: move it to its place: ", 72), 0);
    result += expect_int("5. nobody removes them",
        in_root("test -d kept/node/two/tree-2/store/tracks && test -d kept/node/one/tree-1/store/tracks"), 0);
    result += expect_int("5. two has no mark", in_root("test ! -e kept/node/two/promoted.json"), 0);
    result += expect_int("5. they go to their places", in_root("mv kept/node/two/tree-2/store place/two && "
        "mv kept/node/one/tree-1/store new/a/one && rmdir kept/node/one/tree-1"), 0);
    result += expect_int("5. it goes on", tr2_go_on_with_promotion(0, path_node, NULL, why), 1);
    result += expect_int("5. each one has its mark, and its place", promoted() == N_REPLICAS && in_their_place() == N_REPLICAS, 1);
    result += nothing_is_left("5. nor what it needed");
    JSON_DECREF(jn_rows)
    result += test_json(NULL);

    for(size_t i = 0; i < ARRAY_SIZE(moves); i++) {
        char title[200];
        snprintf(title, sizeof(title), "5. in its place with no mark: %s", moves[i].what);
        json_t *jn_logs = json_pack("[{s:s}, {s:s}, {s:s}]", "msg", PROMOTED, "msg", NO_MARK, "msg", PROMOTED);
        if(moves[i].waits) {
            json_array_append_new(jn_logs, json_pack("{s:s}", "msg", NOT_IN_PLACE));
            json_array_append_new(jn_logs, json_pack("{s:s}", "msg", CANNOT_GO_ON));
        }
        if(moves[i].stays) {
            json_array_append_new(jn_logs, json_pack("{s:s}", "msg", THEY_STAY));
        }
        json_array_append_new(jn_logs, json_pack("{s:s}", "msg", PROMOTED));
        set_expected_results(title, jn_logs, NULL, NULL, 1);
        make_replicas();
        jn_rows = rows_to_promote();
        no_rename = "/two/promoted.json";
        result += expect_int("5. it is in its place", tr2_promote_replicas(0, path_node, jn_rows, why), 0);
        result += expect_int("5. what is missing", strncmp(why, "the stores are in their places, but ", 36), 0);
        no_rename = NULL;
        result += expect_int(moves[i].command, in_root(moves[i].command), 0);
        if(moves[i].waits) {
            result += put_it_in_its_place(title);
        }
        result += expect_int("5. it goes on", tr2_go_on_with_promotion(0, path_node, NULL, why), 1);
        result += expect_int(why, why[0], 0);
        json_t *jn_promoted = tr2_promoted_replica(path_node, "two");
        result += expect_int("5. it is promoted", jn_promoted? 1: 0, 1);
        result += expect_int("5. does its directory have more", json_is_true(json_object_get(jn_promoted, "files_left"))? 1: 0,
            moves[i].stays? 1: 0);
        JSON_DECREF(jn_promoted)
        remove_what_is_out("two");
        result += expect_int("5. the store is there", stores_of_two(), moves[i].stores);
        JSON_DECREF(jn_rows)
        result += test_json(NULL);
    }

    /*
     *  The keeper could not remove an older tree. The store can go there too
     */
    set_expected_results("5. the store is in an older tree",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", PROMOTED, "msg", NO_MARK, "msg", PROMOTED, "msg", THEY_STAY, "msg", PROMOTED), NULL, NULL, 1);
    make_replicas();
    in_root("mkdir kept/node/two/tree-1");
    jn_rows = rows_to_promote();
    no_rename = "/two/promoted.json";
    result += expect_int("5. with an older tree", tr2_promote_replicas(0, path_node, jn_rows, why), 0);
    no_rename = NULL;
    result += expect_int("5. to the older tree", in_root("mv place/two kept/node/two/tree-1/store"), 0);
    result += expect_int("5. it goes on with it there", tr2_go_on_with_promotion(0, path_node, NULL, why), 1);
    remove_what_is_out("two");
    result += expect_int("5. nobody removed it", stores_of_two(), 1);
    no_readdir = TRUE;
    json_t *jn_unseen = tr2_promoted_replica(path_node, "two");
    no_readdir = FALSE;
    result += expect_int("5. a directory that cannot be read can have it", json_is_true(json_object_get(jn_unseen, "files_left"))? 1: 0, 1);
    JSON_DECREF(jn_unseen)
    JSON_DECREF(jn_rows)
    result += test_json(NULL);

    set_expected_results("5. a replica whose files cannot be read",
        json_pack("[{s:s}]", "msg", NOT_PROMOTED), NULL, NULL, 1);
    make_replicas();
    jn_rows = rows_to_promote();
    no_readdir = TRUE;
    result += expect_int("5. it is not promoted", tr2_promote_replicas(0, path_node, jn_rows, why), -1);
    no_readdir = FALSE;
    result += expect_int("5. why not", strncmp(why, "its directory cannot be read: ", 30), 0);
    result += expect_int("5. nothing moved", in_their_place(), 0);
    JSON_DECREF(jn_rows)
    result += test_json(NULL);

    set_expected_results("5. a file of the keeper that cannot be removed",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", PROMOTED, "msg", NOT_TAKEN_OUT, "msg", THEY_STAY, "msg", PROMOTED, "msg", PROMOTED), NULL, NULL, 1);
    make_replicas();
    jn_rows = rows_to_promote();
    no_unlink = "/two/replica.json";
    result += expect_int("5. it is promoted all the same", tr2_promote_replicas(0, path_node, jn_rows, why), 0);
    no_unlink = NULL;
    result += expect_int("5. all of them", promoted() == N_REPLICAS && in_their_place() == N_REPLICAS, 1);
    JSON_DECREF(jn_rows)
    result += test_json(NULL);
    return result;
}

/***************************************************************************
 *  "two" is in its place, and it cannot go back. The other two are replicas
 ***************************************************************************/
PRIVATE int cut_it(void)
{
    int result = 0;
    char why[TR2_SHIP_WHY_SIZE];
    make_replicas();
    json_t *jn_rows = rows_to_promote();
    no_rename = "/deep/3";
    no_rename_from = "place/two";
    result += expect_int("6. it is not promoted", tr2_promote_replicas(0, path_node, jn_rows, why), -1);
    result += expect_int("6. it is cut", strncmp(why, CUT_IN_THE_MIDDLE, strlen(CUT_IN_THE_MIDDLE)), 0);
    result += expect_int("6. one cannot go back", in_their_place() == 1 && in_root("test -d place/two") == 0, 1);
    JSON_DECREF(jn_rows)
    return result;
}

PRIVATE int test_cut_promotion(void)
{
    int result = 0;
    char why[TR2_SHIP_WHY_SIZE];
    #define IS_CUT "The promotion of the replicas is cut in the middle: it goes on by itself"

    set_expected_results("6. a cut promotion holds its node",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", CANNOT_GO_BACK, "msg", IS_CUT, "msg", NOT_PROMOTED, "msg", NOT_DELETED,
            "msg", CANNOT_GO_BACK, "msg", CANNOT_GO_ON),
        NULL, NULL, 1);
    result += cut_it();
    in_root("cat kept/node/.promotion.json > before");
    json_t *jn_rows = rows_to_promote();
    json_array_remove(jn_rows, 0);
    json_array_remove(jn_rows, 0);
    result += expect_int("6. another one cannot be promoted", tr2_look_at_promotion(path_node, jn_rows), 1);
    json_object_del(json_array_get(jn_rows, 0), "cause");
    result += expect_int("6. nor with this", tr2_promote_replicas(0, path_node, jn_rows, why), -1);
    const char *cause = "three: another promotion of replicas of its node did not end: ";
    result += expect_int("6. why", strncmp(why, cause, strlen(cause)), 0);
    result += expect_int("6. it is not deleted", tr2_delete_replica(0, path_node, "two"), -1);
    result += expect_int("6. the same list", in_root("cmp before kept/node/.promotion.json && test -e kept/node/two/promoted.new"), 0);
    result += expect_int("6. it does not go on", tr2_go_on_with_promotion(0, path_node, NULL, why), -1);
    result += expect_int("6. one is still there", in_their_place() == 1 && has_list(), 1);
    result += test_json(NULL);

    /*
     *  The one of an older try goes back too, behind the one that fails now
     */
    json_t *jn_names = json_array();
    set_expected_results("6. it is undone later", json_pack("[{s:s}]", "msg", NOT_PROMOTED), NULL, NULL, 1);
    no_rename = "/a/one";
    no_rename_from = NULL;
    result += expect_int("6. there is none now", tr2_go_on_with_promotion(0, path_node, jn_names, why), 0);
    result += expect_int("6. why it is not done", strncmp(why, "it cannot be moved to its place: ", 33), 0);
    result += expect_int("6. its replicas", (int)json_array_size(jn_names), N_REPLICAS);
    result += expect_int("6. all of them are back", in_their_place(), 0);
    result += nothing_is_left("6. what it needed");
    no_rename = NULL;
    result += expect_int("6. there was none", tr2_go_on_with_promotion(0, path_node, jn_names, why), 0);
    result += expect_int("6. nothing to say", why[0] == 0 && json_array_size(jn_names) == N_REPLICAS, 1);
    result += test_json(NULL);
    JSON_DECREF(jn_names)

    set_expected_results("6. what cannot be seen",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", CANNOT_GO_BACK, "msg", IS_CUT, "msg", CANNOT_GO_BACK, "msg", CANNOT_GO_ON, "msg", CANNOT_GO_ON,
            "msg", CANNOT_GO_ON,
            "msg", PROMOTED, "msg", PROMOTED, "msg", PROMOTED),
        NULL, NULL, 1);
    result += cut_it();
    no_rename = no_rename_from = NULL;
    no_look = "one/tree-1/store";
    result += expect_int("6. a replica that nobody can see", tr2_go_on_with_promotion(0, path_node, NULL, why), -1);
    result += expect_int("6. it is not gone", strncmp(why, "nobody can see where it is: ", 28), 0);
    result += expect_int("6. its list is there", has_list(), 1);
    no_look = ".promotion.json";
    result += expect_int("6. a list that nobody can see", tr2_go_on_with_promotion(0, path_node, NULL, why), -1);
    result += expect_int("6. it can be there", strncmp(why, "nobody can see if there is a list", 33), 0);
    json_object_del(json_array_get(jn_rows, 0), "cause");
    result += expect_int("6. so none begins", tr2_look_at_promotion(path_node, jn_rows), 1);
    result += expect_int("6. why it does not begin", strncmp(kw_get_str(0, json_array_get(jn_rows, 0), "cause", "", 0),
        "nobody can see if another promotion of its node did not end: ", 61), 0);
    no_look = NULL;
    in_root("chmod 0 kept/node/.promotion.json");
    result += expect_int("6. a list that cannot be read", tr2_go_on_with_promotion(0, path_node, NULL, why), -1);
    result += expect_int("6. it is not damaged", strncmp(why, "the list of its renames cannot be read: ", 40), 0);
    in_root("chmod 0660 kept/node/.promotion.json");
    result += expect_int("6. it ends", tr2_go_on_with_promotion(0, path_node, NULL, why), 1);
    result += expect_int("6. all the marks", promoted() == N_REPLICAS && in_their_place() == N_REPLICAS, 1);
    no_look = "three/promoted.json";
    json_t *jn_promoted = tr2_promoted_replica(path_node, "three");
    result += expect_int("6. a mark that nobody can see", jn_promoted == NULL && errno == EACCES, 1);
    no_look = NULL;
    result += test_json(NULL);
    JSON_DECREF(jn_rows)

    set_expected_results("6. somebody took one",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", CANNOT_GO_BACK, "msg", IS_CUT, "msg", SOMEBODY_TOOK, "msg", NOT_PROMOTED),
        NULL, NULL, 1);
    result += cut_it();
    no_rename = no_rename_from = NULL;
    result += expect_int("6. it goes", in_root("mv kept/node/one/tree-1/store other/one"), 0);
    result += expect_int("6. the other ones do not wait for it", tr2_go_on_with_promotion(0, path_node, NULL, why), 0);
    result += expect_int("6. what is missing", strncmp(why, "its files are not there: ", 25), 0);
    result += expect_int("6. they are replicas",
        in_root("test -d kept/node/two/tree-2/store && test -d kept/node/three/tree-3/store && test ! -e place/two && test ! -e new/a/one"), 0);
    result += nothing_is_left("6. nothing of it is left");
    jn_promoted = tr2_promoted_replica(path_node, "two");
    result += expect_int("6. it is not promoted now", jn_promoted == NULL && errno == 0, 1);
    result += test_json(NULL);
    return result;
}

PRIVATE int test_others(void)
{
    int result = 0;
    char why[TR2_SHIP_WHY_SIZE];
    gobj_log_del_handler("test_capture");
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);
    set_expected_results("7. a list that is damaged, and a replica that is deleted",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", CANNOT_GO_ON, "msg", CANNOT_GO_ON, "msg", NOT_PROMOTED, "msg", SOMEBODY_TOOK, "msg", NOT_PROMOTED,
            "msg", NOT_DELETED),
        NULL, NULL, 1);
    make_replicas();
    in_root("echo '{' > kept/node/.promotion.json");
    result += expect_int("7. it is no json", tr2_go_on_with_promotion(0, path_node, NULL, why), -1);
    result += expect_int("7. it is damaged", strncmp(why, "the list of its renames is damaged: ", 36), 0);
    in_root("mkdir other/x; echo \"{\\\"replicas\\\": [{\\\"name\\\": \\\"../node/one\\\", \\\"path\\\": \\\"$PWD/other/x\\\", "
        "\\\"promoted_path\\\": \\\"$PWD/other/y\\\"}]}\" > kept/node/.promotion.json");
    result += expect_int("7. a bad name", tr2_go_on_with_promotion(0, path_node, NULL, why), -1);
    result += expect_int("7. nothing of it", in_root("test -d other/x && test ! -e other/y"), 0);
    in_root("mkdir other/y; echo \"{\\\"replicas\\\": [{\\\"name\\\": \\\"one\\\", \\\"path\\\": \\\"$PWD/other/x\\\", "
        "\\\"promoted_path\\\": \\\"$PWD/other/y\\\"}]}\" > kept/node/.promotion.json");
    result += expect_int("7. something is where it goes", tr2_go_on_with_promotion(0, path_node, NULL, why), 0);
    result += expect_int("7. the two are there", in_root("test -d other/x && test -d other/y"), 0);
    in_root("echo '{\"replicas\": [{\"name\": \"one\", \"path\": \"/is not there\", \"promoted_path\": \"/nor this\"}]}' > "
        "kept/node/.promotion.json");
    result += expect_int("7. a replica that is in no place", tr2_go_on_with_promotion(0, path_node, NULL, why), 0);
    result += nothing_is_left("7. its list");
    result += expect_int("7. nothing changed", in_their_place(), 0);

    in_root("echo '{' > kept/node/three/promoted.json");
    json_t *jn_promoted = tr2_promoted_replica(path_node, "three");
    result += expect_int("7. a damaged mark is a mark", jn_promoted? 1: 0, 1);
    JSON_DECREF(jn_promoted)
    result += expect_int("7. a name that is not one", tr2_promoted_replica(path_node, "../node/three")? 1: 0, 0);

    result += expect_int("7. it is deleted", tr2_delete_replica(0, path_node, "two"), 0);
    result += expect_int("7. it is not there", in_root("test ! -e kept/node/two"), 0);
    result += expect_int("7. its files go", remove_the_rest(path_kept, "node"), 0);
    result += expect_int("7. only the others are there", in_root("test \"$(ls -A kept/node | tr '\\n' ' ')\" = 'one three '"), 0);
    result += expect_int("7. it is not there any more", tr2_delete_replica(0, path_node, "two"), -1);

    in_root("mkdir -p kept/node/four/tree-1 kept/node/five/tree-1");
    time_stopped = time_in_milliseconds_monotonic();
    result += expect_int("7. one of two in the same millisecond", tr2_delete_replica(0, path_node, "four"), 0);
    result += expect_int("7. and the other one", tr2_delete_replica(0, path_node, "five"), 0);
    time_stopped = 0;
    result += expect_int("7. the two are not there", in_root("test ! -e kept/node/four && test ! -e kept/node/five"), 0);
    result += expect_int("7. their files go", remove_the_rest(path_kept, "node"), 0);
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

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_INFO, 0);

    build_path(path_test, sizeof(path_test), getenv("HOME"), "tests_yuneta", "tr_replica_promotion", NULL);
    build_path(path_kept, sizeof(path_kept), path_test, "kept", NULL);
    build_path(path_node, sizeof(path_node), path_kept, "node", NULL);
    mkrdir(path_test, 02770);

    int result = 0;
    result += test_causes();
    result += test_promotion();
    gobj_log_del_handler("stdout");     // hundreds of failures that are asked for
    result += test_each_crash();
    result += test_each_failure();
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);
    result += test_no_mark();
    result += test_cut_promotion();
    result += test_others();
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
