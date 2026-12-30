/****************************************************************************
 *          C_TEST5.C
 *
 *          The live replicas of three stores, from replica_sender to
 *          replica_keeper.
 *
 *          Three C_TRANGER write a journal, two of them with the same database in
 *          two directories of journals. The two sides are in this yuno, over tcp.
 *          What is in the keeper is compared with `diff -r`.
 *
 *          1. The first bases, with the link cut each CUT_FRAMES frames and the
 *             stores writing. A replica that is expected and never came has the
 *             alert replica_late.
 *          2. The sender stops, a store writes, and the time goes: its replica is
 *             late. The sender starts again, and the alert is over.
 *          3. The keeper stops and starts, and the stores write meanwhile.
 *          4. The directory of the logs of a replica cannot be written: it fails,
 *             with its alert, and then it is good again. The others go on.
 *          5. A file damaged in a replica: another base brings it.
 *          6. Two links with frames written by hand: what a peer can send and a
 *             real sender never does, and a replica that two links bring.
 *          7. A keeper written by hand, that does not answer, and then says that
 *             the store was promoted: the alerts of the sender. In that sender,
 *             journals that are not good: two of the same name, a path that is not
 *             absolute, a directory that comes later.
 *          8. The directory of the marks of the rounds is deleted, and a watch of
 *             it does not run: the rounds go to the keeper again.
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
#include "c_test5.h"
#include "c_archive_sender.h"
#include "c_archive_keeper.h"
#include "c_replica_keeper.h"
#include "c_replica_sender.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TOPIC_NAME      "readings"
#define STORES          3
#define POLL_MS         50
#define STEP_TIMEOUT_MS 60000     // no measure of speed: hard disks under ctest -j8
#define CUT_FRAMES      30
#define CUTS            5
#define STALE_MS        1000
#define RAW_LINKS       2
#define OTHER_MACHINE   "11111111-2222-3333-4444-555555555555"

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
    hgobj sender_hand;              // its keeper is written by hand
    hgobj input_side;
    hgobj input_hand;
    hgobj raw[RAW_LINKS];           // links with frames written by hand
    BOOL raw_open[RAW_LINKS];
    int raw_closes;
    json_t *jn_answers;             // to the raw links, "<link> <cmd> <msg>"
    json_t *jn_begin;               // a frame of a real sender
    BOOL promoted;                  // what the keeper written by hand says
    BOOL is_old;                    // or that it does not know the replicas
    int step;
    int polls;                      // of this step
    uint64_t step_timeout;
    BOOL cutting;
    int frames;                     // since the last cut
    int cuts;
    int records;
    char base[PATH_MAX];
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
    JSON_DECREF(priv->jn_begin)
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
PRIVATE json_t *kept_row(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return row_of(command(priv->keeper, "list-replicas", json_object(), NULL), "node", "test_node", "name", name);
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

PRIVATE BOOL is_even(hgobj sender, const char *name)
{
    json_t *jn_row = sent_row(sender, name);
    BOOL even = kw_get_int(0, jn_row, "since_t", -1, KW_REQUIRED) == 0? TRUE: FALSE;
    JSON_DECREF(jn_row)
    return even;
}

/***************************************************************************
 *  The two sides say that the keeper has all, and the trees are the stores
 ***************************************************************************/
PRIVATE const char *names[STORES] = {"db1", "db2", "two.db1"};
PRIVATE const char *paths[STORES] = {"stores/db1", "stores/db2", "stores2/db1"};

PRIVATE BOOL all_even(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i = 0; i < STORES; i++) {
        json_t *jn_sent = sent_row(priv->sender, names[i]);
        json_t *jn_kept = kept_row(gobj, names[i]);
        BOOL even = (jn_sent && jn_kept &&
            kw_get_int(0, jn_sent, "since_t", -1, KW_REQUIRED) == 0 &&
            kw_get_int(0, jn_kept, "behind_s", -1, KW_REQUIRED) == 0 &&
            strcmp(kw_get_str(0, jn_kept, "state", "", KW_REQUIRED), "following") == 0)? TRUE: FALSE;
        JSON_DECREF(jn_sent)
        JSON_DECREF(jn_kept)
        if(!even || !in_base(gobj, "diff -r %s kept/test_node/%s/tree-*/store >diff.txt 2>&1", paths[i], names[i])) {
            return FALSE;
        }
    }
    return TRUE;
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
PRIVATE void add_records(hgobj gobj, int store, int n)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *tranger = gobj_read_pointer_attr(priv->stores[store], "tranger");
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
 *  A store, open
 ***************************************************************************/
