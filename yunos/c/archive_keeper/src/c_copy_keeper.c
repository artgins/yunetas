/***********************************************************************
 *          c_copy_keeper.c
 *          Copy_keeper GClass.
 *
 *          Keep the copies of the stores, and of the directories, that the
 *          copy_senders of other nodes send
 *
 *          The design is DESIGN-store-copy.md §7, in timeranger2. The layout
 *          of a kept copy, its links with the ones of before, and what is
 *          taken from a peer are in tr2_ship.h. Here are the frames, the
 *          turns of the work, the lists and the alerts.
 *
 *          A child of C_ARCHIVE_KEEPER, that has the channels, and looks at
 *          the node and at its certificate before it gives a frame:
 *
 *          - EV_COPY_FRAME: {"node", "frame", "refused"}, with the bytes of a
 *            "copy-data" in "gbuffer". `refused`: why its node is not taken.
 *          - EV_COPY_CHANNEL_CLOSED: {"channel"}
 *          - EV_COPY_ANSWER, published: {"frame"}, for that channel, with the
 *            `try` of its sender, that numbers its tries of a copy.
 *
 *          The channel goes in "__temp__", as C_IOGATE gives it.
 *
 *          The copies are in <copies_directory>/<node>/<name>/. A source is a
 *          "<node>/<name>".
 *
 *          The work goes in slices of SLICE_MS. The copies that arrive, one
 *          in each turn of the loop. The check of a copy and the removal of
 *          the deleted ones, one job at a time and with a rest between slices.
 *
 *          One channel for a source: a second one is refused, unless the
 *          first said nothing for `stale_session_timeout`. Then it is of a
 *          sender that went with no close, and it is dropped. A timer drops it too,
 *          with no second one: only a channel that brings a copy, because a sender
 *          with nothing to send says nothing.
 *
 *          The copies of all the nodes are looked at at play, at its times and each
 *          hour, one node in each turn of the loop (EV_LOOK_AT_COPIES, to itself).
 *          After a thing that changes one source, only that one: a keeper of many
 *          nodes has something new each few seconds.
 *
 *          `.sources.json`, in copies_directory, remembers for each source
 *          when it was known here (`first_t`) and when its newest copy was
 *          read again (`checked_t`). A copy with its check does not stay as
 *          long as `check_days`. The result of the last restore test is there
 *          too (`restore`), for the same reason.
 *
 *          A child, C_COPY_TESTER, restores the newest copy of a source in
 *          `restore_test_directory`, each `restore_test_days`, and says if it
 *          is good. Here is which one, when, and what is known of each source.
 *
 *          The alerts: `copy_late` and `copy_damaged` come from the list of the
 *          copies, each time that something changes and at the first time that
 *          a source is late. `restore_failed` comes from the last test of a
 *          source, and is over with one that is good. `restore_late` comes
 *          from a source with no good test for days, when the last one could
 *          not be done, or its copy was removed before its end, and is over
 *          with a good one too. `copies_disk_low`
 *          comes from a copy refused for the room of the disk, and is over
 *          when a copy of its source is whole, or when none was refused for
 *          that in DISK_LOW_S.
 *
 *          Copyright (c) 2026-2027, ArtGins.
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

#include "c_copy_keeper.h"
#include "c_copy_tester.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define SOURCES_FILE        ".sources.json"
#define SLICE_MS            5
#define REST_MS             5               // of the check and the removal
#define ACK_MS              1000            // a copy that is linked has no frames, and its sender counts it
#define HEAR_MS             1000            // a silent channel is heard once more: this loop can have been busy
#define LOOK_S              (60*60)         // the times are of the wall clock, and that clock can be set
#define MIN_LOOK_S          10
#define DISK_LOW_S          (3*60*60)       // a sender tries again each hour, or before
#define DAY_S               (24*60*60)
#define TEST_AGAIN_S        DAY_S           // after a restore test that was not good, or that was not done
#define ASK_WINDOW          (8*1024*1024)   // bytes asked for and not received

/***************************************************************************
 *              Structures
 ***************************************************************************/
/*
 *  A copy that arrives
 */
typedef struct {
    DL_ITEM_FIELDS

    hgobj gobj;
    hgobj channel_gobj;
    char channel[NAME_MAX + 1];
    char node[NAME_MAX + 1];
    char source[2*NAME_MAX + 2];    // <node>/<name>
    char copy[NAME_MAX + 32];       // <name>/<copy_id>, as in the frames
    json_int_t try_number;          // of its sender, in all the answers
    tr2_arriving_t *arriving;
    BOOL was_here;                  // whole already at its begin
    BOOL ready;                     // it has work for a turn
    uint64_t t_stale;               // msectimer
    BOOL silent;                    // t_stale is over: it goes if nothing is heard in HEAR_MS
    json_int_t rx_bytes;            // of its link, when it was heard
    uint64_t t_ack;                 // msectimer
    json_int_t bytes;               // that came since the begin
    json_int_t frames;
    json_int_t frames_acked;
    time_t begin_t;
} receiving_t;

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE void look_at_all_copies(hgobj gobj);
PRIVATE void look_at_source(hgobj gobj, const char *node, const char *name);
PRIVATE void look_at_silent_channels(hgobj gobj);
PRIVATE void post_look(hgobj gobj);
PRIVATE json_t *list_rows(hgobj gobj, const char *node, const char *name, json_t *jn_unread);
PRIVATE void end_receiving(hgobj gobj, receiving_t *receiving);
PRIVATE void end_background(hgobj gobj);
PRIVATE void end_all_work(hgobj gobj);
PRIVATE void save_sources(hgobj gobj);
PRIVATE void copy_failed(hgobj gobj, receiving_t *receiving);
PRIVATE void queue_removals(hgobj gobj);
PRIVATE void queue_check(hgobj gobj, json_t *jn_row, BOOL newest);
PRIVATE void queue_removal(hgobj gobj, const char *node, const char *name);
PRIVATE BOOL can_test(hgobj gobj);
PRIVATE json_int_t days_of_tests(hgobj gobj);
PRIVATE BOOL restore_is_late(hgobj gobj, json_t *jn_restore, json_int_t now);
PRIVATE BOOL is_good_for_tests(hgobj gobj, const char *directory);
PRIVATE void test_copy(hgobj gobj, json_t *jn_row);
PRIVATE json_int_t look_at_test(hgobj gobj, json_t *jn_row, json_t *jn_source, json_int_t now);
PRIVATE receiving_t *receiving_of_copy(hgobj gobj, const char *node, const char *name, const char *copy_id);
PRIVATE void refuse_copy(
    hgobj gobj,
    hgobj channel_gobj,
    const char *channel,
    const char *copy,
    json_int_t try_number,
    const char *why,
    BOOL own_fault
);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_list_copies(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_check_copy(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_delete_copy(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_test_restore(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "command search level in childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_list_copies[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "copy_node",    0,              "",         "Only the copies of this node"),
SDATAPM (DTP_STRING,    "copy_name",    0,              "",         "Only the copies of the stores and directories with this name"),
SDATAPM (DTP_BOOLEAN,   "newest",       0,              "0",        "One row for each store and directory: its newest copy"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_check_copy[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "copy_node",    SDF_REQUIRED,   0,          "The node of the copy"),
SDATAPM (DTP_STRING,    "copy_name",    SDF_REQUIRED,   0,          "The database of the store, or the name of the directory"),
SDATAPM (DTP_STRING,    "copy_id",      0,              "",         "The copy. Empty: the newest one"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_delete_copy[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "copy_node",    SDF_REQUIRED,   0,          "The node of the copy"),
SDATAPM (DTP_STRING,    "copy_name",    SDF_REQUIRED,   0,          "The database of the store, or the name of the directory"),
SDATAPM (DTP_STRING,    "copy_id",      SDF_REQUIRED,   0,          "The copy, also one that is arriving"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_test_restore[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "copy_node",    SDF_REQUIRED,   0,          "The node of the copy"),
SDATAPM (DTP_STRING,    "copy_name",    SDF_REQUIRED,   0,          "The database of the store, or the name of the directory"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias---------------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,             pm_help,        cmd_help,       "Command's help"),
SDATACM2 (DTP_SCHEMA,   "list-copies",      0,                  0,              pm_list_copies, cmd_list_copies,"The copies kept"),
SDATACM2 (DTP_SCHEMA,   "check-copy",       0,                  0,              pm_check_copy,  cmd_check_copy, "Read a copy again"),
SDATACM2 (DTP_SCHEMA,   "delete-copy",      0,                  0,              pm_delete_copy, cmd_delete_copy,"Delete a copy"),
SDATACM2 (DTP_SCHEMA,   "test-restore",     0,                  0,              pm_test_restore,cmd_test_restore,"Restore the newest copy in the directory of the tests, and see if it is good"),
SDATA_END()
};

/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type--------name----------------flag----------------default-----description---------- */
SDATA (DTP_STRING,  "copies_directory", SDF_RD,             "",         "Absolute directory of the copies: <copies_directory>/<node>/<name>/<copy_id>/"),
SDATA (DTP_INTEGER, "copies_kept",      SDF_RD,             "3",        "Copies kept of each source"),
SDATA (DTP_INTEGER, "min_kept_days",    SDF_RD,             "2",        "Days, since it arrived, that a copy stays and does not count for copies_kept"),
SDATA (DTP_INTEGER, "min_free_percent", SDF_RD,             "10",       "Percent of the disk that a copy must leave free"),
SDATA (DTP_INTEGER, "max_sources_per_node", SDF_RD,         "200",      "Stores and directories that a node can have here"),
SDATA (DTP_DICT,    "expected_copies",  SDF_RD,             "{}",       "{\"<node>\": {\"<name>\": <hours>}}: the newest copy of a source must not be older"),
SDATA (DTP_INTEGER, "check_days",       SDF_RD,             "30",       "Days after which the newest copy of a source is read again"),
SDATA (DTP_INTEGER, "restore_test_days", SDF_RD,            "0",        "Days after which the newest copy of a source is restored in a test. 0: only with test-restore"),
SDATA (DTP_STRING,  "restore_test_directory", SDF_RD,       "",         "Absolute directory where a test restores a copy, out of copies_directory. Empty: no copy is tested"),
SDATA (DTP_INTEGER, "restore_test_timeout", SDF_RD,         "86400",    "Seconds that a test can take. 0: no limit"),
SDATA (DTP_LIST,    "other_directories", SDF_RD,            "[]",       "The other directories of the yuno: the tests are out of them too"),
SDATA (DTP_STRING,  "tr2restore_path",  SDF_RD,             "/yuneta/bin/tr2restore", "The program that restores a copy in a test"),
SDATA (DTP_INTEGER, "stale_session_timeout", SDF_RD,        "60000",    "Milliseconds with no frame after which another channel can bring the same source"),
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
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"copies",          "Trace the copies begun, left, checked and removed"},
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
    hgobj timer;                    // the next look
    hgobj timer0;                   // the rest of the background work
    hgobj timer_silent;             // the next look at the silent channels
    hgobj gobj_tester;              // NULL: no restore_test_directory
    const char *copies_directory;
    BOOL started;                   // the directory of the copies is good
    uint64_t t_look;                // msectimer: the next look at all the copies
    json_t *jn_looking;             // the nodes that this one has not looked at, NULL: none is on
    json_int_t look_next;           // seconds until the next one, as far as this one knows
    BOOL look_posted;
    json_int_t copies_kept;
    json_int_t min_kept_days;
    json_int_t min_free_percent;
    json_int_t max_sources_per_node;
    json_int_t check_days;
    json_int_t restore_test_days;
    json_int_t stale_session_timeout;

    dl_list_t dl_receiving;         // of receiving_t
    BOOL step_posted;

    json_t *jn_refused;             // channel -> the copy refused last: its frames on their way say nothing
    json_t *jn_sources;             // "<node>/<name>" -> {"first_t", "checked_t", "restore"}, SOURCES_FILE
    BOOL sources_changed;
    json_t *jn_alerts;              // "<why> <id>" -> {"why", "id", "until" (msectimer, 0)}, the ones that were said

    json_t *jn_checks;              // rows of list-copies, that wait
    json_t *jn_checking;            // the one that is on
    tr2_check_t *check;
    uint64_t t_check_again;         // msectimer: a check that could not be done
    json_t *jn_removals;            // [{"node", "name"}], that wait
    tr2_removal_t *removal;
    json_t *jn_testing;             // "<node>/<name>" -> true, the ones given to the tester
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
    priv->timer_silent = gobj_create_pure_child("silent", C_TIMER, 0, gobj);
    dl_init(&priv->dl_receiving, gobj);
    priv->jn_refused = json_object();
    priv->jn_sources = json_object();
    priv->jn_alerts = json_object();
    priv->jn_checks = json_array();
    priv->jn_removals = json_array();
    priv->jn_testing = json_object();
    const char *restore_test_directory = gobj_read_str_attr(gobj, "restore_test_directory");
    if(!empty_string(restore_test_directory)) {
        priv->gobj_tester = gobj_create_pure_child(
            gobj_name(gobj),
            C_COPY_TESTER,
            json_pack("{s:s, s:I, s:s, s:I}",
                "tests_directory", restore_test_directory,
                "timeout", gobj_read_integer_attr(gobj, "restore_test_timeout"),
                "tr2restore_path", gobj_read_str_attr(gobj, "tr2restore_path"),
                "min_free_percent", gobj_read_integer_attr(gobj, "min_free_percent")
            ),
            gobj
        );
    }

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
    SET_PRIV(copies_directory,      gobj_read_str_attr)
    SET_PRIV(copies_kept,           gobj_read_integer_attr)
    SET_PRIV(min_kept_days,         gobj_read_integer_attr)
    SET_PRIV(min_free_percent,      gobj_read_integer_attr)
    SET_PRIV(max_sources_per_node,  gobj_read_integer_attr)
    SET_PRIV(check_days,            gobj_read_integer_attr)
    SET_PRIV(restore_test_days,     gobj_read_integer_attr)
    SET_PRIV(stale_session_timeout, gobj_read_integer_attr)
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    receiving_t *receiving;
    while((receiving = dl_first(&priv->dl_receiving))) {
        end_receiving(gobj, receiving);
    }
    end_background(gobj);
    JSON_DECREF(priv->jn_looking)
    JSON_DECREF(priv->jn_refused)
    JSON_DECREF(priv->jn_sources)
    JSON_DECREF(priv->jn_alerts)
    JSON_DECREF(priv->jn_checks)
    JSON_DECREF(priv->jn_removals)
    JSON_DECREF(priv->jn_testing)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->copies_directory[0] != '/') {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "copies_directory must be an absolute path: NO copy is kept",
            "copies_directory", "%s", priv->copies_directory,
            NULL
        );
        return -1;
    }
    if(!is_directory(priv->copies_directory) && mkrdir(priv->copies_directory, 02770) < 0) {
        return -1;  // Error already logged
    }

    const char *node; json_t *jn_names;
    json_object_foreach(gobj_read_json_attr(gobj, "expected_copies"), node, jn_names) {
        const char *name; json_t *jn_hours;
        BOOL good = json_object_size(jn_names) > 0? TRUE: FALSE;
        json_object_foreach(jn_names, name, jn_hours) {
            if(json_integer_value(jn_hours) <= 0) {
                good = FALSE;
            }
        }
        if(!good) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "expected_copies is {\"<node>\": {\"<name>\": <hours>}}: nobody will say that these copies are late",
                "node",         "%s", node,
                "expected",     "%j", jn_names,
                NULL
            );
        }
    }

    json_t *jn_sources = load_json_from_file(gobj, priv->copies_directory, SOURCES_FILE, 0);
    if(json_is_object(jn_sources)) {
        JSON_DECREF(priv->jn_sources)
        priv->jn_sources = jn_sources;
    } else {
        JSON_DECREF(jn_sources)
    }
    gobj_start(priv->timer0);
    priv->started = TRUE;
    if(priv->gobj_tester && is_good_for_tests(gobj, gobj_read_str_attr(gobj, "restore_test_directory"))) {
        gobj_start(priv->gobj_tester);
    } else if(priv->restore_test_days > 0 && !priv->gobj_tester) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "restore_test_days needs a restore_test_directory: NO copy is tested",
            NULL
        );
    }
    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    end_all_work(gobj);
    if(can_test(gobj)) {
        gobj_stop(priv->gobj_tester);
    }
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
    if(can_test(gobj)) {
        gobj_play(priv->gobj_tester);
    }
    queue_removals(gobj);   // the ones that the last stop left
    look_at_all_copies(gobj);
    return 0;
}

