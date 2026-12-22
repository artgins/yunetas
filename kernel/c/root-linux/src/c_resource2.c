/***********************************************************************
 *          C_RESOURCE2.C
 *          Resource2 GClass.
 *
 *          Resource Controller using json files
 *
 *          Get persistent messages of a "resource" or "topic".
 *          Each resource/topic has a unique own flat file to save his record
 *          One file per resource
 *
 *          If you want history then use queues, history, series/time.
 *
 *          Copyright (c) 2022 Niyamaka.
 *          Copyright (c) 2025-2026, ArtGins.
 *          All Rights Reserved.
 ***********************************************************************/
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <stdio.h>

#include <gobj.h>
#include <g_ev_kernel.h>
#include <g_st_kernel.h>
#include <helpers.h>
#include "yunetas_environment.h"
#include "c_resource2.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/

/***************************************************************************
 *              Structures
 ***************************************************************************/

/***************************************************************************
 *              Prototypes
 ***************************************************************************/
PRIVATE int save_record(
    hgobj gobj,
    const char *resource,
    json_t *record, // not owned
    json_t *jn_options // not owned
);
PRIVATE int delete_record(
    hgobj gobj,
    const char *resource
);
PRIVATE void drop_private_keys(json_t *jn);
PRIVATE json_t *get_resource_record(json_t *db_resources, const char *resource);

PRIVATE int load_persistent_resources(hgobj gobj);
PRIVATE int build_resource_path(hgobj gobj, char *bf, int bflen, const char *resource);

/***************************************************************************
 *          Data: config, public data, private data
 ***************************************************************************/
PRIVATE sdata_desc_t attrs_table[] = {
/*-ATTR-type------------name----------------flag----------------default---------description---------- */
SDATA (DTP_BOOLEAN,     "strict",           SDF_RD,             "0",            "Only fields of schema are saved"),
SDATA (DTP_BOOLEAN,     "ignore_private",   SDF_RD,             "1",            "Don't save fields beginning by _"),
SDATA (DTP_POINTER,     "json_desc",        SDF_RD,             0,              "C struct json_desc_t with the schema of records. Empty is no schema"),
SDATA (DTP_BOOLEAN,     "persistent",       SDF_RD,             "1",            "Resources are persistent"),
SDATA (DTP_STRING,      "service",          SDF_RD,             "",             "Service name for global store, for example 'mqtt'"),
SDATA (DTP_STRING,      "database",         SDF_RD,             0,              "Database name. Path is store/resources/{service}/yuno_role_plus_name()/{database}/"),

SDATA (DTP_POINTER,     "user_data",        0,                  0,              "user data"),
SDATA (DTP_POINTER,     "user_data2",       0,                  0,              "more user data"),
SDATA (DTP_POINTER,     "subscriber",       0,                  0,              "subscriber of output-events. Not a child gobj."),
SDATA_END()
};

/*---------------------------------------------*
 *      GClass trace levels
 *---------------------------------------------*/
enum {
    TRACE_MESSAGES = 0x0001,
};
PRIVATE const trace_level_t s_user_trace_level[16] = {
{"messages",       "Trace messages"},
{0, 0},
};


/*---------------------------------------------*
 *              Private data
 *---------------------------------------------*/
typedef struct _PRIVATE_DATA {
    json_t *db_resources;
    char path_database[PATH_MAX];
    const char *pkey;

    BOOL strict;
    BOOL ignore_private;
    json_desc_t *json_desc;
    const char *service;
    const char *database;
    BOOL persistent;
} PRIVATE_DATA;





            /******************************
             *      Framework Methods
             ******************************/




/***************************************************************************
 *      Framework Method create
 ***************************************************************************/
PRIVATE void mt_create(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    priv->db_resources = json_object();

    /*
     *  SERVICE subscription model
     */
    hgobj subscriber = (hgobj)gobj_read_pointer_attr(gobj, "subscriber");
    if(subscriber) {
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    } else if(gobj_is_pure_child(gobj)) {
        subscriber = gobj_parent(gobj);
        gobj_subscribe_event(gobj, NULL, NULL, subscriber);
    }

    /*
     *  Do copy of heavy used parameters, for quick access.
     *  HACK The writable attributes must be repeated in mt_writing method.
     */
    SET_PRIV(strict,                gobj_read_bool_attr)
    SET_PRIV(ignore_private,        gobj_read_bool_attr)
    SET_PRIV(json_desc,             gobj_read_pointer_attr)
    SET_PRIV(persistent,            gobj_read_bool_attr)
    SET_PRIV(service,               gobj_read_str_attr)
    SET_PRIV(database,              gobj_read_str_attr)

    /*
     *  No directory (a path too long, a store that cannot be made): every
     *  save and delete is refused (build_resource_path()). A cut path is
     *  the directory of another database.
     */
    char path_service[PATH_MAX];
    if(!build_path(path_service, sizeof(path_service),
            priv->service,
            gobj_yuno_role_plus_name(),
            priv->database,
            NULL)) {
        priv->path_database[0] = 0;     // Error already logged
    } else if(priv->persistent) {
        if(!yuneta_store_dir(
                priv->path_database, sizeof(priv->path_database), "resources", path_service, TRUE)) {
            priv->path_database[0] = 0;
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "Cannot make the directory of the resources: none is saved",
                "service",      "%s", priv->service,
                "database",     "%s", priv->database,
                NULL
            );
        }
    }
}

