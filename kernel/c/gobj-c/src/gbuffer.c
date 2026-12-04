/***********************************************************************
 *              gbuffer.c
 *
 *              Buffer growable and overflowable
 *
 *              Copyright (c) 2013-2023 Niyamaka.
 *              Copyright (c) 2024-2026, ArtGins.
 *              All Rights Reserved.
 ***********************************************************************/
#include <ctype.h>
#include <sys/stat.h>
#include <errno.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

#include "gbuffer.h"
#include "gobj.h"

/***************************************************************
 *              Constants
 ***************************************************************/

/***************************************************************************
 *  Crea un gbuf de tamaño de datos 'data_size'
 *  Retorna NULL if error
 ***************************************************************************/
PUBLIC gbuffer_t *gbuffer_create(
    size_t data_size,
    size_t max_memory_size)
{
    /*---------------------------------*
     *   Reject a data_size whose +1
     *   sentinel-byte allocation wraps
     *   (data_size+1 == 0, i.e. SIZE_MAX).
     *   Otherwise GBMEM_MALLOC(data_size+1)
     *   becomes calloc(1,0): a non-NULL
     *   ~0-byte buffer slips past the
     *   __max_block__ guard while
     *   gbuf->data_size stays at SIZE_MAX,
     *   defeating every later bounds check
     *   (gbuffer_freebytes / append memmove).
     *---------------------------------*/
    if(data_size + 1 == 0) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "data_size overflow (data_size+1 wraps)",
            "data_size",    "%lu", (unsigned long)data_size,
            NULL
        );
        return NULL;
    }

    /*---------------------------------*
     *   Alloc memory
     *---------------------------------*/
    gbuffer_t *gbuf = GBMEM_MALLOC(sizeof(*gbuf));
    if(!gbuf) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "no memory",
            "sizeof",       "%d", (int)sizeof(struct gbuffer_s),
            NULL
        );
        return NULL;
    }

    gbuf->data = GBMEM_MALLOC(data_size+1);
    if(!gbuf->data) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "no memory",
            "data_size",    "%d", (int)data_size,
            NULL
        );
        GBMEM_FREE(gbuf);
        return NULL;
    }

    /*---------------------------------*
     *   Inicializa atributos
     *---------------------------------*/
    gbuf->data_size = data_size;
    gbuf->max_memory_size = max_memory_size;

    gbuf->tail = 0;
    gbuf->curp = 0;
    gbuf->refcount = 1;
    gbuf->secret = FALSE;

    /*----------------------------*
     *   Retorna pointer a gbuf
     *----------------------------*/
    if(gobj_global_trace_level() & TRACE_GBUFFERS) {
        gobj_log_debug(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_GBUFFERS,
            "msg",          "%s", "🚛🟦 Creating gbuffer",
            "pointer",      "%p", gbuf,
            "data_size",    "%d", (int)data_size,
            NULL);
    }

    return gbuf;
}

/***************************************************************************
 *    Zero memory that held a secret, in a way the compiler cannot drop
 ***************************************************************************/
PRIVATE void wipe_secret(void *p, size_t len)
{
#ifdef __linux__
    explicit_bzero(p, len);
#else
    volatile unsigned char *v = p;
    while(len--) {
        *v++ = 0;
    }
#endif
}

/***************************************************************************
 *    Realloc buffer
 ***************************************************************************/
PRIVATE BOOL gbuffer_realloc(gbuffer_t *gbuf, size_t need_size)
{
    size_t more;
    char *new_buf;

    more = gbuf->data_size + MAX(gbuf->data_size, need_size);
    if((more + 1) > gbuf->max_memory_size &&
            (gbuf->tail + need_size + 1) <= gbuf->max_memory_size) {
        /*
         *  Doubled it would pass the max, but what is in it plus what is
         *  needed fits: up to the max. Up to 7.25.21 it failed, so a buffer
         *  grown from small stopped at its last doubling under the max (4 KB
         *  with a max of 10 KB: 8 KB).
         */
        more = gbuf->max_memory_size - 1;
    }
    if((more + 1) > gbuf->max_memory_size) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",         "%s", __FUNCTION__,
            "msgset",           "%s", MSGSET_INTERNAL,
            "msg",              "%s", "MAXIMUM SPACE REACHED",
            "more",             "%ld", more,
            "max_memory_size",  "%ld", gbuf->max_memory_size,
            NULL
        );
        return FALSE;
    }

    /*
     *  Realloc buffer. A secret one is copied, and the old block wiped
     *  before it is freed: a realloc would free it with the secret in it.
     */
    if(gbuf->secret) {
        new_buf = GBMEM_MALLOC(more+1);
        if(new_buf) {
            memcpy(new_buf, gbuf->data, gbuf->data_size+1);
            wipe_secret(gbuf->data, gbuf->data_size+1);
            GBMEM_FREE(gbuf->data)
        }
    } else {
        new_buf = GBMEM_REALLOC(gbuf->data, more+1);
    }
    if(!new_buf) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "NOT ENOUGH SPACE",
            "more",         "%d", (int)more,
            NULL
        );
        return FALSE;
    }
    gbuf->data = new_buf;
    gbuf->data_size = more;
    if(gobj_global_trace_level() & TRACE_GBUFFERS) {
        gobj_log_debug(0,0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_GBUFFERS,
            "msg",          "%s", "🚛🟦🟦Realloc gbuffer",
            "pointer",      "%p", gbuf,
            "more",         "%d", (int)more,
            NULL
        );
    }
    return TRUE;
}

/***************************************************************************
 *    Elimina paquete
 ***************************************************************************/
PUBLIC void gbuffer_remove(gbuffer_t *gbuf)
{
    if(gobj_global_trace_level() & TRACE_GBUFFERS) {
        gobj_log_debug(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_GBUFFERS,
            "msg",          "%s", "🚛🟥 Deleting gbuffer",
            "pointer",      "%p", gbuf,
            NULL
        );
    }

    /*-----------------------*
     *  Libera la memoria
     *-----------------------*/
    if(gbuf->label) {
        GBMEM_FREE(gbuf->label)
        gbuf->label = 0;
    }
    if(gbuf->data) {
        if(gbuf->secret) {
            wipe_secret(gbuf->data, gbuf->data_size+1);
        }
        GBMEM_FREE(gbuf->data)
        gbuf->data = 0;
    }

    GBMEM_FREE(gbuf)
}





                /***************************
                 *      READING
                 ***************************/




/***************************************************************************
 *  Set current output pointer
 ***************************************************************************/
PUBLIC int gbuffer_set_rd_offset(gbuffer_t *gbuf, size_t position)
{
    if(position >= gbuf->data_size) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "len GREATER than data_size",
            "len",          "%d", (int)position,
            "data_size",    "%d", (int)gbuf->data_size,
            NULL
        );
        return -1;
    }
    if(position > gbuf->tail) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "len GREATER than curp",
            "len",          "%d", (int)position,
            "curp",         "%d", (int)gbuf->curp,
            NULL
        );
        return -1;
    }
    gbuf->curp = position;
    return 0;
}

