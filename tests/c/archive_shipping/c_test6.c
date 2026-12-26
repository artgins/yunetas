/****************************************************************************
 *          C_TEST6.C
 *
 *          The promotion of live replicas, and the way back.
 *
 *          A yuno of the node "test_node" has three stores, first/db1 to
 *          first/db3, with their replicas in the keeper. All is in this yuno, over
 *          tcp. The trees are compared with `diff -r`.
 *
 *          1. What the command answers when some of the replicas cannot be
 *             promoted, and with `dry`. And a directory that comes after the answer: the
 *             promotion is not done, and the replicas go on.
 *          2. A pause in the middle of a promotion: nothing changed.
 *          3. db1 and db2 are promoted, and db3 goes on. The keeper refuses
 *             the first store, also after it starts again, and its sender says it.
 *          4. Two C_TRANGER are the masters of the promoted stores, with a journal, and
 *             write in them. The way back: the first stores are moved away. One of them is put
 *             where its replica goes, so that only what is different comes.
 *          5. The replicas of the second node are promoted to the first directories.
 *             delete-replica forgets the first promotion, and the first node has its
 *             replicas again. Also of one that was not promoted, with its link.
 *          6. A list of renames that a stop left: one that is damaged, some that are
 *             good, that promote-replica and delete-replica end, and one that cannot be removed.
 *
 *          In 3 the second rename fails, and the way back of the first one too: the
 *          promotion goes on by itself. In 5 the mark of a promoted replica cannot be
 *          made: it takes no rounds until it is. A replica with a blank in its
 *          name, and the clock of a node that is an hour ahead, are here too.
 *
 *          The steps are watched with a timer: a test driver, not a yuno.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include "c_test6.h"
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
#define FIRST_NODE      "test_node"
#define SECOND_NODE     "second_node"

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
 *  The renames of a promotion (--wrap)
 ***************************************************************************/
PRIVATE const char *rename_to_fails = NULL;     // the end of its new name, one time
PRIVATE const char *rename_from_fails = NULL;   // the end of its old name, one time
PRIVATE const char *no_rename_to = NULL;        // each time: no room
int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to);

PRIVATE BOOL ends_with(const char *path, const char *end)
{
    size_t len = end? strlen(end): 0;
    return (len > 0 && strlen(path) >= len && strcmp(path + strlen(path) - len, end) == 0)? TRUE: FALSE;
}

PRIVATE const char *no_unlink = NULL;           // each time: a disk that is read only now
PRIVATE int unlinks_refused = 0;
int __real_unlink(const char *path);
int __wrap_unlink(const char *path);
int __wrap_unlink(const char *path)
{
    if(ends_with(path, no_unlink)) {
        unlinks_refused++;
        errno = EROFS;
        return -1;
    }
    return __real_unlink(path);
}

