/****************************************************************************
 *          tr2_zip.h
 *
 *          The compressed content of a file of a key, `<file_id>.zjson`.
 *          Internal to the store: timeranger2.c is its only caller.
 *          See tr2_zip.c and DESIGN-compression.md.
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
 *  The file (numbers are big endian, as in a md2):
 *
 *      header    16   magic "TR2ZJSON", version, codec, flags, 5 bytes 0
 *      blocks         one after another
 *      table          one entry of 24 bytes per block, packed as a block
 *      trailer   32   offset of the table (8), its stored size (4), number
 *                     of blocks (4), size of the content (8), magic "NOSJZ2RT"
 *
 *      entry     24   offset in the content (8), offset in this file (8),
 *                     stored size (4), size in the content (4)
 *
 *  A block holds whole records: a stretch of the content file it replaces,
 *  with the same offsets, so the rows of the md2 are not touched. It is a
 *  zstd frame with its checksum. In a file with TR2_ZIP_SEALED the zstd
 *  frame is inside the frame of an encrypted record (tr2_cipher.h), and the
 *  records it holds are plain inside it: each one at the offset and with
 *  the size of its row, the bytes that its own frame took filled with 0.
 */
#define TR2_ZIP_EXT             "zjson"
#define TR2_ZIP_MAGIC           "TR2ZJSON"
#define TR2_ZIP_END_MAGIC       "NOSJZ2RT"
#define TR2_ZIP_VERSION         1
#define TR2_ZIP_CODEC_ZSTD      1
#define TR2_ZIP_SEALED          0x01
#define TR2_ZIP_HEADER_SIZE     16
#define TR2_ZIP_TRAILER_SIZE    32
#define TR2_ZIP_ENTRY_SIZE      24
#define TR2_ZIP_BLOCK_SIZE      (64*1024)   /* of content. A larger record has a block of its own */
#define TR2_ZIP_LEVEL           1           /* the best of 9 real files, and the only compressor of our libzstd */

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct tr2_zfile_s tr2_zfile_t;
typedef struct tr2_zwriter_s tr2_zwriter_t;

/*
 *  The cipher of a sealed file, given by timeranger2.c. `offset`, `t` and
 *  `tm` are authenticated: the place of the block in the content, its size,
 *  and TR2_ZIP_TM_*. Both return a length, or a TR2_CIPHER_* below 0.
 */
#define TR2_ZIP_TM_BLOCK        0
#define TR2_ZIP_TM_TABLE        1
typedef struct {
    void *user_data;
    int (*seal)(
        hgobj gobj,
        void *user_data,
        uint64_t offset,
        uint64_t t,
        uint64_t tm,
        const char *plain,
        size_t plain_len,
        uint8_t *frame      // plain_len + TR2_FRAME_MAX_OVERHEAD
    );
    int (*open)(
        hgobj gobj,
        void *user_data,
        uint64_t offset,
        uint64_t t,
        uint64_t tm,
        const uint8_t *frame,
        size_t frame_len,
        char *plain         // frame_len
    );
} tr2_zip_crypt_t;

/***************************************************************
 *              Data
 ***************************************************************/
extern int tr2_zfiles_opened;   // of this process. 0: nobody pays for the compression

/***************************************************************
 *              Prototypes
 *
 *  Nothing is logged here but the lack of memory: a function that fails
 *  says why in `*pwhy`, and its caller logs it with the topic and the key.
 ***************************************************************/

/*-----------------------------------------------------*
 *  To read
 *-----------------------------------------------------*/

/*
 *  Open `path`. NULL: with errno ENOENT there is no such file (`*pwhy` is
 *  not touched). With another errno the file is not good.
 */
tr2_zfile_t *tr2_zfile_open(
    hgobj gobj,
    const char *path,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
);
void tr2_zfile_close(tr2_zfile_t *zfile);       // its descriptor and its tail too

/*
 *  The open file whose descriptor is `fd`, NULL if none
 */
tr2_zfile_t *tr2_zfile_of_fd(int fd);

/*
 *  The blocks of sealed files that are kept in memory are zeroed: the keys
 *  that opened them change, or go away
 */
void tr2_zip_forget_blocks(void);

int tr2_zfile_fd(tr2_zfile_t *zfile);
BOOL tr2_zfile_is_sealed(tr2_zfile_t *zfile);
uint64_t tr2_zfile_content_size(tr2_zfile_t *zfile);
uint32_t tr2_zfile_blocks(tr2_zfile_t *zfile);

/*
 *  A sealed file: the header of the frame of its table (tr2_cipher.h), that
 *  names the keyring. All the frames of a file are of one keyring.
 */
const uint8_t *tr2_zfile_seal_head(tr2_zfile_t *zfile);

/*
 *  The descriptor of the content file that goes on after the compressed
 *  content (records appended later), -1 if none. The zfile owns it.
 */
int tr2_zfile_tail(tr2_zfile_t *zfile);
void tr2_zfile_set_tail(tr2_zfile_t *zfile, int fd);

/*
 *  `size` bytes of the content at `offset`. They are in the memory of a
 *  block: good until the next call. NULL when they cannot be read.
 */
const char *tr2_zfile_read(
    hgobj gobj,
    tr2_zfile_t *zfile,
    uint64_t offset,
    uint64_t size,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
);

/*
 *  A whole block, and its place in the content. The place alone needs no
 *  read; `idx` is below tr2_zfile_blocks()
 */
void tr2_zfile_block_place(tr2_zfile_t *zfile, uint32_t idx, uint64_t *poffset, size_t *psize);
const char *tr2_zfile_read_block(
    hgobj gobj,
    tr2_zfile_t *zfile,
    uint32_t idx,
    uint64_t *poffset,
    size_t *psize,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
);

/*
 *  The size of the content that a file compressed holds, read from its
 *  trailer. Return 0, or -1 with errno: ENOENT there is no such file, EBADMSG
 *  it is not a good one.
 */
int tr2_zip_content_size(const char *path, uint64_t *pcontent_size);

/*
 *  Is it encrypted? 1: yes, and `seal_head` (TR2_FRAME_HEADER_SIZE bytes) is
 *  the header of the frame of its table, that names the keyring. 0: no. -1,
 *  with errno: it cannot be read. No key is needed.
 */
int tr2_zip_seal_head(const char *path, uint8_t *seal_head);

/*-----------------------------------------------------*
 *  To write: a new file, made with another name
 *-----------------------------------------------------*/
tr2_zwriter_t *tr2_zwriter_open(
    hgobj gobj,
    const char *path,
    int permission,
    BOOL sealed,
    const char **pwhy
);

/*
 *  Add a block. The bytes that go to the file are decrypted, decompressed and
 *  compared with `content` before they are written. Blocks go in the order of
 *  their offsets.
 */
int tr2_zwriter_add(
    tr2_zwriter_t *zwriter,
    uint64_t offset,
    const char *content,
    size_t size,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
);

/*
 *  Add a block of another file as it is stored. Both are sealed, or none.
 */
int tr2_zwriter_copy(
    tr2_zwriter_t *zwriter,
    tr2_zfile_t *zfile,
    uint32_t idx,
    const char **pwhy
);

/*
 *  Write the table and the trailer, and fsync() the file. Return its size,
 *  or -1. The writer is freed in both cases, and when it fails the file is
 *  removed.
 */
int64_t tr2_zwriter_finish(
    tr2_zwriter_t *zwriter,
    uint64_t content_size,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
);
void tr2_zwriter_abort(tr2_zwriter_t *zwriter);     // the file is removed

#ifdef __cplusplus
}
#endif