/***************************************************************************
 * Pop 'len' bytes, return the pointer.
 * If there is no `len` bytes of data to pop, return 0, and no data is popped.
 ***************************************************************************/
PUBLIC void * gbuffer_get(gbuffer_t *gbuf, size_t len)
{
    if(len <= 0) {
        return NULL;
    }

    size_t rest = gbuf->tail - gbuf->curp; // gbuffer_leftbytes(gbuf);

    if(len > rest) {
        return NULL;
    }
    char *p = gbuf->data + gbuf->curp;
    gbuf->curp += len;     /* remove bytes from gbuf */
    return p;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC char *gbuffer_getline(gbuffer_t *gbuf, char separator)
{
    if(gbuffer_leftbytes(gbuf)<=0) {
        // No more chars
        return (char *)0;
    }
    char *begin = gbuffer_cur_rd_pointer(gbuf); // TODO WARNING with chunks this will failed!
    register char *p;
    while((p=gbuffer_get(gbuf,1))) {
        if(*p == separator) {
            *p = 0; /* Separator is not included, used to set NULL */
            return begin;
        }
    }

    return begin;
}




                /***************************
                 *      WRITING
                 ***************************/




/***************************************************************************
 *  Set current input pointer
 *  Useful when using gbuf as write buffer
 ***************************************************************************/
PUBLIC int gbuffer_set_wr(gbuffer_t *gbuf, size_t offset)
{
    if(offset > gbuf->data_size) { // WARNING collateral damage? (original>=), version 3.4.3
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "offset GREATER than data_size",
            "offset",       "%d", (int)offset,
            "data_size",    "%d", (int)gbuf->data_size,
            NULL
        );
        return -1;
    }
    gbuf->tail = offset;

    /*
     *  Put final null
     */
    char *p = gbuf->data;
    p += gbuf->tail;
    *p = 0;

    return 0;
}

/***************************************************************************
 *   Append 'len' bytes
 *   Retorna bytes guardados
 ***************************************************************************/
PUBLIC size_t gbuffer_append(gbuffer_t *gbuf, void *bf, size_t len)
{
    char *p;

    if(!gbuf) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuf is NULL",
            NULL
        );
        return 0;
    }
    if(!bf) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "bf is NULL",
            NULL
        );
        return 0;
    }
    if(!len) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "len is ZERO",
            NULL
        );
        return 0;
    }

    if(gbuffer_freebytes(gbuf) < len) {
        gbuffer_realloc(gbuf, len);
    }
    if(gbuffer_freebytes(gbuf) < len) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "NOT ENOUGH SPACE, append only 'free' bytes",
            "free",         "%d", (int)gbuffer_freebytes(gbuf),
            "needed",       "%d", (int)len,
            NULL
        );
        len = gbuffer_freebytes(gbuf);
        if(len==0) {
            return 0;
        }
    }

    /*--------------------------*
     *  Using data in memory
     *--------------------------*/
    p = gbuf->data;
    memmove(p + gbuf->tail, bf, len);
    gbuf->tail += len;
    *(p + gbuf->tail) = 0;
    return len;
}

/***************************************************************************
 *   Append a gbuf to another gbuf. The two gbuf must exist.
 ***************************************************************************/
PUBLIC int gbuffer_append_gbuf(
    gbuffer_t *dst, // not owned
    gbuffer_t *src  // not owned
) {
    register char *p;
    size_t ln = gbuffer_leftbytes(src);
    size_t chunk_size = MIN(src->data_size, ln);

    /*
     *  Before the copy: on a failure dst holds part of the secret, and
     *  that part is hidden from the dumps and wiped too
     */
    if(src->secret) {
        dst->secret = TRUE;
    }

    while(ln>0) {
        p = gbuffer_get(src, chunk_size);
        if(!p) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "gbuf_get() FAILED",
                NULL
            );
            return -1;
        }
        if(gbuffer_append(dst, p, chunk_size)!=chunk_size) {
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "gbuf_append() FAILED",
                NULL
            );
            return -1;
        }
        ln = gbuffer_leftbytes(src);
        chunk_size = MIN(src->data_size, ln);
    }
    return 0;
}

/*****************************************************************
 *
 *****************************************************************/
PUBLIC size_t gbuffer_append_json( // Old json_append2gbuf
    gbuffer_t *gbuf,
    json_t *jn  // owned
)
{
    char *str = json2str(jn);
    if(!str) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "json2str() FAILED",
            NULL
        );
        JSON_DECREF(jn);
        return -1;
    }
    size_t ret = gbuffer_append(gbuf, str, strlen(str));
    gbuffer_append(gbuf, "\n", 1);
    gbmem_free(str);
    JSON_DECREF(jn);
    return ret;
}

/***************************************************************************
 *    ESCRITURA del mensaje.
 *    Añade message with format al final del mensaje
 *    Return bytes written
 ***************************************************************************/
PUBLIC int gbuffer_printf(gbuffer_t *gbuf, const char *format, ...)
{
    BOOL ret;
    va_list ap;

    va_start(ap, format);
    ret = gbuffer_vprintf(gbuf, format, ap);
    va_end(ap);
    return ret;
}

/***************************************************************************
 *    ESCRITURA del mensaje.
 *    Añade message with format al final del mensaje
 *    Return bytes written
 ***************************************************************************/
PUBLIC int gbuffer_vprintf(gbuffer_t *gbuf, const char *format, va_list ap)
{
    char *bf;
    size_t len;
    int written;

    va_list aq;

    /*--------------------------*
     *  Using data in memory
     *--------------------------*/
    /*
     *  vsnprintf() is given the free bytes AND the byte every gbuffer keeps
     *  for the NUL after its data: a text of exactly the free bytes fits.
     *  Up to 7.25.22 it was given only the free bytes, and an exact fit was
     *  refused or written one character short
     */
    bf = gbuffer_cur_wr_pointer(gbuf);
    len = gbuffer_freebytes(gbuf);

    va_copy(aq, ap);
    written = vsnprintf(bf, len + 1, format, aq);
    va_end(aq);
    if(written < 0) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "vsnprintf FAILED",
            NULL
        );
        written = 0;

    } else if(written > (int)len) {
        if(!gbuffer_realloc(gbuf, (size_t)written)) {
            written = 0;
        } else {
            bf = gbuffer_cur_wr_pointer(gbuf);
            len = gbuffer_freebytes(gbuf);
            va_copy(aq, ap);
            written = vsnprintf(bf, len + 1, format, aq);
            va_end(aq);
            if(written < 0) {
                gobj_log_error(0, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "vsnprintf FAILED",
                    "errno",        "%d", errno,
                    "strerror",     "%s", strerror(errno),
                    NULL
                );
                written = 0;
            } else if(written > (int)len) {
                gobj_log_error(0, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_INTERNAL,
                    "msg",          "%s", "NOT ENOUGH SPACE",
                    "free",         "%d", (int)gbuffer_freebytes(gbuf),
                    "needed",       "%d", written,
                    NULL
                );
                gbuf->tail += len;
            } else {
                gbuf->tail += (size_t)written;
            }
        }
    } else {
        gbuf->tail += (size_t)written;
    }
    return written;
}






                /***************************
                 *      Util
                 ***************************/




