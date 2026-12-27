/***********************************************************************
 *          C_QIOGATE.C
 *          Qiogate GClass.
 *
 *          IOGate with persistent queue
 *
 *          Copyright (c) 2019 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <errno.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <sys/statvfs.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <stats_parser.h>
#include <helpers.h>
#include <timeranger2.h>
#include <command_parser.h>
#include <tr_queue.h>
#include "msg_ievent.h"
#include "yunetas_environment.h"
#include "c_timer.h"
#include "c_qiogate.h"
#include "c_tranger.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
/*
 *  The least poll when timeout_poll is 0 or less: a timer of 0 is no timer
 *  (C_TIMER stops), so the gate never resent what waits for its ack, nor
 *  checked its backup, and said nothing. The same floor as the reconnection
 *  of C_TCP.
 */
#define POLL_FLOOR_MS   1000

/*
 *  How often the free space of the queue's disk is checked, while messages
 *  arrive and on every poll: the poll is how a gate that refuses messages
 *  accepts them again when nothing arrives.
 */
#define DISK_CHECK_MS   1000

/*
 *  The least time between two alert emails of one gate
 */
#define ALERT_EMAIL_MS  (60*1000)

/*
 *  A queue that cannot be opened at the start is tried again on the timer,
 *  the wait doubling from QUEUE_RETRY_FIRST_MS up to QUEUE_RETRY_MAX_MS
 *  (queue_not_ready()). The gate refuses messages meanwhile.
 */
#define QUEUE_RETRY_FIRST_MS    1000
#define QUEUE_RETRY_MAX_MS      60000

/*
 *  An ack is the PEER's: the `__md_trq__` the gate sent with the message,
 *  come back. One that names no message of the queue is refused with a
 *  WARNING, at most one in this time, with the acks refused since the last
 *  one (note_refused_ack()).
 */
#define REFUSED_ACK_WARN_MS     60000

/*
 *  The most messages one call sends from the queue. What is left goes on
 *  the next turn of the loop (EV_SEND_FROM_QUEUE, posted to itself): a gate
 *  that sends a long backlog (a wide window, a bottom side open again) still
 *  reads its inputs between two batches. Up to 7.34.23 one call sent the
 *  whole window, a disk read for each message.
 */
#define SENDS_PER_TURN          1000

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int open_queue(hgobj gobj);
PRIVATE void queue_not_ready(hgobj gobj, BOOL retry);
PRIVATE void open_queue_again(hgobj gobj);
PRIVATE void say_health(hgobj gobj, const char *why, const char *detail);
PRIVATE void say_health_of_open_queue(hgobj gobj);
PRIVATE int send_batch_messages(
    hgobj gobj,
    q_msg_t *msg,
    json_t *jn_queued   // not owned
);
PRIVATE int mark_queue_range(hgobj gobj, int64_t from_rowid, int64_t to_rowid, BOOL pending);
PRIVATE int close_queue(hgobj gobj);
PRIVATE void raise_timeout_poll_to_floor(hgobj gobj);
PRIVATE void keep_unsent_msg(hgobj gobj, q_msg_t *msg, json_t *jn_queued);
PRIVATE json_t *take_unsent_msg(hgobj gobj, q_msg_t *msg);
PRIVATE void post_send_from_queue(hgobj gobj);
PRIVATE int flush_batch(hgobj gobj);
PRIVATE int send_queued_messages(hgobj gobj, q_msg_t *msg, json_t *jn_queued);
GOBJ_DECLARE_EVENT(EV_SEND_FROM_QUEUE);     // defined with the machine, below
PRIVATE BOOL queue_refuses_messages(hgobj gobj);
PRIVATE void start_refusing_messages(hgobj gobj, const char *cause, int free_percent);
PRIVATE json_int_t queue_alert_level(hgobj gobj);
PRIVATE void lower_alert_level(hgobj gobj);
PRIVATE int send_alert_email(
    hgobj gobj,
    hgobj gobj_emailsender,
    const char *subject,
    const char *message
);
PRIVATE void forget_waiting_alert_email(hgobj gobj);
PRIVATE void wait_for_the_disk(hgobj gobj, json_t *jn_ack);
PRIVATE void save_messages(hgobj gobj);
PRIVATE int post_save_messages(hgobj gobj);
GOBJ_DECLARE_EVENT(EV_SAVE_MESSAGES);       // defined with the machine, below


/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE json_t *cmd_help(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_queue_mark_pending(hgobj gobj, const char *cmd, json_t *kw, hgobj src);
PRIVATE json_t *cmd_queue_mark_notpending(hgobj gobj, const char *cmd, json_t *kw, hgobj src);

PRIVATE sdata_desc_t pm_help[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "cmd",          0,              0,          "command about you want help."),
SDATAPM (DTP_INTEGER,   "level",        0,              0,          "level=1: search in bottoms, level=2: search in all childs"),
SDATA_END()
};
PRIVATE sdata_desc_t pm_queue[] = {
/*-PM----type-----------name------------flag------------default-----description---------- */
SDATAPM (DTP_STRING,    "key",          0,              0,          "Key"),
SDATAPM (DTP_INTEGER,   "from-rowid",   0,              0,          "From rowid"),
SDATAPM (DTP_INTEGER,   "to-rowid",     0,              0,          "To rowid"),
SDATA_END()
};

PRIVATE const char *a_help[] = {"h", "?", 0};

PRIVATE sdata_desc_t command_table[] = {
/*-CMD---type-----------name----------------alias-----------items-----------json_fn---------description---------- */
SDATACM (DTP_SCHEMA,    "help",             a_help,         pm_help,        cmd_help,       "Command's help"),

SDATACM2(DTP_SCHEMA,    "queue_mark_pending", SDF_AUTHZ_X, 0,pm_queue,       cmd_queue_mark_pending, "Mark selected messages as pending (Will be resend)."),
SDATACM2(DTP_SCHEMA,    "queue_mark_notpending", SDF_AUTHZ_X, 0, pm_queue,   cmd_queue_mark_notpending,"Mark selected messages as notpending (Will NOT be send or resend)."),
SDATA_END()
};


/*---------------------------------------------*
 *      Attributes
 *---------------------------------------------*/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag------------------------default---------description---------- */
SDATA (DTP_INTEGER,     "timeout_poll",     SDF_RD,             "1000",     "Timeout polling, in milliseconds (resend of what waits for its ack, check of the backup). 0 or less: 1000"),
SDATA (DTP_INTEGER,     "timeout_backup",   SDF_RD,             "1",        "Timeout to check backup, in seconds"),

SDATA (DTP_STRING,      "tranger_path",     SDF_RD,             "",         "tranger path"),
SDATA (DTP_STRING,      "tranger_database", SDF_RD,             "",         "tranger database"),
SDATA (DTP_STRING,      "topic_name",       SDF_RD,             "",         "trq_open topic_name"),
SDATA (DTP_STRING,      "tkey",             SDF_RD,             "",         "trq_open tkey"),
SDATA (DTP_STRING,      "system_flag",      SDF_RD,             "",         "trq_open system_flag"),
SDATA (DTP_STRING,      "keys_file",        SDF_RD,             "",         "Encryption at rest: the keys_file of the C_TRANGER of the queue, the path of the file with its keys, never the keys. A store whose keys do not load cannot save a message: the queue is not opened (exitOnError, queue_ready). Empty: a plain store"),
SDATA (DTP_STRING,      "groups_keys_dir",  SDF_RD,             "",         "Encryption at rest, the key of a group: the groups_keys_dir of the C_TRANGER of the queue. Empty: no groups"),
SDATA (DTP_BOOLEAN,     "groups_autocreate",SDF_RD,             "0",        "The groups_autocreate of the C_TRANGER of the queue"),
SDATA (DTP_DICT,        "topic_groups",     SDF_RD,             "{}",       "The topic_groups of the C_TRANGER of the queue, {\"<topic_name>\": \"<group>\"}: the messages of the queue with the keys of a group (a tenant)"),
SDATA (DTP_INTEGER,     "sync_ms",          SDF_RD,             "0",        "Durability against a power cut: the sync_ms of the C_TRANGER of the queue. 0, the default: never, the kernel writes when it wants"),
SDATA (DTP_INTEGER,     "on_critical_error",SDF_RD,             "16",       "LOG_OPT_TRACE_STACK (0x0010)"),
SDATA (DTP_INTEGER,     "exitOnError",      SDF_RD,             "-1",       "What a queue that cannot be opened at the start does to the yuno (a disk, a permission, a path that cannot be made, a bad tranger_path/tranger_database/topic_name). Not 0: one ERROR, and the yuno exits with this code (-1: its watcher launches it again, from 2 s up to each 60 s, so it opens by itself when the cause is gone). 0: the gate degrades, the yuno goes on: it refuses messages (dropped_msgs, queue_ready false), says it with ONE ERROR, and tries to open the queue again from 1 s up to each 60 s"),
SDATA (DTP_STRING,      "alert_message",    SDF_WR|SDF_PERSIST, "ALERT Queuing", "Alert message"),
SDATA (DTP_INTEGER,     "max_pending_acks", SDF_WR|SDF_PERSIST|SDF_STATS, "10000", "Maximum messages pending of ack. Also in the stats, beside pending_acks"),
SDATA (DTP_INTEGER,     "max_cached_msgs",  SDF_WR|SDF_PERSIST, "50000",    "Messages queued and not sent yet whose json is kept in memory, to send them without reading them back from the disk (a backlog: a full window, a closed bottom side). 0: none kept, each one is read back"),
SDATA (DTP_INTEGER,     "max_cached_bytes", SDF_WR|SDF_PERSIST, "67108864", "The most bytes of those messages kept in memory, counted as their size in the queue's store (the json in memory takes more). A message that does not fit is read back from the disk at its send. 0: none kept"),
SDATA (DTP_INTEGER,     "batch_msgs",       SDF_WR|SDF_PERSIST|SDF_STATS, "1",  "Messages sent in one frame, {\"__trq_batch__\": [msg, ...]}, which the peer may ack in one frame, {\"__trq_acks__\": [...]}. 1: one frame each, as always. More only when the peer reads batches (trq_frame_msgs()). A new message then goes at the end of the turn of the loop, with the others of that turn. Also in the stats, beside batch_frames"),
SDATA (DTP_INTEGER,     "batch_max_bytes",  SDF_WR|SDF_PERSIST, "1048576",  "The most bytes of the messages of one batch, counted as their size in the queue's store: a batch ends at batch_msgs messages or at this size"),
SDATA (DTP_INTEGER,     "save_batch_msgs",  SDF_WR|SDF_PERSIST|SDF_STATS, "1", "Messages saved in the queue's store with one write. 1: each one is saved when it arrives, before its EV_SEND_MESSAGE returns, as always. More: the messages of a turn of the loop wait in memory and are saved together at the end of the turn, or when they are this many, and then they are sent. It costs less for each message when they arrive in bursts, and a yuno that dies inside the turn loses the ones that wait: a sender that must know uses __temp__`ack. Also in the stats, beside batch_saves"),
SDATA (DTP_INTEGER,     "backup_queue_size",SDF_WR|SDF_PERSIST, "1000000",  "Do backup at this size"),
SDATA (DTP_INTEGER,     "alert_queue_size", SDF_WR|SDF_PERSIST, "2000",     "Alert (ERROR and email) at each step of this size the queue climbs; again only after it went half a step below. 0: no alert"),
SDATA (DTP_INTEGER,     "timeout_ack",      SDF_WR|SDF_PERSIST, "60",       "Timeout ack in seconds"),
SDATA (DTP_INTEGER,     "min_free_disk_percentage",SDF_WR|SDF_PERSIST,"10", "Refuse new messages while the disk of the queue has less free space than this, in percent. 0 or less: refuse them only when the queue cannot save one"),

