/***********************************************************************
 *          c_replica_sender.c
 *          Replica_sender GClass.
 *
 *          Send what changes in the stores of this node to the keeper of their
 *          replicas
 *
 *          The design is DESIGN-live-replica.md, in timeranger2. How a journal
 *          is read, what goes in each frame and what the keeper answers are in
 *          tr2_replica.h. Here are the stores, the link, and the times.
 *
 *          A store with a replica is a directory <journal_directory>/<database>/
 *          with the journal that its C_TRANGER writes. They are found in each
 *          one of `journal_directories`, not configured. A round of a journal
 *          makes <journal_directory>/.ready/<database> again, and this gclass
 *          watches that ONE directory (C_FS). The name of the replica in the
 *          keeper is the one of its directory, after the `prefix` of its
 *          journal_directory and a dot when it has one.
 *
 *          All the stores go by one link of their own (`output_service`:
 *          C_IOGATE -> C_CHANNEL -> C_PROT_TCP4H -> C_TCP), one frame of each
 *          one in its turn: the base of a large store does not stop the rounds
 *          of the others. Each one has its `window`.
 *
 *          Nothing is remembered on the disk of what the keeper has: it says
 *          it when the link opens.
 *
 *          A store that fails waits for `retry_period`, twice as much each
 *          time, MAX_RETRY_S at most, and the others go on. A link that closes
 *          is not a failure.
 *
 *          `since_t` of a store: from then on, what it wrote can be missing in
 *          the keeper. It is the time when this side saw a round and the keeper
 *          had all the ones before, or the last instant of the keeper when that
 *          is later. At its start this yuno does not know what the keeper has:
 *          it counts from the start.
 *
 *          The alerts: `replica_behind`, with a `since_t` older than
 *          `replica_alert_after`. `replica_promoted`: the keeper does not take
 *          the rounds any more, because its replica has the place of the store.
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
#include <tr2_journal.h>

#include "c_replica_sender.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SLICE_MS            5
#define MAX_RETRY_S         (10*60)
#define LOOK_MS             (10*60*1000)    // a store with no mark can be new, or not there any more, or its watch is gone
#define MIN_CHUNK_SIZE      4096

/***************************************************************************
 *              Structures
 ***************************************************************************/
