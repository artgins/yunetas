/****************************************************************************
 *          C_TEST3.C
 *
 *          The copies of a store and of a directory, from copy_sender to
 *          copy_keeper.
 *
 *          A C_TRANGER makes the copies of its store, and a plain directory
 *          goes after them. The two sides are in this yuno, over tcp. What is
 *          in the keeper is compared with `diff -r`.
 *
 *          1. The first copies, with the link cut each CUT_FRAMES frames, and
 *             another copy of the store while the first one goes: with
 *             copies_kept 1 the first one is removed on its way. A source that
 *             is expected and never came has the alert copy_late.
 *          2. New copies: only what changed goes, the rest are links, and the
 *             version of before keeps what was removed. An archive_sender
 *             with no archive, in the same yuno, does nothing.
 *          3. A sender that starts again sends nothing, and makes no version.
 *          4. A file damaged in the keeper: check-copy says it, the next copy
 *             brings it again, and the alert is over when the damaged copy is
 *             deleted.
 *          5. A directory with a time of the day: the clock of the test is a
 *             little before it, and a new version goes with no command.
 *          6. A keeper with no room: the alerts of the two sides.
 *          7. Two links with frames written by hand: what a peer can send and
 *             a real sender never does, a source that two links bring, the
 *             one that says nothing dropped, and a copy that arrives deleted.
 *
 *          8. After 4, the restore tests: the keeper does them alone, and
 *             with test-restore. A copy that cannot be restored has an
 *             alert, until a good test. Nothing stays of them. The rows of
 *             list-copies newest=1. The keeper of 6 has its directory of the
 *             tests inside the one of the copies: it tests nothing. A test
 *             that does not end is killed, and the copy is not failed. A copy
 *             removed in the middle of its test is not failed either, and
 *             the log does not call it bad. A
 *             source with no test that could be done for days has the alert
 *             restore_late, until a good test, also while a newer copy is
 *             arriving, and the one with no known time begins to count. So has
 *             one whose last test was good, when its copies are removed before
 *             their tests end. A
 *             keeper with its copies, or its batches, where a test restores
 *             one, and removes it, tests nothing, also when the directory of
 *             the batches is not made yet and its path goes through a link,
 *             or cannot be known. The name has to be the one
 *             of the tests, and not only begin as it.
 *
 *          The steps are watched with a timer: a test driver, not a yuno.
 *
 *          Copyright (c) 2026-2027, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <sys/stat.h>
#include "c_test3.h"
#include "c_archive_keeper.h"
#include "c_archive_sender.h"
#include "c_copy_sender.h"
#include <tr2_ship.h>

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TOPIC_NAME      "readings"
#define POLL_MS         50
#define STEP_TIMEOUT_MS 60000     // no measure of speed: hard disks under ctest -j8
#define CUT_FRAMES      60
#define CUTS            4
#define STALE_MS        1000
#define RAW_COPY        "db9/1798000000"
#define RAW_LINKS       2
#define DAILY_S         4         // from the start of the sender to the time of its directory

/***************************************************************************
 *  The clock of the yuno (--wrap): it goes forward once, never back
 ***************************************************************************/
PRIVATE time_t clock_ahead = 0;
time_t __real_time_in_seconds(void);
time_t __wrap_time_in_seconds(void);
time_t __wrap_time_in_seconds(void)
{
    return __real_time_in_seconds() + clock_ahead;
}

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default-----description--*/
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,          "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES  = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",        "Trace messages"},
{0, 0},
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    hgobj store;
    hgobj keeper;
    hgobj sender;
    hgobj keeper_full;
    hgobj sender_full;
    hgobj sender_archive;           // of a yuno that sends only copies
    hgobj input_side;
    hgobj raw[RAW_LINKS];           // links with frames written by hand
    BOOL raw_open[RAW_LINKS];
    int raw_closes;
    json_t *jn_answers;             // to the raw links, "<link> <cmd> <msg>"
    int step;
    int polls;                      // of this step
    uint64_t step_timeout;
    BOOL cutting;
    int frames;                     // since the last cut
    int cuts;
    int records;
    char base[PATH_MAX];
    time_t daily_t;                 // the time of the directory with one
    char db_before[32];             // the copy that the keeper had at the last step
    char files_before[32];
    json_int_t bytes_before;
} PRIVATE_DATA;





                    /******************************
                     *      Framework Methods
                     ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->jn_answers)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_stop(priv->timer);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    set_timeout_periodic0(priv->timer, POLL_MS);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout0(priv->timer);
    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void fail(const char *what, const char *detail)
{
    gobj_log_error(0, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", what,
        "detail",       "%s", detail? detail : "",
        NULL
    );
}

PRIVATE void check(BOOL good, const char *what)
{
    if(!good) {
        fail(what, "");
    }
}

/***************************************************************************
 *  A shell command in the directory of the test
 ***************************************************************************/
PRIVATE BOOL in_base(hgobj gobj, const char *format, ...) JANSSON_ATTRS((format(printf, 2, 3)));
PRIVATE BOOL in_base(hgobj gobj, const char *format, ...)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char cmd[2*PATH_MAX];
    int len = snprintf(cmd, sizeof(cmd), "cd '%s' && ", priv->base);
    va_list ap;
    va_start(ap, format);
    vsnprintf(cmd + len, sizeof(cmd) - (size_t)len, format, ap);
    va_end(ap);
    fflush(stdout);
    return system(cmd) == 0? TRUE: FALSE;
}

/***************************************************************************
 *  A command of a service: its data (yours), and the result
 ***************************************************************************/
PRIVATE json_t *command(hgobj service, const char *cmd, json_t *kw, int *result)
{
    json_t *jn_resp = gobj_command(service, cmd, kw, service);
    if(result) {
        *result = (int)kw_get_int(0, jn_resp, "result", -99, KW_REQUIRED);
    }
    json_t *jn_data = json_incref(json_object_get(jn_resp, "data"));
    JSON_DECREF(jn_resp)
    return jn_data;
}

PRIVATE void command_ok(hgobj service, const char *cmd, json_t *kw)
{
    int result = -1;
    json_t *jn_data = command(service, cmd, kw, &result);
    JSON_DECREF(jn_data)
    if(result != 0) {
        fail("A command failed", cmd);
    }
}

/***************************************************************************
 *  The row of a list with these two fields, yours, or NULL
 ***************************************************************************/
PRIVATE json_t *row_of(json_t *jn_rows, const char *f1, const char *v1, const char *f2, const char *v2)  // owned
{
    json_t *jn_found = NULL;
    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        const char *t1 = json_string_value(json_object_get(jn_row, f1));
        const char *t2 = json_string_value(json_object_get(jn_row, f2));
        if(!jn_found && t1 && t2 && strcmp(t1, v1) == 0 && strcmp(t2, v2) == 0) {
            jn_found = json_incref(jn_row);
        }
    }
    JSON_DECREF(jn_rows)
    return jn_found;
}