/***************************************************************************
 *      Framework Method pause
 ***************************************************************************/
PRIVATE int mt_pause(hgobj gobj)
{
    end_all_work(gobj);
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

/***************************************************************************
 *  A damaged copy that is read again is damaged until the check says that it
 *  is not
 ***************************************************************************/
PRIVATE BOOL is_damaged(json_t *jn_row)
{
    const char *check = text_of(jn_row, "check");
    return (strcmp(check, "damaged") == 0 ||
        (strcmp(check, "checking") == 0 && number_of(jn_row, "damaged_files") > 0))? TRUE: FALSE;
}

/***************************************************************************
 *  A row for each source, yours: the one of its newest copy that is whole, or
 *  its first one if there is none, with how many whole copies it has here
 ***************************************************************************/
PRIVATE json_t *newest_rows(json_t *jn_rows)    // owned, in the order of list_rows()
{
    json_t *jn_newest = json_array();
    int copies = 0;
    int damaged = 0;
    const char *arriving = "";
    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        size_t last = json_array_size(jn_newest);
        json_t *jn_last = last > 0? json_array_get(jn_newest, last - 1): NULL;
        if(!jn_last || strcmp(text_of(jn_last, "node"), text_of(jn_row, "node")) != 0 ||
                strcmp(text_of(jn_last, "name"), text_of(jn_row, "name")) != 0) {
            json_array_append(jn_newest, jn_row);
            jn_last = jn_row;
            copies = 0;
            damaged = 0;
            arriving = "";
        }
        if(strcmp(text_of(jn_row, "state"), "arriving") == 0) {
            arriving = text_of(jn_row, "copy_id");
        } else if(strcmp(text_of(jn_row, "state"), "whole") == 0) {
            if(copies == 0 && jn_last != jn_row) {
                json_array_set(jn_newest, last - 1, jn_row);
                jn_last = jn_row;
            }
            copies++;
            damaged += is_damaged(jn_row)? 1: 0;
        }
        json_object_set_new(jn_last, "copies", json_integer(copies));
        json_object_set_new(jn_last, "damaged_copies", json_integer(damaged));
        json_object_set_new(jn_last, "arriving_copy_id", json_string(arriving));
    }
    JSON_DECREF(jn_rows)
    return jn_newest;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_list_copies(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *node = kw_get_str(gobj, kw, "copy_node", "", 0);
    const char *name = kw_get_str(gobj, kw, "copy_name", "", 0);
    json_t *jn_unread = json_object();
    json_t *jn_rows = list_rows(gobj, node, name, jn_unread);
    int unread = (int)json_object_size(jn_unread);
    JSON_DECREF(jn_unread)
    if(!jn_rows) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: a directory of the copies cannot be read, see the log", gobj_yuno_role_plus_name()),
            0,
            0,
            kw  // owned
        );
    }
    int late = 0;
    int damaged = 0;
    char last_source[2*NAME_MAX + 2] = "";
    char source[2*NAME_MAX + 2];
    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        damaged += is_damaged(jn_row)? 1: 0;
        snprintf(source, sizeof(source), "%s/%s", text_of(jn_row, "node"), text_of(jn_row, "name"));
        if(strcmp(source, last_source) != 0) {
            snprintf(last_source, sizeof(last_source), "%s", source);
            late += json_is_true(json_object_get(jn_row, "late"))? 1: 0;
        }
    }
    int copies = (int)json_array_size(jn_rows);
    if(kw_get_bool(gobj, kw, "newest", 0, 0)) {
        jn_rows = newest_rows(jn_rows);
    }

    return msg_iev_build_response(
        gobj,
        0,
        unread? json_sprintf("%s: %d copies, %d sources late, %d copies damaged. The copies of %d nodes cannot be read, see the log",
            gobj_yuno_role_plus_name(), copies, late, damaged, unread):
        json_sprintf("%s: %d copies, %d sources late, %d copies damaged",
            gobj_yuno_role_plus_name(), copies, late, damaged),
        0,
        jn_rows,
        kw  // owned
    );
}

/***************************************************************************
 *  The row of a copy, yours. With no copy_id, the newest one that is whole.
 *  NULL: there is none, or the copies cannot be read (logged): `not_read`
 ***************************************************************************/
PRIVATE json_t *find_row(hgobj gobj, const char *node, const char *name, const char *copy_id, BOOL *not_read)
{
    *not_read = FALSE;
    if(!node[0] || !name[0]) {
        return NULL;    // it would be the one of any source
    }
    json_t *jn_rows = list_rows(gobj, node, name, NULL);
    json_t *jn_found = NULL;
    *not_read = !jn_rows;
    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        const char *state = text_of(jn_row, "state");
        if(copy_id[0]? strcmp(copy_id, text_of(jn_row, "copy_id")) == 0: strcmp(state, "whole") == 0) {
            jn_found = json_incref(jn_row);     // the newest is the first
            break;
        }
    }
    JSON_DECREF(jn_rows)
    return jn_found;
}

/***************************************************************************
 *  The comment of a command about a copy that cannot be looked for (yours)
 ***************************************************************************/