PRIVATE void open_store(hgobj gobj, int store, const char *journal_directory)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char name[32];
    char path[PATH_MAX];
    char journals[PATH_MAX] = "";
    snprintf(name, sizeof(name), "store%d", store + 1);
    build_path(path, sizeof(path), priv->base, paths[store], NULL);
    if(journal_directory) {
        build_path(journals, sizeof(journals), priv->base, journal_directory, NULL);
    }
    priv->stores[store] = gobj_create_service(name, C_TRANGER, json_pack("{s:s, s:b, s:i, s:s, s:i}",
        "path", path,
        "master", 1,
        "on_critical_error", 0,
        "journal_directory", journals,
        "journal_period", 100
    ), gobj_yuno());
    gobj_start(priv->stores[store]);
    tranger2_create_topic(gobj_read_pointer_attr(priv->stores[store], "tranger"), TOPIC_NAME, "id", "",
        json_pack("{s:s}", "filename_mask", "%Y-%m-%d"), sf_string_key,
        json_pack("{s:s, s:s}", "id", "", "content", ""), 0);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void prepare(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    build_path(priv->base, sizeof(priv->base), getenv("HOME"), "tests_yuneta", "replica_shipping", NULL);
    if(is_directory(priv->base)) {
        in_base(gobj, "chmod -R u+w .");
        rmrdir(priv->base);
    }
    mkrdir(priv->base, 02770);
    in_base(gobj, "mkdir -p stores stores2 journals journals2 kept && "
        "echo '{\"test_node/never\": {\"first_t\": 1000}}' >kept/.sources.json");

    char journals[PATH_MAX];
    char journals2[PATH_MAX];
    char kept[PATH_MAX];
    build_path(journals, sizeof(journals), priv->base, "journals", NULL);
    build_path(journals2, sizeof(journals2), priv->base, "journals2", NULL);
    build_path(kept, sizeof(kept), priv->base, "kept", NULL);
    for(int i = 0; i < STORES; i++) {
        open_store(gobj, i, NULL);
        add_records(gobj, i, 200);      // before its journal: only the base brings them
        gobj_stop(priv->stores[i]);
        gobj_destroy(priv->stores[i]);
        open_store(gobj, i, i == 2? "journals2": "journals");
    }

    priv->input_side = gobj_find_service("__input_side__", TRUE);
    gobj_subscribe_event(priv->input_side, EV_ON_MESSAGE, 0, gobj);
    priv->keeper = gobj_create_service("archive_keeper", C_ARCHIVE_KEEPER,
        json_pack("{s:s, s:[s], s:b, s:i, s:i, s:{s:{s:i, s:i}}}",
            "replicas_directory", kept,
            "allowed_nodes", "test_node",
            "require_client_certificate", 0,
            "stale_session_timeout", STALE_MS,
            "min_free_percent", 1,
            "expected_replicas",
                "test_node",
                    "db1", 600,
                    "never", 60
        ), gobj_yuno());
    priv->replica_keeper = gobj_find_child(priv->keeper, json_pack("{s:s}", "__gclass_name__", C_REPLICA_KEEPER));
    gobj_write_integer_attr(priv->replica_keeper, "checkpoint_ms", 200);
    gobj_start(priv->keeper);
    gobj_play(priv->keeper);
    priv->sender = gobj_create_service("replica_sender", C_REPLICA_SENDER,
        json_pack("{s:[s, {s:s, s:s}], s:s, s:i, s:i, s:i, s:i}",
            "journal_directories",
                journals,
                "path", journals2,
                "prefix", "two",
            "node_name", "test_node",
            "chunk_size", 5000,
            "window", 50000,
            "retry_period", 1,
            "replica_alert_after", 86400
        ), gobj_yuno());
    gobj_start(priv->sender);
    gobj_play(priv->sender);
    priv->cutting = TRUE;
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
 *  What the keeper written by hand says
 ***************************************************************************/
PRIVATE void send_text(hgobj gobj, hgobj dst, const char *text)
{
    gbuffer_t *gbuf = gbuffer_create(strlen(text), strlen(text));
    gbuffer_append(gbuf, (void *)text, strlen(text));
    gobj_send_event(dst, EV_SEND_MESSAGE, json_pack("{s:I}", "gbuffer", (json_int_t)(size_t)gbuf), gobj);
}

/***************************************************************************
 *  The begin of a real sender, with another name
 ***************************************************************************/
PRIVATE json_t *raw_begin(hgobj gobj, const char *name, const char *uuid)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_begin = json_deep_copy(priv->jn_begin);
    json_object_set_new(jn_begin, "replica", json_string(name));
    json_object_set_new(jn_begin, "node_uuid", json_string(uuid));
    json_object_set_new(jn_begin, "try", json_integer(7));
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
 *  The json of a frame, yours
 ***************************************************************************/
PRIVATE json_t *frame_of(hgobj gobj, json_t *kw)
{
    gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    const char *p = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);
    const char *nul = memchr(p, 0, len);
    return json_loadb(p, nul? (size_t)(nul - p): len, 0, 0);
}

