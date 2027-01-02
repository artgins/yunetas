/****************************************************************************
 *          test_c_tranger_history.c
 *
 *  `keep_periods` of C_TRANGER, and the topics of a treedb that it takes:
 *  the ones with 'history': true in their schema.
 *
 *      1. tranger2_period_start(): where a period of each mask begins.
 *      2. What the schema marks: the mark is in the topic and in its
 *         description, and a topic with pkey2s does not take it (said).
 *      3. A pass with 2 periods of a year: the files of this year and of the
 *         2 before it stay. A key that a snap holds keeps the file of the
 *         snap and the ones after it. The last file of a silent key stays,
 *         and each node goes on with its values and its g_rowid. A topic of
 *         the treedb with no mark is refused (said once), a plain topic is
 *         taken, 0 and a wrong number of periods keep everything (said), and
 *         so does a topic in keep_days and keep_periods (said).
 *      4. A replica with the same treedb open follows the purge.
 *      5. Nobody can say which snaps there are: nothing is deleted.
 *      6. Without the snap its files go. A node that was saved while the
 *         clock was in the past keeps its record, until its next save.
 *      7. tranger2_delete_key_files() never takes the last file of a key of
 *         a treedb.
 *      8. With its treedb closed, and its topics still open in the tranger,
 *         a peer writes and deletes nothing of them, and
 *         none of them is taken: nobody can say which are its nodes, nor
 *         which snaps hold them.
 *      9. The next open of the treedb has the same nodes.
 *
 *  The clock of the test (__wrap_time_in_seconds()) goes from 2020 to 2026.
 *     10. A store keeps the filename_mask that it was made with. Years asked
 *         in a store with files of days: nothing goes (said once), and
 *         retention-info says it. Up to 7.48.0, 5 years kept 5 days. A topic
 *         with a mask of its own counts by it. Days asked and files of
 *         years: more stays than it asks.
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

#define APP         "test_c_tranger_history"
#define DATABASE    "tr_c_tranger_history"
#define DATABASE_MASK "tr_c_tranger_history_mask"
#define TREEDB_NAME "treedb_history"
#define FIRST_YEAR  2020
#define LAST_YEAR   2026
#define KEEP        2   // years

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE int global_result = 0;
PRIVATE char path_root[PATH_MAX];
PRIVATE json_int_t now = 0;
PRIVATE json_int_t long_wait = 0;   // the last one, in milliseconds
PRIVATE int slices = 0;

PRIVATE char schema_history[] = "\
{                                                                   \n\
    'id': 'treedb_history',                                         \n\
    'schema_version': '1',                                          \n\
    'topics': [                                                     \n\
        {                                                           \n\
            'id': 'logins',                                         \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'history': true,                                        \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent', 'required']              \n\
                },                                                  \n\
                'year': {                                           \n\
                    'header': 'Year',                               \n\
                    'fillspace': 20,                                \n\
                    'type': 'integer',                              \n\
                    'flag': ['persistent']                          \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'id': 'users',                                          \n\
            'pkey': 'id',                                           \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent', 'required']              \n\
                },                                                  \n\
                'year': {                                           \n\
                    'header': 'Year',                               \n\
                    'fillspace': 20,                                \n\
                    'type': 'integer',                              \n\
                    'flag': ['persistent']                          \n\
                }                                                   \n\
            }                                                       \n\
        },                                                          \n\
        {                                                           \n\
            'id': 'releases',                                       \n\
            'pkey': 'id',                                           \n\
            'pkey2s': 'version',                                    \n\
            'system_flag': 'sf_string_key',                         \n\
            'topic_version': '1',                                   \n\
            'history': true,                                        \n\
            'cols': {                                               \n\
                'id': {                                             \n\
                    'header': 'Id',                                 \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent', 'required']              \n\
                },                                                  \n\
                'version': {                                        \n\
                    'header': 'Version',                            \n\
                    'fillspace': 20,                                \n\
                    'type': 'string',                               \n\
                    'flag': ['persistent', 'required']              \n\
                },                                                  \n\
                'year': {                                           \n\
                    'header': 'Year',                               \n\
                    'fillspace': 20,                                \n\
                    'type': 'integer',                              \n\
                    'flag': ['persistent']                          \n\
                }                                                   \n\
            }                                                       \n\
        }                                                           \n\
    ]                                                               \n\
}                                                                   \n\
";

/***************************************************************
 *              Prototypes
 ***************************************************************/