typedef struct {
    DL_ITEM_FIELDS

    char journal[PATH_MAX];         // <journal_directory>/<database>
    char database[NAME_MAX + 1];
    char name[2*NAME_MAX + 2];      // in the keeper
    BOOL misconfigured;             // it does not go, `cause` says why

    tr2_replica_sender_t *sender;   // NULL: no link, or it waits after a failure
    BOOL ready;                     // it has work for a turn
    BOOL even;                      // the keeper has all, as far as this side knows
    uint64_t t_answer;              // msectimer: the keeper has to say something before
    uint64_t t_retry;               // msectimer
    int failures;
    char cause[TR2_SHIP_WHY_SIZE + 80];

    json_int_t since_t;             // seconds, 0: nothing is missing in the keeper
    json_int_t stored_t;            // the last instant of the keeper, milliseconds. 0: not known
    BOOL behind;                    // the alerts that were said
    BOOL promoted;
} replica_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void look_at_journals(hgobj gobj);
PRIVATE void look_at_times(hgobj gobj);
PRIVATE void open_replica(hgobj gobj, replica_t *replica);
PRIVATE void end_replica(replica_t *replica);
PRIVATE void end_all_replicas(hgobj gobj);
PRIVATE void remove_replica(hgobj gobj, replica_t *replica);
PRIVATE void add_journal_directory(hgobj gobj, json_t *jn_directory);
PRIVATE void stop_watchers(hgobj gobj);
PRIVATE void wait_answer(hgobj gobj, replica_t *replica);
PRIVATE void say_alert(hgobj gobj, BOOL on, BOOL *said, const char *why, const char *id, json_t *jn_detail);
PRIVATE json_t *replica_row(hgobj gobj, replica_t *replica);
PRIVATE const char *text_of(json_t *jn, const char *field);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_authzs(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_replicated(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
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
SDATACM2 (DTP_SCHEMA,   "list-replicated",  SDF_AUTHZ_X,        0,              0,              cmd_list_replicated,"The stores of this node with a journal, and what their replicas do not have yet"),
SDATACM2 (DTP_SCHEMA,   "rescan",           SDF_AUTHZ_X,        0,              0,              cmd_rescan,     "Look for new journals, and try now the replicas that failed and wait"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_LIST,    "journal_directories", SDF_RD,          "[]",       "Directories with the journals of the stores: the journal_directory of each C_TRANGER of the node. The stores are found there. Each one is an absolute path, or {\"path\": \"/yuneta/store/journals/cc-com\", \"prefix\": \"cc-com\"}: its replicas are then cc-com.<store> in the keeper. A prefix is needed when two of them have a store of the same name"),
SDATA (DTP_STRING,  "node_name",        SDF_RD,             "",         "Name of this node in the keeper: the cn or a DNS name of its client certificate. Empty: the host name"),
SDATA (DTP_STRING,  "output_service",   SDF_RD,             "__replica_side__", "The C_IOGATE service whose channel goes to the archive_keeper. Of the replicas alone, not the one of archive_sender nor the one of the copies"),
SDATA (DTP_INTEGER, "chunk_size",       SDF_RD,             "262144",   "Bytes sent in one frame"),
SDATA (DTP_INTEGER, "window",           SDF_RD,             "2097152",  "Of each replica, bytes sent and not yet taken by the keeper"),
SDATA (DTP_INTEGER, "round_bytes",      SDF_RD,             "67108864", "The rounds that wait are joined up to these bytes, and go together"),
SDATA (DTP_INTEGER, "retry_period",     SDF_WR,             "10",       "Seconds that a replica waits after it failed, twice as many each time, ten minutes at most"),
SDATA (DTP_INTEGER, "answer_timeout",   SDF_WR,             "1800",     "Seconds that the keeper can be with no answer about a replica. After them it failed, and it is tried again. 0: no limit"),
SDATA (DTP_INTEGER, "replica_alert_after", SDF_WR,          "600",      "Seconds of writes that the keeper can be without, before the alert replica_behind. 0: no alert"),

SDATA (DTP_INTEGER, "replicas",         SDF_RD|SDF_STATS,   "0",        "Stores with a journal"),
SDATA (DTP_INTEGER, "replicas_even",    SDF_RD|SDF_STATS,   "0",        "The ones whose keeper has all what they wrote"),
SDATA (DTP_INTEGER, "replicas_failed",  SDF_RD|SDF_STATS,   "0",        "Times that a replica failed (it is tried again)"),
SDATA (DTP_INTEGER, "bytes_sent",       SDF_RD|SDF_STATS,   "0",        "Bytes sent: of files, and of the lists of what changed"),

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
    TRACE_FRAMES    = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"replicas",        "Trace the replicas that begin, that are even and that fail"},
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
    hgobj timer;                    // its accuracy is a second
    hgobj timer0;                   // the waits of less than a second
    hgobj gobj_output_side;
    BOOL link_open;
    const char *node_name;
    json_int_t chunk_size;
    json_int_t window;
    json_int_t round_bytes;
    json_int_t retry_period;
    json_int_t answer_timeout;
    json_int_t replica_alert_after;

    dl_list_t dl_replicas;          // of replica_t
    json_t *jn_not_taken;           // journals with a bad name, said already
    char *bf;                       // gbmem, chunk_size
    uint64_t t_rest;                // msectimer: when timer0 comes, 0: not set
    uint64_t t_look;                // msectimer: the next look at the directories
    BOOL step_posted;
    BOOL look_posted;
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
    SET_PRIV(round_bytes,           gobj_read_integer_attr)
    SET_PRIV(retry_period,          gobj_read_integer_attr)
    SET_PRIV(answer_timeout,        gobj_read_integer_attr)
    SET_PRIV(replica_alert_after,   gobj_read_integer_attr)

    priv->node_name = gobj_read_str_attr(gobj, "node_name");
    if(empty_string(priv->node_name)) {
        priv->node_name = get_hostname();
    }
    priv->chunk_size = MAX(priv->chunk_size, MIN_CHUNK_SIZE);
    priv->bf = GBMEM_MALLOC((size_t)priv->chunk_size);      // Error already logged

    size_t idx; json_t *jn_directory;
    json_array_foreach(gobj_read_json_attr(gobj, "journal_directories"), idx, jn_directory) {
        add_journal_directory(gobj, jn_directory);  // Error already logged
    }
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(retry_period,            gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(answer_timeout,        gobj_read_integer_attr)
        replica_t *replica = dl_first(&priv->dl_replicas);
        while(replica) {
            if(replica->t_answer) {
                wait_answer(gobj, replica);
            }
            replica = dl_next(replica);
        }
        if(gobj_is_playing(gobj)) {
            look_at_times(gobj);
        }
    ELIF_EQ_SET_PRIV(replica_alert_after,   gobj_read_integer_attr)
        if(gobj_is_playing(gobj)) {
            look_at_times(gobj);
        }
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica_t *replica;
    while((replica = dl_first(&priv->dl_replicas))) {
        end_replica(replica);
        dl_delete(&priv->dl_replicas, replica, gbmem_free);
    }
    JSON_DECREF(priv->jn_not_taken)
    GBMEM_FREE(priv->bf)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *output_service = gobj_read_str_attr(gobj, "output_service");
    priv->gobj_output_side = gobj_find_service(output_service, FALSE);
    if(!priv->gobj_output_side || !priv->bf) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "The output service is not there: NO replica is sent",
            "output_service", "%s", output_service,
            NULL
        );
        priv->gobj_output_side = NULL;
        return -1;
    }
    gobj_subscribe_event(priv->gobj_output_side, 0, 0, gobj);
    gobj_start(priv->timer0);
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
    end_all_replicas(gobj);
    stop_watchers(gobj);
    if(priv->gobj_output_side) {
        gobj_unsubscribe_event(priv->gobj_output_side, 0, 0, gobj);
        priv->gobj_output_side = 0;
        gobj_stop(priv->timer0);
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
    look_at_journals(gobj);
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
    clear_timeout0(priv->timer0);
    priv->t_rest = 0;
    end_all_replicas(gobj);
    stop_watchers(gobj);     // they are freed by the loop: while it turns
    if(priv->gobj_output_side) {
        gobj_stop_tree(priv->gobj_output_side);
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
 *  The words of the two commands: how many, and how many are behind
 ***************************************************************************/
PRIVATE json_t *say_how_many(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int behind = 0;
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        behind += replica->since_t > 0? 1: 0;
        replica = dl_next(replica);
    }
    return json_sprintf("%s: %d stores with a journal, %d with something that is not in the keeper%s",
        gobj_yuno_role_plus_name(),
        (int)dl_size(&priv->dl_replicas),
        behind,
        priv->link_open? "": ". The link with the keeper is closed"
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int compare_rows(json_t *jn_a, json_t *jn_b)
{
    int ret = strcmp(text_of(jn_a, "name"), text_of(jn_b, "name"));
    return ret? ret: strcmp(text_of(jn_a, "journal"), text_of(jn_b, "journal"));
}

PRIVATE json_t *cmd_list_replicated(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_rows = json_array();
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        json_t *jn_row = replica_row(gobj, replica);
        size_t at = 0;
        while(at < json_array_size(jn_rows) && compare_rows(json_array_get(jn_rows, at), jn_row) < 0) {
            at++;
        }
        json_array_insert_new(jn_rows, at, jn_row);     // the list of the work changes its order in each turn
        replica = dl_next(replica);
    }
    return msg_iev_build_response(
        gobj,
        0,
        say_how_many(gobj),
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
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        replica->failures = 0;
        replica->t_retry = 0;
        replica = dl_next(replica);
    }
    look_at_journals(gobj);

    return msg_iev_build_response(
        gobj,
        0,
        say_how_many(gobj),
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

PRIVATE const char *text_of(json_t *jn, const char *field)
{
    const char *text = json_string_value(json_object_get(jn, field));
    return text? text: "";
}

PRIVATE json_int_t number_of(json_t *jn, const char *field)
{
    return json_integer_value(json_object_get(jn, field));
}

/***************************************************************************
 *  An entry of `journal_directories`: a path, or {path, prefix}
 ***************************************************************************/
PRIVATE const char *path_of_journals(json_t *jn_directory)
{
    return json_is_string(jn_directory)? json_string_value(jn_directory): text_of(jn_directory, "path");
}

PRIVATE const char *bad_journal_directory(json_t *jn_directory)     // its cause, NULL if it is good
{
    if(path_of_journals(jn_directory)[0] != '/') {
        return "its path is not absolute";
    }
    if(strlen(path_of_journals(jn_directory)) > NAME_MAX) {     // it is the name of its watcher, a gobj
        return "its path is longer than 255 bytes";
    }
    json_t *jn_prefix = json_object_get(jn_directory, "prefix");
    if(jn_prefix && !is_plain_name(json_string_value(jn_prefix))) {
        return "its prefix is not one plain name";
    }
    return NULL;
}

/***************************************************************************
 *  The child for the marks of a directory of journals, that is there. Not
 *  running: whoever calls starts it. A watch can be gone and nothing says it
 *  (somebody deleted .ready, and the journal made another one), so one that
 *  runs is stopped, to begin again
 ***************************************************************************/
PRIVATE hgobj watch_journal_directory(hgobj gobj, const char *journal_directory)
{
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), journal_directory, JOURNAL_READY, NULL) ||
            (!is_directory(path) && mkrdir(path, 02770) < 0)) {
        return NULL;    // Error already logged
    }
    hgobj watcher = gobj_child_by_name(gobj, journal_directory);
    if(watcher) {
        if(gobj_is_running(watcher)) {
            gobj_stop(watcher);
        }
        return watcher;
    }
    return gobj_create_pure_child(journal_directory, C_FS,
        json_pack("{s:s, s:b}", "path", path, "recursive", 0), gobj);
}

/***************************************************************************
 *  A directory of journals of the configuration
 ***************************************************************************/
PRIVATE void add_journal_directory(hgobj gobj, json_t *jn_directory)
{
    const char *journal_directory = path_of_journals(jn_directory);
    const char *cause = bad_journal_directory(jn_directory);
    if(cause) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "A directory of journals of the configuration is not good: its stores have NO replica",
            "journal_directory", "%s", journal_directory,
            "cause",        "%s", cause,
            NULL
        );
        return;
    }
    if(!is_directory(journal_directory)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "A directory of journals is not there: its stores have NO replica until it is",
            "journal_directory", "%s", journal_directory,
            NULL
        );
        return;
    }
    if(!gobj_child_by_name(gobj, journal_directory)) {
        watch_journal_directory(gobj, journal_directory);   // Error already logged
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void stop_watchers(hgobj gobj)
{
    for(hgobj child = gobj_first_child(gobj); child; child = gobj_next_child(child)) {
        if(gobj_gclass_name(child) == C_FS && gobj_is_running(child)) {
            gobj_stop(child);
        }
    }
}

/***************************************************************************
 *  A journal whose name cannot go to the keeper. Said once
 ***************************************************************************/
PRIVATE void say_not_taken(hgobj gobj, const char *journal_directory, const char *entry, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char name[NAME_MAX + 1];
    size_t len = 0;
    for(; entry[len] && len < sizeof(name) - 1; len++) {
        name[len] = (entry[len] < 0x20 || entry[len] > 0x7e)? '?': entry[len];  // for the log and the json
    }
    name[len] = 0;
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), journal_directory, name, NULL) || json_object_get(priv->jn_not_taken, path)) {
        return;     // Error already logged
    }
    json_object_set_new(priv->jn_not_taken, path, json_true());
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The name of a store is not good for the keeper: it has NO replica",
        "journal",      "%s", path,
        "cause",        "%s", cause,
        NULL
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE replica_t *replica_of_journal(hgobj gobj, const char *journal)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica && strcmp(replica->journal, journal) != 0) {
        replica = dl_next(replica);
    }
    return replica;
}