SDATA (DTP_BOOLEAN,     "with_metadata",    SDF_RD,             0,          "Don't filter metadata"),
SDATA (DTP_BOOLEAN,     "disable_alert",    SDF_WR|SDF_PERSIST, 0,          "Disable alert"),
SDATA (DTP_STRING,      "alert_from",       SDF_WR,             "",         "Alert from"),
SDATA (DTP_STRING,      "alert_to",         SDF_WR|SDF_PERSIST, "",         "Alert destination"),

SDATA (DTP_INTEGER,     "msgs_in_queue",    SDF_RD|SDF_STATS,   "0",        "Messages in the persistent queue, not acked yet (a gauge)"),
SDATA (DTP_INTEGER,     "pending_acks",     SDF_RD|SDF_STATS,   "0",        "Messages sent and waiting for their ack (a gauge)"),
SDATA (DTP_INTEGER,     "dropped_msgs",     SDF_RD|SDF_STATS,   "0",        "Messages refused because the queue could not save them (a full disk), or could not be opened (queue_ready false), since the yuno started"),
SDATA (DTP_INTEGER,     "msgs_cached",      SDF_RD|SDF_STATS,   "0",        "Messages not sent yet whose json is kept in memory (a gauge, up to max_cached_msgs)"),
SDATA (DTP_INTEGER,     "msgs_cached_bytes",SDF_RD|SDF_STATS,   "0",        "Their size in the queue's store (a gauge, up to max_cached_bytes)"),
SDATA (DTP_INTEGER,     "msgs_read_from_disk",SDF_RD|SDF_STATS, "0",        "Messages sent with their json read back from the queue's disk, since the yuno started: a backlog bigger than max_cached_msgs, or a send again after the bottom side closed"),
SDATA (DTP_INTEGER,     "batch_frames",     SDF_RD|SDF_STATS,   "0",        "Frames of more than one message sent (batch_msgs > 1), since the yuno started"),
SDATA (DTP_INTEGER,     "batch_saves",      SDF_RD|SDF_STATS,   "0",        "Saves of more than one message (save_batch_msgs > 1), since the yuno started"),
SDATA (DTP_INTEGER,     "acks_waiting",     SDF_RD|SDF_STATS,   "0",        "Messages queued whose sender waits to hear that they are in the disk (__temp__`ack of its EV_SEND_MESSAGE, a gauge)"),
SDATA (DTP_BOOLEAN,     "queue_ready",      SDF_RD|SDF_STATS,   0,          "The persistent queue is open. False while stopped, and when it could not be opened at the start with exitOnError 0: the gate refuses messages (dropped_msgs), says it with ONE ERROR, and tries to open it again (from 1 s up to each 60 s); the yuno goes on"),
SDATA (DTP_POINTER,     "user_data",        0,                  0,          "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,          "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,          "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES      = 0x0001,
    TRACE_QUEUE_PROT    = 0x0002,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",                "Trace messages"},
{"trace_queue_prot",        "Trace queue protocol"},
{0, 0},
};


/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    json_int_t timeout_poll;
    json_int_t timeout_ack;
    json_int_t timeout_backup;
    time_t t_backup;

    hgobj timer;

    hgobj gobj_tranger_queues;
    json_t *tranger_queues;
    tr_queue_t *trq_msgs;
    int32_t alert_queue_size;
    BOOL with_metadata;
    q_msg_t *last_msg_sent;

    hgobj gobj_bottom_side;
    BOOL bottom_side_opened;

    BOOL disable_alert;
    uint32_t pending_acks;
    uint32_t max_pending_acks;
    uint32_t max_cached_msgs;
    json_int_t max_cached_bytes;
    json_t *unsent_msgs;            // {rowid: json}: queued, not sent yet, kept in memory
    json_int_t unsent_bytes;        // their size in the store
    json_int_t msgs_read_from_disk;
    BOOL send_from_queue_posted;    // EV_SEND_FROM_QUEUE waits in the loop
    uint32_t batch_msgs;
    json_int_t batch_max_bytes;
    json_t *batch;                  // the frames of the batch being made, in order
    json_int_t batch_bytes;         // their size in the store
    json_int_t batch_frames;
    uint32_t save_batch_msgs;
    json_t *unsaved_msgs;           // messages accepted in this turn and not saved yet, in order
    json_t *unsaved_acks;           // [{"idx", "ack"}]: the ones of them whose sender waits for the disk
    json_t *acks_not_saved;         // the "ack" of the messages that could not be saved, to say it
    BOOL save_messages_posted;      // EV_SAVE_MESSAGES waits in the loop
    json_int_t batch_saves;

    json_int_t min_free_disk_percentage;
    BOOL refusing_msgs;
    BOOL disk_check_failed;
    uint64_t t_disk_check;
    json_int_t dropped_msgs;
    json_int_t dropped_while_refusing;

    json_int_t alert_level;     // the last level alerted: queue size / alert_queue_size
    uint64_t t_alert_email;
    json_t *waiting_alert_email;    // {"subject", "message"}: the last alert the emailsender did not take
    hgobj gobj_waited_emailsender;  // subscribed to it while an email waits: its EV_ON_OPEN sends it

    json_int_t queue_retry_ms;  // the wait of the next try to open the queue; 0: open, or no try armed
    BOOL fault_said;            // the yuno was told that this gate has a fault (say_health())
    int exitOnError;

    json_t *acks_waiting;       // [{"gen", "ack"}]: messages queued whose sender waits for the disk, in order

    uint64_t t_refused_ack_warn;        // msectimer of the next warning of a refused ack, 0 none said yet
    json_int_t refused_acks_since_warn; // acks refused since that warning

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
     *  Do copy of heavy-used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(timeout_poll,              gobj_read_integer_attr)
    SET_PRIV(timeout_ack,               gobj_read_integer_attr)
    SET_PRIV(exitOnError,               (int)gobj_read_integer_attr)
    SET_PRIV(timeout_backup,            gobj_read_integer_attr)
    SET_PRIV(with_metadata,             gobj_read_bool_attr)
    SET_PRIV(alert_queue_size,          gobj_read_integer_attr)
    SET_PRIV(max_pending_acks,          gobj_read_integer_attr)
    SET_PRIV(max_cached_msgs,           gobj_read_integer_attr)
    SET_PRIV(max_cached_bytes,          gobj_read_integer_attr)
    SET_PRIV(batch_msgs,                gobj_read_integer_attr)
    SET_PRIV(batch_max_bytes,           gobj_read_integer_attr)
    SET_PRIV(save_batch_msgs,           gobj_read_integer_attr)
    SET_PRIV(disable_alert,             gobj_read_bool_attr)
    SET_PRIV(min_free_disk_percentage,  gobj_read_integer_attr)

    priv->unsent_msgs = json_object();
    priv->batch = json_array();
    priv->unsaved_msgs = json_array();
    priv->unsaved_acks = json_array();
    priv->acks_not_saved = json_array();
    priv->acks_waiting = json_array();
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    IF_EQ_SET_PRIV(timeout_poll,            gobj_read_integer_attr)
        raise_timeout_poll_to_floor(gobj);
    ELIF_EQ_SET_PRIV(timeout_ack,           gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(timeout_backup,        gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(alert_queue_size,      gobj_read_integer_attr)
        priv->alert_level = queue_alert_level(gobj);    // a new step: the queue is not alerted again for what it holds
    ELIF_EQ_SET_PRIV(max_pending_acks,      gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(max_cached_msgs,       gobj_read_integer_attr)
        if(priv->max_cached_msgs == 0) {
            json_object_clear(priv->unsent_msgs);   // none kept: they are read from the disk
            priv->unsent_bytes = 0;
        }
    ELIF_EQ_SET_PRIV(max_cached_bytes,      gobj_read_integer_attr)
        if(priv->max_cached_bytes <= 0) {
            json_object_clear(priv->unsent_msgs);   // none kept: they are read from the disk
            priv->unsent_bytes = 0;
        }
    ELIF_EQ_SET_PRIV(batch_msgs,            gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(batch_max_bytes,       gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(save_batch_msgs,       gobj_read_integer_attr)
    ELIF_EQ_SET_PRIV(disable_alert,         gobj_read_bool_attr)
    ELIF_EQ_SET_PRIV(min_free_disk_percentage, gobj_read_integer_attr)
        priv->t_disk_check = 0;     // checked against the new one at once
    END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    JSON_DECREF(priv->unsent_msgs)
    JSON_DECREF(priv->batch)
    JSON_DECREF(priv->acks_waiting)
    JSON_DECREF(priv->unsaved_msgs)
    JSON_DECREF(priv->unsaved_acks)
    JSON_DECREF(priv->acks_not_saved)
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gobj_start(priv->timer);

    priv->gobj_bottom_side = gobj_bottom_gobj(gobj);

    /*--------------------------------*
     *      Checks
     *--------------------------------*/
    if(priv->timeout_ack <= 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "timeout_ack EMPTY",
            NULL
        );
        priv->timeout_ack = 60;
    }
    raise_timeout_poll_to_floor(gobj);

    /*--------------------------------*
     *      Output queue
     *--------------------------------*/
    if(open_queue(gobj) < 0) {
        queue_not_ready(gobj, FALSE);   // its config: nothing to wait for
    } else if(!priv->trq_msgs) {
        queue_not_ready(gobj, TRUE);
    } else {
        trq_load(priv->trq_msgs);
        priv->alert_level = queue_alert_level(gobj);
        say_health_of_open_queue(gobj);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    clear_timeout(priv->timer);
    priv->queue_retry_ms = 0;   // a stop takes back the tries of its start
    say_health(gobj, NULL, NULL);

    save_messages(gobj);    // the ones of this turn: they go out at the next start
    close_queue(gobj);

    if(priv->waiting_alert_email) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_QUEUE,
            "msg",          "%s", "Stopping with the email of an alert not sent: it is lost",
            "subject",      "%s", kw_get_str(gobj, priv->waiting_alert_email, "subject", "", KW_REQUIRED),
            NULL
        );
        forget_waiting_alert_email(gobj);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method reading
 *  The two gauges are read live: they are what the queue holds now, so the
 *  stats of a parent that reads its children's attrs (C_MQIOGATE, through
 *  build_stats()) say them too. Up to 7.25.21 only this gclass's own
 *  mt_stats said them, and a C_MQIOGATE never asked it. dropped_msgs is
 *  read the same way.
 ***************************************************************************/
PRIVATE SData_Value_t mt_reading(hgobj gobj, const char *name)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    SData_Value_t v = {0,{0}};
    if(strcmp(name, "msgs_in_queue")==0) {
        v.found = 1;
        v.v.i = priv->trq_msgs? (json_int_t)trq_size(priv->trq_msgs) : 0;    // closed: none
    } else if(strcmp(name, "pending_acks")==0) {
        v.found = 1;
        v.v.i = (json_int_t)priv->pending_acks;
    } else if(strcmp(name, "dropped_msgs")==0) {
        v.found = 1;
        v.v.i = priv->dropped_msgs;
    } else if(strcmp(name, "msgs_cached")==0) {
        v.found = 1;
        v.v.i = (json_int_t)json_object_size(priv->unsent_msgs);
    } else if(strcmp(name, "batch_frames")==0) {
        v.found = 1;
        v.v.i = priv->batch_frames;
    } else if(strcmp(name, "batch_saves")==0) {
        v.found = 1;
        v.v.i = priv->batch_saves;
    } else if(strcmp(name, "msgs_cached_bytes")==0) {
        v.found = 1;
        v.v.i = priv->unsent_bytes;
    } else if(strcmp(name, "msgs_read_from_disk")==0) {
        v.found = 1;
        v.v.i = priv->msgs_read_from_disk;
    } else if(strcmp(name, "acks_waiting")==0) {
        v.found = 1;
        v.v.i = (json_int_t)json_array_size(priv->acks_waiting);
    } else if(strcmp(name, "queue_ready")==0) {
        v.found = 1;
        v.v.b = priv->trq_msgs != NULL;
    }
    return v;
}

/***************************************************************************
 *      Framework Method stats
 ***************************************************************************/
PRIVATE json_t *mt_stats(hgobj gobj, const char *stats, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *jn_data = json_object();

    json_t *jn_bottom = gobj_stats(priv->gobj_bottom_side, stats, 0, gobj);
    json_t *jn_bottom_data = kw_get_dict(gobj, jn_bottom, "data", 0, 0);
    if(jn_bottom_data) {
        json_object_update(jn_data, jn_bottom_data);
    }
    JSON_DECREF(jn_bottom)

    json_object_set_new(jn_data, "msgs_in_queue",
        json_integer(priv->trq_msgs? (json_int_t)trq_size(priv->trq_msgs) : 0)
    );
    json_object_set_new(jn_data, "pending_acks", json_integer((json_int_t)priv->pending_acks));
    json_object_set_new(jn_data, "dropped_msgs", json_integer(priv->dropped_msgs));
    json_object_set_new(jn_data, "msgs_cached",
        json_integer((json_int_t)json_object_size(priv->unsent_msgs))
    );
    json_object_set_new(jn_data, "msgs_cached_bytes", json_integer(priv->unsent_bytes));
    json_object_set_new(jn_data, "msgs_read_from_disk", json_integer(priv->msgs_read_from_disk));
    json_object_set_new(jn_data, "batch_frames", json_integer(priv->batch_frames));
    json_object_set_new(jn_data, "acks_waiting", json_integer((json_int_t)json_array_size(priv->acks_waiting)));
    json_object_set_new(jn_data, "max_pending_acks", json_integer((json_int_t)priv->max_pending_acks));
    json_object_set_new(jn_data, "batch_msgs", json_integer((json_int_t)priv->batch_msgs));

    KW_DECREF(kw)
    return build_stats_response(
        gobj,
        0,          // result
        0,          // jn_comment
        0,          // jn_schema
        jn_data     // jn_data, owned
    );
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
PRIVATE json_t *cmd_queue_mark_pending(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_playing(gobj)) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("you must PAUSE the yuno before executing this command."),
            0,
            0,
            kw  // owned
        );
    }

    int64_t from_rowid = kw_get_int(gobj, kw, "from-rowid", 0, KW_WILD_NUMBER);
    int64_t to_rowid = kw_get_int(gobj, kw, "to-rowid", 0, KW_WILD_NUMBER);
    if(from_rowid == 0) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("Please, specify some from-rowid."),
            0,
            0,
            kw  // owned
        );
    }

    if(!priv->trq_msgs) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the queue is not open (queue_ready false): nothing marked",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }
    int count = mark_queue_range(gobj, from_rowid, to_rowid, TRUE);
    if(count < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the messages of the queue cannot be read (check logs)",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%d messages marked as PENDING", count),
        0,
        0,
        kw  // owned
    );
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *cmd_queue_mark_notpending(hgobj gobj, const char *cmd, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(gobj_is_playing(gobj)) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("you must PAUSE the yuno before executing this command."),
            0,
            0,
            kw  // owned
        );
    }

    int64_t from_rowid = kw_get_int(gobj, kw, "from-rowid", 0, KW_WILD_NUMBER);
    int64_t to_rowid = kw_get_int(gobj, kw, "to-rowid", 0, KW_WILD_NUMBER);
    if(from_rowid == 0) {
        return msg_iev_build_response(
            gobj,
            0,
            json_sprintf("Please, specify some from-rowid."),
            0,
            0,
            kw  // owned
        );
    }

    if(!priv->trq_msgs) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the queue is not open (queue_ready false): nothing marked",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }
    int count = mark_queue_range(gobj, from_rowid, to_rowid, FALSE);
    if(count < 0) {
        return msg_iev_build_response(
            gobj,
            -1,
            json_sprintf("%s: the messages of the queue cannot be read (check logs)",
                gobj_yuno_role_plus_name()
            ),
            0,
            0,
            kw  // owned
        );
    }

    return msg_iev_build_response(
        gobj,
        0,
        json_sprintf("%d messages marked as NOT-PENDING", count),
        0,
        0,
        kw  // owned
    );
    return 0;
}




                    /***************************
                     *      Local Methods
                     ***************************/




