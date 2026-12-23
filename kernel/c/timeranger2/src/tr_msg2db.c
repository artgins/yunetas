/***********************************************************************
 *          tr_msg2db.c
 *
 *          Messages (ordered by key (id),pkey2) with TimeRanger
 *
 *          Double dict of messages
 *          Load in memory a iter of topic's messages ordered by a sub-key
 *
 *          Copyright (c) 2019 Niyamaka.
 *          Copyright (c) 2024-2026, ArtGins.
 *          All Rights Reserved.
 *
***********************************************************************/
#include <string.h>
#include <stdio.h>
#include <limits.h>

#include <gobj.h>
#include "tr_treedb.h"
#include "tr_msg2db.h"
#include "tr2_sync.h"

/***************************************************************
 *              Constants
 ***************************************************************/

/***************************************************************
 *              Structures
 ***************************************************************/


/***************************************************************
 *              Prototypes
 ***************************************************************/
PRIVATE json_t *record2tranger(
    json_t *tranger,
    const char *topic_name,
    json_t *kw,  // not owned
    const char *options
);
PRIVATE json_t *md2json(
    const char *msg2db_name,
    const char *topic_name,
    md2_record_ex_t *md_record
);
PRIVATE int index_record(
    hgobj gobj,
    json_t *indexx,
    const char *id,
    const char *key2,
    json_t *record  // owned
);
PRIVATE int load_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list, // iterator or rt_list/rt_disk id, don't own
    json_int_t rowid,   // global rowid of key
    md2_record_ex_t *md_record,
    json_t *jn_record // must be owned, can be null if only_md
);

/***************************************************************
 *              Data
 ***************************************************************/

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC char *build_msg2db_index_path(
    char *bf,
    int bfsize,
    const char *msg2db_name,
    const char *topic_name,
    const char *key
)
{
    snprintf(bf, bfsize, "msg2dbs`%s`%s`%s", msg2db_name, topic_name, key);
    return bf;
}

/***************************************************************************
    Open a message2 db (Remember previously open tranger_startup())

    List of pkey/pkey2 of nodes of data.
    Node's data contains attributes, in json (record, node, message, ... what you want)


    HACK Conventions:
        1) the pkey of all topics must be "id".
        2) the "id" field (primary key) MUST be a string.
        3) define a second index `pkey2`, MUST be a string

    Option "persistent"
        Try to load the schema from file
        File has precedence.
        Once saved,
            if you want to change the schema
            then you must change the schema version and topic_version
 ***************************************************************************/