PRIVATE replica_t *replica_of_name(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica && (replica->misconfigured || strcmp(replica->name, name) != 0)) {
        replica = dl_next(replica);
    }
    return replica;
}

/***************************************************************************
 *  A new store with a journal. Two with the same name: the keeper has one
 *  directory for a name, so the second one does not go
 ***************************************************************************/
PRIVATE void add_replica(hgobj gobj, const char *journal, const char *database, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica_t *replica = GBMEM_MALLOC(sizeof(replica_t));
    if(!replica) {
        return;     // Error already logged
    }
    snprintf(replica->journal, sizeof(replica->journal), "%s", journal);
    snprintf(replica->database, sizeof(replica->database), "%s", database);
    snprintf(replica->name, sizeof(replica->name), "%s", name);
    replica->since_t = (json_int_t)time_in_seconds();
    replica_t *other = replica_of_name(gobj, name);
    if(other) {
        replica->misconfigured = TRUE;
        snprintf(replica->cause, sizeof(replica->cause),
            "another store has that name: the keeper has one directory for each name");
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Two stores with the same name: the second one has NO replica. A prefix in journal_directories makes them different",
            "name",         "%s", name,
            "first",        "%s", other->journal,
            "second",       "%s", journal,
            NULL
        );
    }
    dl_add(&priv->dl_replicas, replica);
}