/***************************************************************************
 *  The floor of timeout_poll, from the config (mt_start) and from a write
 *  once started (mt_writing): the next re-arm of the timer takes the value
 ***************************************************************************/
PRIVATE void raise_timeout_poll_to_floor(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->timeout_poll <= 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "timeout_poll 0 or less never polls, the floor is used",
            "timeout_poll", "%ld", (long)priv->timeout_poll,
            "floor_ms",     "%d", POLL_FLOOR_MS,
            NULL
        );
        gobj_write_integer_attr(gobj, "timeout_poll", POLL_FLOOR_MS);
    }
}

/***************************************************************************
 *  The email of an alert, at most one per gate and ALERT_EMAIL_MS (each
 *  alert is in the log).  One that the emailsender does not take waits in
 *  memory for the open of its link; a newer alert takes its place.
 ***************************************************************************/
PRIVATE int send_alert(hgobj gobj, const char *subject, const char *message)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->t_alert_email && !test_msectimer(priv->t_alert_email)) {
        if(priv->waiting_alert_email) {
            json_object_set_new(priv->waiting_alert_email, "subject", json_string(subject));
            json_object_set_new(priv->waiting_alert_email, "message", json_string(message));
        }
        return 0;
    }

    hgobj gobj_emailsender = gobj_find_service("emailsender", FALSE);
    if(!gobj_emailsender) {
        priv->t_alert_email = start_msectimer(ALERT_EMAIL_MS);
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SERVICE,
            "msg",          "%s", "Service 'emailsender' not found",
            NULL
        );
        return -1;
    }

    if(send_alert_email(gobj, gobj_emailsender, subject, message) == 0) {
        forget_waiting_alert_email(gobj);
        return 0;
    }

    if(!priv->waiting_alert_email) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_QUEUE,
            "msg",          "%s", "The emailsender does not take the email of an alert: it waits for its link",
            "subject",      "%s", subject,
            NULL
        );
        priv->waiting_alert_email = json_object();
        /*
         *  All its events, not EV_ON_OPEN by its name: C_IEVENT_CLI sends
         *  a subscription with a name to the remote yuno too
         */
        priv->gobj_waited_emailsender = gobj_emailsender;
        gobj_subscribe_event(gobj_emailsender, NULL, NULL, gobj);
    }
    json_object_set_new(priv->waiting_alert_email, "subject", json_string(subject));
    json_object_set_new(priv->waiting_alert_email, "message", json_string(message));
    return 0;
}

/***************************************************************************
 *  Hand an email to the emailsender. Returns -1 when it does not take it.
 ***************************************************************************/
PRIVATE int send_alert_email(
    hgobj gobj,
    hgobj gobj_emailsender,
    const char *subject,
    const char *message
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->t_alert_email = start_msectimer(ALERT_EMAIL_MS);

    json_t *kw_email = json_object();
    json_object_set_new(kw_email, "from", json_string(gobj_read_str_attr(gobj, "alert_from")));
    json_object_set_new(kw_email, "subject", json_string(subject));
    json_object_set_new(kw_email, "is_html", json_true());
    json_object_set_new(kw_email, "to", json_string(gobj_read_str_attr(gobj, "alert_to")));

    gbuffer_t *gbuf = gbuffer_create(strlen(message), strlen(message));
    gbuffer_append_string(gbuf, message);

    json_object_set_new(kw_email,
        "gbuffer",
        json_integer((json_int_t)(uintptr_t)gbuf)
    );
    return gobj_send_event(gobj_emailsender, EV_SEND_EMAIL, kw_email, gobj_default_service());
}

/***************************************************************************
 *  No email waits for the emailsender any more
 ***************************************************************************/
PRIVATE void forget_waiting_alert_email(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->waiting_alert_email) {
        return;
    }
    JSON_DECREF(priv->waiting_alert_email)
    gobj_unsubscribe_event(priv->gobj_waited_emailsender, NULL, NULL, gobj);
    priv->gobj_waited_emailsender = NULL;
}

/***************************************************************************
 *  The link of the emailsender is open: the email that waited goes
 ***************************************************************************/
