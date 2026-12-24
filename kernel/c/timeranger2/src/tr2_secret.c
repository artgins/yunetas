/****************************************************************************
 *          tr2_secret.c
 *
 *          The memory of the keys of the encryption at rest.
 *
 *          A core dump is a copy of the memory of a process, and it is
 *          taken to another machine to look at a crash. A key in it opens
 *          the store. So the keys that a process holds live in pages of
 *          their own, that the kernel does not dump (MADV_DONTDUMP), and
 *          no other copy of them stays in the heap, in a block in use or
 *          in one that was freed:
 *
 *              - a place of 32 bytes for each key (tr2_secret_new()). The
 *                places come from chunks of pages, each one a list of free
 *                places. With no place in use there is no chunk.
 *              - the text of a file of keys, while it is read
 *                (tr2_secret_text_new()).
 *              - jansson grows its buffers by a new block and a free of
 *                the old one, and libc leaves in a freed block what it
 *                had. tr2_secret_json_loadb() and tr2_secret_json_dumps()
 *                zero each block that jansson frees, and the stack that it
 *                used: it dumps through a buffer in a local variable.
 *              - the cipher of a record can leave its key on the stack: the
 *                ChaCha20 of OpenSSL does it in a processor with no
 *                AVX-512. tr2_secret_wipe_cipher_stack() zeroes it.
 *
 *          These pages are not of gbmem: its blocks share their pages with
 *          any other block of the process, and MADV_DONTDUMP works on
 *          whole pages. The blocks that own the places (a keyring, the
 *          cells of its cache) are of gbmem, and its audit finds a keyring
 *          that was not released.
 *
 *          test_cipher_core_dump looks for the keys in the memory that a
 *          core dump gets.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <errno.h>
#include <sys/mman.h>

#include <gbmem.h>
#include <glogger.h>
#include <helpers.h>

#include "tr2_secret.h"

/***************************************************************
 *              Constants
 ***************************************************************/
#define CHUNK_SIZE  (64*1024)
#define CHUNK_HEAD  1                                   // places of a chunk taken by chunk_t
#define CHUNK_PLACES (CHUNK_SIZE/TR2_SECRET_SIZE)       // 2048
#define STACK_USED  (32*1024)                           // more than jansson uses for a file of keys
#define CIPHER_STACK_USED 4096                          // more than a cipher uses (1024 is enough for OpenSSL 3.6.5)

/***************************************************************
 *              Structures
 ***************************************************************/
typedef struct chunk_s {    // at the beginning of its own pages
    struct chunk_s *next;
} chunk_t;

typedef struct place_s {    // a free place
    struct place_s *next;
} place_t;

typedef struct {            // a block that jansson has while it works
    void *p;
    size_t size;
} json_block_t;

/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE void *pages_new(hgobj gobj, size_t size);
PRIVATE void json_guard_begin(void);
PRIVATE void json_guard_end(void);
PRIVATE void *guarded_malloc(size_t size);
PRIVATE void guarded_free(void *p);
PRIVATE void wipe_stack(void);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE chunk_t *chunks = NULL;
PRIVATE place_t *free_places = NULL;
PRIVATE size_t places_in_use = 0;

PRIVATE json_malloc_t json_malloc_fn = NULL;
PRIVATE json_realloc_t json_realloc_fn = NULL;
PRIVATE json_free_t json_free_fn = NULL;
PRIVATE json_block_t *json_blocks = NULL;   // gbmem
PRIVATE size_t json_blocks_len = 0;
PRIVATE size_t json_blocks_size = 0;
PRIVATE BOOL json_blocks_growing = FALSE;




                    /***************************
                     *      Public
                     ***************************/




/***************************************************************************
 *  A place for a key. See its prototype.
 ***************************************************************************/
PUBLIC uint8_t *tr2_secret_new(hgobj gobj)
{
    if(!free_places) {
        chunk_t *chunk = pages_new(gobj, CHUNK_SIZE);
        if(!chunk) {
            return NULL;    // Error already logged
        }
        chunk->next = chunks;
        chunks = chunk;
        for(int i = CHUNK_PLACES - 1; i >= CHUNK_HEAD; i--) {
            place_t *place = (place_t *)((uint8_t *)chunk + i*TR2_SECRET_SIZE);
            place->next = free_places;
            free_places = place;
        }
    }

    place_t *place = free_places;
    free_places = place->next;
    place->next = NULL;     // all its bytes are zero now
    places_in_use++;
    return (uint8_t *)place;
}

/***************************************************************************
 *  Zero a key and give its place back. See its prototype.
 ***************************************************************************/
PUBLIC void tr2_secret_free(uint8_t *secret)
{
    if(!secret) {
        return;
    }
    tr2_wipe(secret, TR2_SECRET_SIZE);
    place_t *place = (place_t *)secret;
    place->next = free_places;
    free_places = place;
    places_in_use--;

    if(places_in_use == 0) {
        free_places = NULL;
        while(chunks) {
            chunk_t *next = chunks->next;
            munmap(chunks, CHUNK_SIZE);
            chunks = next;
        }
    }
}

