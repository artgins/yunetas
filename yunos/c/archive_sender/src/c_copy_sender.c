/***********************************************************************
 *          c_copy_sender.c
 *          Copy_sender GClass.
 *
 *          Send the copies of the stores of this node, and the directories
 *          that go with them, to the keeper of the copies
 *
 *          The design is DESIGN-store-copy.md §7, in timeranger2. What a copy
 *          is, how its files are read and how the keeper asks for them are in
 *          tr2_ship.h. Here are the sources, the frames, and the times.
 *
 *          A source is one of these:
 *
 *          - A store: a directory <copy_directory>/<database>/ with the
 *            copies that its C_TRANGER makes. They are found in each one of
 *            `copy_directories`, not configured. The end of a copy makes
 *            <copy_directory>/.ready/<database> again, and this gclass
 *            watches that ONE directory (C_FS). A mark says only "look".
 *            The name of the source is the one of its directory, after the
 *            `prefix` of its copy_directory and a dot when it has one: two
 *            stores of a node can have the same name.
 *          - A plain directory of `directories`. Its list is made here, in
 *            <lists_directory>/<name>/, and from there it is as a copy whose
 *            files are in another place. It goes after the copy of a store
 *            (`after`), or each day (`at`).
 *
 *          Only the newest copy of a source goes, one at a time, by a link of
 *          its own (`output_service`: C_IOGATE -> C_CHANNEL -> C_PROT_TCP4H
 *          -> C_TCP). A first copy takes hours, so it cannot be before the
 *          batches of an archive.
 *
 *          Nothing is remembered on the disk of what the keeper has: the
 *          newest copy is offered, and a keeper that has it says "stored".
 *
 *          The frames, a compact json; "copy-data" adds a NUL and the bytes:
 *
 *              copy-begin      ->  what the copy is, and the sha256 of its list
 *              copy-want       <-  the lines of the list whose files it needs
 *              copy-data       ->  a part of a file
 *              copy-ack        <-  the bytes and the frames that arrived since
 *                                  the begin, for the `window`, and the files
 *                                  and bytes of the copy that are there
 *              copy-stored     <-  it is whole there
 *              copy-refused    <-  it is not taken: tried again later
 *
 *          Each try of a copy has a number, `try`, in its begin and in all
 *          the answers: the one of a try that this side left is not of the
 *          next one. A keeper that says nothing for `answer_timeout` is a
 *          failure.
 *
 *          A source that fails waits for `retry_period`, twice as much each
 *          time, an hour at most, and the others go on. A link that closes is
 *          not a failure: what arrived is there, and the rest goes when it
 *          opens. A copy that `copies_kept` removes while it goes is left, and
 *          the newest one goes.
 *
 *          The alert `copy_not_shipped`: a source with a copy that waits more
 *          than `copy_alert_after`, counted from the first one that waits. At
 *          its start this yuno does not know what the keeper has, so a source
 *          with no failure gives it time to say so.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

#include <tr2_ship.h>

#include "c_copy_sender.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define READY_DIRECTORY     ".ready"
#define SOURCE_FILE         "store.json"    // of a directory of copies: the store that they are of
#define SLICE_MS            5
#define MAX_LISTS           3               // one behind another, of a directory whose files change
#define MAX_RETRY_S         (60*60)
#define LOOK_MS             (60*60*1000)    // the times are of the wall clock, and that clock can be set
#define SAME_ROUND_S        (12*60*60)      // two copies this near are of the same day
#define MAX_FRAMES          1000            // sent and not acknowledged: most of the files are small
#define DEFAULT_WINDOW      8388608
#define START_S             (10*60)         // for the link to open after the start, before an alert

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef enum {
    SEND_NOTHING = 0,
    SEND_LISTING,       // the list of a plain directory is being made
    SEND_HASHING,       // the list of the copy is being read
    SEND_FILES          // the keeper has the begin: it asks, and the files go
} send_phase_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void look_and_send(hgobj gobj);
PRIVATE void set_next_look(hgobj gobj);
PRIVATE void wait_answer(hgobj gobj);
PRIVATE void close_shipping(hgobj gobj);
PRIVATE void end_shipping(hgobj gobj);
PRIVATE void say_not_shipped(hgobj gobj, json_t *jn_source, BOOL on);
PRIVATE const char *cause_of(hgobj gobj, json_t *jn_source);
PRIVATE json_t *source_row(hgobj gobj, const char *base, json_t *jn_source);
PRIVATE json_t *source_of_name(hgobj gobj, const char *name);
PRIVATE BOOL needs_list(hgobj gobj, json_t *jn_source);
PRIVATE void add_copy_directory(hgobj gobj, json_t *jn_directory);
PRIVATE void turn_watchers(hgobj gobj, BOOL on);
PRIVATE int find_lists_directory(hgobj gobj);
PRIVATE void add_directory(hgobj gobj, json_t *jn_directory);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_sources(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_rescan(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_authzs[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "authz",        0,              0,          "permission to search"),
SDATAPM (DTP_STRING,    "service",      0,              0,          "Service where to search the permission. If empty print all service's permissions"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "authzs",           0,                  0,              pm_authzs,      cmd_authzs,     "Authorization's help"),
SDATACM2 (DTP_SCHEMA,   "list-sources",     SDF_AUTHZ_X,        0,              0,              cmd_list_sources,"The stores and the directories of this node that go to the keeper of the copies, and what is still to go of each one"),
SDATACM2 (DTP_SCHEMA,   "rescan",           SDF_AUTHZ_X,        0,              0,              cmd_rescan,     "Look for new copies, and send now the ones that failed and wait"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_LIST,    "copy_directories", SDF_RD,             "[]",       "Directories with the copies of the stores: the copy_directory of each C_TRANGER of the node. The stores are found there. Each one is an absolute path, or {\"path\": \"/yuneta/store/backups/cc-com\", \"prefix\": \"cc-com\"}: its stores are then cc-com.<store> in the keeper. A prefix is needed when two of them have a store of the same name"),
SDATA (DTP_LIST,    "stores",           SDF_RD,             "[]",       "Only for a store that another one names: [{\"name\": \"tr_readings\", \"after\": \"treedb_myapp\"}], with their prefixes. The records of `after` name records of `name`, so the copy of `name` must be the later one: a WARNING says when it is not"),
SDATA (DTP_LIST,    "directories",      SDF_RD,             "[]",       "Directories that are no store: [{\"name\": \"binaries\", \"path\": \"/yuneta/store/myapp/binaries\", \"after\": \"treedb_myapp\", \"exclude\": [\"*.part\"]}]. A new version goes when the keeper has a new copy of the store `after` (with its prefix), or without it each day at the local time \"at\": \"HH:MM\". `exclude`: patterns of names"),
SDATA (DTP_STRING,  "lists_directory",  SDF_RD,             "",         "Absolute directory for the lists of `directories`, out of them. Empty: copy_lists of the realm directory of the yuno"),
SDATA (DTP_STRING,  "node_name",        SDF_RD,             "",         "Name of this node in the keeper: the cn or a DNS name of its client certificate. Empty: the host name"),
SDATA (DTP_STRING,  "output_service",   SDF_RD,             "__copy_side__", "The C_IOGATE service whose channel goes to the archive_keeper. Of the copies alone, not the one of archive_sender"),
SDATA (DTP_INTEGER, "chunk_size",       SDF_RD,             "262144",   "Bytes of a file sent in one frame"),
SDATA (DTP_INTEGER, "window",           SDF_RD,             "8388608",  "Bytes sent and not yet acknowledged by the keeper"),
SDATA (DTP_INTEGER, "retry_period",     SDF_WR,             "60",       "Seconds that a source waits after it failed, twice as many each time, an hour at most"),
SDATA (DTP_INTEGER, "answer_timeout",   SDF_WR,             "1800",     "Seconds that the keeper can be with no answer about the copy that goes to it. After them the copy failed, and it is tried again. 0: no limit"),
SDATA (DTP_INTEGER, "copy_alert_after", SDF_WR,             "86400",    "Seconds that the copies of a source wait before the alert copy_not_shipped. 0: no alert"),

SDATA (DTP_INTEGER, "sources",          SDF_RD|SDF_STATS,   "0",        "Sources found or configured"),
SDATA (DTP_INTEGER, "sources_waiting",  SDF_RD|SDF_STATS,   "0",        "Sources whose newest copy is not in the keeper"),
SDATA (DTP_INTEGER, "copies_stored",    SDF_RD|SDF_STATS,   "0",        "Copies that the keeper said it has, also the ones that it had already"),
SDATA (DTP_INTEGER, "copies_failed",    SDF_RD|SDF_STATS,   "0",        "Tries of a copy that failed (it is tried again)"),
SDATA (DTP_INTEGER, "bytes_sent",       SDF_RD|SDF_STATS,   "0",        "Bytes of files sent"),

SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_POINTER, "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER, "user_data2",       0,                  0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_COPIES    = 0x0001,
    TRACE_FRAMES    = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"copies",          "Trace the copies offered, stored, failed and left"},
{"frames",          "Trace the frames to and from the archive_keeper"},
{0, 0},
};

/*---------------------------------------------*
 *      GClass authz levels
 *---------------------------------------------*/
