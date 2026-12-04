/****************************************************************************
 *          test_c_tranger_owner_handles.c
 *
 *  `max_owner_handles` of C_TRANGER: the handles (live lists, iterators and
 *  realtime feeds, counted together) ONE owner holds open at a time through
 *  the commands of a peer. A handle is not free -- an iterator keeps its row
 *  index, a live list every record it collects, a feed is asked at every
 *  append of its topic, and on a replica it is a directory of the store and
 *  an inotify instance -- and up to 7.33.0 a peer with `read` opened as many
 *  as it wanted; the ones opened through the agent's relay are closed by
 *  nobody when the operator's session ends.
 *
 *  A C_TRANGER with max_owner_handles=3, and two users of one channel (the
 *  owner of a handle is the channel the command came by and its user):
 *
 *      - alice opens an iterator, a feed and a live list: her three;
 *      - her fourth -- an iterator, a feed, a live list -- is refused, with
 *        a WARNING, and nothing of it is left open in the topic;
 *      - her one-shot list (return_data) is answered: it leaves nothing open;
 *      - bob, another owner, opens his own;
 *      - alice closes one, and opens another;
 *      - only the handles that are ALIVE count: bob fills his three on a
 *        second topic, the topic is closed (its handles go with it), and
 *        bob opens again;
 *      - C code of the yuno (no `__username__`) is not bounded.
 *
 *  The C_TRANGER gobj is the yuno, as in test_c_tranger.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>

#include <yunetas.h>
#include <testing.h>

#define APP         "test_c_tranger_owner_handles"

#define DATABASE    "tr_c_tranger_owner_handles"
#define TOPIC_NAME  "topic_handles"
#define TOPIC_GONE  "topic_gone"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000
#define MAX_HANDLES 3

#define OPEN_REFUSED    "owner with max_owner_handles handles open, one more refused"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;

PRIVATE BOOL test_authz_checker(hgobj gobj, const char *authz, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return TRUE;
}

/***************************************************************
 *              Check helpers
 ***************************************************************/
PRIVATE void check_int(const char *name, json_int_t got, json_int_t expected)
{
    if(got != expected) {
        printf("FAIL %-60s got %lld expected %lld\n",
            name, (long long)got, (long long)expected);
        global_result += -1;
    } else {
        printf("ok   %-60s (%lld)\n", name, (long long)got);
    }
}

PRIVATE void check_bool(const char *name, BOOL got, BOOL expected)
{
    if((got?1:0) != (expected?1:0)) {
        printf("FAIL %-60s got %s expected %s\n",
            name, got?"TRUE":"FALSE", expected?"TRUE":"FALSE");
        global_result += -1;
    } else {
        printf("ok   %-60s (%s)\n", name, got?"TRUE":"FALSE");
    }
}

/*  The kw of a command as C_IEVENT_SRV delivers it from a peer: with the
 *  `__username__` it stamps  */
PRIVATE json_t *as_user(const char *user, json_t *kw)  // kw owned, returned
{
    json_object_set_new(kw, "__username__", json_string(user));
    return kw;
}

/*
 *  The refusals of a peer are WARNINGs, counted by their message
 */
PRIVATE int g_open_refused = 0;

PRIVATE int count_refusals(void *h, int priority, const char *bf, size_t len)
{
    if(strstr(bf, OPEN_REFUSED)) {
        g_open_refused++;
    }
    return 0;
}

PRIVATE size_t topic_handles(json_t *tranger, const char *topic_name, const char *band)
{
    return json_array_size(json_object_get(tranger2_topic(tranger, topic_name), band));
}

PRIVATE int create_topic(json_t *tranger, const char *topic_name)
{
    if(!tranger2_create_topic(
            tranger, topic_name, "id", "tm",
            json_pack("{s:s}", "filename_mask", "%Y-%m-%d"),
            sf_string_key,
            json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
            0)) {
        return -1;
    }
    for(int i = 0; i < 3; i++) {
        md2_record_ex_t md = {0};
        uint64_t t = BASE_T + (uint64_t)i;
        if(tranger2_append_record(tranger, topic_name, t, 0, &md,
                json_pack("{s:s, s:I, s:s}", "id", "A", "tm", (json_int_t)t, "content", "x")) < 0) {
            return -1;
        }
    }
    return 0;
}

