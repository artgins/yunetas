/****************************************************************************
 *          test_c_tranger_command_records.c
 *
 *  `max_command_records` of C_TRANGER: the records ONE command of a peer
 *  makes the tranger read. A command runs whole inside the loop of the
 *  yuno and every record it reads is a json held until the answer is sent,
 *  so up to 7.33.0 one `open-list` or one `get-page` of a peer with `read`
 *  held the yuno and its memory for as long as the topic was big (measured:
 *  4 s and 2.2 GB for a million records of 170 bytes).
 *
 *  A C_TRANGER with max_command_records=5, over a topic with keys A (4
 *  records), B (4) and C (5):
 *
 *      - get-page of a peer with limit=6 is refused before anything is
 *        read, with a WARNING; limit=5 is a page. Not cut down to the
 *        maximum: a client that computes its next from_rowid with the
 *        limit it asked would skip the rows not sent;
 *      - a one-shot open-list of a peer (return_data) that matches 4, or 5,
 *        is answered; one that matches more is refused whole (nothing
 *        partial), with a WARNING, having read 6 records and no more;
 *      - the history of a live list of a peer is bounded the same way, and
 *        a refused list leaves nothing open in the topic;
 *      - a live list that reaches the maximum with its appends keeps no
 *        records from then on, said ONCE; get-list-data is refused; its
 *        appends are still published;
 *      - the same commands of C code of the yuno (no `__username__`) are
 *        not bounded.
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

#define APP         "test_c_tranger_command_records"

#define DATABASE    "tr_c_tranger_command_records"
#define TOPIC_NAME  "topic_records"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000
#define MAX_RECORDS 5
#define PEER_USER   "peer@test"

#define PAGE_REFUSED    "page of more records than max_command_records, refused"
#define LIST_REFUSED    "list of more records than max_command_records, refused"
#define LIST_DROPPED    "live list past max_command_records: its records are no longer kept, its appends are still published"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE int g_rt_live = 0;      /*  publishes carrying rt_id "lstLive"  */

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
PRIVATE json_t *as_peer(json_t *kw)  // kw owned, returned
{
    json_object_set_new(kw, "__username__", json_string(PEER_USER));
    return kw;
}

/*
 *  The refusals of a peer are WARNINGs, counted by their message
 */
PRIVATE int g_page_refused = 0;
PRIVATE int g_list_refused = 0;
PRIVATE int g_list_dropped = 0;

PRIVATE int count_refusals(void *h, int priority, const char *bf, size_t len)
{
    if(strstr(bf, PAGE_REFUSED)) {
        g_page_refused++;
    }
    if(strstr(bf, LIST_REFUSED)) {
        g_list_refused++;
    }
    if(strstr(bf, LIST_DROPPED)) {
        g_list_dropped++;
    }
    return 0;
}

PRIVATE int append_one(json_t *tranger, const char *key, uint64_t t)
{
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, t, 0, &md,
        json_pack("{s:s, s:I, s:s}", "id", key, "tm", (json_int_t)t, "content", "x"));
}

PRIVATE size_t topic_handles(json_t *tranger, const char *band)
{
    return json_array_size(json_object_get(tranger2_topic(tranger, TOPIC_NAME), band));
}

/***************************************************************
 *  Probe gclass: counts the EV_TRANGER_RECORD_ADDED of the live list
 ***************************************************************/
GOBJ_DEFINE_GCLASS(C_RECORDS_PROBE);

PRIVATE int ac_rt_added(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(strcmp(kw_get_str(gobj, kw, "rt_id", "", 0), "lstLive")==0) {
        g_rt_live++;
    }
    KW_DECREF(kw)
    return 0;
}

PRIVATE sdata_desc_t probe_attrs[] = {
SDATA_END()
};

PRIVATE const GMETHODS probe_gmt = {0};

