/****************************************************************************
 *          TR2Q_MQTT.C
 *
 *          Defines and functions for tr2_queue md2_record_ex_t.user_flag
 *          and manage Persistent mqtt queues based in TimeRanger
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <helpers.h>
#include "tr2q_mqtt.h"

/***************************************************************
 *              Constants
 ***************************************************************/
/*
 *  What stopped the last open of the queue's topic (topic_blocked_by)
 */
#define QUEUE_TOPIC_BLOCKED_UNSEEN  0   // nothing the queue can see: tried when a file changes
#define QUEUE_TOPIC_BLOCKED_BY_DESC 1   // topic_desc.json is no json: tried when it changes
#define QUEUE_TOPIC_BLOCKED_BY_DISK 2   // a file or keys/ cannot be opened: tried when they can

/*
 *  What waits in a queue NOT loaded, kept in its topic in memory (never
 *  saved): {"msgs", "bytes", "dropped"}. See tr2q_ready_for_queue()
 */
#define QUEUE_WAITING_KEY   "__tr2q_waiting__"

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void free_msg(void *msg_);
/**
    Mark a message.
    You must flag a message with TR2Q_MSG_PENDING after append it to queue
        if you want to recover it in the next open
        with the flag used in tr2q_load()
*/
PRIVATE int tr2q_set_hard_flag(q2_msg_t *msg, uint16_t hard_mark, BOOL set);
PRIVATE void drop_row_binary_key(hgobj gobj, tr2_queue_t *trq, json_t *jn_record);
PRIVATE json_t *take_queue_topic(tr2_queue_t *trq);

/***************************************************************
 *              Data
 ***************************************************************/

/********************************************************************
 * String Functions
 ********************************************************************/
const char *msg_flag_state_to_str(mqtt_msg_state_t state)
{
    switch (state) {
        case mqtt_ms_invalid:
            return "invalid";
        case mqtt_ms_publish_qos0:
            return "publish_qos0";
        case mqtt_ms_publish_qos1:
            return "publish_qos1";
        case mqtt_ms_wait_for_puback:
            return "wait_for_puback";
        case mqtt_ms_publish_qos2:
            return "publish_qos2";
        case mqtt_ms_wait_for_pubrec:
            return "wait_for_pubrec";
        case mqtt_ms_resend_pubrel:
            return "resend_pubrel";
        case mqtt_ms_wait_for_pubrel:
            return "wait_for_pubrel";
        case mqtt_ms_resend_pubcomp:
            return "resend_pubcomp";
        case mqtt_ms_wait_for_pubcomp:
            return "wait_for_pubcomp";
        case mqtt_ms_send_pubrec:
            return "send_pubrec";
        case mqtt_ms_queued:
            return "queued";
        default:
            return "unknown";
    }
}

/********************************************************************
 * String Functions
 ********************************************************************/
const char *msg_flag_direction_to_str(mqtt_msg_direction_t dir)
{
    switch (dir) {
        case mqtt_md_in:
            return "IN";
        case mqtt_md_out:
            return "OUT";
        default:
            return "";
    }
}

/********************************************************************
 * String Functions
 ********************************************************************/
const char *msg_flag_origin_to_str(mqtt_msg_origin_t orig)
{
    switch (orig) {
        case mqtt_mo_client:
            return "Client";
        case mqtt_mo_broker:
            return "Broker";
        default:
            return "None";
    }
}

/********************************************************************
 *  Build queue name
 ********************************************************************/
PUBLIC int build_queue_name(
    char *bf,
    size_t bfsize,
    const char *client_id,
    mqtt_msg_direction_t mqtt_msg_direction
) {
    return snprintf(
        bf,
        bfsize,
        "%s%s%s",
        client_id,
        mqtt_msg_direction?"-":"",
        msg_flag_direction_to_str(mqtt_msg_direction)
    );
}

/***************************************************************************
    Open queue
 ***************************************************************************/
PUBLIC tr2_queue_t *tr2q_open(
    json_t *tranger,
    const char *topic_name,
    const char *tkey,
    system_flag2_t system_flag, // KEY_TYPE_MASK forced to sf_rowid_key
    size_t max_inflight_messages,
    size_t backup_queue_size
) {
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*-------------------------------*
     *  Alloc memory
     *-------------------------------*/
    tr2_queue_t *trq = GBMEM_MALLOC(sizeof(tr2_queue_t));
    if(!trq) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Cannot create tr_queue. GBMEM_MALLOC() FAILED",
            NULL
        );
        return NULL;
    }
    trq->tranger = tranger;
    trq->max_inflight_messages = max_inflight_messages;
    trq->load_failed = FALSE;
    trq->backup_refused_said = FALSE;
    snprintf(trq->topic_name, sizeof(trq->topic_name), "%s", topic_name);

    json_t *jn_topic_ext = json_object();
    json_object_set_new(jn_topic_ext, "filename_mask", json_string("queue"));

    system_flag &= ~KEY_TYPE_MASK2;
    system_flag |= sf_rowid_key;

    /*-------------------------------*
     *  Open/Create topic
     *-------------------------------*/
    trq->topic = tranger2_create_topic( // IDEMPOTENT function
        trq->tranger,
        topic_name,
        "",
        tkey,
        jn_topic_ext,
        system_flag,
        0,
        0
    );
    if(!trq->topic) {
        // Error already logged
        tr2q_close(trq);
        return NULL;
    }
    dl_init(&trq->dl_inflight, 0);
    dl_init(&trq->dl_queued, 0);

    /*
     *  The limits of what waits, saved with the queue by its owner
     *  (tr2q_set_queued_limits()). A queue that does not say them has
     *  none: 0, the default
     */
    json_int_t max_queued_messages = kw_get_int(gobj, trq->topic, "max_queued_messages", 0, 0);
    json_int_t max_queued_bytes = kw_get_int(gobj, trq->topic, "max_queued_bytes", 0, 0);
    trq->max_queued_messages = (max_queued_messages > 0)? (size_t)max_queued_messages : 0;
    trq->max_queued_bytes = (max_queued_bytes > 0)? (size_t)max_queued_bytes : 0;

    if(backup_queue_size > 0 && kw_get_bool(gobj, trq->tranger, "master", 0, KW_REQUIRED)) {
        json_t *jn_topic_var = json_object();
        json_object_set_new(
            jn_topic_var,
            "backup_queue_size",
            json_integer((json_int_t)backup_queue_size)
        );
        tranger2_write_topic_var(
            trq->tranger,
            topic_name,
            jn_topic_var  // owned
        );
    }

    return trq;
}

