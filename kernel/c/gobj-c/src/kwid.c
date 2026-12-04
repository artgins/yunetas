/****************************************************************************
 *              kwid.c
 *
 *              kw helpers
 *
 *              Copyright (c) 2014,2023 Niyamaka.
 *              Copyright (c) 2024-2026, ArtGins.
 *              All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <ctype.h>

#include "kwid.h"


/***************************************************************
 *              Constants
 ***************************************************************/
#define MAX_SERIALIZED_FIELDS 4

/*
 *  Maximum nesting depth for the path-tracked kwid comparators. Bounds the
 *  mutual recursion between _kwid_compare_records_path/_kwid_compare_lists_path
 *  (each level also json_deep_copy's its operands) so deeply-nested JSON cannot
 *  exhaust the stack or amplify memory use without limit.
 */
#define KWID_MAX_COMPARE_DEPTH 64

/***************************************************************
 *              Log Structures
 ***************************************************************/

/***************************************************************
 *              KW0 Structures
 ***************************************************************/
typedef struct serialize_fields_s {
    const char *binary_field_name;
    const char *serialized_field_name;
    serialize_fn_t serialize_fn;
    deserialize_fn_t deserialize_fn;
    incref_fn_t incref_fn;
    decref_fn_t decref_fn;
} serialize_fields_t;

PRIVATE json_t * _duplicate_object(json_t *kw, const char **keys, int underscores, BOOL serialize);

/***************************************************************
 *              Data
 ***************************************************************/
PRIVATE char delimiter[2] = {'`',0};
PRIVATE int max_serialize_slot = 0;
PRIVATE serialize_fields_t serialize_fields[MAX_SERIALIZED_FIELDS+1];




                    /*---------------------------------*
                     *      SECTION: KW0
                     *---------------------------------*/




/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int kw_add_binary_type(
    const char *binary_field_name,
    const char *serialized_field_name,
    serialize_fn_t serialize_fn,
    deserialize_fn_t deserialize_fn,
    incref_fn_t incref_fn,
    decref_fn_t decref_fn)
{
    if(max_serialize_slot >= MAX_SERIALIZED_FIELDS) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "table serialize fields FULL",
            NULL
        );
        return -1;
    }
    serialize_fields_t * pf = serialize_fields + max_serialize_slot;
    pf->binary_field_name = binary_field_name;
    pf->serialized_field_name = serialized_field_name;
    pf->serialize_fn = serialize_fn;
    pf->deserialize_fn = deserialize_fn;
    pf->incref_fn = incref_fn;
    pf->decref_fn = decref_fn;

    max_serialize_slot++;
    return 0;
}

/***************************************************************************
 *  Serialize fields
 ***************************************************************************/
PUBLIC json_t *kw_serialize(
    hgobj gobj,
    json_t *kw  // like owned, return same kw
)
{
    serialize_fields_t * pf = serialize_fields;
    while(pf->binary_field_name) {
        /*
         *  Pop the binary field from kw
         */
        json_t *jn_binary = json_object_get(kw, pf->binary_field_name);
        if(jn_binary) {
            /*
             *  Serialize
             */
            void *binary = (void *)(uintptr_t)json_integer_value(jn_binary);
            if(pf->serialize_fn) {
                json_t *jn_serialized = pf->serialize_fn(gobj, binary);

                /*
                 *  Decref binary
                 */
                if(pf->decref_fn) {
                    pf->decref_fn(binary);
                }

                /*
                 *  Save the serialized json field to kw
                 */
                if(jn_serialized) {
                    json_object_set_new(
                        kw,
                        pf->serialized_field_name,
                        jn_serialized
                    );
                } else {
                    gobj_log_error(0, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "serialize_fn() FAILED",
                        "key",          "%s", pf->binary_field_name,
                        NULL
                    );
                }
            }
            json_object_del(kw, pf->binary_field_name);
        }

        pf++;
    }
    return kw;
}

/***************************************************************************
 *  Serialize fields to string, return must be freed with jsonp_free()
 ***************************************************************************/
PUBLIC char *kw_serialize_to_string( // return must be freed with jsonp_free()
    hgobj gobj,
    json_t *kw
)
{
    json_t *kw_to_restore = json_object();
    json_t *kw_to_delete = json_object();

    serialize_fields_t * pf = serialize_fields;
    while(pf->binary_field_name) {
        /*
         *  Pop the binary field from kw
         */
        json_t *jn_binary = json_object_get(kw, pf->binary_field_name);
        if(jn_binary) {
            /*
             *  Serialize
             */
            void *binary = (void *)(uintptr_t)json_integer_value(jn_binary);
            if(pf->serialize_fn) {
                json_t *jn_serialized = pf->serialize_fn(gobj, binary);

                /*
                 *  Save the serialized json field to kw
                 */
                if(jn_serialized) {
                    json_object_set_new(
                        kw,
                        pf->serialized_field_name,
                        jn_serialized
                    );
                    json_object_set_new(kw_to_delete, pf->serialized_field_name, json_true());

                } else {
                    gobj_log_error(0, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "serialize_fn() FAILED",
                        "key",          "%s", pf->binary_field_name,
                        NULL
                    );
                }
            }

            /*
             *  Save
             */
            json_object_set(kw_to_restore, pf->binary_field_name, jn_binary);

            json_object_del(kw, pf->binary_field_name);
        }

        pf++;
    }

    char *srecord = json_dumps(kw, JSON_COMPACT|JSON_ENCODE_ANY);

    const char *key; json_t *jn;
    json_object_foreach(kw_to_restore, key, jn) {
        json_object_set(kw, key, jn);
    }
    json_object_foreach(kw_to_delete, key, jn) {
        json_object_del(kw, key);
    }
    json_decref(kw_to_restore);
    json_decref(kw_to_delete);

    return srecord;
}

/***************************************************************************
 *  Deserialize fields
 ***************************************************************************/
PUBLIC json_t *kw_deserialize( // return the same kw
    hgobj gobj,
    json_t *kw
)
{
    /*
     *  Check that no binary field exits
     */
    serialize_fields_t *pf = serialize_fields;
    while(pf->binary_field_name) {
        /*
         *  Don't ask if kw_has_key, rush!
         */
        json_object_del(kw, pf->binary_field_name);
        pf++;
    }

    /*
     *  Deserialize
     */
    pf = serialize_fields;
    while(pf->serialized_field_name) {
        /*
         *  Don't ask if kw_has_key, rush!
         */
        /*
         *  Pop the serialized json field from kw
         */
        json_t *jn_serialized = json_object_get(kw, pf->serialized_field_name);

        /*
         *  Deserialize
         */
        if(jn_serialized) {
            if(pf->deserialize_fn) {
                void *binary = pf->deserialize_fn(gobj, jn_serialized);

                /*
                 *  Save the binary field to kw
                 */
                json_object_set_new(
                    kw,
                    pf->binary_field_name,
                    json_integer((json_int_t)(uintptr_t)binary)
                );
            }
            json_object_del(kw, pf->serialized_field_name);
        }

        pf++;
    }

    return kw;
}

/***************************************************************************
 *  Incref json kw and his binary fields
 ***************************************************************************/
PUBLIC json_t *kw_incref(json_t *kw)
{
    if(!kw) {
        return 0;
    }
    if((int)kw->refcount <= 0) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "BAD kw_incref()",
            "refcount",     "%d", (int)(kw->refcount),
            "type",         "%d", (int)(kw->type),
            NULL
        );
        return 0;
    }

    serialize_fields_t * pf = serialize_fields;
    while(pf->binary_field_name) {
        /*
         *  Get the binary field from kw
         */
        void *binary = (void *)(uintptr_t) json_integer_value(
            json_object_get(kw, pf->binary_field_name)
        );

        if(binary) {
            /*
            *  Incref binary
            */
            if(pf->incref_fn) {
                pf->incref_fn(binary);
            }
        }

        pf++;
    }
    json_incref(kw);
    return kw;
}

/***************************************************************************
 *  Decref json kw and his binary fields
 ***************************************************************************/
PUBLIC json_t *kw_decref(json_t* kw)
{
    if(!kw) {
        return 0;
    }
    if((int)(kw->refcount) <= 0) {
        gobj_log_error(0, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "BAD kw_decref()",
            "refcount",     "%d", (int)(kw->refcount),
            "type",         "%d", (int)(kw->type),
            NULL
        );
        return 0;
    }

    serialize_fields_t * pf = serialize_fields;
    while(pf->binary_field_name) {
        /*
         *  Get the binary field from kw
         */
        void *binary = (void *)(uintptr_t) json_integer_value(
            json_object_get(kw, pf->binary_field_name)
        );

        if(binary) {
            /*
            *  Incref binary
            */
            if(pf->decref_fn) {
                pf->decref_fn(binary);
            }
        }

        pf++;
    }
    json_decref(kw);
    return kw;
}

/***************************************************************************
 *  Check if the dictionary ``kw`` has the key ``key``
 ***************************************************************************/
PUBLIC BOOL kw_has_key(json_t *kw, const char *key)
{
    if(!json_is_object(kw)) {
        return FALSE;
    }
    if(json_object_get(kw, key)) {
        return TRUE;
    }
    return FALSE;
}

/***************************************************************************
   Set delimiter. Default is '`'
 ***************************************************************************/
PUBLIC char kw_set_path_delimiter(char delimiter_)
{
    char old_delimiter = delimiter[0];
    delimiter[0] = delimiter_;
    return old_delimiter;
}

/***************************************************************************
 *  Return the json value find by path
 *  Walk over dicts and lists
 *  TODO WARNING function too slow, don't use in quick code
 ***************************************************************************/
// PUBLIC json_t *kw_find_path_(hgobj gobj, json_t *kw, const char *path, BOOL verbose)
// {
//     if(!(json_is_object(kw) || json_is_array(kw))) {
//         gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
//             "function",     "%s", __FUNCTION__,
//             "msgset",       "%s", MSGSET_PARAMETER,
//             "msg",          "%s", "kw must be list or dict",
//             "path",         "%s", path?path:"",
//             NULL
//         );
//         return 0;
//     }
//     if(empty_string(path)) {
//         gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
//             "function",     "%s", __FUNCTION__,
//             "msgset",       "%s", MSGSET_PARAMETER,
//             "msg",          "%s", "path EMPTY",
//             NULL
//         );
//         return 0;
//     }
//     if(kw->refcount <=0) {
//         gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
//             "function",     "%s", __FUNCTION__,
//             "msgset",       "%s", MSGSET_PARAMETER,
//             "msg",          "%s", "json refcount 0",
//             "path",         "%s", path,
//             NULL
//         );
//         return 0;
//     }
//
//     int list_size = 0;
//     const char **segments = split2(path, delimiter, &list_size);
//
//     json_t *v = kw;
//     BOOL fin = FALSE;
//     int i;
//     json_t *next = 0;
//     const char *segment = 0;
//     for(i=0; i<list_size && !fin; i++) {
//         segment = *(segments +i);
//         if(!v) {
//             if(verbose) {
//                 gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
//                     "function",     "%s", __FUNCTION__,
//                     "msgset",       "%s", MSGSET_PARAMETER,
//                     "msg",          "%s", "short path",
//                     "path",         "%s", path,
//                     "segment",      "%s", segment,
//                     NULL
//                 );
//             }
//             break;
//         }
//
//         switch(json_typeof(v)) {
//         case JSON_OBJECT:
//             next = json_object_get(v, segment);
//             if(!next) {
//                 fin = TRUE;
//                 if(verbose) {
//                     gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
//                         "function",     "%s", __FUNCTION__,
//                         "msgset",       "%s", MSGSET_PARAMETER,
//                         "msg",          "%s", "path not found",
//                         "path",         "%s", path,
//                         "segment",      "%s", segment,
//                         NULL
//                     );
//                     gobj_trace_json(gobj, v, "path not found");
//                 }
//             }
//             v = next;
//             break;
//         case JSON_ARRAY:
//             {
//                 int idx = atoi(segment);
//                 next = json_array_get(v, (size_t)idx);
//                 if(!next) {
//                     fin = TRUE;
//                     if(verbose) {
//                         gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
//                             "function",     "%s", __FUNCTION__,
//                             "msgset",       "%s", MSGSET_PARAMETER,
//                             "msg",          "%s", "path not found",
//                             "path",         "%s", path,
//                             "segment",      "%s", segment,
//                             "idx",          "%d", idx,
//                             NULL
//                         );
//                         gobj_trace_json(gobj, v, "path not found");
//                     }
//                 }
//                 v = next;
//             }
//             break;
//         default:
//             fin = TRUE;
//             break;
//         }
//     }
//
//     if(i<list_size) {
//         if(verbose) {
//             gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
//                 "function",     "%s", __FUNCTION__,
//                 "msgset",       "%s", MSGSET_PARAMETER,
//                 "msg",          "%s", "long path",
//                 "path",         "%s", path,
//                 "segment",      "%s", segment,
//                 NULL
//             );
//         }
//     }
//
//     split_free2(segments);
//     return v;
// }

/***************************************************************************
 *  Search delimiter
 ***************************************************************************/
PRIVATE const char *search_delimiter(const char *s, char delimiter_)
{
    if(!delimiter_) {
        return 0;
    }
    return strchr(s, delimiter_);
}

/***************************************************************************
 *  The child of the dict or list `kw` named by `segment`: a key of a dict,
 *  an index of a list. NULL if it is not there, or if it is a scalar in the
 *  middle of the path (only the kw at the start of the path must be a dict
 *  or a list): the path is not there. Logged only when `verbose`.
 ***************************************************************************/
PRIVATE json_t *kw_path_segment_child(
    hgobj gobj,
    json_t *kw,
    const char *path,
    const char *segment,
    BOOL verbose
)
{
    json_t *next_json = 0;
    if(json_is_object(kw)) {
        // Dict
        next_json = json_object_get(kw, segment);
        if(json_absent(next_json)) {
            if(verbose) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "Dict segment not found",
                    "path",         "%s", path,
                    "segment",      "%s", segment,
                    NULL
                );
            }
            return 0;
        }
    } else {
        // Array
        int idx = atoi(segment);
        next_json = json_array_get(kw, idx);
        if(json_absent(next_json)) {
            if(verbose) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "List segment not found",
                    "path",         "%s", path,
                    "segment",      "%s", segment,
                    "idx",          "%d", idx,
                    NULL
                );
            }
            return 0;
        }
    }

    if(!(json_is_object(next_json) || json_is_array(next_json))) {
        if(verbose) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Segment is not a dict or a list",
                "path",         "%s", path,
                "segment",      "%s", segment,
                NULL
            );
        }
        return 0;
    }
    return next_json;
}

/***************************************************************************
 *  Return the json's value find by path, walking over lists and dicts.
 *
 *  A LOOP, one segment a turn: it recursed once per segment, and a deep kw
 *  with a long path from a peer could exhaust the stack, so the walk was cut
 *  at 64 segments, and a segment at 255 bytes -- each one an ERROR even
 *  with `verbose` FALSE, and a path that is there answered as not found.
 *  With `verbose` FALSE nothing is logged for a path
 *  that is not there: the caller decides.
 ***************************************************************************/
