/****************************************************************************
 *          C_TEST4.C
 *
 *          Each side of the copies, against one written by hand.
 *
 *          C_HAND_GATE takes the place of the C_IOGATE of each side, with no
 *          link: the test opens it, closes it, reads what goes to it and gives
 *          what comes from it.
 *
 *          The sender:
 *
 *          1. A bad configuration, directories of copies with a prefix, two
 *             stores with one name, and a name that is not UTF-8.
 *          2. The alert copy_not_shipped after a start with the link closed,
 *             and when a link that was open closes. The alerts end when nobody
 *             wants them.
 *          3. A keeper that does not answer, and answers late: what it says of
 *             a try that is over is not of the next one.
 *          4. The link closes inside the send of a frame.
 *          5. A keeper that refuses with a long text that is not ASCII.
 *          6. The other store of a name goes when the first one is not there. A
 *             directory of copies that appears later. The newest copy of a
 *             store is deleted in the node. The cause of a refused copy that
 *             is not here now.
 *          7. Stopped with the link open, and started again. The list of a
 *             directory with a time that has not come.
 *
 *          The keeper:
 *
 *          8. Directories that are the same one, and one that is not absolute.
 *          9. Names that no copy has, more sources than the limit, and the
 *             times of a clock that was wrong.
 *         10. The alert copies_disk_low is over some hours after the last copy
 *             that was refused. A disk that is full at the begin.
 *         11. A damaged copy that is read again is damaged until the check
 *             ends. The check of an older copy does not delay the next one.
 *
 *         12. A directory that cannot be read is not one with nothing: the
 *             alerts and what is known of its sources stay.
 *         13. A copy with the name of one that is here: with its list, or not.
 *         14. A node whose copies cannot be read does not stop the others, nor
 *             does the lost+found of a disk that has the copies of one node.
 *             A result of a check that cannot be read does not end its alert.
 *             A command about a copy of that node says why it does nothing.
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
#include <dirent.h>
#include <sys/xattr.h>
#include <sys/stat.h>
#include "c_test4.h"
#include "c_archive_keeper.h"
#include "c_copy_sender.h"
#include <tr2_ship.h>

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define POLL_MS         20
#define STEP_TIMEOUT_MS 60000     // no measure of speed: hard disks under ctest -j8
#define ALERT_AFTER_S   1000
#define ANSWER_S        1800
#define DISK_LOW_S      (3*60*60) // of the keeper
#define SHORT_MS        200
#define LIST_OF_ONE     "[\"f\",1,5]\n"        // a file of one byte
#define SHA_OF_LIST     "528a7b04beba4af144534af101a0439da68e77acb97a0b9b64887bdf4003ed0f"
#define SHA_OF_NOTHING  "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"

/***************************************************************************
 *  The clocks of the two gclasses, and a full disk (--wrap)
 ***************************************************************************/
PRIVATE uint64_t ms_ahead = 0;          // of the monotonic clock
PRIVATE BOOL short_answer = FALSE;      // the next wait for an answer is SHORT_MS
PRIVATE BOOL disk_is_full = FALSE;      // no directory can be made
PRIVATE const char *dir_not_read = NULL;    // the end of its path: the process has too many open files

int __real_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode)
{
    if(disk_is_full) {
        errno = ENOSPC;
        return -1;
    }
    return __real_mkdir(path, mode);
}

DIR *__real_opendir(const char *path);
DIR *__wrap_opendir(const char *path);
DIR *__wrap_opendir(const char *path)
{
    size_t len = strlen(path);
    if(dir_not_read && len >= strlen(dir_not_read) && strcmp(path + len - strlen(dir_not_read), dir_not_read) == 0) {
        errno = EMFILE;
        return NULL;
    }
    return __real_opendir(path);
}

uint64_t __real_time_in_milliseconds_monotonic(void);
uint64_t __wrap_time_in_milliseconds_monotonic(void);
uint64_t __wrap_time_in_milliseconds_monotonic(void)
{
    return __real_time_in_milliseconds_monotonic() + ms_ahead;
}

uint64_t __real_start_msectimer(uint64_t milliseconds);
uint64_t __wrap_start_msectimer(uint64_t milliseconds);
uint64_t __wrap_start_msectimer(uint64_t milliseconds)
{
    if(milliseconds == DISK_LOW_S*1000 || (short_answer && milliseconds == ANSWER_S*1000)) {
        milliseconds = SHORT_MS;
    }
    return __real_start_msectimer(milliseconds);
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
    hgobj out;                      // the gate of the sender
    hgobj in;                       // the gate of the keeper
    hgobj sender;
    hgobj keeper;
    int step;
    int polls;                      // of this step
    uint64_t step_timeout;
    json_int_t try_number;          // of the first try of one.db
    int copies_failed;
    BOOL is_old;                    // the keeper said that it does not know the copies
    char base[PATH_MAX];
} PRIVATE_DATA;

/*
 *  C_HAND_GATE
 */
typedef struct {
    BOOL is_open;
    json_t *jn_frames;              // the headers that came
    BOOL says_stored;               // to each copy-begin
    const char *close_at;           // the link closes in the send of this cmd
    BOOL closes_later;              // its stop does not say that the link closes
} GATE_DATA;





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

/***************************************************************************
 *      Framework Methods of C_HAND_GATE
 ***************************************************************************/
PRIVATE void gate_mt_create(hgobj gobj)
{
    GATE_DATA *gate = gobj_priv_data(gobj);

    gate->jn_frames = json_array();
}

PRIVATE void gate_mt_destroy(hgobj gobj)
{
    GATE_DATA *gate = gobj_priv_data(gobj);

    JSON_DECREF(gate->jn_frames)
}

PRIVATE int gate_mt_start(hgobj gobj)
{
    return 0;
}

