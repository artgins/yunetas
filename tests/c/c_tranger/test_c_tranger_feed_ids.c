/****************************************************************************
 *          test_c_tranger_feed_ids.c
 *
 *  The id a PEER gives a feed of C_TRANGER (the rt_id of open-rt, the
 *  list_id of a live open-list) is not the id the tranger knows the feed
 *  by. A replica names a directory of the store after the id of a feed,
 *  `<topic>/disks/<id>/`, beside the feeds of every other follower of the
 *  store -- a treedb's among them, whose ids can be told from its names.
 *  Up to 7.33.0 the peer's id was that name: a peer with `read` that opened
 *  a feed with the id of another creator's held it, and its owner could not
 *  open it (and, with a loop, took the directory of another process: see
 *  timeranger2/test_rt_disk_id_in_use).
 *
 *  Now a peer's id goes behind a prefix it does not choose,
 *  `tranger-<role>^<name>-<service>-` (here, with no role: `tranger-<service>-`):
 *
 *      - on a REPLICA (a C_TRANGER service of the same store, master=0): a
 *        peer's feed and a peer's live list are the tranger's under the
 *        prefixed id, and not under the id the peer gave; a feed that C
 *        code opens afterwards with that very id is opened; the peer reads
 *        and closes its handles by its own id;
 *      - on the MASTER (the yuno): the same rule, and the `rt_id` of
 *        EV_TRANGER_RECORD_ADDED is the id the peer gave, for a feed and
 *        for a live list;
 *      - an id of a peer that does not fit in a directory entry behind the
 *        prefix is refused with a WARNING; the same id from C code is used
 *        as it is.
 *
 *  No loop: the replica makes no directory. The ids are what is checked.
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

#define APP         "test_c_tranger_feed_ids"

#define DATABASE    "tr_c_tranger_feed_ids"
#define TOPIC_NAME  "topic_feeds"
#define BASE_T      946684800   // 2000-01-01T00:00:00+0000
#define PEER_USER   "peer@test"

/*  The id of a feed of another creator, as a treedb names its own  */
#define OTHER_FEED  "treedb-other-C_NODE-node-treedb_other-users-id"

#define TOO_LONG    "feed id of a peer too long behind the prefix of the service, refused"

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE int g_rt_peer = 0;      /*  publishes carrying rt_id "rtM"  */
PRIVATE int g_rt_list = 0;      /*  publishes carrying rt_id "lstM"  */
PRIVATE int g_rt_other = 0;     /*  publishes carrying any other rt_id  */
PRIVATE int g_too_long = 0;

PRIVATE BOOL test_authz_checker(hgobj gobj, const char *authz, json_t *kw, hgobj src)
{
    KW_DECREF(kw)
    return TRUE;
}

PRIVATE int count_too_long(void *h, int priority, const char *bf, size_t len)
{
    if(strstr(bf, TOO_LONG)) {
        g_too_long++;
    }
    return 0;
}