/***************************************************************************
 *      Framework Method writing
 ***************************************************************************/
PRIVATE void mt_writing(hgobj gobj, const char *path)
{
    //PRIVATE_DATA *priv = gobj_priv_data(gobj);

    //IF_EQ_SET_PRIV(persistent,             gobj_read_bool_attr)
    //END_EQ_SET_PRIV()
}

/***************************************************************************
 *      Framework Method destroy
 ***************************************************************************/
PRIVATE void mt_destroy(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    JSON_DECREF(priv->db_resources);
}

/***************************************************************************
 *      Framework Method start
 ***************************************************************************/
PRIVATE int mt_start(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(!priv->db_resources) {
        priv->db_resources = json_object();
    }
    if(priv->persistent) {
        load_persistent_resources(gobj);
    }

    return 0;
}

/***************************************************************************
 *      Framework Method stop
 ***************************************************************************/
PRIVATE int mt_stop(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    JSON_DECREF(priv->db_resources);
    return 0;
}

/***************************************************************************
 *      Framework Method create_resource
 ***************************************************************************/
PRIVATE json_t *mt_create_resource(hgobj gobj, const char *resource, json_t *kw, json_t *jn_options)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);
    BOOL volatil = jn_options?kw_get_bool(gobj, jn_options, "volatil", 0, 0):FALSE;
    BOOL update = jn_options?kw_get_bool(gobj, jn_options, "update", 0, 0):FALSE;

    if(!kw) {
        kw = json_object();
    }

    if(empty_string(resource)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Resource name empty",
            "service",      "%s", priv->service,
            "database",     "%s", priv->database,
            NULL
        );
        KW_DECREF(kw)
        JSON_DECREF(jn_options)
        return 0;
    }

    /*
     *  The name of a resource of a persistent store is a file name, and it
     *  is usually a peer's (an MQTT client id, a username): the key rule of
     *  timeranger2, one component, no '/', no leading '.' (a hidden file:
     *  ".hidden" wrote "clients/.hidden.json"), no ".." (which
     *  build_resource_path() refuses), the file name within NAME_MAX.
     *  Refused here, ONE warning: up to 7.30.16 the resource was
     *  made anyway, and each save of it logged an ERROR.
     */
    if(priv->persistent &&
            (strchr(resource, '/') || resource[0] == '.' || strstr(resource, "..") ||
             strlen(resource) + sizeof(".json") - 1 > NAME_MAX)) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Resource name refused: not one file name (a '/', a leading '.', '..', too long)",
            "service",      "%s", priv->service,
            "database",     "%s", priv->database,
            "resource",     "%.64s", resource,
            NULL
        );
        KW_DECREF(kw)
        JSON_DECREF(jn_options)
        return 0;
    }

    json_t *jn_resource = get_resource_record(priv->db_resources, resource);
    if(jn_resource) {
        char path[PATH_MAX];
        path[0] = 0;
        if(priv->persistent) {
            build_resource_path(gobj, path, sizeof(path), resource);    // only said in the log
        }

        if(!update) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_PARAMETER,
                "msg",          "%s", "Resource already exists",
                "path",         "%s", path,
                "service",      "%s", priv->service,
                "database",     "%s", priv->database,
                "resource",     "%s", resource,
                NULL
            );
            KW_DECREF(kw)
            JSON_DECREF(jn_options)
            return 0;
        } else {
            if(jn_resource == kw) {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_PARAMETER,
                    "msg",          "%s", "Creating same resource as kw, use gobj_save_resource()",
                    "path",         "%s", path,
                    "service",      "%s", priv->service,
                    "database",     "%s", priv->database,
                    "resource",     "%s", resource,
                    NULL
                );
                JSON_DECREF(jn_options)
                return 0;
            }
            JSON_INCREF(jn_resource) // Will be decref by json_object_set_new() below
        }
    }

    /*----------------------------------*
     *  Free content or with schema
     *----------------------------------*/
    json_t *record = jn_resource;
    if(priv->json_desc) {
        if(!record) {
            record = create_json_record(gobj, priv->json_desc);
        }
        if(priv->strict) {
            json_object_update_existing_new(record, kw); // kw owned
        } else {
            json_object_update_new(record, kw); // kw owned
        }
    } else {
        if(!record) {
            record = kw; // kw owned
        } else {
            json_object_update_new(record, kw); // kw owned
        }
    }

    /*------------------------------------------*
     *      Create resource
     *------------------------------------------*/
    if(json_object_set_new(priv->db_resources, resource, record) < 0) {
        /*  A key, not a path: a resource is named by the peer (a client
         *  id, a username). json_object_set_new() freed `record`.  */
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cannot add the resource",
            "service",      "%s", priv->service,
            "resource",     "%s", resource,
            NULL
        );
        JSON_DECREF(jn_options)
        return 0;
    }

    /*------------------------------------------*
     *      Save if persistent
     *------------------------------------------*/
    if(priv->persistent) {
        if(!volatil) {
            save_record(gobj, resource, record, jn_options);
        }
    }

    JSON_DECREF(jn_options)
    return record;
}