PRIVATE void close_gate(hgobj gobj);
PRIVATE int gate_mt_stop(hgobj gobj)
{
    GATE_DATA *gate = gobj_priv_data(gobj);

    if(gate->closes_later) {
        gate->closes_later = FALSE;
        gate->is_open = FALSE;
        return 0;
    }
    close_gate(gobj);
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
 *  A copy of a store, as its C_TRANGER leaves it
 ***************************************************************************/
PRIVATE void make_copy(hgobj gobj, const char *directory, const char *copy_id)
{
    BOOL good = in_base(gobj, "mkdir -p '%s/%s/store' && cd '%s/%s' && echo hello >store/file && "
        "find store -type f -printf '[\"%%P\", %%s, %%T@]\\n' | sed -E 's/\\.([0-9]{9})[0-9]*\\]$/\\1]/' >files.jsonl && "
        "echo '{\"database\": \"db\", \"copy_id\": \"%s\", \"t\": %s, \"directory\": \"/stores/%s\", "
        "\"files\": 1, \"bytes\": 6, \"encrypted\": false, \"min_read_version\": \"7.0.0\", \"sdk\": \"7.41.0\"}' >manifest.json",
        directory, copy_id, directory, copy_id, copy_id, copy_id, directory);
    check(good, "A copy cannot be made");
}

/***************************************************************************
 *  A command that goes well: its data, yours
 ***************************************************************************/
PRIVATE json_t *command_with(hgobj service, const char *cmd, json_t *kw)    // kw owned
{
    json_t *jn_resp = gobj_command(service, cmd, kw, service);
    check(kw_get_int(0, jn_resp, "result", -99, KW_REQUIRED) == 0, cmd);
    json_t *jn_data = json_incref(json_object_get(jn_resp, "data"));
    JSON_DECREF(jn_resp)
    return jn_data;
}

PRIVATE json_t *command(hgobj service, const char *cmd)
{
    return command_with(service, cmd, json_object());
}

/***************************************************************************
 *  A command of the keeper about a copy of n/b
 ***************************************************************************/
PRIVATE void about_copy(hgobj gobj, const char *cmd, const char *copy_id)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_data = command_with(priv->keeper, cmd,
        json_pack("{s:s, s:s, s:s}", "copy_node", "n", "copy_name", "b", "copy_id", copy_id));
    JSON_DECREF(jn_data)
}

/***************************************************************************
 *  What the check of a copy of n/b says
 ***************************************************************************/
PRIVATE BOOL is_check(hgobj gobj, const char *copy_id, const char *state)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL found = FALSE;
    json_t *jn_rows = command(priv->keeper, "list-copies");
    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        if(strcmp(kw_get_str(0, jn_row, "name", "", KW_REQUIRED), "b") == 0 &&
                strcmp(kw_get_str(0, jn_row, "copy_id", "", KW_REQUIRED), copy_id) == 0 &&
                strcmp(kw_get_str(0, jn_row, "check", "", KW_REQUIRED), state) == 0) {
            found = TRUE;
        }
    }
    JSON_DECREF(jn_rows)
    return found;
}

PRIVATE void rescan(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_data = command(priv->sender, "rescan");
    JSON_DECREF(jn_data)
}

/***************************************************************************
 *  Is a source in this state, with this copy in the keeper and this cause?
 ***************************************************************************/
PRIVATE BOOL is_source(hgobj gobj, const char *name, const char *state, const char *stored, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL found = FALSE;
    json_t *jn_rows = command(priv->sender, "list-sources");
    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        if(strcmp(kw_get_str(0, jn_row, "name", "", KW_REQUIRED), name) == 0 &&
                strcmp(kw_get_str(0, jn_row, "state", "", KW_REQUIRED), state) == 0 &&
                (!stored || strcmp(kw_get_str(0, jn_row, "stored_copy_id", "", KW_REQUIRED), stored) == 0) &&
                strstr(kw_get_str(0, jn_row, "cause", "", KW_REQUIRED), cause)) {
            found = TRUE;
        }
    }
    JSON_DECREF(jn_rows)
    return found;
}

/***************************************************************************
 *  An alert of the yuno: its id begins with `id`
 ***************************************************************************/