PRIVATE int other_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list,
    json_int_t rowid,
    md2_record_ex_t *md_record,
    json_t *record
)
{
    JSON_DECREF(record)
    return 0;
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

/*  The id the tranger knows a peer's feed of `service` by. This test has
 *  no yuno role, so the prefix carries only the service  */
PRIVATE const char *peer_feed_id(hgobj service, const char *id, char *bf, size_t bfsize)
{
    snprintf(bf, bfsize, "tranger-%s-%s", gobj_name(service), id);
    return bf;
}

PRIVATE int append_one(json_t *tranger, const char *key, uint64_t t)
{
    md2_record_ex_t md = {0};
    return tranger2_append_record(tranger, TOPIC_NAME, t, 0, &md,
        json_pack("{s:s, s:I, s:s}", "id", key, "tm", (json_int_t)t, "content", "x"));
}

/***************************************************************
 *  Probe gclass: counts EV_TRANGER_RECORD_ADDED by its rt_id
 ***************************************************************/
GOBJ_DEFINE_GCLASS(C_FEED_PROBE);

PRIVATE int ac_rt_added(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    const char *rt_id = kw_get_str(gobj, kw, "rt_id", "", 0);
    if(strcmp(rt_id, "rtM")==0) {
        g_rt_peer++;
    } else if(strcmp(rt_id, "lstM")==0) {
        g_rt_list++;
    } else {
        g_rt_other++;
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
        C_FEED_PROBE, event_types, states, &probe_gmt,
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
    char bf[2*NAME_MAX];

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
     *      The master (the yuno), its topic, and a replica of the store
     *-------------------------------------------------*/
    set_expected_results("feed ids: setup", NULL, NULL, NULL, 1);
    hgobj yuno = gobj_create_yuno(
        "tranger",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root,
            "database", DATABASE,
            "master", 1,
            "on_critical_error", LOG_OPT_TRACE_STACK
        )
    );
    if(!yuno) {
        printf("%s: FAIL (gobj_create_yuno)\n", APP);
        return -1;
    }
    json_t *tm = gobj_read_pointer_attr(yuno, "tranger");
    if(!tm || !tranger2_create_topic(
            tm, TOPIC_NAME, "id", "tm",
            json_pack("{s:s}", "filename_mask", "%Y-%m-%d"),
            sf_string_key,
            json_pack("{s:s, s:I, s:s}", "id", "", "tm", (json_int_t)0, "content", ""),
            0)) {
        printf("%s: FAIL (topic)\n", APP);
        return -1;
    }
    append_one(tm, "A", BASE_T);
    append_one(tm, "A", BASE_T + 1);

    hgobj probe = gobj_create("probe", C_FEED_PROBE, 0, yuno);
    hgobj replica = gobj_create_service(
        "replica",
        C_TRANGER,
        json_pack("{s:s, s:s, s:b, s:i}",
            "path", path_root,
            "database", DATABASE,
            "master", 0,
            "on_critical_error", LOG_OPT_TRACE_STACK
        ),
        yuno
    );
    if(!probe || !replica) {
        printf("%s: FAIL (probe or replica)\n", APP);
        return -1;
    }
    gobj_subscribe_event(yuno, EV_TRANGER_RECORD_ADDED, 0, probe);
    json_t *tr = gobj_read_pointer_attr(replica, "tranger");
    check_bool("the service is a replica", gobj_read_bool_attr(replica, "master"), FALSE);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      The replica: the feeds of a peer
     *-------------------------------------------------*/
    set_expected_results("feed ids: a peer's feeds on a replica", NULL, NULL, NULL, 1);
    r = gobj_command(replica, "open-rt",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "rt_id", OTHER_FEED, "topic_name", TOPIC_NAME, "key", "A")), yuno);
    check_int("a peer's open-rt with the id of another creator's feed",
        kw_get_int(0, r, "result", -999, 0), 0);
    check_bool("the answer names the id the peer gave",
        strstr(kw_get_str(0, r, "comment", "", 0), "'" OTHER_FEED "'") != NULL, TRUE);
    JSON_DECREF(r)
    check_bool("the tranger has no feed of the service by the id the peer gave",
        tranger2_get_rt_disk_by_id(tr, TOPIC_NAME, OTHER_FEED, gobj_name(replica)) == NULL, TRUE);
    check_bool("it has it behind the prefix of the service",
        tranger2_get_rt_disk_by_id(tr, TOPIC_NAME,
            peer_feed_id(replica, OTHER_FEED, bf, sizeof(bf)), gobj_name(replica)) != NULL, TRUE);

    /*  The creator that owns that id opens its feed  */
    json_t *other = tranger2_open_rt_disk(
        tr, TOPIC_NAME, "", NULL, other_record_callback, OTHER_FEED, "treedb", NULL
    );
    check_bool("the owner of the id opens its feed", other != NULL, TRUE);
    if(other) {
        tranger2_close_rt_disk(tr, other);
    }

    r = gobj_command(replica, "open-rt",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "rt_id", OTHER_FEED, "topic_name", TOPIC_NAME, "key", "A")), yuno);
    check_int("the peer's id twice: already open", kw_get_int(0, r, "result", -999, 0), -1);
    check_bool("said with the id the peer gave",
        strstr(kw_get_str(0, r, "comment", "", 0), "already open: '" OTHER_FEED "'") != NULL, TRUE);
    JSON_DECREF(r)

    r = gobj_command(replica, "open-list",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "list_id", "lstR", "topic_name", TOPIC_NAME, "key", "A")), yuno);
    check_int("a peer's live list on the replica", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)
    check_bool("its feed is not the tranger's by the id the peer gave",
        tranger2_get_rt_disk_by_id(tr, TOPIC_NAME, "lstR", gobj_name(replica)) == NULL, TRUE);
    check_bool("it is behind the prefix of the service",
        tranger2_get_rt_disk_by_id(tr, TOPIC_NAME,
            peer_feed_id(replica, "lstR", bf, sizeof(bf)), gobj_name(replica)) != NULL, TRUE);
    r = gobj_command(replica, "get-list-data",
        as_peer(json_pack("{s:s}", "list_id", "lstR")), yuno);
    check_int("the peer reads its list by its own id", kw_get_int(0, r, "result", -999, 0), 0);
    check_int("its history", json_array_size(kw_get_list(0, r, "data", 0, 0)), 2);
    JSON_DECREF(r)
    r = gobj_command(replica, "close-list",
        as_peer(json_pack("{s:s}", "list_id", "lstR")), yuno);
    check_bool("and closes it",
        strstr(kw_get_str(0, r, "comment", "", 0), "List closed: 'lstR'") != NULL, TRUE);
    JSON_DECREF(r)
    r = gobj_command(replica, "close-rt",
        as_peer(json_pack("{s:s}", "rt_id", OTHER_FEED)), yuno);
    check_bool("the peer closes its feed by its own id",
        strstr(kw_get_str(0, r, "comment", "", 0), "Realtime feed closed") != NULL, TRUE);
    JSON_DECREF(r)
    check_int("no feed of the replica is left in the topic",
        json_array_size(json_object_get(tranger2_topic(tr, TOPIC_NAME), "disks")), 0);

    /*  C code of the yuno: its id is used as it is  */
    r = gobj_command(replica, "open-rt",
        json_pack("{s:s, s:s, s:s}", "rt_id", "rtC", "topic_name", TOPIC_NAME, "key", "A"), yuno);
    check_int("open-rt of C code", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)
    check_bool("its feed is the tranger's by the id given",
        tranger2_get_rt_disk_by_id(tr, TOPIC_NAME, "rtC", gobj_name(replica)) != NULL, TRUE);
    r = gobj_command(replica, "close-rt", json_pack("{s:s}", "rt_id", "rtC"), yuno);
    JSON_DECREF(r)
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      An id that does not fit behind the prefix
     *-------------------------------------------------*/
    set_expected_results("feed ids: an id too long behind the prefix", NULL, NULL, NULL, 1);
    char long_id[NAME_MAX + 1];
    memset(long_id, 'x', NAME_MAX);
    long_id[NAME_MAX] = 0;
    r = gobj_command(replica, "open-rt",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "rt_id", long_id, "topic_name", TOPIC_NAME, "key", "A")), yuno);
    check_int("a peer's rt_id of NAME_MAX bytes: refused", kw_get_int(0, r, "result", -999, 0), -1);
    check_bool("it says why",
        strstr(kw_get_str(0, r, "comment", "", 0), "with the prefix of this service") != NULL, TRUE);
    JSON_DECREF(r)
    r = gobj_command(replica, "open-list",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "list_id", long_id, "topic_name", TOPIC_NAME, "key", "A")), yuno);
    check_int("a peer's list_id of NAME_MAX bytes: refused", kw_get_int(0, r, "result", -999, 0), -1);
    JSON_DECREF(r)
    check_int("each one said, a WARNING", g_too_long, 2);
    check_int("nothing was opened",
        json_array_size(json_object_get(tranger2_topic(tr, TOPIC_NAME), "disks")), 0);
    long_id[NAME_MAX - strlen("tranger-replica-")] = 0;
    r = gobj_command(replica, "open-rt",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "rt_id", long_id, "topic_name", TOPIC_NAME, "key", "A")), yuno);
    check_int("a peer's rt_id that just fits behind the prefix", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)
    r = gobj_command(replica, "close-rt",
        as_peer(json_pack("{s:s}", "rt_id", long_id)), yuno);
    JSON_DECREF(r)
    memset(long_id, 'x', NAME_MAX);
    long_id[NAME_MAX] = 0;
    r = gobj_command(replica, "open-rt",
        json_pack("{s:s, s:s, s:s}", "rt_id", long_id, "topic_name", TOPIC_NAME, "key", "A"), yuno);
    check_int("an rt_id of NAME_MAX bytes of C code", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)
    r = gobj_command(replica, "close-rt", json_pack("{s:s}", "rt_id", long_id), yuno);
    JSON_DECREF(r)
    check_int("nothing more was said", g_too_long, 2);
    global_result += test_json(NULL);

    /*-------------------------------------------------*
     *      The master: the same rule, and the rt_id of the pushes
     *-------------------------------------------------*/
    set_expected_results("feed ids: a peer's feeds on the master", NULL, NULL, NULL, 1);
    r = gobj_command(yuno, "open-rt",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "rt_id", "rtM", "topic_name", TOPIC_NAME, "key", "A")), yuno);
    check_int("a peer's open-rt on the master", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)
    check_bool("its feed is behind the prefix of the service",
        tranger2_get_rt_mem_by_id(tm, TOPIC_NAME, "rtM", gobj_name(yuno)) == NULL &&
        tranger2_get_rt_mem_by_id(tm, TOPIC_NAME,
            peer_feed_id(yuno, "rtM", bf, sizeof(bf)), gobj_name(yuno)) != NULL, TRUE);
    r = gobj_command(yuno, "open-list",
        as_peer(json_pack("{s:s, s:s, s:s}",
            "list_id", "lstM", "topic_name", TOPIC_NAME, "key", "A")), yuno);
    check_int("a peer's live list on the master", kw_get_int(0, r, "result", -999, 0), 0);
    JSON_DECREF(r)
    check_bool("its feed is behind the prefix of the service",
        tranger2_get_rt_mem_by_id(tm, TOPIC_NAME, "lstM", gobj_name(yuno)) == NULL &&
        tranger2_get_rt_mem_by_id(tm, TOPIC_NAME,
            peer_feed_id(yuno, "lstM", bf, sizeof(bf)), gobj_name(yuno)) != NULL, TRUE);

    append_one(tm, "A", BASE_T + 2);
    check_int("the push of the feed carries the id the peer gave", g_rt_peer, 1);
    check_int("the push of the list carries the id the peer gave", g_rt_list, 1);
    check_int("and no other id", g_rt_other, 0);

    r = gobj_command(yuno, "get-list-data",
        as_peer(json_pack("{s:s}", "list_id", "lstM")), yuno);
    check_int("the list, by the id the peer gave",
        json_array_size(kw_get_list(0, r, "data", 0, 0)), 3);
    JSON_DECREF(r)
    r = gobj_command(yuno, "close-list",
        as_peer(json_pack("{s:s}", "list_id", "lstM")), yuno);
    check_bool("closed by the id the peer gave",
        strstr(kw_get_str(0, r, "comment", "", 0), "List closed: 'lstM'") != NULL, TRUE);
    JSON_DECREF(r)
    r = gobj_command(yuno, "close-rt",
        as_peer(json_pack("{s:s}", "rt_id", "rtM")), yuno);
    check_bool("the feed too",
        strstr(kw_get_str(0, r, "comment", "", 0), "Realtime feed closed: 'rtM'") != NULL, TRUE);
    JSON_DECREF(r)
    append_one(tm, "A", BASE_T + 3);
    check_int("closed: no more pushes", g_rt_peer + g_rt_list + g_rt_other, 2);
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
     *  Errors only: this test's yuno IS a C_TRANGER, so every answer that
     *  names the yuno warns that it has no `yuno_role_plus_name`, and the
     *  id of a peer's feed that it has no `yuno_role` (see test_c_tranger).
     *  The refusal of a peer's id is a WARNING: counted by its message
     */
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_ERROR, 0);
    gobj_log_register_handler("too_long", 0, count_too_long, 0);
    gobj_log_add_handler("count_too_long", "too_long", LOG_OPT_UP_WARNING, 0);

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