PRIVATE int register_probe(void)
{
    ev_action_t st_idle[] = {
        {EV_TRANGER_RECORD_ADDED, ac_rt_added, 0},
        {0, 0, 0}
    };
    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };
    event_type_t event_types[] = {
        {EV_TRANGER_RECORD_ADDED, EVF_PUBLIC_EVENT},
        {0, 0}
    };
    hgclass gc = gclass_create(
        C_RECORDS_PROBE, event_types, states, &probe_gmt,
        0, probe_attrs, 0, 0, 0, 0, 0
    );
    return gc ? 0 : -1;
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

    if(register_c_tranger() != 0 || register_probe() != 0) {
        printf("%s: FAIL (register gclasses)\n", APP);
        return -1;
    }

    /*-------------------------------------------------*
     *      The C_TRANGER, with its maximum, and the topic
     *-------------------------------------------------*/
    set_expected_results("command records: setup", NULL, NULL, NULL, 1);
    hgobj yuno = gobj_create_yuno(
        "tranger",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i, s:i}",
            "path", path_root,
            "database", DATABASE,
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK,
            "max_command_records", MAX_RECORDS
        )
    );
    if(!yuno) {
        printf("%s: FAIL (gobj_create_yuno)\n", APP);
        return -1;
    }
    hgobj probe = gobj_create("probe", C_RECORDS_PROBE, 0, yuno);
    if(!probe) {
        printf("%s: FAIL (probe create)\n", APP);
        return -1;
    }
    gobj_subscribe_event(yuno, EV_TRANGER_RECORD_ADDED, 0, probe);

    json_t *tranger = gobj_read_pointer_attr(yuno, "tranger");
    if(!tranger || !tranger2_create_topic(
            tranger, TOPIC_NAME, "id", "tm",
            json_pack("{s:s}", "filename_mask", "%Y-%m-%d"),
            sf_string_key,
            json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
            0)) {
        printf("%s: FAIL (topic)\n", APP);
        return -1;
    }
    for(int i = 0; i < 4; i++) {
        append_one(tranger, "A", BASE_T + (uint64_t)i);
        append_one(tranger, "B", BASE_T + (uint64_t)i);
    }
    for(int i = 0; i < MAX_RECORDS; i++) {
        append_one(tranger, "C", BASE_T + (uint64_t)i);
    }
    check_int("max_command_records, as configured",
        gobj_read_integer_attr(yuno, "max_command_records"), MAX_RECORDS);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      get-page
     *-------------------------------------------------*/
    set_expected_results("command records: a page of a peer", NULL, NULL, NULL, 1);
    r = gobj_command(yuno, "open-iterator",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "topic_name", TOPIC_NAME, "rkey", ".*", "iterator_id", "itAll")), yuno);
    check_int("open-iterator of every key", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)
    r = gobj_command(yuno, "open-iterator",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "topic_name", TOPIC_NAME, "key", "C", "iterator_id", "itC")), yuno);
    check_int("open-iterator of one key", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)

    r = gobj_command(yuno, "get-page",
        as_peer(json_pack("{s:s, s:i, s:i}",
            "iterator_id", "itAll", "from_rowid", 1, "limit", MAX_RECORDS + 1)), yuno);
    check_int("a peer's page above the maximum: refused", kw_get_int(0, r, "result", -999, 0), -1);
    check_bool("it names the attribute",
        strstr(kw_get_str(0, r, "comment", "", 0), "max_command_records") != NULL, TRUE);
    check_bool("and answers no data", kw_get_dict_value(0, r, "data`data", 0, 0) == NULL, TRUE);
    JSON_DECREF(r)
    r = gobj_command(yuno, "get-page",
        as_peer(json_pack("{s:s, s:i, s:I}",
            "iterator_id", "itC", "from_rowid", 1, "limit", (json_int_t)2000000000)), yuno);
    check_int("a peer's huge page of one key: refused", kw_get_int(0, r, "result", -999, 0), -1);
    JSON_DECREF(r)

    r = gobj_command(yuno, "get-page",
        as_peer(json_pack("{s:s, s:i, s:i}",
            "iterator_id", "itAll", "from_rowid", 1, "limit", MAX_RECORDS)), yuno);
    check_int("a peer's page of the maximum", kw_get_int(0, r, "result", -999, 0), 0);
    check_int("its records", json_array_size(kw_get_list(0, r, "data`data", 0, 0)), MAX_RECORDS);
    check_int("the total, to page the rest", kw_get_int(0, r, "data`total_rows", -1, 0), 13);
    check_int("the pages", kw_get_int(0, r, "data`pages", -1, 0), 3);
    JSON_DECREF(r)
    r = gobj_command(yuno, "get-page",
        as_peer(json_pack("{s:s, s:i, s:i}",
            "iterator_id", "itAll", "from_rowid", 11, "limit", MAX_RECORDS)), yuno);
    check_int("its last page", json_array_size(kw_get_list(0, r, "data`data", 0, 0)), 3);
    JSON_DECREF(r)
    r = gobj_command(yuno, "get-page",
        as_peer(json_pack("{s:s, s:i}", "iterator_id", "itAll", "from_rowid", 1)), yuno);
    check_int("a peer's page with no limit said (100): refused",
        kw_get_int(0, r, "result", -999, 0), -1);
    JSON_DECREF(r)

    /*  C code of the yuno: not bounded  */
    r = gobj_command(yuno, "get-page",
        json_pack("{s:s, s:i, s:i}", "iterator_id", "itAll", "from_rowid", 1, "limit", 1000), yuno);
    check_int("a page of C code above the maximum", kw_get_int(0, r, "result", -999, 0), 0);
    check_int("every record", json_array_size(kw_get_list(0, r, "data`data", 0, 0)), 13);
    JSON_DECREF(r)
    check_int("each refused page is said, a WARNING", g_page_refused, 3);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      A one-shot list
     *-------------------------------------------------*/
    set_expected_results("command records: a one-shot list of a peer", NULL, NULL, NULL, 1);
    r = gobj_command(yuno, "open-list",
        as_peer(json_pack("{s:s, s:s, s:s, s:b}",
            "list_id", "one1", "topic_name", TOPIC_NAME, "key", "A", "return_data", 1)), yuno);
    check_int("a peer's one-shot list under the maximum", kw_get_int(0, r, "result", -999, 0), 0);
    check_int("its 4 records", json_array_size(kw_get_list(0, r, "data", 0, 0)), 4);
    JSON_DECREF(r)
    r = gobj_command(yuno, "open-list",
        as_peer(json_pack("{s:s, s:s, s:s, s:b}",
            "list_id", "one2", "topic_name", TOPIC_NAME, "key", "C", "return_data", 1)), yuno);
    check_int("a peer's one-shot list of the maximum", kw_get_int(0, r, "result", -999, 0), 0);
    check_int("its 5 records", json_array_size(kw_get_list(0, r, "data", 0, 0)), MAX_RECORDS);
    JSON_DECREF(r)
    r = gobj_command(yuno, "open-list",
        as_peer(json_pack("{s:s, s:s, s:b}",
            "list_id", "one3", "topic_name", TOPIC_NAME, "return_data", 1)), yuno);
    check_int("a peer's one-shot list of the whole topic: refused",
        kw_get_int(0, r, "result", -999, 0), -1);
    check_bool("it names the attribute",
        strstr(kw_get_str(0, r, "comment", "", 0), "max_command_records") != NULL, TRUE);
    check_bool("and the commands that page",
        strstr(kw_get_str(0, r, "comment", "", 0), "get-page") != NULL, TRUE);
    check_bool("nothing partial is answered", json_array_size(kw_get_list(0, r, "data", 0, 0)) == 0, TRUE);
    JSON_DECREF(r)
    r = gobj_command(yuno, "open-list",
        as_peer(json_pack("{s:s, s:s, s:s, s:b, s:b}",
            "list_id", "one4", "topic_name", TOPIC_NAME, "rkey", "^(B|C)$",
            "return_data", 1, "only_md", 1)), yuno);
    check_int("a peer's one-shot list of two keys, only_md: refused",
        kw_get_int(0, r, "result", -999, 0), -1);
    JSON_DECREF(r)
    r = gobj_command(yuno, "open-list",
        as_peer(json_pack("{s:s, s:s, s:s, s:b, s:i}",
            "list_id", "one5", "topic_name", TOPIC_NAME, "rkey", "^(B|C)$",
            "return_data", 1, "from_rowid", -2)), yuno);
    check_int("the same list narrowed to the last 2 rows of each key",
        kw_get_int(0, r, "result", -999, 0), 0);
    check_int("its 4 records", json_array_size(kw_get_list(0, r, "data", 0, 0)), 4);
    JSON_DECREF(r)
    check_int("no iterator is left open", topic_handles(tranger, "iterators"), 1);  // itC

    r = gobj_command(yuno, "open-list",
        json_pack("{s:s, s:s, s:b}",
            "list_id", "one6", "topic_name", TOPIC_NAME, "return_data", 1), yuno);
    check_int("a one-shot list of C code of the whole topic", kw_get_int(0, r, "result", -999, 0), 0);
    check_int("every record", json_array_size(kw_get_list(0, r, "data", 0, 0)), 13);
    JSON_DECREF(r)
    check_int("each refused list is said, a WARNING", g_list_refused, 2);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      A live list
     *-------------------------------------------------*/
    size_t lists_before = topic_handles(tranger, "lists");
    set_expected_results("command records: the history of a live list of a peer", NULL, NULL, NULL, 1);
    r = gobj_command(yuno, "open-list",
        as_peer(json_pack("{s:s, s:s}", "list_id", "lstAll", "topic_name", TOPIC_NAME)), yuno);
    check_int("a peer's live list of the whole topic: refused",
        kw_get_int(0, r, "result", -999, 0), -1);
    check_bool("it names the attribute",
        strstr(kw_get_str(0, r, "comment", "", 0), "max_command_records") != NULL, TRUE);
    JSON_DECREF(r)
    check_int("no feed of it is left in the topic", topic_handles(tranger, "lists"), lists_before);
    r = gobj_command(yuno, "get-list-data",
        as_peer(json_pack("{s:s}", "list_id", "lstAll")), yuno);
    check_bool("the list is not there",
        strstr(kw_get_str(0, r, "comment", "", 0), "List not found") != NULL, TRUE);
    JSON_DECREF(r)

    r = gobj_command(yuno, "open-list",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "list_id", "lstLive", "topic_name", TOPIC_NAME, "key", "A")), yuno);
    check_int("a peer's live list under the maximum", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)
    r = gobj_command(yuno, "get-list-data",
        as_peer(json_pack("{s:s}", "list_id", "lstLive")), yuno);
    check_int("its history", json_array_size(kw_get_list(0, r, "data", 0, 0)), 4);
    JSON_DECREF(r)
    check_int("the refused list is said, a WARNING", g_list_refused, 3);
    global_result += test_json(NULL);

    set_expected_results("command records: the appends of a live list of a peer", NULL, NULL, NULL, 1);
    g_rt_live = 0;
    append_one(tranger, "A", BASE_T + 10);
    r = gobj_command(yuno, "get-list-data",
        as_peer(json_pack("{s:s}", "list_id", "lstLive")), yuno);
    check_int("an append up to the maximum is kept", kw_get_int(0, r, "result", -999, 0), 0);
    check_int("its 5 records", json_array_size(kw_get_list(0, r, "data", 0, 0)), MAX_RECORDS);
    json_t *held = json_incref(kw_get_list(0, r, "data", 0, 0));   // an answer on its way
    JSON_DECREF(r)

    check_int("nothing said yet", g_list_dropped, 0);
    append_one(tranger, "A", BASE_T + 11);  /*  past the maximum  */
    append_one(tranger, "A", BASE_T + 12);
    append_one(tranger, "A", BASE_T + 13);
    check_int("said ONCE, a WARNING", g_list_dropped, 1);
    check_int("every append is still published", g_rt_live, 4);
    check_int("an answer already given keeps its records", json_array_size(held), MAX_RECORDS);
    JSON_DECREF(held)
    r = gobj_command(yuno, "get-list-data",
        as_peer(json_pack("{s:s}", "list_id", "lstLive")), yuno);
    check_int("get-list-data of a list past the maximum: refused",
        kw_get_int(0, r, "result", -999, 0), -1);
    check_bool("it names the attribute",
        strstr(kw_get_str(0, r, "comment", "", 0), "max_command_records") != NULL, TRUE);
    check_bool("no data", json_array_size(kw_get_list(0, r, "data", 0, 0)) == 0, TRUE);
    JSON_DECREF(r)
    check_int("the list keeps no record",
        json_array_size(json_object_get(
            tranger2_get_rt_mem_by_id(tranger, TOPIC_NAME,
                kw_get_str(0, json_array_get(json_object_get(tranger2_topic(tranger, TOPIC_NAME), "lists"),
                    topic_handles(tranger, "lists") - 1), "id", "", 0),
                gobj_name(yuno)),
            "data")), 0);
    r = gobj_command(yuno, "close-list",
        as_peer(json_pack("{s:s}", "list_id", "lstLive")), yuno);
    check_int("close-list", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)
    check_int("its feed left the topic", topic_handles(tranger, "lists"), lists_before);
    global_result += test_json(NULL);

    /*  C code of the yuno: not bounded  */
    set_expected_results("command records: a live list of C code", NULL, NULL, NULL, 1);
    r = gobj_command(yuno, "open-list",
        json_pack("{s:s, s:s}", "list_id", "lstC", "topic_name", TOPIC_NAME), yuno);
    check_int("a live list of C code of the whole topic", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)
    append_one(tranger, "B", BASE_T + 10);
    r = gobj_command(yuno, "get-list-data", json_pack("{s:s}", "list_id", "lstC"), yuno);
    check_int("its history and its append", json_array_size(kw_get_list(0, r, "data", 0, 0)), 18);
    JSON_DECREF(r)
    r = gobj_command(yuno, "close-list", json_pack("{s:s}", "list_id", "lstC"), yuno);
    JSON_DECREF(r)
    const char *its[] = {"itAll", "itC"};
    for(int i = 0; i < 2; i++) {
        r = gobj_command(yuno, "close-iterator",
            as_peer(json_pack("{s:s}", "iterator_id", its[i])), yuno);
        check_int("close-iterator", kw_get_int(0, r, "result", -999, 0), 0);
        JSON_DECREF(r)
    }
    check_int("C code was refused nothing: pages", g_page_refused, 3);
    check_int("C code was refused nothing: lists", g_list_refused, 3);
    check_int("C code's list dropped nothing", g_list_dropped, 1);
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