PRIVATE sdata_desc_t authz_table[] = {
/*-AUTHZ-- type---------name----------------flag----alias---items---description--*/
SDATA_END()
};

/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    hgobj timer;
    hgobj gobj_output_side;
    BOOL link_open;
    const char *node_name;
    char lists_directory[PATH_MAX];
    json_int_t chunk_size;
    json_int_t window;
    json_int_t retry_period;
    json_int_t copy_alert_after;
    json_int_t answer_timeout;
    uint64_t played_ms;             // monotonic
    uint64_t closed_ms;             // the link closed then, or it did not open since the play

    /*
     *  Directory of its copies -> {
     *      name, kind, origin, after,
     *      alert_id                            its name, and its directory if it is misconfigured
     *      at (minutes, -1), exclude,          of a plain directory
     *      misconfigured                       it does not go, `cause` says why
     *      newest_copy_id, newest_after        "" none
     *      relist                              its list is not good any more
     *      lists                               made one behind another
     *      not_sent                            links and others in its last list
     *      stored_copy_id, stored_t
     *      since_t                             the first copy that waits, 0 none
     *      failures, retry (msectimer), cause
     *      alert                               it was said
     *  }
     */
    json_t *jn_sources;
    json_t *jn_not_taken;           // directories of copies with a bad name, said already
    char last_base[PATH_MAX];       // the source that had the last turn

    /*
     *  The copy in hand
     */
    send_phase_t phase;
    json_t *jn_source;              // one of jn_sources
    char base[PATH_MAX];
    char copy[NAME_MAX + 32];       // <name>/<copy_id>
    char copy_id[32];
    json_int_t try_number;          // its answers have it
    uint64_t answer_timer;          // msectimer: the keeper has to say something before
    time_t sending_since_t;
    tr2_listing_t *listing;
    tr2_outgoing_t *out;
    char *bf;                       // gbmem, chunk_size
    json_int_t files;               // of its manifest
    json_int_t bytes;
    json_int_t files_there;         // what the keeper says
    json_int_t bytes_there;
    json_int_t sent;                // since the begin
    json_int_t acked;
    json_int_t frames_sent;
    json_int_t frames_acked;
    BOOL step_posted;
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

    priv->timer = gobj_create_pure_child(gobj_name(gobj), C_TIMER, 0, gobj);
    priv->jn_sources = json_object();
    priv->jn_not_taken = json_object();

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(chunk_size,            gobj_read_integer_attr)
    SET_PRIV(window,                gobj_read_integer_attr)
    SET_PRIV(retry_period,          gobj_read_integer_attr)
    SET_PRIV(copy_alert_after,      gobj_read_integer_attr)
    SET_PRIV(answer_timeout,        gobj_read_integer_attr)

    priv->node_name = gobj_read_str_attr(gobj, "node_name");
    if(empty_string(priv->node_name)) {
        priv->node_name = get_hostname();
    }
    if(priv->chunk_size <= 0) {
        priv->chunk_size = 262144;
    }
    if(priv->window <= 0) {
        priv->window = DEFAULT_WINDOW;
    }

    json_t *jn_directories = gobj_read_json_attr(gobj, "copy_directories");
    size_t idx; json_t *jn_directory;
    json_array_foreach(jn_directories, idx, jn_directory) {
        add_copy_directory(gobj, jn_directory);     // Error already logged
    }
    jn_directories = gobj_read_json_attr(gobj, "directories");
    if(json_array_size(jn_directories) > 0 && find_lists_directory(gobj) == 0) {    // Error already logged
        json_array_foreach(jn_directories, idx, jn_directory) {
            add_directory(gobj, jn_directory);  // Error already logged
        }
    }
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(retry_period,        gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(answer_timeout,    gobj_read_integer_attr)
        if(gobj_is_playing(gobj) && priv->phase == SEND_FILES) {
            wait_answer(gobj);
            set_next_look(gobj);
        }
    ELIF_EQ_SET_PRIV(copy_alert_after,  gobj_read_integer_attr)
        if(gobj_is_playing(gobj)) {
            set_next_look(gobj);
        }
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    close_shipping(gobj);
    JSON_DECREF(priv->jn_sources)
    JSON_DECREF(priv->jn_not_taken)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *output_service = gobj_read_str_attr(gobj, "output_service");
    priv->gobj_output_side = gobj_find_service(output_service, FALSE);
    if(!priv->gobj_output_side) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The output service is not there: NO copy is sent",
            "output_service", "%s", output_service,
            NULL
        );
        return -1;
    }
    gobj_subscribe_event(priv->gobj_output_side, 0, 0, gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    close_shipping(gobj);
    turn_watchers(gobj, FALSE);
    if(priv->gobj_output_side) {
        gobj_unsubscribe_event(priv->gobj_output_side, 0, 0, gobj);
        priv->gobj_output_side = 0;
    }
    priv->link_open = FALSE;        // its EV_ON_CLOSE does not come here any more
    gobj_change_state(gobj, ST_DISCONNECTED);
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->gobj_output_side) {
        return -1;  // Error already logged, in mt_start
    }
    priv->played_ms = time_in_milliseconds_monotonic();
    priv->closed_ms = priv->played_ms;
    turn_watchers(gobj, TRUE);
    look_and_send(gobj);
    gobj_start_tree(priv->gobj_output_side);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    close_shipping(gobj);
    turn_watchers(gobj, FALSE);     // they are freed by the loop: while it turns
    if(priv->gobj_output_side) {
        gobj_stop_tree(priv->gobj_output_side);
    }
    if(priv->link_open) {
        gobj_change_state(gobj, ST_IDLE);   // its EV_ON_CLOSE comes later
    }
    return 0;
}




                    /***************************
                     *      Commands
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw);
    json_t *jn_resp = gobj_build_cmds_doc(gobj, kw);
    return msg_iev_build_response(
        gobj,
        0,
        jn_resp,
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    KW_INCREF(kw)
    json_t *jn_resp = gobj_build_authzs_doc(gobj, cmd, kw);
    return msg_iev_build_response(
        gobj,
        0,
        0,
        0,
        jn_resp,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_sources(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_rows = json_array();
    int waiting = 0;
    const char *base; json_t *jn_source;
    json_object_foreach(priv->jn_sources, base, jn_source) {
        json_t *jn_row = source_row(gobj, base, jn_source);
        if(json_integer_value(json_object_get(jn_row, "since_t")) > 0) {
            waiting++;
        }
        json_array_append_new(jn_rows, jn_row);
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d sources, %d with a copy that is not in the keeper%s",
            gobj_yuno_role_plus_name(),
            (int)json_object_size(priv->jn_sources),
            waiting,
            priv->link_open? "": ". The link with the keeper is closed"
        ),
        0,
        jn_rows,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_rescan(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_is_playing(gobj)) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: not playing, it looks for nothing", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    const char *base; json_t *jn_source;
    json_object_foreach(priv->jn_sources, base, jn_source) {
        json_object_set_new(jn_source, "failures", json_integer(0));
        json_object_set_new(jn_source, "retry", json_integer(0));
    }
    look_and_send(gobj);

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d sources, %d with a copy that is not in the keeper",
            gobj_yuno_role_plus_name(),
            (int)gobj_read_integer_attr(gobj, "sources"),
            (int)gobj_read_integer_attr(gobj, "sources_waiting")
        ),
        0,
        0,
        kw  // owned
    );
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  A name that is one directory, and not a hidden one
 ***************************************************************************/