PRIVATE void send_waiting_alert_email(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *subject = kw_get_str(gobj, priv->waiting_alert_email, "subject", "", KW_REQUIRED);
    const char *message = kw_get_str(gobj, priv->waiting_alert_email, "message", "", KW_REQUIRED);
    if(send_alert_email(gobj, priv->gobj_waited_emailsender, subject, message) < 0) {
        return; // Error already logged. It waits for the next open
    }
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_QUEUE,
        "msg",          "%s", "Email of an alert that waited for the emailsender, sent",
        "subject",      "%s", subject,
        NULL
    );
    forget_waiting_alert_email(gobj);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int open_queue(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->tranger_queues) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tranger NOT NULL",
            NULL
        );
        tranger2_shutdown(priv->tranger_queues);
    }

    const char *path = gobj_read_str_attr(gobj, "tranger_path");
    if(empty_string(path)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tranger path EMPTY",
            NULL
        );
        return -1;
    }

    if(!is_directory(path)) {
        mkrdir(path, yuneta_xpermission());
    }

    const char *database = gobj_read_str_attr(gobj, "tranger_database");
    if(empty_string(database)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tranger database EMPTY",
            NULL
        );
        return -1;
    }

    const char *topic_name = gobj_read_str_attr(gobj, "topic_name");
    if(empty_string(topic_name)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "tranger topic_name EMPTY",
            NULL
        );
        return -1;
    }

    /*
     *  The store has one topic: a group said for another name would leave
     *  the messages with the keys of the store, and nobody would know
     */
    const char *group_topic; json_t *jn_group;
    json_object_foreach(gobj_read_json_attr(gobj, "topic_groups"), group_topic, jn_group) {
        if(strcmp(group_topic, topic_name) != 0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "topic_groups names a topic that is not the topic_name of the queue: the queue is not opened",
                "topic",        "%s", group_topic,
                "topic_name",   "%s", topic_name,
                NULL
            );
            return -1;
        }
    }

    /*---------------------------------*
     *      Open Timeranger queues
     *---------------------------------*/
    json_t *kw_tranger = json_pack("{s:s, s:s, s:b, s:I, s:i}",
        "path", path,
        "database", database,
        "master", 1,
        "subscriber", (json_int_t)(uintptr_t)gobj,
        "on_critical_error", (int)gobj_read_integer_attr(gobj, "on_critical_error")
    );
    json_object_set_new(kw_tranger, "keys_file",
        json_string(gobj_read_str_attr(gobj, "keys_file"))
    );
    json_object_set_new(kw_tranger, "groups_keys_dir",
        json_string(gobj_read_str_attr(gobj, "groups_keys_dir"))
    );
    json_object_set_new(kw_tranger, "groups_autocreate",
        json_boolean(gobj_read_bool_attr(gobj, "groups_autocreate"))
    );
    json_object_set(kw_tranger, "topic_groups", gobj_read_json_attr(gobj, "topic_groups"));
    json_object_set_new(kw_tranger, "sync_ms",
        json_integer(gobj_read_integer_attr(gobj, "sync_ms"))
    );
    char name[NAME_MAX];
    snprintf(name, sizeof(name), "gobj_tranger_%s", gobj_name(gobj));
    priv->gobj_tranger_queues = gobj_create_service(
        name,
        C_TRANGER,
        kw_tranger,
        gobj
    );
    gobj_start(priv->gobj_tranger_queues);
    priv->tranger_queues = gobj_read_pointer_attr(priv->gobj_tranger_queues, "tranger");

    /*
     *  A store that needs its keys and has none reads no message and saves
     *  none: the queue is not open, and the open is tried again.
     */
    if(priv->tranger_queues) {
        json_t *jn_keys_info = tranger2_keys_info(priv->tranger_queues);
        BOOL without_keys = kw_get_bool(gobj, jn_keys_info, "required", 0, 0) &&
            !kw_get_bool(gobj, jn_keys_info, "keys", 0, 0);
        JSON_DECREF(jn_keys_info)
        if(without_keys) {
            return 0;   // Error already logged by C_TRANGER; trq_msgs stays NULL
        }
    }

    priv->trq_msgs = trq_open(
        priv->tranger_queues,
        topic_name,
        gobj_read_str_attr(gobj, "tkey"),
        tranger2_str2system_flag(gobj_read_str_attr(gobj, "system_flag")),
        gobj_read_integer_attr(gobj, "backup_queue_size")
    );

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int close_queue(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    EXEC_AND_RESET(trq_close, priv->trq_msgs);
    json_object_clear(priv->unsent_msgs);   // their q_msg_t are gone with the queue
    priv->unsent_bytes = 0;
    json_array_clear(priv->batch);
    priv->batch_bytes = 0;
    json_array_clear(priv->acks_not_saved);
    json_array_clear(priv->acks_waiting);   // never answered: their senders send them again

    /*----------------------------------*
     *      Close Timeranger queues
     *----------------------------------*/
    if(priv->gobj_tranger_queues) {     // none when the config of the queue is bad
        gobj_stop(priv->gobj_tranger_queues);
        EXEC_AND_RESET(gobj_destroy, priv->gobj_tranger_queues);
    }
    priv->tranger_queues = 0;

    return 0;
}

/***************************************************************************
 *  Tell the yuno a fault of this gate (`why`), or that it is over (NULL:
 *  EV_YUNO_HEALTH). On the transitions only: nothing is sent while there was
 *  no fault.
 ***************************************************************************/
PRIVATE void say_health(hgobj gobj, const char *why, const char *detail)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(why) {
        priv->fault_said = TRUE;
        gobj_send_event(gobj_yuno(), EV_YUNO_HEALTH, json_pack("{s:s, s:s, s:s}",
            "health", "degraded",
            "why", why,
            "detail", detail
        ), gobj);
    } else if(priv->fault_said) {
        priv->fault_said = FALSE;
        gobj_send_event(gobj_yuno(), EV_YUNO_HEALTH, json_pack("{s:s}", "health", "ok"), gobj);
    }
}

/***************************************************************************
 *  The queue is open. A gate that refused messages before its last stop
 *  refuses them until its next look at the disk
 ***************************************************************************/
PRIVATE void say_health_of_open_queue(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->refusing_msgs) {
        say_health(gobj, "queue_refuses_messages", gobj_read_str_attr(gobj, "tranger_database"));
    } else {
        say_health(gobj, NULL, NULL);
    }
}

/***************************************************************************
 *  The queue could not be opened at the start. The queue is the role of a
 *  qiogate: with exitOnError (-1 by default) the yuno exits here, at the
 *  open, with one ERROR, and its watcher launches it again (up to 7.30.17
 *  it went on without its queue and the first message aborted it, "trq_msgs
 *  NULL"). With exitOnError 0 -- a queue that is secondary for its yuno --
 *  the gate goes on without it, and refuses the messages (dropped_msgs)
 *  until it opens (7.30.18 did this for every yuno). Said ONCE, here; each
 *  try still writes the causes of timeranger2.
 *
 *  `retry` (the store could not be opened: a path that cannot be made, a
 *  disk, a permission): tried again at the next timeout of the timer, the
 *  wait doubling from QUEUE_RETRY_FIRST_MS up to QUEUE_RETRY_MAX_MS. One
 *  INFO when it opens (open_queue_again()). Not `retry` (an empty
 *  tranger_path, tranger_database or topic_name, read only): nothing to
 *  wait for.
 ***************************************************************************/
PRIVATE void queue_not_ready(hgobj gobj, BOOL retry)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->exitOnError) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_QUEUE,
            "msg",          "%s", "Queue cannot be opened: exiting",
            "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
            "queue",        "%s", gobj_read_str_attr(gobj, "tranger_database"),
            "topic_name",   "%s", gobj_read_str_attr(gobj, "topic_name"),
            "exitOnError",  "%d", priv->exitOnError,
            NULL
        );
        exit(priv->exitOnError);
    }

    if(priv->queue_retry_ms == 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_QUEUE,
            "msg",          "%s", retry?
                "Queue cannot be opened: the gate refuses messages, trying again" :
                "Queue cannot be opened, its config is bad: the gate refuses messages",
            "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
            "queue",        "%s", gobj_read_str_attr(gobj, "tranger_database"),
            "topic_name",   "%s", gobj_read_str_attr(gobj, "topic_name"),
            NULL
        );
        say_health(gobj, "queue_not_open", gobj_read_str_attr(gobj, "tranger_database"));
    }
    if(!retry) {
        return;
    }
    if(priv->queue_retry_ms == 0) {
        priv->queue_retry_ms = QUEUE_RETRY_FIRST_MS;
    } else {
        priv->queue_retry_ms *= 2;
        if(priv->queue_retry_ms > QUEUE_RETRY_MAX_MS) {
            priv->queue_retry_ms = QUEUE_RETRY_MAX_MS;
        }
    }
    set_timeout(priv->timer, priv->queue_retry_ms);
}

/***************************************************************************
 *  A try to open the queue (queue_not_ready()). Opened: what it holds is
 *  loaded, and sent if the bottom side is open, as at the start.
 ***************************************************************************/
PRIVATE void open_queue_again(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    close_queue(gobj);  // what the failed open left: its C_TRANGER
    if(open_queue(gobj) < 0 || !priv->trq_msgs) {
        queue_not_ready(gobj, TRUE);    // Error already logged: said once, tried again later
        return;
    }
    priv->queue_retry_ms = 0;
    trq_load(priv->trq_msgs);
    priv->alert_level = queue_alert_level(gobj);

    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_QUEUE,
        "msg",          "%s", "Queue opened: the gate accepts messages",
        "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
        "queue",        "%s", gobj_read_str_attr(gobj, "tranger_database"),
        "msgs_in_queue","%ld", (long)trq_size(priv->trq_msgs),
        NULL
    );
    say_health_of_open_queue(gobj);

    if(priv->bottom_side_opened) {
        send_batch_messages(gobj, 0, NULL);
        set_timeout(priv->timer, priv->timeout_poll);
        if(priv->timeout_backup > 0) {
            priv->t_backup = start_sectimer(priv->timeout_backup);
        }
    }
}

/***************************************************************************
 *  The hard mark TRQ_MSG_PENDING of the messages of a range, on disk: what
 *  a load sends (queue_mark_pending / queue_mark_notpending). The range is
 *  read into a list of its own, on the OPEN store; the live queue and its
 *  list are not touched, a mark is taken at the next load. Up to 7.30.17
 *  the commands opened the queue again over the open one ("tranger NOT
 *  NULL": the live store shut down) and closed it after them, so the gate
 *  was left with no queue; and on a queue that could not be opened they
 *  read a NULL queue (SIGSEGV). Return the messages marked, or -1.
 ***************************************************************************/
PRIVATE int mark_queue_range(hgobj gobj, int64_t from_rowid, int64_t to_rowid, BOOL pending)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    tr_queue_t *trq = trq_open(
        priv->tranger_queues,
        gobj_read_str_attr(gobj, "topic_name"),
        gobj_read_str_attr(gobj, "tkey"),
        tranger2_str2system_flag(gobj_read_str_attr(gobj, "system_flag")),
        gobj_read_integer_attr(gobj, "backup_queue_size")
    );
    if(!trq) {
        return -1;  // Error already logged
    }
    trq_load_all(trq, from_rowid, to_rowid);

    int count = 0;
    q_msg_t *msg;
    qmsg_foreach_forward(trq, msg) {
        count++;
        trq_set_hard_flag(msg, TRQ_MSG_PENDING, pending);
    }
    trq_close(trq);
    return count;
}

/***************************************************************************
 *  The alert level of the queue: how many times alert_queue_size it holds.
 *  0 when alerts by size are off (alert_queue_size 0 or less).
 ***************************************************************************/
PRIVATE json_int_t queue_alert_level(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->alert_queue_size <= 0 || !priv->trq_msgs) {
        return 0;
    }
    return (json_int_t)(trq_size(priv->trq_msgs) / (size_t)priv->alert_queue_size);
}

/***************************************************************************
 *  A level alerted is alerted again only after the queue went down half a
 *  step below it. Up to 7.30.3 the alert was "the size is a multiple of
 *  alert_queue_size": a queue taking and acking messages at one pace sits
 *  on a multiple, 9999 <-> 10000, and every message that lands on it
 *  alerted again (1116 ERRORs in 145 ms, draining a backlog of 18718).
 ***************************************************************************/
PRIVATE void lower_alert_level(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->alert_queue_size <= 0 || !priv->trq_msgs) {
        return;
    }
    json_int_t size = (json_int_t)trq_size(priv->trq_msgs);
    json_int_t margin = priv->alert_queue_size/2 > 0? priv->alert_queue_size/2 : 1;
    while(priv->alert_level > 0 &&
            size < priv->alert_level * priv->alert_queue_size - margin) {
        priv->alert_level--;
    }
}

