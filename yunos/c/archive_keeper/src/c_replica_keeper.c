/***********************************************************************
 *          c_replica_keeper.c
 *          Replica_keeper GClass.
 *
 *          Keep the live replicas of the stores that the replica_senders of
 *          other nodes send
 *
 *          The design is DESIGN-live-replica.md §7 and §8, in timeranger2. The layout
 *          of a replica, its log, its base and what is taken from a peer are in
 *          tr2_replica.h. Here are the frames, the turns of the work, the times,
 *          the list and the alerts.
 *
 *          A child of C_ARCHIVE_KEEPER, that has the channels, and looks at the
 *          node and at its certificate before it gives a frame:
 *
 *          - EV_REPLICA_FRAME: {"node", "frame", "refused"}, with the bytes of
 *            the frame in "gbuffer". `refused`: why its node is not taken.
 *          - EV_REPLICA_CHANNEL_CLOSED: {"channel"}
 *          - EV_REPLICA_ANSWER, published: {"frame"}, for that channel.
 *
 *          The channel goes in "__temp__", as C_IOGATE gives it. A channel
 *          brings all the replicas of its node.
 *
 *          The replicas are in <replicas_directory>/<node>/<name>/. A source is
 *          a "<node>/<name>". Each one is open while this gobj plays, with a link
 *          or without it: what is in its log goes to its tree.
 *
 *          The work goes in slices of SLICE_MS, one replica in each turn of the
 *          loop.
 *
 *          One channel for a source. A second one is refused, unless it is of the
 *          same machine (`node_uuid`) and the first said nothing for
 *          `stale_session_timeout`: that one is of a link that was cut with no
 *          close, and it is dropped. The silence alone says nothing, because a store
 *          that nobody writes sends nothing.
 *
 *          A replica that fails (its disk) is closed, and opened again after a
 *          time, or when its node begins it again. The others go on.
 *
 *          `.sources.json`, in replicas_directory, remembers for each source its
 *          `node_uuid`, when it was known here (`first_t`), when its node was
 *          connected (`seen_t`), and until when nothing was missing here
 *          (`whole_t`). What is missing, at most, is what was written after
 *          `whole_t`, or after the instant of the replica when that is later.
 *
 *          The promotion (tr2_replica.h, DESIGN-live-replica.md §8): some replicas of
 *          a node take the place of their stores, all of them or none. The command
 *          `promote-replica` cuts their links and answers at once. Each one
 *          goes to its last instant with no more rounds, and when the last one is
 *          there the renames are done, in one turn of the loop. `list-replicas` says how it went.
 *          One that was promoted stays in the list with no keeper, and its node is
 *          refused with "promoted": true. `delete-replica` forgets it.
 *
 *          The check (§7.4): each `check_days`, or with `check-replica`, the bytes of a
 *          replica are compared with the ones of its store. One replica at a time. A
 *          check that did not end when this gobj is paused begins again. What it found
 *          is in `.sources.json` (`checked_t`, `different_files`, `different`,
 *          `changing_files`) until the next one. A check that repaired is followed by
 *          another one, when the base is whole.
 *
 *          A store can come back from a power cut with no last records, that its replica
 *          has (§7.2). The replica takes what the store has, and `undone_files`,
 *          `undone_records`, `undone_bytes` and `undone_t` of `.sources.json` say what goes.
 *
 *          The alerts: `replica_late`, a replica of `expected_replicas` with more
 *          seconds missing than its own. `replica_failed`, one that is not good, and
 *          no base repaired it in FAILED_ALERT_S. `replica_differs`, the last check of a
 *          replica found what is not in its store.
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

#include <tr2_replica.h>

#include "c_replica_keeper.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SOURCES_FILE        ".sources.json"
#define OWNER_FILE          "store.json"        // of a kept directory, see tr2_replica.h
#define SLICE_MS            5
#define LOOK_S              (10*60)             // and .sources.json is written, if it changed
#define FAILED_ALERT_S      (5*60)
#define REOPEN_S            60
#define MAX_REOPEN_S        (10*60)
#define ASK_WINDOW          (8*1024*1024)       // bytes of a base asked for and not received
#define DAY_S               (24*60*60)

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    DL_ITEM_FIELDS

    hgobj gobj;
    char node[NAME_MAX + 1];
    char name[NAME_MAX + 1];
    char source[2*NAME_MAX + 2];    // <node>/<name>

    tr2_replica_keeper_t *keeper;   // NULL: it failed, and it is opened again
    json_t *jn_failed;              // its report when it failed
    uint64_t t_open;                // msectimer
    int failures;
    BOOL ready;                     // it has work for a turn

    hgobj channel_gobj;             // NULL: no link
    char channel[NAME_MAX + 1];
    BOOL even;                      // its node has nothing more
    json_int_t bad_since_t;         // seconds, 0: it is good
    json_int_t bad_stored_t;        // its instant then, milliseconds

    BOOL check_asked;               // with a command, or after a repair
    BOOL repair_asked;
    BOOL checking;
    BOOL rests;                     // of its check, between two slices
    uint64_t t_check;               // msectimer: the last one did not end, so not before

    json_int_t try_number;          // of the begin of its link
    BOOL promoting;
    json_t *jn_promoted;            // tr2_promoted_replica(), it has no keeper then
} replica_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE const char *text_of(json_t *jn_row, const char *field);
PRIVATE BOOL is_plain_name(const char *name);
PRIVATE BOOL has_files_left(hgobj gobj, const replica_t *replica);
PRIVATE replica_t *replica_of_source(hgobj gobj, const char *node, const char *name);
PRIVATE void look_at_all(hgobj gobj);
PRIVATE void look_at_replica(hgobj gobj, replica_t *replica);
PRIVATE json_t *list_rows(hgobj gobj, const char *of_node, const char *of_name);
PRIVATE json_t *subdirectories(hgobj gobj, const char *directory);
PRIVATE replica_t *add_replica(hgobj gobj, const char *node, const char *name, char *why);
PRIVATE void try_open(hgobj gobj, replica_t *replica, char *why);
PRIVATE void remove_replica(hgobj gobj, replica_t *replica);
PRIVATE void close_all_replicas(hgobj gobj);
PRIVATE void save_sources(hgobj gobj);
PRIVATE void leave_link(hgobj gobj, replica_t *replica);
PRIVATE void replica_failed(hgobj gobj, replica_t *replica);
PRIVATE json_t *names_to_promote(hgobj gobj, const char *node, const char *names);
PRIVATE json_t *promotion_rows(hgobj gobj, const char *node, json_t *jn_names);
PRIVATE void begin_promotion(hgobj gobj, const char *node, json_t *jn_names);
PRIVATE int settle_promotion(hgobj gobj, const char *node, const char *node_directory, char *why);
PRIVATE int settle_promotion_now(hgobj gobj, const char *node, json_t *jn_ended, char *why);
PRIVATE void join_cause(char *why, const char *what, const char *cause);
PRIVATE void know_promotion_cause(hgobj gobj, const char *node, const char *name, const char *cause);
PRIVATE void refuse_link(hgobj gobj, replica_t *replica, const char *why);
PRIVATE void queue_removal(hgobj gobj, const char *node, const char *name);
PRIVATE void forget_alerts(hgobj gobj, const char *source, const char *why);
PRIVATE void say_what_differs(hgobj gobj, replica_t *replica);
PRIVATE BOOL is_check_due(hgobj gobj, replica_t *replica);
PRIVATE void look_at_check(hgobj gobj, replica_t *replica, json_t *jn_report);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_replicas(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_promote_replica(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_replica(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_replica(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_replicas[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "replica_node", 0,              "",         "Only the replicas of this node"),
SDATAPM (DTP_STRING,    "replica_name", 0,              "",         "Only the replicas of the stores with this name"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_promote_replica[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "replica_node", SDF_REQUIRED,   0,          "The node of the replicas"),
SDATAPM (DTP_STRING,    "replica_names",SDF_REQUIRED,   0,          "The replicas of ALL the stores of the yuno, with commas between them, or *: all the ones of the node"),
SDATAPM (DTP_BOOLEAN,   "dry",          0,              "0",        "Only say what cannot be promoted: nothing changes"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_replica[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "replica_node", SDF_REQUIRED,   0,          "The node of the replica"),
SDATAPM (DTP_STRING,    "replica_name", SDF_REQUIRED,   0,          "The database of the store"),
SDATA_END()
};

PRIVATE sdata_desc_t pm_check_replica[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "replica_node", SDF_REQUIRED,   0,          "The node of the replica"),
SDATAPM (DTP_STRING,    "replica_name", SDF_REQUIRED,   0,          "The database of the store"),
SDATAPM (DTP_BOOLEAN,   "repair",       0,              "0",        "What differs comes again from the store"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "list-replicas",    0,                  0,              pm_list_replicas,cmd_list_replicas,"The replicas"),
SDATACM2 (DTP_SCHEMA,   "check-replica",    0,                  0,              pm_check_replica,cmd_check_replica,"Compare the bytes of a replica with the ones of its store"),
SDATACM2 (DTP_SCHEMA,   "promote-replica",  0,                  0,              pm_promote_replica,cmd_promote_replica,"The replicas take the place of their stores"),
SDATACM2 (DTP_SCHEMA,   "delete-replica",   0,                  0,              pm_delete_replica,cmd_delete_replica,"Delete a replica, or forget that it was promoted"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_STRING,  "replicas_directory", SDF_RD,           "",         "Absolute directory of the replicas: <replicas_directory>/<node>/<name>/"),
SDATA (DTP_DICT,    "expected_replicas", SDF_RD,            "{}",       "{\"<node>\": {\"<name>\": <seconds>}}: what can be missing in a replica"),
SDATA (DTP_DICT,    "promoted_directories", SDF_RD,         "{}",       "{\"<node>\": {\"<name>\": \"<absolute path>\"}}: where the store of a replica goes when it is promoted"),
SDATA (DTP_INTEGER, "min_free_percent", SDF_RD,             "10",       "Percent of the disk that a replica must leave free"),
SDATA (DTP_INTEGER, "max_sources_per_node", SDF_RD,         "200",      "Replicas that a node can have here"),
SDATA (DTP_INTEGER, "checkpoint_ms",    SDF_RD,             "10000",    "Milliseconds that the rounds wait in the log before they go to the tree"),
SDATA (DTP_INTEGER, "checkpoint_bytes", SDF_RD,             "67108864", "Bytes of the log that make it go before"),
SDATA (DTP_INTEGER, "check_days",       SDF_RD,             "30",       "Days after which the bytes of a replica are compared with the ones of its store. 0: never"),
SDATA (DTP_INTEGER, "check_again_ms",   SDF_RD,             "60000",    "Milliseconds after which a check looks again at what differs"),
SDATA (DTP_INTEGER, "check_answer_ms",  SDF_RD,             "1800000",  "Milliseconds after which a check ends if its node does not let it go on. It is tried again later, and the checks of the other replicas go on"),
SDATA (DTP_INTEGER, "stale_session_timeout", SDF_RD,        "60000",    "Milliseconds with no frame after which another channel of the same machine can bring the same source"),
SDATA (DTP_POINTER, "subscriber",       0,                  0,          "Subscriber of output-events"),
SDATA (DTP_POINTER, "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER, "user_data2",       0,                  0,          "more user data"),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_REPLICAS  = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"replicas",        "Trace the replicas that begin, that are left, that have all, that are checked and that are opened again"},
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
    hgobj timer;                    // its accuracy is a second
    hgobj timer0;                   // the rests of the checks
    const char *replicas_directory;
    BOOL started;                   // the directory of the replicas is good
    json_int_t min_free_percent;
    json_int_t max_sources_per_node;
    json_int_t checkpoint_ms;
    json_int_t checkpoint_bytes;
    json_int_t check_days;
    json_int_t check_again_ms;
    json_int_t check_answer_ms;
    json_int_t stale_session_timeout;

    dl_list_t dl_replicas;          // of replica_t
    BOOL step_posted;
    uint64_t t_rest;                // msectimer: when timer0 comes, 0: not set
    uint64_t t_look;                // msectimer: when the timer comes

    json_t *jn_channels;            // channel -> msectimer: it is stale then
    json_t *jn_promotion_causes;    // <node>/<name> -> why its last promotion was not done
    json_t *jn_sources;             // "<node>/<name>" -> {"node_uuid", "first_t", "seen_t", "whole_t", and of its check and its undone_t}, SOURCES_FILE
    BOOL sources_changed;
    uint64_t t_save;                // msectimer
    json_t *jn_alerts;              // "<why> <id>" -> true, the ones that were said

    json_t *jn_promotion;           // {"node", "names"}, NULL: none is on
    json_t *jn_removals;            // [{"node", "name"}], of what is left of a promoted or deleted replica
    tr2_removal_t *removal;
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
    priv->timer0 = gobj_create_pure_child(gobj_name(gobj), C_TIMER0, 0, gobj);
    dl_init(&priv->dl_replicas, gobj);
    priv->jn_channels = json_object();
    priv->jn_promotion_causes = json_object();
    priv->jn_sources = json_object();
    priv->jn_alerts = json_object();
    priv->jn_removals = json_array();

    /*
     *  CHILD subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(!subscriber) {
        subscriber = gobj_parent(gobj);
    }
    gobj_subscribe_event(gobj, NULL, NULL, subscriber);

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(replicas_directory,    gobj_read_str_attr)
    SET_PRIV(min_free_percent,      gobj_read_integer_attr)
    SET_PRIV(max_sources_per_node,  gobj_read_integer_attr)
    SET_PRIV(checkpoint_ms,         gobj_read_integer_attr)
    SET_PRIV(checkpoint_bytes,      gobj_read_integer_attr)
    SET_PRIV(check_days,            gobj_read_integer_attr)
    SET_PRIV(check_again_ms,        gobj_read_integer_attr)
    SET_PRIV(check_answer_ms,       gobj_read_integer_attr)
    SET_PRIV(stale_session_timeout, gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(checkpoint_ms,           gobj_read_integer_attr)     // of the ones opened from now on
    ELIF_EQ_SET_PRIV(checkpoint_bytes,      gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(check_days,            gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(check_again_ms,        gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(check_answer_ms,       gobj_read_integer_attr)
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    close_all_replicas(gobj);
    JSON_DECREF(priv->jn_channels)
    JSON_DECREF(priv->jn_promotion_causes)
    JSON_DECREF(priv->jn_sources)
    JSON_DECREF(priv->jn_alerts)
    JSON_DECREF(priv->jn_removals)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->replicas_directory[0] != '/') {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "replicas_directory must be an absolute path: NO replica is kept",
            "replicas_directory", "%s", priv->replicas_directory,
            NULL
        );
        return -1;
    }
    if(!is_directory(priv->replicas_directory) && mkrdir(priv->replicas_directory, 02770) < 0) {
        return -1;  // Error already logged
    }

    const char *node; json_t *jn_names;
    json_object_foreach(gobj_read_json_attr(gobj, "expected_replicas"), node, jn_names) {
        const char *name; json_t *jn_seconds;
        BOOL good = json_object_size(jn_names) > 0? TRUE: FALSE;
        json_object_foreach(jn_names, name, jn_seconds) {
            if(json_integer_value(jn_seconds) <= 0) {
                good = FALSE;
            }
        }
        if(!good) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "expected_replicas is {\"<node>\": {\"<name>\": <seconds>}}: nobody will say that these replicas are late",
                "node",         "%s", node,
                "expected",     "%j", jn_names,
                NULL
            );
        }
    }

    json_object_foreach(gobj_read_json_attr(gobj, "promoted_directories"), node, jn_names) {
        const char *name; json_t *jn_path;
        BOOL good = json_object_size(jn_names) > 0? TRUE: FALSE;
        json_object_foreach(jn_names, name, jn_path) {
            if(!tr2_is_good_promoted_path(json_string_value(jn_path))) {
                good = FALSE;
            }
        }
        if(!good) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "promoted_directories is {\"<node>\": {\"<name>\": \"<absolute path>\"}}: these replicas cannot be promoted",
                "node",         "%s", node,
                "directories",  "%j", jn_names,
                NULL
            );
        }
    }

    json_t *jn_sources = load_json_from_file(gobj, priv->replicas_directory, SOURCES_FILE, 0);
    if(json_is_object(jn_sources)) {
        JSON_DECREF(priv->jn_sources)
        priv->jn_sources = jn_sources;
    } else {
        JSON_DECREF(jn_sources)
    }
    gobj_start(priv->timer0);
    priv->started = TRUE;
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    clear_timeout0(priv->timer0);
    priv->t_rest = 0;
    close_all_replicas(gobj);
    if(priv->started) {
        gobj_stop(priv->timer0);
        priv->started = FALSE;
    }
    return 0;
}

/***************************************************************************
 *      Framework Method play
 ***************************************************************************/