/***************************************************************************
 *    Set label
 ***************************************************************************/
PUBLIC int gbuffer_setlabel(gbuffer_t *gbuf, const char *label)
{
    if(!gbuf) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuf is NULL",
            NULL
        );
        return -1;
    }
    if(gbuf->label) {
        GBMEM_FREE(gbuf->label);
        gbuf->label = 0;
    }
    if(label) {
        gbuf->label = gbmem_strdup(label);
    }
    return 0;
}

/***************************************************************************
 *    Mark the gbuffer as holding a secret: the trace dumps hide its bytes
 ***************************************************************************/
PUBLIC int gbuffer_set_secret(gbuffer_t *gbuf, BOOL secret)
{
    if(!gbuf) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuffer_set_secret() with NULL gbuf",
            NULL
        );
        return -1;
    }
    gbuf->secret = secret?TRUE:FALSE;
    return 0;
}

/***************************************************************************
 *    Does the gbuffer hold a secret?
 ***************************************************************************/
PUBLIC BOOL gbuffer_is_secret(gbuffer_t *gbuf)
{
    if(!gbuf) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuffer_is_secret() with NULL gbuf",
            NULL
        );
        return FALSE;
    }
    return gbuf->secret;
}

/***************************************************************************
 *  Save gbuffer to file
 *  gbuf own
 ***************************************************************************/
PUBLIC int gbuf2file(
    hgobj gobj,
    gbuffer_t *gbuf,
    const char *path,
    int permission,
    BOOL overwrite
) {
    /*----------------------------*
     *  Create the file
     *----------------------------*/
    int fd = newfile(path, permission, overwrite);
    if(fd<0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "newfile() FAILED",
            "path",         "%s", path,
            "errno",        "%d", errno,
            "strerror",     "%s", strerror(errno),
            NULL
        );
        gbuffer_decref(gbuf);
        return -1;
    }

    /*----------------------------*
     *  Write the data
     *----------------------------*/
    int ret = 0;
    size_t len;
    while((len=gbuffer_chunk(gbuf))>0) {
        char *p = gbuffer_get(gbuf, len);
        if(write(fd, p, len)!=len) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "write() FAILED",
                "errno",        "%d", errno,
                "strerror",     "%s", strerror(errno),
                NULL
            );
            ret = -1;
            break;
        }
    }
    close(fd);
    gbuffer_decref(gbuf);
    return ret;
}

/***************************************************************************
 *  Serialize gbuffer_t
 *  A secret gbuffer is refused (NULL, logged): its bytes would go as
 *  base64 into a json that the traffic traces print, and neither that
 *  json nor the base64 copy would be wiped. No producer serializes one;
 *  a secret stays inside the yuno that holds it.
 ***************************************************************************/
PUBLIC json_t *gbuffer_serialize(
    hgobj gobj,
    gbuffer_t *gbuf  // not owned
)
{
    if(!gbuf) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuffer_serialize() with NULL gbuf",
            NULL
        );
        return NULL;
    }

    if(gbuf->secret) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot serialize a secret gbuffer",
            "label",        "%s", gbuf->label? gbuf->label : "",
            "len",          "%lu", (unsigned long)gbuffer_leftbytes(gbuf),
            NULL
        );
        return NULL;
    }

    json_t *__gbuffer__ = json_object();
    char *label = gbuffer_getlabel(gbuf);
    json_t *jn_label = json_string(label?label:"");

    json_object_set_new(__gbuffer__, "label", jn_label);
    size_t mark = gbuffer_getmark(gbuf);
    json_object_set_new(__gbuffer__, "mark", json_integer((json_int_t)mark));

    /*
     *  Convert to base64 the content of gbuffer
     */
    // TODO use chunks!!
    char *p = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);
    gbuffer_t *gbuf_base64 = gbuffer_binary_to_base64(p, len);

    char *data = gbuffer_cur_rd_pointer(gbuf_base64);
    json_t *jn_bf = json_string(data);
    if(!jn_bf) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "Cannot serialize gbuffer data, json_string() FAILED",
            NULL
        );
        jn_bf = json_string(""); // TODO must return null? or use the FUTURE binary option
    }
    json_object_set_new(__gbuffer__, "data", jn_bf);
    gbuffer_decref(gbuf_base64);
    return __gbuffer__;
}

/***************************************************************************
 *  Deserialize gbuffer_t
 ***************************************************************************/
PUBLIC gbuffer_t *gbuffer_deserialize(
    hgobj gobj,
    const json_t *jn  // not owned
) {
    const json_t *__gbuffer__ = jn;
//    const char *label = kw_get_str(__gbuffer__, "label", "", KW_REQUIRED); TODO include kw???
//    int32_t mark = kw_get_int(__gbuffer__, "mark", 0, KW_REQUIRED);
//    const char *base64 = kw_get_str(__gbuffer__, "data", "", KW_REQUIRED);

    const char *label = json_string_value(json_object_get(__gbuffer__, "label"));
    size_t mark = (size_t)json_integer_value(json_object_get(__gbuffer__, "mark"));
    const char *base64 = json_string_value(json_object_get(__gbuffer__, "data"));

    if(!base64) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuffer_deserialize: 'data' field missing or not a string",
            NULL
        );
        return NULL;
    }

    gbuffer_t *gbuf = gbuffer_base64_to_binary(base64, strlen(base64));
    if(!gbuf) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuffer_deserialize: base64 decode of 'data' field FAILED",
            NULL
        );
        return NULL;
    }
    gbuffer_setlabel(gbuf, label);
    gbuffer_setmark(gbuf, mark);
    return gbuf;
}

/***************************************************************************
 *  base64: b64_encode() and b64_decode() below are b64_ntop() and
 *  b64_pton() of the base64.c of BIND (in the libc of the BSDs and glibc),
 *  adapted (a length for the source, no abort()). Their notices follow,
 *  as they ask; see THIRD-PARTY-NOTICES.
 ***************************************************************************/
/*
 * Copyright (c) 1996, 1998 by Internet Software Consortium.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND INTERNET SOFTWARE CONSORTIUM DISCLAIMS
 * ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL INTERNET SOFTWARE
 * CONSORTIUM BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR
 * PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS
 * ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS
 * SOFTWARE.
 */

/*
 * Portions Copyright (c) 1995 by International Business Machines, Inc.
 *
 * International Business Machines, Inc. (hereinafter called IBM) grants
 * permission under its copyrights to use, copy, modify, and distribute this
 * Software with or without fee, provided that the above copyright notice and
 * all paragraphs of this notice appear in all copies, and that the name of IBM
 * not be used in connection with the marketing of any product incorporating
 * the Software or modifications thereof, without specific, written prior
 * permission.
 *
 * To the extent it has a right to do so, IBM grants an immunity from suit
 * under its patents, if any, for the use, sale or manufacture of products to
 * the extent that such products are used for performing Domain Name System
 * dynamic updates in TCP/IP networks by means of the Software.  No immunity is
 * granted for any product per se or for any other function of any product.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", AND IBM DISCLAIMS ALL WARRANTIES,
 * INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 * PARTICULAR PURPOSE.  IN NO EVENT SHALL IBM BE LIABLE FOR ANY SPECIAL,
 * DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE, EVEN
 * IF IBM IS APPRISED OF THE POSSIBILITY OF SUCH DAMAGES.
 */