PRIVATE json_t *copies_not_read(const char *node)
{
    return json_sprintf("%s: the copies of the node '%s' cannot be read, see the log",
        gobj_yuno_role_plus_name(), node);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_check_copy(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *node = kw_get_str(gobj, kw, "copy_node", "", 0);
    const char *name = kw_get_str(gobj, kw, "copy_name", "", 0);
    BOOL not_read = FALSE;
    json_t *jn_row = find_row(gobj, node, name, kw_get_str(gobj, kw, "copy_id", "", 0), &not_read);
    json_t *jn_comment = NULL;
    int result = 0;
    if(!gobj_is_playing(gobj)) {
        result = -1;
        jn_comment = json_sprintf("%s: not playing, it checks nothing", gobj_yuno_role_plus_name());
    } else if(not_read) {
        result = -1;
        jn_comment = copies_not_read(node);
    } else if(!jn_row || strcmp(text_of(jn_row, "state"), "whole") != 0) {
        result = -1;
        jn_comment = json_sprintf("%s: there is no such copy, or it is not whole, see list-copies",
            gobj_yuno_role_plus_name());
    } else {
        json_t *jn_newest = find_row(gobj, node, name, "", &not_read);
        queue_check(gobj, jn_row, strcmp(text_of(jn_newest, "copy_id"), text_of(jn_row, "copy_id")) == 0);
        JSON_DECREF(jn_newest)
        jn_comment = json_sprintf("%s: the copy %s of '%s/%s' will be read, see the result in list-copies",
            gobj_yuno_role_plus_name(), text_of(jn_row, "copy_id"), node, name);
    }
    JSON_DECREF(jn_row)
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
 *
 ***************************************************************************/
PRIVATE json_t *cmd_test_restore(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    const char *node = kw_get_str(gobj, kw, "copy_node", "", 0);
    const char *name = kw_get_str(gobj, kw, "copy_name", "", 0);
    BOOL not_read = FALSE;
    json_t *jn_row = find_row(gobj, node, name, "", &not_read);
    json_t *jn_comment = NULL;
    int result = -1;
    if(!gobj_is_playing(gobj)) {
        jn_comment = json_sprintf("%s: not playing, it tests nothing", gobj_yuno_role_plus_name());
    } else if(!can_test(gobj)) {
        jn_comment = json_sprintf("%s: this keeper tests no copy, it has no good restore_test_directory",
            gobj_yuno_role_plus_name());
    } else if(not_read) {
        jn_comment = copies_not_read(node);
    } else if(!jn_row) {
        jn_comment = json_sprintf("%s: there is no whole copy of '%s/%s', see list-copies",
            gobj_yuno_role_plus_name(), node, name);
    } else {
        result = 0;
        test_copy(gobj, jn_row);
        jn_comment = json_sprintf("%s: the copy %s of '%s/%s' will be restored in a test, see restore_state in list-copies",
            gobj_yuno_role_plus_name(), text_of(jn_row, "copy_id"), node, name);
    }
    JSON_DECREF(jn_row)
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
 *  A copy that is arriving goes too: its sender is told, and tries it again
 ***************************************************************************/
PRIVATE json_t *cmd_delete_copy(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *node = kw_get_str(gobj, kw, "copy_node", "", 0);
    const char *name = kw_get_str(gobj, kw, "copy_name", "", 0);
    const char *copy_id = kw_get_str(gobj, kw, "copy_id", "", 0);
    BOOL not_read = FALSE;
    json_t *jn_row = copy_id[0]? find_row(gobj, node, name, copy_id, &not_read): NULL;
    json_t *jn_comment = NULL;
    int result = -1;
    char node_directory[PATH_MAX];
    if(!gobj_is_playing(gobj)) {
        jn_comment = json_sprintf("%s: not playing, it deletes nothing", gobj_yuno_role_plus_name());
    } else if(not_read) {
        jn_comment = copies_not_read(node);
    } else if(!jn_row || strcmp(text_of(jn_row, "state"), "missing") == 0) {
        jn_comment = json_sprintf("%s: there is no such copy, see list-copies", gobj_yuno_role_plus_name());
    } else {
        receiving_t *receiving = receiving_of_copy(gobj, node, name, copy_id);
        if(receiving) {
            refuse_copy(gobj, receiving->channel_gobj, receiving->channel, receiving->copy, receiving->try_number,
                "somebody deleted it in the keeper while it arrived", FALSE);
        }
        if(build_path(node_directory, sizeof(node_directory), priv->copies_directory, node, NULL) &&
                tr2_delete_kept_copy(gobj, node_directory, name, copy_id) == 0) {
            result = 0;
            queue_removal(gobj, node, name);
            look_at_source(gobj, node, name);
        }
        jn_comment = result == 0?
            json_sprintf("%s: the copy %s of '%s/%s' is deleted, its files go in the background",
                gobj_yuno_role_plus_name(), copy_id, node, name):
            json_sprintf("%s: the copy %s of '%s/%s' cannot be deleted, see the log",
                gobj_yuno_role_plus_name(), copy_id, node, name);
    }
    JSON_DECREF(jn_row)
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
 *  The directories in one, with a name that is not hidden: yours. NULL: it
 *  cannot be read (logged), and that is not that there are none
 ***************************************************************************/
PRIVATE json_t *subdirectories(hgobj gobj, const char *directory)
{
    char path[PATH_MAX];
    DIR *dir = opendir(directory);
    if(!dir) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read a directory of the copies",
            "path",         "%s", directory,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return NULL;
    }
    json_t *jn_names = json_array();
    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {
        if(is_plain_name(entry->d_name) && strcmp(entry->d_name, "lost+found") != 0 &&
                build_path(path, sizeof(path), directory, entry->d_name, NULL) && is_directory(path)) {
            json_array_append_new(jn_names, json_string(entry->d_name));
        }
    }
    int err = errno;
    closedir(dir);
    if(err != 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read a directory of the copies to its end",
            "path",         "%s", directory,
            "errno",        "%d", err,
            "serrno",       "%s", strerror(err),
            NULL
        );
        JSON_DECREF(jn_names)
    }
    return jn_names;
}

/***************************************************************************
 *  Hours that the newest copy of a source can have, 0: nobody said it
 ***************************************************************************/
PRIVATE json_int_t expected_hours(hgobj gobj, const char *node, const char *name)
{
    json_t *jn_names = json_object_get(gobj_read_json_attr(gobj, "expected_copies"), node);
    return MAX(json_integer_value(json_object_get(jn_names, name)), 0);
}

/***************************************************************************
 *  By node and name, the newest copy first
 ***************************************************************************/
PRIVATE int cmp_rows(const void *a, const void *b)
{
    json_t *ja = *(json_t **)a;
    json_t *jb = *(json_t **)b;
    int ret = strcmp(text_of(ja, "node"), text_of(jb, "node"));
    if(ret == 0) {
        ret = strcmp(text_of(ja, "name"), text_of(jb, "name"));
    }
    if(ret == 0) {
        json_int_t ta = number_of(ja, "t");
        json_int_t tb = number_of(jb, "t");
        ret = ta < tb? 1: ta > tb? -1: 0;
    }
    return ret;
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
 *  A source that is expected, and there is nothing of it
 ***************************************************************************/
PRIVATE json_t *missing_row(const char *node, const char *name)
{
    return json_pack(
        "{s:s, s:s, s:s, s:s, s:s, s:s, s:i, s:s, s:i, s:i, s:i, s:i, s:s, s:b, s:s, s:s, s:i, s:i, s:[], s:i, s:i}",
        "node", node,
        "node_uuid", "",
        "name", name,
        "kind", "",
        "origin", "",
        "copy_id", "",
        "t", 0,
        "state", "missing",
        "files", 0,
        "bytes", 0,
        "bytes_new", 0,
        "arrived_t", 0,
        "path", "",
        "encrypted", 0,
        "min_read_version", "",
        "check", "",
        "checked_t", 0,
        "damaged_files", 0,
        "damaged",
        "files_here", 0,
        "bytes_here", 0
    );
}

/***************************************************************************
 *  Is this copy in the hands of the check, or does it wait for it?
 ***************************************************************************/
PRIVATE BOOL is_checking(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(strcmp(text_of(priv->jn_checking, "path"), path) == 0) {
        return TRUE;
    }
    size_t idx; json_t *jn_waits;
    json_array_foreach(priv->jn_checks, idx, jn_waits) {
        if(strcmp(text_of(jn_waits, "path"), path) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The rows of list-copies, yours. Of a node and of a name, "" all of them.
 *  A node whose copies cannot be read (logged) has no rows, and is a key of
 *  `jn_unread` (not yours, can be NULL). NULL: no node can be read (logged)
 ***************************************************************************/
PRIVATE json_t *list_rows(hgobj gobj, const char *of_node, const char *of_name, json_t *jn_unread)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char node_directory[PATH_MAX];
    char source[2*NAME_MAX + 2];
    time_t now = time_in_seconds();
    json_t *jn_rows = json_array();
    json_t *jn_newest = json_object();      // source -> the time of its newest copy that is whole
    json_t *jn_there = json_object();       // the sources with something
    json_t *jn_nodes = of_node[0]? json_array(): subdirectories(gobj, priv->copies_directory);
    json_t *jn_not_read = json_object();    // node -> true
    if(is_plain_name(of_node)) {
        json_array_append_new(jn_nodes, json_string(of_node));
    }
    size_t idx; json_t *jn_node;
    json_array_foreach(jn_nodes, idx, jn_node) {
        const char *node = json_string_value(jn_node);
        if(!build_path(node_directory, sizeof(node_directory), priv->copies_directory, node, NULL)) {
            continue;   // Error already logged
        }
        json_t *jn_kept = tr2_list_kept_copies(gobj, node_directory, of_name);
        if(!jn_kept) {
            json_object_set_new(jn_not_read, node, json_true());    // Error already logged
            continue;
        }
        size_t idx2; json_t *jn_row;
        json_array_foreach(jn_kept, idx2, jn_row) {
            const char *name = text_of(jn_row, "name");
            const char *copy_id = text_of(jn_row, "copy_id");
            receiving_t *receiving = receiving_of_copy(gobj, node, name, copy_id);
            json_t *jn_report = receiving? tr2_arriving_report(receiving->arriving): NULL;
            json_object_set(jn_row, "node", jn_node);
            if(jn_report && strcmp(text_of(jn_row, "state"), "arriving") == 0) {
                json_object_set(jn_row, "files_here", json_object_get(jn_report, "files_here"));
                json_object_set(jn_row, "bytes_here", json_object_get(jn_report, "bytes_here"));
                json_object_set(jn_row, "bytes_new", json_object_get(jn_report, "bytes_new"));
            }
            JSON_DECREF(jn_report)
            if(is_checking(gobj, text_of(jn_row, "path"))) {
                json_object_set_new(jn_row, "check", json_string("checking"));
            }
            snprintf(source, sizeof(source), "%s/%s", node, name);
            json_object_set_new(jn_there, source, json_true());
            if(strcmp(text_of(jn_row, "state"), "whole") == 0 &&
                    number_of(jn_row, "t") > number_of(jn_newest, source)) {
                json_object_set(jn_newest, source, json_object_get(jn_row, "t"));
            }
            json_array_append(jn_rows, jn_row);
        }
        JSON_DECREF(jn_kept)
    }
    json_object_update(jn_unread, jn_not_read);
    size_t unread = json_object_size(jn_not_read);
    BOOL nothing = (!jn_nodes || (unread > 0 && unread == json_array_size(jn_nodes)))? TRUE: FALSE;
    JSON_DECREF(jn_nodes)
    if(nothing) {
        JSON_DECREF(jn_not_read)
        JSON_DECREF(jn_newest)
        JSON_DECREF(jn_there)
        JSON_DECREF(jn_rows)
        return NULL;    // Error already logged
    }

    const char *node; json_t *jn_names;
    json_object_foreach(gobj_read_json_attr(gobj, "expected_copies"), node, jn_names) {
        const char *name; json_t *jn_hours;
        json_object_foreach(jn_names, name, jn_hours) {
            snprintf(source, sizeof(source), "%s/%s", node, name);
            if((of_node[0] && strcmp(of_node, node) != 0) || (of_name[0] && strcmp(of_name, name) != 0) ||
                    json_object_get(jn_not_read, node)) {
                continue;
            }
            if(json_integer_value(jn_hours) > 0 && !json_object_get(jn_there, source)) {
                json_array_append_new(jn_rows, missing_row(node, name));
            }
        }
    }

    json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        snprintf(source, sizeof(source), "%s/%s", text_of(jn_row, "node"), text_of(jn_row, "name"));
        json_int_t hours = expected_hours(gobj, text_of(jn_row, "node"), text_of(jn_row, "name"));
        json_int_t t = number_of(jn_newest, source);
        if(t == 0) {
            t = number_of(json_object_get(priv->jn_sources, source), "first_t");
        }
        json_t *jn_restore = json_object_get(json_object_get(priv->jn_sources, source), "restore");
        json_object_set_new(jn_row, "restore_test_days", json_integer(days_of_tests(gobj)));
        json_object_set_new(jn_row, "restore_late", json_boolean(restore_is_late(gobj, jn_restore, (json_int_t)now)));
        json_object_set_new(jn_row, "restore_state",
            json_string(json_object_get(priv->jn_testing, source)? "testing": text_of(jn_restore, "state")));
        json_object_set_new(jn_row, "restore_error", json_string(text_of(jn_restore, "error")));
        json_object_set_new(jn_row, "restore_tested_t", json_integer(number_of(jn_restore, "tested_t")));
        json_object_set_new(jn_row, "restore_tested_copy_id", json_string(text_of(jn_restore, "tested_copy_id")));
        json_object_set_new(jn_row, "restored_t", json_integer(number_of(jn_restore, "restored_t")));
        json_object_set_new(jn_row, "restored_copy_id", json_string(text_of(jn_restore, "restored_copy_id")));
        json_object_set_new(jn_row, "expected_hours", json_integer(hours));
        json_object_set_new(jn_row, "late",
            json_boolean(hours > 0 && t > 0 && (json_int_t)now - t > hours*60*60));
    }
    JSON_DECREF(jn_not_read)
    JSON_DECREF(jn_newest)
    JSON_DECREF(jn_there)
    return sort_rows(jn_rows);
}

/***************************************************************************
 *  An alert of the yuno, on its changes only
 ***************************************************************************/
PRIVATE void say_alert(hgobj gobj, BOOL on, const char *why, const char *id, const char *detail)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char key[PATH_MAX];
    snprintf(key, sizeof(key), "%s %s", why, id);
    BOOL said = json_object_get(priv->jn_alerts, key)? TRUE: FALSE;
    if(on == said || !gobj_has_event(gobj_yuno(), EV_YUNO_ALERT, 0)) {
        return;     // said already, or a yuno that is no C_YUNO
    }
    if(on) {
        json_object_set_new(priv->jn_alerts, key, json_pack("{s:s, s:s, s:i}", "why", why, "id", id, "until", 0));
    }
    gobj_send_event(gobj_yuno(), EV_YUNO_ALERT, json_pack("{s:b, s:s, s:s, s:s}",
        "alert", on,
        "why", why,
        "id", id,
        "detail", detail
    ), gobj);
    if(!on) {
        json_object_del(priv->jn_alerts, key);
    }
}

/***************************************************************************
 *  The disk had no room for a copy. Nobody says that there is room again: the
 *  alert is over some time after the last copy that was refused
 ***************************************************************************/
PRIVATE void say_disk_low(hgobj gobj, const char *source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char key[PATH_MAX];
    say_alert(gobj, TRUE, "copies_disk_low", source, "a copy was refused, the disk of the copies has no room for it");
    snprintf(key, sizeof(key), "copies_disk_low %s", source);
    json_t *jn_alert = json_object_get(priv->jn_alerts, key);
    if(jn_alert) {
        json_object_set_new(jn_alert, "until", json_integer((json_int_t)start_msectimer(DISK_LOW_S*1000)));
    }
}

/***************************************************************************
 *  What is known of a source, not yours. A time that has not come is of a clock
 *  that was wrong: with it the checks would stop until that time
 ***************************************************************************/
PRIVATE json_t *known_source(hgobj gobj, const char *source, json_int_t now)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_source = json_object_get(priv->jn_sources, source);
    if(!jn_source) {
        jn_source = json_pack("{s:I, s:I}", "first_t", now, "checked_t", (json_int_t)0);
        json_object_set_new(priv->jn_sources, source, jn_source);
        priv->sources_changed = TRUE;
    }
    if(number_of(jn_source, "first_t") > now + TR2_CLOCKS_APART_S) {
        json_object_set_new(jn_source, "first_t", json_integer(now));
        priv->sources_changed = TRUE;
    }
    if(number_of(jn_source, "checked_t") > now + TR2_CLOCKS_APART_S) {
        json_object_set_new(jn_source, "checked_t", json_integer(0));
        priv->sources_changed = TRUE;
    }
    json_t *jn_restore = json_object_get(jn_source, "restore");
    if(number_of(jn_restore, "tested_t") > now + TR2_CLOCKS_APART_S) {
        json_object_set_new(jn_restore, "tested_t", json_integer(0));
        priv->sources_changed = TRUE;
    }
    const char *times[] = {"since_t", "restored_t", NULL};     // of `restore_late`
    for(int i = 0; times[i]; i++) {
        if(number_of(jn_restore, times[i]) > now + TR2_CLOCKS_APART_S) {
            json_object_set_new(jn_restore, times[i], json_integer(now));
            priv->sources_changed = TRUE;
        }
    }
    return jn_source;
}

/***************************************************************************
 *  Is "<node>/<name>", or a copy of it, of what was looked at, a "<node>" or a
 *  "<node>/<name>"?
 ***************************************************************************/
PRIVATE BOOL is_of_source(const char *id, const char *source)
{
    size_t len = strlen(source);
    return (strncmp(id, source, len) == 0 && (id[len] == 0 || id[len] == '/'))? TRUE: FALSE;
}

/***************************************************************************
 *  The node of a "<node>/<name>", or of a copy of it
 ***************************************************************************/
PRIVATE const char *node_of(const char *id, char *node, size_t size)
{
    snprintf(node, size, "%.*s", (int)strcspn(id, "/"), id);
    return node;
}

/***************************************************************************
 *  Look at the copies of a node, or of one of its sources: the alerts, and the
 *  checks that are due. Return the seconds until the next look that they need
 ***************************************************************************/
PRIVATE json_int_t look_at_copies(hgobj gobj, const char *of_node, const char *of_name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char looked[2*NAME_MAX + 2];
    snprintf(looked, sizeof(looked), "%s%s%s", of_node, of_name[0]? "/": "", of_name);
    char source[2*NAME_MAX + 2];
    char last_source[2*NAME_MAX + 2] = "";
    char id[3*NAME_MAX];
    char detail[4*NAME_MAX];
    json_int_t now = (json_int_t)time_in_seconds();
    json_int_t next = LOOK_S;
    json_t *jn_rows = list_rows(gobj, of_node, of_name, NULL);
    BOOL unread = jn_rows? FALSE: TRUE;     // Error already logged. What is known of its sources, and its alerts, stay
    json_t *jn_known = json_object();       // the sources of now
    json_t *jn_on = json_object();          // the alerts of now

    size_t idx; json_t *jn_row;
    json_array_foreach(jn_rows, idx, jn_row) {
        const char *node = text_of(jn_row, "node");
        const char *name = text_of(jn_row, "name");
        BOOL whole = strcmp(text_of(jn_row, "state"), "whole") == 0? TRUE: FALSE;
        snprintf(source, sizeof(source), "%s/%s", node, name);

        json_t *jn_source = known_source(gobj, source, now);
        if(whole && is_damaged(jn_row)) {
            snprintf(id, sizeof(id), "copy_damaged %s/%s", source, text_of(jn_row, "copy_id"));
            json_object_set_new(jn_on, id, json_true());
            say_alert(gobj, TRUE, "copy_damaged", id + strlen("copy_damaged "),
                "files of a kept copy are not the ones that arrived, see list-copies: the next copy brings them again");
        }

        /*
         *  Of a source, its first row: the newest that is whole, or if there is
         *  none the first one
         */
        BOOL seen = json_object_get(jn_known, source)? TRUE: FALSE;
        if(!seen) {
            json_object_set_new(jn_known, source, json_true());
        }
        if(whole && strcmp(source, last_source) != 0) {
            snprintf(last_source, sizeof(last_source), "%s", source);
            json_int_t since_t = MAX(number_of(jn_source, "checked_t"), number_of(jn_source, "first_t"));
            json_int_t left = since_t + priv->check_days*DAY_S - now;
            if(priv->check_days > 0 && left <= 0) {
                if(test_msectimer(priv->t_check_again) || priv->t_check_again == 0) {
                    queue_check(gobj, jn_row, TRUE);
                }
            } else if(priv->check_days > 0) {
                next = MIN(next, left);
            }
            next = MIN(next, look_at_test(gobj, jn_row, jn_source, now));
        }
        if(!seen && can_test(gobj) && strcmp(text_of(json_object_get(jn_source, "restore"), "state"), "failed") == 0) {
            json_t *jn_restore = json_object_get(jn_source, "restore");
            snprintf(id, sizeof(id), "restore_failed %s", source);
            snprintf(detail, sizeof(detail), "the copy %s of it cannot be restored: %s, see list-copies",
                text_of(jn_restore, "tested_copy_id"), text_of(jn_restore, "error"));
            json_object_set_new(jn_on, id, json_true());
            say_alert(gobj, TRUE, "restore_failed", source, detail);
        }
        if(!seen && json_is_true(json_object_get(jn_row, "restore_late")) &&
                strcmp(text_of(json_object_get(jn_source, "restore"), "state"), "not_done") == 0) {
            json_t *jn_restore = json_object_get(jn_source, "restore");
            snprintf(id, sizeof(id), "restore_late %s", source);
            snprintf(detail, sizeof(detail), "no restore test of it could be done in the last %d days: %s, see list-copies",
                (int)number_of(jn_row, "restore_test_days"), text_of(jn_restore, "error"));
            json_object_set_new(jn_on, id, json_true());
            say_alert(gobj, TRUE, "restore_late", source, detail);
        }
        json_int_t hours = number_of(jn_row, "expected_hours");
        if(hours > 0 && !json_is_true(json_object_get(jn_row, "late"))) {
            json_int_t t = whole? number_of(jn_row, "t"): number_of(jn_source, "first_t");
            json_int_t left = t + hours*60*60 - now;
            if(left > 0) {
                next = MIN(next, left + 1);
            }
        } else if(hours > 0 && !seen) {
            snprintf(id, sizeof(id), "copy_late %s", source);
            snprintf(detail, sizeof(detail), "no copy of '%s' of the node '%s' in the last %d hours",
                name, node, (int)hours);
            json_object_set_new(jn_on, id, json_true());
            say_alert(gobj, TRUE, "copy_late", source, detail);
        }
    }
    JSON_DECREF(jn_rows)

    const char *key; json_t *jn_value; void *tmp;
    json_object_foreach_safe(priv->jn_sources, tmp, key, jn_value) {
        if(is_of_source(key, looked) && !json_object_get(jn_known, key) && !unread) {
            json_object_del(priv->jn_sources, key);     // nothing of it, and nobody expects it
            priv->sources_changed = TRUE;
        }
    }
    json_object_foreach_safe(priv->jn_alerts, tmp, key, jn_value) {
        uint64_t until = (uint64_t)number_of(jn_value, "until");
        if(!is_of_source(text_of(jn_value, "id"), looked) || json_object_get(jn_on, key) ||
                (until? !test_msectimer(until): unread)) {
            continue;
        }
        char why[NAME_MAX];
        snprintf(id, sizeof(id), "%s", text_of(jn_value, "id"));    // say_alert() deletes them
        snprintf(why, sizeof(why), "%s", text_of(jn_value, "why"));
        say_alert(gobj, FALSE, why, id, until? "no copy was refused for that in the last hours": "it is good again");
    }
    JSON_DECREF(jn_known)
    JSON_DECREF(jn_on)
    return next;
}

/***************************************************************************
 *  Are the copies tested?
 ***************************************************************************/
PRIVATE BOOL can_test(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return (priv->gobj_tester && gobj_is_running(priv->gobj_tester))? TRUE: FALSE;
}

/***************************************************************************
 *  The days between two tests of a source. 0: the keeper tests none alone
 ***************************************************************************/
PRIVATE json_int_t days_of_tests(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return can_test(gobj)? MAX(priv->restore_test_days, 0): 0;
}

/***************************************************************************
 *  Had a source no good test for too long? A test that was not good has a day
 *  for another one
 ***************************************************************************/
PRIVATE BOOL restore_is_late(hgobj gobj, json_t *jn_restore, json_int_t now)
{
    json_int_t restored_t = number_of(jn_restore, "restored_t");
    if(restored_t == 0) {
        restored_t = number_of(jn_restore, "since_t");
    }
    json_int_t days = days_of_tests(gobj);
    return (days > 0 && restored_t > 0 && now - restored_t > days*DAY_S + TEST_AGAIN_S)? TRUE: FALSE;
}

/***************************************************************************
 *  What is known of the restore tests of a source, not yours. If it had no good
 *  one, `restore_late` counts from `since_t`, the first time that is asked here
 ***************************************************************************/
PRIVATE json_t *restore_of_source(hgobj gobj, json_t *jn_source, json_int_t now)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_restore = json_object_get(jn_source, "restore");
    if(!json_is_object(jn_restore)) {
        jn_restore = json_object();
        json_object_set_new(jn_source, "restore", jn_restore);
    }
    if(number_of(jn_restore, "restored_t") <= 0 && number_of(jn_restore, "since_t") <= 0) {
        json_object_set_new(jn_restore, "since_t", json_integer(now));
        priv->sources_changed = TRUE;
    }
    return jn_restore;
}

/***************************************************************************
 *  `directory` is a real path. One that is not there has nothing inside
 ***************************************************************************/
PRIVATE BOOL is_inside(const char *directory, const char *of)
{
    char real[PATH_MAX];
    if(empty_string(of) || !realpath(of, real)) {
        return FALSE;
    }
    size_t len = strlen(real);
    return (strncmp(directory, real, len) == 0 && (directory[len] == 0 || directory[len] == '/'))? TRUE: FALSE;
}

/***************************************************************************
 *  The real path that a directory not made yet will have: the one of its
 *  deepest part that is there, and the rest as it is written
 ***************************************************************************/
PRIVATE BOOL real_path_to_be(hgobj gobj, const char *directory, char *real, size_t realsize)
{
    char there[PATH_MAX];
    char real_there[PATH_MAX];
    if(directory[0] == '/' && build_path(there, sizeof(there), directory, NULL)) {
        size_t len = strlen(there);
        struct stat st;
        BOOL known = TRUE;
        while(known && !realpath(len? there: "/", real_there)) {
            char *name = strrchr(there, '/');
            known = errno == ENOENT && name && lstat(there, &st) < 0 &&     // not a link to nothing
                strcmp(name, "/..") != 0 && strcmp(name, "/.") != 0;
            if(known) {
                *name = 0;
                len = strlen(there);
            }
        }
        if(known) {
            return build_path(real, realsize, real_there, directory + len, NULL)? TRUE: FALSE;  // Error already logged
        }
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "Cannot know the real path of a directory that is not made yet",
        "directory",    "%s", directory,
        NULL
    );
    return FALSE;
}

/***************************************************************************
 *  A test begins with the removal of what the one before left: `tests` is a
 *  real path, and these names are the ones of `tr2restore --test`
 ***************************************************************************/
PRIVATE BOOL is_removed_by_tests(hgobj gobj, const char *tests, const char *directory)
{
    const char *names[] = {".restore-test", ".restore-test.new", NULL};
    char real[PATH_MAX];
    if(empty_string(directory)) {
        return FALSE;
    }
    if(!realpath(directory, real) && !real_path_to_be(gobj, directory, real, sizeof(real))) {
        return TRUE;    // Error already logged
    }
    for(int i = 0; names[i]; i++) {
        char removed[PATH_MAX];
        if(!build_path(removed, sizeof(removed), tests, names[i], NULL)) {
            return TRUE;    // Error already logged
        }
        size_t len = strlen(removed);
        if(strncmp(real, removed, len) == 0 && (real[len] == 0 || real[len] == '/')) {
            return TRUE;
        }
    }
    return FALSE;
}

/***************************************************************************
 *  The directory of the tests is made if it is not there. A copy restored
 *  among the copies, or the batches, is one more node for this keeper
 ***************************************************************************/
PRIVATE BOOL is_good_for_tests(hgobj gobj, const char *directory)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char tests[PATH_MAX];
    const char *refused = NULL;
    if(directory[0] != '/') {
        refused = "restore_test_directory must be an absolute path: NO copy is tested";
    } else if(!is_directory(directory) && mkrdir(directory, 02770) < 0) {
        return FALSE;   // Error already logged
    } else if(!realpath(directory, tests)) {
        refused = "restore_test_directory cannot be read: NO copy is tested";
    } else if(is_inside(tests, priv->copies_directory)) {
        refused = "restore_test_directory is inside copies_directory: NO copy is tested";
    } else if(is_removed_by_tests(gobj, tests, priv->copies_directory)) {
        refused = "copies_directory is where the tests restore a copy, and they remove it: NO copy is tested";
    } else {
        size_t idx; json_t *jn_other;
        json_array_foreach(gobj_read_json_attr(gobj, "other_directories"), idx, jn_other) {
            if(is_inside(tests, json_string_value(jn_other))) {
                refused = "restore_test_directory is inside backup_directory or replicas_directory: NO copy is tested";
            } else if(is_removed_by_tests(gobj, tests, json_string_value(jn_other))) {
                refused = "backup_directory or replicas_directory is where the tests restore a copy, and they remove it: NO copy is tested";
            }
        }
    }
    if(refused) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", refused,
            "restore_test_directory", "%s", directory,
            "copies_directory", "%s", priv->copies_directory,
            NULL
        );
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  A copy for the tester, one of each source at a time
 ***************************************************************************/