PUBLIC json_t *msg2db_open_db(
    json_t *tranger,
    const char *msg2db_name_,
    json_t *jn_schema,  // owned
    const char *options // "persistent"
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    char msg2db_name[NAME_MAX];
    snprintf(msg2db_name, sizeof(msg2db_name), "%s",
        jn_schema? kw_get_str(gobj, jn_schema, "id", msg2db_name_, 0) : msg2db_name_
    );

    BOOL master = kw_get_bool(gobj, tranger, "master", 0, KW_REQUIRED);

    if(empty_string(msg2db_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "msg2db_name NULL",
            NULL
        );
        JSON_DECREF(jn_schema)
        return 0;
    }
    /*
     *  The msg2db and its topics are names of the topic rule
     *  (tranger2_name_is_identifier()): they are directories, and segments
     *  of the kw paths built from them ("msg2dbs`<msg2db>`<topic>`id").
     */
    if(!tranger2_name_is_identifier(msg2db_name)) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Invalid msg2db name: empty, '.', '..', '/' or '`' not allowed",
            "msg2db_name",  "%.64s", msg2db_name,
            NULL
        );
        JSON_DECREF(jn_schema)
        return 0;
    }

    char schema_filename[NAME_MAX + sizeof(".msg2db_schema.json")];
    if(strstr(msg2db_name, ".msg2db_schema.json")) {
        snprintf(schema_filename, sizeof(schema_filename), "%s",
            msg2db_name
        );
    } else {
        snprintf(schema_filename, sizeof(schema_filename), "%s.msg2db_schema.json",
            msg2db_name
        );
    }

    /*
     *  NAME_MAX*2 up to 7.29.3: a store directory of some 490 bytes cut
     *  the path, the schema file was not found, and the literal was taken
     *  as a first creation
     */
    char schema_full_path[PATH_MAX];
    if(!build_path(schema_full_path, sizeof(schema_full_path),
            kw_get_str(gobj, tranger, "directory", "", KW_REQUIRED),
            schema_filename,
            NULL)) {
        JSON_DECREF(jn_schema)
        return 0;   // Error already logged
    }

    json_int_t schema_new_version = jn_schema?
        kw_get_int(gobj, jn_schema, "schema_version", 0, KW_WILD_NUMBER) :
        0;
    json_int_t schema_version = schema_new_version;

    if(options && strstr(options,"persistent")) {
        do {
            BOOL recreating = FALSE;
            if(file_exists(schema_full_path, 0)) {
                json_t *old_jn_schema = load_json_from_file(
                    gobj,
                    schema_full_path,
                    "",
                    kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED)
                );
                if(!master) {
                    JSON_DECREF(jn_schema)
                    jn_schema = old_jn_schema;
                    break; // Nothing to do
                }
                json_int_t schema_old_version = kw_get_int(gobj,
                    old_jn_schema,
                    "schema_version",
                    -1,
                    KW_WILD_NUMBER
                );
                if(schema_new_version <= schema_old_version) {
                    JSON_DECREF(jn_schema)
                    jn_schema = old_jn_schema;
                    schema_version = schema_old_version;
                    break; // Nothing to do
                } else {
                    recreating = TRUE;
                    schema_version = schema_old_version;
                    JSON_DECREF(old_jn_schema);
                }
            }
            gobj_log_info(gobj, 0,
                "function",         "%s", __FUNCTION__,
                "msgset",           "%s", MSGSET_INFO,
                "msg",              "%s", recreating?"Re-Creating Msg2DB schema file":"Creating Msg2DB schema file",
                "msg2db_name",      "%s", msg2db_name,
                "schema_version",   "%d", schema_new_version,
                "schema_file",      "%s", schema_full_path,
                NULL
            );
            JSON_INCREF(jn_schema)
            save_json_to_file(
                gobj,
                kw_get_str(gobj, tranger, "directory", 0, KW_REQUIRED),
                schema_filename,
                (int)kw_get_int(gobj, tranger, "xpermission", 0, KW_REQUIRED),
                (int)kw_get_int(gobj, tranger, "rpermission", 0, KW_REQUIRED),
                kw_get_int(gobj, tranger, "on_critical_error", 0, KW_REQUIRED),
                TRUE, // Create file if not exists or overwrite.
                FALSE, // only_read
                jn_schema     // owned
            );
            tr2_touch_file(
                tranger, kw_get_str(gobj, tranger, "directory", 0, KW_REQUIRED), schema_filename
            );

        } while(0);

        if(!jn_schema) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Cannot load TreeDB schema from file.",
                "msg2db_name",  "%s", msg2db_name,
                "schema_file",  "%s", schema_full_path,
                NULL
            );
            return 0;
        }
    } else if(!jn_schema) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "TreeDB without schema.",
            "msg2db_name",  "%s", msg2db_name,
            NULL
        );
        return 0;
    }

    /*--------------------------------*
     *      Create desc of cols
     *
     *  LOCAL, and built per call. It used to be a file-static kept alive
     *  across open/close with an incref dance, which is the pattern CLAUDE.md
     *  forbids for library helpers -- anything alive past gobj_end() is a
     *  leak, and this one was: ~2 KB per open/close cycle, unnoticed because
     *  msg2db had no test at all.
     *
     *  It is only ever read by parse_schema_cols() below, inside this very
     *  function, so there was nothing for the static to save.
     *--------------------------------*/
    json_t *topic_cols_desc = _treedb_create_topic_cols_desc();

    /*
     *  At least 'topics' must be.
     */
    json_t *jn_schema_topics = kw_get_list(gobj, jn_schema, "topics", 0, KW_REQUIRED);
    if(!jn_schema_topics) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "No topics found",
            "msg2db_name",  "%s", msg2db_name,
            NULL
        );
        JSON_DECREF(topic_cols_desc)
        JSON_DECREF(jn_schema)
        return 0;
    }

    /*
     *  The tree is built in tranger, check if already exits
     */
    json_t *msg2db = KWID_GET_BY_KEYS(gobj, tranger, 0, "msg2dbs", msg2db_name);
    if(msg2db) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "TreeDB ALREADY opened.",
            "msg2db_name",  "%s", msg2db_name,
            NULL
        );
        JSON_DECREF(topic_cols_desc)
        JSON_DECREF(jn_schema)
        return 0;
    }

    /*------------------------------*
     *  Open/Create "user" topics
     *
     *  What this loop takes is what the second one opens lists for: a topic
     *  it leaves out can still be in the tranger (opened before, by somebody
     *  else), and the second loop gave it a list and an index all the same,
     *  without a word.
     *------------------------------*/
    json_t *accepted_topics = json_object();
    int idx;
    json_t *schema_topic;
    json_array_foreach(jn_schema_topics, idx, schema_topic) {
        const char *topic_name = kw_get_str(gobj, schema_topic, "id", kw_get_str(gobj, schema_topic, "topic_name", "", 0), 0);
        if(empty_string(topic_name)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Schema topic without topic_name",
                "msg2db_name",  "%s", msg2db_name,
                "schema_topic", "%j", schema_topic,
                NULL
            );
            continue;
        }
        /*  Before the topic is created: a bad name is left out here, once  */
        if(!tranger2_name_is_identifier(topic_name)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Topic of the msg2db left out: its name breaks the name rule (empty, '.', '..', '/' or '`')",
                "msg2db_name",  "%s", msg2db_name,
                "topic_name",   "%.64s", topic_name,
                NULL
            );
            continue;
        }
        const char *pkey = kw_get_str(gobj, schema_topic, "pkey", "", 0);
        if(strcmp(pkey, "id")!=0) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Schema topic without pkey=id",
                "msg2db_name",  "%s", msg2db_name,
                "schema_topic", "%j", schema_topic,
                NULL
            );
            continue;
        }
        const char *pkey2_col = kw_get_str(gobj, schema_topic, "pkey2", "", 0);
        if(empty_string(pkey2_col)) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Schema topic without pkey2",
                "msg2db_name",  "%s", msg2db_name,
                "schema_topic", "%j", schema_topic,
                NULL
            );
            continue;
        }
        /*
         *  A msg2db does not look at the values as a treedb does: the
         *  column would take a text in clear and nobody would say it
         */
        json_t *jn_cols = kwid_new_dict(gobj, schema_topic, 0, "cols");
        const char *e2e_col = NULL;
        const char *col_name; json_t *col;
        json_object_foreach(jn_cols, col_name, col) {
            if(kw_has_word(gobj, kw_get_dict_value(gobj, col, "flag", 0, 0), "e2e", 0)) {
                e2e_col = col_name;
                break;
            }
        }
        if(e2e_col) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Topic of the msg2db left out: it has an 'e2e' column, which only a treedb has",
                "msg2db_name",  "%s", msg2db_name,
                "topic_name",   "%s", topic_name,
                "col",          "%.64s", e2e_col,
                NULL
            );
            JSON_DECREF(jn_cols)
            continue;
        }
        JSON_DECREF(jn_cols)

        const char *topic_version = kw_get_str(gobj, schema_topic, "topic_version", "", 0);
        json_t *jn_topic_var = json_object();
        json_object_set_new(jn_topic_var, "pkey2", json_string(pkey2_col));
        json_object_set_new(jn_topic_var, "topic_version", json_string(topic_version));
        json_t *topic = tranger2_create_topic(
            tranger,    // If the topic exists, then only needs (tranger,name) parameters
            topic_name,
            pkey,
            kw_get_str(gobj, schema_topic, "tkey", "", 0),
            NULL, // jn_topic_ext
            tranger2_str2system_flag(kw_get_str(gobj, schema_topic, "system_flag", "", 0)),
            kwid_new_dict(gobj, schema_topic, 0, "cols"),
            jn_topic_var
        );
        if(!topic) {
            continue;   // Error already logged
        }

        parse_schema_cols(
            topic_cols_desc,
            kwid_new_list(gobj, topic, 0, "cols")
        );
        json_object_set_new(accepted_topics, topic_name, json_true());
    }

    /*
     *  Done with it: nothing outside this function ever reads it.
     */
    JSON_DECREF(topic_cols_desc)

    /*------------------------------*
     *  Create the root of msg2db
     *------------------------------*/
    json_t *msg2dbs = kw_get_dict(gobj, tranger, "msg2dbs", json_object(), KW_CREATE);
    msg2db = kw_get_dict(gobj, msg2dbs, msg2db_name, json_object(), KW_CREATE);
    kw_get_int(gobj, msg2db, "__schema_version__", schema_version, KW_CREATE|KW_WILD_NUMBER);

    /*------------------------------*
     *  Open "system" lists
     *------------------------------*/
    char path[2*NAME_MAX];

    /*------------------------------*
     *  Open "user" lists
     *------------------------------*/
    json_array_foreach(jn_schema_topics, idx, schema_topic) {
        const char *topic_name = kw_get_str(
            gobj,
            schema_topic,
            "id",
            kw_get_str(gobj, schema_topic, "topic_name", "", 0),
            0
        );
        if(empty_string(topic_name)) {
            continue;
        }
        if(!json_object_get(accepted_topics, topic_name)) {
            /*  Left out by the first loop (a bad name, no pkey=id, no
             *  pkey2, a topic not created): opening its list here said it
             *  three times more.  */
            continue;   // Error already logged
        }

        build_msg2db_index_path(path, sizeof(path), msg2db_name, topic_name, "id");

        // A path on purpose: the topic name was checked above, it holds no '`'
        kw_get_subdict_value(gobj, msg2db, topic_name, "id", json_object(), KW_CREATE);

        char rt_id[2*NAME_MAX];

        if(gobj) {
            snprintf(rt_id, sizeof(rt_id), "msg2db-%s-%s-%s-%s",
                gobj_gclass_name(gobj),
                gobj_name(gobj),
                msg2db_name,
                topic_name
            );
        } else {
            snprintf(rt_id, sizeof(rt_id), "msg2db-%s-%s",
                msg2db_name,
                topic_name
            );
        }
        json_t *match_cond = json_pack("{s:I}",
            "load_record_callback", (json_int_t)(uintptr_t)load_record_callback
        );

        json_t *jn_extra = json_pack("{s:s, s:s, s:s}",
            "id", path,
            "topic_name", topic_name,
            "msg2db_name", msg2db_name
        );
        json_t *list = tranger2_open_list(
            tranger,
            topic_name,
            match_cond,     // owned
            jn_extra,       // owned
            master?"":rt_id, // rt_id, master goes by mem, don't use rt_id
            !master,        // rt_by_disk
            msg2db_name     // creator
        );
        if(!list) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "tranger2_open_list() failed",
                "topic_name",   "%s", topic_name,
                NULL
            );
        } else {
            /*
             *  A key whose history did not load whole. The forward load
             *  keeps, per pkey2, the LAST message read, so what it holds of
             *  that key is the last one read before the damage -- an OLD
             *  message, served as current.
             *
             *  The key is loaded again BACKWARD, newest first, keeping the
             *  FIRST message of each pkey2 (load_record_callback with
             *  `msg2db_newest_first`). The load stops at the damage, so what
             *  it keeps is exactly current; a pkey2 whose newest message is
             *  in the damage or before it stays absent -- its state is
             *  unknown, and an old one is not served for it. The id is
             *  marked (msg2db_id_incomplete) so that a reader can tell
             *  "unknown" from "none".
             */
            json_t *failed_keys = json_object_get(list, "load_failed_keys");
            json_t *indexx = kw_get_dict(gobj, tranger, path, 0, 0);
            json_t *topic_ = tranger2_topic(tranger, topic_name);
            int kidx; json_t *jn_key;
            json_array_foreach(failed_keys, kidx, jn_key) {
                const char *key = json_string_value(jn_key);
                if(!key) {
                    gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                        "function",     "%s", __FUNCTION__,
                        "msgset",       "%s", MSGSET_INTERNAL,
                        "msg",          "%s", "msg2db: load_failed_keys holds an item that is not a string: that key is not reloaded",
                        "msg2db_name",  "%s", msg2db_name,
                        "topic_name",   "%s", topic_name,
                        NULL
                    );
                    gobj_trace_json(gobj, jn_key, "load_failed_keys item that is not a string");
                    continue;
                }
                json_object_del(indexx, key);
                json_t *incomplete = kw_get_subdict_value(
                    gobj, msg2db, topic_name, "incomplete", json_object(), KW_CREATE
                );
                json_object_set_new(incomplete, key, json_true());

                /*
                 *  The empty-pkey2 tally goes on through the backward
                 *  reload: it reads only the rows AFTER the damage, which
                 *  the forward load (stopped before it) did not read
                 */
                json_t *it = tranger2_open_iterator(
                    tranger,
                    topic_name,
                    key,
                    json_pack("{s:b}", "backward", 1),  // match_cond, owned
                    load_record_callback,
                    "msg2db-newest-first",  // iterator id
                    msg2db_name,            // creator
                    NULL,                   // data
                    json_pack("{s:s, s:s, s:b}",    // extra, owned
                        "msg2db_name", msg2db_name,
                        "topic_name", topic_name,
                        "msg2db_newest_first", 1
                    )
                );
                if(it) {
                    tranger2_close_iterator(tranger, it);
                }   // else Error already logged: the key stays absent

                json_t *served = json_object_get(indexx, key);
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MSG2DB,
                    "msg",          "%s", "msg2db: a key whose history did not load whole: only the messages newer than the damage are served, a pkey2 whose newest message was not read is ABSENT and its state unknown (msg2db_id_incomplete)",
                    "msg2db_name",  "%s", msg2db_name,
                    "topic_name",   "%s", topic_name,
                    "key",          "%s", key,
                    "served",       "%d", (int)json_object_size(served),
                    NULL
                );

                /*
                 *  The next message of the key goes to the file of the
                 *  current period. When that file is the damaged one, the
                 *  append is refused (tranger2_append_record): no new
                 *  message of the key is stored or served until the file is
                 *  repaired or the period changes
                 */
                char current_file[NAME_MAX];
                md2_record_ex_t md_now = {0};
                md_now.__t__ = (uint64_t)time(NULL);
                tranger2_print_record_filename(
                    current_file, sizeof(current_file), tranger, topic_, &md_now, FALSE
                );
                char *ext = strrchr(current_file, '.');
                if(ext) {
                    *ext = 0;
                }
                json_t *unreadable = json_object_get(
                    json_object_get(json_object_get(topic_, "cache"), key), "unreadable"
                );
                int uidx; json_t *jn_file_id;
                json_array_foreach(unreadable, uidx, jn_file_id) {
                    const char *file_id = json_string_value(jn_file_id);
                    if(file_id && strcmp(file_id, current_file) == 0) {
                        gobj_log_error(gobj, 0,
                            "function",     "%s", __FUNCTION__,
                            "msgset",       "%s", MSGSET_MSG2DB,
                            "msg",          "%s", "msg2db: the damaged file of the key is the file of the current period: every new message of the key is REFUSED until the file is repaired or the period changes",
                            "msg2db_name",  "%s", msg2db_name,
                            "topic_name",   "%s", topic_name,
                            "key",          "%s", key,
                            "file_id",      "%s", file_id,
                            NULL
                        );
                        break;
                    }
                }
            }

            /*
             *  The tally of what load_record_callback() refused to load. The
             *  first one was logged whole; this is how many followed it, and
             *  it is the line that says how much of the topic is missing.
             */
            json_int_t dropped = kw_get_int(gobj, topic_, "pkey2_dropped", 0, 0);
            if(dropped > 0) {
                json_object_del(topic_, "pkey2_dropped");
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MSG2DB,
                    "msg",          "%s", "Records NOT loaded, 'pkey2' empty",
                    "msg2db_name",  "%s", msg2db_name,
                    "topic_name",   "%s", topic_name,
                    "dropped",      "%ld", (long)dropped,
                    NULL
                );
            }
        }
    }

    JSON_DECREF(accepted_topics)
    JSON_DECREF(jn_schema)
    return msg2db;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC int msg2db_close_db(
    json_t *tranger,
    const char *msg2db_name
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*------------------------------*
     *  Close msg2db lists
     *------------------------------*/
    json_t *msg2db = kw_get_subdict_value(gobj, tranger, "msg2dbs", msg2db_name, 0, KW_EXTRACT);

    if(!msg2db) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Msg2db not found",
            "msg2db_name",  "%s", msg2db_name,
            NULL
        );
        gobj_trace_json(gobj, tranger, "Msg2db not found");
        return -1;
    }

    const char *topic_name; json_t *topic_records;
    json_object_foreach(msg2db, topic_name, topic_records) {
        if(strcmp(topic_name, "__schema_version__")==0) {
            continue;
        }

        tranger2_close_all_lists(
            tranger,
            topic_name,
            msg2db_name,    // creator
            ""              // rt_id
        );
    }

    JSON_DECREF(msg2db)
    return 0;
}





                    /*------------------------------------*
                     *      Write/Read to/from tranger
                     *------------------------------------*/