PRIVATE BOOL is_plain_name(const char *name)
{
    return (name && name[0] && name[0] != '.' && !strchr(name, '/') && strlen(name) <= NAME_MAX)? TRUE: FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE const char *text_of(json_t *jn_source, const char *field)
{
    const char *text = json_string_value(json_object_get(jn_source, field));
    return text? text: "";
}

PRIVATE json_int_t number_of(json_t *jn_source, const char *field)
{
    return json_integer_value(json_object_get(jn_source, field));
}

PRIVATE BOOL is_directory_source(json_t *jn_source)
{
    return strcmp(text_of(jn_source, "kind"), "directory") == 0? TRUE: FALSE;
}

PRIVATE BOOL is_misconfigured(json_t *jn_source)
{
    return json_is_true(json_object_get(jn_source, "misconfigured"))? TRUE: FALSE;
}

/***************************************************************************
 *  An entry of `copy_directories`: a path, or {path, prefix}
 ***************************************************************************/
PRIVATE const char *path_of_copies(json_t *jn_directory)
{
    return json_is_string(jn_directory)? json_string_value(jn_directory): text_of(jn_directory, "path");
}

PRIVATE const char *prefix_of_copies(json_t *jn_directory)
{
    return text_of(jn_directory, "prefix");     // "" of a path
}

PRIVATE const char *bad_copy_directory(json_t *jn_directory)    // its cause, NULL if it is good
{
    if(path_of_copies(jn_directory)[0] != '/') {
        return "its path is not absolute";
    }
    if(strlen(path_of_copies(jn_directory)) > NAME_MAX) {   // it is the name of its watcher, a gobj
        return "its path is longer than 255 bytes";
    }
    json_t *jn_prefix = json_object_get(jn_directory, "prefix");
    if(jn_prefix && !is_plain_name(json_string_value(jn_prefix))) {
        return "its prefix is not one plain name";
    }
    return NULL;
}

/***************************************************************************
 *  A child for the marks of a directory of copies, that is there
 ***************************************************************************/
PRIVATE hgobj watch_copy_directory(hgobj gobj, const char *copy_directory)
{
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), copy_directory, READY_DIRECTORY, NULL) ||
            (!is_directory(path) && mkrdir(path, 02770) < 0)) {
        return NULL;    // Error already logged
    }
    return gobj_create_pure_child(copy_directory, C_FS,
        json_pack("{s:s, s:b}", "path", path, "recursive", 0), gobj);
}

/***************************************************************************
 *  A directory of copies of the configuration
 ***************************************************************************/