PRIVATE int mt_play(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->started) {
        return -1;  // Error already logged, in mt_start
    }
    char path[PATH_MAX];
    char why[TR2_SHIP_WHY_SIZE];
    json_t *jn_nodes = subdirectories(gobj, priv->replicas_directory);
    size_t idx; json_t *jn_node;
    json_array_foreach(jn_nodes, idx, jn_node) {
        const char *node = json_string_value(jn_node);
        if(!build_path(path, sizeof(path), priv->replicas_directory, node, NULL)) {
            continue;   // Error already logged
        }
        queue_removal(gobj, "", node);      // of the replicas that were deleted
        json_t *jn_names = subdirectories(gobj, path);
        size_t idx2; json_t *jn_name;
        json_array_foreach(jn_names, idx2, jn_name) {
            const char *name = json_string_value(jn_name);
            if(!build_path(path, sizeof(path), priv->replicas_directory, node, name, OWNER_FILE, NULL)) {
                continue;   // Error already logged
            }
            if(access(path, F_OK) != 0 && errno == ENOENT) {
                continue;   // no replica. With another error it can be one: its open says it
            }
            replica_t *replica = add_replica(gobj, node, name, why);
            if(!replica || (!replica->keeper && !replica->jn_promoted)) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "A replica cannot be opened: it is tried again later",
                    "node",         "%s", node,
                    "replica",      "%s", name,
                    "cause",        "%s", replica? text_of(replica->jn_failed, "cause"): why,
                    NULL
                );
            }
        }
        JSON_DECREF(jn_names)
    }
    JSON_DECREF(jn_nodes)
    look_at_all(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    clear_timeout0(priv->timer0);
    priv->t_rest = 0;
    close_all_replicas(gobj);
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
PRIVATE const char *text_of(json_t *jn_row, const char *field)
{
    const char *text = json_string_value(json_object_get(jn_row, field));
    return text? text: "";
}

PRIVATE json_int_t number_of(json_t *jn_row, const char *field)
{
    return json_integer_value(json_object_get(jn_row, field));
}

PRIVATE BOOL is_true(json_t *jn_row, const char *field)
{
    return json_is_true(json_object_get(jn_row, field))? TRUE: FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_replicas(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    json_t *jn_rows = list_rows(
        gobj,
        kw_get_str(gobj, kw, "replica_node", "", 0),
        kw_get_str(gobj, kw, "replica_name", "", 0)
    );
    int following = 0;
    int late = 0;
    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        following += strcmp(text_of(jn_row, "state"), "following") == 0? 1: 0;
        late += is_true(jn_row, "late")? 1: 0;
    }
    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%s: %d replicas, %d follow their store, %d late",
            gobj_yuno_role_plus_name(), (int)json_array_size(jn_rows), following, late),
        0,
        jn_rows,
        kw  // owned
    );
}

/***************************************************************************
 *  The answer says that it begins, list-replicas what it found
 ***************************************************************************/
PRIVATE json_t *cmd_check_replica(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    BOOL repair = kw_get_bool(gobj, kw, "repair", 0, 0);
    replica_t *replica = replica_of_source(gobj,
        kw_get_str(gobj, kw, "replica_node", "", 0), kw_get_str(gobj, kw, "replica_name", "", 0));
    json_t *jn_comment = NULL;
    int result = -1;
    if(!gobj_is_playing(gobj)) {
        jn_comment = json_sprintf("%s: not playing, it checks nothing", gobj_yuno_role_plus_name());
    } else if(!replica) {
        jn_comment = json_sprintf("%s: there is no such replica, see list-replicas", gobj_yuno_role_plus_name());
    } else if(replica->jn_promoted || replica->promoting) {
        jn_comment = json_sprintf("%s: the replica '%s' is promoted, it is a store now",
            gobj_yuno_role_plus_name(), replica->source);
    } else {
        result = 0;
        replica->check_asked = TRUE;
        replica->repair_asked = (repair || (replica->checking && replica->repair_asked))? TRUE: FALSE;
        replica->t_check = 0;
        if(replica->checking && repair) {
            tr2_replica_keeper_check(replica->keeper, TRUE);    // the one that is on
        }
        look_at_replica(gobj, replica);
        jn_comment = json_sprintf("%s: the check of '%s' %s, see list-replicas for its end%s",
            gobj_yuno_role_plus_name(), replica->source,
            replica->checking? "is on": replica->channel_gobj? "waits for the one of another replica, or for its base":
                "waits for the link of its node",
            repair? ". What differs comes again from the store": "");
    }
    return msg_iev_build_response(
        gobj,
        result,
        jn_comment,
        0,
        0,
        kw  // owned
    );
}