/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int set_tranger_field_value(
    hgobj gobj,
    const char *topic_name,
    json_t *col,    // not owned
    json_t *record, // not owned
    json_t *value   // not owned
)
{
    const char *field = kw_get_str(gobj, col, "id", 0, KW_REQUIRED);
    if(!field) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Col desc without 'id'",
            "topic_name",   "%s", topic_name,
            "col",          "%j", col,
            NULL
        );
        return -1;
    }
    const char *type = kw_get_str(gobj, col, "type", 0, KW_REQUIRED);
    if(!type) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Col desc without 'type'",
            "topic_name",   "%s", topic_name,
            "col",          "%j", col,
            "field",        "%s", field,
            NULL
        );
        return -1;
    }
    json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);

    /*
     *  Required
     */
    if(kw_has_word(gobj, desc_flag, "required", 0)) {
        if(json_absent(value)) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Field required",
                "topic_name",   "%s", topic_name,
                "field",        "%s", field,
                "value",        "%j", value,
                NULL
            );
            return -1;
        }
    }

    /*
     *  Null
     */
    if(json_is_null(value)) {
        if(kw_has_word(gobj, desc_flag, "notnull", 0)) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Field cannot be null",
                "topic_name",   "%s", topic_name,
                "field",        "%s", field,
                "value",        "%j", value,
                NULL
            );
            return -1;
        } else {
            json_object_set(record, field, value);
            return 0;
        }
    }

    BOOL is_persistent = kw_has_word(gobj, desc_flag, "persistent", 0)?TRUE:FALSE;
    BOOL wild_conversion = kw_has_word(gobj, desc_flag, "wild", 0)?TRUE:FALSE;
    if(!(is_persistent)) {
        // Not save to tranger
        return 0;
    }

    SWITCHS(type) {
        CASES("list")
        CASES("array")
            if(JSON_TYPEOF(value, JSON_ARRAY)) {
                json_object_set(record, field, value);
            } else {
                json_object_set_new(record, field, json_array());
            }
            break;

        CASES("dict")
        CASES("object")
            if(JSON_TYPEOF(value, JSON_OBJECT)) {
                json_object_set(record, field, value);
            } else {
                json_object_set_new(record, field, json_object());
            }
            break;

        CASES("string")
            if(!value) {
                json_object_set_new(record, field, json_string(""));
            } else if(json_is_string(value)) {
                json_object_set(record, field, value);
            } else if(wild_conversion) {
                char *v = jn2string(value);
                json_object_set_new(record, field, json_string(v));
                GBMEM_FREE(v);
            } else {
                gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MSG2DB,
                    "msg",          "%s", "Value must be string",
                    "topic_name",   "%s", topic_name,
                    "col",          "%j", col,
                    "field",        "%s", field,
                    "value",        "%j", value,
                    NULL
                );
                return -1;
            }
            break;

        CASES("integer")
            if(!value) {
                json_object_set_new(record, field, json_integer(0));
            } else if(json_is_integer(value)) {
                json_object_set(record, field, value);
            } else if(wild_conversion) {
                json_int_t v = jn2integer(value);
                json_object_set_new(record, field, json_integer(v));
            } else {
                json_int_t v = jn2integer(value);
                json_object_set_new(record, field, json_integer(v));
                gobj_log_info(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MSG2DB,
                    "msg",          "%s", "Value must be integer",
                    "topic_name",   "%s", topic_name,
                    "col",          "%j", col,
                    "field",        "%s", field,
                    "value",        "%j", value,
                    "v",            "%d", (int)v,
                    NULL
                );
            }
            break;
        CASES("real")
            if(!value) {
                json_object_set_new(record, field, json_real(0.0));
            } else if(json_is_real(value)) {
                json_object_set(record, field, value);
            } else if(wild_conversion) {
                double v = jn2real(value);
                json_object_set_new(record, field, json_real(v));
            } else {
                double v = jn2real(value);
                json_object_set_new(record, field, json_real(v));
                gobj_log_info(gobj, LOG_OPT_TRACE_STACK,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MSG2DB,
                    "msg",          "%s", "Value must be real",
                    "topic_name",   "%s", topic_name,
                    "col",          "%j", col,
                    "field",        "%s", field,
                    "value",        "%j", value,
                    "v",            "%f", v,
                    NULL
                );
            }
            break;

        CASES("boolean")
            BOOL v = jn2bool(value);
            json_object_set_new(record, field, v?json_true():json_false());
            break;

        DEFAULTS
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Col type unknown",
                "topic_name",   "%s", topic_name,
                "col",          "%j", col,
                "field",        "%s", field,
                "type",         "%s", type,
                NULL
            );
            return -1;
    } SWITCHS_END;

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int set_volatil_field_value(
    hgobj gobj,
    const char *type,
    const char *field,
    json_t *record, // not owned
    json_t *value   // not owned
)
{
    SWITCHS(type) {
        CASES("list")
        CASES("array")
            if(JSON_TYPEOF(value, JSON_ARRAY)) {
                json_object_set(record, field, value);
            } else {
                json_object_set_new(record, field, json_array());
            }
            break;

        CASES("dict")
        CASES("object")
            if(JSON_TYPEOF(value, JSON_OBJECT)) {
                json_object_set(record, field, value);
            } else {
                json_object_set_new(record, field, json_object());
            }
            break;

        CASES("string")
            if(!value) {
                json_object_set_new(record, field, json_string(""));
            } else if(json_is_string(value)) {
                json_object_set(record, field, value);
            } else {
                char *v = jn2string(value);
                json_object_set_new(record, field, json_string(v));
                GBMEM_FREE(v);
            }
            break;

        CASES("integer")
            if(!value) {
                json_object_set_new(record, field, json_integer(0));
            } else if(json_is_integer(value)) {
                json_object_set(record, field, value);
            } else {
                json_int_t v = jn2integer(value);
                json_object_set_new(record, field, json_integer(v));
            }
            break;
        CASES("real")
            if(!value) {
                json_object_set_new(record, field, json_real(0.0));
            } else if(json_is_real(value)) {
                json_object_set(record, field, value);
            } else {
                double v = jn2real(value);
                json_object_set_new(record, field, json_real(v));
            }
            break;

        CASES("boolean")
            BOOL v = jn2bool(value);
            json_object_set_new(record, field, v?json_true():json_false());
            break;

        DEFAULTS
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Col type unknown",
                "field",        "%s", field,
                "type",         "%s", type,
                NULL
            );
            return -1;
    } SWITCHS_END;

    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE int _set_volatil_values(
    json_t *tranger,
    const char *topic_name,
    json_t *record,  // not owned
    json_t *kw // not owned
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    if(!cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return 0;
    }

    const char *field; json_t *col;
    json_object_foreach(cols, field, col) {
        /*
         *  Without a default, and the default chosen after: the cols are the
         *  topic's own (increfed, not copied), and kw_get_dict_value() spends
         *  a reference of its default when it finds the field -- the
         *  schema's default, freed after a few appends.
         */
        json_t *value = kw_get_dict_value(gobj, kw, field, 0, 0);
        if(!value) {
            value = kw_get_dict_value(gobj, col, "default", 0, 0);
        }

        const char *field_ = kw_get_str(gobj, col, "id", 0, KW_REQUIRED);
        if(!field_) {
            continue;
        }
        const char *type = kw_get_str(gobj, col, "type", 0, KW_REQUIRED);
        if(!type) {
            continue;
        }
        json_t *desc_flag = kw_get_dict_value(gobj, col, "flag", 0, 0);
        BOOL is_persistent = kw_has_word(gobj, desc_flag, "persistent", 0)?TRUE:FALSE;
        BOOL is_hook = kw_has_word(gobj, desc_flag, "hook", 0)?TRUE:FALSE;
        BOOL is_fkey = kw_has_word(gobj, desc_flag, "fkey", 0)?TRUE:FALSE;
        if((is_persistent || is_hook || is_fkey)) {
            continue;
        }

        set_volatil_field_value(
            gobj,
            type,
            field,
            record, // not owned
            value   // not owned
        );
    }

    JSON_DECREF(cols)
    return 0;
}

