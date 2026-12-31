/****************************************************************************
 *          tr2_cipher.h
 *
 *          The encryption at rest of timeranger2: the keyring of a tranger
 *          and the frame of an encrypted record (sf_cipher_record).
 *          Internal to the store: timeranger2.c is its only caller. At the
 *          end, what timeranger2.c does with the cipher for tr_treedb.c.
 *          See tr2_cipher.c and DESIGN-encryption-at-rest.md.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <gobj.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Constants
 ***************************************************************/
/*
 *  The frame of an encrypted record:
 *
 *      offset  size  field
 *      0       1     frame version (TR2_FRAME_VERSION)
 *      1       1     suite (TR2_SUITE_*)
 *      2       2     key version, big endian (1 to 65535)
 *      4       12    nonce, random
 *      16      n     ciphertext of the content (the json text, no NUL)
 *      16+n    16    tag
 *
 *  Associated data, authenticated and not stored in the frame: the topic
 *  name, the key, the file id, the offset of the frame in its file, and the
 *  two times of its md2 row, __t__ and __tm__ (the 44 bits of each one that
 *  a row keeps). The flags of the row are not: they change after the append
 *  (tranger2_write_user_flag(), tranger2_delete_instance()).
 */
#define TR2_FRAME_VERSION       1
#define TR2_FRAME_HEADER_SIZE   16
#define TR2_FRAME_TAG_SIZE      16
#define TR2_FRAME_OVERHEAD      (TR2_FRAME_HEADER_SIZE + TR2_FRAME_TAG_SIZE)

/*
 *  The frame of a record of a GROUP (a set of keys of the store with a
 *  keyring of their own, see tranger2_set_groups_dir()):
 *
 *      offset  size  field
 *      0       1     frame version (TR2_FRAME_VERSION_GROUP)
 *      1       1     suite
 *      2       2     key version of the group, big endian
 *      4       8     group id: the first bytes of HMAC-SHA256("tr2-group", name)
 *      12      12    nonce, random
 *      24      n     ciphertext of the content
 *      24+n    16    tag
 *
 *  Its first 12 bytes are associated data too.
 */
#define TR2_FRAME_VERSION_GROUP         2
#define TR2_GROUP_ID_SIZE               8
#define TR2_FRAME_GROUP_HEADER_SIZE     24
#define TR2_FRAME_GROUP_OVERHEAD        (TR2_FRAME_GROUP_HEADER_SIZE + TR2_FRAME_TAG_SIZE)
#define TR2_FRAME_MAX_OVERHEAD          TR2_FRAME_GROUP_OVERHEAD
#define TR2_STORE_KEY_SIZE      32

#define TR2_SUITE_AES_256_GCM           1
#define TR2_SUITE_CHACHA20_POLY1305     2

/*
 *  What tr2_cipher_open() and tr2_cipher_check_frame() return below 0
 */
#define TR2_CIPHER_BAD_FRAME    (-1)    /* not a frame: size, version or suite */
#define TR2_CIPHER_NO_KEY       (-2)    /* no keyring, or not the key version of the frame */
#define TR2_CIPHER_BAD_TAG      (-3)    /* the tag does not verify: other key, other place, or changed bytes */
#define TR2_CIPHER_FAILED       (-4)    /* the library failed (logged) */
/*
 *  Only from the seal of timeranger2.c: the key of the record has a group,
 *  and the tranger has no directory of the keys of the groups
 */
#define TR2_CIPHER_NO_GROUPS_DIR (-5)
/*
 *  Only from the seal of timeranger2.c too: the keys of the group of the
 *  record were deleted (its mark is there, see TR2_GONE_SUFFIX)
 */
#define TR2_CIPHER_GROUP_GONE   (-6)
/*
 *  And too: the store used the keys of the group, and their file is not
 *  there
 */
#define TR2_CIPHER_GROUP_LOST   (-7)