PUBLIC json_t *kw_find_path(hgobj gobj, json_t *kw, const char *path, BOOL verbose)
{
    if(!(json_is_object(kw) || json_is_array(kw))) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw must be list or dict",
            "path",         "%s", path?path:"",
            NULL
        );
        return 0;
    }
    if(!path) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "path NULL",
            NULL
        );
        return 0;
    }

    const char *full_path = path;
    while(1) {
        if(kw->refcount <=0) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "json refcount 0",
                "path",         "%s", full_path,
                NULL
            );
            return 0;
        }

        const char *p = search_delimiter(path, delimiter[0]);
        if(!p) {
            if(json_is_object(kw)) {
                // Dict
                json_t *value = json_object_get(kw, path);
                if(!value && verbose) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "path not found",
                        "path",         "%s", full_path,
                        NULL
                    );
                }
                return value;

            } else {
                // Array
                int idx = atoi(path);
                json_t *value = json_array_get(kw, idx);
                if(!value && verbose) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "path not found",
                        "path",         "%s", full_path,
                        "idx",          "%d", idx,
                        NULL
                    );
                }
                return value;
            }
        }

        /*
         *  A key may be longer than the buffer: then it is a copy of its own
         */
        size_t ln = (size_t)(p - path);
        char segment_[256];
        char *segment = segment_;
        if(ln >= sizeof(segment_)) {
            segment = gbmem_strndup(path, ln);
            if(!segment) {
                return 0;   // Error already logged
            }
        } else {
            memcpy(segment_, path, ln);
            segment_[ln] = 0;
        }

        json_t *next_json = kw_path_segment_child(gobj, kw, full_path, segment, verbose);
        if(segment != segment_) {
            GBMEM_FREE(segment)
        }
        if(!next_json) {
            return 0;   // Error already logged, if verbose
        }
        kw = next_json;
        path = p + 1;
    }
}

/***************************************************************************
 *  Like json_object_set but with a path: the value is written at the
 *  path, REPLACING what is there. The intermediate dicts the path needs are
 *  created; lists are walked (a segment is an index) but never created.
 *
 *  It used to write only a key that did not exist, and to drop the value in
 *  silence when the key was there, against this very comment and against
 *  its gobj-js twin: every caller meant to overwrite. Among them the
 *  `__username__` that C_IEVENT_SRV sets in what a peer sends -- a peer that
 *  put its own `__username__` in the kw kept it -- and the stale fkey ref
 *  that the treedb clears from a string column, which stayed for ever.
 *
 *  Return 0, or -1 (logged) when nothing could be written: `kw` is not a
 *  dict, the path is empty or has an empty segment, a segment is a scalar,
 *  an index is not in its list, or a key cannot be added (not UTF-8). The
 *  value is owned in every case. A key that cannot be added in the middle
 *  of the path stops the walk where it is: the dicts created before it
 *  stay.
 ***************************************************************************/
PUBLIC int kw_set_dict_value(
    hgobj gobj,
    json_t *kw,
    const char *path,   // The last word after delimiter is the key
    json_t *value) // owned
{
    if(!json_is_object(kw)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw MUST BE a json object",
            "path",         "%s", path,
            NULL
        );
        JSON_DECREF(value);
        return -1;
    }

    if(kw->refcount <=0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "json refcount 0",
            "path",         "%s", path,
            NULL
        );
        JSON_DECREF(value)
        return -1;
    }

    /*
     *  An empty segment ("a`", "`a", "a``b") names no key: split2() drops
     *  it, and "a`" wrote over `a` itself. The JS writer refuses it too.
     */
    if(!empty_string(path) && delimiter[0]) {
        size_t len = strlen(path);
        char dd[3] = {delimiter[0], delimiter[0], 0};
        if(path[0] == delimiter[0] || path[len-1] == delimiter[0] || strstr(path, dd)) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "empty segment in path",
                "path",         "%s", path,
                NULL
            );
            JSON_DECREF(value)
            return -1;
        }
    }

    /*
     *  A path of one segment is the key itself: what split2() answers for
     *  it, without copying it four times. The same json_object_set() and
     *  the same log if it fails.
     */
    if(!empty_string(path) && !search_delimiter(path, delimiter[0])) {
        int ret = 0;
        if(json_object_set(kw, path, value)<0) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "json_object_set() FAILED",
                "path",         "%s", path,
                "segment",      "%s", path,
                NULL
            );
            ret = -1;
        }
        JSON_DECREF(value)
        return ret;
    }

    int list_size = 0;
    const char **segments = split2(path?path:"", delimiter, &list_size);
    if(list_size <= 0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "path empty",
            "path",         "%s", path?path:"",
            NULL
        );
        split_free2(segments);
        JSON_DECREF(value)
        return -1;
    }

    int ret = -1;
    json_t *v = kw;
    for(int i=0; i<list_size; i++) {
        const char *segment = *(segments +i);
        BOOL last = (i == list_size-1)? TRUE : FALSE;

        if(json_is_object(v)) {
            if(last) {
                if(json_object_set(v, segment, value)<0) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "json_object_set() FAILED",
                        "path",         "%s", path,
                        "segment",      "%s", segment,
                        NULL
                    );
                } else {
                    ret = 0;
                }
                break;
            }
            json_t *next = json_object_get(v, segment);
            if(!next) {
                next = json_object();
                if(json_object_set_new(v, segment, next) < 0) {
                    /*  It freed `next` (a key that is not valid UTF-8):
                     *  walking on read freed memory.  */
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "json_object_set_new() FAILED",
                        "path",         "%s", path,
                        "segment",      "%s", segment,
                        NULL
                    );
                    break;
                }
            }
            v = next;

        } else if(json_is_array(v)) {
            int idx = atoi(segment);
            json_t *next = json_array_get(v, (size_t)idx);
            if(!next) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "path not found",
                    "path",         "%s", path,
                    "segment",      "%s", segment,
                    "idx",          "%d", idx,
                    NULL
                );
                gobj_trace_json_masked(gobj, v, "path not found");
                break;
            }
            if(last) {
                if(json_array_set(v, (size_t)idx, value)<0) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "json_array_set() FAILED",
                        "path",         "%s", path,
                        "segment",      "%s", segment,
                        NULL
                    );
                } else {
                    ret = 0;
                }
                break;
            }
            v = next;

        } else {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "long path",
                "path",         "%s", path,
                "segment",      "%s", segment,
                NULL
            );
            break;
        }
    }

    JSON_DECREF(value)
    split_free2(segments);
    return ret;
}

/***************************************************************************
 *  Like json_object_set but with a path and subdict.
 ***************************************************************************/
PUBLIC int kw_set_subdict_value(
    hgobj gobj,
    json_t* kw,
    const char *path,
    const char *key,
    json_t *value // owned
) {
    /*
     *  A subdict already there, under a path of one segment: what
     *  kw_get_dict() with KW_CREATE answers, without building and freeing
     *  the default dict it is handed (C_IOGATE sets two keys of __temp__ in
     *  every message it receives). Anything else goes to kw_get_dict(), its
     *  creation and its logs.
     */
    json_t *jn_subdict = NULL;
    if(json_is_object(kw) && path && !search_delimiter(path, delimiter[0])) {
        jn_subdict = json_object_get(kw, path);
        if(!json_is_object(jn_subdict)) {
            jn_subdict = NULL;
        }
    }
    if(!jn_subdict) {
        jn_subdict = kw_get_dict(gobj, kw, path, json_object(), KW_CREATE);
    }
    if(!jn_subdict) {
        // Error already logged
        KW_DECREF(value);
        return -1;
    }
    if(json_object_set_new(jn_subdict, key, value)<0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "json_object_set_new() FAILED",
            "path",         "%s", path,
            "key",          "%s", key,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  Delete the value searched by path
 ***************************************************************************/
PUBLIC int kw_delete(
    hgobj gobj,
    json_t *kw,
    const char *path
) {
    int ret = 0;
    char *s = gbmem_strdup(path);
    char *k = strrchr(s, delimiter[0]);
    if(k) {
        *k = 0;
        k++;
        json_t *v = kw_find_path(gobj, kw, s, TRUE);
        json_t *jn_item = json_object_get(v, k);
        if(jn_item) {
            json_object_del(v, k);
        } else {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path not found",
                "path",         "%s", s,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path not found");
            ret = -1;
        }

    } else {
        json_t *jn_item = json_object_get(kw, path);
        if(jn_item) {
            json_object_del(kw, path);
        } else {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path not found",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path not found");
            ret = -1;
        }
    }

    GBMEM_FREE(s);
    return ret;
}

/***************************************************************************
 *   Delete subkey
 ***************************************************************************/
PUBLIC int kw_delete_subkey(hgobj gobj, json_t *kw, const char *path, const char *key)
{
    json_t *jn_dict = kw_get_dict(gobj, kw, path, 0, 0);
    if(!jn_dict) {
        gobj_log_error(gobj,  LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "subdict not found",
            "subdict",      "%s", path,
            NULL
        );
        return -1;
    }
    if(!kw_has_key(jn_dict, key)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "key not found",
            "subdict",      "%s", path,
            "key",          "%s", key,
            NULL
        );
        gobj_trace_json_masked(gobj, kw, "key not found");
        return -1;
    }
    return json_object_del(jn_dict, key);
}

/***************************************************************************
    Get a the idx of simple json item in a json list.
    Return -1 if not found
 ***************************************************************************/
PUBLIC int kw_find_str_in_list(
    hgobj gobj,
    json_t *kw_list,
    const char *str
)
{
    if(!str || !json_is_array(kw_list)) {
        return -1;
    }

    size_t idx;
    json_t *jn_str;
    json_array_foreach(kw_list, idx, jn_str) {
        const char *str_ = json_string_value(jn_str);
        if(!str_) {
            continue;
        }
        if(strcmp(str, str_)==0) {
            return (int)idx;
        }
    }

    return -1;
}

/***************************************************************************
    Utility for databases.
    Being field `kw` a list of id record [{id...},...] return the record idx with `id`
    Return -1 if not found
 ***************************************************************************/
int kwid_find_record_in_list(
    hgobj gobj,
    json_t *kw_list,
    const char *id,
    kw_flag_t flag
)
{
    if(!id || !json_is_array(kw_list)) {
        if(flag & KW_VERBOSE) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "id NULL or kw_list is not a list",
                NULL
            );
        }
        return -1;
    }

    int idx; json_t *record;
    json_array_foreach(kw_list, idx, record) {
        const char *id_ = kw_get_str(gobj, record, "id", 0, 0);
        if(!id_) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "list item is not a id record",
                NULL
            );
            return -1;
        }
        if(strcmp(id, id_)==0) {
            return idx;
        }
    }

    if(flag & KW_VERBOSE) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "record not found in this list",
            "id",           "%s", id,
            NULL
        );
    }
    return -1;
}

/***************************************************************************
    Get a the idx of simple json item in a json list.
    Return -1 if not found
 ***************************************************************************/
PUBLIC int kw_find_json_in_list(
    hgobj gobj,
    json_t *kw_list,  // not owned
    json_t *item,  // not owned
    kw_flag_t flag

)
{
    if(!item || !json_is_array(kw_list)) {
        if(flag & KW_VERBOSE) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "item NULL or kw_list is not a list",
                NULL
            );
        }
        return -1;
    }

    int idx;
    json_t *jn_item;

    json_array_foreach(kw_list, idx, jn_item) {
        if(json_is_identical(item, jn_item)) {
            return idx;
        }
    }

    if(flag & KW_VERBOSE) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "item not found in this list",
            "item",         "%j", item,
            NULL
        );
    }
    return -1;
}

/***************************************************************************
    Being `kw` a row's list or list of dicts [{},...],
    return a new list of **duplicated** kw filtering the rows by `jn_filter` (where),
    If match_fn is 0 then kw_match_simple is used.
 ***************************************************************************/
PUBLIC json_t *kw_select( // WARNING return **duplicated** objects
    hgobj gobj,
    json_t *kw,         // not owned
    json_t *jn_filter,  // owned
    BOOL (*match_fn) (
        json_t *kw,         // not owned
        json_t *jn_filter   // owned
    )
)
{
    if(!match_fn) {
        match_fn = kw_match_simple;
    }
    json_t *kw_new = json_array();

    if(json_is_array(kw)) {
        size_t idx;
        json_t *jn_value;
        json_array_foreach(kw, idx, jn_value) {
            KW_INCREF(jn_filter);
            if(match_fn(jn_value, jn_filter)) {
                json_t *jn_row = kw_duplicate(gobj, jn_value);
                json_array_append_new(kw_new, jn_row);
            }
        }
    } else if(json_is_object(kw)) {
        KW_INCREF(jn_filter);
        if(match_fn(kw, jn_filter)) {
            json_t *jn_row = kw_duplicate(gobj, kw);
            json_array_append_new(kw_new, jn_row);
        }

    } else  {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw MUST BE a json array or object",
            NULL
        );
        return kw_new;
    }

    KW_DECREF(jn_filter);
    return kw_new;
}

/***************************************************************************
    Being `kw` a row's list or list of dicts [{},...],
    return a new list of incref (clone) kw filtering the rows by `jn_filter` (where),
    If match_fn is 0 then kw_match_simple is used.
 ***************************************************************************/
PUBLIC json_t *kw_collect( // WARNING return **duplicated** objects
    hgobj gobj,
    json_t *kw,         // not owned
    json_t *jn_filter,  // owned
    BOOL (*match_fn) (
        json_t *kw,         // not owned
        json_t *jn_filter   // owned
    )
)
{
    if(!match_fn) {
        match_fn = kw_match_simple;
    }
    json_t *kw_new = json_array();

    if(json_is_array(kw)) {
        size_t idx;
        json_t *jn_value;
        json_array_foreach(kw, idx, jn_value) {
            KW_INCREF(jn_filter);
            if(match_fn(jn_value, jn_filter)) {
                json_t *jn_row = json_incref(jn_value);
                json_array_append_new(kw_new, jn_row);
            }
        }
    } else if(json_is_object(kw)) {
        KW_INCREF(jn_filter);
        if(match_fn(kw, jn_filter)) {
            json_t *jn_row = json_incref(kw);
            json_array_append_new(kw_new, jn_row);
        }

    } else  {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw MUST BE a json array or object",
            NULL
        );
        return kw_new;
    }

    KW_DECREF(jn_filter);
    return kw_new;
}

/***************************************************************************
    Internal helpers for path-tracked comparison
 ***************************************************************************/
PRIVATE BOOL _kwid_compare_lists_path(
    hgobj gobj,
    json_t *list_,
    json_t *expected_,
    const char **ignore_keys,
    BOOL without_metadata,
    BOOL without_private,
    BOOL verbose,
    const char *path,
    int depth
);

PRIVATE void _build_compare_path(
    char *buf, size_t bufsz, const char *parent, const char *child)
{
    if(parent[0]) {
        snprintf(buf, bufsz, "%s%c%s", parent, delimiter[0], child);
    } else {
        snprintf(buf, bufsz, "%s", child);
    }
}

/***************************************************************************
    Internal: Compare deeply two json values with path tracking.
 ***************************************************************************/
