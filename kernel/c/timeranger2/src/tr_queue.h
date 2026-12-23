/****************************************************************************
 *          TR_QUEUE.H
 *
 *          Persistent queue based in TimeRanger
 *
 *          Copyright (c) 2019 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/

#pragma once

#include <sys/stat.h>
#include "timeranger2.h"

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
#define __MD_TRQ__ "__md_trq__"
#define __TRQ_BATCH__ "__trq_batch__"   // a frame of several messages: {"__trq_batch__": [msg, ...]}
#define __TRQ_ACKS__ "__trq_acks__"     // an ack of several: {"__trq_acks__": [{__md_trq__ of each + result}, ...]}

#define TRQ_MSG_PENDING   0x0001

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct {
    json_t *tranger;
    json_t *topic;
    char topic_name[256];
    int maximum_retries;
    dl_list_t dl_q_msg;
    uint64_t first_rowid;
    BOOL load_failed;           // the last trq_load() did not read every pending message
    BOOL backup_refused_said;   // trq_check_backup() said once that it refuses
    BOOL topic_missing_said;    // said once that the topic cannot be taken again
    int topic_blocked_by;         // what stopped the last open of the topic: what is asked before trying again
    struct stat topic_desc_stat;    // its topic_desc.json at the last open
    struct stat topic_keys_stat;    // its keys/ at the last open
} tr_queue_t;

typedef struct {
    DL_ITEM_FIELDS

    tr_queue_t *trq;
    md2_record_ex_t md_record;
    uint64_t mark;          // soft mark.
    json_int_t rowid;       // global rowid that it must match the rowid in md_record
} q_msg_t;


/***************************************************************
 *              Prototypes
 ***************************************************************/

/**
    Open queue (Remember previously open tranger2_startup())
*/
PUBLIC tr_queue_t *trq_open(
    json_t *tranger,
    const char *topic_name,
    const char *tkey,
    system_flag2_t system_flag, // KEY_TYPE_MASK2 forced to sf_rowid_key
    size_t backup_queue_size
);

/**
    Close queue (After close the queue, remember do tranger2_shutdown())
*/
PUBLIC void trq_close(tr_queue_t * trq);

/**
    Return size of queue (messages in queue)
*/
static inline size_t trq_size(tr_queue_t * trq)
{
    return dl_size(&trq->dl_q_msg);
}

/**
    Return tranger of queue
*/
static inline json_t * trq_tranger(tr_queue_t * trq)
{
    return trq->tranger;
}


/**
    Return topic of queue
*/
static inline json_t * trq_topic(tr_queue_t * trq)
{
    return trq->topic;
}


/**
    Load pending messages (with TRQ_MSG_PENDING flag)
    Content is not loaded or is discarded
    The rowid of the first pending message is saved as the queue's
    `first_rowid` (topic_var.json): the next load starts there.
    Return 0, or -1 when the load could not read every pending message
    (the list says `load_failed`): the messages it read ARE in the queue,
    and `first_rowid` is NOT moved nor saved, so that the next load, once
    the store is repaired, finds the ones this one could not read.
*/
PUBLIC int trq_load(tr_queue_t * trq);

/**
    Load all messages, filtering by rowid (with or without TRQ_MSG_PENDING flag)
    Content is not loaded or is discarded
*/
PUBLIC int trq_load_all(tr_queue_t * trq, int64_t from_rowid, int64_t to_rowid);

/**
    Load all messages, filtering by time (with or without TRQ_MSG_PENDING flag)
    Content is not loaded or is discarded
*/
PUBLIC int trq_load_all_by_time(tr_queue_t * trq, int64_t from_t, int64_t to_t);

/**
    Append a new message to queue forcing t

    If t (__t__) is 0 then the time will be set by TimeRanger with now time.

    The message (kw) is saved in disk with the user_flag TRQ_MSG_PENDING,
    leaving in q_msg_t only the metadata (to save memory).

    You can recover the message content with trq_msg_json().

    You must use trq_unload_msg() to mark a message as processed, removing from memory and
    resetting in disk the TRQ_MSG_PENDING user flag.
*/
PUBLIC q_msg_t * trq_append2(
    tr_queue_t * trq,
    json_int_t t,       // __t__ if 0 then the time will be set by TimeRanger with now time
    json_t *kw,         // owned
    uint16_t user_flag  // extra flags in addition to TRQ_MSG_PENDING
);