/***************************************************************************
 *  The journals of a directory: a new one can be there
 ***************************************************************************/
PRIVATE void look_at_journal_directory(hgobj gobj, json_t *jn_directory)
{
    char journal[PATH_MAX];
    char path[PATH_MAX];
    char name[2*NAME_MAX + 2];
    const char *journal_directory = path_of_journals(jn_directory);
    const char *prefix = text_of(jn_directory, "prefix");   // "" of a path
    DIR *dir = bad_journal_directory(jn_directory)? NULL: opendir(journal_directory);
    if(!dir) {
        return;     // Error already logged, at the start
    }
    hgobj watcher = watch_journal_directory(gobj, journal_directory);
    if(watcher) {
        gobj_start(watcher);    // Error already logged
    }
    struct dirent *entry;
    while((entry = readdir(dir)) != NULL) {
        if(!is_plain_name(entry->d_name) ||
                !build_path(journal, sizeof(journal), journal_directory, entry->d_name, NULL) ||
                !build_path(path, sizeof(path), journal, JOURNAL_OWNER, NULL) ||
                access(path, F_OK) != 0) {
            continue;   // no journal
        }
        json_t *jn_name = json_string(entry->d_name);
        snprintf(name, sizeof(name), "%s%s%s", prefix, prefix[0]? ".": "", entry->d_name);
        if(!jn_name) {
            say_not_taken(gobj, journal_directory, entry->d_name, "it is not UTF-8");
        } else if(strlen(name) > NAME_MAX) {
            say_not_taken(gobj, journal_directory, entry->d_name, "it is too long with its prefix");
        } else if(!replica_of_journal(gobj, journal)) {
            add_replica(gobj, journal, entry->d_name, name);    // Error already logged
        }
        JSON_DECREF(jn_name)
    }
    closedir(dir);
}

/***************************************************************************
 *  The stores with a journal, in the disk
 ***************************************************************************/
PRIVATE void look_at_journals(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        replica_t *next = dl_next(replica);
        if(!is_directory(replica->journal)) {
            remove_replica(gobj, replica);      // somebody removed its journal
        }
        replica = next;
    }
    replica = dl_first(&priv->dl_replicas);
    while(replica) {
        if(replica->misconfigured && !replica_of_name(gobj, replica->name)) {
            say_alert(gobj, FALSE, &replica->behind, "replica_behind",
                replica->journal, json_string("its name is only its own now"));
            replica->misconfigured = FALSE;     // the other one of its name is not there now
            replica->cause[0] = 0;
        }
        replica = dl_next(replica);
    }
    size_t idx; json_t *jn_directory;
    json_array_foreach(gobj_read_json_attr(gobj, "journal_directories"), idx, jn_directory) {
        look_at_journal_directory(gobj, jn_directory);
    }
    replica = dl_first(&priv->dl_replicas);
    while(replica) {
        replica->ready = replica->sender? TRUE: FALSE;      // the mark of a round can be lost
        replica = dl_next(replica);
    }
    priv->t_look = start_msectimer(LOOK_MS);
    look_at_times(gobj);
}