void __real_set_timeout0(hgobj gobj, json_int_t msec);
void __wrap_set_timeout0(hgobj gobj, json_int_t msec);
time_t __real_time_in_seconds(void);
time_t __wrap_time_in_seconds(void);

void __wrap_set_timeout0(hgobj gobj, json_int_t msec)
{
    if(msec > 1000) {
        long_wait = msec;
        return;
    }
    slices++;
    __real_set_timeout0(gobj, msec);
}

time_t __wrap_time_in_seconds(void)
{
    return now? (time_t)now: __real_time_in_seconds();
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

/***************************************************************
 *              Test helpers
 ***************************************************************/
PRIVATE void run_loop(int ms)
{
    uint64_t timeout = start_msectimer(ms);
    while(!test_msectimer(timeout)) {
        yev_loop_run_once(yuno_event_loop());
        usleep(1000);
    }
}

PRIVATE void remove_store(hgobj store)
{
    gobj_stop(store);
    run_loop(20);
    gobj_destroy(store);
}

/*
 *  The files of the records of a key
 */
PRIVATE int count_files(const char *path, const char *name)
{
    char cmd[2*PATH_MAX];
    snprintf(cmd, sizeof(cmd), "find '%s' -name '%s' 2>/dev/null | wc -l", path, name);
    int n = -1;
    FILE *f = popen(cmd, "r");
    if(!f || fscanf(f, "%d", &n) != 1) {
        n = -1;
    }
    if(f) {
        pclose(f);
    }
    return n;
}

PRIVATE int files_of(const char *topic_name, const char *key)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_root, DATABASE, topic_name, "keys", key, NULL);
    return count_files(path, "*.md2");
}

PRIVATE json_int_t range_int(json_t *tranger, const char *topic_name, const char *key, const char *field)
{
    json_t *jn_range = tranger2_topic_key_range(tranger, topic_name, key);
    json_int_t v = json_integer_value(json_object_get(jn_range, field));
    JSON_DECREF(jn_range)
    return v;
}

PRIVATE json_t *retention_info(hgobj store)
{
    json_t *jn_resp = gobj_command(store, "retention-info", json_object(), store);
    json_t *jn_info = json_incref(json_object_get(jn_resp, "data"));
    JSON_DECREF(jn_resp)
    return jn_info;
}

PRIVATE json_int_t last_int(hgobj store, const char *topic_name, const char *field)
{
    json_t *jn_info = retention_info(store);
    json_int_t v = json_integer_value(json_object_get(
        json_object_get(json_object_get(jn_info, "last"), topic_name), field));
    JSON_DECREF(jn_info)
    return v;
}

/*
 *  The timer of the retention says that it is the time
 */
PRIVATE void tick(hgobj store)
{
    gobj_send_event(store, EV_TIMEOUT, json_object(), gobj_first_child(store));
}

/*
 *  A pass, until the timer waits for the next one
 */
PRIVATE void run_pass(hgobj store)
{
    uint64_t timeout = start_msectimer(20*1000);
    long_wait = 0;
    slices = 0;
    tick(store);
    while(long_wait == 0) {
        if(test_msectimer(timeout)) {
            check_int("the pass ends", 0, 1);
            return;
        }
        run_loop(1);
    }
}

/*
 *  A day of June of a year
 */
PRIVATE json_int_t in_year(int year)
{
    const json_int_t next_june = 1811808000;    // 2027-06-01
    return tranger2_period_start("%Y", next_june, LAST_YEAR + 1 - year) + 160*24*60*60;
}