PRIVATE void test_copy(hgobj gobj, json_t *jn_row)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char source[2*NAME_MAX + 2];
    snprintf(source, sizeof(source), "%s/%s", text_of(jn_row, "node"), text_of(jn_row, "name"));
    if(!json_object_get(priv->jn_testing, source)) {
        json_object_set_new(priv->jn_testing, source, json_true());
        gobj_send_event(priv->gobj_tester, EV_TEST_COPY, json_pack("{s:s, s:s, s:s}",
            "source", source,
            "copy_id", text_of(jn_row, "copy_id"),
            "path", text_of(jn_row, "path")
        ), gobj);
    }
}

/***************************************************************************
 *  The newest copy of a source is tested when nobody tested one of it, and
 *  each `restore_test_days`. After a test that was not good, each day. Return
 *  the seconds until that
 ***************************************************************************/
PRIVATE json_int_t look_at_test(hgobj gobj, json_t *jn_row, json_t *jn_source, json_int_t now)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->restore_test_days <= 0 || !can_test(gobj)) {
        return LOOK_S;
    }
    json_t *jn_restore = restore_of_source(gobj, jn_source, now);
    const char *state = text_of(jn_restore, "state");
    BOOL good = (strcmp(state, "ok") == 0 || strcmp(state, "encrypted") == 0)? TRUE: FALSE;
    json_int_t left = number_of(jn_restore, "tested_t") + (good? priv->restore_test_days*DAY_S: TEST_AGAIN_S) - now;
    if(left <= 0) {
        test_copy(gobj, jn_row);
        return LOOK_S;
    }
    return left;
}