PRIVATE BOOL has_alert(const char *why, const char *id)
{
    size_t idx; json_t *jn_alert;
    json_array_foreach(gobj_read_json_attr(gobj_yuno(), "alerts"), idx, jn_alert) {
        if(strcmp(kw_get_str(0, jn_alert, "why", "", 0), why) == 0 &&
                strncmp(kw_get_str(0, jn_alert, "id", "", 0), id, strlen(id)) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The two ends of a gate
 ***************************************************************************/
PRIVATE void open_gate(hgobj gobj)
{
    GATE_DATA *gate = gobj_priv_data(gobj);

    gate->is_open = TRUE;
    gobj_publish_event(gobj, EV_ON_OPEN, json_pack("{s:{s:s}}", "__temp__", "channel", gobj_name(gobj)));
}

PRIVATE void close_gate(hgobj gobj)
{
    GATE_DATA *gate = gobj_priv_data(gobj);

    if(gate->is_open) {
        gate->is_open = FALSE;
        gobj_publish_event(gobj, EV_ON_CLOSE, json_pack("{s:{s:s}}", "__temp__", "channel", gobj_name(gobj)));
    }
}

PRIVATE void comes(hgobj gobj, const char *channel, json_t *jn_frame, const char *data)   // jn_frame owned
{
    char *header = json2uglystr(jn_frame);
    JSON_DECREF(jn_frame)
    size_t size = strlen(header) + (data? 1 + strlen(data): 0);
    gbuffer_t *gbuf = gbuffer_create(size, size);
    gbuffer_append(gbuf, header, strlen(header) + (data? 1: 0));
    if(data) {
        gbuffer_append(gbuf, (void *)data, strlen(data));
    }
    GBMEM_FREE(header)
    gobj_publish_event(gobj, EV_ON_MESSAGE, json_pack("{s:I, s:{s:s, s:I}}",
        "gbuffer", (json_int_t)(size_t)gbuf,
        "__temp__",
            "channel", channel,
            "channel_gobj", (json_int_t)(size_t)gobj
    ));
}

/***************************************************************************
 *  The last frame that a gate has with this cmd, not yours
 ***************************************************************************/
PRIVATE json_t *last_frame(hgobj gate_gobj, const char *cmd)
{
    GATE_DATA *gate = gobj_priv_data(gate_gobj);

    json_t *jn_found = NULL;
    size_t idx; json_t *jn_frame;
    json_array_foreach(gate->jn_frames, idx, jn_frame) {
        if(strcmp(kw_get_str(0, jn_frame, "cmd", "", 0), cmd) == 0) {
            jn_found = jn_frame;
        }
    }
    return jn_found;
}

PRIVATE BOOL is_last(hgobj gate_gobj, const char *cmd, const char *field, const char *part)
{
    json_t *jn_frame = last_frame(gate_gobj, cmd);
    return (jn_frame && strstr(kw_get_str(0, jn_frame, field, "", 0), part))? TRUE: FALSE;
}

/***************************************************************************
 *  A text whose letters, but the first one, have two bytes: the ones with an
 *  odd offset are the first ones of a letter
 ***************************************************************************/
PRIVATE const char *long_text(char *bf, size_t bfsize)
{
    size_t n = 0;
    bf[n++] = 'x';
    for(; n + 2 < bfsize; n += 2) {
        memcpy(bf + n, "\xc3\xb1", 2);
    }
    bf[n] = 0;
    return bf;
}

/***************************************************************************
 *  Did the sender offer a copy whose time has not come?
 ***************************************************************************/
PRIVATE BOOL offered_ahead(hgobj gate_gobj)
{
    GATE_DATA *gate = gobj_priv_data(gate_gobj);

    size_t idx; json_t *jn_frame;
    json_array_foreach(gate->jn_frames, idx, jn_frame) {
        const char *copy = kw_get_str(0, jn_frame, "copy", "", 0);
        if(strrchr(copy, '/') && atoll(strrchr(copy, '/') + 1) > (long long)time_in_seconds() + 3600) {
            return TRUE;
        }
    }
    return FALSE;
}

PRIVATE void forget_frames(hgobj gate_gobj)
{
    GATE_DATA *gate = gobj_priv_data(gate_gobj);

    json_array_clear(gate->jn_frames);
}

/***************************************************************************
 *  The keeper answers to the last begin, of this try (0: its own)
 ***************************************************************************/
PRIVATE void keeper_says(hgobj gate_gobj, const char *cmd, json_int_t try_number, json_t *jn_more)   // jn_more owned
{
    json_t *jn_begin = last_frame(gate_gobj, "copy-begin");
    json_object_set_new(jn_more, "cmd", json_string(cmd));
    json_object_set(jn_more, "copy", json_object_get(jn_begin, "copy"));
    json_object_set_new(jn_more, "try",
        json_integer(try_number? try_number: json_integer_value(json_object_get(jn_begin, "try"))));
    comes(gate_gobj, gobj_name(gate_gobj), jn_more, NULL);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void create_sender(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char one[PATH_MAX];
    char two[PATH_MAX];
    char three[PATH_MAX];
    char four[PATH_MAX];
    char later[PATH_MAX];
    char files[PATH_MAX];
    char files_b[PATH_MAX];
    char lists[PATH_MAX];
    char too_long[2*NAME_MAX];
    snprintf(too_long, sizeof(too_long), "/%0*d", NAME_MAX, 0);
    build_path(one, sizeof(one), priv->base, "copies1", NULL);
    build_path(two, sizeof(two), priv->base, "copies2", NULL);
    build_path(three, sizeof(three), priv->base, "copies3", NULL);
    build_path(four, sizeof(four), priv->base, "copies4", NULL);
    build_path(later, sizeof(later), priv->base, "later", NULL);
    build_path(files, sizeof(files), priv->base, "files", NULL);
    build_path(files_b, sizeof(files_b), priv->base, "files_b", NULL);
    build_path(lists, sizeof(lists), priv->base, "lists", NULL);
    priv->sender = gobj_create_service("copy_sender", C_COPY_SENDER, json_pack(
        "{s:[s, s, s, {s:s, s:s}, {s:s, s:s}, {s:s, s:s}, s, s], s:[{s:s, s:s, s:s}, {s:s, s:s, s:s}, {s:s, s:s, s:s}], "
        "s:s, s:s, s:i, s:i, s:i, s:i}",
        "copy_directories",
            later,
            "relative/copies",
            too_long,
            "path", one, "prefix", "a/b",
            "path", one, "prefix", "one",
            "path", two, "prefix", "two",
            three,
            four,
        "directories",
            "name", "files", "path", files, "after", "one.db",
            "name", "files2", "path", files, "after", "files",
            "name", "files", "path", files_b, "after", "one.db",
        "lists_directory", lists,
        "node_name", "test_node",
        "window", 0,
        "retry_period", 1,
        "answer_timeout", ANSWER_S,
        "copy_alert_after", ALERT_AFTER_S
    ), gobj_yuno());
    gobj_start(priv->sender);
    check(gobj_play(priv->sender) == 0, "The sender does not play");
}

PRIVATE hgobj create_keeper(hgobj gobj, const char *name, const char *backup_directory, const char *copies_directory, int free_percent)
{
    return gobj_create_service(name, C_ARCHIVE_KEEPER, json_pack("{s:s, s:s, s:[s], s:b, s:i, s:i, s:{s:{s:i}}}",
        "backup_directory", backup_directory,
        "copies_directory", copies_directory,
        "allowed_nodes", "n",
        "require_client_certificate", 0,
        "min_free_percent", free_percent,
        "max_sources_per_node", 1,
        "expected_copies",
            "n",
                "a", 1000
    ), gobj_yuno());
}

/***************************************************************************
 *  The begin of a copy, for the keeper
 ***************************************************************************/
PRIVATE json_t *begin_of(const char *copy, int try_number)
{
    return json_pack("{s:s, s:s, s:s, s:s, s:i, s:i, s:s, s:{s:s, s:s, s:s, s:i, s:i}}",
        "cmd", "copy-begin",
        "node", "n",
        "node_uuid", "uuid",
        "copy", copy,
        "try", try_number,
        "list_size", 10,
        "list_sha256", SHA_OF_NOTHING,
        "manifest",
            "database", "copy_by_hand",
            "copy_id", strrchr(copy, '/')? strrchr(copy, '/') + 1: "1500",
            "directory", "/stores/db",
            "files", 0,
            "bytes", 0
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void prepare(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    build_path(priv->base, sizeof(priv->base), getenv("HOME"), "tests_yuneta", "copy_by_hand", NULL);
    if(is_directory(priv->base)) {
        rmrdir(priv->base);
    }
    mkrdir(priv->base, 02770);
    in_base(gobj, "mkdir -p copies1/lost+found files files_b kept && mkdir \"copies1/$(printf 'x\\377')\" && "
        "echo '{}' >\"copies1/$(printf 'x\\377')/store.json\" && echo one >files/one");
    make_copy(gobj, "copies1/of_others/db", "1500");
    make_copy(gobj, "copies1/db", "1500");
    make_copy(gobj, "copies2/db", "1550");
    make_copy(gobj, "copies2/db", "1600");
    make_copy(gobj, "copies3/db", "1700");
    make_copy(gobj, "copies4/db", "1800");
    priv->out = gobj_find_service("__copy_side__", TRUE);
    priv->in = gobj_find_service("__input_side__", TRUE);
    create_sender(gobj);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void end_sender(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_pause(priv->sender);
    gobj_stop(priv->sender);
}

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
 *  A frame for the other side
 ***************************************************************************/
PRIVATE int gate_ac_send_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    GATE_DATA *gate = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, KW_REQUIRED);
    json_t *jn_frame = json_loadb(gbuffer_cur_rd_pointer(gbuf),
        strnlen(gbuffer_cur_rd_pointer(gbuf), gbuffer_leftbytes(gbuf)), 0, 0);
    const char *cmd = kw_get_str(gobj, jn_frame, "cmd", "", KW_REQUIRED);
    int ret = 0;
    json_array_append(gate->jn_frames, jn_frame);
    short_answer = FALSE;
    if(gate->close_at && strcmp(gate->close_at, cmd) == 0) {
        gate->close_at = NULL;
        close_gate(gobj);
        ret = -1;
    } else if(gate->says_stored && strcmp(cmd, "copy-begin") == 0) {
        gobj_post_event(gobj, EV_ON_MESSAGE, 0, gobj);
    }
    JSON_DECREF(jn_frame)

    KW_DECREF(kw);
    return ret;
}

/***************************************************************************
 *  The answer to a begin, in another turn of the loop
 ***************************************************************************/
PRIVATE int gate_ac_stored(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    keeper_says(gobj, "copy-stored", 0, json_object());

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The keeper plays again, and looks at all its copies: a node in each turn
 *  of the loop, all of them here
 ***************************************************************************/
PRIVATE void look_ends(void)
{
    for(int i = 0; i < 1000 && gobj_posted_events_size() > 0; i++) {
        gobj_deliver_posted_events();
    }
    check(gobj_posted_events_size() == 0, "The look at the copies does not end");
}

PRIVATE void play_again(hgobj keeper)
{
    gobj_pause(keeper);
    gobj_play(keeper);
    look_ends();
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
        if(priv->sender) {
            json_t *jn_rows = command(priv->sender, "list-sources");
            gobj_trace_json(gobj, jn_rows, "list-sources");
            JSON_DECREF(jn_rows)
        }
        GATE_DATA *out = gobj_priv_data(priv->out);
        gobj_trace_json(gobj, out->jn_frames, "frames of the sender");
        set_yuno_must_die();
        clear_timeout0(priv->timer);
        return 0;
    }

    if(priv->step == 0) {
        prepare(gobj);
        next_step(gobj);
        return 0;
    }
    GATE_DATA *out = gobj_priv_data(priv->out);
    switch(priv->step) {
        case 1:
            check(is_source(gobj, "one.db", "waiting", "", "the link with the keeper is closed"), "1. a store with a prefix");
            check(is_source(gobj, "two.db", "waiting", "", "the link with the keeper is closed"), "1. the other one");
            check(is_source(gobj, "db", "failed", "", "another source has that name"), "1. a name that two stores have");
            check(has_alert("copy_not_shipped", "db (/"), "1. the alert of the second one has its directory");
            {
                json_t *jn_rows = command(priv->sender, "list-sources");
                check(json_array_size(jn_rows) == 6, "1. a source of something that is no store");
                JSON_DECREF(jn_rows)
            }
            check(!has_alert("copy_not_shipped", "one.db"), "2. an alert before the link could open");
            rescan(gobj);
            check(!has_alert("copy_not_shipped", "one.db"), "2. an alert before the link could open");

            ms_ahead = 601*1000;
            rescan(gobj);
            check(has_alert("copy_not_shipped", "one.db"), "2. the link did not open in some minutes");
            check(!has_alert("copy_not_shipped", "files"), "2. a directory with no list yet");
            check(is_source(gobj, "files", "waiting", "", "") &&
                is_source(gobj, "files", "failed", "", "another source has that name"), "1. two directories with one name");

            short_answer = TRUE;
            open_gate(priv->out);
            next_step(gobj);
            break;

        case 2:
            if(!is_last(priv->out, "copy-begin", "copy", "one.db/1500")) {
                break;
            }
            {
                json_t *jn_begin = last_frame(priv->out, "copy-begin");
                priv->try_number = kw_get_int(0, jn_begin, "try", 0, KW_REQUIRED);
                check(priv->try_number > 0, "3. a try has its number");
                check(strcmp(kw_get_str(0, jn_begin, "manifest`database", "", KW_REQUIRED), "db") == 0,
                    "1. the database is the one of the store");
            }
            next_step(gobj);
            break;

        case 3:
            /*
             *  The keeper says nothing: the other source has its turn
             */
            if(!is_last(priv->out, "copy-begin", "copy", "two.db/1600")) {
                break;
            }
            check(is_source(gobj, "one.db", "failed", "", "the keeper does not answer"), "3. a keeper that says nothing");
            keeper_says(priv->out, "copy-stored", priv->try_number, json_object());
            check(is_source(gobj, "two.db", "sending", "", ""), "3. an answer of another try");
            keeper_says(priv->out, "copy-stored", 0, json_object());
            check(is_source(gobj, "two.db", "stored", "1600", ""), "3. the answer of its try");
            check(!has_alert("copy_not_shipped", "two.db"), "3. the alert of a copy that is stored");
            out->close_at = "copy-begin";       // the one of db, or of one.db
            next_step(gobj);
            break;

        case 4:
            if(out->close_at) {
                break;
            }
            check(is_source(gobj, "one.db", "failed", "", "") && is_source(gobj, "db", "waiting", "", ""),
                "4. the link closed in the send of a begin");
            forget_frames(priv->out);
            open_gate(priv->out);
            next_step(gobj);
            break;

        case 5:
            if(!last_frame(priv->out, "copy-begin")) {
                break;
            }
            out->close_at = "copy-data";
            keeper_says(priv->out, "copy-want", 0, json_pack("{s:[[i,i]]}", "lines", 0, 0));
            next_step(gobj);
            break;

        case 6:
            if(out->close_at) {
                break;
            }
            forget_frames(priv->out);
            open_gate(priv->out);
            next_step(gobj);
            break;

        case 7:
            if(!last_frame(priv->out, "copy-begin")) {
                break;
            }
            if(!priv->is_old) {
                priv->is_old = TRUE;
                char name[NAME_MAX];
                snprintf(name, sizeof(name), "%s", kw_get_str(0, last_frame(priv->out, "copy-begin"), "copy", "", 0));
                *strrchr(name, '/') = 0;
                comes(priv->out, gobj_name(priv->out),
                    json_pack("{s:s, s:s, s:s}", "cmd", "refused", "batch", "", "msg", "cmd unknown"), NULL);
                check(is_source(gobj, name, "failed", "", "the archive_keeper is of an SDK that does not take copies: update it"),
                    "5. a keeper that does not know the copies");
                forget_frames(priv->out);
                rescan(gobj);
                break;
            }
            {
                char msg[2*TR2_SHIP_WHY_SIZE];
                char name[NAME_MAX];
                snprintf(name, sizeof(name), "%s", kw_get_str(0, last_frame(priv->out, "copy-begin"), "copy", "", 0));
                *strrchr(name, '/') = 0;
                keeper_says(priv->out, "copy-refused", 0, json_pack("{s:s}", "msg", long_text(msg, sizeof(msg))));
                check(is_source(gobj, name, "failed", "", "the keeper refused it: x\xc3\xb1"), "5. the cause of a refused copy");
            }
            out->says_stored = TRUE;
            rescan(gobj);
            if(last_frame(priv->out, "copy-begin")) {
                gobj_post_event(priv->out, EV_ON_MESSAGE, 0, gobj);     // the one that began before
            }
            next_step(gobj);
            break;

        case 8:
            if(!is_source(gobj, "one.db", "stored", "1500", "") || !is_source(gobj, "db", "stored", "1700", "") ||
                    !is_source(gobj, "files", "stored", NULL, "")) {
                break;
            }
            check(in_base(gobj, "test $(ls lists/files | wc -l) = 1"), "5. the list of the directory");
            check(is_source(gobj, "db", "failed", "", "another source has that name"), "6. the second one of the name");

            /*
             *  The link closes a long time after the play
             */
            out->says_stored = FALSE;
            make_copy(gobj, "later/other", "1890");
            rescan(gobj);
            close_gate(priv->out);
            check(is_source(gobj, "other", "waiting", "", "the link with the keeper is closed"), "2. a new one, with no link");
            check(!has_alert("copy_not_shipped", "other"), "2. an alert when the link closes");
            {
                json_t *jn_filter = json_pack("{s:s}", "__gclass_name__", C_TIMER);
                hgobj timer = gobj_find_child(priv->sender, jn_filter);
                check(gobj_read_integer_attr(timer, "msec") > 500*1000, "2. the time of the alert, with no link");
            }
            open_gate(priv->out);
            next_step(gobj);
            break;

        case 9:
            /*
             *  A copy that the keeper refused is not here now
             */
            if(!is_last(priv->out, "copy-begin", "copy", "other/1890")) {
                break;
            }
            keeper_says(priv->out, "copy-refused", 0, json_pack("{s:s}", "msg", "no"));
            check(is_source(gobj, "other", "failed", "", "the keeper refused it: no"), "5. the refused one");
            in_base(gobj, "rm -rf later/other/1890");
            rescan(gobj);
            check(is_source(gobj, "other", "no-copy", "", "") && !is_source(gobj, "other", "no-copy", "", "refused"),
                "5. the cause of a copy that is not here");
            out->says_stored = TRUE;
            forget_frames(priv->out);
            in_base(gobj, "rm -rf copies3/db copies2/db/1600");
            make_copy(gobj, "later/other", "1900");
            rescan(gobj);
            next_step(gobj);
            break;

        case 10:
            if(!is_source(gobj, "db", "stored", "1800", "") || !is_source(gobj, "other", "stored", "1900", "")) {
                break;
            }
            check(!has_alert("copy_not_shipped", "db"), "6. the alert of the second one is over");
            check(is_source(gobj, "two.db", "stored", "1600", ""), "6. a newest copy older than the stored one");
            check(!is_last(priv->out, "copy-begin", "copy", "two.db"), "6. it was offered");
            make_copy(gobj, "later/other", "1950");
            in_base(gobj, "touch later/.ready/other");
            next_step(gobj);
            break;

        case 11:
            if(!is_source(gobj, "other", "stored", "1950", "")) {
                break;      // nobody said rescan: the watch is on
            }
            check(!has_alert("copy_not_shipped", "files ("), "2. an alert before its time");
            gobj_write_integer_attr(priv->sender, "copy_alert_after", 1);
            next_step(gobj);
            break;

        case 12:
            if(!has_alert("copy_not_shipped", "files (")) {
                break;
            }
            gobj_write_integer_attr(priv->sender, "copy_alert_after", 0);
            check(!has_alert("copy_not_shipped", ""), "2. an alert that nobody wants");
            gobj_write_integer_attr(priv->sender, "copy_alert_after", ALERT_AFTER_S);

            /*
             *  A keeper that does not answer, and a new time for it
             */
            out->says_stored = FALSE;
            make_copy(gobj, "later/other", "1960");
            rescan(gobj);
            next_step(gobj);
            break;

        case 13:
            if(!is_last(priv->out, "copy-begin", "copy", "other/1960")) {
                break;
            }
            keeper_says(priv->out, "copy-want", 0, json_pack("{s:[]}", "lines"));
            gobj_write_integer_attr(priv->sender, "answer_timeout", 1);
            next_step(gobj);
            break;

        case 14:
            if(!is_source(gobj, "other", "failed", "1950", "the keeper does not answer")) {
                break;
            }

            /*
             *  Stopped with the link open, and started again
             */
            gobj_write_integer_attr(priv->sender, "answer_timeout", ANSWER_S);
            out->closes_later = TRUE;
            end_sender(gobj);
            check(!out->is_open, "7. its gate was stopped");
            make_copy(gobj, "later/third", "1970");
            gobj_start(priv->sender);
            check(gobj_play(priv->sender) == 0, "7. it plays again");
            check(is_source(gobj, "third", "waiting", "", "the link with the keeper is closed"), "7. the link of before");
            out->says_stored = TRUE;
            open_gate(priv->out);
            rescan(gobj);       // the one that failed too
            next_step(gobj);
            break;

        case 15:
            if(!is_source(gobj, "other", "stored", "1960", "") || !is_source(gobj, "third", "stored", "1970", "")) {
                break;
            }
            end_sender(gobj);
            next_step(gobj);
            break;

        case 16:
            if(priv->polls < 20) {
                break;
            }
            gobj_destroy(priv->sender);
            check(in_base(gobj, "cd lists/files && old=$(ls) && new=$(($(date +%%s) + 100000)) && mv $old $new && "
                "sed -i \"s/\\\"$old\\\"/\\\"$new\\\"/\" $new/manifest.json && grep -q $new $new/manifest.json"), "7. the list of another time");
            forget_frames(priv->out);
            create_sender(gobj);
            open_gate(priv->out);
            next_step(gobj);
            break;

        case 17:
            if(!is_source(gobj, "files", "stored", NULL, "")) {
                break;
            }
            check(in_base(gobj, "test $(ls lists/files | wc -l) = 1 && test $(ls lists/files) -le $(($(date +%%s) + 60))"),
                "7. a list with a time that has not come");
            check(!offered_ahead(priv->out), "7. that list went to the keeper");
            end_sender(gobj);
            next_step(gobj);
            break;

        case 18:
            if(priv->polls < 20) {
                break;
            }
            gobj_destroy(priv->sender);
            priv->sender = NULL;
            {
                char kept[PATH_MAX];
                char same[PATH_MAX + 16];
                const char *names[] = {"new", "kept"};      // one is not there yet
                for(size_t i = 0; i < ARRAY_SIZE(names); i++) {
                    build_path(kept, sizeof(kept), priv->base, names[i], NULL);
                    snprintf(same, sizeof(same), "%s//%s/", priv->base, names[i]);
                    hgobj keeper_same = create_keeper(gobj, "keeper_same", i == 0? "": kept, same, 1);
                    if(i == 0) {
                        gobj_write_str_attr(keeper_same, "replicas_directory", kept);
                    }
                    check(gobj_start(keeper_same) < 0, "8. the two directories are one");
                    check(gobj_play(keeper_same) < 0, "8. and it plays");
                    gobj_stop(keeper_same);
                    gobj_destroy(keeper_same);
                }

                char outer[PATH_MAX];
                char inner[PATH_MAX];
                build_path(outer, sizeof(outer), priv->base, "outer", NULL);
                build_path(inner, sizeof(inner), outer, "inner", NULL);
                for(int i = 0; i < 2; i++) {    // the two orders
                    hgobj keeper_inside = create_keeper(gobj, "keeper_inside", i == 0? outer : inner, i == 0? inner : outer, 1);
                    check(gobj_start(keeper_inside) < 0, "8. one directory is inside the other");
                    check(gobj_play(keeper_inside) < 0, "8. and it plays with one inside the other");
                    gobj_stop(keeper_inside);
                    gobj_destroy(keeper_inside);
                }

                hgobj keeper = create_keeper(gobj, "keeper_relative", "", "kept", 1);
                gobj_start(keeper);
                gobj_play(keeper);
                comes(priv->in, "c1", begin_of("a/1500", 5), NULL);
                check(is_last(priv->in, "copy-refused", "msg", "the keeper is not playing"), "8. a relative directory");
                gobj_pause(keeper);
                gobj_stop(keeper);
                gobj_destroy(keeper);
                forget_frames(priv->in);

                in_base(gobj, "echo '{\"n/a\": {\"first_t\": 99999999999, \"checked_t\": 99999999999}}' >kept/.sources.json");
                priv->keeper = create_keeper(gobj, "keeper", "", kept, 1);
                gobj_start(priv->keeper);
                gobj_play(priv->keeper);
                look_ends();
                check(in_base(gobj, "! grep -q 99999999999 kept/.sources.json && grep -q first_t kept/.sources.json"),
                    "9. a time that has not come");
                const sdata_desc_t *desc = gobj_command_desc(priv->keeper, NULL, TRUE);
                for(; desc && desc->name; desc++) {
                    if(strcmp(desc->name, "help") != 0 && strcmp(desc->name, "authzs") != 0) {
                        check((desc->flag & SDF_AUTHZ_X)? TRUE: FALSE, desc->name);
                    }
                }
            }
            {
                char copy[601];
                comes(priv->in, "c1", begin_of(long_text(copy, sizeof(copy)), 7), NULL);
                json_t *jn_frame = last_frame(priv->in, "copy-refused");
                check(is_last(priv->in, "copy-refused", "msg", "its name is not"), "9. a long name");
                check(kw_get_int(0, jn_frame, "try", 0, 0) == 7, "9. the try of the refused one");
                forget_frames(priv->in);
                comes(priv->in, "c2", json_pack("{s:s, s:s, s:i, s:i}", "cmd", "copy-data", "copy", "", "line", 0, "offset", 0), "x");
                check(is_last(priv->in, "copy-refused", "msg", "nobody began"), "9. a part of a copy with no name");
                forget_frames(priv->in);
                comes(priv->in, "c1", begin_of("a/1500", 8), NULL);
                comes(priv->in, "c2", begin_of("b/1500", 9), NULL);
                check(is_last(priv->in, "copy-refused", "msg", "no more are taken"), "9. one source more");
                check(is_last(priv->in, "copy-refused", "copy", "b/1500"), "9. the other source is taken");
            }
            next_step(gobj);
            break;

        case 19:
            if(!is_last(priv->in, "copy-want", "copy", "a/1500")) {
                break;
            }
            check(kw_get_int(0, last_frame(priv->in, "copy-want"), "try", 0, 0) == 8, "9. the try of what it wants");
            gobj_pause(priv->keeper);
            gobj_stop(priv->keeper);
            gobj_destroy(priv->keeper);
            forget_frames(priv->in);
            {
                char kept[PATH_MAX];
                build_path(kept, sizeof(kept), priv->base, "kept", NULL);
                priv->keeper = create_keeper(gobj, "keeper", "", kept, 100);
            }
            gobj_start(priv->keeper);
            gobj_play(priv->keeper);
            {
                json_t *jn_begin = begin_of("a/1500", 10);
                json_t *jn_manifest = json_object_get(jn_begin, "manifest");
                json_object_set_new(jn_begin, "list_sha256", json_string(SHA_OF_LIST));
                json_object_set_new(jn_manifest, "files", json_integer(1));
                json_object_set_new(jn_manifest, "bytes", json_integer(1));
                comes(priv->in, "c1", jn_begin, NULL);
            }
            next_step(gobj);
            break;

        case 20:
            if(!is_last(priv->in, "copy-refused", "msg", "no room in the disk")) {
                if(last_frame(priv->in, "copy-want")) {     // there is room for the list
                    forget_frames(priv->in);
                    comes(priv->in, "c1", json_pack("{s:s, s:s, s:i, s:i, s:i, s:s}",
                        "cmd", "copy-data", "copy", "a/1500", "try", 10, "line", 0, "offset", 0, "sha256", SHA_OF_LIST), LIST_OF_ONE);
                }
                break;
            }
            check(has_alert("copies_disk_low", "n/a"), "10. a disk with no room");
            play_again(priv->keeper);
            check(has_alert("copies_disk_low", "n/a"), "10. it is over too soon");
            next_step(gobj);
            break;

        case 21:
            if(priv->polls < 2*SHORT_MS/POLL_MS) {
                break;
            }
            play_again(priv->keeper);
            check(!has_alert("copies_disk_low", "n/a"), "10. it is never over");
            disk_is_full = TRUE;
            forget_frames(priv->in);
            comes(priv->in, "c1", begin_of("a/1501", 11), NULL);
            disk_is_full = FALSE;
            check(is_last(priv->in, "copy-refused", "msg", "its directory cannot be made"), "10. a disk that is full");
            check(has_alert("copies_disk_low", "n/a"), "10. a disk that is full, at the begin");

            /*
             *  A damaged copy that is read again, and an older one
             */
            make_copy(gobj, "kept/n/b", "1500");
            make_copy(gobj, "kept/n/b", "1550");
            make_copy(gobj, "kept/n/b", "1600");
            in_base(gobj, "echo '{\"directory\": \"/stores/b\"}' >kept/n/b/store.json && echo '{\"check\": \"damaged\", \"checked_t\": 1700, \"damaged_files\": 1}' >kept/n/b/1600/check.json");
            play_again(priv->keeper);
            check(has_alert("copy_damaged", "n/b/1600"), "11. a damaged copy");
            about_copy(gobj, "check-copy", "1600");
            about_copy(gobj, "delete-copy", "1550");
            check(is_check(gobj, "1600", "checking"), "11. it is read again");
            check(has_alert("copy_damaged", "n/b/1600"), "11. it is damaged until the check ends");
            next_step(gobj);
            break;

        case 22:
            if(!is_check(gobj, "1600", "damaged") || priv->polls < 1100/POLL_MS) {
                break;      // the next check has another second
            }
            check(in_base(gobj, "! ls -d kept/n/b/.old* 2>/dev/null"), "11. the deleted one goes first");
            check(in_base(gobj, "tr -d ' \\n' <kept/.sources.json | grep -q '\"n/b\":{[^}]*\"checked_t\":[1-9]'"),
                "11. when the newest one was read");
            in_base(gobj, "cp kept/.sources.json sources_before");
            about_copy(gobj, "check-copy", "1500");
            next_step(gobj);
            break;

        case 23:
            if(!is_check(gobj, "1500", "damaged")) {
                break;
            }
            check(in_base(gobj, "cmp kept/.sources.json sources_before"), "11. an older one is not the newest one");
            {
                /*
                 *  A directory that cannot be read is not one with nothing: the root, the one of the
                 *  node, and the one of the source
                 */
                const char *directories[] = {"/kept", "/kept/n", "/kept/n/b"};
                for(size_t i = 0; i < ARRAY_SIZE(directories); i++) {
                    dir_not_read = directories[i];
                    play_again(priv->keeper);
                    json_t *jn_resp = gobj_command(priv->keeper, "list-copies", json_object(), priv->keeper);
                    check(kw_get_int(0, jn_resp, "result", 0, KW_REQUIRED) == -1, "12. a list with nothing");
                    JSON_DECREF(jn_resp)
                    dir_not_read = NULL;
                    check(has_alert("copy_damaged", "n/b/1600") && has_alert("copy_damaged", "n/b/1500"),
                        "12. the alerts of copies that cannot be read");
                    check(!has_alert("copy_late", "n/a"), "12. an alert for a directory that cannot be read");
                    check(in_base(gobj, "cmp kept/.sources.json sources_before"), "12. what is known of the sources");
                }
                check(is_check(gobj, "1500", "damaged"), "12. they are read again");

                /*
                 *  Another node, that can be read
                 */
                make_copy(gobj, "kept/m/c", "1600");
                in_base(gobj, "echo '{\"directory\": \"/stores/c\"}' >kept/m/c/store.json && mkdir -m 0 kept/n/lost+found && "
                    "echo '{\"check\": \"damaged\", \"checked_t\": 1700, \"damaged_files\": 1}' >kept/m/c/1600/check.json");
                play_again(priv->keeper);
                check(has_alert("copy_damaged", "m/c/1600") && has_alert("copy_damaged", "n/b/1600"), "14. with a lost+found");
                dir_not_read = "/kept/n";
                in_base(gobj, "mv kept/m/c/1600/check.json damaged.json");
                play_again(priv->keeper);
                json_t *jn_partial = gobj_command(priv->keeper, "list-copies", json_object(), priv->keeper);
                check(kw_get_int(0, jn_partial, "result", -1, KW_REQUIRED) == 0 &&
                    json_array_size(kw_get_list(0, jn_partial, "data", 0, KW_REQUIRED)) == 1, "14. the rows of the other node");
                check(strstr(kw_get_str(0, jn_partial, "comment", "", KW_REQUIRED), "of 1 nodes cannot be read") != NULL,
                    "14. it says that a node is not there");
                JSON_DECREF(jn_partial)
                const char *commands[] = {"check-copy", "delete-copy"};
                for(size_t i = 0; i < ARRAY_SIZE(commands); i++) {
                    json_t *jn_resp = gobj_command(priv->keeper, commands[i],
                        json_pack("{s:s, s:s, s:s}", "copy_node", "n", "copy_name", "b", "copy_id", "1600"), priv->keeper);
                    check(kw_get_int(0, jn_resp, "result", 0, KW_REQUIRED) == -1 && strstr(
                        kw_get_str(0, jn_resp, "comment", "", KW_REQUIRED), "the node 'n' cannot be read") != NULL, commands[i]);
                    JSON_DECREF(jn_resp)
                }
                dir_not_read = NULL;
                check(!has_alert("copy_damaged", "m/c/1600"), "14. the alerts of the other node go on");
                check(has_alert("copy_damaged", "n/b/1600"), "14. and the ones of this one stay");
                if(geteuid() != 0) {    // root reads any file
                    in_base(gobj, "mv damaged.json kept/m/c/1600/check.json");
                    play_again(priv->keeper);
                    in_base(gobj, "chmod 0 kept/m/c/1600/check.json");
                    play_again(priv->keeper);
                    check(has_alert("copy_damaged", "m/c/1600"), "14. a result that cannot be read");
                    in_base(gobj, "chmod 660 kept/m/c/1600/check.json; chmod 0 kept/m/c/1600/manifest.json");
                    play_again(priv->keeper);
                    check(has_alert("copy_damaged", "m/c/1600"), "14. a manifest that cannot be read");
                }
                in_base(gobj, "rm -rf kept/m; rmdir kept/n/lost+found");
                play_again(priv->keeper);

                /*
                 *  A copy with the name of one that is here
                 */
                char path[PATH_MAX];
                build_path(path, sizeof(path), priv->base, "kept/n/b/1600/files.jsonl", NULL);
                check(setxattr(path, "user.sha256", SHA_OF_LIST, strlen(SHA_OF_LIST), 0) == 0, "13. the sha256 of its list");
                forget_frames(priv->in);
                json_t *jn_begin = begin_of("b/1600", 12);
                json_object_set_new(json_object_get(jn_begin, "manifest"), "directory", json_string("/stores/b"));
                comes(priv->in, "c1", json_deep_copy(jn_begin), NULL);
                check(is_last(priv->in, "copy-refused", "msg", "another copy with its name is here"), "13. another list");
                json_object_set_new(jn_begin, "list_sha256", json_string(SHA_OF_LIST));
                comes(priv->in, "c1", jn_begin, NULL);
            }
            next_step(gobj);
            break;

        case 24:
            if(!is_last(priv->in, "copy-stored", "copy", "b/1600")) {
                break;      // the same list: it is here already
            }
            gobj_pause(priv->keeper);
            gobj_stop(priv->keeper);
            next_step(gobj);
            break;

        case 25:
            if(priv->polls >= 20) {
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
    .mt_start   = mt_start,
    .mt_stop    = mt_stop,
    .mt_play    = mt_play,
    .mt_pause   = mt_pause,
};
PRIVATE const GMETHODS gate_gmt = {
    .mt_create  = gate_mt_create,
    .mt_destroy = gate_mt_destroy,
    .mt_start   = gate_mt_start,
    .mt_stop    = gate_mt_stop,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_TEST4);
GOBJ_DEFINE_GCLASS(C_HAND_GATE);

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

PRIVATE int create_gate_gclass(gclass_name_t gclass_name)
{
    /*------------------------*
     *      States
     *------------------------*/
    ev_action_t st_idle[] = {
        {EV_SEND_MESSAGE,           gate_ac_send_message,   0},
        {EV_ON_MESSAGE,             gate_ac_stored,         0},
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
        {EV_SEND_MESSAGE,           0},
        {EV_ON_MESSAGE,             EVF_OUTPUT_EVENT},
        {EV_ON_OPEN,                EVF_OUTPUT_EVENT},
        {EV_ON_CLOSE,               EVF_OUTPUT_EVENT|EVF_NO_WARN_SUBS},
        {NULL, 0}
    };

    /*----------------------------------------*
     *          Register GClass
     *----------------------------------------*/
    return gclass_create(
        gclass_name,
        event_types,
        states,
        &gate_gmt,
        0,  // Local methods table (LMETHOD)
        attrs_table,
        sizeof(GATE_DATA),
        0,  // Authorization table
        0,  // Command table
        s_user_trace_level,
        0   // GClass flags
    )? 0: -1;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_test4(void)
{
    return create_gclass(C_TEST4);
}

PUBLIC int register_c_hand_gate(void)
{
    return create_gate_gclass(C_HAND_GATE);
}