/*
 *  A file of keys, and the mark that its delete leaves beside it: the same
 *  name with another suffix of the same length. The mark holds the last
 *  version of the deleted keys and the fingerprint of each one,
 *  {"last_version": 1, "fingerprints": {"1": "<32 hex digits>"}}, never a
 *  key. While it
 *  is there and the file of keys is not, no master makes the group again by
 *  itself, and the keys that its keeper makes go on from that version.
 */
#define TR2_KEYS_SUFFIX         ".keys"
#define TR2_GONE_SUFFIX         ".gone"

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct tr2_keyring_s tr2_keyring_t;

/***************************************************************
 *              Prototypes
 *
 *  Not PUBLIC: these functions are for timeranger2.c and tr2_cipher.c
 *  alone, and this header is not installed. The public API is in
 *  timeranger2.h (tranger2_set_keys() and the calls after it).
 ***************************************************************/
/*
 *  The cipher as timeranger2.c knows it: only through these functions,
 *  handed by tranger2_set_keys() (tr2_cipher.c) with the keyring it made.
 *  So timeranger2.c has no reference to tr2_cipher.c, and a binary that
 *  never gives keys to a store does not link the crypto library.
 */
typedef struct {
    void (*destroy)(tr2_keyring_t *keyring);
    int (*current)(tr2_keyring_t *keyring);
    json_t *(*versions)(tr2_keyring_t *keyring);
    json_t *(*fingerprints)(hgobj gobj, tr2_keyring_t *keyring);    // {"1": "<32 hex digits>"}, NULL logged
    json_t *(*fingerprint)(hgobj gobj, tr2_keyring_t *keyring);     // of all its keys, a string. NULL logged
    int (*seal)(
        hgobj gobj,
        tr2_keyring_t *keyring,
        const char *topic_name,
        const char *key,
        const char *file_id,
        uint64_t offset,
        uint64_t t,
        uint64_t tm,
        const char *plain,
        size_t plain_len,
        uint8_t *frame
    );  // the length of the frame, or a TR2_CIPHER_* below 0
    int (*open)(
        hgobj gobj,
        tr2_keyring_t *keyring,
        const char *topic_name,
        const char *key,
        const char *file_id,
        uint64_t offset,
        uint64_t t,
        uint64_t tm,
        const uint8_t *frame,
        size_t frame_len,
        char *plain
    );
    int (*group_id)(hgobj gobj, const char *group, uint8_t id[TR2_GROUP_ID_SIZE]);
    tr2_keyring_t *(*load)(hgobj gobj, const char *path, const char *group);
    int (*make_file)(hgobj gobj, const char *path);
    int (*set_keys_from_file)(json_t *tranger, const char *path);
} tr2_cipher_ops_t;

/*
 *  In timeranger2.c: put a keyring (owned) in a tranger, or take it away
 *  (NULL). Only tranger2_set_keys() calls it.
 */
int tranger2_install_keyring(
    json_t *tranger,
    tr2_keyring_t *keyring,
    BOOL encrypt,
    const tr2_cipher_ops_t *ops
);

/*
 *  In timeranger2.c: the file that a tranger has its keys from, NULL when it
 *  has them from no file. `stamp`: tranger2_keys_stamp() of before the file
 *  was read. A replica looks at it again (replica_looks_at_keys()).
 */
json_int_t tranger2_keys_stamp(const char *path);
void tranger2_note_keys_file(json_t *tranger, const char *path, json_int_t stamp);

/*
 *  In timeranger2.c: the directory of the keys of the groups. Only
 *  tranger2_set_groups_dir() calls it.
 */
int tranger2_install_groups_dir(
    json_t *tranger,
    const char *directory,
    BOOL autocreate,
    const tr2_cipher_ops_t *ops
);

/*
 *  In timeranger2.c: is the path of some keys outside the directory of the
 *  store? 0, or -1 (logged)
 */
int tranger2_check_keys_place(json_t *tranger, const char *path);