/***************************************************************************
 *      Framework Method update_resource
 ***************************************************************************/
PRIVATE int mt_save_resource(
    hgobj gobj,
    const char *resource,
    json_t *record,  // NOT owned
    json_t *jn_options // owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(resource)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Resource name empty",
            "service",      "%s", priv->service,
            "database",     "%s", priv->database,
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }

    json_t *jn_resource = get_resource_record(priv->db_resources, resource);
    if(jn_resource != record) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Saving a different resource",
            "service",      "%s", priv->service,
            "database",     "%s", priv->database,
            NULL
        );
        JSON_DECREF(jn_options)
        return -1;
    }

    if(priv->persistent) {
        int ret = save_record(gobj, resource, record, jn_options);
        JSON_DECREF(jn_options)
        return ret;
    }

    JSON_DECREF(jn_options)
    return 0;
}

/***************************************************************************
 *      Framework Method delete_resource
 ***************************************************************************/
PRIVATE int mt_delete_resource(
    hgobj gobj,
    const char *resource,
    json_t *record,  // owned
    json_t *jn_options // owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(resource)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Resource name empty",
            "service",      "%s", priv->service,
            "database",     "%s", priv->database,
            NULL
        );
        JSON_DECREF(record)
        JSON_DECREF(jn_options)
        return -1;
    }

    json_t *jn_resource = get_resource_record(priv->db_resources, resource);
    if(!jn_resource) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "No resource found",
            "service",      "%s", priv->service,
            "database",     "%s", priv->database,
            "resource",     "%s", resource,
            NULL
        );
        JSON_DECREF(record)
        JSON_DECREF(jn_options)
        return -1;
    }

    if(record && record != jn_resource) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Deleting a different resource",
            "service",      "%s", priv->service,
            "database",     "%s", priv->database,
            NULL
        );
        JSON_DECREF(record)
        JSON_DECREF(jn_options)
        return -1;
    }

    /*
     *  A resource created "volatil" was never written: it has no file
     */
    BOOL volatil = jn_options?kw_get_bool(gobj, jn_options, "volatil", 0, 0):FALSE;
    if(priv->persistent && !volatil) {
        delete_record(gobj, resource);
    }

    json_object_del(priv->db_resources, resource);

    JSON_DECREF(record)     // owned
    JSON_DECREF(jn_options)
    return 0;
}

/***************************************************************************
 *      Framework Method list_resource
 ***************************************************************************/
PRIVATE void *mt_list_resource(
    hgobj gobj,
    const char *resource_,
    json_t *jn_filter,  // owned
    json_t *jn_options  // owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    json_t *list = json_array();

    if(!empty_string(resource_)) {
        // Like get_resource
        json_t *record = get_resource_record(priv->db_resources, resource_);
        if(record) {
            json_array_append(list, record);
        }
        JSON_DECREF(jn_filter)
        JSON_DECREF(jn_options)
        return list;
    }

    const char *resource; json_t *record;
    json_object_foreach(priv->db_resources, resource, record) {
        if(jn_filter) {
            if(kw_match_simple(record, json_incref(jn_filter))) {
                if(json_is_array(jn_options)) {
                    json_t *new_record = kw_clone_by_keys(
                        gobj,
                        json_incref(record),     // owned
                        json_incref(jn_options),   // owned
                        FALSE
                    );
                    json_array_append_new(list, new_record);
                } else {
                    json_array_append(list, record);
                }
            }
        } else {
            if(json_is_array(jn_options)) {
                json_t *new_record = kw_clone_by_keys(
                    gobj,
                    json_incref(record),     // owned
                    json_incref(jn_options),   // owned
                    FALSE
                );
                json_array_append_new(list, new_record);
            } else {
                json_array_append(list, record);
            }
        }
    }

    JSON_DECREF(jn_filter)
    JSON_DECREF(jn_options)
    return list;
}

