/****************************************************************************
 *          tr2_zip.c
 *
 *          The compressed content of a file of a key, `<file_id>.zjson`.
 *          The format is in tr2_zip.h, and what the store does with it in
 *          DESIGN-compression.md.
 *
 *          A file is written once, whole, with another name, and renamed:
 *          nothing here changes one that is in its place. So a reader needs
 *          no lock, and a file whose trailer is good has all its blocks.
 *
 *          The files open to read share the memory of a few blocks (blocks[]):
 *          a list of a key reads its records in order, and each block is
 *          decompressed once for all of them.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <sys/stat.h>

#define ZSTD_STATIC_LINKING_ONLY    // the *_advanced() that take an allocator
#include <zstd.h>

#include <gobj.h>
#include <helpers.h>
#include <gbmem.h>

#include "tr2_cipher.h"
#include "tr2_zip.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define ZIP_BLOCKS_KEPT     8               // of all the files, 64 KB each one
#define ZIP_MAX_SIZE        0x7FFFFFFF      // of a block, plain or stored
#define ZIP_WRITEBACK_SIZE  (1024*1024)     // the kernel is told to write each time

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct {
    uint64_t offset;        // in the content
    uint64_t file_offset;   // in the .zjson
    uint32_t stored_size;
    uint32_t size;          // in the content
} zentry_t;

struct tr2_zfile_s {
    int fd;
    int tail_fd;            // -1: none, or not asked yet
    BOOL sealed;
    uint32_t n_blocks;
    uint64_t content_size;
    char *table;            // gbmem, as it is in the file. NULL with no blocks
    uint8_t seal_head[TR2_FRAME_HEADER_SIZE];   // sealed: of the frame of the table
};

typedef struct {
    tr2_zfile_t *zfile;     // NULL: free
    uint32_t idx;
    uint64_t offset;
    uint32_t size;
    uint64_t used;          // the larger, the later
    char *bf;               // gbmem
    size_t bf_size;
} zblock_t;

struct tr2_zwriter_s {
    hgobj gobj;
    int fd;
    char *path;             // gbmem
    BOOL sealed;
    ZSTD_CCtx *cctx;
    uint64_t file_offset;   // where the next block goes
    uint64_t content_end;   // the end of the last block in the content
    uint64_t written_back;
    char *table;            // gbmem
    size_t table_size;      // of its memory
    uint32_t n_blocks;
    char *zbf;              // gbmem: the zstd frame
    size_t zbf_size;
    uint8_t *frame;         // gbmem: the zstd frame, sealed
    size_t frame_size;
    char *check;            // gbmem: what was stored, read back
    size_t check_size;
};

/***************************************************************
 *              Prototypes
 ***************************************************************/

/***************************************************************
 *              Data
 *
 *  All of it is freed when the last file is closed
 ***************************************************************/
int tr2_zfiles_opened = 0;
PRIVATE int dctx_users = 0;             // the open files and the writers
PRIVATE tr2_zfile_t **zfiles = NULL;    // the open files, by their descriptor
PRIVATE int zfiles_size = 0;
PRIVATE zblock_t blocks[ZIP_BLOCKS_KEPT];
PRIVATE uint64_t blocks_clock = 0;
PRIVATE int last_block = 0;             // the one of the last read
PRIVATE ZSTD_DCtx *dctx = NULL;

/***************************************************************************
 *  The memory of zstd is the memory of Yuneta
 ***************************************************************************/
PRIVATE void *zstd_malloc(void *opaque, size_t size)
{
    return gbmem_malloc(size);
}

PRIVATE void zstd_free(void *opaque, void *p)
{
    if(p) {
        gbmem_free(p);
    }
}

PRIVATE const ZSTD_customMem zstd_mem = {zstd_malloc, zstd_free, NULL};

/***************************************************************************
 *  A buffer of at least `size` bytes. What it held is lost
 ***************************************************************************/