/***************************************************************************
 *  An alert of the yuno, on its changes only
 ***************************************************************************/
PRIVATE void say_alert(hgobj gobj, BOOL on, BOOL *said, const char *why, const char *id, json_t *jn_detail)   // owned
{
    if(on == *said || !gobj_has_event(gobj_yuno(), EV_YUNO_ALERT, 0)) {
        JSON_DECREF(jn_detail)
        return;     // said already, or a yuno that is no C_YUNO
    }
    *said = on;
    gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:o}",
        "alert", on,
        "why", why,
        "id", id,
        "detail", jn_detail
    ), gobj);
}

/***************************************************************************
 *  It failed, and it does not go on yet
 ***************************************************************************/
PRIVATE BOOL is_failed(replica_t *replica, json_t *jn_report)
{
    const char *state = text_of(jn_report, "state");
    return (replica->misconfigured ||
        (replica->failures > 0 && strcmp(state, "base") != 0 && strcmp(state, "following") != 0))? TRUE: FALSE;
}

/***************************************************************************
 *  Why the keeper does not have all
 ***************************************************************************/
PRIVATE const char *cause_of(hgobj gobj, replica_t *replica, json_t *jn_report)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(is_failed(replica, jn_report)) {
        return replica->cause;
    }
    if(replica->since_t == 0) {
        return "";
    }
    if(!priv->link_open) {
        return "the link with the keeper is closed";
    }
    if(strcmp(text_of(jn_report, "waits"), "journal") == 0 && strcmp(text_of(jn_report, "state"), "following") != 0) {
        return "it waits for the list of the files of the store, that its yuno makes at its start";
    }
    return strcmp(text_of(jn_report, "state"), "base") == 0? "its base is on its way": "it is on its way";
}

/***************************************************************************
 *  The times: the replicas that failed, a keeper that does not answer, the
 *  alerts, the look at the directories
 ***************************************************************************/
PRIVATE void replica_failed(hgobj gobj, replica_t *replica, const char *cause);

PRIVATE void look_at_times(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!gobj_is_playing(gobj)) {
        return;
    }
    json_int_t now_ms = (json_int_t)time_in_milliseconds_monotonic();
    json_int_t now = (json_int_t)time_in_seconds();
    json_int_t next = MAX((json_int_t)priv->t_look - now_ms, 1);
    json_int_t rest = -1;           // of a check, or what is left to look at a file again
    int even = 0;
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        if(replica->t_answer && test_msectimer(replica->t_answer)) {
            replica_failed(gobj, replica, "the keeper does not answer");
        }
        if(priv->link_open && !replica->sender && !replica->misconfigured &&
                (!replica->t_retry || test_msectimer(replica->t_retry))) {
            open_replica(gobj, replica);
        }
        if(priv->link_open && replica->t_retry && !replica->sender) {
            next = MIN(next, (json_int_t)replica->t_retry - now_ms);
        }
        if(replica->t_answer) {
            next = MIN(next, (json_int_t)replica->t_answer - now_ms);
        }
        if(replica->sender) {
            json_int_t wait_ms = tr2_replica_sender_wait_ms(replica->sender);
            if(wait_ms == 0) {
                replica->ready = TRUE;
            } else if(wait_ms > 0 && wait_ms < 1000) {
                rest = rest < 0? wait_ms: MIN(rest, wait_ms);
            } else if(wait_ms > 0) {
                next = MIN(next, wait_ms);
            }
        }
        if(replica->since_t > now) {
            replica->since_t = now;     // a clock that was set back
        }
        json_int_t left = replica->since_t + priv->replica_alert_after - now;
        BOOL behind = (priv->replica_alert_after > 0 && replica->since_t > 0 && left <= 0)? TRUE: FALSE;
        if(behind != replica->behind) {
            json_t *jn_report = replica->sender? tr2_replica_sender_report(replica->sender): NULL;
            say_alert(gobj, behind, &replica->behind, "replica_behind",
                replica->misconfigured? replica->journal: replica->name,
                behind?
                    json_sprintf("the replica of '%s' does not have what the store wrote in the last %d seconds: %s",
                        replica->name, (int)(now - replica->since_t), cause_of(gobj, replica, jn_report)):
                    json_sprintf("the replica of '%s' is good again", replica->name)
            );
            JSON_DECREF(jn_report)
        }
        if(!behind && replica->since_t > 0 && priv->replica_alert_after > 0) {
            next = MIN(next, left*1000);
        }
        even += replica->since_t == 0? 1: 0;
        replica = dl_next(replica);
    }
    gobj_write_integer_attr(gobj, "replicas", (json_int_t)dl_size(&priv->dl_replicas));
    gobj_write_integer_attr(gobj, "replicas_even", even);
    set_timeout(priv->timer, MAX(next, 100));
    if(rest > 0 && (!priv->t_rest || start_msectimer((uint64_t)rest) < priv->t_rest)) {
        priv->t_rest = start_msectimer((uint64_t)rest);
        set_timeout0(priv->timer0, rest);
    }

    if(priv->step_posted) {
        return;
    }
    replica = dl_first(&priv->dl_replicas);
    while(replica && !replica->ready) {
        replica = dl_next(replica);
    }
    if(replica) {
        priv->step_posted = gobj_post_event(gobj, EV_SEND_REPLICA_STEP, 0, gobj) < 0? FALSE: TRUE;  // Error already logged
    }
}