/***************************************************************************
 *  A frame reached a keeper, or an answer a raw link
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_frame = frame_of(gobj, kw);
    const char *cmd = kw_get_str(gobj, jn_frame, "cmd", "", KW_REQUIRED);
    int link = raw_link(gobj, src);
    if(link >= 0) {
        const char *msg = kw_get_str(gobj, jn_frame, "msg", "", 0);
        json_array_append_new(priv->jn_answers, json_sprintf("%d %s%s%s", link + 1, cmd, msg[0]? " ": "", msg));
    } else if(src == priv->input_hand) {
        if(priv->promoted && strcmp(cmd, "replica-begin") == 0) {
            char text[200];
            snprintf(text, sizeof(text),
                "{\"cmd\":\"replica-refused\",\"replica\":\"db1\",\"try\":%lld,\"msg\":\"it is the store now\",\"promoted\":true}",
                (long long)kw_get_int(0, jn_frame, "try", 0, KW_REQUIRED));
            send_text(gobj, src, text);
        } else if(priv->is_old && strcmp(cmd, "replica-begin") == 0) {
            send_text(gobj, src, "{\"cmd\":\"refused\",\"batch\":\"\",\"msg\":\"cmd unknown\"}");
        }
    } else {
        if(strcmp(cmd, "replica-begin") == 0 && !priv->jn_begin) {
            priv->jn_begin = json_incref(jn_frame);
        }
        if(priv->cutting && ++priv->frames >= CUT_FRAMES) {
            priv->frames = 0;
            priv->cuts++;
            priv->cutting = priv->cuts < CUTS;
            gobj_post_event(gobj, EV_CUT_REPLICA_LINK, 0, gobj);
            add_records(gobj, priv->cuts % STORES, 30);
        }
    }
    JSON_DECREF(jn_frame)

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_cut_link(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    hgobj channel = gobj_find_child(gobj_find_service("__replica_side__", TRUE), json_pack("{s:s}", "__gclass_name__", C_CHANNEL));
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

    json_t *jn_row;
    switch(priv->step) {
        case 0:
            prepare(gobj);
            next_step(gobj);
            break;

        case 1:
            if(priv->cuts < CUTS || !all_even(gobj)) {
                break;
            }
            jn_row = kept_row(gobj, "db1");
            {
                char origin[PATH_MAX];
                build_path(origin, sizeof(origin), priv->base, paths[0], NULL);
                check(strcmp(kw_get_str(0, jn_row, "origin", "", 0), origin) == 0 &&
                    strcmp(kw_get_str(0, jn_row, "node_uuid", "", 0), node_uuid()) == 0 &&
                    json_is_false(json_object_get(jn_row, "late")) &&
                    kw_get_int(0, jn_row, "expected_seconds", 0, 0) == 600 &&
                    kw_get_int(0, jn_row, "t", 0, 0) > 1700000000 &&
                    is_directory(kw_get_str(0, jn_row, "path", "", 0)), "1. the row of a store");
            }
            JSON_DECREF(jn_row)
            check(row_says(kept_row(gobj, "never"), "state", "missing"), "1. the row of the one that never came");
            check(row_says(kept_row(gobj, "never"), "cause_code", "never_came"), "1. its cause in a word");
            check(row_says(kept_row(gobj, "db1"), "cause_code", ""), "1. there is no cause");
            check(has_alert("replica_late", "test_node/never"), "1. the alert of the one that never came");
            check(!has_alert("replica_late", "test_node/db1"), "1. the store is not late");
            check(gobj_read_integer_attr(priv->sender, "replicas") == STORES &&
                gobj_read_integer_attr(priv->sender, "replicas_even") == STORES, "1. the stats of the sender");
            command_ok(priv->sender, "rescan", json_object());
            {
                json_t *jn_rows = command(priv->sender, "list-replicated", json_object(), NULL);
                size_t idx; json_t *jn_sent;
                json_array_foreach(jn_rows, idx, jn_sent) {
                    check(idx < STORES && strcmp(kw_get_str(0, jn_sent, "name", "", 0), names[idx]) == 0, "1. the order of the rows");
                }
                JSON_DECREF(jn_rows)
            }
            gobj_pause(priv->sender);
            next_step(gobj);
            break;

        case 2:
            if(priv->polls == 10) {
                check(row_says(kept_row(gobj, "db1"), "state", "no-link"), "2. the state with no link");
                check(row_says(kept_row(gobj, "db1"), "cause_code", "not_connected"), "2. its cause in a word");
                add_records(gobj, 0, 20);
                time_goes(gobj, 500);
                check(!has_alert("replica_late", "test_node/db1"), "2. it is not late yet");
                time_goes(gobj, 200);
                check(has_alert("replica_late", "test_node/db1"), "2. it is late");
                jn_row = kept_row(gobj, "db1");
                check(json_is_true(json_object_get(jn_row, "late")) &&
                    kw_get_int(0, jn_row, "behind_s", 0, 0) >= 700 && kw_get_int(0, jn_row, "behind_s", 0, 0) < 760,
                    "2. what can be missing");
                JSON_DECREF(jn_row)
                gobj_play(priv->sender);
            }
            if(priv->polls < 10 || !all_even(gobj)) {
                break;
            }
            check(!has_alert("replica_late", "test_node/db1"), "2. it is not late any more");
            gobj_write_integer_attr(priv->sender, "replica_alert_after", 300);
            gobj_pause(priv->keeper);
            {
                char path[PATH_MAX];
                build_path(path, sizeof(path), priv->base, "kept", ".sources.json", NULL);
                json_t *jn_sources = json_load_file(path, 0, NULL);
                check(kw_get_int(0, jn_sources, "test_node/db1`whole_t", 0, 0) >= (json_int_t)time_in_seconds() - 1,
                    "3. what is known is in the disk");
                JSON_DECREF(jn_sources)
            }
            for(int i = 0; i < STORES; i++) {
                add_records(gobj, i, 20);
            }
            next_step(gobj);
            break;

        case 3:
            if(priv->polls == 20) {
                gobj_play(priv->keeper);
            }
            if(priv->polls < 20 || !all_even(gobj) ||
                    !in_base(gobj, "test -z \"$(ls -A kept/test_node/db1/log)\"")) {      // its checkpoint is done
                break;
            }
            gobj_write_integer_attr(priv->sender, "retry_period", 600);     // one failure, and not two in a slow machine
            check(in_base(gobj, "chmod 555 kept/test_node/db1/log"), "4. the directory");
            add_records(gobj, 0, 5);
            add_records(gobj, 1, 5);
            next_step(gobj);
            break;

        case 4:
            if(!row_says(kept_row(gobj, "db1"), "state", "failed") || !is_even(priv->sender, "db2")) {
                break;
            }
            check(row_says(kept_row(gobj, "db1"), "cause_code", "failed"), "4. its cause in a word");
            check(!has_alert("replica_failed", "test_node/db1"), "4. the alert has its time");
            time_goes(gobj, 400);
            check(has_alert("replica_failed", "test_node/db1"), "4. the alert of the one that failed");
            check(!has_alert("replica_failed", "test_node/db2"), "4. an alert of another one");
            next_step(gobj);
            break;

        case 5:
            if(!has_alert("replica_behind", "db1")) {
                break;      // the alert of the other side
            }
            check(!has_alert("replica_behind", "db2"), "4. an alert of another one, in the sender");
            check(in_base(gobj, "chmod 755 kept/test_node/db1/log"), "4. the directory");
            gobj_write_integer_attr(priv->sender, "retry_period", 1);
            command_ok(priv->sender, "rescan", json_object());
            next_step(gobj);
            break;

        case 6:
            if(!all_even(gobj)) {
                break;
            }
            check(!has_alert("replica_failed", "test_node/db1"), "4. the alert is over");
            check(!has_alert("replica_behind", "db1"), "4. the alert of the sender is over");
            gobj_write_integer_attr(priv->sender, "replica_alert_after", 86400);
            priv->bytes_before = gobj_read_integer_attr(priv->keeper, "replicas_bytes_received");
            check(in_base(gobj, "for f in kept/test_node/db2/tree-*/store/" TOPIC_NAME "/keys/key*/*.json; do truncate -s -1 $f; done"),
                "5. the damage");
            add_records(gobj, 1, 5);
            next_step(gobj);
            break;

        case 7:
            if(!all_even(gobj)) {
                break;
            }
            check(gobj_read_integer_attr(priv->keeper, "replicas_bytes_received") > priv->bytes_before, "5. nothing came");
            check(in_base(gobj, "test -z \"$(find kept -name '.part-*')\""), "5. something of a base stays");

            priv->jn_answers = json_array();
            for(int i = 0; i < RAW_LINKS; i++) {
                priv->raw[i] = gobj_find_service(i == 0? "__raw1__": "__raw2__", TRUE);
                gobj_subscribe_event(priv->raw[i], 0, 0, gobj);
                gobj_start_tree(priv->raw[i]);
            }
            next_step(gobj);
            break;

        case 8:
            if(!priv->raw_open[0] || !priv->raw_open[1]) {
                break;
            }
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:s}", "cmd", "replica-begin", "node", "../x", "replica", "raw"), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:s}", "cmd", "replica-begin", "node", "other_node", "replica", "raw"), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:s}", "cmd", "replica-begin", "node", "test_node", "replica", "../x"), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:s}", "cmd", "replica-begin", "node", "test_node", "replica", "raw"), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:i}", "cmd", "replica-round", "replica", "raw", "try", 7), NULL);
            send_raw(gobj, 0, json_pack("{s:s, s:s, s:i}", "cmd", "replica-round", "replica", "db1", "try", 7), NULL);
            send_raw(gobj, 0, raw_begin(gobj, "db1", OTHER_MACHINE), NULL);
            send_raw(gobj, 0, raw_begin(gobj, "raw", node_uuid()), NULL);
            next_step(gobj);
            break;

        case 9:
            {
                const char *expected[] = {
                    "1 replica-refused the node is not a plain name",
                    "1 replica-refused the node is not in allowed_nodes",
                    "1 replica-refused its name is not one",
                    "1 replica-refused its manifest is not the one of a store",
                    "1 replica-refused another machine with the name of this node brings the same replica",
                    "1 replica-at",
                };
                if(!got_answers(gobj, expected, ARRAY_SIZE(expected))) {
                    break;
                }
            }
            check(in_base(gobj, "test ! -e x && test ! -e kept/x && test ! -e kept/other_node"), "6. a directory of a refused replica");
            send_raw(gobj, 1, raw_begin(gobj, "raw", node_uuid()), NULL);
            next_step(gobj);
            break;

        case 10:
            {
                const char *expected[] = {
                    "2 replica-refused another channel brings the same replica",
                };
                if(priv->polls < 3*STALE_MS/2/POLL_MS || !got_answers(gobj, expected, ARRAY_SIZE(expected))) {
                    break;
                }
            }
            check(priv->raw_closes == 0, "6. a link was dropped");
            send_raw(gobj, 1, raw_begin(gobj, "raw", node_uuid()), NULL);
            next_step(gobj);
            break;

        case 11:
            {
                const char *expected[] = {
                    "2 replica-at",
                };
                if(priv->raw_closes == 0 || !got_answers(gobj, expected, ARRAY_SIZE(expected))) {
                    break;
                }
            }
            check(priv->raw_closes == 1, "6. the other link was dropped");
            check(row_says(kept_row(gobj, "raw"), "state", "base"), "6. the row of a replica with nothing");
            check(row_says(kept_row(gobj, "raw"), "cause_code", "base"), "6. its cause in a word");
            {
                char name[NAME_MAX + 2];
                memset(name, 'n', sizeof(name) - 1);
                name[sizeof(name) - 1] = 0;
                send_raw(gobj, 1, json_pack("{s:s, s:s, s:i}", "cmd", "replica-round", "replica", name, "try", 7), NULL);
            }
            send_raw(gobj, 1, raw_begin(gobj, "raw", node_uuid()), NULL);       // again, in the same link
            send_raw(gobj, 1, json_pack("{s:s, s:s, s:i}", "cmd", "replica-what", "replica", "raw", "try", 7), NULL);
            next_step(gobj);
            break;

        case 12:
            {
                const char *expected[] = {
                    "2 replica-at",
                    "2 replica-refused its frame is not for this moment: 'replica-what'",
                };
                if(!got_answers(gobj, expected, ARRAY_SIZE(expected))) {
                    break;
                }
            }
            for(int i = 0; i < RAW_LINKS; i++) {
                gobj_stop_tree(priv->raw[i]);
            }

            priv->input_hand = gobj_find_service("__input_hand__", TRUE);
            gobj_subscribe_event(priv->input_hand, 0, 0, gobj);
            gobj_start_tree(priv->input_hand);
            check(in_base(gobj, "mkdir -p journals3/.ready && cp -r journals2/db1 journals3/ && touch journals3/.ready/db1"),
                "7. a journal of the same name");
            {
                char journals2[PATH_MAX];
                char journals3[PATH_MAX];
                char later[PATH_MAX];
                char too_long[2*NAME_MAX];
                snprintf(too_long, sizeof(too_long), "/%0*d", NAME_MAX, 0);
                build_path(journals2, sizeof(journals2), priv->base, "journals2", NULL);
                build_path(journals3, sizeof(journals3), priv->base, "journals3", NULL);
                build_path(later, sizeof(later), priv->base, "later", NULL);
                priv->sender_hand = gobj_create_service("replica_sender_hand", C_REPLICA_SENDER,
                    json_pack("{s:[s, s, s, s, {s:s, s:s}, s], s:s, s:s, s:i, s:i, s:i}",
                        "journal_directories",
                            journals3,
                            journals2,
                            "relative/path",
                            too_long,
                            "path", journals2,
                            "prefix", "../x",
                            later,
                        "node_name", "test_node",
                        "output_service", "__replica_hand__",
                        "retry_period", 1,
                        "answer_timeout", 1,
                        "replica_alert_after", 3
                    ), gobj_yuno());
            }
            gobj_start(priv->sender_hand);
            gobj_play(priv->sender_hand);
            {
                hgobj sender_batches = gobj_create_service("archive_sender", C_ARCHIVE_SENDER, json_object(), gobj_yuno());
                gobj_start(sender_batches);
                check(gobj_play(sender_batches) == 0, "7. a sender with no archive_directory, beside one of replicas");
                gobj_pause(sender_batches);
                gobj_stop(sender_batches);
                gobj_destroy(sender_batches);
            }
            next_step(gobj);
            break;

        case 13:
            {
                char second[PATH_MAX];
                build_path(second, sizeof(second), priv->base, "journals2", "db1", NULL);
                if(!has_alert("replica_behind", "db1") || !has_alert("replica_behind", second)) {
                    break;
                }
            }
            if(priv->is_old) {
                jn_row = row_of(command(priv->sender_hand, "list-replicated", json_object(), NULL),
                    "name", "db1", "cause", "the archive_keeper is of an SDK that does not take replicas: update it");
                if(!jn_row) {
                    break;
                }
                JSON_DECREF(jn_row)
                priv->is_old = FALSE;
                priv->promoted = TRUE;
                next_step(gobj);
                break;
            }
            jn_row = row_of(command(priv->sender_hand, "list-replicated", json_object(), NULL),
                "name", "db1", "cause", "the keeper does not answer");
            check(jn_row && strcmp(kw_get_str(0, jn_row, "state", "", 0), "failed") == 0 &&
                kw_get_int(0, jn_row, "since_t", 0, 0) > 0, "7. the row of a keeper that does not answer");
            JSON_DECREF(jn_row)
            priv->is_old = TRUE;
            break;

        case 14:
            if(!has_alert("replica_promoted", "db1")) {
                break;
            }
            jn_row = row_of(command(priv->sender_hand, "list-replicated", json_object(), NULL),
                "name", "db1", "state", "promoted");
            check(jn_row? TRUE: FALSE, "7. the row of a store that was promoted");
            JSON_DECREF(jn_row)
            check(gobj_read_integer_attr(priv->sender_hand, "replicas") == 2, "7. the journals that are good");
            check(in_base(gobj, "rm -r journals3/db1 && mkdir -p later && cp -r journals/db2 later/ && "
                "cp -r journals/db2 \"later/$(printf 'a\\377')\""), "7. the journals of later");
            send_text(gobj, priv->input_hand, "this is no json");
            send_text(gobj, priv->input_hand, "{\"cmd\":\"replica-at\",\"replica\":\"nobody\"}");
            priv->promoted = FALSE;
            gobj_write_integer_attr(priv->sender_hand, "answer_timeout", 1800);
            command_ok(priv->sender_hand, "rescan", json_object());
            {
                char second[PATH_MAX];
                build_path(second, sizeof(second), priv->base, "journals2", "db1", NULL);
                check(!has_alert("replica_promoted", "db1") && !has_alert("replica_behind", second),
                    "7. the alerts of a journal that is not there, and of a name that is not repeated");
                check(has_alert("replica_behind", "db1"), "7. the store that has the name now is behind");
            }
            check(row_says(sent_row(priv->sender_hand, "db2"), "name", "db2"), "7. the journal of later");
            next_step(gobj);
            break;

        case 15:
            if(priv->polls < 4) {
                break;
            }
            check(all_even(gobj), "7. the real replicas go on");
            gobj_pause(priv->sender_hand);
            gobj_stop_tree(priv->input_hand);
            check(in_base(gobj, "rm -r journals/.ready"), "8. the directory of the marks");
            next_step(gobj);
            break;

        case 16:
            if(priv->polls == 6) {
                add_records(gobj, 0, 5);
            }
            if(priv->polls < 6 || !all_even(gobj)) {
                break;
            }
            {
                char journals[PATH_MAX];
                build_path(journals, sizeof(journals), priv->base, "journals", NULL);
                hgobj watcher = gobj_child_by_name(priv->sender, journals);
                check(watcher && gobj_is_running(watcher), "8. the watch of the marks");
                gobj_stop(watcher);     // as one that inotify did not let start
            }
            next_step(gobj);
            break;

        case 17:
            if(priv->polls == 2) {
                add_records(gobj, 0, 5);
            }
            if(priv->polls == 10) {
                check(!all_even(gobj), "8. a round with no watch went by itself");
                command_ok(priv->sender, "rescan", json_object());
            }
            if(priv->polls <= 10 || !all_even(gobj)) {
                break;
            }
            add_records(gobj, 0, 5);
            next_step(gobj);
            break;

        case 18:
            if(priv->polls < 4 || !all_even(gobj)) {
                break;      // the watch is there again
            }
            gobj_pause(priv->sender);
            gobj_pause(priv->keeper);
            next_step(gobj);
            break;

        case 19:
            if(priv->polls == 20) {
                gobj_stop(priv->sender_hand);
                gobj_stop(priv->sender);
                gobj_unsubscribe_event(priv->input_side, EV_ON_MESSAGE, 0, gobj);
                gobj_stop(priv->keeper);
                for(int i = 0; i < STORES; i++) {
                    gobj_stop(priv->stores[i]);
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
GOBJ_DEFINE_GCLASS(C_TEST5);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_CUT_REPLICA_LINK);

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
        {EV_CUT_REPLICA_LINK,      ac_cut_link,            0},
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
        {EV_CUT_REPLICA_LINK,      0},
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
PUBLIC int register_c_test5(void)
{
    return create_gclass(C_TEST5);
}