/*
 *  In timeranger2.c, for tr_treedb.c: the bytes of a file that a treedb
 *  keeps beside its topics (`.blobs`), encrypted as a record of `key` in
 *  `topic_name`: the same keys, those of its group too, in a place that no
 *  record has. `topic_name` is an open topic.
 *
 *  tranger2_topic_encrypts(): do its new records go encrypted? 1, 0, or -1
 *  (logged) when it is not open.
 *  tranger2_seal_bytes(): the frame, yours (gbmem_free()), or NULL (logged):
 *  nothing can be written.
 *  tranger2_open_bytes(): the length of the bytes, put in `plain`
 *  (`frame_len` bytes are enough), or a TR2_CIPHER_* below 0, not logged. A
 *  failure for the key or the tag counts in "not_read" of
 *  tranger2_keys_info(), as the one of a record.
 */
int tranger2_topic_encrypts(json_t *tranger, const char *topic_name);
uint8_t *tranger2_seal_bytes(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    const char *bytes,
    size_t len,
    size_t *frame_len
);
int tranger2_open_bytes(
    json_t *tranger,
    const char *topic_name,
    const char *key,
    const uint8_t *frame,
    size_t frame_len,
    char *plain
);

/*
 *  Is it the first byte of a frame (of the store or of a group)?
 */
static inline BOOL tr2_is_frame_version(uint8_t first)
{
    return (first == TR2_FRAME_VERSION || first == TR2_FRAME_VERSION_GROUP)? TRUE: FALSE;
}

/*
 *  Is it the header of a frame this code reads? `frame` has at least
 *  TR2_FRAME_HEADER_SIZE bytes, `frame_len` is the size of the whole frame.
 *  Return 0 or TR2_CIPHER_BAD_FRAME. No key is needed.
 */
static inline int tr2_cipher_check_frame(const uint8_t *frame, size_t frame_len)
{
    if(!frame || frame_len < TR2_FRAME_OVERHEAD + 1 || frame_len > 0x7FFFFFFF) {
        return TR2_CIPHER_BAD_FRAME;
    }
    if(frame[0] == TR2_FRAME_VERSION_GROUP) {
        if(frame_len < TR2_FRAME_GROUP_OVERHEAD + 1) {
            return TR2_CIPHER_BAD_FRAME;
        }
    } else if(frame[0] != TR2_FRAME_VERSION) {
        return TR2_CIPHER_BAD_FRAME;
    }
    if(frame[1] != TR2_SUITE_AES_256_GCM && frame[1] != TR2_SUITE_CHACHA20_POLY1305) {
        return TR2_CIPHER_BAD_FRAME;
    }
    if(frame[2] == 0 && frame[3] == 0) {
        return TR2_CIPHER_BAD_FRAME;
    }
    return 0;
}

/*
 *  The key version that a frame names (0 when it is not a frame)
 */
static inline int tr2_cipher_frame_key_version(const uint8_t *frame, size_t frame_len)
{
    if(tr2_cipher_check_frame(frame, frame_len) < 0) {
        return 0;
    }
    return (frame[2] << 8) | frame[3];
}

/*
 *  The text of a TR2_CIPHER_* for a log
 */
static inline const char *tr2_cipher_strerror(int error)
{
    switch(error) {
        case TR2_CIPHER_BAD_FRAME:
            return "its content is not the frame of an encrypted record";
        case TR2_CIPHER_NO_KEY:
            return "the store has not the key of the record (tranger2_set_keys), or the group of the record is locked";
        case TR2_CIPHER_BAD_TAG:
            return "its tag does not verify: another key, a record moved, or its bytes or its time changed";
        case TR2_CIPHER_FAILED:
            return "the crypto library failed";
        case TR2_CIPHER_NO_GROUPS_DIR:
            return "its key is of a group, and the store has no directory of the keys of the groups (tranger2_set_groups_dir): a record of a group is never written with the key of the store";
        case TR2_CIPHER_GROUP_GONE:
            return "the keys of its group were deleted, so the group is locked: only its keeper makes new ones (create-store-key of the agent)";
        case TR2_CIPHER_GROUP_LOST:
            return "the store used the keys of its group, and their file is not in the directory of the groups: bring it back, no other keys are made in its place";
        default:
            return "";
    }
}

#ifdef __cplusplus
}
#endif