int __wrap_rename(const char *from, const char *to)
{
    if(ends_with(to, no_rename_to)) {
        errno = ENOSPC;
        return -1;
    }
    if(ends_with(to, rename_to_fails)) {
        rename_to_fails = NULL;
        errno = EIO;
        return -1;
    }
    if(ends_with(from, rename_from_fails)) {
        rename_from_fails = NULL;
        errno = EIO;
        return -1;
    }
    return __real_rename(from, to);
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
    hgobj stores[STORES];           // of the first node
    hgobj promoted[2];              // of the second one
    hgobj keeper;
    hgobj replica_keeper;           // the child of keeper
    hgobj sender;
    hgobj sender_back;              // of the second node
    int step;
    int polls;                      // of this step
    uint64_t step_timeout;
    int records;
    char base[PATH_MAX];
    json_int_t bytes_before;
    json_int_t round_before;
    json_t *kw_begin;               // the last replica-begin of the first db1, as the keeper received it
    int bases_again;                // of the first node, when its promotion is forgotten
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

PRIVATE BOOL row_begins(json_t *jn_row, const char *field, const char *value)   // owned
{
    const char *text = json_string_value(json_object_get(jn_row, field));
    BOOL found = (text && strncmp(text, value, strlen(value)) == 0)? TRUE: FALSE;
    if(!found) {
        printf("  %s: '%s'\n", field, text? text: "");
    }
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

PRIVATE json_int_t round_of(hgobj gobj, const char *name)      // of the first node
{
    json_t *jn_row = kept_row(gobj, FIRST_NODE, name);
    json_int_t round = kw_get_int(0, jn_row, "round", 0, KW_REQUIRED);
    JSON_DECREF(jn_row)
    return round;
}

/***************************************************************************
 *  Of the first node, the three or only the third one
 ***************************************************************************/
PRIVATE const char *names[STORES] = {"db1", "db2", "db3"};

PRIVATE BOOL all_even(hgobj gobj, int from)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    for(int i = from; i < STORES; i++) {
        char path[32];
        snprintf(path, sizeof(path), "first/%s", names[i]);
        if(!is_even(gobj, priv->sender, FIRST_NODE, names[i], path)) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  promote-replica: its rows are yours
 ***************************************************************************/
PRIVATE json_t *promote(hgobj gobj, const char *node, const char *some, BOOL dry, int expected, const char *what)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int result = -99;
    json_t *jn_rows = command(priv->keeper, "promote-replica", json_pack("{s:s, s:s, s:b}",
        "replica_node", node,
        "replica_names", some,
        "dry", dry
    ), &result);
    if(result != expected) {
        fail("The result of promote-replica is another one", what);
    }
    return jn_rows;
}

PRIVATE void promote_only(hgobj gobj, const char *node, const char *some, BOOL dry, int expected, const char *what)
{
    json_t *jn_rows = promote(gobj, node, some, dry, expected, what);
    JSON_DECREF(jn_rows)
}

PRIVATE BOOL are_promoted(hgobj gobj, const char *node)
{
    for(int i = 0; i < 2; i++) {
        if(!row_says(kept_row(gobj, node, names[i]), "state", "promoted") ||
                !in_base(gobj, "test \"$(ls -A kept/%s/%s | tr '\\n' ' ')\" = 'promoted.json store.json '", node, names[i])) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  delete-replica with no force. Return its result
 ***************************************************************************/
PRIVATE int delete_replica(hgobj gobj, const char *name, BOOL force)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int result = -99;
    json_t *jn_data = command(priv->keeper, "delete-replica",
        json_pack("{s:s, s:s, s:b}", "replica_node", FIRST_NODE, "replica_name", name, "force", force), &result);
    JSON_DECREF(jn_data)
    return result;
}

/***************************************************************************
 *  The last begin of db1, with a node_uuid that is too long
 ***************************************************************************/
PRIVATE void begin_with_long_uuid(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char uuid[2*NAME_MAX];
    memset(uuid, 'u', sizeof(uuid) - 1);
    uuid[sizeof(uuid) - 1] = 0;
    gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, priv->kw_begin, "gbuffer", 0, KW_REQUIRED);
    const char *p = gbuffer_cur_rd_pointer(gbuf);
    json_t *jn_frame = json_loadb(p, strnlen(p, gbuffer_leftbytes(gbuf)), 0, 0);
    json_object_set_new(jn_frame, "node_uuid", json_string(uuid));
    json_t *kw = kw_duplicate(gobj, priv->kw_begin);
    gbuffer_t *gbuf_old = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED|KW_EXTRACT);
    GBUFFER_DECREF(gbuf_old)
    json_object_set_new(kw, "gbuffer", json_integer((json_int_t)(size_t)json2gbuf(NULL, jn_frame, JSON_COMPACT)));
    gobj_send_event(priv->keeper, EV_ON_MESSAGE, kw, gobj);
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

PRIVATE json_int_t records_of(hgobj store)
{
    json_t *tranger = gobj_read_pointer_attr(store, "tranger");
    return (json_int_t)tranger2_topic_size(tranger, TOPIC_NAME);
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

    build_path(priv->base, sizeof(priv->base), getenv("HOME"), "tests_yuneta", "replica_promotion", NULL);
    if(is_directory(priv->base)) {
        rmrdir(priv->base);
    }
    mkrdir(priv->base, 02770);
    in_base(gobj, "mkdir -p first journals journals_second kept second");

    char kept[PATH_MAX];
    char places[4][PATH_MAX];
    build_path(kept, sizeof(kept), priv->base, "kept", NULL);
    for(int i = 0; i < 4; i++) {
        build_path(places[i], sizeof(places[i]), priv->base, i < 2? "second": "first", names[i % 2], NULL);
    }
    for(int i = 0; i < STORES; i++) {
        char service[32];
        char path[32];
        snprintf(service, sizeof(service), "store%d", i + 1);
        snprintf(path, sizeof(path), "first/%s", names[i]);
        priv->stores[i] = open_store(gobj, service, path, "journals");
        add_records(gobj, priv->stores[i], 200);
    }

    gobj_subscribe_event(gobj_find_service("__input_side__", TRUE), EV_ON_MESSAGE, 0, gobj);     // before the keeper
    priv->keeper = gobj_create_service("archive_keeper", C_ARCHIVE_KEEPER,
        json_pack("{s:s, s:[s, s], s:b, s:i, s:{s:{s:i}}, s:{s:{s:s, s:s}, s:{s:s, s:s}}}",
            "replicas_directory", kept,
            "allowed_nodes", FIRST_NODE, SECOND_NODE,
            "require_client_certificate", 0,
            "min_free_percent", 1,
            "expected_replicas",
                FIRST_NODE,
                    "db1", 600,
            "promoted_directories",
                FIRST_NODE,
                    "db1", places[0],
                    "db2", places[1],
                SECOND_NODE,
                    "db1", places[2],
                    "db2", places[3]
        ), gobj_yuno());
    priv->replica_keeper = gobj_find_child(priv->keeper, json_pack("{s:s}", "__gclass_name__", C_REPLICA_KEEPER));
    gobj_write_integer_attr(priv->replica_keeper, "checkpoint_ms", 200);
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
 *  A frame reached the keeper
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    const char *p = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);
    const char *nul = memchr(p, 0, len);
    json_t *jn_frame = json_loadb(p, nul? (size_t)(nul - p): len, 0, 0);
    if(priv->step == 11 && strcmp(kw_get_str(gobj, jn_frame, "cmd", "", 0), "replica-base") == 0) {
        check(!has_alert("replica_promoted", kw_get_str(gobj, jn_frame, "replica", "", 0)),
            "5. the alert is over when the keeper takes it again");
        priv->bases_again++;
    }
    if(strcmp(kw_get_str(gobj, jn_frame, "cmd", "", 0), "replica-begin") == 0 &&
            strcmp(kw_get_str(gobj, jn_frame, "replica", "", 0), "db1") == 0) {
        KW_DECREF(priv->kw_begin)
        priv->kw_begin = kw_duplicate(gobj, kw);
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

    json_t *jn_row;
    json_t *jn_rows;
    char path[PATH_MAX];
    switch(priv->step) {
        case 0:
            prepare(gobj);
            next_step(gobj);
            break;

        case 1:
            if(!all_even(gobj, 0)) {
                break;
            }
            jn_rows = promote(gobj, FIRST_NODE, "db1,db2", TRUE, 0, "1. dry");
            check(json_array_size(jn_rows) == 2, "1. the rows");
            jn_row = row_of(jn_rows, "name", "db1", "cause", "");
            build_path(path, sizeof(path), priv->base, "second", "db1", NULL);
            check(strcmp(kw_get_str(0, jn_row, "promoted_path", "", 0), path) == 0 &&
                is_directory(kw_get_str(0, jn_row, "path", "", 0)) &&
                kw_get_int(0, jn_row, "t", 0, 0) > 1700000000 && kw_get_int(0, jn_row, "t", 0, 0) < 1700000000*2LL &&
                kw_get_int(0, jn_row, "behind_s", -1, 0) == 0 &&
                strcmp(kw_get_str(0, jn_row, "warning", "", 0), "its node is connected: its yuno must be stopped") == 0,
                "1. a row that can be promoted");
            JSON_DECREF(jn_row)
            jn_row = row_of(promote(gobj, FIRST_NODE, "*", TRUE, -1, "1. dry, all of them"), "name", "db3",
                "cause", "the configuration does not say to which directory it goes: 'db3'");
            check(jn_row? TRUE: FALSE, "1. a row with no directory");
            JSON_DECREF(jn_row)
            jn_row = row_of(promote(gobj, FIRST_NODE, "db1, nobody", FALSE, -1, "1. one that is not there"), "name", "nobody",
                "cause", "there is no such replica");
            check(jn_row? TRUE: FALSE, "1. a row that is not there");
            JSON_DECREF(jn_row)
            promote_only(gobj, "no_node", "*", FALSE, -1, "1. a node that is not there");
            promote_only(gobj, "../x", "db1", FALSE, -1, "1. a node that is no name");
            promote_only(gobj, FIRST_NODE, " , ", FALSE, -1, "1. no names");
            in_base(gobj, "mkdir second/db2");
            promote_only(gobj, FIRST_NODE, "db1,db2", FALSE, -1, "1. its directory is there");
            in_base(gobj, "rmdir second/db2");
            check(row_says(kept_row(gobj, FIRST_NODE, "db1"), "state", "following"), "1. nothing changed");
            begin_with_long_uuid(gobj);
            check(refused_by_uuid == 1, "1. a node_uuid that is too long");

            promote_only(gobj, FIRST_NODE, "db1,db2,db1", FALSE, 0, "1. it begins");
            in_base(gobj, "mkdir second/db2");
            check(row_says(kept_row(gobj, FIRST_NODE, "db1"), "state", "promoting"), "1. the state while it is on");
            check(row_says(kept_row(gobj, FIRST_NODE, "db3"), "state", "following"), "1. the state of another one");
            promote_only(gobj, FIRST_NODE, "db1", TRUE, -1, "1. a second one");
            {
                int before = refused_by_promotion;
                gobj_send_event(priv->keeper, EV_ON_MESSAGE, kw_incref(priv->kw_begin), gobj);
                check(refused_by_promotion == before + 1, "1. it takes no link while it is on");
            }
            {
                int result = 0;
                jn_rows = command(priv->keeper, "delete-replica",
                    json_pack("{s:s, s:s}", "replica_node", FIRST_NODE, "replica_name", "db1"), &result);
                JSON_DECREF(jn_rows)
                check(result == -1, "1. one that is promoted now cannot be deleted");
            }
            next_step(gobj);
            break;

        case 2:
            if(!all_even(gobj, 0)) {
                break;
            }
            jn_row = kept_row(gobj, FIRST_NODE, "db1");
            check(strncmp(kw_get_str(0, jn_row, "promotion_cause", "", 0),
                "db2: there is something in the directory where it goes", 54) == 0, "1. why it was not done");
            JSON_DECREF(jn_row)
            check(in_base(gobj, "test ! -e second/db1 && rmdir second/db2"), "1. nothing is in its place");

            promote_only(gobj, FIRST_NODE, "db1,db2", FALSE, 0, "2. it begins");
            gobj_write_integer_attr(priv->replica_keeper, "checkpoint_ms", 600*1000);
            gobj_pause(priv->keeper);
            check(in_base(gobj, "cp -r kept/test_node/db3 'kept/test_node/db 4'"), "2. a replica with a blank in its name");
            gobj_play(priv->keeper);
            jn_rows = promote(gobj, FIRST_NODE, "db 4", TRUE, -1, "2. a name with a blank");
            check(json_array_size(jn_rows) == 1, "2. it is one name");
            jn_row = row_of(jn_rows, "name", "db 4", "cause", "the configuration does not say to which directory it goes: 'db 4'");
            check(jn_row? TRUE: FALSE, "2. its row");
            JSON_DECREF(jn_row)
            check(delete_replica(gobj, "db 4", FALSE) == -1 && in_base(gobj, "test -d 'kept/test_node/db 4'"),
                "2. one with no link is not deleted");
            check(delete_replica(gobj, "db 4", TRUE) == 0 && in_base(gobj, "test ! -e 'kept/test_node/db 4'"),
                "2. and it is, with force");
            next_step(gobj);
            break;

        case 3:
            if(!all_even(gobj, 0)) {
                break;
            }
            check(in_base(gobj, "test ! -e second/db1 && test ! -e second/db2"), "2. nothing is in its place");
            priv->round_before = round_of(gobj, "db1");
            add_records(gobj, priv->stores[0], 5);      // the first round of a keeper that opens goes to the tree at once
            next_step(gobj);
            break;

        case 4:
            if(round_of(gobj, "db1") == priv->round_before || !all_even(gobj, 0)) {
                break;
            }
            priv->round_before = round_of(gobj, "db1");
            add_records(gobj, priv->stores[0], 5);      // and these ones wait in the log
            next_step(gobj);
            break;

        case 5:
            if(round_of(gobj, "db1") == priv->round_before || !has_all(gobj, priv->sender, FIRST_NODE, "db1")) {
                break;
            }
            check(!all_even(gobj, 0), "3. the last records are in the log");
            gobj_write_integer_attr(priv->replica_keeper, "checkpoint_ms", 200);
            rename_to_fails = "/second/db1";
            rename_from_fails = "/second/db2";
            promote_only(gobj, FIRST_NODE, "db2 db1", FALSE, 0, "3. it begins");
            next_step(gobj);
            break;

        case 6:
            if(!are_promoted(gobj, FIRST_NODE) || !has_alert("replica_promoted", "db1") || !has_alert("replica_promoted", "db2")) {
                break;
            }
            check(!rename_to_fails && !rename_from_fails, "3. it was cut in the middle, and it went on");
            check(row_says(kept_row(gobj, FIRST_NODE, "db2"), "promotion_cause", ""), "3. no cause is left");
            check(in_base(gobj, "diff -r first/db1 second/db1 && diff -r first/db2 second/db2"), "3. the stores");
            check(row_says(sent_row(priv->sender, "db1"), "state", "promoted"), "3. the row of the sender");
            check(!has_alert("replica_promoted", "db3"), "3. the alert of another one");
            time_goes(gobj, 700);
            check(!has_alert("replica_late", "test_node/db1"), "3. a store that was promoted is not late");
            gobj_pause(priv->keeper);
            gobj_play(priv->keeper);
            jn_row = kept_row(gobj, FIRST_NODE, "db1");
            build_path(path, sizeof(path), priv->base, "second", "db1", NULL);
            check(strcmp(kw_get_str(0, jn_row, "state", "", 0), "promoted") == 0 &&
                strcmp(kw_get_str(0, jn_row, "promoted_path", "", 0), path) == 0 &&
                strcmp(kw_get_str(0, jn_row, "cause", "?", 0), "") == 0 &&
                strcmp(kw_get_str(0, jn_row, "path", "?", 0), "") == 0 &&
                kw_get_int(0, jn_row, "behind_s", -1, 0) == 0 &&
                json_is_false(json_object_get(jn_row, "late")) &&
                kw_get_int(0, jn_row, "t", 0, 0) > 1700000000 &&
                kw_get_int(0, jn_row, "t", 0, 0) < 1700000000*2LL &&
                kw_get_int(0, jn_row, "promoted_t", 0, 0) >= kw_get_int(0, jn_row, "t", 0, 0),
                "3. its row, after the keeper started again");
            JSON_DECREF(jn_row)
            promote_only(gobj, FIRST_NODE, "db1", TRUE, -1, "3. it is promoted already");
            jn_rows = promote(gobj, FIRST_NODE, "*", TRUE, -1, "3. all of them, with some promoted");
            check(json_array_size(jn_rows) == 1, "3. all of them are the ones that are not promoted");
            JSON_DECREF(jn_rows)
            add_records(gobj, priv->stores[0], 10);     // these ones are lost: nobody takes them
            add_records(gobj, priv->stores[2], 10);
            next_step(gobj);
            break;

        case 7:
            if(!all_even(gobj, 2)) {
                break;
            }
            check(row_says(kept_row(gobj, FIRST_NODE, "db1"), "state", "promoted"), "3. it goes on promoted");
            for(int i = 0; i < 2; i++) {
                json_int_t records = records_of(priv->stores[i]) - (i == 0? 10: 0);
                close_store(&priv->stores[i]);
                priv->promoted[i] = open_store(gobj, i == 0? "second1": "second2", i == 0? "second/db1": "second/db2",
                    "journals_second");
                check(records_of(priv->promoted[i]) == records, "4. the records of a promoted store");
                add_records(gobj, priv->promoted[i], 5);
                check(records_of(priv->promoted[i]) == records + 5, "4. a promoted store goes on");
            }
            gobj_pause(priv->sender);
            check(in_base(gobj, "mkdir -p kept/second_node/db1/tree-1 && mv first/db1 kept/second_node/db1/tree-1/store && "
                "mv first/db2 first/db2.away"), "4. the first stores are moved away");
            priv->bytes_before = gobj_read_integer_attr(priv->keeper, "replicas_bytes_received");
            priv->sender_back = create_sender(gobj, "sender_back", SECOND_NODE, "journals_second", "__back_side__");
            next_step(gobj);
            break;

        case 8:
            if(!is_even(gobj, priv->sender_back, SECOND_NODE, "db1", "second/db1") ||
                    !is_even(gobj, priv->sender_back, SECOND_NODE, "db2", "second/db2")) {
                break;
            }
            {
                long long bytes = (long long)(
                    gobj_read_integer_attr(priv->keeper, "replicas_bytes_received") - priv->bytes_before);
                printf("  %lld bytes for the way back\n", bytes);
                check(in_base(gobj, "test %lld -gt $(( $(du -sb second/db2 | cut -f1)/2 )) && "
                    "test %lld -lt $(( $(du -sb second/db2 | cut -f1) + $(du -sb second/db1 | cut -f1)/2 ))", bytes, bytes),
                    "4. only what is different comes");
            }
            {
                json_t *jn_row = kept_row(gobj, SECOND_NODE, "db1");
                check(kw_get_int(gobj, jn_row, "undone_records", 0, KW_REQUIRED) == 10 &&
                    kw_get_int(gobj, jn_row, "undone_files", 0, KW_REQUIRED) == 10 &&
                    kw_get_int(gobj, jn_row, "undone_bytes", 0, KW_REQUIRED) > 10*4000 &&
                    kw_get_int(gobj, jn_row, "undone_t", 0, KW_REQUIRED) > (json_int_t)time(NULL) - 60,
                    "4. the records that nobody took");
                JSON_DECREF(jn_row)
                jn_row = kept_row(gobj, SECOND_NODE, "db2");
                check(kw_get_int(gobj, jn_row, "undone_t", 1, KW_REQUIRED) == 0, "4. nothing of the other one");
                JSON_DECREF(jn_row)
            }
            add_records(gobj, priv->promoted[0], 5);
            for(int i = 0; i < 2; i++) {
                close_store(&priv->promoted[i]);
            }
            next_step(gobj);
            break;

        case 9:
            if(!is_even(gobj, priv->sender_back, SECOND_NODE, "db1", "second/db1") ||
                    !is_even(gobj, priv->sender_back, SECOND_NODE, "db2", "second/db2")) {
                break;
            }
            no_rename_to = "/second_node/db1/promoted.json";
            promote_only(gobj, SECOND_NODE, "*", FALSE, 0, "5. the way back");
            next_step(gobj);
            break;

        case 10:
            if(no_rename_to) {
                if(row_says(kept_row(gobj, SECOND_NODE, "db1"), "state", "promoting")) {
                    break;
                }
                check(row_says(kept_row(gobj, SECOND_NODE, "db1"), "state", "failed") &&
                    row_begins(kept_row(gobj, SECOND_NODE, "db1"), "cause",
                        "a promotion of replicas of its node cannot go on: the stores are in their places, but "),
                    "5. with no mark it is not a replica");
                check(in_base(gobj, "test -d first/db1 && test ! -e kept/second_node/db1/tree-1/store"), "5. its store is in its place");
                no_rename_to = NULL;
                gobj_pause(priv->keeper);
                gobj_play(priv->keeper);
            }
            if(!are_promoted(gobj, SECOND_NODE)) {
                break;
            }
            check(in_base(gobj, "diff -r first/db1 second/db1 && diff -r first/db2 second/db2"), "5. the stores are back");
            gobj_pause(priv->sender_back);
            for(int i = 0; i < 2; i++) {
                command_ok(priv->keeper, "delete-replica",
                    json_pack("{s:s, s:s}", "replica_node", FIRST_NODE, "replica_name", names[i]));
                priv->stores[i] = open_store(gobj, i == 0? "again1": "again2", i == 0? "first/db1": "first/db2", "journals");
                add_records(gobj, priv->stores[i], 5);
            }
            check(in_base(gobj, "test -d second/db1 && test ! -e kept/test_node/db1"), "5. a promotion is forgotten");
            clock_ahead -= 3600;    // the clock of the node is an hour ahead of this one
            gobj_play(priv->sender);
            next_step(gobj);
            break;

        case 11:
            if(!all_even(gobj, 0)) {
                break;
            }
            check(!has_alert("replica_promoted", "db1") && !has_alert("replica_promoted", "db2"), "5. the alerts are over");
            check(priv->bases_again >= 2, "5. with another base");
            check(!has_alert("replica_late", "test_node/db1"), "5. it is not late");
            gobj_pause(priv->sender);
            next_step(gobj);
            break;

        case 12:
            if(!row_says(kept_row(gobj, FIRST_NODE, "db1"), "state", "no-link")) {
                break;
            }
            time_goes(gobj, 700);
            check(has_alert("replica_late", "test_node/db1"), "5. it is late, and the clock of its node does not hide it");
            check(delete_replica(gobj, "db1", FALSE) == -1, "5. a node that is not connected");
            {
                gobj_pause(priv->keeper);
                gobj_stop(priv->replica_keeper);
                check(in_base(gobj, "sed -i 's/\"seen_t\": *[0-9]*/\"seen_t\": 0/' kept/.sources.json && "
                    "grep -q '\"seen_t\": 0' kept/.sources.json"), "5. a machine that stopped before it knew the time");
                gobj_start(priv->replica_keeper);
                gobj_play(priv->keeper);
                jn_row = kept_row(gobj, FIRST_NODE, "db1");
                check(kw_get_int(gobj, jn_row, "seen_t", -1, KW_REQUIRED) == 0 &&
                    kw_get_int(gobj, jn_row, "behind_s", 0, KW_REQUIRED) < 24*3600, "5. it is not late from 1970");
                JSON_DECREF(jn_row)
            }
            gobj_play(priv->sender);
            next_step(gobj);
            break;

        case 13:
            if(!all_even(gobj, 0) || has_alert("replica_late", "test_node/db1")) {
                break;
            }
            command_ok(priv->keeper, "delete-replica", json_pack("{s:s, s:s}", "replica_node", FIRST_NODE, "replica_name", "db3"));
            jn_row = kept_row(gobj, FIRST_NODE, "db3");
            check(jn_row? FALSE: TRUE, "5. it is not in the list");
            JSON_DECREF(jn_row)
            next_step(gobj);
            break;

        case 14:
            if(!all_even(gobj, 0) || !in_base(gobj, "test -z \"$(ls -d kept/*/.old-* kept/*/*/.old-* 2>/dev/null)\"")) {
                break;
            }
            gobj_pause(priv->keeper);
            in_base(gobj, "echo '{' > kept/test_node/.promotion.json");
            gobj_play(priv->keeper);
            check(row_begins(kept_row(gobj, FIRST_NODE, "db3"), "cause",
                "a promotion of replicas of its node cannot go on: the list of its renames is damaged: "), "6. a damaged list");
            check(row_says(kept_row(gobj, FIRST_NODE, "db3"), "state", "failed"), "6. the state with a damaged list");
            check(row_says(kept_row(gobj, SECOND_NODE, "db1"), "state", "promoted"), "6. the replicas of another node");
            time_goes(gobj, 301);
            check(has_alert("replica_failed", "test_node/db1") && has_alert("replica_failed", "test_node/db3"),
                "6. the alerts of a damaged list");
            check(delete_replica(gobj, "db1", TRUE) == -1 && in_base(gobj, "test -d kept/test_node/db1/tree-*"),
                "6. nothing is deleted while a promotion did not end");
            promote_only(gobj, FIRST_NODE, "db1", FALSE, -1, "6. nor promoted");
            promote_only(gobj, FIRST_NODE, "db1", TRUE, -1, "6. nor with dry");
            check(in_base(gobj, "cd kept/test_node && echo '{}' > db3/promoted.new && "
                "echo \"{\\\"replicas\\\": [{\\\"name\\\": \\\"db3\\\", \\\"path\\\": \\\"$(echo $PWD/db3/tree-*/store)\\\", "
                "\\\"promoted_path\\\": \\\"$PWD/../../second/db3\\\"}]}\" > .promotion.json"), "6. a good list");
            jn_rows = promote(gobj, FIRST_NODE, "db3,db9", FALSE, -1, "6. one ended, and the other one is not there");
            check(json_array_size(jn_rows) == 1 && row_says(json_incref(json_array_get(jn_rows, 0)), "name", "db9"),
                "6. the one that ended is not refused");
            JSON_DECREF(jn_rows)
            check(row_says(kept_row(gobj, FIRST_NODE, "db3"), "state", "promoted"), "6. it is promoted");
            check(in_base(gobj, "diff -r first/db3 second/db3"), "6. the store of a promotion that went on");
            check(delete_replica(gobj, "db3", FALSE) == 0, "6. its promotion is forgotten");
            check(delete_replica(gobj, "db1", TRUE) == 0, "6. one that failed, with no link");
            check(!has_alert("replica_failed", "test_node/db1"), "6. the alert of one that is deleted");
            next_step(gobj);
            break;

        case 15:
            if(!all_even(gobj, 0) || has_alert("replica_failed", "test_node/db2") || has_alert("replica_failed", "test_node/db3")) {
                break;
            }
            gobj_pause(priv->sender);       // with no link nobody else asks to open them
            gobj_pause(priv->keeper);
            check(in_base(gobj, "cd kept/test_node && mkdir ../../second/ended3 && chmod 0 db1 db2 && echo '{}' > db3/promoted.new && "
                "echo \"{\\\"replicas\\\": [{\\\"name\\\": \\\"db3\\\", \\\"path\\\": \\\"$PWD/db3/moved\\\", "
                "\\\"promoted_path\\\": \\\"$PWD/../../second/ended3\\\"}]}\" > .promotion.moved"), "6. a list that stays");
            in_base(gobj, "cp kept/test_node/.promotion.moved list");
            gobj_play(priv->keeper);
            check(row_says(kept_row(gobj, FIRST_NODE, "db3"), "state", "promoted"), "6. its mark is made");
            check(row_says(kept_row(gobj, FIRST_NODE, "db1"), "state", "failed"), "6. one that cannot be opened");
            check(in_base(gobj, "test ! -e kept/test_node/.promotion.moved && mv list kept/test_node/.promotion.moved"),
                "6. its list is there again");
            unlinks_refused = 0;
            no_unlink = "/.promotion.moved";
            promote_only(gobj, FIRST_NODE, "db1", FALSE, -1, "6. with a list that stays");
            next_step(gobj);
            break;

        case 16:
            if(priv->polls < 2500/POLL_MS) {
                break;      // the timer of the keeper is of seconds
            }
            check(unlinks_refused == STORES, "6. one time by the command, one by each closed replica, and no more");
            no_unlink = NULL;
            check(in_base(gobj, "cd kept/test_node && rm .promotion.moved && chmod 02770 db1 db2 && "
                "echo '{}' > db1/promoted.new && echo '{}' > db2/promoted.new && "
                "echo \"{\\\"replicas\\\": [{\\\"name\\\": \\\"db1\\\", \\\"path\\\": \\\"$(echo $PWD/db1/tree-*/store)\\\", "
                "\\\"promoted_path\\\": \\\"$PWD/../../second/ended1\\\"}, "
                "{\\\"name\\\": \\\"db2\\\", \\\"path\\\": \\\"$(echo $PWD/db2/tree-*/store)\\\", "
                "\\\"promoted_path\\\": \\\"$PWD/../../second/ended2\\\"}]}\" > .promotion.json"), "6. one more list");
            check(delete_replica(gobj, "db1", FALSE) == 0 && in_base(gobj, "test ! -e kept/test_node/db1"),
                "6. the promotion ended before: it is not the only good data");
            check(row_says(kept_row(gobj, FIRST_NODE, "db2"), "state", "promoted"), "6. the other one of its list");
            check(in_base(gobj, "mv second/ended2 kept/test_node/db2/back"), "6. somebody moves a promoted store back");
            check(delete_replica(gobj, "db2", FALSE) == -1 && in_base(gobj, "test -d kept/test_node/db2/back/" TOPIC_NAME),
                "6. it can be its only store");
            check(in_base(gobj, "mv kept/test_node/db2/back second/ended2"), "6. the store goes to its place");
            check(delete_replica(gobj, "db2", FALSE) == 0 && delete_replica(gobj, "db3", FALSE) == 0, "6. they are forgotten too");
            gobj_play(priv->sender);
            next_step(gobj);
            break;

        case 17:
            if(!all_even(gobj, 0) || has_alert("replica_failed", "test_node/db2") || has_alert("replica_failed", "test_node/db3")) {
                break;
            }
            gobj_pause(priv->keeper);
            check(in_base(gobj, "cd kept/test_node && mkdir ../../second/taken && chmod 0 db2 && "
                "echo \"{\\\"replicas\\\": ["
                "{\\\"name\\\": \\\"db1\\\", \\\"path\\\": \\\"$(echo $PWD/db1/tree-*/store)\\\", "
                "\\\"promoted_path\\\": \\\"$PWD/../../second/taken\\\"}]}\" > .promotion.json"), "6. a list that is undone");
            gobj_play(priv->keeper);
            check(row_begins(kept_row(gobj, FIRST_NODE, "db1"), "promotion_cause",
                "there is something in the directory where it goes: "), "6. why it was undone");
            check(row_says(kept_row(gobj, FIRST_NODE, "db1"), "state", "no-link"), "6. it is a replica");
            check(row_says(kept_row(gobj, FIRST_NODE, "db2"), "promotion_cause", ""), "6. nothing to say of another one");
            check(row_begins(kept_row(gobj, FIRST_NODE, "db2"), "cause",
                "nobody can see if it was promoted: "), "6. one that nobody can see");
            check(in_base(gobj, "rmdir second/taken && chmod 02770 kept/test_node/db2 && cd kept/test_node && echo '{}' > db2/promoted.new && "
                "echo \"{\\\"replicas\\\": [{\\\"name\\\": \\\"db2\\\", \\\"path\\\": \\\"$(echo $PWD/db2/tree-*/store)\\\", "
                "\\\"promoted_path\\\": \\\"$PWD/../../second/ended4\\\"}]}\" > .promotion.json"), "6. it can be seen again");
            promote_only(gobj, FIRST_NODE, "db2", FALSE, 0, "6. the same command again ends its promotion");
            check(row_says(kept_row(gobj, FIRST_NODE, "db2"), "state", "promoted"), "6. it is promoted too");
            gobj_pause(priv->sender);
            gobj_pause(priv->keeper);
            next_step(gobj);
            break;

        case 18:
            if(priv->polls == 20) {
                gobj_stop(priv->sender_back);
                gobj_stop(priv->sender);
                gobj_unsubscribe_event(gobj_find_service("__input_side__", TRUE), EV_ON_MESSAGE, 0, gobj);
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
GOBJ_DEFINE_GCLASS(C_TEST6);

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
PUBLIC int register_c_test6(void)
{
    return create_gclass(C_TEST6);
}