/***************************************************************************
 *  The time of the next look at all the copies
 ***************************************************************************/
PRIVATE void look_again_in(hgobj gobj, json_int_t seconds)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    seconds = MAX(seconds, MIN_LOOK_S);
    priv->t_look = start_msectimer((uint64_t)seconds*1000);
    set_timeout(priv->timer, seconds*1000);
}

/***************************************************************************
 *  A source changed
 ***************************************************************************/
PRIVATE void look_at_source(hgobj gobj, const char *node, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t next = look_at_copies(gobj, node, name);
    if(priv->sources_changed) {
        save_sources(gobj);     // Error already logged
    }
    if(priv->jn_looking) {
        priv->look_next = MIN(priv->look_next, next);
    } else if(start_msectimer((uint64_t)MAX(next, MIN_LOOK_S)*1000) < priv->t_look) {
        look_again_in(gobj, next);
    }
}

/***************************************************************************
 *  Look at all the copies, a node in each turn of the loop: with hundreds of nodes,
 *  and a disk that is cold, it takes more than a minute. The nodes are the ones
 *  with something here, the expected ones, and the ones with something known
 ***************************************************************************/
PRIVATE void look_at_all_copies(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->jn_looking) {
        return;     // that one goes on
    }
    json_t *jn_nodes = subdirectories(gobj, priv->copies_directory);
    if(!jn_nodes) {
        look_again_in(gobj, LOOK_S);
        return;     // Error already logged
    }
    priv->jn_looking = json_object();
    priv->look_next = LOOK_S;
    size_t idx; json_t *jn_node;
    json_array_foreach(jn_nodes, idx, jn_node) {
        json_object_set_new(priv->jn_looking, json_string_value(jn_node), json_true());
    }
    JSON_DECREF(jn_nodes)
    char node[NAME_MAX + 1];
    const char *key; json_t *jn_value;
    json_object_foreach(gobj_read_json_attr(gobj, "expected_copies"), key, jn_value) {
        if(is_plain_name(key)) {
            json_object_set_new(priv->jn_looking, key, json_true());
        }
    }
    json_object_foreach(priv->jn_sources, key, jn_value) {
        json_object_set_new(priv->jn_looking, node_of(key, node, sizeof(node)), json_true());
    }
    json_object_foreach(priv->jn_alerts, key, jn_value) {
        json_object_set_new(priv->jn_looking, node_of(text_of(jn_value, "id"), node, sizeof(node)), json_true());
    }
    post_look(gobj);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void post_look(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->look_posted) {
        priv->look_posted = gobj_post_event(gobj, EV_LOOK_AT_COPIES, 0, gobj) < 0? FALSE: TRUE;  // Error already logged
        if(!priv->look_posted) {
            JSON_DECREF(priv->jn_looking)
            look_again_in(gobj, LOOK_S);
        }
    }
}