/***************************************************************************
 *
 ***************************************************************************/
PRIVATE json_t *record2tranger(
    json_t *tranger,
    const char *topic_name,
    json_t *kw,  // not owned
    const char *options // "permissive"
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *cols = tranger2_dict_topic_desc_cols(tranger, topic_name);
    if(!cols) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Topic without cols",
            "topic_name",   "%s", topic_name,
            NULL
        );
        return 0;
    }
    json_t *new_record = json_object();

    const char *field; json_t *col;
    json_object_foreach(cols, field, col) {
        json_t *value = kw_get_dict_value(gobj, kw, field, 0, 0);
        if(set_tranger_field_value(
                gobj,
                topic_name,
                col,
                new_record,
                value
            )<0) {
            // Error already logged
            JSON_DECREF(new_record)
            JSON_DECREF(cols)
            return 0;
        }
    }

    if(options && strstr(options, "permissive")) {
        json_object_update_missing(new_record, kw);
    }
    json_object_del(new_record, "__md_msg2db__");

    JSON_DECREF(cols)
    return new_record;
}

/***************************************************************************
 *  Return json object with record metadata
 ***************************************************************************/
PRIVATE json_t *md2json(
    const char *msg2db_name,
    const char *topic_name,
    md2_record_ex_t *md_record
)
{
    json_t *jn_md = json_object();
    json_object_set_new(
        jn_md,
        "msg2db_name",
        json_string(msg2db_name)
    );
    json_object_set_new(
        jn_md,
        "topic_name",
        json_string(topic_name)
    );
    json_object_set_new(jn_md, "t", json_integer((json_int_t)md_record->__t__));
    json_object_set_new(jn_md, "tm", json_integer((json_int_t)md_record->__tm__));
    json_object_set_new(jn_md, "user_flag", json_integer((json_int_t)md_record->user_flag));
    json_object_set_new(jn_md, "__pure_node__", json_true());

    return jn_md;
}

