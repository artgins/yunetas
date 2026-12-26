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
#include <limits.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <gobj.h>
#include <kwid.h>
#include <helpers.h>
#include <testing.h>
#include <timeranger2.h>
#include <tr2_replica.h>

#define APP             "test_replica_promotion"
#define NOT_PROMOTED    "The replicas are not promoted: nothing changed"
#define PROMOTED        "A replica has the place of its store now"
#define CANNOT_GO_ON    "A promotion that a stop cut cannot go on"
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

int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to)
{
    size_t len = no_rename? strlen(no_rename): 0;
    if(len > 0 && strlen(to) > len && strcmp(to + strlen(to) - len, no_rename) == 0) {
        errno = ENOSPC;
        return -1;
    }
    return can_call(FALSE)? __real_rename(from, to): -1;
}

int __real_unlink(const char *path);
int __wrap_unlink(const char *path);
int __wrap_unlink(const char *path)
{
    return can_call(TRUE)? __real_unlink(path): -1;
}

int __wrap_fsync(int fd);
int __wrap_fsync(int fd)
{
    return can_call(FALSE)? 0: -1;       // no test takes the power of its machine
}

int __real_mkdir(const char *path, mode_t mode);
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

PRIVATE int nothing_is_left(const char *what)
{
    return expect_int(what, in_root("test ! -e kept/node/.promotion.json && test ! -e kept/node/.promotion.new && "
        "test -z \"$(ls kept/node/*/promoted.new 2>/dev/null)\""), 0);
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
    result += expect_int("2. there was none", tr2_go_on_with_promotion(0, path_node), 0);
    result += expect_int("2. no mark", promoted(), 0);
    result += expect_int("2. they are promoted", tr2_promote_replicas(0, path_node, jn_rows, why), 0);
    result += expect_int("2. no cause", why[0], 0);
    result += expect_int("2. in their place", in_their_place(), N_REPLICAS);
    result += expect_int("2. their marks", promoted(), N_REPLICAS);
    result += nothing_is_left("2. what the promotion needed");
    result += expect_int("2. there is nothing to go on with", tr2_go_on_with_promotion(0, path_node), 0);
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
    int ret = tr2_go_on_with_promotion(0, path_node);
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
    count_calls = FALSE;
    copy_each_one = FALSE;
    int all = calls;
    int before = 0;
    for(int i = 1; i <= all; i++) {
        snprintf(command, sizeof(command), "rm -rf kept new place; cp -a crash/%d/* .", i);
        in_root(command);
        before += in_root("test -e kept/node/.promotion.json") != 0? 1: 0;
        snprintf(command, sizeof(command), "3. a crash before the call %d", i);
        result += go_on(command);
    }
    printf("  %d calls, %d with no list of renames in the disk\n", all, before);
    result += expect_int("3. there are many", all > 40 && before > 5 && before < all - 20, 1);
    JSON_DECREF(jn_rows)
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
        BOOL has_list = in_root("test -e kept/node/.promotion.json") == 0? TRUE: FALSE;
        if(ret < 0) {
            failed++;
            half += n != 0? 1: 0;
            result += expect_int(what, why[0] != 0, 1);
            result += expect_int(what, n == 0 || has_list, 1);
            result += expect_int(what, strncmp(why, CUT_IN_THE_MIDDLE, strlen(CUT_IN_THE_MIDDLE)) == 0, has_list);
            if(!for_ever) {
                result += expect_int(what, n, 0);       // all of them came back
                result += expect_int(what, in_root("test -e kept/node/.promotion.json") != 0, 1);
            }
        } else {
            result += expect_int(what, n, N_REPLICAS);
            result += expect_int(what, promoted() == N_REPLICAS || has_list, 1);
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
    #define NO_MARK "The mark of a promoted replica cannot be made: it is tried again"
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
    result += expect_int("5. it is not done", tr2_go_on_with_promotion(0, path_node), -1);
    no_rename = NULL;
    result += expect_int("5. its yuno moved it", in_root("mv new/deep/3 other/3"), 0);
    result += expect_int("5. it is done", tr2_go_on_with_promotion(0, path_node), 1);
    result += expect_int("5. the marks", promoted(), N_REPLICAS);
    result += expect_int("5. nobody touched it", in_root("test -d other/3/tracks && test ! -e new/deep/3"), 0);
    result += nothing_is_left("5. what the promotion needed");
    JSON_DECREF(jn_rows)
    result += test_json(NULL);
    return result;
}

PRIVATE int test_others(void)
{
    int result = 0;
    gobj_log_del_handler("test_capture");
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);
    set_expected_results("6. a list that is damaged, and a replica that is deleted",
        json_pack("[{s:s}, {s:s}, {s:s}, {s:s}, {s:s}]",
            "msg", CANNOT_GO_ON, "msg", CANNOT_GO_ON, "msg", CANNOT_GO_ON, "msg", CANNOT_GO_ON,
            "msg", "Cannot delete a replica"),
        NULL, NULL, 1);
    make_replicas();
    in_root("echo '{' > kept/node/.promotion.json");
    result += expect_int("6. it is no json", tr2_go_on_with_promotion(0, path_node), -1);
    in_root("mkdir other/x; echo \"{\\\"replicas\\\": [{\\\"name\\\": \\\"../node/one\\\", \\\"path\\\": \\\"$PWD/other/x\\\", "
        "\\\"promoted_path\\\": \\\"$PWD/other/y\\\"}]}\" > kept/node/.promotion.json");
    result += expect_int("6. a bad name", tr2_go_on_with_promotion(0, path_node), -1);
    result += expect_int("6. nothing of it", in_root("test -d other/x && test ! -e other/y"), 0);
    in_root("mkdir other/y; echo \"{\\\"replicas\\\": [{\\\"name\\\": \\\"one\\\", \\\"path\\\": \\\"$PWD/other/x\\\", "
        "\\\"promoted_path\\\": \\\"$PWD/other/y\\\"}]}\" > kept/node/.promotion.json");
    result += expect_int("6. something is where it goes", tr2_go_on_with_promotion(0, path_node), -1);
    result += expect_int("6. the two are there", in_root("test -d other/x && test -d other/y"), 0);
    in_root("echo '{\"replicas\": [{\"name\": \"one\", \"path\": \"/is not there\", \"promoted_path\": \"/nor this\"}]}' > "
        "kept/node/.promotion.json");
    result += expect_int("6. a replica that is in no place", tr2_go_on_with_promotion(0, path_node), -1);
    result += expect_int("6. nothing changed", in_their_place(), 0);

    in_root("rm -f kept/node/.promotion.json; echo '{' > kept/node/three/promoted.json");
    json_t *jn_promoted = tr2_promoted_replica(path_node, "three");
    result += expect_int("6. a damaged mark is a mark", jn_promoted? 1: 0, 1);
    JSON_DECREF(jn_promoted)
    result += expect_int("6. a name that is not one", tr2_promoted_replica(path_node, "../node/three")? 1: 0, 0);

    result += expect_int("6. it is deleted", tr2_delete_replica(0, path_node, "two"), 0);
    result += expect_int("6. it is not there", in_root("test ! -e kept/node/two"), 0);
    result += expect_int("6. its files go", remove_the_rest(path_kept, "node"), 0);
    result += expect_int("6. only the others are there", in_root("test \"$(ls -A kept/node | tr '\\n' ' ')\" = 'one three '"), 0);
    result += expect_int("6. it is not there any more", tr2_delete_replica(0, path_node, "two"), -1);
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