PRIVATE void add_copy_directory(hgobj gobj, json_t *jn_directory)
{
    const char *copy_directory = path_of_copies(jn_directory);
    const char *cause = bad_copy_directory(jn_directory);
    if(cause) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "A directory of copies of the configuration is not good: its copies are NOT sent",
            "copy_directory", "%s", copy_directory,
            "cause",        "%s", cause,
            NULL
        );
        return;
    }
    if(!is_directory(copy_directory)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "A directory of copies is not there: its copies are NOT sent until it is",
            "copy_directory", "%s", copy_directory,
            NULL
        );
        return;
    }
    if(!gobj_child_by_name(gobj, copy_directory)) {
        watch_copy_directory(gobj, copy_directory);     // Error already logged
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void turn_watchers(hgobj gobj, BOOL on)
{
    for(hgobj child = gobj_first_child(gobj); child; child = gobj_next_child(child)) {
        if(gobj_gclass_name(child) != C_FS || gobj_is_running(child) == on) {
            continue;
        }
        if(on) {
            gobj_start(child);
        } else {
            gobj_stop(child);
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int find_lists_directory(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *lists_directory = gobj_read_str_attr(gobj, "lists_directory");
    if(!empty_string(lists_directory)) {
        if(!build_path(priv->lists_directory, sizeof(priv->lists_directory), lists_directory, NULL)) {
            return -1;  // Error already logged
        }
    } else {
        yuneta_realm_dir(priv->lists_directory, sizeof(priv->lists_directory), "copy_lists", TRUE);
    }
    if(priv->lists_directory[0] != '/') {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "directories needs a lists_directory, an absolute path: they are NOT sent",
            "lists_directory", "%s", priv->lists_directory,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  "HH:MM" in minutes from midnight, -1 when it is not one
 ***************************************************************************/
PRIVATE int parse_at(const char *at)
{
    int hours = 0;
    int minutes = 0;
    if(strlen(at) != 5 || strspn(at, "0123456789") != 2 || at[2] != ':' ||
            strspn(at + 3, "0123456789") != 2 ||
            sscanf(at, "%d:%d", &hours, &minutes) != 2 || hours > 23 || minutes > 59) {
        return -1;
    }
    return hours*60 + minutes;
}

/***************************************************************************
 *  The time of `at` `days` after the day of `now`, in local time
 ***************************************************************************/
PRIVATE time_t time_of_at(time_t now, json_int_t at, int days)
{
    struct tm tm;
    localtime_r(&now, &tm);
    tm.tm_mday += days;
    tm.tm_hour = (int)at/60;
    tm.tm_min = (int)at%60;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;
    return mktime(&tm);
}

/***************************************************************************
 *  A new source. Two with the same name: the keeper has one directory for a
 *  name, so the second one does not go
 ***************************************************************************/
PRIVATE json_t *add_source(
    hgobj gobj,
    const char *base,
    const char *name,
    const char *kind,
    const char *directory   // of the node: its copies, or the plain one
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *cause = "";
    char alert_id[NAME_MAX + PATH_MAX + 8];
    snprintf(alert_id, sizeof(alert_id), "%s", name);
    const char *other_base; json_t *jn_other;
    json_object_foreach(priv->jn_sources, other_base, jn_other) {
        if(strcmp(text_of(jn_other, "name"), name) == 0) {
            cause = "another source has that name: the keeper has one directory for each name";
            snprintf(alert_id, sizeof(alert_id), "%s (%s)", name, directory);
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Two sources of copies with the same name: the second one is NOT sent. A prefix in copy_directories makes them different",
                "name",         "%s", name,
                "first",        "%s", is_directory_source(jn_other)? text_of(jn_other, "origin"): other_base,
                "second",       "%s", directory,
                NULL
            );
            break;
        }
    }
    const char *after = "";
    size_t idx; json_t *jn_store;
    json_array_foreach(gobj_read_json_attr(gobj, "stores"), idx, jn_store) {
        if(strcmp(text_of(jn_store, "name"), name) == 0) {
            after = text_of(jn_store, "after");
        }
    }
    json_t *jn_source = json_pack(
        "{s:s, s:s, s:s, s:s, s:s, s:i, s:b, s:s, s:s, s:b, s:i, s:i, s:s, s:i, s:i, s:i, s:i, s:s, s:b}",
        "name", name,
        "alert_id", alert_id,
        "kind", kind,
        "origin", "",
        "after", after,
        "at", -1,
        "misconfigured", cause[0]? 1: 0,
        "newest_copy_id", "",
        "newest_after", "",
        "relist", 0,
        "lists", 0,
        "not_sent", 0,
        "stored_copy_id", "",
        "stored_t", 0,
        "since_t", 0,
        "failures", 0,
        "retry", 0,
        "cause", cause,
        "alert", 0
    );
    json_object_set_new(priv->jn_sources, base, jn_source);
    return jn_source;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_name_of_directory(hgobj gobj, const char *name)
{
    size_t idx; json_t *jn_directory;
    json_array_foreach(gobj_read_json_attr(gobj, "directories"), idx, jn_directory) {
        if(name[0] && strcmp(text_of(jn_directory, "name"), name) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  A plain directory of the configuration
 ***************************************************************************/
PRIVATE void add_directory(hgobj gobj, json_t *jn_directory)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *name = text_of(jn_directory, "name");
    const char *path = text_of(jn_directory, "path");
    const char *after = text_of(jn_directory, "after");
    int at = parse_at(text_of(jn_directory, "at"));
    json_t *jn_exclude = json_object_get(jn_directory, "exclude");
    char base[PATH_MAX];
    const char *cause = NULL;
    if(!is_plain_name(name)) {
        cause = "its name is not one plain name";
    } else if(path[0] != '/') {
        cause = "its path is not absolute";
    } else if((after[0]? TRUE: FALSE) == (at >= 0? TRUE: FALSE)) {
        cause = "it needs one of the two: \"after\", a store, or \"at\", \"HH:MM\"";
    } else if(jn_exclude && !json_is_array(jn_exclude)) {
        cause = "\"exclude\" is not a list of patterns";
    } else if(is_name_of_directory(gobj, after)) {
        cause = "\"after\" is one of the directories: it must be a store";
    } else if(!build_path(base, sizeof(base), priv->lists_directory, name, NULL)) {
        cause = "its path is too long";
    } else if(json_object_get(priv->jn_sources, base)) {
        size_t len = strlen(base);      // another one of that name: it has its row, and its alert
        if(snprintf(base + len, sizeof(base) - len, " (%s)", path) >= (int)(sizeof(base) - len)) {
            cause = "another one has that name, and its path is too long";
        }
    }
    if(cause) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "A directory of the configuration is not good: it is NOT sent",
            "name",         "%s", name,
            "path",         "%s", path,
            "cause",        "%s", cause,
            NULL
        );
        return;
    }
    json_t *jn_source = add_source(gobj, base, name, "directory", path);
    json_object_set_new(jn_source, "origin", json_string(path));
    json_object_set_new(jn_source, "after", json_string(after));
    json_object_set_new(jn_source, "at", json_integer(at));
    json_object_set(jn_source, "exclude", jn_exclude? jn_exclude: json_null());
}

/***************************************************************************
 *  Does the keeper have the newest copy, or a later one? The newest one of this
 *  node can be deleted here, and the keeper takes no copy that is older than the
 *  ones that it has
 ***************************************************************************/
PRIVATE BOOL is_stored(json_t *jn_source)
{
    const char *newest = text_of(jn_source, "newest_copy_id");
    const char *stored = text_of(jn_source, "stored_copy_id");
    if(!newest[0] || !stored[0]) {
        return FALSE;
    }
    return (strcmp(newest, stored) == 0 || (atoll(newest) < atoll(stored) &&
        atoll(stored) <= (long long)time_in_seconds() + TR2_CLOCKS_APART_S))? TRUE: FALSE;
}

/***************************************************************************
 *  The newest copy of a source, in the disk. A source that is up to date and
 *  has a new one begins to wait: the time counts from the first one that waits
 ***************************************************************************/
PRIVATE void look_at_source(hgobj gobj, const char *base, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_newest = tr2_newest_copy(base);
    const char *copy_id = jn_newest? text_of(jn_newest, "copy_id"): "";
    if(strcmp(copy_id, text_of(jn_source, "newest_copy_id")) != 0) {
        json_object_set_new(jn_source, "newest_copy_id", json_string(copy_id));
        json_object_set_new(jn_source, "newest_after", json_string(jn_newest? text_of(jn_newest, "after"): ""));
        if(!is_directory_source(jn_source)) {   // each try of a directory can make a list
            json_object_set_new(jn_source, "failures", json_integer(0));
            json_object_set_new(jn_source, "retry", json_integer(0));
        }
    }
    if(!is_directory_source(jn_source)) {
        char path[PATH_MAX];
        json_t *jn_store = NULL;
        if(!jn_newest && build_path(path, sizeof(path), base, SOURCE_FILE, NULL) && access(path, F_OK) == 0) {
            jn_store = load_json_from_file(gobj, base, SOURCE_FILE, 0);
        }
        json_object_set_new(jn_source, "origin", json_string(text_of(jn_newest? jn_newest: jn_store, "directory")));
        JSON_DECREF(jn_store)
    }

    BOOL list = needs_list(gobj, jn_source) || (copy_id[0] == 0 && is_directory_source(jn_source));
    json_int_t now = (json_int_t)time_in_seconds();
    json_int_t since_t = number_of(jn_source, "since_t");
    if(!list && (copy_id[0] == 0 || is_stored(jn_source))) {
        json_object_set_new(jn_source, "since_t", json_integer(0));
        if(!is_misconfigured(jn_source) && jn_source != priv->jn_source) {
            json_object_set_new(jn_source, "cause", json_string(""));       // of a copy that is not here now
            json_object_set_new(jn_source, "failures", json_integer(0));
            json_object_set_new(jn_source, "retry", json_integer(0));
        }
        say_not_shipped(gobj, jn_source, FALSE);
    } else if(since_t == 0 || since_t > now) {  // a clock that was set back
        json_object_set_new(jn_source, "since_t", json_integer(list? now: MIN((json_int_t)atoll(copy_id), now)));
    }
    JSON_DECREF(jn_newest)
}

/***************************************************************************
 *  A directory of copies whose name cannot go to the keeper. Said once
 ***************************************************************************/
PRIVATE void say_not_taken(hgobj gobj, const char *copy_directory, const char *entry, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char name[NAME_MAX + 1];
    size_t len = 0;
    for(; entry[len] && len < sizeof(name) - 1; len++) {
        name[len] = (entry[len] < 0x20 || entry[len] > 0x7e)? '?': entry[len];  // for the log and the json
    }
    name[len] = 0;
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), copy_directory, name, NULL) || json_object_get(priv->jn_not_taken, path)) {
        return;     // Error already logged
    }
    json_object_set_new(priv->jn_not_taken, path, json_true());
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The name of a store is not good for the keeper: its copies are NOT sent",
        "directory",    "%s", path,
        "cause",        "%s", cause,
        NULL
    );
}

/***************************************************************************
 *  Has this directory the copies of a store? A directory of copies can hold
 *  others: the ones of another yuno, lost+found
 ***************************************************************************/
PRIVATE BOOL has_copies_of_a_store(const char *base)
{
    char path[PATH_MAX];
    if(!is_directory(base) || !build_path(path, sizeof(path), base, SOURCE_FILE, NULL)) {
        return FALSE;   // Error already logged
    }
    if(access(path, F_OK) == 0) {
        return TRUE;
    }
    json_t *jn_newest = tr2_newest_copy(base);      // somebody removed its store.json
    BOOL has = jn_newest? TRUE: FALSE;
    JSON_DECREF(jn_newest)
    return has;
}

/***************************************************************************
 *  The stores of a directory of copies: a new one can be there
 ***************************************************************************/
PRIVATE void look_at_copy_directory(hgobj gobj, json_t *jn_directory)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char base[PATH_MAX];
    char name[2*NAME_MAX + 2];
    const char *copy_directory = path_of_copies(jn_directory);
    const char *prefix = prefix_of_copies(jn_directory);
    DIR *dir = bad_copy_directory(jn_directory)? NULL: opendir(copy_directory);
    if(!dir) {
        return;     // Error already logged, at the start
    }
    if(!gobj_child_by_name(gobj, copy_directory)) {     // it was not there at the start
        hgobj watcher = watch_copy_directory(gobj, copy_directory);
        if(watcher) {
            gobj_start(watcher);    // Error already logged
        }
    }
    struct dirent *entry;
    while((entry = readdir(dir)) != NULL) {
        if(!is_plain_name(entry->d_name) ||
                !build_path(base, sizeof(base), copy_directory, entry->d_name, NULL) ||
                !has_copies_of_a_store(base)) {
            continue;
        }
        json_t *jn_name = json_string(entry->d_name);
        snprintf(name, sizeof(name), "%s%s%s", prefix, prefix[0]? ".": "", entry->d_name);
        if(!jn_name) {
            say_not_taken(gobj, copy_directory, entry->d_name, "it is not UTF-8");
        } else if(strlen(name) > NAME_MAX) {
            say_not_taken(gobj, copy_directory, entry->d_name, "it is too long with its prefix");
        } else if(!json_object_get(priv->jn_sources, base)) {
            add_source(gobj, base, name, "store", base);    // Error already logged
        }
        JSON_DECREF(jn_name)
    }
    closedir(dir);
}

/***************************************************************************
 *  What there is to send, in the disk
 ***************************************************************************/
PRIVATE void look_at_sources(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int waiting = 0;
    const char *source_base; json_t *jn_source; void *tmp;
    json_object_foreach_safe(priv->jn_sources, tmp, source_base, jn_source) {
        if(!is_directory_source(jn_source) && !is_directory(source_base) && jn_source != priv->jn_source) {
            say_not_shipped(gobj, jn_source, FALSE);
            json_object_del(priv->jn_sources, source_base);     // somebody removed its copies
        }
    }
    json_object_foreach(priv->jn_sources, source_base, jn_source) {
        if(is_misconfigured(jn_source) && !source_of_name(gobj, text_of(jn_source, "name"))) {
            say_not_shipped(gobj, jn_source, FALSE);    // the other one of its name is not there now
            json_object_set_new(jn_source, "misconfigured", json_false());
            json_object_set_new(jn_source, "cause", json_string(""));
            json_object_set_new(jn_source, "alert_id", json_string(text_of(jn_source, "name")));
        }
    }
    size_t idx; json_t *jn_directory;
    json_array_foreach(gobj_read_json_attr(gobj, "copy_directories"), idx, jn_directory) {
        look_at_copy_directory(gobj, jn_directory);
    }
    for(int plain = 0; plain <= 1; plain++) {   // a plain directory looks at its store
        json_object_foreach(priv->jn_sources, source_base, jn_source) {
            if(is_directory_source(jn_source) == plain) {
                look_at_source(gobj, source_base, jn_source);
                waiting += number_of(jn_source, "since_t") > 0? 1: 0;
            }
        }
    }
    gobj_write_integer_attr(gobj, "sources", (json_int_t)json_object_size(priv->jn_sources));
    gobj_write_integer_attr(gobj, "sources_waiting", waiting);
}

/***************************************************************************
 *  The source that has the name in the keeper, NULL if it is not there
 ***************************************************************************/
PRIVATE json_t *source_of_name(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *base; json_t *jn_source;
    json_object_foreach(priv->jn_sources, base, jn_source) {
        if(strcmp(text_of(jn_source, "name"), name) == 0 && !is_misconfigured(jn_source)) {
            return jn_source;
        }
    }
    return NULL;
}

/***************************************************************************
 *  A list that does not go: a file of it changed, or its time has not come (a
 *  clock was wrong) and the keeper does not take it
 ***************************************************************************/
PRIVATE BOOL is_bad_list(json_t *jn_source)
{
    return (is_directory_source(jn_source) && (json_is_true(json_object_get(jn_source, "relist")) ||
        atoll(text_of(jn_source, "newest_copy_id")) > (long long)time_in_seconds() + TR2_CLOCKS_APART_S))? TRUE: FALSE;
}

/***************************************************************************
 *  Does a plain directory need a new list? After a store: when the keeper has
 *  a copy of it that the list is not of. With a time: when the last one
 *  passed after the list. And when the one that it has does not go
 ***************************************************************************/
PRIVATE BOOL needs_list(hgobj gobj, json_t *jn_source)
{
    if(!is_directory_source(jn_source)) {
        return FALSE;
    }
    const char *newest = text_of(jn_source, "newest_copy_id");
    const char *after = text_of(jn_source, "after");
    BOOL relist = is_bad_list(jn_source);
    if(after[0]) {
        const char *stored = text_of(source_of_name(gobj, after), "stored_copy_id");
        return (stored[0] && (relist || !newest[0] ||
            strcmp(stored, text_of(jn_source, "newest_after")) != 0))? TRUE: FALSE;
    }
    time_t now = time_in_seconds();
    json_int_t at = number_of(jn_source, "at");
    time_t last = time_of_at(now, at, 0);
    if(last > now) {
        last = time_of_at(now, at, -1);
    }
    return (relist || !newest[0] || atoll(newest) < (long long)last)? TRUE: FALSE;
}

/***************************************************************************
 *  Is there something of this source to send now?
 ***************************************************************************/
PRIVATE BOOL is_due(hgobj gobj, json_t *jn_source)
{
    const char *newest = text_of(jn_source, "newest_copy_id");
    uint64_t retry = (uint64_t)number_of(jn_source, "retry");
    if(is_misconfigured(jn_source) || (retry && !test_msectimer(retry))) {
        return FALSE;
    }
    if(needs_list(gobj, jn_source)) {
        return TRUE;
    }
    return (newest[0] && !is_bad_list(jn_source) && !is_stored(jn_source))? TRUE: FALSE;
}

/***************************************************************************
 *  The alert copy_not_shipped of a source, on its changes only
 ***************************************************************************/
PRIVATE void say_not_shipped(hgobj gobj, json_t *jn_source, BOOL on)
{
    BOOL said = json_is_true(json_object_get(jn_source, "alert"));
    if(on == said || !gobj_has_event(gobj_yuno(), EV_YUNO_ALERT, 0)) {
        return;     // said already, or a yuno that is no C_YUNO
    }
    json_object_set_new(jn_source, "alert", json_boolean(on));
    gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:o}",
        "alert", on,
        "why", "copy_not_shipped",
        "id", text_of(jn_source, "alert_id"),
        "detail", json_sprintf("the newest copy of '%s' is not in the keeper: %s",
            text_of(jn_source, "name"), cause_of(gobj, jn_source))
    ), gobj);
}