/***************************************************************************
 *  FALSE when the queue takes no message now: the one refused is counted
 ***************************************************************************/
PRIVATE BOOL queue_takes_message(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->trq_msgs) {
        priv->dropped_msgs++;
        return FALSE;   // Logged once, when the queue could not be opened (queue_not_ready())
    }

    if(queue_refuses_messages(gobj)) {
        priv->dropped_msgs++;
        priv->dropped_while_refusing++;
        return FALSE;   // Logged once, when the queue started to refuse them
    }
    return TRUE;
}

/***************************************************************************
 *  FALSE when the time of the message (the tkey of the queue) is a text that
 *  is no date: the store refuses such a record. It is the fault of that
 *  message alone, so it is refused before its save: the queue does not stop
 *  taking messages for it, and in a batch it takes no other message with it.
 *  The message comes from a peer: a WARNING.
 ***************************************************************************/
PRIVATE BOOL message_has_good_time(
    hgobj gobj,
    json_t *jn_msg      // not owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    const char *tkey = gobj_read_str_attr(gobj, "tkey");
    if(empty_string(tkey)) {
        return TRUE;
    }
    BOOL fits = TRUE;
    uint64_t tm = tranger2_record_tkey_time(trq_topic(priv->trq_msgs), jn_msg, &fits);
    if(fits || tm != 0) {
        return TRUE;    // a time that does not fit is saved cut, the append says it
    }

    priv->dropped_msgs++;
    const char *text = json_string_value(json_object_get(jn_msg, tkey));
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_QUEUE,
        "msg",          "%s", "Queue refuses a message, its time is a text that is no date",
        "tkey",         "%s", tkey,
        "value",        "%.*s", text? utf8_prefix_len(text, 64): 0, text? text: "",
        "queue",        "%s", gobj_read_str_attr(gobj, "tranger_database"),
        NULL
    );
    return FALSE;
}

/***************************************************************************
 *  The json that the queue saves of a message: YOURS
 ***************************************************************************/
PRIVATE json_t *message_to_save(
    hgobj gobj,
    json_t *kw          // not owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    /*
     *  The queue keeps JSON, and frees it with json_decref(): a binary field
     *  (a gbuffer) of the message goes in as its content (kw_serialize(),
     *  which gives its reference back), in a copy, so the sender's kw is not
     *  changed. Up to 7.30.17 the copy increfed the gbuffer and nobody gave
     *  it back (one leaked per message), and its address was saved as a
     *  number.
     */
    json_t *kw_clean_clone;
    if(!priv->with_metadata) {
        // Drops every "__" key, __trq_batch__ and __trq_acks__ too
        kw_clean_clone = kw_filter_metadata(gobj, kw_incref(kw));
    } else {
        kw_clean_clone = kw_duplicate(gobj, kw);
        json_object_del(kw_clean_clone, "__temp__");    // local: a pointer of this process
        /*
         *  The keys of the queue's own frames are never a message's: a
         *  payload with them would look like a batch or an ack to the peer
         */
        json_object_del(kw_clean_clone, __TRQ_BATCH__);
        json_object_del(kw_clean_clone, __TRQ_ACKS__);
    }
    kw_serialize(gobj, kw_clean_clone);

    return kw_clean_clone;
}

/***************************************************************************
 *  The json of a message just saved, as trq_msg_json() gives it: without
 *  what the append wrote in it.
 *  If somebody else holds it, a copy of the top level: the json the queue
 *  saved is the one the live lists of its topic received (a C_TRANGER of the
 *  store, a GUI on it), and the send writes `__md_trq__` in what it gets.
 *  NULL: the send reads it from the queue.
 ***************************************************************************/
PRIVATE json_t *message_to_send(
    json_t *jn_saved    // owned
)
{
    json_t *queued = jn_saved;
    if(jn_saved->refcount > 1) {
        queued = json_copy(jn_saved);
        JSON_DECREF(jn_saved)
    }
    if(queued) {
        json_object_del(queued, "__md_tranger__");
        json_object_del(queued, "__rowid__");
    }
    return queued;
}

/***************************************************************************
 *  `n` messages that the queue could not save
 ***************************************************************************/
PRIVATE void drop_unsaved_messages(hgobj gobj, int n)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    // The cause is logged by timeranger2; the state is logged once
    start_refusing_messages(gobj, "the queue cannot save a message", -1);
    priv->dropped_msgs += n;
    priv->dropped_while_refusing += n;
}

/***************************************************************************
 *  One ERROR and one email at each step of alert_queue_size that the queue
 *  climbs
 ***************************************************************************/
PRIVATE void alert_of_queue_size(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t level = queue_alert_level(gobj);
    if(level > priv->alert_level) {
        priv->alert_level = level;
        if(!priv->disable_alert) {
            char subject[280];
            char alert[512];
            struct tm *tm;
            char utc_stamp[164];
            time_t timestamp;
            time(&timestamp);
            tm = gmtime(&timestamp);
            strftime(utc_stamp, sizeof(utc_stamp), "%Y-%m-%dT%H:%M:%S%z", tm);

            char local_stamp[164];
            tm = localtime(&timestamp);
            strftime(local_stamp, sizeof(local_stamp), "%Y-%m-%dT%H:%M:%S%z", tm);

            // WARNING "ALERTA Encolamiento" used in emailsender
            snprintf(
                subject,
                sizeof(subject),
                "%s %ld msgs, node '%s', yuno '%s', queue %s, owner %s",
                gobj_read_str_attr(gobj, "alert_message"), //"ALERTA Encolamiento",
                (unsigned long)trq_size(priv->trq_msgs),
                get_hostname(),
                gobj_yuno_role_plus_name(),
                gobj_read_str_attr(gobj, "tranger_database"),
                gobj_yuno_node_owner()
            );
            snprintf(
                alert,
                sizeof(alert),
                "%s %ld msgs, node '%s', yuno '%s' %s\nUTC %s, LOCAL %s",
                gobj_read_str_attr(gobj, "alert_message"), //"ALERTA Encolamiento",
                (unsigned long)trq_size(priv->trq_msgs),
                get_hostname(),
                gobj_yuno_role_plus_name(),
                gobj_read_str_attr(gobj, "tranger_database"),
                utc_stamp, local_stamp
            );
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_QUEUE,
                "msg",          "%s", subject,
                "node",         "%s", get_hostname(),
                "yuno",         "%s", gobj_yuno_role_plus_name(),
                "owner",        "%s", gobj_yuno_node_owner(),
                "queue",        "%s", gobj_read_str_attr(gobj, "tranger_database"),
                "queue_size",   "%ld", (unsigned long)trq_size(priv->trq_msgs),
                "utc",          "%ld", (long)timestamp,
                NULL
            );

            send_alert(gobj, subject, alert);
        }
    }
}

/***************************************************************************
 *  Enqueue message
 ***************************************************************************/
PRIVATE q_msg_t *enqueue_message(
    hgobj gobj,
    json_t *kw,         // not owned
    json_t **jn_queued  // the message as the queue saved it, YOURS; NULL when it is not queued
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    *jn_queued = NULL;
    if(!queue_takes_message(gobj)) {
        return 0;
    }

    /*
     *  The json the queue saves is kept for the send that follows the
     *  append (ac_send_message()): it is what trq_msg_json() would read
     *  back and parse, without the read and the parse. It is json by now
     *  (kw_serialize()), so its reference is a json one.
     */
    json_t *jn_msg = message_to_save(gobj, kw);
    if(!message_has_good_time(gobj, jn_msg)) {
        JSON_DECREF(jn_msg)
        return 0;   // Error already logged
    }
    q_msg_t *msg = trq_append(
        priv->trq_msgs,
        json_incref(jn_msg)
    );
    if(!msg) {
        JSON_DECREF(jn_msg)
        drop_unsaved_messages(gobj, 1);
        return 0;
    }

    alert_of_queue_size(gobj);
    *jn_queued = message_to_send(jn_msg);

    return msg;
}

/***************************************************************************
 *  save_batch_msgs > 1: the message waits in memory for the end of the turn
 *  of the loop (EV_SAVE_MESSAGES, posted to itself), to be saved with the
 *  others of the turn, or until they are save_batch_msgs.
 *  Return -1 if the queue takes no message now
 ***************************************************************************/
PRIVATE int save_message_in_batch(
    hgobj gobj,
    json_t *kw          // not owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!queue_takes_message(gobj)) {
        return -1;
    }
    json_t *jn_msg = message_to_save(gobj, kw);
    if(!message_has_good_time(gobj, jn_msg)) {
        JSON_DECREF(jn_msg)
        return -1;  // Error already logged
    }

    json_t *jn_ack = kw_get_dict_value(gobj, kw, "__temp__`ack", 0, 0);
    if(!json_absent(jn_ack)) {
        json_array_append_new(priv->unsaved_acks, json_pack("{s:I, s:O}",
            "idx", (json_int_t)json_array_size(priv->unsaved_msgs),
            "ack", jn_ack
        ));
    }
    json_array_append_new(priv->unsaved_msgs, jn_msg);

    if(json_array_size(priv->unsaved_msgs) >= priv->save_batch_msgs) {
        save_messages(gobj);
        if(priv->bottom_side_opened) {
            send_batch_messages(gobj, 0, NULL);
        }
    } else if(post_save_messages(gobj) < 0) {
        save_messages(gobj);    // Error already logged
    }
    return 0;
}

/***************************************************************************
 *  EV_SAVE_MESSAGES at the end of this turn of the loop, once
 ***************************************************************************/
PRIVATE int post_save_messages(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->save_messages_posted) {
        if(gobj_post_event(gobj, EV_SAVE_MESSAGES, 0, gobj) < 0) {
            return -1;  // Error already logged
        }
        priv->save_messages_posted = TRUE;
    }
    return 0;
}

/***************************************************************************
 *  Save the messages that wait in memory (save_batch_msgs), in one write.
 *  Their json is kept for the send. A sender that waits for the disk hears of
 *  a message that was not saved in ac_save_messages(), with a result of -1.
 ***************************************************************************/