/***************************************************************************
 *  All of them, or none. The answer says that it begins, list-replicas how it ended
 ***************************************************************************/
PRIVATE json_t *cmd_promote_replica(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char node_directory[PATH_MAX];
    char why[TR2_SHIP_WHY_SIZE];
    const char *node = kw_get_str(gobj, kw, "replica_node", "", 0);
    BOOL dry = kw_get_bool(gobj, kw, "dry", 0, 0);
    json_t *jn_comment = NULL;
    json_t *jn_names = NULL;
    json_t *jn_rows = NULL;
    json_t *jn_ended = json_array();
    const char *ended = "";
    int result = -1;
    if(!gobj_is_playing(gobj)) {
        jn_comment = json_sprintf("%s: not playing, it promotes nothing", gobj_yuno_role_plus_name());
    } else if(priv->jn_promotion) {
        jn_comment = json_sprintf("%s: a promotion of replicas of the node '%s' is on, see list-replicas",
            gobj_yuno_role_plus_name(), text_of(priv->jn_promotion, "node"));
    } else if(!is_plain_name(node) ||
            !build_path(node_directory, sizeof(node_directory), priv->replicas_directory, node, NULL) ||
            json_array_size(jn_names = names_to_promote(gobj, node, kw_get_str(gobj, kw, "replica_names", "", 0))) == 0) {
        jn_comment = json_sprintf("%s: no replica of the node '%s' has those names, see list-replicas",
            gobj_yuno_role_plus_name(), node);
    } else if(!dry && settle_promotion_now(gobj, node, jn_ended, why) < 0) {
        jn_comment = json_sprintf("%s: nothing is promoted. The promotion before this one did not end: %s",
            gobj_yuno_role_plus_name(), why);
    } else {
        for(size_t i = json_array_size(jn_names); i > 0; i--) {
            if(json_str_in_list(gobj, jn_ended, json_string_value(json_array_get(jn_names, i - 1)), FALSE)) {
                json_array_remove(jn_names, i - 1);
                ended = ". A promotion that was cut in the middle ended now, see list-replicas";
            }
        }
        jn_rows = promotion_rows(gobj, node, jn_names);
        int bad = tr2_look_at_promotion(node_directory, jn_rows);
        int n = (int)json_array_size(jn_rows);
        if(n == 0) {
            result = 0;
            jn_comment = json_sprintf("%s: the replicas are promoted%s", gobj_yuno_role_plus_name(), ended);
        } else if(bad > 0) {
            jn_comment = json_sprintf("%s: %d of %d replicas cannot be promoted, and nothing of them changed: see the cause of each one%s",
                gobj_yuno_role_plus_name(), bad, n, ended);
        } else if(dry) {
            result = 0;
            jn_comment = json_sprintf("%s: the %d replicas can be promoted, and nothing changed",
                gobj_yuno_role_plus_name(), n);
        } else {
            result = 0;
            begin_promotion(gobj, node, jn_names);
            jn_comment = json_sprintf("%s: the promotion of %d replicas is on, see list-replicas for its end%s",
                gobj_yuno_role_plus_name(), n, ended);
        }
        int idx; json_t *jn_row;
        json_array_foreach(jn_rows, idx, jn_row) {
            json_object_set_new(jn_row, "t", json_integer(number_of(jn_row, "t")/1000));
        }
    }
    JSON_DECREF(jn_ended)
    JSON_DECREF(jn_names)
    return msg_iev_build_response(
        gobj,
        result,
        jn_comment,
        0,
        jn_rows,
        kw  // owned
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_delete_replica(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char node_directory[PATH_MAX];
    char why[TR2_SHIP_WHY_SIZE] = "";
    const char *node = kw_get_str(gobj, kw, "replica_node", "", 0);
    const char *name = kw_get_str(gobj, kw, "replica_name", "", 0);
    BOOL force = kw_get_bool(gobj, kw, "force", 0, 0);
    replica_t *replica = replica_of_source(gobj, node, name);
    json_t *jn_comment = NULL;
    int result = -1;
    int settled = 0;
    if(gobj_is_playing(gobj) && replica && !replica->promoting) {
        settled = settle_promotion_now(gobj, node, NULL, why);  // Error already logged
    }
    if(!gobj_is_playing(gobj)) {
        jn_comment = json_sprintf("%s: not playing, it deletes nothing", gobj_yuno_role_plus_name());
    } else if(!replica) {
        jn_comment = json_sprintf("%s: there is no such replica, see list-replicas", gobj_yuno_role_plus_name());
    } else if(replica->promoting) {
        jn_comment = json_sprintf("%s: the promotion of '%s' is on, see list-replicas",
            gobj_yuno_role_plus_name(), replica->source);
    } else if(settled < 0) {
        jn_comment = json_sprintf("%s: nothing is deleted. A promotion of replicas of the node '%s' did not end: %s",
            gobj_yuno_role_plus_name(), node, why);
    } else if(!replica->jn_promoted && !replica->channel_gobj && !force) {
        jn_comment = json_sprintf("%s: nothing is deleted. The replica has no link with the node '%s', and it can be the only "
            "good data of its store. To delete it, add force=1", gobj_yuno_role_plus_name(), node);
    } else if(replica->jn_promoted && !force && has_files_left(gobj, replica)) {
        jn_comment = json_sprintf("%s: nothing is deleted. The replica '%s' was promoted, and its directory has more files. If "
            "somebody moved the store back, they are the store. To delete them, add force=1",
            gobj_yuno_role_plus_name(), replica->source);
    } else {
        BOOL promoted = replica->jn_promoted? TRUE: FALSE;
        refuse_link(gobj, replica, "somebody deleted it in the keeper");
        if(build_path(node_directory, sizeof(node_directory), priv->replicas_directory, node, NULL) &&
                tr2_delete_replica(gobj, node_directory, name) == 0) {
            result = 0;
            jn_comment = promoted?
                json_sprintf("%s: the promotion of '%s' is forgotten. Its store stays in '%s'",
                    gobj_yuno_role_plus_name(), replica->source, text_of(replica->jn_promoted, "promoted_path")):
                json_sprintf("%s: the replica '%s' is deleted, its files go in the background",
                    gobj_yuno_role_plus_name(), replica->source);
            forget_alerts(gobj, replica->source, "somebody deleted it");
            know_promotion_cause(gobj, node, name, "");
            json_object_del(priv->jn_sources, replica->source);
            priv->sources_changed = TRUE;
            queue_removal(gobj, "", node);
            remove_replica(gobj, replica);
            look_at_all(gobj);      // it can be an expected one
        } else {
            jn_comment = json_sprintf("%s: the replica '%s' cannot be deleted, see the log",
                gobj_yuno_role_plus_name(), replica->source);
        }
    }
    return msg_iev_build_response(
        gobj,
        result,
        jn_comment,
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
 *  A promotion leaves only its marks in the directory of the replica. It is looked at now, because
 *  somebody can move the store back at any time
 ***************************************************************************/
PRIVATE BOOL has_files_left(hgobj gobj, const replica_t *replica)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char node_directory[PATH_MAX];
    json_t *jn_promoted = build_path(node_directory, sizeof(node_directory), priv->replicas_directory, replica->node, NULL)?
        tr2_promoted_replica(node_directory, replica->name): NULL;
    BOOL has_files = (!jn_promoted || json_is_true(json_object_get(jn_promoted, "files_left")))? TRUE: FALSE;
    JSON_DECREF(jn_promoted)
    return has_files;
}

/***************************************************************************
 *  "<what>: <cause>", with no character cut at its end
 ***************************************************************************/
PRIVATE void join_cause(char *why, const char *what, const char *cause)
{
    snprintf(why, TR2_SHIP_WHY_SIZE, "%s: %.*s", what,
        utf8_prefix_len(cause, (int)(TR2_SHIP_WHY_SIZE - strlen(what)) - 3), cause);
}

/***************************************************************************
 *  The directories in one, with a name that is not hidden: yours
 ***************************************************************************/
PRIVATE json_t *subdirectories(hgobj gobj, const char *directory)
{
    json_t *jn_names = json_array();
    char path[PATH_MAX];
    DIR *dir = opendir(directory);
    if(!dir) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read a directory of the replicas",
            "path",         "%s", directory,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return jn_names;
    }
    struct dirent *entry;
    while((entry = readdir(dir)) != NULL) {
        if(is_plain_name(entry->d_name) && strcmp(entry->d_name, "lost+found") != 0 &&
                build_path(path, sizeof(path), directory, entry->d_name, NULL) && is_directory(path)) {
            json_array_append_new(jn_names, json_string(entry->d_name));
        }
    }
    closedir(dir);
    return jn_names;
}

/***************************************************************************
 *  An alert of the yuno, on its changes only
 ***************************************************************************/
PRIVATE void say_alert(hgobj gobj, BOOL on, const char *why, const char *id, json_t *jn_detail)     // owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char key[PATH_MAX];
    snprintf(key, sizeof(key), "%s %s", why, id);
    BOOL said = json_object_get(priv->jn_alerts, key)? TRUE: FALSE;
    if(on == said || !gobj_has_event(gobj_yuno(), EV_YUNO_ALERT, 0)) {
        JSON_DECREF(jn_detail)
        return;     // said already, or a yuno that is no C_YUNO
    }
    if(on) {
        json_object_set_new(priv->jn_alerts, key, json_true());
    } else {
        json_object_del(priv->jn_alerts, key);
    }
    gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:o}",
        "alert", on,
        "why", why,
        "id", id,
        "detail", jn_detail
    ), gobj);
}

/***************************************************************************
 *  What is known of a source, not yours. A time that has not come is of a clock
 *  that was wrong
 ***************************************************************************/
PRIVATE json_t *known_source(hgobj gobj, const char *source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t now = (json_int_t)time_in_seconds();
    json_t *jn_source = json_object_get(priv->jn_sources, source);
    if(!json_is_object(jn_source)) {
        jn_source = json_pack("{s:s, s:I, s:I, s:I}",
            "node_uuid", "", "first_t", now, "seen_t", (json_int_t)0, "whole_t", (json_int_t)0);
        json_object_set_new(priv->jn_sources, source, jn_source);
        priv->sources_changed = TRUE;
    }
    const char *times[] = {"first_t", "seen_t", "whole_t", "checked_t"};
    for(size_t i = 0; i < ARRAY_SIZE(times); i++) {
        if(number_of(jn_source, times[i]) > now) {
            json_object_set_new(jn_source, times[i], json_integer(now));
            priv->sources_changed = TRUE;
        }
    }
    return jn_source;
}

