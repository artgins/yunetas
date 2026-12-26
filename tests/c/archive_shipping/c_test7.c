/****************************************************************************
 *          C_TEST7.C
 *
 *          The check of the bytes of a live replica, over a link.
 *
 *          A yuno of the node "test_node" has two stores, first/db1 and
 *          first/db2, with their replicas in the keeper. All is in this yuno, over tcp.
 *
 *          1. The two checks that are asked for at once: one waits for the other. And
 *             what cannot be checked.
 *          2. A byte of the replica db1 changes. The check is asked for with no link, and it
 *             waits for it. It finds the file, and says it: the list, the alert.
 *             The alert is there after the keeper starts again.
 *          3. With `repair` the file comes again. Another check says that all is good.
 *          4. 31 days later the two are checked, and nobody asked for it. One of them
 *             finds a file that changed.
 *          5. delete-replica: the alert is over, and what comes again has no check.
 *          6. The link is cut while a check is on: it goes on in the next one.
 *          7. A new base in the middle of a check: it begins again.
 *          8. An answer that is not one, from the node: the link is refused, and the
 *             check is tried again later, or when somebody asks for it.
 *          9. A replica that is promoted has no check and no alert.
 *
 *          The steps are watched with a timer: a test driver, not a yuno.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <sys/stat.h>
#include "c_test7.h"
#include "c_archive_keeper.h"
#include "c_replica_keeper.h"
#include "c_replica_sender.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TOPIC_NAME      "readings"
#define STORES          2
#define POLL_MS         50
#define STEP_TIMEOUT_MS 60000     // no measure of speed: hard disks under ctest -j8
#define FIRST_NODE      "test_node"
#define DAY_S           (24*60*60)

/***************************************************************************
 *  The clock of the yuno (--wrap): it only goes forward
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
    hgobj stores[STORES];
    hgobj keeper;
    hgobj replica_keeper;           // the child of keeper
    hgobj sender;
    int step;
    int polls;                      // of this step
    uint64_t step_timeout;
    int records;
    char base[PATH_MAX];
    json_int_t checked_t;           // of db1
    json_t *kw_begin;               // the last replica-begin of db1, as the keeper received it
    BOOL answer_badly;              // to the next look of the keeper at db1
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

    KW_DECREF(priv->kw_begin)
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
 *  A shell command in the directory of the test. Never system(): with SIGCHLD
 *  blocked each child wakes up the read of the signals of the yuno, and at the
 *  128th the kernel ends that read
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
    char *const argv[] = {"sh", "-c", cmd, NULL};
    return run_process2("/bin/sh", argv) == 0? TRUE: FALSE;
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
 *  A row of list-replicas, or of list-replicated: yours, or NULL
 ***************************************************************************/
PRIVATE json_t *kept_row(hgobj gobj, const char *node, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return row_of(command(priv->keeper, "list-replicas", json_object(), NULL), "node", node, "name", name);
}

PRIVATE json_t *sent_row(hgobj sender, const char *name)
{
    return row_of(command(sender, "list-replicated", json_object(), NULL), "name", name, "name", name);
}

/***************************************************************************
 *  A field of a row, that is not needed any more
 ***************************************************************************/
PRIVATE BOOL row_says(json_t *jn_row, const char *field, const char *value)     // owned
{
    const char *text = json_string_value(json_object_get(jn_row, field));
    BOOL found = (text && strcmp(text, value) == 0)? TRUE: FALSE;
    JSON_DECREF(jn_row)
    return found;
}

PRIVATE BOOL has_all(hgobj gobj, hgobj sender, const char *node, const char *name)     // in its log, or in its tree
{
    json_t *jn_sent = sent_row(sender, name);
    json_t *jn_kept = kept_row(gobj, node, name);
    BOOL even = (jn_sent && jn_kept &&
        kw_get_int(0, jn_sent, "since_t", -1, KW_REQUIRED) == 0 &&
        kw_get_int(0, jn_kept, "behind_s", -1, KW_REQUIRED) == 0 &&
        strcmp(kw_get_str(0, jn_kept, "state", "", KW_REQUIRED), "following") == 0)? TRUE: FALSE;
    JSON_DECREF(jn_sent)
    JSON_DECREF(jn_kept)
    return even;
}