/***************************************************************************
 *  When record is loaded from disk then create the node
 *  when is loaded from memory then notify to subscribers
 ***************************************************************************/
PRIVATE int load_record_callback(
    json_t *tranger,
    json_t *topic,
    const char *key,
    json_t *list, // iterator or rt_list/rt_disk id, don't own
    json_int_t rowid,   // global rowid of key
    md2_record_ex_t *md_record,
    json_t *jn_record // must be owned, can be null if only_md
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    system_flag2_t system_flag = md_record->system_flag;
    if(system_flag & sf_loading_from_disk) {
        /*---------------------------------*
         *  Loading from disk
         *---------------------------------*/
        /*-------------------------------*
         *      Get indexx
         *-------------------------------*/
        const char *msg2db_name = kw_get_str(gobj, list, "msg2db_name", 0, KW_REQUIRED);
        const char *topic_name = kw_get_str(gobj, list, "topic_name", 0, KW_REQUIRED);

        char path[NAME_MAX];
        build_msg2db_index_path(path, sizeof(path), msg2db_name, topic_name, "id");
        json_t *indexx = kw_get_dict(gobj,
            tranger,
            path,
            0,
            KW_REQUIRED
        );
        if(!indexx) {
            gobj_log_error(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Msg2Db Topic indexx NOT FOUND",
                "path",         "%s", path,
                "topic_name",   "%s", topic_name,
                NULL
            );
            JSON_DECREF(jn_record);
            return 0;  // Timeranger: does not load the record, it's mine.
        }

        /*-------------------------------*
         *  Append new node
         *-------------------------------*/
        /*---------------------------------------------*
         *  Build metadata, loading node from tranger
         *---------------------------------------------*/
        json_t *jn_record_md = md2json(
            msg2db_name,
            topic_name,
            md_record
        );
        json_object_set_new(jn_record, "__md_msg2db__", jn_record_md);
        const char *pkey2_col = kw_get_str(gobj, topic, "pkey2", 0, 0);
        json_object_set_new(jn_record_md, "pkey2", json_string(pkey2_col));

        const char *pkey2_value = kw_get_str(gobj, jn_record, pkey2_col, 0, 0);
        if(empty_string(pkey2_value)) {
            /*
             *  The record is dropped, and that has to be said. But it is said
             *  ONCE with the whole record, and counted after that: a store
             *  that holds thousands of these writes thousands of identical
             *  lines at every start and buries everything else in the log.
             *  Measured on a client node: 4447 lines per start, all from two
             *  devices and a fortnight of last July.
             *
             *  msg2db_open_db() reports the count when the topic finishes
             *  loading, so the number never goes unsaid either.
             */
            /*
             *  The tally lives in the TOPIC, not in the list: the handle the
             *  callback is given is not always the one tranger2_open_list()
             *  returns -- with no_rt the `extra` IS the handle -- and a
             *  counter that lands in the wrong object is a counter nobody
             *  reads.
             */
            json_t *topic_ = tranger2_topic(tranger, topic_name);
            json_int_t dropped = kw_get_int(gobj, topic_, "pkey2_dropped", 0, KW_CREATE);
            json_object_set_new(topic_, "pkey2_dropped", json_integer(dropped + 1));

            if(dropped == 0) {
                gobj_log_error(gobj, 0,
                    "function",     "%s", __FUNCTION__,
                    "msgset",       "%s", MSGSET_MSG2DB,
                    "msg",          "%s", "Field 'pkey2' required, record NOT loaded (first of the topic)",
                    "path",         "%s", path,
                    "topic_name",   "%s", topic_name,
                    "pkey2",        "%s", pkey2_col,
                    "jn_record",    "%j", jn_record,
                    NULL
                );
            }

            JSON_DECREF(jn_record);
            return 0;  // Timeranger: does not load the record, it's mine.
        }

        /*--------------------------------------------*
         *  Set volatil data
        *--------------------------------------------*/
        _set_volatil_values(
            tranger,
            topic_name,
            jn_record,  // not owned
            jn_record // not owned
        );

        /*
         *  The backward reload of a key that did not load whole
         *  (msg2db_open_db): the first message of a pkey2 is its newest,
         *  an older one does not replace it
         */
        if(json_is_true(json_object_get(list, "msg2db_newest_first")) &&
                json_object_get(json_object_get(indexx, key), pkey2_value)) {
            JSON_DECREF(jn_record);
            return 0;   // Timeranger: does not load the record, it's mine.
        }

        /*-------------------------------*
         *  Write node
         *-------------------------------*/
        JSON_INCREF(jn_record)
        index_record(gobj, indexx, key, pkey2_value, jn_record);  // Error logged
    } else {
        /*---------------------------------*
         *      Working in memory
         *---------------------------------*/
    }

    JSON_DECREF(jn_record)
    return 0;  // Timeranger: does not load the record, it's mine.
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *msg2db_append_message( // Return is NOT YOURS
    json_t *tranger,
    const char *msg2db_name,
    const char *topic_name,
    json_t *kw,    // owned
    const char *options // "permissive"
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    /*-------------------------------*
     *      Get indexx
     *-------------------------------*/
    char path[NAME_MAX];
    build_msg2db_index_path(path, sizeof(path), msg2db_name, topic_name, "id");
    json_t *indexx = kw_get_dict(gobj,
        tranger,
        path,
        0,
        KW_REQUIRED
    );
    if(!indexx) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Msg2Db Topic indexx NOT FOUND",
            "path",         "%s", path,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }

    /*-------------------------------*
     *  Get the id, it's mandatory
     *-------------------------------*/
    char uuid[RECORD_KEY_VALUE_MAX+1];
    const char *id = kw_get_str(gobj, kw, "id", 0, 0);
    if(empty_string(id)) {
        json_t *id_col_flag = KWID_GET_BY_KEYS(gobj, tranger, 0, "topics", topic_name, "cols", "id", "flag");
        if(kw_has_word(gobj, id_col_flag, "uuid", 0)) {
            create_random_uuid(uuid, sizeof(uuid));
            id = uuid;
            json_object_set_new(kw, "id", json_string(id));
        } else {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_MSG2DB,
                "msg",          "%s", "Field 'id' required",
                "path",         "%s", path,
                "topic_name",   "%s", topic_name,
                "kw",           "%j", kw,
                NULL
            );
            JSON_DECREF(kw)
            return 0;
        }
    }

    /*-----------------------------------------------*
     *  The id becomes the record pkey -> keys/<id>/
     *  Reject path metacharacters at this trust
     *  boundary so a caller-supplied id cannot
     *  traverse out of the topic's keys/ directory.
     *-----------------------------------------------*/
    if(empty_string(id) || strchr(id, '/') != NULL || id[0] == '.') {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Invalid 'id': contains path metacharacters",
            "path",         "%s", path,
            "topic_name",   "%s", topic_name,
            "id",           "%s", id,
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }

    /*-----------------------------------*
     *  Get the pkey2, it's mandatory
     *-----------------------------------*/
    json_t *topic = tranger2_topic(tranger, topic_name);
    const char *pkey2_col = kw_get_str(gobj, topic, "pkey2", 0, 0);

    /*
     *  The VALUE, not just the key.
     *
     *  This used to be kw_has_key(), while the load side asks for a non-empty
     *  value -- so a record carrying `"alarm": ""` was accepted here, written
     *  to disk, and then dropped at every load for the life of the store. A
     *  client node was carrying 4447 of them, written across a fortnight and
     *  unreadable ever since.
     *
     *  A store must not take what it cannot give back. The refusal belongs
     *  here, where the caller still has the record and can be told, and not a
     *  restart later in somebody else's log.
     */
    if(empty_string(kw_get_str(gobj, kw, pkey2_col, 0, 0))) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Field 'pkey2' required, message NOT saved",
            "path",         "%s", path,
            "topic_name",   "%s", topic_name,
            "pkey2",        "%s", pkey2_col,
            "kw",           "%j", kw,
            NULL
        );
        JSON_DECREF(kw)
        return 0;
    }
    const char *pkey2_value = kw_get_str(gobj, kw, pkey2_col, 0, 0);

    /*----------------------------------------*
     *  Create the tranger record to create
     *----------------------------------------*/
    json_t *record = record2tranger(tranger, topic_name, kw, options);
    if(!record) {
        // Error already logged
        JSON_DECREF(kw)
        return 0;
    }

    /*-------------------------------*
     *  Write to tranger
     *-------------------------------*/
    md2_record_ex_t md_record;
    JSON_INCREF(record)
    int ret = tranger2_append_record(
        tranger,
        topic_name,
        0, // __t__,         // if 0 then the time will be set by TimeRanger with now time
        0, // user_flag,
        &md_record, // md_record,
        record // owned
    );
    if(ret < 0) {
        // Error already logged
        JSON_DECREF(kw)
        JSON_DECREF(record)
        return 0;
    }

    /*--------------------------------------------*
     *  Set volatil data
     *--------------------------------------------*/
    _set_volatil_values(
        tranger,
        topic_name,
        record,  // not owned
        kw // not owned
    );

    /*--------------------------------------------*
     *  Build metadata, creating node in memory
     *--------------------------------------------*/
    json_t *jn_record_md = md2json(
        msg2db_name,
        topic_name,
        &md_record
    );
    json_object_set_new(jn_record_md, "pkey2", json_string(pkey2_col));
    json_object_set_new(record, "__md_msg2db__", jn_record_md);

    /*-------------------------------*
     *  Write node
     *-------------------------------*/
    if(index_record(gobj, indexx, id, pkey2_value, record) < 0) {
        JSON_DECREF(kw)
        return 0;   // Error already logged, record spent
    }

    JSON_DECREF(kw)
    return record;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *msg2db_list_messages( // Return MUST be decref
    json_t *tranger,
    const char *msg2db_name,
    const char *topic_name,
    json_t *jn_ids,     // owned
    json_t *jn_filter,  // owned
    BOOL (*match_fn) (
        json_t *kw,         // not owned
        json_t *jn_filter   // owned
    )
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));
    /*-------------------------------*
     *      Get indexx
     *-------------------------------*/
    char path[NAME_MAX];
    build_msg2db_index_path(path, sizeof(path), msg2db_name, topic_name, "id");
    json_t *indexx = kw_get_dict(gobj,
        tranger,
        path,
        0,
        0
    );

    if(!indexx) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Msg2Db Topic indexx NOT FOUND",
            "path",         "%s", path,
            "topic_name",   "%s", topic_name,
            NULL
        );
        JSON_DECREF(jn_ids)
        JSON_DECREF(jn_filter)
        return 0;
    }

    /*-------------------------------*
     *      Read
     *-------------------------------*/
    if(!match_fn) {
        match_fn = kw_match_simple;
    }

    json_t *list = json_array();

    if(json_is_object(indexx)) {
        const char *id; json_t *pkey2_dict;
        json_object_foreach(indexx, id, pkey2_dict) {
            if(!kwid_match_id(gobj, jn_ids, id)) {
                continue;
            }
            const char *pkey2; json_t *node;
            json_object_foreach(pkey2_dict, pkey2, node) {
                JSON_INCREF(jn_filter)
                if(match_fn(node, jn_filter)) {
                    json_array_append(list, node);
                }
            }
        }
    } else  {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "kw MUST BE a json object",
            NULL
        );
        JSON_DECREF(list)
    }

    JSON_DECREF(jn_ids)
    JSON_DECREF(jn_filter)

    return list;
}

