/****************************************************************************
 *          tr2_ship.c
 *
 *          The shipping of a copy of a store to another machine: the files of
 *          each side. See tr2_ship.h, and DESIGN-store-copy.md, section 7.
 *
 *          The keeper asks and the node of the store obeys, so none of them
 *          has the list of the copy in memory: both read it forward.
 *
 *          What the keeper has in the disk of a copy that arrives:
 *
 *              <node>/<database>/store.json        of which store are its copies
 *              <node>/<database>/.part-<copy_id>/  it arrives
 *                      arriving.json               its manifest, to list it
 *                      files.jsonl                 the list
 *                      store/                      the files
 *              <node>/<database>/<copy_id>/        it is whole, with
 *                      manifest.json, arrival.json, and check.json if it
 *                      was read again
 *
 *          A file is whole and in the disk when its mtime is the one of the
 *          list: the mtime is set after its fsync. Its sha256 is in an extended
 *          attribute (user.sha256), so the links to it have it too. Only a file
 *          with both is linked in another copy. A large file that was cut goes on
 *          from where it was, if its bytes are the ones of the node.
 *
 *          The job of the keeper:
 *
 *              LIST        the list has to come, or the one that is here is read
 *                          to know if it is that one
 *              LINK        a first read of the list: the directories, the links
 *                          to the files that other copies have, and the bytes
 *                          that are to come. With no room for them, it ends
 *              ASK         a second read: what is not here is asked for. A file that
 *                          grew, or that was cut: only its tail, after the
 *                          bytes that are here are hashed (PREPARE)
 *              SYNC        the directories and the manifest go to the disk
 *              NAME        and it is a copy, that goes to the disk too
 *              RETIRE      the copies too many, and the ones that never ended
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#include <linux/fs.h>       // FICLONE

#include <gobj.h>
#include <helpers.h>
#include <kwid.h>

#include "timeranger2.h"
#include "tr2_copy.h"
#include "tr2_sync.h"
#include "tr2_ship.h"
#include "tr2_ship_base.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define PART_PREFIX         ".part-"
#define ARRIVING_FILE       "arriving.json"     // what its node said, while it arrives
#define ARRIVAL_FILE        "arrival.json"
#define CHECK_FILE          "check.json"
#define SHA_ATTR            "user.sha256"

#define LINES_IN_A_UNIT     200         // read to reach the one asked for
#define MAX_WANTS           10000       // that the keeper can have waiting here
#define MAX_ASKED           1000        // files asked for and not received
#define MAX_RANGES          200         // in one frame
#define MAX_DIRS            5000        // to sync, in memory
#define TAIL_MIN            (64*1024)   // a file shorter than this comes whole again
#define DAMAGED_SAID        20
#define MAX_PARTS           3           // copies of a source that did not end, over the one that arrives
#define MAX_COPIES_A_DAY    50          // of a source: the recent ones stay, and each new one reads them

/***************************************************************
 *              Structures
 ***************************************************************/
struct tr2_outgoing_s {
    hgobj gobj;
    char path[PATH_MAX];        // the directory of the copy
    int tree;                   // the directory where its files are, open
    BOOL can_change;            // its files are not of the copy
    tr2_open_file_t open_file;  // of the base of a replica. NULL: it is a copy
    void *user_data;
    json_t *jn_manifest;
    char name[NAME_MAX + 1];    // of its copies in the keeper
    json_int_t list_size;
    char list_sha256[SHA256_HEX_LEN + 1];   // "": not known yet

    FILE *list;
    char *line;                 // gbmem, COPY_LINE_SIZE
    json_int_t line_no;         // the last one read
    json_t *wants;              // [[from, to]] and [{line, have, have_sha256}]

    /*
     *  The file in hand
     */
    int fd;                     // -1: none
    char rel[PATH_MAX];
    json_int_t file_line;
    json_int_t file_size;
    json_int_t file_mtime;
    json_int_t file_ino;        // of a base
    json_int_t file_born;
    json_int_t line_in_hand;    // the line that the four are of, 0: none
    BOOL was_cut;               // the file got shorter while it was read
    BOOL gone;                  // the file is not in the store any more
    json_int_t offset;
    json_int_t have;            // the bytes to hash before the first part, 0: none
    char have_sha256[SHA256_HEX_LEN + 1];
    sha256_ctx_t hash;

    char why[TR2_SHIP_WHY_SIZE];
};

/*
 *  A file asked for. They come in this order.
 */
typedef struct asked_s {
    struct asked_s *next;
    json_int_t line;
    json_int_t size;
    json_int_t mtime;
    json_int_t have;            // the bytes of the old file that it begins with
    json_int_t offset;          // what it has now
    sha256_ctx_t hash;          // of these bytes
    char rel[];                 // from the tree. "": the list
} asked_t;

typedef enum {
    ARRIVE_LIST = 0,
    ARRIVE_LIST_WAIT,
    ARRIVE_FREE_ROOM,
    ARRIVE_LINK,
    ARRIVE_ASK,
    ARRIVE_PREPARE,
    ARRIVE_SYNC,
    ARRIVE_SYNC_WAIT,
    ARRIVE_NAME,
    ARRIVE_NAME_WAIT,
    ARRIVE_RETIRE,
    ARRIVE_CLEAN,
    ARRIVE_DONE,
    ARRIVE_FAILED
} arrive_state_t;

struct tr2_arriving_s {
    hgobj gobj;
    tr2_arriving_cfg_t cfg;
    char base[PATH_MAX];        // <node>/<name>
    char part[PATH_MAX];        // <base>/.part-<copy_id>
    char tree[PATH_MAX];        // <part>/store
    char copy[NAME_MAX + 32];   // <name>/<copy_id>
    char copy_id[32];
    char node_uuid[NAME_MAX];
    json_t *jn_manifest;
    json_int_t list_size;
    char list_sha256[SHA256_HEX_LEN + 1];

    arrive_state_t state;
    arrive_state_t after_room;  // what goes on when ARRIVE_FREE_ROOM ends
    BOOL freed;                 // the copies that did not end went, to have room
    json_t *olds;               // the trees to link from
    FILE *list;
    char *line;                 // gbmem, COPY_LINE_SIZE
    char *bf;                   // gbmem, COPY_IO_SIZE
    json_int_t line_no;
    sha256_ctx_t list_hash;

    /*
     *  What is asked for
     */
    asked_t *asked;             // the first one is arriving
    asked_t *asked_last;
    int n_asked;
    json_int_t asked_bytes;
    int out;                    // the file of the first one, -1: not open
    json_t *wants;              // the frames to send

    /*
     *  PREPARE: the start of a file that grew
     */
    asked_t *prepared;
    char old_path[PATH_MAX];
    char old_sha256[SHA256_HEX_LEN + 1];
    int prepare_in;
    int prepare_out;            // -1: the bytes are in the file already, it was cut
    BOOL cloned;

    /*
     *  What goes to the disk
     */
    tr2_sync_t *sync;           // of the files that arrived
    BOOL sync_on;
    BOOL sync_over;
    int sync_result;
    json_t *to_mark;            // {path: mtime}, whole and not synced. true: a directory
    json_t *marking;            // the ones of the sync that is on
    json_int_t to_mark_bytes;
    json_int_t marking_bytes;
    json_t *dirs;               // {path: true}, to sync at the end, or when they are many
    char last_dir[PATH_MAX];

    tree_walk_t walk;           // of CLEAN and FREE_ROOM

    json_int_t list_files;      // what the list has
    json_int_t list_bytes;
    json_int_t bytes_to_come;
    json_int_t files_here;
    json_int_t bytes_here;
    json_int_t bytes_new;       // came by the network

    BOOL linked;                // the list was read: the files of other copies are in this one
    BOOL own_fault;
    BOOL no_space;
    char why[TR2_SHIP_WHY_SIZE];
};

struct tr2_removal_s {
    hgobj gobj;
    char base[PATH_MAX];
    tree_walk_t walk;
};

struct tr2_check_s {
    hgobj gobj;
    char path[PATH_MAX];
    char tree[PATH_MAX];
    FILE *list;                 // NULL: it is not there
    BOOL list_read;             // it is the one that arrived
    json_int_t files;           // read of the list
    json_int_t bytes;
    char *line;
    char *bf;
    int fd;
    char rel[PATH_MAX];
    json_int_t left;
    sha256_ctx_t hash;
    char sha256[SHA256_HEX_LEN + 1];
    json_t *jn_damaged;
    json_int_t damaged_files;
    json_int_t checked_t;       // 0: it goes on
};




                    /***************************
                     *      Tools
                     ***************************/




/***************************************************************************
 *  See tr2_ship_base.h
 ***************************************************************************/