PRIVATE void save_messages(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    int n = (int)json_array_size(priv->unsaved_msgs);
    if(n == 0) {
        return;
    }

    /*
     *  Taken out first: a live list of the topic can send another message
     */
    json_t *jn_msgs = priv->unsaved_msgs;
    json_t *jn_acks = priv->unsaved_acks;
    priv->unsaved_msgs = json_array();
    priv->unsaved_acks = json_array();

    int saved = 0;
    q_msg_t **msgs = gbmem_calloc((size_t)n, sizeof(q_msg_t *));
    if(msgs && priv->trq_msgs) {
        saved = trq_append_msgs(priv->trq_msgs, 0, json_incref(jn_msgs), 0, msgs);
        if(saved < 0) {
            saved = 0;  // Error already logged
        }
    }

    if(saved > 1) {
        priv->batch_saves++;
    }
    for(int i = 0; i < saved; i++) {
        json_t *jn_saved = json_incref(json_array_get(jn_msgs, (size_t)i));
        json_array_set_new(jn_msgs, (size_t)i, json_null());    // so the reference is ours alone
        json_t *jn_queued = message_to_send(jn_saved);
        if(msgs[i]) {
            keep_unsent_msg(gobj, msgs[i], jn_queued);
        }
        JSON_DECREF(jn_queued)
    }
    gbmem_free(msgs);

    if(saved > 0) {
        alert_of_queue_size(gobj);
    }
    if(saved < n) {
        drop_unsaved_messages(gobj, n - saved);
    }

    int idx; json_t *jn_waiting;
    json_array_foreach(jn_acks, idx, jn_waiting) {
        json_t *jn_ack = json_object_get(jn_waiting, "ack");
        if(json_integer_value(json_object_get(jn_waiting, "idx")) < saved) {
            wait_for_the_disk(gobj, jn_ack);
        } else {
            json_array_append(priv->acks_not_saved, jn_ack);
        }
    }
    JSON_DECREF(jn_msgs)
    JSON_DECREF(jn_acks)

    if(json_array_size(priv->acks_not_saved) > 0) {
        post_save_messages(gobj);   // said there, never inside a send
    }
}

/***************************************************************************
 *  The sender of the message just queued waits for the disk: `jn_ack` goes
 *  back to it in EV_QUEUE_SYNCED when the sync asked here ends. The messages
 *  queued while a sync is on share the next one. A sync that cannot even
 *  start ends too, with a result of -1.
 ***************************************************************************/
PRIVATE void wait_for_the_disk(hgobj gobj, json_t *jn_ack)  // not owned
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_array_append_new(
        priv->acks_waiting,
        json_pack("{s:I, s:O}",
            "gen", (json_int_t)tranger2_write_gen(),
            "ack", jn_ack
        )
    );
    gobj_send_event(priv->gobj_tranger_queues, EV_TRANGER_SYNC, json_object(), gobj);
}

/***************************************************************************
 *  Enter the state where new messages are refused. One ERROR when the
 *  state starts, not one per message: the messages refused are counted
 *  in dropped_msgs. free_percent -1: not known.
 ***************************************************************************/
PRIVATE void start_refusing_messages(hgobj gobj, const char *cause, int free_percent)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->t_disk_check = start_msectimer(DISK_CHECK_MS);
    if(priv->refusing_msgs) {
        return;
    }
    priv->refusing_msgs = TRUE;
    priv->dropped_while_refusing = 0;

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_QUEUE,
        "msg",          "%s", "Queue refuses new messages",
        "cause",        "%s", cause,
        "free_percent", "%d", free_percent,
        "min_free_disk_percentage", "%d", (int)priv->min_free_disk_percentage,
        "path",         "%s", gobj_read_str_attr(gobj, "tranger_path"),
        "queue",        "%s", gobj_read_str_attr(gobj, "tranger_database"),
        "msgs_in_queue","%ld", (long)(priv->trq_msgs? trq_size(priv->trq_msgs) : 0),
        NULL
    );
    say_health(gobj, "queue_refuses_messages", cause);
}

/***************************************************************************
 *  TRUE while new messages must be refused. The free space of the disk of
 *  the queue is checked every DISK_CHECK_MS: below min_free_disk_percentage
 *  the queue refuses them, before a record is half written on a full disk;
 *  above it (or with no threshold, at the next check after a failed save)
 *  it accepts them again, with one INFO. What is already in the queue is
 *  delivered all the time. Up to 7.28.3 a message the queue could not save
 *  aborted the yuno, which started again, read the queue and aborted again
 *  on the next message, while the disk stayed full.
 ***************************************************************************/
PRIVATE BOOL queue_refuses_messages(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->t_disk_check && !test_msectimer(priv->t_disk_check)) {
        return priv->refusing_msgs;     // 0: never checked, check now
    }
    priv->t_disk_check = start_msectimer(DISK_CHECK_MS);

    const char *path = gobj_read_str_attr(gobj, "tranger_path");
    struct statvfs st;
    if(statvfs(path, &st) != 0 || st.f_blocks == 0) {
        if(!priv->disk_check_failed) {
            priv->disk_check_failed = TRUE;
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot read the free space of the disk of the queue: the state is kept",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
        return priv->refusing_msgs;
    }
    priv->disk_check_failed = FALSE;

    int free_percent = (int)((st.f_bavail * 100) / st.f_blocks);
    if(priv->min_free_disk_percentage > 0 && free_percent < (int)priv->min_free_disk_percentage) {
        start_refusing_messages(gobj, "the disk of the queue is below min_free_disk_percentage", free_percent);
        return TRUE;
    }

    if(priv->refusing_msgs) {
        priv->refusing_msgs = FALSE;
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_QUEUE,
            "msg",          "%s", "Queue accepts new messages again",
            "free_percent", "%d", free_percent,
            "min_free_disk_percentage", "%d", (int)priv->min_free_disk_percentage,
            "dropped",      "%ld", (long)priv->dropped_while_refusing,
            "queue",        "%s", gobj_read_str_attr(gobj, "tranger_database"),
            NULL
        );
        say_health(gobj, NULL, NULL);
    }
    return FALSE;
}

/***************************************************************************
 *  Resetea los timeout_ack y los TRQ_MSG_PENDING
 ***************************************************************************/
PRIVATE int reset_soft_queue(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->trq_msgs) { // 0 if not running
        q_msg_t *msg;
        qmsg_foreach_forward(priv->trq_msgs, msg) {
            trq_set_soft_mark(msg, TRQ_MSG_PENDING, FALSE);
        }
    }
    priv->pending_acks = 0;
    priv->last_msg_sent = 0;

    return 0;
}

/***************************************************************************
 *  A message queued and not sent at once (the window full, the messages
 *  before it not sent, the bottom side closed): its json, as the queue saved
 *  it, is kept in memory for its send from the queue, up to max_cached_msgs
 *  messages and max_cached_bytes (their size in the store: a message of a
 *  whole controller can be tens of KB). Over that it is read back from the
 *  disk when its turn comes. Up to
 *  7.34.23 every send from the queue read it back and parsed it: a gate
 *  that fell behind its window spent more on each message, and at a high
 *  rate it did not catch up while the load went on.
 ***************************************************************************/
PRIVATE void keep_unsent_msg(hgobj gobj, q_msg_t *msg, json_t *jn_queued)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t size = (json_int_t)trq_msg_md(msg)->__size__;
    if(!jn_queued || json_object_size(priv->unsent_msgs) >= priv->max_cached_msgs ||
            priv->unsent_bytes + size > priv->max_cached_bytes) {
        return; // none to keep, or no room: read from the disk at its send
    }

    char key[32];
    snprintf(key, sizeof(key), "%"PRIu64, (uint64_t)trq_msg_rowid(msg));
    if(json_object_set(priv->unsent_msgs, key, jn_queued) == 0) {
        priv->unsent_bytes += size;
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot keep the json of an unsent message: it is read from the disk",
            "rowid",        "%s", key,
            NULL
        );
    }
}

/***************************************************************************
 *  The json kept for `msg` (YOURS), taken out of the memory; NULL when none
 *  was kept
 ***************************************************************************/
PRIVATE json_t *take_unsent_msg(hgobj gobj, q_msg_t *msg)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(json_object_size(priv->unsent_msgs) == 0) {
        return NULL;
    }

    char key[32];
    snprintf(key, sizeof(key), "%"PRIu64, (uint64_t)trq_msg_rowid(msg));
    json_t *jn_msg = json_object_get(priv->unsent_msgs, key);
    if(!jn_msg) {
        return NULL;
    }
    json_incref(jn_msg);
    json_object_del(priv->unsent_msgs, key);
    priv->unsent_bytes -= (json_int_t)trq_msg_md(msg)->__size__;
    return jn_msg;
}

/***************************************************************************
 *  Go on sending from the queue on the next turn of the loop, once
 ***************************************************************************/
PRIVATE void post_send_from_queue(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->send_from_queue_posted) {
        if(gobj_post_event(gobj, EV_SEND_FROM_QUEUE, 0, gobj) == 0) {   // on -1 error already logged
            priv->send_from_queue_posted = TRUE;
        }
    }
}

/***************************************************************************
 *  Send message to bottom side
 *  `jn_msg` is the message as the queue saved it, when the caller has it
 *  (the send that follows the append); NULL: it is read from the queue.
 ***************************************************************************/
PRIVATE int send_message_to_bottom_side(
    hgobj gobj,
    q_msg_t *msg,
    json_t *jn_msg  // owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!jn_msg) {
        jn_msg = take_unsent_msg(gobj, msg);
    }
    if(!jn_msg) {
        jn_msg = trq_msg_json(msg);
        priv->msgs_read_from_disk++;
    }
    uint64_t rowid = trq_msg_rowid(msg);
    uint64_t __t__ = trq_msg_time(msg);
    md2_record_ex_t *md_record_ex = trq_msg_md(msg);

    trq_set_metadata(jn_msg, "__msg_rowid__", json_integer((json_int_t)rowid));
    trq_set_metadata(
        jn_msg, "__msg_md_rowid__", json_integer((json_int_t)md_record_ex->rowid)
    );
    trq_set_metadata(jn_msg, "__msg_t__", json_integer((json_int_t)__t__));

    priv->last_msg_sent = msg;

    if(gobj_trace_level(gobj) & (TRACE_MESSAGES|TRACE_QUEUE_PROT)) {
        gobj_trace_msg(gobj, "QIOGATE send %s ==> %s, %"PRIu64,
            gobj_short_name(gobj),
            gobj_short_name(priv->gobj_bottom_side),
            (uint64_t)rowid
        );
    }

    if(priv->batch_msgs > 1) {
        /*
         *  Into the batch: it goes when it is full, or at the end of the
         *  call that sends from the queue (flush_batch())
         */
        json_array_append_new(priv->batch, jn_msg);
        priv->batch_bytes += (json_int_t)md_record_ex->__size__;
        if(json_array_size(priv->batch) >= priv->batch_msgs ||
                priv->batch_bytes >= priv->batch_max_bytes) {
            return flush_batch(gobj);
        }
        return 0;
    }

    json_t *kw_send = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)json2gbuf(0, jn_msg, JSON_COMPACT)
    );
    return gobj_send_event(priv->gobj_bottom_side, EV_SEND_MESSAGE, kw_send, gobj);
}

/***************************************************************************
 *  The batch being made goes to the bottom side: one frame
 *  {"__trq_batch__": [msg, ...]}, or a plain frame when it holds one
 ***************************************************************************/
PRIVATE int flush_batch(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t n = json_array_size(priv->batch);
    if(n == 0) {
        return 0;
    }

    json_t *jn_frame;
    if(n == 1) {
        jn_frame = json_incref(json_array_get(priv->batch, 0));
    } else {
        jn_frame = json_object();
        json_object_set(jn_frame, __TRQ_BATCH__, priv->batch);
        priv->batch_frames++;
    }
    JSON_DECREF(priv->batch)
    priv->batch = json_array();
    priv->batch_bytes = 0;

    json_t *kw_send = json_pack("{s:I}",
        "gbuffer", (json_int_t)(uintptr_t)json2gbuf(0, jn_frame, JSON_COMPACT)
    );
    return gobj_send_event(priv->gobj_bottom_side, EV_SEND_MESSAGE, kw_send, gobj);
}