/***************************************************************************
    Close queue (After close the queue remember tranger2_shutdown())
 ***************************************************************************/
PUBLIC void tr2q_close(tr2_queue_t *trq)
{
    dl_flush(&((tr2_queue_t *)trq)->dl_inflight, free_msg);
    dl_flush(&((tr2_queue_t *)trq)->dl_queued, free_msg);
    GBMEM_FREE(trq);
}

/***************************************************************************
    Set verbose
 ***************************************************************************/
PUBLIC void tr2q_set_verbose(tr2_queue_t *trq, BOOL verbose)
{
    if(!trq) {
        return; // Error already logged: tr2q_open() did not open the queue
    }
    trq->verbose = verbose;
}

/***************************************************************************
 *  The path of a file of the queue's topic, quietly
 ***************************************************************************/
PRIVATE BOOL queue_topic_file_path(char *path, size_t size, tr2_queue_t *trq, const char *filename)
{
    char topic_dir[PATH_MAX];
    if(tranger2_topic_path(topic_dir, sizeof(topic_dir), trq->tranger, trq->topic_name) < 0) {
        return FALSE;   // Error already logged
    }
    if(!build_path(path, size, topic_dir, filename, NULL)) {
        return FALSE;   // Error already logged
    }
    return TRUE;
}

/***************************************************************************
 *  What a file of the queue's topic is on disk (inode, size, mtime, ctime),
 *  asked quietly. Zeroed when it is not there.
 ***************************************************************************/
PRIVATE void stat_queue_topic_file(tr2_queue_t *trq, const char *filename, struct stat *st)
{
    char path[PATH_MAX];
    if(!queue_topic_file_path(path, sizeof(path), trq, filename) || stat(path, st) < 0) {
        memset(st, 0, sizeof(*st));
    }
}

PRIVATE BOOL same_file_stat(const struct stat *a, const struct stat *b)
{
    return (a->st_dev == b->st_dev &&
            a->st_ino == b->st_ino &&
            a->st_mode == b->st_mode &&
            a->st_size == b->st_size &&
            a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
            a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
            a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
            a->st_ctim.tv_nsec == b->st_ctim.tv_nsec)? TRUE: FALSE;
}

/***************************************************************************
 *  Does the queue's topic_desc.json load? Asked quietly, the way the open
 *  reads it: -1 it cannot be opened (not there, no permission, no fd),
 *  0 it opens and is not json, 1 it loads.
 ***************************************************************************/
PRIVATE int queue_topic_desc_loads(tr2_queue_t *trq)
{
    char path[PATH_MAX];
    if(!queue_topic_file_path(path, sizeof(path), trq, "topic_desc.json")) {
        return -1;
    }
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0) {
        return -1;
    }
    json_error_t error;
    json_t *jn = json_loadfd(fd, 0, &error);
    close(fd);
    int loads = jn? 1: 0;
    JSON_DECREF(jn)
    return loads;
}

/***************************************************************************
 *  Can the queue's keys/ be listed? Asked quietly, the way the open lists
 *  it (find_keys_in_disk): a keys/ that is not there is nothing missing;
 *  one that cannot be opened or read, or holds an entry whose type cannot
 *  be asked (EIO; an EACCES is listed), fails the open.
 ***************************************************************************/
PRIVATE BOOL queue_topic_keys_listable(tr2_queue_t *trq)
{
    char keys[PATH_MAX];
    if(!queue_topic_file_path(keys, sizeof(keys), trq, "keys")) {
        return FALSE;
    }
    DIR *dir = opendir(keys);
    if(!dir) {
        return (errno == ENOENT)? TRUE: FALSE;
    }
    BOOL listable = TRUE;
    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {
        #ifdef DT_DIR
        if(entry->d_type != DT_UNKNOWN) {
            continue;
        }
        #endif
        if(entry->d_name[0] == '.' &&
          (entry->d_name[1] == '\0' ||
           (entry->d_name[1] == '.' && entry->d_name[2] == '\0'))) {
            continue;
        }
        char path[PATH_MAX];
        struct stat st;
        if(!build_path(path, sizeof(path), keys, entry->d_name, NULL) ||
                (lstat(path, &st) < 0 && errno != ENOENT && errno != EACCES)) {
            listable = FALSE;
            break;
        }
    }
    if(listable && errno != 0) {
        listable = FALSE;
    }
    closedir(dir);
    return listable;
}

/***************************************************************************
 *  What stopped the last open of the topic, asked quietly once it failed.
 *  It decides what the queue asks before it tries the open again.
 ***************************************************************************/
PRIVATE int what_blocks_queue_topic(tr2_queue_t *trq)
{
    int desc = queue_topic_desc_loads(trq);
    if(desc == 0) {
        return QUEUE_TOPIC_BLOCKED_BY_DESC;
    }
    if(desc < 0 || !queue_topic_keys_listable(trq)) {
        return QUEUE_TOPIC_BLOCKED_BY_DISK;
    }
    return QUEUE_TOPIC_BLOCKED_UNSEEN;
}