#define Assert(Cond) if (!(Cond)) return (size_t)-1;

static const char Base64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char Pad64 = '=';

/* (From RFC1521 and draft-ietf-dnssec-secext-03.txt)
   The following encoding technique is taken from RFC 1521 by Borenstein
   and Freed.  It is reproduced here in a slightly edited form for
   convenience.

   A 65-character subset of US-ASCII is used, enabling 6 bits to be
   represented per printable character. (The extra 65th character, "=",
   is used to signify a special processing function.)

   The encoding process represents 24-bit groups of input bits as output
   strings of 4 encoded characters. Proceeding from left to right, a
   24-bit input group is formed by concatenating 3 8-bit input groups.
   These 24 bits are then treated as 4 concatenated 6-bit groups, each
   of which is translated into a single digit in the base64 alphabet.

   Each 6-bit group is used as an index into an array of 64 printable
   characters. The character referenced by the index is placed in the
   output string.

                         Table 1: The Base64 Alphabet

      Value Encoding  Value Encoding  Value Encoding  Value Encoding
          0 A            17 R            34 i            51 z
          1 B            18 S            35 j            52 0
          2 C            19 T            36 k            53 1
          3 D            20 U            37 l            54 2
          4 E            21 V            38 m            55 3
          5 F            22 W            39 n            56 4
          6 G            23 X            40 o            57 5
          7 H            24 Y            41 p            58 6
          8 I            25 Z            42 q            59 7
          9 J            26 a            43 r            60 8
         10 K            27 b            44 s            61 9
         11 L            28 c            45 t            62 +
         12 M            29 d            46 u            63 /
         13 N            30 e            47 v
         14 O            31 f            48 w         (pad) =
         15 P            32 g            49 x
         16 Q            33 h            50 y

   Special processing is performed if fewer than 24 bits are available
   at the end of the data being encoded.  A full encoding quantum is
   always completed at the end of a quantity.  When fewer than 24 input
   bits are available in an input group, zero bits are added (on the
   right) to form an integral number of 6-bit groups.  Padding at the
   end of the data is performed using the '=' character.

   Since all base64 input is an integral number of octets, only the
         -------------------------------------------------
   following cases can arise:

       (1) the final quantum of encoding input is an integral
           multiple of 24 bits; here, the final unit of encoded
       output will be an integral multiple of 4 characters
       with no "=" padding,
       (2) the final quantum of encoding input is exactly 8 bits;
           here, the final unit of encoded output will be two
       characters followed by two "=" padding characters, or
       (3) the final quantum of encoding input is exactly 16 bits;
           here, the final unit of encoded output will be three
       characters followed by one "=" padding character.
   */

PRIVATE size_t b64_encode(const char *src, size_t srclength, char *target, size_t targsize)
{
    size_t datalength = 0;
    uint8_t input[3];
    uint8_t output[4];
    size_t i;

    while (2 < srclength) {
        input[0] = *src++;
        input[1] = *src++;
        input[2] = *src++;
        srclength -= 3;

        output[0] = input[0] >> 2;
        output[1] = ((input[0] & 0x03) << 4) + (input[1] >> 4);
        output[2] = ((input[1] & 0x0f) << 2) + (input[2] >> 6);
        output[3] = input[2] & 0x3f;
        Assert(output[0] < 64);
        Assert(output[1] < 64);
        Assert(output[2] < 64);
        Assert(output[3] < 64);

        if (datalength + 4 > targsize)
            return (size_t)(-1);
        target[datalength++] = Base64[(int)output[0]];
        target[datalength++] = Base64[(int)output[1]];
        target[datalength++] = Base64[(int)output[2]];
        target[datalength++] = Base64[(int)output[3]];
    }

    /* Now we worry about padding. */
    if (0 != srclength) {
        /* Get what's left. */
        input[0] = input[1] = input[2] = '\0';
        for (i = 0; i < srclength; i++)
            input[i] = *src++;

        output[0] = input[0] >> 2;
        output[1] = ((input[0] & 0x03) << 4) + (input[1] >> 4);
        output[2] = ((input[1] & 0x0f) << 2) + (input[2] >> 6);
        Assert(output[0] < 64);
        Assert(output[1] < 64);
        Assert(output[2] < 64);

        if (datalength + 4 > targsize)
            return (size_t)(-1);
        target[datalength++] = Base64[(int)output[0]];
        target[datalength++] = Base64[(int)output[1]];
        if (srclength == 1)
            target[datalength++] = Pad64;
        else
            target[datalength++] = Base64[(int)output[2]];
        target[datalength++] = Pad64;
    }
    if (datalength >= targsize)
        return (size_t)(-1);
    target[datalength] = '\0';  /* Returned value doesn't count \0. */
    return (datalength);
}

/* skips all whitespace anywhere.
   converts characters, four at a time, starting at (or after)
   src from base - 64 numbers into three 8 bit bytes in the target area.
   it returns the number of data bytes stored at the target, or -1 on error.
   It reads srclength chars of src at most (up to 7.25.4 it read up to a
   '\0' and ignored the length: a slice of a longer text failed, or was
   decoded past its end).
 */
#define B64_NEXT_CHAR() ((src < src_end)? *src++ : '\0')

/*
 *  The value of each char of the alphabet, by its code: one load per char
 *  of input (up to 7.33.0 a strchr() over the alphabet, 32 compares on
 *  average). SP is the whitespace of isspace() in the "C" locale, skipped
 *  anywhere, whatever the locale of the process is; XX is a char that is
 *  not base64 ('=' and '\0' among them: the decoder reads them first).
 */
#define B64_SP 64
#define B64_XX 65
#define SP B64_SP
#define XX B64_XX
PRIVATE const uint8_t b64_value[256] = {
    XX,XX,XX,XX,XX,XX,XX,XX,XX,SP,SP,SP,SP,SP,XX,XX,
    XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,
    SP,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,62,XX,XX,XX,63,
    52,53,54,55,56,57,58,59,60,61,XX,XX,XX,XX,XX,XX,
    XX, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
    15,16,17,18,19,20,21,22,23,24,25,XX,XX,XX,XX,XX,
    XX,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
    41,42,43,44,45,46,47,48,49,50,51,XX,XX,XX,XX,XX,
    XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,
    XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,
    XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,
    XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,
    XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,
    XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,
    XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,
    XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,XX,
};
#undef SP
#undef XX