PRIVATE BOOL _kwid_compare_records_path(
    hgobj gobj,
    json_t *record_,
    json_t *expected_,
    const char **ignore_keys,
    BOOL without_metadata,
    BOOL without_private,
    BOOL verbose,
    const char *path,
    int depth
)
{
    BOOL ret = TRUE;
    if(depth >= KWID_MAX_COMPARE_DEPTH) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "compare: max nesting depth exceeded",
            "path",         "%s", path,
            "depth",        "%d", depth,
            NULL
        );
        return FALSE;
    }
    json_t *record = json_deep_copy(record_);
    json_t *expected = json_deep_copy(expected_);
    if(!record) {
        if(verbose) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "record NULL",
                "path",         "%s", path,
                NULL
            );
        }
        JSON_DECREF(record);
        JSON_DECREF(expected);
        return FALSE;
    }
    if(!expected) {
        if(verbose) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "expected NULL",
                "path",         "%s", path,
                NULL
            );
        }
        JSON_DECREF(record);
        JSON_DECREF(expected);
        return FALSE;
    }

    if(json_typeof(record) != json_typeof(expected)) { // json_typeof CONTROLADO
        ret = FALSE;
        if(verbose) {
            json_t *jn_diff = json_object();
            json_object_set(jn_diff, "expected", expected);
            json_object_set(jn_diff, "found", record);
            if(path[0]) {
                gobj_trace_json(gobj, jn_diff, "compare: type mismatch at '%s'", path);
            } else {
                gobj_trace_json(gobj, jn_diff, "compare: type mismatch");
            }
            json_decref(jn_diff);
        }
    } else {
        switch(json_typeof(record)) {
            case JSON_ARRAY:
                {
                    if(!_kwid_compare_lists_path(
                            gobj,
                            record,
                            expected,
                            ignore_keys,
                            without_metadata,
                            without_private,
                            verbose,
                            path,
                            depth+1)) {
                        ret = FALSE;
                    }
                }
                break;

            case JSON_OBJECT:
                {
                    if(without_metadata) {
                        kw_delete_metadata_keys(record);
                        kw_delete_metadata_keys(expected);
                    }
                    if(without_private) {
                        kw_delete_private_keys(record);
                        kw_delete_private_keys(expected);
                    }

                    /*
                     *  Delete ignored keys from both copies upfront.
                     *  This is consistent with without_metadata/without_private
                     *  and avoids the bug where ignored keys remained after the loop,
                     *  causing false "remain items" mismatches.
                     */
                    if(ignore_keys) {
                        for(const char **p = ignore_keys; *p; p++) {
                            json_object_del(record, *p);
                            json_object_del(expected, *p);
                        }
                    }

                    void *n; const char *key; json_t *value;
                    json_object_foreach_safe(record, n, key, value) {
                        char child_path[1024];
                        _build_compare_path(child_path, sizeof(child_path), path, key);

                        if(!kw_has_key(expected, key)) {
                            ret = FALSE;
                            if(verbose) {
                                json_t *jn_diff = json_object();
                                json_object_set(jn_diff, "found", value);
                                gobj_trace_json(gobj, jn_diff,
                                    "compare: key not in expected at '%s'", child_path);
                                json_decref(jn_diff);
                            }
                            break;
                        }
                        json_t *value2 = json_object_get(expected, key);

                        if(json_is_object(value) || json_is_array(value)) {
                            /*
                             *  Recursive compare for nested objects and arrays.
                             *  The recursive call logs with the full path.
                             */
                            if(!_kwid_compare_records_path(
                                    gobj,
                                    value,
                                    value2,
                                    ignore_keys,
                                    without_metadata,
                                    without_private,
                                    verbose,
                                    child_path,
                                    depth+1
                                )) {
                                ret = FALSE;
                                /* Recursive call already logged with full path */
                            }
                        } else {
                            /*
                             *  Simple values (string, integer, real, boolean, null)
                             */
                            if(cmp_two_simple_json(value, value2)!=0) {
                                ret = FALSE;
                                if(verbose) {
                                    json_t *jn_diff = json_object();
                                    json_object_set(jn_diff, "expected", value2);
                                    json_object_set(jn_diff, "found", value);
                                    gobj_trace_json(gobj, jn_diff,
                                        "compare: value mismatch at '%s'", child_path);
                                    json_decref(jn_diff);
                                }
                            }
                        }

                        if(ret == FALSE) {
                            break;
                        }

                        /*
                         *  IMPORTANT: delete from expected first, then from record.
                         *  `key` points to memory inside record's hashtable entry;
                         *  deleting from record first would free `key`, making
                         *  the second json_object_del use a dangling pointer.
                         */
                        json_object_del(expected, key);
                        json_object_del(record, key);
                    }

                    if(ret == TRUE) {
                        if(json_object_size(record)>0) {
                            ret = FALSE;
                            if(verbose) {
                                if(path[0]) {
                                    gobj_trace_json(gobj, record,
                                        "compare: extra keys in record at '%s'", path);
                                } else {
                                    gobj_trace_json(gobj, record,
                                        "compare: extra keys in record");
                                }
                            }
                        }
                        if(json_object_size(expected)>0) {
                            ret = FALSE;
                            if(verbose) {
                                if(path[0]) {
                                    gobj_trace_json(gobj, expected,
                                        "compare: extra keys in expected at '%s'", path);
                                } else {
                                    gobj_trace_json(gobj, expected,
                                        "compare: extra keys in expected");
                                }
                            }
                        }
                    }
                }
                break;

            default:
                /*
                 *  Simple types: string, integer, real, boolean, null
                 */
                if(cmp_two_simple_json(record, expected)!=0) {
                    ret = FALSE;
                    if(verbose) {
                        json_t *jn_diff = json_object();
                        json_object_set(jn_diff, "expected", expected);
                        json_object_set(jn_diff, "found", record);
                        if(path[0]) {
                            gobj_trace_json(gobj, jn_diff,
                                "compare: value mismatch at '%s'", path);
                        } else {
                            gobj_trace_json(gobj, jn_diff,
                                "compare: value mismatch");
                        }
                        json_decref(jn_diff);
                    }
                }
                break;
        }
    }

    JSON_DECREF(record);
    JSON_DECREF(expected);
    return ret;
}

/***************************************************************************
    Internal: Compare deeply two json lists with path tracking.
 ***************************************************************************/
PRIVATE BOOL _kwid_compare_lists_path(
    hgobj gobj,
    json_t *list_,
    json_t *expected_,
    const char **ignore_keys,
    BOOL without_metadata,
    BOOL without_private,
    BOOL verbose,
    const char *path,
    int depth
)
{
    BOOL ret = TRUE;
    if(depth >= KWID_MAX_COMPARE_DEPTH) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "compare: max nesting depth exceeded",
            "path",         "%s", path,
            "depth",        "%d", depth,
            NULL
        );
        return FALSE;
    }
    json_t *list = json_deep_copy(list_);
    json_t *expected = json_deep_copy(expected_);
    if(!list) {
        JSON_DECREF(list);
        JSON_DECREF(expected);
        if(verbose) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "list NULL",
                "path",         "%s", path,
                NULL
            );
        }
        return FALSE;
    }
    if(!expected) {
        JSON_DECREF(list);
        JSON_DECREF(expected);
        if(verbose) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "expected NULL",
                "path",         "%s", path,
                NULL
            );
        }
        return FALSE;
    }

    if(json_typeof(list) != json_typeof(expected)) { // json_typeof CONTROLADO
        ret = FALSE;
        if(verbose) {
            json_t *jn_diff = json_object();
            json_object_set(jn_diff, "expected", expected);
            json_object_set(jn_diff, "found", list);
            if(path[0]) {
                gobj_trace_json(gobj, jn_diff, "compare: type mismatch at '%s'", path);
            } else {
                gobj_trace_json(gobj, jn_diff, "compare: type mismatch");
            }
            json_decref(jn_diff);
        }
    } else {
        switch(json_typeof(list)) {
        case JSON_ARRAY:
            {
                int idx1; json_t *r1;
                json_array_foreach(list, idx1, r1) {
                    char child_path[1024];
                    char idx_str[32];
                    snprintf(idx_str, sizeof(idx_str), "%d", idx1);
                    _build_compare_path(child_path, sizeof(child_path), path, idx_str);

                    /*
                     *  Objects with "id" field: match by id for efficiency
                     */
                    const char *id1 = json_is_object(r1) ?
                        kw_get_str(gobj, r1, "id", 0, 0) : NULL;

                    if(id1) {
                        int idx2 = kwid_find_record_in_list(gobj, expected, id1, 0);
                        if(idx2 < 0) {
                            ret = FALSE;
                            if(verbose) {
                                json_t *jn_diff = json_object();
                                json_object_set(jn_diff, "item", r1);
                                gobj_trace_json(gobj, jn_diff,
                                    "compare: record id '%s' not found in expected at '%s'",
                                    id1, child_path);
                                json_decref(jn_diff);
                            }
                            break;
                        }
                        json_t *r2 = json_array_get(expected, idx2);

                        if(!_kwid_compare_records_path(
                            gobj,
                            r1,
                            r2,
                            ignore_keys,
                            without_metadata,
                            without_private,
                            verbose,
                            child_path,
                            depth+1)
                        ) {
                            ret = FALSE;
                            /* Recursive call already logged with full path */
                            break;
                        }

                        json_array_remove(expected, idx2);
                        if(json_array_remove(list, idx1)==0) {
                            idx1--;
                        }

                    } else if(json_is_object(r1) || json_is_array(r1)) {
                        /*
                         *  Objects without "id" or nested arrays:
                         *  find match using deep compare (respects ignore_keys etc.)
                         */
                        BOOL found = FALSE;
                        int idx2; json_t *r2;
                        json_array_foreach(expected, idx2, r2) {
                            if(_kwid_compare_records_path(
                                gobj,
                                r1,
                                r2,
                                ignore_keys,
                                without_metadata,
                                without_private,
                                FALSE,  // don't verbose during search
                                "",
                                depth+1)
                            ) {
                                found = TRUE;
                                json_array_remove(expected, idx2);
                                break;
                            }
                        }
                        if(!found) {
                            ret = FALSE;
                            if(verbose) {
                                json_t *jn_diff = json_object();
                                json_object_set(jn_diff, "item", r1);
                                gobj_trace_json(gobj, jn_diff,
                                    "compare: item not found in expected at '%s'",
                                    child_path);
                                json_decref(jn_diff);
                            }
                            break;
                        }
                        if(json_array_remove(list, idx1)==0) {
                            idx1--;
                        }

                    } else {
                        /*
                         *  Simple values (string, integer, real, boolean, null):
                         *  find exact match
                         */
                        int idx2 = kw_find_json_in_list(gobj, expected, r1, 0);
                        if(idx2 < 0) {
                            ret = FALSE;
                            if(verbose) {
                                json_t *jn_diff = json_object();
                                json_object_set(jn_diff, "item", r1);
                                gobj_trace_json(gobj, jn_diff,
                                    "compare: item not found in expected at '%s'",
                                    child_path);
                                json_decref(jn_diff);
                            }
                            break;
                        }
                        json_array_remove(expected, idx2);
                        if(json_array_remove(list, idx1)==0) {
                            idx1--;
                        }
                    }
                }

                if(ret == TRUE) {
                    if(json_array_size(list)>0) {
                        ret = FALSE;
                        if(verbose) {
                            if(path[0]) {
                                gobj_trace_json(gobj, list,
                                    "compare: extra items in list (%d) at '%s'",
                                    (int)json_array_size(list), path);
                            } else {
                                gobj_trace_json(gobj, list,
                                    "compare: extra items in list (%d)",
                                    (int)json_array_size(list));
                            }
                        }
                    }
                    if(json_array_size(expected)>0) {
                        ret = FALSE;
                        if(verbose) {
                            if(path[0]) {
                                gobj_trace_json(gobj, expected,
                                    "compare: extra items in expected (%d) at '%s'",
                                    (int)json_array_size(expected), path);
                            } else {
                                gobj_trace_json(gobj, expected,
                                    "compare: extra items in expected (%d)",
                                    (int)json_array_size(expected));
                            }
                        }
                    }
                }
            }
            break;

        case JSON_OBJECT:
            {
                if(!_kwid_compare_records_path(
                    gobj,
                    list,
                    expected,
                    ignore_keys,
                    without_metadata,
                    without_private,
                    verbose,
                    path,
                    depth+1)
                ) {
                    ret = FALSE;
                }
            }
            break;

        default:
            /*
             *  Simple types: compare directly
             */
            if(cmp_two_simple_json(list, expected)!=0) {
                ret = FALSE;
                if(verbose) {
                    json_t *jn_diff = json_object();
                    json_object_set(jn_diff, "expected", expected);
                    json_object_set(jn_diff, "found", list);
                    if(path[0]) {
                        gobj_trace_json(gobj, jn_diff,
                            "compare: value mismatch at '%s'", path);
                    } else {
                        gobj_trace_json(gobj, jn_diff,
                            "compare: value mismatch");
                    }
                    json_decref(jn_diff);
                }
            }
            break;
        }
    }

    JSON_DECREF(list);
    JSON_DECREF(expected);
    return ret;
}

/***************************************************************************
    Compare deeply two json values. Can be dicts, lists, or simple values.
    Dicts and lists can be disordered.
 ***************************************************************************/
PUBLIC BOOL kwid_compare_records(
    hgobj gobj,
    json_t *record_, // NOT owned
    json_t *expected_, // NOT owned
    const char **ignore_keys,
    BOOL without_metadata,
    BOOL without_private,
    BOOL verbose
)
{
    return _kwid_compare_records_path(
        gobj, record_, expected_, ignore_keys,
        without_metadata, without_private, verbose, "", 0
    );
}

/***************************************************************************
    Compare deeply two json lists. Items can be disordered.
    Handles arrays of objects (with or without "id" field),
    arrays of arrays, and arrays of simple values.
 ***************************************************************************/
PUBLIC BOOL kwid_compare_lists(
    hgobj gobj,
    json_t *list_, // NOT owned
    json_t *expected_, // NOT owned
    const char **ignore_keys,
    BOOL without_metadata,
    BOOL without_private,
    BOOL verbose
)
{
    return _kwid_compare_lists_path(
        gobj, list_, expected_, ignore_keys,
        without_metadata, without_private, verbose, "", 0
    );
}

/***************************************************************************
 *  Get an dict value from an json object searched by path
 ***************************************************************************/
PUBLIC json_t *kw_get_dict(
    hgobj gobj,
    json_t *kw,
    const char *path,
    json_t *default_value,
    kw_flag_t flag)
{
    json_t *jn_dict = kw_find_path(gobj, kw, path, FALSE);
    if(!jn_dict) {
        if((flag & KW_CREATE) && !kw) {
            /*  Nowhere to create it: handed back, the default was an
             *  orphan the caller wrote into and nobody freed.  */
            JSON_DECREF(default_value)
            return NULL;    // Error already logged (kw_find_path)
        }
        if((flag & KW_CREATE) && default_value && kw) {
            if(kw_set_dict_value(gobj, kw, path, default_value) < 0) {
                /*  It spent default_value: returning it handed the
                 *  caller freed memory.  */
                return NULL;    // Error already logged
            }
            return default_value;
        }
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path NOT FOUND, default value returned",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path NOT FOUND, default value returned of '%s'", path);
        }
        return default_value;
    }
    if(!json_is_object(jn_dict)) {
        if((flag & KW_CREATE) && json_is_null(jn_dict) && !default_value) {
            /*  A null with no default: as a missing key, NULL (and said
             *  as a missing key when it is required).  */
            if(flag & KW_REQUIRED) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "path NOT FOUND, default value returned",
                    "path",         "%s", path,
                    NULL
                );
                gobj_trace_json_masked(gobj, kw, "path NOT FOUND, default value returned of '%s'", path);
            }
            return NULL;
        }
        if((flag & KW_CREATE) && json_is_null(jn_dict) && default_value) {
            /*  A null is "no value" (empty_json()): the create replaces
             *  it, as a missing key.  */
            if(kw_set_dict_value(gobj, kw, path, default_value) < 0) {
                return NULL;    // Error already logged
            }
            return default_value;
        }
        if(flag & KW_CREATE) {
            /*  The caller means to write inside it: the default handed
             *  back was an orphan it wrote into, and nobody freed.  */
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path holds a value that is not a json dict, cannot create",
                "path",         "%s", path,
                NULL
            );
            JSON_DECREF(default_value)
            return NULL;
        }
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path MUST BE a json dict, default value returned",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path MUST BE a json dict, default value returned of '%s'", path);
        }
        return default_value;
    }
    JSON_DECREF(default_value);

    if(flag & KW_EXTRACT) {
        json_incref(jn_dict);
        kw_delete(gobj, kw, path);
    }

    return jn_dict;
}

/***************************************************************************
 *  Get an list value from an json object searched by path
 ***************************************************************************/