/***************************************************************************
 *
 ***************************************************************************/
PUBLIC json_t *msg2db_get_message( // Return is NOT YOURS
    json_t *tranger,
    const char *msg2db_name,
    const char *topic_name,
    const char *id,
    const char *id2
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    /*-------------------------------*
     *      Get indexx
     *-------------------------------*/
    char path[NAME_MAX];
    build_msg2db_index_path(path, sizeof(path), msg2db_name, topic_name, "id");
    json_t *indexx = kw_get_dict(gobj,
        tranger,
        path,
        0,
        0
    );

    if(!indexx) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Msg2Db Topic indexx NOT FOUND",
            "path",         "%s", path,
            "topic_name",   "%s", topic_name,
            NULL
        );
        return 0;
    }

    /*-------------------------------*
     *      Read
     *-------------------------------*/
    if(json_is_object(indexx)) {
        json_t *record;
        if(!empty_string(id2)) {
            record = json_object_get(json_object_get(indexx, id), id2);   // keys
        } else {
            record = json_object_get(indexx, id);
        }
        return record;
    } else  {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "kw MUST BE a json object",
            NULL
        );
    }

    return 0;
}

/***************************************************************************
 *  TRUE when the history of `id` did not load whole at the open: an absent
 *  message of it is unknown, not "none" (see msg2db_open_db)
 ***************************************************************************/