PRIVATE void know(hgobj gobj, const char *source, const char *field, json_t *jn_value)  // owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_object_set_new(known_source(gobj, source), field, jn_value);
    priv->sources_changed = TRUE;
}

/***************************************************************************
 *  With a full disk, the one of before stays
 ***************************************************************************/
PRIVATE void save_sources(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char path[PATH_MAX];
    char new_path[PATH_MAX];
    json_int_t now = (json_int_t)time_in_seconds();
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        if(replica->channel_gobj) {
            know(gobj, replica->source, "seen_t", json_integer(now));
            if(replica->even) {
                know(gobj, replica->source, "whole_t", json_integer(now));
            }
        }
        replica = dl_next(replica);
    }
    priv->t_save = start_msectimer(LOOK_S*1000);
    if(!priv->sources_changed ||
            !build_path(path, sizeof(path), priv->replicas_directory, SOURCES_FILE, NULL) ||
            !build_path(new_path, sizeof(new_path), priv->replicas_directory, SOURCES_FILE ".new", NULL)) {
        return;     // Error already logged
    }
    if(save_json_to_file(
        gobj,
        priv->replicas_directory,
        SOURCES_FILE ".new",
        02770,
        0660,
        0,
        TRUE,   // create
        FALSE,  // only_read
        json_deep_copy(priv->jn_sources)
    ) < 0) {
        return;     // Error already logged
    }
    if(rename(new_path, path) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot write what is known of the replicas",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return;
    }
    priv->sources_changed = FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE replica_t *replica_of_source(hgobj gobj, const char *node, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica && (strcmp(replica->name, name) != 0 || strcmp(replica->node, node) != 0)) {
        replica = dl_next(replica);
    }
    return replica;
}

PRIVATE replica_t *replica_of_channel(hgobj gobj, const char *channel, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica && (!replica->channel_gobj || strcmp(replica->name, name) != 0 ||
            strcmp(replica->channel, channel) != 0)) {
        replica = dl_next(replica);
    }
    return replica;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void post_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->step_posted) {
        priv->step_posted = gobj_post_event(gobj, EV_KEEP_REPLICAS_STEP, 0, gobj) < 0? FALSE: TRUE;  // Error already logged
    }
}

PRIVATE void has_work(replica_t *replica)
{
    replica->ready = TRUE;
    post_step(replica->gobj);
}

/***************************************************************************
 *  The disk has something for a replica: called by the loop
 ***************************************************************************/
PRIVATE void wake_replica(void *user_data)
{
    has_work(user_data);
}

/***************************************************************************
 *  Return 0, or -1 with the cause in `why`. With no error it can have no keeper: it was promoted
 ***************************************************************************/
PRIVATE int open_replica(hgobj gobj, replica_t *replica, char *why)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char node_directory[PATH_MAX];
    if(!build_path(node_directory, sizeof(node_directory), priv->replicas_directory, replica->node, NULL)) {
        snprintf(why, TR2_SHIP_WHY_SIZE, "the path of its replicas is too long");
        return -1;  // Error already logged
    }
    tr2_replica_keeper_cfg_t cfg = {
        .yev_loop = yuno_event_loop(),
        .min_free_percent = (int)priv->min_free_percent,
        .max_sources = (int)priv->max_sources_per_node,
        .window = ASK_WINDOW,
        .checkpoint_ms = priv->checkpoint_ms,
        .checkpoint_bytes = priv->checkpoint_bytes,
        .check_again_ms = priv->check_again_ms,
        .check_answer_ms = priv->check_answer_ms,
        .wake = wake_replica,
        .user_data = replica
    };
    char cause[TR2_SHIP_WHY_SIZE];
    if(settle_promotion(gobj, replica->node, node_directory, cause) < 0) {
        join_cause(why, "a promotion of replicas of its node cannot go on", cause);
        return -1;  // Error already logged
    }
    replica->t_open = 0;
    replica->jn_promoted = tr2_promoted_replica(node_directory, replica->name);
    if(!replica->jn_promoted && errno != 0) {
        join_cause(why, "nobody can see if it was promoted", strerror(errno));
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "A replica is not opened: nobody can see if it was promoted",
            "directory",    "%s", node_directory,
            "replica",      "%s", replica->name,
            "cause",        "%s", why,
            NULL
        );
        return -1;
    }
    if(replica->jn_promoted) {
        JSON_DECREF(replica->jn_failed)
        replica->bad_since_t = 0;
        know_promotion_cause(gobj, replica->node, replica->name, "");
        forget_alerts(gobj, replica->source, "it was promoted");
        queue_removal(gobj, replica->node, replica->name);
        return 0;
    }
    replica->keeper = tr2_open_replica_keeper(gobj, node_directory, replica->name, &cfg, why);
    if(!replica->keeper) {
        return -1;
    }
    JSON_DECREF(replica->jn_failed)
    has_work(replica);      // what its log has
    return 0;
}

/***************************************************************************
 *  It is tried again later when it cannot be opened, with the cause in `why`
 ***************************************************************************/
PRIVATE void try_open(hgobj gobj, replica_t *replica, char *why)
{
    if(open_replica(gobj, replica, why) < 0) {
        JSON_DECREF(replica->jn_failed)
        replica->jn_failed = json_pack("{s:s, s:s}", "state", "failed", "cause", why);
        replica->t_open = start_msectimer(MAX_REOPEN_S*1000);
    }
}

/***************************************************************************
 *  NULL: no memory, in `why`
 ***************************************************************************/
PRIVATE replica_t *add_replica(hgobj gobj, const char *node, const char *name, char *why)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica_t *replica = GBMEM_MALLOC(sizeof(replica_t));
    if(!replica) {
        snprintf(why, TR2_SHIP_WHY_SIZE, "no memory");
        return NULL;    // Error already logged
    }
    replica->gobj = gobj;
    snprintf(replica->node, sizeof(replica->node), "%s", node);
    snprintf(replica->name, sizeof(replica->name), "%s", name);
    snprintf(replica->source, sizeof(replica->source), "%s/%s", node, name);
    dl_add(&priv->dl_replicas, replica);
    try_open(gobj, replica, why);
    return replica;
}

PRIVATE void remove_replica(hgobj gobj, replica_t *replica)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    tr2_close_replica_keeper(replica->keeper);
    replica->keeper = NULL;
    JSON_DECREF(replica->jn_failed)
    JSON_DECREF(replica->jn_promoted)
    dl_delete(&priv->dl_replicas, replica, gbmem_free);
}

/***************************************************************************
 *  A pause or a stop. What is in the logs goes to the trees at the next play
 ***************************************************************************/
PRIVATE void close_all_replicas(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(dl_size(&priv->dl_replicas) > 0) {
        save_sources(gobj);     // Error already logged
    }
    if(priv->jn_promotion) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "A pause cut the promotion of some replicas before it changed anything: ask for it again",
            "node",         "%s", text_of(priv->jn_promotion, "node"),
            "replicas",     "%j", json_object_get(priv->jn_promotion, "names"),
            NULL
        );
        JSON_DECREF(priv->jn_promotion)
    }
    tr2_close_removal(priv->removal);
    priv->removal = NULL;
    json_array_clear(priv->jn_removals);
    replica_t *replica;
    while((replica = dl_first(&priv->dl_replicas))) {
        remove_replica(gobj, replica);
    }
    json_object_clear(priv->jn_channels);
    json_object_clear(priv->jn_promotion_causes);
}

/***************************************************************************
 *  A frame for the node of a channel: C_ARCHIVE_KEEPER sends it
 ***************************************************************************/
PRIVATE void answer(hgobj gobj, hgobj channel_gobj, json_t *jn_frame)   // jn_frame owned
{
    gobj_publish_event(gobj, EV_REPLICA_ANSWER, json_pack("{s:o, s:{s:I}}",
        "frame", jn_frame,
        "__temp__",
            "channel_gobj", (json_int_t)(size_t)channel_gobj
    ));
}

PRIVATE void say_refused(hgobj gobj, const char *channel, const char *node, const char *name, const char *why)
{
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "Replica refused",
        "channel",      "%s", channel,
        "node",         "%s", node,
        "replica",      "%s", name,
        "cause",        "%s", why,
        NULL
    );
}

/***************************************************************************
 *  A begin that no replica takes
 ***************************************************************************/
PRIVATE void refuse_begin(
    hgobj gobj,
    hgobj channel_gobj,
    const char *channel,
    const char *node,
    json_t *jn_frame,
    const char *why
)
{
    say_refused(gobj, channel, node, text_of(jn_frame, "replica"), why);
    answer(gobj, channel_gobj, json_pack("{s:s, s:s, s:I, s:s}",
        "cmd", "replica-refused",
        "replica", text_of(jn_frame, "replica"),
        "try", number_of(jn_frame, "try"),
        "msg", why
    ));
}

/***************************************************************************
 *  This machine has the place of that store: its yuno must know it
 ***************************************************************************/
PRIVATE void refuse_promoted(hgobj gobj, hgobj channel_gobj, const char *channel, replica_t *replica, json_t *jn_frame)
{
    char why[2*NAME_MAX + 200];
    snprintf(why, sizeof(why), "the replica of '%s' was promoted, and its store is another one now", replica->name);
    say_refused(gobj, channel, replica->node, replica->name, why);
    answer(gobj, channel_gobj, json_pack("{s:s, s:s, s:I, s:s, s:b}",
        "cmd", "replica-refused",
        "replica", replica->name,
        "try", number_of(jn_frame, "try"),
        "msg", why,
        "promoted", 1
    ));
}

/***************************************************************************
 *  The frames that it has for its node. Return FALSE: the link is not its link any
 *  more, because it closed under one of them, or because one refused the node
 ***************************************************************************/
PRIVATE BOOL send_frames(hgobj gobj, replica_t *replica)
{
    hgobj channel_gobj = replica->channel_gobj;
    json_t *jn_frame;
    while(replica->keeper && (jn_frame = tr2_replica_keeper_frame(replica->keeper))) {
        if(!channel_gobj) {
            JSON_DECREF(jn_frame)       // nobody hears it
            continue;
        }
        BOOL refused = strcmp(text_of(jn_frame, "cmd"), "replica-refused") == 0? TRUE: FALSE;
        if(refused) {
            say_refused(gobj, replica->channel, replica->node, replica->name, text_of(jn_frame, "msg"));
            leave_link(gobj, replica);
        }
        answer(gobj, channel_gobj, jn_frame);
        if(refused || replica->channel_gobj != channel_gobj) {
            return FALSE;
        }
    }
    return TRUE;
}

/***************************************************************************
 *  What it had until now is known
 ***************************************************************************/
