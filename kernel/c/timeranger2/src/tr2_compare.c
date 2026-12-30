/****************************************************************************
 *          tr2_compare.c
 *
 *          The check of a live replica: its bytes against the ones of its store
 *          (tr2_compare.h).
 *
 *          The keeper walks the tree of the replica and looks at each path. The
 *          looks go in batches: a batch is asked for, and its answer is compared.
 *          A path that differs is a doubt, and it is looked at again later, up to
 *          the same size. It differs when the two looks of each side are the same.
 *          When one of them changed, somebody writes it, and there is another look.
 *          A directory only says how many entries it has, and keys that come and go
 *          can leave the same number. So the time of its last change (ctime) counts too.
 *
 *          A doubt needs that the tree has, before its second look, all what the
 *          store had in the first one. The answer says the last round that its node
 *          read. What the store changed before the answer is in the next round of
 *          it, or in the one after that, that began meanwhile (ROUNDS_AFTER).
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <dirent.h>
#include <endian.h>
#include <sys/stat.h>

#include <gobj.h>
#include <helpers.h>
#include <kwid.h>

#include "tr2_copy.h"
#include "tr2_ship_base.h"
#include "tr2_compare.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define BATCH_FILES         100
#define BATCH_BYTES         (64*1024*1024)
#define BATCH_TEXT          (64*1024)       // of its paths
#define MAX_ASKED_FILES     (10*BATCH_FILES)    // of a frame of another SDK
#define MAX_ASKED_BYTES     (10LL*BATCH_BYTES)  // before its last file, that can be larger
#define MAX_DOUBTS          1000            // then the walk waits for them
#define MAX_LOOKS           5
#define MAX_DIFFERENT       10000           // the check ends there
#define DIFFERENT_SAID      20
#define ROUNDS_AFTER        2
#define ENTRIES_OF_A_UNIT   1000
#define ROOT                "/"
#define ROW_SIZE            32              // of a .md2: t, tm, offset and size, big-endian

/***************************************************************
 *              Structures
 ***************************************************************/
/*
 *  A look at a path, of any of the two sides
 */
typedef struct {
    int fd;
    DIR *dir;
    char rel[PATH_MAX];     // of the directory
    json_int_t size;        // of the first bytes that count
    json_int_t file_size;
    json_int_t ctime;       // in nanoseconds, at the end of the look
    json_int_t offset;
    json_int_t entries;
    BOOL from_disk;         // and not from the memory of the system
    sha256_ctx_t hash;
    char *bf;               // gbmem, COPY_IO_SIZE
    char text[SHA256_HEX_LEN + 64];     // what it has: a sha256, a number of entries, or why it cannot be read
} look_t;

typedef enum {
    LOOK_ABSENT = 0,        // or it is shorter than the size
    LOOK_ON,
    LOOK_OVER               // look->text
} look_result_t;

struct tr2_comparing_s {
    hgobj gobj;
    char tree[PATH_MAX];
    int root;
    json_int_t again_ms;
    look_t look;
    json_t *jn_looked;      // the path in hand: {"path", "size", "size_here", "here", "looks", "before"}
    json_t *batch;          // of paths that were looked at
    json_int_t batch_bytes;
    size_t batch_text;
    BOOL to_send;
    BOOL asked;
    json_int_t number;      // of the frame
    json_t *doubts;         // in the order of their times
    tree_walk_t walk;
    BOOL walk_on;
    BOOL walked;

    json_int_t at_epoch;    // of the tree
    json_int_t at_round;
    BOOL has_all;

    json_int_t files;
    json_int_t bytes;
    json_int_t changing;
    json_t *different;      // paths
    char why[TR2_SHIP_WHY_SIZE];
};

struct tr2_answering_s {
    hgobj gobj;
    int store;
    json_int_t number;
    json_t *jn_asked;
    size_t idx;
    BOOL look_on;
    look_t look;
    json_t *jn_said;
};




                    /***************************
                     *      A look
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_directory_path(const char *path)
{
    size_t len = strlen(path);
    return (len > 0 && path[len - 1] == '/')? TRUE: FALSE;
}

/***************************************************************************
 *  Without the '/' at the end of a directory. The root is ""
 ***************************************************************************/
