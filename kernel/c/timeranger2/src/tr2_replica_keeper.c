/****************************************************************************
 *          tr2_replica_keeper.c
 *
 *          The side of the keeper of a live replica. See tr2_replica.h, and
 *          DESIGN-live-replica.md §7.
 *
 *              <node_directory>/<name>/
 *                  store.json          the directory of the store in its node
 *                  replica.json        which tree is the replica, and where it is
 *                  tree-<n>/store/     the replica
 *                  log/<n>.log         the rounds that are not in the tree yet
 *                  .part-<epoch>/      a base that arrives
 *                  <epoch>/            a base that is whole, and waits for its first round
 *                  .old-*              what is being removed
 *
 *          Two things go on at the same time. One takes what arrives, and
 *          writes it in the open log (recv_state_t). The other one takes a
 *          closed log to the tree (tree_state_t).
 *
 *          A round in the disk is its header, REPLICA_HEADER bytes, and its
 *          stream as it came: the bytes, and then the list. The header has
 *          the sha256 of the stream, so one fsync() for both is enough: a round
 *          that a power cut left in pieces is not one.
 *
 *          The tree changes only with a closed log, and a log is closed only
 *          where the replica is one instant of the store (`until`). After a crash
 *          the whole log goes to the tree again. To write the same bytes two times
 *          changes nothing. A rename is not so: replica.json says before and after
 *          each one where to go on (`resume`).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/statvfs.h>
#include <limits.h>
#include <sys/stat.h>

#include <gobj.h>
#include <helpers.h>
#include <kwid.h>

#include "tr2_copy.h"
#include "tr2_note.h"
#include "tr2_sync.h"
#include "tr2_ship_base.h"
#include "tr2_replica.h"
#include "tr2_compare.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define REPLICA_FILE        "replica.json"
#define REPLICA_NEW_FILE    "replica.new"
#define REPLICA_LOGS        "log"
#define REPLICA_LOG_EXT     ".log"
#define PART_PREFIX         ".part-"
#define REPLICA_HEADER      1024
#define COMPARE_REST_MS     20              // the disk is of the rounds
#define COMPARE_AGAIN_MS    (60*1000)
#define COMPARE_ANSWER_MS   (30*60*1000)    // of the biggest file, that its node reads with rests
#define LIST_LINE_SIZE      JOURNAL_LINE_SIZE

/***************************************************************
 *              Structures
 ***************************************************************/
/*
 *  A round of an epoch, and its time in milliseconds. Epoch 0: none
 */
typedef struct {
    json_int_t epoch;
    json_int_t round;
    json_int_t t;
} place_t;

typedef struct {
    place_t from;
    place_t to;
    place_t until;          // the replica is not one instant until this place
    json_int_t size;        // of the stream
    json_int_t list;        // where its list begins
    BOOL base;              // the first one after a base
    char sha256[SHA256_HEX_LEN + 1];
    BOOL says_needs;        // the next two. The nodes up to SDK 7.44.5 do not
    BOOL encrypted;         // the store with this round
    char min_read_version[32];  // of the SDK that reads it, "": any
} round_t;

typedef struct {
    int number;             // 0: none
    int fd;
    json_int_t size;        // of its whole rounds
    json_int_t good_size;   // until the last one where the replica is one instant
    place_t good;
} round_log_t;

/*
 *  The list of a round, in its log
 */
typedef struct {
    FILE *file;
    json_int_t left;
    int part;               // 0 the names, 1 the directories, 2 the files
} list_t;

/*
 *  What goes to the disk, with no wait
 */
typedef struct {
    struct tr2_replica_keeper_s *keeper;
    tr2_sync_t *sync;
    BOOL over;
    int result;
} disk_run_t;

typedef enum {
    RECV_OFF = 0,           // no link
    RECV_BEGIN,             // its node has to know where the replica is
    RECV_READY,
    RECV_FREEZE,            // what the log has goes to the tree, and the base after it
    RECV_BASE,
    RECV_BASE_WHOLE,        // its first round is waited for
    RECV_ROUND,
    RECV_CHECK,
    RECV_SYNC
} recv_state_t;

typedef enum {
    TREE_RECOVER = 0,
    TREE_IDLE,
    TREE_NAME_BASE,
    TREE_APPLY,
    TREE_RENAME,
    TREE_APPLIED,
    TREE_BROKEN,            // replica.json says it now
    TREE_SAVE_WAIT,         // replica.new, and all that was touched before it
    TREE_SAVED_WAIT,        // the directory that has replica.json
    TREE_FAILED
} tree_state_t;

struct tr2_replica_keeper_s {
    hgobj gobj;
    tr2_replica_keeper_cfg_t cfg;
    char node_directory[PATH_MAX];
    char base[PATH_MAX];
    char name[NAME_MAX + 1];
    char *line;             // gbmem, LIST_LINE_SIZE
    char *bf;               // gbmem, COPY_IO_SIZE

    /*
     *  replica.json
     */
    json_t *jn_origin;      // {"database", "directory", "encrypted", "min_read_version", "sdk"}
    char tree[NAME_MAX + 1];    // "": none
    int tree_number;        // the last one that was used
    char base_id[NAME_MAX + 1]; // the epoch that the tree has as its name, until it is renamed
    place_t at;             // of the tree, before its first log
    int first_log;
    json_int_t resume;      // where to go on in the first log. 0: from its beginning
    json_int_t resume_name; // and in the names of that round
    char broken[256];       // the cause. "": it is not

    /*
     *  The logs
     */
    round_log_t open;
    round_log_t closed;     // it goes to the tree
    int next_log;
    BOOL open_is_base;      // the open one begins with the first round of a base, that is not the replica yet
    BOOL naming_base;       // replica.json does not have it yet: a crash loses it
    place_t end;            // of the rounds that are in the disk
    place_t good;           // the last one where the replica is one instant
    place_t until;
    BOOL now;               // the open log goes to the tree as soon as it can
    BOOL finishing;         // it takes no more rounds
    uint64_t t_checkpoint;

    /*
     *  What arrives
     */
    recv_state_t recv;
    recv_state_t after_sync;    // of RECV_SYNC: the link can end meanwhile, and another one begin
    json_int_t try_number;
    json_t *jn_base;        // the frame of the base
    tr2_arriving_t *arriving;
    place_t base_at;        // the epoch of the base, and the round of its list
    round_t round;
    json_int_t received;
    json_int_t acked;
    json_int_t files;       // of the list
    json_int_t largest;     // of the sizes that the list says
    sha256_ctx_t hash;
    list_t check;
    disk_run_t log_run;
    json_t *frames;         // to send
    BOOL even;

    /*
     *  The tree
     */
    tree_state_t state;
    tree_state_t after_save;
    disk_run_t tree_run;
    BOOL lenient;           // the first log after an open: all of it or a part can be in the tree already
    json_t *doubts;         // {path: true}: files that were not as the log says, and it must say why later
    json_int_t offset;      // of the round in hand
    round_t apply;
    BOOL in_round;
    list_t list;
    json_int_t name_idx;
    json_t *jn_rename;      // in hand
    json_t *jn_file;        // the line of the file in hand
    int out;
    size_t range;           // the one in hand. The last one is what grew
    json_int_t in_range;    // written of it
    json_int_t in_offset;   // of its next bytes, in the stream
    BOOL garbage;           // something to remove
    BOOL base_left;         // a base that did not end can be here: the next one goes on with its files
    tree_walk_t walk;

    /*
     *  What the tree of before had more than the one of now
     */
    char tree_before[NAME_MAX + 1];     // it stays until it is counted. replica.json has it, for a stop meanwhile
    BOOL replaced_on;
    tree_walk_t walk_replaced;
    json_int_t more_files;
    json_int_t more_records;
    json_int_t more_bytes;
    json_int_t undone_files;            // of the last time that it had more
    json_int_t undone_records;
    json_int_t undone_bytes;
    json_int_t undone_t;

    /*
     *  The check of its bytes
     */
    tr2_comparing_t *comparing;
    BOOL repair;
    uint64_t t_compare;
    uint64_t t_answer;      // msectimer: its node has to let it go on before. 0: it goes on
    json_t *jn_checked;     // the result of the last one, until it is asked for

    /*
     *  The recover
     */
    BOOL scan_on;           // the open log is being read
    json_int_t scan_offset;
    json_int_t scan_left;   // of the stream in hand
    json_int_t scan_size;

    BOOL own_fault;
    BOOL no_space;
    char why[TR2_SHIP_WHY_SIZE];
};




                    /***************************
                     *      Tools
                     ***************************/




PRIVATE int compare(const place_t *a, const place_t *b)
{
    if(a->epoch != b->epoch) {
        return a->epoch < b->epoch? -1: 1;
    }
    return a->round < b->round? -1: a->round > b->round? 1: 0;
}

PRIVATE void queue_frame(tr2_replica_keeper_t *keeper, json_t *jn_frame)
{
    json_array_append_new(keeper->frames, jn_frame);
}

PRIVATE void queue_ack(tr2_replica_keeper_t *keeper)
{
    queue_frame(keeper, json_pack("{s:s, s:I, s:I, s:I}",
        "cmd", "replica-ack",
        "epoch", keeper->end.epoch,
        "round", keeper->end.round,
        "try", keeper->try_number
    ));
}

PRIVATE void close_list(list_t *list)
{
    if(list->file) {
        fclose(list->file);
        list->file = NULL;
    }
}

PRIVATE void close_arriving(tr2_replica_keeper_t *keeper)
{
    tr2_close_arriving(keeper->arriving);
    keeper->arriving = NULL;
    JSON_DECREF(keeper->jn_base)
}

/***************************************************************************
 *  The bytes of a round that did not arrive whole go away
 ***************************************************************************/