/***************************************************************************
 *  A buffer for the text of a file of keys. See its prototype.
 ***************************************************************************/
PUBLIC char *tr2_secret_text_new(hgobj gobj, size_t size)
{
    return pages_new(gobj, size);
}

/***************************************************************************
 *  Zero the text of a file of keys and release it. See its prototype.
 ***************************************************************************/
PUBLIC void tr2_secret_text_free(char *text, size_t size)
{
    if(!text) {
        return;
    }
    tr2_wipe(text, size);
    munmap(text, size);
}

/***************************************************************************
 *  json_loadb() of a text with keys. See its prototype.
 ***************************************************************************/
PUBLIC json_t *tr2_secret_json_loadb(const char *text, size_t len, size_t flags, json_error_t *error)
{
    json_guard_begin();
    json_t *jn = json_loadb(text, len, flags, error);
    json_guard_end();
    wipe_stack();
    return jn;
}

/***************************************************************************
 *  json_dumps() of a json with keys. See its prototype.
 ***************************************************************************/
PUBLIC char *tr2_secret_json_dumps(json_t *jn, size_t flags)
{
    json_guard_begin();
    char *text = json_dumps(jn, flags);
    json_guard_end();
    wipe_stack();
    return text;
}

/***************************************************************************
 *  Zero the stack that a cipher used. See its prototype.
 *  In each record: a memset, that the compiler cannot remove, and not the
 *  bytes one by one of tr2_wipe(). Never inline, as wipe_stack()
 ***************************************************************************/
PUBLIC __attribute__((noinline)) void tr2_secret_wipe_cipher_stack(void)
{
    uint8_t frame[CIPHER_STACK_USED];
    memset(frame, 0, sizeof(frame));
    __asm__ volatile("" : : "r"(frame) : "memory");
}




                    /***************************
                     *      Local
                     ***************************/




/***************************************************************************
 *  Pages at zero that are not dumped. NULL (logged) with no memory
 ***************************************************************************/
PRIVATE void *pages_new(hgobj gobj, size_t size)
{
    void *p = mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    if(p == MAP_FAILED) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "No memory for the keys of a store",
            "size",         "%lu", (unsigned long)size,
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return NULL;
    }
#ifdef MADV_DONTDUMP
    if(madvise(p, size, MADV_DONTDUMP) < 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot keep the keys of the stores out of a core dump, madvise() FAILED",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
    }
#endif
    return p;
}

/***************************************************************************
 *  From here to json_guard_end() each block that jansson frees is zeroed
 *  before. A block is allocated and freed by the functions that jansson
 *  had, so what stays after the end is a block like any other.
 *  Nothing is logged between the two: a log can use jansson too.
 ***************************************************************************/
PRIVATE void json_guard_begin(void)
{
    json_get_alloc_funcs2(&json_malloc_fn, &json_realloc_fn, &json_free_fn);
    json_set_alloc_funcs2(guarded_malloc, NULL, guarded_free);  // no realloc: a malloc, a copy and a free
}

PRIVATE void json_guard_end(void)
{
    json_set_alloc_funcs2(json_malloc_fn, json_realloc_fn, json_free_fn);
    GBMEM_FREE(json_blocks)
    json_blocks_len = 0;
    json_blocks_size = 0;
}

/***************************************************************************
 *  A block of jansson, and its size kept: a free does not say it
 ***************************************************************************/
PRIVATE void *guarded_malloc(size_t size)
{
    if(json_blocks_growing) {
        return json_malloc_fn(size);    // a log of the realloc below
    }
    if(json_blocks_len == json_blocks_size) {
        json_blocks_growing = TRUE;
        size_t new_size = json_blocks_size? json_blocks_size*2: 64;
        json_block_t *blocks = gbmem_realloc(json_blocks, new_size*sizeof(json_block_t));
        json_blocks_growing = FALSE;
        if(!blocks) {
            return NULL;    // Error already logged. jansson fails with no memory
        }
        json_blocks = blocks;
        json_blocks_size = new_size;
    }
    void *p = json_malloc_fn(size);
    if(p) {
        json_blocks[json_blocks_len].p = p;
        json_blocks[json_blocks_len].size = size;
        json_blocks_len++;
    }
    return p;
}

/***************************************************************************
 *  Zero a block of jansson and free it. The last blocks are looked at
 *  first: they are the ones that jansson frees
 ***************************************************************************/
PRIVATE void guarded_free(void *p)
{
    for(size_t i = json_blocks_len; i > 0; i--) {
        if(json_blocks[i - 1].p == p) {
            tr2_wipe(p, json_blocks[i - 1].size);
            json_blocks[i - 1] = json_blocks[json_blocks_len - 1];
            json_blocks_len--;
            break;
        }
    }
    json_free_fn(p);
}

/***************************************************************************
 *  Zero the stack that the functions called just before used: what they
 *  left in their local variables stays there until another call writes on
 *  it. Never inline: its frame must be where theirs were
 ***************************************************************************/
PRIVATE __attribute__((noinline)) void wipe_stack(void)
{
    uint8_t frame[STACK_USED];
    tr2_wipe(frame, sizeof(frame));
}