PRIVATE BOOL take_path(const char *path, char *rel, size_t size)
{
    size_t len = strlen(path);
    if(strcmp(path, ROOT) == 0) {
        rel[0] = 0;
        return TRUE;
    }
    if(is_directory_path(path)) {
        len--;
    }
    if(len == 0 || len >= size) {
        return FALSE;
    }
    memcpy(rel, path, len);
    rel[len] = 0;
    return tr2_is_good_path(rel);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void end_look(look_t *look)
{
    struct stat st;
    int fd = look->dir? dirfd(look->dir): look->fd;
    if(fd >= 0 && fstat(fd, &st) == 0) {
        look->ctime = (json_int_t)st.st_ctim.tv_sec*1000000000 + (json_int_t)st.st_ctim.tv_nsec;
    }
    if(look->dir) {
        closedir(look->dir);    // with its descriptor
        look->dir = NULL;
    } else if(look->fd >= 0) {
        if(look->from_disk) {
            posix_fadvise(look->fd, 0, 0, POSIX_FADV_DONTNEED);
        }
        close(look->fd);
    }
    look->fd = -1;
}

/***************************************************************************
 *  What cannot be read is as other bytes: the disk is damaged. Not even the
 *  same as a side that cannot read it either
 ***************************************************************************/
#define CANNOT_BE_READ  "error "

PRIVATE BOOL is_same_text(json_t *jn_looked)
{
    const char *here = json_string_value(json_object_get(jn_looked, "here"));
    const char *there = json_string_value(json_object_get(jn_looked, "there"));
    return (here && there && strcmp(here, there) == 0 &&
        strncmp(here, CANNOT_BE_READ, strlen(CANNOT_BE_READ)) != 0)? TRUE: FALSE;
}

PRIVATE look_result_t cannot_look(hgobj gobj, look_t *look, const char *path, int err)
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "Cannot read a file or a directory, to compare a store with its replica",
        "path",         "%s", path,
        "errno",        "%d", err,
        "serrno",       "%s", strerror(err),
        NULL
    );
    snprintf(look->text, sizeof(look->text), CANNOT_BE_READ "%d: %s", err, strerror(err));
    end_look(look);
    return LOOK_OVER;
}

/***************************************************************************
 *  `size` -1: all the file
 ***************************************************************************/
PRIVATE look_result_t begin_look(hgobj gobj, look_t *look, int root, const char *path, json_int_t size)
{
    struct stat st;
    look->file_size = -1;
    look->ctime = 0;
    look->size = 0;
    look->entries = 0;
    look->offset = 0;
    look->text[0] = 0;
    if(!take_path(path, look->rel, sizeof(look->rel)) || tr2_is_never_copied(look->rel) ||
            (!is_directory_path(path) && tr2_is_unfinished_file(look->rel))) {
        return LOOK_ABSENT;     // no replica has it: a keeper that asks for it gets nothing
    }
    look->fd = tr2_open_inside(root, look->rel, &st);
    if(look->fd < 0) {
        return (errno == ENOENT || errno == ENOTDIR || errno == ELOOP)? LOOK_ABSENT:
            cannot_look(gobj, look, path, errno);
    }
    if(is_directory_path(path)) {
        if(!S_ISDIR(st.st_mode)) {
            end_look(look);
            return LOOK_ABSENT;
        }
        look->file_size = 0;
        look->dir = fdopendir(look->fd);
        return look->dir? LOOK_ON: cannot_look(gobj, look, path, errno);
    }
    if(!S_ISREG(st.st_mode)) {
        end_look(look);
        return LOOK_ABSENT;
    }
    look->file_size = (json_int_t)st.st_size;
    look->size = size < 0? look->file_size: size;
    if(look->file_size < look->size) {
        end_look(look);
        return LOOK_ABSENT;
    }
    if(look->from_disk) {
        posix_fadvise(look->fd, 0, 0, POSIX_FADV_DONTNEED);
    }
    sha256_init(&look->hash);
    return LOOK_ON;
}

/***************************************************************************
 *  An entry that a replica has: tr2_journal.c says the same ones
 ***************************************************************************/