PRIVATE BOOL has_alert(const char *why, const char *id)
{
    json_t *jn_alert = row_of(json_deep_copy(gobj_read_json_attr(gobj_yuno(), "alerts")), "why", why, "id", id);
    BOOL found = jn_alert? TRUE: FALSE;
    JSON_DECREF(jn_alert)
    return found;
}

/***************************************************************************
 *  The row of list-copies newest=1 of a source, yours
 ***************************************************************************/
PRIVATE json_t *newest_row(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return row_of(command(priv->keeper, "list-copies", json_pack("{s:b}", "newest", 1), NULL),
        "node", "test_node", "name", name);
}

PRIVATE BOOL is_restore(hgobj gobj, const char *name, const char *state)
{
    json_t *jn_row = newest_row(gobj, name);
    BOOL is = strcmp(kw_get_str(0, jn_row, "restore_state", "", KW_REQUIRED), state) == 0? TRUE: FALSE;
    JSON_DECREF(jn_row)
    return is;
}

/***************************************************************************
 *  With the keeper stopped. `db`: its good test is old, and the last one was
 *  not done, or it is that good one. `files`: no good test, and no time to
 *  count from
 ***************************************************************************/
PRIVATE void make_tests_old(hgobj gobj, const char *state)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char kept[PATH_MAX];
    build_path(kept, sizeof(kept), priv->base, "kept", NULL);
    json_t *jn_sources = load_json_from_file(gobj, kept, ".sources.json", 0);
    json_t *jn_db = json_object_get(json_object_get(jn_sources, "test_node/db"), "restore");
    json_t *jn_files = json_object_get(json_object_get(jn_sources, "test_node/files"), "restore");
    check(json_is_object(jn_db) && json_is_object(jn_files), "8. the known tests of the keeper");
    json_object_set_new(jn_db, "restored_t", json_integer(1));
    json_object_set_new(jn_db, "state", json_string(state));
    json_object_set_new(jn_db, "error", json_string(strcmp(state, "ok") == 0? "": "no room"));
    json_object_del(jn_files, "restored_t");
    json_object_del(jn_files, "since_t");
    json_object_set_new(jn_files, "state", json_string("not_done"));
    check(save_json_to_file(gobj, kept, ".sources.json", 02770, 0660, 0, TRUE, FALSE, jn_sources) == 0, "8. old tests");
}

/***************************************************************************
 *  In the file of the keeper
 ***************************************************************************/
PRIVATE json_int_t since_of(hgobj gobj, const char *source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char kept[PATH_MAX];
    build_path(kept, sizeof(kept), priv->base, "kept", NULL);
    json_t *jn_sources = load_json_from_file(gobj, kept, ".sources.json", 0);
    json_int_t since_t = json_integer_value(json_object_get(
        json_object_get(json_object_get(jn_sources, source), "restore"), "since_t"));
    JSON_DECREF(jn_sources)
    return since_t;
}

/***************************************************************************
 *  Another program for the tests of the copies, with its seconds
 ***************************************************************************/
PRIVATE void write_to_tester(hgobj gobj, const char *program, int timeout)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_testers = gobj_match_children_tree(
        priv->keeper,
        json_pack("{s:s}", "__gclass_name__", "C_COPY_TESTER")
    );
    check(json_array_size(jn_testers) == 1, "8. the one that tests the copies");
    size_t idx; json_t *jn_tester;
    json_array_foreach(jn_testers, idx, jn_tester) {
        hgobj tester = (hgobj)(size_t)json_integer_value(jn_tester);
        gobj_write_str_attr(tester, "tr2restore_path", program);
        gobj_write_integer_attr(tester, "timeout", timeout);
    }
    gobj_free_iter(jn_testers);
}

/***************************************************************************
 *  The keeper said that it has a copy of the source, later than `before`
 ***************************************************************************/
PRIVATE BOOL is_stored(hgobj sender, const char *name, const char *before, char *copy_id, size_t size)
{
    json_t *jn_row = row_of(command(sender, "list-sources", json_object(), NULL), "name", name, "state", "stored");
    const char *stored = jn_row? kw_get_str(0, jn_row, "stored_copy_id", "", KW_REQUIRED): "";
    BOOL found = atoll(stored) > atoll(before)? TRUE: FALSE;
    if(found) {
        snprintf(copy_id, size, "%s", stored);
    }
    JSON_DECREF(jn_row)
    return found;
}

/***************************************************************************
 *  What the keeper has of the last copies is what the node has
 ***************************************************************************/