PUBLIC json_t *kw_get_list(
    hgobj gobj,
    json_t *kw,
    const char *path,
    json_t *default_value,
    kw_flag_t flag)
{
    json_t *jn_list = kw_find_path(gobj, kw, path, FALSE);
    if(!jn_list) {
        if((flag & KW_CREATE) && !kw) {
            /*  Nowhere to create it: handed back, the default was an
             *  orphan the caller wrote into and nobody freed.  */
            JSON_DECREF(default_value)
            return NULL;    // Error already logged (kw_find_path)
        }
        if((flag & KW_CREATE) && default_value && kw) {
            if(kw_set_dict_value(gobj, kw, path, default_value) < 0) {
                /*  It spent default_value: returning it handed the
                 *  caller freed memory.  */
                return NULL;    // Error already logged
            }
            return default_value;
        }
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path NOT FOUND, default value returned",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path NOT FOUND, default value returned '%s'", path);
        }
        return default_value;
    }
    if(!json_is_array(jn_list)) {
        if((flag & KW_CREATE) && json_is_null(jn_list) && !default_value) {
            /*  A null with no default: as a missing key, NULL (and said
             *  as a missing key when it is required).  */
            if(flag & KW_REQUIRED) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "path NOT FOUND, default value returned",
                    "path",         "%s", path,
                    NULL
                );
                gobj_trace_json_masked(gobj, kw, "path NOT FOUND, default value returned '%s'", path);
            }
            return NULL;
        }
        if((flag & KW_CREATE) && json_is_null(jn_list) && default_value) {
            /*  A null is "no value" (empty_json()): the create replaces
             *  it, as a missing key.  */
            if(kw_set_dict_value(gobj, kw, path, default_value) < 0) {
                return NULL;    // Error already logged
            }
            return default_value;
        }
        if(flag & KW_CREATE) {
            /*  The caller means to write inside it: the default handed
             *  back was an orphan it wrote into, and nobody freed.  */
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path holds a value that is not a json list, cannot create",
                "path",         "%s", path,
                NULL
            );
            JSON_DECREF(default_value)
            return NULL;
        }
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path MUST BE a json list, default value returned",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path '%s' MUST BE a json list, default value returned", path);
        }
        return default_value;
    }
    JSON_DECREF(default_value);

    if(flag & KW_EXTRACT) {
        json_incref(jn_list);
        kw_delete(gobj, kw, path);
    }

    return jn_list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *kw_get_list_value(
    hgobj gobj,
    json_t *kw,
    int idx,
    kw_flag_t flag)
{
    if(!json_is_array(kw)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw MUST BE a json array",
            NULL
        );
        return 0;
    }
    if(idx >= json_array_size(kw)) {
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "list idx NOT FOUND",
                "idx",          "%d", (int)idx,
                "array_size",   "%d", (int)json_array_size(kw),
                NULL
            );
        }
        return 0;
    }

    json_t *v = json_array_get(kw, idx);
    if(v && (flag & KW_EXTRACT)) {
        json_incref(v);
        json_array_remove(kw, idx);
    }
    return v;
}

/***************************************************************************
 *  Get an int value from an json object searched by path
 ***************************************************************************/
PUBLIC json_int_t kw_get_int(
    hgobj gobj,
    json_t *kw,
    const char *path,
    json_int_t default_value,
    kw_flag_t flag)
{
    json_t *jn_int = kw_find_path(gobj, kw, path, FALSE);
    if(!jn_int) {
        if((flag & KW_CREATE) && kw) {
            json_t *jn_new = json_integer(default_value);
            kw_set_dict_value(gobj, kw, path, jn_new);
            return default_value;
        }
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path NOT FOUND, default value returned",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path NOT FOUND, default value returned '%s'", path);
        }
        return default_value;
    }
    if(!(json_is_real(jn_int) || json_is_integer(jn_int))) {
        if(!(flag & KW_WILD_NUMBER)) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path MUST BE a json integer",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path MUST BE a json integer '%s'", path);
            return default_value;
        }
    }

    json_int_t value = 0;
    if(json_is_integer(jn_int)) {
        value = json_integer_value(jn_int);
    } else if(json_is_real(jn_int)) {
        value = (json_int_t)json_real_value(jn_int);
    } else if(json_is_boolean(jn_int)) {
        value = json_is_true(jn_int)?1:0;
    } else if(json_is_string(jn_int)) {
        const char *v = json_string_value(jn_int);
//         if(*v == '0') {
//             value = strtoll(v, 0, 8);
//         } else if(*v == 'x' || *v == 'X') {
//             value = strtoll(v, 0, 16);
//         } else {
//             value = strtoll(v, 0, 10);
//         }
        value = strtoll(v, 0, 0); // WARNING change by this: with base 0 strtoll() does all
    } else if(json_is_null(jn_int)) {
        value = 0;
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "path MUST BE a simple json element",
            "path",         "%s", path,
            NULL
        );
        gobj_trace_json_masked(gobj, kw, "path MUST BE a simple json element '%s'", path);
        return 0;
    }
    if(flag & KW_EXTRACT) {
        kw_delete(gobj, kw, path);
    }
    return value;
}

/***************************************************************************
 *  Get an real value from an json object searched by path
 ***************************************************************************/
PUBLIC double kw_get_real(
    hgobj gobj,
    json_t *kw,
    const char *path,
    double default_value,
    kw_flag_t flag)
{
    json_t *jn_real = kw_find_path(gobj, kw, path, FALSE);
    if(!jn_real) {
        if((flag & KW_CREATE) && kw) {
            json_t *jn_new = json_real(default_value);
            kw_set_dict_value(gobj, kw, path, jn_new);
            return default_value;
        }
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path NOT FOUND, default value returned",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path NOT FOUND, default value returned '%s'", path);
        }
        return default_value;
    }
    if(!(json_is_real(jn_real) || json_is_integer(jn_real))) {
        if(!(flag & KW_WILD_NUMBER)) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path MUST BE a json real",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path MUST BE a json real '%s'", path);
            return default_value;
        }
    }

    double value = 0;
    if(json_is_real(jn_real)) {
        value = json_real_value(jn_real);
    } else if(json_is_integer(jn_real)) {
        value = (double)json_integer_value(jn_real);
    } else if(json_is_boolean(jn_real)) {
        value = json_is_true(jn_real)?1.0:0.0;
    } else if(json_is_string(jn_real)) {
        value = atof(json_string_value(jn_real));
    } else if(json_is_null(jn_real)) {
        value = 0;
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "path MUST BE a simple json element",
            "path",         "%s", path,
            NULL
        );
        gobj_trace_json_masked(gobj, kw, "path MUST BE a simple json element '%s'", path);
        return 0;
    }
    if(flag & KW_EXTRACT) {
        kw_delete(gobj, kw, path);
    }
    return value;
}

/***************************************************************************
 *  Get a bool value from an json object searched by path
 ***************************************************************************/
PUBLIC BOOL kw_get_bool(
    hgobj gobj,
    json_t *kw,
    const char *path,
    BOOL default_value,
    kw_flag_t flag)
{
    json_t *jn_bool = kw_find_path(gobj, kw, path, FALSE);
    if(!jn_bool) {
        if((flag & KW_CREATE) && kw) {
            json_t *jn_new = json_boolean(default_value);
            kw_set_dict_value(gobj, kw, path, jn_new);
            return default_value;
        }
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path NOT FOUND, default value returned",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path NOT FOUND, default value returned '%s'", path);
        }
        return default_value;
    }
    if(!json_is_boolean(jn_bool)) {
        if(!(flag & KW_WILD_NUMBER)) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path MUST BE a json boolean",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path MUST BE a json boolean '%s'", path);
            return default_value;
        }
    }

    BOOL value = 0;
    if(json_is_boolean(jn_bool)) {
        value = json_is_true(jn_bool)?1:0;
    } else if(json_is_integer(jn_bool)) {
        value = json_integer_value(jn_bool)?1:0;
    } else if(json_is_real(jn_bool)) {
        value = json_real_value(jn_bool)?1:0;
    } else if(json_is_string(jn_bool)) {
        const char *v = json_string_value(jn_bool);
        if(strcasecmp(v, "TRUE")==0) {
            value = 1;
        } else if(strcasecmp(v, "FALSE")==0) {
            value = 0;
        } else {
            value = atoi(v)?1:0;
        }
    } else if(json_is_null(jn_bool)) {
        value = 0;
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "path MUST BE a simple json element",
            "path",         "%s", path,
            NULL
        );
        gobj_trace_json_masked(gobj, kw, "path MUST BE a simple json element '%s'", path);
        return 0;
    }
    if(flag & KW_EXTRACT) {
        kw_delete(gobj, kw, path);
    }
    return value;
}

/***************************************************************************
 *  Get a string value from an json object searched by path
 ***************************************************************************/
PUBLIC const char *kw_get_str(
    hgobj gobj,
    json_t *kw,
    const char *path,
    const char *default_value,
    kw_flag_t flag)
{
    json_t *jn_str = kw_find_path(gobj, kw, path, FALSE);
    if(!jn_str) {
        if((flag & KW_CREATE) && kw) {
            json_t *jn_new;
            if(!default_value) {
                jn_new = json_null();
            } else {
                jn_new = json_string(default_value);
            }
            kw_set_dict_value(gobj, kw, path, jn_new);
            return default_value;
        }
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path NOT FOUND, default value returned",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path NOT FOUND, default value returned '%s'", path);
        }
        return default_value;
    }
    if(!json_is_string(jn_str)) {
        if(!json_is_null(jn_str)) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path MUST BE a json str",
                "path",         "%s", path,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "path MUST BE a json str");
        }
        return default_value;
    }

    if(flag & KW_EXTRACT) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot extract a string",
            "path",         "%s", path,
            NULL
        );
    }

    const char *str = json_string_value(jn_str);
    return str;
}

/***************************************************************************
 *  Get any value from an json object searched by path
 ***************************************************************************/
PUBLIC json_t *kw_get_dict_value(
    hgobj gobj,
    json_t *kw,
    const char *path,
    json_t *default_value,  // owned
    kw_flag_t flag)
{
    json_t *jn_value = kw_find_path(gobj, kw, path, FALSE);
    if(!jn_value) {
        if((flag & KW_CREATE) && !kw) {
            JSON_DECREF(default_value)
            return NULL;    // Error already logged (kw_find_path)
        }
        if((flag & KW_CREATE) && default_value && kw) {
            if(kw_set_dict_value(gobj, kw, path, default_value) < 0) {
                /*  It spent default_value: returning it handed the
                 *  caller freed memory.  */
                return NULL;    // Error already logged
            }
            return default_value;
        }
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "path NOT FOUND, default value returned",
                "path",         "%s", path,
                NULL
                );
            gobj_trace_json_masked(gobj, kw, "path NOT FOUND, default value returned '%s'", path);
        }
        return default_value;
    }
    JSON_DECREF(default_value)

    if(flag & KW_EXTRACT) {
        json_incref(jn_value);
        kw_delete(gobj, kw, path);
    }
    return jn_value;
}

/***************************************************************************
 *  Get any value from an json object searched by path and subdict
 ***************************************************************************/
PUBLIC json_t *kw_get_subdict_value(
    hgobj gobj,
    json_t *kw,
    const char *path,
    const char *key,
    json_t *default_value,  // owned
    kw_flag_t flag)
{
    json_t *jn_subdict = kw_find_path(gobj, kw, path, FALSE);
    if(!jn_subdict) {
        if((flag & KW_CREATE) && kw) {
            jn_subdict = json_object();
            if(kw_set_dict_value(gobj, kw, path, jn_subdict) < 0) {
                /*  It spent jn_subdict: going on read freed memory.  */
                JSON_DECREF(default_value)
                return NULL;    // Error already logged
            }
        } else {
            if(flag & KW_REQUIRED) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "path NOT FOUND, default value returned",
                    "path",         "%s", path,
                    NULL
                    );
                gobj_trace_json_masked(gobj, kw, "path NOT FOUND, default value returned '%s'", path);
            }
            JSON_DECREF(default_value)
            return NULL;
        }
    }

    if(empty_string(key)) {
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "key NULL",
                "path",         "%s", path,
                NULL
            );
        }
        JSON_DECREF(default_value)
        return NULL;
    }
    if(!json_is_object(jn_subdict)) {
        /*  A list is indexed by `key` (atoi), as it always was.  */
        return kw_get_dict_value(gobj, jn_subdict, key, default_value, flag);
    }

    /*
     *  `key` is a KEY (an id, a name -- data), never split as a path: read
     *  as a path, one holding the delimiter addressed a nested entry.
     */
    json_t *jn_value = json_object_get(jn_subdict, key);
    if(!jn_value) {
        if((flag & KW_CREATE) && default_value) {
            if(json_object_set_new(jn_subdict, key, default_value) < 0) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "json_object_set_new() FAILED",
                    "path",         "%s", path,
                    "key",          "%s", key,
                    NULL
                );
                return NULL;    // default_value spent by json_object_set_new()
            }
            return default_value;
        }
        if(flag & KW_REQUIRED) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "key NOT FOUND, default value returned",
                "path",         "%s", path,
                "key",          "%s", key,
                NULL
            );
        }
        return default_value;
    }
    JSON_DECREF(default_value)
    if(flag & KW_EXTRACT) {
        json_incref(jn_value);
        json_object_del(jn_subdict, key);
    }
    return jn_value;
}

/***************************************************************************
    Update kw with other, except keys in except_keys
    First level only
 ***************************************************************************/
PUBLIC void kw_update_except(
    hgobj gobj,
    json_t *kw,  // not owned
    json_t *other,  // not owned
    const char **except_keys
)
{
    const char *key;
    json_t *jn_value;
    json_object_foreach(other, key, jn_value) {
        if(str_in_list(except_keys, key, FALSE)) {
            continue;
        }
        json_object_set(kw, key, jn_value);
    }
}

/***************************************************************************
 *  if binary is inside of kw, incref binary
 ***************************************************************************/
PRIVATE serialize_fields_t * get_serialize_field(const char *binary_field_name)
{
    serialize_fields_t * pf = serialize_fields;
    while(pf->binary_field_name) {
        if(strcmp(pf->binary_field_name, binary_field_name)==0) {
            return pf;
        }
        pf++;
    }
    return 0;
}

/***************************************************************************
    Add to kw the keys of other that kw does not have. First level only.
    The values are shared (incref), not copied. A binary field (the
    `gbuffer` of an event) gets a reference of its own, because KW_DECREF
    releases the binary fields of each kw: kw and other can each be
    released with KW_DECREF.
    A json_object_update_missing() in its place releases the gbuffer
    once too often ("BAD gbuf_decref()").
 ***************************************************************************/
PUBLIC int kw_update_missing(
    hgobj gobj,
    json_t *kw,     // not owned
    json_t *other   // not owned
)
{
    if(!other) {
        return 0;
    }
    if(!json_is_object(kw) || !json_is_object(other)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw and other must be objects",
            NULL
        );
        return -1;
    }

    const char *key;
    json_t *jn_value;
    json_object_foreach(other, key, jn_value) {
        if(json_object_get(kw, key)) {
            continue;
        }
        json_object_set(kw, key, jn_value);

        serialize_fields_t *pf = get_serialize_field(key);
        if(pf && pf->incref_fn) {
            void *binary = (void *)(uintptr_t)json_integer_value(jn_value);
            if(binary) {
                pf->incref_fn(binary);
            }
        }
    }
    return 0;
}

/***************************************************************************
 *  Make a twin of a array: no binary field in it, at any depth (kw_incref()
 *  of a list counts none), whatever `serialize`
 ***************************************************************************/
PRIVATE json_t * _duplicate_array(json_t *kw, const char **keys, int underscores, BOOL serialize)
{
    json_t *kw_dup_ = json_array();

    size_t idx;
    json_t *value;
    json_array_foreach(kw, idx, value) {
        json_t *new_value = 0;
        json_type type = json_typeof(value);
        switch(type) {
        case JSON_OBJECT:
            new_value = _duplicate_object(value, keys, underscores, FALSE);
            break;
        case JSON_ARRAY:
            new_value = _duplicate_array(value, keys, underscores, FALSE);
            break;
        case JSON_STRING:
            /*
             *  As json_deep_copy() copies a string: its bytes and its
             *  length (json_string() read it up to its first NUL and
             *  validated again, as UTF-8, bytes that already are a json).
             */
            new_value = json_stringn_nocheck(
                json_string_value(value),
                json_string_length(value)
            );
            break;
        case JSON_INTEGER:
            {
                /*
                 *  WARNING binary fields in array cannot be managed!
                 */
                json_int_t binary = json_integer_value(value);
                new_value = json_integer(binary);
            }
            break;
        case JSON_REAL:
            new_value = json_real(json_real_value(value));
            break;
        case JSON_TRUE:
            new_value = json_true();
            break;
        case JSON_FALSE:
            new_value = json_false();
            break;
        case JSON_NULL:
            new_value = json_null();
            break;
        }
        json_array_append_new(kw_dup_, new_value);
    }

    return kw_dup_;
}
/***************************************************************************
 *  Make a twin of a object.
 *  `serialize`: kw is the TOP level of a kw, where its binary fields are,
 *  and they are increfed as kw_incref() does. Only there: a nested
 *  "gbuffer" is data (a peer's integer up to 7.30.16 was increfed as a
 *  pointer), and nested dicts and lists are copied with FALSE.
 ***************************************************************************/