/***************************************************************************
 *      Framework Method get_resource
 ***************************************************************************/
PRIVATE json_t *mt_get_resource(
    hgobj gobj,
    const char *resource,
    json_t *jn_filter,  // owned, NOT USED
    json_t *jn_options  // owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(empty_string(resource)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Resource name empty",
            "service",      "%s", priv->service,
            "database",     "%s", priv->database,
            NULL
        );
        JSON_DECREF(jn_filter)
        JSON_DECREF(jn_options)
        return 0;
    }

    json_t *record = get_resource_record(priv->db_resources, resource);

    JSON_DECREF(jn_filter)
    JSON_DECREF(jn_options)
    return record;
}




            /***************************
             *      Commands
             ***************************/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE BOOL load_resource_cb(
    hgobj gobj,
    void *user_data,
    wd_found_type type,     // type found
    char *fullpath,         // directory+filename found
    const char *directory,  // directory of found filename
    char *name,             // dname[255]
    int level,              // level of tree where file found
    wd_option opt           // option parameter
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    size_t flags = 0;
    json_error_t error;
    json_t *record = json_load_file(fullpath, flags, &error);
    if(record) {
        /*
         *  The file of a resource is `<resource>.json` (build_resource_path)
         *  and the name may hold ".json" itself: only the LAST one goes. Cut
         *  at the first, "x.jsonz" came back as "x", over another's record.
         */
        size_t len = strlen(name);
        if(len > sizeof(".json") - 1 &&
                strcmp(name + len - (sizeof(".json") - 1), ".json") == 0) {
            name[len - (sizeof(".json") - 1)] = 0;
        }
        json_object_set_new(priv->db_resources, name, record);
    } else {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "Wrong json file",
            "path",         "%s", fullpath,
            NULL
        );
    }
    return TRUE; // to continue
}

PRIVATE int load_persistent_resources(hgobj gobj)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    return walk_dir_tree(
        gobj,
        priv->path_database,
        "\\.json$",    // a resource's file ENDS in .json ("x.json.bak" is none)
        WD_MATCH_REGULAR_FILE,  // and is at the top: a name has no '/', no file below is one
        load_resource_cb,
        gobj
    );
}

/***************************************************************************
 *  The record of a resource. Its name is a KEY, not a path: it is named
 *  by the peer (an MQTT client id, a username), and read as a path one
 *  holding the delimiter addressed a field of another record.
 ***************************************************************************/
PRIVATE json_t *get_resource_record(json_t *db_resources, const char *resource)
{
    json_t *record = json_object_get(db_resources, resource);
    return json_is_object(record)? record : NULL;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int build_resource_path(hgobj gobj, char *bf, int bflen, const char *resource)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    if(bf && bflen > 0) {
        bf[0] = 0;  // fail closed: callers that ignore the return get an empty
                    // (open/unlink-failing) path rather than a traversed one
    }

    /*
     *  The resource name becomes a filename under path_database. Reject path
     *  separators and ".." so a caller-supplied name (which may be remote,
     *  e.g. an MQTT client_id) is one file of the resource directory.
     *  build_path() clamps ".." at path_database, so it could not escape
     *  it, but it would quietly name another file: refused and said.
     */
    if(empty_string(resource) || strchr(resource, '/') || strstr(resource, "..") ||
            resource[0] == '.') {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Invalid resource name: '/', '..' and a leading '.' not allowed",
            "resource",     "%s", resource?resource:"",
            NULL
        );
        return -1;
    }

    if(empty_string(priv->path_database)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "The resources have no directory (see the log of the create)",
            "resource",     "%s", resource,
            NULL
        );
        return -1;
    }

    char filename[NAME_MAX+1];  // a file name is up to NAME_MAX bytes, and its '\0'
    int len = snprintf(filename, sizeof(filename), "%s.json", resource);
    if(len < 0 || len >= (int)sizeof(filename)) {
        /*
         *  Cut, it would be the file of another resource with the same
         *  beginning
         */
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_PARAMETER,
            "msg",          "%s", "Resource name too long for a filename",
            "resource",     "%.255s", resource,
            NULL
        );
        return -1;
    }

    if(!build_path(bf, bflen, priv->path_database, filename, NULL)) {
        if(bf && bflen > 0) {
            bf[0] = 0;
        }
        return -1;  // Error already logged
    }

    return 0;
}