PRIVATE size_t b64_decode(const char *src, size_t srclength, uint8_t *target, size_t targsize)
{
    size_t tarindex, state;
    size_t val;
    const char *src_end = src + srclength;
    char ch;

    state = 0;
    tarindex = 0;

    while ((ch = B64_NEXT_CHAR()) != '\0') {
        val = b64_value[(uint8_t)ch];
        if (val == B64_SP) {    /* Skip whitespace anywhere. */
            continue;
        }

        if (ch == Pad64)
            break;

        if (val == B64_XX) {    /* A non-base64 character. */
            return (size_t)(-1);
        }

        switch (state) {
        case 0:
            if (target) {
                if ((size_t)tarindex >= targsize)
                    return (size_t)(-1);
                target[tarindex] = (uint8_t)(val << 2);
            }
            state = 1;
            break;
        case 1:
            if (target) {
                if ((size_t)tarindex + 1 >= targsize)
                    return (size_t)(-1);
                target[tarindex]   |=  (uint8_t)(size_t)(val >> 4);
                target[tarindex+1]  = (uint8_t)(size_t)((val & 0x0f) << 4);
            }
            tarindex++;
            state = 2;
            break;
        case 2:
            if (target) {
                if ((size_t)tarindex + 1 >= targsize)
                    return (size_t)(-1);
                target[tarindex]   |=  (uint8_t)(size_t)(val >> 2);
                target[tarindex+1]  = (uint8_t)(size_t)((val & 0x03) << 6);
            }
            tarindex++;
            state = 3;
            break;
        case 3:
            if (target) {
                if ((size_t)tarindex >= targsize)
                    return (size_t)(-1);
                target[tarindex] |= (uint8_t)val;
            }
            tarindex++;
            state = 0;
            break;
        default:
            return (size_t)-1;
        }
    }

    /*
     * We are done decoding Base-64 chars.  Let's see if we ended
     * on a byte boundary, and/or with erroneous trailing characters.
     */

    if (ch == Pad64) {      /* We got a pad char. */
        ch = B64_NEXT_CHAR();   /* Skip it, get next. */
        switch (state) {
        case 0:     /* Invalid = in first position */
        case 1:     /* Invalid = in second position */
            return (size_t)(-1);

        case 2:     /* Valid, means one byte of info */
            /* Skip any number of spaces. */
            for ((void)NULL; ch != '\0'; ch = B64_NEXT_CHAR()) {
                if (b64_value[(uint8_t)ch] != B64_SP) {
                    break;
                }
            }
            /* Make sure there is another trailing = sign. */
            if (ch != Pad64)
                return (size_t)(-1);
            ch = B64_NEXT_CHAR();   /* Skip the = */
            /* Fall through to "single trailing =" case. */
            /* FALLTHROUGH */

        case 3:     /* Valid, means two bytes of info */
            /*
             * We know this char is an =.  Is there anything but
             * whitespace after it?
             */
            for ((void)NULL; ch != '\0'; ch = B64_NEXT_CHAR()) {
                if (b64_value[(uint8_t)ch] != B64_SP) {
                    return (size_t)(-1);
                }
            }

            /*
             * Now make sure for cases 2 and 3 that the "extra"
             * bits that slopped past the last full byte were
             * zeros.  If we don't check them, they become a
             * subliminal channel.
             */
            if (target && target[tarindex] != 0)
                return (size_t)(-1);
        }
    } else {
        /*
         * We ended by seeing the end of the string.  Make sure we
         * have no partial bytes lying around.
         */
        if (state != 0)
            return (size_t)(-1);
    }

    return (tarindex);
}

/*****************************************************************
 *
 *****************************************************************/
PRIVATE size_t b64_output_encode_len(size_t input_length)
{
    size_t output_length = 4*((input_length + 4)/3) + 1;
    return output_length;
}
/*****************************************************************
 *
 *****************************************************************/
PRIVATE size_t b64_output_decode_len(size_t input_length)
{
    size_t output_length = (input_length/4 + 1)*3 + 1;
    return output_length;
}

/*****************************************************************
 *
 *****************************************************************/
PUBLIC gbuffer_t *gbuffer_binary_to_base64(const char *src, size_t len)
{
    size_t output_len = b64_output_encode_len(len);

    gbuffer_t *gbuf_output = gbuffer_create(output_len, output_len);
    if(!gbuf_output) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuffer_create() FAILED",
            "len",          "%d", (int)len,
            NULL
        );
        return 0;
    }
    char *p = gbuffer_cur_wr_pointer(gbuf_output);
    size_t encoded = b64_encode(src, len, p, output_len);
    if(encoded == (size_t)-1) {
        gbuffer_decref(gbuf_output);
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuf_create() FAILED",
            "len",          "%d", (int)len,
            NULL
        );
        return 0;

    }
    gbuffer_set_wr(gbuf_output, encoded);
    return gbuf_output;
}

/*****************************************************************
 *
 *****************************************************************/
PUBLIC gbuffer_t *gbuffer_file2base64(const char *path)
{
    FILE *infile = fopen(path, "rb");
    if(!infile) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot open file",
            "path",         "%s", path,
            NULL
        );
        return 0;
    }
    struct stat buf;
    fstat(fileno(infile), &buf);
    size_t len = buf.st_size;
    char *bf = gbmem_malloc(len);
    if(!bf) {
        fclose(infile);
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "No memory",
            "len",          "%d", (int)len,
            NULL
        );
        return 0;
    }
    size_t x = fread(bf, len, 1, infile);
    if(x) {} // avoid warning

    fclose(infile);

    gbuffer_t *gbuf_output = gbuffer_binary_to_base64(bf, len);
    gbmem_free(bf);
    return gbuf_output;
}

/*****************************************************************
 *
 *****************************************************************/
PUBLIC gbuffer_t *gbuffer_base64_to_binary(const char *base64, size_t base64_len)
{
    if(!base64) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "base64 NULL",
            NULL
        );
        return NULL;
    }

    size_t output_len = b64_output_decode_len(base64_len);

    gbuffer_t *gbuf_output = gbuffer_create(output_len, output_len);
    if(!gbuf_output) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuf_create() FAILED",
            "len",          "%d", (int)output_len,
            NULL
        );
        return 0;
    }
    uint8_t *p = gbuffer_cur_wr_pointer(gbuf_output);
    size_t decoded = b64_decode(base64, base64_len, p, output_len);
    if(decoded == (size_t)-1) {
        gbuffer_decref(gbuf_output);
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "b64_decode() FAILED",
            "len",          "%d", (int)output_len,
            NULL
        );
        return 0;

    }
    gbuffer_set_wr(gbuf_output, decoded);
    return gbuf_output;
}

/*****************************************************************
 *  The same, for a base64 that came from OUTSIDE (the content64 of a
 *  command): not base64 is the sender's doing, a WARNING without a stack
 *  and without the bytes (they can be a secret: a configuration, a
 *  binary). gbuffer_base64_to_binary() logs an ERROR with a stack: for
 *  what we encoded ourselves.
 *****************************************************************/
PUBLIC gbuffer_t *gbuffer_base64_to_binary_from_peer(
    hgobj gobj,
    const char *base64,
    size_t base64_len
)
{
    if(!base64) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "base64 of a peer missing, refused",
            NULL
        );
        return NULL;
    }

    size_t output_len = b64_output_decode_len(base64_len);
    gbuffer_t *gbuf_output = gbuffer_create(output_len, output_len);
    if(!gbuf_output) {
        return NULL;    // Error already logged
    }
    size_t decoded = b64_decode(base64, base64_len, gbuffer_cur_wr_pointer(gbuf_output), output_len);
    if(decoded == (size_t)-1) {
        GBUFFER_DECREF(gbuf_output)
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "base64 of a peer not decodable, refused",
            "len",          "%d", (int)base64_len,
            NULL
        );
        return NULL;
    }
    gbuffer_set_wr(gbuf_output, decoded);
    return gbuf_output;
}