PRIVATE hgobj create_store(const char *name, BOOL master, json_t *kw_retention, hgobj yuno)
{
    json_t *kw = json_pack("{s:s, s:s, s:b, s:i, s:s}",
        "path", path_root,
        "database", DATABASE,
        "master", master,
        "on_critical_error", 0,
        "filename_mask", "%Y"
    );
    if(kw_retention) {
        json_object_update_new(kw, kw_retention);
    }
    return gobj_create_service(name, C_TRANGER, kw, yuno);
}

/*
 *  The node `id` in the year of the clock: the first time it is created
 */
PRIVATE void write_node(json_t *tranger, const char *topic_name, const char *id, int year)
{
    now = in_year(year);
    json_t *node = treedb_get_node(tranger, TREEDB_NAME, topic_name, id);
    if(!node) {
        node = treedb_create_node(tranger, TREEDB_NAME, topic_name,
            json_pack("{s:s, s:s, s:i}", "id", id, "version", "1", "year", year));
    } else {
        node = treedb_update_node(tranger, node, json_pack("{s:i}", "year", year), TRUE);
    }
    if(!node) {
        check_int("a write of a node", 0, 1);
    }
}

PRIVATE json_int_t node_int(json_t *tranger, const char *topic_name, const char *id, const char *path)
{
    json_t *node = treedb_get_node(tranger, TREEDB_NAME, topic_name, id);
    return node? kw_get_int(0, node, path, -1, 0): -2;
}

PRIVATE json_t *open_treedb(json_t *tranger)
{
    char bf[sizeof(schema_history)];
    snprintf(bf, sizeof(bf), "%s", schema_history);
    helper_quote2doublequote(bf);
    return treedb_open_db(tranger, TREEDB_NAME, legalstring2json(bf, TRUE), "persistent");
}

/***************************************************************
 *              Test
 ***************************************************************/
PRIVATE void check_period(const char *mask, json_int_t t, int periods_ago, json_int_t expected)
{
    char name[80];
    snprintf(name, sizeof(name), "1. %s, %d periods ago", mask, periods_ago);
    check_int(name, tranger2_period_start(mask, t, periods_ago), expected);
}