PUBLIC void tr2_say(char *bf, size_t size, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int len = vsnprintf(bf, size, format, ap);
    va_end(ap);
    if(len >= (int)size) {
        len = (int)size - 1;
        while(len > 0 && ((unsigned char)bf[len - 1] & 0xC0) == 0x80) {
            len--;
        }
        bf[len > 0? len - 1: 0] = 0;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL tr2_is_sha256(const char *text)
{
    return (text && strlen(text) == SHA256_HEX_LEN &&
        strspn(text, "0123456789abcdef") == SHA256_HEX_LEN)? TRUE: FALSE;
}

/***************************************************************************
 *  The sha256 that a kept file had when it arrived. FALSE: it has none
 ***************************************************************************/
PRIVATE BOOL read_sha256(const char *path, char sha256[SHA256_HEX_LEN + 1])
{
    ssize_t size = lgetxattr(path, SHA_ATTR, sha256, SHA256_HEX_LEN + 1);
    if(size != SHA256_HEX_LEN) {
        return FALSE;
    }
    sha256[SHA256_HEX_LEN] = 0;
    return tr2_is_sha256(sha256);
}

/***************************************************************************
 *  Is the whole copy `copy_id` the one of that list? Its name is a second, and two
 *  copies of one second can be of different files (a clock that was set back). A copy with
 *  no sha256 of its list is: one put there by hand, or one whose list a check found damaged
 ***************************************************************************/
PRIVATE BOOL is_kept_with_list(const char *base, const char *copy_id, const char *list_sha256)
{
    char copy_path[PATH_MAX];
    char path[PATH_MAX];
    char sha256[SHA256_HEX_LEN + 1];
    if(tr2_join_path(copy_path, sizeof(copy_path), base, copy_id) < 0 ||
            tr2_join_path(path, sizeof(path), copy_path, COPY_LIST) < 0 || !read_sha256(path, sha256)) {
        return TRUE;
    }
    return strcmp(sha256, list_sha256) == 0? TRUE: FALSE;
}

/***************************************************************************
 *  The hash of the bytes until now: the context goes on
 ***************************************************************************/
PRIVATE void sha256_so_far(const sha256_ctx_t *ctx, char hex[SHA256_HEX_LEN + 1])
{
    sha256_ctx_t copy = *ctx;
    sha256_final_hex(&copy, hex, SHA256_HEX_LEN + 1);
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC BOOL tr2_is_no_space(int err)
{
    return (err == ENOSPC || err == EDQUOT)? TRUE: FALSE;
}

/***************************************************************************
 *  A name that is one directory, and not a hidden one
 ***************************************************************************/
PUBLIC BOOL tr2_is_plain_name(const char *name)
{
    return (!empty_string(name) && name[0] != '.' && !strchr(name, '/') && strlen(name) < NAME_MAX)?
        TRUE: FALSE;
}

/***************************************************************************
 *  See tr2_ship_base.h
 ***************************************************************************/
PUBLIC int tr2_look_at_room(const char *path, json_int_t bytes, json_int_t files, double percent)
{
    struct statvfs vfs;
    if(statvfs(path, &vfs) < 0) {
        return -1;
    }
    double total = (double)vfs.f_blocks*(double)vfs.f_frsize;
    double left = (double)vfs.f_bavail*(double)vfs.f_frsize - (double)bytes;
    if(left < 0 || left*100 < total*percent) {
        return 0;
    }
    // some filesystems have no number of inodes, and say 0
    double inodes = (double)vfs.f_favail - (double)files;
    return (vfs.f_files > 0 && (inodes < 0 || inodes*100 < (double)vfs.f_files*percent))? 0: 1;
}

/***************************************************************************
 *  A json file in the place of the one of before, that stays when this one
 *  cannot be written. Return 0, or -1 with errno
 ***************************************************************************/
PRIVATE int replace_json_file(const char *directory, const char *name, json_t *jn, BOOL sync)   // jn not owned
{
    char path[PATH_MAX];
    char new_path[PATH_MAX];
    char new_name[NAME_MAX + 1];
    snprintf(new_name, sizeof(new_name), "%s.new", name);
    if(tr2_join_path(path, sizeof(path), directory, name) < 0 ||
            tr2_join_path(new_path, sizeof(new_path), directory, new_name) < 0) {
        return -1;
    }
    unlink(new_path);
    return (tr2_write_json_file(new_path, jn, KEPT_MODE_FILE, sync) < 0 || rename(new_path, path) < 0)? -1: 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int tr2_write_all(int fd, const char *bf, size_t size, off_t offset)
{
    while(size > 0) {
        ssize_t put = pwrite(fd, bf, size, offset);
        if(put < 0 && errno == EINTR) {
            continue;
        }
        if(put <= 0) {
            return -1;
        }
        bf += put;
        size -= (size_t)put;
        offset += put;
    }
    return 0;
}




                    /***************************
                     *      The node of the store
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t outgoing_failed(tr2_outgoing_t *out, const char *msg, const char *path, int err)
{
    /*
     *  copies_kept or delete-copy take a copy out while it is on its way
     */
    char manifest_path[PATH_MAX];
    struct stat st;
    if(tr2_join_path(manifest_path, sizeof(manifest_path), out->path, COPY_MANIFEST) == 0 &&
            lstat(manifest_path, &st) < 0 && errno == ENOENT) {
        return TR2_SHIP_GONE;
    }
    tr2_say_why(out->why, "%s: '%s'%s%s", msg, path, err? ": ": "", err? strerror(err): "");
    return TR2_SHIP_FAILED;
}

/***************************************************************************
 *  The file in hand is not the one of its list any more
 ***************************************************************************/
PRIVATE tr2_ship_t outgoing_changed(tr2_outgoing_t *out)
{
    tr2_say_why(out->why, "%s", out->rel);
    return TR2_SHIP_CHANGED;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_newest_copy(const char *base)
{
    char dir[PATH_MAX];
    char path[PATH_MAX];
    json_t *jn_manifest = NULL;
    json_t *jn_names = tr2_list_copy_names(base);
    for(size_t i = json_array_size(jn_names); !jn_manifest && i > 0; i--) {
        const char *name = json_string_value(json_array_get(jn_names, i - 1));
        if(tr2_is_copy(base, name) && tr2_join_path(dir, sizeof(dir), base, name) == 0 &&
                tr2_join_path(path, sizeof(path), dir, COPY_MANIFEST) == 0) {
            jn_manifest = tr2_read_json_file(path);
        }
    }
    JSON_DECREF(jn_names)
    return jn_manifest;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_outgoing_t *tr2_open_outgoing(hgobj gobj, const char *copy_path, const char *name, const char *tree)
{
    tr2_outgoing_t *out = GBMEM_MALLOC(sizeof(tr2_outgoing_t));
    char *line = GBMEM_MALLOC(COPY_LINE_SIZE);
    json_t *wants = json_array();
    char path[PATH_MAX];
    const char *cause = "no memory";
    int err = 0;
    if(out) {
        out->tree = -1;
        out->fd = -1;
    }
    if(out && line && wants) {
        out->gobj = gobj;
        out->line = line;
        out->wants = wants;
        out->can_change = tree? TRUE: FALSE;
        cause = "path too long";
        if(snprintf(out->path, sizeof(out->path), "%s", copy_path) < (int)sizeof(out->path) &&
                tr2_join_path(path, sizeof(path), copy_path, COPY_TREE) == 0) {
            cause = "its files cannot be opened";
            out->tree = open(tree? tree: path, O_PATH|O_DIRECTORY|O_CLOEXEC|(tree? 0: O_NOFOLLOW));
            err = errno;
        }
        if(out->tree >= 0 && tr2_join_path(path, sizeof(path), copy_path, COPY_MANIFEST) == 0) {
            cause = "no manifest";
            err = 0;
            out->jn_manifest = tr2_read_json_file(path);
            const char *copy_id = json_string_value(json_object_get(out->jn_manifest, "copy_id"));
            if(empty_string(name)) {
                name = json_string_value(json_object_get(out->jn_manifest, "database"));
            }
            if(copy_id && tr2_is_copy_id(copy_id) && tr2_is_plain_name(name) &&
                    tr2_join_path(path, sizeof(path), copy_path, COPY_LIST) == 0) {
                snprintf(out->name, sizeof(out->name), "%s", name);
                cause = "no list";
                struct stat st;
                int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
                err = errno;
                out->list = fd >= 0? fdopen(fd, "r"): NULL;
                if(out->list && fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
                    out->list_size = (json_int_t)st.st_size;
                    sha256_init(&out->hash);
                    return out;
                }
                if(fd >= 0 && !out->list) {
                    close(fd);
                }
            }
        }
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "Cannot send the copy of a store, it cannot be read",
        "path",         "%s", copy_path,
        "cause",        "%s", cause,
        "errno",        "%d", err,
        "serrno",       "%s", err? strerror(err): "",
        NULL
    );
    if(out) {
        out->line = line;
        out->wants = wants;
        tr2_close_outgoing(out);
    } else {
        GBMEM_FREE(line)
        JSON_DECREF(wants)
    }
    return NULL;
}

/***************************************************************************
 *  See tr2_ship_base.h
 ***************************************************************************/
PUBLIC tr2_outgoing_t *tr2_open_outgoing_base(
    hgobj gobj,
    const char *epoch_path,
    const char *name,
    json_t *jn_manifest,
    tr2_open_file_t open_file,
    void *user_data
)
{
    char path[PATH_MAX];
    struct stat st;
    tr2_outgoing_t *out = GBMEM_MALLOC(sizeof(tr2_outgoing_t));
    if(!out) {
        JSON_DECREF(jn_manifest)
        return NULL;    // Error already logged
    }
    out->gobj = gobj;
    out->tree = -1;
    out->fd = -1;
    out->jn_manifest = jn_manifest;
    out->open_file = open_file;
    out->user_data = user_data;
    out->line = GBMEM_MALLOC(COPY_LINE_SIZE);
    out->wants = json_array();
    snprintf(out->path, sizeof(out->path), "%s", epoch_path);
    snprintf(out->name, sizeof(out->name), "%s", name);
    sha256_init(&out->hash);
    int fd = tr2_join_path(path, sizeof(path), epoch_path, COPY_LIST) < 0? -1:
        open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    out->list = fd >= 0? fdopen(fd, "r"): NULL;
    if(!out->line || !out->wants || !out->list || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot send the base of a replica, the list of its files cannot be read",
            "path",         "%s", epoch_path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        if(fd >= 0 && !out->list) {
            close(fd);
        }
        tr2_close_outgoing(out);
        return NULL;
    }
    out->list_size = (json_int_t)st.st_size;
    return out;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_close_outgoing(tr2_outgoing_t *out)
{
    if(!out) {
        return;
    }
    if(out->fd >= 0) {
        close(out->fd);
    }
    if(out->tree >= 0) {
        close(out->tree);
    }
    if(out->list) {
        fclose(out->list);
    }
    JSON_DECREF(out->wants)
    JSON_DECREF(out->jn_manifest)
    GBMEM_FREE(out->line)
    GBMEM_FREE(out)
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC const char *tr2_outgoing_why(tr2_outgoing_t *out)
{
    return out->why;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_ship_t tr2_outgoing_step(tr2_outgoing_t *out, int max_ms)
{
    uint64_t t_slice = start_msectimer((uint64_t)max_ms);
    while(!out->list_sha256[0]) {
        size_t got = fread(out->line, 1, COPY_LINE_SIZE, out->list);
        if(got > 0) {
            sha256_update(&out->hash, out->line, got);
            out->offset += (json_int_t)got;
        } else {
            if(ferror(out->list) || out->offset != out->list_size) {
                return outgoing_failed(out, "the list of the copy cannot be read", COPY_LIST, ferror(out->list)? errno: 0);
            }
            sha256_final_hex(&out->hash, out->list_sha256, sizeof(out->list_sha256));
            rewind(out->list);
            out->offset = 0;
            break;
        }
        if(test_msectimer(t_slice)) {
            return TR2_SHIP_BUSY;
        }
    }
    return TR2_SHIP_IDLE;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_outgoing_begin(tr2_outgoing_t *out)
{
    return json_pack("{s:o, s:O, s:I, s:s}",
        "copy", json_sprintf("%s/%s",
            out->name,
            json_string_value(json_object_get(out->jn_manifest, "copy_id"))
        ),
        "manifest", out->jn_manifest,
        "list_size", out->list_size,
        "list_sha256", out->list_sha256
    );
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_outgoing_want(tr2_outgoing_t *out, json_t *kw)
{
    json_t *jn_lines = json_object_get(kw, "lines");
    if(json_is_array(jn_lines)) {
        size_t idx; json_t *jn_range;
        json_array_foreach(jn_lines, idx, jn_range) {
            json_t *jn_from = json_array_get(jn_range, 0);
            json_t *jn_to = json_array_get(jn_range, 1);
            if(!json_is_integer(jn_from) || !json_is_integer(jn_to) || json_integer_value(jn_from) < 0 ||
                    json_integer_value(jn_to) < json_integer_value(jn_from) ||
                    json_array_size(out->wants) >= MAX_WANTS) {
                return -1;
            }
            json_array_append_new(out->wants, json_pack("[I, I]",
                json_integer_value(jn_from), json_integer_value(jn_to)));
        }
        return 0;
    }

    json_t *jn_line = json_object_get(kw, "line");
    json_t *jn_have = json_object_get(kw, "have");
    const char *have_sha256 = json_string_value(json_object_get(kw, "have_sha256"));
    if(!json_is_integer(jn_line) || json_integer_value(jn_line) <= 0 ||
            !json_is_integer(jn_have) || json_integer_value(jn_have) <= 0 ||
            !tr2_is_sha256(have_sha256) || json_array_size(out->wants) >= MAX_WANTS) {
        return -1;
    }
    json_array_append_new(out->wants, json_pack("{s:I, s:I, s:s}",
        "line", json_integer_value(jn_line),
        "have", json_integer_value(jn_have),
        "have_sha256", have_sha256
    ));
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL is_file_of_list(const tr2_outgoing_t *out, const struct stat *st)
{
    if(!S_ISREG(st->st_mode)) {
        return FALSE;
    }
    if(out->can_change) {
        return ((json_int_t)st->st_size == out->file_size && tr2_mtime_of(st) == out->file_mtime)? TRUE: FALSE;
    }
    return (json_int_t)st->st_size >= out->file_size? TRUE: FALSE;
}

/***************************************************************************
 *  The first line that is wanted goes to who asked for it
 ***************************************************************************/
PRIVATE void take_want(tr2_outgoing_t *out, json_t *jn_want, json_int_t line)
{
    if(!json_is_array(jn_want)) {
        json_int_t have = json_integer_value(json_object_get(jn_want, "have"));
        if(have < out->file_size) {
            out->have = have;
            snprintf(out->have_sha256, sizeof(out->have_sha256), "%s",
                json_string_value(json_object_get(jn_want, "have_sha256")));
        }
        json_array_remove(out->wants, 0);
    } else if(line >= json_integer_value(json_array_get(jn_want, 1))) {
        json_array_remove(out->wants, 0);
    } else {
        json_array_set_new(jn_want, 0, json_integer(line + 1));
    }
}

/***************************************************************************
 *  Open the file of the next line asked for. BUSY: it is open, or the list
 *  is being read to reach it, or it is gone
 ***************************************************************************/
PRIVATE tr2_ship_t open_wanted_file(tr2_outgoing_t *out)
{
    json_t *jn_want = json_array_get(out->wants, 0);
    if(!jn_want) {
        return TR2_SHIP_IDLE;
    }
    BOOL is_range = json_is_array(jn_want);
    json_int_t line = json_integer_value(is_range?
        json_array_get(jn_want, 0): json_object_get(jn_want, "line"));

    if(line == 0) {
        snprintf(out->rel, sizeof(out->rel), COPY_LIST);
        out->file_size = out->list_size;
        out->file_mtime = 0;
        out->line_in_hand = 0;
    } else if(out->line_in_hand != line) {
        if(out->line_no >= line) {
            rewind(out->list);
            out->line_no = 0;
        }
        for(int i = 0; i < LINES_IN_A_UNIT && out->line_no < line; i++) {
            json_t *jn_line = NULL;
            const char *name = NULL;
            int ret = tr2_read_list_line(out->list, out->line, &jn_line, &name, &out->file_size, &out->file_mtime);
            if(ret <= 0) {
                return outgoing_failed(out, ret < 0? "the list of the copy is damaged":
                    "the keeper asks for a line that the list does not have", COPY_LIST, 0);
            }
            out->line_no++;
            if(out->line_no == line) {
                size_t len = strlen(name);
                if(name[len - 1] == '/' || len >= sizeof(out->rel) || !tr2_path_is_inside(name)) {
                    tr2_say_why(out->why, "the keeper asks for a line that is not a file: %lld", (long long)line);
                    JSON_DECREF(jn_line)
                    return TR2_SHIP_FAILED;
                }
                snprintf(out->rel, sizeof(out->rel), "%s", name);
                out->file_ino = json_integer_value(json_array_get(jn_line, 3));
                out->file_born = json_integer_value(json_array_get(jn_line, 4));
                out->line_in_hand = line;
            }
            JSON_DECREF(jn_line)
        }
        if(out->line_no < line) {
            return TR2_SHIP_BUSY;
        }
    }

    out->file_line = line;
    if(out->open_file && line > 0) {
        switch(out->open_file(out->user_data, out->rel, out->file_ino, out->file_born, out->file_size, &out->fd)) {
            case TR2_FILE_OPEN:
                break;
            case TR2_FILE_GONE:
                out->gone = TRUE;
                break;
            case TR2_FILE_WAIT:
                return TR2_SHIP_IDLE;
            case TR2_FILE_FAILED:
            default:
                tr2_say_why(out->why, "a file of the store cannot be read: '%s'", out->rel);
                return TR2_SHIP_FAILED;     // Error already logged
        }
        out->offset = 0;
        out->have = 0;
        sha256_init(&out->hash);
        take_want(out, jn_want, line);
        return TR2_SHIP_BUSY;
    }

    /*
     *  Nothing is read of what is not the file of the list. A file of a store
     *  can grow after its copy, a link of it: its first bytes are the ones
     */
    struct stat st;
    if(line == 0) {
        out->fd = fcntl(fileno(out->list), F_DUPFD_CLOEXEC, 0);     // the one whose hash was said
    } else {
        out->fd = tr2_open_inside(out->tree, out->rel, &st);
    }
    if(out->fd < 0) {
        if(out->can_change && line > 0 && (errno == ENOENT || errno == ENOTDIR || errno == ELOOP)) {
            return outgoing_changed(out);
        }
        return outgoing_failed(out, "a file of the copy cannot be opened", out->rel, errno);
    }
    if(line > 0 && !is_file_of_list(out, &st)) {
        close(out->fd);
        out->fd = -1;
        return out->can_change? outgoing_changed(out):
            outgoing_failed(out, "a file of the copy is not the one of its list", out->rel, 0);
    }
    out->offset = 0;
    out->have = 0;
    sha256_init(&out->hash);
    take_want(out, jn_want, line);
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_ship_t tr2_outgoing_read(
    tr2_outgoing_t *out,
    char *bf,
    size_t bfsize,
    int max_ms,
    tr2_chunk_t *chunk
)
{
    uint64_t t_slice = start_msectimer((uint64_t)max_ms);
    chunk->gone = FALSE;
    while(1) {
        if(out->was_cut) {
            if(out->fd >= 0) {
                close(out->fd);
                out->fd = -1;
            }
            int fd;
            switch(out->open_file(out->user_data, out->rel, out->file_ino, out->file_born, LLONG_MAX, &fd)) {
                case TR2_FILE_GONE:
                    out->was_cut = FALSE;
                    out->gone = TRUE;
                    break;
                case TR2_FILE_WAIT:
                    return TR2_SHIP_IDLE;
                case TR2_FILE_OPEN:
                case TR2_FILE_FAILED:
                default:
                    tr2_say_why(out->why, "a file of the store was cut, and it cannot be known when: '%s'", out->rel);
                    return TR2_SHIP_FAILED;     // Error already logged
            }
        }
        if(out->gone) {
            out->gone = FALSE;
            chunk->line = out->file_line;
            chunk->offset = out->offset;
            chunk->size = 0;
            chunk->last = TRUE;
            chunk->gone = TRUE;
            chunk->sha256[0] = 0;
            return TR2_SHIP_CHUNK;
        }
        if(out->fd < 0) {
            tr2_ship_t ret = open_wanted_file(out);
            if(ret != TR2_SHIP_BUSY) {
                return ret;
            }
            if(out->fd >= 0 || out->gone) {
                continue;
            }
        } else {
            json_int_t end = out->have > 0? out->have: out->file_size;
            json_int_t left = end - out->offset;
            ssize_t got = 0;
            if(left > 0) {
                got = pread(out->fd, bf, (json_int_t)bfsize < left? bfsize: (size_t)left, (off_t)out->offset);
                if(got < 0 && errno == EINTR) {
                    continue;
                }
                if(got == 0 && out->open_file && out->file_line > 0) {
                    out->was_cut = TRUE;    // a later round has it whole, or says that it is not there
                    continue;
                }
                if(got <= 0) {
                    if(got == 0 && out->can_change && out->file_line > 0) {
                        return outgoing_changed(out);
                    }
                    return outgoing_failed(out, got < 0? "a file of the copy cannot be read":
                        "a file of the copy is shorter than its list says", out->rel, got < 0? errno: 0);
                }
                sha256_update(&out->hash, bf, (size_t)got);
            }
            if(out->have > 0) {
                /*
                 *  The bytes that the keeper says it has: with the same hash,
                 *  the file goes from there
                 */
                out->offset += got;
                if(out->offset == out->have) {
                    char hex[SHA256_HEX_LEN + 1];
                    sha256_so_far(&out->hash, hex);
                    if(strcmp(hex, out->have_sha256) != 0) {
                        out->offset = 0;
                        sha256_init(&out->hash);
                    }
                    out->have = 0;
                }
            } else {
                chunk->line = out->file_line;
                chunk->offset = out->offset;
                chunk->size = (size_t)got;
                out->offset += got;
                chunk->last = out->offset >= out->file_size? TRUE: FALSE;
                chunk->sha256[0] = 0;
                if(chunk->last) {
                    struct stat st;
                    if(out->can_change && out->file_line > 0 &&
                            (fstat(out->fd, &st) < 0 || !is_file_of_list(out, &st))) {
                        return outgoing_changed(out);
                    }
                    sha256_final_hex(&out->hash, chunk->sha256, sizeof(chunk->sha256));
                    close(out->fd);
                    out->fd = -1;
                }
                return TR2_SHIP_CHUNK;
            }
        }
        if(test_msectimer(t_slice)) {
            return TR2_SHIP_BUSY;
        }
    }
}




                    /***************************
                     *      The keeper
                     ***************************/




/***************************************************************************
 *  Return FAILED, always. The peer is the cause with `err` 0, and with the
 *  errors of its names: a file and a directory with the same one, one too long
 ***************************************************************************/
PRIVATE tr2_ship_t arriving_failed(tr2_arriving_t *arriving, const char *msg, const char *path, int err)
{
    BOOL own_fault = (err && err != ENOTDIR && err != EISDIR && err != ENAMETOOLONG)? TRUE: FALSE;
    if(!own_fault && arriving->state == ARRIVE_LINK) {
        /*
         *  What the list says is bad: it does not keep its disk
         */
        char list_path[PATH_MAX];
        if(tr2_join_path(list_path, sizeof(list_path), arriving->part, COPY_LIST) == 0) {
            unlink(list_path);
        }
    }
    arriving->state = ARRIVE_FAILED;
    arriving->own_fault = own_fault;
    arriving->no_space = tr2_is_no_space(err);
    tr2_say_why(arriving->why, "%s: '%s'%s%s", msg, path, err? ": ": "", err? strerror(err): "");
    return TR2_SHIP_FAILED;
}

/***************************************************************************
 *  A name was made or removed in this directory of the copy
 ***************************************************************************/
PRIVATE void touch_parent(tr2_arriving_t *arriving, const char *path)
{
    size_t len = (size_t)(strrchr(path, '/') - path);
    if(strncmp(arriving->last_dir, path, len) == 0 && arriving->last_dir[len] == 0) {
        return;
    }
    snprintf(arriving->last_dir, sizeof(arriving->last_dir), "%.*s", (int)len, path);
    json_object_set_new(arriving->dirs, arriving->last_dir, json_true());
}

/***************************************************************************
 *  The directory `rel` of the copy, and the ones above it. Return 0, or -1 with
 *  errno. One that is there goes to the disk too: the link that made it could
 *  end before
 ***************************************************************************/
PRIVATE int make_directories(tr2_arriving_t *arriving, const char *rel)
{
    char path[PATH_MAX];
    if(tr2_join_path(path, sizeof(path), arriving->tree, rel) < 0) {
        return -1;
    }
    size_t root = strlen(arriving->tree);
    for(char *p = path + root + 1; ; p++) {
        if(*p == '/' || *p == 0) {
            char was = *p;
            *p = 0;
            if(mkdir(path, KEPT_MODE_DIR) < 0 && errno != EEXIST) {
                return -1;
            }
            touch_parent(arriving, path);
            *p = was;
            if(!was) {
                break;
            }
        }
    }
    struct stat st;
    if(lstat(path, &st) < 0) {
        return -1;
    }
    if(!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  The directory where the file `rel` goes
 ***************************************************************************/
PRIVATE int make_parent(tr2_arriving_t *arriving, const char *rel)
{
    char dir[PATH_MAX];
    const char *slash = strrchr(rel, '/');
    if(!slash) {
        return 0;
    }
    snprintf(dir, sizeof(dir), "%.*s", (int)(slash - rel), rel);
    return make_directories(arriving, dir);
}

/***************************************************************************
 *  A new empty file to write. Return its descriptor, or -1 with errno
 ***************************************************************************/
PRIVATE int make_file(tr2_arriving_t *arriving, const char *path, const char *rel)
{
    if(unlink(path) < 0 && errno != ENOENT && errno != ENOTDIR) {
        return -1;
    }
    int fd = open(path, O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW|O_CLOEXEC, KEPT_MODE_FILE);
    if(fd < 0 && errno == ENOENT && rel[0]) {
        if(make_parent(arriving, rel) < 0) {
            return -1;
        }
        fd = open(path, O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW|O_CLOEXEC, KEPT_MODE_FILE);
    }
    if(fd >= 0) {
        touch_parent(arriving, path);
    }
    return fd;
}

/***************************************************************************
 *  The mtime of a file of the list is the mark of a file that is whole
 ***************************************************************************/
PUBLIC int tr2_set_mtime(const char *path, json_int_t mtime)
{
    json_int_t sec = mtime/1000000000;
    json_int_t nsec = mtime%1000000000;
    if(nsec < 0) {
        nsec += 1000000000;
        sec--;
    }
    struct timespec times[2] = {
        {.tv_nsec = UTIME_OMIT},
        {.tv_sec = (time_t)sec, .tv_nsec = (long)nsec}
    };
    return utimensat(AT_FDCWD, path, times, AT_SYMLINK_NOFOLLOW);
}

/***************************************************************************
 *  Is this file the one of the list, whole and in the disk? With no sha256 it
 *  is not: a power cut can lose it, and a check that found it damaged takes it out.
 *  In a replica the mtime is the only mark: its rounds change the files
 ***************************************************************************/
PRIVATE BOOL is_whole(
    const tr2_arriving_t *arriving,
    const char *path,
    const struct stat *st,
    json_int_t size,
    json_int_t mtime
)
{
    char sha256[SHA256_HEX_LEN + 1];
    return (S_ISREG(st->st_mode) && (json_int_t)st->st_size == size && tr2_mtime_of(st) == mtime &&
        (size == 0 || arriving->cfg.is_replica || read_sha256(path, sha256)))? TRUE: FALSE;
}

/***************************************************************************
 *  Of which store are the copies of this directory. Return 0, or -1 with
 *  `why`
 ***************************************************************************/
PUBLIC int tr2_own_kept_directory(const char *base, const char *directory, char *why, BOOL *own_fault, BOOL *no_space)
{
    char path[PATH_MAX];
    *own_fault = TRUE;
    if(!is_directory(base) && mkrdir(base, KEPT_MODE_DIR) < 0) {
        *no_space = tr2_is_no_space(errno);
        tr2_say_why(why, "the directory of its copies cannot be made: '%s'", base);
        return -1;
    }
    if(tr2_join_path(path, sizeof(path), base, COPY_OWNER) < 0) {
        tr2_say_why(why, "the path of its copies is too long");
        return -1;
    }
    int fd = open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if(fd < 0 && errno != ENOENT) {
        tr2_say_why(why, "the file that says of which store are its copies cannot be read, '%s': %s", path, strerror(errno));
        return -1;
    }
    json_t *jn_owner = fd >= 0? json_loadfd(fd, 0, NULL): NULL;
    if(fd >= 0) {
        close(fd);
    }
    const char *owner = json_string_value(json_object_get(jn_owner, "directory"));
    int ret = 0;
    if(owner) {
        if(strcmp(owner, directory) != 0) {
            *own_fault = FALSE;
            tr2_say_why(why, "its copies are of another directory of that node, '%s': "
                "give them different names, or if it was moved delete '%s'", owner, path);
            ret = -1;
        }
        JSON_DECREF(jn_owner)
        return ret;
    }
    JSON_DECREF(jn_owner)
    jn_owner = json_pack("{s:s}", "directory", directory);
    unlink(path);   // damaged, or not there
    if(tr2_write_json_file(path, jn_owner, KEPT_MODE_FILE, TRUE) < 0) {
        *no_space = tr2_is_no_space(errno);
        tr2_say_why(why, "the directory of its copies cannot be written: %s", strerror(errno));
        ret = -1;
    }
    JSON_DECREF(jn_owner)
    return ret;
}

/***************************************************************************
 *  The manifest of a peer: the fields that a copy has, with their types. Its
 *  database is not always the name of the copy: a node can have two stores with
 *  the same one. NULL: not good
 ***************************************************************************/
PUBLIC json_t *tr2_take_manifest(json_t *jn_said, const char *copy_id)
{
    const char *database = json_string_value(json_object_get(jn_said, "database"));
    const char *said_copy_id = json_string_value(json_object_get(jn_said, "copy_id"));
    const char *directory = json_string_value(json_object_get(jn_said, "directory"));
    json_t *jn_files = json_object_get(jn_said, "files");
    json_t *jn_bytes = json_object_get(jn_said, "bytes");
    if(!tr2_is_plain_name(database) ||
            !said_copy_id || strcmp(said_copy_id, copy_id) != 0 ||
            !directory || directory[0] != '/' || strlen(directory) >= PATH_MAX ||
            !json_is_integer(jn_files) || json_integer_value(jn_files) < 0 ||
            !json_is_integer(jn_bytes) || json_integer_value(jn_bytes) < 0) {
        return NULL;
    }
    const char *kind = json_string_value(json_object_get(jn_said, "kind"));
    const char *min_read_version = json_string_value(json_object_get(jn_said, "min_read_version"));
    const char *sdk = json_string_value(json_object_get(jn_said, "sdk"));
    return json_pack("{s:s, s:s, s:s, s:I, s:s, s:b, s:s, s:s, s:I, s:I}",
        "kind", (kind && strcmp(kind, "directory") == 0)? "directory": "store",
        "database", database,
        "copy_id", copy_id,
        "t", json_integer_value(json_object_get(jn_said, "t")),
        "directory", directory,
        "encrypted", json_is_true(json_object_get(jn_said, "encrypted"))? 1: 0,
        "min_read_version", (min_read_version && strlen(min_read_version) < 32)? min_read_version: "",
        "sdk", (sdk && strlen(sdk) < 32)? sdk: "",
        "files", json_integer_value(jn_files),
        "bytes", json_integer_value(jn_bytes)
    );
}

/***************************************************************************
 *  How many sources of a node are here
 ***************************************************************************/
PUBLIC int tr2_count_sources(const char *node_directory)
{
    char base[PATH_MAX];
    char path[PATH_MAX];
    struct stat st;
    int sources = 0;
    DIR *dir = opendir(node_directory);
    struct dirent *entry;
    while(dir && (entry = readdir(dir)) != NULL) {
        if(tr2_is_plain_name(entry->d_name) &&
                tr2_join_path(base, sizeof(base), node_directory, entry->d_name) == 0 &&
                tr2_join_path(path, sizeof(path), base, COPY_OWNER) == 0 && lstat(path, &st) == 0) {
            sources++;
        }
    }
    if(dir) {
        closedir(dir);
    }
    return sources;
}

/***************************************************************************
 *  A copy that arrived in the last days. The time is the one of this machine:
 *  the one of its name is the word of a node. One that has not come is of a
 *  clock that was wrong
 ***************************************************************************/
PRIVATE BOOL arrived_lately(const char *base, const char *copy_id, int days)
{
    char path[PATH_MAX];
    if(days <= 0 || snprintf(path, sizeof(path), "%s/%s/" ARRIVAL_FILE, base, copy_id) >= (int)sizeof(path)) {
        return FALSE;
    }
    json_t *jn_arrival = tr2_read_json_file(path);
    json_int_t arrived_t = json_integer_value(json_object_get(jn_arrival, "arrived_t"));
    json_int_t now = (json_int_t)time_in_seconds();
    JSON_DECREF(jn_arrival)
    return (arrived_t + (json_int_t)days*24*60*60 > now && arrived_t <= now + TR2_CLOCKS_APART_S)? TRUE: FALSE;
}

/***************************************************************************
 *  A node that sends small copies one behind another. They arrive in the order
 *  of their names: one of them says it, and the others are not read
 ***************************************************************************/
PRIVATE BOOL arrived_too_many(const char *base, json_t *jn_names)
{
    size_t size = json_array_size(jn_names);
    return (size >= MAX_COPIES_A_DAY && arrived_lately(base,
        json_string_value(json_array_get(jn_names, size - MAX_COPIES_A_DAY)), 1))? TRUE: FALSE;
}

/***************************************************************************
 *  The names of the other copies of the source that did not end: yours
 ***************************************************************************/
PRIVATE json_t *other_parts(tr2_arriving_t *arriving)
{
    json_t *jn_names = json_array();
    DIR *dir = opendir(arriving->base);
    struct dirent *entry;
    while(dir && (entry = readdir(dir)) != NULL) {
        if(strncmp(entry->d_name, PART_PREFIX, strlen(PART_PREFIX)) == 0 &&
                strcmp(entry->d_name + strlen(PART_PREFIX), arriving->copy_id) != 0) {
            json_array_append_new(jn_names, json_string(entry->d_name));
        }
    }
    if(dir) {
        closedir(dir);
    }
    return jn_names;
}

/***************************************************************************
 *  Take out the oldest of them, over `keep`. Their files go in FREE_ROOM
 ***************************************************************************/
PRIVATE int retire_parts(tr2_arriving_t *arriving, size_t keep)
{
    char part[PATH_MAX];
    char old[PATH_MAX];
    char old_name[NAME_MAX + 16];       // not longer than its name: a path of it can have no room for more
    int retired = 0;
    json_t *jn_names = other_parts(arriving);
    while(json_array_size(jn_names) > keep) {
        size_t oldest = 0;
        long long oldest_id = 0;
        size_t idx; json_t *jn_name;
        json_array_foreach(jn_names, idx, jn_name) {
            long long id = atoll(json_string_value(jn_name) + strlen(PART_PREFIX));
            if(idx == 0 || id < oldest_id) {
                oldest = idx;
                oldest_id = id;
            }
        }
        const char *name = json_string_value(json_array_get(jn_names, oldest));
        snprintf(old_name, sizeof(old_name), OLD_PREFIX "%s", name + strlen(PART_PREFIX));
        if(tr2_join_path(part, sizeof(part), arriving->base, name) < 0 ||
                tr2_join_path(old, sizeof(old), arriving->base, old_name) < 0 || rename(part, old) < 0) {
            gobj_log_error(arriving->gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot take out a copy that did not end",
                "directory",    "%s", arriving->base,
                "name",         "%s", name,
                "errno",        "%d", errno,
                "serrno",       "%s", strerror(errno),
                NULL
            );
        } else {
            retired++;
        }
        json_array_remove(jn_names, oldest);
    }
    JSON_DECREF(jn_names)
    return retired;
}

/***************************************************************************
 *  The trees that can have the files already: the newest copy, and the ones
 *  that did not end
 ***************************************************************************/
PRIVATE void find_old_trees(tr2_arriving_t *arriving)
{
    char path[PATH_MAX];
    char rel[NAME_MAX + 16];
    if(!empty_string(arriving->cfg.old_tree)) {
        json_array_append_new(arriving->olds, json_string(arriving->cfg.old_tree));
    }
    json_t *jn_names = tr2_list_copy_names(arriving->base);
    for(size_t i = json_array_size(jn_names); i > 0; i--) {
        const char *name = json_string_value(json_array_get(jn_names, i - 1));
        if(tr2_is_copy(arriving->base, name)) {
            snprintf(rel, sizeof(rel), "%s/" COPY_TREE, name);
            if(tr2_join_path(path, sizeof(path), arriving->base, rel) == 0) {
                json_array_append_new(arriving->olds, json_string(path));
            }
            break;
        }
    }
    JSON_DECREF(jn_names)

    jn_names = other_parts(arriving);
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        snprintf(rel, sizeof(rel), "%s/" COPY_TREE, json_string_value(jn_name));
        if(tr2_join_path(path, sizeof(path), arriving->base, rel) == 0) {
            json_array_append_new(arriving->olds, json_string(path));
        }
    }
    JSON_DECREF(jn_names)
}

/***************************************************************************
 *  For the list of the copies, also when nobody receives it. Return 0, or -1
 *  with errno
 ***************************************************************************/
PRIVATE int say_arriving(tr2_arriving_t *arriving)
{
    json_t *jn_said = json_pack("{s:O, s:s, s:I, s:I, s:I}",
        "manifest", arriving->jn_manifest,
        "node_uuid", arriving->node_uuid,
        "files_here", arriving->files_here,
        "bytes_here", arriving->bytes_here,
        "bytes_new", arriving->bytes_new
    );
    int ret = replace_json_file(arriving->part, ARRIVING_FILE, jn_said, FALSE);
    JSON_DECREF(jn_said)
    return ret;
}

/***************************************************************************
 *  What the last link said, until the list is read
 ***************************************************************************/
PRIVATE void read_arriving(tr2_arriving_t *arriving)
{
    char path[PATH_MAX];
    if(tr2_join_path(path, sizeof(path), arriving->part, ARRIVING_FILE) == 0) {
        json_t *jn_said = tr2_read_json_file(path);
        arriving->files_here = json_integer_value(json_object_get(jn_said, "files_here"));
        arriving->bytes_here = json_integer_value(json_object_get(jn_said, "bytes_here"));
        arriving->bytes_new = json_integer_value(json_object_get(jn_said, "bytes_new"));
        JSON_DECREF(jn_said)
    }
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_arriving_t *tr2_open_arriving(
    hgobj gobj,
    const char *node_directory,
    json_t *jn_begin,
    const tr2_arriving_cfg_t *cfg,
    char *why,
    BOOL *own_fault,
    BOOL *no_space
)
{
    why[0] = 0;
    *own_fault = FALSE;
    *no_space = FALSE;

    /*
     *  The words of a peer
     */
    const char *copy = json_string_value(json_object_get(jn_begin, "copy"));
    const char *list_sha256 = json_string_value(json_object_get(jn_begin, "list_sha256"));
    const char *node_uuid = json_string_value(json_object_get(jn_begin, "node_uuid"));
    json_t *jn_list_size = json_object_get(jn_begin, "list_size");
    char name[NAME_MAX + 1];
    const char *slash = copy? strrchr(copy, '/'): NULL;
    if(!slash || (size_t)(slash - copy) >= sizeof(name)) {
        tr2_say_why(why, "its name is not <name>/<copy_id>");
        return NULL;
    }
    snprintf(name, sizeof(name), "%.*s", (int)(slash - copy), copy);
    const char *copy_id = slash + 1;
    if(!tr2_is_plain_name(name) || !tr2_is_copy_id(copy_id)) {
        tr2_say_why(why, "its name is not <name>/<copy_id>");
        return NULL;
    }
    if(node_uuid && strlen(node_uuid) >= sizeof(((tr2_arriving_t *)0)->node_uuid)) {
        tr2_say_why(why, "its node_uuid is too long");
        return NULL;
    }
    if(!tr2_is_sha256(list_sha256) || !json_is_integer(jn_list_size) || json_integer_value(jn_list_size) < 0) {
        tr2_say_why(why, "its list has no size, or no sha256");
        return NULL;
    }
    if(!cfg->is_replica && atoll(copy_id) > (long long)time_in_seconds() + TR2_CLOCKS_APART_S) {
        // It would be the newest one, and never late, until that time comes
        tr2_say_why(why, "its time, %s, has not come here: look at the clocks of the two machines", copy_id);
        return NULL;
    }
    json_t *jn_manifest = tr2_take_manifest(json_object_get(jn_begin, "manifest"), copy_id);
    if(!jn_manifest) {
        tr2_say_why(why, "its manifest is not the one of a copy");
        return NULL;
    }

    tr2_arriving_t *arriving = GBMEM_MALLOC(sizeof(tr2_arriving_t));
    if(!arriving) {
        JSON_DECREF(jn_manifest)
        *own_fault = TRUE;
        tr2_say_why(why, "no memory");
        return NULL;
    }
    arriving->gobj = gobj;
    arriving->cfg = *cfg;
    arriving->out = -1;
    arriving->prepare_in = -1;
    arriving->prepare_out = -1;
    arriving->jn_manifest = jn_manifest;
    arriving->list_size = json_integer_value(jn_list_size);
    arriving->line = GBMEM_MALLOC(COPY_LINE_SIZE);
    arriving->bf = GBMEM_MALLOC(COPY_IO_SIZE);
    arriving->olds = json_array();
    arriving->wants = json_array();
    arriving->to_mark = json_object();
    arriving->dirs = json_object();
    snprintf(arriving->list_sha256, sizeof(arriving->list_sha256), "%s", list_sha256);
    snprintf(arriving->copy, sizeof(arriving->copy), "%s", copy);
    snprintf(arriving->copy_id, sizeof(arriving->copy_id), "%s", copy_id);
    snprintf(arriving->node_uuid, sizeof(arriving->node_uuid), "%s", node_uuid? node_uuid: "");

    char part[NAME_MAX + 1];
    snprintf(part, sizeof(part), PART_PREFIX "%s", copy_id);
    *own_fault = TRUE;
    if(!arriving->line || !arriving->bf || !arriving->olds || !arriving->wants || !arriving->to_mark || !arriving->dirs) {
        tr2_say_why(why, "no memory");
    } else if(tr2_join_path(arriving->base, sizeof(arriving->base), node_directory, name) < 0 ||
            tr2_join_path(arriving->part, sizeof(arriving->part), arriving->base, part) < 0 ||
            tr2_join_path(arriving->tree, sizeof(arriving->tree), arriving->part, COPY_TREE) < 0) {
        tr2_say_why(why, "the path of its copies is too long");
    } else if(cfg->max_sources > 0 && !is_directory(arriving->base) &&
            tr2_count_sources(node_directory) >= cfg->max_sources) {
        *own_fault = FALSE;
        tr2_say_why(why, "its node has copies of %d stores and directories here, and no more are taken", cfg->max_sources);
    } else if(tr2_own_kept_directory(arriving->base,
            json_string_value(json_object_get(jn_manifest, "directory")), why, own_fault, no_space) == 0) {
        if(tr2_is_copy(arriving->base, copy_id)) {
            if(is_kept_with_list(arriving->base, copy_id, list_sha256)) {
                arriving->state = ARRIVE_DONE;
                return arriving;
            }
            *own_fault = FALSE;
            tr2_say_why(why, "another copy with its name is here: two copies of the same second, with another content");
            tr2_close_arriving(arriving);
            return NULL;
        }
        json_t *jn_names = tr2_list_copy_names(arriving->base);
        const char *newest = json_string_value(json_array_get(jn_names, json_array_size(jn_names) - 1));
        BOOL older = (!cfg->is_replica && newest && atoll(newest) > atoll(copy_id) &&
            tr2_is_copy(arriving->base, newest))? TRUE: FALSE;
        if(older) {
            *own_fault = FALSE;
            tr2_say_why(why, "there is a newer copy of it here, %s", newest);
        }
        BOOL many = cfg->is_replica? FALSE: arrived_too_many(arriving->base, jn_names);
        if(!older && many) {
            *own_fault = FALSE;
            tr2_say_why(why, "%d copies of it arrived in the last day, and no more are taken", MAX_COPIES_A_DAY);
        }
        JSON_DECREF(jn_names)
        if(!older && !many) {
            if((mkdir(arriving->part, KEPT_MODE_DIR) == 0 || errno == EEXIST) &&
                    (mkdir(arriving->tree, KEPT_MODE_DIR) == 0 || errno == EEXIST)) {
                json_object_set_new(arriving->dirs, arriving->part, json_true());
                json_object_set_new(arriving->dirs, arriving->tree, json_true());
                read_arriving(arriving);
                if(say_arriving(arriving) == 0) {
                    if(retire_parts(arriving, MAX_PARTS) > 0) {
                        arriving->state = ARRIVE_FREE_ROOM;
                        arriving->after_room = ARRIVE_LIST;
                    }
                    find_old_trees(arriving);
                    return arriving;
                }
            }
            *no_space = tr2_is_no_space(errno);
            tr2_say_why(why, "its directory cannot be made: '%s': %s", arriving->part, strerror(errno));
        }
    }
    tr2_close_arriving(arriving);
    return NULL;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC void tr2_close_arriving(tr2_arriving_t *arriving)
{
    if(!arriving) {
        return;
    }
    if(arriving->files_here > 0 && (arriving->state < ARRIVE_SYNC || arriving->state == ARRIVE_FAILED)) {
        say_arriving(arriving);     // for a list: with no room in the disk it says what it said
    }
    tr2_walk_close(&arriving->walk);
    if(arriving->list) {
        fclose(arriving->list);
    }
    if(arriving->out >= 0) {
        close(arriving->out);
    }
    if(arriving->prepare_in >= 0) {
        close(arriving->prepare_in);
    }
    if(arriving->prepare_out >= 0) {
        close(arriving->prepare_out);
    }
    GBMEM_FREE(arriving->prepared)
    while(arriving->asked) {
        asked_t *asked = arriving->asked;
        arriving->asked = asked->next;
        GBMEM_FREE(asked)
    }
    tr2_sync_free(arriving->sync);
    JSON_DECREF(arriving->jn_manifest)
    JSON_DECREF(arriving->olds)
    JSON_DECREF(arriving->wants)
    JSON_DECREF(arriving->to_mark)
    JSON_DECREF(arriving->marking)
    JSON_DECREF(arriving->dirs)
    GBMEM_FREE(arriving->line)
    GBMEM_FREE(arriving->bf)
    GBMEM_FREE(arriving)
}

/***************************************************************************
 *  A file to ask for, not asked yet
 ***************************************************************************/
PRIVATE asked_t *new_asked(tr2_arriving_t *arriving, const char *rel, json_int_t line, json_int_t size, json_int_t mtime)
{
    asked_t *asked = GBMEM_MALLOC(sizeof(asked_t) + strlen(rel) + 1);
    if(!asked) {
        arriving_failed(arriving, "no memory to ask for a file", rel, ENOMEM);
        return NULL;
    }
    asked->line = line;
    asked->size = size;
    asked->mtime = mtime;
    sha256_init(&asked->hash);
    strcpy(asked->rel, rel);
    return asked;
}

/***************************************************************************
 *  Ask for it
 ***************************************************************************/
PRIVATE void ask_for(tr2_arriving_t *arriving, asked_t *asked)  // asked owned
{
    if(arriving->asked_last) {
        arriving->asked_last->next = asked;
    } else {
        arriving->asked = asked;
    }
    arriving->asked_last = asked;
    arriving->n_asked++;
    arriving->asked_bytes += asked->size - asked->have;

    if(asked->have > 0) {
        char hex[SHA256_HEX_LEN + 1];
        sha256_so_far(&asked->hash, hex);
        json_array_append_new(arriving->wants, json_pack("{s:s, s:I, s:I, s:s}",
            "copy", arriving->copy,
            "line", asked->line,
            "have", asked->have,
            "have_sha256", hex
        ));
        return;
    }
    json_t *jn_lines = json_object_get(
        json_array_get(arriving->wants, json_array_size(arriving->wants) - 1), "lines");
    json_t *jn_range = json_array_get(jn_lines, json_array_size(jn_lines) - 1);
    if(jn_range && json_integer_value(json_array_get(jn_range, 1)) == asked->line - 1) {
        json_array_set_new(jn_range, 1, json_integer(asked->line));
        return;
    }
    if(!jn_lines || json_array_size(jn_lines) >= MAX_RANGES) {
        jn_lines = json_array();
        json_array_append_new(arriving->wants, json_pack("{s:s, s:o}", "copy", arriving->copy, "lines", jn_lines));
    }
    json_array_append_new(jn_lines, json_pack("[I, I]", asked->line, asked->line));
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *tr2_arriving_want(tr2_arriving_t *arriving)
{
    json_t *jn_want = json_incref(json_array_get(arriving->wants, 0));
    if(jn_want) {
        json_array_remove(arriving->wants, 0);
    }
    return jn_want;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC const char *tr2_arriving_why(tr2_arriving_t *arriving, BOOL *own_fault, BOOL *no_space)
{
    *own_fault = arriving->own_fault;
    *no_space = arriving->no_space;
    return arriving->why;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *tr2_arriving_report(tr2_arriving_t *arriving)
{
    return json_pack("{s:s, s:s, s:O, s:O, s:I, s:I, s:I, s:b}",
        "copy", arriving->copy,
        "state", (arriving->state >= ARRIVE_RETIRE && arriving->state != ARRIVE_FAILED)? "whole": "arriving",
        "files", json_object_get(arriving->jn_manifest, "files"),
        "bytes", json_object_get(arriving->jn_manifest, "bytes"),
        "files_here", arriving->files_here,
        "bytes_here", arriving->bytes_here,
        "bytes_new", arriving->bytes_new,
        "syncing", (arriving->sync_on && !arriving->sync_over)? 1: 0
    );
}

/***************************************************************************
 *  Callback of tr2_sync_start()
 ***************************************************************************/
PRIVATE void arriving_synced(json_t *tranger, uint64_t gen, int result, void *user_data)
{
    tr2_arriving_t *arriving = user_data;
    arriving->sync_over = TRUE;
    arriving->sync_result = result;
    if(arriving->cfg.wake) {
        arriving->cfg.wake(arriving->cfg.user_data);
    }
}

/***************************************************************************
 *  Write to the disk the paths of `jn_paths` (its keys). Its end is in
 *  sync_over
 ***************************************************************************/
PRIVATE void start_sync(tr2_arriving_t *arriving, json_t *jn_paths)
{
    arriving->sync_on = TRUE;
    arriving->sync_over = FALSE;
    int ret = -1;
    if(!arriving->cfg.yev_loop) {
        int fd = open(arriving->base, O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        ret = (fd < 0 || syncfs(fd) < 0)? -1: 0;
        if(fd >= 0) {
            close(fd);
        }
    } else {
        if(!arriving->sync) {
            arriving->sync = tr2_sync_new(arriving->gobj, NULL, arriving->cfg.yev_loop);
        }
        if(arriving->sync) {
            const char *path; json_t *jn_value;
            json_object_foreach(jn_paths, path, jn_value) {
                tr2_sync_touch(arriving->sync, path);
            }
            ret = tr2_sync_start(arriving->sync, 0, arriving_synced, arriving);
        }
    }
    if(ret <= 0) {
        arriving->sync_over = TRUE;     // Error already logged
        arriving->sync_result = ret;
    }
}

/***************************************************************************
 *  The files that arrived go to the disk, and the ones that are there get
 *  their mark
 ***************************************************************************/
PRIVATE tr2_ship_t sync_files(tr2_arriving_t *arriving)
{
    if(arriving->sync_on) {
        if(!arriving->sync_over) {
            return TR2_SHIP_IDLE;
        }
        arriving->sync_on = FALSE;
        if(arriving->sync_result < 0) {
            return arriving_failed(arriving, "the files that arrived cannot be written to the disk", arriving->part, EIO);
        }
        const char *path; json_t *jn_mark;
        json_object_foreach(arriving->marking, path, jn_mark) {
            if(json_is_integer(jn_mark) && tr2_set_mtime(path, json_integer_value(jn_mark)) < 0) {
                return arriving_failed(arriving, "a file that arrived cannot have its time", path, errno);
            }
        }
        JSON_DECREF(arriving->marking)
        arriving->marking_bytes = 0;
    }
    if(json_object_size(arriving->dirs) >= MAX_DIRS) {
        json_object_update(arriving->to_mark, arriving->dirs);
        json_object_clear(arriving->dirs);
        arriving->last_dir[0] = 0;
    }
    if(json_object_size(arriving->to_mark) > 0) {
        arriving->marking = arriving->to_mark;
        arriving->marking_bytes = arriving->to_mark_bytes;
        arriving->to_mark = json_object();
        arriving->to_mark_bytes = 0;
        start_sync(arriving, arriving->marking);
        return TR2_SHIP_BUSY;
    }
    return TR2_SHIP_IDLE;
}

/***************************************************************************
 *  Is there room for `bytes` that are to come, in `files`, and for the part of
 *  the disk that stays free? Return 1, 0, or -1 with the shipping failed.
 *  Until the list was read the half of that part is enough: the files that
 *  other copies brought are not lost for a disk that is a little low
 ***************************************************************************/
PRIVATE int look_at_room(tr2_arriving_t *arriving, json_int_t bytes, json_int_t files)
{
    if(bytes <= 0) {
        return 1;
    }
    double percent = (double)arriving->cfg.min_free_percent;
    if(!arriving->linked) {
        percent /= 2;
    }
    int room = tr2_look_at_room(arriving->part, bytes, files, percent);
    if(room < 0) {
        arriving_failed(arriving, "the room of the disk cannot be read", arriving->part, errno);
    }
    return room;
}

PRIVATE void no_room(tr2_arriving_t *arriving, json_int_t bytes)
{
    arriving_failed(arriving, "no room in the disk of the copies", arriving->base, ENOSPC);
    tr2_say_why(arriving->why,
        "no room in the disk of the copies: %lld bytes are to come, and %d%% of it and of its inodes has to stay free",
        (long long)bytes, arriving->cfg.min_free_percent
    );
}

/***************************************************************************
 *  The first read of the list, from its first line
 ***************************************************************************/
PRIVATE void begin_link(tr2_arriving_t *arriving)
{
    rewind(arriving->list);
    arriving->line_no = 0;
    arriving->list_files = 0;
    arriving->list_bytes = 0;
    arriving->bytes_to_come = 0;
    arriving->files_here = 0;
    arriving->bytes_here = 0;
    arriving->bytes_new = 0;
    arriving->linked = FALSE;
    arriving->state = ARRIVE_LINK;
}

/***************************************************************************
 *  With no room, the copies that did not end go, and it is looked at again: the
 *  good files that they had are in this one already, if it read the list. Return 1
 *  (there is room), 0 (they go now), or -1 with the shipping failed
 ***************************************************************************/
PRIVATE int need_room(tr2_arriving_t *arriving, json_int_t bytes, json_int_t files)
{
    int room = look_at_room(arriving, bytes, files);
    if(room != 0) {
        return room;
    }
    if(arriving->freed) {
        no_room(arriving, bytes);
        return -1;
    }
    arriving->freed = TRUE;
    retire_parts(arriving, 0);  // Error already logged
    if(arriving->state == ARRIVE_LINK) {
        begin_link(arriving);
    }
    arriving->after_room = arriving->state;
    arriving->state = ARRIVE_FREE_ROOM;
    return 0;
}

/***************************************************************************
 *  The list of the last time can be here, whole or not
 ***************************************************************************/
PRIVATE tr2_ship_t look_at_list(tr2_arriving_t *arriving)
{
    char path[PATH_MAX];
    if(!arriving->list) {
        struct stat st;
        if(tr2_join_path(path, sizeof(path), arriving->part, COPY_LIST) < 0) {
            return arriving_failed(arriving, "its path is too long", arriving->part, errno);
        }
        if(lstat(path, &st) == 0 && S_ISREG(st.st_mode) && (json_int_t)st.st_size == arriving->list_size) {
            arriving->list = fopen(path, "re");
            sha256_init(&arriving->list_hash);
        }
        if(!arriving->list) {
            int room = need_room(arriving, arriving->list_size + 1, 1);     // a copy with no files has an empty list
            if(room <= 0) {
                return room < 0? TR2_SHIP_FAILED: TR2_SHIP_BUSY;
            }
            asked_t *asked = new_asked(arriving, "", 0, arriving->list_size, 0);
            if(!asked) {
                return TR2_SHIP_FAILED;
            }
            ask_for(arriving, asked);
            arriving->state = ARRIVE_LIST_WAIT;
            return TR2_SHIP_IDLE;
        }
        return TR2_SHIP_BUSY;
    }
    size_t got = fread(arriving->bf, 1, COPY_IO_SIZE, arriving->list);
    if(got > 0) {
        sha256_update(&arriving->list_hash, arriving->bf, got);
        return TR2_SHIP_BUSY;
    }
    char hex[SHA256_HEX_LEN + 1];
    sha256_so_far(&arriving->list_hash, hex);
    if(strcmp(hex, arriving->list_sha256) != 0) {
        fclose(arriving->list);
        arriving->list = NULL;
        if(tr2_join_path(path, sizeof(path), arriving->part, COPY_LIST) < 0 || unlink(path) < 0) {
            return arriving_failed(arriving, "an old list cannot be removed", COPY_LIST, errno);
        }
        return TR2_SHIP_BUSY;
    }
    if(tr2_join_path(path, sizeof(path), arriving->part, COPY_LIST) == 0) {
        json_object_set_new(arriving->dirs, path, json_true());     // the link that brought it could end before its sync
        if(setxattr(path, SHA_ATTR, hex, SHA256_HEX_LEN, 0) < 0) {  // or before its mark, and the check asks for it
            return arriving_failed(arriving, "the list cannot have its sha256, an extended attribute", COPY_LIST, errno);
        }
    }
    begin_link(arriving);
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  A file that the last link did not bring whole, or that has no mark because
 *  the link ended before the disk had it. Only this copy has it
 ***************************************************************************/
PRIVATE BOOL was_cut(const struct stat *st, json_int_t size)
{
    return (S_ISREG(st->st_mode) && st->st_nlink == 1 &&
        (json_int_t)st->st_size >= TAIL_MIN && (json_int_t)st->st_size <= size)? TRUE: FALSE;
}

/***************************************************************************
 *  A file of the first read of the list
 ***************************************************************************/
PRIVATE tr2_ship_t link_file(tr2_arriving_t *arriving, const char *rel, json_int_t size, json_int_t mtime)
{
    char path[PATH_MAX];
    char old_path[PATH_MAX];
    struct stat st;

    if(size > json_integer_value(json_object_get(arriving->jn_manifest, "bytes")) - arriving->list_bytes) {
        return arriving_failed(arriving, "its list is not the one of its manifest", COPY_LIST, 0);
    }
    arriving->list_files++;
    arriving->list_bytes += size;
    if(tr2_join_path(path, sizeof(path), arriving->tree, rel) < 0) {
        return arriving_failed(arriving, "a path of its list is too long", rel, 0);
    }
    json_int_t cut = 0;     // the bytes that are here of a file that was cut
    BOOL is_here = lstat(path, &st) == 0? TRUE: FALSE;
    if(is_here) {
        if(is_whole(arriving, path, &st, size, mtime)) {
            arriving->files_here++;
            arriving->bytes_here += size;
            if(st.st_nlink == 1) {
                arriving->bytes_new += size;    // it came the last time
            }
            touch_parent(arriving, path);
            return TR2_SHIP_BUSY;
        }
        if(S_ISDIR(st.st_mode)) {
            return arriving_failed(arriving, "its list has a file and a directory of the same name", rel, 0);
        }
        cut = was_cut(&st, size)? (json_int_t)st.st_size: 0;
    }

    if(size == 0) {
        int room = need_room(arriving, 1, 1);
        if(room <= 0) {
            return room < 0? TR2_SHIP_FAILED: TR2_SHIP_BUSY;
        }
        int fd = make_file(arriving, path, rel);
        if(fd < 0) {
            return arriving_failed(arriving, "an empty file cannot be made", rel, errno);
        }
        close(fd);
        if(tr2_set_mtime(path, mtime) < 0) {
            return arriving_failed(arriving, "an empty file cannot have its time", rel, errno);
        }
        arriving->files_here++;
        return TR2_SHIP_BUSY;
    }

    size_t idx; json_t *jn_old;
    json_array_foreach(arriving->olds, idx, jn_old) {
        if(tr2_join_path(old_path, sizeof(old_path), json_string_value(jn_old), rel) < 0 ||
                lstat(old_path, &st) < 0 || !is_whole(arriving, old_path, &st, size, mtime)) {
            continue;
        }
        if(is_here && unlink(path) < 0) {
            return arriving_failed(arriving, "a file that did not arrive whole cannot be removed", rel, errno);
        }
        is_here = FALSE;
        cut = 0;
        int ret = link(old_path, path);
        if(ret < 0 && errno == ENOENT && make_parent(arriving, rel) == 0) {
            ret = link(old_path, path);
        }
        if(ret == 0) {
            touch_parent(arriving, path);
            arriving->files_here++;
            arriving->bytes_here += size;
            return TR2_SHIP_BUSY;
        }
        if(errno != EMLINK && errno != ENOENT) {
            return arriving_failed(arriving, "a file of another copy cannot be linked", rel, errno);
        }
    }
    arriving->bytes_to_come += size - cut;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  The first read of the list ended: is there room for what is to come?
 ***************************************************************************/
PRIVATE tr2_ship_t end_link(tr2_arriving_t *arriving)
{
    if(arriving->list_files != json_integer_value(json_object_get(arriving->jn_manifest, "files")) ||
            arriving->list_bytes != json_integer_value(json_object_get(arriving->jn_manifest, "bytes"))) {
        return arriving_failed(arriving, "its list is not the one of its manifest", COPY_LIST, 0);
    }
    arriving->linked = TRUE;
    int room = need_room(arriving, arriving->bytes_to_come, arriving->list_files - arriving->files_here);
    if(room <= 0) {
        return room < 0? TR2_SHIP_FAILED: TR2_SHIP_BUSY;
    }
    rewind(arriving->list);
    arriving->line_no = 0;
    arriving->state = ARRIVE_ASK;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  A name of the path that no directory can have
 ***************************************************************************/
PRIVATE BOOL has_long_name(const char *rel)
{
    for(const char *p = rel; *p; ) {
        size_t len = strcspn(p, "/");
        if(len > NAME_MAX) {
            return TRUE;
        }
        p += len;
        p += *p? 1: 0;
    }
    return FALSE;
}

/***************************************************************************
 *  See tr2_ship_base.h
 ***************************************************************************/
PUBLIC BOOL tr2_is_good_path(const char *rel)
{
    size_t len = rel? strlen(rel): 0;
    return (len > 0 && len < PATH_MAX && rel[len - 1] != '/' && tr2_path_is_inside(rel) &&
        !has_long_name(rel) && !tr2_path_is_deep(rel))? TRUE: FALSE;
}

/***************************************************************************
 *  Read the next line of the list: 1, 0 at its end, -1 (it failed). `rel` has no
 *  '/' at its end
 ***************************************************************************/
PRIVATE int next_line(
    tr2_arriving_t *arriving,
    char *rel,
    size_t relsize,
    BOOL *is_dir,
    json_int_t *size,
    json_int_t *mtime
)
{
    json_t *jn_line = NULL;
    const char *name = NULL;
    int ret = tr2_read_list_line(arriving->list, arriving->line, &jn_line, &name, size, mtime);
    if(ret < 0) {
        arriving_failed(arriving, "its list is damaged", COPY_LIST, 0);
        return -1;
    }
    if(ret == 0) {
        return 0;
    }
    arriving->line_no++;
    size_t len = strlen(name);
    *is_dir = name[len - 1] == '/'? TRUE: FALSE;
    if(*is_dir) {
        len--;
    }
    if(len == 0 || len >= relsize || !tr2_path_is_inside(name) || has_long_name(name)) {    // see tr2_is_good_path()
        arriving_failed(arriving, "its list has a path that is not of a copy", len < PATH_MAX? name: "", 0);
        JSON_DECREF(jn_line)
        return -1;
    }
    if(tr2_path_is_deep(name)) {
        arriving_failed(arriving, "its list has a path with too many directories", name, 0);
        JSON_DECREF(jn_line)
        return -1;
    }
    snprintf(rel, relsize, "%.*s", (int)len, name);
    JSON_DECREF(jn_line)
    return 1;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t link_line(tr2_arriving_t *arriving)
{
    char rel[PATH_MAX];
    BOOL is_dir;
    json_int_t size;
    json_int_t mtime;
    if(arriving->sync_on || json_object_size(arriving->dirs) >= MAX_DIRS) {
        tr2_ship_t synced = sync_files(arriving);
        if(synced == TR2_SHIP_FAILED || json_object_size(arriving->dirs) >= MAX_DIRS) {
            return synced;
        }
    }
    int ret = next_line(arriving, rel, sizeof(rel), &is_dir, &size, &mtime);
    if(ret <= 0) {
        return ret < 0? TR2_SHIP_FAILED: end_link(arriving);
    }
    if(is_dir) {
        int room = need_room(arriving, 1, 1);
        if(room <= 0) {
            return room < 0? TR2_SHIP_FAILED: TR2_SHIP_BUSY;
        }
        if(make_directories(arriving, rel) < 0) {
            return arriving_failed(arriving, "a directory cannot be made", rel, errno);
        }
        return TR2_SHIP_BUSY;
    }
    return link_file(arriving, rel, size, mtime);
}

/***************************************************************************
 *  The start of the file is here, before the rest is asked for: it was cut, or
 *  it is a file that grew and another copy has the old one, whose bytes go to
 *  the new file. The one with more bytes: a link that ends while the old ones are
 *  copied leaves a few. FALSE: ask for it whole
 ***************************************************************************/
PRIVATE BOOL begin_prepare(tr2_arriving_t *arriving, const char *path, asked_t *asked)
{
    struct stat st;
    size_t idx; json_t *jn_old;
    BOOL found = FALSE;
    json_int_t cut = 0;
    if(lstat(path, &st) == 0 && was_cut(&st, asked->size)) {
        cut = MIN((json_int_t)st.st_size, asked->size - 1);     // its last byte comes with the sha256
    }
    json_array_foreach(arriving->olds, idx, jn_old) {
        if(tr2_join_path(arriving->old_path, sizeof(arriving->old_path), json_string_value(jn_old), asked->rel) == 0 &&
                lstat(arriving->old_path, &st) == 0 && S_ISREG(st.st_mode) &&
                (json_int_t)st.st_size >= TAIL_MIN && (json_int_t)st.st_size < asked->size &&
                (json_int_t)st.st_size > cut &&
                (arriving->cfg.is_replica || read_sha256(arriving->old_path, arriving->old_sha256))) {
            found = TRUE;
            break;
        }
    }
    if(!found) {
        arriving->prepare_in = cut > 0? open(path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC): -1;
        if(arriving->prepare_in < 0) {
            return FALSE;
        }
        asked->have = cut;
        arriving->prepared = asked;
        arriving->state = ARRIVE_PREPARE;
        return TRUE;
    }
    int in = open(arriving->old_path, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    int out = in >= 0? make_file(arriving, path, asked->rel): -1;
    if(out < 0) {
        if(in >= 0) {
            close(in);
        }
        return FALSE;   // asked for whole: who opens it then says the error
    }
    arriving->prepare_in = in;
    arriving->prepare_out = out;
    arriving->cloned = ioctl(out, FICLONE, in) == 0? TRUE: FALSE;
    asked->have = (json_int_t)st.st_size;
    arriving->prepared = asked;
    arriving->state = ARRIVE_PREPARE;
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t prepare_unit(tr2_arriving_t *arriving)
{
    asked_t *asked = arriving->prepared;
    BOOL good = TRUE;
    if(asked->offset < asked->have) {
        json_int_t left = asked->have - asked->offset;
        ssize_t got = pread(arriving->prepare_in, arriving->bf,
            left < COPY_IO_SIZE? (size_t)left: COPY_IO_SIZE, (off_t)asked->offset);
        if(got > 0) {
            if(arriving->prepare_out >= 0 && !arriving->cloned &&
                    tr2_write_all(arriving->prepare_out, arriving->bf, (size_t)got, (off_t)asked->offset) < 0) {
                return arriving_failed(arriving, "a file cannot be written", asked->rel, errno);
            }
            sha256_update(&asked->hash, arriving->bf, (size_t)got);
            asked->offset += got;
            return TR2_SHIP_BUSY;
        }
        if(got < 0 && errno == EINTR) {
            return TR2_SHIP_BUSY;
        }
        good = FALSE;
    } else if(arriving->prepare_out >= 0 && !arriving->cfg.is_replica) {     // there its node says if they are good
        char hex[SHA256_HEX_LEN + 1];
        sha256_so_far(&asked->hash, hex);
        good = strcmp(hex, arriving->old_sha256) == 0? TRUE: FALSE;
    }
    BOOL is_old = arriving->prepare_out >= 0? TRUE: FALSE;
    close(arriving->prepare_in);
    if(is_old) {
        close(arriving->prepare_out);
    }
    arriving->prepare_in = -1;
    arriving->prepare_out = -1;

    if(!good && is_old) {
        gobj_log_error(arriving->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_TRANGER,
            "msg",          "%s", "A file of a kept copy is not the one that arrived: its disk damaged it, or somebody wrote in it",
            "path",         "%s", arriving->old_path,
            NULL
        );
        lremovexattr(arriving->old_path, SHA_ATTR);     // no copy links it again
    }
    if(!good) {
        asked->have = 0;
        asked->offset = 0;
        sha256_init(&asked->hash);
    }
    arriving->prepared = NULL;
    arriving->state = ARRIVE_ASK;
    ask_for(arriving, asked);
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  A line of the second read of the list
 ***************************************************************************/
PRIVATE tr2_ship_t ask_line(tr2_arriving_t *arriving)
{
    tr2_ship_t synced = sync_files(arriving);
    if(synced == TR2_SHIP_FAILED) {
        return synced;
    }
    if(arriving->n_asked + (int)json_object_size(arriving->to_mark) >= MAX_ASKED ||
            arriving->asked_bytes + arriving->to_mark_bytes + arriving->marking_bytes >= arriving->cfg.window) {
        return synced;
    }

    char rel[PATH_MAX];
    char path[PATH_MAX];
    BOOL is_dir;
    json_int_t size;
    json_int_t mtime;
    struct stat st;
    if(arriving->list) {
        int ret = next_line(arriving, rel, sizeof(rel), &is_dir, &size, &mtime);
        if(ret < 0) {
            return TR2_SHIP_FAILED;
        }
        if(ret > 0) {
            if(is_dir || size == 0) {
                return TR2_SHIP_BUSY;
            }
            if(tr2_join_path(path, sizeof(path), arriving->tree, rel) < 0) {
                return arriving_failed(arriving, "a path of its list is too long", rel, 0);
            }
            if(lstat(path, &st) == 0 && (is_whole(arriving, path, &st, size, mtime) ||
                    json_object_get(arriving->to_mark, path) || json_object_get(arriving->marking, path))) {
                return TR2_SHIP_BUSY;
            }
            asked_t *asked = new_asked(arriving, rel, arriving->line_no, size, mtime);
            if(!asked) {
                return TR2_SHIP_FAILED;
            }
            if(!begin_prepare(arriving, path, asked)) {
                ask_for(arriving, asked);
            }
            return TR2_SHIP_BUSY;
        }
        fclose(arriving->list);
        arriving->list = NULL;
    }
    if(arriving->asked || arriving->sync_on || json_object_size(arriving->to_mark) > 0) {
        return synced;
    }
    arriving->state = ARRIVE_SYNC;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  Everything arrived: what the disk does not have yet, and the manifest
 ***************************************************************************/
PRIVATE tr2_ship_t end_files(tr2_arriving_t *arriving)
{
    char manifest_path[PATH_MAX];
    char arrival_path[PATH_MAX];
    if(tr2_join_path(manifest_path, sizeof(manifest_path), arriving->part, COPY_MANIFEST) < 0 ||
            tr2_join_path(arrival_path, sizeof(arrival_path), arriving->part, ARRIVAL_FILE) < 0) {
        return arriving_failed(arriving, "its path is too long", arriving->part, errno);
    }
    char arriving_path[PATH_MAX];
    if(tr2_join_path(arriving_path, sizeof(arriving_path), arriving->part, ARRIVING_FILE) == 0) {
        unlink(arriving_path);
    }
    unlink(manifest_path);      // of a time that did not end
    unlink(arrival_path);
    json_t *jn_arrival = json_pack("{s:I, s:I, s:s}",
        "arrived_t", (json_int_t)time_in_seconds(),
        "bytes_new", arriving->bytes_new,
        "node_uuid", arriving->node_uuid
    );
    int ret = (tr2_write_json_file(arrival_path, jn_arrival, KEPT_MODE_FILE, FALSE) < 0 ||
        tr2_write_json_file(manifest_path, arriving->jn_manifest, KEPT_MODE_FILE, FALSE) < 0)? -1: 0;
    JSON_DECREF(jn_arrival)
    if(ret < 0) {
        return arriving_failed(arriving, "its manifest cannot be written", manifest_path, errno);
    }
    json_object_set_new(arriving->dirs, manifest_path, json_true());
    json_object_set_new(arriving->dirs, arrival_path, json_true());
    json_object_set_new(arriving->dirs, arriving->part, json_true());
    start_sync(arriving, arriving->dirs);
    arriving->state = ARRIVE_SYNC_WAIT;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t name_kept_copy(tr2_arriving_t *arriving)
{
    char path[PATH_MAX];
    if(tr2_join_path(path, sizeof(path), arriving->base, arriving->copy_id) < 0 || rename(arriving->part, path) < 0) {
        return arriving_failed(arriving, "it is whole, and it cannot be named", arriving->part, errno);
    }
    json_t *jn_base = json_pack("{s:b}", arriving->base, 1);
    char *slash;
    snprintf(path, sizeof(path), "%s", arriving->base);
    for(int up = 0; up < 2 && (slash = strrchr(path, '/')) != NULL && slash != path; up++) {
        *slash = 0;     // the first copy made the directory of its source, and the one of its node
        json_object_set_new(jn_base, path, json_true());
    }
    start_sync(arriving, jn_base);
    JSON_DECREF(jn_base)
    arriving->state = ARRIVE_NAME_WAIT;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  The copies too many: they are few, and each one is a rename(). One that
 *  arrived in the last days does not count, and it stays: a node that sends
 *  bad copies one behind another does not remove a good one in those days
 ***************************************************************************/
PRIVATE void retire_kept_copies(tr2_arriving_t *arriving)
{
    if(arriving->cfg.copies_kept <= 0) {
        return;
    }
    json_t *jn_names = tr2_list_copy_names(arriving->base);
    int seen = 0;
    for(size_t i = json_array_size(jn_names); i > 0; i--) {
        const char *name = json_string_value(json_array_get(jn_names, i - 1));
        if(tr2_is_copy(arriving->base, name) &&
                !arrived_lately(arriving->base, name, arriving->cfg.min_kept_days) &&
                ++seen > arriving->cfg.copies_kept) {
            tr2_retire_copy(arriving->gobj, arriving->base, name);  // Error already logged
        }
    }
    JSON_DECREF(jn_names)
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t arriving_unit(tr2_arriving_t *arriving)
{
    static const char *prefixes[] = {PART_PREFIX, OLD_PREFIX, NULL};
    static const char *old_prefixes[] = {OLD_PREFIX, NULL};

    switch(arriving->state) {
        case ARRIVE_FREE_ROOM:
            if(tr2_remove_unit(arriving->gobj, &arriving->walk, arriving->base, old_prefixes) <= 0) {
                arriving->state = arriving->after_room;     // Error already logged
            }
            return TR2_SHIP_BUSY;
        case ARRIVE_LIST:
            return look_at_list(arriving);
        case ARRIVE_LIST_WAIT:
            return TR2_SHIP_IDLE;
        case ARRIVE_LINK:
            return link_line(arriving);
        case ARRIVE_ASK:
            return ask_line(arriving);
        case ARRIVE_PREPARE:
            return prepare_unit(arriving);
        case ARRIVE_SYNC:
            return end_files(arriving);
        case ARRIVE_SYNC_WAIT:
        case ARRIVE_NAME_WAIT:
            if(!arriving->sync_over) {
                return TR2_SHIP_IDLE;
            }
            arriving->sync_on = FALSE;
            if(arriving->sync_result < 0) {
                return arriving_failed(arriving, "it cannot be written to the disk", arriving->base, EIO);
            }
            arriving->state = arriving->state == ARRIVE_SYNC_WAIT? ARRIVE_NAME:
                arriving->cfg.is_replica? ARRIVE_DONE: ARRIVE_RETIRE;
            return TR2_SHIP_BUSY;
        case ARRIVE_NAME:
            return name_kept_copy(arriving);
        case ARRIVE_RETIRE:
            retire_kept_copies(arriving);
            arriving->state = ARRIVE_CLEAN;
            return TR2_SHIP_BUSY;
        case ARRIVE_CLEAN:
            if(tr2_remove_unit(arriving->gobj, &arriving->walk, arriving->base, prefixes) <= 0) {
                arriving->state = ARRIVE_DONE;  // Error already logged: the next copy tries it again
            }
            return TR2_SHIP_BUSY;
        case ARRIVE_DONE:
            return TR2_SHIP_DONE;
        case ARRIVE_FAILED:
            break;
    }
    return TR2_SHIP_FAILED;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_ship_t tr2_arriving_step(tr2_arriving_t *arriving, int max_ms)
{
    uint64_t t_slice = start_msectimer((uint64_t)max_ms);
    while(1) {
        tr2_ship_t ret = arriving_unit(arriving);
        if(ret != TR2_SHIP_BUSY || test_msectimer(t_slice)) {
            return ret;
        }
    }
}

/***************************************************************************
 *  The first file asked for is not in its store any more: the rounds of the
 *  replica say what happened. Return 0, or -1 with the shipping failed
 ***************************************************************************/
PRIVATE int file_is_gone(tr2_arriving_t *arriving)
{
    asked_t *asked = arriving->asked;
    char path[PATH_MAX];
    if(!arriving->cfg.is_replica || !asked->rel[0]) {
        arriving_failed(arriving, "a file of a copy cannot be gone", asked->rel, 0);
        return -1;
    }
    if(arriving->out >= 0) {
        close(arriving->out);
        arriving->out = -1;
    }
    if(tr2_join_path(path, sizeof(path), arriving->tree, asked->rel) < 0 || (unlink(path) < 0 && errno != ENOENT)) {
        arriving_failed(arriving, "a file that is gone cannot be removed", asked->rel, errno);
        return -1;
    }
    arriving->asked = asked->next;
    if(!arriving->asked) {
        arriving->asked_last = NULL;
    }
    arriving->n_asked--;
    arriving->asked_bytes -= asked->size - asked->offset;
    GBMEM_FREE(asked)
    return 0;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_arriving_data(tr2_arriving_t *arriving, json_t *kw, const char *data, size_t size)
{
    asked_t *asked = arriving->asked;
    json_t *jn_line = json_object_get(kw, "line");
    json_t *jn_offset = json_object_get(kw, "offset");
    const char *sha256 = json_string_value(json_object_get(kw, "sha256"));
    if(arriving->state == ARRIVE_FAILED) {
        return -1;
    }
    if(!asked || !json_is_integer(jn_line) || !json_is_integer(jn_offset) ||
            json_integer_value(jn_line) != asked->line) {
        arriving_failed(arriving, "a part of a file that was not asked for", asked? asked->rel: "", 0);
        return -1;
    }
    const char *name = asked->rel[0]? asked->rel: COPY_LIST;

    json_int_t offset = json_integer_value(jn_offset);
    if(json_is_true(json_object_get(kw, "gone"))) {
        return file_is_gone(arriving);
    }
    BOOL again = (offset == 0 && asked->have > 0 && asked->offset == asked->have && arriving->out < 0)? TRUE: FALSE;
    if(again) {
        /*
         *  The bytes that are here are not the ones of its file
         */
        arriving->asked_bytes += asked->have;
        asked->have = 0;
        asked->offset = 0;
        sha256_init(&asked->hash);
    }
    if(offset != asked->offset || (json_int_t)size > asked->size - offset ||
            (offset + (json_int_t)size == asked->size) != (sha256? TRUE: FALSE)) {
        arriving_failed(arriving, "a part of a file is not the next one", name, 0);
        return -1;
    }

    char path[PATH_MAX];
    if(tr2_join_path(path, sizeof(path), asked->rel[0]? arriving->tree: arriving->part, name) < 0) {
        arriving_failed(arriving, "a path is too long", name, errno);
        return -1;
    }
    if(arriving->out < 0) {
        arriving->out = asked->have > 0?
            open(path, O_WRONLY|O_NOFOLLOW|O_CLOEXEC):
            make_file(arriving, path, asked->rel);
        if(arriving->out < 0) {
            arriving_failed(arriving, "a file cannot be made", name, errno);
            return -1;
        }
    }
    int room = look_at_room(arriving, (json_int_t)size, 0);     // others write in that disk meanwhile
    if(room <= 0) {
        if(room == 0) {
            no_room(arriving, (json_int_t)size);
        }
        return -1;
    }
    if(tr2_write_all(arriving->out, data, size, (off_t)offset) < 0) {
        arriving_failed(arriving, "a file cannot be written", name, errno);
        return -1;
    }
    sha256_update(&asked->hash, data, size);
    asked->offset += (json_int_t)size;
    arriving->asked_bytes -= (json_int_t)size;
    if(!sha256) {
        return 0;
    }

    char hex[SHA256_HEX_LEN + 1];
    sha256_final_hex(&asked->hash, hex, sizeof(hex));
    if(strcmp(hex, asked->rel[0]? sha256: arriving->list_sha256) != 0) {
        arriving_failed(arriving, "a file is not the one that was sent, its sha256 is another one", name, 0);
        unlink(path);
        return -1;
    }
    if(!arriving->cfg.is_replica && fsetxattr(arriving->out, SHA_ATTR, hex, SHA256_HEX_LEN, 0) < 0) {
        arriving_failed(arriving, "the filesystem of the copies cannot keep the sha256 of a file, an extended attribute", name, errno);
        return -1;
    }
    close(arriving->out);
    arriving->out = -1;

    arriving->asked = asked->next;
    if(!arriving->asked) {
        arriving->asked_last = NULL;
    }
    arriving->n_asked--;
    if(asked->rel[0]) {
        json_object_set_new(arriving->to_mark, path, json_integer(asked->mtime));
        arriving->to_mark_bytes += asked->size;
        arriving->files_here++;
        arriving->bytes_here += asked->size;
        arriving->bytes_new += asked->size - asked->have;
    } else {
        json_object_set_new(arriving->dirs, path, json_true());
        arriving->state = ARRIVE_LIST;      // read from the disk, as the one of the last time
    }
    GBMEM_FREE(asked)
    return 0;
}




                    /***************************
                     *      The copies kept
                     ***************************/




/***************************************************************************
 *  A file that is not there, or that is no json, has nothing to say. With any other
 *  errno nobody knows what it says
 ***************************************************************************/
PRIVATE BOOL is_not_read(int err)
{
    return (err != 0 && err != ENOENT && err != ENOTDIR && err != EBADMSG)? TRUE: FALSE;
}

/***************************************************************************
 *  A row of the list of the copies. The fields of a manifest that is not here:
 *  empty. NULL: the result of its check cannot be read, with errno
 ***************************************************************************/
PRIVATE json_t *kept_copy_row(const char *path, const char *name, const char *copy_id, const char *state)
{
    char file_path[PATH_MAX];
    json_t *jn_manifest = NULL;
    json_t *jn_arrival = NULL;
    json_t *jn_check = NULL;
    json_t *jn_owner = NULL;
    json_t *jn_arriving = NULL;
    if(tr2_join_path(file_path, sizeof(file_path), path, COPY_MANIFEST) == 0) {
        jn_manifest = tr2_read_json_file(file_path);
    }
    if(!jn_manifest && tr2_join_path(file_path, sizeof(file_path), path, ARRIVING_FILE) == 0) {
        jn_arriving = tr2_read_json_file(file_path);
        jn_manifest = json_incref(json_object_get(jn_arriving, "manifest"));
    }
    if(tr2_join_path(file_path, sizeof(file_path), path, ARRIVAL_FILE) == 0) {
        jn_arrival = tr2_read_json_file(file_path);
    }
    if(tr2_join_path(file_path, sizeof(file_path), path, CHECK_FILE) == 0) {
        jn_check = tr2_read_json_file(file_path);
        if(!jn_check && is_not_read(errno)) {
            int err = errno;
            JSON_DECREF(jn_manifest)
            JSON_DECREF(jn_arrival)
            JSON_DECREF(jn_arriving)
            errno = err;
            return NULL;
        }
    }
    if(!jn_manifest && tr2_join_path(file_path, sizeof(file_path), path, "../" COPY_OWNER) == 0) {
        jn_owner = tr2_read_json_file(file_path);
    }
    const char *kind = json_string_value(json_object_get(jn_manifest, "kind"));
    const char *origin = json_string_value(json_object_get(jn_manifest? jn_manifest: jn_owner, "directory"));
    const char *node_uuid = json_string_value(json_object_get(jn_arrival? jn_arrival: jn_arriving, "node_uuid"));
    const char *min_read_version = json_string_value(json_object_get(jn_manifest, "min_read_version"));
    const char *check = json_string_value(json_object_get(jn_check, "check"));
    json_t *jn_damaged = json_object_get(jn_check, "damaged");
    json_t *jn_row = json_pack(
        "{s:s, s:s, s:s, s:s, s:s, s:I, s:s, s:I, s:I, s:I, s:I, s:I, s:I, s:s, s:b, s:s, s:s, s:I, s:I, s:o}",
        "node_uuid", node_uuid? node_uuid: "",
        "name", name,
        "kind", kind? kind: "store",
        "origin", origin? origin: "",
        "copy_id", copy_id,
        "t", (json_int_t)atoll(copy_id),
        "state", state,
        "files", json_integer_value(json_object_get(jn_manifest, "files")),
        "bytes", json_integer_value(json_object_get(jn_manifest, "bytes")),
        "bytes_new", json_integer_value(json_object_get(jn_arrival? jn_arrival: jn_arriving, "bytes_new")),
        "files_here", json_integer_value(json_object_get(jn_arriving, "files_here")),
        "bytes_here", json_integer_value(json_object_get(jn_arriving, "bytes_here")),
        "arrived_t", json_integer_value(json_object_get(jn_arrival, "arrived_t")),
        "path", path,
        "encrypted", json_is_true(json_object_get(jn_manifest, "encrypted"))? 1: 0,
        "min_read_version", min_read_version? min_read_version: "",
        "check", check? check: "",
        "checked_t", json_integer_value(json_object_get(jn_check, "checked_t")),
        "damaged_files", json_integer_value(json_object_get(jn_check, "damaged_files")),
        "damaged", json_is_array(jn_damaged)? json_incref(jn_damaged): json_array()
    );
    JSON_DECREF(jn_manifest)
    JSON_DECREF(jn_arrival)
    JSON_DECREF(jn_check)
    JSON_DECREF(jn_owner)
    JSON_DECREF(jn_arriving)
    return jn_row;
}

/***************************************************************************
 *  The rows of the copies cannot be known. Return NULL
 ***************************************************************************/
PRIVATE json_t *copies_not_read(hgobj gobj, json_t *jn_rows, const char *path, int err)     // jn_rows owned
{
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_SYSTEM,
        "msg",          "%s", "Cannot read a directory of the copies of a node",
        "path",         "%s", path,
        "errno",        "%d", err,
        "serrno",       "%s", strerror(err),
        NULL
    );
    JSON_DECREF(jn_rows)
    return NULL;
}

/***************************************************************************
 *  The rows of the copies of a source, whole and arriving. Return 0, or the errno of
 *  what cannot be read, that is in `path`
 ***************************************************************************/
PRIVATE int add_kept_rows(const char *base, const char *name, json_t *jn_rows, char *path, size_t path_size)
{
    snprintf(path, path_size, "%s", base);
    json_t *jn_names = tr2_list_copy_names(base);
    int err = is_not_read(errno)? errno: 0;
    size_t idx; json_t *jn_name;
    json_array_foreach(jn_names, idx, jn_name) {
        const char *copy_id = json_string_value(jn_name);
        if(err != 0 || tr2_join_path(path, path_size, base, copy_id) < 0) {
            break;
        }
        json_t *jn_row = tr2_is_copy(base, copy_id)? kept_copy_row(path, name, copy_id, "whole"): NULL;
        if(jn_row) {
            json_array_append_new(jn_rows, jn_row);
        } else {
            err = is_not_read(errno)? errno: 0;
        }
    }
    JSON_DECREF(jn_names)
    if(err != 0) {
        return err;
    }

    snprintf(path, path_size, "%s", base);
    DIR *dir = opendir(base);
    if(!dir) {
        return is_not_read(errno)? errno: 0;
    }
    struct dirent *entry;
    while(err == 0 && (errno = 0, entry = readdir(dir)) != NULL) {
        const char *copy_id = entry->d_name + strlen(PART_PREFIX);
        if(strncmp(entry->d_name, PART_PREFIX, strlen(PART_PREFIX)) != 0 || !tr2_is_copy_id(copy_id) ||
                tr2_join_path(path, path_size, base, entry->d_name) < 0) {
            continue;
        }
        json_t *jn_row = kept_copy_row(path, name, copy_id, "arriving");
        if(jn_row) {
            json_array_append_new(jn_rows, jn_row);
        } else {
            err = errno;
        }
    }
    if(err == 0) {
        err = errno;
    }
    closedir(dir);
    return err;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC json_t *tr2_list_kept_copies(hgobj gobj, const char *node_directory, const char *name)
{
    json_t *jn_rows = json_array();
    DIR *dir = opendir(node_directory);
    if(!dir) {
        return errno == ENOENT? jn_rows: copies_not_read(gobj, jn_rows, node_directory, errno);
    }
    struct dirent *entry;
    while((errno = 0, entry = readdir(dir)) != NULL) {
        char base[PATH_MAX];
        char path[PATH_MAX];
        struct stat st;
        if(!tr2_is_plain_name(entry->d_name) || (!empty_string(name) && strcmp(entry->d_name, name) != 0) ||
                strcmp(entry->d_name, "lost+found") == 0 ||     // of root, in the root of a disk
                tr2_join_path(base, sizeof(base), node_directory, entry->d_name) < 0 ||
                tr2_join_path(path, sizeof(path), base, COPY_OWNER) < 0) {
            continue;   // of somebody else
        }
        if(lstat(path, &st) < 0) {
            if(!is_not_read(errno)) {
                continue;   // of somebody else
            }
            int err = errno;
            closedir(dir);
            return copies_not_read(gobj, jn_rows, path, err);
        }
        int err = add_kept_rows(base, entry->d_name, jn_rows, path, sizeof(path));
        if(err != 0) {
            closedir(dir);
            return copies_not_read(gobj, jn_rows, path, err);
        }
    }
    int err = errno;
    closedir(dir);
    return err == 0? jn_rows: copies_not_read(gobj, jn_rows, node_directory, err);
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC int tr2_delete_kept_copy(hgobj gobj, const char *node_directory, const char *name, const char *copy_id)
{
    char base[PATH_MAX];
    char part[PATH_MAX];
    char part_name[NAME_MAX + 1];
    struct stat st;
    int ret = -1;
    if(tr2_is_plain_name(name) && tr2_is_copy_id(copy_id) &&
            tr2_join_path(base, sizeof(base), node_directory, name) == 0) {
        snprintf(part_name, sizeof(part_name), PART_PREFIX "%s", copy_id);
        if(tr2_is_copy(base, copy_id)) {
            ret = tr2_retire_copy(gobj, base, copy_id);     // Error already logged
        } else if(tr2_join_path(part, sizeof(part), base, part_name) == 0 && lstat(part, &st) == 0) {
            char old[PATH_MAX];
            snprintf(part_name, sizeof(part_name), OLD_PREFIX "%s", copy_id);
            ret = (tr2_join_path(old, sizeof(old), base, part_name) == 0)? rename(part, old): -1;
            if(ret < 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_SYSTEM,
                    "msg",          "%s", "Cannot delete a copy that is arriving",
                    "path",         "%s", part,
                    "errno",        "%d", errno,
                    "serrno",       "%s", strerror(errno),
                    NULL
                );
            }
        } else {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "There is no copy with that id",
                "directory",    "%s", base,
                "copy_id",      "%s", copy_id,
                NULL
            );
        }
        return ret;
    }
    gobj_log_error(gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "The name of a copy, or its id, is not good",
        "name",         "%s", name,
        "copy_id",      "%s", copy_id,
        NULL
    );
    return -1;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_removal_t *tr2_open_removal(hgobj gobj, const char *node_directory, const char *name)
{
    tr2_removal_t *removal = GBMEM_MALLOC(sizeof(tr2_removal_t));
    if(!removal || tr2_join_path(removal->base, sizeof(removal->base), node_directory, name) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot remove the files of a deleted copy",
            "directory",    "%s", node_directory,
            "name",         "%s", name,
            NULL
        );
        GBMEM_FREE(removal)
        return NULL;
    }
    removal->gobj = gobj;
    return removal;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC tr2_ship_t tr2_removal_step(tr2_removal_t *removal, int max_ms)
{
    static const char *prefixes[] = {OLD_PREFIX, NULL};
    uint64_t t_slice = start_msectimer((uint64_t)max_ms);
    while(1) {
        int ret = tr2_remove_unit(removal->gobj, &removal->walk, removal->base, prefixes);
        if(ret <= 0) {
            return ret < 0? TR2_SHIP_FAILED: TR2_SHIP_DONE;     // Error already logged
        }
        if(test_msectimer(t_slice)) {
            return TR2_SHIP_BUSY;
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_close_removal(tr2_removal_t *removal)
{
    if(removal) {
        tr2_walk_close(&removal->walk);
        GBMEM_FREE(removal)
    }
}




                    /***************************
                     *      The check
                     ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int check_failed(tr2_check_t *check, const char *cause, int err)
{
    gobj_log_error(check->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", err? MSGSET_SYSTEM: MSGSET_TRANGER,
        "msg",          "%s", "Cannot check a kept copy",
        "path",         "%s", check->path,
        "cause",        "%s", cause,
        "errno",        "%d", err,
        "serrno",       "%s", err? strerror(err): "",
        NULL
    );
    return -1;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_check_t *tr2_open_check(hgobj gobj, const char *copy_path)
{
    tr2_check_t *check = GBMEM_MALLOC(sizeof(tr2_check_t));
    if(!check) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory to check a kept copy",
            "path",         "%s", copy_path,
            NULL
        );
        return NULL;
    }
    check->gobj = gobj;
    check->fd = -1;
    check->line = GBMEM_MALLOC(COPY_LINE_SIZE);
    check->bf = GBMEM_MALLOC(COPY_IO_SIZE);
    check->jn_damaged = json_array();
    char path[PATH_MAX];
    int ret = 0;
    if(!check->line || !check->bf || !check->jn_damaged) {
        ret = check_failed(check, "no memory", ENOMEM);
    } else if(snprintf(check->path, sizeof(check->path), "%s", copy_path) >= (int)sizeof(check->path) ||
            tr2_join_path(check->tree, sizeof(check->tree), copy_path, COPY_TREE) < 0 ||
            tr2_join_path(path, sizeof(path), copy_path, COPY_LIST) < 0) {
        ret = check_failed(check, "path too long", ENAMETOOLONG);
    } else if(!(check->list = fopen(path, "re")) && errno != ENOENT) {
        ret = check_failed(check, "its list cannot be opened", errno);
    }
    if(ret == 0) {
        sha256_init(&check->hash);
        if(!is_directory(check->tree)) {
            ret = check_failed(check, "it is not a copy", 0);
        } else if(check->list) {
            posix_fadvise(fileno(check->list), 0, 0, POSIX_FADV_DONTNEED);  // read it from the disk
        }
    }
    if(ret < 0) {
        tr2_close_check(check);
        return NULL;    // Error already logged
    }
    return check;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC void tr2_close_check(tr2_check_t *check)
{
    if(!check) {
        return;
    }
    if(check->list) {
        fclose(check->list);
    }
    if(check->fd >= 0) {
        close(check->fd);
    }
    JSON_DECREF(check->jn_damaged)
    GBMEM_FREE(check->line)
    GBMEM_FREE(check->bf)
    GBMEM_FREE(check)
}

/***************************************************************************
 *  `bad_bytes`: what is in the file is not what arrived, so no copy links it
 *  again. The list is a file too, with its name in the copy and not in the tree
 ***************************************************************************/
PRIVATE void file_is_damaged(tr2_check_t *check, const char *cause, BOOL bad_bytes)
{
    char path[PATH_MAX];
    gobj_log_error(check->gobj, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_TRANGER,
        "msg",          "%s", "A file of a kept copy is damaged",
        "copy",         "%s", check->path,
        "path",         "%s", check->rel,
        "cause",        "%s", cause,
        NULL
    );
    if(bad_bytes && tr2_join_path(path, sizeof(path), check->list_read? check->tree: check->path, check->rel) == 0) {
        lremovexattr(path, SHA_ATTR);
    }
    check->damaged_files++;
    if(json_array_size(check->jn_damaged) < DAMAGED_SAID) {
        json_array_append_new(check->jn_damaged, json_string(check->rel));
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t end_check(tr2_check_t *check)
{
    check->checked_t = (json_int_t)time_in_seconds();
    json_t *jn_report = tr2_check_report(check);
    int ret = replace_json_file(check->path, CHECK_FILE, jn_report, TRUE);
    JSON_DECREF(jn_report)
    if(ret < 0) {
        check->checked_t = 0;
        check_failed(check, "its result cannot be written", errno);
        return TR2_SHIP_FAILED;
    }
    return TR2_SHIP_DONE;
}

/***************************************************************************
 *  With a bad list nobody knows what the copy had: the check ends here
 ***************************************************************************/
PRIVATE tr2_ship_t list_is_damaged(tr2_check_t *check, const char *cause)
{
    if(!is_directory(check->tree)) {
        check_failed(check, "it was deleted", 0);
        return TR2_SHIP_FAILED;
    }
    check->list_read = FALSE;
    snprintf(check->rel, sizeof(check->rel), COPY_LIST);
    file_is_damaged(check, cause, TRUE);
    return end_check(check);
}

/***************************************************************************
 *  The list has its own sha256, as any file that arrived
 ***************************************************************************/
PRIVATE tr2_ship_t check_list(tr2_check_t *check)
{
    char path[PATH_MAX];
    char hex[SHA256_HEX_LEN + 1];
    if(!check->list) {
        return list_is_damaged(check, "it is not there");
    }
    size_t got = fread(check->bf, 1, COPY_IO_SIZE, check->list);
    if(got > 0) {
        sha256_update(&check->hash, check->bf, got);
        return TR2_SHIP_BUSY;
    }
    if(ferror(check->list)) {
        return list_is_damaged(check, strerror(errno));
    }
    sha256_final_hex(&check->hash, hex, sizeof(hex));
    if(tr2_join_path(path, sizeof(path), check->path, COPY_LIST) < 0 || !read_sha256(path, check->sha256) ||
            strcmp(hex, check->sha256) != 0) {
        return list_is_damaged(check, "its sha256 is not the one that it had when it arrived");
    }
    rewind(check->list);
    check->list_read = TRUE;
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  Is it all that the copy had?
 ***************************************************************************/
PRIVATE tr2_ship_t end_of_list(tr2_check_t *check)
{
    char path[PATH_MAX];
    json_t *jn_manifest = tr2_join_path(path, sizeof(path), check->path, COPY_MANIFEST) == 0?
        tr2_read_json_file(path): NULL;
    if(!jn_manifest) {
        check_failed(check, "it has no manifest that can be read, or it was deleted", errno);
        return TR2_SHIP_FAILED;
    }
    BOOL same = (json_integer_value(json_object_get(jn_manifest, "files")) == check->files &&
        json_integer_value(json_object_get(jn_manifest, "bytes")) == check->bytes)? TRUE: FALSE;
    JSON_DECREF(jn_manifest)
    return same? end_check(check): list_is_damaged(check, "it is not the one of its manifest");
}

/***************************************************************************
 *  A file or a directory of the list that cannot be opened. An error of this
 *  machine (no descriptors, no memory) says nothing of the copy
 ***************************************************************************/
PRIVATE tr2_ship_t entry_not_opened(tr2_check_t *check, int err)
{
    if(check->fd >= 0) {
        close(check->fd);
        check->fd = -1;
    }
    if(!is_directory(check->tree)) {
        check_failed(check, "it was deleted", 0);
        return TR2_SHIP_FAILED;
    }
    if(err != ENOENT && err != ENOTDIR && err != ELOOP && err != EIO) {
        check_failed(check, check->rel, err);
        return TR2_SHIP_FAILED;
    }
    file_is_damaged(check, strerror(err), err == EIO);
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE tr2_ship_t check_unit(tr2_check_t *check)
{
    if(!check->list_read) {
        return check_list(check);
    }
    if(check->fd >= 0) {
        ssize_t got = check->left > 0?
            read(check->fd, check->bf, check->left < COPY_IO_SIZE? (size_t)check->left: COPY_IO_SIZE): 0;
        if(got < 0 && errno == EINTR) {
            return TR2_SHIP_BUSY;
        }
        if(got > 0) {
            sha256_update(&check->hash, check->bf, (size_t)got);
            check->left -= got;
            return TR2_SHIP_BUSY;
        }
        if(got < 0 && errno != EIO) {
            check_failed(check, check->rel, errno);
            return TR2_SHIP_FAILED;
        }
        char hex[SHA256_HEX_LEN + 1];
        sha256_final_hex(&check->hash, hex, sizeof(hex));
        if(got < 0 || check->left > 0) {
            file_is_damaged(check, got < 0? strerror(errno): "it is shorter than its list says", TRUE);
        } else if(strcmp(hex, check->sha256) != 0) {
            file_is_damaged(check, "its sha256 is not the one that it had when it arrived", TRUE);
        }
        close(check->fd);
        check->fd = -1;
        return TR2_SHIP_BUSY;
    }

    json_t *jn_line = NULL;
    const char *name = NULL;
    json_int_t size = 0;
    json_int_t mtime = 0;
    int ret = tr2_read_list_line(check->list, check->line, &jn_line, &name, &size, &mtime);
    if(ret == 0) {
        return end_of_list(check);
    }
    if(ret < 0 || !tr2_path_is_inside(name) || strlen(name) >= sizeof(check->rel)) {
        JSON_DECREF(jn_line)
        return list_is_damaged(check, "it has a line that is not of a list");
    }
    snprintf(check->rel, sizeof(check->rel), "%s", name);
    JSON_DECREF(jn_line)

    char path[PATH_MAX];
    struct stat st;
    size_t len = strlen(check->rel);
    if(len > 0 && check->rel[len - 1] == '/') {
        if(tr2_join_path(path, sizeof(path), check->tree, check->rel) < 0) {
            return entry_not_opened(check, errno);
        }
        path[strlen(path) - 1] = 0;     // with its '/', a link to a directory is one
        if(lstat(path, &st) < 0) {
            return entry_not_opened(check, errno);
        }
        if(!S_ISDIR(st.st_mode)) {
            file_is_damaged(check, "it is not a directory", FALSE);
        }
        return TR2_SHIP_BUSY;
    }
    check->files++;
    check->bytes += size;
    if(tr2_join_path(path, sizeof(path), check->tree, check->rel) < 0 ||
            (check->fd = open(path, O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC)) < 0 ||
            fstat(check->fd, &st) < 0) {
        return entry_not_opened(check, errno);
    }
    if(!S_ISREG(st.st_mode)) {
        file_is_damaged(check, "it is not a file", FALSE);
    } else if((json_int_t)st.st_size != size) {
        file_is_damaged(check, "its size is not the one of its list", TRUE);
    } else if(size > 0 && !read_sha256(path, check->sha256)) {
        file_is_damaged(check, "it has no sha256: it was damaged in another check, or the attribute was lost", FALSE);
    } else if(size > 0) {
        /*
         *  Read it from the disk, and not from the memory of the system
         */
        posix_fadvise(check->fd, 0, 0, POSIX_FADV_DONTNEED);
        check->left = size;
        sha256_init(&check->hash);
        return TR2_SHIP_BUSY;
    }
    if(check->fd >= 0) {
        close(check->fd);
        check->fd = -1;
    }
    return TR2_SHIP_BUSY;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
PUBLIC tr2_ship_t tr2_check_step(tr2_check_t *check, int max_ms)
{
    if(check->checked_t) {
        return TR2_SHIP_DONE;
    }
    uint64_t t_slice = start_msectimer((uint64_t)max_ms);
    while(1) {
        tr2_ship_t ret = check_unit(check);
        if(ret != TR2_SHIP_BUSY || test_msectimer(t_slice)) {
            return ret;
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *tr2_check_report(tr2_check_t *check)
{
    return json_pack("{s:I, s:s, s:I, s:O}",
        "checked_t", check->checked_t,
        "check", !check->checked_t? "checking": check->damaged_files > 0? "damaged": "ok",
        "damaged_files", check->damaged_files,
        "damaged", check->jn_damaged
    );
}