PRIVATE void compare(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    check(in_base(gobj, "diff -r -x arrival.json -x manifest.json copies/db/%s kept/test_node/db/%s",
        priv->db_before, priv->db_before), "the kept copy of the store is another one");
    check(in_base(gobj, "diff -r -x '*.part' files kept/test_node/files/%s/store",
        priv->files_before), "the kept version of the directory is another one");
    check(in_base(gobj, "test -z \"$(find kept/test_node -name '.part-*')\""), "something of a copy that did not end stays");
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void add_records(hgobj gobj, int n)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *tranger = gobj_read_pointer_attr(priv->store, "tranger");
    char content[4001];
    char key[32];
    for(int i = 0; i < n; i++) {
        md2_record_ex_t md = {0};
        for(size_t c = 0; c < sizeof(content) - 1; c++) {
            content[c] = (char)('a' + (priv->records*31 + (int)c*(priv->records%7 + 1))%26);
        }
        content[sizeof(content) - 1] = 0;
        snprintf(key, sizeof(key), "key%d", priv->records%20);
        if(tranger2_append_record(tranger, TOPIC_NAME, 946684800 + (uint64_t)priv->records*3600, 0, &md,
                json_pack("{s:s, s:s}", "id", key, "content", content)) < 0) {
            fail("A record cannot be appended", key);
        }
        priv->records++;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE hgobj create_sender(hgobj gobj, const char *name, const char *node, const char *output_service, BOOL directories)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char copies[PATH_MAX];
    char files[PATH_MAX];
    char lists[PATH_MAX];
    build_path(copies, sizeof(copies), priv->base, "copies", NULL);
    build_path(files, sizeof(files), priv->base, "files", NULL);
    build_path(lists, sizeof(lists), priv->base, "lists", NULL);
    json_t *jn_directories = json_array();
    if(directories) {
        json_array_append_new(jn_directories, json_pack("{s:s, s:s, s:s, s:[s]}",
            "name", "files",
            "path", files,
            "after", "db",
            "exclude", "*.part"
        ));
    }
    return gobj_create_service(name, C_COPY_SENDER, json_pack("{s:[s], s:o, s:s, s:s, s:s, s:i, s:i, s:i}",
        "copy_directories", copies,
        "directories", jn_directories,
        "lists_directory", lists,
        "node_name", node,
        "output_service", output_service,
        "chunk_size", 5000,
        "window", 20000,
        "copy_alert_after", directories? 86400: 1
    ), gobj_yuno());
}

/***************************************************************************
 *  A sender with a directory that goes at a time of the day: in DAILY_S, with
 *  the clock moved to there
 ***************************************************************************/
PRIVATE hgobj create_daily_sender(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    time_t now = time_in_seconds();
    priv->daily_t = (now/60 + 1)*60;
    clock_ahead = MAX(priv->daily_t - DAILY_S - now, 0);
    if(clock_ahead == 0) {
        priv->daily_t += 60;
        clock_ahead = priv->daily_t - DAILY_S - now;
    }
    char at[16];
    struct tm tm;
    localtime_r(&priv->daily_t, &tm);
    strftime(at, sizeof(at), "%H:%M", &tm);

    char files[PATH_MAX];
    char lists[PATH_MAX];
    build_path(files, sizeof(files), priv->base, "files", NULL);
    build_path(lists, sizeof(lists), priv->base, "lists", NULL);
    return gobj_create_service("copy_sender", C_COPY_SENDER, json_pack("{s:[{s:s, s:s, s:s}], s:s, s:s}",
        "directories",
            "name", "daily",
            "path", files,
            "at", at,
        "lists_directory", lists,
        "node_name", "test_node"
    ), gobj_yuno());
}

PRIVATE hgobj create_keeper(hgobj gobj, const char *name, const char *node, const char *input_service, const char *directory, int free_percent)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char copies[PATH_MAX];
    char tests[PATH_MAX];
    BOOL is_full = free_percent == 100? TRUE: FALSE;    // its directory of the tests is not good
    build_path(copies, sizeof(copies), priv->base, directory, NULL);
    build_path(tests, sizeof(tests), is_full? copies: priv->base, "tests", NULL);
    return gobj_create_service(name, C_ARCHIVE_KEEPER, json_pack("{s:s, s:s, s:s, s:i, s:[s], s:s, s:b, s:i, s:i, s:i, s:i, s:{s:{s:i, s:i}}}",
        "copies_directory", copies,
        "restore_test_directory", tests,
        "tr2restore_path", TR2RESTORE_BIN,
        "restore_test_days", 1,
        "allowed_nodes", node,
        "input_service", input_service,
        "require_client_certificate", 0,
        "stale_session_timeout", STALE_MS,
        "copies_kept", 2,
        "min_kept_days", 0,
        "min_free_percent", free_percent,
        "expected_copies",
            "test_node",
                "db", 1000,
                "never", 1
    ), gobj_yuno());
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void prepare(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    build_path(priv->base, sizeof(priv->base), getenv("HOME"), "tests_yuneta", "copy_shipping", NULL);
    if(is_directory(priv->base)) {
        rmrdir(priv->base);
    }
    mkrdir(priv->base, 02770);
    in_base(gobj, "mkdir -p stores copies files/a/b files/empty kept && "
        "echo '{\"test_node/never\": {\"first_t\": 1000, \"checked_t\": 0}}' >kept/.sources.json && "
        "for i in 1 2 3 4 5; do head -c 30000 /dev/urandom >files/a/file$i; done && "
        "head -c 50000 /dev/urandom >files/a/b/same; echo hello >files/one; touch files/zero files/half.part");

    char stores[PATH_MAX];
    char copies[PATH_MAX];
    build_path(stores, sizeof(stores), priv->base, "stores", "db", NULL);
    build_path(copies, sizeof(copies), priv->base, "copies", NULL);
    priv->store = gobj_create_service("store", C_TRANGER, json_pack("{s:s, s:b, s:i, s:s, s:i}",
        "path", stores,
        "master", 1,
        "on_critical_error", 0,
        "copy_directory", copies,
        "copies_kept", 1
    ), gobj_yuno());
    gobj_start(priv->store);
    tranger2_create_topic(gobj_read_pointer_attr(priv->store, "tranger"), TOPIC_NAME, "id", "",
        json_pack("{s:s}", "filename_mask", "%Y-%m-%d"), sf_string_key,
        json_pack("{s:s, s:s}", "id", "", "content", ""), 0);
    add_records(gobj, 300);

    priv->input_side = gobj_find_service("__input_side__", TRUE);
    gobj_subscribe_event(priv->input_side, EV_ON_MESSAGE, 0, gobj);
    priv->keeper = create_keeper(gobj, "archive_keeper", "test_node", "__input_side__", "kept", 1);
    gobj_start(priv->keeper);
    gobj_play(priv->keeper);
    priv->sender = create_sender(gobj, "copy_sender", "test_node", "__copy_side__", TRUE);
    gobj_start(priv->sender);
    gobj_play(priv->sender);
    priv->sender_archive = gobj_create_service("archive_sender", C_ARCHIVE_SENDER, json_object(), gobj_yuno());
    gobj_start(priv->sender_archive);
    check(gobj_play(priv->sender_archive) == 0, "1. a sender with no archive_directory, beside one of copies");
    int result = 0;
    json_t *jn_data = command(priv->sender_archive, "rescan", json_object(), &result);
    JSON_DECREF(jn_data)
    check(result == -1, "1. a scan of no archive");
    const sdata_desc_t *desc = gobj_command_desc(priv->sender_archive, NULL, TRUE);
    for(; desc && desc->name; desc++) {
        if(strcmp(desc->name, "help") != 0 && strcmp(desc->name, "authzs") != 0) {
            check((desc->flag & SDF_AUTHZ_X)? TRUE: FALSE, desc->name);
        }
    }
    priv->cutting = TRUE;
    command_ok(priv->store, "copy-store", json_object());
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void next_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step++;
    priv->polls = 0;
    priv->step_timeout = start_msectimer(STEP_TIMEOUT_MS);
    printf("  step %d\n", priv->step);
}

/***************************************************************************
 *  A frame written by hand, in one of the raw links
 ***************************************************************************/
PRIVATE void send_raw(hgobj gobj, int link, json_t *jn_frame, const char *data)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char *header = json2uglystr(jn_frame);
    JSON_DECREF(jn_frame)
    size_t size = strlen(header) + (data? 1 + strlen(data): 0);
    gbuffer_t *gbuf = gbuffer_create(size, size);
    gbuffer_append(gbuf, header, strlen(header) + (data? 1: 0));
    if(data) {
        gbuffer_append(gbuf, (void *)data, strlen(data));
    }
    GBMEM_FREE(header)
    gobj_send_event(priv->raw[link], EV_SEND_MESSAGE, json_pack("{s:I}", "gbuffer", (json_int_t)(size_t)gbuf), gobj);
}