/***************************************************************************
 *  With a full disk, the one of before stays
 ***************************************************************************/
PRIVATE void save_sources(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char path[PATH_MAX];
    char new_path[PATH_MAX];
    priv->sources_changed = FALSE;
    if(!build_path(path, sizeof(path), priv->copies_directory, SOURCES_FILE, NULL) ||
            !build_path(new_path, sizeof(new_path), priv->copies_directory, SOURCES_FILE ".new", NULL)) {
        return;     // Error already logged
    }
    if(save_json_to_file(
        gobj,
        priv->copies_directory,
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
            "msg",          "%s", "Cannot write what is known of the sources of copies",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
}

/***************************************************************************
 *  A frame for the node of a channel: C_ARCHIVE_KEEPER sends it
 ***************************************************************************/
PRIVATE void answer(hgobj gobj, hgobj channel_gobj, json_t *jn_frame)   // jn_frame owned
{
    if(!jn_frame || !channel_gobj) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "An answer for a sender without its frame or its channel, NOT sent",
            NULL
        );
        JSON_DECREF(jn_frame)
        return;
    }
    gobj_publish_event(gobj, EV_COPY_ANSWER, json_pack("{s:o, s:{s:I}}",
        "frame", jn_frame,
        "__temp__",
            "channel_gobj", (json_int_t)(size_t)channel_gobj
    ));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE receiving_t *receiving_of_channel(hgobj gobj, const char *channel)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    receiving_t *receiving = dl_first(&priv->dl_receiving);
    while(receiving && strcmp(receiving->channel, channel) != 0) {
        receiving = dl_next(receiving);
    }
    return receiving;
}

PRIVATE receiving_t *receiving_of_source(hgobj gobj, const char *source)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    receiving_t *receiving = dl_first(&priv->dl_receiving);
    while(receiving && strcmp(receiving->source, source) != 0) {
        receiving = dl_next(receiving);
    }
    return receiving;
}

PRIVATE receiving_t *receiving_of_copy(hgobj gobj, const char *node, const char *name, const char *copy_id)
{
    char source[2*NAME_MAX + 2];
    snprintf(source, sizeof(source), "%s/%s", node, name);
    receiving_t *receiving = receiving_of_source(gobj, source);
    const char *slash = receiving? strrchr(receiving->copy, '/'): NULL;
    return (slash && strcmp(slash + 1, copy_id) == 0)? receiving: NULL;
}

/***************************************************************************
 *  It is over, whole or not: what arrived is in the disk
 ***************************************************************************/
PRIVATE void end_receiving(hgobj gobj, receiving_t *receiving)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    tr2_close_arriving(receiving->arriving);
    receiving->arriving = NULL;
    dl_delete(&priv->dl_receiving, receiving, gbmem_free);
}

/***************************************************************************
 *  The frames of a copy just refused that are on their way say nothing
 ***************************************************************************/
PRIVATE void refuse_copy(
    hgobj gobj,
    hgobj channel_gobj,
    const char *channel,
    const char *copy,
    json_int_t try_number,
    const char *why,
    BOOL own_fault
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char copy_[NAME_MAX + 32];
    char channel_[NAME_MAX + 1];
    snprintf(copy_, sizeof(copy_), "%s", copy);         // they can be of the one that ends here
    snprintf(channel_, sizeof(channel_), "%s", channel);
    if(own_fault) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "A copy cannot be kept here",
            "channel",      "%s", channel_,
            "copy",         "%s", copy_,
            "cause",        "%s", why,
            NULL
        );
    } else {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "Copy refused",
            "channel",      "%s", channel_,
            "copy",         "%s", copy_,
            "cause",        "%s", why,
            NULL
        );
    }
    receiving_t *receiving = receiving_of_channel(gobj, channel_);
    if(receiving) {
        end_receiving(gobj, receiving);
    }
    json_object_set_new(priv->jn_refused, channel_, json_string(copy_));
    answer(gobj, channel_gobj, json_pack("{s:s, s:s, s:I, s:s}",
        "cmd", "copy-refused",
        "copy", copy_,
        "try", try_number,
        "msg", why
    ));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void post_step(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->step_posted) {
        priv->step_posted = gobj_post_event(gobj, EV_KEEP_COPIES_STEP, 0, gobj) < 0? FALSE: TRUE;  // Error already logged
    }
}

PRIVATE void has_work(receiving_t *receiving)
{
    receiving->ready = TRUE;
    post_step(receiving->gobj);
}

/***************************************************************************
 *  The bytes that the transport of a channel received, of whole frames or not
 ***************************************************************************/
PRIVATE json_int_t bytes_of_link(hgobj channel_gobj)
{
    return gobj_has_bottom_attr(channel_gobj, "rxBytes")? gobj_read_integer_attr(channel_gobj, "rxBytes"): 0;
}

/***************************************************************************
 *  The time of its silence begins again
 ***************************************************************************/
PRIVATE void not_silent(receiving_t *receiving)
{
    PRIVATE_DATA *priv = gobj_priv_data(receiving->gobj);

    receiving->t_stale = priv->stale_session_timeout > 0? start_msectimer((uint64_t)priv->stale_session_timeout): 0;
    receiving->silent = FALSE;
    receiving->rx_bytes = bytes_of_link(receiving->channel_gobj);
}

/***************************************************************************
 *  Is the time of a channel over? A slow link takes longer than that for one
 *  frame, and its bytes come. And a node can wait for the disk of this one
 ***************************************************************************/