/***************************************************************************
 *  Send batch of messages to bottom side
 *  ``id``  is 0 when calling from timer
 *          or not 0 when calling from receiving message
 *  // re-send al abrir la salida
 *  // re-send al recibir (único con id):   -> (*) ->
 *  // re-send al recibir ack:                 (*) <->
 *  // re-send por timeout periódico           (*) ->
 ***************************************************************************/
PRIVATE int send_batch_messages(
    hgobj gobj,
    q_msg_t *msg,
    json_t *jn_queued   // not owned, the json of `msg` if the caller has it
)
{
    int sent = send_queued_messages(gobj, msg, jn_queued);
    flush_batch(gobj);  // what a batch holds goes before the turn ends
    return sent;
}

/***************************************************************************
 *  The work of send_batch_messages(), with no flush of the batch
 ***************************************************************************/
PRIVATE int send_queued_messages(
    hgobj gobj,
    q_msg_t *msg,
    json_t *jn_queued   // not owned, the json of `msg` if the caller has it
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->trq_msgs) {
        return 0;   // the queue is not open: nothing to send (said once, queue_not_ready())
    }

    /*------------------------------*
     *      Sending one message
     *------------------------------*/
    if(msg) {
        uint64_t rowid = trq_msg_rowid(msg);
        uint64_t t = trq_msg_time(msg);
        if(gobj_trace_level(gobj) & TRACE_QUEUE_PROT) {
            gobj_trace_msg(gobj, "  -> (1)     - rowid %"PRIu64", t %"PRIu64", pending_acks %d", rowid, t, priv->pending_acks);
        }

        /*
         *  Check: no send if the previous to last has no TRQ_MSG_PENDING
         *  (the last is this message)
         */
        q_msg_t *last_msg = trq_last_msg(priv->trq_msgs);
        q_msg_t *prev_last_msg = trq_prev_msg(last_msg);
        if(prev_last_msg) {
            if(!(trq_get_soft_mark(prev_last_msg) & TRQ_MSG_PENDING)) {
                if(gobj_trace_level(gobj) & TRACE_QUEUE_PROT) {
                    gobj_trace_msg(gobj, "     (1) xxx - rowid %"PRIu64", t %"PRIu64"", rowid, t);
                }
                return 0; // Previous message has not sent
            }
        }

        if(priv->max_pending_acks==0 || priv->pending_acks < priv->max_pending_acks) {
            if(gobj_trace_level(gobj) & TRACE_QUEUE_PROT) {
                gobj_trace_msg(gobj, "     (1) ->  - rowid %"PRIu64", t %"PRIu64"", rowid, t);
            }
            priv->pending_acks++;
            trq_set_soft_mark(msg, TRQ_MSG_PENDING, TRUE);  // before: a close inside the send takes it off
            send_message_to_bottom_side(gobj, msg, json_incref(jn_queued));
            return 1; // Sent one message

        } else {
            // Max pending reached
            if(gobj_trace_level(gobj) & TRACE_QUEUE_PROT) {
                gobj_trace_msg(gobj, "     (1) x   - rowid %"PRIu64", t %"PRIu64"", rowid, t);
            }
            return 0;
        }
    }

    /*----------------------------------*
     *      Sending batch messages
     *----------------------------------*/
    int sent = 0;
    q_msg_t * n;

    if(priv->last_msg_sent) {
        msg = priv->last_msg_sent;
    } else {
        msg = trq_first_msg(priv->trq_msgs);
    }
    for(n = trq_next_msg(msg);
        msg!=0 ;
        msg = n, n = trq_next_msg(msg)
    ) {
        uint64_t rowid = trq_msg_rowid(msg);
        uint64_t t = trq_msg_time(msg);

        if(gobj_trace_level(gobj) & TRACE_QUEUE_PROT) {
            gobj_trace_msg(gobj, "     ( )     - rowid %"PRIu64", t %"PRIu64", pending_acks %d", rowid, t, priv->pending_acks);
        }

        if((trq_get_soft_mark(msg) & TRQ_MSG_PENDING)) {
            /*
             *  with TRQ_MSG_PENDING
             */
            if(gobj_trace_level(gobj) & TRACE_QUEUE_PROT) {
                gobj_trace_msg(gobj, "     (X)     - rowid %"PRIu64", t %"PRIu64", sent %d", rowid, t, sent);
            }
        } else {
            /*
             *  Send new msgs without TRQ_MSG_PENDING
             */
            if(priv->max_pending_acks==0 ||  priv->pending_acks < priv->max_pending_acks) {
                if(gobj_trace_level(gobj) & TRACE_QUEUE_PROT) {
                    gobj_trace_msg(gobj, "     (-) ->  - rowid %"PRIu64", t %"PRIu64"", rowid, t);
                }
                priv->pending_acks++;
                trq_set_soft_mark(msg, TRQ_MSG_PENDING, TRUE);  // before: a close inside the send takes it off
                send_message_to_bottom_side(gobj, msg, NULL);
                sent++;
                if(!priv->bottom_side_opened) {
                    return sent;    // closed inside the send: its open sends them all again
                }
                if(sent >= SENDS_PER_TURN && n) {
                    post_send_from_queue(gobj);    // the rest, on the next turn of the loop
                    return sent;
                }
            } else {
                // Max pending reached
                if(gobj_trace_level(gobj) & TRACE_QUEUE_PROT) {
                    gobj_trace_msg(gobj, "     (-) x   - rowid %"PRIu64", t %"PRIu64"", rowid, t);
                }
                return sent;
            }
        }
    }

    return sent;
}

/***************************************************************************
 *  An ack that names no message of the queue: the bytes are the peer's, so
 *  it is a WARNING with no stack, and at most one each REFUSED_ACK_WARN_MS
 *  (`acks`: the ones refused since the last warning, this one included).
 *  Up to 7.33.0 a frame without metadata was nine ERRORs, eight with a
 *  stack: the metadata and each of its keys "NOT FOUND", "rowid 0",
 *  "Message not found in the queue".
 ***************************************************************************/
PRIVATE void note_refused_ack(
    hgobj gobj,
    const char *why,
    uint64_t __t__,
    uint64_t rowid,
    hgobj peer_gobj
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->refused_acks_since_warn++;

    if(priv->t_refused_ack_warn != 0 && !test_msectimer(priv->t_refused_ack_warn)) {
        return; // counted, said at the next warning
    }

    const char *peername = "";
    if(peer_gobj && gobj_has_bottom_attr(peer_gobj, "peername")) {
        peername = gobj_read_str_attr(peer_gobj, "peername");
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "Ack of a peer refused: it names no message of the queue",
        "why",          "%s", why,
        "peername",     "%s", peername?peername:"",
        "rowid",        "%lu", (unsigned long)rowid,
        "t",            "%lu", (unsigned long)__t__,
        "acks",         "%ld", (long)priv->refused_acks_since_warn,
        "next_warning_in_ms", "%d", REFUSED_ACK_WARN_MS,
        NULL
    );
    priv->refused_acks_since_warn = 0;
    priv->t_refused_ack_warn = start_msectimer(REFUSED_ACK_WARN_MS);
}

/***************************************************************************
 *  An integer of the metadata of an ack, 0 when it is not there or is not
 *  a number: what the queue takes for "no message".
 ***************************************************************************/
PRIVATE json_int_t ack_integer(json_t *trq_md, const char *key)
{
    json_t *jn_value = json_object_get(trq_md, key);
    if(json_is_integer(jn_value)) {
        return json_integer_value(jn_value);
    }
    if(json_is_real(jn_value)) {
        return (json_int_t)json_real_value(jn_value);
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int dequeue_msg(
    hgobj gobj,
    uint64_t __t__,
    uint64_t rowid,
    int result,
    hgobj peer_gobj
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    q_msg_t *msg = trq_get_by_rowid(priv->trq_msgs, rowid);
    if(msg) {
        if(priv->last_msg_sent == msg) {
            priv->last_msg_sent = 0;
        }
        uint64_t tt = trq_msg_time(msg);
        if(gobj_trace_level(gobj) & TRACE_QUEUE_PROT) {
            gobj_trace_msg(gobj, "     ( ) <-  - rowid %"PRIu64", t %"PRIu64" ACK", rowid, tt);
        }

        if((trq_get_soft_mark(msg) & TRQ_MSG_PENDING)) {
            trq_set_soft_mark(msg, TRQ_MSG_PENDING, FALSE);

            if (priv->pending_acks > 0) {
                priv->pending_acks--;
            } else {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "ppending_acks ZERO or NEGATIVE",
                    "pending_acks", "%ld", (unsigned long) priv->pending_acks,
                    NULL
                );
            }
        }

        json_decref(take_unsent_msg(gobj, msg));   // an ack of a message never sent: its json goes too
        trq_unload_msg(msg, result);
        lower_alert_level(gobj);

    } else if(rowid == 0 || __t__ == 0) {
        /*
         *  No record has rowid 0, nor time 0: nothing to ask the disk for
         *  (it answered with the ERROR "rowid 0" and a stack, or looked for
         *  the file of 1970)
         */
        note_refused_ack(gobj, "no rowid or no time", __t__, rowid, peer_gobj);

    } else {
        /*
         *  Not in the queue: acked before (a message sent again that the
         *  peer acks twice), which the disk knows, and it is nothing. Any
         *  other answer of the queue is an ack of what this gate did not
         *  send: the rowid and the time are the peer's, and the queue
         *  answers them with no log (-1: no record has that rowid and
         *  that time).
         */
        if(trq_check_pending_rowid(
            priv->trq_msgs,
            __t__,
            rowid
        )!=0) {
            note_refused_ack(gobj, "message not found in the queue", __t__, rowid, peer_gobj);
        }
    }

    return 0;
}

/***************************************************************************
 *  Process ACK message
 ***************************************************************************/
PRIVATE int process_ack(
    hgobj gobj,
    const char *event,
    json_t *kw, // owned
    hgobj src
) {
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(gobj, kw, "gbuffer", 0, 0);

    hgobj channel_gobj = (hgobj)(uintptr_t)kw_get_int(gobj, kw, "__temp__`channel_gobj", 0, 0);
    hgobj peer_gobj = channel_gobj?channel_gobj:src;
    gbuffer_incref(gbuf);
    json_t *jn_ack_message = gbuf2json_from_peer(gobj, gbuf, peer_gobj);
    if(!jn_ack_message) {
        // Error already logged, as a warning: the bytes are the peer's
        KW_DECREF(kw)
        return -1;
    }

    /*
     *  The metadata is read as what it is, a peer's json: a frame without
     *  it, or with a value of another type, is not a broken contract of
     *  this yuno (trq_get_metadata() and KW_REQUIRED logged it as one, an
     *  ERROR with a stack for each key)
     */
    /*
     *  An ack of one message, {"__md_trq__": {...}}, or of several,
     *  {"__trq_acks__": [{...}, ...]} (trq_answers()): each one dequeues its
     *  message, and the sends that their room allows go once, after them all
     */
    json_t *jn_acks = json_object_get(jn_ack_message, __TRQ_ACKS__);
    json_t *trq_md = json_object_get(jn_ack_message, __MD_TRQ__);
    if(!json_is_array(jn_acks) && !json_is_object(trq_md)) {
        note_refused_ack(gobj, "no " __MD_TRQ__ " nor " __TRQ_ACKS__ " in the ack", 0, 0, peer_gobj);
        JSON_DECREF(jn_ack_message)
        KW_DECREF(kw)
        return -1;
    }
    size_t n_acks = json_is_array(jn_acks)? json_array_size(jn_acks) : 1;
    for(size_t i = 0; i < n_acks; i++) {
        json_t *md = json_is_array(jn_acks)? json_array_get(jn_acks, i) : trq_md;
        if(!json_is_object(md)) {
            note_refused_ack(gobj, "an item of " __TRQ_ACKS__ " is not an object", 0, 0, peer_gobj);
            continue;
        }
        uint64_t rowid = (uint64_t)ack_integer(md, "__msg_rowid__");
        uint64_t __t__ = (uint64_t)ack_integer(md, "__msg_t__");
        int result = (int)ack_integer(md, "result");

        if(gobj_trace_level(gobj) & (TRACE_MESSAGES|TRACE_QUEUE_PROT)) {
            gobj_trace_msg(gobj, "QIOGATE ack %s <== %s, %"PRIu64,
                gobj_short_name(gobj),
                gobj_short_name(priv->gobj_bottom_side),
                rowid
            );
        }

        if(priv->trq_msgs) {
            dequeue_msg(gobj, __t__, rowid, result, peer_gobj);
        }   // else the queue is not open, nothing was sent from it (said once, queue_not_ready())
    }

    JSON_DECREF(jn_ack_message)

    KW_DECREF(kw)

    if(priv->bottom_side_opened) {
        send_batch_messages(gobj, 0, NULL); // try to send more messages after receiving ack
    }
    return 0;
}




            /***************************
             *      Actions
             ***************************/




/***************************************************************************
 *  Connected
 ***************************************************************************/
PRIVATE int ac_on_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_bottom_side && !priv->trq_msgs) {
        priv->bottom_side_opened = TRUE;    // the timer is the queue's try; its open sends (open_queue_again())

    } else if(src == priv->gobj_bottom_side) {
        priv->bottom_side_opened = TRUE;
        send_batch_messages(gobj, 0, NULL);  // On open send or resend
        set_timeout(priv->timer, priv->timeout_poll);

        if(priv->timeout_backup > 0) {
            priv->t_backup = start_sectimer(priv->timeout_backup);
        } else {
            priv->t_backup = 0;
        }

    } else if(src == priv->gobj_waited_emailsender) {
        send_waiting_alert_email(gobj);

    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "source unknown",
            "src",          "%s", gobj_full_name(src),
            NULL
        );
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The next batch of what waits in the queue (posted by send_batch_messages())
 ***************************************************************************/