PRIVATE void do_test(hgobj yuno)
{
    char path_database[PATH_MAX];
    build_path(path_root, sizeof(path_root), getenv("HOME"), "tests_yuneta", NULL);
    mkrdir(path_root, 02770);
    build_path(path_database, sizeof(path_database), path_root, DATABASE, NULL);
    rmrdir(path_database);

    /*----------------------------------*/
    const json_int_t t = 1772504625;    // 2026-03-03T02:23:45Z, a Tuesday
    check_period("%Y", t, 0, 1767225600);               // 2026-01-01
    check_period("%Y", t, 5, 1609459200);               // 2021-01-01
    check_period("logins-%Y", t, 1, 1735689600);        // 2025-01-01
    check_period("%Y", t, 100, 0);
    check_period("%Y-%m", t, 0, 1772323200);            // 2026-03-01
    check_period("%Y-%m", t, 14, 1735689600);           // 2025-01-01
    check_period("%Y-%m-%d", t, 0, 1772496000);         // 2026-03-03
    check_period("%Y-%m-%d", t, 3, 1772236800);         // 2026-02-28
    check_period("%F", t, 3, 1772236800);
    check_period("%Y-%j", t, 62, 1767139200);           // 2025-12-31
    check_period("%G-W%V", t, 0, 1772409600);           // 2026-03-02, Monday
    check_period("%G-W%V", t, 9, 1766966400);           // 2025-12-29, Monday
    check_period("%G-W%V", 1772323200, 0, 1771804800);  // of Sunday: 2026-02-23
    check_period("%G-%V-%u", t, 1, 1772409600);
    check_period("%FT%H", t, 0, 1772503200);            // 02:00
    check_period("%FT%H", t, 3, 1772492400);            // 23:00 of the day before
    check_period("%FT%H:%M", t, 24, 1772503140);        // 01:59
    check_period("%F %R", t, 0, 1772504580);            // 02:23
    check_period("%FT%T", t, 46, t - 46);
    check_period("100%%-%Y", t, 0, 1767225600);
    check_period("%Y-100%%", t, 0, 1767225600);
    check_period("queue", t, 0, -1);
    check_period("%d-%m-%Y", t, 0, -1);
    check_period("%Y", t, -1, -1);
    check_period("%Y", -1, 0, -1);

    /*----------------------------------*/
    now = in_year(FIRST_YEAR);
    hgobj store = create_store("store", TRUE, NULL, yuno);
    json_t *tranger = gobj_read_pointer_attr(store, "tranger");
    check_int("2. the treedb opens", open_treedb(tranger) != NULL, TRUE);
    tranger2_create_topic(tranger, "tracks", "id", "", NULL, sf_string_key, NULL, NULL);
    tranger2_create_topic(tranger, "both", "id", "", NULL, sf_string_key, NULL, NULL);
    json_t *jn_desc = tranger2_topic_desc(tranger, "logins");
    check_int("2. the mark goes in the description", json_is_true(json_object_get(jn_desc, "history")), TRUE);
    JSON_DECREF(jn_desc)
    jn_desc = tranger2_topic_desc(tranger, "users");
    check_int("2. a topic with no mark", json_object_get(jn_desc, "history") == NULL, TRUE);
    JSON_DECREF(jn_desc)
    jn_desc = tranger2_topic_desc(tranger, "releases");
    check_int("2. a topic with pkey2s takes no mark", json_object_get(jn_desc, "history") == NULL, TRUE);
    JSON_DECREF(jn_desc)

    for(int year = FIRST_YEAR; year <= LAST_YEAR; year++) {
        write_node(tranger, "logins", "ana", year);
        write_node(tranger, "users", "ana", year);
        write_node(tranger, "releases", "ana", year);
        if(year <= 2021) {
            write_node(tranger, "logins", "gone", year);
        }
        if(year == 2022) {
            check_int("2. a snap", treedb_shoot_snap(tranger, TREEDB_NAME, "s2022", ""), 0);
        }
        if(year >= 2023) {
            write_node(tranger, "logins", "new", year);
        }
        const char *plain[] = {"tracks", "both", NULL};
        for(int i = 0; plain[i]; i++) {
            md2_record_ex_t md = {0};
            tranger2_append_record(tranger, plain[i], 0, 0, &md, json_pack("{s:s, s:i}", "id", "k", "year", year));
        }
    }
    check_int("2. a file for each year", files_of("logins", "ana"), 7);
    gobj_start(store);
    check_int("2. no timer", gobj_child_size(store), 0);
    treedb_close_db(tranger, TREEDB_NAME);
    remove_store(store);

    /*----------------------------------*/
    store = create_store("store2", TRUE, json_pack("{s:{s:i, s:i, s:i, s:i, s:i, s:s}, s:{s:i}}",
        "keep_periods",
            "logins", KEEP, "users", KEEP, "tracks", KEEP, "releases", 0, "both", KEEP, "bad", "two",
        "keep_days",
            "both", 30
        ), yuno);
    tranger = gobj_read_pointer_attr(store, "tranger");
    open_treedb(tranger);
    tranger2_open_topic(tranger, "tracks", FALSE);
    tranger2_open_topic(tranger, "both", FALSE);
    gobj_start(store);
    check_int("3. a timer", gobj_child_size(store), 1);

    hgobj replica = create_store("replica", FALSE, json_pack("{s:{s:i}}", "keep_periods", "logins", KEEP), yuno);
    json_t *follower = gobj_read_pointer_attr(replica, "tranger");
    check_int("4. a replica opens the treedb", open_treedb(follower) != NULL, TRUE);
    gobj_start(replica);
    check_int("4. it has no timer", gobj_child_size(replica), 0);

    run_pass(store);
    check_int("3. up to the snap", files_of("logins", "ana"), 5);           // 2022 to 2026
    check_int("3. a new key, 2 years and this one", files_of("logins", "new"), KEEP + 1);
    check_int("3. the last file of a silent key", files_of("logins", "gone"), 1);
    check_int("3. a plain topic", files_of("tracks", "k"), KEEP + 1);
    check_int("3. a topic of the treedb with no mark", files_of("users", "ana"), 7);
    check_int("3. 0 periods", files_of("releases", "ana"), 7);
    check_int("3. in days and in periods", files_of("both", "k"), 7);
    check_int("3. the report, periods", last_int(store, "logins", "periods"), KEEP);
    check_int("3. the report, before", last_int(store, "logins", "before"), 1704067200);   // 2024-01-01
    check_int("3. the report, rows", last_int(store, "logins", "rows"), 2 + 1 + 1);
    json_t *jn_info = retention_info(store);
    check_int("3. refused", json_object_get(json_object_get(jn_info, "refused"), "users") != NULL, TRUE);
    check_int("3. only one", (json_int_t)json_object_size(json_object_get(jn_info, "refused")), 1);
    JSON_DECREF(jn_info)
    run_pass(store);
    check_int("3. the next pass deletes nothing", last_int(store, "logins", "rows"), 0);

    write_node(tranger, "logins", "gone", LAST_YEAR);
    write_node(tranger, "logins", "ana", LAST_YEAR);
    check_int("3. the numbering goes on", node_int(tranger, "logins", "ana", "__md_treedb__`g_rowid"), 8);
    run_loop(200);
    check_int("4. the replica has the node", node_int(follower, "logins", "ana", "year"), LAST_YEAR);
    check_int("4. with its last record", node_int(follower, "logins", "ana", "__md_treedb__`g_rowid"), 8);
    check_int("4. and the one of the silent key", node_int(follower, "logins", "gone", "year"), LAST_YEAR);
    check_int("4. it knows what is gone", range_int(follower, "logins", "ana", "purged"), 2);
    treedb_close_db(follower, TREEDB_NAME);
    remove_store(replica);

    /*----------------------------------*/
    json_object_set_new(tranger, "treedbs_load_failed",
        json_pack("{s:{s:{s:b}}}", TREEDB_NAME, "__snaps__", "1", 1));
    now = in_year(LAST_YEAR + 1);
    run_pass(store);
    check_int("5. the keys fail", last_int(store, "logins", "keys_failed"), 2);     // ana and new have old files
    check_int("5. nothing is deleted", files_of("logins", "new"), KEEP + 1);
    json_object_del(tranger, "treedbs_load_failed");

    /*----------------------------------*/
    now = in_year(LAST_YEAR);
    json_t *snap = treedb_get_node(tranger, TREEDB_NAME, "__snaps__", "1");
    check_int("6. the snap is removed", treedb_delete_node(tranger, snap, json_pack("{s:b}", "force", 1)), 0);
    run_pass(store);
    check_int("6. 2 years and this one", files_of("logins", "ana"), KEEP + 1);
    check_int("6. no key fails", last_int(store, "logins", "keys_failed"), 0);
    write_node(tranger, "logins", "back", 2025);
    write_node(tranger, "logins", "back", LAST_YEAR);
    write_node(tranger, "logins", "back", 2023);    // the clock went back
    now = in_year(LAST_YEAR);
    run_pass(store);
    check_int("6. the record of the node stays", files_of("logins", "back"), 3);
    write_node(tranger, "logins", "back", LAST_YEAR);
    run_pass(store);
    check_int("6. it is saved again: the old file goes", files_of("logins", "back"), 2);

    /*----------------------------------*/
    check_int("7. all the files of a key", tranger2_delete_key_files(tranger, "logins", "ana",
        (uint64_t)in_year(LAST_YEAR + 1)), -1);
    now = in_year(LAST_YEAR + 1);
    check_int("7. all of them, in the past", tranger2_delete_key_files(tranger, "logins", "ana",
        (uint64_t)in_year(LAST_YEAR + 1)), -1);
    check_int("7. a topic with no mark", tranger2_delete_key_files(tranger, "users", "ana",
        (uint64_t)in_year(LAST_YEAR)), -1);
    check_int("7. they are there", files_of("logins", "ana"), KEEP + 1);
    treedb_close_db(tranger, TREEDB_NAME);
    run_pass(store);        // the file of 2024 is old now
    check_int("8. a closed treedb, a history", files_of("logins", "ana"), KEEP + 1);
    check_int("8. a closed treedb, a topic with no mark", files_of("users", "ana"), 7);
    check_int("8. a plain topic goes on", files_of("tracks", "k"), KEEP);
    check_int("8. the function", tranger2_delete_key_files(tranger, "users", "ana",
        (uint64_t)in_year(LAST_YEAR)), -1);
    check_int("8. nothing is deleted", files_of("users", "ana"), 7);
    const struct {
        const char *command;
        json_t *kw;
    } writes[] = {
        {"add-record",       json_pack("{s:s, s:{s:s, s:i}}", "topic_name", "users",
            "record", "id", "ana", "year", 1999)},
        {"delete-key",       json_pack("{s:s, s:s, s:b}", "topic_name", "users", "key", "ana", "force", 1)},
        {"delete-key-files", json_pack("{s:s, s:s, s:s}", "topic_name", "users", "key", "ana",
            "before", "2024-01-01T00:00:00+0000")},
        {"create-topic",     json_pack("{s:s, s:s, s:s, s:{}, s:{s:i}}", "topic_name", "users",
            "pkey", "id", "system_flag", "sf_string_key", "jn_cols", "jn_var", "topic_version", 1000)},
        {"delete-topic",     json_pack("{s:s, s:b}", "topic_name", "users", "force", 1)},
        {0, 0}
    };
    for(int i = 0; writes[i].command; i++) {
        json_object_set_new(writes[i].kw, "__username__", json_string("peer@test"));
        json_t *jn_resp = gobj_command(store, writes[i].command, writes[i].kw, yuno);
        char what[NAME_MAX];
        snprintf(what, sizeof(what), "8. %s of a peer", writes[i].command);
        check_int(what, kw_get_int(0, jn_resp, "result", 0, 0), -1);
        JSON_DECREF(jn_resp)
        check_int(what, files_of("users", "ana"), 7);
    }
    json_t *jn_var = json_pack("{s:s}", "schema_owner", "");
    check_int("8. nobody gives the mark in a topic_var", tranger2_topic_var_fault(jn_var) != NULL, TRUE);
    JSON_DECREF(jn_var)
    remove_store(store);

    /*----------------------------------*/
    store = create_store("store3", TRUE, NULL, yuno);
    tranger = gobj_read_pointer_attr(store, "tranger");
    open_treedb(tranger);
    gobj_start(store);
    check_int("9. the node", node_int(tranger, "logins", "ana", "year"), LAST_YEAR);
    check_int("9. its record", node_int(tranger, "logins", "ana", "__md_treedb__`g_rowid"), 8);
    check_int("9. the other one", node_int(tranger, "logins", "new", "year"), LAST_YEAR);
    check_int("9. and the silent one", node_int(tranger, "logins", "gone", "year"), LAST_YEAR);
    treedb_close_db(tranger, TREEDB_NAME);
    remove_store(store);
    rmrdir(path_database);
}