PRIVATE BOOL is_even(hgobj gobj, hgobj sender, const char *node, const char *name, const char *path)
{
    return (has_all(gobj, sender, node, name) && in_base(gobj, "diff -r %s kept/%s/%s/tree-*/store >diff.txt 2>&1", path, node, name))? TRUE: FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *names[STORES] = {"db1", "db2"};

PRIVATE BOOL all_even(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i = 0; i < STORES; i++) {
        char path[32];
        snprintf(path, sizeof(path), "first/%s", names[i]);
        if(!is_even(gobj, priv->sender, FIRST_NODE, names[i], path)) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  check-replica, and what its row says of the check
 ***************************************************************************/
PRIVATE void ask_for_check(hgobj gobj, const char *name, BOOL repair, int expected, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int result = -99;
    json_t *jn_data = command(priv->keeper, "check-replica", json_pack("{s:s, s:s, s:b}",
        "replica_node", FIRST_NODE,
        "replica_name", name,
        "repair", repair
    ), &result);
    JSON_DECREF(jn_data)
    if(result != expected) {
        fail("The result of check-replica is another one", what);
    }
}

PRIVATE BOOL check_is(hgobj gobj, const char *name, const char *value)
{
    return row_says(kept_row(gobj, FIRST_NODE, name), "check", value);
}

PRIVATE json_int_t number_in_row(hgobj gobj, const char *name, const char *field)
{
    json_t *jn_row = kept_row(gobj, FIRST_NODE, name);
    json_int_t number = kw_get_int(0, jn_row, field, -1, KW_REQUIRED);
    JSON_DECREF(jn_row)
    return number;
}

PRIVATE BOOL it_differs(hgobj gobj, const char *name)      // in the file that change_a_byte() changes
{
    char id[64];
    snprintf(id, sizeof(id), "%s/%s", FIRST_NODE, name);
    json_t *jn_row = kept_row(gobj, FIRST_NODE, name);
    json_t *jn_different = kw_get_list(0, jn_row, "different", 0, KW_REQUIRED);
    const char *path = json_string_value(json_array_get(jn_different, 0));
    BOOL good = (kw_get_int(0, jn_row, "different_files", 0, KW_REQUIRED) == 1 && json_array_size(jn_different) == 1 &&
        path && strcmp(path, "readings/keys/key3/2000-01-01.json") == 0 &&
        kw_get_int(0, jn_row, "changing_files", -1, KW_REQUIRED) == 0 &&
        has_alert("replica_differs", id))? TRUE: FALSE;
    JSON_DECREF(jn_row)
    return good;
}

PRIVATE BOOL is_good(hgobj gobj, const char *name)
{
    char id[64];
    snprintf(id, sizeof(id), "%s/%s", FIRST_NODE, name);
    return (number_in_row(gobj, name, "different_files") == 0 && !has_alert("replica_differs", id))? TRUE: FALSE;
}

/***************************************************************************
 *  In the replica, as a disk would do: the file has the same size and the same times
 ***************************************************************************/
PRIVATE void change_a_byte(hgobj gobj, const char *name)
{
    check(in_base(gobj, "cd kept/test_node/%s/tree-*/store/readings/keys/key3 && touch -r 2000-01-01.json $OLDPWD/times && "
        "printf X | dd of=2000-01-01.json bs=1 seek=100 conv=notrunc 2>/dev/null && touch -r $OLDPWD/times 2000-01-01.json",
        name), "A byte of a replica is not changed");
}

/***************************************************************************
 *  The keeper starts again, and looks again at what differs after these milliseconds
 ***************************************************************************/
PRIVATE void play_again(hgobj gobj, int check_again_ms)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_pause(priv->keeper);
    gobj_write_integer_attr(priv->replica_keeper, "check_again_ms", check_again_ms);
    gobj_play(priv->keeper);
}

/***************************************************************************
 *  The times of the two sides are looked at now
 ***************************************************************************/
PRIVATE void time_goes(hgobj gobj, int seconds)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clock_ahead += seconds;
    gobj_send_event(priv->replica_keeper, EV_TIMEOUT, 0, gobj);
    if(gobj_is_playing(priv->sender)) {
        gobj_send_event(priv->sender, EV_TIMEOUT, 0, gobj);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void add_records(hgobj gobj, hgobj store, int n)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *tranger = gobj_read_pointer_attr(store, "tranger");
    char content[4001];
    char key[32];
    for(int i = 0; i < n; i++) {
        md2_record_ex_t md = {0};
        for(size_t c = 0; c < sizeof(content) - 1; c++) {
            content[c] = (char)('a' + (priv->records*31 + (int)c*(priv->records%7 + 1))%26);
        }
        content[sizeof(content) - 1] = 0;
        snprintf(key, sizeof(key), "key%d", i%20);
        if(tranger2_append_record(tranger, TOPIC_NAME, 946684800 + (uint64_t)(priv->records%100)*3600, 0, &md,
                json_pack("{s:s, s:s}", "id", key, "content", content)) < 0) {
            fail("A record cannot be appended", key);
        }
        priv->records++;
    }
}

/***************************************************************************
 *  A store, open: a yuno would do the same
 ***************************************************************************/
PRIVATE hgobj open_store(hgobj gobj, const char *service, const char *store, const char *journal_directory)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char path[PATH_MAX];
    char journals[PATH_MAX];
    build_path(path, sizeof(path), priv->base, store, NULL);
    build_path(journals, sizeof(journals), priv->base, journal_directory, NULL);
    hgobj gobj_store = gobj_create_service(service, C_TRANGER, json_pack("{s:s, s:b, s:i, s:s, s:i}",
        "path", path,
        "master", 1,
        "on_critical_error", 0,
        "journal_directory", journals,
        "journal_period", 100
    ), gobj_yuno());
    gobj_start(gobj_store);
    tranger2_create_topic(gobj_read_pointer_attr(gobj_store, "tranger"), TOPIC_NAME, "id", "",
        json_pack("{s:s}", "filename_mask", "%Y-%m-%d"), sf_string_key,
        json_pack("{s:s, s:s}", "id", "", "content", ""), 0);
    return gobj_store;
}