PRIVATE void leave_link(hgobj gobj, replica_t *replica)
{
    json_int_t now = (json_int_t)time_in_seconds();
    know(gobj, replica->source, "seen_t", json_integer(now));
    if(replica->even) {
        know(gobj, replica->source, "whole_t", json_integer(now));
        replica->even = FALSE;
    }
    replica->channel_gobj = NULL;
    replica->channel[0] = 0;
}

/***************************************************************************
 *  Its link ends here, and its node can begin another one
 ***************************************************************************/
PRIVATE void refuse_link(hgobj gobj, replica_t *replica, const char *why)
{
    hgobj channel_gobj = replica->channel_gobj;
    if(!channel_gobj) {
        return;
    }
    say_refused(gobj, replica->channel, replica->node, replica->name, why);
    if(replica->keeper) {
        tr2_replica_keeper_no_link(replica->keeper);
    }
    leave_link(gobj, replica);
    answer(gobj, channel_gobj, json_pack("{s:s, s:s, s:I, s:s}",
        "cmd", "replica-refused",
        "replica", replica->name,
        "try", replica->try_number,
        "msg", why
    ));
}

/***************************************************************************
 *  What can be missing of a source: what was written after this time, in seconds
 ***************************************************************************/
PRIVATE json_int_t missing_since(hgobj gobj, const char *source, const replica_t *replica, json_int_t stored_ms)
{
    json_t *jn_source = known_source(gobj, source);
    json_int_t t = stored_ms/1000;
    if(!replica || !replica->channel_gobj) {
        json_int_t seen_t = number_of(jn_source, "seen_t");     // 0: it was not in the disk when this machine stopped
        t = seen_t > 0? MIN(t, seen_t): t;      // of the clock of its node, that can be ahead
    }
    t = MAX(t, number_of(jn_source, "whole_t"));
    if(t == 0) {
        t = number_of(jn_source, "first_t");    // nothing is here
    }
    return MIN(t, (json_int_t)time_in_seconds());
}

PRIVATE json_int_t expected_seconds(hgobj gobj, const char *node, const char *name)
{
    json_t *jn_names = json_object_get(gobj_read_json_attr(gobj, "expected_replicas"), node);
    return MAX(json_integer_value(json_object_get(jn_names, name)), 0);
}

/***************************************************************************
 *  The alert of a source that is late. Return the seconds until it is, -1: never
 ***************************************************************************/
PRIVATE json_int_t look_at_late(hgobj gobj, const char *node, const char *name, BOOL even, json_int_t since_t)
{
    char source[2*NAME_MAX + 2];
    json_int_t seconds = expected_seconds(gobj, node, name);
    if(seconds == 0) {
        return -1;
    }
    snprintf(source, sizeof(source), "%s/%s", node, name);
    json_int_t behind = even? 0: (json_int_t)time_in_seconds() - since_t;
    if(behind > seconds) {
        say_alert(gobj, TRUE, "replica_late", source, json_sprintf(
            "the replica of '%s' of the node '%s' can be without what was written in the last %d seconds, and %d is what was said",
            name, node, (int)behind, (int)seconds));
        return -1;
    }
    say_alert(gobj, FALSE, "replica_late", source, json_string("it is good again"));
    return even? -1: seconds - behind + 1;
}

PRIVATE void forget_alerts(hgobj gobj, const char *source, const char *why)
{
    say_alert(gobj, FALSE, "replica_late", source, json_string(why));
    say_alert(gobj, FALSE, "replica_failed", source, json_string(why));
    say_alert(gobj, FALSE, "replica_differs", source, json_string(why));
}

/***************************************************************************
 *  The timer comes in these milliseconds, or before
 ***************************************************************************/
PRIVATE void look_in(hgobj gobj, json_int_t ms)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    ms = MAX(ms, 10);
    uint64_t t_look = start_msectimer((uint64_t)ms);
    if(!priv->t_look || t_look < priv->t_look) {
        priv->t_look = t_look;
        set_timeout(priv->timer, ms);
    }
}

/***************************************************************************
 *  It goes on in these milliseconds, less than a second
 ***************************************************************************/
PRIVATE void rest(hgobj gobj, replica_t *replica, json_int_t ms)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica->rests = TRUE;
    uint64_t t_rest = start_msectimer((uint64_t)ms);
    if(!priv->t_rest || t_rest < priv->t_rest) {
        priv->t_rest = t_rest;
        set_timeout0(priv->timer0, ms);
    }
}

/***************************************************************************
 *  After something changed in it, or in its time
 ***************************************************************************/
PRIVATE void look_at_replica(hgobj gobj, replica_t *replica)
{
    char why[TR2_SHIP_WHY_SIZE];
    if(!replica->keeper && !replica->jn_promoted && test_msectimer(replica->t_open)) {
        if(gobj_trace_level(gobj) & TRACE_REPLICAS) {
            gobj_trace_msg(gobj, "replica %s is opened again", replica->source);
        }
        try_open(gobj, replica, why);   // Error already logged
    }
    if(replica->jn_promoted) {
        return;
    }
    json_t *jn_report = replica->keeper? tr2_replica_keeper_report(replica->keeper): json_incref(replica->jn_failed);
    json_int_t now = (json_int_t)time_in_seconds();
    json_int_t stored_t = number_of(jn_report, "t");
    BOOL even = (replica->keeper && replica->channel_gobj && is_true(jn_report, "even"))? TRUE: FALSE;
    if(even != replica->even) {
        know(gobj, replica->source, "whole_t", json_integer(now));
        replica->even = even;
        if(even && gobj_trace_level(gobj) & TRACE_REPLICAS) {
            gobj_trace_msg(gobj, "replica %s has all", replica->source);
        }
    }

    json_int_t undone_t = number_of(jn_report, "undone_t")/1000;
    if(undone_t > 0 && undone_t != number_of(known_source(gobj, replica->source), "undone_t")) {
        know(gobj, replica->source, "undone_files", json_integer(number_of(jn_report, "undone_files")));
        know(gobj, replica->source, "undone_records", json_integer(number_of(jn_report, "undone_records")));
        know(gobj, replica->source, "undone_bytes", json_integer(number_of(jn_report, "undone_bytes")));
        know(gobj, replica->source, "undone_t", json_integer(undone_t));
    }

    if(!replica->keeper || !empty_string(text_of(jn_report, "cause"))) {
        if(!replica->bad_since_t) {
            replica->bad_since_t = now;
            replica->bad_stored_t = stored_t;
        }
    } else if(replica->bad_since_t && (even || stored_t > replica->bad_stored_t)) {
        replica->bad_since_t = 0;
        replica->failures = 0;
    }
    if(replica->bad_since_t > now) {
        replica->bad_since_t = now;     // a clock that was set back
    }
    json_int_t left = replica->bad_since_t? replica->bad_since_t + FAILED_ALERT_S - now: -1;
    if(replica->bad_since_t && left <= 0) {
        say_alert(gobj, TRUE, "replica_failed", replica->source,
            json_sprintf("the replica of '%s' of the node '%s' is not good, and nothing repaired it: %s",
                replica->name, replica->node, text_of(jn_report, "cause")));
    } else if(!replica->bad_since_t) {
        say_alert(gobj, FALSE, "replica_failed", replica->source, json_string("it is good again"));
    } else {
        look_in(gobj, left*1000);
    }

    json_int_t late = look_at_late(gobj, replica->node, replica->name, even,
        missing_since(gobj, replica->source, replica, stored_t));
    if(late > 0) {
        look_in(gobj, late*1000);
    }
    if(!replica->keeper) {
        look_in(gobj, (json_int_t)replica->t_open - (json_int_t)time_in_milliseconds_monotonic());
    } else {
        json_int_t wait_ms = tr2_replica_keeper_wait_ms(replica->keeper);
        if(wait_ms == 0) {
            has_work(replica);
        } else if(wait_ms > 0 && wait_ms < 1000) {
            rest(gobj, replica, wait_ms);
        } else if(wait_ms > 0) {
            look_in(gobj, wait_ms);
        }
        look_at_check(gobj, replica, jn_report);
    }
    say_what_differs(gobj, replica);
    JSON_DECREF(jn_report)
}

/***************************************************************************
 *  What its last check found, also when it was before a restart
 ***************************************************************************/
PRIVATE void say_what_differs(hgobj gobj, replica_t *replica)
{
    json_t *jn_source = known_source(gobj, replica->source);
    json_int_t files = number_of(jn_source, "different_files");
    if(files <= 0) {
        say_alert(gobj, FALSE, "replica_differs", replica->source, json_string("its last check found nothing"));
        return;
    }
    const char *first = json_string_value(json_array_get(json_object_get(jn_source, "different"), 0));
    say_alert(gobj, TRUE, "replica_differs", replica->source, json_sprintf(
        "the replica of '%s' of the node '%s' has %d files or directories that are not as the ones of its store, "
        "and one of the two disks can be damaged. The first one: '%s'. See list-replicas",
        replica->name, replica->node, (int)files, first? first: ""));
}

/***************************************************************************
 *  The check of its bytes
 ***************************************************************************/
PRIVATE void check_ended(hgobj gobj, replica_t *replica, json_t *jn_checked)    // not owned
{
    const char *cause = text_of(jn_checked, "cause");
    replica->checking = FALSE;
    look_in(gobj, 0);       // another one can wait for this
    if(cause[0]) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "The check of a replica did not end: it is tried again later",
            "node",         "%s", replica->node,
            "replica",      "%s", replica->name,
            "cause",        "%s", cause,
            NULL
        );
        replica->t_check = start_msectimer(LOOK_S*1000);
        return;
    }
    if(gobj_trace_level(gobj) & TRACE_REPLICAS) {
        gobj_trace_json(gobj, jn_checked, "replica %s checked", replica->source);
    }
    const char *fields[] = {"different_files", "different", "changing_files"};
    for(size_t i = 0; i < ARRAY_SIZE(fields); i++) {
        know(gobj, replica->source, fields[i], json_incref(json_object_get(jn_checked, fields[i])));
    }
    know(gobj, replica->source, "checked_t", json_integer((json_int_t)time_in_seconds()));
    replica->t_check = 0;
    replica->check_asked = (is_true(jn_checked, "repair") && number_of(jn_checked, "different_files") > 0)? TRUE: FALSE;
    replica->repair_asked = FALSE;
    save_sources(gobj);     // Error already logged
}

PRIVATE BOOL is_check_due(hgobj gobj, replica_t *replica)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(replica->check_asked) {
        return TRUE;
    }
    json_t *jn_source = known_source(gobj, replica->source);
    json_int_t since_t = MAX(number_of(jn_source, "checked_t"), number_of(jn_source, "first_t"));
    return (priv->check_days > 0 && (json_int_t)time_in_seconds() - since_t >= priv->check_days*DAY_S)? TRUE: FALSE;
}