PRIVATE json_t * _duplicate_object(json_t *kw, const char **keys, int underscores, BOOL serialize)
{
    json_t *kw_dup_ = json_object();

    const char *key;
    size_t key_len;
    json_t *value;
    json_object_keylen_foreach(kw, key, key_len, value) {
        if(underscores) {
            int u;
            for(u=0; u<strlen(key); u++) {
                if(key[u] != '_') {
                    break;
                }
            }
            if(u == underscores) {
                continue;
            }
        }
        if(keys && !str_in_list(keys, key, FALSE)) {
            continue;
        }
        json_t *new_value = 0;
        json_type type = json_typeof(value);
        switch(type) {
        case JSON_OBJECT:
            new_value = _duplicate_object(value, keys, underscores, FALSE);
            break;
        case JSON_ARRAY:
            new_value = _duplicate_array(value, keys, underscores, FALSE);
            break;
        case JSON_STRING:
            /*
             *  As json_deep_copy() copies a string: its bytes and its
             *  length (json_string() read it up to its first NUL and
             *  validated again, as UTF-8, bytes that already are a json).
             */
            new_value = json_stringn_nocheck(
                json_string_value(value),
                json_string_length(value)
            );
            break;
        case JSON_INTEGER:
            {
                json_int_t binary = json_integer_value(value);
                new_value = json_integer(binary);
                if(serialize) {
                    serialize_fields_t * pf = get_serialize_field(key);
                    if(pf && pf->incref_fn && binary) {
                        pf->incref_fn((void *)(uintptr_t)binary);
                    }
                }
            }
            break;
        case JSON_REAL:
            new_value = json_real(json_real_value(value));
            break;
        case JSON_TRUE:
            new_value = json_true();
            break;
        case JSON_FALSE:
            new_value = json_false();
            break;
        case JSON_NULL:
            new_value = json_null();
            break;
        }
        json_object_setn_new_nocheck(kw_dup_, key, key_len, new_value);
    }

    return kw_dup_;
}

/***************************************************************************
 *  Make a duplicate of kw
 *  WARNING clone of json_deep_copy(), but processing serialized fields
 ***************************************************************************/
PUBLIC json_t *kw_duplicate(
    hgobj gobj,
    json_t *kw  // NOT owned
)
{
    if(json_is_object(kw)) {
        return _duplicate_object(kw, 0, 0, TRUE);
    } else if(json_is_array(kw)) {
        return _duplicate_array(kw, 0, 0, TRUE);
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "json to duplicate must be an object or array",
            NULL
        );
        return 0;
    }
}

/***************************************************************************
 *  A twin of a kw dict: its own top level, its values shared (increfed),
 *  its binary fields increfed as kw_incref() does
 ***************************************************************************/
PUBLIC json_t *kw_twin(
    hgobj gobj,
    json_t *kw  // NOT owned
)
{
    if(!json_is_object(kw)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw to twin must be an object",
            NULL
        );
        return 0;
    }

    json_t *twin = json_copy(kw);
    if(!twin) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MEMORY,
            "msg",          "%s", "json_copy() FAILED",
            NULL
        );
        return 0;
    }

    serialize_fields_t * pf = serialize_fields;
    while(pf->binary_field_name) {
        void *binary = (void *)(uintptr_t) json_integer_value(
            json_object_get(twin, pf->binary_field_name)
        );
        if(binary && pf->incref_fn) {
            pf->incref_fn(binary);
        }
        pf++;
    }
    return twin;
}

/***************************************************************************
    Return a new kw only with the keys got by path.
    It's not a deep copy, new keys are the paths.
    Not valid with lists.
    If paths are empty return kw
 ***************************************************************************/
PUBLIC json_t *kw_clone_by_path(
    hgobj gobj,
    json_t *kw,         // owned
    const char **paths
)
{
    if(!paths || !*paths) {
        return kw;
    }
    json_t *kw_clone = json_object();
    while(*paths) {
        json_t *jn_value = kw_get_dict_value(gobj, kw, *paths, 0, 0);
        if(jn_value) {
            json_object_set(kw_clone, *paths, jn_value);
        }
        paths++;
    }
    KW_DECREF(kw);
    return kw_clone;
}

/***************************************************************************
    Return a new kw only with the keys got by dict's keys or list's keys (strings).
    Keys:
        "$key"
        ["$key1", "$key2", ...]
        {"$key1":*, "$key2":*, ...}

    It's not a deep copy. A key is a KEY, not a path: one holding the
    delimiter is that key, not a nested one (since 7.26.9).
    If paths are empty return kw
 ***************************************************************************/
PUBLIC json_t *kw_clone_by_keys(
    hgobj gobj,
    json_t *kw,     // owned
    json_t *keys,   // owned
    BOOL verbose
)
{
    json_t *kw_clone = json_object();
    if(json_is_string(keys) && !empty_string(json_string_value(keys))) {
        const char *key = json_string_value(keys);
        json_t *jn_value = json_object_get(kw, key);
        if(jn_value) {
            json_object_set(kw_clone, key, jn_value);
        } else {
            if(verbose) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "key not found",
                    "key",          "%s", key,
                    NULL
                );
            }
        }
    } else if(json_is_object(keys) && json_object_size(keys)>0) {
        const char *key;
        json_t *jn_v;
        json_object_foreach(keys, key, jn_v) {
            json_t *jn_value = json_object_get(kw, key);
            if(jn_value) {
                json_object_set(kw_clone, key, jn_value);
            } else {
                if(verbose) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "key not found",
                        "key",          "%s", key,
                        NULL
                    );
                }
            }
        }
    } else if(json_is_array(keys) && json_array_size(keys)>0) {
        size_t idx;
        json_t *jn_v;
        json_array_foreach(keys, idx, jn_v) {
            const char *key = json_string_value(jn_v);
            json_t *jn_value = json_object_get(kw, key);
            if(jn_value) {
                json_object_set(kw_clone, key, jn_value);
            } else {
                if(verbose) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "key not found",
                        "key",          "%s", key,
                        NULL
                    );
                }
            }
        }
    } else {
        json_decref(kw_clone);
        JSON_DECREF(keys)
        return kw;
    }

    JSON_DECREF(keys)
    JSON_DECREF(kw)
    return kw_clone;
}

/***************************************************************************
    Return a new kw except the keys got by dict's keys or list's keys (strings).
    Keys:
        "$key"
        ["$key1", "$key2", ...]
        {"$key1":*, "$key2":*, ...}

    It's not a deep copy. A key is a KEY, not a path (since 7.26.9).
    If paths are empty return empty
 ***************************************************************************/
PUBLIC json_t *kw_clone_by_not_keys(
    hgobj gobj,
    json_t *kw,     // owned
    json_t *keys,   // owned
    BOOL verbose
)
{
    json_t *kw_clone = json_object();
    json_object_update(kw_clone, kw);

    if(json_is_string(keys) && !empty_string(json_string_value(keys))) {
        const char *key = json_string_value(keys);
        json_t *jn_value = json_object_get(kw, key);
        if(jn_value) {
            json_object_del(kw_clone, key);
        } else {
            if(verbose) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "key not found",
                    "key",          "%s", key,
                    NULL
                );
            }
        }
    } else if(json_is_object(keys) && json_object_size(keys)>0) {
        const char *key;
        json_t *jn_v;
        json_object_foreach(keys, key, jn_v) {
            json_t *jn_value = json_object_get(kw, key);
            if(jn_value) {
                json_object_del(kw_clone, key);
            } else {
                if(verbose) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "key not found",
                        "key",          "%s", key,
                        NULL
                    );
                }
            }
        }
    } else if(json_is_array(keys) && json_array_size(keys)>0) {
        size_t idx;
        json_t *jn_v;
        json_array_foreach(keys, idx, jn_v) {
            const char *key = json_string_value(jn_v);
            json_t *jn_value = json_object_get(kw, key);
            if(jn_value) {
                json_object_del(kw_clone, key);
            } else {
                if(verbose) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_PARAMETER,
                        "msg",          "%s", "key not found",
                        "key",          "%s", key,
                        NULL
                    );
                }
            }
        }
    } else {
        json_decref(kw_clone);
        JSON_DECREF(keys)
        JSON_DECREF(kw)
        return json_object();
    }

    JSON_DECREF(keys)
    JSON_DECREF(kw)
    return kw_clone;
}

/***************************************************************************
    Remove from kw1 all keys in kw2
    kw2 can be a string, dict, or list.
 ***************************************************************************/
PUBLIC int kw_pop(
    json_t *kw1, // not owned
    json_t *kw2  // not owned
)
{
    if(json_is_object(kw2)) {
        const char *key;
        json_t *jn_value;
        json_object_foreach(kw2, key, jn_value) {
            json_object_del(kw1, key);
        }
    } else if(json_is_array(kw2)) {
        size_t idx;
        json_t *jn_value;
        json_array_foreach(kw2, idx, jn_value) {
            kw_pop(kw1, jn_value);
        }
    } else if(json_is_string(kw2)) {
        json_object_del(kw1, json_string_value(kw2));
    }
    return 0;
}

/***************************************************************************
    Said ONCE per process: the matchers run per publication and per record,
    so a peer's long filter would flood the log with the same line.
 ***************************************************************************/
PRIVATE void warn_filter_path_too_long(const char *key)
{
    static BOOL warned = FALSE;
    if(warned) {
        return;
    }
    warned = TRUE;
    gobj_log_warning(0, 0,
        "function",     "%s", __FUNCTION__,
        "msgset",       "%s", MSGSET_PARAMETER,
        "msg",          "%s", "filter path too long, not matched (said once per process)",
        "key",          "%.64s", key,
        NULL
    );
}

/***************************************************************************
    Match a json dict with a json filter (only compare str/number)
 ***************************************************************************/
PRIVATE BOOL _kw_match_simple(
    json_t *kw,         // not owned
    json_t *jn_filter,  // owned
    const char *prefix_path
)
{
    char path[NAME_MAX];
    BOOL matched = FALSE;

    if(json_is_array(jn_filter)) {
        // Empty array evaluate as FALSE, until a match condition occurs.
        matched = FALSE;
        size_t idx;
        json_t *jn_filter_value;
        json_array_foreach(jn_filter, idx, jn_filter_value) {
            /*
             *  Complex variable, recursive
             */
            int ln;
            if(empty_string(prefix_path)) {
                ln = snprintf(path, sizeof(path), "%s", prefix_path);
            } else {
                ln = snprintf(path, sizeof(path), "%s`%d", prefix_path, (int)idx);
            }
            if(ln < 0 || (size_t)ln >= sizeof(path)) {
                warn_filter_path_too_long(prefix_path);
                continue;
            }

            matched = _kw_match_simple(
                kw,                 // not owned
                json_incref(jn_filter_value),    // owned
                path
            );
            if(matched) {
                break;
            }
        }

    } else if(json_is_object(jn_filter)) {
        // Object evaluate as TRUE, until a NOT match condition occurs.
        matched = TRUE;
        const char *key;
        size_t key_len;
        json_t *jn_filter_value;
        json_object_keylen_foreach(jn_filter, key, key_len, jn_filter_value) {
            /*
             *  At the top level the path IS the key: it is not copied (the
             *  matcher runs per key of the filter and per record), and it
             *  is refused past the same length as a path that is.
             */
            const char *key_path = key;
            size_t ln = key_len;
            if(!empty_string(prefix_path)) {
                int ln_ = snprintf(path, sizeof(path), "%s`%s", prefix_path, key);
                ln = (ln_ < 0)? sizeof(path) : (size_t)ln_;
                key_path = path;
            }
            if(ln >= sizeof(path)) {
                /*  A filter (often a peer's) whose path does not fit: a
                 *  truncated path would compare another field.  */
                warn_filter_path_too_long(key);
                matched = FALSE;
                break;
            }

            if(json_is_array(jn_filter_value) || json_is_object(jn_filter_value)) {
                /*
                 *  Complex variable, recursive
                 */
                matched = _kw_match_simple(
                    kw, // not owned
                    json_incref(jn_filter_value),  // owned
                    key_path
                );
                if(!matched) {
                    break;
                }
                continue;
            }

            /*
             *  Get the record value, firstly by path else by name
             */
            // Firstly try the key as pointers
            json_t *jn_record_value = kw_get_dict_value(0, kw, key_path, 0, 0);
            if(!jn_record_value) {
                // Secondly try the key with points (.) as full key
                jn_record_value = json_object_get(kw, key_path);
            }
            if(!jn_record_value) {
                matched = FALSE;
                break;
            }

            /*
             *  Do simple operation
             */
            int cmp = cmp_two_simple_json(jn_record_value, jn_filter_value);
            if(cmp!=0) {
                matched = FALSE;
                break;
            }
        }
    }

    JSON_DECREF(jn_filter);
    return matched;
}

/***************************************************************************
    Match a json dict with a json filter (only compare str/number)
 ***************************************************************************/
PUBLIC BOOL kw_match_simple(
    json_t *kw,         // not owned
    json_t *jn_filter   // owned
)
{
    if(json_size(jn_filter)==0) {
        // No filter, or an empty object or empty array evaluates as TRUE.
        json_decref(jn_filter);
        return TRUE;
    }

    return _kw_match_simple(kw, jn_filter, "");
}

/***************************************************************************
    HACK Convention: private data begins with "_".
    Delete private keys
 ***************************************************************************/
PUBLIC int kw_delete_private_keys(
    json_t *kw  // NOT owned
)
{
    const int underscores = 1;

    const char *key;
    json_t *value;
    void *n;
    json_object_foreach_safe(kw, n, key, value) {
        if(underscores) {
            int u;
            for(u=0; u<(int)strlen(key); u++) {
                if(key[u] != '_') {
                    break;
                }
            }
            if(u == underscores) {
                json_object_del(kw, key);
            }
        }
    }

    return 0;
}

/***************************************************************************
    HACK Convention: metadata begins with "__".
    Delete metadata keys
 ***************************************************************************/