/***************************************************************************
 *  Why the newest copy of a source is not in the keeper
 ***************************************************************************/
PRIVATE const char *cause_of(hgobj gobj, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *cause = text_of(jn_source, "cause");
    if(cause[0] || number_of(jn_source, "since_t") == 0) {
        return cause;
    }
    if(!priv->link_open) {
        return "the link with the keeper is closed";
    }
    if((text_of(jn_source, "newest_copy_id")[0] == 0 || is_bad_list(jn_source)) && !needs_list(gobj, jn_source)) {
        return "it goes after a store, and the keeper has no copy of that store";
    }
    return jn_source == priv->jn_source? "it is on its way": "it waits for its turn";
}

/***************************************************************************
 *  Seconds that the alert of a source has to wait yet. After a start nobody
 *  knows if the keeper has its copy, until its turn comes with the link open
 ***************************************************************************/
PRIVATE json_int_t seconds_to_alert(hgobj gobj, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t left = number_of(jn_source, "since_t") + priv->copy_alert_after - (json_int_t)time_in_seconds();
    if(text_of(jn_source, "cause")[0] || text_of(jn_source, "stored_copy_id")[0]) {
        return left;
    }
    json_int_t wait = priv->link_open? priv->copy_alert_after: MIN(priv->copy_alert_after, START_S);
    uint64_t from_ms = priv->link_open? priv->played_ms: priv->closed_ms;
    return MAX(left, wait - (json_int_t)(time_in_milliseconds_monotonic() - from_ms)/1000);
}

/***************************************************************************
 *  The time of the next thing to do with no event that says it: a source that
 *  failed, an alert, the time of a directory, a keeper that does not answer
 ***************************************************************************/
PRIVATE void set_next_look(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t ms = LOOK_MS;
    json_int_t now_ms = (json_int_t)time_in_milliseconds_monotonic();
    time_t now = time_in_seconds();
    const char *base; json_t *jn_source;
    json_object_foreach(priv->jn_sources, base, jn_source) {
        json_int_t retry = number_of(jn_source, "retry");
        if(retry > now_ms) {
            ms = MIN(ms, retry - now_ms);
        }
        if(priv->copy_alert_after <= 0) {
            say_not_shipped(gobj, jn_source, FALSE);
        } else if(number_of(jn_source, "since_t") > 0 && !json_is_true(json_object_get(jn_source, "alert"))) {
            json_int_t left = seconds_to_alert(gobj, jn_source);
            if(left > 0) {
                ms = MIN(ms, left*1000);
            } else {
                say_not_shipped(gobj, jn_source, TRUE);
            }
        }
        json_int_t at = number_of(jn_source, "at");
        if(at >= 0) {
            time_t next = time_of_at(now, at, 0);
            if(next <= now) {
                next = time_of_at(now, at, 1);
            }
            ms = MIN(ms, ((json_int_t)(next - now) + 1)*1000);
        }
    }
    if(priv->phase == SEND_FILES && priv->answer_timer) {
        ms = MIN(ms, (json_int_t)priv->answer_timer - now_ms);
    }
    set_timeout(priv->timer, MAX(ms, 100));
}

/***************************************************************************
 *  A frame: compact json, and with data a NUL and the bytes after it
 ***************************************************************************/
PRIVATE int send_frame(hgobj gobj, json_t *jn_header, const char *data, size_t len)   // jn_header owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char *header = json2uglystr(jn_header);
    if(!header) {
        JSON_DECREF(jn_header)
        return -1;  // Error already logged
    }
    if(gobj_trace_level(gobj) & TRACE_FRAMES) {
        gobj_trace_json(gobj, jn_header, "frame to the archive_keeper (+%lu bytes)", (unsigned long)len);
    }
    JSON_DECREF(jn_header)
    size_t header_len = strlen(header);
    size_t size = header_len + (data? 1 + len: 0);
    gbuffer_t *gbuf = gbuffer_create(size, size);
    if(!gbuf) {
        GBMEM_FREE(header)
        return -1;  // Error already logged
    }
    gbuffer_append(gbuf, header, header_len);
    if(data) {
        gbuffer_append_char(gbuf, 0);
        gbuffer_append(gbuf, (void *)data, len);
    }
    GBMEM_FREE(header)
    return gobj_send_event(
        priv->gobj_output_side,
        EV_SEND_MESSAGE,
        json_pack("{s:I}", "gbuffer", (json_int_t)(size_t)gbuf),
        gobj
    );
}

/***************************************************************************
 *  The work goes in slices, one in each turn of the loop
 ***************************************************************************/
PRIVATE void post_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->step_posted) {
        priv->step_posted = gobj_post_event(gobj, EV_SEND_COPY_STEP, 0, gobj) < 0? FALSE: TRUE;  // Error already logged
    }
}

