/****************************************************************************
 *          test_store_path.c
 *
 *          The paths of /yuneta/store that delete-store and check-store
 *          take: yunos/c/yuno_agent/src/store_path.c, compiled into this
 *          test, on a store made here.
 *
 *          Cases:
 *          1. a path relative to the store, or absolute inside it, ends
 *             in the store; one outside it, with a segment "..", "." or
 *             empty, or less than two levels down, is refused;
 *          2. the walk down the path refuses a symbolic link and a file on
 *             the way, and tells a path that is not there;
 *          3. the owners of a path: the yunos of the realm of
 *             <service>/<owner>/<realm_id>/..., with the owner of that
 *             realm, and the yuno whose "<role>^<name>" starts a segment
 *             below the first one (gate_central^2120-0 is of 2120, not of
 *             21200); a realm id or a <role>^<name> at another place owns
 *             nothing; agent, certs, packages and backups are reserved;
 *          4. a process of the user with a file open under the path is
 *             found, also by a path through a link to the store; a sibling
 *             with the same prefix is not the path.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <yunetas.h>
#include "store_path.h"

#define APP     "test_store_path"

PRIVATE int global_result = 0;
PRIVATE char store[PATH_MAX];

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void check(BOOL ok, const char *name)
{
    if(ok) {
        printf("ok   %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        global_result += -1;
    }
}

/***************************************************************************
 *  resolve: the path it gives, or NULL (and its comment freed)
 ***************************************************************************/
PRIVATE BOOL resolves_to(const char *path, int min_depth, const char *rel_expected)
{
    char bf[PATH_MAX];
    json_t *jn_comment = NULL;
    char *r = store_path_resolve(bf, sizeof(bf), store, path, min_depth, &jn_comment);
    JSON_DECREF(jn_comment)
    if(!rel_expected) {
        return r == NULL;
    }
    char expected[PATH_MAX];
    build_path(expected, sizeof(expected), store, rel_expected, NULL);
    return r && strcmp(r, expected) == 0;
}

PRIVATE int walk(const char *rel)
{
    char abs_path[PATH_MAX];
    build_path(abs_path, sizeof(abs_path), store, rel, NULL);
    json_t *jn_comment = NULL;
    int r = store_path_walk(store, abs_path, &jn_comment);
    JSON_DECREF(jn_comment)
    return r;
}

/***************************************************************************
 *  The ids of the owners of a path, joined by ','
 ***************************************************************************/
PRIVATE BOOL owners_are(json_t *jn_yunos, json_t *jn_realm_owners, const char *rel, const char *expected)
{
    json_t *jn_owners = store_path_owners(rel, jn_yunos, jn_realm_owners);
    char bf[256] = "";
    size_t idx;
    json_t *jn_owner;
    json_array_foreach(jn_owners, idx, jn_owner) {
        size_t l = strlen(bf);
        snprintf(bf + l, sizeof(bf) - l, "%s%s", l? "," : "",
            json_string_value(json_object_get(jn_owner, "id")));
    }
    JSON_DECREF(jn_owners)
    BOOL ok = strcmp(bf, expected) == 0;
    if(!ok) {
        printf("     owners of %s: '%s', expected '%s'\n", rel, bf, expected);
    }
    return ok;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void test_resolve(void)
{
    char abs_in[PATH_MAX];
    build_path(abs_in, sizeof(abs_in), store, "db/topic", NULL);

    check(resolves_to("db/topic", 2, "db/topic"), "relative to the store");
    check(resolves_to(abs_in, 2, "db/topic"), "absolute inside the store");
    check(resolves_to("db/topic/", 2, "db/topic"), "a trailing slash names the same directory");
    check(resolves_to("/etc/passwd/x", 2, NULL), "absolute outside the store: refused");
    check(resolves_to("db", 2, NULL), "one level only: refused");
    check(resolves_to("db/../certs", 2, NULL), "a segment '..': refused");
    check(resolves_to("db/./x", 2, NULL), "a segment '.': refused");
    check(resolves_to("db//x", 2, NULL), "an empty segment: refused");
    check(resolves_to("", 2, NULL), "an empty path: refused");
}

PRIVATE void test_walk(void)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), store, "db/owner/realm1/tracks", NULL);
    mkrdir(path, 0700);
    build_path(path, sizeof(path), store, "db/link", NULL);
    if(symlink("/tmp", path) < 0) {
        printf("FAIL cannot make a symbolic link\n");
        global_result += -1;
    }
    build_path(path, sizeof(path), store, "db/file", NULL);
    FILE *fp = fopen(path, "w");
    if(fp) {
        fclose(fp);
    }

    check(walk("db/owner/realm1/tracks") == 0, "walk: directories all the way");
    check(walk("db/owner/nothing/x") == 1, "walk: a path that is not there");
    check(walk("db/link/x") < 0, "walk: a symbolic link on the way is refused");
    check(walk("db/link") < 0, "walk: the path itself a symbolic link is refused");
    check(walk("db/file/x") < 0, "walk: a file on the way is refused");
}