/***************************************************************************
 *  Is the topic worth opening again? Asked quietly, so a call that finds
 *  the cause still there logs nothing:
 *  - topic_desc.json loaded as no json: only once it changes. A readable
 *    file that does not load fails the same way every time, and each open
 *    logs its causes again.
 *  - a file or keys/ could not be opened or listed (permissions, EMFILE,
 *    EIO, a key whose type cannot be asked): once both can. Their cause
 *    goes away with the file untouched.
 *  - nothing the queue could see: once topic_desc.json or keys/ changes.
 ***************************************************************************/
PRIVATE BOOL queue_topic_worth_opening(tr2_queue_t *trq)
{
    struct stat st;
    switch(trq->topic_blocked_by) {
        case QUEUE_TOPIC_BLOCKED_BY_DESC:
            if(queue_topic_desc_loads(trq) < 0) {
                return FALSE;
            }
            stat_queue_topic_file(trq, "topic_desc.json", &st);
            return !same_file_stat(&st, &trq->topic_desc_stat);

        case QUEUE_TOPIC_BLOCKED_BY_DISK:
            return (queue_topic_desc_loads(trq) >= 0 && queue_topic_keys_listable(trq))?
                TRUE: FALSE;

        case QUEUE_TOPIC_BLOCKED_UNSEEN:
        default:
            stat_queue_topic_file(trq, "topic_desc.json", &st);
            if(!same_file_stat(&st, &trq->topic_desc_stat)) {
                return TRUE;
            }
            stat_queue_topic_file(trq, "keys", &st);
            return !same_file_stat(&st, &trq->topic_keys_stat);
    }
}

/***************************************************************************
 *  The topic of the queue. A backup that failed, and could not open the
 *  topic again, left it NULL: it is taken again by name as soon as it can
 *  be opened (up to 7.25.4 it stayed NULL for good: every read and ack of
 *  the queue failed, and the backup was never tried again). The topic the
 *  tranger already has open is taken as it is (an append opens it by name).
 *  NULL while it cannot, said once, and once more when it is taken again.
 *  In between the open is tried again only when what stopped it may be gone
 *  (queue_topic_worth_opening), asked quietly: through tranger2_topic() at
 *  every call, a topic that cannot be opened would log the errors of the
 *  open on every call -- the broker asks every second per session.
 *  What the files were is kept BEFORE each open, so a change during the
 *  open is not missed.
 ***************************************************************************/
PRIVATE json_t *take_queue_topic(tr2_queue_t *trq)
{
    if(trq->topic) {
        return trq->topic;
    }

    hgobj gobj = (hgobj)json_integer_value(json_object_get(trq->tranger, "gobj"));
    json_t *topic = json_object_get(json_object_get(trq->tranger, "topics"), trq->topic_name);
    if(!topic) {
        if(trq->topic_missing_said && !queue_topic_worth_opening(trq)) {
            return NULL;    // said already
        }

        stat_queue_topic_file(trq, "topic_desc.json", &trq->topic_desc_stat);
        stat_queue_topic_file(trq, "keys", &trq->topic_keys_stat);
        topic = tranger2_topic(trq->tranger, trq->topic_name);  // logs the cause when it fails
        if(!topic) {
            trq->topic_blocked_by = what_blocks_queue_topic(trq);
            if(!trq->topic_missing_said) {
                trq->topic_missing_said = TRUE;
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", "Queue without topic, it cannot be opened",
                    "topic_name",   "%s", trq->topic_name,
                    NULL
                );
            }
            return NULL;
        }
    }

    trq->topic = topic;
    trq->topic_missing_said = FALSE;
    gobj_log_info(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "Queue topic taken again",
        "topic_name",   "%s", trq->topic_name,
        NULL
    );
    return trq->topic;
}

/***************************************************************************
    Set the limits of the messages that wait, and save them with the queue
 ***************************************************************************/
PUBLIC int tr2q_set_queued_limits(
    tr2_queue_t *trq,
    size_t max_queued_messages,
    size_t max_queued_bytes
) {
    if(!trq) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "trq NULL",
            NULL
        );
        return -1;
    }
    hgobj gobj = (hgobj)json_integer_value(json_object_get(trq->tranger, "gobj"));

    /*
     *  Written only when they change: a connection sets them at each open,
     *  and a queue with no limits (the default) never writes them
     */
    if(trq->max_queued_messages == max_queued_messages && trq->max_queued_bytes == max_queued_bytes) {
        return 0;
    }
    trq->max_queued_messages = max_queued_messages;
    trq->max_queued_bytes = max_queued_bytes;

    if(!take_queue_topic(trq)) {
        return -1;  // Error already logged
    }
    if(!kw_get_bool(gobj, trq->tranger, "master", 0, KW_REQUIRED)) {
        return 0;   // not the writer of the store: the limits of this handle only
    }

    json_t *jn_topic_var = json_pack("{s:I, s:I}",
        "max_queued_messages", (json_int_t)max_queued_messages,
        "max_queued_bytes", (json_int_t)max_queued_bytes
    );
    return tranger2_write_topic_var(
        trq->tranger,
        trq->topic_name,
        jn_topic_var  // owned
    );  // Error already logged
}

/***************************************************************************
 *  Count a pending record of a queue not loaded: only its metadata is read
 ***************************************************************************/
PRIVATE int count_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list, // iterator or rt_list/rt_disk id, don't own
    json_int_t rowid,   // global rowid of key
    md2_record_ex_t *md_record,
    json_t *jn_record // must be owned, can be null if only_md
) {
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    uint64_t *waiting = (uint64_t *)(uintptr_t)kw_get_int(gobj, list, "waiting", 0, KW_REQUIRED);

    if(waiting) {
        waiting[0]++;
        waiting[1] += md_record->__size__;
    }
    JSON_DECREF(jn_record)
    return 0;
}

/***************************************************************************
 *  What waits in a queue NOT loaded: every pending record of its topic.
 *  Counted once, by the metadata of the records from the first pending
 *  one (as tr2q_load() finds them), and kept in the topic in memory:
 *  tr2q_append() adds to it, tr2q_load() forgets it. A topic deleted, or
 *  re-created by a backup, takes it with it.
 *  Return NULL when it cannot be counted (logged).
 ***************************************************************************/