PRIVATE void close_store(hgobj *gobj_store)
{
    if(*gobj_store) {
        gobj_stop(*gobj_store);
        gobj_destroy(*gobj_store);
        *gobj_store = NULL;
    }
}

PRIVATE hgobj create_sender(hgobj gobj, const char *service, const char *node, const char *journal_directory, const char *output)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char journals[PATH_MAX];
    build_path(journals, sizeof(journals), priv->base, journal_directory, NULL);
    hgobj sender = gobj_create_service(service, C_REPLICA_SENDER,
        json_pack("{s:[s], s:s, s:s, s:i, s:i}",
            "journal_directories",
                journals,
            "node_name", node,
            "output_service", output,
            "retry_period", 1,
            "replica_alert_after", 86400
        ), gobj_yuno());
    gobj_start(sender);
    gobj_play(sender);
    return sender;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void prepare(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    build_path(priv->base, sizeof(priv->base), getenv("HOME"), "tests_yuneta", "replica_check", NULL);
    if(is_directory(priv->base)) {
        rmrdir(priv->base);
    }
    mkrdir(priv->base, 02770);
    in_base(gobj, "mkdir -p first journals kept");

    char kept[PATH_MAX];
    char place[PATH_MAX];
    build_path(kept, sizeof(kept), priv->base, "kept", NULL);
    build_path(place, sizeof(place), priv->base, "second", NULL);
    for(int i = 0; i < STORES; i++) {
        char service[32];
        char path[32];
        snprintf(service, sizeof(service), "store%d", i + 1);
        snprintf(path, sizeof(path), "first/%s", names[i]);
        priv->stores[i] = open_store(gobj, service, path, "journals");
        add_records(gobj, priv->stores[i], 200);
    }

    gobj_subscribe_event(gobj_find_service("__input_side__", TRUE), EV_ON_MESSAGE, 0, gobj);     // before the keeper
    gobj_subscribe_event(gobj_find_service("__replica_side__", TRUE), EV_ON_MESSAGE, 0, gobj);  // before the sender
    priv->keeper = gobj_create_service("archive_keeper", C_ARCHIVE_KEEPER,
        json_pack("{s:s, s:[s], s:b, s:i, s:i, s:{s:{s:s}}}",
            "replicas_directory", kept,
            "allowed_nodes", FIRST_NODE,
            "require_client_certificate", 0,
            "min_free_percent", 1,
            "check_days", 30,
            "promoted_directories",
                FIRST_NODE,
                    "db1", place
        ), gobj_yuno());
    priv->replica_keeper = gobj_find_child(priv->keeper, json_pack("{s:s}", "__gclass_name__", C_REPLICA_KEEPER));
    gobj_write_integer_attr(priv->replica_keeper, "checkpoint_ms", 200);
    gobj_write_integer_attr(priv->replica_keeper, "check_again_ms", 300);
    gobj_start(priv->keeper);
    gobj_play(priv->keeper);
    priv->sender = create_sender(gobj, "replica_sender", FIRST_NODE, "journals", "__replica_side__");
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




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A frame reached the keeper, or the sender
 ***************************************************************************/
PRIVATE void answer_badly(hgobj gobj, json_t *jn_look)      // not owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_answer = json_pack("{s:s, s:O, s:O, s:O, s:s}",
        "cmd", "replica-checked",
        "replica", json_object_get(jn_look, "replica"),
        "try", json_object_get(jn_look, "try"),
        "number", json_object_get(jn_look, "number"),
        "files", "all of them are good"
    );
    gbuffer_t *gbuf = json2gbuf(0, jn_answer, JSON_COMPACT);
    gobj_send_event(priv->keeper, EV_ON_MESSAGE, json_pack("{s:O, s:I}",
        "__temp__", kw_get_dict(gobj, priv->kw_begin, "__temp__", 0, KW_REQUIRED),
        "gbuffer", (json_int_t)(size_t)gbuf
    ), gobj);
}

PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    const char *p = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);
    const char *nul = memchr(p, 0, len);
    json_t *jn_frame = json_loadb(p, nul? (size_t)(nul - p): len, 0, 0);
    const char *cmd = kw_get_str(gobj, jn_frame, "cmd", "", 0);
    if(strcmp(kw_get_str(gobj, jn_frame, "replica", "", 0), "db1") == 0) {
        if(strcmp(cmd, "replica-begin") == 0) {
            KW_DECREF(priv->kw_begin)
            priv->kw_begin = kw_duplicate(gobj, kw);
        } else if(strcmp(cmd, "replica-check") == 0 && priv->answer_badly) {
            priv->answer_badly = FALSE;
            answer_badly(gobj, jn_frame);
        }
    }
    JSON_DECREF(jn_frame)
    KW_DECREF(kw)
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
        json_t *jn_rows = command(priv->sender, "list-replicated", json_object(), NULL);
        gobj_trace_json(gobj, jn_rows, "list-replicated");
        JSON_DECREF(jn_rows)
        jn_rows = command(priv->keeper, "list-replicas", json_object(), NULL);
        gobj_trace_json(gobj, jn_rows, "list-replicas");
        JSON_DECREF(jn_rows)
        in_base(gobj, "cat diff.txt");
        set_yuno_must_die();
        clear_timeout0(priv->timer);
        return 0;
    }

    json_t *jn_rows;
    switch(priv->step) {
        case 0:
            prepare(gobj);
            next_step(gobj);
            break;

        case 1:
            if(!all_even(gobj)) {
                break;
            }
            check(check_is(gobj, "db1", "") && number_in_row(gobj, "db1", "checked_t") == 0, "1. a row with no check");
            ask_for_check(gobj, "db3", FALSE, -1, "1. one that is not there");
            ask_for_check(gobj, "db1", FALSE, 0, "1. db1");
            ask_for_check(gobj, "db2", FALSE, 0, "1. db2");
            ask_for_check(gobj, "db2", FALSE, 0, "1. db2 again");
            check(check_is(gobj, "db1", "checking"), "1. the check that is on");
            check(check_is(gobj, "db2", "waits"), "1. the check that waits");
            next_step(gobj);
            break;

        case 2:
            if(!check_is(gobj, "db1", "ok") || !check_is(gobj, "db2", "ok")) {
                break;
            }
            check(is_good(gobj, "db1") && is_good(gobj, "db2"), "1. nothing differs");
            check(number_in_row(gobj, "db1", "checked_t") > 1700000000, "1. when it was");
            check(all_even(gobj), "1. they go on");

            gobj_pause(priv->sender);
            next_step(gobj);
            break;

        case 3:
            if(!row_says(kept_row(gobj, FIRST_NODE, "db1"), "state", "no-link")) {
                break;
            }
            change_a_byte(gobj, "db1");
            ask_for_check(gobj, "db1", TRUE, 0, "2. with no link, and repair");
            ask_for_check(gobj, "db1", FALSE, 0, "2. with no link, and no repair: the last one counts");
            check(check_is(gobj, "db1", "waits"), "2. the check waits for the link");
            gobj_play(priv->sender);
            next_step(gobj);
            break;

        case 4:
            if(!check_is(gobj, "db1", "differs")) {
                break;
            }
            check(it_differs(gobj, "db1"), "2. what it found");
            check(is_good(gobj, "db2"), "2. the other one");
            check(row_says(kept_row(gobj, FIRST_NODE, "db1"), "state", "following"), "2. it goes on");
            priv->checked_t = number_in_row(gobj, "db1", "checked_t");
            check(in_base(gobj, "grep -q '\"different_files\": *1' kept/.sources.json"), "2. it is in the disk");
            gobj_pause(priv->keeper);
            ask_for_check(gobj, "db1", FALSE, -1, "2. the keeper is not playing");
            gobj_play(priv->keeper);
            check(it_differs(gobj, "db1") && check_is(gobj, "db1", "differs") &&
                number_in_row(gobj, "db1", "checked_t") == priv->checked_t, "2. it is known after the keeper starts again");
            next_step(gobj);
            break;

        case 5:
            if(!has_all(gobj, priv->sender, FIRST_NODE, "db1") || !has_all(gobj, priv->sender, FIRST_NODE, "db2")) {
                break;
            }
            check(in_base(gobj, "! diff -r first/db1 kept/test_node/db1/tree-*/store >/dev/null"), "3. nothing repaired it");
            ask_for_check(gobj, "db1", FALSE, 0, "3. the check that is on");
            ask_for_check(gobj, "db1", TRUE, 0, "3. repair in the one that is on");
            next_step(gobj);
            break;

        case 6:
            if(!check_is(gobj, "db1", "ok") || !all_even(gobj)) {
                break;
            }
            check(is_good(gobj, "db1"), "3. it is repaired");
            change_a_byte(gobj, "db2");
            time_goes(gobj, 29*DAY_S);
            check(check_is(gobj, "db1", "ok") && check_is(gobj, "db2", "ok"), "4. it is not the time");
            priv->checked_t = number_in_row(gobj, "db1", "checked_t");
            time_goes(gobj, 2*DAY_S);
            next_step(gobj);
            break;

        case 7:
            if(!check_is(gobj, "db1", "ok") || !check_is(gobj, "db2", "differs")) {
                break;
            }
            check(number_in_row(gobj, "db1", "checked_t") > priv->checked_t + 30*DAY_S, "4. it was checked again");
            check(it_differs(gobj, "db2") && is_good(gobj, "db1"), "4. what they found");
            command_ok(priv->keeper, "delete-replica", json_pack("{s:s, s:s}", "replica_node", FIRST_NODE, "replica_name", "db2"));
            check(!has_alert("replica_differs", "test_node/db2"), "5. the alert of one that is deleted");
            next_step(gobj);
            break;

        case 8:
            if(!all_even(gobj)) {
                break;
            }
            check(check_is(gobj, "db2", "") && is_good(gobj, "db2"), "5. a new one has no check");

            change_a_byte(gobj, "db1");
            ask_for_check(gobj, "db1", FALSE, 0, "6. the check");
            gobj_pause(priv->sender);
            next_step(gobj);
            break;

        case 9:
            if(!row_says(kept_row(gobj, FIRST_NODE, "db1"), "state", "no-link") || priv->polls < 10) {
                break;
            }
            check(check_is(gobj, "db1", "waits"), "6. the check waits for the link");
            gobj_play(priv->sender);
            next_step(gobj);
            break;

        case 10:
            if(!check_is(gobj, "db1", "differs")) {
                break;
            }
            check(it_differs(gobj, "db1"), "6. what it found");
            play_again(gobj, 3000);
            next_step(gobj);
            break;

        case 11:
            if(priv->polls == 1) {
                add_records(gobj, priv->stores[1], 1);      // the first round after an open can write again what is there
            }
            if(priv->polls < 10 || !has_all(gobj, priv->sender, FIRST_NODE, "db1") ||
                    !is_even(gobj, priv->sender, FIRST_NODE, "db2", "first/db2")) {
                break;
            }
            check(in_base(gobj, "echo >> $(echo kept/test_node/db2/tree-*/store/readings/keys/key3/2000-01-01.json)"),
                "7. a replica that is longer");
            ask_for_check(gobj, "db2", FALSE, 0, "7. the check");
            check(check_is(gobj, "db2", "checking"), "7. it is on");
            add_records(gobj, priv->stores[1], 20);     // their round does not match, so a base comes
            next_step(gobj);
            break;

        case 12:
            if(!check_is(gobj, "db2", "ok") || !is_even(gobj, priv->sender, FIRST_NODE, "db2", "first/db2")) {
                break;
            }
            check(is_good(gobj, "db2"), "7. what the second check found");
            play_again(gobj, 300);
            next_step(gobj);
            break;

        case 13:
            if(!has_all(gobj, priv->sender, FIRST_NODE, "db1") || !has_all(gobj, priv->sender, FIRST_NODE, "db2")) {
                break;
            }
            priv->answer_badly = TRUE;
            ask_for_check(gobj, "db1", FALSE, 0, "8. the check");
            next_step(gobj);
            break;

        case 14:
            if(priv->answer_badly || !has_all(gobj, priv->sender, FIRST_NODE, "db1") || priv->polls < 20) {
                break;
            }
            check(check_is(gobj, "db1", "waits"), "8. it is not tried again at once");
            check(it_differs(gobj, "db1"), "8. what the one before found");
            ask_for_check(gobj, "db1", TRUE, 0, "8. now, and repair");
            next_step(gobj);
            break;

        case 15:
            if(!check_is(gobj, "db1", "ok") || !all_even(gobj)) {
                break;
            }
            change_a_byte(gobj, "db1");
            ask_for_check(gobj, "db1", FALSE, 0, "9. the check");
            next_step(gobj);
            break;

        case 16:
            if(!check_is(gobj, "db1", "differs")) {
                break;
            }
            ask_for_check(gobj, "db1", FALSE, 0, "9. the check that the promotion ends");
            jn_rows = command(priv->keeper, "promote-replica",
                json_pack("{s:s, s:s}", "replica_node", FIRST_NODE, "replica_names", "db1"), NULL);
            JSON_DECREF(jn_rows)
            ask_for_check(gobj, "db1", FALSE, -1, "9. while the promotion is on");
            next_step(gobj);
            break;

        case 17:
            if(!row_says(kept_row(gobj, FIRST_NODE, "db1"), "state", "promoted")) {
                break;
            }
            ask_for_check(gobj, "db1", FALSE, -1, "9. one that is promoted");
            check(check_is(gobj, "db1", "") && !has_alert("replica_differs", "test_node/db1"), "9. a store has no check");
            gobj_pause(priv->sender);
            gobj_pause(priv->keeper);
            next_step(gobj);
            break;

        case 18:
            if(priv->polls == 20) {
                gobj_stop(priv->sender);
                gobj_unsubscribe_event(gobj_find_service("__input_side__", TRUE), EV_ON_MESSAGE, 0, gobj);
                gobj_unsubscribe_event(gobj_find_service("__replica_side__", TRUE), EV_ON_MESSAGE, 0, gobj);
                gobj_stop(priv->keeper);
                for(int i = 0; i < STORES; i++) {
                    close_store(&priv->stores[i]);
                }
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
GOBJ_DEFINE_GCLASS(C_TEST7);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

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
PUBLIC int register_c_test7(void)
{
    return create_gclass(C_TEST7);
}