/*  An open command of a user (or of C code, user NULL): its result  */
PRIVATE json_int_t open_handle(
    hgobj yuno,
    const char *user,
    const char *command,
    const char *id_name,
    const char *id,
    const char *topic_name,
    BOOL names_attr     // a refusal must name the attribute
)
{
    json_t *kw = json_pack("{s:s, s:s, s:s}", id_name, id, "topic_name", topic_name, "key", "A");
    if(user) {
        as_user(user, kw);
    }
    json_t *r = gobj_command(yuno, command, kw, yuno);
    json_int_t result = kw_get_int(0, r, "result", -999, 0);
    if(names_attr) {
        check_bool("the refusal names the attribute",
            strstr(kw_get_str(0, r, "comment", "", 0), "max_owner_handles") != NULL, TRUE);
    }
    JSON_DECREF(r)
    return result;
}

PRIVATE json_int_t close_handle(
    hgobj yuno,
    const char *user,
    const char *command,
    const char *id_name,
    const char *id
)
{
    json_t *kw = json_pack("{s:s}", id_name, id);
    if(user) {
        as_user(user, kw);
    }
    json_t *r = gobj_command(yuno, command, kw, yuno);
    json_int_t result = kw_get_int(0, r, "result", -999, 0);
    JSON_DECREF(r)
    return result;
}

/***************************************************************************
 *              Test
 ***************************************************************************/