PRIVATE json_t *queue_waiting(tr2_queue_t *trq)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(trq->tranger, "gobj"));

    json_t *topic = take_queue_topic(trq);
    if(!topic) {
        return NULL;    // Error already logged
    }
    json_t *jn_waiting = json_object_get(topic, QUEUE_WAITING_KEY);
    if(jn_waiting) {
        return jn_waiting;
    }

    uint64_t waiting[2] = {0, 0};   // messages, bytes
    json_t *match_cond = json_pack("{s:i, s:b, s:I}",
        "user_flag_mask_set", (int)TR2Q_MSG_PENDING,
        "only_md", 1,
        "load_record_callback", (json_int_t)(uintptr_t)count_record_callback
    );
    uint64_t first_rowid = kw_get_int(gobj, topic, "first_rowid", 0, 0);
    if(first_rowid && first_rowid <= tranger2_topic_size(trq->tranger, trq->topic_name)) {
        json_object_set_new(match_cond, "from_rowid", json_integer((json_int_t)first_rowid));
    }
    json_t *jn_extra = json_pack("{s:s, s:I}",
        "topic_name", trq->topic_name,
        "waiting", (json_int_t)(uintptr_t)waiting
    );
    json_t *tr_list = tranger2_open_list(
        trq->tranger,
        trq->topic_name,
        match_cond, // owned
        jn_extra,   // owned
        NULL,       // rt_id
        FALSE,
        NULL        // creator
    );
    if(!tr_list) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Cannot count the pending messages of the queue",
            "topic_name",   "%s", trq->topic_name,
            NULL
        );
        return NULL;
    }
    tranger2_close_list(trq->tranger, tr_list);

    jn_waiting = json_pack("{s:I, s:I, s:I}",
        "msgs", (json_int_t)waiting[0],
        "bytes", (json_int_t)waiting[1],
        "dropped", (json_int_t)0
    );
    if(!jn_waiting) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "json_pack() FAILED",
            "topic_name",   "%s", trq->topic_name,
            NULL
        );
        return NULL;
    }
    json_object_set_new(topic, QUEUE_WAITING_KEY, jn_waiting);
    return jn_waiting;
}

/***************************************************************************
    Is there room for one more message to wait?
 ***************************************************************************/
PUBLIC BOOL tr2q_ready_for_queue(tr2_queue_t *trq)
{
    if(!trq) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "trq NULL",
            NULL
        );
        return FALSE;
    }
    if(trq->max_queued_messages == 0 && trq->max_queued_bytes == 0) {
        return TRUE;
    }

    size_t msgs;
    size_t bytes;
    if(trq->loaded) {
        msgs = tr2q_queued_size(trq);
        bytes = trq->queued_bytes;
        if(trq->max_inflight_messages == 0) {
            /*
             *  No window: nothing is ever queued, what waits is in flight
             */
            msgs += tr2q_inflight_size(trq);
            bytes += trq->inflight_bytes;
        }
    } else {
        json_t *jn_waiting = queue_waiting(trq);
        if(!jn_waiting) {
            return TRUE;    // Error already logged; the append says what fails
        }
        msgs = (size_t)json_integer_value(json_object_get(jn_waiting, "msgs"));
        bytes = (size_t)json_integer_value(json_object_get(jn_waiting, "bytes"));
    }

    if(trq->max_queued_messages > 0 && msgs >= trq->max_queued_messages) {
        return FALSE;
    }
    if(trq->max_queued_bytes > 0 && bytes >= trq->max_queued_bytes) {
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
    Count a message refused by tr2q_ready_for_queue(), in a queue not loaded
 ***************************************************************************/
PUBLIC uint64_t tr2q_count_dropped(tr2_queue_t *trq)
{
    if(!trq || trq->loaded) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", trq? "queue loaded: its owner counts what it drops" : "trq NULL",
            NULL
        );
        return 0;
    }
    json_t *jn_waiting = queue_waiting(trq);
    if(!jn_waiting) {
        return 0;   // Error already logged
    }
    json_int_t dropped = json_integer_value(json_object_get(jn_waiting, "dropped")) + 1;
    json_object_set_new(jn_waiting, "dropped", json_integer(dropped));
    return (uint64_t)dropped;
}

/***************************************************************************
 *  The queue is loaded: its lists say what waits from now on. What was
 *  counted while it was not loaded is forgotten, and what was dropped then
 *  is said.
 ***************************************************************************/
PRIVATE void forget_queue_waiting(tr2_queue_t *trq)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(trq->tranger, "gobj"));

    json_t *topic = take_queue_topic(trq);
    if(!topic) {
        return; // Error already logged
    }
    json_t *jn_waiting = json_object_get(topic, QUEUE_WAITING_KEY);
    if(!jn_waiting) {
        return;
    }
    json_int_t dropped = json_integer_value(json_object_get(jn_waiting, "dropped"));
    if(dropped > 0) {
        gobj_log_info(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Queue loaded: messages were dropped while it was full, with no connection",
            "topic_name",   "%s", trq->topic_name,
            "dropped",      "%ld", (long)dropped,
            "max_queued_messages", "%ld", (long)trq->max_queued_messages,
            "max_queued_bytes", "%ld", (long)trq->max_queued_bytes,
            NULL
        );
    }
    json_object_del(topic, QUEUE_WAITING_KEY);
}

/***************************************************************************
    Set first rowid to search
 ***************************************************************************/