PRIVATE BOOL is_silent(receiving_t *receiving)
{
    if(!test_msectimer(receiving->t_stale)) {
        return FALSE;
    }
    json_t *jn_report = tr2_arriving_report(receiving->arriving);
    BOOL syncing = json_is_true(json_object_get(jn_report, "syncing"))? TRUE: FALSE;
    JSON_DECREF(jn_report)
    if(syncing || receiving->rx_bytes != bytes_of_link(receiving->channel_gobj)) {
        not_silent(receiving);
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The disk has something for a copy: called by the loop
 ***************************************************************************/
PRIVATE void wake_receiving(void *user_data)
{
    not_silent(user_data);      // the silence was of this side
    has_work(user_data);
}

/***************************************************************************
 *  The kernel of a sender that hangs goes on answering, so nobody closes its
 *  link. Only the channels that bring a copy are looked at: a sender with
 *  nothing to send is silent too
 ***************************************************************************/
PRIVATE void look_at_silent_channels(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    uint64_t now = time_in_milliseconds_monotonic();
    uint64_t next = 0;
    receiving_t *following;
    for(receiving_t *receiving = dl_first(&priv->dl_receiving); receiving; receiving = following) {
        following = dl_next(receiving);
        if(receiving->t_stale == 0) {
            continue;   // never
        }
        uint64_t left = HEAR_MS;
        if(!is_silent(receiving)) {
            left = receiving->t_stale > now? receiving->t_stale - now: 1;
        } else if(!receiving->silent) {
            receiving->silent = TRUE;
        } else {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PROTOCOL,
                "msg",          "%s", "A channel with no frames for stale_session_timeout is dropped: the rest of its copy comes with another link",
                "source",       "%s", receiving->source,
                "copy",         "%s", receiving->copy,
                "stale_channel","%s", receiving->channel,
                "stale_session_timeout", "%ld", (long)priv->stale_session_timeout,
                NULL
            );
            hgobj channel_gobj = receiving->channel_gobj;
            end_receiving(gobj, receiving);
            gobj_send_event(channel_gobj, EV_DROP, 0, gobj);    // `following` is of another channel
            continue;
        }
        next = next > 0? MIN(next, left): left;
    }
    if(next > 0) {
        set_timeout(priv->timer_silent, (json_int_t)next);
    }
}

/***************************************************************************
 *  "copy-begin"
 ***************************************************************************/
PRIVATE void on_begin(
    hgobj gobj,
    hgobj channel_gobj,
    const char *channel,
    const char *node,
    json_t *jn_frame
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *copy = text_of(jn_frame, "copy");
    json_int_t try_number = number_of(jn_frame, "try");
    json_object_del(priv->jn_refused, channel);
    receiving_t *receiving = receiving_of_channel(gobj, channel);
    if(receiving) {
        end_receiving(gobj, receiving);     // its sender left it
    }

    char source[2*NAME_MAX + 2];
    char node_directory[PATH_MAX];
    const char *slash = strrchr(copy, '/');
    if(!slash || slash - copy > NAME_MAX || strlen(copy) >= sizeof(receiving->copy) || strlen(channel) > NAME_MAX) {
        refuse_copy(gobj, channel_gobj, channel, copy, try_number, "its name is not <name>/<copy_id>", FALSE);
        return;
    }
    snprintf(source, sizeof(source), "%s/%.*s", node, (int)(slash - copy), copy);
    receiving_t *other = receiving_of_source(gobj, source);
    if(other) {
        if(!is_silent(other)) {
            refuse_copy(gobj, channel_gobj, channel, copy, try_number, "another channel brings a copy of the same source", FALSE);
            return;
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", "A channel with no frames for stale_session_timeout is dropped: another one brings copies of the same source",
            "source",       "%s", source,
            "channel",      "%s", channel,
            "stale_channel","%s", other->channel,
            NULL
        );
        hgobj other_channel_gobj = other->channel_gobj;
        end_receiving(gobj, other);
        gobj_send_event(other_channel_gobj, EV_DROP, 0, gobj);
    }
    if(!build_path(node_directory, sizeof(node_directory), priv->copies_directory, node, NULL)) {
        refuse_copy(gobj, channel_gobj, channel, copy, try_number, "the path of its copies is too long", TRUE);
        return;
    }

    receiving = GBMEM_MALLOC(sizeof(receiving_t));
    if(!receiving) {
        refuse_copy(gobj, channel_gobj, channel, copy, try_number, "no memory", TRUE);
        return;
    }
    char why[TR2_SHIP_WHY_SIZE];
    BOOL own_fault = FALSE;
    BOOL no_space = FALSE;
    tr2_arriving_cfg_t cfg = {
        .yev_loop = yuno_event_loop(),
        .copies_kept = (int)priv->copies_kept,
        .min_kept_days = (int)priv->min_kept_days,
        .min_free_percent = (int)priv->min_free_percent,
        .max_sources = (int)priv->max_sources_per_node,
        .window = ASK_WINDOW,
        .wake = wake_receiving,
        .user_data = receiving
    };
    receiving->arriving = tr2_open_arriving(gobj, node_directory, jn_frame, &cfg, why, &own_fault, &no_space);
    if(!receiving->arriving) {
        GBMEM_FREE(receiving)
        if(no_space) {
            say_disk_low(gobj, source);
        }
        refuse_copy(gobj, channel_gobj, channel, copy, try_number, why, own_fault && !no_space);
        return;
    }
    receiving->gobj = gobj;
    receiving->channel_gobj = channel_gobj;
    snprintf(receiving->channel, sizeof(receiving->channel), "%s", channel);
    snprintf(receiving->node, sizeof(receiving->node), "%s", node);
    snprintf(receiving->source, sizeof(receiving->source), "%s", source);
    snprintf(receiving->copy, sizeof(receiving->copy), "%s", copy);
    receiving->try_number = try_number;
    json_t *jn_report = tr2_arriving_report(receiving->arriving);
    receiving->was_here = strcmp(text_of(jn_report, "state"), "whole") == 0? TRUE: FALSE;
    JSON_DECREF(jn_report)
    receiving->begin_t = time_in_seconds();
    not_silent(receiving);
    receiving->t_ack = start_msectimer(ACK_MS);
    dl_add(&priv->dl_receiving, receiving);
    look_at_silent_channels(gobj);
    if(gobj_trace_level(gobj) & TRACE_COPIES) {
        gobj_trace_msg(gobj, "copy %s of '%s' begins", receiving->copy, node);
    }
    has_work(receiving);
}

/***************************************************************************
 *  "copy-data": the bytes are in the gbuffer
 ***************************************************************************/
PRIVATE void on_data(
    hgobj gobj,
    hgobj channel_gobj,
    const char *channel,
    json_t *jn_frame,
    gbuffer_t *gbuf     // not owned, NULL: the frame had no bytes
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *copy = text_of(jn_frame, "copy");
    json_int_t try_number = number_of(jn_frame, "try");
    receiving_t *receiving = receiving_of_channel(gobj, channel);
    if(!receiving || strcmp(receiving->copy, copy) != 0) {
        if(!json_object_get(priv->jn_refused, channel) || strcmp(text_of(priv->jn_refused, channel), copy) != 0) {
            refuse_copy(gobj, channel_gobj, channel, copy, try_number, "a part of a copy that nobody began", FALSE);
        }
        return;
    }
    if(!gbuf) {
        refuse_copy(gobj, channel_gobj, channel, copy, try_number, "a part of a file with no bytes", FALSE);
        return;
    }
    size_t size = gbuffer_leftbytes(gbuf);
    if(tr2_arriving_data(receiving->arriving, jn_frame, gbuffer_cur_rd_pointer(gbuf), size) < 0) {
        copy_failed(gobj, receiving);
        return;
    }
    receiving->bytes += (json_int_t)size;
    receiving->frames++;
    not_silent(receiving);
    has_work(receiving);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void copy_failed(hgobj gobj, receiving_t *receiving)
{
    char why[TR2_SHIP_WHY_SIZE];
    BOOL own_fault = FALSE;
    BOOL no_space = FALSE;
    snprintf(why, sizeof(why), "%s", tr2_arriving_why(receiving->arriving, &own_fault, &no_space));
    if(no_space) {
        say_disk_low(gobj, receiving->source);
    }
    refuse_copy(gobj, receiving->channel_gobj, receiving->channel, receiving->copy, receiving->try_number,
        why, own_fault && !no_space);
}

/***************************************************************************
 *  What came, for the window of the sender, and what is here
 ***************************************************************************/
PRIVATE void send_ack(hgobj gobj, receiving_t *receiving, json_t *jn_report)
{
    receiving->frames_acked = receiving->frames;
    receiving->t_ack = start_msectimer(ACK_MS);
    answer(gobj, receiving->channel_gobj, json_pack("{s:s, s:s, s:I, s:I, s:I, s:I, s:I}",
        "cmd", "copy-ack",
        "copy", receiving->copy,
        "try", receiving->try_number,
        "bytes", receiving->bytes,
        "frames", receiving->frames,
        "files_here", number_of(jn_report, "files_here"),
        "bytes_here", number_of(jn_report, "bytes_here")
    ));
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void copy_stored(hgobj gobj, receiving_t *receiving, json_t *jn_report)
{
    char source[2*NAME_MAX + 2];
    char node[NAME_MAX + 1];
    BOOL was_here = receiving->was_here;
    snprintf(source, sizeof(source), "%s", receiving->source);
    snprintf(node, sizeof(node), "%s", receiving->node);
    if(receiving->frames > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INFO,
            "msg",          "%s", "Copy kept",
            "node",         "%s", receiving->node,
            "copy",         "%s", receiving->copy,
            "files",        "%ld", (long)number_of(jn_report, "files"),
            "bytes",        "%ld", (long)number_of(jn_report, "bytes"),
            "bytes_new",    "%ld", (long)number_of(jn_report, "bytes_new"),
            "seconds",      "%ld", (long)(time_in_seconds() - receiving->begin_t),
            NULL
        );
    } else if(gobj_trace_level(gobj) & TRACE_COPIES) {
        gobj_trace_msg(gobj, "copy %s of '%s' was here", receiving->copy, receiving->node);
    }
    json_t *jn_stored = json_pack("{s:s, s:s, s:I}",
        "cmd", "copy-stored",
        "copy", receiving->copy,
        "try", receiving->try_number
    );
    hgobj channel_gobj = receiving->channel_gobj;
    end_receiving(gobj, receiving);
    say_alert(gobj, FALSE, "copies_disk_low", source, "a copy of it is whole");
    if(!was_here) {
        look_at_source(gobj, node, source + strlen(node) + 1);
    }
    answer(gobj, channel_gobj, jn_stored);
}

/***************************************************************************
 *  A slice of a copy that arrives
 ***************************************************************************/
PRIVATE void work_receiving(hgobj gobj, receiving_t *receiving)
{
    char channel[NAME_MAX + 1];
    snprintf(channel, sizeof(channel), "%s", receiving->channel);

    receiving->ready = FALSE;
    tr2_ship_t ret = tr2_arriving_step(receiving->arriving, SLICE_MS);
    json_t *jn_want;
    while((jn_want = tr2_arriving_want(receiving->arriving))) {
        json_object_set_new(jn_want, "cmd", json_string("copy-want"));
        json_object_set_new(jn_want, "try", json_integer(receiving->try_number));
        answer(gobj, receiving->channel_gobj, jn_want);
        if(receiving_of_channel(gobj, channel) != receiving) {
            return;     // the link closed under the answer
        }
    }
    json_t *jn_report = tr2_arriving_report(receiving->arriving);
    if(ret == TR2_SHIP_DONE) {
        copy_stored(gobj, receiving, jn_report);
    } else if(ret == TR2_SHIP_FAILED) {
        copy_failed(gobj, receiving);
    } else {
        if(ret == TR2_SHIP_BUSY) {
            not_silent(receiving);      // the silence is of this side
            has_work(receiving);
        }
        if(receiving->frames != receiving->frames_acked || test_msectimer(receiving->t_ack)) {
            send_ack(gobj, receiving, jn_report);
        }
    }
    JSON_DECREF(jn_report)
}

/***************************************************************************
 *  The removal of the files of the deleted copies of a source
 ***************************************************************************/
PRIVATE void queue_removal(hgobj gobj, const char *node, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_append_new(priv->jn_removals, json_pack("{s:s, s:s}", "node", node, "name", name));
    set_timeout0(priv->timer0, REST_MS);
}

PRIVATE void queue_removals(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char node_directory[PATH_MAX];
    json_t *jn_nodes = subdirectories(gobj, priv->copies_directory);
    size_t idx; json_t *jn_node;
    json_array_foreach(jn_nodes, idx, jn_node) {
        const char *node = json_string_value(jn_node);
        if(!build_path(node_directory, sizeof(node_directory), priv->copies_directory, node, NULL)) {
            continue;   // Error already logged
        }
        json_t *jn_names = subdirectories(gobj, node_directory);
        size_t idx2; json_t *jn_name;
        json_array_foreach(jn_names, idx2, jn_name) {
            queue_removal(gobj, node, json_string_value(jn_name));
        }
        JSON_DECREF(jn_names)
    }
    JSON_DECREF(jn_nodes)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void queue_check(hgobj gobj, json_t *jn_row, BOOL newest)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!is_checking(gobj, text_of(jn_row, "path"))) {
        json_object_set_new(jn_row, "newest", json_boolean(newest));
        json_array_append(priv->jn_checks, jn_row);
        set_timeout0(priv->timer0, REST_MS);
    }
}

/***************************************************************************
 *  A slice of the check that is on. Return FALSE: it is over
 ***************************************************************************/
PRIVATE BOOL work_check(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *path = text_of(priv->jn_checking, "path");
    tr2_ship_t ret = TR2_SHIP_IDLE;
    if(is_directory(path)) {        // a new copy, or delete-copy, can take it out
        ret = tr2_check_step(priv->check, SLICE_MS);
        if(ret == TR2_SHIP_BUSY) {
            return TRUE;
        }
    }
    if(ret == TR2_SHIP_DONE) {
        char source[2*NAME_MAX + 2];
        snprintf(source, sizeof(source), "%s/%s", text_of(priv->jn_checking, "node"), text_of(priv->jn_checking, "name"));
        json_t *jn_source = json_object_get(priv->jn_sources, source);
        json_t *jn_report = tr2_check_report(priv->check);
        if(json_is_true(json_object_get(priv->jn_checking, "newest"))) {    // an older one does not delay the next check
            json_object_set(jn_source, "checked_t", json_object_get(jn_report, "checked_t"));
            save_sources(gobj);
        }
        if(gobj_trace_level(gobj) & TRACE_COPIES) {
            gobj_trace_msg(gobj, "copy %s of '%s' checked: %s",
                text_of(priv->jn_checking, "copy_id"), source, text_of(jn_report, "check"));
        }
        JSON_DECREF(jn_report)
    } else if(ret == TR2_SHIP_FAILED) {
        priv->t_check_again = start_msectimer(LOOK_S*1000);     // Error already logged
    }
    tr2_close_check(priv->check);
    priv->check = NULL;
    json_t *jn_checked = priv->jn_checking;
    priv->jn_checking = NULL;       // the list does not say "checking" any more
    look_at_source(gobj, text_of(jn_checked, "node"), text_of(jn_checked, "name"));
    JSON_DECREF(jn_checked)
    return FALSE;
}

/***************************************************************************
 *  The next job of the background. Return FALSE: there is none
 ***************************************************************************/
PRIVATE BOOL next_job(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    while(json_array_size(priv->jn_removals) > 0 && !priv->removal) {
        json_t *jn_removal = json_incref(json_array_get(priv->jn_removals, 0));
        json_array_remove(priv->jn_removals, 0);
        char node_directory[PATH_MAX];
        if(build_path(node_directory, sizeof(node_directory),
                priv->copies_directory, text_of(jn_removal, "node"), NULL)) {
            priv->removal = tr2_open_removal(gobj, node_directory, text_of(jn_removal, "name"));  // Error already logged
        }
        JSON_DECREF(jn_removal)
    }
    while(!priv->removal && json_array_size(priv->jn_checks) > 0 && !priv->check) {
        priv->jn_checking = json_incref(json_array_get(priv->jn_checks, 0));
        json_array_remove(priv->jn_checks, 0);
        if(is_directory(text_of(priv->jn_checking, "path"))) {
            priv->check = tr2_open_check(gobj, text_of(priv->jn_checking, "path"));
            if(!priv->check) {
                priv->t_check_again = start_msectimer(LOOK_S*1000);     // Error already logged
            }
        }
        if(!priv->check) {
            JSON_DECREF(priv->jn_checking)
        }
    }
    return (priv->removal || priv->check)? TRUE: FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void work_in_background(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->removal) {     // before a check, that can be long: somebody can need that room
        if(tr2_removal_step(priv->removal, SLICE_MS) != TR2_SHIP_BUSY) {
            tr2_close_removal(priv->removal);       // Error already logged
            priv->removal = NULL;
        }
    } else if(priv->check) {
        work_check(gobj);
    }
    if(next_job(gobj)) {
        set_timeout0(priv->timer0, REST_MS);
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void end_background(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    tr2_close_check(priv->check);
    priv->check = NULL;
    JSON_DECREF(priv->jn_checking)
    tr2_close_removal(priv->removal);
    priv->removal = NULL;
}

/***************************************************************************
 *  A pause or a stop: what arrives goes on when its node sends it again,
 *  and the removals when this gobj plays
 ***************************************************************************/
PRIVATE void end_all_work(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    clear_timeout(priv->timer_silent);
    clear_timeout0(priv->timer0);
    JSON_DECREF(priv->jn_looking)
    if(can_test(gobj) && gobj_is_playing(priv->gobj_tester)) {
        gobj_pause(priv->gobj_tester);
    }
    json_object_clear(priv->jn_testing);
    receiving_t *receiving;
    while((receiving = dl_first(&priv->dl_receiving))) {
        end_receiving(gobj, receiving);
    }
    end_background(gobj);
    json_array_clear(priv->jn_checks);
    json_array_clear(priv->jn_removals);
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *  A frame of a copy_sender, the words of a peer
 ***************************************************************************/
PRIVATE int ac_copy_frame(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    hgobj channel_gobj = (hgobj)(size_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, KW_REQUIRED);
    const char *channel = kw_get_str(gobj, kw, "__temp__`channel", "", KW_REQUIRED);
    const char *node = kw_get_str(gobj, kw, "node", "", 0);
    const char *refused = kw_get_str(gobj, kw, "refused", "", 0);
    json_t *jn_frame = kw_get_dict(gobj, kw, "frame", 0, KW_REQUIRED);
    gbuffer_t *gbuf = (gbuffer_t *)(size_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);
    const char *cmd = text_of(jn_frame, "cmd");
    json_int_t try_number = number_of(jn_frame, "try");
    if(strlen(text_of(jn_frame, "copy")) >= sizeof(((receiving_t *)0)->copy)) {
        json_object_set_new(jn_frame, "copy", json_string(""));     // no copy has that name
    }
    const char *copy = text_of(jn_frame, "copy");

    if(!gobj_is_playing(gobj)) {
        refuse_copy(gobj, channel_gobj, channel, copy, try_number, "the keeper is not playing", FALSE);
    } else if(refused[0]) {
        refuse_copy(gobj, channel_gobj, channel, copy, try_number, refused, FALSE);
    } else if(strcmp(cmd, "copy-begin") == 0) {
        on_begin(gobj, channel_gobj, channel, node, jn_frame);
    } else if(strcmp(cmd, "copy-data") == 0) {
        on_data(gobj, channel_gobj, channel, jn_frame, gbuf);
    } else {
        refuse_copy(gobj, channel_gobj, channel, copy, try_number, "its cmd is not one of the copies", FALSE);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  What arrived stays in the disk, for the next time
 ***************************************************************************/
PRIVATE int ac_channel_closed(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *channel = kw_get_str(gobj, kw, "channel", "", KW_REQUIRED);
    receiving_t *receiving = receiving_of_channel(gobj, channel);
    if(receiving) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_CONNECT_DISCONNECT,
            "msg",          "%s", "Link of a sender closed while a copy arrives: the rest comes when it opens",
            "node",         "%s", receiving->node,
            "copy",         "%s", receiving->copy,
            NULL
        );
        end_receiving(gobj, receiving);
    }
    json_object_del(priv->jn_refused, channel);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  One copy in each turn of the loop, the ones with work in their order
 ***************************************************************************/
PRIVATE int ac_keep_copies_step(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->step_posted = FALSE;
    receiving_t *receiving = dl_first(&priv->dl_receiving);
    while(receiving && !receiving->ready) {
        receiving = dl_next(receiving);
    }
    if(receiving) {
        dl_delete(&priv->dl_receiving, receiving, NULL);
        dl_add(&priv->dl_receiving, receiving);
        work_receiving(gobj, receiving);
        receiving = dl_first(&priv->dl_receiving);
        while(receiving && !receiving->ready) {
            receiving = dl_next(receiving);
        }
        if(receiving) {
            post_step(gobj);
        }
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The next node of the look at all the copies, or its end
 ***************************************************************************/
PRIVATE int ac_look_at_copies(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->look_posted = FALSE;
    const char *next_node = json_object_iter_key(json_object_iter(priv->jn_looking));
    if(next_node) {
        char node[NAME_MAX + 1];
        snprintf(node, sizeof(node), "%s", next_node);
        json_object_del(priv->jn_looking, node);
        json_int_t next = look_at_copies(gobj, node, "");
        priv->look_next = MIN(priv->look_next, next);
        post_look(gobj);
    } else if(priv->jn_looking) {
        JSON_DECREF(priv->jn_looking)
        if(priv->sources_changed) {
            save_sources(gobj);     // Error already logged
        }
        look_again_in(gobj, priv->look_next);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The result of a restore test. It is of the source: the copy that was
 *  tested goes before the next test
 ***************************************************************************/
PRIVATE int ac_copy_tested(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *source = kw_get_str(gobj, kw, "source", "", KW_REQUIRED);
    const char *copy_id = kw_get_str(gobj, kw, "copy_id", "", KW_REQUIRED);
    const char *result = kw_get_str(gobj, kw, "result", "", KW_REQUIRED);
    json_object_del(priv->jn_testing, source);

    BOOL good = (strcmp(result, "good") == 0 || strcmp(result, "encrypted") == 0)? TRUE: FALSE;
    json_t *jn_source = json_object_get(priv->jn_sources, source);
    json_int_t now = (json_int_t)time_in_seconds();
    json_t *jn_restore = jn_source? restore_of_source(gobj, jn_source, now): NULL;
    if(jn_source && (good || is_directory(kw_get_str(gobj, kw, "path", "", KW_REQUIRED)))) {
        json_object_set_new(jn_restore, "tested_t", json_integer(now));     // tried: again in a day
        /*
         *  A test that was not done says nothing of the copy: what failed
         *  stays failed, with its alert, until a test is good. The log has
         *  why this one was not done.
         */
        if(strcmp(result, "not_done") != 0 || strcmp(text_of(jn_restore, "state"), "failed") != 0) {
            json_object_set_new(jn_restore, "state", json_string(
                strcmp(result, "good") == 0? "ok": strcmp(result, "bad") == 0? "failed": result));
            json_object_set_new(jn_restore, "error", json_string(kw_get_str(gobj, kw, "error", "", 0)));
            json_object_set_new(jn_restore, "tested_copy_id", json_string(copy_id));
        }
        if(good) {
            json_object_set_new(jn_restore, "restored_t", json_integer(now));
            json_object_set_new(jn_restore, "restored_copy_id", json_string(copy_id));
        }
        priv->sources_changed = TRUE;
    } else if(jn_source && restore_is_late(gobj, jn_restore, now) &&
            strcmp(text_of(jn_restore, "state"), "failed") != 0) {
        /*
         *  A new copy, or delete-copy, took it out in the middle. The result
         *  does not count, and the look tests the newest one. But if that is
         *  each time, no test ends: `restore_late` has to be said
         */
        json_object_set_new(jn_restore, "state", json_string("not_done"));
        json_object_set_new(jn_restore, "error", json_string(kw_get_str(gobj, kw, "error", "", 0)));
        json_object_set_new(jn_restore, "tested_copy_id", json_string(copy_id));
        priv->sources_changed = TRUE;
    }

    char node[NAME_MAX + 1];
    node_of(source, node, sizeof(node));
    look_at_source(gobj, node, source + strlen(node) + 1);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The time to look, the time of a silent channel, or the end of a rest
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_playing(gobj)) {
        if(src == priv->timer0) {
            work_in_background(gobj);
        } else if(src == priv->timer_silent) {
            look_at_silent_channels(gobj);
        } else {
            look_at_all_copies(gobj);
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
GOBJ_DEFINE_GCLASS(C_COPY_KEEPER);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_COPY_FRAME);
GOBJ_DEFINE_EVENT(EV_COPY_CHANNEL_CLOSED);
GOBJ_DEFINE_EVENT(EV_COPY_ANSWER);
GOBJ_DEFINE_EVENT(EV_KEEP_COPIES_STEP);
GOBJ_DEFINE_EVENT(EV_LOOK_AT_COPIES);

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
        {EV_COPY_FRAME,             ac_copy_frame,          0},
        {EV_KEEP_COPIES_STEP,       ac_keep_copies_step,    0},
        {EV_LOOK_AT_COPIES,         ac_look_at_copies,      0},
        {EV_COPY_TESTED,            ac_copy_tested,         0},
        {EV_TIMEOUT,                ac_timeout,             0},
        {EV_STOPPED,                0,                      0},     // timer0: nothing waits for it
        {EV_COPY_CHANNEL_CLOSED,    ac_channel_closed,      0},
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
        {EV_COPY_FRAME,             0},
        {EV_COPY_CHANNEL_CLOSED,    0},
        {EV_COPY_ANSWER,            EVF_OUTPUT_EVENT},
        {EV_KEEP_COPIES_STEP,       0},
        {EV_LOOK_AT_COPIES,         0},
        {EV_COPY_TESTED,            0},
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
PUBLIC int register_c_copy_keeper(void)
{
    return create_gclass(C_COPY_KEEPER);
}