/*
 *  A store keeps the filename_mask that it was made with. The periods of a
 *  configuration that names a longer one are not the ones of its files
 */
PRIVATE int files_of_mask(const char *topic_name)
{
    char path[PATH_MAX];
    build_path(path, sizeof(path), path_root, DATABASE_MASK, topic_name, "keys", "k", NULL);
    return count_files(path, "*.md2");
}

PRIVATE hgobj create_mask_store(const char *name, const char *mask, json_t *kw_retention, hgobj yuno)
{
    json_t *kw = json_pack("{s:s, s:s}", "database", DATABASE_MASK, "filename_mask", mask);
    if(kw_retention) {
        json_object_update_new(kw, kw_retention);
    }
    return create_store(name, TRUE, kw, yuno);
}

PRIVATE void do_test_mask(hgobj yuno)
{
    char path_database[PATH_MAX];
    build_path(path_database, sizeof(path_database), path_root, DATABASE_MASK, NULL);
    rmrdir(path_database);
    const int days = 10;

    now = in_year(LAST_YEAR);
    hgobj store = create_mask_store("mask1", "%Y-%m-%d", NULL, yuno);
    gobj_start(store);
    json_t *tranger = gobj_read_pointer_attr(store, "tranger");
    tranger2_create_topic(tranger, "tracks", "id", "", NULL, sf_string_key, NULL, NULL);
    tranger2_create_topic(tranger, "own", "id", "", json_pack("{s:s}", "filename_mask", "%Y-%m-%d"),
        sf_string_key, NULL, NULL);
    for(int day = 0; day < days; day++) {
        const char *topics[] = {"tracks", "own", NULL};
        for(int i = 0; topics[i]; i++) {
            md2_record_ex_t md = {0};
            tranger2_append_record(tranger, topics[i], 0, 0, &md, json_pack("{s:s, s:i}", "id", "k", "day", day));
        }
        now += 24*60*60;
    }
    check_int("10. a file for each day", files_of_mask("tracks"), days);
    remove_store(store);

    /*
     *  5 years asked, and the files are of days: 5 days would stay
     */
    store = create_mask_store("mask2", "%Y", json_pack("{s:{s:i, s:i}}",
        "keep_periods", "tracks", KEEP, "own", KEEP), yuno);
    tranger = gobj_read_pointer_attr(store, "tranger");
    tranger2_open_topic(tranger, "tracks", TRUE);
    tranger2_open_topic(tranger, "own", TRUE);
    gobj_start(store);
    run_pass(store);
    check_int("10. years asked, files of days: they stay", files_of_mask("tracks"), days);
    json_t *jn_info = retention_info(store);
    check_int("10. retention-info says that it is refused",
        json_string_value(json_object_get(json_object_get(jn_info, "refused"), "tracks")) != NULL, TRUE);
    JSON_DECREF(jn_info)
    check_int("10. a topic with a mask of its own counts by it", files_of_mask("own"), KEEP);
    run_pass(store);
    check_int("10. a second pass: they stay", files_of_mask("tracks"), days);
    remove_store(store);

    /*
     *  Asked in the periods of the files: as always
     */
    store = create_mask_store("mask3", "%F", json_pack("{s:{s:i}}", "keep_periods", "tracks", KEEP), yuno);
    tranger2_open_topic(gobj_read_pointer_attr(store, "tranger"), "tracks", TRUE);
    gobj_start(store);
    run_pass(store);
    check_int("10. days asked, files of days", files_of_mask("tracks"), KEEP);
    jn_info = retention_info(store);
    const char *mask = json_string_value(json_object_get(
        json_object_get(json_object_get(jn_info, "last"), "tracks"), "filename_mask"));
    check_int("10. the report says the mask of the files", mask && strcmp(mask, "%Y-%m-%d") == 0, TRUE);
    JSON_DECREF(jn_info)
    remove_store(store);
    rmrdir(path_database);

    /*
     *  Days asked (or nothing said: the default), and the files are of
     *  years: more stays than it asks, nothing is lost
     */
    now = in_year(FIRST_YEAR);
    store = create_mask_store("mask4", "%Y", NULL, yuno);
    gobj_start(store);
    tranger = gobj_read_pointer_attr(store, "tranger");
    tranger2_create_topic(tranger, "tracks", "id", "", NULL, sf_string_key, NULL, NULL);
    for(int year = FIRST_YEAR; year <= LAST_YEAR; year++) {
        now = in_year(year);
        md2_record_ex_t md = {0};
        tranger2_append_record(tranger, "tracks", 0, 0, &md, json_pack("{s:s, s:i}", "id", "k", "year", year));
    }
    int years = files_of_mask("tracks");
    remove_store(store);
    store = create_mask_store("mask5", "%Y-%m-%d", json_pack("{s:{s:i}}", "keep_periods", "tracks", 2), yuno);
    tranger2_open_topic(gobj_read_pointer_attr(store, "tranger"), "tracks", TRUE);
    gobj_start(store);
    run_pass(store);
    check_int("10. days asked, files of years: 2 years and the one of now", files_of_mask("tracks"), 3);
    check_int("10. there were more", years > 3, TRUE);
    remove_store(store);
    rmrdir(path_database);
}