/***************************************************************************
 *  The keeper said something, or it was asked now
 ***************************************************************************/
PRIVATE void wait_answer(hgobj gobj, replica_t *replica)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica->t_answer = priv->answer_timeout > 0? start_msectimer((uint64_t)priv->answer_timeout*1000): 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void open_replica(hgobj gobj, replica_t *replica)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    tr2_replica_sender_cfg_t cfg = {
        .journal = replica->journal,
        .name = replica->name,
        .window = priv->window,
        .round_bytes = priv->round_bytes,
        .last_try = (json_int_t)time_in_milliseconds_monotonic()
    };
    replica->t_retry = 0;
    replica->sender = tr2_open_replica_sender(gobj, &cfg);
    if(!replica->sender) {
        replica_failed(gobj, replica, "it cannot be read in this node, see the log of this yuno");
        return;
    }
    replica->ready = TRUE;
}

/***************************************************************************
 *  Nothing of it is in hand any more
 ***************************************************************************/
PRIVATE void end_replica(replica_t *replica)
{
    tr2_close_replica_sender(replica->sender);
    replica->sender = NULL;
    replica->ready = FALSE;
    replica->t_answer = 0;
}

PRIVATE void end_all_replicas(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        end_replica(replica);
        replica = dl_next(replica);
    }
}

PRIVATE void remove_replica(hgobj gobj, replica_t *replica)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    end_replica(replica);
    say_alert(gobj, FALSE, &replica->behind, "replica_behind",
        replica->misconfigured? replica->journal: replica->name, json_string("its journal is not there any more"));
    say_alert(gobj, FALSE, &replica->promoted, "replica_promoted",
        replica->name, json_string("its journal is not there any more"));
    dl_delete(&priv->dl_replicas, replica, gbmem_free);
}

/***************************************************************************
 *  It waits, and the others go on
 ***************************************************************************/
PRIVATE void replica_failed(hgobj gobj, replica_t *replica, const char *cause)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strcmp(cause, replica->cause) != 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_APP,
            "msg",          "%s", "The replica of a store cannot go on: it is tried again later",
            "replica",      "%s", replica->name,
            "cause",        "%s", cause,
            NULL
        );
        snprintf(replica->cause, sizeof(replica->cause), "%s", cause);
    } else if(gobj_trace_level(gobj) & TRACE_REPLICAS) {
        gobj_trace_msg(gobj, "replica %s failed again: %s", replica->name, cause);
    }
    json_int_t seconds = MAX(priv->retry_period, 1);
    for(int i = 0; i < replica->failures && seconds < MAX_RETRY_S; i++) {
        seconds *= 2;
    }
    replica->failures++;
    if(replica->since_t == 0) {
        replica->since_t = (json_int_t)time_in_seconds();
    }
    gobj_write_integer_attr(gobj, "replicas_failed", gobj_read_integer_attr(gobj, "replicas_failed") + 1);
    end_replica(replica);
    replica->t_retry = start_msectimer((uint64_t)MIN(seconds, MAX_RETRY_S)*1000);
}

PRIVATE void sender_failed(hgobj gobj, replica_t *replica)
{
    BOOL is_promoted = FALSE;
    char cause[TR2_SHIP_WHY_SIZE + 80];
    snprintf(cause, sizeof(cause), "%s", tr2_replica_sender_why(replica->sender, &is_promoted));
    if(is_promoted) {
        say_alert(gobj, TRUE, &replica->promoted, "replica_promoted", replica->name,
            json_sprintf("another machine has the place of the store '%s': what is written here goes nowhere", replica->name));
    }
    replica_failed(gobj, replica, cause);
}

/***************************************************************************
 *  The keeper takes it again: somebody forgot the promotion there
 ***************************************************************************/
PRIVATE void look_at_promoted(hgobj gobj, replica_t *replica)
{
    if(replica->promoted) {
        json_t *jn_report = tr2_replica_sender_report(replica->sender);
        const char *state = text_of(jn_report, "state");
        if(strcmp(state, "base") == 0 || strcmp(state, "following") == 0) {
            say_alert(gobj, FALSE, &replica->promoted, "replica_promoted", replica->name,
                json_string("the keeper takes what the store writes"));
        }
        JSON_DECREF(jn_report)
    }
}