PRIVATE BOOL grow_buffer(char **bf, size_t *bf_size, size_t size)
{
    if(size <= *bf_size) {
        return TRUE;
    }
    if(*bf) {
        gbmem_free(*bf);
    }
    *bf_size = 0;
    *bf = gbmem_malloc(size);
    if(!*bf) {
        return FALSE;   // Error already logged
    }
    *bf_size = size;
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void put_u32(char *p, uint32_t v)
{
    v = htonl(v);
    memcpy(p, &v, sizeof(v));
}

PRIVATE void put_u64(char *p, uint64_t v)
{
    v = htonll(v);
    memcpy(p, &v, sizeof(v));
}

PRIVATE uint32_t get_u32(const char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return ntohl(v);
}

PRIVATE uint64_t get_u64(const char *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return ntohll(v);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void get_entry(const char *table, uint32_t idx, zentry_t *entry)
{
    const char *p = table + (size_t)idx * TR2_ZIP_ENTRY_SIZE;
    entry->offset = get_u64(p);
    entry->file_offset = get_u64(p + 8);
    entry->stored_size = get_u32(p + 16);
    entry->size = get_u32(p + 20);
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL read_all(int fd, char *bf, size_t size, uint64_t offset)
{
    size_t done = 0;
    while(done < size) {
        ssize_t ln = pread(fd, bf + done, size - done, (off_t)(offset + done));
        if(ln < 0 && errno == EINTR) {
            continue;
        }
        if(ln <= 0) {
            if(ln == 0) {
                errno = EBADMSG;    // the file is shorter than what it says
            }
            return FALSE;
        }
        done += (size_t)ln;
    }
    return TRUE;
}

PRIVATE BOOL write_all(int fd, const char *bf, size_t size)
{
    size_t done = 0;
    while(done < size) {
        ssize_t ln = write(fd, bf + done, size - done);
        if(ln < 0 && errno == EINTR) {
            continue;
        }
        if(ln <= 0) {
            if(ln == 0) {
                errno = ENOSPC;
            }
            return FALSE;
        }
        done += (size_t)ln;
    }
    return TRUE;
}

/***************************************************************************
 *  The context to decompress, one for the process while somebody uses it
 ***************************************************************************/
PRIVATE BOOL use_dctx(void)
{
    if(!dctx) {
        dctx = ZSTD_createDCtx_advanced(zstd_mem);
        if(!dctx) {
            return FALSE;   // Error already logged
        }
    }
    dctx_users++;
    return TRUE;
}

PRIVATE void leave_dctx(void)
{
    dctx_users--;
    if(dctx_users == 0) {
        ZSTD_freeDCtx(dctx);
        dctx = NULL;
    }
}

/***************************************************************************
 *  Unpack a block, or the table: `stored` is what the file has, and `bf`
 *  has room for `size` bytes, what it must give
 ***************************************************************************/
PRIVATE BOOL unpack(
    hgobj gobj,
    BOOL sealed,
    const char *stored,
    size_t stored_size,
    uint64_t offset,
    uint64_t t,
    uint64_t tm,
    const tr2_zip_crypt_t *crypt,
    char *bf,
    size_t size,
    const char **pwhy
)
{
    char *opened = NULL;
    if(sealed) {
        if(!crypt || !crypt->open) {
            *pwhy = tr2_cipher_strerror(TR2_CIPHER_NO_KEY);
            return FALSE;
        }
        opened = gbmem_malloc(stored_size);
        if(!opened) {
            *pwhy = "no memory";    // Error already logged
            return FALSE;
        }
        int ln = crypt->open(
            gobj, crypt->user_data, offset, t, tm, (const uint8_t *)stored, stored_size, opened
        );
        if(ln < 0) {
            gbmem_free(opened);
            *pwhy = tr2_cipher_strerror(ln);
            return FALSE;
        }
        stored = opened;
        stored_size = (size_t)ln;
    }

    size_t ln = ZSTD_decompressDCtx(dctx, bf, size, stored, stored_size);
    if(opened) {
        gbmem_free(opened);
    }
    if(ZSTD_isError(ln)) {
        *pwhy = ZSTD_getErrorName(ln);
        return FALSE;
    }
    if(ln != size) {
        *pwhy = "a block has not the size that its table says";
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  Read the trailer: is it a file of this format, whole?
 ***************************************************************************/
PRIVATE BOOL read_trailer(
    int fd,
    uint64_t *ptable_offset,
    uint32_t *ptable_stored,
    uint32_t *pn_blocks,
    uint64_t *pcontent_size
)
{
    struct stat st;
    char trailer[TR2_ZIP_TRAILER_SIZE];
    if(fstat(fd, &st) < 0) {
        return FALSE;
    }
    uint64_t size = (uint64_t)st.st_size;
    if(size < TR2_ZIP_HEADER_SIZE + TR2_ZIP_TRAILER_SIZE) {
        errno = EBADMSG;
        return FALSE;
    }
    uint64_t end = size - TR2_ZIP_TRAILER_SIZE;
    if(!read_all(fd, trailer, sizeof(trailer), end)) {
        return FALSE;
    }
    *ptable_offset = get_u64(trailer);
    *ptable_stored = get_u32(trailer + 8);
    *pn_blocks = get_u32(trailer + 12);
    *pcontent_size = get_u64(trailer + 16);
    if(memcmp(trailer + 24, TR2_ZIP_END_MAGIC, 8) != 0 ||
            *pcontent_size > INT64_MAX ||
            *ptable_offset < TR2_ZIP_HEADER_SIZE ||
            *ptable_offset > end ||
            *ptable_stored != end - *ptable_offset) {
        errno = EBADMSG;
        return FALSE;
    }
    return TRUE;
}

/***************************************************************************
 *  The table must describe blocks that follow one another, in the file and
 *  in the content: a table that does not is refused here, once, and the
 *  reads trust it
 ***************************************************************************/
PRIVATE BOOL table_is_good(
    const char *table,
    uint32_t n_blocks,
    uint64_t table_offset,
    uint64_t content_size
)
{
    uint64_t file_end = TR2_ZIP_HEADER_SIZE;
    uint64_t content_end = 0;
    for(uint32_t i = 0; i < n_blocks; i++) {
        zentry_t entry;
        get_entry(table, i, &entry);
        if(entry.size == 0 || entry.size > ZIP_MAX_SIZE ||
                entry.stored_size == 0 || entry.stored_size > ZIP_MAX_SIZE ||
                entry.file_offset != file_end ||
                entry.stored_size > table_offset - file_end ||
                entry.offset < content_end ||
                entry.offset > content_size ||
                entry.size > content_size - entry.offset) {
            return FALSE;
        }
        file_end += entry.stored_size;
        content_end = entry.offset + entry.size;
    }
    return file_end == table_offset;
}

/***************************************************************************
 *  With no file open there is no memory
 ***************************************************************************/
PRIVATE void free_zfiles_if_none(void)
{
    if(tr2_zfiles_opened == 0 && zfiles) {
        gbmem_free(zfiles);
        zfiles = NULL;
        zfiles_size = 0;
    }
}

/***************************************************************************
 *
 ***************************************************************************/
tr2_zfile_t *tr2_zfile_open(
    hgobj gobj,
    const char *path,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
)
{
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        if(errno != ENOENT) {
            *pwhy = "open() FAILED";
        }
        return NULL;
    }

    char header[TR2_ZIP_HEADER_SIZE];
    uint64_t table_offset;
    uint32_t table_stored;
    uint32_t n_blocks;
    uint64_t content_size;
    if(!read_all(fd, header, sizeof(header), 0) ||
            !read_trailer(fd, &table_offset, &table_stored, &n_blocks, &content_size)) {
        int err = errno;
        close(fd);
        *pwhy = (err == EBADMSG)? "it is not a whole compressed file": "read FAILED";
        errno = err;
        return NULL;
    }
    if(memcmp(header, TR2_ZIP_MAGIC, 8) != 0 ||
            header[8] != TR2_ZIP_VERSION ||
            header[9] != TR2_ZIP_CODEC_ZSTD ||
            (header[10] & ~TR2_ZIP_SEALED) != 0) {
        close(fd);
        *pwhy = "it is not a compressed file, or a later version of Yuneta wrote it";
        errno = EBADMSG;
        return NULL;
    }
    BOOL sealed = (header[10] & TR2_ZIP_SEALED)? TRUE: FALSE;

    if(fd >= zfiles_size) {
        int new_size = MAX(fd + 1, zfiles_size? 2*zfiles_size: 256);
        tr2_zfile_t **p = gbmem_realloc(zfiles, (size_t)new_size * sizeof(*p));
        if(!p) {
            close(fd);
            *pwhy = "no memory";    // Error already logged
            errno = ENOMEM;
            return NULL;
        }
        memset(p + zfiles_size, 0, (size_t)(new_size - zfiles_size) * sizeof(*p));
        zfiles = p;
        zfiles_size = new_size;
    }

    tr2_zfile_t *zfile = gbmem_malloc(sizeof(*zfile));
    if(!zfile || !use_dctx()) {
        if(zfile) {
            gbmem_free(zfile);
        }
        free_zfiles_if_none();
        close(fd);
        *pwhy = "no memory";    // Error already logged
        errno = ENOMEM;
        return NULL;
    }
    memset(zfile, 0, sizeof(*zfile));
    zfile->fd = fd;
    zfile->tail_fd = -1;
    zfile->sealed = sealed;
    zfile->n_blocks = n_blocks;
    zfile->content_size = content_size;
    zfiles[fd] = zfile;
    tr2_zfiles_opened++;

    size_t table_size = (size_t)n_blocks * TR2_ZIP_ENTRY_SIZE;
    char *stored = NULL;
    int err = EBADMSG;
    BOOL good = FALSE;
    do {
        if(table_stored == 0 || table_stored > ZIP_MAX_SIZE || table_size > ZIP_MAX_SIZE) {
            *pwhy = "its table is not good";
            break;
        }
        stored = gbmem_malloc(table_stored);
        zfile->table = gbmem_malloc(table_size + 1);    // a file with no blocks has a table too
        if(!stored || !zfile->table) {
            *pwhy = "no memory";    // Error already logged
            err = ENOMEM;
            break;
        }
        if(!read_all(fd, stored, table_stored, table_offset)) {
            *pwhy = "read of its table FAILED";
            err = errno;
            break;
        }
        if(!unpack(
                gobj, sealed, stored, table_stored, content_size, n_blocks, TR2_ZIP_TM_TABLE,
                crypt, zfile->table, table_size, pwhy)) {
            break;
        }
        if(!table_is_good(zfile->table, n_blocks, table_offset, content_size)) {
            *pwhy = "its table is not good";
            break;
        }
        if(sealed) {
            memcpy(zfile->seal_head, stored, sizeof(zfile->seal_head));     // it was opened: it is whole
        }
        good = TRUE;
    } while(0);

    if(stored) {
        gbmem_free(stored);
    }
    if(!good) {
        tr2_zfile_close(zfile);
        errno = err;
        return NULL;
    }
    return zfile;
}

/***************************************************************************
 *
 ***************************************************************************/
void tr2_zfile_close(tr2_zfile_t *zfile)
{
    zfiles[zfile->fd] = NULL;
    tr2_zfiles_opened--;
    free_zfiles_if_none();

    for(int i = 0; i < ZIP_BLOCKS_KEPT; i++) {
        if(blocks[i].zfile == zfile) {
            if(zfile->sealed) {
                explicit_bzero(blocks[i].bf, blocks[i].bf_size);
            }
            blocks[i].zfile = NULL;
        }
        if(tr2_zfiles_opened == 0 && blocks[i].bf) {
            gbmem_free(blocks[i].bf);
            blocks[i].bf = NULL;
            blocks[i].bf_size = 0;
        }
    }

    close(zfile->fd);
    if(zfile->tail_fd >= 0) {
        close(zfile->tail_fd);
    }
    if(zfile->table) {
        gbmem_free(zfile->table);
    }
    gbmem_free(zfile);
    leave_dctx();
}

/***************************************************************************
 *
 ***************************************************************************/
tr2_zfile_t *tr2_zfile_of_fd(int fd)
{
    return (fd >= 0 && fd < zfiles_size)? zfiles[fd]: NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
void tr2_zip_forget_blocks(void)
{
    for(int i = 0; i < ZIP_BLOCKS_KEPT; i++) {
        if(blocks[i].zfile && blocks[i].zfile->sealed) {
            explicit_bzero(blocks[i].bf, blocks[i].bf_size);
            blocks[i].zfile = NULL;
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
int tr2_zfile_fd(tr2_zfile_t *zfile)
{
    return zfile->fd;
}

BOOL tr2_zfile_is_sealed(tr2_zfile_t *zfile)
{
    return zfile->sealed;
}

uint64_t tr2_zfile_content_size(tr2_zfile_t *zfile)
{
    return zfile->content_size;
}

uint32_t tr2_zfile_blocks(tr2_zfile_t *zfile)
{
    return zfile->n_blocks;
}

const uint8_t *tr2_zfile_seal_head(tr2_zfile_t *zfile)
{
    return zfile->seal_head;
}

int tr2_zfile_tail(tr2_zfile_t *zfile)
{
    return zfile->tail_fd;
}

void tr2_zfile_set_tail(tr2_zfile_t *zfile, int fd)
{
    if(zfile->tail_fd >= 0 && zfile->tail_fd != fd) {
        close(zfile->tail_fd);
    }
    zfile->tail_fd = fd;
}

/***************************************************************************
 *  The memory of a block: the one that has it, or the one not used for the
 *  longest time, with the block read into it
 ***************************************************************************/
PRIVATE zblock_t *load_block(
    hgobj gobj,
    tr2_zfile_t *zfile,
    uint32_t idx,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
)
{
    zblock_t *block = &blocks[0];
    for(int i = 0; i < ZIP_BLOCKS_KEPT; i++) {
        if(blocks[i].zfile == zfile && blocks[i].idx == idx) {
            blocks[i].used = ++blocks_clock;
            return &blocks[i];
        }
        if(block->zfile && (!blocks[i].zfile || blocks[i].used < block->used)) {
            block = &blocks[i];
        }
    }

    zentry_t entry;
    get_entry(zfile->table, idx, &entry);

    block->zfile = NULL;
    if(block->bf_size > 4*TR2_ZIP_BLOCK_SIZE && entry.size <= TR2_ZIP_BLOCK_SIZE) {
        gbmem_free(block->bf);  // the memory of a large record is not kept
        block->bf = NULL;
        block->bf_size = 0;
    }
    char *stored = gbmem_malloc(entry.stored_size);
    if(!stored || !grow_buffer(&block->bf, &block->bf_size, MAX(entry.size, TR2_ZIP_BLOCK_SIZE))) {
        if(stored) {
            gbmem_free(stored);
        }
        *pwhy = "no memory";    // Error already logged
        return NULL;
    }
    if(!read_all(zfile->fd, stored, entry.stored_size, entry.file_offset)) {
        gbmem_free(stored);
        *pwhy = "read of a block FAILED";
        return NULL;
    }
    BOOL good = unpack(
        gobj, zfile->sealed, stored, entry.stored_size, entry.offset, entry.size, TR2_ZIP_TM_BLOCK,
        crypt, block->bf, entry.size, pwhy
    );
    gbmem_free(stored);
    if(!good) {
        return NULL;
    }
    block->zfile = zfile;
    block->idx = idx;
    block->offset = entry.offset;
    block->size = entry.size;
    block->used = ++blocks_clock;
    return block;
}

/***************************************************************************
 *
 ***************************************************************************/
const char *tr2_zfile_read(
    hgobj gobj,
    tr2_zfile_t *zfile,
    uint64_t offset,
    uint64_t size,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
)
{
    if(size == 0) {
        *pwhy = "the row of the record says that it has no content";
        return NULL;
    }

    /*
     *  A list reads one record after another: the last block used first
     */
    zblock_t *last = &blocks[last_block];
    if(last->zfile == zfile && offset >= last->offset &&
            offset - last->offset <= last->size && size <= last->size - (offset - last->offset)) {
        last->used = ++blocks_clock;
        return last->bf + (offset - last->offset);
    }

    uint32_t lo = 0;
    uint32_t hi = zfile->n_blocks;      // the first block that starts after `offset`
    while(lo < hi) {
        uint32_t mid = lo + (hi - lo)/2;
        if(get_u64(zfile->table + (size_t)mid * TR2_ZIP_ENTRY_SIZE) <= offset) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if(lo > 0) {
        zentry_t entry;
        get_entry(zfile->table, lo - 1, &entry);
        if(offset - entry.offset <= entry.size && size <= entry.size - (offset - entry.offset)) {
            zblock_t *block = load_block(gobj, zfile, lo - 1, crypt, pwhy);
            if(!block) {
                return NULL;
            }
            last_block = (int)(block - blocks);
            return block->bf + (offset - block->offset);
        }
    }
    *pwhy = "no block has the record";
    return NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
void tr2_zfile_block_place(tr2_zfile_t *zfile, uint32_t idx, uint64_t *poffset, size_t *psize)
{
    zentry_t entry;
    get_entry(zfile->table, idx, &entry);
    *poffset = entry.offset;
    *psize = entry.size;
}

/***************************************************************************
 *
 ***************************************************************************/
const char *tr2_zfile_read_block(
    hgobj gobj,
    tr2_zfile_t *zfile,
    uint32_t idx,
    uint64_t *poffset,
    size_t *psize,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
)
{
    if(idx >= zfile->n_blocks) {
        *pwhy = "no such block";
        return NULL;
    }
    zblock_t *block = load_block(gobj, zfile, idx, crypt, pwhy);
    if(!block) {
        return NULL;
    }
    *poffset = block->offset;
    *psize = block->size;
    return block->bf;
}

/***************************************************************************
 *
 ***************************************************************************/
int tr2_zip_content_size(const char *path, uint64_t *pcontent_size)
{
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        return -1;
    }
    uint64_t table_offset;
    uint32_t table_stored;
    uint32_t n_blocks;
    BOOL good = read_trailer(fd, &table_offset, &table_stored, &n_blocks, pcontent_size);
    int err = errno;
    close(fd);
    if(!good) {
        errno = err;
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  See the header
 ***************************************************************************/
int tr2_zip_seal_head(const char *path, uint8_t *seal_head)
{
    int fd = open(path, O_RDONLY|O_CLOEXEC);
    if(fd < 0) {
        return -1;
    }
    char header[TR2_ZIP_HEADER_SIZE];
    uint64_t table_offset;
    uint32_t table_stored;
    uint32_t n_blocks;
    uint64_t content_size;
    int ret = -1;
    if(read_all(fd, header, sizeof(header), 0) &&
            read_trailer(fd, &table_offset, &table_stored, &n_blocks, &content_size)) {
        if(!(header[10] & TR2_ZIP_SEALED)) {
            ret = 0;
        } else if(table_stored < TR2_FRAME_HEADER_SIZE) {
            errno = EBADMSG;
        } else if(read_all(fd, (char *)seal_head, TR2_FRAME_HEADER_SIZE, table_offset)) {
            ret = 1;
        }
    }
    int err = errno;
    close(fd);
    errno = err;
    return ret;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE void free_writer(tr2_zwriter_t *zwriter)
{
    if(zwriter->cctx) {
        ZSTD_freeCCtx(zwriter->cctx);
        leave_dctx();
    }
    if(zwriter->fd >= 0) {
        close(zwriter->fd);
    }
    char *bfs[] = {
        zwriter->path, zwriter->table, zwriter->zbf, (char *)zwriter->frame, zwriter->check
    };
    for(size_t i = 0; i < ARRAY_SIZE(bfs); i++) {
        if(bfs[i]) {
            gbmem_free(bfs[i]);
        }
    }
    gbmem_free(zwriter);
}

/***************************************************************************
 *
 ***************************************************************************/
void tr2_zwriter_abort(tr2_zwriter_t *zwriter)
{
    if(zwriter->path && zwriter->fd >= 0 && unlink(zwriter->path) < 0 && errno != ENOENT) {
        gobj_log_error(zwriter->gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot remove a compressed file not finished, unlink() FAILED",
            "path",         "%s", zwriter->path,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
    free_writer(zwriter);
}

/***************************************************************************
 *
 ***************************************************************************/
tr2_zwriter_t *tr2_zwriter_open(
    hgobj gobj,
    const char *path,
    int permission,
    BOOL sealed,
    const char **pwhy
)
{
    tr2_zwriter_t *zwriter = gbmem_malloc(sizeof(*zwriter));
    if(!zwriter) {
        *pwhy = "no memory";    // Error already logged
        return NULL;
    }
    memset(zwriter, 0, sizeof(*zwriter));
    zwriter->gobj = gobj;
    zwriter->sealed = sealed;
    zwriter->fd = -1;
    zwriter->path = gbmem_strdup(path);
    if(!zwriter->path || !use_dctx()) {
        *pwhy = "no memory";    // Error already logged
        free_writer(zwriter);
        return NULL;
    }
    zwriter->cctx = ZSTD_createCCtx_advanced(zstd_mem);
    if(!zwriter->cctx) {
        *pwhy = "no memory";    // Error already logged
        leave_dctx();
        free_writer(zwriter);
        return NULL;
    }
    ZSTD_CCtx_setParameter(zwriter->cctx, ZSTD_c_compressionLevel, TR2_ZIP_LEVEL);
    ZSTD_CCtx_setParameter(zwriter->cctx, ZSTD_c_checksumFlag, 1);

    if(unlink(path) == 0 || errno == ENOENT) {      // one that a crash left
        zwriter->fd = open(path, O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW|O_CLOEXEC, permission);
    }
    if(zwriter->fd < 0) {
        *pwhy = "the file cannot be created";
        free_writer(zwriter);
        return NULL;
    }
    char header[TR2_ZIP_HEADER_SIZE] = {0};
    memcpy(header, TR2_ZIP_MAGIC, 8);
    header[8] = TR2_ZIP_VERSION;
    header[9] = TR2_ZIP_CODEC_ZSTD;
    header[10] = sealed? TR2_ZIP_SEALED: 0;
    if(fchmod(zwriter->fd, permission) < 0 || !write_all(zwriter->fd, header, sizeof(header))) {
        *pwhy = "write FAILED";
        tr2_zwriter_abort(zwriter);
        return NULL;
    }
    zwriter->file_offset = sizeof(header);
    return zwriter;
}

/***************************************************************************
 *  Pack a block, or the table, and write it. What goes to the file is
 *  unpacked again and compared before. Return the stored size, 0 when it fails
 ***************************************************************************/
PRIVATE size_t pack_and_write(
    tr2_zwriter_t *zwriter,
    const char *content,
    size_t size,
    uint64_t offset,
    uint64_t t,
    uint64_t tm,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
)
{
    size_t bound = ZSTD_compressBound(size);
    if(size > ZIP_MAX_SIZE || bound + TR2_FRAME_MAX_OVERHEAD > ZIP_MAX_SIZE) {
        *pwhy = "a record is too large to be compressed";
        return 0;
    }
    if(!grow_buffer(&zwriter->zbf, &zwriter->zbf_size, bound) ||
            !grow_buffer(&zwriter->check, &zwriter->check_size, size + 1)) {
        *pwhy = "no memory";    // Error already logged
        return 0;
    }
    size_t ln = ZSTD_compress2(zwriter->cctx, zwriter->zbf, zwriter->zbf_size, content, size);
    if(ZSTD_isError(ln)) {
        *pwhy = ZSTD_getErrorName(ln);
        return 0;
    }

    const char *stored = zwriter->zbf;
    if(zwriter->sealed) {
        char *frame = (char *)zwriter->frame;
        BOOL grown = grow_buffer(&frame, &zwriter->frame_size, bound + TR2_FRAME_MAX_OVERHEAD);
        zwriter->frame = (uint8_t *)frame;
        if(!grown) {
            *pwhy = "no memory";    // Error already logged
            return 0;
        }
        int sealed = (crypt && crypt->seal)?
            crypt->seal(
                zwriter->gobj, crypt->user_data, offset, t, tm, zwriter->zbf, ln, zwriter->frame
            ): TR2_CIPHER_NO_KEY;
        if(sealed < 0) {
            *pwhy = tr2_cipher_strerror(sealed);
            return 0;
        }
        stored = (const char *)zwriter->frame;
        ln = (size_t)sealed;
    }

    if(!unpack(
            zwriter->gobj, zwriter->sealed, stored, ln, offset, t, tm,
            crypt, zwriter->check, size, pwhy)) {
        return 0;
    }
    if(size > 0 && memcmp(zwriter->check, content, size) != 0) {
        *pwhy = "a block does not give back what it was made of";
        return 0;
    }

    if(!write_all(zwriter->fd, stored, ln)) {
        *pwhy = "write FAILED";
        return 0;
    }
    zwriter->file_offset += ln;

    /*
     *  The kernel starts to write now what the fsync() of the end would
     *  wait for. It is only advice: that fsync() is the one that answers
     */
    if(zwriter->file_offset - zwriter->written_back >= ZIP_WRITEBACK_SIZE) {
        sync_file_range(zwriter->fd,
            (off_t)zwriter->written_back,
            (off_t)(zwriter->file_offset - zwriter->written_back),
            SYNC_FILE_RANGE_WRITE
        );
        zwriter->written_back = zwriter->file_offset;
    }
    return ln;
}

/***************************************************************************
 *  A new entry in the table
 ***************************************************************************/
PRIVATE BOOL add_entry(
    tr2_zwriter_t *zwriter,
    uint64_t offset,
    uint64_t file_offset,
    size_t stored_size,
    size_t size
)
{
    size_t at = (size_t)zwriter->n_blocks * TR2_ZIP_ENTRY_SIZE;
    if(at + TR2_ZIP_ENTRY_SIZE > zwriter->table_size) {
        size_t new_size = zwriter->table_size? zwriter->table_size * 2: 64 * TR2_ZIP_ENTRY_SIZE;
        char *table = zwriter->table?
            gbmem_realloc(zwriter->table, new_size): gbmem_malloc(new_size);
        if(!table) {
            return FALSE;   // Error already logged
        }
        zwriter->table = table;
        zwriter->table_size = new_size;
    }
    char *p = zwriter->table + at;
    put_u64(p, offset);
    put_u64(p + 8, file_offset);
    put_u32(p + 16, (uint32_t)stored_size);
    put_u32(p + 20, (uint32_t)size);
    zwriter->n_blocks++;
    zwriter->content_end = offset + size;
    return TRUE;
}

/***************************************************************************
 *
 ***************************************************************************/
int tr2_zwriter_add(
    tr2_zwriter_t *zwriter,
    uint64_t offset,
    const char *content,
    size_t size,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
)
{
    if(size == 0 || offset < zwriter->content_end) {
        *pwhy = "the records are not in order";
        return -1;
    }
    uint64_t file_offset = zwriter->file_offset;
    size_t ln = pack_and_write(
        zwriter, content, size, offset, size, TR2_ZIP_TM_BLOCK, crypt, pwhy
    );
    if(ln == 0) {
        return -1;
    }
    if(!add_entry(zwriter, offset, file_offset, ln, size)) {
        *pwhy = "no memory";    // Error already logged
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
int tr2_zwriter_copy(
    tr2_zwriter_t *zwriter,
    tr2_zfile_t *zfile,
    uint32_t idx,
    const char **pwhy
)
{
    if(idx >= zfile->n_blocks || zfile->sealed != zwriter->sealed) {
        *pwhy = "a block that cannot be copied";
        return -1;
    }
    zentry_t entry;
    get_entry(zfile->table, idx, &entry);
    if(entry.offset < zwriter->content_end) {
        *pwhy = "the records are not in order";
        return -1;
    }
    if(!grow_buffer(&zwriter->zbf, &zwriter->zbf_size, entry.stored_size)) {
        *pwhy = "no memory";    // Error already logged
        return -1;
    }
    if(!read_all(zfile->fd, zwriter->zbf, entry.stored_size, entry.file_offset)) {
        *pwhy = "read of a block FAILED";
        return -1;
    }
    if(!write_all(zwriter->fd, zwriter->zbf, entry.stored_size)) {
        *pwhy = "write FAILED";
        return -1;
    }
    uint64_t file_offset = zwriter->file_offset;
    zwriter->file_offset += entry.stored_size;
    if(!add_entry(zwriter, entry.offset, file_offset, entry.stored_size, entry.size)) {
        *pwhy = "no memory";    // Error already logged
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
int64_t tr2_zwriter_finish(
    tr2_zwriter_t *zwriter,
    uint64_t content_size,
    const tr2_zip_crypt_t *crypt,
    const char **pwhy
)
{
    uint64_t table_offset = zwriter->file_offset;
    size_t ln = 0;
    if(content_size < zwriter->content_end) {
        *pwhy = "the records do not fit in the size of their content";
    } else {
        ln = pack_and_write(
            zwriter,
            zwriter->table? zwriter->table: "",
            (size_t)zwriter->n_blocks * TR2_ZIP_ENTRY_SIZE,
            content_size,
            zwriter->n_blocks,
            TR2_ZIP_TM_TABLE,
            crypt,
            pwhy
        );
    }
    if(ln == 0) {
        tr2_zwriter_abort(zwriter);
        return -1;
    }

    char trailer[TR2_ZIP_TRAILER_SIZE];
    put_u64(trailer, table_offset);
    put_u32(trailer + 8, (uint32_t)ln);
    put_u32(trailer + 12, zwriter->n_blocks);
    put_u64(trailer + 16, content_size);
    memcpy(trailer + 24, TR2_ZIP_END_MAGIC, 8);
    if(!write_all(zwriter->fd, trailer, sizeof(trailer)) || fsync(zwriter->fd) < 0) {
        *pwhy = "write FAILED";
        tr2_zwriter_abort(zwriter);
        return -1;
    }
    int64_t file_size = (int64_t)(zwriter->file_offset + sizeof(trailer));
    free_writer(zwriter);
    return file_size;
}