/*****************************************************************
 *
 *****************************************************************/
PUBLIC gbuffer_t *gbuffer_encode_base64( // return new gbuffer
    gbuffer_t *gbuf_input  // decref
)
{
    if(!gbuf_input) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "gbuf_input NULL",
            NULL
        );
        return NULL;
    }
    char *src = gbuffer_cur_rd_pointer(gbuf_input);
    size_t len = gbuffer_leftbytes(gbuf_input);
    gbuffer_t *gbuf_output = gbuffer_binary_to_base64(src, len);
    gbuffer_decref(gbuf_input);
    return gbuf_output;
}

/***************************************************************************
 *      Dump string into a new gbuf
 ***************************************************************************/
PUBLIC gbuffer_t *str2gbuf(
    const char *fmt,
    ...
) {
    va_list ap;
    char bf[PATH_MAX];

    va_start(ap, fmt);
    vsnprintf(bf, sizeof(bf), fmt, ap);
    va_end(ap);

    int len = (int)strlen(bf);
    gbuffer_t *gbuf = gbuffer_create(len, len);
    gbuffer_append(gbuf, bf, len);
    return gbuf;
}

/***************************************************************************
 *      Dump json into gbuf
 ***************************************************************************/
PRIVATE int dump2gbuf(const char *buffer, size_t size, void *data)
{
    gbuffer_t *gbuf = data;

    if(size > 0) {
        if(gbuffer_append(gbuf, (void *)buffer, size) != size) {
            /*  -1 stops the dump: json2gbuf() says the gbuffer is short  */
            return -1;  // Error already logged
        }
    }
    return 0;
}

/***************************************************************************
 *  A dump json2gbuf() could not finish: the gbuffer holds only the start
 *  of the json, and whoever sends it sends a json nobody can parse. The
 *  json is not dumped into the log -- it is what could not be dumped (a
 *  json with a cycle, or one whose memory is corrupt), and the gbuffer
 *  could not take it.
 ***************************************************************************/
PRIVATE void log_dump_failed(gbuffer_t *gbuf)
{
    gobj_log_error(0, LOG_OPT_TRACE_STACK,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_JSON,
        "msg",          "%s", "Cannot dump the json whole, the gbuffer holds only its start",
        "dumped",       "%lu", (unsigned long)(gbuf? gbuffer_leftbytes(gbuf): 0),
        NULL
    );
}

/*
 *  The gbuffer json2gbuf() makes when the caller gives none
 */
#define JSON2GBUF_SIZE (4*1024)

#ifndef ESP_PLATFORM
/***************************************************************************
 *  The dump of json2gbuf() without a gbuffer of the caller: kept in bf
 *  while it fits the 4 KB gbuffer json2gbuf() always made, so that a small
 *  json ends in a gbuffer of its size instead of one of 4 KB, zeroed, that
 *  it barely used. The first token that would not have fit those 4 KB
 *  makes that gbuffer, with what bf holds, and the dump goes on in it as it
 *  always did: the same appends, the same growth.
 ***************************************************************************/
typedef struct {
    char bf[JSON2GBUF_SIZE];
    size_t len;
    BOOL in_gbuf;
    gbuffer_t *gbuf;
} json2gbuf_dump_t;

PRIVATE int dump2small(const char *buffer, size_t size, void *data)
{
    json2gbuf_dump_t *dump = data;

    if(!dump->in_gbuf) {
        if(size <= sizeof(dump->bf) - dump->len) {
            if(size > 0) {
                memcpy(dump->bf + dump->len, buffer, size);
                dump->len += size;
            }
            return 0;
        }
        dump->in_gbuf = TRUE;
        dump->gbuf = gbuffer_create(JSON2GBUF_SIZE, gbmem_get_maximum_block());
        if(dump2gbuf(dump->bf, dump->len, dump->gbuf) < 0) {
            return -1;  // Error already logged
        }
    }
    return dump2gbuf(buffer, size, dump->gbuf);
}

#endif

PUBLIC gbuffer_t *json2gbuf(
    gbuffer_t *gbuf,
    json_t *jn, // owned
    size_t flags)
{
#ifdef ESP_PLATFORM
    /*
     *  The stack of an ESP32 task is 8 KB: no buffer of 4 KB on it there,
     *  the gbuffer of 4 KB as before
     */
    if(!gbuf) {
        gbuf = gbuffer_create(JSON2GBUF_SIZE, gbmem_get_maximum_block());
    }
    if(json_dump_callback(jn, dump2gbuf, gbuf, flags) < 0) {
        log_dump_failed(gbuf);
    }
    JSON_DECREF(jn)
    return gbuf;
#else
    if(gbuf) {
        if(json_dump_callback(jn, dump2gbuf, gbuf, flags) < 0) {
            log_dump_failed(gbuf);
        }
        JSON_DECREF(jn)
        return gbuf;
    }

    json2gbuf_dump_t dump;
    dump.len = 0;
    dump.in_gbuf = FALSE;
    dump.gbuf = 0;
    int ret = json_dump_callback(jn, dump2small, &dump, flags);
    JSON_DECREF(jn)

    if(dump.in_gbuf) {
        if(ret < 0) {
            log_dump_failed(dump.gbuf);
        }
        return dump.gbuf;
    }
    gbuf = gbuffer_create(dump.len, gbmem_get_maximum_block());
    if(dump2gbuf(dump.bf, dump.len, gbuf) < 0 || ret < 0) {
        log_dump_failed(gbuf);
    }
    return gbuf;
#endif
}

/***************************************************************************
 *  The text of a json error as a log shows it: without the bytes jansson
 *  quotes from the json near the error (" near 'hunter2'"), for they are
 *  what the json carried -- the value of a secret among them, whatever
 *  the dump of its bytes masks. Its position says where it is.
 ***************************************************************************/
PUBLIC const char *json_error_for_log(const json_error_t *error, char *bf, size_t bfsize)
{
    snprintf(bf, bfsize, "%s", error->text);
    char *near = strstr(bf, " near '");
    if(near) {
        *near = 0;
    }
    return bf;
}

/***************************************************************************
 *  Convert any json message in gbuffer into json
 *  gbuf is decref
 *  Return NULL if error
 ***************************************************************************/
PUBLIC json_t *gbuf2json(
    gbuffer_t *gbuf,    // owned
    int verbose         // 1 log, 2 log+dump
)
{
    size_t flags = JSON_DECODE_ANY|JSON_ALLOW_NUL;
    json_error_t jn_error;
    char *p = gbuffer_cur_rd_pointer(gbuf);
    json_t *jn_msg = json_loads(p, flags, &jn_error);

    if(!jn_msg) {
        if(verbose) {
            char error[JSON_ERROR_TEXT_LENGTH];
            gobj_log_error(0, LOG_OPT_TRACE_STACK,
                "gobj",         "%s", __FILE__,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_JSON,
                "msg",          "%s", "json_load_callback() FAILED",
                "error",        "%s", json_error_for_log(&jn_error, error, sizeof(error)),
                "position",     "%d", jn_error.position,
                NULL
            );
            if(verbose > 1) {
                gobj_trace_dump_full_gbuf(
                    0,
                    gbuf,
                    "Bad json format"
                );
            }
        }
    }
    gbuffer_decref(gbuf);
    return jn_msg;
}