/***************************************************************************
 *  What the keeper has now, and what is missing there
 ***************************************************************************/
PRIVATE void look_at_stored(hgobj gobj, replica_t *replica, json_t *jn_report)
{
    BOOL even = json_is_true(json_object_get(jn_report, "even"))? TRUE: FALSE;
    json_int_t stored_t = number_of(jn_report, "stored_t");
    if(stored_t > replica->stored_t) {
        replica->stored_t = stored_t;
        replica->failures = 0;
        replica->cause[0] = 0;
        if(replica->since_t > 0 && stored_t/1000 > replica->since_t) {
            replica->since_t = stored_t/1000;
        }
    }
    if(even) {
        if(!replica->even && gobj_trace_level(gobj) & TRACE_REPLICAS) {
            gobj_trace_msg(gobj, "replica %s has all", replica->name);
        }
        replica->since_t = 0;
        replica->failures = 0;
        replica->cause[0] = 0;
    } else if(replica->since_t == 0) {
        replica->since_t = (json_int_t)time_in_seconds();
    }
    replica->even = even;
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
    size_t size = header_len + (len > 0? 1 + len: 0);
    gbuffer_t *gbuf = gbuffer_create(size, size);
    if(!gbuf) {
        GBMEM_FREE(header)
        return -1;  // Error already logged
    }
    gbuffer_append(gbuf, header, header_len);
    if(len > 0) {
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
 *  The turn of a replica: one frame, or a slice of the work before it
 ***************************************************************************/
PRIVATE void work_replica(hgobj gobj, replica_t *replica)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t size = 0;
    tr2_ship_t state = TR2_SHIP_IDLE;
    tr2_replica_sender_t *sender = replica->sender;
    json_t *jn_frame = tr2_replica_sender_frame(sender, priv->bf, (size_t)priv->chunk_size, &size, SLICE_MS, &state);
    if(jn_frame) {
        if(strcmp(text_of(jn_frame, "cmd"), "replica-begin") == 0) {
            json_object_set_new(jn_frame, "node", json_string(priv->node_name));
            json_object_set_new(jn_frame, "node_uuid", json_string(node_uuid()));
            if(gobj_trace_level(gobj) & TRACE_REPLICAS) {
                gobj_trace_msg(gobj, "replica %s begins", replica->name);
            }
        }
        int sent = send_frame(gobj, jn_frame, priv->bf, size);
        if(replica->sender != sender) {
            return;     // the link closed in the send
        }
        if(sent < 0) {
            replica_failed(gobj, replica, "the link does not take a frame");
            return;
        }
        gobj_write_integer_attr(gobj, "bytes_sent", gobj_read_integer_attr(gobj, "bytes_sent") + (json_int_t)size);
        if(!replica->t_answer) {
            wait_answer(gobj, replica);
        }
        replica->ready = TRUE;
        return;
    }
    if(state == TR2_SHIP_FAILED) {
        sender_failed(gobj, replica);
        return;
    }
    replica->ready = state == TR2_SHIP_BUSY? TRUE: FALSE;
    if(state == TR2_SHIP_IDLE) {
        json_t *jn_report = tr2_replica_sender_report(sender);
        look_at_stored(gobj, replica, jn_report);
        if(strcmp(text_of(jn_report, "waits"), "keeper") != 0) {
            replica->t_answer = 0;
        } else if(!replica->t_answer) {
            wait_answer(gobj, replica);
        }
        JSON_DECREF(jn_report)
    }
}

/***************************************************************************
 *  A row of list-replicated
 ***************************************************************************/
PRIVATE json_t *replica_row(hgobj gobj, replica_t *replica)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_report = replica->sender? tr2_replica_sender_report(replica->sender): NULL;
    const char *state = text_of(jn_report, "state");
    if(replica->promoted) {
        state = "promoted";
    } else if(is_failed(replica, jn_report)) {
        state = "failed";
    } else if(!priv->link_open || !state[0]) {
        state = "waiting";
    }
    json_t *jn_row = json_pack(
        "{s:s, s:s, s:s, s:s, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:I, s:s}",
        "name", replica->name,
        "journal", replica->journal,
        "origin", text_of(jn_report, "origin"),
        "state", state,
        "epoch", number_of(jn_report, "epoch"),
        "round", number_of(jn_report, "round"),
        "t", number_of(jn_report, "t")/1000,
        "stored_epoch", number_of(jn_report, "stored_epoch"),
        "stored_round", number_of(jn_report, "stored_round"),
        "stored_t", replica->stored_t/1000,
        "files_left", number_of(jn_report, "files_left"),
        "bytes_left", number_of(jn_report, "bytes_left"),
        "since_t", replica->since_t,
        "cause", cause_of(gobj, replica, jn_report)
    );
    JSON_DECREF(jn_report)
    return jn_row;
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
    gobj_change_state(gobj, ST_CONNECTED);
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica) {
        replica->t_retry = 0;       // it can be another keeper
        replica = dl_next(replica);
    }
    look_at_times(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The keeper says what it has when the link opens
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->link_open = FALSE;
    end_all_replicas(gobj);
    gobj_change_state(gobj, ST_DISCONNECTED);
    look_at_times(gobj);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A keeper of up to 7.41 answers to a cmd that it does not know with the
 *  refusal of a batch with no name
 ***************************************************************************/
PRIVATE BOOL is_of_old_keeper(json_t *jn_msg)
{
    return (strcmp(text_of(jn_msg, "cmd"), "refused") == 0 && !json_object_get(jn_msg, "replica") &&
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

    replica_t *replica = replica_of_name(gobj, text_of(jn_msg, "replica"));
    if(replica && replica->sender) {
        if(tr2_replica_sender_take(replica->sender, jn_msg) < 0) {
            sender_failed(gobj, replica);
        } else {
            if(replica->t_answer) {
                wait_answer(gobj, replica);
            }
            look_at_promoted(gobj, replica);
            replica->ready = TRUE;
        }
        look_at_times(gobj);
    } else if(is_of_old_keeper(jn_msg)) {
        for(replica = dl_first(&priv->dl_replicas); replica; replica = dl_next(replica)) {
            if(replica->sender && replica->t_answer) {
                replica_failed(gobj, replica, "the archive_keeper is of an SDK that does not take replicas: update it");
            }
        }
        look_at_times(gobj);
    } else if(gobj_trace_level(gobj) & TRACE_REPLICAS) {
        // the answers that were on their way when this side left a replica
        gobj_trace_msg(gobj, "answer about a replica that is not in hand: %s", text_of(jn_msg, "replica"));
    }

    JSON_DECREF(jn_msg)
    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *  The mark of a store: it has a round. A mark of a store that is not known, or
 *  with no name (events were lost), makes it look at all of them
 ***************************************************************************/
PRIVATE int ac_fs_changed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_playing(gobj)) {
        char journal[PATH_MAX];
        const char *database = kw_get_str(gobj, kw, "filename", "", 0);
        replica_t *replica = NULL;
        if(database[0] && build_path(journal, sizeof(journal), gobj_name(src), database, NULL)) {
            replica = replica_of_journal(gobj, journal);
        }
        if(replica) {
            replica->ready = replica->sender? TRUE: FALSE;
            replica->even = FALSE;
            if(replica->since_t == 0) {
                replica->since_t = (json_int_t)time_in_seconds();
            }
            look_at_times(gobj);
        } else if(!priv->look_posted) {
            // not here: the look stops the watch that is publishing this
            priv->look_posted = gobj_post_event(gobj, EV_LOOK_AT_JOURNALS, 0, gobj) < 0? FALSE: TRUE;  // Error already logged
        }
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

    if(src == priv->timer0) {
        priv->t_rest = 0;
    }
    if(gobj_is_playing(gobj)) {
        if(test_msectimer(priv->t_look)) {
            look_at_journals(gobj);
        } else {
            look_at_times(gobj);
        }
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_look_at_journals(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->look_posted = FALSE;
    if(gobj_is_playing(gobj)) {
        look_at_journals(gobj);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  One replica in each turn of the loop, the ones with work in their order
 ***************************************************************************/
PRIVATE int ac_send_replica_step(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step_posted = FALSE;
    replica_t *replica = dl_first(&priv->dl_replicas);
    while(replica && !(replica->ready && replica->sender)) {
        replica = dl_next(replica);
    }
    if(replica && gobj_is_playing(gobj)) {
        dl_delete(&priv->dl_replicas, replica, NULL);
        dl_add(&priv->dl_replicas, replica);
        work_replica(gobj, replica);
        look_at_times(gobj);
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
GOBJ_DEFINE_GCLASS(C_REPLICA_SENDER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_SEND_REPLICA_STEP);
GOBJ_DEFINE_EVENT(EV_LOOK_AT_JOURNALS);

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
        {EV_FS_CHANGED,             ac_fs_changed,          0},
        {EV_LOOK_AT_JOURNALS,       ac_look_at_journals,    0},
        {EV_TIMEOUT,                ac_timeout,             0},
        {EV_STOPPED,                0,                      0},     // timer0: nothing waits for it
        {EV_SEND_REPLICA_STEP,      ac_send_replica_step,   0},
        {0,0,0}
    };
    ev_action_t st_connected[] = {
        {EV_ON_MESSAGE,             ac_on_message,          0},
        {EV_SEND_REPLICA_STEP,      ac_send_replica_step,   0},
        {EV_FS_CHANGED,             ac_fs_changed,          0},
        {EV_LOOK_AT_JOURNALS,       ac_look_at_journals,    0},
        {EV_TIMEOUT,                ac_timeout,             0},
        {EV_STOPPED,                0,                      0},     // timer0: nothing waits for it
        {EV_ON_CLOSE,               ac_on_close,            0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_DISCONNECTED,   st_disconnected},
        {ST_CONNECTED,      st_connected},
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
        {EV_SEND_REPLICA_STEP,      0},
        {EV_LOOK_AT_JOURNALS,       0},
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
PUBLIC int register_c_replica_sender(void)
{
    return create_gclass(C_REPLICA_SENDER);
}