/***************************************************************************
 *  The disk has something for the list: called by the loop
 ***************************************************************************/
PRIVATE void wake_listing(void *user_data)
{
    post_step((hgobj)user_data);
}

/***************************************************************************
 *  The keeper said something, or it was asked now
 ***************************************************************************/
PRIVATE void wait_answer(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->answer_timer = priv->answer_timeout > 0? start_msectimer((uint64_t)priv->answer_timeout*1000): 0;
}

/***************************************************************************
 *  Nothing is in hand any more
 ***************************************************************************/
PRIVATE void close_shipping(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    tr2_close_listing(priv->listing);
    priv->listing = NULL;
    tr2_close_outgoing(priv->out);
    priv->out = NULL;
    GBMEM_FREE(priv->bf)
    priv->phase = SEND_NOTHING;
    priv->jn_source = NULL;
}

/***************************************************************************
 *  The copy in hand did not go: the source waits, and the others go on
 ***************************************************************************/
PRIVATE void shipping_failed(hgobj gobj, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_source = priv->jn_source;
    if(strcmp(cause, text_of(jn_source, "cause")) != 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "A copy cannot go to the keeper: it is tried again later",
            "copy",         "%s", priv->copy,
            "cause",        "%s", cause,
            NULL
        );
        json_object_set_new(jn_source, "cause", json_string(cause));
    } else if(gobj_trace_level(gobj) & TRACE_COPIES) {
        gobj_trace_msg(gobj, "copy %s failed again: %s", priv->copy, cause);
    }
    json_int_t failures = number_of(jn_source, "failures");
    json_int_t seconds = MAX(priv->retry_period, 1);
    for(json_int_t i = 0; i < failures && seconds < MAX_RETRY_S; i++) {
        seconds *= 2;
    }
    json_object_set_new(jn_source, "failures", json_integer(failures + 1));
    json_object_set_new(jn_source, "retry",
        json_integer((json_int_t)start_msectimer((uint64_t)MIN(seconds, MAX_RETRY_S)*1000)));
    gobj_write_integer_attr(gobj, "copies_failed", gobj_read_integer_attr(gobj, "copies_failed") + 1);
    end_shipping(gobj);
}

/***************************************************************************
 *  The restore of a store whose records name another one needs a copy of that
 *  one that is later. With two of the same day in the other order, it needs
 *  the copies of before
 ***************************************************************************/
PRIVATE void look_at_order(hgobj gobj, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *base; json_t *jn_later;
    json_object_foreach(priv->jn_sources, base, jn_later) {
        const char *after = text_of(jn_later, "after");
        json_t *jn_first = (after[0] && !is_directory_source(jn_later))? source_of_name(gobj, after): NULL;
        if(!jn_first || (jn_later != jn_source && jn_first != jn_source)) {
            continue;
        }
        long long later = atoll(text_of(jn_later, "stored_copy_id"));
        long long first = atoll(text_of(jn_first, "stored_copy_id"));
        if(later > 0 && later <= first && first - later < SAME_ROUND_S) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_APP,
                "msg",          "%s", "The copy of a store is not later than the one of the store that names it: a restore needs the copy before of the last one",
                "store",        "%s", text_of(jn_later, "name"),
                "copy_id",      "%lld", later,
                "after",        "%s", after,
                "after_copy_id","%lld", first,
                NULL
            );
        }
    }
}

/***************************************************************************
 *  The keeper has the copy in hand
 ***************************************************************************/
PRIVATE void copy_stored(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_source = priv->jn_source;
    json_object_set_new(jn_source, "stored_copy_id", json_string(priv->copy_id));
    json_object_set_new(jn_source, "stored_t", json_integer((json_int_t)time_in_seconds()));
    json_object_set_new(jn_source, "since_t", json_integer(0));
    json_object_set_new(jn_source, "failures", json_integer(0));
    json_object_set_new(jn_source, "retry", json_integer(0));
    json_object_set_new(jn_source, "lists", json_integer(0));
    json_object_set_new(jn_source, "cause", json_string(""));
    say_not_shipped(gobj, jn_source, FALSE);
    gobj_write_integer_attr(gobj, "copies_stored", gobj_read_integer_attr(gobj, "copies_stored") + 1);
    if(priv->sent > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Copy sent to the keeper",
            "copy",         "%s", priv->copy,
            "files",        "%ld", (long)priv->files,
            "bytes",        "%ld", (long)priv->bytes,
            "bytes_sent",   "%ld", (long)priv->sent,
            "seconds",      "%ld", (long)(time_in_seconds() - priv->sending_since_t),
            NULL
        );
    } else if(gobj_trace_level(gobj) & TRACE_COPIES) {
        gobj_trace_msg(gobj, "copy %s was in the keeper", priv->copy);
    }
    look_at_order(gobj, jn_source);
    end_shipping(gobj);
}

/***************************************************************************
 *  The copy in hand is over, well or not: what is next
 ***************************************************************************/
PRIVATE void end_shipping(hgobj gobj)
{
    close_shipping(gobj);
    gobj_change_state(gobj, ST_IDLE);
    look_and_send(gobj);
}

/***************************************************************************
 *  What is in hand from now on
 ***************************************************************************/
PRIVATE void take_source(hgobj gobj, const char *base, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->jn_source = jn_source;
    if(base != priv->base) {
        snprintf(priv->base, sizeof(priv->base), "%s", base);
    }
    snprintf(priv->last_base, sizeof(priv->last_base), "%s", base);
    snprintf(priv->copy, sizeof(priv->copy), "%s", text_of(jn_source, "name"));
    priv->copy_id[0] = 0;
    priv->try_number++;
    priv->sending_since_t = time_in_seconds();
    priv->files = 0;
    priv->bytes = 0;
    priv->files_there = 0;
    priv->bytes_there = 0;
    priv->sent = 0;
    priv->acked = 0;
    priv->frames_sent = 0;
    priv->frames_acked = 0;
    gobj_change_state(gobj, ST_SENDING_COPY);
}

/***************************************************************************
 *  A new list of a plain directory. Its copy goes after it
 ***************************************************************************/
PRIVATE int begin_listing(hgobj gobj, const char *base, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    take_source(gobj, base, jn_source);
    const char *after = text_of(jn_source, "after");
    tr2_listing_cfg_t cfg = {
        .directory = text_of(jn_source, "origin"),
        .base = base,
        .name = text_of(jn_source, "name"),
        .jn_exclude = json_object_get(jn_source, "exclude"),
        .after = after[0]? text_of(source_of_name(gobj, after), "stored_copy_id"): "",
        .yev_loop = yuno_event_loop(),
        .wake = wake_listing,
        .user_data = gobj
    };
    priv->listing = tr2_open_listing(gobj, &cfg);
    if(!priv->listing) {
        return -1;  // Error already logged
    }
    priv->phase = SEND_LISTING;
    post_step(gobj);
    return 0;
}

/***************************************************************************
 *  The newest copy of a source
 ***************************************************************************/
PRIVATE int begin_copy(hgobj gobj, const char *base, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char copy_path[PATH_MAX];
    take_source(gobj, base, jn_source);
    snprintf(priv->copy_id, sizeof(priv->copy_id), "%s", text_of(jn_source, "newest_copy_id"));
    snprintf(priv->copy, sizeof(priv->copy), "%s/%s", text_of(jn_source, "name"), priv->copy_id);
    if(!build_path(copy_path, sizeof(copy_path), base, priv->copy_id, NULL)) {
        return -1;  // Error already logged
    }
    priv->out = tr2_open_outgoing(gobj, copy_path, text_of(jn_source, "name"),
        is_directory_source(jn_source)? text_of(jn_source, "origin"): NULL);
    if(!priv->out) {
        return -1;  // Error already logged
    }
    priv->bf = GBMEM_MALLOC((size_t)priv->chunk_size);
    if(!priv->bf) {
        return -1;  // Error already logged
    }
    priv->phase = SEND_HASHING;
    if(gobj_trace_level(gobj) & TRACE_COPIES) {
        gobj_trace_msg(gobj, "copy %s begins", priv->copy);
    }
    post_step(gobj);
    return 0;
}

/***************************************************************************
 *  The next source with something to send, after the one of the last turn
 ***************************************************************************/