PRIVATE void forget_link(tr2_replica_keeper_t *keeper)
{
    close_arriving(keeper);
    close_list(&keeper->check);
    if(keeper->open.number && keeper->recv >= RECV_ROUND && keeper->recv != RECV_SYNC) {
        if(ftruncate(keeper->open.fd, (off_t)keeper->open.size) < 0) {
            gobj_log_error(keeper->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot cut the log of a replica: the next round is written over it",
                "replica",      "%s", keeper->base,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }
    if(keeper->comparing) {
        tr2_comparing_no_link(keeper->comparing);
        keeper->t_answer = 0;
    }
    keeper->even = FALSE;
    keeper->after_sync = RECV_OFF;
    if(keeper->recv != RECV_SYNC) {     // what is in the log goes on to the disk
        keeper->recv = RECV_OFF;
    }
}

PRIVATE tr2_ship_t keeper_failed(tr2_replica_keeper_t *keeper, const char *msg, const char *path, int err)
{
    tr2_say_why(keeper->why, "%s: '%s'%s%s", msg, path, err? ": ": "", err? strerror(err): "");
    keeper->own_fault = TRUE;
    keeper->no_space = tr2_is_no_space(err);
    if(keeper->recv != RECV_OFF) {
        queue_frame(keeper, json_pack("{s:s, s:s, s:I}",
            "cmd", "replica-refused", "msg", keeper->why, "try", keeper->try_number));
    }
    keeper->recv = RECV_OFF;
    keeper->state = TREE_FAILED;
    return TR2_SHIP_FAILED;
}

/***************************************************************************
 *  The words of the node are not good. The replica stays as it is
 ***************************************************************************/
PRIVATE int refuse(tr2_replica_keeper_t *keeper, const char *msg, const char *path)
{
    tr2_say_why(keeper->why, "%s%s%s%s", msg, path[0]? ": '": "", path, path[0]? "'": "");
    queue_frame(keeper, json_pack("{s:s, s:s, s:I}",
        "cmd", "replica-refused", "msg", keeper->why, "try", keeper->try_number));
    forget_link(keeper);
    return -1;
}

/***************************************************************************
 *  Is there room for them? 1, 0 or -1: it failed
 ***************************************************************************/
PRIVATE int need_room(tr2_replica_keeper_t *keeper, json_int_t bytes, json_int_t files)
{
    int room = tr2_look_at_room(keeper->base, bytes, files, (double)keeper->cfg.min_free_percent/2);
    if(room < 0) {
        keeper_failed(keeper, "the room of the disk cannot be read", keeper->base, errno);
    } else if(room == 0) {
        keeper_failed(keeper, "there is no room in the disk for what arrives", keeper->base, ENOSPC);
    }
    return room;
}




                    /***************************
                     *      To the disk
                     ***************************/




PRIVATE void run_ended(json_t *tranger, uint64_t gen, int result, void *user_data)
{
    disk_run_t *run = user_data;
    run->over = TRUE;
    run->result = result;
    if(run->keeper->cfg.wake) {
        run->keeper->cfg.wake(run->keeper->cfg.user_data);
    }
}

PRIVATE void touch(tr2_replica_keeper_t *keeper, disk_run_t *run, const char *path)
{
    if(!run->sync && keeper->cfg.yev_loop) {
        run->keeper = keeper;
        run->sync = tr2_sync_new(keeper->gobj, NULL, keeper->cfg.yev_loop);
    }
    if(run->sync) {
        tr2_sync_touch(run->sync, path);
    }
}

PRIVATE void touch_parent(tr2_replica_keeper_t *keeper, disk_run_t *run, const char *path)
{
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if(slash) {
        *slash = 0;
        touch(keeper, run, dir);
    }
}

PRIVATE void start_run(tr2_replica_keeper_t *keeper, disk_run_t *run)
{
    run->over = FALSE;
    int ret = -1;
    if(keeper->cfg.yev_loop) {
        ret = run->sync? tr2_sync_start(run->sync, 0, run_ended, run): -1;
    } else {
        int fd = open(keeper->base, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        ret = (fd < 0 || syncfs(fd) < 0)? -1: 0;
        if(fd >= 0) {
            close(fd);
        }
    }
    if(ret <= 0) {
        run->over = TRUE;       // Error already logged
        run->result = ret;
    }
}




                    /***************************
                     *      The logs
                     ***************************/




PRIVATE int log_path(const tr2_replica_keeper_t *keeper, int number, char *path, size_t size)
{
    char rel[NAME_MAX];
    snprintf(rel, sizeof(rel), REPLICA_LOGS "/%08d" REPLICA_LOG_EXT, number);
    return tr2_join_path(path, size, keeper->base, rel);
}

PRIVATE void remove_log(tr2_replica_keeper_t *keeper, round_log_t *log)
{
    char path[PATH_MAX];
    if(!log->number) {
        return;
    }
    close(log->fd);
    if(log_path(keeper, log->number, path, sizeof(path)) < 0 || (unlink(path) < 0 && errno != ENOENT)) {
        gobj_log_error(keeper->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot remove the log of a replica: it is removed at the next start",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    memset(log, 0, sizeof(*log));
    log->fd = -1;
}

PRIVATE int make_log(tr2_replica_keeper_t *keeper)
{
    char path[PATH_MAX];
    touch(keeper, &keeper->log_run, keeper->base);      // the first one makes its directory
    if(tr2_join_path(path, sizeof(path), keeper->base, REPLICA_LOGS) < 0 ||
            (mkdir(path, KEPT_MODE_DIR) < 0 && errno != EEXIST) ||
            log_path(keeper, keeper->next_log, path, sizeof(path)) < 0) {
        keeper_failed(keeper, "the directory of the logs cannot be made", path, errno);
        return -1;
    }
    unlink(path);       // of a time that did not end
    int fd = open(path, O_CREAT|O_EXCL|O_RDWR|O_NOFOLLOW|O_CLOEXEC, KEPT_MODE_FILE);
    if(fd < 0) {
        keeper_failed(keeper, "a log cannot be made", path, errno);
        return -1;
    }
    memset(&keeper->open, 0, sizeof(keeper->open));
    keeper->open.number = keeper->next_log++;
    keeper->open.fd = fd;
    touch_parent(keeper, &keeper->log_run, path);
    return 0;
}

/***************************************************************************
 *  The rounds of the open log that are not in the tree are not of the replica any
 *  more
 ***************************************************************************/
PRIVATE void drop_open_log(tr2_replica_keeper_t *keeper)
{
    if(keeper->open.number) {
        keeper->next_log = keeper->open.number;     // replica.json can have it as the first one
        remove_log(keeper, &keeper->open);
    }
    keeper->open_is_base = FALSE;
    keeper->now = FALSE;
    keeper->t_checkpoint = 0;
    memset(&keeper->until, 0, sizeof(keeper->until));
    keeper->end = keeper->good = keeper->closed.number? keeper->closed.good: keeper->at;
}

PRIVATE json_t *place_json(const place_t *place)
{
    return json_pack("[I, I, I]", place->epoch, place->round, place->t);
}

/***************************************************************************
 *  [epoch, round], or with its time. FALSE: it is not one
 ***************************************************************************/
PRIVATE BOOL take_place(json_t *jn_place, place_t *place)
{
    json_t *jn_epoch = json_array_get(jn_place, 0);
    json_t *jn_round = json_array_get(jn_place, 1);
    place->epoch = json_integer_value(jn_epoch);
    place->round = json_integer_value(jn_round);
    place->t = json_integer_value(json_array_get(jn_place, 2));
    return (json_is_integer(jn_epoch) && json_is_integer(jn_round) && place->epoch >= 0 && place->round >= 0)?
        TRUE: FALSE;
}

/***************************************************************************
 *  What a store needs to be read, from the frame of a round or from its header
 ***************************************************************************/
PRIVATE void take_needs(json_t *jn_round, round_t *round)
{
    json_t *jn_encrypted = json_object_get(jn_round, "encrypted");
    const char *min_read_version = json_string_value(json_object_get(jn_round, "min_read_version"));
    if(json_is_boolean(jn_encrypted) && min_read_version && strlen(min_read_version) < sizeof(round->min_read_version)) {
        round->says_needs = TRUE;
        round->encrypted = json_is_true(jn_encrypted)? TRUE: FALSE;
        snprintf(round->min_read_version, sizeof(round->min_read_version), "%s", min_read_version);
    }
}

/***************************************************************************
 *  The header of the round of a log at `offset`. FALSE: there is none
 ***************************************************************************/
PRIVATE BOOL read_header(int fd, json_int_t offset, json_int_t log_size, round_t *round)
{
    char bf[REPLICA_HEADER + 1];
    memset(round, 0, sizeof(*round));
    if(offset + REPLICA_HEADER > log_size || pread(fd, bf, REPLICA_HEADER, (off_t)offset) != REPLICA_HEADER) {
        return FALSE;
    }
    bf[REPLICA_HEADER] = 0;
    json_t *jn_header = json_loads(bf, 0, NULL);
    const char *sha256 = json_string_value(json_object_get(jn_header, "sha256"));
    round->size = json_integer_value(json_object_get(jn_header, "size"));
    round->list = json_integer_value(json_object_get(jn_header, "list"));
    round->base = json_is_true(json_object_get(jn_header, "base"))? TRUE: FALSE;
    BOOL good = (tr2_is_sha256(sha256) &&
        take_place(json_object_get(jn_header, "from"), &round->from) &&
        take_place(json_object_get(jn_header, "to"), &round->to) &&
        take_place(json_object_get(jn_header, "until"), &round->until) &&
        round->list >= 0 && round->list <= round->size &&
        round->size <= log_size - offset - REPLICA_HEADER)? TRUE: FALSE;
    if(good) {
        snprintf(round->sha256, sizeof(round->sha256), "%s", sha256);
        take_needs(jn_header, round);
    }
    JSON_DECREF(jn_header)
    return good;
}

PRIVATE int write_header(tr2_replica_keeper_t *keeper)
{
    const round_t *round = &keeper->round;
    char bf[REPLICA_HEADER];
    json_t *jn_header = json_pack("{s:o, s:o, s:o, s:I, s:I, s:b, s:s}",
        "from", place_json(&round->from),
        "to", place_json(&round->to),
        "until", place_json(&round->until),
        "size", round->size,
        "list", round->list,
        "base", round->base,
        "sha256", round->sha256
    );
    if(round->says_needs) {
        json_object_set_new(jn_header, "encrypted", json_boolean(round->encrypted));
        json_object_set_new(jn_header, "min_read_version", json_string(round->min_read_version));
    }
    memset(bf, ' ', sizeof(bf));
    size_t len = json_dumpb(jn_header, bf, sizeof(bf) - 1, JSON_COMPACT);
    JSON_DECREF(jn_header)
    if(len == 0 || len >= sizeof(bf)) {
        errno = EMSGSIZE;
        return -1;
    }
    bf[sizeof(bf) - 1] = '\n';
    return tr2_write_all(keeper->open.fd, bf, sizeof(bf), (off_t)keeper->open.size);
}

/***************************************************************************
 *  A round is in the log
 ***************************************************************************/
PRIVATE void add_round(tr2_replica_keeper_t *keeper, round_log_t *log, const round_t *round)
{
    log->size += REPLICA_HEADER + round->size;
    keeper->end = round->to;
    if(round->says_needs) {
        json_object_set_new(keeper->jn_origin, "encrypted", json_boolean(round->encrypted));
        json_object_set_new(keeper->jn_origin, "min_read_version", json_string(round->min_read_version));
    }
    if(compare(&round->until, &keeper->until) > 0) {
        keeper->until = round->until;
    }
    if(compare(&keeper->end, &keeper->until) >= 0) {
        log->good_size = log->size;
        log->good = keeper->end;
        if(!keeper->open_is_base) {
            keeper->good = keeper->end;
        }
    }
    if(!keeper->t_checkpoint) {
        keeper->t_checkpoint = start_msectimer((uint64_t)MAX(keeper->cfg.checkpoint_ms, 1));
    }
}

PRIVATE int open_list(tr2_replica_keeper_t *keeper, list_t *list, int number, json_int_t offset, const round_t *round)
{
    char path[PATH_MAX];
    close_list(list);
    list->left = round->size - round->list;
    list->part = 0;
    list->file = log_path(keeper, number, path, sizeof(path)) < 0? NULL: fopen(path, "re");
    if(!list->file || fseeko(list->file, (off_t)(offset + REPLICA_HEADER + round->list), SEEK_SET) < 0) {
        keeper_failed(keeper, "a log cannot be read", path, errno);
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  1, 0: it ended, -1: it is not a line
 ***************************************************************************/
PRIVATE int read_list(tr2_replica_keeper_t *keeper, list_t *list, json_t **pjn_line)
{
    *pjn_line = NULL;
    if(list->left == 0) {
        return 0;
    }
    if(!fgets(keeper->line, LIST_LINE_SIZE, list->file)) {
        return -1;
    }
    size_t len = strlen(keeper->line);
    if(len == 0 || keeper->line[len - 1] != '\n' || (json_int_t)len > list->left) {
        return -1;
    }
    list->left -= (json_int_t)len;
    *pjn_line = json_loads(keeper->line, 0, NULL);
    if(!json_is_array(*pjn_line)) {
        JSON_DECREF(*pjn_line)
        return -1;
    }
    return 1;
}

/***************************************************************************
 *  A line of the list of a peer: ["removed", path], ["renamed", path, to],
 *  ["directory", path] or ["file", path, from, to, mtime, new, data, [[offset, size]...]]
 ***************************************************************************/
PRIVATE BOOL is_good_line(json_t *jn_line, list_t *list, json_int_t data_size)
{
    const char *kind = json_string_value(json_array_get(jn_line, 0));
    const char *path = json_string_value(json_array_get(jn_line, 1));
    if(!kind || !tr2_is_good_path(path)) {
        return FALSE;
    }
    if(strcmp(kind, "removed") == 0) {
        return list->part == 0? TRUE: FALSE;
    }
    if(strcmp(kind, "renamed") == 0) {
        const char *to = json_string_value(json_array_get(jn_line, 2));
        return (list->part == 0 && tr2_is_good_path(to))? TRUE: FALSE;
    }
    if(strcmp(kind, "directory") == 0) {
        BOOL in_order = list->part <= 1? TRUE: FALSE;
        list->part = 1;
        return in_order;
    }
    if(strcmp(kind, "file") != 0) {
        return FALSE;
    }
    list->part = 2;
    for(size_t i = 2; i < 7; i++) {
        if(!json_is_integer(json_array_get(jn_line, i))) {
            return FALSE;
        }
    }
    json_int_t from = json_integer_value(json_array_get(jn_line, 2));
    json_int_t to = json_integer_value(json_array_get(jn_line, 3));
    json_int_t data = json_integer_value(json_array_get(jn_line, 6));
    json_t *jn_ranges = json_array_get(jn_line, 7);
    if(from < 0 || to < from || data < 0 || data > data_size || to - from > data_size - data ||
            !json_is_array(jn_ranges) || json_array_size(jn_ranges) > TR2_MAX_RANGES) {
        return FALSE;
    }
    data += to - from;
    size_t idx; json_t *jn_range;
    json_array_foreach(jn_ranges, idx, jn_range) {
        json_int_t offset = json_integer_value(json_array_get(jn_range, 0));
        json_int_t size = json_integer_value(json_array_get(jn_range, 1));
        if(offset < 0 || size <= 0 || offset > from || size > from - offset || size > data_size - data) {
            return FALSE;
        }
        data += size;
    }
    return TRUE;
}




                    /***************************
                     *      The tree
                     ***************************/




PRIVATE int tree_path(const tr2_replica_keeper_t *keeper, const char *rel, char *path, size_t size)
{
    char tree[PATH_MAX];
    char tree_rel[NAME_MAX + 16];
    snprintf(tree_rel, sizeof(tree_rel), "%s/" COPY_TREE, keeper->tree);
    return tr2_join_path(tree, sizeof(tree), keeper->base, tree_rel) < 0? -1:
        tr2_join_path(path, size, tree, rel);
}

/***************************************************************************
 *  Write replica.json, with all that was touched before it in the disk first
 ***************************************************************************/
PRIVATE tr2_ship_t save_replica(tr2_replica_keeper_t *keeper, tree_state_t after)
{
    char path[PATH_MAX];
    json_t *jn_replica = json_pack("{s:O, s:s, s:i, s:s, s:o, s:i, s:[I, I], s:s, s:s}",
        "origin", keeper->jn_origin,
        "tree", keeper->tree,
        "tree_number", keeper->tree_number,
        "base_id", keeper->base_id,
        "at", place_json(&keeper->at),
        "log", keeper->first_log,
        "resume", keeper->resume, keeper->resume_name,
        "broken", keeper->broken,
        "tree_before", keeper->tree_before
    );
    if(!jn_replica) {
        return keeper_failed(keeper, "no memory to say where the replica is, or a text that no json takes", keeper->broken, 0);
    }
    if(tr2_join_path(path, sizeof(path), keeper->base, REPLICA_NEW_FILE) < 0 ||
            (unlink(path) < 0 && errno != ENOENT) ||
            tr2_write_json_file(path, jn_replica, KEPT_MODE_FILE, FALSE) < 0) {
        int err = errno;
        JSON_DECREF(jn_replica)
        return keeper_failed(keeper, "it cannot be written where the replica is", path, err);
    }
    JSON_DECREF(jn_replica)
    touch(keeper, &keeper->tree_run, path);
    touch(keeper, &keeper->tree_run, keeper->base);
    start_run(keeper, &keeper->tree_run);
    keeper->after_save = after;
    keeper->state = TREE_SAVE_WAIT;
    return TR2_SHIP_BUSY;
}

PRIVATE tr2_ship_t name_saved(tr2_replica_keeper_t *keeper)
{
    char from[PATH_MAX];
    char to[PATH_MAX];
    if(!keeper->tree_run.over) {
        return TR2_SHIP_IDLE;
    }
    if(keeper->tree_run.result < 0) {
        return keeper_failed(keeper, "the replica cannot be written to the disk", keeper->base, EIO);
    }
    if(keeper->state == TREE_SAVED_WAIT) {
        keeper->state = keeper->after_save;
        return TR2_SHIP_BUSY;
    }
    if(tr2_join_path(from, sizeof(from), keeper->base, REPLICA_NEW_FILE) < 0 ||
            tr2_join_path(to, sizeof(to), keeper->base, REPLICA_FILE) < 0 || rename(from, to) < 0) {
        return keeper_failed(keeper, "it cannot be written where the replica is", from, errno);
    }
    touch(keeper, &keeper->tree_run, keeper->base);
    start_run(keeper, &keeper->tree_run);
    keeper->state = TREE_SAVED_WAIT;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  Without a result: it begins again when it is asked for
 ***************************************************************************/
PRIVATE void end_check(tr2_replica_keeper_t *keeper)
{
    tr2_close_comparing(keeper->comparing);
    keeper->comparing = NULL;
    keeper->t_compare = 0;
    keeper->t_answer = 0;
}

PRIVATE void check_is_over(tr2_replica_keeper_t *keeper, const char *cause)
{
    JSON_DECREF(keeper->jn_checked)
    keeper->jn_checked = tr2_comparing_report(keeper->comparing);
    json_object_set_new(keeper->jn_checked, "repair", json_boolean(keeper->repair));
    if(cause[0]) {
        json_object_set_new(keeper->jn_checked, "cause", json_string(cause));
    }
    end_check(keeper);
}

/***************************************************************************
 *  The tree is not what the rounds say. It stays, to take from it the files that
 *  are good for the next base. The logs stay until replica.json says it, for a crash
 *  before that to see the same
 ***************************************************************************/
PRIVATE tr2_ship_t begin_with_another_base(tr2_replica_keeper_t *keeper, const char *cause, const char *path)
{
    tr2_say(keeper->broken, sizeof(keeper->broken), "%s: '%s'", cause, path);
    end_check(keeper);
    if(keeper->recv != RECV_OFF) {
        refuse(keeper, "the replica needs another base", keeper->broken);
    }
    if(keeper->recv == RECV_SYNC && keeper->log_run.sync) {
        tr2_sync_all_done(keeper->log_run.sync);
    }
    keeper->recv = RECV_OFF;
    close_list(&keeper->list);
    JSON_DECREF(keeper->jn_file)
    JSON_DECREF(keeper->jn_rename)
    json_object_clear(keeper->doubts);
    if(keeper->out >= 0) {
        close(keeper->out);
        keeper->out = -1;
    }
    keeper->in_round = FALSE;
    memset(&keeper->at, 0, sizeof(keeper->at));
    keeper->end = keeper->good = keeper->until = keeper->at;
    keeper->open_is_base = FALSE;
    keeper->now = FALSE;
    keeper->t_checkpoint = 0;
    keeper->resume = 0;
    keeper->resume_name = 0;
    keeper->first_log = keeper->next_log;
    return save_replica(keeper, TREE_BROKEN);
}

PRIVATE tr2_ship_t replica_is_broken(tr2_replica_keeper_t *keeper, const char *cause, const char *path)
{
    gobj_log_error(keeper->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "The replica of a store is not what the rounds of its journal say: it needs another base",
        "replica",      "%s", keeper->base,
        "cause",        "%s", cause,
        "path",         "%s", path,
        NULL
    );
    return begin_with_another_base(keeper, cause, path);
}

/***************************************************************************
 *  Take a directory out, to remove it later. Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int retire(tr2_replica_keeper_t *keeper, const char *path, char *name, size_t size)
{
    static unsigned number = 0;
    char old[PATH_MAX];
    for(int i = 0; i < 1000; i++) {
        snprintf(name, size, OLD_PREFIX "%llu-%u",
            (unsigned long long)time_in_milliseconds_monotonic(), number++);
        if(tr2_join_path(old, sizeof(old), keeper->base, name) < 0) {
            return -1;
        }
        if(rename(path, old) == 0) {
            keeper->garbage = TRUE;
            touch(keeper, &keeper->tree_run, keeper->base);
            return 0;
        }
        if(errno != ENOTEMPTY && errno != EEXIST) {
            return -1;
        }
    }
    return -1;
}

/***************************************************************************
 *  Every tree that is not the replica, but the one that is not counted yet. With `bases`,
 *  the ones that did not come to be it too
 ***************************************************************************/
PRIVATE void retire_others(tr2_replica_keeper_t *keeper, BOOL bases)
{
    char path[PATH_MAX];
    char old_name[NAME_MAX];
    json_t *jn_names = json_array();
    DIR *dir = opendir(keeper->base);
    struct dirent *entry;
    while(dir && (entry = readdir(dir)) != NULL) {
        const char *name = entry->d_name;
        if((strncmp(name, TREE_PREFIX, strlen(TREE_PREFIX)) == 0 && strcmp(name, keeper->tree) != 0 &&
                strcmp(name, keeper->tree_before) != 0) ||
                (bases && (strncmp(name, PART_PREFIX, strlen(PART_PREFIX)) == 0 || tr2_is_copy_id(name)))) {
            json_array_append_new(jn_names, json_string(name));
        }
    }
    if(dir) {
        closedir(dir);
    }
    int idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *name = json_string_value(jn_name);
        if(tr2_join_path(path, sizeof(path), keeper->base, name) < 0 ||
                retire(keeper, path, old_name, sizeof(old_name)) < 0) {
            gobj_log_error(keeper->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot take out an old tree of a replica: it keeps its disk",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }
    JSON_DECREF(jn_names)
}

/***************************************************************************
 *  The records that the tree of before has and the one of now has not. A power cut takes
 *  from a store what was not in its disk yet, and the replica had it. It runs before the
 *  tree of before is removed
 ***************************************************************************/
PRIVATE void end_count_undone(tr2_replica_keeper_t *keeper)
{
    tr2_walk_close(&keeper->walk_replaced);
    keeper->tree_before[0] = 0;
    keeper->replaced_on = FALSE;
    retire_others(keeper, FALSE);
    if(keeper->more_files == 0) {
        return;
    }
    keeper->undone_files = keeper->more_files;
    keeper->undone_records = keeper->more_records;
    keeper->undone_bytes = keeper->more_bytes;
    keeper->undone_t = (json_int_t)time_in_milliseconds();
    gobj_log_warning(keeper->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "The replica of a store had more than its store has now: it goes too",
        "replica",      "%s", keeper->base,
        "files",        "%lld", (long long)keeper->undone_files,
        "records",      "%lld", (long long)keeper->undone_records,
        "bytes",        "%lld", (long long)keeper->undone_bytes,
        NULL
    );
}

PRIVATE void cannot_count_undone(tr2_replica_keeper_t *keeper, const char *rel, int err)
{
    gobj_log_error(keeper->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "Cannot see if a replica had more than its store has now",
        "replica",      "%s", keeper->base,
        "path",         "%s", rel,
        "errno",        "%d", err,
        "serrno",       "%s", strerror(err),
        NULL
    );
    end_count_undone(keeper);       // what it saw until here
}

PRIVATE void count_undone_unit(tr2_replica_keeper_t *keeper)
{
    char path[PATH_MAX];
    struct stat st;
    tree_walk_t *walk = &keeper->walk_replaced;
    if(!keeper->replaced_on) {
        keeper->more_files = 0;
        keeper->more_records = 0;
        keeper->more_bytes = 0;
        keeper->replaced_on = TRUE;
        walk->rel[0] = 0;
        char rel[2*NAME_MAX];
        snprintf(rel, sizeof(rel), "%s/" COPY_TREE, keeper->tree_before);
        if(tr2_join_path(walk->root, sizeof(walk->root), keeper->base, rel) < 0 || tr2_walk_enter(walk) < 0) {
            if(errno == ENOENT) {
                end_count_undone(keeper);       // it was counted, and a stop came before replica.json said it
            } else {
                cannot_count_undone(keeper, rel, errno);
            }
        }
        return;
    }
    walk_result_t result = tr2_walk_next(walk);
    if(result == WALK_END) {
        end_count_undone(keeper);
        return;
    }
    if(result == WALK_ERROR) {
        cannot_count_undone(keeper, walk->rel, errno);
        return;
    }
    if(result == WALK_LEFT) {
        return;
    }
    if(tr2_walk_stat(walk, &st) < 0 || (S_ISDIR(st.st_mode) && tr2_walk_enter(walk) < 0)) {
        cannot_count_undone(keeper, walk->rel, errno);
        return;
    }
    size_t len = strlen(walk->rel);
    if(!S_ISREG(st.st_mode) || len < 4 || strcmp(walk->rel + len - 4, ".md2") != 0 ||
            tree_path(keeper, walk->rel, path, sizeof(path)) < 0) {
        return;
    }
    json_int_t bytes;
    json_int_t records = tr2_count_undone(dirfd(walk->dirs[0]), walk->rel, path, &bytes);
    if(records < 0) {
        cannot_count_undone(keeper, walk->rel, errno);
    } else if(records > 0) {
        keeper->more_files++;
        keeper->more_records += records;
        keeper->more_bytes += bytes;
    }
}

/***************************************************************************
 *  The directories of a path of the tree, and with `itself` the path too
 ***************************************************************************/
PRIVATE int make_directories(tr2_replica_keeper_t *keeper, const char *path, BOOL itself)
{
    char dir[PATH_MAX];
    struct stat st;
    snprintf(dir, sizeof(dir), "%s", path);
    for(char *p = dir + strlen(keeper->base) + 1; *p; p++) {
        if(*p == '/') {
            *p = 0;
            if(mkdir(dir, KEPT_MODE_DIR) == 0) {
                touch(keeper, &keeper->tree_run, dir);
                touch_parent(keeper, &keeper->tree_run, dir);
            } else if(errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if(!itself) {
        return 0;
    }
    if(mkdir(dir, KEPT_MODE_DIR) == 0) {
        touch(keeper, &keeper->tree_run, dir);
        touch_parent(keeper, &keeper->tree_run, dir);
        return 0;
    }
    if(errno != EEXIST || lstat(dir, &st) < 0) {
        return -1;
    }
    errno = ENOTDIR;
    return S_ISDIR(st.st_mode)? 0: -1;
}

/***************************************************************************
 *  An operation of a round failed. A full disk or a damaged one is of this
 *  machine: the log goes to the tree again at the next open. The others say that the
 *  tree has something else
 ***************************************************************************/
PRIVATE tr2_ship_t apply_failed(tr2_replica_keeper_t *keeper, const char *msg, const char *rel, int err)
{
    switch(err) {
        case ENOENT:
        case ENOTDIR:
        case EISDIR:
        case EEXIST:
        case ENOTEMPTY:
        case ELOOP:
        case EINVAL:
        case EFBIG:
        case ENAMETOOLONG:
            return replica_is_broken(keeper, msg, rel);
        default:
            return keeper_failed(keeper, msg, rel, err);
    }
}

PRIVATE BOOL is_under(const char *path, const char *directory)
{
    size_t len = strlen(directory);
    return (strncmp(path, directory, len) == 0 && (path[len] == '/' || path[len] == 0))? TRUE: FALSE;
}

/***************************************************************************
 *  What was in doubt under a path is not there any more, or is under another one
 ***************************************************************************/
PRIVATE void settle_doubts(tr2_replica_keeper_t *keeper, const char *path, const char *to)
{
    if(json_object_size(keeper->doubts) == 0) {
        return;
    }
    json_t *jn_doubts = json_object();
    const char *rel; json_t *jn_value;
    json_object_foreach(keeper->doubts, rel, jn_value) {
        if(!is_under(rel, path)) {
            json_object_set(jn_doubts, rel, jn_value);
        } else if(to) {
            char new_rel[2*PATH_MAX];
            snprintf(new_rel, sizeof(new_rel), "%s%s", to, rel + strlen(path));
            json_object_set(jn_doubts, new_rel, jn_value);
        }
    }
    JSON_DECREF(keeper->doubts)
    keeper->doubts = jn_doubts;
}

PRIVATE tr2_ship_t apply_removed(tr2_replica_keeper_t *keeper, const char *rel)
{
    char path[PATH_MAX];
    char old_name[NAME_MAX];
    struct stat st;
    if(tree_path(keeper, rel, path, sizeof(path)) < 0) {
        return apply_failed(keeper, "a path is too long", rel, errno);
    }
    settle_doubts(keeper, rel, NULL);
    if(lstat(path, &st) < 0) {
        return errno == ENOENT || errno == ENOTDIR? TR2_SHIP_BUSY:
            apply_failed(keeper, "a file of the replica cannot be read", rel, errno);
    }
    if((S_ISDIR(st.st_mode)? retire(keeper, path, old_name, sizeof(old_name)): unlink(path)) < 0) {
        return apply_failed(keeper, "a file of the replica cannot be removed", rel, errno);
    }
    touch_parent(keeper, &keeper->tree_run, path);
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  replica.json says that this name is the next one, and all before it is in the
 *  disk. After a crash here it can be done already, and its first name is not there:
 *  nothing can have made it again. It is not there either when it was made and renamed in
 *  the same round
 ***************************************************************************/
PRIVATE tr2_ship_t apply_rename(tr2_replica_keeper_t *keeper)
{
    char from_path[PATH_MAX];
    char to_path[PATH_MAX];
    struct stat st;
    const char *from = json_string_value(json_array_get(keeper->jn_rename, 1));
    const char *to = json_string_value(json_array_get(keeper->jn_rename, 2));
    if(tree_path(keeper, from, from_path, sizeof(from_path)) < 0 || tree_path(keeper, to, to_path, sizeof(to_path)) < 0) {
        return apply_failed(keeper, "a path is too long", from, errno);
    }
    if(lstat(from_path, &st) == 0) {
        if(make_directories(keeper, to_path, FALSE) < 0 || rename(from_path, to_path) < 0) {
            return apply_failed(keeper, "a file of the replica cannot be renamed", from, errno);
        }
        touch_parent(keeper, &keeper->tree_run, from_path);
        touch_parent(keeper, &keeper->tree_run, to_path);
    } else if(errno != ENOENT && errno != ENOTDIR) {
        return apply_failed(keeper, "a file of the replica cannot be read", from, errno);
    }
    settle_doubts(keeper, from, to);
    JSON_DECREF(keeper->jn_rename)
    keeper->name_idx++;
    keeper->resume = keeper->offset;
    keeper->resume_name = keeper->name_idx;
    return save_replica(keeper, TREE_APPLY);
}

/***************************************************************************
 *  Open the file of a line, as the store had it before the round
 ***************************************************************************/
PRIVATE tr2_ship_t open_replica_file(tr2_replica_keeper_t *keeper, json_t *jn_line)     // owned
{
    char path[PATH_MAX];
    struct stat st;
    const char *rel = json_string_value(json_array_get(jn_line, 1));
    json_int_t from = json_integer_value(json_array_get(jn_line, 2));
    BOOL whole = json_integer_value(json_array_get(jn_line, 5))? TRUE: FALSE;
    const char *msg = "a file of the replica cannot be opened";
    keeper->jn_file = jn_line;
    keeper->range = 0;
    keeper->in_range = 0;
    keeper->in_offset = json_integer_value(json_array_get(jn_line, 6));
    if(tree_path(keeper, rel, path, sizeof(path)) < 0) {
        return apply_failed(keeper, "a path is too long", rel, errno);
    }

    if(!whole) {
        keeper->out = open(path, O_WRONLY|O_NOFOLLOW|O_CLOEXEC);
        if(keeper->out >= 0 && fstat(keeper->out, &st) < 0) {
            return keeper_failed(keeper, msg, rel, errno);
        }
        BOOL is_missing = (keeper->out < 0 && (errno == ENOENT || errno == ENOTDIR))? TRUE: FALSE;
        if(keeper->out < 0 && !is_missing) {
            return apply_failed(keeper, msg, rel, errno);
        }
        if(!is_missing && !S_ISREG(st.st_mode)) {
            return replica_is_broken(keeper, "it has something that is not a file", rel);
        }
        if(!keeper->lenient && (is_missing || (json_int_t)st.st_size != from)) {
            return replica_is_broken(keeper, "a file has not the size that it had in the store", rel);
        }
        if(is_missing || (json_int_t)st.st_size < from) {
            /*
             *  A later line of this log explains it, or nothing does. It is not written:
             *  with its hole it has its good size, and after a crash nobody sees it
             */
            json_object_set_new(keeper->doubts, rel, json_true());
            if(keeper->out >= 0) {
                close(keeper->out);
                keeper->out = -1;
            }
            JSON_DECREF(keeper->jn_file)
        }
        return TR2_SHIP_BUSY;
    } else {
        json_object_del(keeper->doubts, rel);
        if(unlink(path) < 0 && errno != ENOENT && errno != ENOTDIR) {
            return apply_failed(keeper, "a file of the replica cannot be replaced", rel, errno);
        }
    }
    keeper->out = open(path, O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW|O_CLOEXEC, KEPT_MODE_FILE);
    if(keeper->out < 0 && errno == ENOENT && make_directories(keeper, path, FALSE) == 0) {
        keeper->out = open(path, O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW|O_CLOEXEC, KEPT_MODE_FILE);
    }
    if(keeper->out < 0) {
        return apply_failed(keeper, "a file of the replica cannot be made", rel, errno);
    }
    touch_parent(keeper, &keeper->tree_run, path);
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  A part of the bytes of the file in hand: its ranges, and what grew
 ***************************************************************************/
PRIVATE tr2_ship_t write_replica_file(tr2_replica_keeper_t *keeper)
{
    json_t *jn_line = keeper->jn_file;
    const char *rel = json_string_value(json_array_get(jn_line, 1));
    json_int_t from = json_integer_value(json_array_get(jn_line, 2));
    json_int_t to = json_integer_value(json_array_get(jn_line, 3));
    json_t *jn_ranges = json_array_get(jn_line, 7);
    size_t n_ranges = json_array_size(jn_ranges);
    while(keeper->range <= n_ranges) {
        json_int_t offset = from;
        json_int_t size = to - from;
        if(keeper->range < n_ranges) {
            json_t *jn_range = json_array_get(jn_ranges, keeper->range);
            offset = json_integer_value(json_array_get(jn_range, 0));
            size = json_integer_value(json_array_get(jn_range, 1));
        }
        if(keeper->in_range < size) {
            size_t some = (size_t)MIN(size - keeper->in_range, COPY_IO_SIZE);
            ssize_t got = pread(keeper->closed.fd, keeper->bf, some,
                (off_t)(keeper->offset + REPLICA_HEADER + keeper->in_offset));
            if(got <= 0) {
                return replica_is_broken(keeper, "a log cannot be read", rel);
            }
            if(tr2_write_all(keeper->out, keeper->bf, (size_t)got, (off_t)(offset + keeper->in_range)) < 0) {
                return apply_failed(keeper, "a file of the replica cannot be written", rel, errno);
            }
            keeper->in_range += got;
            keeper->in_offset += got;
            if(keeper->in_range < size || got == COPY_IO_SIZE) {
                return TR2_SHIP_BUSY;
            }
        }
        keeper->range++;
        keeper->in_range = 0;
    }

    char path[PATH_MAX];
    json_int_t mtime = json_integer_value(json_array_get(jn_line, 4));
    if(ftruncate(keeper->out, (off_t)to) < 0) {
        return apply_failed(keeper, "a file of the replica cannot be written", rel, errno);
    }
    if(close(keeper->out) < 0) {
        keeper->out = -1;
        return keeper_failed(keeper, "a file of the replica cannot be written", rel, errno);
    }
    keeper->out = -1;
    if(tree_path(keeper, rel, path, sizeof(path)) < 0 || tr2_set_mtime(path, mtime) < 0) {
        return keeper_failed(keeper, "a file of the replica cannot have its time", rel, errno);
    }
    touch(keeper, &keeper->tree_run, path);
    JSON_DECREF(keeper->jn_file)
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  The closed log is in the tree
 ***************************************************************************/
PRIVATE tr2_ship_t end_apply(tr2_replica_keeper_t *keeper)
{
    const char *rel; json_t *jn_value;
    json_object_foreach(keeper->doubts, rel, jn_value) {
        return replica_is_broken(keeper, "a file is shorter than it was in the store, or it is missing", rel);
    }
    keeper->at = keeper->closed.good;
    keeper->first_log = keeper->open.number? keeper->open.number: keeper->next_log;
    keeper->resume = 0;
    keeper->resume_name = 0;
    keeper->base_id[0] = 0;
    return save_replica(keeper, TREE_APPLIED);
}

PRIVATE tr2_ship_t apply_unit(tr2_replica_keeper_t *keeper)
{
    json_t *jn_line = NULL;
    if(keeper->jn_file) {
        return write_replica_file(keeper);
    }
    if(!keeper->in_round) {
        if(keeper->offset >= keeper->closed.size) {
            return end_apply(keeper);
        }
        if(!read_header(keeper->closed.fd, keeper->offset, keeper->closed.size, &keeper->apply)) {
            return replica_is_broken(keeper, "a log is damaged", keeper->base);
        }
        if(open_list(keeper, &keeper->list, keeper->closed.number, keeper->offset, &keeper->apply) < 0) {
            return TR2_SHIP_FAILED;
        }
        keeper->name_idx = 0;
        keeper->in_round = TRUE;
    }
    int ret = read_list(keeper, &keeper->list, &jn_line);
    if(ret < 0) {
        return replica_is_broken(keeper, "the list of a round is damaged", keeper->base);
    }
    if(ret == 0) {
        close_list(&keeper->list);
        keeper->in_round = FALSE;
        keeper->offset += REPLICA_HEADER + keeper->apply.size;
        return TR2_SHIP_BUSY;
    }

    const char *kind = json_string_value(json_array_get(jn_line, 0));
    const char *rel = json_string_value(json_array_get(jn_line, 1));
    tr2_ship_t state = TR2_SHIP_BUSY;
    if(strcmp(kind, "file") == 0) {
        return open_replica_file(keeper, jn_line);
    }
    if(strcmp(kind, "directory") == 0) {
        char path[PATH_MAX];
        if(tree_path(keeper, rel, path, sizeof(path)) < 0 || make_directories(keeper, path, TRUE) < 0) {
            state = apply_failed(keeper, "a directory of the replica cannot be made", rel, errno);
        }
    } else if(keeper->offset == keeper->resume && keeper->name_idx < keeper->resume_name) {
        keeper->name_idx++;     // it was done before the crash
    } else if(strcmp(kind, "removed") == 0) {
        state = apply_removed(keeper, rel);
        keeper->name_idx++;
    } else {
        keeper->jn_rename = jn_line;
        keeper->resume = keeper->offset;
        keeper->resume_name = keeper->name_idx;
        return save_replica(keeper, TREE_RENAME);
    }
    JSON_DECREF(jn_line)
    return state;
}

PRIVATE void begin_apply(tr2_replica_keeper_t *keeper)
{
    keeper->offset = keeper->resume;
    keeper->in_round = FALSE;
    keeper->state = TREE_APPLY;
}

/***************************************************************************
 *  replica.json has the base as the tree of the replica. Give it its name, and take
 *  out the one of before
 ***************************************************************************/
PRIVATE int name_base(tr2_replica_keeper_t *keeper)
{
    char from[PATH_MAX];
    char to[PATH_MAX];
    struct stat st;
    if(!keeper->base_id[0]) {
        return 0;
    }
    if(tr2_join_path(from, sizeof(from), keeper->base, keeper->base_id) < 0 ||
            tr2_join_path(to, sizeof(to), keeper->base, keeper->tree) < 0) {
        return -1;
    }
    if(lstat(to, &st) == 0) {
        return 0;
    }
    if(rename(from, to) < 0) {
        return -1;
    }
    touch(keeper, &keeper->tree_run, keeper->base);
    return 0;
}

/***************************************************************************
 *  Is it time for the rounds of the open log to go to the tree?
 ***************************************************************************/
PRIVATE BOOL close_open_log(tr2_replica_keeper_t *keeper)
{
    round_log_t *log = &keeper->open;
    if(keeper->recv >= RECV_ROUND || keeper->state != TREE_IDLE || !log->number ||
            log->size == 0 || log->good_size != log->size) {
        return FALSE;
    }
    if(!keeper->open_is_base && !keeper->now && log->size < keeper->cfg.checkpoint_bytes &&
            !test_msectimer(keeper->t_checkpoint)) {
        return FALSE;
    }
    keeper->closed = *log;
    memset(log, 0, sizeof(*log));
    log->fd = -1;
    keeper->now = FALSE;
    keeper->t_checkpoint = 0;
    return TRUE;
}

/***************************************************************************
 *  The open log ends in its last instant, and goes to the tree. With no instant in it,
 *  nothing of it stays. Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int end_open_log(tr2_replica_keeper_t *keeper)
{
    if(keeper->open.good_size == 0) {
        drop_open_log(keeper);
        return 0;
    }
    if(ftruncate(keeper->open.fd, (off_t)keeper->open.good_size) < 0) {
        return -1;
    }
    keeper->open.size = keeper->open.good_size;
    keeper->end = keeper->open.good;
    memset(&keeper->until, 0, sizeof(keeper->until));
    keeper->now = TRUE;
    return 0;
}

/***************************************************************************
 *  The base and its first rounds are in the disk: they are the replica from now
 ***************************************************************************/
PRIVATE tr2_ship_t take_base(tr2_replica_keeper_t *keeper)
{
    snprintf(keeper->base_id, sizeof(keeper->base_id), "%lld", (long long)keeper->base_at.epoch);
    snprintf(keeper->tree_before, sizeof(keeper->tree_before), "%s", keeper->tree);
    tr2_walk_close(&keeper->walk_replaced);     // of an older one, that nobody counts any more
    keeper->replaced_on = FALSE;
    snprintf(keeper->tree, sizeof(keeper->tree), TREE_PREFIX "%d", ++keeper->tree_number);
    end_check(keeper);      // it was of the other tree
    keeper->at = keeper->base_at;
    keeper->first_log = keeper->closed.number;
    keeper->resume = 0;
    keeper->resume_name = 0;
    keeper->broken[0] = 0;
    keeper->open_is_base = FALSE;
    keeper->naming_base = TRUE;
    keeper->lenient = TRUE;
    return save_replica(keeper, TREE_NAME_BASE);
}




                    /***************************
                     *      The recover
                     ***************************/




/***************************************************************************
 *  The logs that are not read: the ones of before the tree, and the ones after a
 *  round that is not whole
 ***************************************************************************/
PRIVATE void remove_other_logs(tr2_replica_keeper_t *keeper)
{
    char dir_path[PATH_MAX];
    char path[PATH_MAX];
    if(tr2_join_path(dir_path, sizeof(dir_path), keeper->base, REPLICA_LOGS) < 0) {
        return;     // no log can be there
    }
    DIR *dir = opendir(dir_path);
    struct dirent *entry;
    while(dir && (entry = readdir(dir)) != NULL) {
        int number = atoi(entry->d_name);
        if(entry->d_name[0] == '.' || number == 0) {
            continue;
        }
        if(number != keeper->open.number && number != keeper->closed.number &&
                tr2_join_path(path, sizeof(path), dir_path, entry->d_name) == 0 && unlink(path) < 0) {
            gobj_log_error(keeper->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot remove an old log of a replica",
                "path",         "%s", path,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        }
    }
    if(dir) {
        closedir(dir);
    }
}

PRIVATE tr2_ship_t end_recover(tr2_replica_keeper_t *keeper)
{
    char path[PATH_MAX];
    struct stat st;
    remove_other_logs(keeper);
    keeper->next_log = (keeper->open.number? keeper->open.number:
        keeper->closed.number? keeper->closed.number: keeper->first_log - 1) + 1;
    keeper->lenient = TRUE;
    keeper->garbage = TRUE;
    keeper->now = TRUE;     // a part of the first log can be in the tree
    if(keeper->tree[0]) {
        if(name_base(keeper) < 0 || tr2_join_path(path, sizeof(path), keeper->base, keeper->tree) < 0 ||
                lstat(path, &st) < 0) {
            keeper->tree[0] = 0;
            return replica_is_broken(keeper, "its files are not there", keeper->base);
        }
    }
    retire_others(keeper, keeper->base_id[0]? TRUE: FALSE);     // a base that is the replica took what they had
    if(keeper->resume > 0 || keeper->resume_name > 0) {
        if(!keeper->closed.number) {
            keeper->closed = keeper->open;
            memset(&keeper->open, 0, sizeof(keeper->open));
            keeper->open.fd = -1;
        }
        if(!keeper->closed.number || keeper->resume >= keeper->closed.good_size ||
                keeper->closed.good_size != keeper->closed.size) {
            return replica_is_broken(keeper, "the log that was going to the tree is damaged", keeper->base);
        }
    }
    if(!keeper->open.number) {
        keeper->t_checkpoint = 0;       // it was of the log that is closed: with it, the caller never rests
    }
    if(keeper->closed.number) {
        begin_apply(keeper);
    } else {
        keeper->state = TREE_IDLE;
    }
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  Read the logs that the tree has not: a round is good when its sha256 is
 ***************************************************************************/
PRIVATE tr2_ship_t recover_unit(tr2_replica_keeper_t *keeper)
{
    char path[PATH_MAX];
    struct stat st;
    if(!keeper->scan_on) {
        int number = keeper->open.number? keeper->open.number + 1: keeper->first_log;
        if(keeper->closed.number || keeper->open.good_size != keeper->open.size) {
            return end_recover(keeper);     // no more than two, and the first one ends in an instant
        }
        int fd = log_path(keeper, number, path, sizeof(path)) < 0? -1: open(path, O_RDWR|O_NOFOLLOW|O_CLOEXEC);
        if(fd < 0) {
            return errno == ENOENT || errno == ENOTDIR? end_recover(keeper):
                keeper_failed(keeper, "a log cannot be opened", path, errno);
        }
        keeper->closed = keeper->open;
        memset(&keeper->open, 0, sizeof(keeper->open));
        keeper->open.number = number;
        keeper->open.fd = fd;
        if(fstat(fd, &st) < 0) {
            return keeper_failed(keeper, "a log cannot be read", path, errno);
        }
        keeper->scan_size = (json_int_t)st.st_size;
        keeper->scan_offset = 0;
        keeper->scan_left = -1;
        keeper->scan_on = TRUE;
        return TR2_SHIP_BUSY;
    }

    if(keeper->scan_left < 0) {
        BOOL more = keeper->scan_offset < keeper->scan_size? TRUE: FALSE;
        if(more && read_header(keeper->open.fd, keeper->scan_offset, keeper->scan_size, &keeper->round) &&
                compare(&keeper->round.from, &keeper->end) == 0) {
            keeper->scan_left = keeper->round.size;
            sha256_init(&keeper->hash);
            return TR2_SHIP_BUSY;
        }
        keeper->scan_on = FALSE;
        if(!more && keeper->open.size > 0) {
            return TR2_SHIP_BUSY;       // the next one
        }
        if(ftruncate(keeper->open.fd, (off_t)keeper->open.size) < 0) {
            return keeper_failed(keeper, "a log cannot be cut", keeper->base, errno);
        }
        if(keeper->open.size == 0) {
            remove_log(keeper, &keeper->open);
        }
        return end_recover(keeper);
    }

    json_int_t in_round = keeper->round.size - keeper->scan_left;
    if(keeper->scan_left > 0) {
        ssize_t got = pread(keeper->open.fd, keeper->bf, (size_t)MIN(keeper->scan_left, COPY_IO_SIZE),
            (off_t)(keeper->scan_offset + REPLICA_HEADER + in_round));
        if(got <= 0) {
            gobj_log_error(keeper->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "A round that waits for its replica cannot be read: it is asked for again",
                "replica",      "%s", keeper->base,
                "errno",        "%d", got < 0? errno: EIO,
                "serrno",       "%s", strerror(got < 0? errno: EIO),
                NULL
            );
            keeper->scan_left = -1;
            keeper->scan_size = keeper->scan_offset + 1;
            return TR2_SHIP_BUSY;
        }
        sha256_update(&keeper->hash, keeper->bf, (size_t)got);
        keeper->scan_left -= got;
        return TR2_SHIP_BUSY;
    }
    char hex[SHA256_HEX_LEN + 1];
    sha256_final_hex(&keeper->hash, hex, sizeof(hex));
    keeper->scan_left = -1;
    if(strcmp(hex, keeper->round.sha256) != 0) {
        keeper->scan_size = keeper->scan_offset + 1;    // no header has room there: the log is cut here
        return TR2_SHIP_BUSY;
    }
    add_round(keeper, &keeper->open, &keeper->round);
    keeper->scan_offset += REPLICA_HEADER + keeper->round.size;
    return TR2_SHIP_BUSY;
}

PRIVATE tr2_ship_t tree_unit(tr2_replica_keeper_t *keeper)
{
    static const char *old_prefixes[] = {OLD_PREFIX, NULL};
    switch(keeper->state) {
        case TREE_RECOVER:
            return recover_unit(keeper);
        case TREE_IDLE:
            if(keeper->finishing && keeper->recv == RECV_OFF && keeper->open.number &&
                    (!keeper->now || keeper->open.good_size == 0 || keeper->open.good_size != keeper->open.size) &&
                    end_open_log(keeper) < 0) {
                return keeper_failed(keeper, "a log cannot be cut", keeper->base, errno);
            }
            if(close_open_log(keeper)) {
                if(keeper->open_is_base) {
                    return take_base(keeper);
                }
                begin_apply(keeper);
                return TR2_SHIP_BUSY;
            }
            if(keeper->base_left && keeper->recv >= RECV_ROUND && !keeper->open_is_base) {
                keeper->base_left = FALSE;      // its journal goes on from the replica
                retire_others(keeper, TRUE);
                return TR2_SHIP_BUSY;
            }
            if(keeper->tree_before[0]) {
                count_undone_unit(keeper);
                return TR2_SHIP_BUSY;
            }
            if(keeper->garbage) {
                if(tr2_remove_unit(keeper->gobj, &keeper->walk, keeper->base, old_prefixes) <= 0) {
                    keeper->garbage = FALSE;    // Error already logged: tried again with the next one
                }
                return TR2_SHIP_BUSY;
            }
            return TR2_SHIP_IDLE;
        case TREE_NAME_BASE:
            if(name_base(keeper) < 0) {
                return keeper_failed(keeper, "the base cannot take its name", keeper->base, errno);
            }
            retire_others(keeper, TRUE);
            keeper->base_left = FALSE;
            keeper->naming_base = FALSE;
            keeper->good = keeper->closed.good;
            if(keeper->recv == RECV_READY) {
                queue_ack(keeper);
            }
            begin_apply(keeper);
            return TR2_SHIP_BUSY;
        case TREE_APPLY:
            return apply_unit(keeper);
        case TREE_RENAME:
            return apply_rename(keeper);
        case TREE_APPLIED:
            remove_log(keeper, &keeper->closed);
            keeper->lenient = FALSE;
            keeper->state = TREE_IDLE;
            return TR2_SHIP_BUSY;
        case TREE_BROKEN:
            remove_log(keeper, &keeper->closed);
            remove_log(keeper, &keeper->open);
            keeper->state = TREE_IDLE;
            return TR2_SHIP_BUSY;
        case TREE_SAVE_WAIT:
        case TREE_SAVED_WAIT:
            return name_saved(keeper);
        case TREE_FAILED:
            break;
    }
    return TR2_SHIP_FAILED;
}




                    /***************************
                     *      What arrives
                     ***************************/




PRIVATE int take_begin(tr2_replica_keeper_t *keeper, json_t *kw)
{
    BOOL own_fault = FALSE;
    BOOL no_space = FALSE;
    char why[TR2_SHIP_WHY_SIZE];
    json_t *jn_said = json_object_get(kw, "manifest");
    const char *epoch = json_string_value(json_object_get(jn_said, "copy_id"));
    forget_link(keeper);
    keeper->try_number = json_integer_value(json_object_get(kw, "try"));
    json_t *jn_manifest = (epoch && tr2_is_copy_id(epoch))? tr2_take_manifest(jn_said, epoch): NULL;
    if(!jn_manifest) {
        return refuse(keeper, "its manifest is not the one of a store", "");
    }
    if(keeper->cfg.max_sources > 0 && !is_directory(keeper->base) &&
            tr2_count_sources(keeper->node_directory) >= keeper->cfg.max_sources) {
        JSON_DECREF(jn_manifest)
        return refuse(keeper, "its node has the replicas that it can have, and no more are taken", "");
    }
    if(tr2_own_kept_directory(keeper->base, json_string_value(json_object_get(jn_manifest, "directory")),
            why, &own_fault, &no_space) < 0) {
        JSON_DECREF(jn_manifest)
        if(!own_fault) {
            return refuse(keeper, why, "");
        }
        keeper->recv = RECV_BEGIN;
        keeper_failed(keeper, why, keeper->base, no_space? ENOSPC: 0);
        return -1;
    }
    json_object_del(jn_manifest, "copy_id");
    json_object_del(jn_manifest, "t");
    json_object_del(jn_manifest, "files");
    json_object_del(jn_manifest, "bytes");
    json_object_del(jn_manifest, "kind");
    JSON_DECREF(keeper->jn_origin)
    keeper->jn_origin = jn_manifest;
    if(keeper->recv == RECV_SYNC) {
        keeper->after_sync = RECV_BEGIN;
    } else {
        keeper->recv = RECV_BEGIN;
    }
    return 0;
}

PRIVATE int take_base_frame(tr2_replica_keeper_t *keeper, json_t *kw)
{
    char copy[2*NAME_MAX];
    json_t *jn_epoch = json_object_get(kw, "epoch");
    json_t *jn_round = json_object_get(kw, "round");
    const char *said = json_string_value(json_object_get(kw, "copy"));
    snprintf(copy, sizeof(copy), "%s/%lld", keeper->name, (long long)json_integer_value(jn_epoch));
    if(!json_is_integer(jn_epoch) || !json_is_integer(jn_round) || json_integer_value(jn_epoch) <= 0 ||
            json_integer_value(jn_epoch) > INT64_MAX/1000 || json_integer_value(jn_round) < 0 || !said || strcmp(said, copy) != 0) {
        return refuse(keeper, "its base is not one", "");
    }
    keeper->base_at.epoch = json_integer_value(jn_epoch);
    keeper->base_at.round = json_integer_value(jn_round);
    keeper->base_at.t = keeper->base_at.epoch*1000;
    keeper->jn_base = json_incref(kw);
    keeper->base_left = TRUE;
    keeper->received = 0;
    keeper->acked = 0;
    keeper->recv = RECV_FREEZE;
    return 0;
}

/***************************************************************************
 *  The replica of before goes to its last instant, and the base arrives beside it
 ***************************************************************************/
PRIVATE tr2_ship_t open_base(tr2_replica_keeper_t *keeper)
{
    char old_tree[PATH_MAX] = "";
    char why[TR2_SHIP_WHY_SIZE];
    BOOL own_fault;
    BOOL no_space;
    if(keeper->state != TREE_IDLE || keeper->closed.number) {
        return TR2_SHIP_IDLE;       // the tree goes on, and then it is asked again
    }
    if(keeper->open.number) {
        if(keeper->open_is_base) {
            drop_open_log(keeper);
        } else if(end_open_log(keeper) < 0) {
            return keeper_failed(keeper, "a log cannot be cut", keeper->base, errno);
        }
        return TR2_SHIP_BUSY;
    }
    if(keeper->tree[0] && tree_path(keeper, "", old_tree, sizeof(old_tree)) < 0) {
        return keeper_failed(keeper, "its path is too long", keeper->base, errno);
    }
    tr2_arriving_cfg_t cfg = {
        .yev_loop = keeper->cfg.yev_loop,
        .min_free_percent = keeper->cfg.min_free_percent,
        .window = keeper->cfg.window,
        .is_replica = TRUE,
        .old_tree = old_tree,
        .wake = keeper->cfg.wake,
        .user_data = keeper->cfg.user_data
    };
    keeper->arriving = tr2_open_arriving(
        keeper->gobj, keeper->node_directory, keeper->jn_base, &cfg, why, &own_fault, &no_space);
    if(!keeper->arriving) {
        if(own_fault) {
            return keeper_failed(keeper, why, keeper->base, no_space? ENOSPC: 0);
        }
        refuse(keeper, why, "");
        return TR2_SHIP_BUSY;
    }
    keeper->recv = RECV_BASE;
    return TR2_SHIP_BUSY;
}

PRIVATE tr2_ship_t arriving_ended(tr2_replica_keeper_t *keeper)
{
    BOOL own_fault;
    BOOL no_space;
    char why[TR2_SHIP_WHY_SIZE];
    tr2_say_why(why, "%s", tr2_arriving_why(keeper->arriving, &own_fault, &no_space));
    if(own_fault) {
        return keeper_failed(keeper, why, keeper->base, no_space? ENOSPC: 0);
    }
    refuse(keeper, why, "");
    return TR2_SHIP_BUSY;
}

PRIVATE tr2_ship_t base_unit(tr2_replica_keeper_t *keeper, int max_ms)
{
    tr2_ship_t ret = tr2_arriving_step(keeper->arriving, max_ms);
    if(ret == TR2_SHIP_FAILED) {
        return arriving_ended(keeper);
    }
    if(ret != TR2_SHIP_DONE) {
        return ret;
    }
    close_arriving(keeper);
    queue_frame(keeper, json_pack("{s:s, s:I}", "cmd", "replica-whole", "try", keeper->try_number));
    keeper->recv = RECV_BASE_WHOLE;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  More than the whole disk: the words of the node are not good, and the disk
 *  is. Some filesystems have no number of inodes, and say 0: they are files
 *  of a byte at least
 ***************************************************************************/
PRIVATE BOOL is_too_much(tr2_replica_keeper_t *keeper, json_int_t bytes, json_int_t files)
{
    struct statvfs vfs;
    if(statvfs(keeper->base, &vfs) < 0) {
        return FALSE;   // need_room() says it
    }
    double size = (double)vfs.f_blocks*(double)vfs.f_frsize;
    return ((double)bytes > size || (double)files > (vfs.f_files > 0? (double)vfs.f_files: size))? TRUE: FALSE;
}

PRIVATE int take_round(tr2_replica_keeper_t *keeper, json_t *kw)
{
    round_t *round = &keeper->round;
    json_int_t bytes = json_integer_value(json_object_get(kw, "bytes"));
    json_int_t files = json_integer_value(json_object_get(kw, "files"));
    memset(round, 0, sizeof(*round));
    round->from.epoch = json_integer_value(json_object_get(kw, "from_epoch"));
    round->from.round = json_integer_value(json_object_get(kw, "from_round"));
    round->to.epoch = json_integer_value(json_object_get(kw, "epoch"));
    round->to.round = json_integer_value(json_object_get(kw, "round"));
    round->to.t = json_integer_value(json_object_get(kw, "t"));
    round->base = json_is_true(json_object_get(kw, "base"))? TRUE: FALSE;
    const place_t *from = keeper->recv == RECV_BASE_WHOLE? &keeper->base_at: &keeper->end;
    if(round->base != (keeper->recv == RECV_BASE_WHOLE) || from->epoch == 0 || compare(&round->from, from) != 0 ||
            compare(&round->to, from) < (round->base? 0: 1) || bytes < 0 || bytes > INT64_MAX/4 || files < 0) {
        return refuse(keeper, "a round is not the next one", "");
    }
    if(is_too_much(keeper, bytes, files)) {
        return refuse(keeper, "a round has more bytes, or more files, than the disk of its keeper", "");
    }
    if(need_room(keeper, 2*bytes, files) <= 0) {     // in the log, and in the tree
        return -1;
    }
    if(!keeper->open.number && make_log(keeper) < 0) {
        return -1;
    }
    if(round->base) {
        keeper->open_is_base = TRUE;
        memset(&keeper->until, 0, sizeof(keeper->until));
    } else if(keeper->open.size == 0) {
        keeper->open_is_base = FALSE;       // the first round of a base did not arrive whole
    }
    take_needs(kw, round);
    keeper->received = 0;
    keeper->acked = 0;
    keeper->even = FALSE;
    sha256_init(&keeper->hash);
    keeper->recv = RECV_ROUND;
    return 0;
}

/***************************************************************************
 *  Say how many bytes came, of a round or of a base: the sender does not have more than
 *  its window on their way
 ***************************************************************************/
PRIVATE void ack_bytes(tr2_replica_keeper_t *keeper)
{
    if(keeper->received - keeper->acked >= REPLICA_ACK_BYTES) {
        keeper->acked = keeper->received;
        queue_frame(keeper, json_pack("{s:s, s:I, s:I}",
            "cmd", "replica-ack", "bytes", keeper->received, "try", keeper->try_number));
    }
}

PRIVATE int take_bytes(tr2_replica_keeper_t *keeper, json_t *kw, const char *data, size_t size)
{
    round_t *round = &keeper->round;
    json_t *jn_offset = json_object_get(kw, "offset");
    json_t *jn_end = json_object_get(kw, "end");
    if(!json_is_integer(jn_offset) || json_integer_value(jn_offset) != keeper->received) {
        return refuse(keeper, "the bytes of a round are not the next ones", "");
    }
    if(size > 0) {
        if(need_room(keeper, (json_int_t)size, 0) <= 0) {
            return -1;
        }
        if(tr2_write_all(keeper->open.fd, data, size,
                (off_t)(keeper->open.size + REPLICA_HEADER + keeper->received)) < 0) {
            keeper_failed(keeper, "a log cannot be written", keeper->base, errno);
            return -1;
        }
        sha256_update(&keeper->hash, data, size);
        keeper->received += (json_int_t)size;
    }
    if(!jn_end) {
        ack_bytes(keeper);
        return 0;
    }

    sha256_final_hex(&keeper->hash, round->sha256, sizeof(round->sha256));
    const char *sha256 = json_string_value(json_object_get(jn_end, "sha256"));
    json_t *jn_list = json_object_get(jn_end, "list");
    round->size = json_integer_value(json_object_get(jn_end, "size"));
    round->list = json_integer_value(jn_list);
    keeper->even = json_is_true(json_object_get(jn_end, "even"))? TRUE: FALSE;
    if(!sha256 || strcmp(sha256, round->sha256) != 0 || round->size != keeper->received ||
            !json_is_integer(jn_list) || round->list < 0 || round->list > round->size ||
            !take_place(json_object_get(jn_end, "until"), &round->until)) {
        return refuse(keeper, "a round is not the one that was sent", "");
    }
    keeper->files = 0;
    keeper->largest = 0;
    if(open_list(keeper, &keeper->check, keeper->open.number, keeper->open.size, round) < 0) {
        return -1;
    }
    keeper->recv = RECV_CHECK;
    return 0;
}

/***************************************************************************
 *  Look at the list before the round is taken: the tree does what it says
 ***************************************************************************/
PRIVATE tr2_ship_t check_unit(tr2_replica_keeper_t *keeper)
{
    json_t *jn_line = NULL;
    int ret = read_list(keeper, &keeper->check, &jn_line);
    if(ret > 0) {
        BOOL good = is_good_line(jn_line, &keeper->check, keeper->round.list);
        keeper->files += keeper->check.part > 0? 1: 0;
        if(good && keeper->check.part == 2) {
            keeper->largest = MAX(keeper->largest, json_integer_value(json_array_get(jn_line, 3)));
        }
        JSON_DECREF(jn_line)
        if(good) {
            return TR2_SHIP_BUSY;
        }
    }
    if(ret != 0) {
        refuse(keeper, "the list of a round is not good", "");
        return TR2_SHIP_BUSY;
    }
    close_list(&keeper->check);
    if(is_too_much(keeper, keeper->largest, 0)) {
        /*
         *  Its bytes did not come, they are a hole: the disk takes it, and
         *  a check of the replica would read it for years
         */
        refuse(keeper, "a file has more bytes than the disk of its keeper", "");
        return TR2_SHIP_BUSY;
    }
    if(need_room(keeper, keeper->round.list, keeper->files) <= 0) {
        return TR2_SHIP_FAILED;
    }
    char path[PATH_MAX];
    if(write_header(keeper) < 0 || log_path(keeper, keeper->open.number, path, sizeof(path)) < 0) {
        return keeper_failed(keeper, "a log cannot be written", keeper->base, errno);
    }
    touch(keeper, &keeper->log_run, path);
    start_run(keeper, &keeper->log_run);
    keeper->recv = RECV_SYNC;
    keeper->after_sync = RECV_READY;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  The round is in the disk. If its link ended meanwhile, it is good too. The last one of a
 *  base says it later, when replica.json has the base (TREE_NAME_BASE)
 ***************************************************************************/
PRIVATE tr2_ship_t end_round(tr2_replica_keeper_t *keeper)
{
    if(!keeper->log_run.over) {
        return TR2_SHIP_IDLE;
    }
    if(keeper->log_run.result < 0) {
        return keeper_failed(keeper, "a log cannot be written to the disk", keeper->base, EIO);
    }
    add_round(keeper, &keeper->open, &keeper->round);
    keeper->recv = keeper->after_sync;
    BOOL waits = (keeper->open_is_base && keeper->open.good_size == keeper->open.size)? TRUE: FALSE;
    if(keeper->recv == RECV_READY && !waits) {
        queue_ack(keeper);
    }
    return TR2_SHIP_BUSY;
}

PRIVATE tr2_ship_t recv_unit(tr2_replica_keeper_t *keeper, int max_ms)
{
    switch(keeper->recv) {
        case RECV_BEGIN:
            if(keeper->state == TREE_RECOVER || keeper->naming_base) {
                return TR2_SHIP_IDLE;
            }
            queue_frame(keeper, json_pack("{s:s, s:I, s:I, s:[I, I], s:[I, I, I], s:b, s:I}",
                "cmd", "replica-at",
                "epoch", keeper->end.epoch,
                "round", keeper->end.round,
                "until", keeper->until.epoch, keeper->until.round,
                "stored", keeper->good.epoch, keeper->good.round, keeper->good.t,
                "acks_base", 1,
                "try", keeper->try_number
            ));
            keeper->recv = RECV_READY;
            return TR2_SHIP_BUSY;
        case RECV_FREEZE:
            return open_base(keeper);
        case RECV_BASE:
            return base_unit(keeper, max_ms);
        case RECV_CHECK:
            return check_unit(keeper);
        case RECV_SYNC:
            return end_round(keeper);
        case RECV_OFF:
        case RECV_READY:
        case RECV_BASE_WHOLE:
        case RECV_ROUND:
            break;
    }
    return TR2_SHIP_IDLE;
}




                    /***************************
                     *      Public calls
                     ***************************/




/***************************************************************************
 *  replica.json is damaged, or somebody put a tree here with no replica.json. The files of
 *  the tree are good for the next base
 ***************************************************************************/
PRIVATE void find_newest_tree(tr2_replica_keeper_t *keeper)
{
    DIR *dir = opendir(keeper->base);
    struct dirent *entry;
    while(dir && (entry = readdir(dir)) != NULL) {
        int number = strncmp(entry->d_name, TREE_PREFIX, strlen(TREE_PREFIX)) == 0?
            atoi(entry->d_name + strlen(TREE_PREFIX)): 0;
        if(number > keeper->tree_number) {
            keeper->tree_number = number;
            snprintf(keeper->tree, sizeof(keeper->tree), "%s", entry->d_name);
        }
    }
    if(dir) {
        closedir(dir);
    }
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_replica_keeper_t *tr2_open_replica_keeper(
    hgobj gobj,
    const char *node_directory,
    const char *name,
    const tr2_replica_keeper_cfg_t *cfg,
    char *why
)
{
    char path[PATH_MAX];
    struct stat st;
    why[0] = 0;
    if(!tr2_is_plain_name(name) || strlen(name) > NAME_MAX) {
        snprintf(why, TR2_SHIP_WHY_SIZE, "its name is not one");
        return NULL;
    }
    tr2_replica_keeper_t *keeper = GBMEM_MALLOC(sizeof(tr2_replica_keeper_t));
    if(!keeper) {
        snprintf(why, TR2_SHIP_WHY_SIZE, "no memory");
        return NULL;    // Error already logged
    }
    keeper->gobj = gobj;
    keeper->cfg = *cfg;
    keeper->out = -1;
    keeper->open.fd = -1;
    keeper->closed.fd = -1;
    keeper->next_log = 1;
    keeper->first_log = 1;
    keeper->base_left = TRUE;
    keeper->line = GBMEM_MALLOC(LIST_LINE_SIZE);
    keeper->bf = GBMEM_MALLOC(COPY_IO_SIZE);
    keeper->frames = json_array();
    keeper->doubts = json_object();
    keeper->jn_origin = json_object();
    snprintf(keeper->name, sizeof(keeper->name), "%s", name);
    snprintf(keeper->node_directory, sizeof(keeper->node_directory), "%s", node_directory);
    if(!keeper->line || !keeper->bf || !keeper->frames || !keeper->doubts ||
            tr2_join_path(keeper->base, sizeof(keeper->base), node_directory, name) < 0 ||
            tr2_join_path(path, sizeof(path), keeper->base, REPLICA_FILE) < 0) {
        snprintf(why, TR2_SHIP_WHY_SIZE, "no memory, or its path is too long");
        tr2_close_replica_keeper(keeper);
        return NULL;
    }

    json_t *jn_replica = tr2_read_json_file(path);
    if(!jn_replica && errno != ENOENT && errno != EBADMSG) {
        tr2_say_why(why, "where the replica is cannot be read: '%s': %s", path, strerror(errno));
        tr2_close_replica_keeper(keeper);
        return NULL;
    }
    if(!jn_replica) {
        find_newest_tree(keeper);
        if(lstat(path, &st) == 0) {
            snprintf(keeper->broken, sizeof(keeper->broken), "its " REPLICA_FILE " is damaged");
        } else if(keeper->tree[0]) {
            snprintf(keeper->broken, sizeof(keeper->broken), "its " REPLICA_FILE " is not there");
        }
        return keeper;
    }
    json_t *jn_origin = json_object_get(jn_replica, "origin");
    json_t *jn_resume = json_object_get(jn_replica, "resume");
    const char *tree = json_string_value(json_object_get(jn_replica, "tree"));
    const char *base_id = json_string_value(json_object_get(jn_replica, "base_id"));
    const char *broken = json_string_value(json_object_get(jn_replica, "broken"));
    const char *tree_before = json_string_value(json_object_get(jn_replica, "tree_before"));
    if(json_is_object(jn_origin)) {
        json_object_update(keeper->jn_origin, jn_origin);
    }
    snprintf(keeper->tree, sizeof(keeper->tree), "%s", tree? tree: "");
    snprintf(keeper->base_id, sizeof(keeper->base_id), "%s", base_id? base_id: "");
    snprintf(keeper->tree_before, sizeof(keeper->tree_before), "%s", tree_before? tree_before: "");
    snprintf(keeper->broken, sizeof(keeper->broken), "%s", broken? broken: "");
    keeper->tree_number = (int)json_integer_value(json_object_get(jn_replica, "tree_number"));
    keeper->first_log = (int)json_integer_value(json_object_get(jn_replica, "log"));
    keeper->resume = json_integer_value(json_array_get(jn_resume, 0));
    keeper->resume_name = json_integer_value(json_array_get(jn_resume, 1));
    take_place(json_object_get(jn_replica, "at"), &keeper->at);
    keeper->end = keeper->good = keeper->at;
    JSON_DECREF(jn_replica)
    return keeper;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tr2_close_replica_keeper(tr2_replica_keeper_t *keeper)
{
    if(!keeper) {
        return;
    }
    close_arriving(keeper);
    end_check(keeper);
    JSON_DECREF(keeper->jn_checked)
    close_list(&keeper->check);
    close_list(&keeper->list);
    tr2_walk_close(&keeper->walk);
    tr2_walk_close(&keeper->walk_replaced);
    tr2_sync_free(keeper->log_run.sync);
    tr2_sync_free(keeper->tree_run.sync);
    int fds[] = {keeper->out, keeper->open.fd, keeper->closed.fd};
    for(size_t i = 0; i < ARRAY_SIZE(fds); i++) {
        if(fds[i] >= 0) {
            close(fds[i]);
        }
    }
    JSON_DECREF(keeper->jn_origin)
    JSON_DECREF(keeper->jn_file)
    JSON_DECREF(keeper->jn_rename)
    JSON_DECREF(keeper->doubts)
    JSON_DECREF(keeper->frames)
    GBMEM_FREE(keeper->line)
    GBMEM_FREE(keeper->bf)
    GBMEM_FREE(keeper)
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_replica_keeper_take(tr2_replica_keeper_t *keeper, json_t *kw, const char *data, size_t size)
{
    const char *cmd = json_string_value(json_object_get(kw, "cmd"));
    if(keeper->state == TREE_FAILED) {
        return -1;
    }
    if(cmd && strcmp(cmd, "replica-begin") == 0) {
        return take_begin(keeper, kw);
    }
    if(keeper->recv == RECV_OFF || json_integer_value(json_object_get(kw, "try")) != keeper->try_number) {
        return 0;       // of a time that ended
    }
    if(cmd && strcmp(cmd, "replica-checked") == 0) {
        int taken = keeper->comparing? tr2_comparing_answer(keeper->comparing, kw): 0;
        if(taken < 0) {
            check_is_over(keeper, "the answer of its node is not one");
            return refuse(keeper, "its answer to a check is not one", "");
        }
        if(taken > 0) {
            keeper->t_answer = 0;
        }
        return 0;
    }
    if(cmd && strcmp(cmd, "replica-bytes") == 0 && keeper->recv == RECV_ROUND) {
        return take_bytes(keeper, kw, data, size);
    }
    if(cmd && strcmp(cmd, "replica-round") == 0 && (keeper->recv == RECV_READY || keeper->recv == RECV_BASE_WHOLE)) {
        return take_round(keeper, kw);
    }
    if(cmd && strcmp(cmd, "replica-even") == 0 && keeper->recv == RECV_READY) {
        keeper->even = TRUE;
        return 0;
    }
    if(cmd && strcmp(cmd, "replica-base") == 0 && keeper->recv == RECV_READY) {
        return take_base_frame(keeper, kw);
    }
    if(cmd && strcmp(cmd, "replica-data") == 0 && keeper->recv == RECV_BASE) {
        if(tr2_arriving_data(keeper->arriving, kw, data, size) < 0) {
            arriving_ended(keeper);
            return -1;
        }
        keeper->received += (json_int_t)size;
        ack_bytes(keeper);
        return 0;
    }
    return refuse(keeper, "its frame is not for this moment", cmd && strlen(cmd) < 64? cmd: "");
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tr2_replica_keeper_no_link(tr2_replica_keeper_t *keeper)
{
    forget_link(keeper);
    keeper->try_number = -1;
    json_array_clear(keeper->frames);
}

/***************************************************************************
 *  A base is coming, or it is not in its place yet: the tree of now is the one of before
 ***************************************************************************/
PRIVATE BOOL is_base_on(tr2_replica_keeper_t *keeper)
{
    return (keeper->arriving || keeper->open_is_base || keeper->naming_base || keeper->recv == RECV_BASE_WHOLE)? TRUE: FALSE;
}

/***************************************************************************
 *  The check goes behind the rounds and their way to the tree
 ***************************************************************************/
PRIVATE BOOL can_check(tr2_replica_keeper_t *keeper)
{
    return (keeper->comparing && keeper->recv == RECV_READY && keeper->state == TREE_IDLE)? TRUE: FALSE;
}

PRIVATE BOOL has_link(tr2_replica_keeper_t *keeper)
{
    recv_state_t recv = keeper->recv == RECV_SYNC? keeper->after_sync: keeper->recv;
    return recv != RECV_OFF? TRUE: FALSE;
}

PRIVATE json_int_t check_wait_ms(tr2_replica_keeper_t *keeper)
{
    if(!keeper->comparing) {
        return -1;
    }
    BOOL can = can_check(keeper);
    json_int_t wait_ms = (!can || keeper->t_compare)? -1: tr2_comparing_wait_ms(keeper->comparing);
    uint64_t t_next = (can && keeper->t_compare)? keeper->t_compare: keeper->t_answer;
    if(wait_ms < 0 && t_next) {
        wait_ms = MAX((json_int_t)t_next - (json_int_t)time_in_milliseconds_monotonic(), 0);
    }
    return wait_ms;
}

/***************************************************************************
 *  A node that says nothing more, or that does not end its round or its base. The checks of
 *  the other replicas wait for the end of this one
 ***************************************************************************/
PRIVATE BOOL waits_too_much(tr2_replica_keeper_t *keeper)
{
    if(!keeper->t_answer) {
        json_int_t answer_ms = keeper->cfg.check_answer_ms;
        keeper->t_answer = start_msectimer((uint64_t)(answer_ms > 0? answer_ms: COMPARE_ANSWER_MS));
        return FALSE;
    }
    return test_msectimer(keeper->t_answer);
}

/***************************************************************************
 *  The base compares the sizes and the times, so a file with another time comes
 *  again. No round can change it before: the tree takes no more of them
 ***************************************************************************/
PRIVATE tr2_ship_t repair_from_store(tr2_replica_keeper_t *keeper)
{
    char path[PATH_MAX];
    char first[PATH_MAX];
    json_t *jn_different = tr2_comparing_different(keeper->comparing);
    snprintf(first, sizeof(first), "%s", json_string_value(json_array_get(jn_different, 0)));
    size_t idx; json_t *jn_path;
    json_array_foreach(jn_different, idx, jn_path) {
        const char *rel = json_string_value(jn_path);
        if(rel[strlen(rel) - 1] == '/') {
            continue;       // the base has all its entries
        }
        if(tree_path(keeper, rel, path, sizeof(path)) < 0 || (tr2_set_mtime(path, 1) < 0 && errno != ENOENT)) {
            return keeper_failed(keeper, "a file that differs cannot be marked", rel, errno);
        }
        touch(keeper, &keeper->tree_run, path);
    }
    gobj_log_info(keeper->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "The files of a replica that differ from the ones of its store come again",
        "replica",      "%s", keeper->base,
        "files",        "%d", (int)json_array_size(jn_different),
        NULL
    );
    return begin_with_another_base(keeper, "its check found what is not in its store", first);
}

PRIVATE tr2_ship_t check_slice(tr2_replica_keeper_t *keeper, int max_ms)
{
    tr2_comparing_tree_is_at(keeper->comparing, keeper->at.epoch, keeper->at.round,
        (keeper->even && !keeper->open.number && !keeper->closed.number)? TRUE: FALSE);
    tr2_ship_t ret = tr2_comparing_step(keeper->comparing, max_ms);
    keeper->t_compare = ret == TR2_SHIP_BUSY? start_msectimer(COMPARE_REST_MS): 0;
    if(ret == TR2_SHIP_BUSY) {
        keeper->t_answer = 0;
        return TR2_SHIP_IDLE;
    }
    if(ret == TR2_SHIP_IDLE) {
        if(tr2_comparing_wait_ms(keeper->comparing) >= 0) {
            keeper->t_answer = 0;       // it waits for its own time
        } else if(waits_too_much(keeper)) {
            check_is_over(keeper, "its node does not answer");
        }
        return TR2_SHIP_IDLE;
    }
    if(ret == TR2_SHIP_DONE && keeper->repair && json_array_size(tr2_comparing_different(keeper->comparing)) > 0) {
        json_t *jn_checked = tr2_comparing_report(keeper->comparing);
        json_object_set_new(jn_checked, "repair", json_true());
        JSON_DECREF(keeper->jn_checked)
        keeper->jn_checked = jn_checked;
        return repair_from_store(keeper);
    }
    check_is_over(keeper, "");
    return TR2_SHIP_IDLE;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_replica_keeper_check(tr2_replica_keeper_t *keeper, BOOL repair)
{
    char path[PATH_MAX];
    if(keeper->comparing) {
        keeper->repair = (keeper->repair || repair)? TRUE: FALSE;
        return 1;
    }
    if(!keeper->tree[0] || keeper->broken[0] || keeper->state == TREE_FAILED || keeper->recv == RECV_FREEZE ||
            keeper->state == TREE_RECOVER ||    // a base can be waiting for its name, or its files not be there
            is_base_on(keeper) || keeper->finishing || tree_path(keeper, "", path, sizeof(path)) < 0) {
        return 0;
    }
    json_int_t again_ms = keeper->cfg.check_again_ms;
    keeper->comparing = tr2_open_comparing(keeper->gobj, path, again_ms > 0? again_ms: COMPARE_AGAIN_MS);
    keeper->repair = repair;
    return keeper->comparing? 1: -1;    // Error already logged
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tr2_replica_keeper_end_check(tr2_replica_keeper_t *keeper)
{
    end_check(keeper);
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_replica_keeper_checked(tr2_replica_keeper_t *keeper)
{
    json_t *jn_checked = keeper->jn_checked;
    keeper->jn_checked = NULL;
    return jn_checked;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_ship_t tr2_replica_keeper_step(tr2_replica_keeper_t *keeper, int max_ms)
{
    uint64_t t_slice = start_msectimer((uint64_t)max_ms);
    while(1) {
        tr2_ship_t recv = recv_unit(keeper, max_ms);
        tr2_ship_t tree = keeper->state == TREE_FAILED? TR2_SHIP_FAILED: tree_unit(keeper);
        if(keeper->state == TREE_FAILED) {
            return TR2_SHIP_FAILED;
        }
        BOOL busy = (recv == TR2_SHIP_BUSY || tree == TR2_SHIP_BUSY)? TRUE: FALSE;
        if(!busy && can_check(keeper) && (!keeper->t_compare || test_msectimer(keeper->t_compare))) {
            return check_slice(keeper, max_ms);
        }
        if(!busy || test_msectimer(t_slice)) {
            if(keeper->comparing && has_link(keeper) && !can_check(keeper) && waits_too_much(keeper)) {
                check_is_over(keeper, "the rounds or the base of its node leave no time for it");
            }
            return busy? TR2_SHIP_BUSY: TR2_SHIP_IDLE;
        }
    }
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_replica_keeper_frame(tr2_replica_keeper_t *keeper)
{
    json_t *jn_frame = json_incref(json_array_get(keeper->frames, 0));
    if(jn_frame) {
        json_array_remove(keeper->frames, 0);
    } else if(can_check(keeper)) {
        jn_frame = tr2_comparing_frame(keeper->comparing);
        if(jn_frame) {
            json_object_set_new(jn_frame, "try", json_integer(keeper->try_number));
        }
    } else if(keeper->arriving) {
        jn_frame = tr2_arriving_want(keeper->arriving);
        if(jn_frame) {
            json_object_set_new(jn_frame, "cmd", json_string("replica-want"));
            json_object_set_new(jn_frame, "try", json_integer(keeper->try_number));
        }
    }
    if(jn_frame) {
        json_object_set_new(jn_frame, "replica", json_string(keeper->name));
    }
    return jn_frame;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_int_t tr2_replica_keeper_wait_ms(tr2_replica_keeper_t *keeper)
{
    json_int_t check_ms = check_wait_ms(keeper);
    if(!keeper->t_checkpoint || keeper->state != TREE_IDLE || keeper->recv >= RECV_ROUND ||
            keeper->open.good_size != keeper->open.size) {
        return check_ms;
    }
    json_int_t left = MAX((json_int_t)keeper->t_checkpoint - (json_int_t)time_in_milliseconds_monotonic(), 0);
    return check_ms >= 0? MIN(left, check_ms): left;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC const char *tr2_replica_keeper_why(tr2_replica_keeper_t *keeper, BOOL *own_fault, BOOL *no_space)
{
    *own_fault = keeper->own_fault;
    *no_space = keeper->no_space;
    return keeper->why;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_replica_keeper_report(tr2_replica_keeper_t *keeper)
{
    char path[PATH_MAX] = "";
    const char *state = "following";
    if(keeper->state == TREE_FAILED) {
        state = "failed";
    } else if(is_base_on(keeper)) {
        state = "base";
    } else if(keeper->broken[0]) {
        state = "broken";
    } else if(!keeper->tree[0]) {
        state = "empty";
    }
    if(keeper->tree[0] && tree_path(keeper, "", path, sizeof(path)) < 0) {
        path[0] = 0;
    }
    json_t *jn_origin = keeper->jn_origin;
    const char *origin = json_string_value(json_object_get(jn_origin, "directory"));
    const char *min_read_version = json_string_value(json_object_get(jn_origin, "min_read_version"));
    return json_pack("{s:s, s:s, s:s, s:I, s:I, s:I, s:b, s:s, s:I, s:s, s:b, s:b, s:s, s:I, s:I, s:I, s:I, s:o, s:o}",
        "name", keeper->name,
        "state", state,
        "origin", origin? origin: "",
        "epoch", keeper->good.epoch,
        "round", keeper->good.round,
        "t", keeper->good.t,
        "even", (keeper->even && keeper->recv == RECV_READY)? 1: 0,
        "tree", path,
        "log_bytes", keeper->open.size + keeper->closed.size,
        "cause", keeper->state == TREE_FAILED? keeper->why: keeper->broken,
        "no_space", (keeper->state == TREE_FAILED && keeper->no_space)? 1: 0,
        "encrypted", json_is_true(json_object_get(jn_origin, "encrypted"))? 1: 0,
        "min_read_version", min_read_version? min_read_version: "",
        "undone_files", keeper->undone_files,
        "undone_records", keeper->undone_records,
        "undone_bytes", keeper->undone_bytes,
        "undone_t", keeper->undone_t,
        "base", keeper->arriving? tr2_arriving_report(keeper->arriving): json_null(),
        "check", keeper->comparing? tr2_comparing_report(keeper->comparing): json_null()
    );
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tr2_replica_keeper_finish(tr2_replica_keeper_t *keeper)
{
    tr2_replica_keeper_no_link(keeper);
    end_check(keeper);
    keeper->finishing = TRUE;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC BOOL tr2_replica_keeper_is_finished(tr2_replica_keeper_t *keeper)
{
    return (keeper->finishing && keeper->recv == RECV_OFF && keeper->state == TREE_IDLE && !keeper->open.number &&
        !keeper->tree_before[0])? TRUE: FALSE;      // what its store lost is counted before its tree goes
}