PRIVATE void tr2q_set_first_rowid(tr2_queue_t *trq, uint64_t first_rowid)
{
    hgobj gobj = 0;

    trq->first_rowid = first_rowid;

    if(kw_get_bool(gobj, trq->tranger, "master", 0, KW_REQUIRED)) {
        json_t *jn_topic_var = json_object();
        json_object_set_new(
            jn_topic_var,
            "first_rowid",
            json_integer((json_int_t)first_rowid)
        );
        // first_rowid will be set in trq->topic too
        tranger2_write_topic_var(
            trq->tranger,
            trq->topic_name,
            jn_topic_var  // owned
        );
    }
}

/***************************************************************************
 *  A row read from disk is a json: its gbuffer is serialized in "payload"
 *  (tr2q_append()), and tr2q_msg_json() rebuilds it. A row with a
 *  "gbuffer" key of its own is a corrupt or foreign one, and the key is
 *  data: kept, it was taken for a pointer (KW_DECREF of the row, and the
 *  message carried it as its gbuffer). It goes, and the message is
 *  rebuilt from its "payload".
 ***************************************************************************/
PRIVATE void drop_row_binary_key(hgobj gobj, tr2_queue_t *trq, json_t *jn_record)
{
    if(!json_object_get(jn_record, "gbuffer")) {
        return;
    }
    json_object_del(jn_record, "gbuffer");
    gobj_log_warning(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "A row of the queue with a 'gbuffer' key, a binary field name: dropped",
        "topic",        "%s", trq->topic_name,
        NULL
    );
}

/***************************************************************************
    New msg in memory
 ***************************************************************************/
PRIVATE q2_msg_t *new_msg(
    tr2_queue_t *trq,
    json_int_t rowid, // global rowid that it must match the rowid in md_record
    uint16_t mid,
    const md2_record_ex_t *md_record,
    json_t *kw_record // owned
) {
    hgobj gobj = 0;

    /*
     *  Alloc memory
     */
    q2_msg_t *msg = GBMEM_MALLOC(sizeof(q2_msg_t));
    if(!msg) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "Cannot create msg. GBMEM_MALLOC() FAILED",
            NULL
        );
        KW_DECREF(kw_record)
        return NULL;
    }
    if(rowid != md_record->rowid) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "rowid NOT MATCH",
            "rowid",        "%d", (int)rowid,
            "md_rowid",     "%d", (int)md_record->rowid,
            NULL
        );
    }
    memmove(&msg->md_record, md_record, sizeof(md2_record_ex_t));
    msg->trq = trq;
    msg->mid = mid;
    msg->rowid = rowid;

    if(trq->max_inflight_messages == 0 || tr2q_inflight_size(trq) < trq->max_inflight_messages) {
        dl_add(&trq->dl_inflight, msg);
        msg->kw_record = kw_record;
        msg->inflight = TRUE;
        trq->inflight_bytes += md_record->__size__;
    } else {
        dl_add(&trq->dl_queued, msg);
        msg->inflight = FALSE;
        trq->queued_bytes += md_record->__size__;
        KW_DECREF(kw_record)
    }

    return msg;
}

/***************************************************************************
    Free msg
 ***************************************************************************/
PRIVATE void free_msg(void *msg_)
{
    q2_msg_t *msg = msg_;
    KW_DECREF(msg->kw_record)
    memset(msg, 0, sizeof(q2_msg_t));
    GBMEM_FREE(msg);
}

/***************************************************************************

 ***************************************************************************/
PRIVATE int load_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list, // iterator or rt_list/rt_disk id, don't own
    json_int_t rowid,   // global rowid of key
    md2_record_ex_t *md_record,
    json_t *jn_record // must be owned, can be null if only_md
) {
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    tr2_queue_t *trq = (tr2_queue_t *)(uintptr_t)kw_get_int(gobj, list, "trq", 0, KW_REQUIRED);

    if(trq->first_rowid==0) {
        // The first record called is the first pending record
        trq->first_rowid = rowid;
    }
    drop_row_binary_key(gobj, trq, jn_record);
    uint16_t mid = kw_get_int(gobj, jn_record, "mid", 0, KW_REQUIRED);

    /*
     *  Traced BEFORE new_msg(): it releases the row of a queued message
     *  (up to 7.30.17 the trace read it after, freed)
     */
    if(trq->verbose) {
        BOOL retain = (int)kw_get_bool(gobj, jn_record, "retain", 0, KW_REQUIRED);
        trace_machine2("💾💾 ==> LOAD MSG tr2q %s, session '%s', topic '%s', qos %d, retain %d %s",
            tranger2_topic_name(topic),
            kw_get_str(gobj, jn_record, "client_id", "", KW_REQUIRED),
            kw_get_str(gobj, jn_record, "topic", "", KW_REQUIRED),
            (int)kw_get_int(gobj, jn_record, "qos", 0, KW_REQUIRED),
            retain,
            retain?"🔀🔀":""
        ); // ♥🔵🔴💙🔷🔶🔀💾
        gobj_trace_json(gobj, jn_record, "💾💾 ==> LOAD MSG tr2q");
    }

    new_msg(trq, rowid, mid, md_record, jn_record);

    return 0;
}