/***************************************************************************
 *  Convert json in a gbuffer RECEIVED from a peer: a failure is the
 *  peer's bad bytes, so a warning with a capped dump, never an error with
 *  a stack (see the decoder-severity rule of the yunetas CLAUDE.md). The
 *  dump is masked (mask_secrets_in_text()), and so is the error: its
 *  position, not the bytes jansson quotes near it ({"password": hunter2}
 *  said "invalid token near 'hunter2'": json_error_for_log()).
 *  gbuf is decref
 *  Return NULL if error
 ***************************************************************************/
#define PEER_JSON_DUMP_SIZE (256)   // Cap the data dump added to logs, for very large packets

PRIVATE void log_json_from_peer_failed(
    hgobj gobj,
    const char *function,
    const char *msg,
    const json_error_t *jn_error,
    const char *bf,
    size_t len,
    hgobj peer_gobj
)
{
    const char *peername = "";
    if(peer_gobj && gobj_has_bottom_attr(peer_gobj, "peername")) {
        peername = gobj_read_str_attr(peer_gobj, "peername");
    }
    char error[JSON_ERROR_TEXT_LENGTH];
    gobj_log_warning(gobj, 0,
        "function",     "%s", function,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", msg,
        "peername",     "%s", peername?peername:"",
        "error",        "%s", json_error_for_log(jn_error, error, sizeof(error)),
        "position",     "%d", jn_error->position,
        "len",          "%d", (int)len,
        NULL
    );
    gobj_trace_dump(gobj,
        bf,
        len < PEER_JSON_DUMP_SIZE? len: PEER_JSON_DUMP_SIZE,
        "%s", msg
    );
}

/*
 *  A json of a PEER carries no binary field, at any depth: a "gbuffer" key
 *  (the one binary field gobj_start_up() registers, kw_add_binary_type())
 *  holds an integer the peer chose, and kw_incref(), kw_decref(), kw_twin()
 *  and kw_duplicate() take it for a pointer wherever a dict of the json
 *  ends up as the top level of a kw (a treedb record, an HTTP body, an MQTT
 *  payload). Up to 7.30.16 it was a remote crash. The keys are dropped,
 *  and said once per json. A binary field of a peer arrives serialized
 *  ("__gbuffer___", kw_deserialize()), never as a "gbuffer".
 */
PUBLIC size_t drop_binary_keys(json_t *jn)
{
    size_t dropped = 0;
    if(json_is_object(jn)) {
        if(json_object_get(jn, "gbuffer")) {
            json_object_del(jn, "gbuffer");
            dropped++;
        }
        const char *key; json_t *value;
        json_object_foreach(jn, key, value) {
            if(json_is_object(value) || json_is_array(value)) {
                dropped += drop_binary_keys(value);
            }
        }
    } else if(json_is_array(jn)) {
        size_t idx; json_t *value;
        json_array_foreach(jn, idx, value) {
            if(json_is_object(value) || json_is_array(value)) {
                dropped += drop_binary_keys(value);
            }
        }
    }
    return dropped;
}

PRIVATE size_t drop_peer_binary_keys_(
    hgobj gobj,
    const char *function,
    json_t *jn,
    const char *bf,         // the text jn was parsed from, NULL: walk it
    size_t len,
    hgobj peer_gobj
)
{
    /*
     *  The walk costs ~20% of the parse of a json of small dicts: a text
     *  without the name cannot hold the key. Only a \u escape can spell a
     *  letter, and the letters of "gbuffer" only as \u006X or \u007X (a
     *  lowercase `u` and four hex digits is the one escape json has; a
     *  surrogate pair is above U+FFFF): a text with one of those is walked
     *  too. Any \u walked it up to 7.30.17: one "\u00e9" in 1 MB was +30%.
     */
    if(bf && !memmem(bf, len, "gbuffer", sizeof("gbuffer")-1) &&
            !memmem(bf, len, "\\u006", sizeof("\\u006")-1) &&
            !memmem(bf, len, "\\u007", sizeof("\\u007")-1)) {
        return 0;
    }
    size_t dropped = drop_binary_keys(jn);
    if(dropped == 0) {
        return 0;
    }
    const char *peername = "";
    if(peer_gobj && gobj_has_bottom_attr(peer_gobj, "peername")) {
        peername = gobj_read_str_attr(peer_gobj, "peername");
    }
    gobj_log_warning(gobj, 0,
        "function",     "%s", function,
        "msgset",       "%s", MSGSET_PROTOCOL,
        "msg",          "%s", "Json of a peer with 'gbuffer' keys, a binary field name: dropped",
        "peername",     "%s", peername?peername:"",
        "dropped",      "%d", (int)dropped,
        NULL
    );
    return dropped;
}

PUBLIC size_t drop_peer_binary_keys(
    hgobj gobj,
    json_t *jn,
    const char *bf,
    size_t len,
    hgobj peer_gobj
)
{
    return drop_peer_binary_keys_(gobj, __FUNCTION__, jn, bf, len, peer_gobj);
}

PUBLIC json_t *gbuf2json_from_peer(
    hgobj gobj,
    gbuffer_t *gbuf,        // owned
    hgobj peer_gobj         // the channel it came through, NULL if unknown
)
{
    size_t flags = JSON_DECODE_ANY|JSON_ALLOW_NUL;
    json_error_t jn_error;
    char *p = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_leftbytes(gbuf);
    json_t *jn_msg = json_loads(p, flags, &jn_error);

    if(!jn_msg) {
        log_json_from_peer_failed(gobj, __FUNCTION__, "frame is not json", &jn_error, p, len, peer_gobj);
    } else {
        drop_peer_binary_keys_(gobj, __FUNCTION__, jn_msg, p, len, peer_gobj);
    }
    gbuffer_decref(gbuf);
    return jn_msg;
}

/***************************************************************************
 *  anystring2json() of bytes RECEIVED from a peer: the `len` bytes of
 *  `bf`, any json value, NUL refused (as anystring2json()). A failure is
 *  the peer's: logged as gbuf2json_from_peer() logs it.
 *  Return NULL if error
 ***************************************************************************/
PUBLIC json_t *anystring2json_from_peer(
    hgobj gobj,
    const char *bf,
    size_t len,
    hgobj peer_gobj         // the channel it came through, NULL if unknown
)
{
    if(!bf) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "bf NULL",
            NULL
        );
        return NULL;
    }
    json_error_t jn_error;
    json_t *jn = json_loadb(bf, len, JSON_DECODE_ANY, &jn_error);
    if(!jn) {
        log_json_from_peer_failed(gobj, __FUNCTION__, "data of a peer is not json", &jn_error, bf, len, peer_gobj);
    } else {
        drop_peer_binary_keys_(gobj, __FUNCTION__, jn, bf, len, peer_gobj);
    }
    return jn;
}