PUBLIC int kw_delete_metadata_keys(
    json_t *kw  // NOT owned
)
{
    int underscores = 2;

    const char *key;
    json_t *value;
    void *n;
    json_object_foreach_safe(kw, n, key, value) {
        if(underscores) {
            int u;
            for(u=0; u<(int)strlen(key); u++) {
                if(key[u] != '_') {
                    break;
                }
            }
            if(u == underscores) {
                json_object_del(kw, key);
            }
        }
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int _walk_object(
    hgobj gobj,
    json_t *kw,
    int (*callback)(hgobj gobj, json_t *kw, const char *key, json_t *value)
)
{
    const char *key;
    json_t *value;
    json_object_foreach(kw, key, value) {
        json_type type = json_typeof(value);
        switch(type) {
        case JSON_OBJECT:
            if(_walk_object(gobj, value, callback)<0) {
                return -1;
            }
            break;
        case JSON_ARRAY:
        default:
            if(callback(gobj, kw, key, value)<0) {
                return -1;
            }
            break;
        }
    }

    return 0;
}

/***************************************************************************
 *  Walk over an object
 ***************************************************************************/
PUBLIC int kw_walk(
    hgobj gobj,
    json_t *kw, // not owned
    int (*callback)(hgobj gobj, json_t *kw, const char *key, json_t *value)
)
{
    if(json_is_object(kw)) {
        return _walk_object(gobj, kw, callback);
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "json to duplicate must be an object or array",
            NULL
        );
        return -1;
    }
}




                    /*---------------------------------*
                     *          KWID
                     *---------------------------------*/




/***************************************************************************
 *  The containers kw_collapse() walks down: a dict or a list deeper, or
 *  one that holds itself through its children (a cycle of references,
 *  which jansson allows: a treedb with a node hanging, by two hooks, from
 *  its own child), answers collapsed. Up to 7.31.29 the walk had no end
 *  there, and the stack of the process did.
 ***************************************************************************/
#define KW_COLLAPSE_MAX_DEPTH   64

/***************************************************************************
 *  TRUE when `kw` must answer collapsed whatever its size: a container
 *  that is already on the walk (`ancestors[0..depth-1]`), or one level
 *  too deep.
 ***************************************************************************/
PRIVATE BOOL collapse_cut(json_t *kw, json_t **ancestors, int depth)
{
    if(depth >= KW_COLLAPSE_MAX_DEPTH) {
        return TRUE;
    }
    for(int i = 0; i < depth; i++) {
        if(ancestors[i] == kw) {
            return TRUE;
        }
    }
    return FALSE;
}

PRIVATE json_t *collapsed_mark(const char *path, size_t size)
{
    return json_pack("{s:{s:s, s:I}}",
        "__collapsed__",
            "path", path,
            "size", (json_int_t)size
    );
}

PRIVATE json_t *collapsed_list_mark(const char *path, size_t size)
{
    return json_pack("[{s:{s:s, s:I}}]",
        "__collapsed__",
            "path", path,
            "size", (json_int_t)size
    );
}

PRIVATE json_t *collapse_list(
    hgobj gobj,
    json_t *kw,
    char *path,
    int collapse_lists_limit,
    int collapse_dicts_limit,
    json_t **ancestors,
    int depth
);

/***************************************************************************
    Return a new json with all arrays or dicts greater than `limit`
        with [{"__collapsed__": {"path": path, "size": size}}]
        or   {{"__collapsed__": {"path": path, "size": size}}}
    `ancestors[0..depth-1]`: the containers above `kw` on the walk.
 ***************************************************************************/
PRIVATE json_t *collapse(
    hgobj gobj,
    json_t *kw,         // not owned
    char *path,
    int collapse_lists_limit,
    int collapse_dicts_limit,
    json_t **ancestors,
    int depth
)
{
    ancestors[depth] = kw;
    depth++;

    json_t *new_kw = json_object();
    const char *key; json_t *jn_value;
    json_object_foreach(kw, key, jn_value) {
        char *new_path = GBMEM_MALLOC(strlen(path)+strlen(key)+2);
        strcpy(new_path, path);
        if(strlen(new_path)>0) {
            strcat(new_path, delimiter);
        }
        strcat(new_path, key);

        if(json_is_object(jn_value)) {
            if((collapse_dicts_limit>0 && json_object_size(jn_value)>collapse_dicts_limit) ||
                    collapse_cut(jn_value, ancestors, depth)) {
                json_object_set_new(
                    new_kw,
                    key,
                    collapsed_mark(new_path, json_object_size(jn_value))
                );
            } else {
                json_object_set_new(
                    new_kw,
                    key,
                    collapse(gobj, jn_value, new_path, collapse_lists_limit, collapse_dicts_limit,
                        ancestors, depth)
                );
            }

        } else if(json_is_array(jn_value)) {
            if((collapse_lists_limit > 0 && json_array_size(jn_value)>collapse_lists_limit) ||
                    collapse_cut(jn_value, ancestors, depth)) {
                json_object_set_new(
                    new_kw,
                    key,
                    collapsed_list_mark(new_path, json_array_size(jn_value))
                );
            } else {
                json_object_set_new(
                    new_kw,
                    key,
                    collapse_list(gobj, jn_value, new_path, collapse_lists_limit,
                        collapse_dicts_limit, ancestors, depth)
                );
            }

        } else {
            json_object_set(
                new_kw,
                key,
                jn_value
            );
        }
        GBMEM_FREE(new_path);
    }

    return new_kw;
}

/***************************************************************************
 *  A list, walked as collapse() walks a dict: a dict in it is collapsed
 *  (or cut, see collapse_cut()), a list in it is walked the same way with
 *  `collapse_lists_limit`, and a scalar is copied. An element's path is
 *  its numeric index appended to `path`, which kw_find_path() resolves
 *  back (arrays are indexed by atoi), so a drill round-trips. Up to
 *  7.31.29 a list in a list was handed as the original, whole and shared.
 ***************************************************************************/
PRIVATE json_t *collapse_list(
    hgobj gobj,
    json_t *kw,         // not owned
    char *path,
    int collapse_lists_limit,
    int collapse_dicts_limit,
    json_t **ancestors,
    int depth
)
{
    ancestors[depth] = kw;
    depth++;

    json_t *new_list = json_array();
    int idx; json_t *v;
    json_array_foreach(kw, idx, v) {
        char s_idx[40];
        snprintf(s_idx, sizeof(s_idx), "%d", idx);
        char *new_path = GBMEM_MALLOC(strlen(path)+strlen(s_idx)+2);
        strcpy(new_path, path);
        if(strlen(new_path)>0) {
            strcat(new_path, delimiter);
        }
        strcat(new_path, s_idx);

        if(json_is_object(v)) {
            if(collapse_cut(v, ancestors, depth)) {
                json_array_append_new(new_list, collapsed_mark(new_path, json_object_size(v)));
            } else {
                json_array_append_new(
                    new_list,
                    collapse(gobj, v, new_path, collapse_lists_limit, collapse_dicts_limit,
                        ancestors, depth)
                );
            }
        } else if(json_is_array(v)) {
            if((collapse_lists_limit > 0 && json_array_size(v) > collapse_lists_limit) ||
                    collapse_cut(v, ancestors, depth)) {
                json_array_append_new(new_list, collapsed_list_mark(new_path, json_array_size(v)));
            } else {
                json_array_append_new(
                    new_list,
                    collapse_list(gobj, v, new_path, collapse_lists_limit, collapse_dicts_limit,
                        ancestors, depth)
                );
            }
        } else {
            json_array_append(new_list, v);
        }
        GBMEM_FREE(new_path);
    }

    return new_list;
}

PUBLIC json_t *kw_collapse(
    hgobj gobj,
    json_t *kw,         // not owned
    int collapse_lists_limit,
    int collapse_dicts_limit
)
{
    if(!json_is_object(kw) && !json_is_array(kw)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw_collapse() kw must be a dictionary or array",
            NULL
        );
        return 0;
    }
    json_t *ancestors[KW_COLLAPSE_MAX_DEPTH];
    char *path = GBMEM_MALLOC(1);
    *path = 0;
    json_t *new_kw;
    if(json_is_array(kw)) {
        new_kw = collapse_list(gobj, kw, path, collapse_lists_limit, collapse_dicts_limit,
            ancestors, 0);
    } else {
        new_kw = collapse(gobj, kw, path, collapse_lists_limit, collapse_dicts_limit, ancestors, 0);
    }
    GBMEM_FREE(path)

    return new_kw;
}

/***************************************************************************
    Utility for databases.
    Get a json item walking by the tree (routed by path)
    Convention:
        - all arrays are list of records (dicts) with "id" field as primary key
        - delimiter are '`' and '.'
 ***************************************************************************/
PRIVATE json_t *_kwid_get(
    hgobj gobj,
    json_t *kw,  // NOT owned
    char *path,
    kw_flag_t flag
)
{
    BOOL backward = flag & KW_BACKWARD;
    BOOL verbose = flag & KW_VERBOSE;


    if(flag & KW_LOWER) {
        strntolower(path, strlen(path));
    }

    int list_size = 0;
    const char **segments = split2(path, "`.", &list_size);

    json_t *v = kw;
    BOOL fin = FALSE;
    for(int i=0; i<list_size && !fin; i++) {
        const char *segment = *(segments +i);

        if(!v) {
            if(verbose) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "short path",
                    "path",         "%s", path,
                    "segment",      "%s", segment,
                    NULL
                );
            }
            break;
        }

        switch(json_typeof(v)) {
        case JSON_OBJECT:
            v = json_object_get(v, segment);
            if(!v) {
                fin = TRUE;
            }
            break;
        case JSON_ARRAY:
            {
                int idx; json_t *v_;
                BOOL found = FALSE;
                if(!backward) {
                    json_array_foreach(v, idx, v_) {
                        const char *id = json_string_value(json_object_get(v_, "id"));
                        if(id && strcmp(id, segment)==0) {
                            v = v_;
                            found = TRUE;
                            break;
                        }
                    }
                    if(!found) {
                        v = 0;
                        fin = TRUE;
                    }
                } else {
                    json_array_backward(v, idx, v_) {
                        const char *id = json_string_value(json_object_get(v_, "id"));
                        if(id && strcmp(id, segment)==0) {
                            v = v_;
                            found = TRUE;
                            break;
                        }
                    }
                    if(!found) {
                        v = 0;
                        fin = TRUE;
                    }
                }

            }
            break;
        default:
            fin = TRUE;
            break;
        }
    }

    split_free2(segments);

    return v;
}

/***************************************************************************
    Utility for databases.
    Get a json item walking by the tree (routed by path)
    Convention:
        - all arrays are list of records (dicts) with "id" field as primary key
        - delimiter are '`' and '.'
 ***************************************************************************/
PUBLIC json_t *kwid_get( // Return is NOT YOURS
    hgobj gobj,
    json_t *kw,  // NOT owned
    kw_flag_t flag,
    const char *path,
    ...
)
{
    va_list ap;
    char temp[4*1024]; temp[0] = 0;

    va_start(ap, path);
    vsnprintf(
        temp,
        sizeof(temp),
        path,
        ap
    );

    json_t *jn = _kwid_get(gobj, kw, temp, flag);

    va_end(ap);

    return jn;
}

/***************************************************************************
    kwid_get() by KEYS: each segment is a key of a dict or the "id" of a
    record of a list, never split (kwid_get() splits at '`' AND '.').
 ***************************************************************************/
PUBLIC json_t *kwid_get_by_keys( // Return is NOT YOURS
    hgobj gobj,
    json_t *kw,  // NOT owned
    kw_flag_t flag,
    int nkeys,
    ...         // const char *key1, ..., const char *keyN
)
{
    va_list ap;
    va_start(ap, nkeys);

    json_t *v = kw;
    for(int k = 0; k < nkeys; k++) {
        const char *key = va_arg(ap, const char *);
        json_t *next = NULL;
        if(!key) {
            next = NULL;
        } else if(json_is_object(v)) {
            next = json_object_get(v, key);
        } else if(json_is_array(v)) {
            size_t idx;
            json_t *v_;
            json_array_foreach(v, idx, v_) {
                const char *id = json_string_value(json_object_get(v_, "id"));
                if(id && strcmp(id, key)==0) {
                    next = v_;
                    break;
                }
            }
        }
        if(!next) {
            if(flag & KW_VERBOSE) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "key not found",
                    "key",          "%.64s", key? key : "(null)",
                    NULL
                );
            }
            v = NULL;
            break;
        }
        v = next;
    }

    va_end(ap);
    return v;
}

/***************************************************************************
    Utility for databases.
    Return a new list from a "dict of records" or "list of records"
    WARNING the "id" of a dict's record is hardcorded to his key.
    Convention:
        - all arrays are list of records (dicts) with "id" field as primary key
        - delimiter is '`' and '.'

    If path is empty then use kw
 ***************************************************************************/
PUBLIC json_t *kwid_new_list(
    hgobj gobj,
    json_t *kw,  // NOT owned
    kw_flag_t flag,
    const char *path,
    ...
)
{
    va_list ap;
    char temp[4*1024]; temp[0] = 0;

    va_start(ap, path);
    vsnprintf(
        temp,
        sizeof(temp),
        path,
        ap
    );

    json_t *jn = _kwid_get(gobj, kw, temp, flag);

    va_end(ap);

    if(!jn) {
        // Error already logged if verbose
        return 0;
    }
    json_t *new_list = 0;

    switch(json_typeof(jn)) {
    case JSON_ARRAY:
        {
            new_list = jn;
            json_incref(new_list);
        }
        break;
    case JSON_OBJECT:
        {
            new_list = json_array();
            const char *key; json_t *v;
            json_object_foreach(jn, key, v) {
                json_object_set_new(v, "id", json_string(key)); // WARNING id hardcorded
                json_array_append(new_list, v);
            }
        }
        break;
    default:
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "wrong type for list",
            "path",         "%s", temp,
            "jn",           "%j", jn,
            NULL
        );
        break;
    }

    return new_list;
}

/***************************************************************************
    Utility for databases.
    Return a new dict from a "dict of records" or "list of records"
    WARNING the "id" of a dict's record is hardcorded to his key.
    Convention:
        - all arrays are list of records (dicts) with "id" field as primary key
        - delimiter is '`' and '.'
    If path is empty then use kw
 ***************************************************************************/
PUBLIC json_t *kwid_new_dict(
    hgobj gobj,
    json_t *kw,  // NOT owned
    kw_flag_t flag,
    const char *path,
    ...
)
{
    va_list ap;
    char temp[4*1024]; temp[0] = 0;

    va_start(ap, path);
    vsnprintf(
        temp,
        sizeof(temp),
        path,
        ap
    );

    json_t *jn = _kwid_get(gobj, kw, temp, flag);

    va_end(ap);

    if(!jn) {
        // Error already logged if verbose
        return 0;
    }

    json_t *new_dict = 0;

    switch(json_typeof(jn)) {
    case JSON_ARRAY:
        {
            new_dict = json_object();
            int idx; json_t *v;
            json_array_foreach(jn, idx, v) {
                const char *id = kw_get_str(gobj, v, "id", "", KW_REQUIRED);
                if(!empty_string(id)) {
                    json_object_set(new_dict, id, v);
                }
            }
        }
        break;
    case JSON_OBJECT:
        {
            new_dict = jn;
            json_incref(new_dict);
        }
        break;
    default:
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "wrong type for dict",
            "path",         "%s", temp,
            "jn",           "%j", jn,
            NULL
        );
        break;
    }

    return new_dict;
}

/***************************************************************************
    HACK Convention: private data begins with "_".
    This function return a duplicate of kw removing all private data
 ***************************************************************************/
PUBLIC json_t *kw_filter_private(
    hgobj gobj,
    json_t *kw  // owned
)
{
    json_t *new_kw = 0;
    if(json_is_object(kw)) {
        new_kw =  _duplicate_object(kw, 0, 1, TRUE);
    } else if(json_is_array(kw)) {
        new_kw = _duplicate_array(kw, 0, 1, TRUE);
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "json to duplicate must be an object or array",
            NULL
        );
    }
    KW_DECREF(kw)
    return new_kw;
}

/***************************************************************************
    HACK Convention: all metadata begins with "__".
    This function return a duplicate of kw removing all metadata
 ***************************************************************************/
PUBLIC json_t *kw_filter_metadata(
    hgobj gobj,
    json_t *kw  // owned
)
{
    json_t *new_kw = 0;
    if(json_is_object(kw)) {
        new_kw =  _duplicate_object(kw, 0, 2, TRUE);
    } else if(json_is_array(kw)) {
        new_kw = _duplicate_array(kw, 0, 2, TRUE);
    } else {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "json to duplicate must be an object or array",
            NULL
        );
    }
    KW_DECREF(kw)
    return new_kw;
}

/***************************************************************************
 *  size of dict or size of list, remains return 1
 ***************************************************************************/
PUBLIC size_t kw_size(json_t *kw)
{
    size_t size = 0;

    if(json_is_object(kw)) {
        size = json_object_size(kw);

    } else if(json_is_array(kw)) {
        size = json_array_size(kw);

    } else {
        size = 1;
    }

    return size;
}