/***************************************************************
 *              The yuno of the test
 ***************************************************************/
PRIVATE int run(void)
{
    hgobj yuno = gobj_create_yuno("test", C_YUNO, json_pack("{s:s, s:s}",
        "yuno_role", APP, "yuno_name", ""
    ));
    if(!yuno) {
        return -1;
    }

    const char *with_pkey2s = "history marks a topic with pkey2s, ignored: its instances can be in old files";
    const char *no_snaps = "cannot tell which snaps exist: __snaps__ did not load whole";
    const char *expected[] = {
        with_pkey2s,
        with_pkey2s,
        "A topic is in keep_days and in keep_periods: its old files stay",
        "keep_periods: the periods of a topic are a number, 0 or more: its old files stay",
        with_pkey2s,
        "keep_periods names a topic whose old files cannot be taken: they stay",
        no_snaps,
        no_snaps,
        "The retention of a topic failed: keys with old files that stay",
        "Alert: somebody has to look at it",
        "Cannot delete the old files of a key, the cut is in the future: the file being written would go",
        "Cannot delete all the files of a key of a topic of a treedb: its last record is the node",
        "Cannot delete the old files of a key of a topic of a treedb or a msg2db: its keys are its nodes, written through it",
        "keep_periods names a topic whose old files cannot be taken: they stay",    // logins, its treedb is closed
        "Cannot delete the old files of a key of a topic whose treedb or msg2db is closed: open it before",
        "write of a topic of a treedb or a msg2db, refused",    // add-record
        "write of a topic of a treedb or a msg2db, refused",    // delete-key
        "purge of a topic of a treedb or a msg2db, refused",    // delete-key-files
        "topic of a wrong shape, create refused",               // create-topic
        "write of a topic of a treedb or a msg2db, refused",    // delete-topic
        with_pkey2s,
        "keep_periods names a topic whose old files cannot be taken: they stay",    // tracks, its files are of days
        NULL
    };
    json_t *jn_expected = json_array();
    for(int i = 0; expected[i]; i++) {
        json_array_append_new(jn_expected, json_pack("{s:s}", "msg", expected[i]));
    }
    set_expected_results(APP, jn_expected, NULL, NULL, 1);
    do_test(yuno);
    do_test_mask(yuno);
    global_result += test_json(NULL);

    return global_result;   // gobj_end() destroys the yuno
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

    init_backtrace_with_backtrace(argv[0]);
    set_show_backtrace_fn(show_backtrace_with_backtrace);
    gobj_start_up(
        argc,
        argv,
        NULL,               // jn_global_settings
        NULL,               // persistent_attrs
        command_parser,     // global_command_parser (C_TRANGER has no mt_command_parser)
        NULL,               // global_statistics_parser
        NULL,               // global_authz_checker
        NULL                // global_authenticate_parser
    );
    gobj_log_add_handler("stdout", "stdout", LOG_OPT_ALL, 0);
    gobj_log_register_handler("testing", 0, capture_log_write, 0);
    gobj_log_add_handler("test_capture", "testing", LOG_OPT_UP_WARNING, 0);

    yunetas_register_c_core();

    int result = run();
    yev_loop_h yev_loop = yuno_event_loop();

    yev_loop_stop(yev_loop);
    gobj_end();
    yev_loop_destroy(yev_loop);     // as the entry point of a yuno

    size_t leaked = get_cur_system_memory();
    if(leaked != 0) {
        printf("%s: FAIL system memory not free: %zu\n", APP, leaked);
        print_track_mem();
        result += -1;
    }

    printf("\n%s: %s\n", APP, result==0? "PASS" : "FAIL");
    return test_exit_code(result);
}