/**
    Append several messages to the queue, in one call: the ones that arrived
    together. The store writes them together (tranger2_append_records()), so
    each one costs less than a trq_append2().

    They are appended in the order of the list, and the first one that cannot
    be saved ends the call (logged): the ones before it are in the queue, that
    one and the ones after it are not.

    Return how many are in the queue. `msgs`, if not NULL, is an array of as
    many as messages: it gets the ones appended.

    Example:
        q_msg_t *msgs[2];
        json_t *jn_msgs = json_pack("[{s:i}, {s:i}]", "n", 1, "n", 2);
        if(trq_append_msgs(trq, 0, jn_msgs, 0, msgs) != 2) {
            // Error already logged
        }
*/
PUBLIC int trq_append_msgs(
    tr_queue_t * trq,
    json_int_t t,       // __t__ if 0 then the time will be set by TimeRanger with now time
    json_t *jn_msgs,    // owned, a list of messages
    uint16_t user_flag, // extra flags in addition to TRQ_MSG_PENDING
    q_msg_t **msgs      // as many as messages, to return them; NULL: not wanted
);

/**
    Append a new message to queue with the current time.
*/
static inline q_msg_t *trq_append(
    tr_queue_t * trq,
    json_t *kw  // owned
)
{
    return trq_append2(trq, 0, kw, 0);
}

/**
    Get a message from iter by his rowid
*/
PUBLIC q_msg_t * trq_get_by_rowid(tr_queue_t * trq, uint64_t rowid);

/**
    Check pending status of a rowid (low level)
    Return -1 if rowid not exists, 1 if pending, 0 if not pending.
    "Not exists": the queue has no record with that rowid AND that time
    (`__t__`, the md2 `__t__` of the record, as trq_msg_time() gives it).
    The pair can come from outside (the ack of a peer): -1 is said with no
    log, the caller says what it means there. E.g.:

        int pending = trq_check_pending_rowid(trq, __t__, rowid);
        if(pending < 0) {
            // not a message of this queue: an ack made up, or of a queue backed up
        } else if(pending == 0) {
            // acked before
        }
*/
PUBLIC int trq_check_pending_rowid(
    tr_queue_t * trq,
    uint64_t __t__,
    uint64_t rowid
);

/**
    Unload a message successfully from iter (disk TRQ_MSG_PENDING set to 0)
*/
PUBLIC void trq_unload_msg(q_msg_t *msg, int32_t result);

/**
    Mark a message.
    You must flag a message with TRQ_MSG_PENDING after append it to queue
        if you want recover it in the next open
        with the flag used in trq_load()
*/
PUBLIC int trq_set_hard_flag(q_msg_t *msg, uint16_t hard_mark, BOOL set);

/**
    Set soft mark
*/
PUBLIC uint64_t trq_set_soft_mark(q_msg_t *msg, uint64_t soft_mark, BOOL set);

/**
    Get if it's msg pending of ack
*/
static inline uint64_t trq_get_soft_mark(q_msg_t *msg)
{
    return msg->mark;
}

static inline q_msg_t *trq_first_msg(tr_queue_t * trq)
{
    return dl_first(&((tr_queue_t *)trq)->dl_q_msg);
}
static inline q_msg_t *trq_last_msg(tr_queue_t * trq)
{
    return dl_last(&((tr_queue_t *)trq)->dl_q_msg);
}

static inline q_msg_t *trq_next_msg(q_msg_t *msg)
{
    return dl_next(msg);
}
static inline q_msg_t *trq_prev_msg(q_msg_t *msg)
{
    return dl_prev(msg);
}

static inline md2_record_ex_t *trq_msg_md(q_msg_t *msg)
{
    return &msg->md_record;
}

/**
    Walk over instances
*/
#define qmsg_foreach_forward(trq, msg) \
    for((msg) = trq_first_msg(trq); \
        (msg)!=0 ; \
        (msg) = trq_next_msg(msg))

#define qmsg_foreach_forward_safe(trq, msg, next) \
   for((msg) = trq_first_msg(trq), (next) = (msg) ? trq_next_msg(msg) : 0; \
       (msg)!=0 ; \
       (msg) = (next), (next) = (msg) ? trq_next_msg(msg) : 0)