PUBLIC BOOL msg2db_id_incomplete(
    json_t *tranger,
    const char *msg2db_name,
    const char *topic_name,
    const char *id
)
{
    hgobj gobj = (hgobj)json_integer_value(json_object_get(tranger, "gobj"));

    json_t *topic = KWID_GET_BY_KEYS(gobj, tranger, 0, "msg2dbs", msg2db_name, topic_name);
    if(!topic) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_MSG2DB,
            "msg",          "%s", "Msg2Db topic NOT FOUND",
            "msg2db_name",  "%s", msg2db_name,
            "topic_name",   "%s", topic_name,
            NULL
        );
        return FALSE;
    }
    if(empty_string(id)) {
        return FALSE;
    }
    return json_is_true(json_object_get(json_object_get(topic, "incomplete"), id));
}

/***************************************************************************
 *  Index a record under (id, pkey2 value). Both are KEYS, not a path: an
 *  id is data, and one holding the delimiter was stored nested inside
 *  another id's entry, while the "newest first" check read it as a key.
 *  `record` is owned.
 ***************************************************************************/
PRIVATE int index_record(
    hgobj gobj,
    json_t *indexx,
    const char *id,
    const char *key2,
    json_t *record  // owned
)
{
    json_t *by_id = json_object_get(indexx, id);
    if(!by_id) {
        by_id = json_object();
        if(json_object_set_new(indexx, id, by_id) < 0) {
            gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_INTERNAL,
                "msg",          "%s", "cannot add the index entry of an id",
                "id",           "%s", id,
                NULL
            );
            JSON_DECREF(record)
            return -1;
        }
    } else if(!json_is_object(by_id)) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "the index entry of an id is not a dict",
            "id",           "%s", id,
            NULL
        );
        JSON_DECREF(record)
        return -1;
    }
    if(json_object_set_new(by_id, key2, record) < 0) {
        gobj_log_error(gobj, LOG_OPT_TRACE_STACK,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_INTERNAL,
            "msg",          "%s", "cannot index a record",
            "id",           "%s", id,
            "key2",         "%s", key2,
            NULL
        );
        return -1;  // record spent by json_object_set_new()
    }
    return 0;
}