PRIVATE int do_test(void)
{
    global_result = 0;
    json_t *r;

    const char *home = getenv("HOME");
    char path_root[PATH_MAX];
    char path_database[PATH_MAX];
    build_path(path_root, sizeof(path_root), home, "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    if(register_c_tranger() != 0) {
        printf("%s: FAIL (register gclasses)\n", APP);
        return -1;
    }

    /*-------------------------------------------------*
     *      The C_TRANGER, with its maximum, and the topics
     *-------------------------------------------------*/
    set_expected_results("owner handles: setup", NULL, NULL, NULL, 1);
    hgobj yuno = gobj_create_yuno(
        "tranger",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i, s:i}",
            "path", path_root,
            "database", DATABASE,
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK,
            "max_owner_handles", MAX_HANDLES
        )
    );
    if(!yuno) {
        printf("%s: FAIL (gobj_create_yuno)\n", APP);
        return -1;
    }
    json_t *tranger = gobj_read_pointer_attr(yuno, "tranger");
    if(!tranger || create_topic(tranger, TOPIC_NAME) < 0 || create_topic(tranger, TOPIC_GONE) < 0) {
        printf("%s: FAIL (topics)\n", APP);
        return -1;
    }
    check_int("max_owner_handles, as configured",
        gobj_read_integer_attr(yuno, "max_owner_handles"), MAX_HANDLES);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      The three of alice, and her fourth
     *-------------------------------------------------*/
    set_expected_results("owner handles: the handles of one owner", NULL, NULL, NULL, 1);
    check_int("alice: an iterator",
        open_handle(yuno, "alice", "open-iterator", "iterator_id", "itA1", TOPIC_NAME, FALSE), 0);
    check_int("alice: a feed",
        open_handle(yuno, "alice", "open-rt", "rt_id", "rtA1", TOPIC_NAME, FALSE), 0);
    check_int("alice: a live list",
        open_handle(yuno, "alice", "open-list", "list_id", "lstA1", TOPIC_NAME, FALSE), 0);

    size_t iterators_before = topic_handles(tranger, TOPIC_NAME, "iterators");
    size_t lists_before = topic_handles(tranger, TOPIC_NAME, "lists");
    check_int("alice: a fourth, an iterator: refused",
        open_handle(yuno, "alice", "open-iterator", "iterator_id", "itA2", TOPIC_NAME, TRUE), -1);
    check_int("alice: a fourth, a feed: refused",
        open_handle(yuno, "alice", "open-rt", "rt_id", "rtA2", TOPIC_NAME, TRUE), -1);
    check_int("alice: a fourth, a live list: refused",
        open_handle(yuno, "alice", "open-list", "list_id", "lstA2", TOPIC_NAME, TRUE), -1);
    check_int("each refusal is said, a WARNING", g_open_refused, 3);
    check_int("no iterator of them is left in the topic",
        topic_handles(tranger, TOPIC_NAME, "iterators"), iterators_before);
    check_int("no feed of them is left in the topic",
        topic_handles(tranger, TOPIC_NAME, "lists"), lists_before);

    r = gobj_command(yuno, "open-list",
        as_user("alice", json_pack("{s:s, s:s, s:s, s:b}",
            "list_id", "oneA", "topic_name", TOPIC_NAME, "key", "A", "return_data", 1)), yuno);
    check_int("alice: a one-shot list, which leaves nothing open", kw_get_int(0, r, "result", -999, 0), 0);
    check_int("its 3 records", json_array_size(kw_get_list(0, r, "data", 0, 0)), 3);
    JSON_DECREF(r)

    check_int("bob, another owner: an iterator",
        open_handle(yuno, "bob", "open-iterator", "iterator_id", "itB1", TOPIC_NAME, FALSE), 0);

    check_int("alice closes her iterator",
        close_handle(yuno, "alice", "close-iterator", "iterator_id", "itA1"), 0);
    check_int("alice: and opens another",
        open_handle(yuno, "alice", "open-iterator", "iterator_id", "itA2", TOPIC_NAME, FALSE), 0);
    check_int("alice: and no more",
        open_handle(yuno, "alice", "open-iterator", "iterator_id", "itA3", TOPIC_NAME, TRUE), -1);
    check_int("said again", g_open_refused, 4);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      Only the handles that are alive count
     *-------------------------------------------------*/
    set_expected_results("owner handles: a handle that went with its topic", NULL, NULL, NULL, 1);
    check_int("bob: an iterator on another topic",
        open_handle(yuno, "bob", "open-iterator", "iterator_id", "itB2", TOPIC_GONE, FALSE), 0);
    check_int("bob: a feed on it",
        open_handle(yuno, "bob", "open-rt", "rt_id", "rtB2", TOPIC_GONE, FALSE), 0);
    check_int("bob: his fourth: refused",
        open_handle(yuno, "bob", "open-iterator", "iterator_id", "itB3", TOPIC_NAME, TRUE), -1);
    check_int("said", g_open_refused, 5);
    tranger2_close_topic(tranger, TOPIC_GONE);
    check_int("bob, the topic of two of his closed: an iterator",
        open_handle(yuno, "bob", "open-iterator", "iterator_id", "itB3", TOPIC_NAME, FALSE), 0);
    check_int("bob: and another",
        open_handle(yuno, "bob", "open-rt", "rt_id", "rtB3", TOPIC_NAME, FALSE), 0);
    check_int("bob: and no more",
        open_handle(yuno, "bob", "open-rt", "rt_id", "rtB4", TOPIC_NAME, TRUE), -1);
    check_int("said", g_open_refused, 6);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      C code of the yuno: not bounded
     *-------------------------------------------------*/
    set_expected_results("owner handles: C code", NULL, NULL, NULL, 1);
    for(int i = 0; i < 2*MAX_HANDLES; i++) {
        char id[NAME_MAX];
        snprintf(id, sizeof(id), "itC%d", i);
        check_int("C code: an iterator",
            open_handle(yuno, NULL, "open-iterator", "iterator_id", id, TOPIC_NAME, FALSE), 0);
    }
    for(int i = 0; i < 2*MAX_HANDLES; i++) {
        char id[NAME_MAX];
        snprintf(id, sizeof(id), "itC%d", i);
        check_int("C code: closed", close_handle(yuno, NULL, "close-iterator", "iterator_id", id), 0);
    }
    check_int("C code was refused nothing", g_open_refused, 6);

    check_int("close", close_handle(yuno, "alice", "close-iterator", "iterator_id", "itA2"), 0);
    check_int("close", close_handle(yuno, "alice", "close-rt", "rt_id", "rtA1"), 0);
    check_int("close", close_handle(yuno, "alice", "close-list", "list_id", "lstA1"), 0);
    check_int("close", close_handle(yuno, "bob", "close-iterator", "iterator_id", "itB1"), 0);
    check_int("close", close_handle(yuno, "bob", "close-iterator", "iterator_id", "itB3"), 0);
    check_int("close", close_handle(yuno, "bob", "close-rt", "rt_id", "rtB3"), 0);
    global_result += test_json(NULL);

    return global_result;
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

    unsigned long memory_check_list[] = {0}; // WARNING: list ended with 0
    set_memory_check_list(memory_check_list);

    gobj_start_up(
        argc, argv,
        NULL,               // jn_global_settings
        NULL,               // persistent_attrs
        command_parser,     // global_command_parser (C_TRANGER has no mt_command_parser)
        NULL,               // global_stats_parser
        test_authz_checker, // global_authz_checker: every permission
        NULL                // global_authentication_parser
    );
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);

    /*
     *  Errors only: this test's yuno IS the C_TRANGER, so every answer that
     *  names the yuno warns that it has no `yuno_role_plus_name` (see
     *  test_c_tranger). The refusals of a peer are WARNINGs: counted by
     *  their message (count_refusals())
     */
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_ERROR, 0);
    gobj_log_register_handler("refusals", 0, count_refusals, 0);
    gobj_log_add_handler("count_refusals", "refusals", LOG_OPT_UP_WARNING, 0);

    int result = do_test();

    gobj_end();

    size_t leaked = get_cur_system_memory();
    if(leaked != 0) {
        printf("%s: FAIL system memory not free: %zu\n", APP, leaked);
        print_track_mem();
        result += -1;
    }

    printf("\n%s: %s\n", APP, result==0? "PASS" : "FAIL");
    return test_exit_code(result);
}