PRIVATE void look_at_check(hgobj gobj, replica_t *replica, json_t *jn_report)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_checked = tr2_replica_keeper_checked(replica->keeper);
    if(jn_checked) {
        check_ended(gobj, replica, jn_checked);
        JSON_DECREF(jn_checked)
    } else if(replica->checking && !json_is_object(json_object_get(jn_report, "check"))) {
        replica->checking = FALSE;      // a base came: it begins again
    }
    if(replica->checking || replica->promoting || !replica->channel_gobj || !is_check_due(gobj, replica) ||
            (replica->t_check && !test_msectimer(replica->t_check))) {
        return;
    }
    replica_t *other = dl_first(&priv->dl_replicas);
    while(other && !(other->checking && other->channel_gobj)) {     // one with no link waits for it
        other = dl_next(other);
    }
    if(other) {
        return;
    }
    int ret = tr2_replica_keeper_check(replica->keeper, replica->repair_asked);
    if(ret > 0) {
        replica->checking = TRUE;
        has_work(replica);
    } else if(ret < 0) {
        replica->t_check = start_msectimer(LOOK_S*1000);    // Error already logged
    }
}

/***************************************************************************
 *  All of them, and the ones that are expected and never came
 ***************************************************************************/
PRIVATE void look_at_all(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->t_look = 0;
    if(!priv->t_save || test_msectimer(priv->t_save)) {
        save_sources(gobj);     // Error already logged
    }
    look_in(gobj, LOOK_S*1000);
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        look_at_replica(gobj, replica);
        replica = dl_next(replica);
    }
    const char *node; json_t *jn_names;
    json_object_foreach(gobj_read_json_attr(gobj, "expected_replicas"), node, jn_names) {
        const char *name; json_t *jn_seconds;
        json_object_foreach(jn_names, name, jn_seconds) {
            char source[2*NAME_MAX + 2];
            snprintf(source, sizeof(source), "%s/%s", node, name);
            if(json_integer_value(jn_seconds) > 0 && !replica_of_source(gobj, node, name)) {
                json_int_t late = look_at_late(gobj, node, name, FALSE, missing_since(gobj, source, NULL, 0));
                if(late > 0) {
                    look_in(gobj, late*1000);
                }
            }
        }
    }
}

/***************************************************************************
 *  "replica-begin"
 ***************************************************************************/
PRIVATE void on_begin(hgobj gobj, hgobj channel_gobj, const char *channel, const char *node, json_t *jn_frame)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char why[TR2_SHIP_WHY_SIZE];
    char path[PATH_MAX];
    const char *name = text_of(jn_frame, "replica");
    const char *node_uuid = text_of(jn_frame, "node_uuid");
    if(!is_plain_name(name)) {
        refuse_begin(gobj, channel_gobj, channel, node, jn_frame, "its name is not one");
        return;
    }
    if(strlen(node_uuid) > NAME_MAX) {
        refuse_begin(gobj, channel_gobj, channel, node, jn_frame, "its node_uuid is too long");
        return;
    }
    replica_t *replica = replica_of_source(gobj, node, name);
    if(replica && replica->channel_gobj && strcmp(replica->channel, channel) != 0) {
        if(strcmp(node_uuid, text_of(known_source(gobj, replica->source), "node_uuid")) != 0) {
            refuse_begin(gobj, channel_gobj, channel, node, jn_frame,
                "another machine with the name of this node brings the same replica");
            return;
        }
        if(!test_msectimer((uint64_t)number_of(priv->jn_channels, replica->channel))) {
            refuse_begin(gobj, channel_gobj, channel, node, jn_frame, "another channel brings the same replica");
            return;
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "A channel with no frames for stale_session_timeout is dropped: another one of its machine brings the same replica",
            "source",       "%s", replica->source,
            "channel",      "%s", channel,
            "stale_channel","%s", replica->channel,
            NULL
        );
        gobj_send_event(replica->channel_gobj, EV_DROP, 0, gobj);   // its replicas have no link after it
        if(replica->channel_gobj) {
            tr2_replica_keeper_no_link(replica->keeper);
            leave_link(gobj, replica);
        }
    }
    BOOL is_new = replica? FALSE: TRUE;
    if(!replica) {
        replica = add_replica(gobj, node, name, why);
    } else if(!replica->keeper && !replica->jn_promoted) {
        try_open(gobj, replica, why);
    }
    if(replica && replica->jn_promoted) {
        refuse_promoted(gobj, channel_gobj, channel, replica, jn_frame);
        return;
    }
    if(!replica || !replica->keeper || replica->promoting) {
        refuse_begin(gobj, channel_gobj, channel, node, jn_frame,
            replica && replica->promoting? "its promotion is on": why);
        if(replica && is_new) {
            remove_replica(gobj, replica);
        }
        return;
    }
    if(replica->even) {
        leave_link(gobj, replica);      // it begins again in the same link
    }
    replica->channel_gobj = channel_gobj;
    replica->try_number = number_of(jn_frame, "try");
    snprintf(replica->channel, sizeof(replica->channel), "%s", channel);
    if(gobj_trace_level(gobj) & TRACE_REPLICAS) {
        gobj_trace_msg(gobj, "replica %s begins", replica->source);
    }
    if(tr2_replica_keeper_take(replica->keeper, jn_frame, NULL, 0) < 0) {
        send_frames(gobj, replica);     // it has the one that refuses it
        if(!build_path(path, sizeof(path), priv->replicas_directory, node, name, NULL) || !is_directory(path)) {
            forget_alerts(gobj, replica->source, "nothing of it is here");
            json_object_del(priv->jn_sources, replica->source);
            remove_replica(gobj, replica);
            return;
        }
    } else if(strcmp(node_uuid, text_of(known_source(gobj, replica->source), "node_uuid")) != 0) {
        know(gobj, replica->source, "node_uuid", json_string(node_uuid));
    }
    has_work(replica);
}

/***************************************************************************
 *  Its disk, or this machine. It said it to its node
 ***************************************************************************/
PRIVATE void replica_failed(hgobj gobj, replica_t *replica)
{
    BOOL own_fault = FALSE;
    BOOL no_space = FALSE;
    const char *why = tr2_replica_keeper_why(replica->keeper, &own_fault, &no_space);
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "A replica cannot be kept here: it is tried again later",
        "node",         "%s", replica->node,
        "replica",      "%s", replica->name,
        "cause",        "%s", why,
        NULL
    );
    if(replica->channel_gobj) {
        leave_link(gobj, replica);
    }
    JSON_DECREF(replica->jn_failed)
    replica->jn_failed = tr2_replica_keeper_report(replica->keeper);
    tr2_close_replica_keeper(replica->keeper);
    replica->keeper = NULL;
    replica->checking = FALSE;
    replica->ready = FALSE;
    json_int_t seconds = REOPEN_S;
    for(int i = 0; i < replica->failures && seconds < MAX_REOPEN_S; i++) {
        seconds *= 2;
    }
    replica->failures++;
    replica->t_open = start_msectimer((uint64_t)MIN(seconds, MAX_REOPEN_S)*1000);
}

/***************************************************************************
 *  A slice of a replica
 ***************************************************************************/
PRIVATE void work_replica(hgobj gobj, replica_t *replica)
{
    replica->ready = FALSE;
    tr2_ship_t ret = tr2_replica_keeper_step(replica->keeper, SLICE_MS);
    send_frames(gobj, replica);
    if(ret == TR2_SHIP_FAILED) {
        replica_failed(gobj, replica);
    } else if(ret == TR2_SHIP_BUSY) {
        has_work(replica);
    }
    look_at_replica(gobj, replica);
}





                    /***************************
                     *      The promotion
                     ***************************/




/***************************************************************************
 *  "<name>,<name>" or "*": a list with each one once, yours
 ***************************************************************************/
PRIVATE void add_name(json_t *jn_names, const char *name)
{
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        if(strcmp(json_string_value(jn_name), name) == 0) {
            return;
        }
    }
    json_array_append_new(jn_names, json_string(name));
}

PRIVATE json_t *names_to_promote(hgobj gobj, const char *node, const char *names)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_names = json_array();
    if(strcmp(names, "*") == 0) {
        replica_t *replica = dl_first(&priv->dl_replicas);
        while(replica) {
            if(strcmp(replica->node, node) == 0 && !replica->jn_promoted) {
                add_name(jn_names, replica->name);
            }
            replica = dl_next(replica);
        }
        return jn_names;
    }
    if(replica_of_source(gobj, node, names)) {
        add_name(jn_names, names);      // with a blank or a comma in it
        return jn_names;
    }
    int n = 0;
    const char **list = split2(names, ", ", &n);
    for(int i = 0; i < n; i++) {
        add_name(jn_names, list[i]);
    }
    split_free2(list);
    return jn_names;
}

/***************************************************************************
 *  A row for each one, for tr2_look_at_promotion() and tr2_promote_replicas(), yours
 ***************************************************************************/
PRIVATE json_t *promotion_rows(hgobj gobj, const char *node, json_t *jn_names)
{
    json_t *jn_paths = json_object_get(gobj_read_json_attr(gobj, "promoted_directories"), node);
    json_t *jn_rows = json_array();
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        replica_t *replica = replica_of_source(gobj, node, name);
        json_t *jn_report = (replica && replica->keeper)? tr2_replica_keeper_report(replica->keeper): NULL;
        BOOL encrypted = is_true(jn_report, "encrypted");
        const char *cause = text_of(jn_report, "cause");
        if(!replica) {
            cause = "there is no such replica";
        } else if(replica->jn_promoted) {
            cause = "it is promoted already";
        } else if(!replica->keeper) {
            cause = text_of(replica->jn_failed, "cause");
            cause = cause[0]? cause: "it failed";
        } else if(!cause[0] && !text_of(jn_report, "tree")[0]) {
            cause = "its first base did not arrive whole";
        }
        json_int_t since_t = replica? missing_since(gobj, replica->source, replica, number_of(jn_report, "t")): 0;
        json_array_append_new(jn_rows, json_pack(
            "{s:s, s:s, s:s, s:s, s:s, s:I, s:I, s:I, s:I, s:b, s:s, s:s}",
            "node", node,
            "name", name,
            "origin", text_of(jn_report, "origin"),
            "path", text_of(jn_report, "tree"),
            "promoted_path", text_of(jn_paths, name),
            "t", number_of(jn_report, "t"),
            "epoch", number_of(jn_report, "epoch"),
            "round", number_of(jn_report, "round"),
            "behind_s", (!replica || replica->even)? 0: (json_int_t)time_in_seconds() - since_t,
            "encrypted", encrypted,
            "warning", (replica && replica->channel_gobj)?
                (encrypted? "its node is connected: its yuno must be stopped. It is encrypted: it needs its file of keys":
                    "its node is connected: its yuno must be stopped"):
                (encrypted? "it is encrypted: it needs its file of keys": ""),
            "cause", cause
        ));
        JSON_DECREF(jn_report)
    }
    return jn_rows;
}