PUBLIC int tr2q_load(tr2_queue_t *trq)
{
    hgobj gobj = 0;

    if(!trq) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "trq NULL",
            NULL
        );
        return -1;
    }

    trq->loaded = TRUE;
    forget_queue_waiting(trq);

    json_t *match_cond = json_object();
    json_object_set_new(
        match_cond,
        "user_flag_mask_set",
        json_integer(TR2Q_MSG_PENDING)
    );

    uint64_t last_first_rowid = kw_get_int(
        gobj,
        take_queue_topic(trq),
        "first_rowid",  // get from topic_var (tr2q_set_first_rowid)
        0,
        0
    );
    if(last_first_rowid) {
        if(last_first_rowid <= tranger2_topic_size(trq->tranger, trq->topic_name)) {
            json_object_set_new(
                match_cond,
                "from_rowid",
                json_integer((json_int_t)last_first_rowid)
            );
        }
    }

    /*
     *  We manage the callback, user not implied.
     *  Maintains a list of message's metadata.
     *  Load the message when need it.
     */
    json_object_set_new(
        match_cond,
        "load_record_callback",
        json_integer((json_int_t)(uintptr_t)load_record_callback)
    );

    trq->first_rowid = 0;

    json_t *jn_extra = json_pack("{s:s, s:I}",
        "topic_name", trq->topic_name,
        "trq", (json_int_t)(uintptr_t)trq
    );

    json_t *tr_list = tranger2_open_list(
        trq->tranger,
        trq->topic_name,
        match_cond, // owned
        jn_extra,   // owned
        NULL,       // rt_id
        FALSE,
        NULL        // creator
    );
    if(!tr_list) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TREEDB,
            "msg",          "%s", "tranger2_open_list() failed",
            "topic_name",   "%s", trq->topic_name,
            NULL
        );
    }
    BOOL load_failed = (!tr_list || json_is_true(json_object_get(tr_list, "load_failed")))?
        TRUE: FALSE;
    tranger2_close_list(trq->tranger, tr_list);

    /*
     *  A load that did not read every pending message says nothing of where
     *  the first one is: first_rowid is not moved nor saved. Up to 7.25.4
     *  it was set to the size of the topic and saved, and the messages the
     *  load could not read were skipped for ever, even once the store was
     *  repaired. The next load starts where the last good one said.
     */
    if(load_failed) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Queue loaded without some of its messages: its first_rowid is not moved nor saved",
            "topic_name",   "%s", trq->topic_name,
            "first_rowid",  "%ld", (long)last_first_rowid,
            NULL
        );
        trq->first_rowid = last_first_rowid;
        trq->load_failed = TRUE;
        return -1;
    }
    trq->load_failed = FALSE;
    trq->backup_refused_said = FALSE;

    if(trq->first_rowid==0) {
        // No pending msg, set the last rowid
        trq->first_rowid = tranger2_topic_size(trq->tranger, trq->topic_name);
    }
    if(trq->first_rowid) {
        tr2q_set_first_rowid(trq, trq->first_rowid);
    }

    return 0;
}

/***************************************************************************

 ***************************************************************************/
PUBLIC int tr2q_load_all(tr2_queue_t *trq, int64_t from_rowid, int64_t to_rowid)
{
    json_t *match_cond = json_object();
    if(from_rowid) {
        json_object_set_new(match_cond, "from_rowid", json_integer(from_rowid));
    }
    if(to_rowid) {
        json_object_set_new(match_cond, "to_rowid", json_integer(to_rowid));
    }
    json_object_set_new(match_cond, "load_record_callback", json_integer((json_int_t)(uintptr_t)load_record_callback));

    json_t *jn_extra = json_pack("{s:s, s:I}",
        "topic_name", trq->topic_name,
        "trq", (json_int_t)(uintptr_t)trq
    );
    json_t *tr_list = tranger2_open_list(
        trq->tranger,
        trq->topic_name,
        match_cond, // owned
        jn_extra,   // owned
        NULL,       // rt_id
        FALSE,
        NULL        // creator
    );
    tranger2_close_list(trq->tranger, tr_list);

    return 0;
}

/***************************************************************************

 ***************************************************************************/
PUBLIC int tr2q_load_all_by_time(tr2_queue_t *trq, int64_t from_t, int64_t to_t)
{
    json_t *match_cond = json_object();
    if(from_t) {
        json_object_set_new(match_cond, "from_t", json_integer(from_t));
    }
    if(to_t) {
        json_object_set_new(match_cond, "to_t", json_integer(to_t));
    }
    json_object_set_new(
        match_cond,
        "load_record_callback",
        json_integer((json_int_t)(uintptr_t)load_record_callback)
    );

    json_t *jn_extra = json_pack("{s:s, s:I}",
        "topic_name", trq->topic_name,
        "trq", (json_int_t)(uintptr_t)trq
    );
    json_t *tr_list = tranger2_open_list(
        trq->tranger,
        trq->topic_name,
        match_cond, // owned
        jn_extra,   // owned
        NULL,       // rt_id
        FALSE,
        NULL        // creator
    );
    tranger2_close_list(trq->tranger, tr_list);

    return 0;
}

/***************************************************************************
    Append a new message to queue forcing t

    If t (__t__) is 0 then the time will be set by TimeRanger with now time.

    The message (kw) is saved in disk with the user_flag TR2Q_MSG_PENDING,
    leaving in q2_msg_t only the metadata (to save memory).

    You can recover the message content with tr2q_msg_json().

    You must use tr2q_unload_msg() to mark a message as processed, removing from memory and
    resetting in disk the TR2Q_MSG_PENDING user flag.
 ***************************************************************************/