/***************************************************************************
 *  gbuffer_deserialize() of a serialized gbuffer RECEIVED from a peer (the
 *  "__gbuffer___" of a kw, see kw_deserialize()). A `data` that is missing,
 *  not a string or not base64 is the peer's: ONE warning (MSGSET_PROTOCOL,
 *  the peername of `gobj` if it has one), the first bytes of `data` in a
 *  trace dump, no stack. gbuffer_deserialize() says an ERROR with a stack:
 *  it is for what we serialized ourselves.
 ***************************************************************************/
PUBLIC gbuffer_t *gbuffer_deserialize_from_peer(
    hgobj gobj,
    const json_t *jn  // not owned
) {
    const char *label = json_string_value(json_object_get(jn, "label"));
    size_t mark = (size_t)json_integer_value(json_object_get(jn, "mark"));
    json_t *jn_data = json_object_get(jn, "data");
    const char *base64 = json_string_value(jn_data);
    size_t base64_len = json_string_length(jn_data);

    const char *refused = NULL;
    gbuffer_t *gbuf = NULL;
    if(!base64) {
        refused = "Serialized gbuffer of a peer without a 'data' string, refused";
    } else {
        size_t output_len = b64_output_decode_len(base64_len);
        gbuf = gbuffer_create(output_len, output_len);
        if(!gbuf) {
            return NULL;    // Error already logged
        }
        size_t decoded = b64_decode(base64, base64_len, gbuffer_cur_wr_pointer(gbuf), output_len);
        if(decoded == (size_t)-1) {
            GBUFFER_DECREF(gbuf)
            refused = "Serialized gbuffer of a peer whose 'data' is not base64, refused";
        } else {
            gbuffer_set_wr(gbuf, decoded);
        }
    }

    if(refused) {
        const char *peername = "";
        if(gobj && gobj_has_bottom_attr(gobj, "peername")) {
            peername = gobj_read_str_attr(gobj, "peername");
        }
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PROTOCOL,
            "msg",          "%s", refused,
            "peername",     "%s", peername?peername:"",
            "len",          "%d", (int)base64_len,
            NULL
        );
        if(base64_len > 0) {
            gobj_trace_dump(gobj,
                base64,
                base64_len < PEER_JSON_DUMP_SIZE? base64_len: PEER_JSON_DUMP_SIZE,
                "%s", refused
            );
        }
        return NULL;
    }

    gbuffer_setlabel(gbuf, label);
    gbuffer_setmark(gbuf, mark);
    return gbuf;
}

/***************************************************************************
 *  Convert a json config with comments in gbuffer to json
 *  gbuf is decref
 *  Return NULL if error
 ***************************************************************************/
PUBLIC json_t *config_gbuffer2json(
    gbuffer_t *gbuf,    // owned
    int verbose         // 1 log, 2 log+dump
)
{
    char *p = gbuffer_cur_rd_pointer(gbuf);
    json_t *jn_msg = json_config_string2json(p, verbose);
    gbuffer_decref(gbuf);
    return jn_msg;
}

/*****************************************************************
 *  The dump of bytes as a trace shows it: the credentials that can
 *  be told (mask_secrets_in_text(): an HTTP Cookie or Authorization
 *  header, a password=..., a "token": ...) as '*', the length kept,
 *  and "masked": N in `jn_data`. The sender marks what it sends as
 *  secret (gbuffer_set_secret()); what is RECEIVED nobody can mark.
 *****************************************************************/
PRIVATE json_t *tdump2json_shown(json_t *jn_data, const uint8_t *bf, size_t len)
{
    char *copy = len? gbmem_malloc(len) : NULL;
    if(!copy) {
        if(len) {
            // Error already logged
            return json_sprintf("<%lu bytes not shown: no memory to mask them>", (unsigned long)len);
        }
        return tdump2json((uint8_t *)bf, len);
    }
    memcpy(copy, bf, len);
    size_t masked = mask_secrets_in_text(copy, len);
    if(masked) {
        json_object_set_new(jn_data, "masked", json_integer((json_int_t)masked));
    }
    json_t *jn_dump = tdump2json((uint8_t *)copy, len);
    GBMEM_FREE(copy)
    return jn_dump;
}

/*****************************************************************
 *      Log hexa dump gbuffer
 *  WARNING only print a chunk size of data.
 *****************************************************************/
PUBLIC void gobj_trace_dump_gbuf(
    hgobj gobj,
    gbuffer_t *gbuf,
    const char *fmt,
    ...
)
{
    if(!gbuf) {
        return;
    }

    uint8_t *bf = gbuffer_cur_rd_pointer(gbuf);
    size_t len = gbuffer_chunk(gbuf);


    json_t *jn_data = json_object();
    char *label = gbuffer_getlabel(gbuf);
    json_object_set_new(jn_data, "pointer", json_sprintf("%p", gbuf));
    json_object_set_new(jn_data, "refcount", json_integer((json_int_t)gbuf->refcount));
    json_object_set_new(jn_data, "len", json_integer((json_int_t)len));
    json_object_set_new(jn_data, "label", json_string(label?label:""));
    json_object_set_new(jn_data, "mark", json_integer((json_int_t)gbuffer_getmark(gbuf)));
    if(gbuf->secret) {
        json_object_set_new(jn_data, "secret", json_true());
        json_object_set_new(jn_data, "data", json_sprintf("<%lu bytes hidden>", (unsigned long)len));
    } else {
        json_object_set_new(jn_data, "data", tdump2json_shown(jn_data, bf, len));
    }

    va_list ap;
    va_start(ap, fmt);
    trace_vjson(gobj, 0, jn_data, "trace_dump_gbuf", fmt, ap);
    va_end(ap);

    json_decref(jn_data);
}

/*****************************************************************
 *      Log hexa dump gbuffer
 *  WARNING only print a chunk size of data.
 *****************************************************************/
PUBLIC void gobj_trace_dump_full_gbuf(
    hgobj gobj,
    gbuffer_t *gbuf,
    const char *fmt,
    ...
)
{
    if(!gbuf) {
        return;
    }

    uint8_t *bf = gbuffer_head_pointer(gbuf);
    size_t len = gbuffer_totalbytes(gbuf);

    json_t *jn_data = json_object();
    char *label = gbuffer_getlabel(gbuf);
    json_object_set_new(jn_data, "pointer", json_sprintf("%p", gbuf));
    json_object_set_new(jn_data, "len", json_integer(len));
    json_object_set_new(jn_data, "label", json_string(label?label:""));
    json_object_set_new(jn_data, "mark", json_integer((json_int_t)gbuffer_getmark(gbuf)));
    if(gbuf->secret) {
        json_object_set_new(jn_data, "secret", json_true());
        json_object_set_new(jn_data, "data", json_sprintf("<%lu bytes hidden>", (unsigned long)len));
    } else {
        json_object_set_new(jn_data, "data", tdump2json_shown(jn_data, bf, len));
    }

    va_list ap;
    va_start(ap, fmt);
    trace_vjson(gobj, 0, jn_data, "trace_dump_full_gbuf", fmt, ap);
    va_end(ap);

    json_decref(jn_data);
}