/***************************************************************************
 *  They take no more rounds, and go to their last instant
 ***************************************************************************/
PRIVATE void begin_promotion(hgobj gobj, const char *node, json_t *jn_names)    // not owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->jn_promotion = json_pack("{s:s, s:O}", "node", node, "names", jn_names);
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        replica_t *replica = replica_of_source(gobj, node, json_string_value(jn_name));
        if(replica && replica->keeper) {
            replica->promoting = TRUE;
            know_promotion_cause(gobj, node, replica->name, "");
            refuse_link(gobj, replica, "its promotion is on");
            tr2_replica_keeper_finish(replica->keeper);
            has_work(replica);
        }
    }
}

/***************************************************************************
 *  Why the last promotion that was asked for was not done, for list-replicas. "": it is not known,
 *  or it was done
 ***************************************************************************/
PRIVATE void know_promotion_cause(hgobj gobj, const char *node, const char *name, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char source[2*NAME_MAX + 2];
    snprintf(source, sizeof(source), "%s/%s", node, name);
    if(cause[0]) {
        json_object_set_new(priv->jn_promotion_causes, source, json_string(cause));
    } else {
        json_object_del(priv->jn_promotion_causes, source);
    }
}

/***************************************************************************
 *  The promotion of a node that was cut in the middle, now or before a restart: it ends, or it is
 *  undone. The replicas of the node that waited for it are opened in the next look. Return 1: one
 *  ended or was undone, 0: there was none, -1: it is still cut (logged), with `why`
 ***************************************************************************/
PRIVATE int settle_promotion(hgobj gobj, const char *node, const char *node_directory, char *why)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_names = json_array();
    int ret = tr2_go_on_with_promotion(gobj, node_directory, jn_names, why);
    if(ret >= 0 && json_array_size(jn_names) > 0) {
        BOOL changed = FALSE;   // with a list that cannot be removed, the same promotion ends in each look
        size_t idx; json_t *jn_name;
        json_array_foreach(jn_names, idx, jn_name) {
            const replica_t *named = replica_of_source(gobj, node, json_string_value(jn_name));
            changed = (named && !named->jn_promoted)? TRUE: changed;
            know_promotion_cause(gobj, node, json_string_value(jn_name), why);
        }
        replica_t *replica = changed? dl_first(&priv->dl_replicas): NULL;
        while(replica) {
            if(strcmp(replica->node, node) == 0 && !replica->keeper && !replica->jn_promoted) {
                replica->t_open = start_msectimer(0);
            }
            replica = dl_next(replica);
        }
        if(changed) {
            look_in(gobj, 0);
        }
        ret = 1;
    }
    JSON_DECREF(jn_names)
    return ret;
}

/***************************************************************************
 *  Before a command that changes replicas of a node: the ones that waited are open now.
 *  `jn_ended` (not owned, or NULL) gets the ones that are promoted now, and before they were not
 ***************************************************************************/
PRIVATE int settle_promotion_now(hgobj gobj, const char *node, json_t *jn_ended, char *why)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char node_directory[PATH_MAX];
    char cause[TR2_SHIP_WHY_SIZE];
    if(!build_path(node_directory, sizeof(node_directory), priv->replicas_directory, node, NULL)) {
        snprintf(why, TR2_SHIP_WHY_SIZE, "the path of its replicas is too long");
        return -1;  // Error already logged
    }
    int ret = settle_promotion(gobj, node, node_directory, why);
    replica_t *replica = ret > 0? dl_first(&priv->dl_replicas): NULL;
    while(replica) {
        if(strcmp(replica->node, node) == 0 && !replica->keeper && !replica->jn_promoted) {
            try_open(gobj, replica, cause);     // Error already logged
            if(jn_ended && replica->jn_promoted) {
                json_array_append_new(jn_ended, json_string(replica->name));
            }
        }
        replica = dl_next(replica);
    }
    return ret;
}

/***************************************************************************
 *  Done, or not: with no promotion they go on as before
 ***************************************************************************/
PRIVATE void end_promotion(hgobj gobj, const char *why)     // NULL: it is done
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char cause[TR2_SHIP_WHY_SIZE];
    json_t *jn_promotion = priv->jn_promotion;
    priv->jn_promotion = NULL;
    const char *node = text_of(jn_promotion, "node");
    size_t idx; json_t *jn_name;
    json_array_foreach(json_object_get(jn_promotion, "names"), idx, jn_name) {
        know_promotion_cause(gobj, node, json_string_value(jn_name), why? why: "");     // the first open can know more
    }
    json_array_foreach(json_object_get(jn_promotion, "names"), idx, jn_name) {
        replica_t *replica = replica_of_source(gobj, node, json_string_value(jn_name));
        if(!replica) {
            continue;   // all of them are there while they are promoted
        }
        replica->promoting = FALSE;
        if(!replica->jn_failed) {
            tr2_close_replica_keeper(replica->keeper);
            replica->keeper = NULL;
            try_open(gobj, replica, cause);     // Error already logged
        }
        look_at_replica(gobj, replica);
    }
    JSON_DECREF(jn_promotion)
}

/***************************************************************************
 *  After each slice: when all of them are in their last instant, the renames
 ***************************************************************************/
PRIVATE void go_on_with_promotion(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char why[TR2_SHIP_WHY_SIZE] = "";
    char node_directory[PATH_MAX];
    BOOL waits = FALSE;
    const char *node = text_of(priv->jn_promotion, "node");
    json_t *jn_rows = promotion_rows(gobj, node, json_object_get(priv->jn_promotion, "names"));
    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        replica_t *replica = replica_of_source(gobj, node, text_of(jn_row, "name"));
        if(!why[0] && text_of(jn_row, "cause")[0]) {
            join_cause(why, text_of(jn_row, "name"), text_of(jn_row, "cause"));
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "The replicas are not promoted: nothing changed",
                "node",         "%s", node,
                "cause",        "%s", why,
                NULL
            );
        } else if(replica && replica->keeper && !tr2_replica_keeper_is_finished(replica->keeper)) {
            waits = TRUE;
        }
    }
    if(!why[0] && waits) {
        JSON_DECREF(jn_rows)
        return;
    }
    int ret = why[0]? -1: 0;
    if(ret == 0) {
        json_array_foreach(jn_rows, idx, jn_row) {
            replica_t *replica = replica_of_source(gobj, node, text_of(jn_row, "name"));
            tr2_close_replica_keeper(replica->keeper);
            replica->keeper = NULL;
        }
        ret = build_path(node_directory, sizeof(node_directory), priv->replicas_directory, node, NULL)?
            tr2_promote_replicas(gobj, node_directory, jn_rows, why): -1;   // Error already logged
    }
    JSON_DECREF(jn_rows)
    end_promotion(gobj, ret < 0? why: NULL);
}

/***************************************************************************
 *  What is left of a promoted replica, <node>/<name>, or of the deleted ones, <node>
 ***************************************************************************/
PRIVATE void queue_removal(hgobj gobj, const char *node, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_append_new(priv->jn_removals, json_pack("{s:s, s:s}", "node", node, "name", name));
    post_step(gobj);
}

/***************************************************************************
 *  A slice. Return FALSE: nothing is left
 ***************************************************************************/
PRIVATE BOOL remove_what_is_left(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->removal && json_array_size(priv->jn_removals) > 0) {
        json_t *jn_removal = json_incref(json_array_get(priv->jn_removals, 0));
        json_array_remove(priv->jn_removals, 0);
        char directory[PATH_MAX];
        if(build_path(directory, sizeof(directory), priv->replicas_directory, text_of(jn_removal, "node"), NULL)) {
            priv->removal = tr2_open_removal(gobj, directory, text_of(jn_removal, "name"));  // Error already logged
        }
        JSON_DECREF(jn_removal)
    }
    if(priv->removal && tr2_removal_step(priv->removal, SLICE_MS) != TR2_SHIP_BUSY) {
        tr2_close_removal(priv->removal);       // Error already logged
        priv->removal = NULL;
    }
    return (priv->removal || json_array_size(priv->jn_removals) > 0)? TRUE: FALSE;
}




                    /***************************
                     *      The list
                     ***************************/




/***************************************************************************
 *  By node and name
 ***************************************************************************/
PRIVATE int cmp_rows(const void *a, const void *b)
{
    json_t *ja = *(json_t **)a;
    json_t *jb = *(json_t **)b;
    int ret = strcmp(text_of(ja, "node"), text_of(jb, "node"));
    return ret? ret: strcmp(text_of(ja, "name"), text_of(jb, "name"));
}

PRIVATE json_t *sort_rows(json_t *jn_rows)  // owned, return is yours
{
    size_t n = json_array_size(jn_rows);
    json_t **items = n > 1? GBMEM_MALLOC(n * sizeof(json_t *)): NULL;
    if(!items) {
        return jn_rows;     // Error already logged: they are not in order
    }
    for(size_t i = 0; i < n; i++) {
        items[i] = json_array_get(jn_rows, i);
    }
    qsort(items, n, sizeof(json_t *), cmp_rows);
    json_t *jn_sorted = json_array();
    for(size_t i = 0; i < n; i++) {
        json_array_append(jn_sorted, items[i]);
    }
    GBMEM_FREE(items)
    JSON_DECREF(jn_rows)
    return jn_sorted;
}

/***************************************************************************
 *  The "cause" of a report, in one word for a program
 ***************************************************************************/
PRIVATE const char *code_of_cause(json_t *jn_report)
{
    if(is_true(jn_report, "no_space")) {
        return "no_space";
    }
    return strcmp(text_of(jn_report, "state"), "failed") == 0? "failed": "broken";
}

/***************************************************************************
 *  A row of list-replicas. `replica` NULL: it is expected, and it never came
 ***************************************************************************/