PUBLIC q2_msg_t *tr2q_append(
    tr2_queue_t *trq,
    json_int_t t,   // __t__ if 0 then the time will be set by TimeRanger with now time
    json_t *kw,     // owned
    uint16_t user_flag  // extra flags in addition to TR2Q_MSG_PENDING
) {
    hgobj gobj = 0;

    if(!kw || kw->refcount <= 0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "kw NULL",
            "topic",        "%s", trq->topic_name,
            NULL
        );
        return NULL;
    }

    /*
     *  Remove gbuffer from kw, serialize to save in tranger2, and restore later
     */
    gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(
        gobj, kw, "gbuffer", 0, KW_REQUIRED|KW_EXTRACT
    );
    if(gbuf) {
        json_object_set_new(kw, "payload", gbuffer_serialize(gobj, gbuf));
    }
    uint16_t mid = kw_get_int(gobj, kw, "mid", 0, KW_REQUIRED);

    md2_record_ex_t md_record;
    if(tranger2_append_record(
        trq->tranger,
        trq->topic_name,
        t,                              // __t__
        user_flag | TR2Q_MSG_PENDING,   // __flag__
        &md_record,
        json_incref(kw) // owned
    )<0) {
        /*
         *  Error already logged; md_record is not filled, do not enqueue
         *  garbage. The gbuffer goes back to the kw first: each owner of the
         *  kw has a reference of it, and each KW_DECREF releases one
         */
        json_object_set_new(kw, "gbuffer", json_integer((json_int_t)(uintptr_t)gbuf));
        KW_DECREF(kw)
        return NULL;
    }

    json_object_set_new(kw, "gbuffer", json_integer((json_int_t)(uintptr_t)gbuf));

    if(!trq->loaded) {
        /*
         *  A queue not loaded: one more waits, if they were counted
         *  (tr2q_ready_for_queue()); not counted yet, the count will find it
         */
        json_t *jn_waiting = json_object_get(trq->topic, QUEUE_WAITING_KEY);
        if(jn_waiting) {
            json_object_set_new(
                jn_waiting,
                "msgs",
                json_integer(json_integer_value(json_object_get(jn_waiting, "msgs")) + 1)
            );
            json_object_set_new(
                jn_waiting,
                "bytes",
                json_integer(
                    json_integer_value(json_object_get(jn_waiting, "bytes")) +
                        (json_int_t)md_record.__size__
                )
            );
        }
    }

    q2_msg_t *msg = new_msg(
        trq,
        (json_int_t)md_record.rowid,
        mid,
        &md_record,
        kw  // owned
    );

    return msg;
}

/***************************************************************************
    Move a message from queued list to inflight list
 ***************************************************************************/
PUBLIC int tr2q_move_from_queued_to_inflight(q2_msg_t *msg)
{
    tr2_queue_t *trq = msg->trq;

    /*
     *  Its content is loaded BEFORE it goes in flight: a message in flight
     *  must have it. Up to 7.25.4 it was moved first, and a failed read
     *  left it in flight with no content (an incoming QoS 2 message then
     *  never got its PUBREC, nor completed).
     */
    if(!tr2q_msg_json(msg)) {
        hgobj gobj = (hgobj)json_integer_value(json_object_get(trq->tranger, "gobj"));
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "Cannot load the content of a queued message: it stays queued",
            "topic_name",   "%s", trq->topic_name,
            "rowid",        "%lu", (unsigned long)msg->rowid,
            NULL
        );
        return -1;
    }

    int ret = dl_delete(&trq->dl_queued, msg, NULL);
    if(ret<0) {
        // Error already logged
        return ret;
    }
    dl_add(&trq->dl_inflight, msg);
    msg->inflight = TRUE;
    trq->queued_bytes -= MIN(trq->queued_bytes, msg->md_record.__size__);
    trq->inflight_bytes += msg->md_record.__size__;

    return 0;
}

/***************************************************************************
    Unload a message from iter and hard mark with TR2Q_MSG_PENDING set to 0
 ***************************************************************************/
PUBLIC int tr2q_unload_msg(q2_msg_t *msg, int32_t result)
{
    int ret = 0;
    tr2q_set_hard_flag(msg, TR2Q_MSG_PENDING, 0);   // Error already logged: it comes again at the next load

    /*
     *  Its bytes leave the count; read before free_msg() clears the message
     */
    tr2_queue_t *trq = msg->trq;
    size_t size = msg->md_record.__size__;
    if(msg->inflight) {
        ret = dl_delete(&trq->dl_inflight, msg, free_msg);
        if(ret == 0) {
            trq->inflight_bytes -= MIN(trq->inflight_bytes, size);
        }
    } else {
        ret = dl_delete(&trq->dl_queued, msg, free_msg);
        if(ret == 0) {
            trq->queued_bytes -= MIN(trq->queued_bytes, size);
        }
    }
    return ret;
}

/***************************************************************************
    Get a message from iter by his rowid
 ***************************************************************************/
PUBLIC q2_msg_t *tr2q_get_by_rowid(tr2_queue_t *trq, uint64_t rowid)
{
    register q2_msg_t *msg;

    Q2MSG_FOREACH_FORWARD_INFLIGHT(trq, msg) {
        if(msg->rowid == rowid) {
            msg->inflight = TRUE;
            return msg;
        }
    }
    Q2MSG_FOREACH_FORWARD_QUEUED(trq, msg) {
        if(msg->rowid == rowid) {
            msg->inflight = FALSE;
            return msg;
        }
    }

    return NULL;
}

/***************************************************************************
    Get a message from iter by his mid
 ***************************************************************************/
PUBLIC q2_msg_t *tr2q_get_by_mid(tr2_queue_t *trq, json_int_t mid)
{
    register q2_msg_t *msg;

    Q2MSG_FOREACH_FORWARD_INFLIGHT(trq, msg) {
        if(msg->mid == mid) {
            msg->inflight = TRUE;
            return msg;
        }
    }
    Q2MSG_FOREACH_FORWARD_QUEUED(trq, msg) {
        if(msg->mid == mid) {
            msg->inflight = FALSE;
            return msg;
        }
    }

    return NULL;
}

/***************************************************************************
    Get the message content
 ***************************************************************************/
PUBLIC json_t *tr2q_msg_json(q2_msg_t *msg) // Return is not yours, free with tr2q_unload_msg()
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(msg->trq->tranger, "gobj"));

    if(!msg->kw_record) {
        json_t *topic = take_queue_topic(msg->trq);
        if(!topic) {
            return NULL;    // Error already logged
        }
        msg->kw_record = tranger2_read_record_content( // return is yours
            msg->trq->tranger,
            topic,
            "",
            &msg->md_record
        );
        drop_row_binary_key(gobj, msg->trq, msg->kw_record);
    }

    /*
     *  Deserialize payload back to gbuffer
     *  (needed both for on-demand disk loads and for inflight messages
     *  loaded at queue startup via tr2q_load, which have "payload" but no "gbuffer")
     */
    if(msg->kw_record && !json_object_get(msg->kw_record, "gbuffer")) {
        json_t *jn_payload = kw_get_dict_value(gobj, msg->kw_record, "payload", 0, 0);
        if(jn_payload) {
            gbuffer_t *gbuf = gbuffer_deserialize(gobj, jn_payload);
            if(gbuf) {
                json_object_del(msg->kw_record, "payload");
                json_object_set_new(
                    msg->kw_record,
                    "gbuffer",
                    json_integer((json_int_t)(uintptr_t)gbuf)
                );
            }
        }
    }

    return msg->kw_record;
}