#define qmsg_foreach_backward(trq, msg) \
   for((msg) = trq_last_msg(trq); \
       (msg)!=0 ; \
       (msg) = trq_prev_msg(msg))

#define qmsg_foreach_backward_safe(trq, msg, prev) \
   for((msg) = trq_last_msg(trq), (prev) = trq_prev_msg(msg); \
       (msg)!=0 ; \
       (msg) = (prev), (prev) = trq_prev_msg(msg))

/**
    Get info of message
*/
PUBLIC md2_record_ex_t *trq_msg_md(q_msg_t *msg);
/*
    The message as it was queued, read from the store: without the
    __md_tranger__ the read adds and the "__rowid__" the append of the
    queue topic (keyed by rowid) adds. NULL if it cannot be read (logged).
*/
PUBLIC json_t *trq_msg_json(q_msg_t *msg); // Load the message, Return json is YOURS!!

static inline json_int_t trq_msg_rowid(q_msg_t *msg)
{
    return msg->rowid;
}
static inline uint64_t trq_msg_time(q_msg_t *msg)
{
    return msg->md_record.__t__;
}
static inline uint16_t trq_msg_hard_flag(q_msg_t *msg)
{
    return msg->md_record.user_flag;
}

/**
    Metadata
*/
PUBLIC int trq_set_metadata(
    json_t *kw,
    const char *key,
    json_t *jn_value // owned
);
PUBLIC json_t *trq_get_metadata( // WARNING The return json is not yours!
    json_t *kw
);

/**
    Return a new kw only with the message metadata
*/
PUBLIC json_t *trq_answer(
    json_t *jn_message,  // not owned, Gps message, to get only __MD_TRQ__
    int result
);

/**
    The messages of a frame that a C_QIOGATE sent, YOURS: the list of a batch
    ({"__trq_batch__": [msg, ...]}, with batch_msgs > 1: that key ALONE), or a
    list of the one message of any other frame. NULL when a batch is not a
    list of objects.
*/
PUBLIC json_t *trq_frame_msgs(
    json_t *jn_frame    // not owned
);

/**
    A new ack of several messages, YOURS: {"__trq_acks__": []}. Each answer
    goes in with trq_answers_add(), and the whole is sent back as one frame.
*/
PUBLIC json_t *trq_answers(void);

/**
    Add the answer of `jn_message` (its __md_trq__ and `result`) to
    `jn_answers` (from trq_answers()). -1 when the message has no metadata.
*/
PUBLIC int trq_answers_add(
    json_t *jn_answers, // not owned
    json_t *jn_message, // not owned
    int result
);

/**
    Do backup if needed: when the topic holds `backup_queue_size` records or
    more, it is moved to a backup and re-created EMPTY, and first_rowid is
    reset. Call it only with no message in the queue (c_qiogate: trq_size()
    == 0 and no pending ack).
    Return 0, or -1 when the backup is refused: the last trq_load() did not
    read every pending message (`load_failed` in the tr_queue_t), so an
    empty queue says nothing of the topic, and the backup would take the
    pending messages the load could not read. Said once with an ERROR,
    "Queue backup refused: its last load did not read every pending
    message"; refused until a trq_load() reads the queue whole.
    -1 also when the backup FAILS (tranger2_backup_topic() answers NULL):
    logged, "Queue backup failed: the queue goes on in its topic, not backed
    up"; the queue keeps its topic, opened again by the backup, and the next
    call tries again. Up to 7.25.4 the queue was left with no topic, and 0.
    When the topic cannot be opened again either ("Queue backup failed, and
    the queue has no topic"), the queue takes it again BY NAME as soon as it
    can be opened: at the next call, and at the next trq_msg_json() or ack
    of a message ("Queue topic taken again"). While it cannot, those calls
    fail (-1, NULL) and say it once, "Queue without topic, it cannot be
    opened". Up to 7.25.4 the topic stayed NULL for good: every read and
    ack failed, and this call answered 0 and never tried again.
*/
PUBLIC int trq_check_backup(tr_queue_t * trq);

#ifdef __cplusplus
}
#endif