PRIVATE BOOL is_replicated(look_t *look, const struct dirent *entry)
{
    char rel[2*PATH_MAX];
    struct stat st;
    snprintf(rel, sizeof(rel), "%s%s%s", look->rel, look->rel[0]? "/": "", entry->d_name);
    if(strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0 || tr2_is_never_copied(rel)) {
        return FALSE;
    }
    BOOL is_dir = entry->d_type == DT_DIR? TRUE: FALSE;
    BOOL is_file = entry->d_type == DT_REG? TRUE: FALSE;
    if(entry->d_type == DT_UNKNOWN && fstatat(dirfd(look->dir), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        is_dir = S_ISDIR(st.st_mode)? TRUE: FALSE;
        is_file = S_ISREG(st.st_mode)? TRUE: FALSE;
    }
    return (is_dir || (is_file && !tr2_is_unfinished_file(rel)))? TRUE: FALSE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE look_result_t go_on_with_look(hgobj gobj, look_t *look, const char *path)
{
    if(look->dir) {
        for(int i = 0; i < ENTRIES_OF_A_UNIT; i++) {
            errno = 0;
            struct dirent *entry = readdir(look->dir);
            if(!entry && errno) {
                return cannot_look(gobj, look, path, errno);
            }
            if(!entry) {
                snprintf(look->text, sizeof(look->text), "%lld", (long long)look->entries);
                end_look(look);
                return LOOK_OVER;
            }
            look->entries += is_replicated(look, entry)? 1: 0;
        }
        return LOOK_ON;
    }

    if(look->offset < look->size) {
        ssize_t got = pread(look->fd, look->bf, (size_t)MIN(look->size - look->offset, COPY_IO_SIZE), (off_t)look->offset);
        if(got < 0) {
            return errno == EINTR? LOOK_ON: cannot_look(gobj, look, path, errno);
        }
        if(got == 0) {
            end_look(look);
            return LOOK_ABSENT;     // it was cut meanwhile
        }
        sha256_update(&look->hash, look->bf, (size_t)got);
        look->offset += got;
        return LOOK_ON;
    }
    sha256_final_hex(&look->hash, look->text, sizeof(look->text));
    end_look(look);
    return LOOK_OVER;
}




                    /***************************
                     *      The keeper
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t comparing_failed(tr2_comparing_t *comparing, const char *msg, const char *path, int err)
{
    gobj_log_error(comparing->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "The check of a replica cannot go on",
        "cause",        "%s", msg,
        "tree",         "%s", comparing->tree,
        "path",         "%s", path,
        "errno",        "%d", err,
        "serrno",       "%s", err? strerror(err): "",
        NULL
    );
    tr2_say_why(comparing->why, "%s: '%s'%s%s", msg, path, err? ": ": "", err? strerror(err): "");
    return TR2_SHIP_FAILED;
}

/***************************************************************************
 *
 ***************************************************************************/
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
 *  The path in hand goes with the batch, or it is not in the tree any more
 ***************************************************************************/
PRIVATE tr2_ship_t looked(tr2_comparing_t *comparing, look_result_t result)
{
    if(result == LOOK_ON) {
        return TR2_SHIP_BUSY;
    }
    json_t *jn_looked = comparing->jn_looked;
    comparing->jn_looked = NULL;
    if(result == LOOK_ABSENT) {
        JSON_DECREF(jn_looked)      // it changed meanwhile: a round says it
        return TR2_SHIP_BUSY;
    }
    const char *path = text_of(jn_looked, "path");
    BOOL is_dir = is_directory_path(path);
    json_int_t size = is_dir? 0: comparing->look.size;
    json_object_set_new(jn_looked, "size", json_integer(size));
    json_object_set_new(jn_looked, "size_here", json_integer(comparing->look.file_size));
    json_object_set_new(jn_looked, "ctime_here", json_integer(comparing->look.ctime));
    json_object_set_new(jn_looked, "here", json_string(comparing->look.text));
    json_object_set_new(jn_looked, "looks", json_integer(number_of(jn_looked, "looks") + 1));
    if(number_of(jn_looked, "looks") == 1 && !is_dir) {
        comparing->files++;
        comparing->bytes += size;
    }
    comparing->batch_bytes += size;
    comparing->batch_text += strlen(path);
    json_array_append_new(comparing->batch, jn_looked);
    if(json_array_size(comparing->batch) >= BATCH_FILES || comparing->batch_bytes >= BATCH_BYTES ||
            comparing->batch_text >= BATCH_TEXT) {
        comparing->to_send = TRUE;
    }
    return TR2_SHIP_BUSY;
}

PRIVATE tr2_ship_t look_at(tr2_comparing_t *comparing, json_t *jn_looked, json_int_t size)  // jn_looked owned
{
    comparing->jn_looked = jn_looked;
    return looked(comparing,
        begin_look(comparing->gobj, &comparing->look, comparing->root, text_of(jn_looked, "path"), size));
}

/***************************************************************************
 *  A path of the replica that its store has not, or has with other bytes
 ***************************************************************************/
PRIVATE void say_different(tr2_comparing_t *comparing, const char *path, json_t *jn_looked)
{
    json_array_append_new(comparing->different, json_string(path));
    if(json_array_size(comparing->different) > DIFFERENT_SAID) {
        return;     // the report says how many
    }
    gobj_log_warning(comparing->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "The replica of a store has something that is not what its store has",
        "tree",         "%s", comparing->tree,
        "path",         "%s", path,
        "size",         "%lld", (long long)number_of(jn_looked, "size"),
        "size_here",    "%lld", (long long)number_of(jn_looked, "size_here"),
        "size_there",   "%lld", (long long)number_of(jn_looked, "size_there"),
        "here",         "%s", text_of(jn_looked, "here"),
        "there",        "%s", text_of(jn_looked, "there"),
        NULL
    );
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t walk_unit(tr2_comparing_t *comparing)
{
    char path[PATH_MAX + 1];
    struct stat st;
    tree_walk_t *walk = &comparing->walk;
    if(!comparing->walk_on) {
        if(tr2_walk_enter(walk) < 0) {
            return comparing_failed(comparing, "the tree of the replica cannot be opened", comparing->tree, errno);
        }
        comparing->walk_on = TRUE;
        return look_at(comparing, json_pack("{s:s}", "path", ROOT), -1);
    }
    walk_result_t result = tr2_walk_next(walk);
    if(result == WALK_ERROR) {
        return comparing_failed(comparing, "a directory of the replica cannot be read", walk->rel, errno);
    }
    if(result == WALK_END) {
        comparing->walked = TRUE;
        return TR2_SHIP_BUSY;
    }
    if(result == WALK_LEFT || tr2_is_never_copied(walk->rel)) {
        return TR2_SHIP_BUSY;
    }
    if(tr2_walk_stat(walk, &st) < 0) {
        return errno == ENOENT? TR2_SHIP_BUSY:
            comparing_failed(comparing, "a file of the replica cannot be read", walk->rel, errno);
    }
    BOOL is_dir = S_ISDIR(st.st_mode)? TRUE: FALSE;
    if(!is_dir && (!S_ISREG(st.st_mode) || tr2_is_unfinished_file(walk->rel))) {
        return TR2_SHIP_BUSY;
    }
    if(is_dir && tr2_walk_enter(walk) < 0) {
        return (errno == ENOENT || errno == ENOTDIR || errno == ELOOP)? TR2_SHIP_BUSY:
            comparing_failed(comparing, "a directory of the replica cannot be opened", walk->rel, errno);
    }
    snprintf(path, sizeof(path), "%s%s", walk->rel, is_dir? "/": "");
    json_t *jn_path = json_string(path);
    if(!jn_path) {
        return comparing_failed(comparing, "the replica has a name that no store can have", path, 0);
    }
    if(!tr2_is_good_path(walk->rel)) {
        say_different(comparing, path, NULL);   // no frame can name it, so its store did not bring it
        JSON_DECREF(jn_path)
        return TR2_SHIP_BUSY;
    }
    return look_at(comparing, json_pack("{s:o}", "path", jn_path), -1);
}

/***************************************************************************
 *  The tree has what the store had when it answered
 ***************************************************************************/
PRIVATE BOOL tree_has_round(tr2_comparing_t *comparing, json_int_t epoch, json_int_t round)
{
    return (comparing->has_all || comparing->at_epoch > epoch ||
        (comparing->at_epoch == epoch && comparing->at_round >= round + ROUNDS_AFTER))? TRUE: FALSE;
}

/***************************************************************************
 *  The first doubt, that is the oldest one
 ***************************************************************************/
PRIVATE json_t *next_doubt(tr2_comparing_t *comparing)
{
    json_t *jn_doubt = json_array_get(comparing->doubts, 0);
    if(!jn_doubt || !test_msectimer((uint64_t)number_of(jn_doubt, "t_again")) ||
            !tree_has_round(comparing, number_of(jn_doubt, "epoch"), number_of(jn_doubt, "round"))) {
        return NULL;
    }
    json_incref(jn_doubt);
    json_array_remove(comparing->doubts, 0);
    return jn_doubt;
}

PRIVATE tr2_ship_t look_again(tr2_comparing_t *comparing, json_t *jn_doubt)     // owned
{
    struct stat st;
    char rel[PATH_MAX];
    const char *path = text_of(jn_doubt, "path");
    json_int_t size = number_of(jn_doubt, "size");
    if(!is_directory_path(path) && take_path(path, rel, sizeof(rel)) &&
            fstatat(comparing->root, rel, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if(is_same_text(jn_doubt) && (json_int_t)st.st_size >= number_of(jn_doubt, "size_there")) {
            JSON_DECREF(jn_doubt)       // it only was behind
            return TR2_SHIP_BUSY;
        }
        size = MIN(size, (json_int_t)st.st_size);
    }
    json_t *jn_looked = json_pack("{s:s, s:I, s:O}",
        "path", path,
        "looks", number_of(jn_doubt, "looks"),
        "before", jn_doubt
    );
    JSON_DECREF(jn_doubt)
    return look_at(comparing, jn_looked, size);
}

/***************************************************************************
 *  Somebody wrote it after the other look, and it did not grow
 ***************************************************************************/
PRIVATE BOOL was_written(json_t *jn_looked, json_t *jn_before, const char *size, const char *ctime)
{
    return (number_of(jn_before, size) == number_of(jn_looked, size) &&
        number_of(jn_before, ctime) != number_of(jn_looked, ctime))? TRUE: FALSE;
}

/***************************************************************************
 *  The two sides said what they have
 ***************************************************************************/
PRIVATE BOOL nothing_changed(json_t *jn_looked, json_t *jn_before, BOOL same_bytes)
{
    if(!jn_before || number_of(jn_before, "size") != number_of(jn_looked, "size") ||
            strcmp(text_of(jn_before, "here"), text_of(jn_looked, "here")) != 0 ||
            strcmp(text_of(jn_before, "there"), text_of(jn_looked, "there")) != 0 ||
            was_written(jn_looked, jn_before, "size_here", "ctime_here") ||
            was_written(jn_looked, jn_before, "size_there", "ctime_there")) {
        return FALSE;
    }
    if(!same_bytes && !empty_string(text_of(jn_looked, "there"))) {
        return TRUE;        // what they have after those bytes can change
    }
    return (number_of(jn_before, "size_here") == number_of(jn_looked, "size_here") &&
        number_of(jn_before, "size_there") == number_of(jn_looked, "size_there"))? TRUE: FALSE;
}

PRIVATE void compare(tr2_comparing_t *comparing, json_t *jn_looked, json_int_t epoch, json_int_t round)
{
    const char *path = text_of(jn_looked, "path");
    BOOL same_bytes = is_same_text(jn_looked);
    if(same_bytes && number_of(jn_looked, "size_there") <= number_of(jn_looked, "size_here")) {
        return;
    }
    if(nothing_changed(jn_looked, json_object_get(jn_looked, "before"), same_bytes)) {
        say_different(comparing, path, jn_looked);
        return;
    }
    if(number_of(jn_looked, "looks") >= MAX_LOOKS) {
        comparing->changing++;
        return;
    }
    json_object_del(jn_looked, "before");
    json_object_set_new(jn_looked, "epoch", json_integer(epoch));
    json_object_set_new(jn_looked, "round", json_integer(round));
    json_object_set_new(jn_looked, "t_again", json_integer((json_int_t)start_msectimer((uint64_t)comparing->again_ms)));
    json_array_append(comparing->doubts, jn_looked);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t comparing_unit(tr2_comparing_t *comparing)
{
    if(comparing->why[0]) {
        return TR2_SHIP_FAILED;
    }
    if(comparing->jn_looked) {
        return looked(comparing,
            go_on_with_look(comparing->gobj, &comparing->look, text_of(comparing->jn_looked, "path")));
    }
    if(comparing->asked || comparing->to_send) {
        return TR2_SHIP_IDLE;
    }
    BOOL is_enough = json_array_size(comparing->different) >= MAX_DIFFERENT? TRUE: FALSE;
    json_t *jn_doubt = is_enough? NULL: next_doubt(comparing);
    if(jn_doubt) {
        return look_again(comparing, jn_doubt);
    }
    if(!is_enough && !comparing->walked && json_array_size(comparing->doubts) < MAX_DOUBTS) {
        return walk_unit(comparing);
    }
    if(!is_enough && json_array_size(comparing->batch) > 0) {
        comparing->to_send = TRUE;
        return TR2_SHIP_IDLE;
    }
    return (is_enough || json_array_size(comparing->doubts) == 0)? TR2_SHIP_DONE: TR2_SHIP_IDLE;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_comparing_t *tr2_open_comparing(hgobj gobj, const char *tree, json_int_t again_ms)
{
    tr2_comparing_t *comparing = GBMEM_MALLOC(sizeof(tr2_comparing_t));
    if(!comparing) {
        return NULL;    // Error already logged
    }
    comparing->gobj = gobj;
    comparing->root = -1;
    comparing->look.fd = -1;
    comparing->look.from_disk = TRUE;
    comparing->again_ms = again_ms;
    comparing->batch = json_array();
    comparing->doubts = json_array();
    comparing->different = json_array();
    comparing->look.bf = GBMEM_MALLOC(COPY_IO_SIZE);
    if(!comparing->look.bf) {
        tr2_close_comparing(comparing);
        return NULL;    // Error already logged
    }
    snprintf(comparing->tree, sizeof(comparing->tree), "%s", tree);
    snprintf(comparing->walk.root, sizeof(comparing->walk.root), "%s", tree);
    comparing->root = open(tree, O_PATH|O_DIRECTORY|O_CLOEXEC);
    if(comparing->root < 0) {
        comparing_failed(comparing, "the tree of the replica cannot be opened", tree, errno);
        tr2_close_comparing(comparing);
        return NULL;
    }
    return comparing;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tr2_close_comparing(tr2_comparing_t *comparing)
{
    if(!comparing) {
        return;
    }
    end_look(&comparing->look);
    tr2_walk_close(&comparing->walk);
    if(comparing->root >= 0) {
        close(comparing->root);
    }
    JSON_DECREF(comparing->jn_looked)
    JSON_DECREF(comparing->batch)
    JSON_DECREF(comparing->doubts)
    JSON_DECREF(comparing->different)
    GBMEM_FREE(comparing->look.bf)
    GBMEM_FREE(comparing)
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tr2_comparing_tree_is_at(tr2_comparing_t *comparing, json_int_t epoch, json_int_t round, BOOL all)
{
    comparing->at_epoch = epoch;
    comparing->at_round = round;
    comparing->has_all = all;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_ship_t tr2_comparing_step(tr2_comparing_t *comparing, int max_ms)
{
    uint64_t t_slice = start_msectimer((uint64_t)max_ms);
    while(1) {
        tr2_ship_t ret = comparing_unit(comparing);
        if(ret != TR2_SHIP_BUSY || test_msectimer(t_slice)) {
            return ret;
        }
    }
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_int_t tr2_comparing_wait_ms(tr2_comparing_t *comparing)
{
    json_t *jn_doubt = json_array_get(comparing->doubts, 0);
    if(!jn_doubt || comparing->asked || comparing->to_send) {
        return -1;
    }
    json_int_t left = number_of(jn_doubt, "t_again") - (json_int_t)time_in_milliseconds_monotonic();
    if(left <= 0 && !tree_has_round(comparing, number_of(jn_doubt, "epoch"), number_of(jn_doubt, "round"))) {
        return -1;      // a round comes, or its node says that there is none
    }
    return MAX(left, 0);
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_comparing_frame(tr2_comparing_t *comparing)
{
    if(!comparing->to_send) {
        return NULL;
    }
    comparing->to_send = FALSE;
    comparing->asked = TRUE;
    comparing->number++;
    json_t *jn_files = json_array();
    size_t idx; json_t *jn_looked;
    json_array_foreach(comparing->batch, idx, jn_looked) {
        json_array_append_new(jn_files, json_pack("[s, I]", text_of(jn_looked, "path"), number_of(jn_looked, "size")));
    }
    return json_pack("{s:s, s:I, s:o}",
        "cmd", "replica-check",
        "number", comparing->number,
        "files", jn_files
    );
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_comparing_answer(tr2_comparing_t *comparing, json_t *kw)
{
    if(!comparing->asked || number_of(kw, "number") != comparing->number) {
        return 0;       // of a frame that is asked for again
    }
    json_t *jn_said = json_object_get(kw, "files");
    json_t *jn_epoch = json_object_get(kw, "epoch");
    json_t *jn_round = json_object_get(kw, "round");
    if(!json_is_integer(jn_epoch) || !json_is_integer(jn_round) || !json_is_array(jn_said) ||
            json_array_size(jn_said) != json_array_size(comparing->batch)) {
        return -1;
    }
    size_t idx; json_t *jn_looked;
    json_array_foreach(comparing->batch, idx, jn_looked) {
        json_t *jn_line = json_array_get(jn_said, idx);
        json_t *jn_size = json_array_get(jn_line, 1);
        const char *there = json_string_value(json_array_get(jn_line, 2));
        json_t *jn_ctime = json_array_get(jn_line, 3);
        if(!json_is_integer(jn_size) || !json_is_integer(jn_ctime) || !there || strlen(there) >= sizeof(((look_t *)0)->text)) {
            return -1;
        }
        json_object_set(jn_looked, "size_there", jn_size);
        json_object_set(jn_looked, "ctime_there", jn_ctime);
        json_object_set_new(jn_looked, "there", json_string(there));
    }
    json_array_foreach(comparing->batch, idx, jn_looked) {
        compare(comparing, jn_looked, json_integer_value(jn_epoch), json_integer_value(jn_round));
    }
    comparing->asked = FALSE;
    json_array_clear(comparing->batch);
    comparing->batch_bytes = 0;
    comparing->batch_text = 0;
    return 1;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tr2_comparing_no_link(tr2_comparing_t *comparing)
{
    if(comparing->asked) {
        comparing->asked = FALSE;
        comparing->to_send = TRUE;
    }
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_comparing_report(tr2_comparing_t *comparing)
{
    json_t *jn_different = json_array();
    size_t idx; json_t *jn_path;
    json_array_foreach(comparing->different, idx, jn_path) {
        if(idx >= DIFFERENT_SAID) {
            break;
        }
        json_array_append(jn_different, jn_path);
    }
    return json_pack("{s:I, s:I, s:I, s:I, s:o, s:s}",
        "files", comparing->files,
        "bytes", comparing->bytes,
        "changing_files", comparing->changing,
        "different_files", (json_int_t)json_array_size(comparing->different),
        "different", jn_different,
        "cause", comparing->why
    );
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_comparing_different(tr2_comparing_t *comparing)
{
    return comparing->different;
}




                    /***************************
                     *      What a store lost
                     ***************************/




/***************************************************************************
 *  The rows of the two sides are of one record. The flags are in the high bits of
 *  t and tm, and they change in place
 ***************************************************************************/
PRIVATE BOOL is_same_row(int fd, int fd_now, json_int_t row)
{
    char bf[ROW_SIZE];
    char bf_now[ROW_SIZE];
    return (pread(fd, bf, ROW_SIZE, (off_t)(row*ROW_SIZE)) == ROW_SIZE &&
        pread(fd_now, bf_now, ROW_SIZE, (off_t)(row*ROW_SIZE)) == ROW_SIZE &&
        memcmp(bf + 3, bf_now + 3, 5) == 0 && memcmp(bf + 11, bf_now + 11, 5) == 0 &&
        memcmp(bf + 16, bf_now + 16, 16) == 0)? TRUE: FALSE;
}

/***************************************************************************
 *  Where the content of a row begins, and where it ends. -1: it cannot be read
 ***************************************************************************/
PRIVATE json_int_t row_content(int fd, json_int_t row, BOOL its_end)
{
    uint64_t fields[ROW_SIZE/sizeof(uint64_t)];
    if(pread(fd, fields, ROW_SIZE, (off_t)(row*ROW_SIZE)) != ROW_SIZE) {
        return -1;
    }
    return (json_int_t)(be64toh(fields[2]) + (its_end? be64toh(fields[3]): 0));
}

/***************************************************************************
 *  A .md2 that is not there now. A power cut takes one of the newest ones of its key: the one before it
 *  is the same in the two trees, and the store can write newer ones after it. A purge takes the oldest
 *  ones, and a key that was deleted and is made again has other rows
 ***************************************************************************/
PRIVATE BOOL is_lost_file(int tree, const char *rel, const char *path_now)
{
    char path[PATH_MAX];
    char before[NAME_MAX + 1] = "";
    snprintf(path, sizeof(path), "%s", path_now);
    char *name = strrchr(path, '/');
    const char *rel_name = strrchr(rel, '/');
    if(!name || !rel_name) {
        return FALSE;
    }
    *name++ = 0;
    DIR *dir = opendir(path);
    struct dirent *entry;
    while(dir && (entry = readdir(dir)) != NULL) {
        size_t len = strlen(entry->d_name);
        if(len > 4 && strcmp(entry->d_name + len - 4, ".md2") == 0 && strcmp(entry->d_name, name) < 0 &&
                strcmp(entry->d_name, before) > 0) {
            snprintf(before, sizeof(before), "%s", entry->d_name);
        }
    }
    if(dir) {
        closedir(dir);
    }
    if(!before[0]) {
        return FALSE;
    }

    char rel_before[PATH_MAX];
    struct stat st;
    BOOL same = FALSE;
    snprintf(rel_before, sizeof(rel_before), "%.*s%s", (int)(rel_name + 1 - rel), rel, before);
    if(strlen(rel_before) != (size_t)(rel_name + 1 - rel) + strlen(before) ||
            snprintf(path, sizeof(path), "%.*s%s", (int)(strrchr(path_now, '/') + 1 - path_now), path_now, before) >=
                (int)sizeof(path)) {
        return FALSE;
    }
    int fd = tr2_open_inside(tree, rel_before, &st);
    int fd_now = fd < 0? -1: open(path, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if(fd_now >= 0) {
        same = is_same_row(fd, fd_now, 0);
        close(fd_now);
    }
    if(fd >= 0) {
        close(fd);
    }
    return same;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_int_t tr2_count_undone(int tree, const char *rel, const char *path_now, json_int_t *bytes)
{
    struct stat st;
    struct stat st_now = {0};       // with no rows, if it is not there
    json_int_t undone = 0;
    *bytes = 0;
    int fd_now = open(path_now, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if(fd_now < 0) {
        if(errno != ENOENT && errno != ENOTDIR && errno != ELOOP) {
            return -1;
        }
        if(!is_lost_file(tree, rel, path_now)) {
            return 0;
        }
    }
    int fd = tr2_open_inside(tree, rel, &st);
    if(fd < 0 || (fd_now >= 0 && fstat(fd_now, &st_now) < 0)) {
        int err = errno;
        if(fd >= 0) {
            close(fd);
        }
        if(fd_now >= 0) {
            close(fd_now);
        }
        errno = err;
        return -1;
    }
    json_int_t rows = (json_int_t)st.st_size/ROW_SIZE;
    json_int_t rows_now = S_ISREG(st_now.st_mode)? (json_int_t)st_now.st_size/ROW_SIZE: 0;
    if((st.st_ino != st_now.st_ino || st.st_dev != st_now.st_dev) && rows > 0) {
        json_int_t same = 0;                        // the rows before it are the same
        json_int_t other = MIN(rows, rows_now);     // this one, and what is after it, is not
        if(other > 0 && is_same_row(fd, fd_now, other - 1)) {
            same = other;
        }
        while(same < other) {
            json_int_t row = same + (other - same)/2;
            if(is_same_row(fd, fd_now, row)) {
                same = row + 1;
            } else {
                other = row;
            }
        }
        if(same > 0 || rows_now == 0) {     // with another first row, it is another key with its name
            undone = rows - same;
        }
        if(undone > 0) {
            *bytes = MAX(row_content(fd, rows - 1, TRUE) - row_content(fd, same, FALSE), 0);
        }
    }
    close(fd);
    if(fd_now >= 0) {
        close(fd_now);
    }
    return undone;
}




                    /***************************
                     *      The node of the store
                     ***************************/




/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_answering_t *tr2_open_answering(hgobj gobj, int store, json_t *kw)
{
    char rel[PATH_MAX];
    json_t *jn_number = json_object_get(kw, "number");
    json_t *jn_files = json_object_get(kw, "files");
    if(!json_is_integer(jn_number) || !json_is_array(jn_files) || json_array_size(jn_files) > MAX_ASKED_FILES) {
        return NULL;
    }
    json_int_t bytes = 0;
    size_t idx; json_t *jn_line;
    json_array_foreach(jn_files, idx, jn_line) {
        const char *path = json_string_value(json_array_get(jn_line, 0));
        json_t *jn_size = json_array_get(jn_line, 1);
        if(!path || !json_is_integer(jn_size) || json_integer_value(jn_size) < 0 || !take_path(path, rel, sizeof(rel)) ||
                bytes >= MAX_ASKED_BYTES) {
            return NULL;
        }
        bytes += MIN(json_integer_value(jn_size), MAX_ASKED_BYTES);
    }
    tr2_answering_t *answering = GBMEM_MALLOC(sizeof(tr2_answering_t));
    if(!answering) {
        return NULL;    // Error already logged
    }
    answering->gobj = gobj;
    answering->store = store;
    answering->number = json_integer_value(jn_number);
    answering->jn_asked = json_incref(jn_files);
    answering->jn_said = json_array();
    answering->look.fd = -1;
    answering->look.bf = GBMEM_MALLOC(COPY_IO_SIZE);
    if(!answering->look.bf) {
        tr2_close_answering(answering);
        return NULL;    // Error already logged
    }
    return answering;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tr2_close_answering(tr2_answering_t *answering)
{
    if(!answering) {
        return;
    }
    end_look(&answering->look);
    JSON_DECREF(answering->jn_asked)
    JSON_DECREF(answering->jn_said)
    GBMEM_FREE(answering->look.bf)
    GBMEM_FREE(answering)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t answering_unit(tr2_answering_t *answering)
{
    json_t *jn_line = json_array_get(answering->jn_asked, answering->idx);
    if(!jn_line) {
        return TR2_SHIP_DONE;
    }
    const char *path = json_string_value(json_array_get(jn_line, 0));
    look_result_t result = answering->look_on?
        go_on_with_look(answering->gobj, &answering->look, path):
        begin_look(answering->gobj, &answering->look, answering->store, path,
            json_integer_value(json_array_get(jn_line, 1)));
    answering->look_on = result == LOOK_ON? TRUE: FALSE;
    if(result != LOOK_ON) {
        json_array_append_new(answering->jn_said, json_pack("[s, I, s, I]",
            path, answering->look.file_size, result == LOOK_OVER? answering->look.text: "", answering->look.ctime));
        answering->idx++;
    }
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_ship_t tr2_answering_step(tr2_answering_t *answering, int max_ms)
{
    uint64_t t_slice = start_msectimer((uint64_t)max_ms);
    while(1) {
        tr2_ship_t ret = answering_unit(answering);
        if(ret != TR2_SHIP_BUSY || test_msectimer(t_slice)) {
            return ret;
        }
    }
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_answering_frame(tr2_answering_t *answering)
{
    return json_pack("{s:s, s:I, s:O}",
        "cmd", "replica-checked",
        "number", answering->number,
        "files", answering->jn_said
    );
}