/***************************************************************************
    Put a hard flag in a message.
    You must flag a message after append it if you want recover it in the next open.
 ***************************************************************************/
PRIVATE int tr2q_set_hard_flag(q2_msg_t *msg, uint16_t hard_mark, BOOL set)
{
    if(!take_queue_topic(msg->trq)) {
        return -1;  // Error already logged
    }
    return tranger2_set_user_flag(
        msg->trq->tranger,
        msg->trq->topic_name,
        "",
        msg->md_record.__t__,
        msg->md_record.rowid,
        hard_mark,
        set
    );
}

/***************************************************************************
    Save hard_mark (user_flag of timeranger2 metadata)
    Return the new value
 ***************************************************************************/
PUBLIC int tr2q_save_hard_mark(q2_msg_t *msg, uint16_t value)
{
    msg->md_record.user_flag = value | TR2Q_MSG_PENDING;

    if(!take_queue_topic(msg->trq)) {
        return -1;  // Error already logged
    }
    return tranger2_write_user_flag(
        msg->trq->tranger,
        msg->trq->topic_name,
        "",
        msg->md_record.__t__,
        msg->md_record.rowid,
        msg->md_record.user_flag   // __flag__
    );
}

/***************************************************************************
 *  Do backup
 ***************************************************************************/
PUBLIC int tr2q_check_backup(tr2_queue_t *trq)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(trq->tranger, "gobj"));

    /*
     *  Not idle while messages are QUEUED, even with nothing in flight
     *  (the caller asks only then): a backup re-creates the topic empty,
     *  and the queued messages, which keep only the rowid of their record,
     *  would read nothing there (lost). Not an error: the backup waits.
     */
    if(tr2q_queued_size(trq) > 0) {
        return 0;
    }
    json_t *topic_ = take_queue_topic(trq);
    if(!topic_) {
        return -1;  // Error already logged
    }
    uint64_t backup_queue_size = kw_get_int(gobj, topic_, "backup_queue_size", 0, 0);

    if(backup_queue_size) {
        uint64_t sz = tranger2_topic_size(trq->tranger, trq->topic_name);
        if(sz >= backup_queue_size && trq->load_failed) {
            /*
             *  Nothing in flight because the load failed, not because the
             *  messages were delivered: the backup took them for good (see
             *  trq_check_backup). Said once: the caller asks every period.
             */
            if(!trq->backup_refused_said) {
                trq->backup_refused_said = TRUE;
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", "Queue backup refused: its last load did not read every pending message",
                    "topic_name",   "%s", trq->topic_name,
                    "topic_size",   "%ld", (long)sz,
                    "backup_queue_size", "%ld", (long)backup_queue_size,
                    NULL
                );
            }
            return -1;
        }
        if(sz >= backup_queue_size) {
            tr2q_set_first_rowid(trq, sz);
            json_t *topic = tranger2_backup_topic(
                trq->tranger,
                trq->topic_name,
                0,
                0,
                TRUE,
                0
            );
            if(!topic) {
                /*
                 *  The topic is still the queue's, not backed up: the
                 *  backup opens it again (tranger2_backup_topic). Up to
                 *  7.25.4 the queue was left with no topic and this
                 *  answered 0: every read and every ack failed after it.
                 */
                trq->topic = tranger2_topic(trq->tranger, trq->topic_name);
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_TRANGER,
                    "msg",          "%s", trq->topic?
                        "Queue backup failed: the queue goes on in its topic, not backed up":
                        "Queue backup failed, and the queue has no topic",
                    "topic_name",   "%s", trq->topic_name,
                    NULL
                );
                return -1;
            }
            trq->topic = topic;
            tr2q_set_first_rowid(trq, 0);
        }
    }

    return 0;
}

/***************************************************************************
    List messages
 ***************************************************************************/
PUBLIC int tr2q_list_msgs(tr2_queue_t *trq)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(trq->tranger, "gobj"));
    register q2_msg_t *msg;

    Q2MSG_FOREACH_FORWARD_INFLIGHT(trq, msg) {
        BOOL retain = kw_get_bool(gobj, msg->kw_record, "retain", 0, KW_REQUIRED);
        int qos = (int)kw_get_int(gobj, msg->kw_record, "qos", 0, KW_REQUIRED);
        const char *topic = kw_get_str(gobj, msg->kw_record, "topic", "", KW_REQUIRED);
        const char *client_id = kw_get_str(gobj, msg->kw_record, "client_id", "", KW_REQUIRED);
        gbuffer_t *gbuf = (gbuffer_t *)(uintptr_t)kw_get_int(
            gobj, msg->kw_record, "gbuffer", 0, KW_REQUIRED
        );
        int msg_len = gbuf?(int)gbuffer_leftbytes(gbuf):0;
        trace_machine2("💾 TR2Q INFLIGHT, session '%s', topic '%s', qos %d, retain %d %s, msg_len %d",
            client_id,
            topic,
            qos,
            retain,
            retain?"🔀🔀":"",
            msg_len
        ); // ♥🔵🔴💙🔷🔶🔀💾
    }
    Q2MSG_FOREACH_FORWARD_QUEUED(trq, msg) {
        trace_machine2("💾 TR2Q QUEUED, session '%s', topic '%s', qos %d, retain %d %s",
            "",
            trq->topic_name,
            -1,
            -1,
            ""
        ); // ♥🔵🔴💙🔷🔶🔀💾
    }

    return 0;
}