PRIVATE void send_next(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->link_open || priv->phase != SEND_NOTHING || !gobj_is_playing(gobj)) {
        return;
    }
    const char *first = NULL;       // of all
    const char *next = NULL;        // after the one of the last turn
    BOOL passed = FALSE;
    const char *base; json_t *jn_source;
    json_object_foreach(priv->jn_sources, base, jn_source) {
        if(is_due(gobj, jn_source)) {
            if(!first) {
                first = base;
            }
            if(passed && !next) {
                next = base;
            }
        }
        if(strcmp(base, priv->last_base) == 0) {
            passed = TRUE;
        }
    }
    if(!next) {
        next = first;
    }
    if(!next) {
        return;
    }
    jn_source = json_object_get(priv->jn_sources, next);
    int ret = needs_list(gobj, jn_source)?
        begin_listing(gobj, next, jn_source): begin_copy(gobj, next, jn_source);
    if(ret < 0) {
        shipping_failed(gobj, "it cannot be read in this node, see the log of this yuno");
    }
}

/***************************************************************************
 *  Every event that can change something ends here
 ***************************************************************************/
PRIVATE void look_and_send(hgobj gobj)
{
    if(!gobj_is_playing(gobj)) {
        return;     // an event that was on its way at the pause
    }
    look_at_sources(gobj);
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(priv->phase == SEND_FILES && priv->answer_timer && test_msectimer(priv->answer_timer)) {
        shipping_failed(gobj, "the keeper does not answer");    // it looks again
        return;
    }
    send_next(gobj);
    set_next_look(gobj);
}

/***************************************************************************
 *  The list of a plain directory
 ***************************************************************************/
PRIVATE void work_listing(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char why[TR2_SHIP_WHY_SIZE];
    tr2_ship_t ret = tr2_listing_step(priv->listing, SLICE_MS);
    if(ret == TR2_SHIP_BUSY) {
        post_step(gobj);
        return;
    }
    if(ret == TR2_SHIP_IDLE) {
        return;     // the disk works: wake_listing()
    }
    if(ret != TR2_SHIP_DONE) {
        snprintf(why, sizeof(why), "%s", tr2_listing_why(priv->listing));
        shipping_failed(gobj, why);
        return;
    }

    json_t *jn_source = priv->jn_source;
    json_t *jn_report = tr2_listing_report(priv->listing);
    json_int_t not_sent = number_of(jn_report, "links") + number_of(jn_report, "others");
    if(not_sent != number_of(jn_source, "not_sent")) {
        json_object_set_new(jn_source, "not_sent", json_integer(not_sent));
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "Things of a directory that do not go to the keeper: symbolic links, and what is not a file or has no good name",
            "name",         "%s", text_of(jn_source, "name"),
            "directory",    "%s", text_of(jn_source, "origin"),
            "links",        "%ld", (long)number_of(jn_report, "links"),
            "others",       "%ld", (long)number_of(jn_report, "others"),
            NULL
        );
    }
    JSON_DECREF(jn_report)
    json_object_set_new(jn_source, "relist", json_false());
    close_shipping(gobj);
    look_at_source(gobj, priv->base, jn_source);
    if(begin_copy(gobj, priv->base, jn_source) < 0) {
        shipping_failed(gobj, "its list cannot be read, see the log of this yuno");
    }
}

/***************************************************************************
 *  The copy cannot go on. One that copies_kept took out is no failure: the
 *  newest one goes. A plain directory whose files changed needs another list
 ***************************************************************************/
PRIVATE void outgoing_ended(hgobj gobj, tr2_ship_t ret)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_source = priv->jn_source;
    char why[TR2_SHIP_WHY_SIZE + 80];
    if(ret == TR2_SHIP_GONE) {
        if(gobj_trace_level(gobj) & TRACE_COPIES) {
            gobj_trace_msg(gobj, "copy %s was removed in this node", priv->copy);
        }
        end_shipping(gobj);
        return;
    }
    if(ret != TR2_SHIP_CHANGED) {
        snprintf(why, sizeof(why), "%s", tr2_outgoing_why(priv->out));
        shipping_failed(gobj, why);
        return;
    }
    json_object_set_new(jn_source, "relist", json_true());
    json_int_t lists = number_of(jn_source, "lists") + 1;
    if(lists >= MAX_LISTS) {
        json_object_set_new(jn_source, "lists", json_integer(0));
        snprintf(why, sizeof(why), "its files change while they are sent: %s", tr2_outgoing_why(priv->out));
        shipping_failed(gobj, why);
        return;
    }
    json_object_set_new(jn_source, "lists", json_integer(lists));
    close_shipping(gobj);
    if(begin_listing(gobj, priv->base, jn_source) < 0) {
        shipping_failed(gobj, "its list cannot be made, see the log of this yuno");
    }
}

/***************************************************************************
 *  The sha256 of the list of the copy, and then the offer
 ***************************************************************************/
PRIVATE void work_hashing(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    tr2_ship_t ret = tr2_outgoing_step(priv->out, SLICE_MS);
    if(ret == TR2_SHIP_BUSY) {
        post_step(gobj);
        return;
    }
    if(ret != TR2_SHIP_IDLE) {
        outgoing_ended(gobj, ret);
        return;
    }
    json_t *jn_begin = tr2_outgoing_begin(priv->out);
    json_t *jn_manifest = json_object_get(jn_begin, "manifest");
    priv->files = number_of(jn_manifest, "files");
    priv->bytes = number_of(jn_manifest, "bytes");
    json_object_set_new(jn_begin, "cmd", json_string("copy-begin"));
    json_object_set_new(jn_begin, "node", json_string(priv->node_name));
    json_object_set_new(jn_begin, "node_uuid", json_string(node_uuid()));
    json_object_set_new(jn_begin, "try", json_integer(priv->try_number));
    priv->phase = SEND_FILES;
    wait_answer(gobj);
    int sent = send_frame(gobj, jn_begin, NULL, 0);
    if(priv->phase != SEND_FILES) {
        return;     // the link closed in the send
    }
    if(sent < 0) {
        shipping_failed(gobj, "the link does not take a frame");
        return;
    }
    set_next_look(gobj);
}

/***************************************************************************
 *  What the keeper asked for, while the window has room
 ***************************************************************************/
PRIVATE void work_files(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint64_t slice = start_msectimer(SLICE_MS);
    json_int_t bytes_sent = 0;
    tr2_ship_t ret = TR2_SHIP_IDLE;
    BOOL link_failed = FALSE;
    while(priv->sent - priv->acked < priv->window && priv->frames_sent - priv->frames_acked < MAX_FRAMES) {
        tr2_chunk_t chunk;
        ret = tr2_outgoing_read(priv->out, priv->bf, (size_t)priv->chunk_size, SLICE_MS, &chunk);
        if(ret == TR2_SHIP_CHUNK) {
            json_t *jn_header = json_pack("{s:s, s:s, s:I, s:I, s:I}",
                "cmd", "copy-data",
                "copy", priv->copy,
                "try", priv->try_number,
                "line", chunk.line,
                "offset", chunk.offset
            );
            if(chunk.last) {
                json_object_set_new(jn_header, "sha256", json_string(chunk.sha256));
            }
            int sent = send_frame(gobj, jn_header, priv->bf, chunk.size);
            if(priv->phase != SEND_FILES) {
                return;     // the link closed in the send
            }
            if(sent < 0) {
                link_failed = TRUE;
                break;
            }
            priv->sent += (json_int_t)chunk.size;
            priv->frames_sent++;
            bytes_sent += (json_int_t)chunk.size;
            ret = TR2_SHIP_BUSY;
        } else if(ret != TR2_SHIP_BUSY) {
            break;
        }
        if(test_msectimer(slice)) {
            break;
        }
    }
    if(bytes_sent > 0) {
        gobj_write_integer_attr(gobj, "bytes_sent", gobj_read_integer_attr(gobj, "bytes_sent") + bytes_sent);
    }
    if(link_failed) {
        shipping_failed(gobj, "the link does not take a frame");
    } else if(ret == TR2_SHIP_BUSY) {
        post_step(gobj);    // with the window full it does nothing, and the next copy-ack goes on
    } else if(ret != TR2_SHIP_IDLE) {
        outgoing_ended(gobj, ret);
    }
}

/***************************************************************************
 *  An answer of the keeper about the copy in hand, the bytes of a peer
 ***************************************************************************/