/***************************************************************************
 *  Drop the private keys (one leading '_') at every depth, as
 *  kw_filter_private() does. A record is a json, not a kw: a top-level
 *  "gbuffer" in it is data, and kw_filter_private() of a kw_incref() took
 *  it for a pointer (SIGSEGV at the save, up to 7.30.17).
 ***************************************************************************/
PRIVATE void drop_private_keys(json_t *jn)
{
    if(json_is_object(jn)) {
        const char *key;
        json_t *value;
        void *tmp;
        json_object_foreach_safe(jn, tmp, key, value) {
            if(is_private_key(key)) {
                json_object_del(jn, key);
            } else {
                drop_private_keys(value);
            }
        }
    } else if(json_is_array(jn)) {
        size_t idx;
        json_t *value;
        json_array_foreach(jn, idx, value) {
            drop_private_keys(value);
        }
    }
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int save_record(
    hgobj gobj,
    const char *resource,
    json_t *record, // not owned
    json_t *jn_options // not owned
)
{
    PRIVATE_DATA *priv = gobj_priv_data(gobj);

    char path[PATH_MAX];
    if(build_resource_path(gobj, path, sizeof(path), resource) < 0) {
        return -1;  // invalid resource name (already logged)
    }

    int ret = -1;
    FILE *file = open_file_to_write(path, yuneta_rpermission());
    if(file) {
        if(priv->ignore_private) {
            json_t *_record = json_deep_copy(record);
            drop_private_keys(_record);
            ret = json_dumpf(_record, file, JSON_INDENT(4));
            JSON_DECREF(_record)
        } else {
            ret = json_dumpf(record, file, JSON_INDENT(4));
        }
        if(fclose(file) != 0) {
            ret = -1;
        }
    }

    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "gobj",         "%s", __FILE__,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_JSON,
            "msg",          "%s", "Cannot save record",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int delete_record(
    hgobj gobj,
    const char *resource
)
{
    char path[PATH_MAX];
    if(build_resource_path(gobj, path, sizeof(path), resource) < 0) {
        return -1;  // invalid resource name (already logged)
    }

    int ret = unlink(path);
    if(ret < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot delete record file",
            "path",         "%s", path,
            NULL
        );
        return -1;
    }
    return 0;
}




                    /***************************
                     *      Actions
                     ***************************/




/***************************************************************************
 *                          FSM
 ***************************************************************************/
/*---------------------------------------------*
 *          Global methods table
 *---------------------------------------------*/
PRIVATE const GMETHODS gmt = {
    .mt_create = mt_create,
    .mt_writing = mt_writing,
    .mt_destroy = mt_destroy,
    .mt_start = mt_start,
    .mt_stop = mt_stop,
    .mt_create_resource = mt_create_resource,
    .mt_list_resource = mt_list_resource,
    .mt_save_resource = mt_save_resource,
    .mt_delete_resource = mt_delete_resource,
    .mt_get_resource = mt_get_resource,
};


/*------------------------*
 *      GClass name
 *------------------------*/
GOBJ_DEFINE_GCLASS(C_RESOURCE2);

/*------------------------*
 *      States
 *------------------------*/

/*------------------------*
 *      Events
 *------------------------*/

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int create_gclass(gclass_name_t gclass_name)
{
    static hgclass __gclass__ = 0;
    if(__gclass__) {
        gobj_log_error(0, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "GClass ALREADY created",
            "gclass",       "%s", gclass_name,
            NULL
        );
        return -1;
    }

    /*----------------------------------------*
     *          Define States
     *----------------------------------------*/
    ev_action_t st_idle[] = {
        {0,0,0}
    };
    states_t states[] = {
        {ST_IDLE,       st_idle},
        {0, 0}
    };

    event_type_t event_types[] = {
        {0, 0}
    };

    /*----------------------------------------*
     *          Create the gclass
     *----------------------------------------*/
    __gclass__ = gclass_create(
        gclass_name,
        event_types,
        states,
        &gmt,
        0,  // lmt,
        attrs_table,
        sizeof(PRIVATE_DATA),
        0,  // authz_table,
        0,  // command_table,
        s_user_trace_level,  // s_user_trace_level
        0   // gclass_flag
    );
    if(!__gclass__) {
        // Error already logged
        return -1;
    }

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int register_c_resource2(void)
{
    return create_gclass(C_RESOURCE2);
}
