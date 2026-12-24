/****************************************************************************
 *          tr2_secret.h
 *
 *          The memory of the keys of the encryption at rest: what a core
 *          dump of the process does not get. Internal of timeranger2.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <gobj.h>

#ifdef __cplusplus
extern "C"{
#endif

#define TR2_SECRET_SIZE 32      // a key

/***************************************************************************
 *  Zero memory that held a key (a plain memset before a free can be
 *  removed by the compiler)
 ***************************************************************************/
static inline void tr2_wipe(void *p, size_t len)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while(len--) {
        *v++ = 0;
    }
}

/*
 *  A place for a key, TR2_SECRET_SIZE bytes at zero, in pages that are not
 *  dumped. NULL with no memory (logged).
 *  tr2_secret_free() zeroes it. NULL is accepted.
 */
PUBLIC uint8_t *tr2_secret_new(hgobj gobj);
PUBLIC void tr2_secret_free(uint8_t *secret);

/*
 *  A buffer for the text of a file of keys, `size` bytes at zero in pages
 *  of its own that are not dumped. NULL with no memory (logged).
 *  tr2_secret_text_free() zeroes it, with the same `size`.
 */
PUBLIC char *tr2_secret_text_new(hgobj gobj, size_t size);
PUBLIC void tr2_secret_text_free(char *text, size_t size);

/*
 *  json_loadb() and json_dumps() of a json with keys. The buffers that
 *  jansson uses and frees on its way are zeroed before they are freed. The
 *  result is a json, or a text, like any other: the caller zeroes its keys
 *  before its decref, or its free.
 */
PUBLIC json_t *tr2_secret_json_loadb(const char *text, size_t len, size_t flags, json_error_t *error);
PUBLIC char *tr2_secret_json_dumps(json_t *jn, size_t flags);

/*
 *  Zero the stack that the cipher of a record used. Call it from the
 *  function that called the cipher, just after it.
 */
PUBLIC void tr2_secret_wipe_cipher_stack(void);

#ifdef __cplusplus
}
#endif