/***************************************************************************
 *  The begin of a copy of another source, made from one that is here
 ***************************************************************************/
PRIVATE json_t *raw_begin(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char path[PATH_MAX];
    build_path(path, sizeof(path), priv->base, "copies", "db", priv->db_before, NULL);
    tr2_outgoing_t *out = tr2_open_outgoing(gobj, path, NULL, NULL);
    while(tr2_outgoing_step(out, 100) == TR2_SHIP_BUSY) {
    }
    json_t *jn_begin = tr2_outgoing_begin(out);
    tr2_close_outgoing(out);
    json_object_set_new(jn_begin, "cmd", json_string("copy-begin"));
    json_object_set_new(jn_begin, "node", json_string("test_node"));
    json_object_set_new(jn_begin, "copy", json_string(RAW_COPY));
    json_object_set_new(json_object_get(jn_begin, "manifest"), "database", json_string("db9"));
    json_object_set_new(json_object_get(jn_begin, "manifest"), "copy_id", json_string("1798000000"));
    return jn_begin;
}

/***************************************************************************
 *  The answers to the raw links are these ones, in this order. FALSE: some
 *  of them did not come yet
 ***************************************************************************/
PRIVATE BOOL got_answers(hgobj gobj, const char *expected[], size_t size)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_array_size(priv->jn_answers) < size) {
        return FALSE;
    }
    size_t idx; json_t *jn_answer;
    json_array_foreach(priv->jn_answers, idx, jn_answer) {
        if(idx >= size || strcmp(json_string_value(jn_answer), expected[idx]) != 0) {
            fail("An answer to a raw link is another one", json_string_value(jn_answer));
        }
    }
    json_array_clear(priv->jn_answers);
    return TRUE;
}

/***************************************************************************
 *  The two sources are stored after the last step
 ***************************************************************************/
PRIVATE BOOL both_stored(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char db[32];
    char files[32];
    if(!is_stored(priv->sender, "db", priv->db_before, db, sizeof(db)) ||
            !is_stored(priv->sender, "files", priv->files_before, files, sizeof(files))) {
        return FALSE;
    }
    snprintf(priv->db_before, sizeof(priv->db_before), "%s", db);
    snprintf(priv->files_before, sizeof(priv->files_before), "%s", files);
    return TRUE;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  Which raw link it is. -1: none
 ***************************************************************************/
PRIVATE int raw_link(hgobj gobj, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i = 0; i < RAW_LINKS; i++) {
        if(priv->raw[i] == src) {
            return i;
        }
    }
    return -1;
}