PRIVATE void on_keeper_answer(hgobj gobj, json_t *jn_msg)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *cmd = text_of(jn_msg, "cmd");
    wait_answer(gobj);
    if(strcmp(cmd, "copy-want") == 0) {
        if(tr2_outgoing_want(priv->out, jn_msg) < 0) {
            shipping_failed(gobj, "the keeper asked for something that is not in the copy");
            return;
        }
        post_step(gobj);

    } else if(strcmp(cmd, "copy-ack") == 0) {
        json_int_t bytes = number_of(jn_msg, "bytes");
        json_int_t frames = number_of(jn_msg, "frames");
        if(bytes < priv->acked || bytes > priv->sent || frames < priv->frames_acked || frames > priv->frames_sent) {
            shipping_failed(gobj, "the keeper acknowledged more than what was sent");
            return;
        }
        priv->acked = bytes;
        priv->frames_acked = frames;
        priv->files_there = number_of(jn_msg, "files_here");
        priv->bytes_there = number_of(jn_msg, "bytes_here");
        post_step(gobj);

    } else if(strcmp(cmd, "copy-stored") == 0) {
        copy_stored(gobj);

    } else if(strcmp(cmd, "copy-refused") == 0) {
        char why[TR2_SHIP_WHY_SIZE + 80];
        const char *msg = text_of(jn_msg, "msg");
        snprintf(why, sizeof(why), "the keeper refused it: %.*s", (int)utf8_prefix_len(msg, TR2_SHIP_WHY_SIZE), msg);
        shipping_failed(gobj, why);

    } else {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Frame of the archive_keeper with a cmd that is not of the copies, ignored",
            "cmd",          "%s", cmd,
            NULL
        );
    }
}

/***************************************************************************
 *  A row of list-sources
 ***************************************************************************/
PRIVATE json_t *source_row(hgobj gobj, const char *base, json_t *jn_source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    BOOL sending = jn_source == priv->jn_source;
    BOOL files = sending && priv->phase == SEND_FILES;
    const char *newest = text_of(jn_source, "newest_copy_id");
    const char *state = "waiting";
    if(sending) {
        state = "sending";
    } else if(is_misconfigured(jn_source) || number_of(jn_source, "failures") > 0) {
        state = "failed";
    } else if(number_of(jn_source, "since_t") == 0) {
        state = newest[0]? "stored": "no-copy";
    }
    return json_pack(
        "{s:s, s:s, s:s, s:s, s:s, s:s, s:I, s:s, s:I, s:s, s:I, s:I, s:I, s:I, s:I, s:I, s:s}",
        "name", text_of(jn_source, "name"),
        "kind", text_of(jn_source, "kind"),
        "origin", text_of(jn_source, "origin"),
        "after", text_of(jn_source, "after"),
        "state", state,
        "newest_copy_id", newest,
        "newest_t", (json_int_t)atoll(newest),
        "stored_copy_id", text_of(jn_source, "stored_copy_id"),
        "stored_t", number_of(jn_source, "stored_t"),
        "sending_copy_id", sending? priv->copy_id: "",
        "sending_since_t", sending? (json_int_t)priv->sending_since_t: (json_int_t)0,
        "files", files? priv->files: (json_int_t)0,
        "bytes", files? priv->bytes: (json_int_t)0,
        "files_left", files? MAX(priv->files - priv->files_there, 0): (json_int_t)0,
        "bytes_left", files? MAX(priv->bytes - priv->bytes_there, 0): (json_int_t)0,
        "since_t", number_of(jn_source, "since_t"),
        "cause", cause_of(gobj, jn_source)
    );
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->link_open = TRUE;
    gobj_change_state(gobj, ST_IDLE);
    look_and_send(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  What arrived is in the disk of the keeper: the rest goes when it opens
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->phase != SEND_NOTHING) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "Link to the archive_keeper closed while a copy goes: it goes on when it opens",
            "copy",         "%s", priv->copy,
            NULL
        );
    }
    priv->link_open = FALSE;
    priv->closed_ms = time_in_milliseconds_monotonic();
    close_shipping(gobj);
    gobj_change_state(gobj, ST_DISCONNECTED);
    if(gobj_is_playing(gobj)) {
        set_next_look(gobj);    // the alerts have another time with the link closed
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A keeper of up to 7.40 answers to a cmd that it does not know with the
 *  refusal of a batch with no name
 ***************************************************************************/
PRIVATE BOOL is_of_old_keeper(json_t *jn_msg)
{
    return (strcmp(text_of(jn_msg, "cmd"), "refused") == 0 && !json_object_get(jn_msg, "copy") &&
        !text_of(jn_msg, "batch")[0])? TRUE: FALSE;
}

/***************************************************************************
 *  A frame of the archive_keeper: json, the bytes of a peer
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    if(!gbuf) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Message of the archive_keeper without gbuffer",
            NULL
        );
        KW_DECREF(kw)
        return -1;
    }
    GBUFFER_INCREF(gbuf)
    json_t *jn_msg = gbuf2json_from_peer(
        gobj,
        gbuf,
        (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", (json_int_t)(size_t)src, 0)
    );
    if(!jn_msg) {
        // Error already logged, as a warning: the bytes are the peer's
        KW_DECREF(kw)
        return -1;
    }
    if(gobj_trace_level(gobj) & TRACE_FRAMES) {
        gobj_trace_json(gobj, jn_msg, "frame from the archive_keeper");
    }

    if(priv->phase == SEND_FILES && strcmp(text_of(jn_msg, "copy"), priv->copy) == 0 &&
            number_of(jn_msg, "try") == priv->try_number) {
        on_keeper_answer(gobj, jn_msg);     // Error already logged
    } else if(priv->phase == SEND_FILES && is_of_old_keeper(jn_msg)) {
        shipping_failed(gobj, "the archive_keeper is of an SDK that does not take copies: update it");
    } else if(gobj_trace_level(gobj) & TRACE_COPIES) {
        // the answers that were on their way when this side left a copy
        gobj_trace_msg(gobj, "answer about a copy, or a try of it, that is not in hand: %s", text_of(jn_msg, "copy"));
    }

    JSON_DECREF(jn_msg)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  A mark of a new copy, or the time of something
 ***************************************************************************/
PRIVATE int ac_look(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    if(gobj_is_playing(gobj)) {
        look_and_send(gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A slice of the work
 ***************************************************************************/
PRIVATE int ac_send_copy_step(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step_posted = FALSE;
    switch(priv->phase) {
        case SEND_LISTING:
            work_listing(gobj);
            break;
        case SEND_HASHING:
            work_hashing(gobj);
            break;
        case SEND_FILES:
            work_files(gobj);
            break;
        case SEND_NOTHING:      // the link closed after the event was posted
            break;
    }

    KW_DECREF(kw);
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
    .mt_writing = mt_writing,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_COPY_SENDER);

/*------------------------*
 *      States
 *------------------------*/
GOBJ_DEFINE_STATE(ST_SENDING_COPY);

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_SEND_COPY_STEP);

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
    ev_action_t st_disconnected[] = {
        {EV_ON_OPEN,                ac_on_open,             0},
        {EV_FS_CHANGED,             ac_look,                0},
        {EV_TIMEOUT,                ac_look,                0},
        {EV_SEND_COPY_STEP,         ac_send_copy_step,      0},
        {0,0,0}
    };
    ev_action_t st_idle[] = {
        {EV_ON_MESSAGE,             ac_on_message,          0},
        {EV_FS_CHANGED,             ac_look,                0},
        {EV_TIMEOUT,                ac_look,                0},
        {EV_SEND_COPY_STEP,         ac_send_copy_step,      0},
        {EV_ON_CLOSE,               ac_on_close,            0},
        {0,0,0}
    };
    ev_action_t st_sending_copy[] = {
        {EV_ON_MESSAGE,             ac_on_message,          0},
        {EV_SEND_COPY_STEP,         ac_send_copy_step,      0},
        {EV_FS_CHANGED,             ac_look,                0},
        {EV_TIMEOUT,                ac_look,                0},
        {EV_ON_CLOSE,               ac_on_close,            0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_DISCONNECTED,   st_disconnected},
        {ST_IDLE,           st_idle},
        {ST_SENDING_COPY,   st_sending_copy},
        {0, 0}
    };

    /*------------------------*
     *      Events
     *------------------------*/
    event_type_t event_types[] = {
        {EV_ON_OPEN,                0},
        {EV_ON_CLOSE,               0},
        {EV_ON_MESSAGE,             0},
        {EV_FS_CHANGED,             0},
        {EV_SEND_COPY_STEP,         0},
        {EV_TIMEOUT,                0},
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
        0, // local methods
        attrs_table,
        sizeof(PRIVATE_DATA),
        authz_table,
        command_table,
        s_user_trace_level,
        0 // gcflags
    );
    if(!__gclass__) {
        return -1;
    }

    return 0;
}

/***************************************************************************
 *              Public access
 ***************************************************************************/
PUBLIC int register_c_copy_sender(void)
{
    return create_gclass(C_COPY_SENDER);
}