PRIVATE void test_owners(void)
{
    json_t *jn_yunos = json_pack("[{s:s, s:[s], s:s, s:s}, {s:s, s:[s], s:s, s:s}, {s:s, s:s, s:s, s:s}]",
        "id", "5120", "realm_id", "realm1", "yuno_role", "db_tracks", "yuno_name", "5120",
        "id", "2120", "realm_id", "realm1", "yuno_role", "gate_central", "yuno_name", "2120",
        "id", "7000", "realm_id", "realms^realm2^yunos", "yuno_role", "other", "yuno_name", "7000"
    );
    json_t *jn_realm_owners = json_pack("{s:s, s:s}", "realm1", "owner", "realm2", "owner2");
    check(owners_are(jn_yunos, jn_realm_owners, "db/owner/realm1/tracks/raw_tracks", "5120,2120"),
        "the yunos of the realm own its stores: <service>/<owner>/<realm_id>");
    check(owners_are(jn_yunos, jn_realm_owners, "queues/gate_msgs2/gate_central^2120-0", "2120"),
        "a yuno owns the segment that starts with its <role>^<name>");
    check(owners_are(jn_yunos, jn_realm_owners, "queues/gate_msgs2/gate_central^21200-0", ""),
        "gate_central^21200 is not of gate_central^2120");
    check(owners_are(jn_yunos, jn_realm_owners, "db/owner2/realm2/x", "7000"),
        "a realm written as realms^<id>^yunos");
    check(owners_are(jn_yunos, jn_realm_owners, "db/owner/realm10/x", ""), "realm10 is not realm1");
    check(owners_are(jn_yunos, jn_realm_owners, "db/other_owner/realm1/x", ""),
        "the realm with another owner in the path: nobody");
    check(owners_are(jn_yunos, jn_realm_owners, "db/x/owner/realm1", ""),
        "the realm id at another place than the third segment: nobody");
    check(owners_are(jn_yunos, jn_realm_owners, "realm1/x/y", ""),
        "the realm id as the first segment: nobody");
    check(owners_are(jn_yunos, jn_realm_owners, "gate_central^2120-0/x", ""),
        "a <role>^<name> as the first segment: nobody");
    check(owners_are(jn_yunos, NULL, "db/owner/realm1/tracks", ""),
        "no owners of the realms known: no realm store is anybody's");
    check(store_path_is_reserved("certs/private") && store_path_is_reserved("agent/x") &&
        store_path_is_reserved("packages/y") && store_path_is_reserved("backups/z"),
        "agent, certs, packages and backups are reserved");
    check(!store_path_is_reserved("certsx/y") && !store_path_is_reserved("queues/q"),
        "certsx and queues are not reserved");
    JSON_DECREF(jn_realm_owners)
    JSON_DECREF(jn_yunos)
}

PRIVATE void test_open_by(void)
{
    char dir[PATH_MAX], sibling[PATH_MAX], file[PATH_MAX];
    build_path(dir, sizeof(dir), store, "db/owner/realm1/tracks", NULL);
    build_path(sibling, sizeof(sibling), store, "db/owner/realm1/tracks2", NULL);
    mkrdir(sibling, 0700);
    build_path(file, sizeof(file), dir, "data.bin", NULL);
    int fd = open(file, O_CREAT|O_RDWR, 0600);

    json_t *jn_open = store_path_open_by("/proc", geteuid(), dir);
    BOOL found = FALSE;
    size_t idx;
    json_t *jn;
    json_array_foreach(jn_open, idx, jn) {
        if(json_integer_value(json_object_get(jn, "pid")) == getpid()) {
            found = TRUE;
        }
    }
    check(found, "a process with a file open under the path is found");
    JSON_DECREF(jn_open)

    /*
     *  The store is a link to another place
     */
    char link[PATH_MAX], linked[PATH_MAX];
    int len = snprintf(link, sizeof(link), "%s-link", store);
    check(len > 0 && len < (int)sizeof(link), "the path of the link fits");
    unlink(link);
    check(symlink(store, link) == 0, "a link to the store");
    build_path(linked, sizeof(linked), link, "db/owner/realm1/tracks", NULL);
    jn_open = store_path_open_by("/proc", geteuid(), linked);
    found = FALSE;
    json_array_foreach(jn_open, idx, jn) {
        if(json_integer_value(json_object_get(jn, "pid")) == getpid()) {
            found = TRUE;
        }
    }
    check(found, "the same process is found by a path through a link");
    JSON_DECREF(jn_open)
    unlink(link);

    jn_open = store_path_open_by("/proc", geteuid(), sibling);
    check(jn_open && json_array_size(jn_open) == 0, "a sibling with the same prefix is not the path");
    JSON_DECREF(jn_open)

    if(fd >= 0) {
        close(fd);
    }
    jn_open = store_path_open_by("/proc", geteuid(), dir);
    found = FALSE;
    json_array_foreach(jn_open, idx, jn) {
        if(json_integer_value(json_object_get(jn, "pid")) == getpid()) {
            found = TRUE;
        }
    }
    check(!found, "closed: not found any more");
    JSON_DECREF(jn_open)
}

/***************************************************************************
 *
 ***************************************************************************/
int main(int argc, char *argv[])
{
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

    gobj_log_add_handler("stdout", "stdout", LOG_OPT_UP_WARNING, 0);

    snprintf(store, sizeof(store), "/tmp/%s.XXXXXX", APP);
    if(!mkdtemp(store)) {
        printf("FAIL cannot make a temporary directory\n");
        return test_exit_code(-1);
    }

    test_resolve();
    test_walk();
    test_owners();
    test_open_by();

    rmrdir(store);
    gobj_end();

    int result = global_result;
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