/***************************************************************************
    Utility for databases of json records.
    Get a json list or dict, get the **first** record that match `id`
    WARNING `id` is the first key of json_desc
    Convention:
        - If it's a list of dict: the records have "id" field as primary key
        - If it's a dict, the key is the `id`
 ***************************************************************************/
PUBLIC json_t *kwjr_get( // Return is NOT yours, unless use of KW_EXTRACT
    hgobj gobj,
    json_t *kw,  // NOT owned
    const char *id,
    json_t *new_record,  // owned
    const json_desc_t *json_desc,
    size_t *idx_,      // If not null set the idx in case of array
    kw_flag_t flag
)
{
    json_t *v = NULL;
    BOOL backward = flag & KW_BACKWARD;

    if(idx_) { // error case
        *idx_ = 0;
    }

    if(!(json_is_array(kw) || json_is_object(kw))) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw must be dict or list",
            NULL
        );
        JSON_DECREF(new_record)
        return NULL;
    }
    if(empty_string(id)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "id NULL",
            NULL
        );
        JSON_DECREF(new_record)
        return NULL;
    }

    switch(json_typeof(kw)) {
    case JSON_OBJECT:
        v = json_object_get(kw, id);
        if(!v) {
            if((flag & KW_CREATE)) {
                json_t *jn_record = create_json_record(gobj, json_desc);
                json_object_update_new(jn_record, json_deep_copy(new_record));
                json_object_set_new(kw, id, jn_record);
                JSON_DECREF(new_record)
                return jn_record;
            }
            if(flag & KW_REQUIRED) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "record NOT FOUND",
                    "id",           "%s", id,
                    NULL
                );
                gobj_trace_json_masked(gobj, kw, "record NOT FOUND");
            }
            JSON_DECREF(new_record)
            return NULL;
        }
        if(flag & KW_EXTRACT) {
            json_incref(v);
            json_object_del(kw, id);
        }

        JSON_DECREF(new_record)
        return v;

    case JSON_ARRAY:
        {
            const char *pkey = json_desc->name;
            if(!backward) {
                size_t idx;
                json_array_foreach(kw, idx, v) {
                    const char *id_ = json_string_value(json_object_get(v, pkey));
                    if(id_ && strcmp(id_, id)==0) {
                        if(idx_) {
                            *idx_ = idx;
                        }
                        JSON_DECREF(new_record)
                        if(flag & KW_EXTRACT) {
                            json_incref(v);
                            json_array_remove(kw, idx);
                        }
                        return v;
                    }
                }
            } else {
                int idx;
                json_array_backward(kw, idx, v) {
                    const char *id_ = json_string_value(json_object_get(v, pkey));
                    if(id_ && strcmp(id_, id)==0) {
                        if(idx_) {
                            *idx_ = idx;
                        }
                        JSON_DECREF(new_record)
                        if(flag & KW_EXTRACT) {
                            json_incref(v);
                            json_array_remove(kw, idx);
                        }
                        return v;
                    }
                }
            }

            if((flag & KW_CREATE)) {
                json_t *jn_record = create_json_record(gobj, json_desc);
                json_object_update_new(jn_record, json_deep_copy(new_record));
                json_array_append_new(kw, jn_record);
                JSON_DECREF(new_record)
                return jn_record;
            }

            if(flag & KW_REQUIRED) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "record NOT FOUND",
                    "id",           "%s", id,
                    NULL
                );
                gobj_trace_json_masked(gobj, kw, "record NOT FOUND");
            }
            JSON_DECREF(new_record)
            return NULL;
        }
        break;
    default:
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "kw must be dict or list",
            "id",           "%s", id,
            NULL
        );
        break;
    }

    JSON_DECREF(new_record)
    return NULL;
}

/***************************************************************************
    Utility for databases.
    Being `ids` a:

        "$id"

        {
            "$id": {
                "id": "$id",
                ...
            }
            ...
        }

        ["$id", ...]

        [
            "$id",
            {
                "id":$id,
                ...
            },
            ...
        ]

    return a list of all ids (all duplicated items)
 ***************************************************************************/
PUBLIC json_t *kwid_get_ids(
    json_t *ids // not owned
)
{
    if(!ids) {
        return 0;
    }

    json_t *new_ids = json_array();

    switch(json_typeof(ids)) {
        case JSON_STRING:
            /*
                "$id"
             */
            json_array_append_new(new_ids, json_string(json_string_value(ids)));
            break;

        case JSON_INTEGER:
            /*
                $id
             */
            json_array_append_new(
                new_ids,
                json_sprintf("%"JSON_INTEGER_FORMAT, json_integer_value(ids))
            );
            break;

        case JSON_OBJECT:
            /*
                {
                    "$id": {
                        "id": "$id",
                        ...
                    }
                    ...
                }
            */
        {
            const char *id; json_t *jn_value;
            json_object_foreach(ids, id, jn_value) {
                json_array_append_new(new_ids, json_string(id));
            }
        }
            break;

        case JSON_ARRAY:
        {
            int idx; json_t *jn_value;
            json_array_foreach(ids, idx, jn_value) {
                switch(json_typeof(jn_value)) {
                    case JSON_STRING:
                        /*
                            ["$id", ...]
                        */
                    {
                        const char *id = json_string_value(jn_value);
                        if(!empty_string(id)) {
                            json_array_append_new(new_ids, json_string(id));
                        }
                    }
                        break;

                    case JSON_INTEGER:
                        /*
                            $id
                        */
                        json_array_append_new(
                            new_ids,
                            json_sprintf("%"JSON_INTEGER_FORMAT, json_integer_value(jn_value))
                        );
                        break;

                    case JSON_OBJECT:
                        /*
                            [
                                {
                                    "id":$id,
                                    ...
                                },
                                ...
                            ]
                        */
                    {
                        const char *id = json_string_value(json_object_get(jn_value, "id"));
                        if(!empty_string(id)) {
                            json_array_append_new(new_ids, json_string(id));
                        }
                    }
                        break;
                    default:
                        break;
                }
            }
        }
            break;

        default:
            break;
    }

    return new_ids;
}

/***************************************************************************
    Has word? Can be in string, list or dict.
    options: "recursive", "verbose"

    Use to configurate:

        "opt2"              No has word "opt1"
        "opt1|opt2"         Yes, has word "opt1"
        ["opt1", "opt2"]    Yes, has word "opt1"
        {
            "opt1": TRUE,   Yes, has word "opt1"
            "opt2": FALSE   No has word "opt1"
        }

 ***************************************************************************/
PUBLIC BOOL kw_has_word(
    hgobj gobj,
    json_t *kw,  // NOT owned
    const char *word,
    kw_flag_t flag
)
{
    if(!kw) {
        if(flag & KW_VERBOSE) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "kw_has_word() kw NULL",
                NULL
            );
        }
        return FALSE;
    }

    switch(json_typeof(kw)) {
    case JSON_OBJECT:
        if(kw_has_key(kw, word)) {
            return json_is_true(json_object_get(kw, word))?TRUE:FALSE;
        } else {
            return FALSE;
        }
    case JSON_ARRAY:
        {
            int idx; json_t *jn_value;
            json_array_foreach(kw, idx, jn_value) {
                if(json_is_string(jn_value)) {
                    if(strstr(json_string_value(jn_value), word)) {
                        return TRUE;
                    }
                } else if(flag & KW_REQUIRED) {
                    if(kw_has_word(gobj, jn_value, word, flag)) {
                        return TRUE;
                    }
                }
            }
            return FALSE;
        }
    case JSON_STRING:
        if(strstr(json_string_value(kw), word)) {
            return TRUE;
        } else {
            return FALSE;
        }
    default:
        if(flag & KW_VERBOSE) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Searching word needs object,array,string",
                "word",         "%s", word,
                NULL
            );
            gobj_trace_json_masked(gobj, kw, "Searching word needs object,array,string");
        }
        return FALSE;
    }
}

/***************************************************************************
    Utility for databases.
    Return TRUE if `id` is in the list/dict/str `ids`
 ***************************************************************************/
PUBLIC BOOL kwid_match_id(hgobj gobj, json_t *ids, const char *id)
{
    if(!ids || !id) {
        // Si no hay filtro pasan todos.
        return TRUE;
    }
    if(json_is_object(ids) && json_object_size(ids)==0) {
        // A empty object at first level evaluate as TRUE.
        return TRUE;
    }
    if(json_is_array(ids) && json_array_size(ids)==0) {
        // A empty object at first level evaluate as TRUE.
        return TRUE;
    }

    switch(json_typeof(ids)) {
    case JSON_ARRAY:
        {
            int idx; json_t *jn_value;
            json_array_foreach(ids, idx, jn_value) {
                if(json_is_string(jn_value)) {
                    const char *value = json_string_value(jn_value);
                    if(value && strcmp(id, value)==0)  {
                        return TRUE;
                    }
                } else if(json_is_object(jn_value)) {
                    const char *value = kw_get_str(gobj, jn_value, "id", 0, 0);
                    if(value && strcmp(id, value)==0)  {
                        return TRUE;
                    }
                }
            }
        }
        break;
    case JSON_OBJECT:
        {
            const char *key; json_t *jn_value;
            json_object_foreach(ids, key, jn_value) {
                if(strcmp(id, key)==0)  {
                    return TRUE;
                }
            }
        }
        break;

    case JSON_STRING:
        if(strcmp(id, json_string_value(ids))==0) {
            return TRUE;
        }
        break;

    default:
        break;
    }
    return FALSE;
}

/***************************************************************************
    Utility for databases.
    Return TRUE if `id` WITH LIMITED SIZE is in the list/dict/str `ids`
 ***************************************************************************/
PUBLIC BOOL kwid_match_nid(hgobj gobj, json_t *ids, const char *id, int max_id_size)
{
    if(!ids || !id) {
        // Si no hay filtro pasan todos.
        return TRUE;
    }
    if(json_is_object(ids) && json_object_size(ids)==0) {
        // A empty object at first level evaluate as TRUE.
        return TRUE;
    }
    if(json_is_array(ids) && json_array_size(ids)==0) {
        // A empty object at first level evaluate as TRUE.
        return TRUE;
    }

    switch(json_typeof(ids)) {
    case JSON_ARRAY:
        {
            int idx; json_t *jn_value;
            json_array_foreach(ids, idx, jn_value) {
                if(json_is_string(jn_value)) {
                    const char *value = json_string_value(jn_value);
                    if(value && strncmp(id, value, max_id_size)==0)  {
                        return TRUE;
                    }
                } else if(json_is_object(jn_value)) {
                    const char *value = kw_get_str(gobj, jn_value, "id", 0, 0);
                    if(value && strncmp(id, value, max_id_size)==0)  {
                        return TRUE;
                    }
                }
            }
        }
        break;
    case JSON_OBJECT:
        {
            const char *key; json_t *jn_value;
            json_object_foreach(ids, key, jn_value) {
                if(strncmp(id, key, max_id_size)==0)  {
                    return TRUE;
                }
            }
        }
        break;

    case JSON_STRING:
        if(strncmp(id, json_string_value(ids), max_id_size)==0) {
            return TRUE;
        }
        break;

    default:
        break;
    }
    return FALSE;
}





                        /*---------------------------------*
                         *      Flat json (id -> value)
                         *---------------------------------*/




/***************************************************************************
 *  THE FLAT FORM, AND WHY IT IS SHAPED LIKE THIS
 *
 *  A json seen as a table: one row per LEAF, the id being the path of the
 *  item and the value its value. It is easier to store, to compare and to
 *  diff than the nested form, and it is what a person can actually read
 *  when two configurations disagree.
 *
 *      {"a": {"b": 1}, "c": [10, 20]}
 *          ->  {"a`b": 1, "c`[0]": 10, "c`[1]": 20}
 *
 *  THE SEPARATOR IS '`' because it is already the path delimiter of this
 *  file (kw_get_dict() and friends), it is rare in real keys, and it reads
 *  as a joint rather than as part of a name.
 *
 *  A LITERAL '`' IN A KEY IS DOUBLED. That is what makes every possible
 *  key representable and, with it, the flat form has NO forbidden keys --
 *  the previous implementation had to reserve all-digit keys for array
 *  indices, and a yuno id such as "7302" is all digits: a dict keyed by a
 *  yuno id N came back as an ARRAY OF N+1 ELEMENTS.
 *
 *  AN ARRAY INDEX IS '[N]', not a bare number. It costs one byte over a
 *  bare index and it buys the whole forbidden-key rule back: a dict key is
 *  a dict key even if it is all digits. A dict key that literally looks
 *  like an index ("[0]") is escaped by doubling its leading bracket, which
 *  is the only other escape in the grammar.
 *
 *  AN EMPTY CONTAINER IS A LEAF. {} and [] hold no leaves, so a strict
 *  leaves-only form loses them -- and 'properties': {} is everywhere in
 *  the configs and schemas of this system. Stored as themselves, the round
 *  trip holds and a diff can say "this became empty" instead of saying
 *  nothing.
 *
 *  WHAT IT REFUSES, instead of guessing:
 *      - a key used as leaf AND as container ("a" and "a`b"): the nested
 *        result would depend on the ORDER the flat keys are read in.
 *      - an array index above FLAT_MAX_INDEX: one key would otherwise
 *        materialise a million nulls.
 *      - a path deeper than FLAT_MAX_DEPTH: the old code truncated at 256
 *        segments in silence and wrote the value somewhere else.
 ***************************************************************************/
#define FLAT_MAX_DEPTH      256
#define FLAT_MAX_INDEX      100000

/***************************************************************************
 *  A growing string, local to this section.
 ***************************************************************************/
typedef struct {
    char *s;
    size_t len;
    size_t size;
} flat_str_t;

PRIVATE int flat_str_add(flat_str_t *b, const char *s, size_t n)
{
    if(b->len + n + 1 > b->size) {
        size_t size = (b->size? b->size*2: 64);
        while(size < b->len + n + 1) {
            size *= 2;
        }
        char *p = gbmem_realloc(b->s, size);
        if(!p) {
            return -1;
        }
        b->s = p;
        b->size = size;
    }
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
    return 0;
}

PRIVATE int flat_str_addc(flat_str_t *b, char c)
{
    return flat_str_add(b, &c, 1);
}

/***************************************************************************
 *  Is this segment an array index, '[N]'?
 ***************************************************************************/
PRIVATE BOOL flat_seg_is_index(const char *seg, size_t *index)
{
    if(!seg || seg[0] != '[') {
        return FALSE;
    }
    const char *p = seg + 1;
    if(!isdigit((unsigned char)*p)) {
        return FALSE;
    }
    /*
     *  No leading zeros: '[0]' is the only index that starts with one, so
     *  the form is canonical and '[00]' is malformed rather than a second
     *  spelling of the same slot.
     */
    if(*p == '0' && *(p+1) != ']') {
        return FALSE;
    }
    unsigned long long idx = 0;
    while(isdigit((unsigned char)*p)) {
        if(idx <= (unsigned long long)FLAT_MAX_INDEX) {
            idx = idx*10 + (unsigned long long)(*p - '0');
        }
        p++;   // keep walking: the shape still has to be '[digits]'
    }
    if(*p != ']' || *(p+1) != 0) {
        return FALSE;
    }
    if(index) {
        *index = (size_t)idx;
    }
    return TRUE;
}

/***************************************************************************
 *  Append one segment to a path, escaped.
 *
 *  'is_index' segments ('[N]') are written as they are; a dict key gets
 *  its backticks doubled, and a leading '[' doubled so it can never be
 *  mistaken for an index.
 ***************************************************************************/
