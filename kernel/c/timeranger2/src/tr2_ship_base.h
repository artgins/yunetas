/****************************************************************************
 *          tr2_ship_base.h
 *
 *          The base of a replica (tr2_replica.c) goes to another machine as a
 *          copy does (tr2_ship.c), with two differences: its files are the
 *          ones of a store that goes on, so they can be renamed, replaced or
 *          removed before they are read, and the keeper takes what it has from
 *          a tree that changed after it arrived, with no sha256 in its files.
 *
 *          Internal of timeranger2.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gtypes.h>

#include "tr2_ship.h"

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              The node of the store
 ***************************************************************/
typedef enum {
    TR2_FILE_FAILED = -1,   // logged, or said by who opens it
    TR2_FILE_GONE = 0,      // it was removed or replaced after the list: a later round says it
    TR2_FILE_OPEN,
    TR2_FILE_WAIT           // it is not there, and nobody said why yet: ask again later
} tr2_file_t;

/*
 *  Open to read the file that had the path `rel` in the list, with that inode and
 *  that time of birth, and `size` bytes or more. LLONG_MAX: it was cut while it was
 *  read, so it is only asked which round says it
 */
typedef tr2_file_t (*tr2_open_file_t)(
    void *user_data,
    const char *rel,
    json_int_t ino,
    json_int_t born,
    json_int_t size,
    int *fd
);

/*
 *  The list of an epoch of a journal (`epoch_path`), as a copy. `jn_manifest`
 *  has the fields of the manifest of a copy.
 */
PUBLIC tr2_outgoing_t *tr2_open_outgoing_base(
    hgobj gobj,
    const char *epoch_path,
    const char *name,
    json_t *jn_manifest,    // owned
    tr2_open_file_t open_file,
    void *user_data
);

/***************************************************************
 *              Tools of the keeper
 ***************************************************************/
#define KEPT_MODE_DIR       02770
#define KEPT_MODE_FILE      0660

#define REPLICA_ACK_BYTES   (256*1024)  // the keeper says what it took of a round each so many bytes

/*
 *  Write a text. One that does not fit is cut, and never inside a UTF-8 character: no json
 *  takes that
 */
PUBLIC void tr2_say(char *bf, size_t size, const char *format, ...) JANSSON_ATTRS((format(printf, 3, 4)));
#define tr2_say_why(why, ...) tr2_say(why, TR2_SHIP_WHY_SIZE, __VA_ARGS__)

PUBLIC BOOL tr2_is_no_space(int err);

/*
 *  A name that is one directory, and not a hidden one
 */
PUBLIC BOOL tr2_is_plain_name(const char *name);

/*
 *  Can a path of a peer be one of a tree of here? The limits of its length and
 *  of its depth too
 */
PUBLIC BOOL tr2_is_good_path(const char *rel);

PUBLIC BOOL tr2_is_sha256(const char *text);

/*
 *  The directory `base` is of the copies, or of the replica, of ONE directory of
 *  its node. It is made. Return 0, or -1 with `why` (TR2_SHIP_WHY_SIZE)
 */
PUBLIC int tr2_own_kept_directory(const char *base, const char *directory, char *why, BOOL *own_fault, BOOL *no_space);
PUBLIC int tr2_count_sources(const char *node_directory);

/*
 *  The manifest of a peer, with its fields and types. NULL: it is not good. Return
 *  is yours
 */
PUBLIC json_t *tr2_take_manifest(json_t *jn_said, const char *copy_id);

PUBLIC int tr2_set_mtime(const char *path, json_int_t mtime);   // 0, or -1 with errno
PUBLIC int tr2_write_all(int fd, const char *bf, size_t size, off_t offset);    // 0, or -1 with errno

/*
 *  Is there room for `bytes` and `files` more, with `percent` of the disk and of its
 *  inodes free after them? 1, 0, or -1 with errno
 */
PUBLIC int tr2_look_at_room(const char *path, json_int_t bytes, json_int_t files, double percent);

#ifdef __cplusplus
}
#endif