/***************************************************************************
 *  A raw link
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->raw_open[raw_link(gobj, src)] = TRUE;

    KW_DECREF(kw);
    return 0;
}

PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->raw_closes++;

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A frame reached the keeper, or an answer a raw link
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int link = raw_link(gobj, src);
    if(link >= 0) {
        gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
        json_t *jn_answer = json_loadb(gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf), 0, 0);
        const char *cmd = kw_get_str(gobj, jn_answer, "cmd", "", KW_REQUIRED);
        if(strcmp(cmd, "copy-ack") != 0) {
            const char *msg = kw_get_str(gobj, jn_answer, "msg", "", 0);
            json_array_append_new(priv->jn_answers, json_sprintf("%d %s%s%s", link + 1, cmd, msg[0]? " ": "", msg));
        }
        JSON_DECREF(jn_answer)
        KW_DECREF(kw);
        return 0;
    }

    if(priv->cutting && ++priv->frames >= CUT_FRAMES) {
        priv->frames = 0;
        priv->cuts++;
        priv->cutting = priv->cuts < CUTS;
        gobj_post_event(gobj, EV_CUT_LINK, 0, gobj);
        if(priv->cuts == 2) {
            /*
             *  A new copy: the one that is on its way is removed
             */
            add_records(gobj, 30);
            command_ok(priv->store, "copy-store", json_object());
        }
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_cut_link(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    hgobj channel = gobj_find_child(gobj_find_service("__copy_side__", TRUE), json_pack("{s:s}", "__gclass_name__", C_CHANNEL));
    gobj_send_event(channel, EV_DROP, 0, gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    KW_DECREF(kw);
    priv->polls++;
    if(priv->step > 0 && test_msectimer(priv->step_timeout)) {
        char detail[32];
        snprintf(detail, sizeof(detail), "step %d", priv->step);
        fail("A step does not end", detail);
        json_t *jn_rows = command(priv->sender, "list-sources", json_object(), NULL);
        gobj_trace_json(gobj, jn_rows, "list-sources");
        JSON_DECREF(jn_rows)
        jn_rows = command(priv->keeper, "list-copies", json_object(), NULL);
        gobj_trace_json(gobj, jn_rows, "list-copies");
        JSON_DECREF(jn_rows)
        set_yuno_must_die();
        clear_timeout0(priv->timer);
        return 0;
    }

    json_t *jn_row;
    switch(priv->step) {
        case 0:
            prepare(gobj);
            next_step(gobj);
            break;

        case 1:
            if(priv->cuts < CUTS || !both_stored(gobj)) {
                break;
            }
            compare(gobj);
            check(in_base(gobj, "test $(ls kept/test_node/db | wc -l) = 2"), "1. the store has one copy, and store.json");
            jn_row = row_of(command(priv->keeper, "list-copies", json_object(), NULL), "name", "db", "state", "whole");
            check(json_is_false(json_object_get(jn_row, "late")) && kw_get_int(0, jn_row, "expected_hours", 0, 0) == 1000 &&
                strcmp(kw_get_str(0, jn_row, "node_uuid", "", 0), node_uuid()) == 0 &&
                kw_get_int(0, jn_row, "bytes_new", 0, 0) > 1000000, "1. the row of the store");
            JSON_DECREF(jn_row)
            jn_row = row_of(command(priv->keeper, "list-copies", json_object(), NULL), "name", "never", "state", "missing");
            check(json_is_true(json_object_get(jn_row, "late")), "1. the row of the one that never came");
            JSON_DECREF(jn_row)
            check(has_alert("copy_late", "test_node/never"), "1. the alert of the one that never came");
            check(!has_alert("copy_late", "test_node/db"), "1. the store is not late");

            in_base(gobj, "rm files/one && head -c 7000 /dev/urandom >files/two");
            add_records(gobj, 5);
            priv->bytes_before = gobj_read_integer_attr(priv->keeper, "copies_bytes_received");
            command_ok(priv->store, "copy-store", json_object());
            next_step(gobj);
            break;

        case 2:
            if(!both_stored(gobj)) {
                break;
            }
            compare(gobj);
            check(gobj_read_integer_attr(priv->keeper, "copies_bytes_received") - priv->bytes_before < 200000,
                "2. more than what changed was sent");
            check(in_base(gobj, "test $(stat -c %%h kept/test_node/files/%s/store/a/b/same) = 2 && "
                "test $(ls -d kept/test_node/files/*/ | wc -l) = 2 && ls kept/test_node/files/*/store/one >/dev/null",
                priv->files_before), "2. the version of before");
            gobj_pause(priv->sender);
            next_step(gobj);
            break;

        case 3:
            /*
             *  Its connection has to be closed, and then a new sender with no memory
             */
            if(priv->polls < 20) {
                break;
            }
            gobj_stop(priv->sender);
            gobj_destroy(priv->sender);
            priv->sender = create_sender(gobj, "copy_sender", "test_node", "__copy_side__", TRUE);
            gobj_start(priv->sender);
            gobj_play(priv->sender);
            snprintf(priv->db_before, sizeof(priv->db_before), "0");
            snprintf(priv->files_before, sizeof(priv->files_before), "0");
            next_step(gobj);
            break;

        case 4:
            if(!both_stored(gobj)) {
                break;
            }
            check(gobj_read_integer_attr(priv->sender, "bytes_sent") == 0, "3. it sent something that is in the keeper");
            check(in_base(gobj, "test $(ls -d kept/test_node/files/*/ | wc -l) = 2 && test $(ls lists/files | wc -l) = 1"),
                "3. another version of a directory that is the same");
            compare(gobj);

            check(in_base(gobj, "printf XXXXXXXX | dd of=kept/test_node/files/%s/store/a/b/same conv=notrunc 2>/dev/null",
                priv->files_before), "4. the damage");
            command_ok(priv->keeper, "check-copy", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "files"));
            next_step(gobj);
            break;

        case 5:
            jn_row = row_of(command(priv->keeper, "list-copies", json_object(), NULL),
                "copy_id", priv->files_before, "check", "damaged");
            if(!jn_row) {
                break;
            }
            check(kw_get_int(0, jn_row, "damaged_files", 0, 0) == 1, "4. the damaged file");
            JSON_DECREF(jn_row)
            {
                char id[80];
                snprintf(id, sizeof(id), "test_node/files/%s", priv->files_before);
                check(has_alert("copy_damaged", id), "4. the alert of the damaged copy");
                in_base(gobj, "echo three >files/three");
                command_ok(priv->store, "copy-store", json_object());
            }
            next_step(gobj);
            break;

        case 6:
            {
                char damaged[32];
                char id[80];
                snprintf(damaged, sizeof(damaged), "%s", priv->files_before);
                if(!both_stored(gobj)) {
                    break;
                }
                compare(gobj);      // the damaged file came again
                snprintf(id, sizeof(id), "test_node/files/%s", damaged);
                check(has_alert("copy_damaged", id), "4. the damaged copy is there yet");
                command_ok(priv->keeper, "delete-copy", json_pack("{s:s, s:s, s:s}",
                    "copy_node", "test_node", "copy_name", "files", "copy_id", damaged));
                check(!has_alert("copy_damaged", id), "4. the damaged copy is not there");
            }
            next_step(gobj);
            break;

        case 7:
            /*
             *  And the copy is older than the copy_alert_after of the next sender
             */
            if(priv->polls < 40 || !in_base(gobj, "test -z \"$(ls -A kept/test_node/files | grep '^.old-')\"")) {
                break;
            }
            check(in_base(gobj, "test $(ls -d kept/test_node/files/*/ | wc -l) = 1"), "4. the other version stays");
            compare(gobj);
            gobj_pause(priv->sender);
            next_step(gobj);
            break;

        case 8:
            /*
             *  The keeper tested the two copies alone (restore_test_days)
             */
            if(!is_restore(gobj, "db", "ok") || !is_restore(gobj, "files", "ok")) {
                break;
            }
            check(in_base(gobj, "test -z \"$(ls -A tests | grep -v lock)\""), "8. what was restored stays");
            jn_row = newest_row(gobj, "db");
            check(strcmp(kw_get_str(0, jn_row, "copy_id", "", 0), priv->db_before) == 0 &&
                kw_get_int(0, jn_row, "copies", 0, KW_REQUIRED) == 2 && kw_get_int(0, jn_row, "damaged_copies", -1, KW_REQUIRED) == 0 &&
                !kw_get_str(0, jn_row, "arriving_copy_id", "?", KW_REQUIRED)[0],
                "8. the newest copy of the store");
            check(kw_get_str(0, jn_row, "restored_copy_id", "", KW_REQUIRED)[0] != 0 &&
                kw_get_int(0, jn_row, "restored_t", 0, KW_REQUIRED) > 0 && !kw_get_str(0, jn_row, "restore_error", "", KW_REQUIRED)[0],
                "8. the copy that was restored");
            check(kw_get_int(0, jn_row, "restore_test_days", 0, KW_REQUIRED) == 1 &&
                !kw_get_bool(0, jn_row, "restore_late", 1, KW_REQUIRED), "8. a source that was restored now is late");
            JSON_DECREF(jn_row)
            jn_row = newest_row(gobj, "never");
            check(strcmp(kw_get_str(0, jn_row, "state", "", 0), "missing") == 0 &&
                kw_get_int(0, jn_row, "copies", -1, KW_REQUIRED) == 0, "8. the row of the one that never came");
            JSON_DECREF(jn_row)
            jn_row = command(priv->keeper, "list-copies", json_pack("{s:b}", "newest", 1), NULL);
            check(json_array_size(jn_row) == 3, "8. one row for each source");
            JSON_DECREF(jn_row)

            in_base(gobj, "truncate -s -1 kept/test_node/files/%s/store/a/file1", priv->files_before);
            command_ok(priv->keeper, "test-restore", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "files"));
            check(is_restore(gobj, "files", "testing"), "8. it is testing");
            next_step(gobj);
            break;

        case 9:
            if(is_restore(gobj, "files", "testing")) {
                break;
            }
            jn_row = newest_row(gobj, "files");
            check(strcmp(kw_get_str(0, jn_row, "restore_state", "", 0), "failed") == 0 &&
                strstr(kw_get_str(0, jn_row, "restore_error", "", KW_REQUIRED), "shorter") != NULL &&
                strcmp(kw_get_str(0, jn_row, "restore_tested_copy_id", "", KW_REQUIRED), priv->files_before) == 0 &&
                kw_get_str(0, jn_row, "restored_copy_id", "", KW_REQUIRED)[0] != 0, "8. a copy that cannot be restored");
            JSON_DECREF(jn_row)
            check(has_alert("restore_failed", "test_node/files"), "8. its alert");
            check(!has_alert("restore_failed", "test_node/db"), "8. the alert of the other one");
            check(in_base(gobj, "test -z \"$(ls -A tests | grep -v lock)\""), "8. what was restored of a bad one stays");
            in_base(gobj, "truncate -s +1 kept/test_node/files/%s/store/a/file1", priv->files_before);
            in_base(gobj, "mv tests tests_away");
            command_ok(priv->keeper, "test-restore", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "files"));
            next_step(gobj);
            break;

        case 10:
            if(is_restore(gobj, "files", "testing")) {
                break;
            }
            jn_row = newest_row(gobj, "files");
            check(strcmp(kw_get_str(0, jn_row, "restore_state", "", 0), "failed") == 0 &&
                strstr(kw_get_str(0, jn_row, "restore_error", "", KW_REQUIRED), "shorter") != NULL,
                "8. a test that was not done takes out the failed one");
            JSON_DECREF(jn_row)
            check(has_alert("restore_failed", "test_node/files"), "8. a test that was not done ends the alert");
            in_base(gobj, "mv tests_away tests");
            command_ok(priv->keeper, "test-restore", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "files"));
            next_step(gobj);
            break;

        case 11:
            if(!is_restore(gobj, "files", "ok")) {
                break;
            }
            check(!has_alert("restore_failed", "test_node/files"), "8. the alert is over");
            check(in_base(gobj, "printf '#!/bin/sh\\nexec sleep 3600\\n' >hung && chmod +x hung"), "8. a program that hangs");
            {
                char hung[PATH_MAX];
                build_path(hung, sizeof(hung), priv->base, "hung", NULL);
                write_to_tester(gobj, hung, 1);
            }
            command_ok(priv->keeper, "test-restore", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "files"));
            next_step(gobj);
            break;

        case 12:
            if(is_restore(gobj, "files", "testing")) {
                break;
            }
            jn_row = newest_row(gobj, "files");
            check(strcmp(kw_get_str(0, jn_row, "restore_state", "", 0), "not_done") == 0 &&
                strstr(kw_get_str(0, jn_row, "restore_error", "", KW_REQUIRED), "did not end in 1 seconds") != NULL,
                "8. a test that does not end");
            JSON_DECREF(jn_row)
            check(!has_alert("restore_failed", "test_node/files"), "8. a test that does not end has the alert of a bad copy");
            write_to_tester(gobj, TR2RESTORE_BIN, 0);
            command_ok(priv->keeper, "test-restore", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "files"));
            next_step(gobj);
            break;

        case 13:
            if(!is_restore(gobj, "files", "ok")) {
                break;
            }
            /*
             *  A program that waits until the copy is removed, and says then
             *  what tr2restore says: a file of the copy cannot be read. With no
             *  copy it is to remove what a test left: that is for tr2restore
             */
            check(in_base(gobj, "echo '{\"result\": \"bad\", \"error\": \"a file of the copy cannot be read\"}' >removed.json"),
                "8. what the program says");
            check(in_base(gobj, "printf '#!/bin/sh\\n[ $# -gt 2 ] || exec " TR2RESTORE_BIN " \"$@\"\\n"
                "for copy in \"$@\"; do :; done\\nwhile [ -d \"$copy\" ]; do sleep 0.05; done\\n"
                "cat \"$(dirname \"$0\")/removed.json\"\\nexit 1\\n' >removed && chmod +x removed"), "8. a program that waits");
            {
                char removed[PATH_MAX];
                build_path(removed, sizeof(removed), priv->base, "removed", NULL);
                write_to_tester(gobj, removed, 0);
            }
            command_ok(priv->keeper, "test-restore", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "db"));
            next_step(gobj);
            break;

        case 14:
            /*
             *  The newest copy of the store is removed while it is tested:
             *  the test says nothing of it, and the log does not call it bad
             *  (main_test3.c expects no warning of this)
             */
            if(priv->polls == 2) {
                check(is_restore(gobj, "db", "testing"), "8. the test of a copy that is there ended");
                command_ok(priv->keeper, "delete-copy", json_pack("{s:s, s:s, s:s}",
                    "copy_node", "test_node", "copy_name", "db", "copy_id", priv->db_before));
            }
            if(priv->polls < 3 || is_restore(gobj, "db", "testing")) {
                break;
            }
            jn_row = newest_row(gobj, "db");
            check(strcmp(kw_get_str(0, jn_row, "restore_state", "", 0), "ok") == 0 &&
                !kw_get_str(0, jn_row, "restore_error", "", KW_REQUIRED)[0] &&
                strcmp(kw_get_str(0, jn_row, "copy_id", "", 0), priv->db_before) != 0,
                "8. a copy removed in the middle of its test");
            JSON_DECREF(jn_row)
            check(!has_alert("restore_failed", "test_node/db"), "8. a copy removed in the middle has the alert of a bad one");
            write_to_tester(gobj, TR2RESTORE_BIN, 0);
            command_ok(priv->keeper, "test-restore", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "files"));
            next_step(gobj);
            break;

        case 15:
            if(!is_restore(gobj, "files", "ok")) {
                break;
            }
            {
                int result = 0;
                json_t *jn_data = command(priv->keeper, "test-restore",
                    json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "never"), &result);
                JSON_DECREF(jn_data)
                check(result == -1, "8. a test of what is not here");
            }
            next_step(gobj);
            break;

        case 16:
            if(priv->polls < 20) {
                break;
            }
            gobj_stop(priv->sender);
            gobj_destroy(priv->sender);
            priv->sender = create_daily_sender(gobj);
            gobj_start(priv->sender);
            gobj_play(priv->sender);
            next_step(gobj);
            break;

        case 17:
            {
                char daily[32];
                snprintf(daily, sizeof(daily), "%ld", (long)priv->daily_t - 1);
                if(!is_stored(priv->sender, "daily", daily, daily, sizeof(daily))) {
                    break;
                }
                check(atoll(daily) < (long long)priv->daily_t + STEP_TIMEOUT_MS/1000, "5. the time of the version");
                check(in_base(gobj, "test $(ls -d kept/test_node/daily/*/ | wc -l) = 2"),
                    "5. the version of the start, and the one of its time");
                check(in_base(gobj, "diff -r files kept/test_node/daily/%s/store", daily), "5. the version is another one");
            }

            priv->keeper_full = create_keeper(gobj, "archive_keeper_full", "other_node", "__input_full__", "kept_full", 100);
            gobj_start(priv->keeper_full);
            gobj_play(priv->keeper_full);
            priv->sender_full = create_sender(gobj, "copy_sender_full", "other_node", "__copy_full__", FALSE);
            gobj_start(priv->sender_full);
            gobj_play(priv->sender_full);
            next_step(gobj);
            break;

        case 18:
            if(!has_alert("copies_disk_low", "other_node/db") || !has_alert("copy_not_shipped", "db")) {
                break;
            }
            jn_row = row_of(command(priv->sender_full, "list-sources", json_object(), NULL), "name", "db", "state", "failed");
            check(strstr(kw_get_str(0, jn_row, "cause", "", 0), "the keeper refused it")? TRUE: FALSE, "6. the cause");
            JSON_DECREF(jn_row)
            check(in_base(gobj, "test -z \"$(find kept_full -path '*/store/*' -type f)\""), "6. no file of it is in the disk");
            {
                int result = 0;
                json_t *jn_data = command(priv->keeper_full, "test-restore",
                    json_pack("{s:s, s:s}", "copy_node", "other_node", "copy_name", "db"), &result);
                JSON_DECREF(jn_data)
                check(result == -1, "8. a keeper with no good directory for the tests");
            }
            gobj_pause(priv->sender_full);
            gobj_pause(priv->keeper_full);

            priv->jn_answers = json_array();
            for(int i = 0; i < RAW_LINKS; i++) {
                priv->raw[i] = gobj_find_service(i == 0? "__raw1__": "__raw2__", TRUE);
                gobj_subscribe_event(priv->raw[i], 0, 0, gobj);
                gobj_start_tree(priv->raw[i]);
            }
            next_step(gobj);
            break;

        case 19:
            if(!priv->raw_open[0] || !priv->raw_open[1]) {
                break;
            }
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:s}", "cmd", "copy-begin", "node", "../x", "copy", RAW_COPY), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:s}", "cmd", "copy-begin", "node", "other_node", "copy", RAW_COPY), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:i}", "cmd", "copy-begin", "node", 1), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:i, s:i}", "cmd", "copy-data", "copy", RAW_COPY, "line", 0, "offset", 0), "data");
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:i, s:i}", "cmd", "copy-data", "copy", RAW_COPY, "line", 0, "offset", 4), "more");
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:s}", "cmd", "copy-begin", "node", "test_node", "copy", "../../x/1798000000"), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:s}", "cmd", "copy-begin", "node", "test_node", "copy", RAW_COPY), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:s}", "cmd", "copy-other", "copy", RAW_COPY), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:s}", "cmd", "begin", "node", "test_node", "batch", "db/topic/key/2000-01-01@1"), NULL);
            send_raw(gobj, 0, raw_begin(gobj), NULL);
            next_step(gobj);
            break;

        case 20:
            {
                const char *expected[] = {
                    "1 copy-refused the node is not a plain name",
                    "1 copy-refused the node is not in allowed_nodes",
                    "1 copy-refused the node is not a plain name",
                    "1 copy-refused a part of a copy that nobody began",
                    "1 copy-refused its name is not <name>/<copy_id>",
                    "1 copy-refused its list has no size, or no sha256",
                    "1 copy-refused its cmd is not one of the copies",
                    "1 refused this keeper takes no batches, it has no backup_directory",
                    "1 copy-want",
                };
                if(!got_answers(gobj, expected, ARRAY_SIZE(expected))) {
                    break;
                }
            }
            check(in_base(gobj, "test ! -e x && test ! -e kept/x && test ! -e kept/other_node"), "7. a directory of a refused copy");
            send_raw(gobj, 1, raw_begin(gobj), NULL);
            next_step(gobj);
            break;

        case 21:
            {
                const char *expected[] = {
                    "2 copy-refused another channel brings a copy of the same source",
                };
                if(priv->polls < 3*STALE_MS/2/POLL_MS || !got_answers(gobj, expected, ARRAY_SIZE(expected))) {
                    break;
                }
            }
            check(priv->raw_closes == 0, "7. a link was dropped");
            send_raw(gobj, 1, raw_begin(gobj), NULL);
            next_step(gobj);
            break;

        case 22:
            {
                const char *expected[] = {
                    "2 copy-want",
                };
                if(priv->raw_closes == 0 || !got_answers(gobj, expected, ARRAY_SIZE(expected))) {
                    break;
                }
            }
            check(priv->raw_closes == 1, "7. the other link was dropped");
            jn_row = row_of(command(priv->keeper, "list-copies", json_object(), NULL), "name", "db9", "state", "arriving");
            check(jn_row? TRUE: FALSE, "7. the row of the copy that arrives");
            JSON_DECREF(jn_row)
            jn_row = newest_row(gobj, "db9");
            check(strcmp(kw_get_str(0, jn_row, "arriving_copy_id", "", KW_REQUIRED), "1798000000") == 0, "7. the copy that arrives, with newest");
            JSON_DECREF(jn_row)
            command_ok(priv->keeper, "delete-copy", json_pack("{s:s, s:s, s:s}",
                "copy_node", "test_node", "copy_name", "db9", "copy_id", "1798000000"));
            next_step(gobj);
            break;

        case 23:
            {
                const char *expected[] = {
                    "2 copy-refused somebody deleted it in the keeper while it arrived",
                };
                if(!got_answers(gobj, expected, ARRAY_SIZE(expected))) {
                    break;
                }
            }
            jn_row = row_of(command(priv->keeper, "list-copies", json_object(), NULL), "name", "db9", "state", "arriving");
            check(jn_row? FALSE: TRUE, "7. the row of a copy that was deleted");
            JSON_DECREF(jn_row)
            for(int i = 0; i < RAW_LINKS; i++) {
                gobj_stop_tree(priv->raw[i]);
            }
            gobj_pause(priv->sender_archive);
            gobj_pause(priv->sender);
            gobj_pause(priv->keeper);
            gobj_stop(priv->keeper);
            {
                hgobj keeper = create_keeper(gobj, "archive_keeper_tests", "other_node", "__input_full__", "tests/.restore-test/kept", 10);
                gobj_start(keeper);
                gobj_stop(keeper);
                gobj_destroy(keeper);
                // not made yet: the tests would remove it too
                in_base(gobj, "rm -rf tests/.restore-test");
                // also through a link to tests, and where it cannot be known
                in_base(gobj, "ln -s tests link_to_tests");
                const char *batches[] = {
                    "tests/.restore-test.new/batches",
                    "link_to_tests/.restore-test/batches",
                    "not_made/../tests/batches"
                };
                for(int i = 0; i < (int)ARRAY_SIZE(batches); i++) {
                    char name[NAME_MAX];
                    snprintf(name, sizeof(name), "archive_keeper_new%d", i);
                    keeper = create_keeper(gobj, name, "other_node", "__input_full__", "copies_of_other", 10);
                    json_t *jn_batches = json_pack("[o]", json_sprintf("%s/%s", priv->base, batches[i]));
                    gobj_write_new_json_attr(gobj_find_child(keeper, json_pack("{s:s}", "__gclass_name__", "C_COPY_KEEPER")),
                        "other_directories", jn_batches);   // owned
                    gobj_start(keeper);
                    gobj_stop(keeper);
                    gobj_destroy(keeper);
                }
                in_base(gobj, "rm link_to_tests");
                // a name that only begins as theirs is of another
                keeper = create_keeper(gobj, "archive_keeper_old", "other_node", "__input_full__", "tests/.restore-test-old", 10);
                gobj_start(keeper);
                gobj_stop(keeper);
                gobj_destroy(keeper);
                in_base(gobj, "rm -rf tests/.restore-test-old copies_of_other");
            }
            make_tests_old(gobj, "not_done");
            // a copy cut in the middle, the first row of its source
            check(in_base(gobj, "cp -r kept/test_node/db/$(ls kept/test_node/db | grep '^[0-9]*$' | tail -1) "
                "kept/test_node/db/.part-1999999999"), "8. a copy that did not end");
            gobj_start(priv->keeper);
            jn_row = row_of(command(priv->keeper, "list-copies", json_object(), NULL), "name", "db", "state", "arriving");
            check(jn_row? TRUE: FALSE, "8. the row of the copy that did not end");
            JSON_DECREF(jn_row)
            jn_row = newest_row(gobj, "db");
            check(kw_get_bool(0, jn_row, "restore_late", 0, KW_REQUIRED), "8. a source with no good test for days is not late");
            JSON_DECREF(jn_row)
            check(!has_alert("restore_late", "test_node/db"), "8. the alert of a keeper that does not play");
            gobj_play(priv->keeper);
            next_step(gobj);
            break;

        case 24:
            if(!has_alert("restore_late", "test_node/db") || since_of(gobj, "test_node/files") == 0) {
                break;
            }
            check(!has_alert("restore_late", "test_node/files"), "8. the alert of one that begins to count now");
            command_ok(priv->keeper, "test-restore", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "db"));
            next_step(gobj);
            break;

        case 25:
            if(!is_restore(gobj, "db", "ok")) {
                break;
            }
            check(!has_alert("restore_late", "test_node/db"), "8. the alert of a source that was restored now");
            in_base(gobj, "rm -rf kept/test_node/db/.part-1999999999");
            gobj_pause(priv->keeper);
            gobj_stop(priv->keeper);
            make_tests_old(gobj, "ok");
            // an older copy, for after the one that is removed
            check(in_base(gobj, "cd kept/test_node/db && last=$(ls | grep '^[0-9]*$' | tail -1) && "
                "if [ $(ls | grep -c '^[0-9]*$') = 1 ]; then cp -r $last $((last - 1)) && "
                "sed -i \"s/$last/$((last - 1))/\" $((last - 1))/manifest.json; fi"), "8. an older copy of db");
            {
                char removed[PATH_MAX];
                build_path(removed, sizeof(removed), priv->base, "removed", NULL);
                write_to_tester(gobj, removed, 0);
            }
            gobj_start(priv->keeper);
            gobj_play(priv->keeper);
            jn_row = newest_row(gobj, "db");
            snprintf(priv->db_before, sizeof(priv->db_before), "%s", kw_get_str(0, jn_row, "copy_id", "", KW_REQUIRED));
            check(kw_get_int(0, jn_row, "copies", 0, KW_REQUIRED) > 1, "8. the two copies of db");
            JSON_DECREF(jn_row)
            command_ok(priv->keeper, "test-restore", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "db"));
            next_step(gobj);
            break;

        case 26:
            /*
             *  The same as in 14, for days: no test ends, and somebody has to
             *  know it
             */
            if(priv->polls == 2) {
                check(is_restore(gobj, "db", "testing"), "8. the test of a copy that is there ended, the second time");
                check(!has_alert("restore_late", "test_node/db"), "8. the alert before the copy is removed");
                command_ok(priv->keeper, "delete-copy", json_pack("{s:s, s:s, s:s}",
                    "copy_node", "test_node", "copy_name", "db", "copy_id", priv->db_before));
            }
            if(priv->polls < 3 || !has_alert("restore_late", "test_node/db")) {
                break;
            }
            write_to_tester(gobj, TR2RESTORE_BIN, 0);
            gobj_pause(priv->keeper);       // the test of the copy of before is on, with the program that waits
            gobj_play(priv->keeper);
            command_ok(priv->keeper, "test-restore", json_pack("{s:s, s:s}", "copy_node", "test_node", "copy_name", "db"));
            next_step(gobj);
            break;

        case 27:
            if(!is_restore(gobj, "db", "ok")) {
                break;
            }
            check(!has_alert("restore_late", "test_node/db"), "8. the alert after a test that ended");
            gobj_pause(priv->keeper);
            next_step(gobj);
            break;

        case 28:
            if(priv->polls == 20) {
                gobj_stop(priv->sender_archive);
                gobj_stop(priv->sender_full);
                gobj_stop(priv->keeper_full);
                gobj_stop(priv->sender);
                gobj_unsubscribe_event(priv->input_side, EV_ON_MESSAGE, 0, gobj);
                gobj_stop(priv->keeper);
                gobj_stop(priv->store);
            }
            if(priv->polls >= 40) {
                clear_timeout0(priv->timer);
                set_yuno_must_die();
            }
            break;
    }
    return 0;
}

/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create  = mt_create,
    .mt_destroy = mt_destroy,
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST3);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_CUT_LINK);

/***************************************************************************
 *          Create the GClass
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function", "%s", __FUNCTION__,
            "msgset",   "%s", MSGSET_INTERNAL,
            "msg",      "%s", "GClass ALREADY created",
            "gclass",   "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_ON_MESSAGE,             ac_on_message,          0},
        {EV_ON_OPEN,                ac_on_open,             0},
        {EV_ON_CLOSE,               ac_on_close,            0},
        {EV_CUT_LINK,               ac_cut_link,            0},
        {EV_TIMEOUT_PERIODIC,       ac_timeout,             0},
        {EV_STOPPED,                0,                      0},     // the timer
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE, st_idle},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_ON_MESSAGE,             0},
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_CUT_LINK,               0},
        {EV_TIMEOUT_PERIODIC,       0},
        {EV_STOPPED,                0},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,  // Local methods table (LMETHOD)
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // Authorization table
        0,  // Command table
        s_user_trace_level,
        0   // GClass flags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_test3(void)
{
    return create_gclass(C_TEST3);
}