PRIVATE int flat_append_segment(flat_str_t *b, const char *seg, BOOL is_index)
{
    if(b->len > 0) {
        if(flat_str_addc(b, '`') < 0) {
            return -1;
        }
    }
    if(is_index) {
        return flat_str_add(b, seg, strlen(seg));
    }
    if(seg[0] == '[') {
        if(flat_str_addc(b, '[') < 0) {
            return -1;
        }
    }
    for(const char *p = seg; *p; p++) {
        if(*p == '`') {
            if(flat_str_addc(b, '`') < 0) {
                return -1;
            }
        }
        if(flat_str_addc(b, *p) < 0) {
            return -1;
        }
    }
    return 0;
}

/***************************************************************************
 *  Compose a flat id from its segments.
 *
 *  A segment that is a json INTEGER is an array index and is written
 *  '[N]'; a STRING is a dict key and is escaped.
 *
 *  THE TWO ARE DIFFERENT TYPES AND NOT TWO SPELLINGS, because a string is
 *  not enough to tell them apart: the key "[0]" and the index 0 would
 *  both arrive as "[0]", which is exactly the ambiguity the '[N]' form
 *  exists to remove. Found by its own test.
 *
 *  Return is yours (gbmem_free), NULL on error.
 ***************************************************************************/
PUBLIC char *flat_key_join(json_t *jn_segments)
{
    if(!json_is_array(jn_segments) || json_array_size(jn_segments) == 0) {
        return gbmem_strdup("");
    }

    flat_str_t b = {0};
    size_t idx; json_t *jn_seg;
    json_array_foreach(jn_segments, idx, jn_seg) {
        if(json_is_integer(jn_seg)) {
            char seg[32];
            snprintf(seg, sizeof(seg), "[%lld]", (long long)json_integer_value(jn_seg));
            if(flat_append_segment(&b, seg, TRUE) < 0) {
                GBMEM_FREE(b.s)
                return NULL;
            }
            continue;
        }
        const char *key = json_string_value(jn_seg);
        if(!key) {
            continue;
        }
        if(flat_append_segment(&b, key, FALSE) < 0) {
            GBMEM_FREE(b.s)
            return NULL;
        }
    }
    if(!b.s) {
        return gbmem_strdup("");
    }
    return b.s;
}

/***************************************************************************
 *  Split a flat id into its segments, undoing the escapes.
 *
 *  An array index comes back as an INTEGER and a dict key as a STRING, so
 *  the escaped key "[0]" and the index 0 are two different things all the
 *  way -- which is the whole point of writing indices as '[N]'.
 *
 *  Return is yours (json array), NULL if the id is malformed.
 ***************************************************************************/
PUBLIC json_t *flat_key_split(const char *key)
{
    if(!key) {
        return NULL;
    }

    json_t *segments = json_array();
    flat_str_t b = {0};
    BOOL ok = TRUE;

    const char *p = key;
    while(*p) {
        if(*p == '`') {
            if(*(p+1) == '`') {
                if(flat_str_addc(&b, '`') < 0) {
                    ok = FALSE; break;
                }
                p += 2;
                continue;
            }
            /*  A real separator: close this segment. */
            json_array_append_new(segments, json_string(b.s? b.s: ""));
            b.len = 0;
            if(b.s) {
                b.s[0] = 0;
            }
            p++;
            continue;
        }
        if(flat_str_addc(&b, *p) < 0) {
            ok = FALSE; break;
        }
        p++;
    }
    if(ok) {
        json_array_append_new(segments, json_string(b.s? b.s: ""));
    }
    GBMEM_FREE(b.s)

    if(!ok) {
        JSON_DECREF(segments)
        return NULL;
    }

    /*
     *  Now decide what each segment IS, and only then undo the bracket
     *  escape -- the other way round, '[[0]' would become '[0]' and read
     *  as index zero.
     */
    size_t idx; json_t *jn_seg;
    json_array_foreach(segments, idx, jn_seg) {
        const char *seg = json_string_value(jn_seg);
        if(!seg) {
            continue;
        }
        size_t index;
        if(flat_seg_is_index(seg, &index)) {
            json_array_set_new(segments, idx, json_integer((json_int_t)index));
        } else if(seg[0] == '[' && seg[1] == '[') {
            json_array_set_new(segments, idx, json_string(seg + 1));
        }
    }

    return segments;
}

/***************************************************************************
 *  Walk a nested json emitting one entry per leaf.
 ***************************************************************************/
PRIVATE int flat_walk(json_t *flat, json_t *jn, flat_str_t *path, int depth)
{
    if(depth > FLAT_MAX_DEPTH) {
        return -1;
    }

    if(json_is_object(jn) && json_object_size(jn) > 0) {
        const char *key; json_t *child;
        json_object_foreach(jn, key, child) {
            size_t mark = path->len;
            if(flat_append_segment(path, key, FALSE) < 0) {
                return -1;
            }
            if(flat_walk(flat, child, path, depth+1) < 0) {
                return -1;
            }
            path->len = mark;
            if(path->s) {
                path->s[mark] = 0;
            }
        }
        return 0;
    }

    if(json_is_array(jn) && json_array_size(jn) > 0) {
        size_t index; json_t *child;
        json_array_foreach(jn, index, child) {
            char seg[32];
            snprintf(seg, sizeof(seg), "[%zu]", index);
            size_t mark = path->len;
            if(flat_append_segment(path, seg, TRUE) < 0) {
                return -1;
            }
            if(flat_walk(flat, child, path, depth+1) < 0) {
                return -1;
            }
            path->len = mark;
            if(path->s) {
                path->s[mark] = 0;
            }
        }
        return 0;
    }

    /*
     *  A leaf: a scalar, or an EMPTY container -- which has no leaves of
     *  its own and would otherwise vanish.
     *
     *  DEPTH, not the length of the path: {"": 1} is a legitimate json
     *  whose only id is the empty string, and reading "no path yet" from
     *  an empty path dropped it. Found by its own test.
     */
    if(depth == 0) {
        return 0;       // a scalar root has no path; nothing to say about it
    }
    json_object_set(flat, path->s? path->s: "", jn);
    return 0;
}

/***************************************************************************
 *  A nested json as a flat dict: one entry per leaf, keyed by its path.
 *
 *  Return is yours, NULL on error (too deep).
 ***************************************************************************/
PUBLIC json_t *json2flat(json_t *jn_nested)
{
    json_t *flat = json_object();
    if(!flat) {
        return NULL;
    }
    if(!jn_nested) {
        return flat;
    }

    flat_str_t path = {0};
    int ret = flat_walk(flat, jn_nested, &path, 0);
    GBMEM_FREE(path.s)

    if(ret < 0) {
        JSON_DECREF(flat)
        return NULL;
    }
    return flat;
}

/***************************************************************************
 *  Say what went wrong, once, in the caller's own string.
 ***************************************************************************/
PRIVATE void flat_error(char *error, int error_size, const char *fmt, ...)
{
    if(!error || error_size <= 0 || error[0]) {
        return;     // keep the FIRST error, which is the one that explains
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(error, (size_t)error_size, fmt, ap);
    va_end(ap);
}

/***************************************************************************
 *  Put one flat entry into the nested tree being built.
 ***************************************************************************/
PRIVATE int flat_set(
    json_t **root,
    const char *key,
    json_t *jn_value,
    char *error,
    int error_size
)
{
    json_t *segments = flat_key_split(key);
    if(!segments) {
        flat_error(error, error_size, "malformed flat id: '%s'", key);
        return -1;
    }
    size_t n = json_array_size(segments);
    if(n == 0) {
        JSON_DECREF(segments)
        flat_error(error, error_size, "empty flat id");
        return -1;
    }
    if(n > FLAT_MAX_DEPTH) {
        JSON_DECREF(segments)
        flat_error(error, error_size, "flat id deeper than %d: '%s'",
            FLAT_MAX_DEPTH, key
        );
        return -1;
    }

    /*
     *  The root's type is decided by the FIRST segment, once.
     */
    size_t index = 0;
    BOOL first_is_index = json_is_integer(json_array_get(segments, 0));
    if(!*root) {
        *root = first_is_index? json_array(): json_object();
    } else if(first_is_index != json_is_array(*root)) {
        JSON_DECREF(segments)
        flat_error(error, error_size,
            "flat id '%s' does not fit a %s root", key,
            json_is_array(*root)? "array": "object"
        );
        return -1;
    }

    json_t *current = *root;

    for(size_t i = 0; i < n; i++) {
        json_t *jn_seg = json_array_get(segments, i);
        const char *seg = json_string_value(jn_seg);
        BOOL is_last = (i == n-1);
        BOOL is_index = json_is_integer(jn_seg);
        if(is_index) {
            json_int_t v = json_integer_value(jn_seg);
            index = (size_t)(v < 0? 0: v);
        }
        BOOL next_is_index = is_last? FALSE:
            json_is_integer(json_array_get(segments, i+1));

        if(is_index && index > FLAT_MAX_INDEX) {
            JSON_DECREF(segments)
            flat_error(error, error_size,
                "array index %zu over the limit (%d) in '%s'",
                index, FLAT_MAX_INDEX, key
            );
            return -1;
        }

        if(is_index != json_is_array(current)) {
            JSON_DECREF(segments)
            flat_error(error, error_size,
                "'%s' uses a %s where the tree already has a %s", key,
                is_index? "array index": "key",
                json_is_array(current)? "array": "object"
            );
            return -1;
        }

        if(is_last) {
            if(json_is_array(current)) {
                while(json_array_size(current) <= index) {
                    json_array_append_new(current, json_null());
                }
                json_array_set(current, index, jn_value);
            } else {
                if(json_object_get(current, seg)) {
                    JSON_DECREF(segments)
                    flat_error(error, error_size,
                        "'%s' is written twice, or once as a value and once "
                        "as a container", key
                    );
                    return -1;
                }
                json_object_set(current, seg, jn_value);
            }
            break;
        }

        /*
         *  A step in the middle: the container must exist, or be made, and
         *  it must not be a value somebody already wrote.
         */
        json_t *child;
        if(json_is_array(current)) {
            while(json_array_size(current) <= index) {
                json_array_append_new(current, json_null());
            }
            child = json_array_get(current, index);
            if(json_absent(child)) {
                child = next_is_index? json_array(): json_object();
                json_array_set_new(current, index, child);
            }
        } else {
            child = json_object_get(current, seg);
            if(!child) {
                child = next_is_index? json_array(): json_object();
                json_object_set_new(current, seg, child);
            }
        }

        if(!json_is_object(child) && !json_is_array(child)) {
            JSON_DECREF(segments)
            flat_error(error, error_size,
                "'%s' walks through a value: the same id is a leaf and a "
                "container at once", key
            );
            return -1;
        }
        if(next_is_index != json_is_array(child)) {
            JSON_DECREF(segments)
            flat_error(error, error_size,
                "'%s' needs a %s where the tree already has a %s", key,
                next_is_index? "array": "object",
                json_is_array(child)? "array": "object"
            );
            return -1;
        }
        current = child;
    }

    JSON_DECREF(segments)
    return 0;
}

/***************************************************************************
 *  A flat dict back into its nested json.
 *
 *  'error' is filled with the FIRST thing that did not fit, and the whole
 *  call fails: a flat dict that cannot be rebuilt exactly is not a flat
 *  dict, and rebuilding "most of it" is how a configuration comes back
 *  subtly different from the one that was saved.
 *
 *  Return is yours, NULL on error.
 ***************************************************************************/
PUBLIC json_t *flat2json(json_t *jn_flat, char *error, int error_size)
{
    if(error && error_size > 0) {
        error[0] = 0;
    }
    if(!jn_flat || !json_is_object(jn_flat)) {
        flat_error(error, error_size, "a flat json is an object of id -> value");
        return NULL;
    }

    json_t *root = NULL;
    const char *key; json_t *jn_value;
    json_object_foreach(jn_flat, key, jn_value) {
        if(flat_set(&root, key, jn_value, error, error_size) < 0) {
            JSON_DECREF(root)
            return NULL;
        }
    }

    if(!root) {
        root = json_object();   // an empty flat is an empty object
    }
    return root;
}

/***************************************************************************
 *  What changed between two flat dicts.
 *
 *  {"added": {id: value}, "removed": {id: value},
 *   "changed": {id: {"from": value, "to": value}}}
 *
 *  Return is yours.
 ***************************************************************************/
PUBLIC json_t *flat_diff(json_t *jn_flat1, json_t *jn_flat2)
{
    json_t *diff = json_pack("{s:{}, s:{}, s:{}}",
        "added", "removed", "changed"
    );
    json_t *added   = json_object_get(diff, "added");
    json_t *removed = json_object_get(diff, "removed");
    json_t *changed = json_object_get(diff, "changed");

    if(json_is_object(jn_flat1)) {
        const char *key; json_t *v1;
        json_object_foreach(jn_flat1, key, v1) {
            json_t *v2 = json_is_object(jn_flat2)?
                json_object_get(jn_flat2, key): NULL;
            if(!v2) {
                json_object_set(removed, key, v1);
            } else if(!json_equal(v1, v2)) {
                json_object_set_new(changed, key,
                    json_pack("{s:O, s:O}", "from", v1, "to", v2)
                );
            }
        }
    }
    if(json_is_object(jn_flat2)) {
        const char *key; json_t *v2;
        json_object_foreach(jn_flat2, key, v2) {
            if(!json_is_object(jn_flat1) || !json_object_get(jn_flat1, key)) {
                json_object_set(added, key, v2);
            }
        }
    }

    return diff;
}

/***************************************************************************
 *  Apply to a flat dict what flat_diff() said.
 *
 *  It works on the FLAT form and not on the nested one on purpose: that is
 *  where an id addresses one value, so applying is setting and deleting,
 *  with nothing to walk and nothing to guess. Nested is
 *  json2flat -> flat_apply -> flat2json.
 *
 *  'jn_flat' is MUTATED and not owned. Returns 0, or -1 with 'error'.
 ***************************************************************************/
PUBLIC int flat_apply(json_t *jn_flat, json_t *jn_diff, char *error, int error_size)
{
    if(error && error_size > 0) {
        error[0] = 0;
    }
    if(!json_is_object(jn_flat)) {
        flat_error(error, error_size, "a flat json is an object of id -> value");
        return -1;
    }
    if(!json_is_object(jn_diff)) {
        flat_error(error, error_size, "a diff is the object flat_diff() answers");
        return -1;
    }

    json_t *removed = json_object_get(jn_diff, "removed");
    json_t *added   = json_object_get(jn_diff, "added");
    json_t *changed = json_object_get(jn_diff, "changed");

    const char *key; json_t *jn_value;

    if(json_is_object(removed)) {
        json_object_foreach(removed, key, jn_value) {
            json_object_del(jn_flat, key);
        }
    }
    if(json_is_object(added)) {
        json_object_foreach(added, key, jn_value) {
            json_object_set(jn_flat, key, jn_value);
        }
    }
    if(json_is_object(changed)) {
        json_object_foreach(changed, key, jn_value) {
            json_t *to = json_object_get(jn_value, "to");
            if(!to) {
                flat_error(error, error_size,
                    "changed '%s' without a 'to'", key
                );
                return -1;
            }
            json_object_set(jn_flat, key, to);
        }
    }

    return 0;
}


/***************************************************************************
 *  DEPRECATED, kept because two callers name them.
 *
 *  They answer the CURRENT flat form -- array indices as '[N]', escapes,
 *  empty containers preserved -- and not the one they used to: that one
 *  turned a dict keyed by a yuno id N into an array of N+1 elements, lost
 *  every empty container, and split any key holding a backtick. There is
 *  no stored data in the old form to be compatible with; the only caller
 *  in production prints it on a console.
 ***************************************************************************/
PUBLIC json_t *json_flatten_dict(json_t *jn_nested)
{
    return json2flat(jn_nested);
}

PUBLIC json_t *json_unflatten_dict(json_t *jn_flat)
{
    char error[256];
    json_t *jn = flat2json(jn_flat, error, sizeof(error));
    if(!jn) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Cannot unflatten json",
            "error",        "%s", error,
            NULL
        );
        return json_object();
    }
    return jn;
}