PRIVATE json_t *build_row(hgobj gobj, const char *node, const char *name, replica_t *replica)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char source[2*NAME_MAX + 2];
    snprintf(source, sizeof(source), "%s/%s", node, name);
    json_t *jn_source = known_source(gobj, source);
    json_t *jn_report = NULL;
    if(replica) {
        jn_report = replica->keeper? tr2_replica_keeper_report(replica->keeper): json_incref(replica->jn_failed);
    }
    json_t *jn_base = json_object_get(jn_report, "base");
    json_int_t now = (json_int_t)time_in_seconds();
    json_int_t since_t = missing_since(gobj, source, replica, number_of(jn_report, "t"));
    json_int_t behind = (replica && replica->even)? 0: now - since_t;
    json_int_t seconds = expected_seconds(gobj, node, name);
    BOOL has_link = (replica && replica->channel_gobj)? TRUE: FALSE;

    const char *state = text_of(jn_report, "state");
    const char *cause = text_of(jn_report, "cause");
    const char *cause_code = cause[0]? code_of_cause(jn_report): "";
    if(replica && replica->jn_promoted) {
        state = "promoted";
        cause = "";
        cause_code = "";
        behind = 0;
        jn_report = json_incref(replica->jn_promoted);
    } else if(replica && replica->promoting) {
        state = "promoting";
    } else if(!replica) {
        state = "missing";
        cause = "its node never brought it";
        cause_code = "never_came";
    } else if(!replica->keeper || (!has_link && cause[0])) {
        state = "failed";
        cause_code = cause_code[0]? cause_code: "failed";
    } else if(!has_link) {
        state = "no-link";
        cause = "its node is not connected";
        cause_code = "not_connected";
    } else if(strcmp(state, "following") != 0) {
        state = "base";
        cause_code = cause[0]? cause_code: "base";
        cause = cause[0]? cause: "its base is on its way";
    }
    json_t *jn_row = json_pack(
        "{s:s, s:s, s:s, s:s, s:s, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:s, s:b, s:s, s:I, s:b, s:s, s:s}",
        "node", node,
        "node_uuid", text_of(jn_source, "node_uuid"),
        "name", name,
        "origin", text_of(jn_report, "origin"),
        "state", state,
        "t", number_of(jn_report, "t")/1000,
        "behind_s", behind,
        "seen_t", has_link? now: number_of(jn_source, "seen_t"),
        "epoch", number_of(jn_report, "epoch"),
        "round", number_of(jn_report, "round"),
        "files_left", MAX(number_of(jn_base, "files") - number_of(jn_base, "files_here"), 0),
        "bytes_left", MAX(number_of(jn_base, "bytes") - number_of(jn_base, "bytes_here"), 0),
        "path", text_of(jn_report, "tree"),
        "encrypted", is_true(jn_report, "encrypted"),
        "min_read_version", text_of(jn_report, "min_read_version"),
        "expected_seconds", seconds,
        "late", seconds > 0 && behind > seconds,
        "cause", cause,
        "cause_code", cause_code
    );
    const char *check = !replica || replica->jn_promoted || number_of(jn_source, "checked_t") == 0? "":
        number_of(jn_source, "different_files") > 0? "differs": "ok";
    if(replica && replica->keeper && (replica->checking || is_check_due(gobj, replica))) {
        check = (replica->checking && has_link)? "checking": "waits";
    }
    json_t *jn_different = json_object_get(jn_source, "different");
    json_object_set_new(jn_row, "check", json_string(check));
    json_object_set_new(jn_row, "checked_t", json_integer(number_of(jn_source, "checked_t")));
    json_object_set_new(jn_row, "different_files", json_integer(number_of(jn_source, "different_files")));
    json_object_set_new(jn_row, "different", json_is_array(jn_different)? json_incref(jn_different): json_array());
    json_object_set_new(jn_row, "changing_files", json_integer(number_of(jn_source, "changing_files")));
    json_object_set_new(jn_row, "undone_files", json_integer(number_of(jn_source, "undone_files")));
    json_object_set_new(jn_row, "undone_records", json_integer(number_of(jn_source, "undone_records")));
    json_object_set_new(jn_row, "undone_bytes", json_integer(number_of(jn_source, "undone_bytes")));
    json_object_set_new(jn_row, "undone_t", json_integer(number_of(jn_source, "undone_t")));
    json_object_set_new(jn_row, "promoted_path", json_string(text_of(jn_report, "promoted_path")));
    json_object_set_new(jn_row, "promoted_t", json_integer(number_of(jn_report, "promoted_t")));
    json_object_set_new(jn_row, "promotion_cause", json_string(text_of(priv->jn_promotion_causes, source)));
    JSON_DECREF(jn_report)
    return jn_row;
}

/***************************************************************************
 *  The rows of list-replicas, yours. Of a node and of a name, "" all of them
 ***************************************************************************/
PRIVATE BOOL is_asked(const char *node, const char *name, const char *of_node, const char *of_name)
{
    return ((!of_node[0] || strcmp(of_node, node) == 0) && (!of_name[0] || strcmp(of_name, name) == 0))? TRUE: FALSE;
}

PRIVATE json_t *list_rows(hgobj gobj, const char *of_node, const char *of_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_rows = json_array();
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        if(is_asked(replica->node, replica->name, of_node, of_name)) {
            json_array_append_new(jn_rows, build_row(gobj, replica->node, replica->name, replica));
        }
        replica = dl_next(replica);
    }
    const char *node; json_t *jn_names;
    json_object_foreach(gobj_read_json_attr(gobj, "expected_replicas"), node, jn_names) {
        const char *name; json_t *jn_seconds;
        json_object_foreach(jn_names, name, jn_seconds) {
            if(json_integer_value(jn_seconds) > 0 && is_asked(node, name, of_node, of_name) &&
                    !replica_of_source(gobj, node, name)) {
                json_array_append_new(jn_rows, build_row(gobj, node, name, NULL));
            }
        }
    }
    return sort_rows(jn_rows);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A frame of a replica_sender, the words of a peer
 ***************************************************************************/
PRIVATE int ac_replica_frame(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    const char *channel = kw_get_str(gobj, kw, "__temp__`channel", "", KW_REQUIRED);
    const char *node = kw_get_str(gobj, kw, "node", "", 0);
    const char *refused = kw_get_str(gobj, kw, "refused", "", 0);
    json_t *jn_frame = kw_get_dict(gobj, kw, "frame", 0, KW_REQUIRED);
    gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    BOOL is_begin = strcmp(text_of(jn_frame, "cmd"), "replica-begin") == 0? TRUE: FALSE;
    if(strlen(text_of(jn_frame, "replica")) > NAME_MAX) {
        json_object_set_new(jn_frame, "replica", json_string(""));      // no replica has that name
    }
    if(!gobj_is_playing(gobj) || refused[0] || strlen(channel) > NAME_MAX) {
        refuse_begin(gobj, channel_gobj, channel, node, jn_frame,
            refused[0]? refused: "the keeper is not playing");
        KW_DECREF(kw)
        return 0;
    }

    json_object_set_new(priv->jn_channels, channel, json_integer(
        priv->stale_session_timeout > 0? (json_int_t)start_msectimer((uint64_t)priv->stale_session_timeout): 0));
    replica_t *replica = is_begin? NULL: replica_of_channel(gobj, channel, text_of(jn_frame, "replica"));
    if(is_begin) {
        on_begin(gobj, channel_gobj, channel, node, jn_frame);
    } else if(replica) {
        tr2_replica_keeper_take(
            replica->keeper,
            jn_frame,
            gbuf? gbuffer_cur_rd_pointer(gbuf): NULL,
            gbuf? gbuffer_leftbytes(gbuf): 0
        );      // refused: the next step sends the frame that says it
        has_work(replica);
    } else if(gobj_trace_level(gobj) & TRACE_REPLICAS) {
        // the frames that were on their way when it was refused
        gobj_trace_msg(gobj, "frame of a replica with no link: %s/%s", node, text_of(jn_frame, "replica"));
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  What arrived whole stays
 ***************************************************************************/
PRIVATE int ac_channel_closed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *channel = kw_get_str(gobj, kw, "channel", "", KW_REQUIRED);
    int replicas = 0;
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        if(replica->channel_gobj && strcmp(replica->channel, channel) == 0) {
            if(replica->keeper) {
                tr2_replica_keeper_no_link(replica->keeper);
            }
            leave_link(gobj, replica);
            has_work(replica);
            replicas++;
        }
        replica = dl_next(replica);
    }
    json_object_del(priv->jn_channels, channel);
    if(replicas > 0) {
        if(gobj_trace_level(gobj) & TRACE_REPLICAS) {
            gobj_trace_msg(gobj, "channel %s closed, with %d replicas", channel, replicas);
        }
        save_sources(gobj);     // Error already logged
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  One replica in each turn of the loop, the ones with work in their order
 ***************************************************************************/
PRIVATE int ac_keep_replicas_step(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step_posted = FALSE;
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica && !(replica->ready && replica->keeper)) {
        replica = dl_next(replica);
    }
    if(replica) {
        dl_delete(&priv->dl_replicas, replica, NULL);
        dl_add(&priv->dl_replicas, replica);
        work_replica(gobj, replica);
        if(priv->jn_promotion) {
            go_on_with_promotion(gobj);
        }
        replica = dl_first(&priv->dl_replicas);
        while(replica && !(replica->ready && replica->keeper)) {
            replica = dl_next(replica);
        }
        if(replica) {
            post_step(gobj);
        }
    }
    if(remove_what_is_left(gobj)) {
        post_step(gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_playing(gobj)) {
        if(src == priv->timer0) {
            priv->t_rest = 0;
            replica_t *replica = dl_first(&priv->dl_replicas);
            while(replica) {
                if(replica->rests) {
                    replica->rests = FALSE;
                    has_work(replica);
                }
                replica = dl_next(replica);
            }
        } else {
            look_at_all(gobj);
        }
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
GOBJ_DEFINE_GCLASS(C_REPLICA_KEEPER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_REPLICA_FRAME);
GOBJ_DEFINE_EVENT(EV_REPLICA_CHANNEL_CLOSED);
GOBJ_DEFINE_EVENT(EV_REPLICA_ANSWER);
GOBJ_DEFINE_EVENT(EV_KEEP_REPLICAS_STEP);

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
        {EV_REPLICA_FRAME,          ac_replica_frame,       0},
        {EV_KEEP_REPLICAS_STEP,     ac_keep_replicas_step,  0},
        {EV_TIMEOUT,                ac_timeout,             0},
        {EV_STOPPED,                0,                      0},     // timer0: nothing waits for it
        {EV_REPLICA_CHANNEL_CLOSED, ac_channel_closed,      0},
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
        {EV_REPLICA_FRAME,          0},
        {EV_REPLICA_CHANNEL_CLOSED, 0},
        {EV_REPLICA_ANSWER,         EVF_OUTPUT_EVENT},
        {EV_KEEP_REPLICAS_STEP,     0},
        {EV_TIMEOUT,                0},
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
PUBLIC int register_c_replica_keeper(void)
{
    return create_gclass(C_REPLICA_KEEPER);
}