PRIVATE int ac_send_from_queue(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->send_from_queue_posted = FALSE;
    if(priv->trq_msgs && priv->bottom_side_opened) {
        send_batch_messages(gobj, 0, NULL);
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  Disconnected
 ***************************************************************************/
PRIVATE int ac_on_close(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    if(src == priv->gobj_bottom_side) {
        if(priv->trq_msgs) {
            clear_timeout(priv->timer);     // Active only when bottom side is open, or the queue is not
        }
        priv->bottom_side_opened = FALSE;
        reset_soft_queue(gobj); // Resetea los timeout_ack y los TRQ_MSG_PENDING
    } else if(src == priv->gobj_waited_emailsender) {
        // The email of an alert goes on waiting
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "source unknown",
            "src",          "%s", gobj_full_name(src),
            NULL
        );
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  The emailsender, subscribed while the email of an alert waits for it,
 *  could not be connected or refused this yuno (C_IEVENT_CLI says it)
 ***************************************************************************/
PRIVATE int ac_emailsender_not_open(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src != priv->gobj_waited_emailsender) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "source unknown",
            "event",        "%s", event,
            "src",          "%s", gobj_full_name(src),
            NULL
        );
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_on_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(src == priv->gobj_bottom_side) {
        return process_ack(gobj, event, kw, src);
    }

    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_INTERNAL,
        "msg",          "%s", "source unknown",
        "src",          "%s", gobj_full_name(src),
        NULL
    );
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_send_message(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(priv->save_batch_msgs > 1 || json_array_size(priv->unsaved_msgs) > 0) {
        int ret = save_message_in_batch(gobj, kw);
        KW_DECREF(kw);
        return ret;
    }

    json_t *jn_queued = NULL;
    q_msg_t *msg = enqueue_message(
        gobj,
        kw,  // not owned
        &jn_queued
    );

    if(!msg) {
        // Error already logged (or counted in dropped_msgs while the queue refuses them)
        KW_DECREF(kw);
        return -1;
    }

    if(priv->bottom_side_opened) {
        if(priv->batch_msgs > 1) {
            post_send_from_queue(gobj); // at the end of this turn, in a batch with the others of it
        } else {
            send_batch_messages(gobj, msg, jn_queued); // Send the received msg
        }
    }
    if(!(trq_get_soft_mark(msg) & TRQ_MSG_PENDING)) {
        keep_unsent_msg(gobj, msg, jn_queued);   // not sent now: its json waits for its turn
    }

    json_t *jn_ack = kw_get_dict_value(gobj, kw, "__temp__`ack", 0, 0);
    if(!json_absent(jn_ack)) {
        wait_for_the_disk(gobj, jn_ack);
    }

    JSON_DECREF(jn_queued)
    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  End of the turn of the loop: the messages that arrived in it are saved
 *  together, and sent
 ***************************************************************************/
PRIVATE int ac_save_messages(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->save_messages_posted = FALSE;
    save_messages(gobj);
    if(priv->trq_msgs && priv->bottom_side_opened) {
        send_batch_messages(gobj, 0, NULL);
    }

    if(json_array_size(priv->acks_not_saved) > 0) {
        json_t *jn_acks = priv->acks_not_saved;
        priv->acks_not_saved = json_array();
        gobj_publish_event(gobj, EV_QUEUE_SYNCED,
            json_pack("{s:i, s:o}", "result", -1, "acks", jn_acks)
        );
    }

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  A sync of the store of the queue ended: the messages queued before it
 *  are in the disk (result 0), or they may never be (-1, logged there).
 *  Their senders hear it in one event.
 ***************************************************************************/
PRIVATE int ac_tranger_synced(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_int_t gen = kw_get_int(gobj, kw, "gen", 0, KW_REQUIRED);
    json_int_t result = kw_get_int(gobj, kw, "result", -1, KW_REQUIRED);

    json_t *jn_acks = json_array();
    json_t *jn_later = json_array();
    int idx; json_t *jn_waiting;
    json_array_foreach(priv->acks_waiting, idx, jn_waiting) {
        if(kw_get_int(gobj, jn_waiting, "gen", 0, KW_REQUIRED) <= gen) {
            json_array_append(jn_acks, json_object_get(jn_waiting, "ack"));
        } else {
            json_array_append(jn_later, jn_waiting);    // each one asked its own sync
        }
    }
    JSON_DECREF(priv->acks_waiting)
    priv->acks_waiting = jn_later;

    if(json_array_size(jn_acks) > 0) {
        gobj_publish_event(gobj, EV_QUEUE_SYNCED,
            json_pack("{s:I, s:o}", "result", result, "acks", jn_acks)
        );
    } else {
        JSON_DECREF(jn_acks)
    }

    KW_DECREF(kw)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int ac_timeout(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->trq_msgs) {
        if(priv->queue_retry_ms > 0) {
            open_queue_again(gobj);
        }
        KW_DECREF(kw);
        return 0;
    }

    if(priv->bottom_side_opened) {
        send_batch_messages(gobj, 0, NULL); // Resend by periodic timeout
    }

    if(priv->refusing_msgs) {
        queue_refuses_messages(gobj);   // to accept them again when none arrives
    }

    if(priv->timeout_backup > 0 && test_sectimer(priv->t_backup)) {
        if(trq_size(priv->trq_msgs)==0 && priv->pending_acks==0) {
            // Check and do backup only when no message. After a trq_load() that could not
            // read every pending message the queue is empty too: tr_queue refuses that backup
            trq_check_backup(priv->trq_msgs);
        }
        priv->t_backup = start_sectimer(priv->timeout_backup);
    }

    set_timeout(priv->timer, priv->timeout_poll);

    KW_DECREF(kw);
    return 0;
}

/***************************************************************************
 *  This event comes from clisrv TCP gobjs
 *  that haven't found a free server link.
 ***************************************************************************/
PRIVATE int ac_stopped(hgobj gobj, gobj_event_t event, json_t *kw, hgobj src)
{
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
    .mt_create = mt_create,
    .mt_destroy = mt_destroy,
    .mt_writing = mt_writing,
    .mt_reading = mt_reading,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_stats = mt_stats,
};

/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_QIOGATE);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/
GOBJ_DEFINE_EVENT(EV_SEND_FROM_QUEUE);
GOBJ_DEFINE_EVENT(EV_SAVE_MESSAGES);
GOBJ_DEFINE_EVENT(EV_QUEUE_SYNCED);

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "GClass ALREADY created",
            "gclass",       "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*----------------------------------------*
     *          Define States
     *----------------------------------------*/
    ev_action_t st_idle[] = {
        {EV_SEND_MESSAGE,       ac_send_message,        0},
        {EV_ON_MESSAGE,         ac_on_message,          0},
        {EV_ON_OPEN,            ac_on_open,             0},
        {EV_ON_CLOSE,           ac_on_close,            0},
        {EV_ON_OPEN_ERROR,      ac_emailsender_not_open, 0},
        {EV_ON_ID_NAK,          ac_emailsender_not_open, 0},
        {EV_TIMEOUT,            ac_timeout,             0},
        {EV_SEND_FROM_QUEUE,    ac_send_from_queue,     0},
        {EV_SAVE_MESSAGES,      ac_save_messages,       0},
        {EV_TRANGER_SYNCED,     ac_tranger_synced,      0},
        {EV_STOPPED,            ac_stopped,             0},
        {0,0,0}
    };

    states_t states[] = {
        {ST_IDLE,               st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {EV_SEND_MESSAGE,       0},
        {EV_ON_MESSAGE,         0},
        {EV_ON_OPEN,            0},
        {EV_ON_CLOSE,           0},
        {EV_ON_OPEN_ERROR,      0},     // of the emailsender, as EV_ON_ID_NAK
        {EV_ON_ID_NAK,          0},
        // bottom input
        {EV_TIMEOUT,            0},
        {EV_SEND_FROM_QUEUE,    0},
        {EV_SAVE_MESSAGES,      0},
        {EV_TRANGER_SYNCED,     0},
        {EV_QUEUE_SYNCED,       EVF_OUTPUT_EVENT},
        {EV_STOPPED,            0},
        {0, 0}
    };

    /*----------------------------------------*
     *          Create the gclass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,  // lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // authz_table,
        command_table,  // command_table,
        s_user_trace_level,
        0   // gcflag_t
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int register_c_qiogate(void)
{
    return create_gclass(C_QIOGATE);
}
